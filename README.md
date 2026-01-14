# AEC_speex_v4 (Speex MDF AEC)

`anc.cpp`를 이용해 **WAV(마이크+ref)** 를 입력으로 받아 Speex MDF AEC를 돌리고, 결과 WAV를 `results/`에 저장하는 방법입니다.

## 1) 빌드 (Linux)

레포 루트에서:

```bash
mkdir -p build

gcc -O2 -I AEC_speex_v4 -c AEC_speex_v4/mdf.c        -o build/mdf.o
gcc -O2 -I AEC_speex_v4 -c AEC_speex_v4/preprocess.c -o build/preprocess.o
gcc -O2 -I AEC_speex_v4 -c AEC_speex_v4/smallft.c    -o build/smallft.o
gcc -O2 -I AEC_speex_v4 -c AEC_speex_v4/filterbank.c -o build/filterbank.o

g++ -O2 -std=c++17 -I AEC_speex_v4 -c AEC_speex_v4/anc.cpp     -o build/anc.o
g++ -O2 -std=c++17 -I AEC_speex_v4 -c AEC_speex_v4/anc_cli.cpp -o build/anc_cli.o

g++ -O2 -std=c++17 -o build/anc_cli \
  build/anc_cli.o build/anc.o build/mdf.o build/preprocess.o build/smallft.o build/filterbank.o -lm
```

## 2) 실행 (저장된 필터 로드해서 처리)

### 입력 WAV 조건
- PCM16 WAV
- 채널 수: **2ch 이상**

### 기본 채널 매핑(변경 가능)
- **2ch WAV**: `ch0=mic`, `ch1=ref`
- **3ch 이상 WAV**: `ch0=mic`, `ch2=ref` (노트북 쪽 컨벤션과 동일)

### 예시 (16k, 2ch mic/ref)

`serm10_music_0mic_1ref.wav`를 AEC 처리해서 `results/serm10_music_0mic_1ref_result.wav` 생성:

```bash
AEC_OUT_DIR=AEC_speex_v4/results \
AEC_FILTER_LOAD_PATH=AEC_speex_v4/results/filter_echoonly_16k_f128_l1024.bin \
AEC_REF_DELAY_SAMPLES=-24 \
AEC_NSHIFT=128 \
AEC_FILTER_LENGTH=1024 \
AEC_USE_PREPROCESS=1 \
./build/anc_cli AEC_speex_v4/samples/Real_Record_change_env/serm10_music_0mic_1ref.wav
```

## 3) 자주 쓰는 환경변수

- 출력
  - `AEC_OUT_WAV`: output 파일 전체 경로를 직접 지정
  - `AEC_OUT_DIR`: `<dir>/<입력파일이름_stem>_result.wav`로 자동 생성

- 채널 선택 (0-based)
  - `AEC_MIC_CH`: mic 채널 인덱스
  - `AEC_REF_CH`: ref 채널 인덱스

- 딜레이(샘플 단위)
  - `AEC_REF_DELAY_SAMPLES > 0`: ref를 늦춤(초반에 0을 넣는 형태)
  - `AEC_REF_DELAY_SAMPLES < 0`: ref를 앞당김(ref 앞 `|delay|` 샘플을 버림). 이 경우 출력 길이는 `|delay|`만큼 줄어듭니다.

- AEC 파라미터
  - `AEC_NSHIFT`: frame size (samples), 예: `128`
  - `AEC_FILTER_LENGTH`: filter length (samples), 예: `1024`
  - `AEC_USE_PREPROCESS`: `1`(기본) preprocess on, `0` off
  - `AEC_ALGO_SR`: 알고리즘 샘플레이트 (보통 생략: WAV 헤더의 sample rate를 자동 사용)

## (옵션) 필터 재생성(프리트레인)

필터 파일을 새로 만들고 싶으면 “echo-only” WAV로 pretrain 후 저장할 수 있습니다.

```bash
AEC_PRETRAIN_WAV=AEC_speex_v4/samples/Real_Record_change_env/Echoonly_60dB.wav \
AEC_PRETRAIN_MIC_CH=0 AEC_PRETRAIN_REF_CH=2 \
AEC_PRETRAIN_REF_DELAY_SAMPLES=-24 \
AEC_FILTER_SAVE_PATH=AEC_speex_v4/results/filter_echoonly_16k_f128_l1024.bin \
AEC_PRETRAIN_ONLY=1 \
AEC_NSHIFT=128 AEC_FILTER_LENGTH=1024 AEC_USE_PREPROCESS=0 \
./build/anc_cli AEC_speex_v4/samples/Real_Record_change_env/serm10_music_0mic_1ref.wav
```

- `AEC_PRETRAIN_ONLY=1`: pretrain만 하고 종료(결과 WAV는 생성하지 않음)
- pretrain에서는 preprocess를 쓰지 않습니다(preprocess는 후처리라서 MDF 필터 학습 자체에는 영향이 없습니다)
