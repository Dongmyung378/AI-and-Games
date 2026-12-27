# Hex Search 2.0 기술 아키텍처

[English](architecture.md) | [README](../README.ko.md)

> 버전 진화: `v0.0` (Flat Arena GRAVE-TS 코어) → `v1.0` (MCTS Solver + Two-Distance + Lock-Free Shared-Tree + 6링 패턴) → `v1.1` (내쉬 파이 룰 오프닝 북 + Pondering) → `v1.2` (Exact Disjoint-Carrier VC Solver) → `v2.0-R5` (11×11 128비트 비트보드 + 대수적 GRAVE-UCB + 전기저항 + H-Search + AB/VC-Semi + PGO) → **`v2.0`** (18셀 3세대 순수 CPU 정책 PB + 무오탐 ICE + 트리 내 무잠금 H-Search 지식 + Template IIIa + 장기전 튜닝).

## 1. 제로 의존성 순수 CPU 11×11 시스템 설계 (`native/hex_search.cpp`)

외부 라이브러리 없이 단일 C++17 소스 파일(`-std=c++17 -O3 -pthread`, 선택적 2단계 PGO `-march=native -flto -fprofile-use`)로 **11×11 Hex 전용** 최적화 구조를 구현했습니다.

- **128비트 비트보드 롤아웃 및 O(1) Edge-Bitmask Union-Find**: 121칸 11×11 보드를 `BitBoard121` 128비트 마스크로 표현해 분기 없는 2브릿지 응수를 실행하고, O(1) 변 비트마스크 Union-Find로 전체 BFS 없이 즉시 승패를 판정합니다.
- **24바이트 Flat Arena 및 별도 Flat AMAF 풀**: 캐시 정렬된 연속 `SharedNode` 아레나(`expand_threshold = 8`)와 별도 Flat AMAF 테이블 풀(RAM의 `65%` AMAF, `35%` 노드)로 포인터 기반 트리 대비 RSS를 최대 `4.27×` 절감합니다.
- **Zero-`seq_cst` Lock-Free Shared-Tree**: 전역 뮤텍스와 `memory_order_seq_cst` 장벽 없이 `state.fetch_or(NODE_EXPANDING, acq_rel)` 기반으로 확장해 12스레드 PGO 환경에서 **평균 `638.5k it/s`**(중반 `727.8k`, 1T 대비 `5.59×`)를 달성합니다.

## 2. 탐색 정책: 대수적 `GRAVE-UCB` 및 18셀 Progressive Bias

각 내부 노드에서 직접 Monte Carlo 승률, GRAVE 조상 AMAF 통계, 그리고 18셀 반경-2 Softmax Progressive Bias를 결합합니다:

$$\beta = \frac{n_{\text{amaf}}}{n_{\text{mc}} + n_{\text{amaf}} + b \cdot n_{\text{mc}} n_{\text{amaf}}}, \qquad \text{Score}(m) = (1 - \beta)\,\bar{Q}_{\text{mc}} + \beta\,\bar{Q}_{\text{amaf}} + c_{\text{pb}}\,\frac{\sqrt{\rho(m)}}{\sqrt{n_{\text{mc}} + 1}}$$

- **Zero-`sqrt` 대수적 선택 루프 (`c = 0`)**: Beta/Gamma 난수 샘플링과 자식별 `std::sqrt` 호출을 제거하고 사전 계산된 `INV_SQRT_P1[4096]` LUT(`pb_c = 2.4`), 배치 AMAF, 점진적 분기 확장(`pw_min = 16`, `pw_c = 3.0`), 손빼기(Tenuki), 열세 역전(Swindle) 로직을 결합했습니다.
- **3세대 순수 CPU 18셀 반경-2 Softmax 정책 (`--pat12-pb 1`)**:
  - 특징 구성: `ring6`, `bridge6`, `straight6`, `local_ring6`, `local_bridge6`, `3×wedge(243)`, `3×spoke(81)`, `relvec(19)`, `dist(7)`, `zone72`(예각/둔각 × 아군/상대 변 거리), `bridge_pair(16)`, `PAT18_BSAVE_BONUS` — 총 **`2,980`개 볼록 `L-BFGS-B` 파라미터**(~19 KB `.rodata`, 신경망 0개).
  - 순수 CPU 자가대국 3세대 반복 학습(`8,426 → 12,188 → 25,104 → 33,631` 강국면)으로 90/10 검증셋 **NLL `1.8833`, Top-1 `52.59%`, Top-3 `72.92%`, Top-5 `79.67%`**를 기록했습니다.
  - 기존 24바이트 `SharedNode::prior_bonus`(`상위 8비트` = TwoDist + Electrical, `하위 8비트` = `round(sqrt(rho) * 255)`)에 추가 메모리 0바이트로 패킹됩니다.

## 3. 전역 연결 평가: Two-Distance 및 Anshelevich 전기저항 네트워크

- **4방향 버킷 큐 Two-Distance**: 얕은 트리 확장에서 양쪽 목표 변까지 서로 독립적인 2개 경로를 확보하는 최소 돌 수를 계산합니다.
- **Anshelevich 전기저항 네트워크 (`--elec 1 --elec-val 1`)**: 11×11 Hex 그래프의 컨덕턴스 네트워크를 풀어 최단 경로 휴리스틱이 놓치는 다중 경로 여유도와 전역 긴장도를 프라이어와 리프 평가에 반영합니다.

## 4. 정확 솔버, 무오탐 ICE 및 트리 내 무잠금 H-Search 지식 계산

- **무오탐 열등 셀 엔진 (`--ice 1 --ice-vuln 1 --ice-depth 4`)**: **5-사이클 예각 코너 정리**가 추가된 D1+ Dead Cell 채우기(**9,180개 배치 전수 검증**, 오탐 0건), C1 2셀 포획 쌍, 비순환 1-취약 지배 프루닝으로 불필요한 분기를 제거합니다.
- **루트 및 트리 내 무잠금 H-Search 지식 (`--hsearch 1 --knowledge 1 --kn-thresh 512 --kn-ops 25000`)**:
  - 완전/반가상 연결(H-Search)과 2열 빈칸 `Template IIIa` 엣지 시딩(`--hs-empty-edge3 1`)을 수행합니다.
  - 방문 수 `512` 이상 핵심 노드에서 다른 워커를 막지 않고 무잠금 가상 연결 지식을 계산해 물리적 연결 15~20플라이 전부터 `NODE_PROVEN_WIN/LOSS`와 Mustplay를 역전파합니다.
  - 장기전(`allow >= 2.0s`)에서는 루트 H-Search 예산을 `80ms / 600k ops`까지 확장합니다.
- **Exact Disjoint-Carrier VC 솔버 및 알파베타 종반 솔버 (`ab_solver`, `ab_tt`, `vc_edge3`, `vc_semi`, `double_vc`)**: `--self-test`(**35/35**)에서 3×3 전체 **19,683개 보드** 미니맥스 오라클과 전수 대조해 **오탐 0건**을 증명합니다.

## 5. 서브트리 재사용, Pondering 및 장기전 시계 제어

- **상대 턴 Pondering (`PONDER;` / `STOP_PONDER`)**: 상대 사고 시간 동안 `node_cap`의 `85%`까지 공유 트리를 확장하고, 상대 수 입력 즉시 `<1ms` 안에 합류해 살아남은 서브트리를 리베이스(`rebase_subtree`)하며 루트 프라이어를 갱신합니다.
- **적응형 V3 시계 및 `early_stop = false`**: 조기 시계 절단으로 인한 트리 포화 손실을 없애고 필승/필패/강제 Mustplay에서만 `0.00초` 즉시 착수하도록 정교화해, `MoHex 5`와 `MoHex 6` 4판 모두 **22~31수 사이 수학적 필승 증명**을 달성했습니다.
