# Speech & Local Models

Open **Models** (`Ctrl+3`) to download the files VRC-RTT needs to hear voices (and optionally translate offline). Everything downloads with one click, and you can cancel or delete any model anytime.

---

## What Are These 4 Sections? (Plain-English Guide)

If you're not into AI terms, here's all you need to know:

| Section | What it actually does | Do I need it? |
| :--- | :--- | :--- |
| **1. Voice Activity Detection (VAD)** | Tells the app *"someone is talking right now"* vs. keyboard clicks or silence. | **Yes** (tiny, under 1 MB). |
| **2. Speech-to-Text (S2T)** | Turns spoken voices (your mic & VRChat) into written text on your PC. | **Yes** (pick 1–2 models). |
| **3. Local Translation Models (GGUF)** | Translates written text **offline** on your own PC without internet. | **Optional**  skip if you use Google Translate or an online API. |
| **4. Local Engine Runtime (`llama-server`)** | A helper program that lets your PC run Section 3 models or **Qwen3-ASR**. | **Only needed** if you use Section 3 or Qwen3-ASR. |

> **What do labels like `Q5_0`, `Q8_0`, and `FP16` mean?**
> They're compression levels (kind of like MP3 vs. FLAC for audio):
> - **`Q5_0` / `Q4_K_M`**: Smaller download, lighter on your graphics card, great for most gaming PCs.
> - **`Q8_0`**: Slightly larger and a bit sharper.
> - **`FP16`**: Uncompressed full sizebest accuracy, but needs more graphics memory (VRAM).

---

## 1. Voice Activity Detection (Required)

- **Silero VAD v6.2.0** (~0.8 MB).
- Download this first. Without it, the app has to guess speech from simple volume levels, which makes background noise or breathing much more likely to trigger accidental translations.

---

## 2. Speech-to-Text (S2T)

This is what hears your voice and VRChat players' voices. It runs **locally on your PC** (free, no internet needed).

- **My Mic vs. VRChat tabs**: You can use one all-around model for both, **or** assign a different specialist model to each side (for example, a Russian-tuned model for your mic and a Japanese or Chinese model for VRChat).
- **Recommended picks**:
  - Look for the **Recommended** badge or the "Recommended for ..." line right above the listthat's usually the best starting point for your language.
  - **Best for Russian, English & European languages**: `Parakeet TDT 0.6B v3 (Q8_0)` (fast Vulkan GPU, zero silence hallucinations) or `(Q4_K)` (blazing fast on pure CPU with 0 VRAM).
  - **Good all-rounders for Japanese & all 30 languages**: `Whisper Large-v3-Turbo (Q8_0)` or `(Q5_0)` — fast and works across all 30 languages.
  - **Language specialists**: Dedicated models for Russian, Japanese (`Kotoba-Whisper`), English, and German give even cleaner results for those languages.
  - **Older PC / laptop without a dedicated graphics card**: Pick `Whisper Small (Q5_1)` or `Whisper Base (Q5_1)`.
  - **`Qwen3-ASR (0.6B / 1.7B)`**: A newer multilingual voice recognizer that's especially accurate for Chinese, Korean, and Japanese. *(Requires downloading a `llama-server` runtime in Section 4.)*

---

## 3. Local Translation Models (GGUF) *(Optional)*

You only need this section if you want **100% offline translation** (with **Local Offline Translator** selected in the **Engines** tab).

- **Dedicated MT**: Models built specifically for translation (fast, small, stay on task—great defaults like `PLaMo 3 Translate 2B` for Japanese pairs or `HY-MT3 1.8B` for general pairs).
- **Chat**: General-purpose local AI models (like `Gemma 4 E2B`, `Tiny Aya Global`, or `Qwen3.5`) that also follow custom tone/style instructions.

---

## 4. Local Engine Runtime (`llama-server`) *(Optional)*

Only needed if you downloaded a **Local GGUF** translator (Section 3) or **Qwen3-ASR** (Section 2). Pick the one that matches your PC:

- **Vulkan**  Best default for almost every gaming PC (works on NVIDIA, AMD, and Intel GPUs).
- **CUDA 12.4**  Optional alternative specifically for NVIDIA cards.
- **CPU**  Use this if your PC doesn't have a dedicated graphics card (or if you want to keep 100% of your GPU free for VRChat).
