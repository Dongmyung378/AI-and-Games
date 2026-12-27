# Hex Search 2.0 | 순수 CPU C++17 11×11 Hex 탐색 엔진

[English](README.md) | [기술 아키텍처](docs/architecture.ko.md) | [단계별 벤치마크](reports/benchmarks/progression_summary.json) | [v2.0 대 v1.2 100판 앵커](reports/benchmarks/v20_vs_v12_anchor_100g.json) | [온라인 기보](reports/online_battles/)

**Hex Search 2.0**은 GPU와 딥러닝 신경망 추론, 외부 라이브러리를 전혀 사용하지 않고 **단일 순수 C++17 파일(`native/hex_search.cpp`) + CPU 멀티스레딩**만으로 **11×11 Hex**의 비딥러닝 한계를 끌어올린 탐색 엔진입니다. `v0.0` Flat Arena 기준선에서 출발해 `v0.0 → v1.0 → v1.1 → v1.2 → v2.0`의 모든 변경 사항을 이전 고정 바이너리 대비 **선공과 후공 교대 통제 대국**으로 검증했으며, 50%에 못 미친 가설은 모두 원복했습니다.

동일 하드웨어 **100판 직접 대국**(50쌍 선후공 교대, 4스레드, 수당 0.20초, Portable 대 Portable, Pondering 미적용)에서 `v2.0`은 고정 `v1.2`를 **92승 8패(92.0%, +424.3 Elo, 95% CI 85.0%~95.9%, 쌍별 42W-8S-0L 쌍패 0건, p < 0.0001)** 성적으로 압도했습니다. 2단계 PGO와 12스레드 기준 **평균 `638.5k it/s`(중반 `727.8k it/s`)** 처리량을 유지하며 18셀 3세대 정책, 무오탐 ICE, 트리 내 H-Search 지식을 동시에 실행합니다. 11×11 표준 파이 룰(`swap-pieces`)과 300초 시계 실전에서는 **MoHex 5(선공과 후공) 및 MoHex 6(선공과 후공) 4전 전승**을 기록했으며, **4판 모두 22~31수 사이에 수학적 필승(`proven_win`)을 조기 증명**하고 제한 시간의 48%~67%를 남긴 채 완승했습니다.

![Hex Search 2.0 MoHex 6 후공 40수 완승 기보 및 텔레메트리](assets/ko/hex-mohex-win.svg)

---

## 실전 온라인 검증 (`MoHex 5` 및 `MoHex 6` 선후공 4전 전승)

전체 18판의 외부 대국은 11×11 표준 파이 룰(`swap-pieces`)과 300초 적응형 V3 시계(12스레드 + Pondering)로 진행되었으며, 공개 Hex 봇(`Davis 7/10` 고전 탐색 봇 및 Benzene 계열 `MoHex 3` 최대 100시뮬, `MoHex 4` 400시뮬, `MoHex 5` 1,000시뮬, 그 상위 단계인 `MoHex 6`)을 상대로 검증했습니다. 외부 서버 측 하드웨어는 로컬에서 통제할 수 없으므로 동일 하드웨어 100판 통제 벤치마크와 구분해 독립 리플레이 검증 완료 실전 표본으로 보고합니다. [`reports/online_battles/`](reports/online_battles/)에 원본 SGF/JSON 기보 18판(전체 개발 과정 14승 4패, **최종 `v2.0` 4승 0패 전승**)이 저장되어 있으며, 모든 보드 그림은 저장된 기보를 독립 심판(`tests/test_engine.py`)으로 1수부터 끝까지 재생해 결정적으로 렌더링했습니다.

### 최종 `v2.0` 실전 전승 기록 (`MoHex 5` & `MoHex 6`)

| 상대 (AI 진영) | 버전 | 결과 및 턴 수 | AI 시간 / 300초 | 직접 + Ponder 방문 | 핵심 증명 및 원본 기보 |
| :--- | :---: | :---: | :---: | :---: | :--- |
| **MoHex 5** (선공 Red) | **`v2.0`** | **승리 (43턴)** | **123.7초** (58.8% 잔여) | 5,709만 + 2,169만 | **25수 `d4`(1.42초) `proven_win`**, 이후 10연속 필승 응수 ([SGF](reports/online_battles/20261227T085930Z_MoHex_5_first.sgf) / [JSON](reports/online_battles/20261227T085930Z_MoHex_5_first.json)) |
| **MoHex 5** (후공 Blue) | **`v2.0`** | **승리 (36턴, 스왑 1 + 35돌)** | **100.0초** (66.7% 잔여) | 4,190만 + 1,792만 | 전 구간 `50.0%` 이상 유지, 20수 `c9` 손빼기(`59.8% → 76.4%`), **22수 `b8`(0.02초) `proven_win`** ([SGF](reports/online_battles/20261227T090339Z_MoHex_5_second.sgf) / [JSON](reports/online_battles/20261227T090339Z_MoHex_5_second.json)) |
| **MoHex 6** (선공 Red) | **`v2.0`** | **승리 (41턴)** | **155.5초** (48.2% 잔여) | 5,945만 + 614만 | 전 구간 `50.0%` 이상 유지, 좌변 사다리 탈출(`a10→a6`), **31수 `a6`(0.02초) `proven_win`** ([SGF](reports/online_battles/20261227T090831Z_MoHex_6_first.sgf) / [JSON](reports/online_battles/20261227T090831Z_MoHex_6_first.json)) |
| **MoHex 6** (후공 Blue) | **`v2.0`** | **승리 (40턴, 스왑 1 + 39돌)** | **111.8초** (62.7% 잔여) | 5,141만 + 1,883만 | 전 구간 `50.0%` 이상 유지, **24수 `c9`(0.75초) `proven_win`** 후 8연속 즉시 필승(`0.05초` 이하, 6회 `0.00초`) ([SGF](reports/online_battles/20261227T091231Z_MoHex_6_second.sgf) / [JSON](reports/online_battles/20261227T091231Z_MoHex_6_second.json)) |

<details>
<summary>MoHex 5 및 MoHex 6 선후공 4전 전승 기보(SGF) 핵심 승부처 해설</summary>

1. **vs `MoHex 5` (선공 Red, 43턴, `123.7초`)**: T1 `b11`(`0.00초`, 내쉬 오프닝 북, 상대 스왑 포기 후 `c9`)으로 시작해 T5 `e6`(Ponder `+7.52M` 재사용)부터 T13 `c3`까지 좌상단 사선 벽을 구축(`48.3% → 55.1%`)했습니다. T15 `e7`에서 `62.8%`로 중앙 주도권을 장악한 뒤 **25수 `d4`(1.42초)에서 완승 18수 전에 `proven_win`을 증명**했고, 이후 `T27~T33`(트리 내 증명, `0.07초~0.00초`) → `T35~T39`(`hsearch_proven_win`, `0.00초`) → `T41 d10`(`vc_proven_win`, `0.00초`) → `T43 d11`(`tactical_win`, `0.00초`) 3단계 솔버 릴레이로 완주했습니다.
2. **vs `MoHex 5` (후공 Blue, 36턴 / 스왑 1회 + 35돌, `100.0초`)**: T2에서 `j8 → h10` 스왑(`0.00초`) 후 우측에서 T12 `j6`(Ponder `+8.12M` 재사용)까지 `52.5%~59.8%` 우위를 지켰습니다. **20수 `c9`에서 18셀 정책과 전기저항이 반대편 좌하단 전격 손빼기(Tenuki)를 포착해 승률이 `59.8% → 76.4%`로 수직 급등**했고, 직후 **22수 `b8`(0.02초)에서 완승 14수 전 `proven_win`을 확정**하며 8연속 필승(`T28~T36` 전량 `0.00초`)으로 마감했습니다.
3. **vs `MoHex 6` (선공 Red, 41턴, `155.5초`)**: T1 `h2`(`0.01초`, 내쉬 오프닝 북) 후 `i3 → g5`(Ponder `+4.96M`) → `f4 → f3 → g2`로 상변 연결을 확보하며 11수 만에 `60.6%` 우세를 잡았습니다. 하변 차단 이후 `e7 → a11`로 좌하단 코너를 돌파하고 **23~31수(`a10 → a9 → a8 → a7 → a6`) 좌변 에지 사다리 탈출 수읽기 끝 `a6`(0.02초)에서 `proven_win`을 확정**, T35~T41을 `0.00초`(`hsearch → vc → tactical`)로 완승했습니다.
4. **vs `MoHex 6` (후공 Blue, 40턴 / 스왑 1회 + 39돌, `111.8초`)**: T2 `b4 → d2` 스왑(`0.00초`) 후 T6 `g5`(`+5.98M`), T14 `j6`(`+5.14M`), T16 `f9`(`+7.07M`)에서 Pondering 서브트리를 대량 재사용하며 `53.5%~57.2%` 안정 우세를 이어갔습니다. **18수 `i6`에서 `54.0% → 64.6%`로 중앙을 돌파**하고 **24수 `c9`(0.75초)에서 완승 16수 전 `proven_win`을 증명**했으며, T26 `a11`(0.05초), T28 `c10`(0.01초)에 이어 T30 `e8`(`hsearch`), T32~T38 4연속(`vc`), T40 `b11`(`tactical`)까지 6연속 `0.00초`로 완승했습니다. *(GUI는 스왑 시 1번 돌 번호를 유지하므로 40턴 기보가 39개 번호 돌과 1번 칸 `[S]` 뱃지로 표시됩니다.)*

</details>

<details>
<summary>이전 버전 전체 온라인 실전 대국 아카이브 (14판: Davis 7/10, MoHex 3, MoHex 4 및 진단 기보)</summary>

보관된 원본 기보에는 사후 수정 없이 대국 당시의 내부 엔진 표기(`v1.0/v1.1/v1.2`의 `hex-search-v3.0/v3.1/v3.2`, 그리고 `v2.0` 태그 이전 개발판 및 최종판의 `hex-search-v1.2`)가 그대로 보존되어 있습니다.

| 상대 (AI 진영) | 단계 | 결과 및 수순 | AI 시간 | 핵심 관측 및 원본 기보 |
| :--- | :---: | :---: | :---: | :--- |
| **Davis 7** (선공 / 후공) | `v1.0` | **2승 0패** (35수 / 58수) | 187.4초 / 272.4초 | 선후공 전승 및 `proven_win` 마무리 ([선공 SGF](reports/online_battles/20261119T064314Z_Davis_7_first.sgf) / [후공 SGF](reports/online_battles/20261119T063451Z_Davis_7_second.sgf)) |
| **Davis 10** (선공 / 후공) | `v1.0` | **2승 0패** (39수 / 44수) | 204.8초 / 232.9초 | 선후공 전승 완승 ([선공 SGF](reports/online_battles/20261119T064830Z_Davis_10_first.sgf) / [후공 SGF](reports/online_battles/20261119T065645Z_Davis_10_second.sgf)) |
| **MoHex 3** (후공 Blue) | `v1.0` | **승리 (68수)** | 287.6초 | `j8` 스왑 후 `a6` `proven_win` ([SGF](reports/online_battles/20261119T071757Z_Mohex_3_second.sgf)) |
| **MoHex 3** (선공 Red) | `v1.0` / `v1.1` | 2패 (54수 / 66수, *진단*) | 260.6초 / 283.9초 | `v1.1` 내쉬 오프닝 북과 `v1.2` Exact VC Solver 도입 동기 ([v1.0](reports/online_battles/20261119T071004Z_Mohex_3_first.json) / [v1.1](reports/online_battles/20261119T083606Z_Mohex_3_first.json)) |
| **MoHex 3** (선공 Red) | `v1.2` | **승리 (77수)** | 291.7초 | 총 1.36억 방문(Ponder +7,480만), 71수 `vc_proven_win` ([SGF](reports/online_battles/20261119T101056Z_Mohex_3_first.sgf)) |
| **MoHex 3** (선공 Red) | `v2.0-dev/R5` | **3승 1패** (98수 패, 65/43/57수 승) | 174.1초~297.3초 | 초반 시계 배분 수정 후 3연승 ([43수 SGF](reports/online_battles/20261226T164356Z_MoHex_3_first.sgf) / [57수 SGF](reports/online_battles/20261227T014919Z_MoHex_3_first.sgf)) |
| **MoHex 4** (선공 Red) | `v2.0-R5` | **승리 (73수)** | 273.3초 | 400시뮬 MoHex 4 상대 65수 `vc_proven_win` ([SGF](reports/online_battles/20261227T015833Z_MoHex_4_first.sgf)) |
| **MoHex 5** (선공 Red) | `v2.0-R5` | 패배 (56수, *진단*) | 240.6초 | 중반 수읽기 및 트리 내 VC 한계 확인 → **최종 `v2.0` 돌파 동기** ([JSON](reports/online_battles/20261227T020556Z_MoHex_5_first.json)) |

</details>

**핵심 정량 지표 요약 (단순 처리량보다 앞선 탐색 지능):**
- **100판 직접 통제 앵커 (`v2.0` 대 고정 `v1.2`, 4스레드 `0.20초/수`, Portable 대 Portable)**: **`92 / 100 (92.0%, +424.3 Elo)`**, 선공 `43승 7패 (86.0%)`, 후공 `49승 1패 (98.0%)`, 쌍별 **`42W-8S-0L`**(쌍패 0건), Wilson 95% CI `[85.0%, 95.9%]`, `p < 0.0001` — 동시에 처리 속도도 **`1.65×` 고속**(`237.5k` 대 `144.0k it/s`) ([상세 JSON](reports/benchmarks/v20_vs_v12_anchor_100g.json))
- **최종 `v2.0` PGO 대 고정 `v2.0-R5` PGO 직접 검증**: 18셀 PB, 무오탐 ICE, 트리 내 H-Search에 CPU 예산을 투자해 원시 반복 수는 `0.805×`(속기)~`0.861×`(장기전)로 낮아졌지만, 노드당 탐색 품질이 압도하며 시간이 길어질수록 격차가 더욱 확대되었습니다.
  - 100판 2수 균형 속기 (`4스레드, 0.20초/수`): **`68 / 100 (68.0%, +130.9 Elo, p = 0.0004)`** ([JSON](reports/benchmarks/v20_vs_v20r5_pgo_100g.json))
  - 20판 장기전 (`8스레드, 30초 V3 시계, early_stop=0`): **`15 / 20 (75.0%, +190.8 Elo, 선공 7승 3패, 후공 8승 2패, p = 0.0414)`** ([JSON](reports/benchmarks/v20_vs_v20r5_8t30s_20g.json))
- **형식 검증 오탐 0건**: C++ `--self-test` **`35/35` 통과** — 3×3 전체 **19,683개 보드** 연결성과 VC 미니맥스 교차 검증 + **9,180개** Dead Cell 전수 검증(5-사이클 예각 코너 정리 포함) + 18셀 Red/Blue 전치 대칭 검증

| 2단계 PGO 스케일링 ([JSON](reports/benchmarks/v20_scaling_pgo.json)) | 1스레드 | 4스레드 | 8스레드 | **12스레드** |
| :--- | :---: | :---: | :---: | :---: |
| **평균 처리량 (`it/s`)** | `114,181` | `270,595` | `467,099` | **`638,543` (`5.59×`)** |
| **중반 `midgame_20` (`it/s`)** | `121,790` | `283,908` | `497,417` | **`727,824`** |
| **후반 `late_40` 완전 해결 시간** | `44.3 ms` | `15.0 ms` | **`10.5 ms`** | **`11.4 ms`** |

![외부 온라인 봇 실전 검증 결과 및 v1.2에서 v2.0 돌파 과정](assets/ko/hex-online-results.svg)

![Hex Search 2.0 MoHex 5 및 MoHex 6 선후공 4전 전승 최종 보드 갤러리](assets/ko/hex-battle-gallery.svg)

---

## 시스템 구조 및 핵심 기법

상세한 자료구조, 메모리 레이아웃, 수식 정의는 [기술 아키텍처](docs/architecture.ko.md)에 정리되어 있습니다.

![v0.0에서 v2.0까지의 기력 진화 및 기각된 9가지 가설](assets/ko/hex-progression.svg)

### 1. 기반 아키텍처 (`v0.0 → v1.2`, 단계 합산 `+342 Elo`, 100판 직접 앵커 `63%`)
- **24바이트 Flat Arena + Lazy Expansion + 별도 Flat AMAF 풀**: 힙 포인터 오버헤드를 제거해 RSS 메모리를 최대 `4.27×` 절감했습니다.
- **Lock-Free Shared-Tree 병렬 MCTS + 상대 턴 Pondering**: 원자적 `NODE_EXPANDING` 경합 회피, Virtual Loss, `<1ms` 1플라이 서브트리 압축 상속(`PONDER;` / `STOP_PONDER`)을 구현했습니다.
- **Two-Distance 포텐셜 + Exact Disjoint-Carrier VC Solver + 11×11 내쉬 오프닝 북**: 전역 병목 탐색, Shannon Pairing Strategy 필승 증명, `0.00초` 균형 오프닝을 구축했습니다.

### 2. `v2.0-R5`: 순수 CPU 코어 전면 개편 (고정 `v1.2` 대비 `86/100 = 86.0%`, `+315 Elo`)
- **11×11 전용 128비트 비트보드 롤아웃 및 배치 AMAF**: 가변 크기 분기를 제거하고 2단계 PGO(`-march=native -flto -fprofile-use`)로 롤아웃 처리량을 대폭 끌어올렸습니다.
- **대수적 `c=0` `GRAVE-UCB` + Progressive Widening + Tenuki + Swindle**: 무거운 Beta 샘플링 대신 초고속 대수적 `GRAVE-UCB`(`pat_rollout=0`)로 전환하고, 점진적 분기 확장, 손빼기(Tenuki), 열세 역전(Swindle) 휴리스틱을 결합했습니다.
- **Anshelevich 전기저항 포텐셜 및 리프 평가 (`--elec 1 --elec-val 1`)**: Two-Distance에 더해 다중 경로 전역 연결 강도를 저항 네트워크로 정밀 평가합니다.
- **루트 H-Search + 확장 VC (`vc_edge3`, `vc_semi`, `double_vc`) + 알파베타 종반 솔버 (`ab_solver`, `ab_tt`)**: 가상 연결 대수와 전치 테이블 기반 알파베타 가지치기를 결합해 종반 전술 수읽기를 강화했습니다.

### 3. 최종 `v2.0`: 18셀 3세대 정책 + 무오탐 ICE + 트리 내 H-Search (`v1.2` 대비 `92/100 = +424.3 Elo`, 8T/30s `v2.0-R5` 대비 `15/20 = +190.8 Elo`)
1. **3세대 순수 CPU 정책 반복 18셀 반경-2 Softmax Progressive Bias (`--pat12-pb 1`, `--pb-c 2.4`)**:
   - `ring6`, `bridge6`, `straight6`, `local_ring6`, `local_bridge6`, `3×wedge`, `3×spoke`, `relvec`, `dist`, `zone72`(예각/둔각 × 변 거리), `bridge_pair` 및 `PAT18_BSAVE_BONUS`로 구성된 **`2,980`개 볼록 `L-BFGS-B` 파라미터**(~19 KB `.rodata`, 신경망 0개)를 내장했습니다.
   - 순수 CPU 자가대국 3세대 반복 학습(`8,426 → 12,188 → 25,104 → 33,631` 강국면)으로 90/10 검증셋 기준 **NLL 1.8833, Top-1 52.59%, Top-3 72.92%, Top-5 79.67%** 성적을 달성했습니다.
   - 기존 24바이트 `SharedNode::prior_bonus`(`상위 8비트` = TwoDist + Electrical, `하위 8비트` = `round(sqrt(rho) * 255)`)에 무손실 패킹하고, `sqrt` 호출 없는 `INV_SQRT_P1[4096]` LUT로 평가합니다.
2. **무오탐 열등 셀 엔진 (ICE Fill-In, `--ice 1 --ice-vuln 1 --ice-depth 4`)**:
   - 5-사이클 예각 코너 정리를 포함해 **9,180개 Dead Cell** 검증(오탐 0건), D1+ 죽은 칸 채우기, C1 2셀 포획 쌍, 비순환 1-취약 지배 프루닝을 적용했습니다.
3. **트리 내 무잠금 H-Search 지식 계산 (`--knowledge 1 --kn-thresh 512 --kn-ops 25000`) + 2열 빈칸 `Template IIIa` 시딩 + 장기전 튜닝 (`--early-stop 0`)**:
   - 방문 수 `512` 이상 핵심 노드 내부에서 무잠금 가상 연결 지식을 계산하고, 장기전 루트 H-Search 예산을 확대(`80ms / 600k ops`)했으며, 서브트리 리베이스 시 프라이어를 재계산하고 조기 시계 절단을 해제(`early_stop=0`)해 300초 실전에서 트리 재사용과 필승 증명이 끝까지 누적되도록 완성했습니다.

### 데이터로 기각하고 원복한 9가지 가설

| 기각된 가설 | 통제 대국 성적 | 실패 원인 및 공학적 교훈 |
| :--- | :---: | :--- |
| 롤아웃 내 12셀 패턴 | `13/40 (32.5%)` | 롤아웃 속도 `-34.7%` 폭락 → 18셀 패턴을 트리 Progressive Bias로만 분리해 `+191 Elo` 달성 |
| 무제한 조상 GRAVE | `8/24 (33.3%)` | 조상 AMAF 카운트가 사후 분산을 붕괴 → `32` 상한 적용 시 `56.7%`로 반전 |
| 강제 엣지 사다리 롤아웃 차단 | `16/40 (40.0%)` | 무관한 죽은 엣지에 템포를 낭비해 AMAF 오염 |
| AMAF 75% 구간 컷오프 (`v2.0`) | `32/80 (40.0%)` | 후반 롤아웃 AMAF 절단이 종반 브릿지 피드백을 약화 |
| 전역 패턴 롤아웃 바이어스 (`v2.0`) | `25/60 (41.7%)` | 수순 과적합으로 롤아웃 다양성과 AMAF 분산 저하 |
| Irwin-Hall(4) 근사 Beta 샘플러 | `18/40 (45.0%)` | 속도 `+19%`에도 얇은 꼬리가 우측 꼬리 탐험력 약화 |
| 결정적 LGR 롤아웃 | `11/24 (45.8%)` | 100% 결정적 응수가 롤아웃 상관관계 증가(확률적 `0.75` 적용 시 성공) |
| 전 깊이 Two-Distance 적용 | `24/50 (48.0%)` | 깊은 리프 Dijkstra로 속도 `-18%` 하락 → 얕은 깊이 제한 시 `68.0%` |
| PUCT-RAVE 선택 결합 (`v2.0`) | `29/60 (48.3%)` | 순수 CPU 예산에서 대수적 GRAVE-UCB + Progressive Bias 대비 수렴 저하 |

---

## 새롭게 개편된 로컬 GUI 및 실행 방법

Python 3.10+와 C++17 컴파일러(`g++`, `clang++`, 또는 `zig c++`)만 있으면 `pip install` 없이 바로 `Hex Search 2.0`과 대결할 수 있습니다.

![Hex Search 2.0 새롭게 개편된 퍼플 테마 로컬 GUI 실행 화면 (한국어)](assets/ko/hex-demo-gui.png)

```bash
# 1. C++17 엔진 빌드 (portable 또는 2단계 PGO) 및 35개 자체 검증(--self-test) 실행
python -m hexai build --opt pgo

# 2. 개편된 11x11 클릭형 GUI 실행 (상단 EN / 한국어 실시간 전환 또는 --lang ko 지원)
python -m hexai play --lang ko

# 3. 표준 Hex GTP 연동 (HexGui / Benzene / twogtp 호환)
./.local/bin/hex_search --gtp --workers 12 --game-seconds 300
```

**개편된 GUI 주요 특징:**
- **눈이 편안한 다크 `#660099` 테마 + 2× 고해상도 3D 풀 육각형 보드**: 어두운 로열 플럼 배경과 맨체스터 퍼플 포인트 위에 육각형 외곽에 꼭 맞는 빨강/파랑 경계 프레임, 칸 전체를 빈틈없이 채우는 3D 베벨 풀 육각형 타일, 반투명 3D 육각형 호버 미리보기, 숫자를 가리지 않는 황금 연결 고리 승리 경로를 구현했습니다.
- **직관적 조작 및 실측 검증된 4단계 난이도**: 상단 한영 실시간 전환(`EN / 한국어`), **`사람 vs AI` / `사람 vs 사람`** 전환(2인 대국 시 AI 진영, 난이도, 승률 자동 숨김), 통제 대국으로 단계별 격차를 보정한 4단계 난이도(`입문` 150탐색 / `중급` 2,500탐색 / `강함` 1.5초 풀스택 2.0 / `최강 2.0` MoHex 6 격파 동일 풀스펙 12스레드, 300초 V3, 24M 노드, 1,536 MiB, Pondering), 스왑 시에도 1번 돌 번호를 유지하고 `[S]` 및 `SWAP 적용` 뱃지를 표시하는 직관적 수순 표기, 접이식 `+ 세부 설정` 서랍을 제공합니다.

---

## 소프트웨어 검증

```bash
# 빌드 + C++ 35/35 자체 검증 + Python 15/15 통합 및 18판 SGF 리플레이 테스트 + SVG 결정성 확인
python -m hexai build
python -m unittest discover -s tests -v
python scripts/generate_figures.py --check
```

C++ `--self-test` **35/35**(3×3 전체 19,683 보드 연결성과 VC 미니맥스 오탐 0건, 9,180 Dead Cell 전수 검증, 18셀 Red/Blue 전치 대칭 검증, Pondering Virtual Loss 누수 0건), Python 단위, 프로토콜, GTP, GUI 및 **18판 SGF/JSON 전수 리플레이 테스트 15/15**, XML 검증 포함 SVG 결정성 검사가 [GitHub Actions CI](.github/workflows/tests.yml)(Linux ASan/UBSan 포함)에서 자동 검증됩니다.

---

## 저장소 구성

```text
native/hex_search.cpp       단일 순수 C++17 Hex 엔진 2.0 (35/35 자체 검증)
hexai/
  referee.py                11x11 Hex 보드, BFS 승리 경로 추적 및 파이 룰 심판
  native.py                 크로스플랫폼 C++17 빌드 (portable / native / 2단계 PGO)
  evaluation.py             선공과 후공 교대 통제 대국 및 부트스트랩 신뢰구간 하네스
  battle_gui.py             다크 #660099 풀 육각형 사람 vs AI 및 2인 대국 Tkinter GUI
  battle.py                 터미널 CLI 대국 어시스턴트 + SGF/JSON 로거
  cli.py                    통합 CLI (build, play, battle, scaling, evaluate, replay)
tests/test_engine.py        단위, GTP, Pondering, GUI 및 18판 SGF 리플레이 테스트
scripts/generate_figures.py JSON/SGF 원본에서 영문과 국문 #660099 SVG 10종 결정적 생성
reports/
  benchmarks/               단계별 요약, 100판 직접 앵커 및 12스레드 PGO 스케일링 JSON
  online_battles/           18판 실전 SGF + JSON 기보 (Davis 7/10 및 MoHex 3/4/5/6)
assets/                     생성된 영문 및 국문(assets/ko/) SVG 차트 및 GUI 스크린샷
docs/                       국문 및 영문 기술 아키텍처 심화 문서
```

---

## 적용 범위 및 한계

본 프로젝트는 **GPU와 딥러닝 신경망 없이 순수 CPU 탐색 엔진**만으로 도달할 수 있는 11×11 Hex 기력의 고점을 검증한 결과이며, 대형 CNN/ResNet 가치와 정책망을 사용하는 딥러닝 기반 최상위 Hex 엔진(`MoHex-3HNN` 등) 대비 우위를 주장하지 않습니다. 또한 외부 온라인 봇(`Davis 7/10`, `MoHex 3~6`) 대국은 상대 서버 측 하드웨어를 로컬에서 통제할 수 없으므로, 동일 하드웨어 통제 100판 벤치마크와 구분해 독립 리플레이 검증이 완료된 실전 표본으로 보고합니다.
