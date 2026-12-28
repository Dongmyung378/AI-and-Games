# Hex Search v2: 순수 CPU C++17 11×11 Hex 탐색 엔진

[English](README.md) | [기술 아키텍처](docs/architecture.ko.md) | [벤치마크 원본 JSON](reports/benchmarks/) | [온라인 기보 18판](reports/online_battles/)

![Hex Search v2 순수 CPU C++17 Hex 엔진 요약 카드](assets/ko/hex-thumbnail.svg)

**Hex Search v2**는 **GPU, 딥러닝 신경망, 외부 라이브러리 없이** 단일 순수 C++17 파일(`native/hex_search.cpp`)과 CPU 멀티스레딩만으로 **11×11 Hex**의 비딥러닝 한계를 끌어올린 탐색 엔진입니다. 기준 버전 <strong><code>v0</code>에서 <code>v1</code>, 최종 <code>v2</code></strong>까지의 모든 업그레이드는 선후공 교대 통제 대국에서 검증된 것만 채택했고, 50% 미만으로 패배한 9가지 가설은 즉시 원복했습니다.

## 핵심 설계와 검증 포인트

1. **실증 기반 `v0 -> v1 -> v2` 단계별 진화**:
   - **`v0` (고정 기준선)**: Exact Disjoint-Carrier VC 솔버, 50% 내쉬 오프닝 북, 상대 턴 Pondering (`Davis 7/10` 4전 전승 및 `MoHex 3` 격파).
   - **`v1` (핵심 구조 재설계)**: 128비트 비트보드 롤아웃, 대수적 `GRAVE-UCB`, Anshelevich 전기저항 네트워크, 루트 H-Search, PGO (**`v0` 대비 `86승 14패 / +315 Elo`**, `MoHex 4` 승리 후 `MoHex 5`에서 중반 한계 진단).
   - **`v2` (최종 엔진)**: 18셀 3세대 순수 CPU 정책(`2,980`개 볼록 `L-BFGS-B` 파라미터, 노드당 추가 메모리 0바이트), 무오탐 ICE 채우기, 트리 내 무잠금 H-Search (**`v0` 대비 `92승 8패 / +424.3 Elo`**, **`v1` 대비 속기 `68승 32패` 및 장기전 `15승 5패 / +190.8 Elo`**, **`MoHex 5` 및 `MoHex 6` 선후공 `4전 전승`**).
2. **11×11 전용 하드웨어 극한 최적화**: 전역 뮤텍스와 `seq_cst` 장벽이 없는 24바이트 `SharedNode` Flat Arena와 2단계 PGO로 12스레드 평균 **`638.5k it/s`**(중반 `727.8k`, 1T 대비 `5.59×`)를 기록하고 종반 국면을 **`10.5 ms`**(8T)에 완전 해결합니다.
3. **오탐 0건 형식 검증**: C++ 내장 자체 검증 <strong><code>35/35</code></strong>가 3×3 전체 `19,683`개 미니맥스 보드(VC 및 MCTS-Solver)와 `9,180`개 Dead Cell / ICE 패턴을 **오탐 0건**으로 전수 검증합니다.
4. **제로 의존성 로컬 GUI 및 표준 GTP**: `pip install` 없이 실행되는 다크 `#660099` 3D 풀 육각형 GUI(`사람 vs AI`, `사람 vs 사람`, 한영 실시간 전환, 입문~최강 v2 4단계 난이도)와 표준 GTP(`HexGui / Benzene / twogtp`)를 지원합니다.

## 핵심 결과 (동일 하드웨어 통제 대국 및 온라인 실전)

| 대결 구성 | 조건 | 성적 및 Elo | 핵심 해석 |
| :--- | :--- | :---: | :--- |
| **`v2` 대 기준 `v0`** ([JSON](reports/benchmarks/v20_vs_v12_anchor_100g.json)) | Portable 대 Portable, 4T, `0.20초/수`, 100판 | **`92승 8패 (+424.3 Elo)`** | 선공 `86%`, 후공 `98%`, **쌍패 0건**, 속도 `1.65×` (`p < 0.0001`) |
| **`v2` 대 `v1` (속기)** ([JSON](reports/benchmarks/v20_vs_v20r5_pgo_100g.json)) | PGO 대 PGO, 4T, `0.20초/수`, 100판 | **`68승 32패 (+130.9 Elo)`** | 원시 속도 `0.805×`에도 노드당 지능으로 압승 (`p = 0.0004`) |
| **`v2` 대 `v1` (장기전)** ([JSON](reports/benchmarks/v20_vs_v20r5_8t30s_20g.json)) | PGO 대 PGO, **8T, 30초 시계**, 20판 | **`15승 5패 (+190.8 Elo)`** | 시간이 길수록 격차 확대: 선공 `7승 3패`, 후공 `8승 2패` (`p = 0.0414`) |
| **`MoHex 5` 및 `MoHex 6` (온라인)** | 11×11 파이 룰, 12T, 300초 + Ponder | **선후공 `4전 전승`** | 4판 모두 **22~31수 사이 수학적 필승 조기 증명** (시계 `48~67%` 잔여) |

## 주요 그래프 및 실전 보드

| MoHex 6 후공 40턴 완승 실전 분석 | 기력 진화 (`v0 -> v1 -> v2`) 및 기각된 9가지 가설 |
| :---: | :---: |
| ![MoHex 6 후공 40턴 완승](assets/ko/hex-mohex-win.svg) | ![v0에서 v2 기력 진화](assets/ko/hex-progression.svg) |

| 온라인 공개 봇 실전 검증 스코어카드 | MoHex 5 및 MoHex 6 4전 전승 최종 보드 갤러리 |
| :---: | :---: |
| ![온라인 봇 실전 검증](assets/ko/hex-online-results.svg) | ![4전 전승 보드 갤러리](assets/ko/hex-battle-gallery.svg) |

## 핵심 사용 기술

- **엔진**: 단일 C++17 (`native/hex_search.cpp`), 2단계 PGO (`-flto`), 무잠금 원자 연산, 128비트 비트보드
- **도구 및 GUI**: Python 3.10+ 표준 라이브러리 (`pip install` 불필요), Tkinter `#660099` GUI, GTP 프로토콜, `unittest` (`15`건)

## 빠른 실행 및 로컬 검증

Python 3.10+과 C++17 컴파일러(`g++`, `clang++`, `zig c++`)만 있으면 즉시 빌드하고 대국할 수 있습니다.

```bash
python -m hexai build --opt pgo
python -m hexai play --lang ko
python -m unittest discover -s tests -v
python scripts/generate_figures.py --check
```

## 저장소 구성

```text
native/hex_search.cpp       단일 순수 C++17 Hex 엔진 v2 (35/35 자체 검증)
hexai/                      Python CLI, 빌더, 평가 하네스, 심판 및 다크 #660099 GUI
docs/                       국문 및 영문 기술 아키텍처 심화 문서
reports/benchmarks/         100판 직접 앵커, 8T/30s 장기전 및 12T PGO 스케일링 JSON
reports/online_battles/     18판 리플레이 검증 SGF + JSON 원본 기보 (Davis 7/10, MoHex 3~6)
scripts/generate_figures.py 영문과 국문 #660099 SVG 10종 결정적 생성기
tests/test_engine.py        15개 단위, GTP, Pondering, GUI 및 18판 SGF 리플레이 테스트
```

## 적용 범위 및 한계

**11×11 Hex**에서 GPU와 딥러닝 없이 순수 CPU 탐색 엔진의 한계를 검증한 프로젝트입니다. 외부 온라인 봇 실전 기록(개발 누적 `14승 4패`, 최종 `v2` `4승 0패`)은 원격 서버 환경이므로 동일 하드웨어 통제 대국의 실전 보완 자료로 제시하며, 대형 GPU 신경망 엔진(`MoHex-3HNN`) 대비 우위를 주장하지 않습니다.
