"""Interactive local Hex GUI for playing directly against Hex-Search 2.0 or online bots."""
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


def compute_board_layout(width: float, height: float, size: int, padding: float = 54.0) -> tuple[float, float, float]:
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


# Editorial Manchester Royal Purple (#660099) chrome + Classic Vivid Red & Blue Hex board

BG_ROOT = "#F3EFF8"
BG_HEADER = "#4A0070"
BG_HEADER_SUB = "#5F1888"
BG_SURFACE = "#FFFFFF"
BG_TINT = "#FAF8FC"
BG_PILL = "#F0E8F7"
BG_PILL_HOVER = "#E4D4F2"
BORDER_SUBTLE = "#DDD4E6"
BORDER_STRONG = "#C4B2D8"

INK_PRIMARY = "#23192D"
INK_MUTED = "#5E566A"
INK_FAINT = "#8A8196"

PURPLE_PRIMARY = "#660099"
PURPLE_DARK = "#4A0070"
PURPLE_SOFT = "#EFE6F7"
PURPLE_LIGHT = "#A86AD0"

GOLD_ACCENT = "#C69214"
GOLD_TEXT = "#966B06"
GOLD_SOFT = "#FCF5E2"
GOLD_BRIGHT = "#F5CC4D"

GREEN_WIN = "#1D7A4E"

# Classic Red & Blue Hex stones and rails
HEX_RED = "#C92A35"
HEX_RED_DARK = "#961A23"
HEX_RED_LIGHT = "#E24E58"
HEX_RED_SPEC = "#F7ADB2"
HEX_RED_SOFT = "#FDECEE"

HEX_BLUE = "#1B64B8"
HEX_BLUE_DARK = "#124682"
HEX_BLUE_LIGHT = "#3C86DB"
HEX_BLUE_SPEC = "#A6D0FA"

CELL_EMPTY = "#EFEAF5"
CELL_EMPTY_INNER = "#F8F5FC"
CELL_HOVER = "#E5D8F2"
CELL_BORDER = "#CFC3DC"
STONE_SHADOW = "#C2B6D0"
BOARD_MAT = "#EAE2F3"
BOARD_MAT_BORDER = "#D4C6E3"
BOARD_MAT_SHADOW = "#E0D6EC"

DIFFICULTY_PRESETS_SPEC: list[tuple[str, dict]] = [
    ("beginner", {"clock_mode": "fixed", "fixed_seconds": "0.5", "game_seconds": "120", "workers": "2", "ponder": False}),
    ("intermediate", {"clock_mode": "fixed", "fixed_seconds": "2.0", "game_seconds": "180", "workers": "4", "ponder": False}),
    ("strong", {"clock_mode": "fixed", "fixed_seconds": "5.0", "game_seconds": "300", "workers": "8", "ponder": True}),
    ("grandmaster", {"clock_mode": "v3", "fixed_seconds": "5.0", "game_seconds": "300", "workers": "12", "ponder": True}),
]

PRESET_LABELS: dict[str, dict[str, str]] = {
    "en": {
        "beginner": "Casual",
        "intermediate": "Club",
        "strong": "Master",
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
        "beginner": "0.5s/mv | 2 threads",
        "intermediate": "2.0s/mv | 4 threads",
        "strong": "5.0s/mv | 8 threads + Ponder",
        "grandmaster": "300s V3 clock | 12 threads + Ponder",
    },
    "ko": {
        "beginner": "0.5초/수 | 2스레드",
        "intermediate": "2.0초/수 | 4스레드",
        "strong": "5.0초/수 | 8스레드 + Ponder",
        "grandmaster": "300초 V3 시계 | 12스레드 + Ponder",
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
        "title": "Hex-Search 2.0 | Pure CPU 11x11 Hex Engine",
        "brand_sub": "11x11 Pure CPU",
        "waiting": "Ready to Play",
        "winrate_label": "AI Evaluation",
        "winrate_empty": "-",
        "winrate_fmt": "{wr:.1f}%",
        "btn_swap": "Swap",
        "btn_undo": "Undo",
        "btn_save": "Save SGF",
        "btn_new": "Start New Match",
        "chk_coords": "Coords (f6)",
        "chk_nums": "Move #",
        "chk_transpose": "Flip Axes",
        "chk_ponder": "Background Pondering (Opponent Turn)",
        "sec_setup": "Match Setup",
        "lbl_mode": "Mode",
        "rad_human": "Human vs AI",
        "rad_online": "Online Bridge",
        "lbl_preset": "Strength",
        "lbl_side": "AI Side",
        "rad_first": "AI 1st (Red)",
        "rad_second": "AI 2nd (Blue)",
        "adv_closed": "+ Advanced Engine Settings",
        "adv_open": "- Hide Advanced Settings",
        "lbl_threads": "Threads",
        "lbl_opponent": "Opponent",
        "rad_v3": "V3 Clock (s)",
        "rad_fixed": "Fixed (s/mv)",
        "lbl_swap": "Pie Rule",
        "rad_pieces": "swap-pieces",
        "rad_sides": "swap-sides",
        "lbl_history": "Move History",
        "moves_count": "{n} moves",
        "tag_me": "You",
        "tag_opp": "Opp",
        "new_game": "New Match Ready",
        "your_turn_human": "Your turn. Click any empty cell to play.",
        "your_turn_online": "Click the opponent's move on the board.",
        "ai_first_think": "Computing opening move...",
        "game_over": "Match Complete ({n} moves)",
        "human_win": "You Won!",
        "ai_win": "Hex-Search 2.0 Wins",
        "winner_fmt": "Winner: {w}",
        "win_chain_note": "Gold winning path highlighted. Match saved.",
        "turn_fmt": "Turn {t} | {actor} ({col})",
        "ai_thinking": "Searching...",
        "target_time": "Target {sec:.1f}s ({w} threads)",
        "searching": "Thinking {el:.1f}s / {alloc:.1f}s ({w}T)",
        "engine_err": "Engine Error",
        "unknown_err": "Unknown error",
        "swap_dest": "AI Plays: SWAP -> {dest}",
        "swap_plain": "AI Plays: SWAP",
        "ai_move_human": "AI Move:",
        "ai_move_online": "AI Play:",
        "wait_human": "Your turn. Click an empty cell.",
        "wait_online": "Enter opponent reply on board.",
        "elapsed_fmt": "{el:.2f}s | {wait}",
        "badge_ponder": "PONDERING",
        "badge_proven": "PROVEN WIN",
        "badge_loss": "PROVEN LOSS",
        "badge_ready": "11x11",
        "clock_fixed_start": "Fixed {sec:.1f}s/mv",
        "clock_v3_start": "Clock {sec:.0f}s",
        "clock_fixed_run": "Used {spent:.1f}s",
        "clock_v3_run": "Clock {rem:.1f}s / {tot:.0f}s",
        "tel_start": "{w} Threads | {clock}",
        "tel_run": "{iters} (+{reused} reuse) | {clock}",
        "undo_done": "Move Undone",
        "undo_note": "Click an empty cell to continue.",
        "saved_note": "Saved: {name}",
        "err_title": "Engine Launch Error",
        "err_body": "Failed to launch hex_search:\n{err}\nRun 'python -m hexai build' first.",
        "illegal_title": "Illegal Move",
        "save_title": "Match Saved",
        "save_body": "Saved to:\n{p0}\n{p1}",
        "footer_hint": "Red: Top-Bottom  |  Blue: Left-Right",
        "footer_hint_tr": "Red: Left-Right  |  Blue: Top-Bottom",
    },
    "ko": {
        "title": "Hex-Search 2.0 | 순수 CPU 11x11 Hex 엔진",
        "brand_sub": "11x11 순수 CPU",
        "waiting": "대국 준비 완료",
        "winrate_label": "AI 예상 승률",
        "winrate_empty": "-",
        "winrate_fmt": "{wr:.1f}%",
        "btn_swap": "Swap",
        "btn_undo": "되돌리기",
        "btn_save": "기보 저장",
        "btn_new": "새 대국 시작",
        "chk_coords": "좌표(f6)",
        "chk_nums": "수순(#)",
        "chk_transpose": "축 반전",
        "chk_ponder": "상대 턴 백그라운드 탐색 (Pondering)",
        "sec_setup": "대국 설정",
        "lbl_mode": "모드",
        "rad_human": "사람 vs AI",
        "rad_online": "온라인 브리지",
        "lbl_preset": "난이도",
        "lbl_side": "AI 진영",
        "rad_first": "AI 선공 (Red)",
        "rad_second": "AI 후공 (Blue)",
        "adv_closed": "+ 세부 엔진 설정",
        "adv_open": "- 세부 엔진 설정 닫기",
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
        "tag_opp": "상대",
        "new_game": "새 대국 시작",
        "your_turn_human": "당신 차례입니다. 빈 칸을 클릭하세요.",
        "your_turn_online": "보드에서 상대가 둔 위치를 클릭하세요.",
        "ai_first_think": "첫 수를 계산하고 있습니다...",
        "game_over": "대국 종료 ({n}수)",
        "human_win": "승리했습니다!",
        "ai_win": "Hex-Search 2.0 승리",
        "winner_fmt": "승자: {w}",
        "win_chain_note": "황금 승리 경로가 표시되었습니다. 기보 저장 완료.",
        "turn_fmt": "Turn {t} | {actor} ({col})",
        "ai_thinking": "탐색 중...",
        "target_time": "목표 {sec:.1f}초 ({w}스레드)",
        "searching": "탐색 중 {el:.1f}초 / {alloc:.1f}초 ({w}T)",
        "engine_err": "엔진 오류",
        "unknown_err": "알 수 없는 오류",
        "swap_dest": "AI 착수: SWAP -> {dest}",
        "swap_plain": "AI 착수: SWAP",
        "ai_move_human": "AI 착수:",
        "ai_move_online": "AI 추천:",
        "wait_human": "당신 차례입니다. 빈 칸을 클릭하세요.",
        "wait_online": "온라인 보드 착수 후 상대 수를 클릭하세요.",
        "elapsed_fmt": "{el:.2f}초 | {wait}",
        "badge_ponder": "PONDERING",
        "badge_proven": "필승 증명",
        "badge_loss": "필패 판정",
        "badge_ready": "11x11",
        "clock_fixed_start": "고정 {sec:.1f}초/수",
        "clock_v3_start": "V3 시계 {sec:.0f}초",
        "clock_fixed_run": "누적 {spent:.1f}초",
        "clock_v3_run": "시계 {rem:.1f}초 / {tot:.0f}초",
        "tel_start": "{w}스레드 | {clock}",
        "tel_run": "{iters} (+{reused} 재사용) | {clock}",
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
    },
}


def _ui_font(lang: str) -> str:
    return "Malgun Gothic" if lang == "ko" else "Segoe UI"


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
        self._sidebar_width = 412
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

        default_mode = getattr(args, "mode", "human")
        if default_mode not in {"human", "online"}:
            default_mode = "human"
        default_opp = "Human" if (default_mode == "human" and args.opponent in {"Human", "Davis 10"}) else args.opponent
        if default_mode == "human" and args.seconds is not None:
            sec_val = float(args.seconds)
            if sec_val <= 0.7:
                self._preset_key = "beginner"
            elif sec_val <= 3.0:
                self._preset_key = "intermediate"
            else:
                self._preset_key = "strong"
        else:
            self._preset_key = "grandmaster"

        # Tk state variables
        self.var_mode = tk.StringVar(value=default_mode)
        self.var_board_size = tk.StringVar(value="11")
        self.var_preset = tk.StringVar(value=PRESET_LABELS[self.lang][self._preset_key])
        self.var_opponent = tk.StringVar(value=default_opp)
        self.var_side = tk.StringVar(value="first" if self.ai_is_first else "second")
        self.var_swap_rule = tk.StringVar(value=self.swap_rule)
        self.var_clock_mode = tk.StringVar(value="fixed" if args.seconds is not None else "v3")
        self.var_game_seconds = tk.StringVar(value=str(int(args.game_seconds)))
        self.var_fixed_seconds = tk.StringVar(value=str(args.seconds if args.seconds is not None else 2.0))
        self.var_workers = tk.StringVar(value=str(args.workers))
        self.var_show_coords = tk.BooleanVar(value=True)
        self.var_show_numbers = tk.BooleanVar(value=True)
        self.var_transpose = tk.BooleanVar(value=False)
        self.var_ponder = tk.BooleanVar(value=True)

        self._preset_buttons: dict[str, tk.Button] = {}
        self._build_ui()
        self.root.protocol("WM_DELETE_WINDOW", self._on_close)
        if not getattr(args, "_preview_no_engine", False):
            self.start_new_game()

    def _t(self, key: str, **kwargs) -> str:
        text = UI_TEXT[self.lang].get(key, key)
        return text.format(**kwargs) if kwargs else text

    def _px(self, pixels: int, weight: str = "normal", mono: bool = False) -> tuple:
        """Return DPI-independent pixel-sized font tuple so layout never clips across DPI scales."""
        fam = "Consolas" if mono else _ui_font(self.lang)
        return (fam, -pixels, weight) if weight != "normal" else (fam, -pixels)

    def _display_actor(self, name: str) -> str:
        return "Hex-Search 2.0" if name == self.ai_label else name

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
            background=PURPLE_PRIMARY,
            borderwidth=0,
            thickness=4,
        )

        # Top editorial header bar (#4A0070 Manchester Royal Purple + gold bottom hairline)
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
            fg="#FFFFFF",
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

        # Language segmented switch on far right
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

        # Clean player matchup pills in header (compact, zero clipping)
        matchup_box = tk.Frame(header, bg=BG_HEADER)
        matchup_box.pack(side=tk.RIGHT, padx=(0, 16))

        self.red_pill = tk.Frame(matchup_box, bg="#6E1A3C", padx=10, pady=4)
        self.red_pill.pack(side=tk.LEFT, padx=(0, 8))
        self.red_dot = tk.Canvas(self.red_pill, width=10, height=10, bg="#6E1A3C", highlightthickness=0)
        self.red_dot.create_oval(1, 1, 9, 9, fill=HEX_RED_LIGHT, outline="#FFFFFF", width=1)
        self.red_dot.pack(side=tk.LEFT, padx=(0, 6))
        self.lbl_red_player = tk.Label(self.red_pill, text="RED", bg="#6E1A3C", fg="#FFFFFF", font=self._px(12, "bold"))
        self.lbl_red_player.pack(side=tk.LEFT)

        self.blue_pill = tk.Frame(matchup_box, bg="#1D3E75", padx=10, pady=4)
        self.blue_pill.pack(side=tk.LEFT)
        self.blue_dot = tk.Canvas(self.blue_pill, width=10, height=10, bg="#1D3E75", highlightthickness=0)
        self.blue_dot.create_oval(1, 1, 9, 9, fill=HEX_BLUE_LIGHT, outline="#FFFFFF", width=1)
        self.blue_dot.pack(side=tk.LEFT, padx=(0, 6))
        self.lbl_blue_player = tk.Label(self.blue_pill, text="BLUE", bg="#1D3E75", fg="#FFFFFF", font=self._px(12, "bold"))
        self.lbl_blue_player.pack(side=tk.LEFT)

        # Heritage gold hairline under header
        tk.Frame(header_wrap, bg=GOLD_ACCENT, height=3).pack(fill=tk.X)

        # Main workspace container
        main = tk.Frame(self.root, bg=BG_ROOT)
        main.pack(fill=tk.BOTH, expand=True, padx=14, pady=12)

        # Left column: Board stage card
        left = tk.Frame(main, bg=BG_SURFACE, highlightbackground=BORDER_SUBTLE, highlightthickness=1)
        left.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)

        self.canvas = tk.Canvas(left, bg=BG_TINT, highlightthickness=0, cursor="hand2")
        self.canvas.pack(fill=tk.BOTH, expand=True, padx=4, pady=(4, 0))
        self.canvas.bind("<Configure>", lambda _e: self.redraw_board())
        self.canvas.bind("<Motion>", self._on_mouse_move)
        self.canvas.bind("<Leave>", self._on_mouse_leave)
        self.canvas.bind("<Button-1>", self._on_canvas_click)

        # Clean board footer bar
        board_foot = tk.Frame(left, bg=BG_SURFACE, padx=14, pady=7)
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

        # Right sidebar (well-proportioned, zero vertical overflow)
        right = tk.Frame(main, bg=BG_ROOT, width=self._sidebar_width)
        right.pack(side=tk.RIGHT, fill=tk.Y, padx=(14, 0))
        right.pack_propagate(False)

        # Card 1: Status & AI Evaluation
        status_card = tk.Frame(right, bg=BG_SURFACE, highlightbackground=BORDER_SUBTLE, highlightthickness=1)
        status_card.pack(fill=tk.X, pady=(0, 9))
        tk.Frame(status_card, bg=PURPLE_PRIMARY, height=4).pack(fill=tk.X)

        st_body = tk.Frame(status_card, bg=BG_SURFACE, padx=14, pady=11)
        st_body.pack(fill=tk.X)

        st_top = tk.Frame(st_body, bg=BG_SURFACE)
        st_top.pack(fill=tk.X)

        self.lbl_turn_banner = tk.Label(
            st_top, text="Turn 1", bg=BG_SURFACE, fg=INK_MUTED, font=self._px(13, "bold"), anchor="w",
        )
        self.lbl_turn_banner.pack(side=tk.LEFT)

        self.lbl_state_badge = tk.Label(
            st_top, text=self._t("badge_ready"), bg=PURPLE_SOFT, fg=PURPLE_PRIMARY,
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

        # Progress bar container (only packs progress bar visibly during active search)
        self.prog_wrap = tk.Frame(st_body, bg=BG_SURFACE)
        self.progress = ttk.Progressbar(
            self.prog_wrap, mode="determinate", maximum=100, style="Purple.Horizontal.TProgressbar",
        )
        self.progress.pack(fill=tk.X)

        # Winrate bar row
        wr_row = tk.Frame(st_body, bg=BG_SURFACE)
        wr_row.pack(fill=tk.X, pady=(9, 0))
        self.lbl_wr_caption = tk.Label(
            wr_row, text=self._t("winrate_label"), bg=BG_SURFACE, fg=INK_MUTED, font=self._px(12, "bold"),
        )
        self.lbl_wr_caption.pack(side=tk.LEFT)
        self.lbl_winrate = tk.Label(
            wr_row, text=self._t("winrate_empty"), bg=BG_SURFACE, fg=PURPLE_PRIMARY,
            font=self._px(14, "bold", mono=True),
        )
        self.lbl_winrate.pack(side=tk.RIGHT)

        self.wr_canvas = tk.Canvas(st_body, height=9, bg=BG_PILL, highlightthickness=0)
        self.wr_canvas.pack(fill=tk.X, pady=(4, 7))
        self.wr_canvas.bind("<Configure>", lambda _e: self._draw_winrate_bar(self._current_wr()))

        self.lbl_tel_detail = tk.Label(
            st_body, text="", bg=BG_TINT, fg=INK_MUTED, font=self._px(11, mono=True),
            anchor="w", padx=9, pady=5, highlightbackground=BORDER_SUBTLE, highlightthickness=1,
        )
        self.lbl_tel_detail.pack(fill=tk.X)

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
            bg=BG_SURFACE, fg=INK_PRIMARY, activebackground=BG_PILL, activeforeground=PURPLE_DARK,
            disabledforeground=INK_FAINT, relief=tk.FLAT, bd=0, cursor="hand2",
            highlightbackground=BORDER_SUBTLE, highlightthickness=1, font=self._px(12, "bold"), pady=6,
        )
        self.btn_undo.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=(0, 4))

        self.btn_swap = tk.Button(
            sub_acts, text=self._t("btn_swap"), command=self._on_swap_click,
            bg=BG_SURFACE, fg=INK_PRIMARY, activebackground=BG_PILL, activeforeground=PURPLE_DARK,
            disabledforeground=INK_FAINT, relief=tk.FLAT, bd=0, cursor="hand2",
            highlightbackground=BORDER_SUBTLE, highlightthickness=1, font=self._px(12, "bold"), pady=6,
            state=tk.DISABLED,
        )
        self.btn_swap.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=4)

        self.btn_save = tk.Button(
            sub_acts, text=self._t("btn_save"), command=self._on_manual_save,
            bg=BG_SURFACE, fg=PURPLE_PRIMARY, activebackground=BG_PILL, activeforeground=PURPLE_DARK,
            relief=tk.FLAT, bd=0, cursor="hand2",
            highlightbackground=BORDER_SUBTLE, highlightthickness=1, font=self._px(12, "bold"), pady=6,
        )
        self.btn_save.pack(side=tk.LEFT, fill=tk.X, expand=True, padx=(4, 0))

        # Card 3: Compact Match Setup (+ Collapsible Advanced Engine Settings)
        setup_card = tk.Frame(right, bg=BG_SURFACE, highlightbackground=BORDER_SUBTLE, highlightthickness=1)
        setup_card.pack(fill=tk.X, pady=(0, 9))

        setup_body = tk.Frame(setup_card, bg=BG_SURFACE, padx=14, pady=10)
        setup_body.pack(fill=tk.X)

        # Header + Advanced toggle neatly on same line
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
            fg=PURPLE_PRIMARY,
            activebackground=BG_TINT,
            activeforeground=PURPLE_DARK,
            relief=tk.FLAT,
            bd=0,
            cursor="hand2",
            font=self._px(11, "bold"),
            padx=4,
            pady=1,
        )
        self.btn_adv_toggle.pack(side=tk.RIGHT)

        # Mode segmented bar
        mode_row = tk.Frame(setup_body, bg=BG_SURFACE)
        mode_row.pack(fill=tk.X, pady=(0, 6))
        self.lbl_mode = tk.Label(mode_row, text=self._t("lbl_mode"), bg=BG_SURFACE, fg=INK_MUTED, font=self._px(12, "bold"), width=7, anchor="w")
        self.lbl_mode.pack(side=tk.LEFT)
        mode_seg = tk.Frame(mode_row, bg=BG_PILL, padx=2, pady=2)
        mode_seg.pack(side=tk.LEFT, fill=tk.X, expand=True)

        self.btn_mode_human = tk.Button(
            mode_seg, text=self._t("rad_human"), command=lambda: self._select_mode("human"),
            relief=tk.FLAT, bd=0, cursor="hand2", font=self._px(12, "bold"), pady=4,
        )
        self.btn_mode_human.pack(side=tk.LEFT, fill=tk.X, expand=True)
        self.btn_mode_online = tk.Button(
            mode_seg, text=self._t("rad_online"), command=lambda: self._select_mode("online"),
            relief=tk.FLAT, bd=0, cursor="hand2", font=self._px(12, "bold"), pady=4,
        )
        self.btn_mode_online.pack(side=tk.LEFT, fill=tk.X, expand=True)

        # AI Side segmented bar
        side_row = tk.Frame(setup_body, bg=BG_SURFACE)
        side_row.pack(fill=tk.X, pady=(0, 7))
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

        # Single crisp 4-pill Strength row + subtle spec hint line
        preset_hdr = tk.Frame(setup_body, bg=BG_SURFACE)
        preset_hdr.pack(fill=tk.X, pady=(0, 4))
        self.lbl_preset = tk.Label(preset_hdr, text=self._t("lbl_preset"), bg=BG_SURFACE, fg=INK_MUTED, font=self._px(12, "bold"))
        self.lbl_preset.pack(side=tk.LEFT)
        self.lbl_preset_hint = tk.Label(
            preset_hdr, text=PRESET_HINTS[self.lang][self._preset_key],
            bg=BG_SURFACE, fg=INK_FAINT, font=self._px(11),
        )
        self.lbl_preset_hint.pack(side=tk.RIGHT)

        preset_row = tk.Frame(setup_body, bg=BG_SURFACE)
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

        # Collapsible Advanced Drawer (hidden by default for clean minimal UI)
        self.adv_frame = tk.Frame(setup_body, bg=BG_TINT, padx=10, pady=8, highlightbackground=BORDER_SUBTLE, highlightthickness=1)

        adv_r1 = tk.Frame(self.adv_frame, bg=BG_TINT)
        adv_r1.pack(fill=tk.X, pady=2)
        self.lbl_opponent = tk.Label(adv_r1, text=self._t("lbl_opponent"), bg=BG_TINT, fg=INK_MUTED, font=self._px(11), width=8, anchor="w")
        self.lbl_opponent.pack(side=tk.LEFT)
        tk.Entry(
            adv_r1, textvariable=self.var_opponent, bg=BG_SURFACE, fg=INK_PRIMARY,
            insertbackground=PURPLE_PRIMARY, relief=tk.FLAT,
            highlightbackground=BORDER_SUBTLE, highlightthickness=1, font=self._px(11),
        ).pack(side=tk.LEFT, fill=tk.X, expand=True, padx=(0, 8))
        self.lbl_threads = tk.Label(adv_r1, text=self._t("lbl_threads"), bg=BG_TINT, fg=INK_MUTED, font=self._px(11))
        self.lbl_threads.pack(side=tk.LEFT, padx=(0, 4))
        tk.Entry(
            adv_r1, textvariable=self.var_workers, bg=BG_SURFACE, fg=INK_PRIMARY,
            insertbackground=PURPLE_PRIMARY, relief=tk.FLAT, width=4,
            highlightbackground=BORDER_SUBTLE, highlightthickness=1, font=self._px(11, mono=True),
        ).pack(side=tk.LEFT)

        adv_r2 = tk.Frame(self.adv_frame, bg=BG_TINT)
        adv_r2.pack(fill=tk.X, pady=3)
        self.rad_v3 = tk.Radiobutton(
            adv_r2, text=self._t("rad_v3"), variable=self.var_clock_mode, value="v3",
            bg=BG_TINT, fg=INK_PRIMARY, selectcolor=BG_SURFACE, activebackground=BG_TINT, font=self._px(11),
        )
        self.rad_v3.pack(side=tk.LEFT)
        tk.Entry(
            adv_r2, textvariable=self.var_game_seconds, bg=BG_SURFACE, fg=INK_PRIMARY,
            insertbackground=PURPLE_PRIMARY, relief=tk.FLAT, width=5,
            highlightbackground=BORDER_SUBTLE, highlightthickness=1, font=self._px(11, mono=True),
        ).pack(side=tk.LEFT, padx=(2, 10))
        self.rad_fixed = tk.Radiobutton(
            adv_r2, text=self._t("rad_fixed"), variable=self.var_clock_mode, value="fixed",
            bg=BG_TINT, fg=INK_PRIMARY, selectcolor=BG_SURFACE, activebackground=BG_TINT, font=self._px(11),
        )
        self.rad_fixed.pack(side=tk.LEFT)
        tk.Entry(
            adv_r2, textvariable=self.var_fixed_seconds, bg=BG_SURFACE, fg=INK_PRIMARY,
            insertbackground=PURPLE_PRIMARY, relief=tk.FLAT, width=4,
            highlightbackground=BORDER_SUBTLE, highlightthickness=1, font=self._px(11, mono=True),
        ).pack(side=tk.LEFT, padx=(2, 0))

        adv_r3 = tk.Frame(self.adv_frame, bg=BG_TINT)
        adv_r3.pack(fill=tk.X, pady=2)
        self.lbl_swap = tk.Label(adv_r3, text=self._t("lbl_swap"), bg=BG_TINT, fg=INK_MUTED, font=self._px(11), width=8, anchor="w")
        self.lbl_swap.pack(side=tk.LEFT)
        self.rad_pieces = tk.Radiobutton(
            adv_r3, text=self._t("rad_pieces"), variable=self.var_swap_rule, value="swap_pieces",
            bg=BG_TINT, fg=INK_PRIMARY, selectcolor=BG_SURFACE, activebackground=BG_TINT, font=self._px(11),
        )
        self.rad_pieces.pack(side=tk.LEFT)
        self.rad_sides = tk.Radiobutton(
            adv_r3, text=self._t("rad_sides"), variable=self.var_swap_rule, value="swap_sides",
            bg=BG_TINT, fg=INK_PRIMARY, selectcolor=BG_SURFACE, activebackground=BG_TINT, font=self._px(11),
        )
        self.rad_sides.pack(side=tk.LEFT, padx=(8, 0))

        self.chk_ponder = tk.Checkbutton(
            self.adv_frame, text=self._t("chk_ponder"), variable=self.var_ponder,
            command=self._on_ponder_toggle, bg=BG_TINT, fg=PURPLE_DARK, selectcolor=BG_SURFACE,
            activebackground=BG_TINT, activeforeground=PURPLE_DARK, font=self._px(11, "bold"), anchor="w",
        )
        self.chk_ponder.pack(fill=tk.X, pady=(3, 0))

        # Card 4: Move History (spacious, clean, always visible!)
        hist_card = tk.Frame(right, bg=BG_SURFACE, highlightbackground=BORDER_SUBTLE, highlightthickness=1)
        hist_card.pack(fill=tk.BOTH, expand=True)

        hist_hdr = tk.Frame(hist_card, bg=BG_SURFACE, padx=14, pady=8)
        hist_hdr.pack(fill=tk.X)
        self.lbl_history = tk.Label(hist_hdr, text=self._t("lbl_history"), bg=BG_SURFACE, fg=INK_PRIMARY, font=self._px(13, "bold"))
        self.lbl_history.pack(side=tk.LEFT)
        self.lbl_hist_count = tk.Label(
            hist_hdr, text=self._t("moves_count", n=0), bg=BG_PILL, fg=PURPLE_DARK,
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
            selectforeground=PURPLE_DARK,
            relief=tk.FLAT,
            highlightthickness=0,
            font=self._px(12, mono=True),
            activestyle="none",
        )
        sb = tk.Scrollbar(hist_body, orient=tk.VERTICAL, command=self.hist_list.yview)
        self.hist_list.configure(yscrollcommand=sb.set)
        self.hist_list.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        sb.pack(side=tk.RIGHT, fill=tk.Y)

        self._style_interactive_pills()

    # Pill & toggle visual states

    def _style_interactive_pills(self) -> None:
        self.btn_lang_en.configure(
            bg=GOLD_BRIGHT if self.lang == "en" else BG_HEADER_SUB,
            fg=INK_PRIMARY if self.lang == "en" else "#E2D2F0",
            activebackground=GOLD_BRIGHT,
            activeforeground=INK_PRIMARY,
        )
        self.btn_lang_ko.configure(
            bg=GOLD_BRIGHT if self.lang == "ko" else BG_HEADER_SUB,
            fg=INK_PRIMARY if self.lang == "ko" else "#E2D2F0",
            activebackground=GOLD_BRIGHT,
            activeforeground=INK_PRIMARY,
        )

        for btn, active in (
            (self.btn_toggle_coords, self.var_show_coords.get()),
            (self.btn_toggle_nums, self.var_show_numbers.get()),
            (self.btn_toggle_transpose, self.var_transpose.get()),
        ):
            btn.configure(
                bg=PURPLE_SOFT if active else BG_TINT,
                fg=PURPLE_PRIMARY if active else INK_MUTED,
                activebackground=BG_PILL_HOVER,
                activeforeground=PURPLE_DARK,
                highlightbackground=PURPLE_LIGHT if active else BORDER_SUBTLE,
                highlightthickness=1,
            )

        is_human = self.var_mode.get() == "human"
        self.btn_mode_human.configure(
            bg=PURPLE_PRIMARY if is_human else BG_PILL,
            fg="#FFFFFF" if is_human else INK_MUTED,
            activebackground=PURPLE_DARK if is_human else BG_PILL_HOVER,
            activeforeground="#FFFFFF" if is_human else INK_PRIMARY,
        )
        self.btn_mode_online.configure(
            bg=PURPLE_PRIMARY if not is_human else BG_PILL,
            fg="#FFFFFF" if not is_human else INK_MUTED,
            activebackground=PURPLE_DARK if not is_human else BG_PILL_HOVER,
            activeforeground="#FFFFFF" if not is_human else INK_PRIMARY,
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
                bg=PURPLE_SOFT if active else BG_TINT,
                fg=PURPLE_DARK if active else INK_MUTED,
                activebackground=BG_PILL_HOVER,
                activeforeground=PURPLE_DARK,
                highlightbackground=PURPLE_PRIMARY if active else BORDER_SUBTLE,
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
        self._style_interactive_pills()
        self.redraw_board()

    def _toggle_nums(self) -> None:
        self.var_show_numbers.set(not self.var_show_numbers.get())
        self._style_interactive_pills()
        self.redraw_board()

    def _toggle_transpose(self) -> None:
        self.var_transpose.set(not self.var_transpose.get())
        self._style_interactive_pills()
        self._refresh_ui_state()
        self.redraw_board()

    def _select_mode(self, mode: str) -> None:
        self.var_mode.set(mode)
        self._on_mode_change()
        self._style_interactive_pills()

    def _select_side(self, side: str) -> None:
        self.var_side.set(side)
        self._style_interactive_pills()

    def _select_preset_key(self, key: str) -> None:
        self._preset_key = key
        label = PRESET_LABELS[self.lang][key]
        self.var_preset.set(label)
        self.lbl_preset_hint.configure(text=PRESET_HINTS[self.lang][key])
        preset = DIFFICULTY_PRESETS.get(label)
        if preset:
            self.var_clock_mode.set(preset["clock_mode"])
            self.var_fixed_seconds.set(preset["fixed_seconds"])
            self.var_game_seconds.set(preset["game_seconds"])
            self.var_workers.set(preset["workers"])
            self.var_ponder.set(preset["ponder"])
        self._style_interactive_pills()

    def set_language(self, lang: str) -> None:
        if lang not in UI_TEXT or lang == self.lang:
            return
        self.lang = lang
        self.root.title(self._t("title"))
        self.lbl_brand_sub.configure(text=self._t("brand_sub"), font=self._px(11, "bold"))
        self.btn_swap.configure(text=self._t("btn_swap"), font=self._px(12, "bold"))
        self.btn_undo.configure(text=self._t("btn_undo"), font=self._px(12, "bold"))
        self.btn_save.configure(text=self._t("btn_save"), font=self._px(12, "bold"))
        self.btn_new.configure(text=self._t("btn_new"), font=self._px(14, "bold"))
        self.btn_toggle_coords.configure(text=self._t("chk_coords"), font=self._px(12, "bold"))
        self.btn_toggle_nums.configure(text=self._t("chk_nums"), font=self._px(12, "bold"))
        self.btn_toggle_transpose.configure(text=self._t("chk_transpose"), font=self._px(12, "bold"))
        self.chk_ponder.configure(text=self._t("chk_ponder"), font=self._px(11, "bold"))
        self.lbl_wr_caption.configure(text=self._t("winrate_label"), font=self._px(12, "bold"))
        self.lbl_setup_hdr.configure(text=self._t("sec_setup"), font=self._px(13, "bold"))
        self.lbl_mode.configure(text=self._t("lbl_mode"), font=self._px(12, "bold"))
        self.btn_mode_human.configure(text=self._t("rad_human"), font=self._px(12, "bold"))
        self.btn_mode_online.configure(text=self._t("rad_online"), font=self._px(12, "bold"))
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
        self._style_interactive_pills()
        self._refresh_telemetry_labels()
        self.hist_list.delete(0, tk.END)
        for ev in self.history:
            self._append_history_row(ev)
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
        ev = self.last_ai_event
        if ev is None:
            self.lbl_winrate.configure(text=self._t("winrate_empty"), fg=INK_MUTED)
            self._draw_winrate_bar(None)
            clock_desc = (
                self._t("clock_fixed_start", sec=getattr(self, "fixed_seconds", 2.0))
                if getattr(self, "use_fixed_seconds", False)
                else self._t("clock_v3_start", sec=getattr(self, "game_seconds", 300.0))
            )
            self.lbl_tel_detail.configure(
                text=self._t("tel_start", w=getattr(self, "workers", 4), clock=clock_desc)
            )
            self.lbl_state_badge.configure(text=self._t("badge_ready"), bg=PURPLE_SOFT, fg=PURPLE_PRIMARY)
            if self.state is not None and self.state.winner is None and not self.history:
                is_human = self.var_mode.get() == "human"
                self.lbl_ai_move.configure(text=self._t("new_game"), fg=INK_PRIMARY)
                if not self.ai_is_first:
                    self.lbl_think_status.configure(
                        text=self._t("your_turn_human") if is_human else self._t("your_turn_online")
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

        wr_col = GREEN_WIN if wr >= 60.0 else (PURPLE_PRIMARY if wr >= 45.0 else HEX_RED)
        self.lbl_winrate.configure(text=self._t("winrate_fmt", wr=wr), fg=wr_col)
        self._draw_winrate_bar(wr)

        rem = max(0.0, getattr(self, "game_seconds", 300.0) - self.ai_spent)
        clock_str = (
            self._t("clock_fixed_run", spent=self.ai_spent)
            if getattr(self, "use_fixed_seconds", False)
            else self._t("clock_v3_run", rem=rem, tot=getattr(self, "game_seconds", 300.0))
        )
        # Show cumulative visits if last move was an instant 0-iter forced solver mate
        disp_iters = iters if iters > 0 else sum(int(e.get("iterations", 0)) for e in self.history if e.get("actor") == self.ai_label)
        disp_reused = reused_v if iters > 0 else sum(int(e.get("reused_visits", 0)) for e in self.history if e.get("actor") == self.ai_label)
        self.lbl_tel_detail.configure(
            text=self._t("tel_run", iters=_fmt_compact(disp_iters), reused=_fmt_compact(disp_reused), clock=clock_str)
        )

        s_low = solver_st.lower()
        if "win" in s_low:
            self.lbl_state_badge.configure(text=self._t("badge_proven"), bg=GOLD_SOFT, fg=GOLD_TEXT)
        elif "loss" in s_low:
            self.lbl_state_badge.configure(text=self._t("badge_loss"), bg=HEX_RED_SOFT, fg=HEX_RED_DARK)
        elif self.pondering:
            self.lbl_state_badge.configure(text=self._t("badge_ponder"), bg=PURPLE_SOFT, fg=PURPLE_PRIMARY)
        else:
            self.lbl_state_badge.configure(text=self._t("badge_ready"), bg=BG_PILL, fg=INK_MUTED)

        if self.state is not None and self.state.winner is None:
            if move == (-1, -1):
                if self.swap_rule == "swap_pieces" and self.state.swapped_stone is not None:
                    dest = format_algebraic(self.state.swapped_stone).upper()
                    self.lbl_ai_move.configure(text=self._t("swap_dest", dest=dest), fg=PURPLE_PRIMARY)
                else:
                    self.lbl_ai_move.configure(text=self._t("swap_plain"), fg=PURPLE_PRIMARY)
            else:
                prefix = self._t("ai_move_human") if self.var_mode.get() == "human" else self._t("ai_move_online")
                self.lbl_ai_move.configure(text=f"{prefix} {alg.upper()}", fg=PURPLE_PRIMARY)
            wait_msg = self._t("wait_human") if self.var_mode.get() == "human" else self._t("wait_online")
            self.lbl_think_status.configure(text=self._t("elapsed_fmt", el=elapsed, wait=wait_msg))

    # Preset and mode handlers

    def _on_mode_change(self) -> None:
        if self.var_mode.get() == "human":
            if self.var_opponent.get() in {"", "Davis 10", "MoHex 3", "MoHex 6", "OnlineOpponent"}:
                self.var_opponent.set("Human")
        else:
            if self.var_opponent.get() in {"", "Human"}:
                self.var_opponent.set("MoHex 6")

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
            not self.var_ponder.get()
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

    def _current_budget_cfg(self) -> tuple[bool, float, float, int, dict]:
        use_fixed = self.var_clock_mode.get() == "fixed"
        try:
            game_secs = max(10.0, float(self.var_game_seconds.get()))
        except ValueError:
            game_secs = 300.0
        try:
            fixed_secs = max(0.1, float(self.var_fixed_seconds.get()))
        except ValueError:
            fixed_secs = 2.0
        try:
            workers = max(1, min(32, int(self.var_workers.get())))
        except ValueError:
            workers = int(self.args.workers)
        budget_cfg = {
            "mode": "time" if use_fixed else "game_time",
            "game_seconds": game_secs,
            "expected_actor_moves": int(self.args.expected_moves),
            "minimum_future_actor_moves": 8,
            "io_reserve_seconds": 0.05,
            "response_margin_seconds": 5.0,
            "response_timeout": max(30.0, (fixed_secs if use_fixed else 30.0) + 15.0),
        }
        return (use_fixed, game_secs, fixed_secs, workers, budget_cfg)

    def start_new_game(self) -> None:
        self.session_token += 1
        self.thinking = False
        self._set_progress_visible(False)
        self._close_engine()
        game_seed = int(self.args.seed) + (self.session_token - 1) * 17

        self.size = 11
        self.opp_label = self.var_opponent.get().strip() or ("Human" if self.var_mode.get() == "human" else "Opponent")
        self.ai_is_first = self.var_side.get() == "first"
        self.swap_rule = self.var_swap_rule.get()
        self.red_name = self.ai_label if self.ai_is_first else self.opp_label
        self.blue_name = self.opp_label if self.ai_is_first else self.ai_label

        use_fixed, game_secs, fixed_secs, workers, budget_cfg = self._current_budget_cfg()
        self.use_fixed_seconds = use_fixed
        self.game_seconds = game_secs
        self.fixed_seconds = fixed_secs
        self.workers = workers
        self.budget_cfg = budget_cfg

        cmd = [
            str(self.exe),
            "--policy", self.args.policy,
            "--workers", str(workers),
            "--game-seconds", str(game_secs),
            "--node-cap", str(self.args.node_cap),
            "--memory-mb", str(self.args.memory_mb),
            "--shared-tree", str(1 if workers > 1 else 0),
            "--solver", "1",
            "--two-dist", "1",
            "--pat-prior", "1",
            "--pat-temp", str(self.args.pat_temp),
            "--opening-book", "1",
            "--swap", str(self.args.swap),
            "--seed", str(game_seed),
        ]
        if use_fixed:
            cmd += ["--seconds", str(fixed_secs)]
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

    def load_record_preview(self, record: dict, up_to_turn: int | None = None) -> None:
        """Load a saved match record into the GUI without launching a live engine (for visual inspection)."""
        self.size = int(record.get("board_size", 11))
        self.ai_is_first = record.get("ai_side", "first") == "first"
        self.opp_label = str(record.get("opponent", "MoHex 6"))
        self.swap_rule = "swap_pieces"
        self.var_mode.set("online")
        self.var_side.set("first" if self.ai_is_first else "second")
        self.var_opponent.set(self.opp_label)
        self.use_fixed_seconds = False
        self.game_seconds = 300.0
        self.workers = 12
        self._preset_key = "grandmaster"
        self.var_preset.set(PRESET_LABELS[self.lang][self._preset_key])
        self.lbl_preset_hint.configure(text=PRESET_HINTS[self.lang][self._preset_key])

        raw_ai = record["red"] if self.ai_is_first else record["blue"]
        self.red_name = self.ai_label if self.ai_is_first else self.opp_label
        self.blue_name = self.opp_label if self.ai_is_first else self.ai_label

        moves = record.get("moves", [])
        if up_to_turn is not None:
            moves = moves[:up_to_turn]

        self.history = []
        for m in moves:
            ev = dict(m)
            if ev.get("actor") == raw_ai:
                ev["actor"] = self.ai_label
            self.history.append(ev)
        self.saved_for_game = True
        self._set_progress_visible(False)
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
        self.hist_list.delete(0, tk.END)
        for ev in self.history:
            self._append_history_row(ev)

    def _append_history_row(self, ev: dict) -> None:
        tag = "AI" if ev["actor"] == self.ai_label else (self._t("tag_me") if self.var_mode.get() == "human" else self._t("tag_opp"))
        extra = ""
        if "winrate_pct" in ev:
            wr = 100.0 if "win" in str(ev.get("solver_status", "")).lower() else float(ev["winrate_pct"])
            extra = f" | {wr:5.1f}% ({ev['response_seconds']:.1f}s)"
        self.hist_list.insert(tk.END, f" #{ev['turn']:2d} [{ev['colour']}] {tag:3s} {ev['algebraic'].upper():4s}{extra}")
        self.hist_list.see(tk.END)

    def _refresh_ui_state(self) -> None:
        if self.state is None:
            return
        red_p = self._display_actor(self.state.players[Colour.RED])
        blue_p = self._display_actor(self.state.players[Colour.BLUE])
        tr = self.var_transpose.get()
        self.lbl_red_player.configure(text=f"RED: {red_p}", font=self._px(12, "bold"))
        self.lbl_blue_player.configure(text=f"BLUE: {blue_p}", font=self._px(12, "bold"))
        self.lbl_footer_hint.configure(text=self._t("footer_hint_tr" if tr else "footer_hint"), font=self._px(12))
        self.lbl_hist_count.configure(text=self._t("moves_count", n=len(self.history)))

        if self.state.winner is not None:
            self.lbl_turn_banner.configure(text=self._t("game_over", n=len(self.history)), fg=GREEN_WIN)
            if self.var_mode.get() == "human":
                win_msg = self._t("human_win") if self.state.winner != self.ai_label else self._t("ai_win")
            else:
                win_msg = self._t("winner_fmt", w=self._display_actor(self.state.winner))
            self.lbl_ai_move.configure(text=win_msg, fg=GREEN_WIN)
            self.lbl_think_status.configure(text=self._t("win_chain_note"))
            self.lbl_state_badge.configure(text=self._t("badge_proven"), bg=GOLD_SOFT, fg=GOLD_TEXT)
            self.btn_swap.configure(state=tk.DISABLED)
            self.btn_undo.configure(state=tk.NORMAL if self.history else tk.DISABLED)
            if not self.saved_for_game:
                self._save_record(silent=True)
                self.saved_for_game = True
            return

        actor = self._display_actor(self.state.actor)
        col_name = "RED" if self.state.colour == Colour.RED else "BLUE"
        is_ai_turn = self.state.actor == self.ai_label
        self.lbl_turn_banner.configure(
            text=self._t("turn_fmt", t=self.state.turn, actor=actor, col=col_name),
            fg=HEX_RED if self.state.colour == Colour.RED else HEX_BLUE,
        )
        can_swap = (not self.thinking) and (not is_ai_turn) and (self.state.turn == 2) and (int(self.args.swap) == 1)
        self.btn_swap.configure(state=tk.NORMAL if can_swap else tk.DISABLED)
        self.btn_undo.configure(state=tk.DISABLED if self.thinking or not self.history else tk.NORMAL)

    # AI background search

    def _maybe_trigger_ai(self) -> None:
        if self.state is None or self.state.winner is not None or self.thinking:
            return
        if self.state.actor != self.ai_label or self.engine is None:
            return

        self.thinking = True
        self.pondering = False
        token = self.session_token
        alloc = move_budget(self.budget_cfg, self.ai_spent, self.ai_requests)
        msg = self.state.message()
        if not self.use_fixed_seconds:
            msg = (
                "V3" + msg[2:] + ";"
                + format(alloc["assigned_search_seconds"], ".17g") + ";"
                + format(alloc["remaining_seconds"], ".17g")
            )
            self.think_alloc = float(alloc["assigned_search_seconds"])
        else:
            self.think_alloc = float(self.fixed_seconds)

        timeout = max(30.0, float(alloc["timeout_seconds"]) + 10.0)
        self.think_start = time.perf_counter()
        self.progress["value"] = 0
        self._set_progress_visible(True)
        self.lbl_ai_move.configure(text=self._t("ai_thinking"), fg=PURPLE_PRIMARY)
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
        self.root.after(50, lambda: self._tick_thinking(token))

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
            self.lbl_ai_move.configure(text=self._t("engine_err"), fg=HEX_RED)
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

    def _on_mouse_move(self, event) -> None:
        if self.state is None or self.state.winner is not None or self.thinking:
            return
        if self.state.actor == self.ai_label:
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
        if self.state.actor == self.ai_label:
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
        if self.state.actor == self.ai_label or self.state.turn != 2:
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
        self._refresh_ui_state()
        self.redraw_board()
        self._maybe_trigger_ai()

    def _on_undo_click(self) -> None:
        if self.thinking or not self.history:
            return
        self._stop_ponder()
        if len(self.history) >= 2 and self.history[-1]["actor"] == self.ai_label:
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
        safe_opp = "".join(ch if ch.isalnum() or ch in "-_" else "_" for ch in self.opp_label).strip("_") or "opponent"
        stem = f"{ts}_{safe_opp}_{'first' if self.ai_is_first else 'second'}"
        winner = self.state.winner
        record = {
            "schema_version": 1,
            "timestamp_utc": ts,
            "board_size": self.size,
            "red": self.red_name,
            "blue": self.blue_name,
            "ai_side": "first" if self.ai_is_first else "second",
            "opponent": self.opp_label,
            "status": "completed" if winner else "in_progress",
            "winner": winner,
            "winning_colour": Colour.get_char(self.state.board.get_winner()) if winner else None,
            "turns": len(self.history),
            "moves": self.history,
            "final_board": self.state.board_text(),
            "engine_command": self.engine_cmd,
            "executable_sha256": sha256(self.exe),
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

    # Canvas rendering

    def _layout(self) -> tuple[float, float, float]:
        w = max(320.0, float(self.canvas.winfo_width()))
        h = max(320.0, float(self.canvas.winfo_height()))
        return compute_board_layout(w, h, self.size, padding=62.0)

    def _pixel_to_cell(self, px: float, py: float) -> tuple[int, int] | None:
        r, ox, oy = self._layout()
        return hit_test_hex(px, py, self.size, r, ox, oy, transpose=self.var_transpose.get())

    def _draw_winrate_bar(self, wr: float | None) -> None:
        c = self.wr_canvas
        c.delete("all")
        w = max(180, c.winfo_width() or 340)
        h = 9
        c.create_rectangle(0, 0, w, h, fill=BG_PILL, outline="")
        if wr is not None:
            frac = max(0.0, min(1.0, wr / 100.0))
            fill_col = GREEN_WIN if wr >= 60.0 else (PURPLE_PRIMARY if wr >= 45.0 else HEX_RED)
            fill_w = max(3, int(w * frac)) if frac > 0 else 0
            if fill_w > 0:
                c.create_rectangle(0, 0, fill_w, h, fill=fill_col, outline="")
        c.create_line(w * 0.5, 0, w * 0.5, h, fill=BG_SURFACE, width=2)

    def redraw_board(self) -> None:
        if self.state is None:
            return
        c = self.canvas
        c.delete("all")
        radius, ox, oy = self._layout()
        tr = self.var_transpose.get()
        n = self.size

        tl = hex_center(0, 0, radius, ox, oy, tr)
        tr_pt = hex_center(0, n - 1, radius, ox, oy, tr)
        bl = hex_center(n - 1, 0, radius, ox, oy, tr)
        br = hex_center(n - 1, n - 1, radius, ox, oy, tr)

        # Exact parallel-edged rhombus board mat with uniform margin outside all 4 rails
        shift_x = radius * 1.62
        my = radius * 1.54
        slope_dx = my / math.sqrt(3.0)
        if not tr:
            mat_pts = [
                tl[0] - shift_x - slope_dx, tl[1] - my,
                tr_pt[0] + shift_x - slope_dx, tr_pt[1] - my,
                br[0] + shift_x + slope_dx, br[1] + my,
                bl[0] - shift_x + slope_dx, bl[1] + my,
            ]
        else:
            mat_pts = [
                tl[0] - shift_x - slope_dx, tl[1] - my,
                bl[0] + shift_x - slope_dx, bl[1] - my,
                br[0] + shift_x + slope_dx, br[1] + my,
                tr_pt[0] - shift_x + slope_dx, tr_pt[1] + my,
            ]
        shadow_pts = [v + (5.0 if i % 2 == 1 else 3.0) for i, v in enumerate(mat_pts)]
        c.create_polygon(shadow_pts, fill=BOARD_MAT_SHADOW, outline="")
        c.create_polygon(mat_pts, fill=BOARD_MAT, outline=BOARD_MAT_BORDER, width=1.5)

        # Layered Red & Blue goal rails cleanly separated from cell vertices and axis labels
        def edge_rail(p0, p1, main_col: str, dark_col: str) -> None:
            w_outer = max(7, int(radius * 0.36))
            w_inner = max(4, int(radius * 0.22))
            c.create_line(p0[0], p0[1], p1[0], p1[1], fill=dark_col, width=w_outer, capstyle=tk.ROUND)
            c.create_line(p0[0], p0[1], p1[0], p1[1], fill=main_col, width=w_inner, capstyle=tk.ROUND)

        off_h = radius * 1.18
        off_s = radius * 1.24
        if not tr:
            edge_rail((tl[0] - radius * 0.45, tl[1] - off_h), (tr_pt[0] + radius * 0.45, tr_pt[1] - off_h), HEX_RED, HEX_RED_DARK)
            edge_rail((bl[0] - radius * 0.45, bl[1] + off_h), (br[0] + radius * 0.45, br[1] + off_h), HEX_RED, HEX_RED_DARK)
            edge_rail((tl[0] - off_s, tl[1] - radius * 0.28), (bl[0] - off_s, bl[1] + radius * 0.28), HEX_BLUE, HEX_BLUE_DARK)
            edge_rail((tr_pt[0] + off_s, tr_pt[1] - radius * 0.28), (br[0] + off_s, br[1] + radius * 0.28), HEX_BLUE, HEX_BLUE_DARK)
        else:
            edge_rail((tl[0] - off_s, tl[1] - radius * 0.28), (tr_pt[0] - off_s, tr_pt[1] + radius * 0.28), HEX_RED, HEX_RED_DARK)
            edge_rail((bl[0] + off_s, bl[1] - radius * 0.28), (br[0] + off_s, br[1] + radius * 0.28), HEX_RED, HEX_RED_DARK)
            edge_rail((tl[0] - radius * 0.45, tl[1] - off_h), (bl[0] + radius * 0.45, bl[1] - off_h), HEX_BLUE, HEX_BLUE_DARK)
            edge_rail((tr_pt[0] - radius * 0.45, tr_pt[1] + off_h), (br[0] + radius * 0.45, br[1] + off_h), HEX_BLUE, HEX_BLUE_DARK)

        # Compute move numbers & winning chain
        move_num: dict[tuple[int, int], int] = {}
        last_pos: tuple[int, int] | None = None
        for ev in self.history:
            mv = tuple(ev["move"])
            if mv == (-1, -1):
                if self.swap_rule == "swap_pieces" and last_pos is not None:
                    r0, c0 = last_pos
                    move_num.pop((r0, c0), None)
                    swapped = (c0, r0)
                    move_num[swapped] = ev["turn"]
                    last_pos = swapped
            else:
                move_num[mv] = ev["turn"]
                last_pos = mv

        win_path: list[tuple[int, int]] = []
        if self.state.winner is not None:
            wc = self.state.board.get_winner()
            if wc is not None:
                win_path = list(self.state.board.winning_path(wc))
        win_cells = set(win_path)

        show_coords = self.var_show_coords.get()
        show_nums = self.var_show_numbers.get()
        font_coord = ("Consolas", -max(10, int(radius * 0.44)))
        font_num = ("Segoe UI", -max(11, int(radius * 0.56)), "bold")
        font_axis = ("Consolas", -max(12, int(radius * 0.56)), "bold")

        # Coordinate axes cleanly outside the mat border
        lbl_h = radius * 1.98
        lbl_s = radius * 2.15
        for col in range(n):
            lbl = chr(ord("a") + col)
            p_top = hex_center(0, col, radius, ox, oy, tr)
            p_bot = hex_center(n - 1, col, radius, ox, oy, tr)
            if not tr:
                c.create_text(p_top[0], p_top[1] - lbl_h, text=lbl, fill=HEX_RED_DARK, font=font_axis)
                c.create_text(p_bot[0], p_bot[1] + lbl_h, text=lbl, fill=HEX_RED_DARK, font=font_axis)
            else:
                c.create_text(p_top[0] - lbl_s, p_top[1], text=lbl, fill=HEX_RED_DARK, font=font_axis)
                c.create_text(p_bot[0] + lbl_s, p_bot[1], text=lbl, fill=HEX_RED_DARK, font=font_axis)

        for row in range(n):
            lbl = str(row + 1)
            p_left = hex_center(row, 0, radius, ox, oy, tr)
            p_right = hex_center(row, n - 1, radius, ox, oy, tr)
            if not tr:
                c.create_text(p_left[0] - lbl_s, p_left[1], text=lbl, fill=HEX_BLUE_DARK, font=font_axis)
                c.create_text(p_right[0] + lbl_s, p_right[1], text=lbl, fill=HEX_BLUE_DARK, font=font_axis)
            else:
                c.create_text(p_left[0], p_left[1] - lbl_h, text=lbl, fill=HEX_BLUE_DARK, font=font_axis)
                c.create_text(p_right[0], p_right[1] + lbl_h, text=lbl, fill=HEX_BLUE_DARK, font=font_axis)

        # Pass 1: Crisp hexagonal board tiles
        for r in range(n):
            for col in range(n):
                cx, cy = hex_center(r, col, radius, ox, oy, tr)
                tile_col = self.state.board.tiles[r][col].colour
                is_hover = self.hover_cell == (r, col) and tile_col is None
                is_last = last_pos == (r, col)
                is_win = (r, col) in win_cells

                tile_fill = CELL_HOVER if is_hover else CELL_EMPTY
                if is_win:
                    tile_fill = GOLD_SOFT
                elif is_last and tile_col is not None:
                    tile_fill = PURPLE_SOFT

                tile_outline = PURPLE_PRIMARY if is_hover else (GOLD_ACCENT if is_win else CELL_BORDER)
                tile_w = 2.0 if (is_hover or is_win) else 1.15
                verts = hex_vertices(cx, cy, radius * 0.96)
                c.create_polygon(verts, fill=tile_fill, outline=tile_outline, width=tile_w)

                if tile_col is None and not is_hover:
                    inner_verts = hex_vertices(cx, cy, radius * 0.80)
                    c.create_polygon(inner_verts, fill=CELL_EMPTY_INNER, outline="")

                if is_hover:
                    ghost_r = radius * 0.64
                    ghost_col = HEX_RED if self.state.colour == Colour.RED else HEX_BLUE
                    c.create_oval(
                        cx - ghost_r, cy - ghost_r, cx + ghost_r, cy + ghost_r,
                        outline=ghost_col, width=2.2, dash=(4, 2),
                    )

                if tile_col is None and show_coords:
                    c.create_text(
                        cx, cy,
                        text=format_algebraic((r, col)),
                        fill=PURPLE_DARK if is_hover else INK_FAINT,
                        font=font_coord,
                    )

        # Pass 2: Winning connection gold thread underneath stones
        if len(win_path) >= 2:
            flat_pts: list[float] = []
            for wr, wc_idx in win_path:
                wx, wy = hex_center(wr, wc_idx, radius, ox, oy, tr)
                flat_pts.extend([wx, wy])
            c.create_line(
                *flat_pts, fill=INK_PRIMARY, width=max(5.5, radius * 0.28),
                capstyle=tk.ROUND, joinstyle=tk.ROUND,
            )
            c.create_line(
                *flat_pts, fill=GOLD_BRIGHT, width=max(3.2, radius * 0.18),
                capstyle=tk.ROUND, joinstyle=tk.ROUND,
            )

        # Pass 3: Sculpted Red & Blue stones with drop shadow and specular sheen
        stone_r = radius * 0.74
        for r in range(n):
            for col in range(n):
                tile_col = self.state.board.tiles[r][col].colour
                if tile_col is None:
                    continue
                cx, cy = hex_center(r, col, radius, ox, oy, tr)
                is_last = last_pos == (r, col)
                is_win = (r, col) in win_cells

                if tile_col == Colour.RED:
                    main_c, dark_c, light_c, spec_c = HEX_RED, HEX_RED_DARK, HEX_RED_LIGHT, HEX_RED_SPEC
                else:
                    main_c, dark_c, light_c, spec_c = HEX_BLUE, HEX_BLUE_DARK, HEX_BLUE_LIGHT, HEX_BLUE_SPEC

                sx, sy = cx + radius * 0.06, cy + radius * 0.09
                c.create_oval(sx - stone_r, sy - stone_r, sx + stone_r, sy + stone_r, fill=STONE_SHADOW, outline="")

                c.create_oval(
                    cx - stone_r, cy - stone_r, cx + stone_r, cy + stone_r,
                    fill=main_c, outline=dark_c, width=1.6,
                )
                hi_r = stone_r * 0.78
                c.create_oval(
                    cx - hi_r - radius * 0.04, cy - hi_r - radius * 0.05,
                    cx + hi_r - radius * 0.04, cy + hi_r - radius * 0.05,
                    fill=light_c, outline="",
                )
                mid_r = stone_r * 0.68
                c.create_oval(
                    cx - mid_r + radius * 0.03, cy - mid_r + radius * 0.04,
                    cx + mid_r + radius * 0.03, cy + mid_r + radius * 0.04,
                    fill=main_c, outline="",
                )
                sp_r = max(1.8, radius * 0.11)
                sp_x, sp_y = cx - stone_r * 0.38, cy - stone_r * 0.38
                c.create_oval(sp_x - sp_r, sp_y - sp_r, sp_x + sp_r, sp_y + sp_r, fill=spec_c, outline="")

                if is_win:
                    wr_r = stone_r * 1.06
                    c.create_oval(cx - wr_r, cy - wr_r, cx + wr_r, cy + wr_r, outline=GOLD_BRIGHT, width=2.8)
                elif is_last:
                    lr_r = stone_r * 1.08
                    c.create_oval(cx - lr_r, cy - lr_r, cx + lr_r, cy + lr_r, outline=PURPLE_PRIMARY, width=2.6)
                    in_r = stone_r * 0.90
                    c.create_oval(cx - in_r, cy - in_r, cx + in_r, cy + in_r, outline=GOLD_BRIGHT, width=1.8)

                if show_nums and (r, col) in move_num:
                    c.create_text(cx, cy + 0.5, text=str(move_num[(r, col)]), fill="#FFFFFF", font=font_num)


def run_battle_gui(args) -> None:
    root = tk.Tk()
    HexBattleGUI(root, args)
    root.mainloop()
