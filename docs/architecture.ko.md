# Hex Search 2.0 기술 아키텍처

[English](architecture.md) | [README](../README.ko.md)

> 버전 진화: `v0.0` (Flat Arena GRAVE-TS 코어) → `v1.0` (MCTS-Solver + Two-Distance + Lock-Free Shared-Tree + 6링 패턴) → `v1.1` (11×11 내쉬 오프닝 북 + Pondering) → `v1.2` (Exact Disjoint-Carrier VC Solver) → `v2.0-R5` (11×11 128비트 비트보드 + 대수적 GRAVE-UCB + 전기저항 + 루트 H-Search + AB/VC-Semi + PGO) → **`v2.0`** (18셀 3세대 순수 CPU 정책 PB + 무오탐 ICE + 트리 내 무잠금 H-Search 지식 + Template IIIa + 장기전 튜닝).

---

## 1. 제로 의존성 순수 CPU 11×11 시스템 설계 (`native/hex_search.cpp`)

외부 라이브러리 없이 단일 C++17 소스 파일(`-std=c++17 -O3 -pthread -Wall -Wextra`, 경고 0건)과 선택적 2단계 PGO(`-march=native -flto -fprofile-generate` → 프로파일링 → `-fprofile-use`)로 **11×11 Hex(121칸) 전용** 최적화 구조를 구현했습니다.

- **128비트 비트보드 롤아웃 (`BitBoard121`) 및 O(1) Edge-Bitmask Union-Find**:
  - 121칸 보드를 두 개의 `uint64_t`(`lo`, `hi`)로 표현해 가변 크기 분기를 제거하고, 롤아웃 도중 분기 없는 2브릿지 방어 응수를 실행합니다.
  - Union-Find 컴포넌트별 목표 변 접촉 비트마스크를 유지해 전체 BFS 없이 `O(1)`로 롤아웃 종료를 판정합니다.
- **24바이트 `SharedNode` Flat Arena 및 별도 Flat AMAF 풀**:
  - 캐시 정렬된 연속 메모리 아레나(`expand_threshold = 8`)와 별도 Flat AMAF 풀(RAM 예산의 `65%` AMAF, `35%` 노드)로 포인터 기반 트리 대비 RSS를 최대 `4.27×` 절감합니다.
  - **추가 메모리 0바이트 이중 프라이어 패킹**: 기존 24바이트 `SharedNode::prior_bonus`(`uint16_t`)의 상위 8비트에 전역 연결 프라이어(`Two-Distance + 전기저항`), 하위 8비트에 18셀 반경-2 Softmax 정책 확률(`round(sqrt(rho) * 255)`)을 무손실 패킹합니다.
- **Zero-`seq_cst` Lock-Free Shared-Tree 병렬화**:
  - 전역 뮤텍스와 `memory_order_seq_cst` 장벽 없이 `state.fetch_or(NODE_EXPANDING, memory_order_acq_rel)`와 Virtual Loss(`2.0 * vl`)만으로 워커 스레드 간 공유 트리를 확장합니다.

---

## 2. 탐색 정책: 대수적 `GRAVE-UCB` 및 18셀 3세대 Progressive Bias

각 내부 노드에서 직접 Monte Carlo 승률, GRAVE 조상 AMAF 통계(사후 분산 붕괴를 막기 위해 조상 카운트 상한 `32` 적용), 그리고 18셀 반경-2 Progressive Bias를 결합합니다:

$$\beta = \frac{n_{\text{amaf}}}{n_{\text{mc}} + n_{\text{amaf}} + b \cdot n_{\text{mc}} n_{\text{amaf}}}, \qquad \text{Score}(m) = (1 - \beta)\,\bar{Q}_{\text{mc}} + \beta\,\bar{Q}_{\text{amaf}} + c_{\text{pb}}\,\frac{\sqrt{\rho(m)}}{\sqrt{n_{\text{mc}} + 1}}$$

- **Zero-`sqrt` 대수적 선택 루프 (`c = 0`, `pat_rollout = 0`)**:
  - 비용이 큰 Beta/Gamma 샘플링과 자식별 `std::sqrt` 호출을 제거하고 사전 계산된 `INV_SQRT_P1[4096]` LUT(`pb_c = 2.4`), 배치 AMAF, 점진적 분기 확장(`pw_min = 16`, `pw_c = 3.0`), 확률적 LGR(`lgr_prob = 0.75`), 손빼기(Tenuki), 열세 역전(Swindle) 로직을 결합했습니다.
- **3세대 순수 CPU 정책 반복 18셀 반경-2 Softmax (`--pat12-pb 1`)**:
  - 모든 후보 수 주변의 반경-2 기하 특징(`ring6`, `bridge6`, `straight6`, `local_ring6`, `local_bridge6`, `3×wedge(243)`, `3×spoke(81)`, `relvec(19)`, `dist(7)`, `zone72` 예각/둔각 × 아군/상대 변 거리, `bridge_pair(16)`, `PAT18_BSAVE_BONUS`) 총 **`2,980`개 볼록 `L-BFGS-B` 파라미터**를 ~19 KB `.rodata` 상수 테이블로 내장했습니다(신경망 0개, GPU 미사용).
  - 순수 CPU 자가대국 3세대 반복 학습(`8,426 → 12,188 → 25,104 → 33,631` 강국면)으로 90/10 검증셋 기준 **NLL 1.8833, Top-1 52.59%, Top-3 72.92%, Top-5 79.67%** 성적을 달성했습니다.

---

## 3. 전역 연결 평가: Two-Distance 및 Anshelevich 전기저항 네트워크

- **4방향 버킷 큐 Two-Distance (`--two-dist 1`)**: 얕은 트리 확장에서 양쪽 목표 변까지 서로 독립적인 2개 경로를 확보하는 최소 돌 수를 계산합니다(전 깊이 적용 시 속도 `-18%`, `24/50 = 48.0%`로 기각되어 얕은 깊이 제한을 채택).
- **Anshelevich 전기저항 네트워크 (`--elec 1 --elec-val 1`)**: 11×11 Hex 컨덕턴스 네트워크를 풀어 최단 경로 지표가 놓치는 다중 경로 여유도와 전역 긴장도를 프라이어와 리프 평가에 반영합니다.

---

## 4. 정확 솔버 계층: 무오탐 ICE, 트리 내 H-Search, Exact VC 및 알파베타

엔진은 **오탐 0건**이 수학적으로 검증된 4단계 연역 계층을 결합합니다.

1. **무오탐 열등 셀 엔진 (`--ice 1 --ice-vuln 1 --ice-depth 4`)**:
   - **5-사이클 예각 코너 정리**가 추가된 D1+ Dead Cell 채우기(**9,180개 배치 전수 검증**, 오탐 0건), C1 2셀 포획 쌍, 비순환 1-취약 지배 프루닝으로 탐색 전 불필요한 분기를 제거합니다.
2. **루트 및 트리 내 무잠금 H-Search 지식 (`--hsearch 1 --knowledge 1 --kn-thresh 512 --kn-ops 25000`)**:
   - 완전/반가상 연결(H-Search)과 2열 빈칸 **`Template IIIa`** 엣지 시딩(`--hs-empty-edge3 1`)을 수행합니다.
   - 방문 수 `512` 이상 핵심 공유 노드에서 다른 워커를 차단하지 않고 무잠금 가상 연결 지식을 계산해 물리적 연결 **14~18플라이 전부터 `NODE_PROVEN_WIN/LOSS`와 Mustplay를 조기 역전파**합니다.
   - 장기전(`allow >= 2.0s`)에서는 루트 H-Search 예산을 `80ms / 600k ops`까지 확장합니다.
3. **Exact Disjoint-Carrier VC 솔버 (`vc_edge3`, `vc_semi`, `double_vc`)**:
   - Shannon Pairing Strategy 기반 캐리어 검증 및 VC-Mustplay 프루닝으로, 3×3 전체 **19,683개 보드** 미니맥스 오라클과 전수 대조해 **오탐 0건**을 증명했습니다.
4. **알파베타 전치 테이블 종반 솔버 (`--ab-solver 1 --ab-tt 1`)**:
   - 좁은 종반 전술 수순을 MCTS-Solver와 함께 직접 해결합니다.

---

## 5. 오프닝 북, Pondering, V3 시계 및 실측 보정 4단계 GUI 난이도

- **11×11 50% 내쉬 오프닝 북 및 파이 룰 스왑 (`--opening-book 1 --swap 1`)**: 실측 보정된 50% 균형 오프닝을 `0.00초`에 착수하며 `swap-pieces`와 `swap-sides`를 모두 지원합니다.
- **상대 턴 Pondering (`PONDER;` / `STOP_PONDER`)**: 상대 사고 시간 동안 `node_cap`의 `85%`까지 공유 트리를 확장하고, 상대 수 입력 즉시 `<1ms` 안에 합류해 서브트리를 리베이스(`rebase_subtree`)하며 루트 프라이어를 갱신합니다.
- **적응형 V3 시계 (`--early-stop 0`)**: 조기 시계 절단으로 인한 트리 포화 손실을 없애고 필승, 필패, 단독 강제 Mustplay에서만 `0.00초` 즉시 착수하도록 튜닝했습니다.
- **통제 대국으로 실측 보정한 4단계 로컬 GUI 난이도 (`hexai/battle_gui.py`)**:

| 난이도 (한 / 영) | 적용 스펙 | 통제 대국 검증 결과 |
| :--- | :--- | :--- |
| **입문 / Casual** | 1스레드, 수당 고정 `150`탐색 (기본 MCTS, ~2ms) | 초보자 친화 입문 단계 (중급 대비 `1승 19패`) |
| **중급 / Club** *(기본 `play`)* | 2스레드, 수당 고정 `2,500`탐색 (TwoDist + 6링 + 기본 솔버, ~9ms) | 입문 대비 **`19승 1패 (+511.5 Elo)`**, 고정 `v1.2` 대비 `4승 12패 (-190.8 Elo)` |
| **강함 / Strong** | 4스레드, `1.5초/수`, 풀 `v2.0` 스택 (`~387k` 탐색/수, 4M 노드) | 중급 대비 **`20승 0패 (100%)`** |
| **최강 2.0 / Max 2.0** | **`MoHex 6` 완승 동일 풀스펙**: 12T, 300초 V3, 24M 노드, 1,536 MiB, Ponder ON | 약화 `8T/1.2s` 시뮬에서도 강함 대비 **`10승 2패 (+279.6 Elo)`** |

---

## 6. 성능 분석: 탐색 지능 대 단순 처리량 및 멀티코어 스케일링

동일 하드웨어 통제 JSON 벤치마크는 **단순 노드 처리량보다 노드당 탐색 지능이 실전 기력을 결정**함을 명확히 보여 줍니다.

- **고정 `v1.2` 대비 (100판 Portable, 4T `0.20초/수`)**: `v2.0`은 속도(`1.65×`, `237.5k` 대 `144.0k it/s`)와 기력(**`+424.3 Elo`, `92승 8패`, 선공 `86%`, 후공 `98%`, 쌍별 `42W-8S-0L` 쌍패 0건, `p < 0.0001`**)을 동시에 압도했습니다.
- **고정 `v2.0-R5` 대비 (PGO 대 PGO)**: 18셀 Progressive Bias, 무오탐 ICE, 트리 내 무잠금 H-Search 계산으로 인해 초당 원시 반복 수는 `0.805×`(4T 속기) ~ `0.861×`(8T/30s)로 낮아졌지만, 실제 대국에서는 속기 **`68승 32패 (+130.9 Elo, p = 0.0004)`**, 장기전 8T/30s **`15승 5패 (75.0%, +190.8 Elo, 선공 7승 3패, 후공 8승 2패, p = 0.0414)`**로 시간이 길어질수록 격차가 오히려 더 벌어졌습니다.

### 12스레드 2단계 PGO 스케일링 (`reports/benchmarks/v20_scaling_pgo.json`)

| 스레드 | 평균 처리량 (it/s) | 중반 `midgame_20` (it/s) | 후반 `late_40` 해결 시간 | 1T 대비 배속 |
| :---: | :---: | :---: | :---: | :---: |
| 1T | `114,181` | `121,790` | `44.3 ms` | `1.00×` |
| 4T | `270,595` | `283,908` | `15.0 ms` | `2.37×` |
| 8T | `467,099` | `497,417` | **`10.5 ms`** | `4.09×` |
| **12T** | **`638,543`** | **`727,824`** | **`11.4 ms`** | **`5.59×`** |

---

## 7. 형식 검증 (`35/35` C++ `--self-test` 및 CI)

`hex_search --self-test`는 **35개 내장 형식 검증**을 수행합니다.
- **19,683개** 3×3 전체 보드 연결성, MCTS-Solver 및 Exact Disjoint-Carrier VC 미니맥스 오라클 대조 (**오탐 0건**).
- **9,180개** Dead Cell 및 5-사이클 예각 코너 ICE 패턴 전수 검증 (**오탐 0건**).
- **18셀** Red/Blue 전치 대칭성, 브릿지 방어 일관성, `BitBoard121` 패리티, 무잠금 Pondering 잔여 Virtual Loss 0 검증 및 GTP 프로토콜 호환성.
- [GitHub Actions CI](../.github/workflows/tests.yml)에서 Windows 및 Linux(ASan/UBSan 포함) 환경과 `15/15` Python 단위 및 18판 SGF 리플레이 테스트로 자동 검증됩니다.
