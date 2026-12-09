# Local & Cloud AI Pipeline Benchmarks

> **About This Benchmark**  
> This document summarizes empirical latency, accuracy, hallucination, audio quality, and concurrency evaluations across **every stage** of VRC-RTT: Voice Activity Detection (VAD), Neural Denoising, Speech-to-Text (S2T), Translation (Local GGUF & Cloud APIs), and Local Neural Text-to-Speech (TTS). All measurements were executed directly through VRC-RTT's native inference pipelines-`whisper.cpp v1.9.6` (`whisper.dll` + `parakeet.dll`), `llama.cpp` (`llama-server`), and `sherpa-onnx v2.0.3`-via `vrc_rtt_bench` to reflect real in-app behavior rather than synthetic microbenchmarks.
>
> **Reference Test Environment:** Mid-range 8 GB VRAM discrete GPU (NVIDIA RTX 4060, Vulkan & CUDA 12.4 backends) · 6-core / 12-thread desktop CPU (AMD Ryzen 5 5500, AVX2 SIMD) · 32 GB RAM · Windows 10 x64.  
> *Absolute timings scale with hardware, active VRChat VRAM pressure, and utterance length; relative rankings and behavioral findings hold across typical gaming PCs.*

---

## 1. Speech-to-Text (S2T) Evaluation

### Methodology & Audio Suite (17 Clips, 16 kHz Mono WAV)
Each model and decoding configuration was evaluated across 17 clips spanning 7 languages:
- **8 Real Human Speech Recordings:** English (2), Russian, Japanese, Mandarin Chinese, Korean, German, and French.
- **6 Clean VRChat Conversational Clips:** Casual Russian slang (`фуллтрек`, `калибровка`), short Russian interjection (`"Да, погнали!"`), casual and polite Japanese (`アバター`, `ブース`), short Japanese reply, and casual English gaming slang.
- **2 Noisy-Microphone Clips:** Casual Russian and English speech mixed with `-12 dB` low-passed room/fan noise.
- **1 Hallucination Trap:** `2.5 s` of quiet room-fan noise containing zero speech (expected output: empty).

### Results Summary

| Model & Configuration | Backend | Load | Median | Avg | EU+RU Err | JA Err | Noise Trap (`2.5 s` rumble) |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | :--- |
| **`Parakeet TDT 0.6B v3 (Q8_0)`** *(GPU)* | Parakeet Vulkan | 8.0 s | **114 ms** | 193 ms | **4.2%** | N/A *(EU+RU)* | **Clean (no hallucination)** |
| **`Sherpa SenseVoiceSmall (INT8)`** *(CPU `t=4`)* | Sherpa ONNX CPU | **0.8 s** | **234 ms** | **240 ms** | 0.0% *(EN)* | **2.4%** *(+KO/ZH)* | 1-char syllable *(gated by VAD)* |
| **`Sherpa GigaAM-v4 (RU+EN)`** *(CPU `t=4`)* | Sherpa ONNX CPU | **0.7 s** | **311 ms** | **314 ms** | **4.2%** *(RU+EN)* | N/A *(RU+EN)* | **Clean (no hallucination)** |
| **`Parakeet TDT 0.6B v3 (Q4_K)`** *(CPU)* | Parakeet CPU | **0.7 s** | 491 ms | 440 ms | **5.2%** | N/A *(EU+RU)* | **Clean (no hallucination)** |
| `Parakeet TDT 0.6B v3 (Q8_0)` *(CPU)* | Parakeet CPU | **0.7 s** | 789 ms | 670 ms | **4.2%** | N/A *(EU+RU)* | **Clean (no hallucination)** |
| `Parakeet TDT 0.6B v3 (Q4_K)` *(GPU)* | Parakeet Vulkan | 4.3 s | 130 ms | 633 ms\* | 5.2% | N/A *(EU+RU)* | **Clean (no hallucination)** |
| **`Whisper Large-v3-Turbo (Q8_0)`** *(GPU, Greedy `beam=1`, Dynamic Ctx)* | Vulkan GPU | 1.4 s† | **155 ms** | **166 ms** | **6.2%** | **2.4%** | `Продолжение следует.` |
| `Whisper Large-v3-Turbo (Q8_0)` *(GPU, `beam=1`, Full 30 s Ctx)* | Vulkan GPU | 1.5 s | 258 ms | 344 ms | 5.2% | **1.6%** | `Продолжение следует.` |
| `Whisper Large-v3-Turbo (Q8_0)` *(GPU, `beam=2`, Dynamic Ctx)* | Vulkan GPU | 1.4 s | 224 ms | 238 ms | 32.3% | 2.4% | `Продолжение следует.` |
| `Whisper Large-v3-Turbo (Q8_0)` *(CPU, `beam=1`, Dynamic Ctx)* | CPU SIMD | 1.0 s | 4,121 ms | 4,367 ms | 13.5% | 2.4% | `Продолжение следует.` |
| `Whisper Turbo Russian (Q8_0)` *(GPU, `beam=2`)* | Vulkan GPU | 2.7 s | 198 ms | 220 ms | 21.9% | 1.6% | `Ха-ху-ху-у-м.` |
| **`Whisper Large-v3 Russian Podlodka (Q5_0)`** *(GPU, `beam=2`)* | Vulkan GPU | 18.7 s† | 490 ms | 517 ms | **4.2%** | **1.6%** | `Продолжение следует.` |
| **`Qwen3-ASR 0.6B (Q8_0)`** *(GPU)* | Qwen3-ASR GPU | 3.8 s | 272 ms | 273 ms | 9.4% | 6.4% | `Вот.` |
| `Qwen3-ASR 0.6B (Q8_0)` *(CPU)* | Qwen3-ASR CPU | 1.3 s | 1,330 ms | 1,300 ms | 10.4% | 6.4% | `Вот.` |
| **`Qwen3-ASR 1.7B (Q8_0)`** *(GPU)* | Qwen3-ASR GPU | 6.4 s | 471 ms | 458 ms | 8.3% | 4.8% | `Нет.` |
| `Gemma 4 E2B` Native Audio *(GPU + CPU mmproj)* | Gemma 4 Vulkan | 3.3 s | 1,041 ms | 2,949 ms\* | 7.3% | 6.0% | `Здравствуйте.` |
| `Kotoba-Whisper v2.0 (Q5_0 / FP16)` *(Removed)* | Vulkan GPU | 1.8 s | 152 ms | 141 ms | N/A *(JA)* | **77.2%** | `ごめん` *(2–3× phrase loops)* |

*\*Includes a one-time first-clip Vulkan shader compilation spike; steady-state latency is captured by the Median column. †First cold Vulkan shader cache build.*

### Key S2T Observations
1. **Parakeet TDT 0.6B v3 leads on GPU for 25 European languages + Russian + Ukrainian:**
   - **Zero silence hallucinations** across all quantizations and backends, `114 ms` median on Vulkan GPU (`4.2%` err), and frees the CPU completely for Local TTS (see Section 5).
2. **Sherpa-ONNX CPU ASR (`SenseVoiceSmall`, `GigaAM-v4`, `Moonshine v2`) dominates zero-VRAM CPU mode:**
   - **`SenseVoiceSmall INT8`** (`234 ms` median on CPU, **0 VRAM**) matched `Whisper Large-v3-Turbo` GPU accuracy on Japanese (`2.4%` err) and Korean while running **17× faster than Whisper Turbo on CPU**.
   - **`GigaAM-v4 RU+EN`** (`311 ms` median on CPU, **0 VRAM**) matched `Parakeet Q8` GPU accuracy (`4.2%` err) with **zero silence hallucinations**.
3. **Greedy decoding (`beam=1`) + Dynamic Audio Context (`dynamic_audio_ctx = true`) are essential for Whisper Turbo:**
   - `beam=2` causes phrase-duplication loops on 4-layer Turbo decoders (`32.3%` error vs. `6.2%` at `beam=1`); VRC-RTT clamps Turbo decoders to Greedy automatically.
   - Enabling `whisper_dynamic_ctx` (now **on by default**) cuts Whisper Turbo GPU median latency by **40%** (`258 ms` → `155 ms`) with zero looping.
4. **Why `Kotoba-Whisper v2.0` was removed:**
   - Exhibited `77.2%` Japanese error rate due to 2–3× trailing clause loops and phantom `"ごめん"` hallucinations on fan noise. Replaced by `Whisper Large-v3-Turbo` (GPU), `SenseVoiceSmall INT8` / `Moonshine v2` (CPU), and `Qwen3-ASR` (GPU).

---

## 2. Voice Activity Detection (VAD) & Neural Denoiser Evaluation

Evaluated across the full 17-clip suite (~115 s total audio, `16 kHz` mono) through VRC-RTT's native VAD & GTCRN pipelines:

| Component | Threads | Avg Time / Clip | Real-Time Factor (RTF) | Noise Trap False Positives | Recommendation |
| :--- | ---: | ---: | ---: | ---: | :--- |
| **`Silero VAD v6.2.0`** *(GGML)* | 1 | **23.9 ms** | **0.0035×** | **0.00** *(0 frames)* | **Best default** - faster & cleaner on room-fan noise than TEN VAD. |
| `TEN VAD` *(Sherpa-ONNX)* | 1 | 40.3 ms | 0.0059× | 0.21 *(21% of noise frames)* | Optional 16 ms hop alternative; requires higher threshold on noisy mics. |
| **`GTCRN Neural Denoiser`** *(ONNX)* | **1** | **505.0 ms** | **0.074×** | N/A *(denoiser)* | **Optimal at 1 thread** - faster and half the CPU of 2 threads; enable only for loud fans/keyboards. |
| `GTCRN Neural Denoiser` *(ONNX)* | 2 | 530.0 ms | 0.078× | N/A *(denoiser)* | Thread overhead slightly slows inference; VRC-RTT pins GTCRN to `1` thread. |

---

## 3. Translation Evaluation (Local GGUF & Cloud APIs)

### Methodology & Text Suite (14 Cases + 5 Glossary Terms)
Evaluated across 14 conversational VRChat sentences spanning **RU↔JA**, **EN↔JA**, **RU→EN**, **ZH→EN**, **KO→EN**, **DE→EN** (gaming slang `laggt`), **TH→EN**, and **VI→EN**, testing tone presets (`casual`, `polite`, `easy_ja`, `match`), short interjections, and glossary adherence (`фуллтрек → フルトラ / FBT`, `осато ↔ お砂糖`, `инстанс → インスタンス`).

### Local GGUF & Cloud Results Summary

| Model / Provider & Configuration | Backend / Size | TTFT | Early `T:` (`line1`) | Total p50 | Total p95 | Glossary | Key Characteristics |
| :--- | :--- | ---: | ---: | ---: | ---: | :---: | :--- |
| **`PLaMo 3 Translate 0.8B (Q4_K_M)`** *(GPU)* | Vulkan · 547 MB | 28 ms | - | **105 ms** | **272 ms** | **3/3** | Lowest GPU latency; 53 langs, strong EN/RU↔JA. |
| **`PLaMo 3 Translate 2B (Q4_K_M)`** *(GPU)* | Vulkan · 1.68 GB | 45 ms | - | **258–310 ms** | 681 ms | **3/3** | Top Japanese nuance + 53-language dedicated MT. |
| **`HY-MT3 1.8B (Q4_K_M)`** *(GPU, `temp=0.10`)* | Vulkan · 1.26 GB | **39 ms** | - | **350 ms** | **560 ms** | **3/3** | **Best all-round offline MT (102 langs)**, strict glossary & gaming terms. |
| **`Gemma 4 E2B IT (Q4_0)`** *(GPU, Back-check OFF)* | Vulkan · 2.65 GB | 95 ms | - | **385 ms** | 510 ms | 2/3 | **Most natural colloquial slang across 140+ languages.** |
| **`Gemma 4 E2B IT (Q4_0)`** *(GPU, Back-check ON)* | Vulkan · 2.65 GB | 100 ms | **409 ms** | 770 ms | 1,632 ms | 2/3 | Early `T:` streaming dispatches OSC & TTS **361 ms sooner** (`-47%`). |
| `HY-MT3 1.8B (Q8_0)` *(GPU)* | Vulkan · 1.78 GB | 44 ms | - | 432 ms | 650 ms | **3/3** | Higher-precision 8-bit dedicated MT (102 langs). |
| `Tiny Aya Global 3.35B (Q4_K_M)` *(GPU)* | Vulkan · 2.00 GB | 78 ms | - | 540 ms | 971 ms | 2/3 | Strong on TH, VI, AR, HI, HE & EU/CJK (70+ langs). |
| **`PLaMo 3 Translate 0.8B (Q4_K_M)`** *(CPU)* | CPU · 547 MB | - | - | **588 ms** | 1,371 ms | **3/3** | **Fastest sub-second 0-VRAM CPU translator.** |
| `HY-MT3 1.8B (Q4_K_M)` *(CPU)* | CPU · 1.26 GB | - | - | 2,022 ms | 3,466 ms | **3/3** | Reliable 0-VRAM 102-language fallback. |
| **`Google Translate (Free)`** *(Cloud)* | HTTPS · 0 VRAM | - | - | 1,026 ms | 1,450 ms | 0/3 | Zero setup, 100+ langs; no glossary/slang control. |
| **`OpenCode qwen3.8-flash`** *(Cloud, BC OFF)* | HTTPS · 0 VRAM | 890 ms | - | **1,431 ms** | 1,980 ms | **3/3** | **Recommended OpenCode default** - 3.1× faster than DeepSeek. |
| **`OpenCode qwen3.8-flash`** *(Cloud, BC ON)* | HTTPS · 0 VRAM | 949 ms | **1,268 ms** | 1,521 ms | 2,370 ms | **3/3** | 14/14 reliable; early `T:` saves **254 ms p50** (`333 ms` avg). |
| `OpenCode claude-haiku-5-5` *(Cloud, BC ON)* | HTTPS · 0 VRAM | 711 ms | **931 ms** | 1,112 ms | 1,854 ms | 2/3 | Fastest OpenCode TTFT; occasional empty replies on Japanese slang (12/14). |
| `OpenCode deepseek-v4.1-flash` *(Cloud, BC ON)* | HTTPS · 0 VRAM | 3,598 ms | - | **4,688 ms** | **5,845 ms** | 3/3 | **Slowest tested** - frequently exceeded 4 s timeout; avoid for real-time VRChat. |

### Vulkan vs. CUDA 12.4 (`llama-server` on RTX 4060)

| Local Translator Model | Vulkan Backend (`38 MB`, Cross-Vendor) | CUDA 12.4 Backend (`766 MB`, NVIDIA-Only) | Winner |
| :--- | ---: | ---: | :--- |
| `HY-MT3 1.8B (Q4_K_M)` | **415 ms** avg (`423 ms` med) | 416 ms avg (`440 ms` med) | **Vulkan** *(tie / lower median)* |
| `Gemma 4 E2B IT (Q4_0)` | **363 ms** avg (`354 ms` med) | 389 ms avg (`375 ms` med) | **Vulkan** *(7% faster, 20× smaller)* |

> **Takeaway:** On RTX 4060 at short VRChat utterance lengths (`10–40` tokens), **`llama-server` Vulkan matches or beats CUDA 12.4** while downloading 20× less data and working identically on NVIDIA, AMD, and Intel GPUs.

### Key Translation Observations
- **Early `T:` Streaming Dispatch (`show_back_check = true`):** Previously, enabling back-check forced VRChat OSC and TTS to wait for line 2 (`C: ...`) to finish generating-nearly doubling local latency (`385 ms` → `770 ms` on Gemma 4 E2B). VRC-RTT now dispatches OSC and TTS the instant line 1 (`T: ...`) ends (`409 ms` on Gemma 4 E2B, `1,268 ms` on `qwen3.8-flash`), cutting perceived latency by **250–460 ms** while still streaming the back-check into the UI.
- **HY-MT3 Sampling Tuning:** Lowering HY-MT3 temperature from `0.25` → `0.10` (`repeat_penalty` `1.08` → `1.05`) raised `HY-MT3 1.8B Q4` glossary compliance from `2/3` to **`3/3` (100%)** with zero latency cost.
- **Cloud Provider Selection:** On OpenCode Go, switching from `deepseek-v4.1-flash` (`4,688 ms` p50) to **`qwen3.8-flash`** (`1,268 ms` early `T:`) cuts translation time by **3.4 s per message**.

---

## 4. Local Neural TTS Evaluation (`Sherpa-ONNX v2.0.3` CPU)

### Methodology & Multilingual Suite (15 Cases across 9 Languages)
Evaluated across short and multi-sentence conversational utterances in **EN, RU, JA, KO, ZH, DE, FR, ES, and TH** using VRC-RTT's streaming synthesis pipeline (`SherpaTtsEngine::synthesize_streaming`, 1-pole DC blocker + `0.985` soft-knee limiter, decoupled playback thread with warm `HWAVEOUT`).

### Results Summary

| Model & Settings | Languages & Voices | Sample Rate | Load | Avg TTFA | Avg Total | RTF | Clipped Samples | Notes |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| **`Piper XiaoYa (FP32)`** (`t=4`) | ZH · 1 F | 22.05 kHz | 1.69 s | **64 ms** | **289 ms** | **0.074×** | **0** | **Instantaneous Mandarin TTS** (`-83.7%` TTFA via streaming chunks). |
| **`Meta MMS Thai (VITS)`** (`t=4`) | TH · 1 | 16 kHz | 1.18 s | **608 ms** | **608 ms** | **0.210×** | **0** | Native zero-espeak offline Thai TTS (fills Supertonic 3 Thai gap). |
| **`Supertonic 3 (INT8)`** (`t=4, steps=5`, default) | **24+ langs** · 10 (5F/5M) | **44.1 kHz** | 1.21 s | **757 ms** | 1,117 ms | **0.222×** | **0** | **Best all-in-one multilingual TTS**; sentence streaming cuts multi-sentence TTFA by **34–66%**. |
| `Supertonic 3 (INT8)` (`t=4, steps=4`) | 24+ langs · 10 | 44.1 kHz | 1.21 s | **640 ms** | 948 ms | 0.191× | **0** | Faster low-lag option; soft-knee limiter eliminates clipping (`0` vs. `37` before). |
| `Supertonic 3 (INT8)` (`t=4, steps=3`) | 24+ langs · 10 | 44.1 kHz | 1.29 s | **490 ms** | 725 ms | 0.146× | **0** | Max-speed flow mode (`0` clipped vs. `373` before). |
| `Supertonic 3 (INT8)` (`t=4, steps=2`) | 24+ langs · 10 | 44.1 kHz | 1.16 s | **357 ms** | 528 ms | 0.106× | **0** | Draft/ultra-fast flow mode (`0` clipped vs. `856` before; softer treble). |
| `Supertonic 3 (INT8)` (`t=2, steps=5`, legacy) | 24+ langs · 10 | 44.1 kHz | 1.20 s | 1,206 ms | 1,206 ms | 0.209× | 0 | Old default (`t=2`, no streaming): **59% slower TTFA** than optimized default. |
| `Supertonic 3 (INT8)` (`t=1, steps=5`) | 24+ langs · 10 | 44.1 kHz | 1.20 s | 2,009 ms | 2,009 ms | 0.351× | 0 | Under-threaded; avoid. |
| **`Kokoro v1.1 (FP32)`** (`t=4`) | ZH + EN · **103 voices** | 24 kHz | 3.70 s | **1,005 ms** | 1,633 ms | 0.506× | **0** | **2.64× faster TTFA** vs. legacy `t=2` non-streaming (`2,655 ms`). |
| `Kokoro v1.1 (FP32)` (`t=2`, legacy) | ZH + EN · 103 voices | 24 kHz | 3.65 s | 2,655 ms | 2,655 ms | 0.790× | 0 | Too slow at 2 threads; always use **4+ threads** for Kokoro. |
| `Kokoro v1.1 (INT8)` *(Excluded)* (`t=4`) | ZH + EN · 103 voices | 24 kHz | 3.71 s | 3,394 ms | **5,400 ms** | **1.713×** | 0 | **3.3× slower than FP32 on x86 AVX2** (slower than real-time); excluded. |
| `Piper -fp16` / espeak-ng Piper *(Excluded)* | - | - | - | FAIL | FAIL | - | - | `sherpa-onnx >= v2.0.0` removed GPL `espeak-ng`, and `-fp16` VITS fails ONNX CPU Cast type validation. |

### Key TTS Observations
1. **Default `tts_sherpa_threads = 4` + Streaming Synthesis cuts TTS wait dramatically:**
   - **Supertonic 3** dropped from `1,206 ms` → **`757 ms` avg TTFA** (`488–618 ms` on multi-sentence ES/DE/FR/KO!).
   - **Kokoro v1.1 FP32** dropped from `2,655 ms` → **`1,005 ms` avg TTFA** (`-62%`).
   - **Piper XiaoYa FP32** reaches **`64 ms` TTFA** on Mandarin Chinese!
   - Increasing Supertonic 3 past 4 threads (`t=6`: `1,218 ms`) adds ONNX thread-sync overhead on 6-core CPUs-**4 threads is the empirical sweet spot**.
2. **Decoupled Playback Thread + Warm `HWAVEOUT`:**
   - Synthesizing utterance #2 now runs concurrently while utterance #1 plays, eliminating inter-utterance gaps and removing the old 20 ms polling loop via `CALLBACK_EVENT`.
3. **Zero Clipping at Low Flow Steps:**
   - A `0.92` knee / `0.985` ceiling soft-knee limiter guarantees **`0` clipped samples** even at `flow_steps = 2..4`.

### 4.1 Dedicated Japanese TTS Comparison (5 Conversational VRChat JA Cases)

Evaluated head-to-head on 5 Japanese VRChat sentences (`17–47` chars: greeting, casual slang with `アバター`, `フルトラ` / `キャリブレーション`, polite `です/ます`, and multi-sentence `インスタンス` farewell) on the reference RTX 4060 + Ryzen 5 5500 system:

| Engine & Configuration | Backend / Integration | Sample Rate | Load / Startup | Short (`17 ch`) | Avg TTFA / Total | Avg RTF | Clipped | Voice Quality & Best Fit |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| **`AivisSpeech 1.3.1`** *(DirectML GPU, `まお`)* | VOICEVOX API (`:10101`) · RTX 4060 | **44.1 kHz** | 23.1 s *(1× start)* | 765 ms | **853 ms** *(no stream)* | **0.160×** | 3 | **Best natural & expressive Japanese** (Style-Bert-VITS2); native pitch accent, 100s of AivisHub voices. |
| **`Supertonic 3 (INT8)`** *(`t=4, steps=5`, default)* | Built-in Sherpa CPU (0 VRAM) | **44.1 kHz** | **1.21 s** | 681 ms | **914 ms** / 1,390 ms | 0.203× | **0** | **Best zero-setup / 0-VRAM built-in**; sentence streaming + 10 voices (`F1-F5/M1-M5`), 24+ langs. |
| `Supertonic 3 (INT8)` *(`t=4, steps=4`)* | Built-in Sherpa CPU (0 VRAM) | 44.1 kHz | 1.18 s | 598 ms | **788 ms** / 1,170 ms | 0.172× | **0** | Faster built-in JA with clean prosody and 0 clipping. |
| `Supertonic 3 (INT8)` *(`t=4, steps=3`)* | Built-in Sherpa CPU (0 VRAM) | 44.1 kHz | 1.11 s | **408 ms** | **542 ms** / 822 ms | **0.120×** | **0** | Lowest-latency built-in neural JA; slightly softer consonant clarity. |
| `Kokoro-82M v1.0 (INT8)` *(`t=4`, `jf_alpha`)* | Sidecar (`kokoro-onnx` + `misaki` CPU) | 24 kHz | **0.79 s** | 784 ms | 1,859 ms | 0.353× | **0** | Clean, natural 5-voice JA (`jf_alpha`..`jm_kumo`); slower than Supertonic 3 without sentence streaming. |
| `Kokoro-82M v1.0 (FP32)` *(`t=4`, `jf_alpha`)* | Sidecar (`kokoro-onnx` + `misaki` CPU) | 24 kHz | 1.12 s | 923 ms | 2,013 ms | 0.388× | **0** | Marginally crisper than INT8 on ORT 1.32, ~8% slower. |
| `AivisSpeech 1.3.1` *(CPU)* | VOICEVOX API (`:10101`) · 0 VRAM | 44.1 kHz | 20.3 s *(1× start)* | 1,033 ms | 1,943 ms | 0.334× | 5 | Same top-tier Style-Bert-VITS2 quality with 0 VRAM; ~2.3× slower than DirectML GPU. |
| `Windows SAPI (Haruka)` | Built-in Windows Voice (0 VRAM) | 22.05 kHz | **0.23 s** | **33 ms** | **31 ms** | **0.005×** | **0** | Instantaneous fallback, but classic robotic/concatenative intonation. |

#### Japanese TTS Takeaways & Other Notable Local Engines
1. **Best Overall Japanese Voice Quality on RTX 4060 - `AivisSpeech 1.3.1` (DirectML GPU):**
   - Runs Style-Bert-VITS2 models at **44.1 kHz** in **`853 ms` avg** (`0.160×` RTF) with far more natural Japanese pitch accent, breathing, and emotional nuance than multilingual models.
   - Plugs directly into VRC-RTT's **VOICEVOX** provider (`http://127.0.0.1:10101`, default speaker ID `888753760`) and supports VRC-RTT's **Managed Local GPU Sidecar** (`run.exe --use_gpu --host 127.0.0.1 --port 10101`) for automatic startup and idle VRAM unloading.
2. **Best Zero-VRAM / Built-in Japanese - `Supertonic 3 (INT8)` (`t=4, steps=4..5`):**
   - Beats both `Kokoro-82M v1.0` (CPU) and `AivisSpeech` (CPU) in latency (`788–914 ms` TTFA vs. `1.86–1.94 s`) while using **0 VRAM**, loading in `1.2 s`, and requiring zero external setup.
3. **Other Notable Local Japanese Engines (Not Benchmarked Here):**
   - **`VOICEVOX Engine 0.26.2`** (~1.8 GB download): Same API as AivisSpeech (`:50021`); unmatched for iconic anime character voices (*Zundamon*, *Shikoku Metan*, *Kasukabe Tsumugi*) and manual mora/pitch-accent control.
   - **`Style-Bert-VITS2` (Standalone)** / **`COEIROINK`**: Ideal if you want to train or load custom Japanese character voice models.
   - **`Qwen3-TTS` (0.6B / 1.7B, GPU)**: Best for 3-second zero-shot Japanese voice cloning and natural-language style prompting on 8+ GB GPUs (heavier VRAM footprint when running alongside VRChat).

---

## 5. Concurrent ASR + TTS CPU Contention

Measured with simultaneous continuous ASR inference and Local CPU TTS synthesis on a 6-core / 12-thread CPU (Ryzen 5 5500) + RTX 4060:

| Active Pair (ASR + TTS) | ASR Solo | ASR Under TTS | ASR Slowdown | TTS Solo | TTS Under ASR | TTS Slowdown | Verdict |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| **`Parakeet Q8 (Vulkan GPU)` + `Supertonic 3 (CPU t=4)`** | **82 ms** | **96 ms** | **1.17×** | **1,412 ms** | **1,467 ms** | **1.04×** | **Optimal - zero meaningful contention** |
| `GigaAM-v4 (CPU t=4)` + `Supertonic 3 (CPU t=2)` | 355 ms | 472 ms | 1.33× | 1,433 ms | 2,238 ms | 1.56× | Noticeable CPU contention |
| `GigaAM-v4 (CPU t=4)` + `Kokoro v1.1 FP32 (CPU t=2)` | 355 ms | 457 ms | 1.29× | 4,230 ms | **5,738 ms** | 1.36× | Severe latency - avoid CPU ASR + Kokoro |

> **Golden Rule when Local TTS is Enabled:** Keep **S2T on GPU** (`Parakeet TDT 0.6B v3 Q8` or `Whisper Large-v3-Turbo Q8`) so **CPU cores remain free for Sherpa-ONNX TTS**. Putting both ASR and TTS on CPU inflates TTS latency by **36–56%**.

---

## 6. Recommended Global Multilingual Presets by Hardware Tier

| Target Profile | Mic S2T | VRChat Peer S2T | Translator | Local TTS (Optional) | Typical Latency (Chatbox / First Audio) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Best Overall GPU (6+ GB VRAM · All 30+ Langs)** | `Parakeet TDT 0.6B v3 (Q8_0)` *(EU/RU)* or `Whisper Turbo (Q8_0)` *(CJK/Global)* | `Whisper Large-v3-Turbo (Q8_0)` *(Vulkan, `dynctx=on`)* | `HY-MT3 1.8B (Q4_K_M)` *(102 langs, 3/3 glossary)* or `Gemma 4 E2B` *(best slang)* | `Supertonic 3` (`t=4, s=5`) · `Piper ZH FP32` *(ZH)* · `MMS Thai` *(TH)* | **~500 ms chatbox / ~1.1 s first voice** |
| **Dedicated GPU · Japanese Specialist** | `Parakeet Q8` *(EU/RU)* / `Whisper Turbo Q8` *(Global)* | `Whisper Large-v3-Turbo (Q8_0)` *(Vulkan, Greedy)* | `PLaMo 3 Translate 2B` *(GPU)* | `AivisSpeech 1.3.1` *(DirectML GPU)*, `Supertonic 3` *(CPU)*, or `VOICEVOX` *(JA)* | **~420 ms chatbox / ~1.0–1.3 s first voice** |
| **Cloud AI + Local GPU S2T (Low VRAM / Best Tone)** | `Parakeet Q8` or `Whisper Turbo Q5` *(GPU)* | Shared with Mic | `OpenCode qwen3.8-flash` or `DashScope qwen-mt-flash` | `Supertonic 3` (`t=4, s=5`) | **~1.4 s chatbox / ~2.0 s first voice** |
| **Zero-VRAM / Max VRChat FPS (Pure CPU)** | `GigaAM-v4` *(RU+EN)* · `SenseVoiceSmall` *(CJK+EN)* · `Parakeet Q4_K` *(EU)* | `SenseVoiceSmall INT8` *(CJK+EN)* or `Parakeet Q4_K` *(EU)* | `PLaMo 3 0.8B` *(CPU, 588 ms)* or Cloud API | `Supertonic 3` (`t=2..4, s=4`) or Windows TTS | **~0.9–1.1 s chatbox / ~1.7 s first voice** |
