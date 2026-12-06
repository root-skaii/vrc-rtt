#include "audio/tts_engine.hpp"

#include "core/http_client.hpp"
#include "core/json.hpp"
#include "core/log.hpp"
#include "core/text.hpp"
#include "translate/google_translator.hpp"

#include <windows.h>
#include <mmsystem.h>
#include <objbase.h>
#include <sapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>

namespace vrctt::audio {

namespace {

std::int64_t steady_ms_now() noexcept
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::uint16_t rd_u16_le(std::span<const std::uint8_t> b, std::size_t off) noexcept
{
    if (off + 2 > b.size()) { return 0; }
    return static_cast<std::uint16_t>(b[off] | (static_cast<std::uint16_t>(b[off + 1]) << 8));
}

std::uint32_t rd_u32_le(std::span<const std::uint8_t> b, std::size_t off) noexcept
{
    if (off + 4 > b.size()) { return 0; }
    return static_cast<std::uint32_t>(b[off]) |
           (static_cast<std::uint32_t>(b[off + 1]) << 8) |
           (static_cast<std::uint32_t>(b[off + 2]) << 16) |
           (static_cast<std::uint32_t>(b[off + 3]) << 24);
}

std::string_view lang_to_lcid_hex(std::string_view lang) noexcept
{
    if (lang == "en") { return "409"; }
    if (lang == "ja") { return "411"; }
    if (lang == "ru") { return "419"; }
    if (lang == "ko") { return "412"; }
    if (lang == "zh") { return "804"; }
    if (lang == "de") { return "407"; }
    if (lang == "fr") { return "40C"; }
    if (lang == "es") { return "C0A"; }
    if (lang == "uk") { return "422"; }
    if (lang == "pl") { return "415"; }
    return "";
}

bool iequals_ascii(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size()) { return false; }
    for (std::size_t i = 0; i < a.size(); ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') { ca = static_cast<char>(ca - 'A' + 'a'); }
        if (cb >= 'A' && cb <= 'Z') { cb = static_cast<char>(cb - 'A' + 'a'); }
        if (ca != cb) { return false; }
    }
    return true;
}

bool lcid_matches(std::string_view voice_langs, std::string_view want_hex) noexcept
{
    if (want_hex.empty() || voice_langs.empty()) { return false; }
    std::size_t i = 0;
    while (i < voice_langs.size()) {
        std::size_t sep = voice_langs.find(';', i);
        if (sep == std::string_view::npos) { sep = voice_langs.size(); }
        std::string_view tok = core::text::trim(voice_langs.substr(i, sep - i));
        while (tok.size() > 1 && tok.front() == '0') { tok.remove_prefix(1); }
        if (iequals_ascii(tok, want_hex)) { return true; }
        // Accept any Spanish (40A / C0A) or English (409 / 809) or Chinese (804 / 404) sub-locale
        if (want_hex == "C0A" && iequals_ascii(tok, "40A")) { return true; }
        if (want_hex == "409" && iequals_ascii(tok, "809")) { return true; }
        if (want_hex == "804" && iequals_ascii(tok, "404")) { return true; }
        i = sep + 1;
    }
    return false;
}

void enumerate_category_voices(const wchar_t* category_id, bool is_onecore, std::vector<TtsVoiceInfo>& out)
{
    ISpObjectTokenCategory* cat = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_SpObjectTokenCategory, nullptr, CLSCTX_ALL,
                                  IID_ISpObjectTokenCategory, reinterpret_cast<void**>(&cat))) || !cat) {
        return;
    }
    if (SUCCEEDED(cat->SetId(category_id, FALSE))) {
        IEnumSpObjectTokens* en = nullptr;
        if (SUCCEEDED(cat->EnumTokens(nullptr, nullptr, &en)) && en) {
            ULONG count = 0;
            (void)en->GetCount(&count);
            for (ULONG i = 0; i < count; ++i) {
                ISpObjectToken* tok = nullptr;
                if (FAILED(en->Item(i, &tok)) || !tok) { continue; }

                TtsVoiceInfo info{};
                info.is_onecore = is_onecore;

                LPWSTR id_w = nullptr;
                if (SUCCEEDED(tok->GetId(&id_w)) && id_w) {
                    info.id = core::text::narrow(id_w);
                    ::CoTaskMemFree(id_w);
                }

                LPWSTR name_w = nullptr;
                if (SUCCEEDED(tok->GetStringValue(nullptr, &name_w)) && name_w) {
                    info.name = core::text::narrow(name_w);
                    ::CoTaskMemFree(name_w);
                }

                ISpDataKey* attrs = nullptr;
                if (SUCCEEDED(tok->OpenKey(L"Attributes", &attrs)) && attrs) {
                    LPWSTR lang_w = nullptr;
                    if (SUCCEEDED(attrs->GetStringValue(L"Language", &lang_w)) && lang_w) {
                        info.lang_hex = core::text::narrow(lang_w);
                        ::CoTaskMemFree(lang_w);
                    }
                    if (info.name.empty()) {
                        LPWSTR aname_w = nullptr;
                        if (SUCCEEDED(attrs->GetStringValue(L"Name", &aname_w)) && aname_w) {
                            info.name = core::text::narrow(aname_w);
                            ::CoTaskMemFree(aname_w);
                        }
                    }
                    attrs->Release();
                }

                tok->Release();
                if (!info.id.empty() && !info.name.empty()) {
                    bool dup = false;
                    for (const auto& prev : out) {
                        if (prev.name == info.name) {
                            dup = true;
                            break;
                        }
                    }
                    if (!dup) { out.push_back(std::move(info)); }
                }
            }
            en->Release();
        }
    }
    cat->Release();
}

UINT resolve_waveout_device_id(std::string_view device_name) noexcept
{
    if (device_name.empty()) { return WAVE_MAPPER; }
    const UINT n = ::waveOutGetNumDevs();
    for (UINT i = 0; i < n; ++i) {
        WAVEOUTCAPSW caps{};
        if (::waveOutGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            const std::string name = core::text::narrow(caps.szPname);
            if (name == device_name || name.find(device_name) != std::string::npos ||
                device_name.find(name) != std::string::npos) {
                return i;
            }
        }
    }
    return WAVE_MAPPER;
}

std::string strip_trailing_slash(std::string_view s)
{
    std::string out{core::text::trim(s)};
    while (!out.empty() && out.back() == '/') { out.pop_back(); }
    return out;
}

} // namespace

bool parse_wav_pcm(std::span<const std::uint8_t> wav, WavPcm& out)
{
    out = WavPcm{};
    if (wav.size() < 44) { return false; }
    if (std::memcmp(wav.data(), "RIFF", 4) != 0 || std::memcmp(wav.data() + 8, "WAVE", 4) != 0) {
        return false;
    }

    std::uint16_t audio_fmt   = 0;
    bool          have_fmt    = false;
    bool          have_data   = false;
    std::size_t   data_offset = 0;
    std::size_t   data_size   = 0;

    std::size_t off = 12;
    while (off + 8 <= wav.size()) {
        const std::uint32_t chunk_sz = rd_u32_le(wav, off + 4);
        const std::size_t   body_off = off + 8;
        const std::size_t   avail    = (body_off <= wav.size()) ? (wav.size() - body_off) : 0;
        const std::size_t   eff_sz   = std::min<std::size_t>(chunk_sz, avail);

        if (std::memcmp(wav.data() + off, "fmt ", 4) == 0 && eff_sz >= 16) {
            audio_fmt           = rd_u16_le(wav, body_off);
            out.channels        = rd_u16_le(wav, body_off + 2);
            out.sample_rate     = rd_u32_le(wav, body_off + 4);
            out.bits_per_sample = rd_u16_le(wav, body_off + 14);
            have_fmt            = true;
        } else if (std::memcmp(wav.data() + off, "data", 4) == 0) {
            data_offset = body_off;
            // Handle streamed WAVs where chunk_sz is 0xFFFFFFFF or 0
            data_size   = (chunk_sz == 0 || chunk_sz == 0xFFFFFFFFu || chunk_sz > avail) ? avail : eff_sz;
            have_data   = true;
            break;
        }

        const std::size_t padded = static_cast<std::size_t>(chunk_sz) + (chunk_sz & 1u);
        if (padded > wav.size() - body_off) { break; }
        off = body_off + padded;
    }

    if (!have_fmt || !have_data || out.channels == 0 || out.channels > 2 || out.sample_rate < 8000 ||
        out.sample_rate > 192000) {
        return false;
    }

    if (audio_fmt == 1 && out.bits_per_sample == 16) {
        const std::size_t n_samp = data_size / 2;
        out.samples.resize(n_samp);
        std::memcpy(out.samples.data(), wav.data() + data_offset, n_samp * 2);
        return !out.samples.empty();
    }
    if (audio_fmt == 3 && out.bits_per_sample == 32) {
        const std::size_t n_samp = data_size / 4;
        out.samples.resize(n_samp);
        for (std::size_t i = 0; i < n_samp; ++i) {
            float f = 0.0f;
            std::memcpy(&f, wav.data() + data_offset + i * 4, 4);
            f = std::clamp(std::isfinite(f) ? f : 0.0f, -1.0f, 1.0f);
            out.samples[i] = static_cast<std::int16_t>(std::lround(f * 32767.0f));
        }
        out.bits_per_sample = 16;
        return !out.samples.empty();
    }
    return false;
}

std::string build_openai_tts_payload(std::string_view model,
                                     std::string_view voice,
                                     std::string_view text,
                                     float            speed)
{
    core::Json root = core::Json::object();
    root.set("model", std::string{model.empty() ? "kokoro" : model});
    root.set("input", std::string{text});
    root.set("voice", std::string{voice.empty() ? "af_heart" : voice});
    root.set("response_format", "wav");
    root.set("speed", static_cast<double>(std::clamp(speed, 0.5f, 2.0f)));
    return root.dump();
}

std::string build_voicevox_query_url(std::string_view base_url,
                                     std::string_view text,
                                     std::string_view speaker_id)
{
    const std::string base = strip_trailing_slash(base_url.empty() ? "http://127.0.0.1:50021" : base_url);
    const std::string spk  = speaker_id.empty() ? "3" : std::string{speaker_id};
    return std::format("{}/audio_query?text={}&speaker={}",
                       base, translate::url_encode_utf8(text), translate::url_encode_utf8(spk));
}

std::string build_voicevox_synth_url(std::string_view base_url, std::string_view speaker_id)
{
    const std::string base = strip_trailing_slash(base_url.empty() ? "http://127.0.0.1:50021" : base_url);
    const std::string spk  = speaker_id.empty() ? "3" : std::string{speaker_id};
    return std::format("{}/synthesis?speaker={}", base, translate::url_encode_utf8(spk));
}

std::vector<TtsVoiceInfo> enumerate_windows_tts_voices()
{
    std::vector<TtsVoiceInfo> out;
    const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool    co_uninit = SUCCEEDED(hr);

    // Prefer modern Windows OneCore / Natural voices first, then classic SAPI5 voices
    enumerate_category_voices(L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Speech_OneCore\\Voices", true, out);
    enumerate_category_voices(SPCAT_VOICES, false, out);

    if (co_uninit) { ::CoUninitialize(); }
    return out;
}

std::vector<std::string> enumerate_tts_output_devices()
{
    std::vector<std::string> out;
    out.emplace_back("System Default Audio Output");
    const UINT n = ::waveOutGetNumDevs();
    for (UINT i = 0; i < n; ++i) {
        WAVEOUTCAPSW caps{};
        if (::waveOutGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            std::string name = core::text::narrow(caps.szPname);
            if (!name.empty()) { out.push_back(std::move(name)); }
        }
    }
    return out;
}

TtsEngine::~TtsEngine()
{
    stop();
}

void TtsEngine::start()
{
    if (thread_.joinable()) { return; }
    stop_req_.store(false, std::memory_order_release);
    cancel_cur_.store(false, std::memory_order_release);
    thread_ = std::jthread{[this] { worker_loop(); }};
}

void TtsEngine::stop()
{
    stop_req_.store(true, std::memory_order_release);
    cancel_cur_.store(true, std::memory_order_release);
    {
        const std::lock_guard lock{mu_};
        queue_.clear();
    }
    cv_.notify_all();
    if (thread_.joinable()) { thread_.join(); }
    speaking_.store(false, std::memory_order_release);
}

void TtsEngine::configure(TtsConfig cfg)
{
    const std::lock_guard lock{mu_};
    cfg_ = std::move(cfg);
}

void TtsEngine::speak(std::string text, std::string lang_code)
{
    const std::string_view tr = core::text::trim(text);
    if (tr.empty()) { return; }
    {
        const std::lock_guard lock{mu_};
        if (cfg_.provider == TtsProvider::off) { return; }
        // Keep queue fresh (at most 3 queued utterances so readback never lags far behind live conversation)
        while (queue_.size() >= 3) { queue_.pop_front(); }
        queue_.push_back({std::string{tr}, std::move(lang_code)});
    }
    if (!thread_.joinable()) { start(); }
    cv_.notify_one();
}

void TtsEngine::cancel_all()
{
    cancel_cur_.store(true, std::memory_order_release);
    {
        const std::lock_guard lock{mu_};
        queue_.clear();
    }
    cv_.notify_all();
}

std::string TtsEngine::last_error() const
{
    const std::lock_guard lock{mu_};
    return last_error_;
}

void TtsEngine::worker_loop()
{
    const HRESULT hr        = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool    co_uninit = SUCCEEDED(hr);

    while (!stop_req_.load(std::memory_order_acquire)) {
        Job       job;
        TtsConfig cfg;
        {
            std::unique_lock lock{mu_};
            cv_.wait(lock, [&] { return stop_req_.load(std::memory_order_acquire) || !queue_.empty(); });
            if (stop_req_.load(std::memory_order_acquire)) { break; }
            job = std::move(queue_.front());
            queue_.pop_front();
            cfg = cfg_;
        }

        if (cfg.provider == TtsProvider::off) { continue; }
        cancel_cur_.store(false, std::memory_order_release);

        std::string err;
        bool        ok = false;
        switch (cfg.provider) {
        case TtsProvider::windows_natural:
            ok = speak_windows_sapi(cfg, job, err);
            break;
        case TtsProvider::voicevox:
            ok = speak_voicevox(cfg, job, err);
            break;
        case TtsProvider::openai_compat:
            ok = speak_openai_compat(cfg, job, err);
            break;
        case TtsProvider::off:
        default:
            ok = true;
            break;
        }

        {
            const std::lock_guard lock{mu_};
            last_error_ = ok ? std::string{} : err;
        }
        if (!ok && !err.empty()) {
            core::log::warn("TTS", "Speech failed: {}", err);
        }
    }

    if (co_uninit) { ::CoUninitialize(); }
}

bool TtsEngine::speak_windows_sapi(const TtsConfig& cfg, const Job& job, std::string& err_out)
{
    ISpVoice* voice = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice,
                                  reinterpret_cast<void**>(&voice))) || !voice) {
        err_out = "Could not initialize Windows Speech (ISpVoice)";
        return false;
    }

    // Select matching OneCore/SAPI voice token (explicit name/id or automatic language match)
    const auto voices    = enumerate_windows_tts_voices();
    const auto want_lcid = lang_to_lcid_hex(job.lang_code);
    std::string chosen_token_id;
    const std::string_view pref = core::text::trim(cfg.voice);

    if (!pref.empty() && !iequals_ascii(pref, "auto")) {
        for (const auto& v : voices) {
            if (v.id == pref || v.name == pref || v.name.find(pref) != std::string::npos) {
                chosen_token_id = v.id;
                break;
            }
        }
    }
    if (chosen_token_id.empty() && !want_lcid.empty()) {
        for (const auto& v : voices) {
            if (lcid_matches(v.lang_hex, want_lcid)) {
                chosen_token_id = v.id;
                break;
            }
        }
    }

    if (!chosen_token_id.empty()) {
        ISpObjectToken* tok = nullptr;
        if (SUCCEEDED(::CoCreateInstance(CLSID_SpObjectToken, nullptr, CLSCTX_ALL, IID_ISpObjectToken,
                                         reinterpret_cast<void**>(&tok))) && tok) {
            const std::wstring wid = core::text::widen(chosen_token_id);
            if (SUCCEEDED(tok->SetId(nullptr, wid.c_str(), FALSE))) {
                (void)voice->SetVoice(tok);
            }
            tok->Release();
        }
    }

    // Optional output audio device routing (e.g. headphones or VB-CABLE)
    if (!cfg.output_device_name.empty() && cfg.output_device_name != "System Default Audio Output") {
        ISpObjectTokenCategory* acat = nullptr;
        if (SUCCEEDED(::CoCreateInstance(CLSID_SpObjectTokenCategory, nullptr, CLSCTX_ALL,
                                         IID_ISpObjectTokenCategory, reinterpret_cast<void**>(&acat))) && acat) {
            if (SUCCEEDED(acat->SetId(SPCAT_AUDIOOUT, FALSE))) {
                IEnumSpObjectTokens* aen = nullptr;
                if (SUCCEEDED(acat->EnumTokens(nullptr, nullptr, &aen)) && aen) {
                    ULONG cnt = 0;
                    (void)aen->GetCount(&cnt);
                    for (ULONG i = 0; i < cnt; ++i) {
                        ISpObjectToken* atok = nullptr;
                        if (FAILED(aen->Item(i, &atok)) || !atok) { continue; }
                        LPWSTR aname = nullptr;
                        bool   match = false;
                        if (SUCCEEDED(atok->GetStringValue(nullptr, &aname)) && aname) {
                            const std::string n = core::text::narrow(aname);
                            match = (n == cfg.output_device_name ||
                                     n.find(cfg.output_device_name) != std::string::npos ||
                                     cfg.output_device_name.find(n) != std::string::npos);
                            ::CoTaskMemFree(aname);
                        }
                        if (match) {
                            (void)voice->SetOutput(atok, TRUE);
                            atok->Release();
                            break;
                        }
                        atok->Release();
                    }
                    aen->Release();
                }
            }
            acat->Release();
        }
    }

    const USHORT vol  = static_cast<USHORT>(std::clamp(std::lround(cfg.volume * 100.0f), 0L, 100L));
    const long   rate = std::clamp(std::lround((cfg.speed - 1.0f) * 8.0f), -6L, 6L);
    (void)voice->SetVolume(vol);
    (void)voice->SetRate(rate);

    const std::wstring wtext = core::text::widen(job.text);
    speaking_.store(true, std::memory_order_release);
    last_spoken_ms_.store(steady_ms_now(), std::memory_order_release);

    const HRESULT sh = voice->Speak(wtext.c_str(), SPF_ASYNC | SPF_IS_NOT_XML, nullptr);
    if (SUCCEEDED(sh)) {
        while (!stop_req_.load(std::memory_order_acquire) && !cancel_cur_.load(std::memory_order_acquire)) {
            if (voice->WaitUntilDone(40) == S_OK) { break; }
            last_spoken_ms_.store(steady_ms_now(), std::memory_order_release);
        }
        if (stop_req_.load(std::memory_order_acquire) || cancel_cur_.load(std::memory_order_acquire)) {
            (void)voice->Speak(L"", SPF_PURGEBEFORESPEAK, nullptr);
        }
    } else {
        err_out = "Windows Speech failed to speak text";
    }

    speaking_.store(false, std::memory_order_release);
    last_spoken_ms_.store(steady_ms_now(), std::memory_order_release);
    voice->Release();
    return SUCCEEDED(sh);
}

bool TtsEngine::speak_voicevox(const TtsConfig& cfg, const Job& job, std::string& err_out)
{
    const std::string spk = (cfg.voice.empty() || iequals_ascii(cfg.voice, "auto")) ? "3" : cfg.voice;
    const std::string qurl = build_voicevox_query_url(cfg.voicevox_url, job.text, spk);
    const auto qresp = core::http_post_json(qurl, "", {}, 6000);
    if (!qresp.ok()) {
        err_out = qresp.error.empty()
            ? std::format("VOICEVOX audio_query HTTP {} (is VOICEVOX running?)", qresp.status_code)
            : std::format("VOICEVOX unreachable: {}", qresp.error);
        return false;
    }

    // Apply requested playback speed to VOICEVOX audio_query JSON if valid
    std::string query_json = qresp.body;
    if (std::abs(cfg.speed - 1.0f) > 0.02f) {
        if (auto parsed = core::Json::parse(query_json); parsed && parsed->is_object()) {
            parsed->set("speedScale", static_cast<double>(std::clamp(cfg.speed, 0.5f, 2.0f)));
            query_json = parsed->dump();
        }
    }

    const std::string surl  = build_voicevox_synth_url(cfg.voicevox_url, spk);
    const auto        sresp = core::http_post_json(surl, query_json, {{"Accept", "audio/wav"}}, 12000);
    if (!sresp.ok()) {
        err_out = sresp.error.empty()
            ? std::format("VOICEVOX synthesis HTTP {}", sresp.status_code)
            : sresp.error;
        return false;
    }

    const std::span<const std::uint8_t> bytes{
        reinterpret_cast<const std::uint8_t*>(sresp.body.data()), sresp.body.size()};
    return play_wav_bytes(bytes, cfg.volume, cfg.output_device_name, err_out);
}

bool TtsEngine::speak_openai_compat(const TtsConfig& cfg, const Job& job, std::string& err_out)
{
    std::string base = strip_trailing_slash(cfg.base_url.empty() ? "http://127.0.0.1:8880/v1" : cfg.base_url);
    if (!base.ends_with("/audio/speech")) { base += "/audio/speech"; }

    const std::string voice = (cfg.voice.empty() || iequals_ascii(cfg.voice, "auto")) ? "af_heart" : cfg.voice;
    const std::string body  = build_openai_tts_payload(cfg.model, voice, job.text, cfg.speed);

    std::vector<std::pair<std::string, std::string>> headers{{"Accept", "audio/wav"}};
    if (!cfg.api_key.empty()) {
        headers.emplace_back("Authorization", "Bearer " + cfg.api_key);
    }

    const auto resp = core::http_post_json(base, body, headers, 12000);
    if (!resp.ok()) {
        err_out = resp.error.empty()
            ? std::format("TTS endpoint HTTP {}", resp.status_code)
            : std::format("TTS endpoint error: {}", resp.error);
        return false;
    }

    const std::span<const std::uint8_t> bytes{
        reinterpret_cast<const std::uint8_t*>(resp.body.data()), resp.body.size()};
    return play_wav_bytes(bytes, cfg.volume, cfg.output_device_name, err_out);
}

bool TtsEngine::play_wav_bytes(std::span<const std::uint8_t> wav_bytes,
                               float                         volume,
                               std::string_view              output_device_name,
                               std::string&                  err_out)
{
    WavPcm pcm{};
    if (!parse_wav_pcm(wav_bytes, pcm)) {
        err_out = "TTS returned unsupported audio format (expected WAV PCM)";
        return false;
    }

    const float gain = std::clamp(volume, 0.0f, 1.0f);
    if (gain < 0.995f) {
        for (std::int16_t& s : pcm.samples) {
            s = static_cast<std::int16_t>(std::lround(static_cast<float>(s) * gain));
        }
    }

    WAVEFORMATEX wfx{};
    wfx.wFormatTag      = WAVE_FORMAT_PCM;
    wfx.nChannels       = pcm.channels;
    wfx.nSamplesPerSec  = pcm.sample_rate;
    wfx.wBitsPerSample  = 16;
    wfx.nBlockAlign     = static_cast<WORD>(wfx.nChannels * 2);
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

    const UINT dev_id = (output_device_name == "System Default Audio Output")
        ? WAVE_MAPPER
        : resolve_waveout_device_id(output_device_name);

    HWAVEOUT hwo = nullptr;
    if (::waveOutOpen(&hwo, dev_id, &wfx, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR || !hwo) {
        err_out = "Could not open Windows audio output device for TTS";
        return false;
    }

    WAVEHDR hdr{};
    hdr.lpData         = reinterpret_cast<LPSTR>(pcm.samples.data());
    hdr.dwBufferLength = static_cast<DWORD>(pcm.samples.size() * sizeof(std::int16_t));

    speaking_.store(true, std::memory_order_release);
    last_spoken_ms_.store(steady_ms_now(), std::memory_order_release);

    if (::waveOutPrepareHeader(hwo, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR) {
        if (::waveOutWrite(hwo, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR) {
            while ((hdr.dwFlags & WHDR_DONE) == 0 &&
                   !stop_req_.load(std::memory_order_acquire) &&
                   !cancel_cur_.load(std::memory_order_acquire)) {
                last_spoken_ms_.store(steady_ms_now(), std::memory_order_release);
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            if ((hdr.dwFlags & WHDR_DONE) == 0) {
                (void)::waveOutReset(hwo);
            }
        }
        (void)::waveOutUnprepareHeader(hwo, &hdr, sizeof(hdr));
    }

    (void)::waveOutClose(hwo);
    speaking_.store(false, std::memory_order_release);
    last_spoken_ms_.store(steady_ms_now(), std::memory_order_release);
    return true;
}

} // namespace vrctt::audio
