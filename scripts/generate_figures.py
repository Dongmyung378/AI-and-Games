"""Deterministic zero-dependency SVG figure generator from verified JSON/SGF engine records.

Visual language: University of Manchester editorial publication palette (Manchester Royal Purple #660099,
heritage brass gold #C69214/#E8B931, warm archival lilac paper #F6F3F9, tactile Red & Blue Hex boards).
Generates both English (`assets/`) and Korean (`assets/ko/` + optional portfolio dir) figure sets.
"""
from __future__ import annotations

import argparse
from html import escape
import json
import math
from pathlib import Path
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from hexai.battle import BattleReferee
from hexai.referee import Colour

# University of Manchester Editorial Palette (#660099 HEX Project Main Theme)
PAPER = "#F6F3F9"
SURFACE = "#FFFFFF"
SURFACE_TINT = "#FAF8FC"
SURFACE_GOLD = "#FCF9F0"
RULE = "#DDD4E6"
GRID = "#E9E3F0"
INK = "#23192D"
MUTED = "#5E566A"
FAINT = "#8A8196"

UOM_PURPLE = "#660099"
UOM_PURPLE_DARK = "#4A0070"
UOM_PURPLE_SOFT = "#EFE6F7"
UOM_PURPLE_MID = "#8A4FB0"
UOM_GOLD_TEXT = "#9B6F06"
UOM_GOLD_BAR = "#C69214"
UOM_GOLD_CHAIN = "#E8B931"
UOM_GOLD_ON_DARK = "#F5CC4D"

# Classic tactile Red & Blue 3D beveled full-hexagon tile tones (matching Hex-Search 2.0 GUI)
HEX_RED = "#C4323D"
HEX_RED_DARK = "#781720"
HEX_RED_TOP = "#D33E4A"
HEX_RED_EDGE = "#961A23"
HEX_RED_HI = "#E6606B"
HEX_BLUE = "#2369BD"
HEX_BLUE_DARK = "#123C73"
HEX_BLUE_TOP = "#2E78CF"
HEX_BLUE_EDGE = "#124682"
HEX_BLUE_HI = "#5A9EEB"
HEX_EMPTY = "#221B30"
HEX_EMPTY_INNER = "#29213A"
HEX_EMPTY_STROKE = "#3B2F52"
HEX_SEAM = "#120D1C"
STONE_SHADOW = "#0C0816"
ROSE_MUTED = "#B04A56"
ROSE_BG = "#F9EFF0"
TRACK_BG = "#F0EBF5"

FONT_EN = "Inter, 'Segoe UI', -apple-system, BlinkMacSystemFont, Helvetica, Arial, sans-serif"
FONT_KO = "'Noto Sans KR', 'Malgun Gothic', 'Apple SD Gothic Neo', 'Segoe UI', sans-serif"
MONO = "'JetBrains Mono', Consolas, 'Courier New', monospace"


def _hex_to_rgb(hx: str) -> tuple[int, int, int]:
    hx = hx.lstrip("#")
    return (int(hx[0:2], 16), int(hx[2:4], 16), int(hx[4:6], 16))


def _lerp_hex(a: str, b: str, t: float) -> str:
    ra, ga, ba = _hex_to_rgb(a)
    rb, gb, bb = _hex_to_rgb(b)
    return f"#{int(round(ra + (rb - ra) * t)):02X}{int(round(ga + (gb - ga) * t)):02X}{int(round(ba + (bb - ba) * t)):02X}"


def _poly_pts(pts: list[tuple[float, float]]) -> str:
    return " ".join(f"{x:.1f},{y:.1f}" for x, y in pts)


def hex_vertex_pairs(cx: float, cy: float, r: float) -> list[tuple[float, float]]:
    return [
        (cx + r * math.cos(math.radians(60 * i - 30)),
         cy + r * math.sin(math.radians(60 * i - 30)))
        for i in range(6)
    ]


def hex_pts(cx: float, cy: float, r: float) -> str:
    return _poly_pts(hex_vertex_pairs(cx, cy, r))


def hex_pos(row: int, col: int, r: float, ox: float, oy: float) -> tuple[float, float]:
    dx = math.sqrt(3.0) * r
    dy = 1.5 * r
    return (ox + col * dx + row * dx * 0.5, oy + row * dy)


def _compute_border_frame_polygons(
    n: int, r: float, ox: float, oy: float
) -> tuple[list[tuple[float, float]], list[tuple[float, float]], list[tuple[float, float]], list[tuple[float, float]]]:
    """Build 4 interlocking hex-hugging Red & Blue border polygons with clean mitred corners."""
    ri = r * 1.01

    def pv(dr: int, dc: int, idx: int) -> tuple[float, float]:
        cx, cy = hex_pos(dr, dc, r, ox, oy)
        ang = math.radians(60 * idx - 30)
        return (cx + ri * math.cos(ang), cy + ri * math.sin(ang))

    tl_in = pv(0, 0, 4)
    br_in = pv(n - 1, n - 1, 1)
    tr_v5, tr_v0 = pv(0, n - 1, 5), pv(0, n - 1, 0)
    tr_in = ((tr_v5[0] + tr_v0[0]) * 0.5, (tr_v5[1] + tr_v0[1]) * 0.5)
    bl_v2, bl_v3 = pv(n - 1, 0, 2), pv(n - 1, 0, 3)
    bl_in = ((bl_v2[0] + bl_v3[0]) * 0.5, (bl_v2[1] + bl_v3[1]) * 0.5)

    band = r * 0.54
    y_top = hex_pos(0, 0, r, ox, oy)[1] - ri - band
    y_bot = hex_pos(n - 1, 0, r, ox, oy)[1] + ri + band

    inv_sqrt3 = 1.0 / math.sqrt(3.0)
    half_w = math.sqrt(3.0) * 0.5 * ri
    shift_side = half_w + band * (2.0 * inv_sqrt3)

    c00 = hex_pos(0, 0, r, ox, oy)
    c0n = hex_pos(0, n - 1, r, ox, oy)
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


def svg_header(w: int, h: int, title: str, desc: str, lang: str) -> list[str]:
    font = FONT_KO if lang == "ko" else FONT_EN
    return [
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" role="img" aria-labelledby="title desc">',
        f'<title id="title">{escape(title)}</title>',
        f'<desc id="desc">{escape(desc)}</desc>',
        f'<style>text{{font-family:{font};font-variant-numeric:tabular-nums}}.mono{{font-family:{MONO}}}</style>',
        f'<rect width="{w}" height="{h}" fill="{PAPER}"/>',
    ]


def _draw_beveled_hex_tile_svg(
    cx: float, cy: float, r: float, c_dark: str, c_mid: str, c_top: str, c_hi: str
) -> list[str]:
    """Emit precision-milled 3D beveled full-hexagon gemstone tile SVG primitives."""
    out: list[str] = []
    # Dark recessed grout outline separating adjacent tiles
    out.append(f'<polygon points="{hex_pts(cx, cy, r * 0.96)}" fill="{HEX_SEAM}"/>')

    outer_v = hex_vertex_pairs(cx, cy, r * 0.925)
    top_v = hex_vertex_pairs(cx - r * 0.02, cy - r * 0.025, r * 0.75)

    facets = [
        _lerp_hex(c_dark, c_mid, 0.35),
        c_dark,
        _lerp_hex(c_dark, c_mid, 0.28),
        _lerp_hex(c_mid, c_hi, 0.42),
        _lerp_hex(c_mid, c_hi, 0.80),
        _lerp_hex(c_mid, c_hi, 0.58),
    ]
    for i in range(6):
        j = (i + 1) % 6
        out.append(f'<polygon points="{_poly_pts([outer_v[i], outer_v[j], top_v[j], top_v[i]])}" fill="{facets[i]}"/>')

    # Raised top face + subtle glossy diagonal upper sheen + crisp ridge highlight
    out.append(f'<polygon points="{_poly_pts(top_v)}" fill="{c_top}"/>')
    sheen = [
        top_v[3], top_v[4], top_v[5], top_v[0],
        ((top_v[0][0] + top_v[3][0]) * 0.5, (top_v[0][1] + top_v[3][1]) * 0.5 - r * 0.04),
    ]
    out.append(f'<polygon points="{_poly_pts(sheen)}" fill="{c_hi}" fill-opacity="0.22"/>')
    ridge = f"{top_v[3][0]:.1f},{top_v[3][1]:.1f} {top_v[4][0]:.1f},{top_v[4][1]:.1f} {top_v[5][0]:.1f},{top_v[5][1]:.1f} {top_v[0][0]:.1f},{top_v[0][1]:.1f}"
    out.append(f'<polyline points="{ridge}" fill="none" stroke="{c_hi}" stroke-opacity="0.60" stroke-width="{max(0.7, r * 0.065):.2f}" stroke-linecap="round" stroke-linejoin="round"/>')
    return out


def render_hex_board_svg(
    st: BattleReferee,
    ox: float,
    oy: float,
    r: float,
    win_path: list[tuple[int, int]],
    last_mv: tuple[int, int] | None = None,
    swapped_pos: tuple[int, int] | None = None,
    show_labels: bool = True,
) -> list[str]:
    """Render Hex-Search 2.0 dark-bed 3D beveled full-hexagon board with interlocking Red/Blue borders and seam-clasped gold win chain."""
    n = st.board.size
    win_set = set(win_path)
    has_win_chain = len(win_path) >= 2
    out: list[str] = []

    top_p, right_p, bot_p, left_p = _compute_border_frame_polygons(n, r, ox, oy)
    outer_quad = [top_p[0], top_p[1], bot_p[0], bot_p[1]]

    # Subtle elevation shadow & dark obsidian-plum board bed behind interlocking frames
    sh_quad = [(x + r * 0.16, y + r * 0.24) for x, y in outer_quad]
    out.append(f'<polygon points="{_poly_pts(sh_quad)}" fill="{STONE_SHADOW}" fill-opacity="0.24"/>')
    out.append(f'<polygon points="{_poly_pts(outer_quad)}" fill="#161124"/>')

    # 4 interlocking hex-hugging mitred Red (Top/Bottom) & Blue (Left/Right) border frames
    frames = [
        (top_p, HEX_RED, HEX_RED_HI),
        (bot_p, HEX_RED, HEX_RED_HI),
        (left_p, HEX_BLUE, HEX_BLUE_HI),
        (right_p, HEX_BLUE, HEX_BLUE_HI),
    ]
    edge_w = max(1.0, r * 0.10)
    seam_w = max(0.9, r * 0.09)
    for poly, fcol, ecol in frames:
        out.append(f'<polygon points="{_poly_pts(poly)}" fill="{fcol}"/>')
        out.append(f'<line x1="{poly[0][0]:.1f}" y1="{poly[0][1]:.1f}" x2="{poly[1][0]:.1f}" y2="{poly[1][1]:.1f}" stroke="{ecol}" stroke-width="{edge_w:.2f}"/>')
        out.append(f'<line x1="{poly[0][0]:.1f}" y1="{poly[0][1]:.1f}" x2="{poly[-1][0]:.1f}" y2="{poly[-1][1]:.1f}" stroke="#161124" stroke-width="{seam_w:.2f}"/>')
        out.append(f'<line x1="{poly[1][0]:.1f}" y1="{poly[1][1]:.1f}" x2="{poly[2][0]:.1f}" y2="{poly[2][1]:.1f}" stroke="#161124" stroke-width="{seam_w:.2f}"/>')

    if show_labels:
        fs = max(8.2, r * 0.56)
        lbl_h = r * 1.98
        lbl_s = r * 2.15
        for c in range(n):
            lbl = chr(ord("a") + c)
            pt = hex_pos(0, c, r, ox, oy)
            out.append(f'<text class="mono" x="{pt[0]:.1f}" y="{pt[1]-lbl_h:.1f}" text-anchor="middle" fill="{HEX_RED_EDGE}" font-size="{fs:.1f}" font-weight="700">{lbl}</text>')
        for row in range(n):
            pt = hex_pos(row, 0, r, ox, oy)
            out.append(f'<text class="mono" x="{pt[0]-lbl_s:.1f}" y="{pt[1]+fs*0.35:.1f}" text-anchor="middle" fill="{HEX_BLUE_EDGE}" font-size="{fs:.1f}" font-weight="700">{row+1}</text>')

    # Pass 1: Recessed dark-plum empty hex tiles & 3D beveled full-hexagon Red/Blue tiles
    for row in range(n):
        for col in range(n):
            cx, cy = hex_pos(row, col, r, ox, oy)
            tc = st.board.tiles[row][col].colour
            if tc is None:
                out.append(f'<polygon points="{hex_pts(cx, cy, r * 0.96)}" fill="{HEX_EMPTY}" stroke="{HEX_EMPTY_STROKE}" stroke-width="{max(0.7, r * 0.06):.2f}"/>')
                out.append(f'<polygon points="{hex_pts(cx, cy, r * 0.78)}" fill="{HEX_EMPTY_INNER}"/>')
            elif tc == Colour.RED:
                out.extend(_draw_beveled_hex_tile_svg(cx, cy, r, HEX_RED_DARK, HEX_RED, HEX_RED_TOP, HEX_RED_HI))
            else:
                out.extend(_draw_beveled_hex_tile_svg(cx, cy, r, HEX_BLUE_DARK, HEX_BLUE, HEX_BLUE_TOP, HEX_BLUE_HI))
            if tc is not None and has_win_chain and (row, col) not in win_set:
                out.append(f'<polygon points="{hex_pts(cx, cy, r * 0.935)}" fill="{HEX_SEAM}" fill-opacity="0.26"/>')

    # Pass 2: Double Manchester Gold hex frames + seam-only welded gold bridge clasps (ZERO center obstruction!)
    if has_win_chain:
        for rr, cc in win_path:
            wx, wy = hex_pos(rr, cc, r, ox, oy)
            out.append(f'<polygon points="{hex_pts(wx, wy, r * 0.935)}" fill="none" stroke="{UOM_GOLD_ON_DARK}" stroke-width="{max(1.4, r * 0.14):.2f}" stroke-linejoin="round"/>')
            out.append(f'<polygon points="{hex_pts(wx, wy, r * 0.76)}" fill="none" stroke="#FFE894" stroke-opacity="0.65" stroke-width="{max(0.65, r * 0.06):.2f}" stroke-linejoin="round"/>')
        for idx in range(len(win_path) - 1):
            ax, ay = hex_pos(win_path[idx][0], win_path[idx][1], r, ox, oy)
            bx, by = hex_pos(win_path[idx + 1][0], win_path[idx + 1][1], r, ox, oy)
            dx, dy = bx - ax, by - ay
            dist = math.hypot(dx, dy)
            if dist < 1e-3:
                continue
            ux, uy = dx / dist, dy / dist
            mx, my = (ax + bx) * 0.5, (ay + by) * 0.5
            half_span = min(r * 0.25, dist * 0.16)
            x1, y1 = mx - ux * half_span, my - uy * half_span
            x2, y2 = mx + ux * half_span, my + uy * half_span
            out.append(f'<line x1="{x1:.1f}" y1="{y1:.1f}" x2="{x2:.1f}" y2="{y2:.1f}" stroke="#160F24" stroke-width="{max(2.6, r * 0.26):.2f}" stroke-linecap="round"/>')
            out.append(f'<line x1="{x1:.1f}" y1="{y1:.1f}" x2="{x2:.1f}" y2="{y2:.1f}" stroke="{UOM_GOLD_ON_DARK}" stroke-width="{max(1.5, r * 0.14):.2f}" stroke-linecap="round"/>')
            dd = max(1.6, r * 0.13)
            diamond = f"{mx:.1f},{my-dd:.1f} {mx+dd:.1f},{my:.1f} {mx:.1f},{my+dd:.1f} {mx-dd:.1f},{my:.1f}"
            out.append(f'<polygon points="{diamond}" fill="#FFE894" stroke="#24180C" stroke-width="0.5"/>')

    # Last move crisp inner hexagonal highlight (NO circles!)
    if last_mv is not None:
        cx, cy = hex_pos(last_mv[0], last_mv[1], r, ox, oy)
        out.append(f'<polygon points="{hex_pts(cx, cy, r * 0.44)}" fill="none" stroke="#FFFFFF" stroke-width="{max(1.2, r * 0.11):.2f}" stroke-linejoin="round"/>')

    # Tucked [S] hexagonal micro-badge on swapped Move 1 (when space allows)
    if swapped_pos is not None and r >= 11.5:
        sx, sy = hex_pos(swapped_pos[0], swapped_pos[1], r, ox, oy)
        bx, by = sx + r * 0.36, sy - r * 0.35
        br = max(3.2, r * 0.25)
        out.append(f'<polygon points="{hex_pts(bx, by, br)}" fill="{UOM_PURPLE}" stroke="{UOM_GOLD_ON_DARK}" stroke-width="0.8"/>')
        out.append(f'<text x="{bx:.1f}" y="{by + br*0.38:.1f}" text-anchor="middle" fill="{UOM_GOLD_ON_DARK}" font-size="{max(4.5, br * 1.15):.1f}" font-weight="750">S</text>')

    return out


def replay_battle_file(filename: str) -> tuple[dict, BattleReferee, list[tuple[int, int]], tuple[int, int] | None]:
    path = ROOT / "reports" / "online_battles" / filename
    data = json.loads(path.read_text(encoding="utf-8"))
    st = BattleReferee(data["board_size"], data["red"], data["blue"], swap_rule="swap_pieces")
    swapped_pos: tuple[int, int] | None = None
    for ev in data["moves"]:
        mv = tuple(ev["move"])
        st.play(mv)
        if mv == (-1, -1) and st.swapped_stone is not None:
            swapped_pos = tuple(st.swapped_stone)
    wc = st.board.get_winner()
    wpath = st.board.winning_path(wc) if wc is not None else []
    return data, st, wpath, swapped_pos


def build_thumbnail_svg(
    st: BattleReferee,
    wpath: list[tuple[int, int]],
    last_mv: tuple[int, int],
    swapped_pos: tuple[int, int] | None,
    lang: str,
) -> str:
    w, h = 1200, 760
    font = FONT_KO if lang == "ko" else FONT_EN
    if lang == "ko":
        title = "Hex Search v2: 순수 CPU C++17 11x11 Hex 탐색 엔진"
        desc = "GPU와 신경망 없이 순수 CPU C++17만으로 기준 v0 대비 92승 8패(+424.3 Elo), MoHex 5와 MoHex 6 선공과 후공 4전 전승 및 전원 조기 필승 증명을 달성한 Hex Search v2 썸네일입니다."
        badge_w = 276
        badge_txt = "게임 AI | 순수 CPU C++17 탐색"
        heading = "Hex Search v2: 순수 CPU 11×11 Hex 엔진"
        sub = "18셀 3세대 정책, 무오탐 ICE, 트리 내 무잠금 H-Search, Lock-Free GRAVE-UCB"
        stats = [
            ("01 | 기준 v0 대비 직접 통제 대국 (100판)", "+424.3 Elo", "v0 대비 92승 8패 (92.0%, 쌍패 0건, 1.65×)", UOM_PURPLE),
            ("02 | 외부 온라인 공개 봇 실전 검증", "4승 0패 전승", "MoHex 5 및 MoHex 6 선후공 전승 (T22~T31 필승)", HEX_BLUE),
            ("03 | 12스레드 PGO 속도 및 형식 검증", "638.5k it/s", "19,683 보드 + 9,180 패턴 오탐 0건 | v1 대비 +190.8 Elo", INK),
        ]
        board_hdr = "실전 기보: MoHex 6 후공 40턴 완승 (Blue 좌↔우)"
        board_foot = "황금 연결 고리: 24수 조기 필승 증명 후 독립 심판이 검증한 승리 경로"
        banner_left = "GPU와 딥러닝 0개 | 단일 C++17 엔진 | v0 -> v1 -> v2 단계별 통제 검증"
        banner_right = "T22~T31 필승 증명"
    else:
        title = "Hex Search v2: Pure CPU C++17 11x11 Hex Engine"
        desc = "Zero-dependency pure CPU C++17 Hex engine scoring 92-8 (+424.3 Elo) over baseline v0 and sweeping MoHex 5 & MoHex 6 (4-0, both 1st and 2nd player) with early proven wins."
        badge_w = 266
        badge_txt = "Game AI | Pure CPU C++17 Search"
        heading = "Hex Search v2: Pure CPU 11×11 Hex Engine"
        sub = "18-Cell 3-Gen Policy, 0-FP ICE, In-Tree Lock-Free H-Search, and GRAVE-UCB"
        stats = [
            ("01 | Direct Controlled Match vs Baseline v0 (100g)", "+424.3 Elo", "92-8 vs v0 (92.0%, 0 double-losses, 1.65× speed)", UOM_PURPLE),
            ("02 | Live Online Bot Sweep (Standard Pie Rule)", "4-0 Sweep", "MoHex 5 & MoHex 6 1st & 2nd (Proven T22-T31)", HEX_BLUE),
            ("03 | 12-Thread PGO & Formal Verification", "638.5k it/s", "19,683 boards + 9,180 patterns 0 FP | +190.8 vs v1", INK),
        ]
        board_hdr = "Verified Game: 40-Turn 2nd-Player Win vs MoHex 6 (Blue)"
        board_foot = "Gold clasps: Independently verified Blue winning chain (Proven Turn 24)"
        banner_left = "Zero GPU & Zero Deep Learning | Single C++17 Engine | v0 -> v1 -> v2 Verified"
        banner_right = "T22-T31 Proven"

    badge_cx = 48 + badge_w / 2.0
    parts = [
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" role="img" aria-labelledby="title desc">',
        f'<title id="title">{escape(title)}</title>',
        f'<desc id="desc">{escape(desc)}</desc>',
        '<defs>',
        '<linearGradient id="bgHex" x1="0" y1="0" x2="1" y2="1">'
        '<stop offset="0%" stop-color="#F8F5FB"/><stop offset="100%" stop-color="#EFE9F7"/></linearGradient>',
        f'<linearGradient id="topBarHex" x1="0" y1="0" x2="1" y2="0">'
        f'<stop offset="0%" stop-color="{UOM_PURPLE_DARK}"/><stop offset="100%" stop-color="{UOM_PURPLE}"/></linearGradient>',
        '</defs>',
        f'<style>text{{font-family:{font};font-variant-numeric:tabular-nums}}.mono{{font-family:{MONO}}}</style>',
        f'<rect width="{w}" height="{h}" fill="url(#bgHex)"/>',
        f'<rect width="{w}" height="10" fill="url(#topBarHex)"/>',
        f'<rect x="48" y="34" width="{badge_w}" height="32" rx="16" fill="{UOM_PURPLE_SOFT}" stroke="{UOM_PURPLE}" stroke-width="1.2"/>',
        f'<text x="{badge_cx:.0f}" y="55" text-anchor="middle" fill="{UOM_PURPLE_DARK}" font-size="13" font-weight="700">{escape(badge_txt)}</text>',
        f'<text x="48" y="112" fill="{INK}" font-size="34" font-weight="800">{escape(heading)}</text>',
        f'<text x="48" y="146" fill="{MUTED}" font-size="17.5">{escape(sub)}</text>',
        f'<rect x="48" y="178" width="464" height="456" rx="18" fill="{SURFACE}" stroke="{RULE}" stroke-width="1.5"/>',
    ]
    for idx, (eyebrow, val, label, col) in enumerate(stats):
        sy = 212 + idx * 144
        if idx > 0:
            parts.append(f'<line x1="76" y1="{sy-28}" x2="484" y2="{sy-28}" stroke="{GRID}" stroke-width="1.2"/>')
        parts.append(f'<text x="76" y="{sy}" fill="{MUTED}" font-size="12.5" font-weight="700">{escape(eyebrow)}</text>')
        parts.append(f'<text x="76" y="{sy+46}" fill="{col}" font-size="34" font-weight="800">{escape(val)}</text>')
        parts.append(f'<text x="76" y="{sy+78}" fill="{INK}" font-size="14.2" font-weight="500">{escape(label)}</text>')

    parts.extend([
        f'<rect x="536" y="178" width="616" height="456" rx="18" fill="{SURFACE}" stroke="{RULE}" stroke-width="1.5"/>',
        f'<text x="844" y="216" text-anchor="middle" fill="{INK}" font-size="17.5" font-weight="750">{escape(board_hdr)}</text>',
        '<g transform="translate(13, 24)">',
    ])
    parts.extend(render_hex_board_svg(st, ox=642.0, oy=266.0, r=14.4, win_path=wpath, last_mv=last_mv, swapped_pos=swapped_pos, show_labels=True))
    parts.extend([
        "</g>",
        f'<text x="844" y="610" text-anchor="middle" fill="{UOM_GOLD_TEXT}" font-size="14.5" font-weight="700">{escape(board_foot)}</text>',
        '<rect x="48" y="658" width="1104" height="66" rx="14" fill="#420066"/>',
        f'<text x="80" y="697" fill="#F2E7FA" font-size="15.5" font-weight="700">{escape(banner_left)}</text>',
        f'<text x="1120" y="697" text-anchor="end" fill="{UOM_GOLD_ON_DARK}" font-size="14.5" font-weight="750">{escape(banner_right)}</text>',
        "</svg>",
    ])
    return "\n".join(parts) + "\n"


def build_progression_svg(summary: dict, lang: str) -> str:
    w, h = 1200, 640
    rej = summary["rejected_ablations"]
    rej_ko = {
        "12-Cell Patterns inside Rollouts": "롤아웃 내 12셀 패턴",
        "Uncapped Ancestor GRAVE": "무제한 조상 GRAVE",
        "Forced Edge-Ladder Rollout Block": "강제 엣지 사다리 차단",
        "AMAF 75% Fraction Cutoff (v2.0)": "AMAF 75% 컷오프 (v2)",
        "Global-Pattern Rollout Bias (v2.0)": "전역 패턴 롤아웃 (v2)",
        "Irwin-Hall(4) Thin-Tail Beta": "Irwin-Hall(4) 근사 Beta",
        "Deterministic LGR Rollouts": "결정적 LGR 롤아웃",
        "Unbounded Two-Distance (all depths)": "전 깊이 Two-Distance",
        "PUCT-RAVE Selection Hybrid (v2.0)": "PUCT-RAVE 결합 (v2)",
    }
    rej_en = {
        "12-Cell Patterns inside Rollouts": "12-Cell Patterns in Rollouts",
        "Uncapped Ancestor GRAVE": "Uncapped Ancestor GRAVE",
        "Forced Edge-Ladder Rollout Block": "Forced Edge-Ladder Block",
        "AMAF 75% Fraction Cutoff (v2.0)": "AMAF 75% Cutoff (v2)",
        "Global-Pattern Rollout Bias (v2.0)": "Global Pattern Rollout (v2)",
        "Irwin-Hall(4) Thin-Tail Beta": "Irwin-Hall(4) Thin-Tail Beta",
        "Deterministic LGR Rollouts": "Deterministic LGR Rollouts",
        "Unbounded Two-Distance (all depths)": "Unbounded Two-Distance",
        "PUCT-RAVE Selection Hybrid (v2.0)": "PUCT-RAVE Hybrid (v2)",
    }

    # Clean active benchmarked milestones: v0 (baseline anchor) -> v1 (core rewrite) -> v2 (final)
    milestones = [
        ("v0", 0, "기준선 (Baseline)" if lang == "ko" else "Baseline Anchor"),
        ("v1", 315, "v0 대비 86.0%" if lang == "ko" else "86.0% vs v0"),
        ("v2", 424, "v0 대비 92.0%" if lang == "ko" else "92.0% vs v0"),
    ]

    if lang == "ko":
        title = "순수 CPU 기력 진화 (v0 -> v1 -> v2, +424.3 Elo) 및 기각된 9가지 가설"
        desc = "기준 버전 v0에서 v1(+315 Elo, 86-14)과 최종 v2(+424.3 Elo, 92-8)까지의 통제 대국 진화와 50% 미만으로 기각한 9가지 가설 비교 차트입니다."
        heading = "순수 CPU 기력 진화 (v0 → v1 → v2) 및 기각된 가설"
        sub = "모든 기능은 선후공 교대 통제 대국에서 50% 초과 승률이 검증된 경우만 채택하고, 패배한 실험은 즉시 원복했습니다."
        left_title = "핵심 버전 기력 진화 (v2 대 v0 직접 +424.3 Elo)"
        left_note1 = "100판 직접 대국 (v2 대 v0, 4T/0.2s): 92승 8패 (92.0%, +424.3 Elo, 쌍패 0건, p<0.0001)"
        left_note2 = "장기전 검증 (v2 대 v1, 8T/30s): 15승 5패 (75.0%, +190.8 Elo, p=0.041) | 속기 68승 32패"
        right_title = "통제 대국 50% 미만으로 기각한 9가지 가설"
        thresh_lbl = "채택 기준 50%"
        right_note = "이론상 유망했으나 11×11 실측에서 50% 미만으로 패배해 원복"
    else:
        title = "Pure-CPU Engine Progression (v0 to v2, +424.3 Elo) & Rejected Ablations"
        desc = "Empirical Elo progression from baseline v0 to v1 (+315 Elo, 86-14) and final v2 (+424.3 Elo, 92-8 direct vs v0; 15-5 / +190.8 Elo vs v1) alongside 9 rejected hypotheses."
        heading = "Pure-CPU Engine Progression (v0 → v1 → v2) &amp; Rejected Ablations"
        sub = "Every upgrade was accepted only after winning color-balanced controlled matches; all sub-50% hypotheses were reverted."
        left_title = "Active Milestone Strength Curve (v2 vs v0 Direct +424.3 Elo)"
        left_note1 = "Direct 100g match (v2 vs v0, 4T/0.2s): 92-8 (92.0%, +424.3 Elo, 0 double-losses, p<0.0001)"
        left_note2 = "Long-clock check (v2 vs v1, 8T/30s): 15-5 (75.0%, +190.8 Elo, p=0.041) | Blitz 68-32"
        right_title = "Rejected Hypotheses (Win Rate &lt; 50% → Reverted)"
        thresh_lbl = "50% Threshold"
        right_note = "All 9 hypotheses scored below 50% on 11×11 and were cleanly reverted"

    parts = svg_header(w, h, title, desc, lang)
    parts.extend([
        f'<text x="40" y="54" fill="{INK}" font-size="30" font-weight="750">{heading}</text>',
        f'<text x="40" y="84" fill="{MUTED}" font-size="16">{sub}</text>',
        f'<path d="M40 100H1160" stroke="{RULE}" stroke-width="1.2"/>',
        f'<rect x="40" y="120" width="564" height="486" rx="14" fill="{SURFACE}" stroke="{RULE}" stroke-width="1.2"/>',
        f'<rect x="40" y="120" width="564" height="5" rx="2.5" fill="{UOM_PURPLE}"/>',
        f'<text x="64" y="156" fill="{UOM_PURPLE}" font-size="17.5" font-weight="700">{left_title}</text>',
    ])

    x0, y0, pw, ph = 112, 470, 444, 274
    max_elo = 500.0
    for tick in (0, 100, 200, 300, 400, 500):
        yy = y0 - (tick / max_elo) * ph
        parts.append(f'<line x1="{x0}" y1="{yy:.1f}" x2="{x0+pw}" y2="{yy:.1f}" stroke="{GRID}" stroke-width="1"/>')
        parts.append(f'<text class="mono" x="{x0-12}" y="{yy+4:.1f}" text-anchor="end" fill="{MUTED}" font-size="12">+{tick}</text>')

    xs = [x0 + 36, x0 + pw / 2.0, x0 + pw - 36]
    ys = [y0 - (p[1] / max_elo) * ph for p in milestones]

    area_d = f"M {xs[0]:.1f} {y0} " + " ".join(f"L {xs[i]:.1f} {ys[i]:.1f}" for i in range(len(milestones))) + f" L {xs[-1]:.1f} {y0} Z"
    parts.append(f'<path d="{area_d}" fill="{UOM_PURPLE_SOFT}" opacity="0.88"/>')
    line_d = " ".join(f"{'M' if i==0 else 'L'} {xs[i]:.1f} {ys[i]:.1f}" for i in range(len(milestones)))
    parts.append(f'<path d="{line_d}" fill="none" stroke="{UOM_PURPLE}" stroke-width="3.6" stroke-linejoin="round"/>')

    # Direct anchor span callout between v0 (idx 0) and v2 (idx 2)
    parts.append(f'<line x1="{xs[0]:.1f}" y1="{ys[0]:.1f}" x2="{xs[2]:.1f}" y2="{ys[2]:.1f}" stroke="{UOM_GOLD_BAR}" stroke-dasharray="5,4" stroke-width="2.0"/>')
    anchor_x = xs[1] + 54.0
    t_span = (anchor_x - xs[0]) / (xs[2] - xs[0])
    anchor_y = ys[0] + t_span * (ys[2] - ys[0])
    parts.append(f'<line x1="{anchor_x:.1f}" y1="{anchor_y + 4.5:.1f}" x2="{anchor_x:.1f}" y2="386.0" stroke="{UOM_GOLD_BAR}" stroke-dasharray="3,3" stroke-width="1.3"/>')
    parts.append(f'<circle cx="{anchor_x:.1f}" cy="{anchor_y:.1f}" r="3.4" fill="{UOM_GOLD_BAR}" stroke="{SURFACE}" stroke-width="1.3"/>')
    parts.append(f'<rect x="{anchor_x-80:.1f}" y="386" width="160" height="44" rx="8" fill="{SURFACE_GOLD}" stroke="{UOM_GOLD_BAR}" stroke-width="1.2"/>')
    parts.append(f'<text class="mono" x="{anchor_x:.1f}" y="405" text-anchor="middle" fill="{UOM_GOLD_TEXT}" font-size="13" font-weight="750">+424.3 Elo</text>')
    parts.append(f'<text x="{anchor_x:.1f}" y="422" text-anchor="middle" fill="{MUTED}" font-size="11">{"v0 대비 92승 8패" if lang == "ko" else "92-8 Direct vs v0"}</text>')

    for i, (stage, elo, wr_lbl) in enumerate(milestones):
        is_final = i == len(milestones) - 1
        col = UOM_GOLD_BAR if is_final else UOM_PURPLE
        txt_col = UOM_GOLD_TEXT if is_final else UOM_PURPLE_DARK
        parts.append(f'<circle cx="{xs[i]:.1f}" cy="{ys[i]:.1f}" r="{7.5 if is_final else 5.8}" fill="{col}" stroke="{SURFACE}" stroke-width="2.4"/>')
        lbl_str = "+424.3" if is_final else f"+{elo}"
        parts.append(f'<text class="mono" x="{xs[i]:.1f}" y="{ys[i] - 15:.1f}" text-anchor="middle" fill="{txt_col}" font-size="13.5" font-weight="750">{lbl_str}</text>')
        parts.append(f'<text class="mono" x="{xs[i]:.1f}" y="{y0+24}" text-anchor="middle" fill="{INK}" font-size="13.5" font-weight="750">{escape(stage)}</text>')
        parts.append(f'<text x="{xs[i]:.1f}" y="{y0+43}" text-anchor="middle" fill="{MUTED}" font-size="11.2">{escape(wr_lbl)}</text>')

    parts.append(f'<text x="322" y="566" text-anchor="middle" fill="{INK}" font-size="11.8" font-weight="600">{escape(left_note1)}</text>')
    parts.append(f'<text x="322" y="588" text-anchor="middle" fill="{FAINT}" font-size="11.5">{escape(left_note2)}</text>')

    # Right card: 9 rejected hypotheses
    parts.extend([
        f'<rect x="624" y="120" width="536" height="486" rx="14" fill="{SURFACE}" stroke="{RULE}" stroke-width="1.2"/>',
        f'<rect x="624" y="120" width="536" height="5" rx="2.5" fill="{ROSE_MUTED}"/>',
        f'<text x="648" y="156" fill="{ROSE_MUTED}" font-size="17.5" font-weight="700">{right_title}</text>',
    ])

    bx0, bw = 884, 194
    bar_max_pct = 60.0
    x50 = bx0 + (50.0 / bar_max_pct) * bw
    parts.append(f'<line x1="{x50:.1f}" y1="184" x2="{x50:.1f}" y2="542" stroke="{UOM_GOLD_BAR}" stroke-dasharray="4,4" stroke-width="1.6"/>')
    parts.append(f'<text x="{x50:.1f}" y="177" text-anchor="middle" fill="{UOM_GOLD_TEXT}" font-size="11.5" font-weight="700">{thresh_lbl}</text>')

    ry = 196
    for item in rej[:9]:
        wr = float(item["win_rate_pct"])
        bar_w = min(bw, (wr / bar_max_pct) * bw)
        raw_name = item["experiment"]
        name = rej_ko.get(raw_name, raw_name) if lang == "ko" else rej_en.get(raw_name, raw_name)
        parts.append(f'<text x="{bx0-14}" y="{ry+15}" text-anchor="end" fill="{INK}" font-size="12.2" font-weight="500">{escape(name)}</text>')
        parts.append(f'<rect x="{bx0}" y="{ry+2}" width="{bw}" height="18" rx="5" fill="{TRACK_BG}"/>')
        parts.append(f'<rect x="{bx0}" y="{ry+2}" width="{bar_w:.1f}" height="18" rx="5" fill="{ROSE_MUTED}"/>')
        parts.append(f'<text class="mono" x="{bx0+bw+10:.1f}" y="{ry+15}" fill="{ROSE_MUTED}" font-size="12" font-weight="700">{wr:.1f}%</text>')
        ry += 39

    parts.append(f'<text x="892" y="586" text-anchor="middle" fill="{FAINT}" font-size="12">{right_note}</text>')
    parts.append("</svg>")
    return "\n".join(parts) + "\n"


def build_mohex_win_svg(
    data: dict, st: BattleReferee, wpath: list[tuple[int, int]], swapped_pos: tuple[int, int] | None, lang: str
) -> str:
    """Flagship v2 victory showcase: 40-turn 2nd-player win over MoHex 6 (Turn 24 proven_win)."""
    w, h = 1200, 610
    last_mv = tuple(data["moves"][-1]["move"])
    if lang == "ko":
        title = "실전 검증: Hex Search v2 vs MoHex 6 후공 40턴 완승"
        desc = "11×11 표준 파이 룰과 300초 시계에서 Hex Search v2가 MoHex 6을 상대로 후공 40턴(39돌+스왑) 만에 승리하고 24수에서 수학적 필승을 증명한 최종 보드와 승률 추이입니다."
        heading = "실전 검증: Hex Search v2 vs MoHex 6 후공 40턴 완승"
        sub = "11×11 파이 룰 | 300초 시계 (111.8초 사용, 62.7% 잔여) | 12스레드 PGO | 직접 5,141만 + Ponder 1,883만 = 7,024만 방문"
        board_hdr = "최종 보드 (40턴, 39돌+스왑 | Blue 좌↔우 연결)"
        chart_hdr = "턴별 AI 예상 승률 (%) 및 Pondering 재사용 방문 수"
        c1_t = "18~22수: 중앙 주도권 장악"
        c1_s = "승률 54.0% → 68.6% 수직 상승"
        c2_t = "24수 c9: 수학적 필승 증명"
        c2_s = "26~40수 8연속 즉시 필승 (6회 0.00초)"
        leg1 = "AI 예상 승률 (%)"
        leg2 = "Pondering 재사용 방문 수"
        leg3 = "수학적 필승 증명 (T24~T40)"
        eq_lbl = "50% 균형선"
    else:
        title = "Verified 40-Turn Victory: Hex Search v2 vs MoHex 6 (2nd Player)"
        desc = "Final 11x11 board and move-by-move winrate and pondering reuse telemetry from the verified 40-turn win over MoHex 6, mathematically solved on Turn 24."
        heading = "Verified 40-Turn Victory: Hex Search v2 vs MoHex 6 (2nd Player)"
        sub = "11×11 Pie Rule | 300s Clock (111.8s used, 62.7% left) | 12T PGO | 51.4M Direct + 18.8M Ponder = 70.2M Visits"
        board_hdr = "Final Board (40 Turns, 39 Stones+Swap | Blue L↔R)"
        chart_hdr = "AI Winrate Trajectory (%) &amp; Pondering Reused Visits"
        c1_t = "T18-T22: Central Dominance"
        c1_s = "Winrate 54.0% → 68.6% surge"
        c2_t = "T24 c9: Mathematically Proven"
        c2_s = "T26-T40: 8 Proven Replies (6× 0.00s)"
        leg1 = "AI Winrate (%)"
        leg2 = "Pondering Reused Visits"
        leg3 = "Proven Win (T24-T40)"
        eq_lbl = "50% Even"

    parts = svg_header(w, h, title, desc, lang)
    parts.extend([
        '<defs><linearGradient id="wrAreaGrad" x1="0" y1="0" x2="0" y2="1">'
        f'<stop offset="0%" stop-color="{UOM_PURPLE}" stop-opacity="0.22"/>'
        f'<stop offset="100%" stop-color="{UOM_PURPLE}" stop-opacity="0.02"/>'
        '</linearGradient></defs>',
        f'<text x="40" y="52" fill="{INK}" font-size="29" font-weight="750">{heading}</text>',
        f'<text x="40" y="80" fill="{MUTED}" font-size="15.2">{sub}</text>',
        f'<path d="M40 96H1160" stroke="{RULE}" stroke-width="1.2"/>',
        f'<rect x="40" y="114" width="484" height="466" rx="14" fill="{SURFACE}" stroke="{RULE}" stroke-width="1.2"/>',
        f'<text x="282" y="148" text-anchor="middle" fill="{INK}" font-size="16.2" font-weight="700">{board_hdr}</text>',
    ])
    parts.extend(render_hex_board_svg(st, ox=94.0, oy=228.0, r=14.1, win_path=wpath, last_mv=last_mv, swapped_pos=swapped_pos, show_labels=True))
    parts.append(f'<text class="mono" x="282" y="560" text-anchor="middle" fill="{FAINT}" font-size="11.2">SGF: reports/online_battles/20261227T091231Z_MoHex_6_second.sgf</text>')

    parts.extend([
        f'<rect x="546" y="114" width="614" height="466" rx="14" fill="{SURFACE}" stroke="{RULE}" stroke-width="1.2"/>',
        f'<text x="572" y="148" fill="{INK}" font-size="16.5" font-weight="700">{chart_hdr}</text>',
    ])

    ai_actor = data["blue"]
    ai_moves = [m for m in data["moves"] if m["actor"] == ai_actor]
    cx0, cy0, cw, ch = 610, 488, 514, 294
    for pct in (0, 25, 50, 75, 100):
        yy = cy0 - (pct / 100.0) * ch
        if pct == 50:
            parts.append(f'<line x1="{cx0}" y1="{yy:.1f}" x2="{cx0+cw}" y2="{yy:.1f}" stroke="{UOM_GOLD_BAR}" stroke-dasharray="4,4" stroke-width="1.3"/>')
            parts.append(f'<text x="{cx0+cw-10}" y="{yy-6:.1f}" text-anchor="end" fill="{UOM_GOLD_TEXT}" font-size="11" font-weight="600">{eq_lbl}</text>')
        else:
            parts.append(f'<line x1="{cx0}" y1="{yy:.1f}" x2="{cx0+cw}" y2="{yy:.1f}" stroke="{GRID}" stroke-width="1"/>')
        parts.append(f'<text class="mono" x="{cx0-10}" y="{yy+4:.1f}" text-anchor="end" fill="{MUTED}" font-size="11.5">{pct}%</text>')

    max_turn = 40.0
    max_reused = max(1.0, max(float(m.get("reused_visits", 0) or 0) for m in ai_moves))
    for m in ai_moves:
        t = m["turn"]
        rv = float(m.get("reused_visits", 0) or 0)
        if rv > 0:
            bx = cx0 + (t / max_turn) * cw
            bh = min(ch * 0.60, (rv / max_reused) * ch * 0.56)
            parts.append(f'<rect x="{bx-6:.1f}" y="{cy0-bh:.1f}" width="12" height="{bh:.1f}" rx="2.5" fill="{HEX_BLUE}" opacity="0.22"/>')

    wr_pts = []
    for m in ai_moves:
        t = m["turn"]
        is_pw = "win" in str(m.get("solver_status", "")).lower()
        wr = 100.0 if is_pw else float(m.get("winrate_pct", 50.0))
        wr_pts.append((cx0 + (t / max_turn) * cw, cy0 - (wr / 100.0) * ch, t, wr, is_pw))

    y50 = cy0 - 0.5 * ch
    area_wr = f"M {wr_pts[0][0]:.1f} {y50:.1f} " + " ".join(f"L {p[0]:.1f} {p[1]:.1f}" for p in wr_pts) + f" L {wr_pts[-1][0]:.1f} {y50:.1f} Z"
    parts.append(f'<path d="{area_wr}" fill="url(#wrAreaGrad)"/>')
    d_line = " ".join(f"{'M' if i==0 else 'L'} {p[0]:.1f} {p[1]:.1f}" for i, p in enumerate(wr_pts))
    parts.append(f'<path d="{d_line}" fill="none" stroke="{UOM_PURPLE}" stroke-width="3.2" stroke-linejoin="round"/>')
    for x, y, t, wr, is_pw in wr_pts:
        col = UOM_GOLD_BAR if is_pw else UOM_PURPLE
        r_dot = 5.2 if t in (2, 18, 22, 24, 40) else 3.2
        parts.append(f'<circle cx="{x:.1f}" cy="{y:.1f}" r="{r_dot}" fill="{col}" stroke="{SURFACE}" stroke-width="1.4"/>')

    for t_lbl in (2, 8, 16, 24, 32, 40):
        tx = cx0 + (t_lbl / max_turn) * cw
        parts.append(f'<text class="mono" x="{tx:.1f}" y="{cy0+22}" text-anchor="middle" fill="{MUTED}" font-size="11.5">T{t_lbl}</text>')

    # Callout 1: T18-T22 central surge (starts strictly on bottom box edge y=228, stops cleanly 6px before dot)
    t22_x = cx0 + (22 / max_turn) * cw
    t22_y = cy0 - (68.6 / 100.0) * ch
    ldx, ldy = t22_x - 792.0, t22_y - 228.0
    ldist = math.hypot(ldx, ldy)
    t22_ex = t22_x - (ldx / ldist) * 7.5
    t22_ey = t22_y - (ldy / ldist) * 7.5
    parts.append(f'<line x1="792.0" y1="228.0" x2="{t22_ex:.1f}" y2="{t22_ey:.1f}" stroke="{HEX_BLUE}" stroke-dasharray="3,3" stroke-width="1.25"/>')
    parts.append(f'<rect x="618" y="186" width="184" height="42" rx="8" fill="{SURFACE_TINT}" stroke="{HEX_BLUE}" stroke-width="1.1"/>')
    parts.append(f'<text x="710" y="204" text-anchor="middle" fill="{HEX_BLUE_EDGE}" font-size="11.8" font-weight="700">{c1_t}</text>')
    parts.append(f'<text x="710" y="220" text-anchor="middle" fill="{MUTED}" font-size="10.8">{c1_s}</text>')

    # Callout 2: T24 c9 proven_win (starts cleanly below T24 gold dot ring at y=201)
    t24_x = cx0 + (24 / max_turn) * cw
    parts.append(f'<line x1="{t24_x:.1f}" y1="201" x2="{t24_x:.1f}" y2="387" stroke="{UOM_GOLD_BAR}" stroke-dasharray="3,3" stroke-width="1.25"/>')
    parts.append(f'<line x1="{t24_x:.1f}" y1="387" x2="926" y2="387" stroke="{UOM_GOLD_BAR}" stroke-dasharray="3,3" stroke-width="1.25"/>')
    parts.append(f'<rect x="926" y="366" width="212" height="42" rx="8" fill="{SURFACE_GOLD}" stroke="{UOM_GOLD_BAR}" stroke-width="1.1"/>')
    parts.append(f'<text x="1032" y="384" text-anchor="middle" fill="{UOM_GOLD_TEXT}" font-size="11.6" font-weight="700">{c2_t}</text>')
    parts.append(f'<text x="1032" y="400" text-anchor="middle" fill="{MUTED}" font-size="10.2">{c2_s}</text>')

    # Legend (comfortably spaced)
    parts.append(f'<line x1="582" y1="542" x2="600" y2="542" stroke="{UOM_PURPLE}" stroke-width="3" stroke-linecap="round"/>')
    parts.append(f'<text x="607" y="546" fill="{INK}" font-size="11.5">{leg1}</text>')
    parts.append(f'<rect x="748" y="536" width="12" height="12" rx="2.5" fill="{HEX_BLUE}" opacity="0.35"/>')
    parts.append(f'<text x="766" y="546" fill="{INK}" font-size="11.5">{leg2}</text>')
    parts.append(f'<circle cx="964" cy="542" r="4.8" fill="{UOM_GOLD_BAR}"/>')
    parts.append(f'<text x="975" y="546" fill="{INK}" font-size="11.5">{leg3}</text>')
    parts.append("</svg>")
    return "\n".join(parts) + "\n"


def build_battle_gallery_svg(lang: str) -> str:
    """Render 4-panel visual proof gallery directly from the 4-0 MoHex 5 & MoHex 6 sweep logs."""
    w, h = 1200, 790
    if lang == "ko":
        title = "Hex Search v2 실전 4전 전승 보드 갤러리 (MoHex 5 및 MoHex 6)"
        desc = "저장된 원본 SGF/JSON 기보에서 독립 심판으로 1수부터 끝까지 재생해 렌더링한 MoHex 5 및 MoHex 6 선후공 4전 전승 최종 보드와 황금 승리 연결 경로입니다."
        heading = "Hex Search v2 실전 4전 전승 보드 갤러리 (MoHex 5 &amp; MoHex 6)"
        sub = "모든 돌 배치와 황금 승리 연결 경로는 저장된 실제 대국 SGF/JSON을 독립 심판으로 재생해 결정적으로 생성했습니다."
        panels = [
            ("20261227T085930Z_MoHex_5_first.json", "vs MoHex 5 | 선공 (Red)", "43수 승 | 123.7초 | T25 필승", HEX_RED),
            ("20261227T090339Z_MoHex_5_second.json", "vs MoHex 5 | 후공 (Blue)", "36수 승 | 100.0초 | T22 필승", HEX_BLUE),
            ("20261227T090831Z_MoHex_6_first.json", "vs MoHex 6 | 선공 (Red)", "41수 승 | 155.5초 | T31 필승", UOM_PURPLE),
            ("20261227T091231Z_MoHex_6_second.json", "vs MoHex 6 | 후공 (Blue)", "40수 승 | 111.8초 | T24 필승", UOM_GOLD_BAR),
        ]
    else:
        title = "Hex Search v2 Undefeated 4-0 Sweep Gallery (MoHex 5 & MoHex 6)"
        desc = "Four final 11x11 Hex boards rendered directly from independent replay of the undefeated 4-0 sweep against MoHex 5 and MoHex 6."
        heading = "Hex Search v2 Undefeated 4-0 Sweep Gallery (MoHex 5 &amp; MoHex 6)"
        sub = "Every stone placement and Manchester Gold winning chain is rendered directly from independent replay of saved SGF/JSON logs."
        panels = [
            ("20261227T085930Z_MoHex_5_first.json", "vs MoHex 5 | AI 1st (Red)", "43m WIN | 123.7s | T25 Proven", HEX_RED),
            ("20261227T090339Z_MoHex_5_second.json", "vs MoHex 5 | AI 2nd (Blue)", "36m WIN | 100.0s | T22 Proven", HEX_BLUE),
            ("20261227T090831Z_MoHex_6_first.json", "vs MoHex 6 | AI 1st (Red)", "41m WIN | 155.5s | T31 Proven", UOM_PURPLE),
            ("20261227T091231Z_MoHex_6_second.json", "vs MoHex 6 | AI 2nd (Blue)", "40m WIN | 111.8s | T24 Proven", UOM_GOLD_BAR),
        ]

    parts = svg_header(w, h, title, desc, lang)
    parts.extend([
        f'<text x="40" y="52" fill="{INK}" font-size="29" font-weight="750">{heading}</text>',
        f'<text x="40" y="80" fill="{MUTED}" font-size="15.5">{sub}</text>',
        f'<path d="M40 96H1160" stroke="{RULE}" stroke-width="1.2"/>',
    ])
    coords = [(40, 114), (612, 114), (40, 452), (612, 452)]
    for (fname, card_title, card_sub, bar_col), (px, py) in zip(panels, coords):
        data, st, wpath, swapped_pos = replay_battle_file(fname)
        last_mv = tuple(data["moves"][-1]["move"])
        sub_col = UOM_GOLD_TEXT if bar_col == UOM_GOLD_BAR else bar_col
        parts.append(f'<rect x="{px}" y="{py}" width="548" height="318" rx="14" fill="{SURFACE}" stroke="{RULE}" stroke-width="1.2"/>')
        parts.append(f'<rect x="{px}" y="{py}" width="548" height="4.5" rx="2" fill="{bar_col}"/>')
        parts.append(f'<text x="{px+22}" y="{py+34}" fill="{INK}" font-size="16" font-weight="700">{escape(card_title)}</text>')
        parts.append(f'<text class="mono" x="{px+526}" y="{py+34}" text-anchor="end" fill="{sub_col}" font-size="12.2" font-weight="700">{escape(card_sub)}</text>')
        parts.extend(render_hex_board_svg(st, ox=px + 140.0, oy=py + 88.0, r=10.3, win_path=wpath, last_mv=last_mv, swapped_pos=swapped_pos, show_labels=True))
        parts.append(f'<text class="mono" x="{px+274}" y="{py+304}" text-anchor="middle" fill="{FAINT}" font-size="10.6">reports/online_battles/{escape(fname.replace(".json", ".sgf"))}</text>')

    parts.append("</svg>")
    return "\n".join(parts) + "\n"


def build_online_results_svg(summary: dict, lang: str) -> str:
    w, h = 1200, 510
    if lang == "ko":
        title = "외부 온라인 공개 봇 실전 검증 (Davis 7~10, MoHex 3~6)"
        desc = "Davis 7과 10 전승, MoHex 3과 4 격파에 이어 Hex Search v2가 MoHex 5와 MoHex 6까지 선공과 후공 모두 조기 필승으로 완파한 실전 스코어카드입니다."
        heading = "외부 온라인 봇 실전 검증 및 v0 → v1 → v2 돌파 과정"
        sub = "11×11 표준 파이 룰 | 300초 적응형 시계 | 총 18판 원본 Hex SGF + JSON 독립 리플레이 검증 완료"
        cards = [
            ("Davis 7 & 10", "4승 0패", "선후공 전승 (35~58수)", "기준 v0 | 100% 전승", UOM_PURPLE, SURFACE),
            ("MoHex 3 & 4", "6승", "MoHex 3 (5승) 및 4 (73수 승)", "v0~v1 | 초기 진단 3패 별도", HEX_BLUE, SURFACE),
            ("MoHex 5 (v2)", "2승 0패", "선공 43수(T25) / 후공 36수(T22)", "v2 | 123.7s / 100.0s", UOM_PURPLE, SURFACE),
            ("MoHex 6 (v2)", "2승 0패", "선공 41수(T31) / 후공 40수(T24)", "v2 | 전원 조기 필승", UOM_GOLD_BAR, SURFACE_GOLD),
        ]
        loop_hdr = "실전 한계 돌파 루프 (MoHex 3 → MoHex 4 → MoHex 5/6 선후공 4전 전승)"
        steps = [
            ("v0 | MoHex 3 돌파", "Exact VC Solver + Pondering으로 77수 승", "→ v1 비트보드, GRAVE-UCB, 전기저항 (+315 Elo)", HEX_BLUE, "#EAF3FC"),
            ("v1 | MoHex 4 승, 5 진단 패", "MoHex 4 73수 승 후 MoHex 5(1,000시뮬) 벽 확인", "→ 18셀 3세대 PB, 0-FP ICE, 트리 내 H-Search 도입", ROSE_MUTED, ROSE_BG),
            ("v2 | MoHex 5 & 6 4전 전승", "v0 대비 92-8 (+424 Elo) | 8T/30s v1 대비 +191 Elo", "→ 4판 모두 T22~T31 조기 필승, 시계 48~67% 잔여", UOM_PURPLE, UOM_PURPLE_SOFT),
        ]
    else:
        title = "External Online Bot Validation (Davis 7-10 & MoHex 3-6)"
        desc = "Scorecard spanning Davis 7/10 (4-0), MoHex 3/4, and Hex Search v2's undefeated 4-0 sweep of MoHex 5 and MoHex 6 with early proven wins."
        heading = "External Online Bot Validation &amp; v0 → v1 → v2 Breakthrough"
        sub = "11×11 Standard Pie Rule | Adaptive 300s Clock | All 18 Games Logged &amp; Replay-Verified in SGF + JSON"
        cards = [
            ("Davis 7 & 10", "4W 0L", "1st & 2nd Sweep (35-58m)", "Baseline v0 | 100% Sweep", UOM_PURPLE, SURFACE),
            ("MoHex 3 & 4", "6 Wins", "MoHex 3 (5W) & 4 (73m Win)", "v0-v1 | +3 early diag losses", HEX_BLUE, SURFACE),
            ("MoHex 5 (v2)", "2W 0L", "1st 43m (T25) / 2nd 36m (T22)", "v2 | 123.7s / 100.0s", UOM_PURPLE, SURFACE),
            ("MoHex 6 (v2)", "2W 0L", "1st 41m (T31) / 2nd 40m (T24)", "v2 | 4-0 Early Proven", UOM_GOLD_BAR, SURFACE_GOLD),
        ]
        loop_hdr = "Iterative Breakthrough Loop (MoHex 3 → MoHex 4 → MoHex 5 &amp; 6 Undefeated 4-0 Sweep)"
        steps = [
            ("v0 | MoHex 3 Cleared", "77m 1st-player win via VC Solver + Pondering", "→ v1 Bitboard, GRAVE-UCB, Electrical (+315 Elo)", HEX_BLUE, "#EAF3FC"),
            ("v1 | MoHex 4 W, 5 Loss", "Beat MoHex 4 (73m), hit wall vs MoHex 5 (56m)", "→ Added 18-cell 3-gen PB, 0-FP ICE, in-tree H-Search", ROSE_MUTED, ROSE_BG),
            ("v2 | MoHex 5 & 6 4-0 Sweep", "92-8 (+424 Elo) vs v0 | +191 Elo vs v1 at 8T/30s", "→ All 4 games proven T22-T31 with 48-67% clock left", UOM_PURPLE, UOM_PURPLE_SOFT),
        ]

    parts = svg_header(w, h, title, desc, lang)
    parts.extend([
        f'<text x="40" y="52" fill="{INK}" font-size="29" font-weight="750">{heading}</text>',
        f'<text x="40" y="80" fill="{MUTED}" font-size="15.5">{sub}</text>',
        f'<path d="M40 96H1160" stroke="{RULE}" stroke-width="1.2"/>',
    ])

    cx = 40
    for card_title, big, sub1, sub2, accent_col, bg_col in cards:
        big_col = UOM_GOLD_TEXT if accent_col == UOM_GOLD_BAR else accent_col
        parts.append(f'<rect x="{cx}" y="114" width="265" height="156" rx="14" fill="{bg_col}" stroke="{RULE}" stroke-width="1.2"/>')
        parts.append(f'<rect x="{cx}" y="114" width="265" height="5" rx="2.5" fill="{accent_col}"/>')
        parts.append(f'<text x="{cx+20}" y="146" fill="{MUTED}" font-size="15" font-weight="700">{escape(card_title)}</text>')
        parts.append(f'<text x="{cx+20}" y="196" fill="{big_col}" font-size="38" font-weight="750">{escape(big)}</text>')
        parts.append(f'<text x="{cx+20}" y="228" fill="{INK}" font-size="13.5">{escape(sub1)}</text>')
        parts.append(f'<text class="mono" x="{cx+20}" y="253" fill="{FAINT}" font-size="11.5">{escape(sub2)}</text>')
        cx += 285

    parts.append(f'<rect x="40" y="294" width="1120" height="186" rx="14" fill="{SURFACE}" stroke="{RULE}" stroke-width="1.2"/>')
    parts.append(f'<text x="64" y="328" fill="{INK}" font-size="17" font-weight="700">{loop_hdr}</text>')

    sx = 64
    for idx, (hdr, body, arrow, col, tag_bg) in enumerate(steps):
        if idx > 0:
            mx = sx - 16
            my = 403
            parts.append(f'<path d="M{mx-7} {my}H{mx+7}M{mx+1} {my-6}L{mx+7} {my}L{mx+1} {my+6}" fill="none" stroke="{UOM_PURPLE_MID}" stroke-width="2.1" stroke-linecap="round" stroke-linejoin="round"/>')
        parts.append(f'<rect x="{sx}" y="346" width="336" height="114" rx="10" fill="{SURFACE_TINT}" stroke="{RULE}" stroke-width="1"/>')
        parts.append(f'<rect x="{sx+14}" y="358" width="238" height="24" rx="6" fill="{tag_bg}"/>')
        parts.append(f'<text x="{sx+22}" y="374" fill="{col}" font-size="12.2" font-weight="700">{escape(hdr)}</text>')
        parts.append(f'<text x="{sx+16}" y="408" fill="{INK}" font-size="13" font-weight="500">{escape(body)}</text>')
        parts.append(f'<text x="{sx+16}" y="436" fill="{MUTED}" font-size="12">{escape(arrow)}</text>')
        sx += 368

    parts.append("</svg>")
    return "\n".join(parts) + "\n"


def render_all(
    summary: dict,
    mohex_data: dict,
    st: BattleReferee,
    wpath: list[tuple[int, int]],
    swapped_pos: tuple[int, int] | None,
    lang: str,
) -> dict[str, str]:
    last_mv = tuple(mohex_data["moves"][-1]["move"])
    return {
        "hex-thumbnail.svg": build_thumbnail_svg(st, wpath, last_mv, swapped_pos, lang),
        "hex-progression.svg": build_progression_svg(summary, lang),
        "hex-mohex-win.svg": build_mohex_win_svg(mohex_data, st, wpath, swapped_pos, lang),
        "hex-battle-gallery.svg": build_battle_gallery_svg(lang),
        "hex-online-results.svg": build_online_results_svg(summary, lang),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate reproducible Hex Search 2.0 SVG figures (EN + KO).")
    parser.add_argument("--check", action="store_true", help="Verify generated SVGs match files on disk.")
    parser.add_argument("--portfolio-dir", type=Path, default=None, help="Optional portfolio images dir to copy Korean SVGs into.")
    args = parser.parse_args()

    summary = json.loads((ROOT / "reports" / "benchmarks" / "progression_summary.json").read_text(encoding="utf-8"))
    mohex_data, st, wpath, swapped_pos = replay_battle_file("20261227T091231Z_MoHex_6_second.json")

    sets = [
        ("en", ROOT / "assets", render_all(summary, mohex_data, st, wpath, swapped_pos, "en")),
        ("ko", ROOT / "assets" / "ko", render_all(summary, mohex_data, st, wpath, swapped_pos, "ko")),
    ]

    total = 0
    for lang, out_dir, outputs in sets:
        out_dir.mkdir(parents=True, exist_ok=True)
        for name, svg in outputs.items():
            ET.fromstring(svg)
            total += 1
            target = out_dir / name
            if args.check:
                if not target.is_file() or target.read_text(encoding="utf-8") != svg:
                    print(f"MISMATCH: {target}", file=sys.stderr)
                    return 1
            else:
                target.write_text(svg, encoding="utf-8")
                print(f"Generated {target} ({len(svg):,} bytes)")
                if lang == "ko" and args.portfolio_dir is not None:
                    args.portfolio_dir.mkdir(parents=True, exist_ok=True)
                    (args.portfolio_dir / name).write_text(svg, encoding="utf-8")
    if args.check:
        print(f"All {total} SVG figures (EN + KO) match deterministic source data.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
