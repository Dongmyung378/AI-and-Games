# Hex Search 2.0 | Pure CPU C++17 11×11 Hex Search Engine

[한국어](README.ko.md) | [Technical Architecture](docs/architecture.md) | [Progression Summary](reports/benchmarks/progression_summary.json) | [v2.0 vs v1.2 Anchor](reports/benchmarks/v20_vs_v12_anchor_100g.json) | [Online Match Logs](reports/online_battles/)

**Hex Search 2.0** is a zero-dependency, **pure CPU C++17** search engine (`native/hex_search.cpp`) purpose-built for **11×11 Hex**, with **no GPU, no deep neural network inference, and zero external libraries**. Starting from a clean `v0.0` flat-arena MCTS baseline, every algorithmic and systems upgrade (`v0.0 → v1.0 → v1.1 → v1.2 → v2.0`) was accepted only after winning color-balanced controlled matches against the previous frozen binary, while every sub-50% hypothesis was reverted.

In direct 100-game head-to-head testing (`50` color-balanced pairs, `4 threads`, `0.20s/move`, Portable vs Portable, no Pondering), **`v2.0` defeated frozen `v1.2` `92–8` (`92.0%`, `+424.3 Elo`, 95% CI `[85.0%, 95.9%]`, `42W-8S-0L` with zero double-losses, `p < 0.0001`)**. On 12 CPU threads with 2-stage PGO, the engine sustains **`638.5k it/s`** (`727.8k it/s` midgame) while running 18-cell Radius-2 progressive bias, 0-FP ICE fill-in, and lock-free in-tree H-Search knowledge. Under standard 11×11 pie rule (`swap-pieces`) and an adaptive 300s clock, `v2.0` completed an **undefeated 4–0 sweep of `MoHex 5` (1st & 2nd) and `MoHex 6` (1st & 2nd)**, mathematically proving every single game (`proven_win`) by **Turns 22 to 31** with **48% to 67%** of its clock still remaining.

![Hex Search 2.0 40-Move Victory Over MoHex 6 (Proven Turn 24)](assets/hex-mohex-win.svg)

---

## Live Online Validation (`MoHex 5` & `MoHex 6` 4–0 Sweep)

All 18 external matches were played on 11×11 under standard pie rule (`swap-pieces`) with an adaptive 300-second clock (12 threads + Pondering) against public Hex bots (`Davis 7/10` classic search bots, plus Benzene-family `MoHex 3` at max 100 simulations, `MoHex 4` at 400 simulations, `MoHex 5` at 1,000 simulations, and `MoHex 6` at the next stronger tier). Because remote server hardware is outside local control, these matches are reported as independently replay-verified game logs alongside — never instead of — our identical-hardware controlled benchmarks. Raw SGF and JSON logs live in [`reports/online_battles/`](reports/online_battles/) (14W 4L overall across development; **`v2.0` finalized = 4W 0L**), and every board graphic is deterministically rendered by replaying those records through our independent referee (`tests/test_engine.py`).

### Final `v2.0` Sweep (`MoHex 5` & `MoHex 6`)

| Opponent (AI Side) | Version | Result & Turns | AI Clock / 300s | Direct + Ponder Visits | Key Proof Milestone & Logs |
| :--- | :---: | :---: | :---: | :---: | :--- |
| **MoHex 5** (1st Red) | **`v2.0`** | **Win (43 turns)** | **123.7s** (58.8% left) | 57.1M + 21.7M | **`proven_win` at Turn 25 (`d4`, 1.42s)**; 10 consecutive proven replies ([SGF](reports/online_battles/20261227T085930Z_MoHex_5_first.sgf) / [JSON](reports/online_battles/20261227T085930Z_MoHex_5_first.json)) |
| **MoHex 5** (2nd Blue) | **`v2.0`** | **Win (36 turns, 35 stones + swap)** | **100.0s** (66.7% left) | 41.9M + 17.9M | Never below `50.0%`; T20 `c9` tenuki jump (`59.8% → 76.4%`); **`proven_win` at Turn 22 (`b8`, 0.02s)** ([SGF](reports/online_battles/20261227T090339Z_MoHex_5_second.sgf) / [JSON](reports/online_battles/20261227T090339Z_MoHex_5_second.json)) |
| **MoHex 6** (1st Red) | **`v2.0`** | **Win (41 turns)** | **155.5s** (48.2% left) | 59.5M + 6.1M | Never below `50.0%`; left-edge ladder escape `a10→a6`; **`proven_win` at Turn 31 (`a6`, 0.02s)** ([SGF](reports/online_battles/20261227T090831Z_MoHex_6_first.sgf) / [JSON](reports/online_battles/20261227T090831Z_MoHex_6_first.json)) |
| **MoHex 6** (2nd Blue) | **`v2.0`** | **Win (40 turns, 39 stones + swap)** | **111.8s** (62.7% left) | 51.4M + 18.8M | Never below `50.0%`; **`proven_win` at Turn 24 (`c9`, 0.75s)** + 8 consecutive `<=0.05s` proven replies (`6× 0.00s`) ([SGF](reports/online_battles/20261227T091231Z_MoHex_6_second.sgf) / [JSON](reports/online_battles/20261227T091231Z_MoHex_6_second.json)) |

<details>
<summary>Move-by-Move SGF Tactical Breakdown of the 4–0 MoHex 5 & MoHex 6 Sweep</summary>

1. **vs `MoHex 5` (1st Red, 43 turns, `123.7s`)**: Opens `b11` (`0.00s`, Nash book; opponent declines swap with `c9`), builds an upper-left diagonal wall through T5 `e6` (`+7.52M` Ponder reuse) to T13 `c3` (`48.3% → 55.1%`), seizes center control at T15 `e7` (`62.8%`), and hits **`proven_win` at T25 `d4` (`1.42s`) — 18 plies early**. Finishes via a clean solver relay: `T27–T33` (`0.07s–0.00s` in-tree proof) → `T35–T39` (`hsearch_proven_win`, `0.00s`) → `T41 d10` (`vc_proven_win`, `0.00s`) → `T43 d11` (`tactical_win`, `0.00s`).
2. **vs `MoHex 5` (2nd Blue, 36 turns / 35 stones + swap, `100.0s`)**: Swaps `j8 → h10` at T2 (`0.00s`), maintains `52.5%–59.8%` along the right flank (`+8.12M` Ponder reuse at T12 `j6`), then fires a **cross-board `c9` tenuki at T20 (`59.8% → 76.4%`)** guided by 18-cell PB and Electrical resistance, proving the win at **T22 `b8` (`0.02s`, 14 plies early)** with 8 consecutive proven replies (`T28–T36` all `0.00s`).
3. **vs `MoHex 6` (1st Red, 41 turns, `155.5s`)**: Opens `h2` (`0.01s`, Nash book), locks the top edge via `i3 → g5 (+4.96M Ponder) → f4 → f3 → g2` (`60.6%`), invades the lower-left corner (`e7 → a11`), and calculates an exact **left-edge ladder escape (`a10 → a9 → a8 → a7 → a6`)** to lock **`proven_win` at T31 `a6` (`0.02s`)**, closing T35–T41 in `0.00s` (`hsearch → vc → tactical`).
4. **vs `MoHex 6` (2nd Blue, 40 turns / 39 stones + swap, `111.8s`)**: Swaps `b4 → d2` at T2 (`0.00s`), stacks Pondering reuse on T6 `g5` (`+5.98M`), T14 `j6` (`+5.14M`), and T16 `f9` (`+7.07M`), breaks open the center at **T18 `i6` (`54.0% → 64.6%`)**, and proves **`proven_win` at T24 `c9` (`0.75s`, 16 plies early)**, followed by 8 consecutive proven replies (`T26 0.05s`, `T28 0.01s`, `T30 e8 hsearch`, `T32–T38 4× vc`, `T40 b11 tactical`, all `0.00s`). *(Because pie-rule swap preserves Move `1` numbering in our GUI, this 40-turn game displays 39 numbered stones with `[S]` on Move `1`.)*

</details>

<details>
<summary>Full Historical Online Battle Archive (14 Earlier Games: Davis 7/10, MoHex 3, MoHex 4, and Diagnostic Logs)</summary>

Archived raw logs preserve their pre-release internal actor strings (`hex-search-v3.0/v3.1/v3.2` for `v1.0/v1.1/v1.2`, and pre-tag `hex-search-v1.2` for `v2.0-dev`, `v2.0-R5`, and finalized `v2.0`) without retroactive editing.

| Opponent (AI Side) | Stage | Result & Moves | AI Clock | Key Turning Points & Proof Logs |
| :--- | :---: | :---: | :---: | :--- |
| **Davis 7** (1st / 2nd) | `v1.0` | **2W 0L** (35m / 58m) | 187.4s / 272.4s | Clean sweep with `proven_win` finishes ([1st SGF](reports/online_battles/20261119T064314Z_Davis_7_first.sgf) / [2nd SGF](reports/online_battles/20261119T063451Z_Davis_7_second.sgf)) |
| **Davis 10** (1st / 2nd) | `v1.0` | **2W 0L** (39m / 44m) | 204.8s / 232.9s | Clean sweep on both sides ([1st SGF](reports/online_battles/20261119T064830Z_Davis_10_first.sgf) / [2nd SGF](reports/online_battles/20261119T065645Z_Davis_10_second.sgf)) |
| **MoHex 3** (2nd Blue) | `v1.0` | **Win (68m)** | 287.6s | Swapped `j8`, closed via `a6` `proven_win` ([SGF](reports/online_battles/20261119T071757Z_Mohex_3_second.sgf)) |
| **MoHex 3** (1st Red) | `v1.0` / `v1.1` | 2 Losses (54m / 66m, *Diag*) | 260.6s / 283.9s | Motivated `v1.1` Nash opening book and `v1.2` Exact VC Solver ([v1.0](reports/online_battles/20261119T071004Z_Mohex_3_first.json) / [v1.1](reports/online_battles/20261119T083606Z_Mohex_3_first.json)) |
| **MoHex 3** (1st Red) | `v1.2` | **Win (77m)** | 291.7s | 135.7M visits (+74.8M Ponder), T71 `vc_proven_win` ([SGF](reports/online_battles/20261119T101056Z_Mohex_3_first.sgf)) |
| **MoHex 3** (1st Red) | `v2.0-dev/R5` | **3W 1L** (98m L, 65/43/57m W) | 174.1s–297.3s | Diagnosed opening clock pacing, then won 3 straight ([43m SGF](reports/online_battles/20261226T164356Z_MoHex_3_first.sgf) / [57m SGF](reports/online_battles/20261227T014919Z_MoHex_3_first.sgf)) |
| **MoHex 4** (1st Red) | `v2.0-R5` | **Win (73m)** | 273.3s | T65 `vc_proven_win` against 400-sim MoHex 4 ([SGF](reports/online_battles/20261227T015833Z_MoHex_4_first.sgf)) |
| **MoHex 5** (1st Red) | `v2.0-R5` | Loss (56m, *Diag*) | 240.6s | Exposed midgame policy & in-tree VC gap → **motivated final `v2.0` upgrades** ([JSON](reports/online_battles/20261227T020556Z_MoHex_5_first.json)) |

</details>

**Verified Quantitative Highlights (Intelligence Over Raw Node Count):**
- **Direct 100-Game Anchor (`v2.0` vs Frozen `v1.2`, 4T `0.20s/mv`, Portable vs Portable)**: **`92 / 100 (92.0%, +424.3 Elo)`**, Red `43–7 (86.0%)`, Blue `49–1 (98.0%)`, Pairs **`42W-8S-0L`** (zero double-losses), Wilson 95% CI `[85.0%, 95.9%]`, `p < 0.0001`, while simultaneously running **`1.65×` faster** (`237.5k` vs `144.0k it/s`) ([full JSON](reports/benchmarks/v20_vs_v12_anchor_100g.json))
- **Direct PGO Upgrade Check (`v2.0` vs Frozen `v2.0-R5`)**: Investing CPU time into 18-cell PB, 0-FP ICE, and lock-free in-tree H-Search knowledge reduces raw iterations/sec (`0.805×` in blitz, `0.861×` in 8T/30s), yet per-node intelligence dominates and compounds further on longer clocks:
  - Blitz 100g 2-ply (`4T`, `0.20s/mv`): **`68 / 100 (68.0%, +130.9 Elo, p = 0.0004)`** ([JSON](reports/benchmarks/v20_vs_v20r5_pgo_100g.json))
  - Long-Clock 20g 2-ply (`8T`, `30s V3`, `early_stop=0`): **`15 / 20 (75.0%, +190.8 Elo, Red 7–3, Blue 8–2, p = 0.0414)`** ([JSON](reports/benchmarks/v20_vs_v20r5_8t30s_20g.json))
- **Formal Soundness (0 False Positives)**: `35/35` C++ `--self-test` checks including exhaustive minimax verification across all **19,683** 3×3 connectivity/VC boards + **9,180** dead-cell configurations (including 5-cycle acute-corner theorem) + 18-cell Red/Blue transpose symmetry check

| 2-Stage PGO Scaling ([JSON](reports/benchmarks/v20_scaling_pgo.json)) | 1 Thread | 4 Threads | 8 Threads | **12 Threads** |
| :--- | :---: | :---: | :---: | :---: |
| **Average Throughput (`it/s`)** | `114,181` | `270,595` | `467,099` | **`638,543` (`5.59×`)** |
| **Midgame `midgame_20` (`it/s`)** | `121,790` | `283,908` | `497,417` | **`727,824`** |
| **Endgame `late_40` Exact Solve** | `44.3 ms` | `15.0 ms` | **`10.5 ms`** | **`11.4 ms`** |

![Online Bot Validation Scorecard & v1.2 to v2.0 Breakthrough](assets/hex-online-results.svg)

![Hex Search 2.0 Undefeated 4-0 Sweep Boards Against MoHex 5 and MoHex 6](assets/hex-battle-gallery.svg)

---

## Architecture & Key Methods

Full data structures, memory layout, and equations are documented in [Technical Architecture](docs/architecture.md).

![Pure-CPU Engine Progression from v0.0 to v2.0 and Rejected Ablations](assets/hex-progression.svg)

### 1. Foundation (`v0.0 → v1.2`, Stepwise `+342 Elo`, 100g Direct Anchor `63%`)
- **24-Byte Flat Arena + Lazy Expansion + Separate Flat AMAF Pool**: Eliminates pointer-heavy heap overhead and reduces RSS by up to `4.27×`.
- **Lock-Free Shared-Tree Parallel MCTS + Opponent-Turn Pondering**: Atomic `NODE_EXPANDING` claim, acquire-release publish, virtual loss, and `<1ms` 1-ply subtree rebase (`PONDER;` / `STOP_PONDER`).
- **Two-Distance Potential + Exact Disjoint-Carrier VC Solver + 11×11 50% Nash Opening Book**: Global bottleneck priors, Shannon Pairing Strategy forced-win proofs, and `0.00s` balanced pie-rule openings.

### 2. `v2.0-R5`: Pure-CPU Core Engine Overhaul (`86/100 = 86.0%`, `+315 Elo` vs Frozen `v1.2`)
- **Strict 11×11 128-Bit Bitboard Rollouts & Batched AMAF**: Eliminates generic-size branching and accelerates rollout/AMAF updates while scaling cleanly under 2-stage PGO (`-march=native -flto -fprofile-use`).
- **Algebraic `c=0` `GRAVE-UCB` + Progressive Widening + Tenuki + Swindle**: Replaces expensive Beta sampling with an algebraic fast-path selection loop (`pat_rollout=0`), focused progressive widening, tactical tenuki handling, and swindle pressure in losing positions.
- **Anshelevich Electrical Resistance Potential & Leaf Value (`--elec 1 --elec-val 1`)**: Evaluates global multi-path connectivity resistance across the 11×11 Hex network alongside Two-Distance.
- **Root H-Search + Enhanced VC (`vc_edge3`, `vc_semi`, `double_vc`) + Alpha-Beta Endgame Solver (`ab_solver`, `ab_tt`)**: Combines virtual connection algebra with transposition-table alpha-beta pruning for rapid tactical verification.

### 3. Final `v2.0`: 18-Cell 3-Gen Policy + 0-FP ICE + In-Tree H-Search (`92/100 = +424.3 Elo` vs `v1.2`, `15/20 = +190.8 Elo` vs `v2.0-R5` at 8T/30s)
1. **3-Generation Pure-CPU Policy Iteration 18-Cell Radius-2 Softmax Progressive Bias (`--pat12-pb 1`, `--pb-c 2.4`)**:
   - Extracts radius-2 Hex geometry (`ring6`, `bridge6`, `straight6`, `local_ring6`, `local_bridge6`, `3×wedge`, `3×spoke`, `relvec`, `dist`, `zone72` acute/obtuse × edge classes, `bridge_pair`, plus `PAT18_BSAVE_BONUS`) using **`2,980` convex `L-BFGS-B` parameters** (~19 KB `.rodata`, zero neural nets).
   - Trained across 3 pure-CPU self-play generations (`8,426 → 12,188 → 25,104 → 33,631` strong positions): held-out 90/10 validation reached **NLL `1.8833`, Top-1 `52.59%`, Top-3 `72.92%`, Top-5 `79.67%`**.
   - Packed into the existing 24-byte `SharedNode::prior_bonus` (`hi 8b` = `TwoDist + Electrical`, `lo 8b` = `round(sqrt(rho) * 255)`) with a zero-`sqrt` `INV_SQRT_P1[4096]` LUT.
2. **0-FP Inferior Cell Engine (ICE Fill-In, `--ice 1 --ice-vuln 1 --ice-depth 4`)**:
   - Adds the 5-cycle acute-corner theorem (`9,180` verified dead-cell patterns, 0 false positives), D1+ dead fill, C1 2-cell captured pairs, and acyclic 1-vulnerable domination pruning.
3. **In-Tree Lock-Free H-Search Knowledge (`--knowledge 1 --kn-thresh 512 --kn-ops 25000`) + Empty Row-2 `Template IIIa` Seeding + Long-Clock Tuning (`--early-stop 0`)**:
   - Runs lock-free virtual-connection knowledge inside high-visit tree nodes (`>= 512` visits), seeds empty row-2 edge templates, boosts root H-Search on long clocks (`80ms / 600k ops`), refreshes priors on subtree rebase, and disables premature V3 clock truncation so tree reuse and solver proofs compound cleanly on 300s clocks.

### Rejected Hypotheses (Empirically Reverted Below 50%)

| Rejected Hypothesis | Controlled Score | Root Cause & Engineering Lesson |
| :--- | :---: | :--- |
| 12-Cell Patterns Inside Rollouts | `13/40 (32.5%)` | Cut rollout speed `-34.7%` → moving 18-cell patterns strictly to tree progressive bias unlocked `+191 Elo` |
| Uncapped Ancestor GRAVE | `8/24 (33.3%)` | Large ancestor counts collapsed posterior variance → capping at `32` flipped it to `56.7%` |
| Forced Edge-Ladder Rollout Block | `16/40 (40.0%)` | Wasted tempo on dead edge cells, biasing AMAF statistics |
| AMAF 75% Fraction Cutoff (`v2.0`) | `32/80 (40.0%)` | Truncating late playout AMAF removed critical endgame bridge feedback |
| Global-Pattern Rollout Bias (`v2.0`) | `25/60 (41.7%)` | Overfit rollout move order and degraded AMAF variance |
| Irwin-Hall(4) Thin-Tail Beta | `18/40 (45.0%)` | `+19%` faster, but thin tails weakened right-tail exploration |
| Deterministic LGR Rollouts | `11/24 (45.8%)` | Correlated playouts biased AMAF (probabilistic `lgr_prob=0.75` succeeded) |
| Unbounded Two-Distance (all depths) | `24/50 (48.0%)` | Deep Dijkstra cut speed `-18%` → shallow gating jumped winrate to `68.0%` |
| PUCT-RAVE Selection Hybrid (`v2.0`) | `29/60 (48.3%)` | Diluted RAVE convergence relative to algebraic GRAVE-UCB + progressive bias |

---

## Redesigned Local GUI & Reproduction

Anyone with Python 3.10+ and a C++17 compiler (`g++`, `clang++`, or `zig c++`) can build the engine and play directly against `Hex Search 2.0` with **zero `pip install` dependencies**:

![Hex Search 2.0 Redesigned Purple-Theme GUI Showing MoHex 6 40-Move Victory (English)](assets/hex-demo-gui.png)

```bash
# 1. Build the C++17 engine (portable or 2-stage PGO) and run all 35 built-in formal self-tests
python -m hexai build --opt pgo

# 2. Launch the redesigned 11x11 clickable GUI (EN default, instant EN / 한국어 toggle, or --lang ko)
python -m hexai play

# 3. Standard Hex GTP mode (compatible with HexGui, Benzene, and twogtp)
./.local/bin/hex_search --gtp --workers 12 --game-seconds 300
```

**Redesigned GUI Highlights:**
- **Restful Dark `#660099` Theme + 2× Anti-Aliased Beveled Full-Hex Board**: Deep obsidian-plum surface for eye comfort, Manchester Royal Purple header and accents, interlocking hex-hugging Red & Blue border frames, 3D beveled full-hexagon tiles filling each cell cleanly, translucent 3D full-hex hover previews, and seam-clasped gold winning chain links that never obscure move numbers.
- **Uncluttered Progressive Controls & Calibrated 4-Tier Difficulty**: Clean header matchup badges, live `EN / 한국어` toggle, one-click `Human vs AI` / `Human vs Human` switch (hiding AI side, strength, and evaluation automatically in 2-player mode), empirically calibrated strength tiers (`Casual` 150 visits / `Club` 2,500 visits / `Strong` 1.5s full v2.0 / `Max 2.0` exact `MoHex 6` winning spec: 12T, 300s V3, 24M nodes, 1,536 MiB, Pondering), pie-rule swap keeping Move `1` numbered `1` with an `[S]` badge, and a collapsible `+ Advanced Settings` drawer.

---

## Software Verification

```bash
# Full verification: PGO/portable build, 35 C++ self-tests, 15 Python/SGF replay tests, SVG check
python -m hexai build
python -m unittest discover -s tests -v
python scripts/generate_figures.py --check
```

All **35/35** built-in C++ formal checks (19,683 exhaustive 3×3 connectivity/VC minimax checks, 9,180 dead-cell checks, 18-cell Red/Blue symmetry and bridge-save checks, zero residual virtual loss), **15/15** Python unit/protocol/GTP/GUI and 18-game SGF/JSON replay tests, and deterministic XML-validated SVG regeneration checks run automatically on Windows and Linux (with ASan/UBSan) in [GitHub Actions CI](.github/workflows/tests.yml).

---

## Repository Layout

```text
native/hex_search.cpp       Single-file pure-CPU C++17 Hex engine 2.0 (35/35 self-tests)
hexai/
  referee.py                11x11 Hex board, BFS win-chain tracker & pie-rule referee
  native.py                 Cross-platform C++17 builder (portable/native/2-stage PGO)
  evaluation.py             Color-balanced match runner & bootstrap CI harness
  battle_gui.py             Redesigned dark #660099 full-hex Human vs AI & 2-player Tkinter GUI
  battle.py                 Terminal CLI battle assistant + SGF/JSON logger
  cli.py                    Unified CLI (build, play, battle, scaling, evaluate, replay)
tests/test_engine.py        Unit, GTP, Pondering, GUI & 18-game SGF replay tests
scripts/generate_figures.py Deterministic EN + KO #660099 SVG visual evidence generator
reports/
  benchmarks/               Progression summary, 100g anchors & 12T PGO scaling JSONs
  online_battles/           18 raw SGF + JSON logs (Davis 7/10 and MoHex 3/4/5/6)
assets/                     Generated EN & KO (assets/ko/) SVG figures & GUI screenshots
docs/                       English & Korean deep-dive technical architecture documents
```

---

## Scope & Limitations

This project targets the practical ceiling of a **zero-dependency, pure-CPU 11×11 search engine** without GPU or neural-network inference; it does not claim superiority over large CNN/ResNet neural Hex engines (such as `MoHex-3HNN` or deep AlphaZero-style systems). Live online matches against public bots (`Davis 7/10`, `MoHex 3–6`) cannot control external server-side hardware or thread allocations and are therefore reported strictly as independently replay-verified SGF/JSON live match records alongside our controlled same-hardware benchmarks.
