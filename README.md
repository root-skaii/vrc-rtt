# VRC-RTT

A lightweight, real-time voice translator for **VRChat** on Windows.

Speak normally into your microphone and VRC-RTT translates what you say into your friend's language and types it straight into the VRChat chatbox. At the same time, it listens **only** to VRChat (ignoring Discord, YouTube, or music) and translates what other players say back to you in a live feed or an optional floating overlay.

**30 languages supported** (with colored country flags and instant search): Russian, Japanese, English, Korean, Chinese (Simplified & Traditional), German, French, Spanish, Portuguese, Italian, Polish, Ukrainian, Turkish, Vietnamese, Thai, Indonesian, Filipino, Dutch, Swedish, Finnish, Norwegian, Danish, Czech, Hungarian, Romanian, Greek, Arabic, Hindi, and Hebrew.

---

## How It Works

Voice translation happens in two quick steps:

1. **Hearing your voice (Speech-to-Text):** Turns spoken audio into written text right on your own PC. Free, private, and works without any account.
2. **Translating the text (Translation Engine):** Translates that written text into the other language. You can use free **Google Translate** (no signup), a smarter **online AI translator** (better with slang and casual talk), or a **100% offline translator** running on your PC.

---

## Quick Setup

1. **Open `vrc-rtt.exe`** (Windows 10 or 11, 64-bit).
2. **Download the voice-recognition files**  open **Models** (`Ctrl+3`):
   - Click **Download** on **Silero VAD** (under 1 MB  tells the app when someone is actually speaking instead of room noise).
   - Under **Speech-to-Text**, click **Download** on the **Recommended** model for **My Mic** and (if different) **VRChat**.
   - *(You can skip sections 3 & 4 unless you want 100% offline translation without internet.)*
3. **Pick a translator**  open **Engines** (`Ctrl+2`):
   - **Fastest way to start:** Click **Use Google** under **Google Translate (Free)**  no account or setup needed.
   - **Want more natural phrasing?** Pick an online AI service (like Alibaba DashScope, OpenCode Go, Groq, or Gemini), paste your key, and click **Test** to check it works.
4. **Turn on OSC in VRChat:**
   - Inside VRChat, open Quick Menu (ESC) → top right button to expand for bigger settings → **Avatars → scroll down for OSC header → turn on OSC**.
   - VRC-RTT connects to VRChat automatically.

Now head to **Live** (`Ctrl+1`), click the country flags at the top to pick your languages, and start talking!

---

## Guides for Every Tab

Every feature is explained in plain English (with no engineering background needed):

- [**Live Console & Mini-HUD**](docs/live-and-hud.md)  Picking languages, tone styles, reviewing before sending, and using the floating overlay.
- [**Translation Engines & API Keys**](docs/engines.md)  Choosing between Google Translate, smarter online AI services, or offline translation.
- [**Speech & Local Models**](docs/models.md)  What VAD, Whisper, Parakeet, Qwen3-ASR, GGUF, and `llama-server` actually mean, and which ones to download.
- [**Local AI Benchmarks**](docs/benchmarks.md)  Measured latency, accuracy, hallucination, and translation-quality comparisons across local S2T and offline GGUF models.
- [**Audio, VRChat OSC, TTS & Glossary**](docs/audio-osc-settings.md)  Mic setup, Push-to-Talk, Echo Guard, keeping VRChat lag-free, optional voice readback, custom word lists, and blocking phantom text.
- [**Diagnostics, Logs & File Locations**](docs/diagnostics-and-files.md)  Checking speed, troubleshooting, finding saved files, and portable mode.

---

## Shortcuts

| Shortcut | Action |
| :--- | :--- |
| `Ctrl+M` | Mute / unmute your microphone |
| `Ctrl+L` | Mute / unmute listening to VRChat |
| `Ctrl+H` | Show / hide the floating Mini-HUD overlay |
| `Ctrl+Shift+H` | Lock / unlock Mini-HUD click-through (lets mouse clicks pass into your game) |
| `Ctrl+1` – `Ctrl+5` | Switch tabs (Live, Engines, Models, Settings, Logs) |

---

## Building from Source

Requires Windows 10/11 x64 and Visual Studio 2022 with C++ x64 tools (Vulkan SDK optional for GPU-accelerated Whisper; pass `-DVRCRTT_ENABLE_CUDA=ON` for an optional CUDA Whisper build).

```powershell
# Release build (optimized, ThinLTO)
cmd /c ".\build_vs.cmd release"

# Fast dev build (quicker rebuilds while editing)
cmd /c ".\build_vs.cmd dev"
```

The executable is built to `build\release\bin\vrc-rtt.exe` (or `build\dev\bin\vrc-rtt.exe`).

```powershell
# Run automated tests and UI checks
ctest --test-dir build\dev --output-on-failure
```

---

## Acknowledgments

Portions of this project's documentation and code were developed with assistance from Gemini (Google). Design decisions, architecture, and direction are the author's own.

---

## License

[MIT LICENSE](LICENSE)
