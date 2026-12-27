# Hex Search 2.0 | 순수 CPU C++17 11×11 Hex 탐색 엔진

[English](README.md) | [기술 아키텍처](docs/architecture.ko.md) | [벤치마크 원본 JSON](reports/benchmarks/) | [온라인 기보 18판](reports/online_battles/)

**Hex Search 2.0**은 **GPU, 딥러닝 신경망, 외부 라이브러리 없이** 단일 순수 C++17 파일(`native/hex_search.cpp`)과 CPU 멀티스레딩만으로 **11×11 Hex**의 비딥러닝 한계를 끌어올린 탐색 엔진입니다. `v0.0`에서 `v2.0`까지의 모든 개선은 이전 고정 바이너리 대비 선후공 교대 통제 대국에서 검증된 것만 채택했습니다.

| 핵심 지표 | 실측 결과 |
| :--- | :--- |
| **고정 `v1.2` 대비 (100판 직접)** | **`92승 8패 (92.0%, +424.3 Elo)`**, 선공 `86%` / 후공 `98%`, **쌍패 0건**, 속도 `1.65×` (`p < 0.0001`) |
| **`MoHex 5` 및 `MoHex 6` 실전** | **선후공 `4전 전승 (4–0)`**, 4판 모두 **22~31수 사이 수학적 필승 조기 증명** (시계 48%~67% 잔여) |
| **12스레드 PGO 속도** | **평균 `638.5k it/s`** (중반 `727.8k`, 1T 대비 `5.59×`), 종반 국면 **`10.5 ms`** 완전 해결 (8T) |
| **형식 검증 (오탐 0건)** | **C++ 자체 검증 `35/35` 통과** (`19,683` 3×3 미니맥스 + `9,180` Dead Cell 전수 검증) |

![실전 검증: Hex Search 2.0 vs MoHex 6 후공 40턴 완승](assets/ko/hex-mohex-win.svg)

---

## 빠른 실행 및 로컬 GUI

**Python 3.10+**과 **C++17 컴파일러**(`g++`, `clang++`, `zig c++`)만 있으면 `pip install` 없이 바로 빌드하고 대결할 수 있습니다.

```bash
# 1. C++17 엔진 빌드 (2단계 PGO 권장) 및 35개 자체 검증 자동 실행
python -m hexai build --opt pgo

# 2. 클릭형 11x11 GUI 실행 (상단 EN / 한국어 실시간 전환 지원)
python -m hexai play --lang ko

# 3. 단위, 프로토콜, GUI 및 18판 SGF 리플레이 전체 검증
python -m unittest discover -s tests -v
```

![Hex Search 2.0 다크 #660099 풀 육각형 로컬 GUI 실행 화면](assets/ko/hex-demo-gui.png)

- **눈이 편안한 다크 `#660099` 풀 육각형 보드**: 어두운 플럼 배경, 육각형 외곽에 꼭 맞는 빨강/파랑 경계 프레임, 3D 베벨 풀 육각형 타일, 반투명 풀 육각형 호버 미리보기, 숫자를 가리지 않는 황금 연결 고리 승리 경로를 제공합니다.
- **직관적 조작 및 실측 보정 4단계 난이도**: `사람 vs AI` / `사람 vs 사람` 원클릭 전환(2인 대국 시 AI 옵션 자동 숨김), 스왑 시에도 1번 돌 번호를 유지하는 `[S]` 뱃지, 그리고 통제 대국으로 단계별 격차를 보정한 4단계 난이도를 지원합니다.
  - **입문**: 수당 `150`탐색 (1T, ~2ms) — 초보자도 이길 수 있는 친화적 수준
  - **중급** *(기본값)*: 수당 `2,500`탐색 (2T, ~9ms) — 즉각 응수하는 재미있는 클럽 수준 (입문 대비 `+512 Elo`)
  - **강함**: 수당 `1.5초` 풀 `v2.0` 스택 (4T, `~387k` 탐색/수) — 중급 대비 `20승 0패`
  - **최강 2.0**: `MoHex 6` 완승과 100% 동일 풀스펙 (12T, 300초 V3 시계, 24M 노드, 1,536 MiB, Pondering ON)
- **표준 GTP 연동**: `./.local/bin/hex_search --gtp --workers 12 --game-seconds 300` (HexGui / Benzene / twogtp 호환).

---

## 핵심 동작 원리 (4가지 축)

GPU 신경망 대신 단일 24바이트 노드 구조 안에 4가지 순수 CPU 핵심 기법을 통합했습니다(상세 수식, 메모리 레이아웃, 플래그는 [기술 아키텍처](docs/architecture.ko.md) 참고).

1. **11×11 전용 하드웨어 극한 최적화**:
   - **128비트 비트보드 롤아웃**과 분기 없는 2브릿지 응수, `O(1)` 변 비트마스크 Union-Find로 전체 BFS 없이 즉각 승패를 판정합니다.
   - **24바이트 Flat Arena + 무잠금 공유 트리**(전역 락 및 `seq_cst` 장벽 0개)와 2단계 PGO로 12스레드 `638.5k it/s`를 달성합니다.
2. **딥러닝 없이 똑똑해진 탐색 정책**:
   - **대수적 `GRAVE-UCB` + 18셀 반경-2 정책**: 순수 CPU 자가대국 3세대(`33,631` 강국면)로 볼록 `L-BFGS-B` 학습한 `2,980`개 파라미터(~19 KB `.rodata`, 검증 Top-5 `79.67%`)를 기존 24바이트 노드 내부에 **추가 메모리 0바이트**로 패킹했습니다.
   - 점진적 분기 확장(Progressive Widening), 확률적 LGR, 손빼기(Tenuki), 열세 역전(Swindle) 로직을 결합했습니다.
3. **전역 보드 연결 시야**:
   - **Two-Distance + Anshelevich 전기저항 네트워크**가 최단 경로뿐 아니라 다중 경로 여유도와 보드 전역 병목을 함께 평가합니다.
4. **오탐 0건의 수학적 증명 및 가지치기**:
   - **무오탐 열등 셀 엔진(ICE)**: 죽은 칸(`9,180`개 전수 검증), 포획 쌍, 지배 칸을 탐색 전에 제거합니다.
   - **트리 내 무잠금 H-Search + Exact VC + 알파베타 솔버**: 다른 워커를 멈추지 않고 물리적 연결 **14~18수 전부터 필승을 수학적으로 증명**하며, 50% 내쉬 오프닝 북과 `<1ms` 상대 턴 Pondering으로 뒷받침합니다.

![v0.0에서 v2.0까지의 기력 진화 및 기각된 9가지 가설](assets/ko/hex-progression.svg)

<details>
<summary>데이터로 기각하고 원복한 9가지 가설 보기 (실측 50% 미만)</summary>

| 기각한 아이디어 | 통제 대국 성적 | 실패 원인 및 교훈 |
| :--- | :---: | :--- |
| 롤아웃 내 12셀 패턴 | `13/40 (32.5%)` | 롤아웃 속도 `-34.7%` 하락 → 트리 Progressive Bias로만 분리해 `+191 Elo` 달성 |
| 무제한 조상 GRAVE | `8/24 (33.3%)` | 사후 분산 붕괴 → 상한 `32` 적용 시 `56.7%`로 반전 |
| 강제 엣지 사다리 차단 | `16/40 (40.0%)` | 죽은 엣지에 템포를 낭비해 AMAF 오염 |
| AMAF 75% 컷오프 (`v2.0`) | `32/80 (40.0%)` | 후반 AMAF 절단으로 종반 브릿지 피드백 약화 |
| 전역 패턴 롤아웃 바이어스 (`v2.0`) | `25/60 (41.7%)` | 수순 과적합으로 롤아웃 다양성 저하 |
| Irwin-Hall(4) 근사 Beta | `18/40 (45.0%)` | 속도 `+19%`에도 얇은 꼬리가 탐험력 약화 |
| 결정적 LGR 롤아웃 | `11/24 (45.8%)` | 상관관계 왜곡 → 확률적 `0.75` 적용 시 성공 |
| 전 깊이 Two-Distance | `24/50 (48.0%)` | 깊은 Dijkstra로 속도 `-18%` → 얕은 깊이 제한 시 `68.0%` |
| PUCT-RAVE 선택 결합 (`v2.0`) | `29/60 (48.3%)` | 순수 CPU 예산에서 대수적 GRAVE-UCB + PB 대비 수렴 저하 |

</details>

---

## 성능 벤치마크 및 온라인 실전 검증

### 동일 하드웨어 통제 대국

| 대결 구성 | 조건 | 성적 및 Elo | 핵심 해석 |
| :--- | :--- | :---: | :--- |
| **`v2.0` 대 고정 `v1.2`** ([JSON](reports/benchmarks/v20_vs_v12_anchor_100g.json)) | Portable 대 Portable, 4T, `0.20초/수`, 50쌍 | **`92승 8패 (+424.3 Elo)`** | 선공 `86%`, 후공 `98%`, **쌍패 0건**, 속도 **`1.65×`** (`p < 0.0001`) |
| **`v2.0` 대 `v2.0-R5` (속기)** ([JSON](reports/benchmarks/v20_vs_v20r5_pgo_100g.json)) | PGO 대 PGO, 4T, `0.20초/수`, 100판 | **`68승 32패 (+130.9 Elo)`** | 원시 속도 `0.805×`에도 노드당 지능으로 압승 (`p = 0.0004`) |
| **`v2.0` 대 `v2.0-R5` (장기전)** ([JSON](reports/benchmarks/v20_vs_v20r5_8t30s_20g.json)) | PGO 대 PGO, **8T, 30초 V3**, 20판 | **`15승 5패 (+190.8 Elo)`** | 시간이 길수록 격차 확대: 선공 `7승 3패`, 후공 `8승 2패` (`p = 0.0414`) |

| 2단계 PGO 스케일링 ([JSON](reports/benchmarks/v20_scaling_pgo.json)) | 1T | 4T | 8T | **12T** |
| :--- | :---: | :---: | :---: | :---: |
| **평균 처리량 (`it/s`)** | `114,181` | `270,595` | `467,099` | **`638,543` (`5.59×`)** |
| **중반 `midgame_20` (`it/s`)** | `121,790` | `283,908` | `497,417` | **`727,824`** |
| **후반 `late_40` 완전 해결** | `44.3 ms` | `15.0 ms` | **`10.5 ms`** | **`11.4 ms`** |

### 온라인 공개 봇 실전 검증 (`MoHex 5` 및 `MoHex 6` 선후공 4전 전승)

11×11 표준 파이 룰(`swap-pieces`)과 300초 시계(12T + Pondering)로 공개 Hex 봇(`Davis 7/10` 고전 탐색 봇, Benzene 계열 `MoHex 3` 100시뮬, `MoHex 4` 400시뮬, `MoHex 5` 1,000시뮬 및 상위 `MoHex 6`)과 대국했습니다. 외부 서버 하드웨어는 로컬에서 통제할 수 없으므로, 독립 리플레이 검증된 18판 기보(개발 누적 `14승 4패`, **최종 `v2.0` `4승 0패`**)는 동일 하드웨어 벤치마크의 실전 보완 자료로 제시합니다.

| 상대 (AI 진영) | 결과 및 턴 수 | AI 시간 / 300초 | 조기 증명 및 원본 기보 |
| :--- | :---: | :---: | :--- |
| **MoHex 5** (선공 Red) | **승리 (43턴)** | `123.7초` (58.8% 잔여) | **25수 `d4`(1.42초) `proven_win`** ([SGF](reports/online_battles/20261227T085930Z_MoHex_5_first.sgf) / [JSON](reports/online_battles/20261227T085930Z_MoHex_5_first.json)) |
| **MoHex 5** (후공 Blue) | **승리 (36턴, 35돌+스왑)** | `100.0초` (66.7% 잔여) | 20수 `c9` 손빼기 급등, **22수 `b8`(0.02초) `proven_win`** ([SGF](reports/online_battles/20261227T090339Z_MoHex_5_second.sgf) / [JSON](reports/online_battles/20261227T090339Z_MoHex_5_second.json)) |
| **MoHex 6** (선공 Red) | **승리 (41턴)** | `155.5초` (48.2% 잔여) | 좌변 사다리 탈출, **31수 `a6`(0.02초) `proven_win`** ([SGF](reports/online_battles/20261227T090831Z_MoHex_6_first.sgf) / [JSON](reports/online_battles/20261227T090831Z_MoHex_6_first.json)) |
| **MoHex 6** (후공 Blue) | **승리 (40턴, 39돌+스왑)** | `111.8초` (62.7% 잔여) | **24수 `c9`(0.75초) `proven_win`** + 8연속 즉시 필승(`6회 0.00초`) ([SGF](reports/online_battles/20261227T091231Z_MoHex_6_second.sgf) / [JSON](reports/online_battles/20261227T091231Z_MoHex_6_second.json)) |

![외부 온라인 봇 실전 검증 결과 및 v1.2에서 v2.0 돌파 과정](assets/ko/hex-online-results.svg)

![Hex Search 2.0 MoHex 5 및 MoHex 6 선후공 4전 전승 최종 보드 갤러리](assets/ko/hex-battle-gallery.svg)

<details>
<summary>4전 전승 기보(SGF) 핵심 승부처 해설 및 이전 개발 14판 아카이브 보기</summary>

#### MoHex 5 및 MoHex 6 4전 전승 핵심 승부처
1. **MoHex 5 선공 (43턴)**: T1 `b11` 내쉬 북 → T5 `e6`(+7.52M Ponder) → T15 `e7`(62.8%) → **25수 `d4`(1.42초, 18수 전 `proven_win`)**, 이후 `T35~T39 hsearch` → `T41 vc` → `T43 tactical` 전량 `0.00초` 3단계 솔버 릴레이 완주.
2. **MoHex 5 후공 (36턴, 35돌+스왑)**: T2 `j8→h10` 스왑 → T12 `j6`(+8.12M Ponder) → **20수 `c9` 전격 손빼기(`59.8% → 76.4%`)** → **22수 `b8`(0.02초, 14수 전 `proven_win`)**.
3. **MoHex 6 선공 (41턴)**: T1 `h2` 내쉬 북 → T11 `g2`(60.6%) → `e7→a11` 코너 침투 → **좌변 사다리 탈출 `a10→a6`로 31수 `a6`(0.02초) `proven_win` 확정**.
4. **MoHex 6 후공 (40턴, 39돌+스왑)**: T2 `b4→d2` 스왑 → `g5`(+5.98M), `j6`(+5.14M), `f9`(+7.07M) Pondering 재사용 → T18 `i6`(`54.0% → 64.6%`) → **24수 `c9`(0.75초, 16수 전 `proven_win`)** + 8연속 즉시 필승(`T26 0.05초`, `T28 0.01초`, `T30~T40 6회 0.00초`). *(GUI는 스왑 시 1번 돌 번호를 유지하므로 40턴 기보가 39개 번호 돌과 1번 칸 `[S]` 뱃지로 표시됩니다.)*

#### 이전 개발 실전 아카이브 (14판: Davis 7/10, MoHex 3, MoHex 4 및 진단 패배)

| 상대 (진영) | 단계 | 성적 | 요약 및 원본 기보 |
| :--- | :---: | :---: | :--- |
| **Davis 7 & 10** (선/후공) | `v1.0` | **4승 0패** | 35~58수 전승 ([Davis 7 선공](reports/online_battles/20261119T064314Z_Davis_7_first.sgf) / [Davis 10 선공](reports/online_battles/20261119T064830Z_Davis_10_first.sgf)) |
| **MoHex 3** (선/후공) | `v1.0`~`v2.0-R5` | **5승 3패** | 초기 진단 3패로 내쉬 북, VC 솔버, 시계 배분 개선 → [v1.2 77수 승](reports/online_battles/20261119T101056Z_Mohex_3_first.sgf), [v2.0-R5 57수 승](reports/online_battles/20261227T014919Z_MoHex_3_first.sgf) |
| **MoHex 4** (선공 Red) | `v2.0-R5` | **1승 0패** | 73수 승, 65수 `vc_proven_win` ([SGF](reports/online_battles/20261227T015833Z_MoHex_4_first.sgf)) |
| **MoHex 5** (선공 Red) | `v2.0-R5` | 0승 1패 *(진단)* | 56수 패배로 중반 정책과 트리 내 VC 한계 확인 → 최종 `v2.0` 돌파 동기 ([JSON](reports/online_battles/20261227T020556Z_MoHex_5_first.json)) |

</details>

---

## 저장소 구성 및 범위

```text
native/hex_search.cpp       단일 순수 C++17 Hex 엔진 2.0 (35/35 자체 검증)
hexai/                      Python CLI, 빌더, 평가 하네스, 심판 및 다크 #660099 GUI
docs/                       국문 및 영문 기술 아키텍처 심화 문서
reports/benchmarks/         100판 직접 앵커, 8T/30s 장기전 및 12T PGO 스케일링 JSON
reports/online_battles/     18판 리플레이 검증 SGF + JSON 원본 기보 (Davis 7/10, MoHex 3~6)
scripts/generate_figures.py 영문과 국문 #660099 SVG 10종 결정적 생성기
tests/test_engine.py        15개 단위, GTP, Pondering, GUI 및 18판 SGF 리플레이 테스트
```

- **CI 검증**: C++ `35/35` 자체 검증, Python/SGF 리플레이 `15/15`, SVG 결정성 검사가 Windows 및 Linux(ASan/UBSan 포함) [GitHub Actions](.github/workflows/tests.yml)에서 자동 실행됩니다.
- **범위**: **11×11 Hex**에서 GPU와 딥러닝 없이 순수 CPU 탐색 엔진의 고점을 검증한 프로젝트이며, 대형 CNN/ResNet GPU 엔진(`MoHex-3HNN`) 대비 우위를 주장하지 않습니다.
