# Hex Search v2: Pure CPU C++17 11×11 Hex Engine

[한국어](README.ko.md) | [Technical Architecture](docs/architecture.md) | [Benchmark Data](reports/benchmarks/) | [Online Game Logs (18 SGFs)](reports/online_battles/)

![Hex Search v2 Pure CPU C++17 Hex Engine Summary](assets/hex-thumbnail.svg)

**Hex Search v2** is a standalone, **pure-CPU C++17** search engine built exclusively for **11×11 Hex** with **zero GPU, zero deep neural networks, and zero external dependencies** (`native/hex_search.cpp`). Every version step (`v0 -> v1 -> v2`) was kept only after beating the previous frozen binary in color-balanced controlled matches, while 9 sub-50% hypotheses were reverted.

## Core Engineering Highlights

1. **Disciplined `v0 -> v1 -> v2` pure-CPU progression**:
   - **`v0` (Baseline Anchor)**: Exact Disjoint-Carrier VC Solver, 50% Nash opening book, and opponent-turn Pondering (clears `Davis 7/10` `4–0` and `MoHex 3`).
   - **`v1` (Core Architecture Rewrite)**: 128-bit bitboard rollouts, algebraic `GRAVE-UCB`, Anshelevich electrical resistance, root H-Search, and PGO (**`86–14` / `+315 Elo`** vs `v0`, beats `MoHex 4`, diagnostic loss to `MoHex 5`).
   - **`v2` (Final Engine)**: 18-cell 3-generation pure-CPU policy (`2,980` convex `L-BFGS-B` params, `0` extra bytes per node), 0-FP ICE fill-in, and lock-free in-tree H-Search (**`92–8` / `+424.3 Elo`** vs `v0`, **`68–32`** blitz & **`15–5` / `+190.8 Elo`** long-clock vs `v1`, **`MoHex 5` & `MoHex 6` `4–0` undefeated sweep**).
2. **11×11 hardware efficiency**: 24-byte `SharedNode` flat arena with lock-free shared-tree parallelism (zero global mutexes, zero `seq_cst` fences) and 2-stage PGO reaches **`638.5k it/s`** average on 12 threads (`727.8k` midgame, `5.59×` vs 1T) and solves endgames in **`10.5 ms`** (8T).
3. **Formal verification with zero false positives**: **`35/35` C++ self-tests** exhaustively verify `19,683` 3×3 minimax boards (VC & MCTS-Solver) and `9,180` dead-cell/ICE patterns with **0 false positives**.
4. **Zero-dependency clickable local GUI and GTP mode**: Dark `#660099` 3D beveled full-hexagon GUI (`Human vs AI`, `Human vs Human`, live EN/KO toggle, 4 calibrated tiers from Casual to Max v2) plus standard GTP compatibility (`HexGui / Benzene / twogtp`).

## Key Results (Identical-Hardware Matches & Live Online Sweep)

| Matchup | Conditions | Score & Elo | Key Takeaway |
| :--- | :--- | :---: | :--- |
| **`v2` vs Baseline `v0`** ([JSON](reports/benchmarks/v20_vs_v12_anchor_100g.json)) | Portable vs Portable, 4T, `0.20s/mv`, 100g | **`92–8` (`+424.3 Elo`)** | Red `86%`, Blue `98%`, **0 double-losses**, `1.65×` faster (`p < 0.0001`) |
| **`v2` vs `v1` (Blitz)** ([JSON](reports/benchmarks/v20_vs_v20r5_pgo_100g.json)) | PGO vs PGO, 4T, `0.20s/mv`, 100g | **`68–32` (`+130.9 Elo`)** | Per-node search intelligence beats `0.805×` raw it/s (`p = 0.0004`) |
| **`v2` vs `v1` (Long)** ([JSON](reports/benchmarks/v20_vs_v20r5_8t30s_20g.json)) | PGO vs PGO, **8T, 30s clock**, 20g | **`15–5` (`+190.8 Elo`)** | Margin widens on longer clocks: Red `7–3`, Blue `8–2` (`p = 0.0414`) |
| **`MoHex 5` & `MoHex 6` (Online)** | 11×11 Pie Rule, 12T, 300s + Ponder | **`4–0` Sweep** | All 4 games mathematically proven by **Turns 22–31** (`48–67%` clock left) |

## Visual Evidence

| Verified 40-Turn Win vs MoHex 6 (2nd Player) | Progression (`v0 -> v1 -> v2`) & 9 Rejected Hypotheses |
| :---: | :---: |
| ![Hex Search v2 vs MoHex 6](assets/hex-mohex-win.svg) | ![v0 to v2 Progression](assets/hex-progression.svg) |

| Online Bot Validation Scorecard | Undefeated 4-0 Sweep Board Gallery |
| :---: | :---: |
| ![Online Bot Validation](assets/hex-online-results.svg) | ![4-0 Sweep Gallery](assets/hex-battle-gallery.svg) |

## Core Stack

- **Engine**: Single-file C++17 (`native/hex_search.cpp`), 2-stage PGO (`-flto`), lock-free atomics, 128-bit bitboards
- **Tooling and UI**: Python 3.10+ standard library (zero `pip install`), Tkinter `#660099` GUI, GTP protocol, `unittest` (`15` tests)

## Quick Start & Local Verification

Requires only Python 3.10+ and a C++17 compiler (`g++`, `clang++`, or `zig c++`):

```bash
python -m hexai build --opt pgo
python -m hexai play
python -m unittest discover -s tests -v
python scripts/generate_figures.py --check
```

## Repository Layout

```text
native/hex_search.cpp       Single-file pure-CPU C++17 Hex engine v2 (35/35 self-tests)
hexai/                      Python CLI, builder, evaluation harness, referee, and #660099 GUI
docs/                       English and Korean deep-dive technical architecture specs
reports/benchmarks/         Controlled 100g anchors, 8T/30s long-clock, and 12T PGO scaling JSONs
reports/online_battles/     18 replay-verified raw SGF + JSON logs (Davis 7/10, MoHex 3-6)
scripts/generate_figures.py Deterministic EN + KO #660099 SVG generator
tests/test_engine.py        15 unit, GTP, Pondering, GUI, and 18-game SGF replay tests
```

## Scope and Limitations

Explores the **pure-CPU, non-deep-learning** ceiling on **11×11 Hex**. Online bot matches (`14W 4L` cumulative across development, `4W 0L` for final `v2`) run against external server hardware and serve as practical complements to our identical-hardware benchmarks; no superiority claim is made over GPU neural Hex engines (`MoHex-3HNN`).
