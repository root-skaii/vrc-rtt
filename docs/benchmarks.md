# Local AI Model Benchmarks

> **About This Benchmark**  
> This document summarizes empirical latency, accuracy, hallucination, and translation-quality evaluations of local Speech-to-Text (S2T) and offline Translation (GGUF) models supported by VRC-RTT. All measurements were executed directly through VRC-RTT's native inference pipelines-`whisper.cpp v1.9.6` (`whisper.dll` + `parakeet.dll`) and `llama.cpp` (`llama-server`)-to reflect real in-app behavior rather than synthetic framework microbenchmarks.
>
> **Reference Test Environment:** Mid-range 8 GB VRAM discrete GPU (NVIDIA RTX 4060, Vulkan backend) · 6-core / 12-thread desktop CPU (AMD Ryzen 5 5500, AVX2 SIMD) · 32 GB RAM · Windows 11 x64.  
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
| **`Parakeet TDT 0.6B v3 (Q8_0)`** *(GPU)* | Parakeet Vulkan | 8.0 s | **112 ms** | 193 ms | **4.2%** | N/A *(EU+RU)* | **Clean (no hallucination)** |
| **`Parakeet TDT 0.6B v3 (Q4_K)`** *(CPU)* | Parakeet CPU | **0.7 s** | 491 ms | **440 ms** | **5.2%** | N/A *(EU+RU)* | **Clean (no hallucination)** |
| `Parakeet TDT 0.6B v3 (Q8_0)` *(CPU)* | Parakeet CPU | **0.7 s** | 789 ms | 670 ms | **4.2%** | N/A *(EU+RU)* | **Clean (no hallucination)** |
| `Parakeet TDT 0.6B v3 (Q4_K)` *(GPU)* | Parakeet Vulkan | 4.3 s | 130 ms | 633 ms\* | 5.2% | N/A *(EU+RU)* | **Clean (no hallucination)** |
| **`Whisper Large-v3-Turbo (Q8_0)`** *(GPU, Greedy `beam=1`, Dynamic Ctx)* | Vulkan GPU | 1.4 s† | **172 ms** | **166 ms** | **6.2%** | **2.4%** | `Продолжение следует.` |
| `Whisper Large-v3-Turbo (Q8_0)` *(GPU, `beam=1`, Full 30 s Ctx)* | Vulkan GPU | 1.5 s | 254 ms | 344 ms | 5.2% | **1.6%** | `Продолжение следует.` |
| `Whisper Large-v3-Turbo (Q8_0)` *(GPU, `beam=2`, Dynamic Ctx)* | Vulkan GPU | 1.4 s | 224 ms | 238 ms | 32.3% | 2.4% | `Продолжение следует.` |
| `Whisper Large-v3-Turbo (Q8_0)` *(CPU, `beam=1`, Dynamic Ctx)* | CPU SIMD | 1.0 s | 4,121 ms | 4,367 ms | 13.5% | 2.4% | `Продолжение следует.` |
| `Whisper Turbo Russian (Q8_0)` *(GPU, `beam=2`)* | Vulkan GPU | 2.7 s | 198 ms | 220 ms | 21.9% | 1.6% | `Ха-ху-ху-у-м.` |
| **`Whisper Large-v3 Russian Podlodka (Q5_0)`** *(GPU, `beam=2`)* | Vulkan GPU | 18.7 s† | 490 ms | 517 ms | **4.2%** | **1.6%** | `Продолжение следует.` |
| `Kotoba-Whisper v2.0 (Q5_0)` *(GPU, `beam=1`)* | Vulkan GPU | 1.8 s | 152 ms | 141 ms | N/A *(JA)* | 77.2% | `ごめん` |
| `Qwen3-ASR 0.6B (Q8_0)` *(GPU)* | Qwen3-ASR GPU | 3.8 s | 272 ms | 273 ms | 9.4% | 6.4% | `Вот.` |
| `Qwen3-ASR 0.6B (Q8_0)` *(CPU)* | Qwen3-ASR CPU | 1.3 s | 1,330 ms | 1,300 ms | 10.4% | 6.4% | `Вот.` |
| **`Qwen3-ASR 1.7B (Q8_0)`** *(GPU)* | Qwen3-ASR GPU | 6.4 s | 471 ms | 458 ms | 8.3% | 4.8% | `Нет.` |
| `Gemma 4 E2B` Native Audio *(GPU + CPU mmproj)* | Gemma 4 Vulkan | 3.3 s | 1,041 ms | 2,949 ms\* | 7.3% | 6.0% | `Здравствуйте.` |

*\*Includes a one-time first-clip Vulkan shader compilation spike; steady-state latency is captured by the Median column. †First cold Vulkan shader cache build.*

### Key S2T Observations
1. **Parakeet TDT 0.6B v3 leads on Russian, English, and European languages:**
   - **Zero silence hallucinations:** The only tested architecture that returned clean empty output on the `2.5 s` room-noise trap across all quantizations and backends.
   - **High Vulkan speed:** `112 ms` median (`152 ms` on long Russian poetry, `110 ms` on noisy English VRChat slang, `59 ms` on German) with `4.2%` EU+RU error rate.
   - **Viable zero-VRAM CPU mode:** `Parakeet TDT 0.6B v3 (Q4_K)` averaged `440 ms` on CPU alone-nearly **10× faster than Whisper Turbo on CPU** (`4,367 ms`) and **3× faster than Qwen3-ASR 0.6B on CPU** (`1,300 ms`).
   - **Backend pairing:** `Q8_0` is faster on Vulkan GPU (`112 ms` median), while `Q4_K` is faster on CPU (`440 ms` avg).
   - **Language scope:** Supports 25 European languages plus Russian and Ukrainian; Japanese, Chinese, Korean, and non-European languages should use Whisper Large-v3-Turbo or Qwen3-ASR.
2. **Greedy decoding (`beam=1`) is strictly better for 4-layer Whisper Turbo:**
   - Under `beam=2`, 4-layer distilled Turbo decoders exhibited phrase-duplication loops on short utterances (`"Да, погнали!"` → `"Да, да, погнали. Да, погнали."`) and trailing hallucinations on Korean, raising EU+RU error rate from `6.2%` to `32.3%`. Full 32-layer models (`Whisper Large-v3`, `Podlodka`) handled `beam=2` without duplication (`4.2%` error). VRC-RTT automatically clamps Turbo and Kotoba decoders to Greedy (`beam=1`).
3. **Dynamic Audio Context (`dynamic_audio_ctx`) halves Whisper latency:**
   - Trimming Whisper's fixed 30-second encoder window to utterance-length buckets cut average GPU latency from `344 ms` to `166 ms` with minimal accuracy trade-off (`6.2%` vs. `5.2%`).
4. **Japanese recognition reliability:**
   - `Kotoba-Whisper v2.0 (Q5_0)` occasionally looped trailing clauses on casual speech. `Whisper Large-v3-Turbo (Q8_0)` (`2.4%` JA error, `172 ms`) and `Qwen3-ASR 1.7B` (`4.8%` JA error) produced clean, non-repeating transcripts.
5. **Single-pass Audio-LLM speech translation (`Gemma 4 E2B`):**
   - Direct audio-to-translation (without a separate text translator) completed in `~960–970 ms` per utterance with natural phrasing, though dedicated S2T + dedicated MT remains faster (`~420–550 ms` combined) and enforces user glossary entries strictly.

---

## 2. Offline Translation (GGUF) Evaluation

### Methodology & Text Suite (14 Cases + 5 Glossary Terms)
Each local translation model was evaluated through `llama-server` across 14 conversational VRChat sentences spanning **RU↔JA**, **EN↔JA**, **RU→EN**, **ZH→EN**, **KO→EN**, **DE→EN** (gaming slang `laggt`), **TH→EN**, and **VI→EN**, testing tone presets (`casual`, `polite`, `easy_ja`, `match`), short interjections, and glossary adherence (`фуллтрек → フルトラ / FBT`, `осато ↔ お砂糖`, `инстанс → インスタンス`).

### Results Summary

| Model & Configuration | File Size | Load | Avg | p50 | p95 | Glossary | Key Characteristics |
| :--- | ---: | ---: | ---: | ---: | ---: | :---: | :--- |
| **`PLaMo 3 Translate 0.8B (Q4_K_M)`** *(GPU)* | 547 MB | 4.6 s | **124 ms** | **106 ms** | **272 ms** | **3/3** | Lowest GPU latency; strong EN/RU↔JA baseline. |
| **`PLaMo 3 Translate 0.8B (Q4_K_M)`** *(CPU)* | 547 MB | 2.2 s | **666 ms** | **588 ms** | 1,371 ms | **3/3** | **Fastest sub-second 0-VRAM CPU translator.** |
| **`PLaMo 3 Translate 2B (Q4_K_M)`** *(GPU)* | 1.68 GB | 7.2 s | **308 ms** | **258 ms** | 681 ms | **3/3** | **Top Japanese nuance & strong 53-language dedicated MT** (also handled Thai & Vietnamese cleanly). |
| `PLaMo 3 Translate 2B (Q4_K_M)` *(CPU)* | 1.68 GB | 2.5 s | 1,931 ms | 1,657 ms | 4,134 ms | **3/3** | High quality on CPU at ~1.9 s latency. |
| **`HY-MT3 1.8B (Q4_K_M)`** *(GPU, Low-Lag)* | 1.26 GB | 2.8 s | **323 ms** | 340 ms | **505 ms** | **3/3** | **30% faster than HY-MT1.5**, covers 102 languages, preserves gaming terms (`AFK`, `BOOTH`, `ポータル`). |
| `HY-MT3 1.8B (Q4_K_M)` *(CPU)* | 1.26 GB | 1.3 s | 2,120 ms | 2,022 ms | 3,466 ms | **3/3** | Reliable 0-VRAM fallback. |
| `HY-MT1.5 1.8B (Q4_K_M)` *(GPU, `lowlag=0`)* | 1.06 GB | 1.7 s | 310 ms | 376 ms | 468 ms | **3/3** | Disabling micro-batching cuts latency ~32% vs. `lowlag=1`. |
| `HY-MT1.5 1.8B (Q4_K_M)` *(GPU, `lowlag=1`)* | 1.06 GB | 4.0 s | 457 ms | 379 ms | 2,262 ms | **3/3** | Superseded by `HY-MT3 1.8B`. |
| `HY-MT1.5 1.8B (Q4_K_M)` *(CPU)* | 1.06 GB | 1.1 s | 2,083 ms | 2,368 ms | 3,038 ms | **3/3** | - |
| **`Gemma 4 E2B IT (Q4_0)`** *(GPU)* | 2.65 GB | 10.3 s | 1,091 ms\* | **353 ms** | 10.5 s\* | 1–2/3 | **Most natural conversational tone & gaming slang** (`laggt`, Vietnamese, Japanese keigo & casual speech). |
| `Gemma 4 E2B IT (Q4_0)` *(CPU)* | 2.65 GB | 1.7 s | 2,065 ms | 2,174 ms | 2,748 ms | 2/3 | Matches 1.8B CPU speed despite larger footprint. |
| **`Tiny Aya Global 3.35B (Q4_K_M)`** *(GPU)* | 2.00 GB | 4.3 s | 485 ms | 460 ms | 971 ms | 2/3 | Strong across 70+ languages (handled German `laggt`, Thai, Vietnamese well); softer glossary adherence. |
| `Tiny Aya Global 3.35B (Q4_K_M)` *(CPU)* | 2.00 GB | 2.0 s | 3,295 ms | 3,594 ms | 4,317 ms | 1/3 | Best used with GPU offload. |
| `LFM2-350M-ENJP-MT (Q8_0)` *(Excluded)* | 362 MB | 1.6 s | 280 ms | 118 ms | 894 ms | 0/3 | Excluded from catalog: hallucinated on EN↔JA slang and trailed `PLaMo 3 0.8B` in both speed and accuracy. |

*\*Single first-request Vulkan compile spike (`10.5 s`); subsequent utterances averaged `353 ms` (`271–476 ms`).*

### Key Translation Observations
- **Dedicated MT vs. General Chat Models:** Dedicated translation models (`PLaMo 3 Translate`, `HY-MT3 1.8B`) achieved **100% (3/3) glossary compliance** and stayed strictly on task with zero chatter. General chat models (`Gemma 4 E2B`, `Tiny Aya Global`) outperformed dedicated MT on colloquial European gaming slang (such as German `hier laggt es total` → `"it's totally lagging here"`) and conversational tone adaptation, at the cost of softer glossary enforcement.
- **HY-MT3 vs. HY-MT1.5:** `HY-MT3 1.8B` reduced p95 latency from `2,262 ms` to `505 ms`, expanded coverage from 33 to 102 languages, and preserved VRChat/gaming terminology (`AFK`, `BOOTH`, `ポータル`, `インスタンス`, `キャリブレーション`) that `HY-MT1.5` frequently dropped or mistranslated.
- **Performance Profile Trade-Off:** Enabling `low_lag_microbatch` (default in Balanced / Low-Lag profiles) protects VRChat frame pacing at a ~30% local LLM latency cost (`457 ms` vs. `310 ms` on `HY-MT1.5`).

---

## 3. Recommended Local Presets by Hardware Tier

| Target Profile | Mic S2T | VRChat Peer S2T | Translator | Typical End-to-End |
| :--- | :--- | :--- | :--- | :--- |
| **Dedicated GPU (6+ GB VRAM) - EU/RU ↔ JA** | `Parakeet TDT 0.6B v3 (Q8_0)` *(Vulkan)* | `Whisper Large-v3-Turbo (Q8_0)` *(Vulkan, Greedy)* | `PLaMo 3 Translate 2B` *(or `Gemma 4 E2B` for slang/tone)* | **~420–520 ms** |
| **Zero-VRAM / Max VRChat FPS (Pure CPU)** | `Parakeet TDT 0.6B v3 (Q4_K)` *(CPU)* | `Parakeet Q4_K` *(EU/RU)* or `Whisper Small` *(CJK)* | `PLaMo 3 Translate 0.8B` *(CPU)* or Cloud API | **~1.1 s offline / ~0.7 s hybrid** |
| **General 30-Language Offline (GPU)** | `Whisper Large-v3-Turbo (Q8_0)` *(Vulkan, Greedy)* | Shared with Mic | `HY-MT3 1.8B (Q4_K_M)` *(strict glossary)* or `Gemma 4 E2B` | **~500–550 ms** |
