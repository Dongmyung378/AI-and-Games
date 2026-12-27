"""Interactive local Hex GUI for playing Human vs AI (Hex-Search 2.0) or local Human vs Human."""
from __future__ import annotations

from datetime import datetime, timezone
import json
import math
from pathlib import Path
import queue
import threading
import time
import tkinter as tk
from tkinter import messagebox, ttk

from .battle import BattleReferee, export_sgf, format_algebraic
from .evaluation import move_budget
from .native import NativeProcess, environment, executable_default, sha256
from .referee import Colour

try:
    from PIL import Image, ImageDraw, ImageFont, ImageTk
    HAS_PIL = True
except Exception:
    HAS_PIL = False


# Pure geometry helpers (unit-testable without a display)

def hex_center(row: int, col: int, radius: float, origin_x: float, origin_y: float, transpose: bool = False) -> tuple[float, float]:
    """Return pixel center (x, y) of pointy-top hex cell (row, col)."""
    dr, dc = (col, row) if transpose else (row, col)
    dx = math.sqrt(3.0) * radius
    dy = 1.5 * radius
    x = origin_x + dc * dx + dr * (dx * 0.5)
    y = origin_y + dr * dy
    return (x, y)


def hex_vertices(cx: float, cy: float, radius: float) -> list[float]:
    """Return flat list [x0, y0, ..., x5, y5] of pointy-top hexagon vertices."""
    pts: list[float] = []
    for i in range(6):
        angle = math.radians(60 * i - 30)
        pts.append(cx + radius * math.cos(angle))
        pts.append(cy + radius * math.sin(angle))
    return pts


def _hex_vertex_pairs(cx: float, cy: float, radius: float) -> list[tuple[float, float]]:
    return [
        (cx + radius * math.cos(math.radians(60 * i - 30)),
         cy + radius * math.sin(math.radians(60 * i - 30)))
        for i in range(6)
    ]


def hit_test_hex(
    px: float,
    py: float,
    size: int,
    radius: float,
    origin_x: float,
    origin_y: float,
    transpose: bool = False,
) -> tuple[int, int] | None:
    """Return nearest (row, col) if (px, py) falls inside a hex cell, else None."""
    best: tuple[int, int] | None = None
    best_d2 = (radius * 0.94) ** 2
    for r in range(size):
        for c in range(size):
            cx, cy = hex_center(r, c, radius, origin_x, origin_y, transpose=transpose)
            d2 = (px - cx) ** 2 + (py - cy) ** 2
            if d2 <= best_d2:
                best_d2 = d2
                best = (r, c)
    return best


def compute_board_layout(width: float, height: float, size: int, padding: float = 56.0) -> tuple[float, float, float]:
    """Compute (radius, origin_x, origin_y) to fit an NxN hex rhombus cleanly in (width, height)."""
    usable_w = max(120.0, width - 2.0 * padding)
    usable_h = max(120.0, height - 2.0 * padding)
    cols_span = math.sqrt(3.0) * (1.5 * size - 0.5)
    rows_span = 1.5 * size + 0.5
    radius = max(10.0, min(usable_w / cols_span, usable_h / rows_span))
    total_w = cols_span * radius
    total_h = rows_span * radius
    origin_x = (width - total_w) * 0.5 + math.sqrt(3.0) * 0.5 * radius
    origin_y = (height - total_h) * 0.5 + radius
    return (radius, origin_x, origin_y)


def _fmt_compact(n: int) -> str:
    if n >= 1_000_000:
        return f"{n / 1_000_000.0:.2f}M"
    if n >= 1_000:
        return f"{n / 1_000.0:.1f}k"
    return str(n)


def _hex_to_rgb(hx: str) -> tuple[int, int, int]:
    hx = hx.lstrip("#")
    return (int(hx[0:2], 16), int(hx[2:4], 16), int(hx[4:6], 16))


def _lerp_rgb(a: tuple[int, int, int], b: tuple[int, int, int], t: float) -> tuple[int, int, int]:
    return (
        int(round(a[0] + (b[0] - a[0]) * t)),
        int(round(a[1] + (b[1] - a[1]) * t)),
        int(round(a[2] + (b[2] - a[2]) * t)),
    )


def _compute_border_frame_polygons(
    size: int, radius: float, ox: float, oy: float, transpose: bool
) -> tuple[list[tuple[float, float]], list[tuple[float, float]], list[tuple[float, float]], list[tuple[float, float]]]:
    """Build 4 interlocking hex-hugging border frame polygons (top, right, bottom, left) with mitred corners."""
    n = size

    def pcenter(dr: int, dc: int) -> tuple[float, float]:
        return hex_center(dc, dr, radius, ox, oy, transpose=True) if transpose else hex_center(dr, dc, radius, ox, oy, transpose=False)

    ri = radius * 1.01

    def pv(dr: int, dc: int, idx: int) -> tuple[float, float]:
        cx, cy = pcenter(dr, dc)
        ang = math.radians(60 * idx - 30)
        return (cx + ri * math.cos(ang), cy + ri * math.sin(ang))

    tl_in = pv(0, 0, 4)
    br_in = pv(n - 1, n - 1, 1)
    tr_v5, tr_v0 = pv(0, n - 1, 5), pv(0, n - 1, 0)
    tr_in = ((tr_v5[0] + tr_v0[0]) * 0.5, (tr_v5[1] + tr_v0[1]) * 0.5)
    bl_v2, bl_v3 = pv(n - 1, 0, 2), pv(n - 1, 0, 3)
    bl_in = ((bl_v2[0] + bl_v3[0]) * 0.5, (bl_v2[1] + bl_v3[1]) * 0.5)

    band = radius * 0.54
    y_top = pcenter(0, 0)[1] - ri - band
    y_bot = pcenter(n - 1, 0)[1] + ri + band

    inv_sqrt3 = 1.0 / math.sqrt(3.0)
    half_w = math.sqrt(3.0) * 0.5 * ri
    shift_side = half_w + band * (2.0 * inv_sqrt3)

    c00 = pcenter(0, 0)
    c0n = pcenter(0, n - 1)
    left_x_at = lambda y: (c00[0] - shift_side) + (y - c00[1]) * inv_sqrt3
    right_x_at = lambda y: (c0n[0] + shift_side) + (y - c0n[1]) * inv_sqrt3

    tl_out = (left_x_at(y_top), y_top)
    tr_out = (right_x_at(y_top), y_top)
    br_out = (right_x_at(y_bot), y_bot)
    bl_out = (left_x_at(y_bot), y_bot)

    top_inner = [tl_in]
    for dc in range(n):
        top_inner.append(pv(0, dc, 5))
        if dc < n - 1:
            top_inner.append(pv(0, dc, 0))
    top_inner.append(tr_in)
    top_poly = [tl_out, tr_out] + list(reversed(top_inner))

    right_inner = [tr_in, pv(0, n - 1, 0), pv(0, n - 1, 1)]
    for dr in range(1, n):
        right_inner.append(pv(dr, n - 1, 0))
        right_inner.append(pv(dr, n - 1, 1))
    right_poly = [tr_out, br_out] + list(reversed(right_inner))

    bot_inner = [br_in]
    for dc in range(n - 1, -1, -1):
        bot_inner.append(pv(n - 1, dc, 2))
        if dc > 0:
            bot_inner.append(pv(n - 1, dc, 3))
    bot_inner.append(bl_in)
    bot_poly = [br_out, bl_out] + list(reversed(bot_inner))

    left_inner = [bl_in, pv(n - 1, 0, 3), pv(n - 1, 0, 4)]
    for dr in range(n - 2, -1, -1):
        left_inner.append(pv(dr, 0, 3))
        left_inner.append(pv(dr, 0, 4))
    left_poly = [bl_out, tl_out] + list(reversed(left_inner))

    return (top_poly, right_poly, bot_poly, left_poly)


# Restful Dark Royal Plum Theme harmonized with HEX Main Color (#660099) + Beveled Red & Blue Hex Board

BG_ROOT = "#120E1A"
BG_HEADER = "#241138"
BG_HEADER_SUB = "#351A52"
BG_SURFACE = "#1A1526"
BG_TINT = "#141020"
BG_BOARD = "#130F1D"
BG_PILL = "#251D36"
BG_PILL_HOVER = "#34274C"
BORDER_SUBTLE = "#2F2443"
BORDER_STRONG = "#483766"

INK_PRIMARY = "#EDE8F5"
INK_MUTED = "#A69AB9"
INK_FAINT = "#7C7094"

PURPLE_PRIMARY = "#7D22B8"
PURPLE_BRAND = "#660099"
PURPLE_DARK = "#5A128A"
PURPLE_SOFT = "#321A4C"
PURPLE_LIGHT = "#BD82EB"

GOLD_ACCENT = "#C69214"
GOLD_BRIGHT = "#F3C95B"
GOLD_SOFT = "#332813"
GOLD_TEXT = "#F4D172"

GREEN_WIN = "#43B87B"

# Eye-friendly rich Red & Blue gemstone tones for full-hex tiles and borders
HEX_RED = "#C4323D"
HEX_RED_DARK = "#781720"
HEX_RED_LIGHT = "#E6606B"
HEX_RED_TOP = "#D33E4A"
HEX_RED_AXIS = "#EB7A82"
HEX_RED_PILL = "#4A1826"

HEX_BLUE = "#2369BD"
HEX_BLUE_DARK = "#123C73"
HEX_BLUE_LIGHT = "#5A9EEB"
HEX_BLUE_TOP = "#2E78CF"
HEX_BLUE_AXIS = "#79B4F5"
HEX_BLUE_PILL = "#162E52"

CELL_EMPTY = "#221B30"
CELL_EMPTY_INNER = "#29213A"
CELL_BORDER = "#3B2F52"
TILE_SEAM = "#120D1C"


# Empirically calibrated 4-tier difficulty ladder (verified via controlled head-to-head matches):
# - beginner:     150 basic MCTS playouts (1T, ~2ms) -> friendly & beatable by new players
# - intermediate: 2,500 club playouts (2T, ~10ms, TwoDist+6ring+basic solver) -> +512 Elo over beginner, -191 Elo vs v1.2
# - strong:       1.5s/mv full v2.0 stack (4T, 4M nodes) -> sweeps intermediate 20-0, crushes v1.2
# - grandmaster:  EXACT MoHex 5 & MoHex 6 4-0 sweep spec (12T, 300s V3, 24M nodes, 1536 MiB, Pondering ON)
_BEG_EXTRA = [
    "--pat12-pb", "0", "--pat-prior", "0", "--two-dist", "0", "--elec", "0", "--elec-val", "0",
    "--hsearch", "0", "--knowledge", "0", "--ice", "0", "--solver", "0",
    "--vc-edge3", "0", "--vc-semi", "0", "--double-vc", "0", "--ab-solver", "0",
    "--prune-dead", "0", "--tactics", "1", "--opening-book", "0", "--tree-reuse", "0",
]
_MID_EXTRA = [
    "--pat12-pb", "0", "--pat-prior", "1", "--two-dist", "1", "--elec", "0", "--elec-val", "0",
    "--hsearch", "0", "--knowledge", "0", "--ice", "0", "--solver", "1",
    "--vc-edge3", "0", "--vc-semi", "0", "--double-vc", "0", "--ab-solver", "0",
    "--opening-book", "1",
]

DIFFICULTY_PRESETS_SPEC: list[tuple[str, dict]] = [
    ("beginner", {
        "clock_mode": "iterations", "iterations": "150", "fixed_seconds": "0.1", "game_seconds": "120",
        "workers": "1", "ponder": False, "node_cap": 65536, "memory_mb": 64, "extra_args": _BEG_EXTRA,
    }),
    ("intermediate", {
        "clock_mode": "iterations", "iterations": "2500", "fixed_seconds": "0.2", "game_seconds": "180",
        "workers": "2", "ponder": False, "node_cap": 250000, "memory_mb": 128, "extra_args": _MID_EXTRA,
    }),
    ("strong", {
        "clock_mode": "fixed", "iterations": "0", "fixed_seconds": "1.5", "game_seconds": "300",
        "workers": "4", "ponder": False, "node_cap": 4000000, "memory_mb": 384, "extra_args": [],
    }),
    ("grandmaster", {
        "clock_mode": "v3", "iterations": "0", "fixed_seconds": "5.0", "game_seconds": "300",
        "workers": "12", "ponder": True, "node_cap": 24000000, "memory_mb": 1536, "extra_args": [],
    }),
]

PRESET_LABELS: dict[str, dict[str, str]] = {
    "en": {
        "beginner": "Casual",
        "intermediate": "Club",
        "strong": "Strong",
        "grandmaster": "Max 2.0",
    },
    "ko": {
        "beginner": "입문",
        "intermediate": "중급",
        "strong": "강함",
        "grandmaster": "최강 2.0",
    },
}

PRESET_HINTS: dict[str, dict[str, str]] = {
    "en": {
        "beginner": "Basic 150 visits | Instant reply",
        "intermediate": "Club 2.5k visits | Fast tactical play",
        "strong": "Full v2.0 | 1.5s/mv, 4 threads",
        "grandmaster": "MoHex 6 Spec | 300s V3, 12T + Ponder",
    },
    "ko": {
        "beginner": "입문 150탐색 | 초보자 친화, 즉각 응수",
        "intermediate": "중급 2,500탐색 | 클럽 수준, 빠른 응수",
        "strong": "강함 풀스택 2.0 | 1.5초/수, 4스레드",
        "grandmaster": "MoHex 6 격파 스펙 | 300초 V3, 12T + Ponder",
    },
}

DIFFICULTY_PRESETS: dict[str, dict] = {
    PRESET_LABELS["ko"][key]: cfg for key, cfg in DIFFICULTY_PRESETS_SPEC
}
for _lang_map in PRESET_LABELS.values():
    for _k, _cfg in DIFFICULTY_PRESETS_SPEC:
        DIFFICULTY_PRESETS[_lang_map[_k]] = _cfg

UI_TEXT: dict[str, dict[str, str]] = {
    "en": {
        "title": "Hex-Search 2.0 | Pure CPU 11x11 Hex",
        "brand_sub": "11x11 Pure CPU",
        "waiting": "Ready to Play",
        "winrate_label": "AI Evaluation",
        "winrate_empty": "-",
        "winrate_fmt": "{wr:.1f}%",
        "btn_swap": "Swap",
        "btn_undo": "Undo",
        "btn_save": "Save SGF",
        "btn_new": "Start New Match",
        "btn_new_pending": "Start New Match (Apply Changes)",
        "chk_coords": "Coords",
        "chk_nums": "Move #",
        "chk_transpose": "Flip Axes",
        "chk_ponder": "Background Pondering (Opponent Turn)",
        "sec_setup": "Match Setup",
        "lbl_mode": "Mode",
        "rad_human": "Human vs AI",
        "rad_pvp": "Human vs Human",
        "lbl_preset": "Strength",
        "lbl_side": "AI Side",
        "rad_first": "AI 1st (Red)",
        "rad_second": "AI 2nd (Blue)",
        "adv_closed": "+ Advanced Settings",
        "adv_open": "- Hide Settings",
        "lbl_threads": "Threads",
        "lbl_opponent": "Opponent",
        "rad_v3": "V3 Clock (s)",
        "rad_fixed": "Fixed (s/mv)",
        "lbl_swap": "Pie Rule",
        "rad_pieces": "swap-pieces",
        "rad_sides": "swap-sides",
        "lbl_history": "Move History",
        "moves_count": "{n} stones",
        "tag_me": "You",
        "tag_p1": "Red",
        "tag_p2": "Blue",
        "tag_opp": "Opp",
        "p1_name": "Player 1",
        "p2_name": "Player 2",
        "new_game": "Your Opening Move",
        "your_turn_human": "Your turn. Click any empty hex to place a tile.",
        "your_turn_pvp": "{actor}'s turn ({col}). Click any empty hex.",
        "your_turn_online": "Click the opponent's move on the board.",
        "ai_first_think": "Computing opening move...",
        "game_over": "Match Complete ({n} moves)",
        "human_win": "You Won!",
        "ai_win": "Hex-Search 2.0 Wins",
        "winner_fmt": "Winner: {w}",
        "win_chain_note": "Gold winning connection highlighted. Match saved.",
        "turn_fmt": "Move {t} | {actor} ({col})",
        "ai_thinking": "Searching...",
        "target_time": "Target {sec:.1f}s ({w} threads)",
        "searching": "Thinking {el:.1f}s / {alloc:.1f}s ({w}T)",
        "engine_err": "Engine Error",
        "unknown_err": "Unknown error",
        "swap_dest": "Swapped -> {dest}",
        "swap_plain": "Swapped Sides",
        "swap_note_pvp": "Pie-rule swap applied (Move 1). {actor} to play next.",
        "ai_move_human": "AI Move:",
        "ai_move_online": "AI Play:",
        "wait_human": "Your turn. Click an empty hex.",
        "wait_online": "Enter opponent reply on board.",
        "elapsed_fmt": "{el:.2f}s | {wait}",
        "badge_ponder": "PONDERING",
        "badge_proven": "PROVEN WIN",
        "badge_loss": "PROVEN LOSS",
        "badge_swap": "SWAPPED",
        "badge_pvp": "LOCAL 2P",
        "badge_ready": "11x11",
        "clock_iter_start": "{it:,} visits/mv",
        "clock_fixed_start": "Fixed {sec:.1f}s/mv",
        "clock_v3_start": "Clock {sec:.0f}s",
        "clock_fixed_run": "Used {spent:.1f}s",
        "clock_v3_run": "Clock {rem:.1f}s / {tot:.0f}s",
        "tel_start": "{w}T | {clock}",
        "tel_run": "{iters} (+{reused} reuse) | {clock}",
        "tel_pvp": "Local 2-Player Match | Pie Rule Enabled",
        "undo_done": "Move Undone",
        "undo_note": "Click an empty hex to continue.",
        "saved_note": "Saved: {name}",
        "err_title": "Engine Launch Error",
        "err_body": "Failed to launch hex_search:\n{err}\nRun 'python -m hexai build' first.",
        "illegal_title": "Illegal Move",
        "save_title": "Match Saved",
        "save_body": "Saved to:\n{p0}\n{p1}",
        "footer_hint": "Red: Top-Bottom  |  Blue: Left-Right",
        "footer_hint_tr": "Red: Left-Right  |  Blue: Top-Bottom",
        "swap_indicator_hint": "  |  [S] Swapped Opening",
    },
    "ko": {
        "title": "Hex-Search 2.0 | 순수 CPU 11x11 Hex",
        "brand_sub": "11x11 순수 CPU",
        "waiting": "대국 준비 완료",
        "winrate_label": "AI 예상 승률",
        "winrate_empty": "-",
        "winrate_fmt": "{wr:.1f}%",
        "btn_swap": "Swap",
        "btn_undo": "되돌리기",
        "btn_save": "기보 저장",
        "btn_new": "새 대국 시작",
        "btn_new_pending": "새 대국 시작 (변경 설정 적용)",
        "chk_coords": "좌표",
        "chk_nums": "수순",
        "chk_transpose": "축 반전",
        "chk_ponder": "상대 턴 백그라운드 탐색 (Pondering)",
        "sec_setup": "대국 설정",
        "lbl_mode": "모드",
        "rad_human": "사람 vs AI",
        "rad_pvp": "사람 vs 사람",
        "lbl_preset": "난이도",
        "lbl_side": "AI 진영",
        "rad_first": "AI 선공 (Red)",
        "rad_second": "AI 후공 (Blue)",
        "adv_closed": "+ 세부 설정",
        "adv_open": "- 세부 설정 닫기",
        "lbl_threads": "스레드",
        "lbl_opponent": "상대명",
        "rad_v3": "V3 시계(초)",
        "rad_fixed": "고정(초/수)",
        "lbl_swap": "파이 룰",
        "rad_pieces": "돌 반전",
        "rad_sides": "진영 교대",
        "lbl_history": "수순 기록",
        "moves_count": "{n}수",
        "tag_me": "나",
        "tag_p1": "Red",
        "tag_p2": "Blue",
        "tag_opp": "상대",
        "p1_name": "플레이어 1",
        "p2_name": "플레이어 2",
        "new_game": "첫 수를 두세요",
        "your_turn_human": "당신 차례입니다. 빈 육각 칸을 클릭하세요.",
        "your_turn_pvp": "{actor} ({col}) 차례입니다. 빈 칸을 클릭하세요.",
        "your_turn_online": "보드에서 상대 수를 클릭하세요.",
        "ai_first_think": "첫 수를 계산하고 있습니다...",
        "game_over": "대국 종료 ({n}수)",
        "human_win": "승리했습니다!",
        "ai_win": "Hex-Search 2.0 승리",
        "winner_fmt": "{w} 승리!",
        "win_chain_note": "황금 승리 경로가 표시되었습니다. 기보 저장 완료.",
        "turn_fmt": "{t}수 | {actor} ({col})",
        "ai_thinking": "탐색 중...",
        "target_time": "목표 {sec:.1f}초 ({w}스레드)",
        "searching": "탐색 중 {el:.1f}초 / {alloc:.1f}초 ({w}T)",
        "engine_err": "엔진 오류",
        "unknown_err": "알 수 없는 오류",
        "swap_dest": "스왑 적용 -> {dest}",
        "swap_plain": "진영 스왑 적용",
        "swap_note_pvp": "파이 룰 스왑 적용됨 (1번 칸 유지). {actor} 차례입니다.",
        "ai_move_human": "AI 착수:",
        "ai_move_online": "AI 추천:",
        "wait_human": "당신 차례입니다. 빈 칸을 클릭하세요.",
        "wait_online": "온라인 보드 착수 후 상대 수를 클릭하세요.",
        "elapsed_fmt": "{el:.2f}초 | {wait}",
        "badge_ponder": "PONDERING",
        "badge_proven": "필승 증명",
        "badge_loss": "필패 판정",
        "badge_swap": "SWAP 적용",
        "badge_pvp": "2인 대국",
        "badge_ready": "11x11",
        "clock_iter_start": "수당 {it:,}회 탐색",
        "clock_fixed_start": "고정 {sec:.1f}초/수",
        "clock_v3_start": "V3 시계 {sec:.0f}초",
        "clock_fixed_run": "누적 {spent:.1f}초",
        "clock_v3_run": "시계 {rem:.1f}초 / {tot:.0f}초",
        "tel_start": "{w}스레드 | {clock}",
        "tel_run": "{iters} (+{reused} 재사용) | {clock}",
        "tel_pvp": "로컬 2인 대국 | 파이 룰(Swap) 지원",
        "undo_done": "되돌리기 완료",
        "undo_note": "원하는 빈 칸을 클릭해 이어서 진행하세요.",
        "saved_note": "저장됨: {name}",
        "err_title": "엔진 실행 오류",
        "err_body": "hex_search 실행 실패:\n{err}\n먼저 'python -m hexai build'를 실행하세요.",
        "illegal_title": "불가능한 수",
        "save_title": "기보 저장 완료",
        "save_body": "저장 위치:\n{p0}\n{p1}",
        "footer_hint": "Red 상하 연결  |  Blue 좌우 연결",
        "footer_hint_tr": "Red 좌우 연결  |  Blue 상하 연결",
        "swap_indicator_hint": "  |  [S] 스왑된 첫 수",
    },
}


def _ui_font(lang: str) -> str:
    return "Malgun Gothic" if lang == "ko" else "Segoe UI"


def _load_pil_font(kind: str, px: int):
    candidates = {
        "bold": [
            r"C:\Windows\Fonts\segoeuib.ttf",
            r"C:\Windows\Fonts\malgunbd.ttf",
            r"C:\Windows\Fonts\arialbd.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        ],
        "mono": [
            r"C:\Windows\Fonts\consolab.ttf",
            r"C:\Windows\Fonts\consola.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf",
        ],
        "mono_reg": [
            r"C:\Windows\Fonts\consola.ttf",
            r"C:\Windows\Fonts\consolab.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        ],
    }
    for path in candidates.get(kind, candidates["bold"]):
        if Path(path).is_file():
            try:
                return ImageFont.truetype(path, max(8, int(px)))
            except Exception:
                pass
    return ImageFont.load_default()


class HexBattleGUI:
    def __init__(self, root: tk.Tk, args) -> None:
        self.root = root
        self.args = args
        self.lang = getattr(args, "lang", "en")
        if self.lang not in UI_TEXT:
            self.lang = "en"
        self.size = 11
        self.exe = Path(args.executable or executable_default()).resolve()

        self.root.title(self._t("title"))
        self.root.configure(bg=BG_ROOT)
        scr_w = self.root.winfo_screenwidth()
        scr_h = self.root.winfo_screenheight()
        win_w = min(1360, max(1120, scr_w - 60))
        win_h = min(840, max(720, scr_h - 80))
        self._sidebar_width = 408
        self.root.geometry(f"{win_w}x{win_h}")
        self.root.minsize(1080, 700)

        # Match and engine runtime state
        self.ai_label = "hex-search-v2.0"
        self.engine: NativeProcess | None = None
        self.engine_cmd: list[str] = []
        self.state: BattleReferee | None = None
        self.history: list[dict] = []
        self.ai_spent = 0.0
        self.ai_requests = 0
        self.ai_is_first = str(args.side).lower() in {"first", "red", "black"}
        self.swap_rule = getattr(args, "swap_rule", "swap_pieces")
        self.thinking = False
        self.pondering = False
        self.think_start = 0.0
        self.think_alloc = 0.0
        self.session_token = 0
        self.hover_cell: tuple[int, int] | None = None
        self.saved_for_game = False
        self.last_ai_event: dict | None = None
        self._result_queue: queue.Queue = queue.Queue()
        self._advanced_open = False
        self._settings_dirty = False

        # PIL high-DPI supersampled board cache
        self._board_photo = None
        self._base_layer_key: tuple | None = None
        self._base_layer_img = None
        self._font_cache: dict[tuple[str, int], object] = {}

        default_mode = getattr(args, "mode", "human")
        if default_mode not in {"human", "pvp", "online"}:
            default_mode = "human"
        default_opp = "Human" if (default_mode == "human" and args.opponent in {"Human", "Davis 10"}) else args.opponent
        if default_mode == "human" and args.seconds is not None:
            sec_val = float(args.seconds)
            if sec_val <= 0.6:
                self._preset_key = "beginner"
            elif sec_val <= 2.5:
                self._preset_key = "intermediate"
            else:
                self._preset_key = "strong"
        else:
            self._preset_key = "grandmaster"

        init_preset = dict(DIFFICULTY_PRESETS_SPEC)[self._preset_key]
        self._preset_iterations = int(init_preset["iterations"])
        self._preset_extra_args = list(init_preset["extra_args"])
        self._preset_node_cap = int(init_preset["node_cap"])
        self._preset_memory_mb = int(init_preset["memory_mb"])
        self._using_preset_iters = init_preset["clock_mode"] == "iterations"

        # Tk state variables
        self.var_mode = tk.StringVar(value=default_mode)
        self.var_board_size = tk.StringVar(value="11")
        self.var_preset = tk.StringVar(value=PRESET_LABELS[self.lang][self._preset_key])
        self.var_opponent = tk.StringVar(value=default_opp)
        self.var_side = tk.StringVar(value="first" if self.ai_is_first else "second")
        self.var_swap_rule = tk.StringVar(value=self.swap_rule)
        self.var_clock_mode = tk.StringVar(value="v3" if init_preset["clock_mode"] == "v3" else "fixed")
        self.var_game_seconds = tk.StringVar(value=init_preset["game_seconds"])
        self.var_fixed_seconds = tk.StringVar(value=init_preset["fixed_seconds"])
        self.var_workers = tk.StringVar(value=init_preset["workers"])
        self.var_show_coords = tk.BooleanVar(value=True)
        self.var_show_numbers = tk.BooleanVar(value=True)
        self.var_transpose = tk.BooleanVar(value=False)
        self.var_ponder = tk.BooleanVar(value=bool(init_preset["ponder"]))

        self._preset_buttons: dict[str, tk.Button] = {}
        self._build_ui()
        self.root.protocol("WM_DELETE_WINDOW", self._on_close)
        if not getattr(args, "_preview_no_engine", False):
            self.start_new_game()

    def _is_pvp(self) -> bool:
        return self.var_mode.get() == "pvp"

    def _t(self, key: str, **kwargs) -> str:
        text = UI_TEXT[self.lang].get(key, key)
        return text.format(**kwargs) if kwargs else text

    def _px(self, pixels: int, weight: str = "normal", mono: bool = False) -> tuple:
        fam = "Consolas" if mono else _ui_font(self.lang)
        return (fam, -pixels, weight) if weight != "normal" else (fam, -pixels)

    def _display_actor(self, name: str) -> str:
        if name == self.ai_label:
            return "Hex-Search 2.0"
        if self.lang == "ko" and name == "Human":
            return "플레이어"
        return name

    def _stone_count_and_mapping(self) -> tuple[dict[tuple[int, int], int], tuple[int, int] | None, tuple[int, int] | None, bool]:
        """Compute sequential stone numbers starting at 1 even after a pie-rule swap."""
        move_num: dict[tuple[int, int], int] = {}
        last_pos: tuple[int, int] | None = None
        swapped_pos: tuple[int, int] | None = None
        did_swap = False
        stone_idx = 0
        for ev in self.history:
            mv = tuple(ev["move"])
            if mv == (-1, -1):
                did_swap = True
                if self.swap_rule == "swap_pieces" and last_pos is not None:
                    r0, c0 = last_pos
                    orig_num = move_num.pop((r0, c0), 1)
                    swapped = (c0, r0)
                    move_num[swapped] = orig_num
                    swapped_pos = swapped
                    last_pos = swapped
                elif last_pos is not None:
                    swapped_pos = last_pos
            else:
                stone_idx += 1
                move_num[mv] = stone_idx
                last_pos = mv
        return (move_num, swapped_pos, last_pos, did_swap)

    # UI construction

    def _build_ui(self) -> None:
        style = ttk.Style()
        try:
            style.theme_use("clam")
        except tk.TclError:
            pass
        style.configure(
            "Purple.Horizontal.TProgressbar",
            troughcolor=BG_PILL,
            background=PURPLE_LIGHT,
            borderwidth=0,
            thickness=4,
        )
        style.configure(
            "Dark.Vertical.TScrollbar",
            troughcolor=BG_SURFACE,
            background=BORDER_STRONG,
            darkcolor=BORDER_STRONG,
            lightcolor=BORDER_STRONG,
            bordercolor=BG_SURFACE,
            arrowcolor=INK_MUTED,
            gripcount=0,
            width=10,
        )
        style.map(
            "Dark.Vertical.TScrollbar",
            background=[("active", PURPLE_LIGHT), ("pressed", PURPLE_PRIMARY)],
        )

        # Top editorial dark-purple header bar
        header_wrap = tk.Frame(self.root, bg=BG_HEADER)
        header_wrap.pack(fill=tk.X)

        header = tk.Frame(header_wrap, bg=BG_HEADER, padx=18, pady=9)
        header.pack(fill=tk.X)

        brand_box = tk.Frame(header, bg=BG_HEADER)
        brand_box.pack(side=tk.LEFT)

        tk.Label(
            brand_box,
            text="HEX-SEARCH 2.0",
            bg=BG_HEADER,
            fg=INK_PRIMARY,
            font=("Segoe UI", -18, "bold"),
        ).pack(side=tk.LEFT)

        self.lbl_brand_sub = tk.Label(
            brand_box,
            text=self._t("brand_sub"),
            bg=BG_HEADER_SUB,
            fg=GOLD_BRIGHT,
            font=self._px(11, "bold"),
            padx=9,
            pady=3,
        )
        self.lbl_brand_sub.pack(side=tk.LEFT, padx=(10, 0))

        lang_wrap = tk.Frame(header, bg=BG_HEADER_SUB, padx=2, pady=2)
        lang_wrap.pack(side=tk.RIGHT)

        self.btn_lang_en = tk.Button(
            lang_wrap,
            text="EN",
            command=lambda: self.set_language("en"),
            relief=tk.FLAT,
            bd=0,
            cursor="hand2",
            font=("Segoe UI", -12, "bold"),
            padx=11,
            pady=4,
        )
        self.btn_lang_en.pack(side=tk.LEFT)

        self.btn_lang_ko = tk.Button(
            lang_wrap,
            text="한국어",
            command=lambda: self.set_language("ko"),
            relief=tk.FLAT,
            bd=0,
            cursor="hand2",
            font=("Malgun Gothic", -12, "bold"),
            padx=11,
            pady=4,
        )
        self.btn_lang_ko.pack(side=tk.LEFT)

        # Player matchup pills in header
        matchup_box = tk.Frame(header, bg=BG_HEADER)
        matchup_box.pack(side=tk.RIGHT, padx=(0, 16))

        self.red_pill = tk.Frame(matchup_box, bg=HEX_RED_PILL, padx=10, pady=4, highlightbackground="#75283C", highlightthickness=1)
        self.red_pill.pack(side=tk.LEFT, padx=(0, 8))
        self.red_dot = tk.Canvas(self.red_pill, width=10, height=10, bg=HEX_RED_PILL, highlightthickness=0)
        self.red_dot.create_polygon([5, 0, 9.5, 2.5, 9.5, 7.5, 5, 10, 0.5, 7.5, 0.5, 2.5], fill=HEX_RED_LIGHT, outline=INK_PRIMARY, width=0.8)
        self.red_dot.pack(side=tk.LEFT, padx=(0, 6))
        self.lbl_red_player = tk.Label(self.red_pill, text="RED", bg=HEX_RED_PILL, fg=INK_PRIMARY, font=self._px(12, "bold"))
        self.lbl_red_player.pack(side=tk.LEFT)

        self.blue_pill = tk.Frame(matchup_box, bg=HEX_BLUE_PILL, padx=10, pady=4, highlightbackground="#284F8A", highlightthickness=1)
        self.blue_pill.pack(side=tk.LEFT)
        self.blue_dot = tk.Canvas(self.blue_pill, width=10, height=10, bg=HEX_BLUE_PILL, highlightthickness=0)
        self.blue_dot.create_polygon([5, 0, 9.5, 2.5, 9.5, 7.5, 5, 10, 0.5, 7.5, 0.5, 2.5], fill=HEX_BLUE_LIGHT, outline=INK_PRIMARY, width=0.8)
        self.blue_dot.pack(side=tk.LEFT, padx=(0, 6))
        self.lbl_blue_player = tk.Label(self.blue_pill, text="BLUE", bg=HEX_BLUE_PILL, fg=INK_PRIMARY, font=self._px(12, "bold"))
        self.lbl_blue_player.pack(side=tk.LEFT)

        tk.Frame(header_wrap, bg=PURPLE_BRAND, height=2).pack(fill=tk.X)

        # Main workspace
        main = tk.Frame(self.root, bg=BG_ROOT)
        main.pack(fill=tk.BOTH, expand=True, padx=14, pady=12)

        # Left column: Board stage card
        left = tk.Frame(main, bg=BG_SURFACE, highlightbackground=BORDER_SUBTLE, highlightthickness=1)
        left.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)

        self.canvas = tk.Canvas(left, bg=BG_BOARD, highlightthickness=0, cursor="hand2")
        self.canvas.pack(fill=tk.BOTH, expand=True)
        self.canvas.bind("<Configure>", self._on_canvas_configure)
        self.canvas.bind("<Motion>", self._on_mouse_move)
        self.canvas.bind("<Leave>", self._on_mouse_leave)
        self.canvas.bind("<Button-1>", self._on_canvas_click)

        board_foot = tk.Frame(left, bg=BG_SURFACE, padx=14, pady=8)
        board_foot.pack(fill=tk.X)
        tk.Frame(left, bg=BORDER_SUBTLE, height=1).pack(fill=tk.X, before=board_foot)

        self.lbl_footer_hint = tk.Label(
            board_foot,
            text=self._t("footer_hint"),
            bg=BG_SURFACE,
            fg=INK_MUTED,
            font=self._px(12),
            anchor="w",
        )
        self.lbl_footer_hint.pack(side=tk.LEFT)

        view_bar = tk.Frame(board_foot, bg=BG_SURFACE)
        view_bar.pack(side=tk.RIGHT)

        self.btn_toggle_coords = tk.Button(
            view_bar, text=self._t("chk_coords"), command=self._toggle_coords,
            relief=tk.FLAT, bd=0, cursor="hand2", font=self._px(12, "bold"), padx=10, pady=4,
        )
        self.btn_toggle_coords.pack(side=tk.LEFT, padx=(0, 6))

        self.btn_toggle_nums = tk.Button(
            view_bar, text=self._t("chk_nums"), command=self._toggle_nums,
            relief=tk.FLAT, bd=0, cursor="hand2", font=self._px(12, "bold"), padx=10, pady=4,
        )
        self.btn_toggle_nums.pack(side=tk.LEFT, padx=(0, 6))

        self.btn_toggle_transpose = tk.Button(
            view_bar, text=self._t("chk_transpose"), command=self._toggle_transpose,
            relief=tk.FLAT, bd=0, cursor="hand2", font=self._px(12, "bold"), padx=10, pady=4,
        )
        self.btn_toggle_transpose.pack(side=tk.LEFT)

        # Right sidebar
        right = tk.Frame(main, bg=BG_ROOT, width=self._sidebar_width)
        right.pack(side=tk.RIGHT, fill=tk.Y, padx=(14, 0))
        right.pack_propagate(False)

        # Card 1: Status & Evaluation
        status_card = tk.Frame(right, bg=BG_SURFACE, highlightbackground=BORDER_SUBTLE, highlightthickness=1)
        status_card.pack(fill=tk.X, pady=(0, 9))
        tk.Frame(status_card, bg=PURPLE_PRIMARY, height=3).pack(fill=tk.X)

        st_body = tk.Frame(status_card, bg=BG_SURFACE, padx=14, pady=11)
        st_body.pack(fill=tk.X)

        st_top = tk.Frame(st_body, bg=BG_SURFACE)
        st_top.pack(fill=tk.X)

        self.lbl_turn_banner = tk.Label(
            st_top, text="Move 1", bg=BG_SURFACE, fg=INK_MUTED, font=self._px(13, "bold"), anchor="w",
        )
        self.lbl_turn_banner.pack(side=tk.LEFT)

        badge_box = tk.Frame(st_top, bg=BG_SURFACE)
        badge_box.pack(side=tk.RIGHT)

        self.lbl_swap_badge = tk.Label(
            badge_box, text=self._t("badge_swap"), bg=GOLD_SOFT, fg=GOLD_TEXT,
            font=self._px(11, "bold"), padx=7, pady=2,
        )
        self.lbl_state_badge = tk.Label(
            badge_box, text=self._t("badge_ready"), bg=PURPLE_SOFT, fg=PURPLE_LIGHT,
            font=self._px(11, "bold"), padx=8, pady=2,
        )
        self.lbl_state_badge.pack(side=tk.RIGHT)

        self.lbl_ai_move = tk.Label(
            st_body, text=self._t("waiting"), bg=BG_SURFACE, fg=INK_PRIMARY,
            font=self._px(21, "bold"), anchor="w", pady=3,
        )
        self.lbl_ai_move.pack(fill=tk.X)

        self.lbl_think_status = tk.Label(
            st_body, text="", bg=BG_SURFACE, fg=INK_MUTED, font=self._px(12), anchor="w",
            wraplength=self._sidebar_width - 34, justify="left",
        )
        self.lbl_think_status.pack(fill=tk.X)

        self.prog_wrap = tk.Frame(st_body, bg=BG_SURFACE)
        self.progress = ttk.Progressbar(
            self.prog_wrap, mode="determinate", maximum=100, style="Purple.Horizontal.TProgressbar",
        )
        self.progress.pack(fill=tk.X)

        self.eval_section = tk.Frame(st_body, bg=BG_SURFACE)
        self.eval_section.pack(fill=tk.X, pady=(9, 0))

        wr_row = tk.Frame(self.eval_section, bg=BG_SURFACE)
        wr_row.pack(fill=tk.X)
        self.lbl_wr_caption = tk.Label(
            wr_row, text=self._t("winrate_label"), bg=BG_SURFACE, fg=INK_MUTED, font=self._px(12, "bold"),
        )
        self.lbl_wr_caption.pack(side=tk.LEFT)
        self.lbl_winrate = tk.Label(
            wr_row, text=self._t("winrate_empty"), bg=BG_SURFACE, fg=PURPLE_LIGHT,
            font=self._px(14, "bold", mono=True),
        )
        self.lbl_winrate.pack(side=tk.RIGHT)

        self.wr_canvas = tk.Canvas(self.eval_section, height=8, bg=BG_PILL, highlightthickness=0)
        self.wr_canvas.pack(fill=tk.X, pady=(4, 7))
        self.wr_canvas.bind("<Configure>", lambda _e: self._draw_winrate_bar(self._current_wr()))

        self.lbl_tel_detail = tk.Label(
            st_body, text="", bg=BG_TINT, fg=INK_MUTED, font=self._px(11, mono=True),
            anchor="w", padx=9, pady=5, highlightbackground=BORDER_SUBTLE, highlightthickness=1,
        )
        self.lbl_tel_detail.pack(fill=tk.X, pady=(6, 0))

        # Card 2: Action Controls
        act_card = tk.Frame(right, bg=BG_ROOT)
        act_card.pack(fill=tk.X, pady=(0, 9))

        self.btn_new = tk.Button(
            act_card, text=self._t("btn_new"), command=self.start_new_game,
            bg=PURPLE_PRIMARY, fg="#FFFFFF", activebackground=PURPLE_DARK, activeforeground="#FFFFFF",
            relief=tk.FLAT, bd=0, cursor="hand2", font=self._px(14, "bold"), pady=8,
        )
        self.btn_new.pack(fill=tk.X, pady=(0, 6))

        sub_acts = tk.Frame(act_card, bg=BG_ROOT)
        sub_acts.pack(fill=tk.X)

        self.btn_undo = tk.Button(
            sub_acts, text=self._t("btn_undo"), command=self._on_undo_click,
            bg=BG_SURFACE, fg=INK_PRIMARY, activebackground=BG_PILL_HOVER, activeforeground=INK_PRIMARY,
            disabledforeground=INK_FAINT, relief=tk.FLAT, bd=0, cursor="hand2",
            highlightbackground=BORDER_SUBTLE, highlightthickness=1, font=self._px(12, "bold"), pady=6,
        )
        self.btn_undo.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=(0, 4))

        self.btn_swap = tk.Button(
            sub_acts, text=self._t("btn_swap"), command=self._on_swap_click,
            bg=BG_SURFACE, fg=GOLD_BRIGHT, activebackground=BG_PILL_HOVER, activeforeground=GOLD_BRIGHT,
            disabledforeground=INK_FAINT, relief=tk.FLAT, bd=0, cursor="hand2",
            highlightbackground=BORDER_SUBTLE, highlightthickness=1, font=self._px(12, "bold"), pady=6,
            state=tk.DISABLED,
        )
        self.btn_swap.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=4)

        self.btn_save = tk.Button(
            sub_acts, text=self._t("btn_save"), command=self._on_manual_save,
            bg=BG_SURFACE, fg=PURPLE_LIGHT, activebackground=BG_PILL_HOVER, activeforeground=INK_PRIMARY,
            relief=tk.FLAT, bd=0, cursor="hand2",
            highlightbackground=BORDER_SUBTLE, highlightthickness=1, font=self._px(12, "bold"), pady=6,
        )
        self.btn_save.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=(4, 0))

        # Card 3: Match Setup
        setup_card = tk.Frame(right, bg=BG_SURFACE, highlightbackground=BORDER_SUBTLE, highlightthickness=1)
        setup_card.pack(fill=tk.X, pady=(0, 9))

        setup_body = tk.Frame(setup_card, bg=BG_SURFACE, padx=14, pady=10)
        setup_body.pack(fill=tk.X)

        setup_top = tk.Frame(setup_body, bg=BG_SURFACE)
        setup_top.pack(fill=tk.X, pady=(0, 8))
        self.lbl_setup_hdr = tk.Label(
            setup_top, text=self._t("sec_setup"), bg=BG_SURFACE, fg=INK_PRIMARY,
            font=self._px(13, "bold"), anchor="w",
        )
        self.lbl_setup_hdr.pack(side=tk.LEFT)
        self.btn_adv_toggle = tk.Button(
            setup_top,
            text=self._t("adv_closed"),
            command=self._toggle_advanced,
            bg=BG_SURFACE,
            fg=PURPLE_LIGHT,
            activebackground=BG_PILL,
            activeforeground=INK_PRIMARY,
            relief=tk.FLAT,
            bd=0,
            cursor="hand2",
            font=self._px(11, "bold"),
            padx=4,
            pady=1,
        )
        self.btn_adv_toggle.pack(side=tk.RIGHT)

        # Mode segmented toggle: Human vs AI | Human vs Human
        mode_row = tk.Frame(setup_body, bg=BG_SURFACE)
        mode_row.pack(fill=tk.X, pady=(0, 4))
        self.lbl_mode = tk.Label(mode_row, text=self._t("lbl_mode"), bg=BG_SURFACE, fg=INK_MUTED, font=self._px(12, "bold"), width=7, anchor="w")
        self.lbl_mode.pack(side=tk.LEFT)
        mode_seg = tk.Frame(mode_row, bg=BG_PILL, padx=2, pady=2)
        mode_seg.pack(side=tk.LEFT, fill=tk.X, expand=True)

        self.btn_mode_human = tk.Button(
            mode_seg, text=self._t("rad_human"), command=lambda: self._select_mode("human"),
            relief=tk.FLAT, bd=0, cursor="hand2", font=self._px(12, "bold"), pady=5,
        )
        self.btn_mode_human.pack(side=tk.LEFT, fill=tk.X, expand=True)
        self.btn_mode_pvp = tk.Button(
            mode_seg, text=self._t("rad_pvp"), command=lambda: self._select_mode("pvp"),
            relief=tk.FLAT, bd=0, cursor="hand2", font=self._px(12, "bold"), pady=5,
        )
        self.btn_mode_pvp.pack(side=tk.LEFT, fill=tk.X, expand=True)

        # AI-only options container (hidden automatically in Human vs Human)
        self.ai_opts_frame = tk.Frame(setup_body, bg=BG_SURFACE)

        side_row = tk.Frame(self.ai_opts_frame, bg=BG_SURFACE)
        side_row.pack(fill=tk.X, pady=(4, 7))
        self.lbl_side = tk.Label(side_row, text=self._t("lbl_side"), bg=BG_SURFACE, fg=INK_MUTED, font=self._px(12, "bold"), width=7, anchor="w")
        self.lbl_side.pack(side=tk.LEFT)
        side_seg = tk.Frame(side_row, bg=BG_PILL, padx=2, pady=2)
        side_seg.pack(side=tk.LEFT, fill=tk.X, expand=True)

        self.btn_side_first = tk.Button(
            side_seg, text=self._t("rad_first"), command=lambda: self._select_side("first"),
            relief=tk.FLAT, bd=0, cursor="hand2", font=self._px(12, "bold"), pady=4,
        )
        self.btn_side_first.pack(side=tk.LEFT, fill=tk.X, expand=True)
        self.btn_side_second = tk.Button(
            side_seg, text=self._t("rad_second"), command=lambda: self._select_side("second"),
            relief=tk.FLAT, bd=0, cursor="hand2", font=self._px(12, "bold"), pady=4,
        )
        self.btn_side_second.pack(side=tk.LEFT, fill=tk.X, expand=True)

        preset_hdr = tk.Frame(self.ai_opts_frame, bg=BG_SURFACE)
        preset_hdr.pack(fill=tk.X, pady=(0, 4))
        self.lbl_preset = tk.Label(preset_hdr, text=self._t("lbl_preset"), bg=BG_SURFACE, fg=INK_MUTED, font=self._px(12, "bold"))
        self.lbl_preset.pack(side=tk.LEFT)
        self.lbl_preset_hint = tk.Label(
            preset_hdr, text=PRESET_HINTS[self.lang][self._preset_key],
            bg=BG_SURFACE, fg=INK_FAINT, font=self._px(11),
        )
        self.lbl_preset_hint.pack(side=tk.RIGHT)

        preset_row = tk.Frame(self.ai_opts_frame, bg=BG_SURFACE)
        preset_row.pack(fill=tk.X)
        for idx, (pkey, _) in enumerate(DIFFICULTY_PRESETS_SPEC):
            btn = tk.Button(
                preset_row,
                text=PRESET_LABELS[self.lang][pkey],
                command=lambda k=pkey: self._select_preset_key(k),
                relief=tk.FLAT,
                bd=0,
                cursor="hand2",
                font=self._px(12, "bold"),
                pady=5,
                highlightthickness=1,
            )
            btn.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=(0 if idx == 0 else 4, 0))
            self._preset_buttons[pkey] = btn

        # Collapsible Advanced Drawer
        self.adv_frame = tk.Frame(setup_body, bg=BG_TINT, padx=10, pady=8, highlightbackground=BORDER_SUBTLE, highlightthickness=1)

        self.adv_ai_rows = tk.Frame(self.adv_frame, bg=BG_TINT)
        self.adv_ai_rows.pack(fill=tk.X)

        adv_r1 = tk.Frame(self.adv_ai_rows, bg=BG_TINT)
        adv_r1.pack(fill=tk.X, pady=2)
        self.lbl_opponent = tk.Label(adv_r1, text=self._t("lbl_opponent"), bg=BG_TINT, fg=INK_MUTED, font=self._px(11), width=8, anchor="w")
        self.lbl_opponent.pack(side=tk.LEFT)
        tk.Entry(
            adv_r1, textvariable=self.var_opponent, bg=BG_SURFACE, fg=INK_PRIMARY,
            insertbackground=PURPLE_LIGHT, relief=tk.FLAT,
            highlightbackground=BORDER_STRONG, highlightthickness=1, font=self._px(11),
        ).pack(side=tk.LEFT, fill=tk.X, expand=True, padx=(0, 8))
        self.lbl_threads = tk.Label(adv_r1, text=self._t("lbl_threads"), bg=BG_TINT, fg=INK_MUTED, font=self._px(11))
        self.lbl_threads.pack(side=tk.LEFT, padx=(0, 4))
        tk.Entry(
            adv_r1, textvariable=self.var_workers, bg=BG_SURFACE, fg=INK_PRIMARY,
            insertbackground=PURPLE_LIGHT, relief=tk.FLAT, width=4,
            highlightbackground=BORDER_STRONG, highlightthickness=1, font=self._px(11, mono=True),
        ).pack(side=tk.LEFT)

        adv_r2 = tk.Frame(self.adv_ai_rows, bg=BG_TINT)
        adv_r2.pack(fill=tk.X, pady=3)
        self.rad_v3 = tk.Radiobutton(
            adv_r2, text=self._t("rad_v3"), variable=self.var_clock_mode, value="v3",
            command=self._on_manual_clock_edit,
            bg=BG_TINT, fg=INK_PRIMARY, selectcolor=BG_SURFACE, activebackground=BG_TINT, activeforeground=INK_PRIMARY, font=self._px(11),
        )
        self.rad_v3.pack(side=tk.LEFT)
        tk.Entry(
            adv_r2, textvariable=self.var_game_seconds, bg=BG_SURFACE, fg=INK_PRIMARY,
            insertbackground=PURPLE_LIGHT, relief=tk.FLAT, width=5,
            highlightbackground=BORDER_STRONG, highlightthickness=1, font=self._px(11, mono=True),
        ).pack(side=tk.LEFT, padx=(2, 10))
        self.rad_fixed = tk.Radiobutton(
            adv_r2, text=self._t("rad_fixed"), variable=self.var_clock_mode, value="fixed",
            command=self._on_manual_clock_edit,
            bg=BG_TINT, fg=INK_PRIMARY, selectcolor=BG_SURFACE, activebackground=BG_TINT, activeforeground=INK_PRIMARY, font=self._px(11),
        )
        self.rad_fixed.pack(side=tk.LEFT)
        tk.Entry(
            adv_r2, textvariable=self.var_fixed_seconds, bg=BG_SURFACE, fg=INK_PRIMARY,
            insertbackground=PURPLE_LIGHT, relief=tk.FLAT, width=4,
            highlightbackground=BORDER_STRONG, highlightthickness=1, font=self._px(11, mono=True),
        ).pack(side=tk.LEFT, padx=(2, 0))

        self.chk_ponder = tk.Checkbutton(
            self.adv_ai_rows, text=self._t("chk_ponder"), variable=self.var_ponder,
            command=self._on_ponder_toggle, bg=BG_TINT, fg=PURPLE_LIGHT, selectcolor=BG_SURFACE,
            activebackground=BG_TINT, activeforeground=PURPLE_LIGHT, font=self._px(11, "bold"), anchor="w",
        )
        self.chk_ponder.pack(fill=tk.X, pady=(2, 3))

        adv_r3 = tk.Frame(self.adv_frame, bg=BG_TINT)
        adv_r3.pack(fill=tk.X, pady=2)
        self.lbl_swap = tk.Label(adv_r3, text=self._t("lbl_swap"), bg=BG_TINT, fg=INK_MUTED, font=self._px(11), width=8, anchor="w")
        self.lbl_swap.pack(side=tk.LEFT)
        self.rad_pieces = tk.Radiobutton(
            adv_r3, text=self._t("rad_pieces"), variable=self.var_swap_rule, value="swap_pieces",
            bg=BG_TINT, fg=INK_PRIMARY, selectcolor=BG_SURFACE, activebackground=BG_TINT, activeforeground=INK_PRIMARY, font=self._px(11),
        )
        self.rad_pieces.pack(side=tk.LEFT)
        self.rad_sides = tk.Radiobutton(
            adv_r3, text=self._t("rad_sides"), variable=self.var_swap_rule, value="swap_sides",
            bg=BG_TINT, fg=INK_PRIMARY, selectcolor=BG_SURFACE, activebackground=BG_TINT, activeforeground=INK_PRIMARY, font=self._px(11),
        )
        self.rad_sides.pack(side=tk.LEFT, padx=(8, 0))

        # Card 4: Move History
        hist_card = tk.Frame(right, bg=BG_SURFACE, highlightbackground=BORDER_SUBTLE, highlightthickness=1)
        hist_card.pack(fill=tk.BOTH, expand=True)

        hist_hdr = tk.Frame(hist_card, bg=BG_SURFACE, padx=14, pady=8)
        hist_hdr.pack(fill=tk.X)
        self.lbl_history = tk.Label(hist_hdr, text=self._t("lbl_history"), bg=BG_SURFACE, fg=INK_PRIMARY, font=self._px(13, "bold"))
        self.lbl_history.pack(side=tk.LEFT)
        self.lbl_hist_count = tk.Label(
            hist_hdr, text=self._t("moves_count", n=0), bg=BG_PILL, fg=PURPLE_LIGHT,
            font=self._px(11, "bold", mono=True), padx=8, pady=2,
        )
        self.lbl_hist_count.pack(side=tk.RIGHT)

        tk.Frame(hist_card, bg=BORDER_SUBTLE, height=1).pack(fill=tk.X)

        hist_body = tk.Frame(hist_card, bg=BG_SURFACE, padx=6, pady=5)
        hist_body.pack(fill=tk.BOTH, expand=True)

        self.hist_list = tk.Listbox(
            hist_body,
            bg=BG_SURFACE,
            fg=INK_PRIMARY,
            selectbackground=PURPLE_SOFT,
            selectforeground=INK_PRIMARY,
            relief=tk.FLAT,
            highlightthickness=0,
            font=self._px(12, mono=True),
            activestyle="none",
        )
        sb = ttk.Scrollbar(hist_body, orient=tk.VERTICAL, command=self.hist_list.yview, style="Dark.Vertical.TScrollbar")
        self.hist_list.configure(yscrollcommand=sb.set)
        self.hist_list.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        sb.pack(side=tk.RIGHT, fill=tk.Y)

        self._sync_mode_visibility()
        self._style_interactive_pills()

    # Dynamic visibility & pill styling

    def _sync_mode_visibility(self) -> None:
        is_pvp = self._is_pvp()
        if is_pvp:
            if self.ai_opts_frame.winfo_ismapped():
                self.ai_opts_frame.pack_forget()
            if self.eval_section.winfo_ismapped():
                self.eval_section.pack_forget()
            if self.adv_ai_rows.winfo_ismapped():
                self.adv_ai_rows.pack_forget()
        else:
            if not self.ai_opts_frame.winfo_ismapped():
                if self._advanced_open and self.adv_frame.winfo_ismapped():
                    self.ai_opts_frame.pack(fill=tk.X, before=self.adv_frame)
                else:
                    self.ai_opts_frame.pack(fill=tk.X)
            if not self.eval_section.winfo_ismapped():
                self.eval_section.pack(fill=tk.X, pady=(9, 0), before=self.lbl_tel_detail)
            if not self.adv_ai_rows.winfo_ismapped():
                self.adv_ai_rows.pack(fill=tk.X, side=tk.TOP)

    def _mark_settings_dirty(self, dirty: bool) -> None:
        self._settings_dirty = dirty
        if dirty:
            self.btn_new.configure(text=self._t("btn_new_pending"), bg=GOLD_ACCENT, fg="#160F20", activebackground=GOLD_BRIGHT)
        else:
            self.btn_new.configure(text=self._t("btn_new"), bg=PURPLE_PRIMARY, fg="#FFFFFF", activebackground=PURPLE_DARK)

    def _style_interactive_pills(self) -> None:
        self.btn_lang_en.configure(
            bg=GOLD_BRIGHT if self.lang == "en" else BG_HEADER_SUB,
            fg="#181024" if self.lang == "en" else "#CFC2E3",
            activebackground=GOLD_BRIGHT,
            activeforeground="#181024",
        )
        self.btn_lang_ko.configure(
            bg=GOLD_BRIGHT if self.lang == "ko" else BG_HEADER_SUB,
            fg="#181024" if self.lang == "ko" else "#CFC2E3",
            activebackground=GOLD_BRIGHT,
            activeforeground="#181024",
        )

        for btn, active in (
            (self.btn_toggle_coords, self.var_show_coords.get()),
            (self.btn_toggle_nums, self.var_show_numbers.get()),
            (self.btn_toggle_transpose, self.var_transpose.get()),
        ):
            btn.configure(
                bg=PURPLE_SOFT if active else BG_TINT,
                fg=PURPLE_LIGHT if active else INK_MUTED,
                activebackground=BG_PILL_HOVER,
                activeforeground=INK_PRIMARY,
                highlightbackground=PURPLE_PRIMARY if active else BORDER_SUBTLE,
                highlightthickness=1,
            )

        is_pvp = self._is_pvp()
        self.btn_mode_human.configure(
            bg=PURPLE_PRIMARY if not is_pvp else BG_PILL,
            fg="#FFFFFF" if not is_pvp else INK_MUTED,
            activebackground=PURPLE_DARK if not is_pvp else BG_PILL_HOVER,
            activeforeground="#FFFFFF" if not is_pvp else INK_PRIMARY,
        )
        self.btn_mode_pvp.configure(
            bg=PURPLE_PRIMARY if is_pvp else BG_PILL,
            fg="#FFFFFF" if is_pvp else INK_MUTED,
            activebackground=PURPLE_DARK if is_pvp else BG_PILL_HOVER,
            activeforeground="#FFFFFF" if is_pvp else INK_PRIMARY,
        )

        is_first = self.var_side.get() == "first"
        self.btn_side_first.configure(
            bg=HEX_RED if is_first else BG_PILL,
            fg="#FFFFFF" if is_first else INK_MUTED,
            activebackground=HEX_RED_DARK if is_first else BG_PILL_HOVER,
            activeforeground="#FFFFFF" if is_first else INK_PRIMARY,
        )
        self.btn_side_second.configure(
            bg=HEX_BLUE if not is_first else BG_PILL,
            fg="#FFFFFF" if not is_first else INK_MUTED,
            activebackground=HEX_BLUE_DARK if not is_first else BG_PILL_HOVER,
            activeforeground="#FFFFFF" if not is_first else INK_PRIMARY,
        )

        for pkey, btn in self._preset_buttons.items():
            active = pkey == self._preset_key
            btn.configure(
                bg="#4B2276" if active else BG_TINT,
                fg="#FFFFFF" if active else INK_MUTED,
                activebackground=BG_PILL_HOVER,
                activeforeground="#FFFFFF",
                highlightbackground=PURPLE_LIGHT if active else BORDER_SUBTLE,
            )

    def _toggle_advanced(self) -> None:
        self._advanced_open = not self._advanced_open
        if self._advanced_open:
            self.adv_frame.pack(fill=tk.X, pady=(8, 0))
            self.btn_adv_toggle.configure(text=self._t("adv_open"))
        else:
            self.adv_frame.pack_forget()
            self.btn_adv_toggle.configure(text=self._t("adv_closed"))

    def _toggle_coords(self) -> None:
        self.var_show_coords.set(not self.var_show_coords.get())
        self._base_layer_key = None
        self._style_interactive_pills()
        self.redraw_board()

    def _toggle_nums(self) -> None:
        self.var_show_numbers.set(not self.var_show_numbers.get())
        self._style_interactive_pills()
        self.redraw_board()

    def _toggle_transpose(self) -> None:
        self.var_transpose.set(not self.var_transpose.get())
        self._base_layer_key = None
        self._style_interactive_pills()
        self._refresh_ui_state()
        self.redraw_board()

    def _on_manual_clock_edit(self) -> None:
        self._using_preset_iters = False
        self._preset_extra_args = []
        if self.history:
            self._mark_settings_dirty(True)

    def _select_mode(self, mode: str) -> None:
        if self.var_mode.get() == mode:
            return
        self.var_mode.set(mode)
        self._on_mode_change()
        self._sync_mode_visibility()
        self._style_interactive_pills()
        if not getattr(self.args, "_preview_no_engine", False):
            self.start_new_game()

    def _select_side(self, side: str) -> None:
        if self.var_side.get() == side:
            return
        self.var_side.set(side)
        self._style_interactive_pills()
        if not getattr(self.args, "_preview_no_engine", False):
            if not self.history:
                self.start_new_game()
            else:
                self._mark_settings_dirty(True)

    def _select_preset_key(self, key: str) -> None:
        self._preset_key = key
        label = PRESET_LABELS[self.lang][key]
        self.var_preset.set(label)
        self.lbl_preset_hint.configure(text=PRESET_HINTS[self.lang][key])
        preset = dict(DIFFICULTY_PRESETS_SPEC).get(key)
        if preset:
            self._using_preset_iters = preset["clock_mode"] == "iterations"
            self._preset_iterations = int(preset["iterations"])
            self._preset_extra_args = list(preset["extra_args"])
            self._preset_node_cap = int(preset["node_cap"])
            self._preset_memory_mb = int(preset["memory_mb"])
            self.var_clock_mode.set("v3" if preset["clock_mode"] == "v3" else "fixed")
            self.var_fixed_seconds.set(preset["fixed_seconds"])
            self.var_game_seconds.set(preset["game_seconds"])
            self.var_workers.set(preset["workers"])
            self.var_ponder.set(bool(preset["ponder"]))
        self._style_interactive_pills()
        if not getattr(self.args, "_preview_no_engine", False):
            if not self.history:
                self.start_new_game()
            else:
                self._mark_settings_dirty(True)

    def set_language(self, lang: str) -> None:
        if lang not in UI_TEXT or lang == self.lang:
            return
        self.lang = lang
        self.root.title(self._t("title"))
        self.lbl_brand_sub.configure(text=self._t("brand_sub"), font=self._px(11, "bold"))
        self.btn_swap.configure(text=self._t("btn_swap"), font=self._px(12, "bold"))
        self.btn_undo.configure(text=self._t("btn_undo"), font=self._px(12, "bold"))
        self.btn_save.configure(text=self._t("btn_save"), font=self._px(12, "bold"))
        self._mark_settings_dirty(self._settings_dirty)
        self.btn_new.configure(font=self._px(14, "bold"))
        self.btn_toggle_coords.configure(text=self._t("chk_coords"), font=self._px(12, "bold"))
        self.btn_toggle_nums.configure(text=self._t("chk_nums"), font=self._px(12, "bold"))
        self.btn_toggle_transpose.configure(text=self._t("chk_transpose"), font=self._px(12, "bold"))
        self.chk_ponder.configure(text=self._t("chk_ponder"), font=self._px(11, "bold"))
        self.lbl_wr_caption.configure(text=self._t("winrate_label"), font=self._px(12, "bold"))
        self.lbl_setup_hdr.configure(text=self._t("sec_setup"), font=self._px(13, "bold"))
        self.lbl_mode.configure(text=self._t("lbl_mode"), font=self._px(12, "bold"))
        self.btn_mode_human.configure(text=self._t("rad_human"), font=self._px(12, "bold"))
        self.btn_mode_pvp.configure(text=self._t("rad_pvp"), font=self._px(12, "bold"))
        self.lbl_preset.configure(text=self._t("lbl_preset"), font=self._px(12, "bold"))
        self.lbl_preset_hint.configure(text=PRESET_HINTS[lang][self._preset_key], font=self._px(11))
        for pkey, btn in self._preset_buttons.items():
            btn.configure(text=PRESET_LABELS[lang][pkey], font=self._px(12, "bold"))
        self.var_preset.set(PRESET_LABELS[lang][self._preset_key])
        self.lbl_side.configure(text=self._t("lbl_side"), font=self._px(12, "bold"))
        self.btn_side_first.configure(text=self._t("rad_first"), font=self._px(12, "bold"))
        self.btn_side_second.configure(text=self._t("rad_second"), font=self._px(12, "bold"))
        self.btn_adv_toggle.configure(
            text=self._t("adv_open") if self._advanced_open else self._t("adv_closed"),
            font=self._px(11, "bold"),
        )
        self.lbl_threads.configure(text=self._t("lbl_threads"), font=self._px(11))
        self.lbl_opponent.configure(text=self._t("lbl_opponent"), font=self._px(11))
        self.rad_v3.configure(text=self._t("rad_v3"), font=self._px(11))
        self.rad_fixed.configure(text=self._t("rad_fixed"), font=self._px(11))
        self.lbl_swap.configure(text=self._t("lbl_swap"), font=self._px(11))
        self.rad_pieces.configure(text=self._t("rad_pieces"), font=self._px(11))
        self.rad_sides.configure(text=self._t("rad_sides"), font=self._px(11))
        self.lbl_history.configure(text=self._t("lbl_history"), font=self._px(13, "bold"))
        self.lbl_swap_badge.configure(text=self._t("badge_swap"), font=self._px(11, "bold"))
        self._style_interactive_pills()
        self._refresh_telemetry_labels()
        self._rebuild_history_listbox()
        self._refresh_ui_state()

    def _current_wr(self) -> float | None:
        if self.last_ai_event is None:
            return None
        solver_st = str(self.last_ai_event.get("solver_status", "none")).lower()
        if "win" in solver_st:
            return 100.0
        if "loss" in solver_st:
            return 0.0
        return float(self.last_ai_event.get("winrate_pct", 50.0))

    def _set_progress_visible(self, show: bool) -> None:
        if show:
            if not self.prog_wrap.winfo_ismapped():
                self.prog_wrap.pack(fill=tk.X, pady=(6, 0), after=self.lbl_think_status)
        else:
            if self.prog_wrap.winfo_ismapped():
                self.prog_wrap.pack_forget()

    def _refresh_telemetry_labels(self) -> None:
        if self._is_pvp():
            self.lbl_tel_detail.configure(text=self._t("tel_pvp"))
            self.lbl_state_badge.configure(text=self._t("badge_pvp"), bg=PURPLE_SOFT, fg=PURPLE_LIGHT)
            if self.state is not None and self.state.winner is None:
                col_name = "RED" if self.state.colour == Colour.RED else "BLUE"
                actor = self._display_actor(self.state.actor)
                if not self.history:
                    self.lbl_ai_move.configure(text=self._t("new_game"), fg=INK_PRIMARY)
                    self.lbl_think_status.configure(text=self._t("your_turn_pvp", actor=actor, col=col_name))
                else:
                    last_ev = self.history[-1]
                    if tuple(last_ev["move"]) == (-1, -1):
                        if self.swap_rule == "swap_pieces" and self.state.swapped_stone is not None:
                            dest = format_algebraic(self.state.swapped_stone).upper()
                            self.lbl_ai_move.configure(text=self._t("swap_dest", dest=dest), fg=GOLD_BRIGHT)
                        else:
                            self.lbl_ai_move.configure(text=self._t("swap_plain"), fg=GOLD_BRIGHT)
                        self.lbl_think_status.configure(text=self._t("swap_note_pvp", actor=actor))
                    else:
                        prev_col = HEX_RED_AXIS if last_ev["colour"] == "R" else HEX_BLUE_AXIS
                        self.lbl_ai_move.configure(text=f"{last_ev['colour']}: {last_ev['algebraic'].upper()}", fg=prev_col)
                        self.lbl_think_status.configure(text=self._t("your_turn_pvp", actor=actor, col=col_name))
            return

        ev = self.last_ai_event
        if ev is None:
            self.lbl_winrate.configure(text=self._t("winrate_empty"), fg=INK_MUTED)
            self._draw_winrate_bar(None)
            if getattr(self, "use_fixed_iters", False):
                clock_desc = self._t("clock_iter_start", it=getattr(self, "fixed_iters", 2500))
            elif getattr(self, "use_fixed_seconds", False):
                clock_desc = self._t("clock_fixed_start", sec=getattr(self, "fixed_seconds", 1.5))
            else:
                clock_desc = self._t("clock_v3_start", sec=getattr(self, "game_seconds", 300.0))
            self.lbl_tel_detail.configure(
                text=self._t("tel_start", w=getattr(self, "workers", 2), clock=clock_desc)
            )
            self.lbl_state_badge.configure(text=self._t("badge_ready"), bg=PURPLE_SOFT, fg=PURPLE_LIGHT)
            if self.state is not None and self.state.winner is None and not self.history:
                is_online = self.var_mode.get() == "online"
                self.lbl_ai_move.configure(text=self._t("new_game"), fg=INK_PRIMARY)
                if not self.ai_is_first:
                    self.lbl_think_status.configure(
                        text=self._t("your_turn_online") if is_online else self._t("your_turn_human")
                    )
                else:
                    self.lbl_think_status.configure(text=self._t("ai_first_think"))
            return

        wr = self._current_wr()
        if wr is None:
            wr = 50.0
        iters = int(ev.get("iterations", 0))
        reused_v = int(ev.get("reused_visits", 0))
        solver_st = str(ev.get("solver_status", "none"))
        elapsed = float(ev.get("response_seconds", 0.0))
        move = tuple(ev["move"])
        alg = ev["algebraic"]

        wr_col = GREEN_WIN if wr >= 60.0 else (PURPLE_LIGHT if wr >= 45.0 else HEX_RED_AXIS)
        self.lbl_winrate.configure(text=self._t("winrate_fmt", wr=wr), fg=wr_col)
        self._draw_winrate_bar(wr)

        rem = max(0.0, getattr(self, "game_seconds", 300.0) - self.ai_spent)
        clock_str = (
            self._t("clock_fixed_run", spent=self.ai_spent)
            if (getattr(self, "use_fixed_seconds", False) or getattr(self, "use_fixed_iters", False))
            else self._t("clock_v3_run", rem=rem, tot=getattr(self, "game_seconds", 300.0))
        )
        disp_iters = iters if iters > 0 else sum(int(e.get("iterations", 0)) for e in self.history if e.get("actor") == self.ai_label)
        disp_reused = reused_v if iters > 0 else sum(int(e.get("reused_visits", 0)) for e in self.history if e.get("actor") == self.ai_label)
        self.lbl_tel_detail.configure(
            text=self._t("tel_run", iters=_fmt_compact(disp_iters), reused=_fmt_compact(disp_reused), clock=clock_str)
        )

        s_low = solver_st.lower()
        if "win" in s_low:
            self.lbl_state_badge.configure(text=self._t("badge_proven"), bg=GOLD_SOFT, fg=GOLD_TEXT)
        elif "loss" in s_low:
            self.lbl_state_badge.configure(text=self._t("badge_loss"), bg=HEX_RED_PILL, fg=HEX_RED_AXIS)
        elif self.pondering:
            self.lbl_state_badge.configure(text=self._t("badge_ponder"), bg=PURPLE_SOFT, fg=PURPLE_LIGHT)
        else:
            self.lbl_state_badge.configure(text=self._t("badge_ready"), bg=BG_PILL, fg=INK_MUTED)

        if self.state is not None and self.state.winner is None:
            is_online = self.var_mode.get() == "online"
            if move == (-1, -1):
                if self.swap_rule == "swap_pieces" and self.state.swapped_stone is not None:
                    dest = format_algebraic(self.state.swapped_stone).upper()
                    self.lbl_ai_move.configure(text=self._t("swap_dest", dest=dest), fg=GOLD_BRIGHT)
                else:
                    self.lbl_ai_move.configure(text=self._t("swap_plain"), fg=GOLD_BRIGHT)
            else:
                prefix = self._t("ai_move_online") if is_online else self._t("ai_move_human")
                self.lbl_ai_move.configure(text=f"{prefix} {alg.upper()}", fg=PURPLE_LIGHT)
            wait_msg = self._t("wait_online") if is_online else self._t("wait_human")
            self.lbl_think_status.configure(text=self._t("elapsed_fmt", el=elapsed, wait=wait_msg))

    # Preset and mode handlers

    def _on_mode_change(self) -> None:
        if self.var_mode.get() == "human":
            if self.var_opponent.get() in {"", "Player 2", "플레이어 2", "Davis 10", "MoHex 3", "MoHex 6"}:
                self.var_opponent.set("Human")

    def _on_preset_selected(self, _event=None) -> None:
        selected = self.var_preset.get()
        for key, _ in DIFFICULTY_PRESETS_SPEC:
            if selected in {PRESET_LABELS["en"][key], PRESET_LABELS["ko"][key]}:
                self._select_preset_key(key)
                break

    # Engine lifecycle and Pondering

    def _close_engine(self) -> None:
        self._stop_ponder()
        if self.engine is not None:
            try:
                self.engine.close()
            except Exception:
                pass
            self.engine = None

    def _start_ponder(self) -> None:
        if (
            self._is_pvp()
            or not self.var_ponder.get()
            or self.thinking
            or self.engine is None
            or self.state is None
            or self.state.winner is not None
            or self.state.actor == self.ai_label
        ):
            return
        if self.engine.process.poll() is not None or self.engine.process.stdin is None:
            return
        try:
            pmsg = "PONDER" + self.state.message()[2:]
            self.engine.process.stdin.write(pmsg + "\n")
            self.engine.process.stdin.flush()
            self.pondering = True
        except OSError:
            self.pondering = False

    def _stop_ponder(self) -> None:
        if not self.pondering:
            return
        self.pondering = False
        if self.engine is None or self.engine.process.poll() is not None or self.engine.process.stdin is None:
            return
        try:
            self.engine.process.stdin.write("STOP_PONDER\n")
            self.engine.process.stdin.flush()
        except OSError:
            pass

    def _on_ponder_toggle(self) -> None:
        if self.var_ponder.get():
            self._start_ponder()
        else:
            self._stop_ponder()
        self._refresh_telemetry_labels()

    def _current_budget_cfg(self) -> tuple[bool, bool, int, float, float, int, dict]:
        use_iters = self._using_preset_iters and self._preset_iterations > 0
        use_fixed = (not use_iters) and (self.var_clock_mode.get() == "fixed")
        try:
            game_secs = max(10.0, float(self.var_game_seconds.get()))
        except ValueError:
            game_secs = 300.0
        try:
            fixed_secs = max(0.1, float(self.var_fixed_seconds.get()))
        except ValueError:
            fixed_secs = 1.5
        try:
            workers = max(1, min(32, int(self.var_workers.get())))
        except ValueError:
            workers = int(self.args.workers)
        budget_cfg = {
            "mode": "time" if (use_fixed or use_iters) else "game_time",
            "game_seconds": game_secs,
            "expected_actor_moves": int(self.args.expected_moves),
            "minimum_future_actor_moves": 8,
            "io_reserve_seconds": 0.05,
            "response_margin_seconds": 5.0,
            "response_timeout": max(30.0, (fixed_secs if use_fixed else 30.0) + 15.0),
        }
        return (use_iters, use_fixed, self._preset_iterations, game_secs, fixed_secs, workers, budget_cfg)

    def start_new_game(self) -> None:
        self.session_token += 1
        self.thinking = False
        self._mark_settings_dirty(False)
        self._set_progress_visible(False)
        self._close_engine()
        game_seed = int(self.args.seed) + (self.session_token - 1) * 17

        self.size = 11
        self.swap_rule = self.var_swap_rule.get()
        self._sync_mode_visibility()
        self._style_interactive_pills()

        if self._is_pvp():
            self.red_name = self._t("p1_name")
            self.blue_name = self._t("p2_name")
            self.opp_label = self.blue_name
            self.ai_is_first = False
            self.use_fixed_iters = False
            self.use_fixed_seconds = False
            self.engine_cmd = []
            self.engine = None
        else:
            self.opp_label = self.var_opponent.get().strip() or "Human"
            self.ai_is_first = self.var_side.get() == "first"
            self.red_name = self.ai_label if self.ai_is_first else self.opp_label
            self.blue_name = self.opp_label if self.ai_is_first else self.ai_label

            use_iters, use_fixed, fixed_iters, game_secs, fixed_secs, workers, budget_cfg = self._current_budget_cfg()
            self.use_fixed_iters = use_iters
            self.fixed_iters = fixed_iters
            self.use_fixed_seconds = use_fixed
            self.game_seconds = game_secs
            self.fixed_seconds = fixed_secs
            self.workers = workers
            self.budget_cfg = budget_cfg

            node_cap = max(self._preset_node_cap, int(self.args.node_cap)) if self._preset_key == "grandmaster" else self._preset_node_cap
            mem_mb = max(self._preset_memory_mb, int(self.args.memory_mb)) if self._preset_key == "grandmaster" else self._preset_memory_mb

            cmd = [
                str(self.exe),
                "--policy", self.args.policy,
                "--workers", str(workers),
                "--game-seconds", str(game_secs),
                "--node-cap", str(node_cap),
                "--memory-mb", str(mem_mb),
                "--shared-tree", str(1 if workers > 1 else 0),
                "--solver", "1",
                "--two-dist", "1",
                "--pat-prior", "1",
                "--pat-temp", str(self.args.pat_temp),
                "--opening-book", "1",
                "--swap", str(self.args.swap),
                "--seed", str(game_seed),
            ]
            if use_iters:
                cmd += ["--iterations", str(fixed_iters)]
            elif use_fixed:
                cmd += ["--seconds", str(fixed_secs)]
            if self._preset_extra_args:
                cmd += list(self._preset_extra_args)

            self.engine_cmd = cmd
            try:
                self.engine = NativeProcess(cmd)
            except Exception as err:
                messagebox.showerror(self._t("err_title"), self._t("err_body", err=err))
                return

        self.history = []
        self.last_ai_event = None
        self.ai_spent = 0.0
        self.ai_requests = 0
        self.saved_for_game = False
        self.hover_cell = None
        self.state = BattleReferee(self.size, self.red_name, self.blue_name, swap_rule=self.swap_rule)

        self.hist_list.delete(0, tk.END)
        self.progress["value"] = 0
        self._draw_winrate_bar(None)
        self._refresh_telemetry_labels()
        self._refresh_ui_state()
        self.redraw_board()
        self._maybe_trigger_ai()

    def load_record_preview(
        self,
        record: dict,
        up_to_turn: int | None = None,
        mode: str = "human",
        preset_key: str = "grandmaster",
    ) -> None:
        """Load a saved match record into the GUI without launching a live engine (for visual inspection)."""
        self.size = int(record.get("board_size", 11))
        self.ai_is_first = record.get("ai_side", "first") == "first"
        self.opp_label = str(record.get("opponent", "Human"))
        self.swap_rule = "swap_pieces"
        self.var_mode.set(mode)
        self.var_side.set("first" if self.ai_is_first else "second")
        self.var_opponent.set(self.opp_label)
        p_cfg = dict(DIFFICULTY_PRESETS_SPEC).get(preset_key, dict(DIFFICULTY_PRESETS_SPEC)["grandmaster"])
        self._preset_key = preset_key
        self._using_preset_iters = p_cfg["clock_mode"] == "iterations"
        self._preset_iterations = int(p_cfg["iterations"])
        self._preset_extra_args = list(p_cfg["extra_args"])
        self._preset_node_cap = int(p_cfg["node_cap"])
        self._preset_memory_mb = int(p_cfg["memory_mb"])
        self.use_fixed_iters = self._using_preset_iters
        self.fixed_iters = self._preset_iterations
        self.use_fixed_seconds = p_cfg["clock_mode"] == "fixed"
        self.fixed_seconds = float(p_cfg["fixed_seconds"])
        self.game_seconds = float(p_cfg["game_seconds"])
        self.workers = int(p_cfg["workers"])
        self.var_clock_mode.set("v3" if p_cfg["clock_mode"] == "v3" else "fixed")
        self.var_game_seconds.set(p_cfg["game_seconds"])
        self.var_fixed_seconds.set(p_cfg["fixed_seconds"])
        self.var_workers.set(p_cfg["workers"])
        self.var_ponder.set(bool(p_cfg["ponder"]))
        self.var_preset.set(PRESET_LABELS[self.lang][self._preset_key])
        self.lbl_preset_hint.configure(text=PRESET_HINTS[self.lang][self._preset_key])
        self._mark_settings_dirty(False)

        if mode == "pvp":
            self.red_name = self._t("p1_name")
            self.blue_name = self._t("p2_name")
        else:
            self.red_name = self.ai_label if self.ai_is_first else self.opp_label
            self.blue_name = self.opp_label if self.ai_is_first else self.ai_label

        raw_ai = record["red"] if self.ai_is_first else record["blue"]
        moves = record.get("moves", [])
        if up_to_turn is not None:
            moves = moves[:up_to_turn]

        self.history = []
        for m in moves:
            ev = dict(m)
            if mode == "pvp":
                ev["actor"] = self.red_name if ev["colour"] == "R" else self.blue_name
                ev.pop("winrate_pct", None)
            elif ev.get("actor") == raw_ai:
                ev["actor"] = self.ai_label
            self.history.append(ev)
        self.saved_for_game = True
        self._set_progress_visible(False)
        self._sync_mode_visibility()
        self._rebuild_state()
        self._style_interactive_pills()
        self._refresh_telemetry_labels()
        self._refresh_ui_state()
        self.redraw_board()

    def _rebuild_state(self) -> None:
        st = BattleReferee(self.size, self.red_name, self.blue_name, swap_rule=self.swap_rule)
        for ev in self.history:
            st.play(tuple(ev["move"]))
        self.state = st
        self.ai_spent = sum(ev["response_seconds"] for ev in self.history if ev["actor"] == self.ai_label)
        self.ai_requests = sum(1 for ev in self.history if ev["actor"] == self.ai_label)
        ai_evs = [ev for ev in self.history if ev["actor"] == self.ai_label]
        self.last_ai_event = ai_evs[-1] if ai_evs else None
        self._rebuild_history_listbox()

    def _rebuild_history_listbox(self) -> None:
        self.hist_list.delete(0, tk.END)
        stone_seq = 0
        for ev in self.history:
            is_swap = tuple(ev["move"]) == (-1, -1)
            if not is_swap:
                stone_seq += 1
            self._append_history_row(ev, stone_num=None if is_swap else stone_seq)

    def _append_history_row(self, ev: dict, stone_num: int | None = None) -> None:
        is_swap = tuple(ev["move"]) == (-1, -1)
        if stone_num is None and not is_swap:
            stone_num = sum(1 for e in self.history if tuple(e["move"]) != (-1, -1))
        if self._is_pvp():
            tag = self._t("tag_p1") if ev["colour"] == "R" else self._t("tag_p2")
        elif ev["actor"] == self.ai_label:
            tag = "AI"
        else:
            tag = self._t("tag_me") if self.var_mode.get() == "human" else self._t("tag_opp")

        extra = ""
        if not self._is_pvp() and "winrate_pct" in ev:
            wr = 100.0 if "win" in str(ev.get("solver_status", "")).lower() else float(ev["winrate_pct"])
            extra = f" | {wr:5.1f}% ({ev['response_seconds']:.1f}s)"

        if is_swap:
            prefix = " SWAP"
            coord = "1->B" if self.swap_rule == "swap_pieces" else "SIDE"
            self.hist_list.insert(tk.END, f"{prefix:5s} [{ev['colour']}] {tag:4s} {coord:4s}{extra}")
        else:
            self.hist_list.insert(tk.END, f" #{stone_num:2d}  [{ev['colour']}] {tag:4s} {ev['algebraic'].upper():4s}{extra}")
        self.hist_list.see(tk.END)

    def _refresh_ui_state(self) -> None:
        if self.state is None:
            return
        move_num, _swapped_pos, _last_pos, did_swap = self._stone_count_and_mapping()
        red_p = self._display_actor(self.state.players[Colour.RED])
        blue_p = self._display_actor(self.state.players[Colour.BLUE])
        tr = self.var_transpose.get()
        self.lbl_red_player.configure(text=f"RED: {red_p}", font=self._px(12, "bold"))
        self.lbl_blue_player.configure(text=f"BLUE: {blue_p}", font=self._px(12, "bold"))
        base_hint = self._t("footer_hint_tr" if tr else "footer_hint")
        if did_swap:
            base_hint += self._t("swap_indicator_hint")
        self.lbl_footer_hint.configure(text=base_hint, font=self._px(12))
        self.lbl_hist_count.configure(text=self._t("moves_count", n=len(move_num)))

        if did_swap:
            if not self.lbl_swap_badge.winfo_ismapped():
                self.lbl_swap_badge.pack(side=tk.RIGHT, padx=(0, 6))
        else:
            if self.lbl_swap_badge.winfo_ismapped():
                self.lbl_swap_badge.pack_forget()

        if self.state.winner is not None:
            self.lbl_turn_banner.configure(text=self._t("game_over", n=len(move_num)), fg=GREEN_WIN)
            if self.var_mode.get() == "human":
                win_msg = self._t("human_win") if self.state.winner != self.ai_label else self._t("ai_win")
            else:
                win_msg = self._t("winner_fmt", w=self._display_actor(self.state.winner))
            self.lbl_ai_move.configure(text=win_msg, fg=GREEN_WIN)
            self.lbl_think_status.configure(text=self._t("win_chain_note"))
            self.lbl_state_badge.configure(text=self._t("badge_proven") if not self._is_pvp() else self._t("badge_pvp"), bg=GOLD_SOFT, fg=GOLD_TEXT)
            self.btn_swap.configure(state=tk.DISABLED)
            self.btn_undo.configure(state=tk.NORMAL if self.history else tk.DISABLED)
            if not self.saved_for_game and not self._is_pvp():
                self._save_record(silent=True)
                self.saved_for_game = True
            return

        actor = self._display_actor(self.state.actor)
        col_name = "RED" if self.state.colour == Colour.RED else "BLUE"
        is_ai_turn = (not self._is_pvp()) and (self.state.actor == self.ai_label)
        next_stone_no = len(move_num) + 1
        self.lbl_turn_banner.configure(
            text=self._t("turn_fmt", t=next_stone_no, actor=actor, col=col_name),
            fg=HEX_RED_AXIS if self.state.colour == Colour.RED else HEX_BLUE_AXIS,
        )
        can_swap = (not self.thinking) and (not is_ai_turn) and (self.state.turn == 2) and (int(self.args.swap) == 1)
        self.btn_swap.configure(state=tk.NORMAL if can_swap else tk.DISABLED)
        self.btn_undo.configure(state=tk.DISABLED if self.thinking or not self.history else tk.NORMAL)

    # AI background search

    def _maybe_trigger_ai(self) -> None:
        if self._is_pvp() or self.state is None or self.state.winner is not None or self.thinking:
            return
        if self.state.actor != self.ai_label or self.engine is None:
            return

        self.thinking = True
        self.pondering = False
        token = self.session_token
        alloc = move_budget(self.budget_cfg, self.ai_spent, self.ai_requests)
        msg = self.state.message()
        if not self.use_fixed_seconds and not self.use_fixed_iters:
            msg = (
                "V3" + msg[2:] + ";"
                + format(alloc["assigned_search_seconds"], ".17g") + ";"
                + format(alloc["remaining_seconds"], ".17g")
            )
            self.think_alloc = float(alloc["assigned_search_seconds"])
        elif self.use_fixed_iters:
            self.think_alloc = 0.2
        else:
            self.think_alloc = float(self.fixed_seconds)

        timeout = max(30.0, float(alloc["timeout_seconds"]) + 10.0)
        self.think_start = time.perf_counter()
        self.progress["value"] = 0
        if not self.use_fixed_iters:
            self._set_progress_visible(True)
        self.lbl_ai_move.configure(text=self._t("ai_thinking"), fg=PURPLE_LIGHT)
        self.lbl_think_status.configure(text=self._t("target_time", sec=self.think_alloc, w=self.workers))
        self._refresh_ui_state()
        self._tick_thinking(token)

        engine = self.engine
        q = self._result_queue

        def worker() -> None:
            try:
                prev_moves = sum(1 for t in engine.telemetry if t.get("kind") == "hex_search_move")
                move, elapsed = engine.request(msg, timeout)
                tel = {}
                for _ in range(15):
                    with engine._lock:
                        mv_tels = [t for t in engine.telemetry if t.get("kind") == "hex_search_move"]
                    if len(mv_tels) > prev_moves:
                        tel = mv_tels[-1]
                        break
                    time.sleep(0.002)
                q.put((token, move, elapsed, tel, None))
            except Exception as err:
                q.put((token, None, 0.0, {}, str(err)))

        threading.Thread(target=worker, daemon=True).start()

    def _tick_thinking(self, token: int) -> None:
        if not self.thinking or token != self.session_token:
            return
        while True:
            try:
                res_token, move, elapsed, tel, error = self._result_queue.get_nowait()
            except queue.Empty:
                break
            if res_token == self.session_token:
                self._on_ai_result(res_token, move, elapsed, tel, error)
                return
        el = time.perf_counter() - self.think_start
        pct = min(98.0, (el / max(0.2, self.think_alloc)) * 100.0)
        self.progress["value"] = pct
        self.lbl_think_status.configure(text=self._t("searching", el=el, alloc=self.think_alloc, w=self.workers))
        self.root.after(40, lambda: self._tick_thinking(token))

    def _on_ai_result(
        self,
        token: int,
        move: tuple[int, int] | None,
        elapsed: float,
        tel: dict,
        error: str | None,
    ) -> None:
        if token != self.session_token or self.state is None:
            return
        self.thinking = False
        self.progress["value"] = 100
        self._set_progress_visible(False)

        if error or move is None:
            self.lbl_ai_move.configure(text=self._t("engine_err"), fg=HEX_RED_AXIS)
            self.lbl_think_status.configure(text=error or self._t("unknown_err"))
            self._refresh_ui_state()
            return

        self.ai_spent += elapsed
        self.ai_requests += 1

        col_char = Colour.get_char(self.state.colour)
        self.state.play(move)

        iters = int(tel.get("iterations", 0))
        cv = int(tel.get("chosen_visits", 0))
        cw = int(tel.get("chosen_wins", 0))
        solver_st = str(tel.get("solver_status", "none"))
        if cv > 0:
            wr = 100.0 * cw / cv
        elif "win" in solver_st.lower():
            wr = 100.0
        elif "loss" in solver_st.lower():
            wr = 0.0
        else:
            wr = 50.0
        reused_v = int(tel.get("reused_visits", 0))
        alg = format_algebraic(move)

        ev = {
            "turn": len(self.history) + 1,
            "actor": self.ai_label,
            "colour": col_char,
            "move": list(move),
            "algebraic": alg,
            "response_seconds": round(elapsed, 4),
            "winrate_pct": round(wr, 2),
            "iterations": iters,
            "reused_visits": reused_v,
            "solver_status": solver_st,
            "reason": str(tel.get("reason", "")),
        }
        self.history.append(ev)
        self.last_ai_event = ev
        self._append_history_row(ev)

        if self.state.winner is None and self.var_ponder.get():
            self._start_ponder()
        self._refresh_telemetry_labels()
        self._refresh_ui_state()
        self.redraw_board()

    # User mouse and button events

    def _on_canvas_configure(self, _event=None) -> None:
        self._base_layer_key = None
        self.redraw_board()

    def _on_mouse_move(self, event) -> None:
        if self.state is None or self.state.winner is not None or self.thinking:
            return
        if (not self._is_pvp()) and self.state.actor == self.ai_label:
            return
        cell = self._pixel_to_cell(event.x, event.y)
        if cell is not None:
            r, c = cell
            if self.state.board.tiles[r][c].colour is not None:
                cell = None
        if cell != self.hover_cell:
            self.hover_cell = cell
            self.redraw_board()

    def _on_mouse_leave(self, _event) -> None:
        if self.hover_cell is not None:
            self.hover_cell = None
            self.redraw_board()

    def _on_canvas_click(self, event) -> None:
        if self.state is None or self.state.winner is not None or self.thinking:
            return
        if (not self._is_pvp()) and self.state.actor == self.ai_label:
            return
        cell = self._pixel_to_cell(event.x, event.y)
        if cell is None:
            return
        r, c = cell
        if self.state.board.tiles[r][c].colour is not None:
            return
        self._apply_opponent_move((r, c))

    def _on_swap_click(self) -> None:
        if self.state is None or self.state.winner is not None or self.thinking:
            return
        if ((not self._is_pvp()) and self.state.actor == self.ai_label) or self.state.turn != 2:
            return
        self._apply_opponent_move((-1, -1))

    def _apply_opponent_move(self, mv: tuple[int, int]) -> None:
        if self.state is None:
            return
        col_char = Colour.get_char(self.state.colour)
        actor = self.state.actor
        try:
            self.state.play(mv)
        except ValueError as err:
            messagebox.showwarning(self._t("illegal_title"), str(err))
            return
        ev = {
            "turn": len(self.history) + 1,
            "actor": actor,
            "colour": col_char,
            "move": list(mv),
            "algebraic": format_algebraic(mv),
            "response_seconds": 0.0,
        }
        self.history.append(ev)
        self._append_history_row(ev)
        self.hover_cell = None
        self._refresh_telemetry_labels()
        self._refresh_ui_state()
        self.redraw_board()
        self._maybe_trigger_ai()

    def _on_undo_click(self) -> None:
        if self.thinking or not self.history:
            return
        self._stop_ponder()
        if (not self._is_pvp()) and len(self.history) >= 2 and self.history[-1]["actor"] == self.ai_label:
            self.history.pop()
            self.history.pop()
        else:
            self.history.pop()
        self.saved_for_game = False
        self._rebuild_state()
        self.hover_cell = None
        self.lbl_ai_move.configure(text=self._t("undo_done"), fg=INK_PRIMARY)
        self.lbl_think_status.configure(text=self._t("undo_note"))
        self._refresh_telemetry_labels()
        self._refresh_ui_state()
        self.redraw_board()
        self._maybe_trigger_ai()

    def _on_manual_save(self) -> None:
        paths = self._save_record(silent=False)
        if paths:
            messagebox.showinfo(self._t("save_title"), self._t("save_body", p0=paths[0], p1=paths[1]))

    def _save_record(self, silent: bool = True) -> tuple[Path, Path] | None:
        if self.state is None:
            return None
        out_dir = Path(self.args.save_dir)
        out_dir.mkdir(parents=True, exist_ok=True)
        ts = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
        if self._is_pvp():
            stem = f"{ts}_PvP_local"
        else:
            safe_opp = "".join(ch if ch.isalnum() or ch in "-_" else "_" for ch in self.opp_label).strip("_") or "opponent"
            stem = f"{ts}_{safe_opp}_{'first' if self.ai_is_first else 'second'}"
        winner = self.state.winner
        record = {
            "schema_version": 1,
            "timestamp_utc": ts,
            "board_size": self.size,
            "red": self.red_name,
            "blue": self.blue_name,
            "ai_side": "none" if self._is_pvp() else ("first" if self.ai_is_first else "second"),
            "opponent": self.opp_label,
            "status": "completed" if winner else "in_progress",
            "winner": winner,
            "winning_colour": Colour.get_char(self.state.board.get_winner()) if winner else None,
            "turns": len(self.history),
            "moves": self.history,
            "final_board": self.state.board_text(),
            "engine_command": self.engine_cmd,
            "executable_sha256": sha256(self.exe) if self.exe.is_file() else "",
            "environment": environment(),
        }
        json_path = out_dir / f"{stem}.json"
        sgf_path = out_dir / f"{stem}.sgf"
        json_path.write_text(json.dumps(record, indent=2, ensure_ascii=True) + "\n", encoding="utf-8")
        sgf_path.write_text(
            export_sgf(self.size, self.red_name, self.blue_name, self.history, winner, swap_rule=self.swap_rule),
            encoding="utf-8",
        )
        if not silent:
            self.lbl_think_status.configure(text=self._t("saved_note", name=sgf_path.name))
        return (json_path, sgf_path)

    def _on_close(self) -> None:
        self.session_token += 1
        self.thinking = False
        self._close_engine()
        self.root.destroy()

    # Canvas rendering: 2x supersampled Retina 3D Beveled Full-Hexagon Tiles

    def _layout(self) -> tuple[float, float, float]:
        w = max(320.0, float(self.canvas.winfo_width()))
        h = max(320.0, float(self.canvas.winfo_height()))
        return compute_board_layout(w, h, self.size, padding=58.0)

    def _pixel_to_cell(self, px: float, py: float) -> tuple[int, int] | None:
        r, ox, oy = self._layout()
        return hit_test_hex(px, py, self.size, r, ox, oy, transpose=self.var_transpose.get())

    def _draw_winrate_bar(self, wr: float | None) -> None:
        c = self.wr_canvas
        c.delete("all")
        w = max(180, c.winfo_width() or 340)
        h = 8
        c.create_rectangle(0, 0, w, h, fill=BG_PILL, outline="")
        if wr is not None:
            frac = max(0.0, min(1.0, wr / 100.0))
            fill_col = GREEN_WIN if wr >= 60.0 else (PURPLE_LIGHT if wr >= 45.0 else HEX_RED_LIGHT)
            fill_w = max(3, int(w * frac)) if frac > 0 else 0
            if fill_w > 0:
                c.create_rectangle(0, 0, fill_w, h, fill=fill_col, outline="")
        c.create_line(w * 0.5, 0, w * 0.5, h, fill=BG_SURFACE, width=2)

    def _get_font(self, kind: str, px: int):
        key = (kind, px)
        if key not in self._font_cache:
            self._font_cache[key] = _load_pil_font(kind, px)
        return self._font_cache[key]

    def _draw_beveled_hex_tile(
        self,
        draw,
        cx: float,
        cy: float,
        R: float,
        ss: int,
        c_dark: tuple[int, int, int],
        c_mid: tuple[int, int, int],
        c_top: tuple[int, int, int],
        c_hi: tuple[int, int, int],
    ) -> None:
        """Render a precision-milled 3D beveled full-hexagon gemstone tile filling the cell."""
        # Dark recessed grout outline so adjacent same-color tiles remain crisp and distinct
        grout_v = _hex_vertex_pairs(cx, cy, R * 0.96)
        draw.polygon(grout_v, fill=_hex_to_rgb(TILE_SEAM) + (255,))

        outer_v = _hex_vertex_pairs(cx, cy, R * 0.925)
        top_v = _hex_vertex_pairs(cx - R * 0.02, cy - R * 0.025, R * 0.76)

        # 6 directional bevel facets (upper-left lit, lower-right shaded)
        # Vertices: 0=UR, 1=LR, 2=Bot, 3=LL, 4=UL, 5=Top
        facet_colors = [
            _lerp_rgb(c_dark, c_mid, 0.35),   # 0->1 (Right: medium shadow)
            c_dark,                           # 1->2 (Bottom-Right: deepest shadow)
            _lerp_rgb(c_dark, c_mid, 0.28),   # 2->3 (Bottom-Left: shadow)
            _lerp_rgb(c_mid, c_hi, 0.42),     # 3->4 (Left: soft lit bevel)
            _lerp_rgb(c_mid, c_hi, 0.80),     # 4->5 (Top-Left: brightest lit bevel)
            _lerp_rgb(c_mid, c_hi, 0.58),     # 5->0 (Top-Right: warm lit bevel)
        ]
        for i in range(6):
            j = (i + 1) % 6
            quad = [outer_v[i], outer_v[j], top_v[j], top_v[i]]
            draw.polygon(quad, fill=facet_colors[i] + (255,))

        # Raised flat top face of the hex tile
        draw.polygon(top_v, fill=c_top + (255,))

        # Subtle glossy diagonal upper sheen band on top face
        sheen_poly = [
            top_v[3],
            top_v[4],
            top_v[5],
            top_v[0],
            ((top_v[0][0] + top_v[3][0]) * 0.5, (top_v[0][1] + top_v[3][1]) * 0.5 - R * 0.04),
        ]
        draw.polygon(sheen_poly, fill=c_hi + (40,))

        # Crisp micro-highlight along the upper-left bevel ridge (3->4->5->0)
        draw.line([top_v[3], top_v[4], top_v[5], top_v[0]], fill=c_hi + (135,), width=max(2, int(1.0 * ss)))

    def _render_base_pil(self, w: int, h: int, radius: float, ox: float, oy: float, tr: bool, show_coords: bool):
        ss = 2
        W, H = w * ss, h * ss
        R, OX, OY = radius * ss, ox * ss, oy * ss
        img = Image.new("RGB", (W, H), _hex_to_rgb(BG_BOARD))
        draw = ImageDraw.Draw(img, "RGBA")
        n = self.size

        top_p, right_p, bot_p, left_p = _compute_border_frame_polygons(n, R, OX, OY, tr)

        outer_quad = [top_p[0], top_p[1], bot_p[0], bot_p[1]]
        sh_quad = [(x + 4 * ss, y + 7 * ss) for x, y in outer_quad]
        draw.polygon(sh_quad, fill=(7, 5, 13, 190))

        red_fill = _hex_to_rgb(HEX_RED) + (235,)
        red_edge = _hex_to_rgb(HEX_RED_LIGHT) + (255,)
        blue_fill = _hex_to_rgb(HEX_BLUE) + (235,)
        blue_edge = _hex_to_rgb(HEX_BLUE_LIGHT) + (255,)
        seam_col = _hex_to_rgb(BG_BOARD) + (255,)

        if not tr:
            frames = [(top_p, red_fill, red_edge), (bot_p, red_fill, red_edge), (left_p, blue_fill, blue_edge), (right_p, blue_fill, blue_edge)]
        else:
            frames = [(top_p, blue_fill, blue_edge), (bot_p, blue_fill, blue_edge), (left_p, red_fill, red_edge), (right_p, red_fill, red_edge)]

        for poly, fcol, ecol in frames:
            draw.polygon(poly, fill=fcol)
            draw.line([poly[0], poly[1]], fill=ecol, width=max(2, int(1.6 * ss)))
            draw.line([poly[0], poly[-1]], fill=seam_col, width=max(2, int(1.6 * ss)))
            draw.line([poly[1], poly[2]], fill=seam_col, width=max(2, int(1.6 * ss)))

        font_axis = self._get_font("mono", max(11, int(radius * 0.50)) * ss)
        lbl_h = R * 1.98
        lbl_s = R * 2.15
        red_lbl_c = _hex_to_rgb(HEX_RED_AXIS) + (255,)
        blue_lbl_c = _hex_to_rgb(HEX_BLUE_AXIS) + (255,)

        for col in range(n):
            lbl = chr(ord("a") + col)
            p_top = hex_center(0, col, R, OX, OY, tr)
            p_bot = hex_center(n - 1, col, R, OX, OY, tr)
            if not tr:
                draw.text((p_top[0], p_top[1] - lbl_h), lbl, fill=red_lbl_c, font=font_axis, anchor="mm")
                draw.text((p_bot[0], p_bot[1] + lbl_h), lbl, fill=red_lbl_c, font=font_axis, anchor="mm")
            else:
                draw.text((p_top[0] - lbl_s, p_top[1]), lbl, fill=red_lbl_c, font=font_axis, anchor="mm")
                draw.text((p_bot[0] + lbl_s, p_bot[1]), lbl, fill=red_lbl_c, font=font_axis, anchor="mm")

        for row in range(n):
            lbl = str(row + 1)
            p_left = hex_center(row, 0, R, OX, OY, tr)
            p_right = hex_center(row, n - 1, R, OX, OY, tr)
            if not tr:
                draw.text((p_left[0] - lbl_s, p_left[1]), lbl, fill=blue_lbl_c, font=font_axis, anchor="mm")
                draw.text((p_right[0] + lbl_s, p_right[1]), lbl, fill=blue_lbl_c, font=font_axis, anchor="mm")
            else:
                draw.text((p_left[0], p_left[1] - lbl_h), lbl, fill=blue_lbl_c, font=font_axis, anchor="mm")
                draw.text((p_right[0], p_right[1] + lbl_h), lbl, fill=blue_lbl_c, font=font_axis, anchor="mm")

        # Empty hex tiles with subtle inner recess and legible coordinates
        tile_fill = _hex_to_rgb(CELL_EMPTY) + (255,)
        tile_inner = _hex_to_rgb(CELL_EMPTY_INNER) + (255,)
        tile_outline = _hex_to_rgb(CELL_BORDER) + (255,)
        coord_col = _hex_to_rgb(INK_FAINT) + (240,)
        font_coord = self._get_font("mono_reg", max(9, int(radius * 0.40)) * ss)

        for r in range(n):
            for col in range(n):
                cx, cy = hex_center(r, col, R, OX, OY, tr)
                outer_v = _hex_vertex_pairs(cx, cy, R * 0.96)
                inner_v = _hex_vertex_pairs(cx, cy, R * 0.80)
                draw.polygon(outer_v, fill=tile_fill, outline=tile_outline, width=max(2, int(1.1 * ss)))
                draw.polygon(inner_v, fill=tile_inner)
                if show_coords:
                    draw.text((cx, cy), format_algebraic((r, col)), fill=coord_col, font=font_coord, anchor="mm")

        return img

    def _draw_pil_board(self) -> None:
        assert self.state is not None
        w = max(320, int(self.canvas.winfo_width()))
        h = max(320, int(self.canvas.winfo_height()))
        radius, ox, oy = self._layout()
        tr = self.var_transpose.get()
        show_coords = self.var_show_coords.get()
        show_nums = self.var_show_numbers.get()
        n = self.size
        ss = 2
        R, OX, OY = radius * ss, ox * ss, oy * ss

        base_key = (w, h, tr, show_coords)
        if self._base_layer_key != base_key or self._base_layer_img is None:
            self._base_layer_img = self._render_base_pil(w, h, radius, ox, oy, tr, show_coords)
            self._base_layer_key = base_key

        img = self._base_layer_img.copy()
        draw = ImageDraw.Draw(img, "RGBA")

        move_num, swapped_pos, last_pos, _did_swap = self._stone_count_and_mapping()
        win_path: list[tuple[int, int]] = []
        if self.state.winner is not None:
            wc = self.state.board.get_winner()
            if wc is not None:
                win_path = list(self.state.board.winning_path(wc))
        win_cells = set(win_path)

        # Full-hex translucent 3D bevel hover preview in the active player's color (NO circles!)
        if self.hover_cell is not None:
            hr, hc = self.hover_cell
            if self.state.board.tiles[hr][hc].colour is None:
                cx, cy = hex_center(hr, hc, R, OX, OY, tr)
                is_red_turn = self.state.colour == Colour.RED
                h_mid = _hex_to_rgb(HEX_RED if is_red_turn else HEX_BLUE)
                h_hi = _hex_to_rgb(HEX_RED_LIGHT if is_red_turn else HEX_BLUE_LIGHT)
                h_dark = _hex_to_rgb(HEX_RED_DARK if is_red_turn else HEX_BLUE_DARK)
                outer_hv = _hex_vertex_pairs(cx, cy, R * 0.935)
                top_hv = _hex_vertex_pairs(cx - R * 0.015, cy - R * 0.02, R * 0.76)
                for i in range(6):
                    j = (i + 1) % 6
                    f_rgb = _lerp_rgb(h_mid, h_hi, 0.55) if i in (3, 4, 5) else _lerp_rgb(h_dark, h_mid, 0.4)
                    draw.polygon([outer_hv[i], outer_hv[j], top_hv[j], top_hv[i]], fill=f_rgb + (132,))
                draw.polygon(top_hv, fill=h_mid + (96,))
                draw.polygon(outer_hv, outline=h_hi + (248,), width=max(4, int(2.2 * ss)))
                draw.line([top_hv[3], top_hv[4], top_hv[5], top_hv[0]], fill=h_hi + (165,), width=max(2, int(1.0 * ss)))
                if show_coords:
                    font_coord = self._get_font("mono_reg", max(9, int(radius * 0.42)) * ss)
                    draw.text((cx, cy), format_algebraic((hr, hc)), fill=(255, 253, 255, 255), font=font_coord, anchor="mm")

        # Pass 1: 3D Beveled Full-Hexagon Red & Blue Tiles
        has_win_chain = len(win_path) >= 2
        for r in range(n):
            for col in range(n):
                tile_col = self.state.board.tiles[r][col].colour
                if tile_col is None:
                    continue
                cx, cy = hex_center(r, col, R, OX, OY, tr)
                if tile_col == Colour.RED:
                    self._draw_beveled_hex_tile(
                        draw, cx, cy, R, ss,
                        _hex_to_rgb(HEX_RED_DARK), _hex_to_rgb(HEX_RED), _hex_to_rgb(HEX_RED_TOP), _hex_to_rgb(HEX_RED_LIGHT),
                    )
                else:
                    self._draw_beveled_hex_tile(
                        draw, cx, cy, R, ss,
                        _hex_to_rgb(HEX_BLUE_DARK), _hex_to_rgb(HEX_BLUE), _hex_to_rgb(HEX_BLUE_TOP), _hex_to_rgb(HEX_BLUE_LIGHT),
                    )
                # Once the match is won, gently soften non-winning tiles (keeping Red/Blue vivid) so the gold chain pops
                if has_win_chain and (r, col) not in win_cells:
                    draw.polygon(_hex_vertex_pairs(cx, cy, R * 0.935), fill=(16, 11, 26, 66))

        # Pass 2: Winning hex gold frames + edge-only welded gold bridge clasps (ZERO digit obstruction!)
        if has_win_chain:
            gold_rgb = _hex_to_rgb(GOLD_BRIGHT)
            gold_warm = (255, 232, 148)
            for wr, wc_idx in win_path:
                wx, wy = hex_center(wr, wc_idx, R, OX, OY, tr)
                draw.polygon(_hex_vertex_pairs(wx, wy, R * 0.965), outline=gold_rgb + (105,), width=max(3, int(1.8 * ss)))
                draw.polygon(_hex_vertex_pairs(wx, wy, R * 0.925), outline=gold_rgb + (255,), width=max(5, int(2.7 * ss)))
                draw.polygon(_hex_vertex_pairs(wx, wy, R * 0.76), outline=gold_warm + (160,), width=max(2, int(1.1 * ss)))

            # Draw precision golden clasps ONLY across the shared grout seam between adjacent winning tiles
            for idx in range(len(win_path) - 1):
                ax, ay = hex_center(win_path[idx][0], win_path[idx][1], R, OX, OY, tr)
                bx, by = hex_center(win_path[idx + 1][0], win_path[idx + 1][1], R, OX, OY, tr)
                dx, dy = bx - ax, by - ay
                dist = math.hypot(dx, dy)
                if dist < 1e-3:
                    continue
                ux, uy = dx / dist, dy / dist
                mx, my = (ax + bx) * 0.5, (ay + by) * 0.5
                half_span = min(R * 0.25, dist * 0.16)
                p1 = (mx - ux * half_span, my - uy * half_span)
                p2 = (mx + ux * half_span, my + uy * half_span)
                draw.line([p1, p2], fill=(16, 11, 26, 225), width=max(6, int(R * 0.24)))
                draw.line([p1, p2], fill=gold_rgb + (255,), width=max(4, int(R * 0.14)))
                # Small golden weld diamond right on the shared edge midpoint
                dr_d = max(3.5 * ss, R * 0.125)
                diamond = [(mx, my - dr_d), (mx + dr_d, my), (mx, my + dr_d), (mx - dr_d, my)]
                draw.polygon(diamond, fill=gold_warm + (255,), outline=(28, 19, 10, 210), width=max(1, int(0.8 * ss)))
        elif last_pos is not None and self.state.board.tiles[last_pos[0]][last_pos[1]].colour is not None:
            # Sleek double-hex perimeter halo around the last-played hex tile
            lx, ly = hex_center(last_pos[0], last_pos[1], R, OX, OY, tr)
            draw.polygon(_hex_vertex_pairs(lx, ly, R * 0.94), outline=_hex_to_rgb(PURPLE_LIGHT) + (255,), width=max(5, int(2.6 * ss)))
            draw.polygon(_hex_vertex_pairs(lx, ly, R * 0.80), outline=_hex_to_rgb(GOLD_BRIGHT) + (235,), width=max(3, int(1.4 * ss)))

        # Pass 3: Crisp move numbers & tucked swapped-opening [S] hexagonal micro-badge on top
        font_num = self._get_font("bold", max(10, int(radius * 0.56)) * ss)
        font_swap_tag = self._get_font("bold", max(7, int(radius * 0.27)) * ss)
        for r in range(n):
            for col in range(n):
                tile_col = self.state.board.tiles[r][col].colour
                if tile_col is None:
                    continue
                cx, cy = hex_center(r, col, R, OX, OY, tr)
                if show_nums and (r, col) in move_num:
                    num_txt = str(move_num[(r, col)])
                    is_dimmed = has_win_chain and (r, col) not in win_cells
                    txt_alpha = 205 if is_dimmed else 255
                    draw.text((cx + ss, cy + 1.5 * ss), num_txt, fill=(10, 6, 18, 215), font=font_num, anchor="mm")
                    draw.text((cx, cy + 0.5 * ss), num_txt, fill=(252, 250, 255, txt_alpha), font=font_num, anchor="mm")

                if swapped_pos == (r, col):
                    bx, by = cx + R * 0.36, cy - R * 0.35
                    br_r = max(5.5 * ss, R * 0.235)
                    b_verts = _hex_vertex_pairs(bx, by, br_r)
                    draw.polygon(b_verts, fill=_hex_to_rgb(PURPLE_BRAND) + (255,), outline=_hex_to_rgb(GOLD_BRIGHT) + (255,), width=max(2, int(1.3 * ss)))
                    draw.text((bx, by), "S", fill=_hex_to_rgb(GOLD_BRIGHT) + (255,), font=font_swap_tag, anchor="mm")

        final_img = img.resize((w, h), Image.Resampling.LANCZOS)
        self._board_photo = ImageTk.PhotoImage(final_img)
        self.canvas.delete("all")
        self.canvas.create_image(0, 0, anchor="nw", image=self._board_photo)

    def _draw_tk_board_fallback(self) -> None:
        """Zero-dependency native Tk canvas full-hex fallback if Pillow is absent."""
        assert self.state is not None
        c = self.canvas
        c.delete("all")
        radius, ox, oy = self._layout()
        tr = self.var_transpose.get()
        n = self.size

        top_p, right_p, bot_p, left_p = _compute_border_frame_polygons(n, radius, ox, oy, tr)
        frames = (
            [(top_p, HEX_RED), (bot_p, HEX_RED), (left_p, HEX_BLUE), (right_p, HEX_BLUE)]
            if not tr
            else [(top_p, HEX_BLUE), (bot_p, HEX_BLUE), (left_p, HEX_RED), (right_p, HEX_RED)]
        )
        for poly, fcol in frames:
            flat = [coord for pt in poly for coord in pt]
            c.create_polygon(flat, fill=fcol, outline=BG_BOARD, width=1.5)

        move_num, swapped_pos, last_pos, _did_swap = self._stone_count_and_mapping()
        win_path: list[tuple[int, int]] = []
        if self.state.winner is not None:
            wc = self.state.board.get_winner()
            if wc is not None:
                win_path = list(self.state.board.winning_path(wc))
        win_cells = set(win_path)

        show_coords = self.var_show_coords.get()
        show_nums = self.var_show_numbers.get()
        font_coord = ("Consolas", -max(10, int(radius * 0.42)))
        font_num = ("Segoe UI", -max(11, int(radius * 0.54)), "bold")
        font_axis = ("Consolas", -max(12, int(radius * 0.52)), "bold")

        lbl_h, lbl_s = radius * 1.98, radius * 2.15
        for col in range(n):
            lbl = chr(ord("a") + col)
            p_top, p_bot = hex_center(0, col, radius, ox, oy, tr), hex_center(n - 1, col, radius, ox, oy, tr)
            if not tr:
                c.create_text(p_top[0], p_top[1] - lbl_h, text=lbl, fill=HEX_RED_AXIS, font=font_axis)
                c.create_text(p_bot[0], p_bot[1] + lbl_h, text=lbl, fill=HEX_RED_AXIS, font=font_axis)
            else:
                c.create_text(p_top[0] - lbl_s, p_top[1], text=lbl, fill=HEX_RED_AXIS, font=font_axis)
                c.create_text(p_bot[0] + lbl_s, p_bot[1], text=lbl, fill=HEX_RED_AXIS, font=font_axis)

        for row in range(n):
            lbl = str(row + 1)
            p_left, p_right = hex_center(row, 0, radius, ox, oy, tr), hex_center(row, n - 1, radius, ox, oy, tr)
            if not tr:
                c.create_text(p_left[0] - lbl_s, p_left[1], text=lbl, fill=HEX_BLUE_AXIS, font=font_axis)
                c.create_text(p_right[0] + lbl_s, p_right[1], text=lbl, fill=HEX_BLUE_AXIS, font=font_axis)
            else:
                c.create_text(p_left[0], p_left[1] - lbl_h, text=lbl, fill=HEX_BLUE_AXIS, font=font_axis)
                c.create_text(p_right[0], p_right[1] + lbl_h, text=lbl, fill=HEX_BLUE_AXIS, font=font_axis)

        for r in range(n):
            for col in range(n):
                cx, cy = hex_center(r, col, radius, ox, oy, tr)
                tile_col = self.state.board.tiles[r][col].colour
                is_hover = self.hover_cell == (r, col) and tile_col is None
                is_win = (r, col) in win_cells
                is_last = last_pos == (r, col) and tile_col is not None
                if tile_col == Colour.RED:
                    fill, inner = HEX_RED, HEX_RED_TOP
                elif tile_col == Colour.BLUE:
                    fill, inner = HEX_BLUE, HEX_BLUE_TOP
                elif is_hover:
                    fill = HEX_RED_PILL if self.state.colour == Colour.RED else HEX_BLUE_PILL
                    inner = fill
                else:
                    fill, inner = CELL_EMPTY, CELL_EMPTY_INNER

                outline = GOLD_BRIGHT if is_win else (PURPLE_LIGHT if is_last else ((HEX_RED_LIGHT if self.state.colour == Colour.RED else HEX_BLUE_LIGHT) if is_hover else CELL_BORDER))
                w_out = 2.6 if (is_win or is_last) else (2.0 if is_hover else 1.2)
                c.create_polygon(hex_vertices(cx, cy, radius * 0.94), fill=fill, outline=outline, width=w_out)
                if tile_col is not None:
                    c.create_polygon(hex_vertices(cx, cy, radius * 0.77), fill=inner, outline="")
                    if show_nums and (r, col) in move_num:
                        c.create_text(cx, cy, text=str(move_num[(r, col)]), fill="#FFFFFF", font=font_num)
                    if swapped_pos == (r, col):
                        bx, by = cx + radius * 0.36, cy - radius * 0.35
                        c.create_polygon(hex_vertices(bx, by, max(5.5, radius * 0.235)), fill=PURPLE_BRAND, outline=GOLD_BRIGHT, width=1.3)
                        c.create_text(bx, by, text="S", fill=GOLD_BRIGHT, font=("Segoe UI", -max(7, int(radius * 0.27)), "bold"))
                elif show_coords:
                    c.create_text(cx, cy, text=format_algebraic((r, col)), fill=INK_PRIMARY if is_hover else INK_FAINT, font=font_coord)

    def redraw_board(self) -> None:
        if self.state is None:
            return
        if HAS_PIL:
            self._draw_pil_board()
        else:
            self._draw_tk_board_fallback()


def run_battle_gui(args) -> None:
    root = tk.Tk()
    HexBattleGUI(root, args)
    root.mainloop()
