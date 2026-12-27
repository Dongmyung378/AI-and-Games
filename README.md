# Hex Search 2.0 | Pure CPU C++17 11×11 Hex Engine

[한국어](README.ko.md) | [Technical Architecture](docs/architecture.md) | [Benchmark Data](reports/benchmarks/) | [Online Game Logs (18 SGFs)](reports/online_battles/)

**Hex Search 2.0** is a standalone, **pure-CPU C++17** search engine built exclusively for **11×11 Hex** — with **zero GPU, zero deep neural networks, and zero external dependencies** (`native/hex_search.cpp`). Every upgrade from `v0.0` to `v2.0` was kept only after beating the previous frozen binary in color-balanced controlled matches.

| Headline Result | Measured Evidence |
| :--- | :--- |
| **vs Frozen `v1.2` (100-Game Direct)** | **`92–8` (`92.0%`, `+424.3 Elo`)**, Red `86%` / Blue `98%`, **0 double-losses**, `1.65×` faster (`p < 0.0001`) |
| **vs `MoHex 5` & `MoHex 6` (Online)** | **`4–0` undefeated sweep** (both 1st and 2nd player), all 4 games mathematically proven by **Turns 22–31** |
| **12-Thread PGO Speed** | **`638.5k it/s`** average (`727.8k` midgame, `5.59×` vs 1T), endgame solved in **`10.5 ms`** (8T) |
| **Formal Verification** | **`35/35` C++ self-tests**, **0 false positives** across `19,683` 3×3 minimax boards + `9,180` dead cells |

![Verified 40-Turn Victory: Hex Search 2.0 vs MoHex 6 (2nd Player)](assets/hex-mohex-win.svg)

---

## Quick Start & Interactive GUI

Requires only **Python 3.10+** and a **C++17 compiler** (`g++`, `clang++`, or `zig c++`) — no `pip install` needed:

```bash
# 1. Build the C++17 engine (2-stage PGO recommended) and run all 35 built-in self-tests
python -m hexai build --opt pgo

# 2. Launch the clickable 11x11 GUI (live EN / 한국어 switch, or pass --lang ko)
python -m hexai play

# 3. Verify all unit, protocol, GUI, and 18-game SGF replay tests
python -m unittest discover -s tests -v
```

![Hex Search 2.0 Dark #660099 Full-Hexagon Local GUI](assets/hex-demo-gui.png)

- **Clean Dark `#660099` Full-Hex Design**: Restful dark plum canvas, interlocking hex-hugging Red & Blue borders, 3D beveled full-hexagon tiles, translucent full-hex hover preview, and seam-clasped gold winning chains that never cover move numbers.
- **Simple Controls & Calibrated 4-Tier Difficulty**: Switch instantly between `Human vs AI` and `Human vs Human` (hiding AI options automatically in 2-player mode), pie-rule swap keeping Move `1` numbered `1` with an `[S]` badge, plus four empirically tested strength tiers:
  - **Casual**: `150` visits/move (1T, ~2ms) — beginner-friendly
  - **Club** *(default)*: `2,500` visits/move (2T, ~9ms) — fun, fast tactical play (`+512 Elo` over Casual)
  - **Strong**: `1.5s/move` full `v2.0` stack (4T, `~387k` visits/move) — sweeps Club `20–0`
  - **Max 2.0**: Exact `MoHex 6` winning spec (12T, 300s V3 clock, 24M nodes, 1,536 MiB, Pondering ON)
- **Standard GTP Mode**: `./.local/bin/hex_search --gtp --workers 12 --game-seconds 300` (compatible with HexGui / Benzene / twogtp).

---

## How It Works (4 Core Pillars)

Instead of relying on a GPU neural network, `Hex Search 2.0` combines four tightly integrated pure-CPU techniques inside a single 24-byte-per-node memory layout (full equations, bitboard layout, and flags in [Technical Architecture](docs/architecture.md)):

1. **11×11 Pure-CPU Hardware Speed**:
   - **128-bit bitboard rollouts** with branchless 2-bridge defense and `O(1)` edge-bitmask Union-Find win detection.
   - **24-byte Flat Arena + Lock-Free Shared-Tree** (zero global mutexes, zero `seq_cst` fences) + 2-stage PGO (`638.5k it/s` on 12 threads).
2. **Smarter Search Without Deep Learning**:
   - **Algebraic `GRAVE-UCB` + 18-Cell Radius-2 Policy**: `2,980` convex `L-BFGS-B` parameters (~19 KB `.rodata`) self-trained across 3 pure-CPU generations (`33,631` strong positions, `79.67%` Top-5 move accuracy) packed with **0 extra bytes** inside each tree node.
   - Paired with Progressive Widening, probabilistic LGR, tactical Tenuki awareness, and Swindle pressure when behind.
3. **Global Board Vision**:
   - **Two-Distance + Anshelevich Electrical Resistance** evaluate multi-path connectivity and global bottlenecks across the full 11×11 rhombus.
4. **Exact Mathematical Proof & Pruning (0 False Positives)**:
   - **0-FP Inferior Cell Engine (ICE)**: Eliminates provably dead (`9,180` verified patterns), captured, and dominated cells before search branches.
   - **In-Tree Lock-Free H-Search + Exact VC + Alpha-Beta Solver**: Proves forced wins **14–18 moves before physical connection** without stalling sibling threads, backed by a 50% Nash pie-rule opening book and `<1ms` opponent-turn Pondering.

![Pure-CPU Engine Progression from v0.0 to v2.0 and Rejected Ablations](assets/hex-progression.svg)

<details>
<summary>9 Hypotheses Tested and Reverted Below 50% (Empirical Engineering Log)</summary>

| Reverted Idea | Controlled Score | Lesson Learned |
| :--- | :---: | :--- |
| 12-Cell Patterns inside Rollouts | `13/40 (32.5%)` | Cut rollout speed `-34.7%`; moving patterns strictly to tree progressive bias unlocked `+191 Elo` |
| Uncapped Ancestor GRAVE | `8/24 (33.3%)` | Collapsed variance; capping ancestor counts at `32` flipped it to `56.7%` |
| Forced Edge-Ladder Rollout Block | `16/40 (40.0%)` | Wasted tempo on dead edge cells and biased AMAF |
| AMAF 75% Fraction Cutoff (`v2.0`) | `32/80 (40.0%)` | Dropping late playout AMAF hurt endgame bridge accuracy |
| Global-Pattern Rollout Bias (`v2.0`) | `25/60 (41.7%)` | Overfit rollout move order and degraded AMAF diversity |
| Irwin-Hall(4) Thin-Tail Beta | `18/40 (45.0%)` | Faster (`+19%`), but thin tails weakened exploration |
| Deterministic LGR Rollouts | `11/24 (45.8%)` | Correlated playouts biased AMAF (probabilistic `0.75` succeeded) |
| Unbounded Two-Distance (all depths) | `24/50 (48.0%)` | Deep Dijkstra cut speed `-18%`; shallow gating jumped to `68.0%` |
| PUCT-RAVE Selection Hybrid (`v2.0`) | `29/60 (48.3%)` | Diluted RAVE convergence relative to algebraic GRAVE-UCB + PB |

</details>

---

## Benchmarks & Online Bot Validation

### Controlled Identical-Hardware Benchmarks

| Matchup | Conditions | Score & Elo | Key Takeaway |
| :--- | :--- | :---: | :--- |
| **`v2.0` vs Frozen `v1.2`** ([JSON](reports/benchmarks/v20_vs_v12_anchor_100g.json)) | Portable vs Portable, 4T, `0.20s/mv`, 50 pairs | **`92–8` (`+424.3 Elo`)** | Red `86%`, Blue `98%`, **0 double-losses**, `1.65×` faster (`p < 0.0001`) |
| **`v2.0` vs `v2.0-R5` (Blitz)** ([JSON](reports/benchmarks/v20_vs_v20r5_pgo_100g.json)) | PGO vs PGO, 4T, `0.20s/mv`, 100g | **`68–32` (`+130.9 Elo`)** | Per-node intelligence beats `0.805×` raw it/s (`p = 0.0004`) |
| **`v2.0` vs `v2.0-R5` (Long)** ([JSON](reports/benchmarks/v20_vs_v20r5_8t30s_20g.json)) | PGO vs PGO, **8T, 30s V3**, 20g | **`15–5` (`+190.8 Elo`)** | Margin widens on longer clocks: Red `7–3`, Blue `8–2` (`p = 0.0414`) |

| 2-Stage PGO Scaling ([JSON](reports/benchmarks/v20_scaling_pgo.json)) | 1T | 4T | 8T | **12T** |
| :--- | :---: | :---: | :---: | :---: |
| **Average Throughput (`it/s`)** | `114,181` | `270,595` | `467,099` | **`638,543` (`5.59×`)** |
| **Midgame `midgame_20` (`it/s`)** | `121,790` | `283,908` | `497,417` | **`727,824`** |
| **Endgame `late_40` Exact Solve** | `44.3 ms` | `15.0 ms` | **`10.5 ms`** | **`11.4 ms`** |

### Live Online Matches (`MoHex 5` & `MoHex 6` 4–0 Sweep)

Played on 11×11 under standard pie rule (`swap-pieces`) and a 300s clock (12T + Pondering) against public Hex bots (`Davis 7/10` classic search bots; Benzene-family `MoHex 3` at 100 sims, `MoHex 4` at 400 sims, `MoHex 5` at 1,000 sims, and `MoHex 6`). Because remote server hardware is external, these 18 replay-verified logs (`14W 4L` across development; **final `v2.0` = `4W 0L`**) complement our identical-hardware benchmarks.

| Opponent (AI Side) | Result & Turns | AI Clock / 300s | Early Proof Milestone & Logs |
| :--- | :---: | :---: | :--- |
| **MoHex 5** (1st Red) | **Win (43 turns)** | `123.7s` (58.8% left) | **`proven_win` Turn 25 (`d4`, 1.42s)** ([SGF](reports/online_battles/20261227T085930Z_MoHex_5_first.sgf) / [JSON](reports/online_battles/20261227T085930Z_MoHex_5_first.json)) |
| **MoHex 5** (2nd Blue) | **Win (36 turns, 35 stones+swap)** | `100.0s` (66.7% left) | T20 `c9` tenuki jump; **`proven_win` Turn 22 (`b8`, 0.02s)** ([SGF](reports/online_battles/20261227T090339Z_MoHex_5_second.sgf) / [JSON](reports/online_battles/20261227T090339Z_MoHex_5_second.json)) |
| **MoHex 6** (1st Red) | **Win (41 turns)** | `155.5s` (48.2% left) | Left-edge ladder escape; **`proven_win` Turn 31 (`a6`, 0.02s)** ([SGF](reports/online_battles/20261227T090831Z_MoHex_6_first.sgf) / [JSON](reports/online_battles/20261227T090831Z_MoHex_6_first.json)) |
| **MoHex 6** (2nd Blue) | **Win (40 turns, 39 stones+swap)** | `111.8s` (62.7% left) | **`proven_win` Turn 24 (`c9`, 0.75s)** + 8 replies `<=0.05s` (`6× 0.00s`) ([SGF](reports/online_battles/20261227T091231Z_MoHex_6_second.sgf) / [JSON](reports/online_battles/20261227T091231Z_MoHex_6_second.json)) |

![Online Bot Validation Scorecard & v1.2 to v2.0 Breakthrough](assets/hex-online-results.svg)

![Hex Search 2.0 Undefeated 4-0 Sweep Boards Against MoHex 5 and MoHex 6](assets/hex-battle-gallery.svg)

<details>
<summary>Move-by-Move SGF Tactical Notes (4–0 Sweep) & 14 Historical Development Logs</summary>

#### Tactical Turning Points (`MoHex 5` & `MoHex 6` 4–0 Sweep)
1. **MoHex 5 (1st Red, 43 turns)**: T1 `b11` Nash opening → T5 `e6` (`+7.52M` Ponder) → T15 `e7` (`62.8%`) → **`proven_win` at T25 `d4` (`1.42s`, 18 plies early)**, finished by a 3-tier solver relay (`T35–T39 hsearch` → `T41 vc` → `T43 tactical`, all `0.00s`).
2. **MoHex 5 (2nd Blue, 36 turns / 35 stones + swap)**: T2 swap `j8→h10` → T12 `j6` (`+8.12M` Ponder) → **T20 `c9` cross-board tenuki (`59.8% → 76.4%`)** → **`proven_win` at T22 `b8` (`0.02s`, 14 plies early)**.
3. **MoHex 6 (1st Red, 41 turns)**: T1 `h2` Nash opening → T11 `g2` (`60.6%`) → `e7→a11` corner invasion → **left-edge ladder escape `a10→a6` locking `proven_win` at T31 `a6` (`0.02s`)**.
4. **MoHex 6 (2nd Blue, 40 turns / 39 stones + swap)**: T2 swap `b4→d2` → Ponder reuse surges at `g5` (`+5.98M`), `j6` (`+5.14M`), `f9` (`+7.07M`) → T18 `i6` (`54.0% → 64.6%`) → **`proven_win` at T24 `c9` (`0.75s`, 16 plies early)** + 8 proven replies (`T26 0.05s`, `T28 0.01s`, `T30–T40 6× 0.00s`). *(Our GUI preserves Move `1` numbering on swap, so 40 turns display as 39 numbered stones with `[S]` on Move `1`.)*

#### Earlier Online Archive (14 Games: `Davis 7/10`, `MoHex 3`, `MoHex 4`, and Diagnostic Losses)

| Opponent (AI Side) | Stage | Result | Notes & Logs |
| :--- | :---: | :---: | :--- |
| **Davis 7 & 10** (1st / 2nd) | `v1.0` | **4W 0L** | Clean sweep (35–58m): [Davis 7 1st](reports/online_battles/20261119T064314Z_Davis_7_first.sgf) / [Davis 10 1st](reports/online_battles/20261119T064830Z_Davis_10_first.sgf) |
| **MoHex 3** (1st / 2nd) | `v1.0`–`v2.0-R5` | **5W 3L** | 3 early diagnostic losses motivated Nash book, VC solver, and clock pacing; cleared cleanly in [v1.2 77m](reports/online_battles/20261119T101056Z_Mohex_3_first.sgf) and [v2.0-R5 57m](reports/online_battles/20261227T014919Z_MoHex_3_first.sgf) |
| **MoHex 4** (1st Red) | `v2.0-R5` | **1W 0L** | 73m win, T65 `vc_proven_win` ([SGF](reports/online_battles/20261227T015833Z_MoHex_4_first.sgf)) |
| **MoHex 5** (1st Red) | `v2.0-R5` | 0W 1L *(Diag)* | 56m loss exposed midgame policy & in-tree VC gap → motivated final `v2.0` ([JSON](reports/online_battles/20261227T020556Z_MoHex_5_first.json)) |

</details>

---

## Repository Structure & Scope

```text
native/hex_search.cpp       Single-file pure-CPU C++17 Hex engine 2.0 (35/35 self-tests)
hexai/                      Python CLI, builder, evaluation harness, referee & dark #660099 GUI
docs/                       English & Korean deep-dive technical architecture specs
reports/benchmarks/         Controlled 100g anchors, 8T/30s check & 12T PGO scaling JSONs
reports/online_battles/     18 replay-verified raw SGF + JSON logs (Davis 7/10, MoHex 3-6)
scripts/generate_figures.py Deterministic EN + KO #660099 SVG generator
tests/test_engine.py        15 unit, GTP, Pondering, GUI & 18-game SGF replay tests
```

- **CI Verification**: All `35/35` C++ self-tests, `15/15` Python/SGF replay tests, and deterministic SVG checks run on Windows and Linux (with ASan/UBSan) in [GitHub Actions](.github/workflows/tests.yml).
- **Scope**: Explores the **pure-CPU, non-deep-learning** ceiling on **11×11 Hex**; makes no superiority claim over GPU deep-neural Hex engines (`MoHex-3HNN`).
