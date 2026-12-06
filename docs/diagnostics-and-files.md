# Diagnostics, Logs & File Locations

Open **Logs** (`Ctrl+5`) whenever you want to see how fast translations are running, check if VRChat OSC is connected, or troubleshoot an issue.

---

## What You'll See in the Logs Tab

- **Status Cards (Top Row)**:
  - **Speech Recognition**: How long voice-to-text took (in milliseconds`1000 ms = 1 second`, so `300 ms` is under a third of a second), plus your current RAM and graphics memory (VRAM) usage.
  - **Translation Latency**: How long the translator took, plus counts of successful translations, instant cache hits, and any errors.
  - **Voice Activity Gate**: How many sentences were heard from your mic vs. VRChat, and how many noisy/phantom phrases were filtered out.
  - **VRChat OSC**: Shows whether VRC-RTT is connected to VRChat's chatbox ports.
- **Pipeline Latency History**: A live graph showing how fast hearing (`ASR`), translating (`LLM`), and the combined total (`Total`) have been over recent sentences.
- **Interactive Test Bench**:
  - **Test `A -> B` / `B -> A`**: Runs a quick fake test sentence in either direction so you can verify your translator works without speaking or waiting for someone in VRChat.
  - **Send OSC Ping**: Sends a quick test message straight to your VRChat chatbox to confirm OSC is working.
  - **Copy Debug Bundle**: Copies a clean summary of your PC specs, settings, and recent logs (without your API keys) so you can easily paste it when asking for help.
- **Live Log**: Real-time log messages for spotting API key errors, missing models, or microphone issues.

---

## Where Your Files Are Stored

By default, VRC-RTT keeps your settings and downloaded models in Windows' standard user folders, so replacing `vrc-rtt.exe` with a newer version never wipes your setup:

| What | Default Location |
| :--- | :--- |
| General Settings | `%APPDATA%\VRC-RTT\settings.ini` |
| API Keys | Next to `vrc-rtt.exe`, current folder, or `%APPDATA%\VRC-RTT\.env` |
| Custom Glossary | `%APPDATA%\VRC-RTT\glossary.json` |
| Window / UI Layout | `%APPDATA%\VRC-RTT\ui.ini` |
| Log File | `%APPDATA%\VRC-RTT\logs\vrc-rtt.log` |
| Saved Chat Transcripts | `%APPDATA%\VRC-RTT\sessions\` |
| Downloaded Models & `llama-server` | `%LOCALAPPDATA%\VRC-RTT\models\` |

*(Tip: You can press **Win+R**, paste `%APPDATA%\VRC-RTT`, and hit Enteror just click **Open Config Folder** in Settings.)*

---

## Portable Mode

Prefer to keep everything in one self-contained folder (e.g., on another drive or a USB stick)?

1. Create an empty file named `portable.flag` (or `vrc-rtt.ini`) right next to `vrc-rtt.exe`.
2. Restart VRC-RTT.

All settings, `.env`, glossary, logs, sessions, and the `models\` folder will stay right next to `vrc-rtt.exe`.
