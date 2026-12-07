# Translation Engines & API Keys

Open **Engines** (`Ctrl+2`) to choose *what* translates your text from one language to another.

> **New to this?**
> - **Translation Engine** = the service (or offline AI) that turns text in one language into another language.
> - **API Key** = a private password/token you copy from an online AI website so VRC-RTT is allowed to use your account to translate sentences. You **don't** need one if you use **Google Translate (Free)** or **Local Offline Translator**.

---

## Which One Should I Pick?

- **Just want it working right now with zero signup?** → Pick **Google Translate (Free)**.
- **Want much more natural, human-sounding VRChat conversations (slang, tone, context)?** → Pick an online AI service like **Alibaba DashScope**, **OpenCode Go**, or a **Custom** service (Groq, Gemini, OpenRouter). Online AI translators use **zero graphics card memory (VRAM)** on your PC, so they never slow down VRChat.
- **Want 100% offline with no internet or accounts?** → Pick **Local Offline Translator** (runs on your own PC using a downloaded model from the **Models** tab).

---

## The 6 Engine Options

1. **Google Translate (Free · Zero Setup)**
   - Click **Use Google** and you're done-no account, no API key, no graphics memory used.
   - Fast and reliable, though it can sound a little robotic with casual slang compared to AI translators.

2. **Alibaba DashScope (Official Qwen API)**
   - Connects to Alibaba's Qwen translation models (`qwen-mt-flash`, etc.) and chat models (`qwen-flash`, etc.).
   - Very fast and especially strong for Japanese, Chinese, Korean, Russian, and English.
   - **Region**: Pick `intl` (Singapore - usually includes free starter tokens for new accounts) or `cn` (Beijing).

3. **OpenCode Go**
   - Cloud AI service (uses no local GPU memory) with built-in model presets you can pick with one click.
   - **Recommended model:** `qwen3.8-flash` (default - `~1.3 s` early `T:` latency, 100% glossary adherence, **3× faster** than `deepseek-v4.1-flash` which averages `4.7 s`). `claude-haiku-5-5` is also available for ultra-fast European/English pairs.

4. **Local Offline Translator (GGUF via `llama-server`)**
   - Translates completely on your own PC-works even without internet and has no per-message cost.
   - Pre-warms in the background on startup and uses dual unified-KV slots so outgoing and incoming prompts stay warm simultaneously.
   - Requires downloading a translation model + `llama-server` runtime in the **Models** tab (`Ctrl+3`).
   - *Tip:* If VRChat is already maxing out your graphics card, turn **off** "Run Local Translator on GPU" (or lower the GPU layers slider) so it uses normal RAM/CPU instead.

5. **Custom OpenAI-Compatible Endpoint**
   - Connects to almost any other AI provider or local tool.
   - Includes 1-click fill-in templates for **Cerebras** (ultra-low-latency 2,000+ tok/s), **Groq**, **Gemini**, **NVIDIA NIM**, **OpenRouter**, **Ollama**, and **LM Studio**-just pick a template and paste your key.

6. **DeepL API (Free / Pro · Dedicated MT)**
   - Official DeepL REST API v2 with native formality control (`casual` / `polite`) and zero local GPU usage.
   - Automatically selects the Free endpoint (`api-free.deepl.com`, 500k free chars/month) when your key ends with `:fx`, or Pro (`api.deepl.com`) otherwise.

---

## Backup Translator & Live Testing

At the top of the **Engines** tab:

- **Primary Translation Provider**: The translator VRC-RTT always tries first.
- **Automatic Fallback**: Your safety net. If your main translator is slow, offline, or runs out of quota, VRC-RTT automatically falls back to **Google Translate (Free)** or **Local Offline** so your conversation doesn't stop.
- **Test Active / Test**: Type any short sentence and click **Test** to see the translated result and speed (in milliseconds) right awayit will **not** send anything to VRChat.

---

## Where Your Keys Are Saved (`.env`)

When you save API keys in the **Engines** tab, VRC-RTT stores them in a separate `.env` file instead of `settings.ini`, so you can safely share your settings without accidentally sharing private keys. You can also edit `.env` in Notepad using [`.env.example`](../.env.example) as a guide.

VRC-RTT checks for `.env` in this order:
1. Next to `vrc-rtt.exe`
2. Current working folder
3. Your config folder (`%APPDATA%\VRC-RTT\.env`, or next to the `.exe` in [portable mode](diagnostics-and-files.md#portable-mode))
