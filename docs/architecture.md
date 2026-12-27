# Hex Search 2.0 Technical Architecture

[한국어](architecture.ko.md) | [README](../README.md)

> Version progression: `v0.0` (Flat Arena GRAVE-TS core) → `v1.0` (MCTS Solver + Two-Distance + Lock-Free Shared-Tree + 6-Ring patterns) → `v1.1` (Nash pie-rule opening book + Pondering) → `v1.2` (Exact Disjoint-Carrier VC Solver) → `v2.0-R5` (11×11 128-bit Bitboard + Algebraic GRAVE-UCB + Electrical + H-Search + AB/VC-Semi + PGO) → **`v2.0`** (18-Cell 3-Gen Pure-CPU Policy PB + 0-FP ICE Fill-In + In-Tree Lock-Free H-Search Knowledge + Template IIIa + Long-Clock Tuning).

## 1. Zero-Dependency Pure-CPU 11×11 Systems Design (`native/hex_search.cpp`)

The engine is a single self-contained C++17 translation unit with zero external libraries (`-std=c++17 -O3 -pthread`, plus optional 2-stage PGO `-march=native -flto -fprofile-use`), strictly specialized for **11×11 Hex**:

- **128-Bit Bitboard Rollouts & O(1) Edge-Bitmask Union-Find**: Represents 121-cell 11×11 stone sets in compact 128-bit bitmasks (`BitBoard121`) with branchless 2-bridge defense replies, while O(1) edge-bitmask Union-Find terminates rollouts without full-board BFS.
- **24-Byte Flat Arena & Separate Flat AMAF Pool**: Contiguous cache-aligned `SharedNode` arena (`expand_threshold = 8`) paired with a separate flat AMAF table pool (`65%` RAM AMAF, `35%` nodes), keeping RSS up to `4.27×` lower than pointer-based trees.
- **Zero-`seq_cst` Lock-Free Shared-Tree**: Uses `memory_order_relaxed` / `memory_order_acq_rel` atomics (`state.fetch_or(NODE_EXPANDING, acq_rel)`) with zero global locks and zero `memory_order_seq_cst` barriers, scaling to **`638.5k it/s`** avg (`727.8k` midgame, `5.59×` vs 1T) on 12 threads under PGO.

## 2. Search Policy: Algebraic `GRAVE-UCB` + 18-Cell Progressive Bias

At each internal node, children combine direct Monte Carlo returns, Generalized RAVE (GRAVE) ancestor AMAF estimates, and 18-cell radius-2 softmax progressive bias:

$$\beta = \frac{n_{\text{amaf}}}{n_{\text{mc}} + n_{\text{amaf}} + b \cdot n_{\text{mc}} n_{\text{amaf}}}, \qquad \text{Score}(m) = (1 - \beta)\,\bar{Q}_{\text{mc}} + \beta\,\bar{Q}_{\text{amaf}} + c_{\text{pb}}\,\frac{\sqrt{\rho(m)}}{\sqrt{n_{\text{mc}} + 1}}$$

- **Zero-`sqrt` Algebraic Selection (`c = 0`)**: Replaces Beta/Gamma sampling and per-child `std::sqrt` with an algebraic fast-path loop and a precomputed `INV_SQRT_P1[4096]` lookup table (`pb_c = 2.4`), paired with batched AMAF, progressive widening (`pw_min = 16`, `pw_c = 3.0`), tenuki awareness, and swindle pressure.
- **3-Generation Pure-CPU 18-Cell Radius-2 Softmax Policy (`--pat12-pb 1`)**:
  - Features: `ring6`, `bridge6`, `straight6`, `local_ring6`, `local_bridge6`, `3×wedge(243)`, `3×spoke(81)`, `relvec(19)`, `dist(7)`, `zone72` (acute/obtuse × my_edge × opp_edge), `bridge_pair(16)`, and `PAT18_BSAVE_BONUS` — **`2,980` convex `L-BFGS-B` parameters** (~19 KB `.rodata`, zero neural nets).
  - Iterated over 3 pure-CPU self-play generations (`8,426 → 12,188 → 25,104 → 33,631` strong positions), reaching **90/10 held-out Val NLL `1.8833`, Top-1 `52.59%`, Top-3 `72.92%`, Top-5 `79.67%`**.
  - Packed into the existing 24-byte `SharedNode::prior_bonus` (`hi 8b` = `TwoDist + Electrical`, `lo 8b` = `round(sqrt(rho) * 255)`), incurring zero extra memory per tree node.

## 3. Global Connectivity Evaluation: Two-Distance + Anshelevich Electrical Resistance

- **4-Direction Bucket-Queue Two-Distance**: Computes the exact minimum stones required to secure two disjoint paths to both goal edges at shallow tree expansions.
- **Anshelevich Electrical Resistance Network (`--elec 1 --elec-val 1`)**: Solves the Hex conductance network on 11×11 to capture multi-path redundancy and global strategic tension missed by shortest-path metrics, contributing both to root/tree priors and leaf evaluation.

## 4. Exact Solvers, 0-FP ICE Fill-In & In-Tree Lock-Free H-Search Knowledge

- **0-FP Inferior Cell Engine (`--ice 1 --ice-vuln 1 --ice-depth 4`)**: Combines D1+ dead-cell fill (extended with the **5-cycle acute-corner theorem**, verified across **`9,180` configurations** with 0 false positives), C1 2-cell captured pairs, and acyclic 1-vulnerable domination pruning.
- **Root & In-Tree Lock-Free H-Search Knowledge (`--hsearch 1 --knowledge 1 --kn-thresh 512 --kn-ops 25000`)**:
  - Computes exact full and semi virtual connections (H-Search) plus empty row-2 `Template IIIa` edge seeding (`--hs-empty-edge3 1`).
  - Runs automatically inside high-visit shared-tree nodes (`>= 512` visits) without blocking sibling worker threads, backpropagating `NODE_PROVEN_WIN/LOSS` and mustplay filters 15 to 20 plies before physical connection.
  - On long clocks (`allow >= 2.0s`), root H-Search expands up to `80ms / 600k ops`.
- **Exact Disjoint-Carrier VC Solver + Alpha-Beta Endgame Solver (`ab_solver`, `ab_tt`, `vc_edge3`, `vc_semi`, `double_vc`)**: Verified with **0 false positives** across all **19,683** 3×3 boards against an exact minimax oracle in `--self-test` (`35/35` checks).

## 5. Subtree Reuse, Pondering & Long-Clock Management

- **Opponent-Turn Pondering (`PONDER;` / `STOP_PONDER`)**: Expands the shared tree up to `85%` of `node_cap` during the opponent's clock and joins in `<1ms` when the reply arrives, rebasing surviving visits and refreshing root priors (`rebase_subtree`).
- **Adaptive V3 Clock & `early_stop = false`**: Disabling premature midgame clock truncation preserves tree saturation and reuse on 300s clocks while keeping instant `0.00s` exits for proven wins, proven losses, and single-move forced mustplays — enabling **Turns 22 to 31 `proven_win` solves** across all four `MoHex 5` and `MoHex 6` games.
