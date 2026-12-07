# Audio, VRChat OSC, TTS & Glossary

Open **Settings** (`Ctrl+4`) to fine-tune your mic, VRChat audio, performance, chatbox behavior, optional voice readback, and custom word lists. There are three sub-tabs at the top: **Audio & VRChat**, **Translation & OSC**, and **Glossary & Filter**.

---

## 1. Audio & VRChat

### Your Microphone
- **Microphone Input Device**: Choose your headset or desk mic (or leave on System Default). Click **Refresh Devices** if you plugged your mic in after opening the app.
- **How your mic triggers**:
  - **Voice Auto (VAD)**: Listens automatically whenever you speak.
  - **Push-to-Talk**: Only listens while you hold down your chosen key (works even while you're inside VRChat).
  - **Push-to-Mute**: Always listens, except while holding your chosen key.
- **Auto-pause when muted in VRChat**: When you mute your mic inside VRChat, VRC-RTT notices automatically and pauses translating your mic until you unmute.
- **Live Mic Level & VAD Sensitivity**: Talk normally and watch the moving bar. Place the **VAD threshold** just above your quiet room/keyboard level so background noises don't trigger it, while your normal voice easily opens the gate.
- **Noise Suppression & Pause Timing**:
  - **Noise Suppression**: Cleans up fan hum or static before speech recognition.
  - **Min Silence (ms)**: How long a pause (in milliseconds; 400–600 ms is about half a second) ends a sentence. Raise it slightly if your sentences get cut in half when you pause to think.

### Direct VRChat Audio Capture
- **Strict `VRChat.exe` Audio Isolation** *(Windows 10 20348+ / Windows 11)*: Captures sound **only** from VRChat. Discord calls, YouTube videos, and Spotify won't leak into your translator.
- **Speaker Fallback**: Kept off by default so isolation stays strict. Only turn this on if your Windows version doesn't support per-app capture or you intentionally want to translate other apps too.
- **Echo Guard**: If you play with speakers instead of headphones, VRChat voices can bounce into your mic and get translated back. Echo Guard automatically raises your mic threshold while VRChat audio is playing, while still letting you speak over it clearly. *(Note: Outgoing TTS routed to a Virtual Audio Cable automatically bypasses Mic Echo Guard so your mic stays responsive.)*
- **Auto-Detect Incoming Language**: Automatically detects what language someone in VRChat is speaking and skips translating people who are already speaking your own language.

### Performance & VRChat Low-Lag Optimization
VRChat can be heavy on your CPU and graphics card, so these options keep VRC-RTT out of its way:
- **Performance Profile**: 1-click presets (**Balanced**, **VRChat Low-Lag**, or **Max Speed**).
- **GPU & CPU Controls**:
  - Pick which graphics card runs Whisper or offline translation (handy if you have both a main GPU and an integrated GPU).
  - **Low-Priority AI Workers**: Runs speech/translation at below-normal CPU priority so Windows automatically gives VRChat's main thread priority on whichever core it's using.
  - **Leave 1 CPU Core Free**: Keeps AI workers off Core 0 (on 6+ thread CPUs) so Windows audio/system interrupts always have a free core even during heavy AI bursts.
  - **Auto-unload Idle Local LLM**: Automatically frees your graphics memory (VRAM) if you haven't used the offline translator for a few minutes.
- **Speech Speed vs. Accuracy**:
  - **Dynamic Audio Context** *(ON by default)*: Trims empty 30-second audio padding to utterance-length buckets-cuts Whisper GPU latency by ~40% (`258 ms` → `155 ms`) with virtually no quality loss.
  - **Beam Size (1–3)**: `1` = fastest (automatically enforced on 4-layer Whisper Turbo decoders to prevent looping), `2` = best balance for full 32-layer Large-v3 models, `3` = slightly more accurate on tricky sentences.
  - **Rolling Context**: Remembers your last few words so follow-up sentences stay consistent.
  - **Pause Live Partials in VRChat**: Skips in-progress preview updates while VRChat is running to save CPU/GPU.

---

## 2. Translation & OSC

### Translation & VRChat Chatbox
- **OSC & OSCQuery**: OSC is VRChat's built-in way for apps to type into your floating chatbox. **OSCQuery** finds VRChat automatically so you don't need to configure port numbers (`9000` / `9001` are used automatically as fallback).
- **Typing Indicator**: Shows the little `...` bubble above your avatar while you're speaking so friends know a message is coming.
- **Auto-clear Chatbox**: Optionally clears your avatar's chatbox after a set number of seconds of silence.
- **Long Messages**: VRChat caps chatbox messages at 144 characters; VRC-RTT automatically splits long sentences cleanly and spaces them out so nothing gets dropped.
- **Back-check / Romanization**: Shows a reading or quick sanity-check under your outgoing translations. During streaming translation, VRChat OSC chatbox and TTS fire immediately as soon as line 1 (`T:`) finishes, so back-check adds **zero extra wait** before your message is sent or spoken.
- **Translation Cache**: Remembers repeated short phrases (like "Thanks!" or "Wait a sec") so they translate in 0 ms next time.
- **Context Turns**: Sends the last few lines of chat to AI translators so pronouns and replies make sense in context.
- **Speaker Gender & Custom Prompt**: Optional gender hint for languages where phrasing changes by speaker gender, plus an advanced option to write your own translation instructions.

### Voice Readback / TTS (Optional)
Want translations read aloud into your headphones or routed to another voice app or game through a virtual mic cable? Toggle between **Auto (Simple)** and **Custom (Advanced)** right inside **Settings -> Translation & OSC**:
- **Auto (Simple)** *(Recommended for new users)*: Pick your direction (**Incoming**, **Outgoing**, or **Both**) and click **Auto-Setup Voice** to install the full Sherpa-ONNX CPU runtime + language-matched neural voice pack (`Supertonic 3` for 25+ languages, `Piper XiaoYa FP32` for Mandarin Chinese) with zero GPU VRAM usage. Automatically detects Virtual Audio Cables for **Outgoing** speech.
- **Custom (Advanced)** *(Per-pair configurable)*:
  - **Off**: Text only (default).
  - **Windows**: Built-in Windows OneCore / Natural & SAPI5 voices for languages with an installed Windows Speech pack.
  - **VOICEVOX**: Connects to local VOICEVOX (`http://127.0.0.1:50021`) with optional managed auto-launch sidecar.
  - **OpenAI**: Connects to any OpenAI `/v1/audio/speech` server (Kokoro-FastAPI, Qwen3-TTS, Irodori-TTS, OpenAI) with optional managed auto-launch & idle VRAM unload sidecar.
  - **Sherpa**: In-process CPU neural TTS with streaming sentence playback, decoupled audio thread, model selector (`Supertonic 3`, `Kokoro v1.1 FP32`, `Piper XiaoYa / Chaowen FP32`, `Meta MMS Thai`, `VITS Bronya`), speaker picker, and thread/denoise-step/silence controls (defaults to **4 threads** and **5 flow steps**; keep S2T on GPU when using Local TTS to avoid CPU contention).
- **Turn-Taking & Mic Passthrough**: Optionally waits for peer silence before speaking outgoing TTS, and provides a 1-click **TTS: On / Off** Mic Passthrough toggle in the **Live** footer (plus an optional global hotkey).

### Desktop Mini-HUD & Window
- Pin or reset your **Quick Language Presets** shown on the Live top bar.
- Adjust **UI Scale (%)** and **Mini-HUD Opacity**.
- **Export Session (Markdown)** copies your conversation transcript; **Open Config Folder** opens where your settings live.

---

## 3. Glossary & Filter

- **Custom Glossary**: Voice recognition and translators often mangle friend nicknames, avatar names, or VRChat slang (like *fullbody*, *relog*, *world*). Add them here so VRC-RTT always recognizes and translates them the way you want.
- **Hallucination Filter Blocklist**: During silence, music, or distant noise, voice-recognition AI can occasionally invent random phantom text (like *"Thanks for watching!"* or *"Subtitles by..."*). Add any recurring phantom phrase here and VRC-RTT will quietly discard it before it ever reaches VRChat.
