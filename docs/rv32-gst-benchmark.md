# RV32 GST 회로와 DEMO3 벤치마크

`rv32-gst`는 RV32IM 게스트가 Doom을 실행하는 동안 ADD/SUB에 GST NAND 오류 모델을 적용한다. `gst` 모드는 후보가 없는 ADD/SUB도 결정론적 GST 회로 경로로 계산한다. `gst-candidate`는 그 경우 호스트 정수 연산을 사용하고, 후보가 있으면 동일한 NAND 네트워크로 전개한다. 두 모드는 같은 시드와 위험 후보 생성기를 사용한다.

`--fetch page`는 명령어 판독을 4 KiB 페이지로 묶는다. 32×32개의 RV32 워드를 한 번에 호스트 RAM에서 버퍼로 복사하는 Structured Light 판독 모형이다. 실제 광학 투영과 검출 시간은 이 벤치마크의 측정 범위 밖이다. 기본 `--fetch direct`는 명령어 단위로 읽는다.

## xlapplasserver 측정

Ubuntu 24.04.5 LTS, Intel Core i5-9400, 호스트 GNU C++ 15.3.0, xPack RISC-V GCC 15.2.0, Doom Shareware 1.9의 `-playdemo DEMO3`를 사용했다. 실시간 시험은 Geant4 11.4.2 CRT 뷰어를 띄웠다. RV32 런너를 코어 5에 고정하고 32 MiB 게스트 RAM, GST 2,048-ray 보정치와 시드 73531을 사용했다. 개별 실행 수치, 입력 해시, 이전 기준값과 오류 검증은 [측정값 JSON](../rv32-gst/results/demo3-xlapplasserver.json)에 있다.

### 속도 제한 해제

| 설정 | 완료 시간 중앙값 | 기존 GST 대비 |
|---|---:|---:|
| RV32 인터프리터 | 34.20 s | −37.4% |
| 기존 GST | 54.59 s | 기준 |
| GST + 페이지 읽기 | 60.65 s | +11.1% |
| GST + 회로 평가 최적화 | 40.32 s | −26.1% |
| GST + 두 방식 | 40.25 s | −26.3% |

조건별 2회, 총 10회 모두 RV32 명령어 3,543,653,090개와 프레임 2,172개를 처리했고 프레임별 해시가 일치했다. 페이지 방식은 판독 요청 17,797,457회를 기록했다. 회로 최적화 후 페이지를 추가했을 때의 시간 차이는 약 0.06초였다. 512-ray와 128-ray 오류 검증에서는 후보 수, 비트 반전 수, 중단 위치가 기존 GST와 일치했다.

### 실시간 Geant4 CRT 실행

각 칸은 1차 / 2차 값이다. 웜업 70틱 이후, Doom 엔진이 CRT에 제출한 프레임 간격을 측정했다. 긴 간격의 기준은 2게임 틱인 약 57.1 ms다.

| 설정 | 평균 FPS | 간격 P99 | 긴 간격 횟수 |
|---|---:|---:|---:|
| 기존 GST | 34.42 / 34.54 | 34.77 / 34.80 ms | 1 / 1 |
| GST + 페이지 읽기 | 32.64 / 33.11 | 53.90 / 39.70 ms | 18 / 3 |
| GST + 회로 평가 최적화 | 33.13 / 34.93 | 44.20 / 31.89 ms | 14 / 1 |
| GST + 두 방식 | 34.91 / 34.96 | 32.10 / 32.00 ms | 2 / 2 |

모든 실행은 정상 종료했고 마지막 프레임 해시는 `0xc59657979ecc38a6`였다. 두 방식을 함께 적용한 조건은 두 번 모두 35틱/s로 진행했다. 회로 평가 최적화만 켠 첫 시험의 최장 지연은 789 ms였고, 반복에서는 151 ms였다. 첫 장면 렌더는 기존 GST의 0.33~0.36초에서 회로 평가 최적화 시 0.22~0.27초로 빨라졌다. 원격 화면의 네트워크 전송 지연은 측정 범위 밖이다.

## 재현

Geant4Doom 저장소 루트에서 시작한다. C++17 컴파일러, CMake, Python 3.8 이상이 필요하다. 아래 Linux x86-64 명령은 xPack RISC-V 컴파일러와 Doom Shareware 1.9 WAD를 준비한다.

```bash
bash rv32-gst/fetch-xpack.sh
bash fetch-dependencies.sh --shareware

git clone --no-checkout https://github.com/sysprog21/doom_riscv.git build/gst-doom-upstream
git -C build/gst-doom-upstream checkout --detach 81ccabe737686ba0841572e10c5b52ca4ed7fc4d
python3 rv32-gst/guest/build_guest.py \
    --source build/gst-doom-upstream \
    --cc build/toolchains/xpack-riscv-15.2.0-1/bin/riscv-none-elf-gcc \
    --work build/gst-guest

cmake -S rv32-gst -B build/rv32-gst -DCMAKE_BUILD_TYPE=Release
cmake --build build/rv32-gst --parallel
ctest --test-dir build/rv32-gst --output-on-failure

python3 rv32-gst/benchmark.py \
    --runner build/rv32-gst/rv32-doom --elf build/gst-guest/doom-rv32.elf \
    --wad data/doom1.wad --out build/rv32-gst-virtual
```

CRT를 띄우려면 Qt6와 Qt 지원 Geant4 11.4가 있는 환경을 활성화한다. CRT 뷰어는 이 저장소 루트의 빔 수송과 화면 처리 코드를 사용한다.

```bash
cmake -S rv32-gst -B build/rv32-gst -DCMAKE_BUILD_TYPE=Release \
    -DG4DOOM_CRT_SOURCE="$PWD"
cmake --build build/rv32-gst --parallel

python3 rv32-gst/benchmark.py \
    --runner build/rv32-gst/rv32-doom --elf build/gst-guest/doom-rv32.elf \
    --wad data/doom1.wad --out build/rv32-gst-realtime --realtime \
    --viewer build/rv32-gst/rv32-doom-crt
```

벤치마크는 새 출력 디렉터리에 `summary.json`과 실행별 `frames.csv`, `run.json`을 남긴다. 특정 모드는 `--mode`로 선택하고 CPU 고정은 `--core`로 지정한다. 비교할 때는 동일한 ELF와 WAD를 사용한다.

직접 플레이하려면 다음 명령으로 E1M1을 연다.

```bash
G4DOOM_CPU_MODE=gst-candidate G4DOOM_INSTRUCTION_FETCH=page \
    bash rv32-gst/play.sh build/rv32-gst/rv32-doom build/rv32-gst/rv32-doom-crt \
    build/gst-guest/doom-rv32.elf data/doom1.wad
```

