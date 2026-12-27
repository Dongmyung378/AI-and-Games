# Hex Search 2.0 Technical Architecture

[한국어](architecture.ko.md) | [README](../README.md)

> Release trajectory: `v0.0` (Flat-Arena GRAVE-TS core) → `v1.0` (MCTS-Solver + Two-Distance + Lock-Free Shared-Tree + 6-Ring patterns) → `v1.1` (11×11 Nash opening book + Pondering) → `v1.2` (Exact Disjoint-Carrier VC Solver) → `v2.0-R5` (11×11 128-bit Bitboard + Algebraic GRAVE-UCB + Electrical + Root H-Search + AB/VC-Semi + PGO) → **`v2.0`** (18-Cell 3-Gen Pure-CPU Policy PB + 0-FP ICE Fill-In + In-Tree Lock-Free H-Search Knowledge + Template IIIa + Long-Clock Tuning).

---

## 1. Zero-Dependency Pure-CPU 11×11 Systems Design (`native/hex_search.cpp`)

The entire search engine lives in a single self-contained C++17 translation unit compiled with zero external libraries (`-std=c++17 -O3 -pthread -Wall -Wextra`, 0 warnings) and optional 2-stage Profile-Guided Optimization (`-march=native -flto -fprofile-generate` → workload → `-fprofile-use`). Every hot data structure is specialized exclusively for **11×11 Hex (121 cells)**:

- **128-Bit Bitboard Rollouts (`BitBoard121`) & O(1) Edge-Bitmask Union-Find**:
  - Packs all 121 board cells into two `uint64_t` words (`lo`, `hi`), eliminating dynamic board-size branching and enabling branchless 2-bridge defense replies during playouts.
  - Tracks goal-edge contact in per-component bitmasks inside Union-Find so rollout termination checks run in `O(1)` without full-board BFS.
- **24-Byte `SharedNode` Flat Arena & Separate Flat AMAF Pool**:
  - Nodes live in a contiguous pre-allocated arena (`expand_threshold = 8`) paired with a separate flat AMAF pool (`65%` of RAM budget allocated to AMAF tables, `35%` to tree nodes), reducing RSS up to `4.27×` vs pointer-heavy trees.
  - **Zero-Extra-Byte Dual Prior Packing**: Inside each existing 24-byte `SharedNode::prior_bonus` (`uint16_t`), the high 8 bits store the global connectivity prior (`Two-Distance + Electrical`) and the low 8 bits store the 18-cell radius-2 softmax policy probability (`round(sqrt(rho) * 255)`), adding **0 bytes** of memory per node.
- **Zero-`seq_cst` Lock-Free Shared-Tree Parallelism**:
  - Worker threads synchronize node expansion via `state.fetch_or(NODE_EXPANDING, memory_order_acq_rel)` and relaxed/acquire-release visit updates with virtual loss (`2.0 * vl`) — zero global mutexes and zero `memory_order_seq_cst` fences.

---

## 2. Search Policy: Algebraic `GRAVE-UCB` + 18-Cell 3-Gen Progressive Bias

At each internal node, child selection blends Monte Carlo value, Generalized RAVE (GRAVE) ancestor AMAF statistics (capped at `32` borrowed ancestor pseudo-counts to prevent posterior collapse), and 18-cell radius-2 progressive bias:

$$\beta = \frac{n_{\text{amaf}}}{n_{\text{mc}} + n_{\text{amaf}} + b \cdot n_{\text{mc}} n_{\text{amaf}}}, \qquad \text{Score}(m) = (1 - \beta)\,\bar{Q}_{\text{mc}} + \beta\,\bar{Q}_{\text{amaf}} + c_{\text{pb}}\,\frac{\sqrt{\rho(m)}}{\sqrt{n_{\text{mc}} + 1}}$$

- **Zero-`sqrt` Algebraic Selection (`c = 0`, `pat_rollout = 0`)**:
  - Replaces expensive Beta/Gamma sampling and per-child `std::sqrt` with an algebraic fast-path loop indexed into a precomputed `INV_SQRT_P1[4096]` lookup table (`pb_c = 2.4`), paired with batched AMAF updates, progressive widening (`pw_min = 16`, `pw_c = 3.0`), probabilistic LGR (`lgr_prob = 0.75`), tactical tenuki awareness, and swindle pressure in losing positions.
- **3-Generation Pure-CPU Policy Iteration 18-Cell Softmax (`--pat12-pb 1`)**:
  - Extracts radius-2 Hex geometry around every candidate move: `ring6`, `bridge6`, `straight6`, `local_ring6`, `local_bridge6`, `3×wedge(243)`, `3×spoke(81)`, `relvec(19)`, `dist(7)`, `zone72` (acute/obtuse corner × my_edge × opp_edge), `bridge_pair(16)`, plus `PAT18_BSAVE_BONUS` — **`2,980` convex `L-BFGS-B` parameters** stored in ~19 KB `.rodata` (zero neural networks, zero GPU).
  - Iteratively self-trained across 3 pure-CPU generations (`8,426 → 12,188 → 25,104 → 33,631` strong positions), reaching **90/10 held-out Validation NLL `1.8833`, Top-1 `52.59%`, Top-3 `72.92%`, Top-5 `79.67%`**.

---

## 3. Global Connectivity Evaluators: Two-Distance + Anshelevich Electrical Resistance

- **4-Direction Bucket-Queue Two-Distance (`--two-dist 1`)**: Computes exact minimum stones needed to establish two disjoint paths to both goal edges at shallow tree expansions (gated to shallow depth; unbounded deep Dijkstra lost `24/50 = 48.0%`).
- **Anshelevich Electrical Resistance Network (`--elec 1 --elec-val 1`)**: Solves the 11×11 Hex conductance network to measure multi-path redundancy and global cross-board tension missed by shortest-path metrics, feeding both root/tree priors and leaf evaluation.

---

## 4. Exact Solver Hierarchy: 0-FP ICE Fill-In, In-Tree H-Search, VC & Alpha-Beta

The engine layers four mathematically sound deductive mechanisms with **0 false positives**:

1. **0-FP Inferior Cell Engine (`--ice 1 --ice-vuln 1 --ice-depth 4`)**:
   - D1+ dead-cell fill extended with the **5-cycle acute-corner theorem** (exhaustively verified across **`9,180` patterns**, 0 FP), C1 2-cell captured pairs, and acyclic 1-vulnerable domination pruning to collapse wasted branching factor before search even expands.
2. **Root & In-Tree Lock-Free H-Search Knowledge (`--hsearch 1 --knowledge 1 --kn-thresh 512 --kn-ops 25000`)**:
   - Computes full and semi virtual connections (H-Search) seeded with empty row-2 **`Template IIIa`** edge patterns (`--hs-empty-edge3 1`).
   - Runs automatically inside high-visit shared-tree nodes (`>= 512` visits) without blocking sibling worker threads, backpropagating `NODE_PROVEN_WIN/LOSS` and mustplay filters **14 to 18 plies before physical connection**.
   - On long clocks (`allow >= 2.0s`), root H-Search expands up to `80ms / 600k ops`.
3. **Exact Disjoint-Carrier VC Solver (`vc_edge3`, `vc_semi`, `double_vc`)**:
   - Shannon Pairing Strategy carrier checks and VC-Mustplay pruning, exhaustively verified against an exact minimax oracle across all **19,683** 3×3 boards (`0` false positives).
4. **Alpha-Beta Transposition-Table Endgame Solver (`--ab-solver 1 --ab-tt 1`)**:
   - Solves narrow tactical endgame lines directly alongside MCTS-Solver propagation.

---

## 5. Opening Book, Pondering, V3 Clock & Calibrated GUI Difficulty Ladder

- **11×11 50% Nash Opening Book & Pie-Rule Swap (`--opening-book 1 --swap 1`)**: Plays empirically calibrated 50%-balanced pie-rule openings in `0.00s` and responds accurately to Turn-1 swaps (`swap-pieces` and `swap-sides`).
- **Opponent-Turn Pondering (`PONDER;` / `STOP_PONDER`)**: Expands the shared tree up to `85%` of `node_cap` during the opponent's clock, joins in `<1ms`, rebases surviving visits (`rebase_subtree`), and refreshes root priors.
- **Adaptive V3 Clock (`--early-stop 0`)**: Disabling premature midgame clock truncation preserves tree saturation and reuse on 300s clocks while keeping instant `0.00s` exits for proven wins, proven losses, and single-move forced mustplays.
- **Empirically Calibrated 4-Tier Local GUI Difficulty Ladder (`hexai/battle_gui.py`)**:

| Preset (EN / KO) | Engine Spec | Controlled Verification |
| :--- | :--- | :--- |
| **Casual / 입문** | 1T, fixed `150` visits (basic MCTS, ~2ms) | Friendly beginner tier (`1–19` vs Club) |
| **Club / 중급** *(default `play`)* | 2T, fixed `2,500` visits (TwoDist + 6-ring + basic solver, ~9ms) | **`19–1 (+511.5 Elo)`** vs Casual; `4–12 (-190.8 Elo)` vs frozen `v1.2` |
| **Strong / 강함** | 4T, `1.5s/mv`, full `v2.0` stack (`~387k` visits/mv, 4M nodes) | **`20–0 (100%)`** vs Club |
| **Max 2.0 / 최강 2.0** | **Exact `MoHex 6` sweep spec**: 12T, 300s V3, 24M nodes, 1,536 MiB, Ponder ON | Weakened `8T/1.2s` sim scored **`10–2 (+279.6 Elo)`** vs Strong |

---

## 6. Performance Analysis: Search Intelligence vs Raw Throughput & Scaling

A key engineering result from our controlled JSON benchmarks is how **per-node intelligence outweighs raw rollout speed**:

- **vs Frozen `v1.2` (100g Portable, 4T `0.20s/mv`)**: `v2.0` is simultaneously **`1.65×` faster** (`237.5k` vs `144.0k it/s`) AND **`+424.3 Elo` stronger** (`92–8`, Red `86%`, Blue `98%`, Pairs `42W-8S-0L`, 0 double-losses, `p < 0.0001`).
- **vs Frozen `v2.0-R5` (PGO vs PGO)**: Investing CPU cycles into 18-cell progressive bias, 0-FP ICE fill-in, and lock-free in-tree H-Search knowledge lowers raw iterations/sec (`0.805×` in 4T blitz, `0.861×` in 8T/30s), yet `v2.0` wins **`68–32 (+130.9 Elo, p = 0.0004)`** in 4T blitz and widens the margin to **`15–5 (75.0%, +190.8 Elo, Red 7–3, Blue 8–2, p = 0.0414)`** on 8T/30s clocks.

### 12-Thread 2-Stage PGO Scaling (`reports/benchmarks/v20_scaling_pgo.json`)

| Threads | Avg Throughput (it/s) | Midgame `midgame_20` (it/s) | Endgame `late_40` Solve Time | Speedup vs 1T |
| :---: | :---: | :---: | :---: | :---: |
| 1T | `114,181` | `121,790` | `44.3 ms` | `1.00×` |
| 4T | `270,595` | `283,908` | `15.0 ms` | `2.37×` |
| 8T | `467,099` | `497,417` | **`10.5 ms`** | `4.09×` |
| **12T** | **`638,543`** | **`727,824`** | **`11.4 ms`** | **`5.59×`** |

---

## 7. Formal Verification (`35/35` C++ `--self-test` & CI)

Running `hex_search --self-test` executes **35 built-in formal checks**:
- **19,683** exhaustive 3×3 connectivity, MCTS-Solver, and Exact Disjoint-Carrier VC minimax oracle checks (**0 false positives**).
- **9,180** dead-cell & 5-cycle acute-corner ICE pattern verifications (**0 false positives**).
- **18-cell** Red/Blue transpose symmetry, bridge-save consistency, `BitBoard121` parity, lock-free Pondering zero residual virtual-loss check, and GTP protocol compliance.
- Verified automatically across Windows and Linux (including ASan/UBSan) in [GitHub Actions CI](../.github/workflows/tests.yml) alongside `15/15` Python unit and 18-game SGF replay tests.
