#include "audio/tts_engine.hpp"

#include "core/http_client.hpp"
#include "core/json.hpp"
#include "core/languages.hpp"
#include "core/log.hpp"
#include "core/sysinfo.hpp"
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

std::uint32_t parse_hex_u32(std::string_view sv) noexcept
{
    std::string_view s = core::text::trim(sv);
    if (s.empty()) { return 0; }
    std::uint32_t v = 0;
    for (char c : s) {
        std::uint32_t d = 0;
        if (c >= '0' && c <= '9') {
            d = static_cast<std::uint32_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            d = static_cast<std::uint32_t>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            d = static_cast<std::uint32_t>(c - 'A' + 10);
        } else {
            return 0;
        }
        v = (v << 4) | d;
    }
    return v;
}

std::uint32_t lang_to_lcid(std::string_view lang) noexcept
{
    if (lang == "ru")    { return 0x0419u; }
    if (lang == "ja")    { return 0x0411u; }
    if (lang == "en")    { return 0x0409u; }
    if (lang == "ko")    { return 0x0412u; }
    if (lang == "zh")    { return 0x0804u; }
    if (lang == "zh-tw") { return 0x0404u; }
    if (lang == "de")    { return 0x0407u; }
    if (lang == "fr")    { return 0x040Cu; }
    if (lang == "es")    { return 0x0C0Au; }
    if (lang == "pt")    { return 0x0416u; }
    if (lang == "it")    { return 0x0410u; }
    if (lang == "pl")    { return 0x0415u; }
    if (lang == "uk")    { return 0x0422u; }
    if (lang == "tr")    { return 0x041Fu; }
    if (lang == "vi")    { return 0x042Au; }
    if (lang == "th")    { return 0x041Eu; }
    if (lang == "id")    { return 0x0421u; }
    if (lang == "tl")    { return 0x0464u; }
    if (lang == "nl")    { return 0x0413u; }
    if (lang == "sv")    { return 0x041Du; }
    if (lang == "fi")    { return 0x040Bu; }
    if (lang == "no")    { return 0x0414u; }
    if (lang == "da")    { return 0x0406u; }
    if (lang == "cs")    { return 0x0405u; }
    if (lang == "hu")    { return 0x040Eu; }
    if (lang == "ro")    { return 0x0418u; }
    if (lang == "el")    { return 0x0408u; }
    if (lang == "ar")    { return 0x0401u; }
    if (lang == "hi")    { return 0x0439u; }
    if (lang == "he")    { return 0x040Du; }
    return 0;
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

bool lcid_matches(std::string_view voice_langs, std::uint32_t want_lcid, bool primary_fallback) noexcept
{
    if (want_lcid == 0 || voice_langs.empty()) { return false; }
    const std::uint32_t want_primary = want_lcid & 0x3FFu;
    std::size_t         i            = 0;
    while (i < voice_langs.size()) {
        std::size_t sep = voice_langs.find(';', i);
        if (sep == std::string_view::npos) { sep = voice_langs.size(); }
        const std::uint32_t tok_lcid = parse_hex_u32(voice_langs.substr(i, sep - i));
        if (tok_lcid != 0) {
            if (tok_lcid == want_lcid) { return true; }
            if (primary_fallback && (tok_lcid & 0x3FFu) == want_primary) { return true; }
        }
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

namespace {

std::string normalize_gptsovits_lang(std::string_view lang_code)
{
    const std::string lo = core::text::to_lower_ascii(core::text::trim(lang_code));
    if (lo.starts_with("zh") || lo == "yue") { return "zh"; }
    if (lo.starts_with("ja")) { return "ja"; }
    if (lo.starts_with("en")) { return "en"; }
    if (lo.starts_with("ko")) { return "ko"; }
    return "auto";
}

std::string infer_gptsovits_prompt_lang(std::string_view prompt_text, std::string_view fallback_lang)
{
    bool has_kana   = false;
    bool has_hangul = false;
    bool has_cjk    = false;
    bool has_latin  = false;
    std::size_t i   = 0;
    while (i < prompt_text.size()) {
        const unsigned char c0 = static_cast<unsigned char>(prompt_text[i]);
        std::uint32_t       cp = 0;
        if (c0 < 0x80) {
            cp = c0;
            ++i;
        } else if ((c0 & 0xE0) == 0xC0 && i + 1 < prompt_text.size()) {
            cp = ((c0 & 0x1F) << 6) | (static_cast<unsigned char>(prompt_text[i + 1]) & 0x3F);
            i += 2;
        } else if ((c0 & 0xF0) == 0xE0 && i + 2 < prompt_text.size()) {
            cp = ((c0 & 0x0F) << 12) |
                 ((static_cast<unsigned char>(prompt_text[i + 1]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(prompt_text[i + 2]) & 0x3F);
            i += 3;
        } else if ((c0 & 0xF8) == 0xF0 && i + 3 < prompt_text.size()) {
            i += 4;
            continue;
        } else {
            ++i;
            continue;
        }
        if ((cp >= 0x3040 && cp <= 0x30FF) || (cp >= 0x31F0 && cp <= 0x31FF)) { has_kana = true; }
        else if ((cp >= 0xAC00 && cp <= 0xD7AF) || (cp >= 0x1100 && cp <= 0x11FF)) { has_hangul = true; }
        else if (cp >= 0x4E00 && cp <= 0x9FFF) { has_cjk = true; }
        else if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) { has_latin = true; }
    }
    if (has_kana)   { return "ja"; }
    if (has_hangul) { return "ko"; }
    if (has_cjk)    { return "zh"; }
    if (has_latin)  { return "en"; }
    const std::string fb = normalize_gptsovits_lang(fallback_lang);
    return (fb == "auto") ? std::string{"zh"} : fb;
}

} // namespace

std::string build_gptsovits_tts_payload(std::string_view text,
                                        std::string_view text_lang,
                                        std::string_view ref_audio_path,
                                        std::string_view prompt_text,
                                        float            speed)
{
    const std::string t_lang = normalize_gptsovits_lang(text_lang);
    const std::string p_text{core::text::trim(prompt_text)};
    const std::string p_lang = infer_gptsovits_prompt_lang(p_text, t_lang);

    // Ensure short chat phrases end with terminal punctuation so GPT-SoVITS's T2S decoder
    // triggers EOS cleanly instead of trailing off into a breathy/dying tail.
    std::string synth_text{core::text::trim(text)};
    if (!synth_text.empty()) {
        const bool has_punct =
            synth_text.ends_with(".") || synth_text.ends_with("!") || synth_text.ends_with("?") ||
            synth_text.ends_with("。") || synth_text.ends_with("！") || synth_text.ends_with("？") ||
            synth_text.ends_with("…") || synth_text.ends_with("~");
        if (!has_punct) {
            synth_text += (t_lang == "zh" || t_lang == "ja") ? "。" : ".";
        }
    }

    core::Json root = core::Json::object();
    root.set("text", synth_text);
    root.set("text_lang", t_lang);
    root.set("ref_audio_path", std::string{core::text::trim(ref_audio_path)});
    root.set("prompt_text", p_text);
    root.set("prompt_lang", p_lang);
    root.set("top_k", 10);
    root.set("top_p", 0.95);
    root.set("temperature", 0.8);
    root.set("repetition_penalty", 1.35);
    root.set("text_split_method", "cut5");
    root.set("fragment_interval", 0.25);
    root.set("parallel_infer", true);
    root.set("speed_factor", static_cast<double>(std::clamp(speed, 0.5f, 2.0f)));
    root.set("media_type", "wav");
    root.set("streaming_mode", false);
    return root.dump();
}

std::string build_fish_speech_tts_payload(std::string_view text, std::string_view reference_id)
{
    core::Json root = core::Json::object();
    root.set("text", std::string{text});
    const std::string_view ref = core::text::trim(reference_id);
    if (!ref.empty() && !iequals_ascii(ref, "auto")) {
        root.set("reference_id", std::string{ref});
    }
    root.set("format", "wav");
    root.set("normalize", true);
    root.set("streaming", false);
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

std::string build_voicevox_synth_url(std::string_view base_url,
                                     std::string_view speaker_id,
                                     bool             enable_interrogative_upspeak)
{
    return std::format("{}&enable_interrogative_upspeak={}",
                       build_voicevox_synth_url(base_url, speaker_id),
                       enable_interrogative_upspeak ? "true" : "false");
}

std::string sanitize_voicevox_text(std::string_view text)
{
    std::string out;
    out.reserve(text.size() + 8);
    char prev_punct = 0;

    for (std::size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);

        // Skip 4-byte UTF-8 emoji/supplementary symbols that break OpenJTalk accent analysis
        if ((c & 0xF8u) == 0xF0u) {
            std::size_t step = 1;
            while (step < 4 && (i + step) < text.size() &&
                   (static_cast<unsigned char>(text[i + step]) & 0xC0u) == 0x80u) {
                ++step;
            }
            i += step;
            prev_punct = 0;
            continue;
        }

        // Strip markdown asterisks/backticks so OpenJTalk doesn't break words around them
        if (c == '*' || c == '`') {
            ++i;
            continue;
        }

        // Convert ASCII ellipsis (".." / "...") to natural Japanese pause "…"
        if (c == '.' && (i + 1) < text.size() && text[i + 1] == '.') {
            while (i < text.size() && text[i] == '.') { ++i; }
            out.append("\xE2\x80\xA6"); // U+2026 HORIZONTAL ELLIPSIS
            prev_punct = 0;
            continue;
        }

        // Convert ASCII tilde '~' to full-width wave dash '～' for natural Japanese vowel prolongation
        if (c == '~') {
            while (i < text.size() && text[i] == '~') { ++i; }
            out.append("\xEF\xBD\x9E"); // U+FF5E FULLWIDTH TILDE
            prev_punct = 0;
            continue;
        }

        // Collapse repeated ASCII '!' / '?' runs so prosody stays smooth
        if (c == '!' || c == '?') {
            if (prev_punct != static_cast<char>(c)) {
                out.push_back(static_cast<char>(c));
                prev_punct = static_cast<char>(c);
            }
            ++i;
            continue;
        }

        // Collapse repeated full-width '！' (EF BC 81) / '？' (EF BC 9F)
        if (c == 0xEFu && (i + 2) < text.size() &&
            static_cast<unsigned char>(text[i + 1]) == 0xBCu &&
            (static_cast<unsigned char>(text[i + 2]) == 0x81u ||
             static_cast<unsigned char>(text[i + 2]) == 0x9Fu)) {
            const char tag = (static_cast<unsigned char>(text[i + 2]) == 0x81u) ? '!' : '?';
            if (prev_punct != tag) {
                out.append(text.substr(i, 3));
                prev_punct = tag;
            }
            i += 3;
            continue;
        }

        // Copy UTF-8 character verbatim
        std::size_t step = 1;
        if ((c & 0xE0u) == 0xC0u)      { step = 2; }
        else if ((c & 0xF0u) == 0xE0u) { step = 3; }
        step = std::min(step, text.size() - i);
        out.append(text.substr(i, step));
        prev_punct = 0;
        i += step;
    }

    const std::string_view trimmed = core::text::trim(out);
    if (trimmed.empty()) {
        return std::string{core::text::trim(text)};
    }
    return std::string{trimmed};
}

std::string apply_voicevox_query_tuning(std::string_view query_json, const TtsConfig& cfg)
{
    auto parsed = core::Json::parse(query_json);
    if (!parsed || !parsed->is_object()) {
        return std::string{query_json};
    }

    parsed->set("speedScale", static_cast<double>(std::clamp(cfg.speed, 0.5f, 2.0f)));
    parsed->set("intonationScale", static_cast<double>(std::clamp(cfg.voicevox_intonation, 0.5f, 1.6f)));
    parsed->set("pitchScale", static_cast<double>(std::clamp(cfg.voicevox_pitch, -0.15f, 0.15f)));
    if (parsed->find("pauseLengthScale") != nullptr) {
        parsed->set("pauseLengthScale", static_cast<double>(std::clamp(cfg.voicevox_pause_scale, 0.5f, 2.0f)));
    }
    if (parsed->find("tempoDynamicsScale") != nullptr) {
        parsed->set("tempoDynamicsScale", static_cast<double>(std::clamp(cfg.voicevox_tempo_dynamics, 0.5f, 2.0f)));
    }
    if (parsed->find("prePhonemeLength") != nullptr) {
        parsed->set("prePhonemeLength", 0.05);
    }
    if (parsed->find("postPhonemeLength") != nullptr) {
        parsed->set("postPhonemeLength", 0.08);
    }
    return parsed->dump();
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

std::string select_windows_tts_voice(std::span<const TtsVoiceInfo> voices,
                                     std::string_view              preferred_voice,
                                     std::string_view              lang_code)
{
    const std::string_view pref = core::text::trim(preferred_voice);
    if (!pref.empty() && !iequals_ascii(pref, "auto")) {
        for (const auto& v : voices) {
            if (v.id == pref || v.name == pref || v.name.find(pref) != std::string::npos) {
                return v.id;
            }
        }
    }

    const std::uint32_t want_lcid = lang_to_lcid(core::text::trim(lang_code));
    if (want_lcid == 0) { return {}; }

    // Prefer exact regional LCID match first (e.g. zh -> 804, zh-tw -> 404), then primary language fallback.
    for (const bool allow_primary : {false, true}) {
        for (const auto& v : voices) {
            if (lcid_matches(v.lang_hex, want_lcid, allow_primary)) {
                return v.id;
            }
        }
    }
    return {};
}

bool windows_tts_has_language(std::span<const TtsVoiceInfo> voices, std::string_view lang_code)
{
    return !select_windows_tts_voice(voices, "", lang_code).empty();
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

std::string detect_virtual_audio_cable(std::span<const std::string> output_devices)
{
    auto score_dev = [](std::string_view dev) -> int {
        const std::string lo = core::text::to_lower_ascii(dev);
        if (lo.find("cable input") != std::string::npos)         { return 100; }
        if (lo.find("virtual audio cable") != std::string::npos) {
            return (lo.find("line 2") != std::string::npos) ? 95 : 90;
        }
        if (lo.find("vb-audio") != std::string::npos)            { return 85; }
        if (lo.find("voicemeeter") != std::string::npos &&
            lo.find("input") != std::string::npos)               { return 80; }
        return 0;
    };

    std::string best;
    int         best_score = 0;
    for (const auto& d : output_devices) {
        const int s = score_dev(d);
        if (s > best_score) {
            best_score = s;
            best       = d;
        }
    }
    return best;
}

int parse_speaker_id_or_default(std::string_view voice_str, int default_sid) noexcept
{
    const std::string_view tr = core::text::trim(voice_str);
    if (tr.empty() || iequals_ascii(tr, "auto")) { return default_sid; }
    int  val     = 0;
    bool any_dig = false;
    for (char c : tr) {
        if (c >= '0' && c <= '9') {
            val     = val * 10 + (c - '0');
            any_dig = true;
            if (val > 10000) { break; }
        } else {
            break;
        }
    }
    return any_dig ? val : default_sid;
}

std::vector<RemoteTtsVoice> parse_voicevox_speakers_json(std::string_view json_body)
{
    std::vector<RemoteTtsVoice> out;
    auto j = core::Json::parse(json_body);
    if (!j || j->as_array() == nullptr) { return out; }
    for (const auto& spk : *j->as_array()) {
        if (!spk.is_object()) { continue; }
        const auto* name_v   = spk.find("name");
        const auto* styles_v = spk.find("styles");
        if (!name_v || !name_v->is_string() || !styles_v || styles_v->as_array() == nullptr) { continue; }
        const std::string spk_name{name_v->as_string()};
        for (const auto& st : *styles_v->as_array()) {
            if (!st.is_object()) { continue; }
            const auto* st_name = st.find("name");
            const auto* st_id   = st.find("id");
            if (!st_id || !st_id->is_number()) { continue; }
            const std::string id_str    = std::to_string(st_id->as_int());
            const std::string style_str = (st_name && st_name->is_string())
                ? std::string{st_name->as_string()}
                : std::string{};
            std::string lbl = style_str.empty() ? spk_name : std::format("{} - {}", spk_name, style_str);
            out.push_back({id_str, std::move(lbl)});
        }
    }
    return out;
}

std::vector<RemoteTtsVoice> parse_openai_voices_json(std::string_view json_body)
{
    std::vector<RemoteTtsVoice> out;
    auto j = core::Json::parse(json_body);
    if (!j) { return out; }
    const core::JsonArray* arr = j->as_array();
    if (arr == nullptr && j->is_object()) {
        if (const auto* v = j->find("voices")) {
            arr = v->as_array();
        }
    }
    if (arr == nullptr) { return out; }
    for (const auto& item : *arr) {
        if (item.is_string() && !item.as_string().empty()) {
            const std::string s{item.as_string()};
            out.push_back({s, s});
        }
    }
    return out;
}

TtsEngine::~TtsEngine()
{
    stop();
}

void TtsEngine::set_on_update(std::function<void()> cb)
{
    {
        const std::lock_guard lock{mu_};
        on_update_ = cb;
    }
    sidecar_mgr_.set_on_update(std::move(cb));
}

void TtsEngine::set_peer_busy_callback(std::function<bool()> cb)
{
    const std::lock_guard lock{mu_};
    is_peer_busy_ = std::move(cb);
}

void TtsEngine::start()
{
    if (thread_.joinable()) { return; }
    stop_req_.store(false, std::memory_order_release);
    cancel_cur_.store(false, std::memory_order_release);
    if (play_wake_event_ == nullptr) {
        play_wake_event_ = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    } else {
        ::ResetEvent(static_cast<HANDLE>(play_wake_event_));
    }
    play_thread_ = std::jthread{[this] { playback_loop(); }};
    thread_      = std::jthread{[this] { worker_loop(); }};
}

void TtsEngine::stop()
{
    stop_req_.store(true, std::memory_order_release);
    cancel_cur_.store(true, std::memory_order_release);
    {
        const std::lock_guard lock{mu_};
        queue_.clear();
    }
    {
        const std::lock_guard plock{play_mu_};
        play_queue_.clear();
    }
    if (play_wake_event_ != nullptr) {
        ::SetEvent(static_cast<HANDLE>(play_wake_event_));
    }
    cv_.notify_all();
    play_cv_.notify_all();
    if (thread_.joinable()) { thread_.join(); }
    if (play_thread_.joinable()) { play_thread_.join(); }
    if (play_wake_event_ != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(play_wake_event_));
        play_wake_event_ = nullptr;
    }
    speaking_.store(false, std::memory_order_release);
    unload_local_model();
    sidecar_mgr_.stop();
}

void TtsEngine::configure(TtsConfig cfg)
{
    bool wake_preload = false;
    {
        const std::lock_guard lock{mu_};
        if (cfg_.provider != cfg.provider ||
            cfg_.voicevox_url != cfg.voicevox_url ||
            cfg_.base_url != cfg.base_url) {
            last_error_.clear();
        }
        cfg_ = std::move(cfg);
        if (cfg_.provider == TtsProvider::sherpa_local &&
            !cfg_.sherpa_dll_path.empty() &&
            !cfg_.sherpa_model_dir.empty() &&
            !cfg_.sherpa_model_id.empty()) {
            preload_req_ = true;
            wake_preload = true;
        } else {
            preload_req_ = false;
        }
    }
    if (wake_preload && thread_.joinable()) {
        cv_.notify_one();
    }
}

void TtsEngine::speak(std::string text, std::string lang_code, bool is_outgoing)
{
    const std::string_view tr = core::text::trim(text);
    if (tr.empty()) { return; }
    {
        const std::lock_guard lock{mu_};
        if (cfg_.provider == TtsProvider::off) { return; }
        // Keep queue fresh (at most 3 queued utterances so readback never lags far behind live conversation)
        while (queue_.size() >= 3) { queue_.pop_front(); }
        queue_.push_back({std::string{tr}, std::move(lang_code), is_outgoing});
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
    {
        const std::lock_guard plock{play_mu_};
        play_queue_.clear();
    }
    if (play_wake_event_ != nullptr) {
        ::SetEvent(static_cast<HANDLE>(play_wake_event_));
    }
    cv_.notify_all();
    play_cv_.notify_all();
}

void TtsEngine::unload_local_model()
{
    cancel_all();
    const std::lock_guard lock{local_mu_};
    sherpa_tts_.unload_model();
}

void TtsEngine::stop_sidecar()
{
    sidecar_mgr_.stop();
}

void TtsEngine::stop_sidecar_if_matching(std::string_view expected_health_url)
{
    sidecar_mgr_.stop_if_matching(expected_health_url);
}

bool TtsEngine::ensure_sidecar_running(std::string* err_out)
{
    TtsConfig cfg;
    {
        const std::lock_guard lock{mu_};
        cfg = cfg_;
    }
    if (!cfg.sidecar_enabled || cfg.sidecar_opts.executable.empty()) {
        return false;
    }
    TtsServerLaunchOptions opts = cfg.sidecar_opts;
    const int              prov = (cfg.provider == TtsProvider::voicevox) ? 2 : 3;
    const std::string&     ep   = (prov == 2) ? cfg.voicevox_url : cfg.base_url;
    if (opts.health_url.empty()) {
        opts.health_url = build_tts_health_url(ep, prov);
    }
    if (!tts_sidecar_matches_endpoint(opts.health_url, ep)) {
        return false;
    }
    return sidecar_mgr_.ensure_running(opts, err_out);
}

bool TtsEngine::unload_sidecar_if_idle(int idle_minutes)
{
    return sidecar_mgr_.unload_if_idle(idle_minutes);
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
    bool          applied_low_prio = false;
    bool          applied_affinity = false;

    auto sync_thread_tuning = [&](bool want_low, bool want_aff) {
        if (want_low != applied_low_prio) {
            ::SetThreadPriority(::GetCurrentThread(), want_low ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_NORMAL);
            applied_low_prio = want_low;
        }
        if (want_aff != applied_affinity) {
            const unsigned      cpus = std::max(1u, std::thread::hardware_concurrency());
            const std::uint64_t full = (cpus >= 64u) ? ~std::uint64_t{0} : ((std::uint64_t{1} << cpus) - 1u);
            const std::uint64_t mask = want_aff ? core::compute_vrc_safe_affinity_mask(cpus) : full;
            if (mask != 0) {
                (void)::SetThreadAffinityMask(::GetCurrentThread(), static_cast<DWORD_PTR>(mask));
            }
            applied_affinity = want_aff;
        }
    };

    while (!stop_req_.load(std::memory_order_acquire)) {
        Job                   job;
        TtsConfig             cfg;
        std::function<bool()> peer_busy_cb;
        bool                  do_preload = false;
        {
            std::unique_lock lock{mu_};
            cv_.wait(lock, [&] {
                return stop_req_.load(std::memory_order_acquire) || preload_req_ || !queue_.empty();
            });
            if (stop_req_.load(std::memory_order_acquire)) { break; }
            if (queue_.empty() && preload_req_) {
                preload_req_ = false;
                do_preload   = true;
                cfg          = cfg_;
            } else {
                preload_req_ = false;
                job          = std::move(queue_.front());
                queue_.pop_front();
                cfg          = cfg_;
                peer_busy_cb = is_peer_busy_;
            }
        }

        sync_thread_tuning(cfg.low_priority, cfg.reserve_vrchat_cores);

        if (do_preload) {
            if (cfg.provider == TtsProvider::sherpa_local &&
                !cfg.sherpa_dll_path.empty() &&
                !cfg.sherpa_model_dir.empty() &&
                !cfg.sherpa_model_id.empty()) {
                std::string perr;
                bool        pok = false;
                {
                    const std::lock_guard llock{local_mu_};
                    pok = sherpa_tts_.load_model(cfg.sherpa_dll_path, cfg.sherpa_model_dir, cfg.sherpa_model_id,
                                                 cfg.sherpa_threads, cfg.sherpa_silence_scale, &perr);
                }
                std::function<void()> notify_cb;
                {
                    const std::lock_guard lock{mu_};
                    last_error_ = pok ? std::string{} : perr;
                    notify_cb   = on_update_;
                }
                if (notify_cb) { notify_cb(); }
            }
            continue;
        }

        if (cfg.provider == TtsProvider::off) { continue; }
        cancel_cur_.store(false, std::memory_order_release);
        if (play_wake_event_ != nullptr) {
            ::ResetEvent(static_cast<HANDLE>(play_wake_event_));
        }

        // Turn-taking: when speaking outgoing audio, wait briefly while peers are actively talking
        // so TTS doesn't overlap them (bounded at 3.5 s so chat never stalls).
        if (job.is_outgoing && cfg.wait_for_peer_silence && peer_busy_cb) {
            const std::int64_t wait_until = steady_ms_now() + 3500;
            while (!stop_req_.load(std::memory_order_acquire) &&
                   !cancel_cur_.load(std::memory_order_acquire) &&
                   steady_ms_now() < wait_until &&
                   peer_busy_cb()) {
                bool backlog = false;
                {
                    const std::lock_guard lock{mu_};
                    backlog = !queue_.empty();
                }
                if (backlog) { break; }
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
            }
            if (stop_req_.load(std::memory_order_acquire) || cancel_cur_.load(std::memory_order_acquire)) {
                continue;
            }
        }

        std::string err;
        bool        ok = false;
        synthesizing_.store(true, std::memory_order_release);
        {
            std::function<void()> notify_cb;
            {
                const std::lock_guard lock{mu_};
                notify_cb = on_update_;
            }
            if (notify_cb) { notify_cb(); }
        }
        struct SynthGuard {
            std::atomic<bool>& flag;
            ~SynthGuard() { flag.store(false, std::memory_order_release); }
        } synth_guard{synthesizing_};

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
        case TtsProvider::sherpa_local:
            ok = speak_sherpa_local(cfg, job, err);
            break;
        case TtsProvider::off:
        default:
            ok = true;
            break;
        }

        std::function<void()> notify_cb;
        {
            const std::lock_guard lock{mu_};
            last_error_ = ok ? std::string{} : err;
            notify_cb   = on_update_;
        }
        if (!ok && !err.empty()) {
            core::log::warn("TTS", "Speech failed: {}", err);
        }
        if (notify_cb) { notify_cb(); }
    }

    if (co_uninit) { ::CoUninitialize(); }
}

bool TtsEngine::speak_windows_sapi(const TtsConfig& cfg, const Job& job, std::string& err_out)
{
    // Select matching OneCore/SAPI voice token before spawning COM voice; never silently fall back
    // to an unrelated system voice (e.g. Russian Irina produces 0 bytes of silence for Chinese text).
    const auto        voices          = enumerate_windows_tts_voices();
    const std::string chosen_token_id = select_windows_tts_voice(voices, cfg.voice, job.lang_code);
    if (chosen_token_id.empty()) {
        const auto& lspec = core::find_language(job.lang_code);
        const std::string_view label = (lspec.code == job.lang_code) ? lspec.name : std::string_view{job.lang_code};
        err_out = std::format(
            "No Windows TTS voice installed for {}. Install its Speech pack in Windows Settings "
            "(Time & language -> Language), or switch to a local TTS server.",
            label);
        return false;
    }

    ISpVoice* voice = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice,
                                  reinterpret_cast<void**>(&voice))) || !voice) {
        err_out = "Could not initialize Windows Speech (ISpVoice)";
        return false;
    }

    bool voice_bound = false;
    {
        ISpObjectToken* tok = nullptr;
        if (SUCCEEDED(::CoCreateInstance(CLSID_SpObjectToken, nullptr, CLSCTX_ALL, IID_ISpObjectToken,
                                         reinterpret_cast<void**>(&tok))) && tok) {
            const std::wstring wid = core::text::widen(chosen_token_id);
            if (SUCCEEDED(tok->SetId(nullptr, wid.c_str(), FALSE)) && SUCCEEDED(voice->SetVoice(tok))) {
                voice_bound = true;
            }
            tok->Release();
        }
    }
    if (!voice_bound) {
        voice->Release();
        err_out = "Could not activate the selected Windows TTS voice";
        return false;
    }

    // Optional output audio device routing (e.g. headphones or VB-CABLE)
    if (!cfg.output_device_name.empty() && cfg.output_device_name != "System Default Audio Output") {
        bool                    matched_output = false;
        ISpObjectTokenCategory* acat           = nullptr;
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
                            matched_output = SUCCEEDED(voice->SetOutput(atok, TRUE));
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
        if (!matched_output) {
            voice->Release();
            err_out = std::format("Audio output device '{}' not available for Windows TTS", cfg.output_device_name);
            return false;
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
    if (cfg.sidecar_enabled) {
        TtsServerLaunchOptions opts = cfg.sidecar_opts;
        if (opts.health_url.empty()) { opts.health_url = build_tts_health_url(cfg.voicevox_url, 2); }
        if (tts_sidecar_matches_endpoint(opts.health_url, cfg.voicevox_url) &&
            !sidecar_mgr_.ensure_running(opts, &err_out)) {
            return false;
        }
    }

    const bool        is_aivis_url = (cfg.voicevox_url.find("10101") != std::string::npos);
    const std::string spk = (cfg.voice.empty() || iequals_ascii(cfg.voice, "auto"))
        ? (is_aivis_url ? std::string{"888753760"} : std::string{"3"})
        : cfg.voice;
    const std::string clean_text = sanitize_voicevox_text(job.text);
    const std::string qurl       = build_voicevox_query_url(cfg.voicevox_url, clean_text, spk);
    const auto        qresp      = core::http_post_json(qurl, "", {}, 15000);
    if (!qresp.ok()) {
        err_out = qresp.error.empty()
            ? std::format("VOICEVOX audio_query HTTP {} (is VOICEVOX running?)", qresp.status_code)
            : std::format("VOICEVOX unreachable: {}", qresp.error);
        return false;
    }

    // Apply expression, speed, pitch, pause, and breath tuning to AudioQuery JSON
    const std::string query_json = apply_voicevox_query_tuning(qresp.body, cfg);

    const std::string surl  = build_voicevox_synth_url(cfg.voicevox_url, spk, cfg.voicevox_upspeak);
    const auto        sresp = core::http_post_json(surl, query_json, {{"Accept", "audio/wav"}}, 25000);
    if (!sresp.ok()) {
        err_out = sresp.error.empty()
            ? std::format("VOICEVOX synthesis HTTP {}", sresp.status_code)
            : sresp.error;
        return false;
    }
    if (cfg.sidecar_enabled) { sidecar_mgr_.touch_activity(); }

    const std::span<const std::uint8_t> bytes{
        reinterpret_cast<const std::uint8_t*>(sresp.body.data()), sresp.body.size()};
    return play_wav_bytes(bytes, cfg.volume, cfg.output_device_name, err_out);
}

bool TtsEngine::speak_openai_compat(const TtsConfig& cfg, const Job& job, std::string& err_out)
{
    if (cfg.sidecar_enabled) {
        TtsServerLaunchOptions opts = cfg.sidecar_opts;
        if (opts.health_url.empty()) { opts.health_url = build_tts_health_url(cfg.base_url, 3); }
        if (tts_sidecar_matches_endpoint(opts.health_url, cfg.base_url) &&
            !sidecar_mgr_.ensure_running(opts, &err_out)) {
            return false;
        }
    }

    std::string       base   = strip_trailing_slash(cfg.base_url.empty() ? "http://127.0.0.1:8880/v1" : cfg.base_url);
    const std::string mod_lo = core::text::to_lower_ascii(core::text::trim(cfg.model));
    const std::string url_lo = core::text::to_lower_ascii(base);

    const bool is_fish_speech = (mod_lo == "fish-speech" || url_lo.ends_with("/v1/tts"));
    const bool is_gptsovits   = !is_fish_speech && (mod_lo == "gpt-sovits" || url_lo.ends_with("/tts"));

    std::string body;
    if (is_gptsovits) {
        if (core::text::trim(cfg.ref_audio_path).empty()) {
            err_out = "GPT-SoVITS requires a Character Reference WAV Path (5-10s voice clip)";
            return false;
        }
        if (!url_lo.ends_with("/tts")) { base += "/tts"; }
        body = build_gptsovits_tts_payload(job.text, job.lang_code, cfg.ref_audio_path, cfg.ref_text, cfg.speed);
    } else if (is_fish_speech) {
        if (!url_lo.ends_with("/v1/tts")) { base += "/v1/tts"; }
        body = build_fish_speech_tts_payload(job.text, cfg.voice);
    } else {
        if (!base.ends_with("/audio/speech")) { base += "/audio/speech"; }

        std::string voice;
        if (cfg.voice.empty() || iequals_ascii(cfg.voice, "auto")) {
            if (mod_lo.find("kokoro") != std::string::npos) {
                if (job.lang_code == "ja") { voice = "jf_alpha"; }
                else if (job.lang_code == "zh" || job.lang_code == "zh-tw") { voice = "zf_xiaobei"; }
                else if (job.lang_code == "es") { voice = "ef_dora"; }
                else if (job.lang_code == "fr") { voice = "ff_siwis"; }
                else if (job.lang_code == "it") { voice = "if_sara"; }
                else if (job.lang_code == "pt") { voice = "pf_dora"; }
                else if (job.lang_code == "hi") { voice = "hf_alpha"; }
                else { voice = "af_heart"; }
            } else {
                voice = "nova";
            }
        } else {
            voice = cfg.voice;
        }
        body = build_openai_tts_payload(cfg.model, voice, job.text, cfg.speed);
    }

    std::vector<std::pair<std::string, std::string>> headers{{"Accept", "audio/wav"}};
    if (!cfg.api_key.empty()) {
        headers.emplace_back("Authorization", "Bearer " + cfg.api_key);
    }

    const int  timeout_ms = (is_gptsovits || is_fish_speech) ? 25000 : 15000;
    const auto resp       = core::http_post_json(base, body, headers, timeout_ms);
    if (!resp.ok()) {
        err_out = resp.error.empty()
            ? std::format("TTS endpoint HTTP {}", resp.status_code)
            : std::format("TTS endpoint error: {}", resp.error);
        return false;
    }
    if (cfg.sidecar_enabled) { sidecar_mgr_.touch_activity(); }

    const std::span<const std::uint8_t> bytes{
        reinterpret_cast<const std::uint8_t*>(resp.body.data()), resp.body.size()};
    return play_wav_bytes(bytes, cfg.volume, cfg.output_device_name, err_out);
}

void TtsEngine::enqueue_playback_chunk(PlayChunk chunk)
{
    if (chunk.samples.empty() || chunk.channels == 0 || chunk.sample_rate < 8000) { return; }
    {
        const std::lock_guard plock{play_mu_};
        // Bound playback queue to 12 chunks (~3-4 multi-sentence utterances) so live chat never lags behind.
        while (play_queue_.size() >= 12) {
            play_queue_.pop_front();
        }
        play_queue_.push_back(std::move(chunk));
    }
    play_cv_.notify_one();
}

void TtsEngine::playback_loop()
{
    HANDLE done_ev = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HWAVEOUT      hwo          = nullptr;
    UINT          open_dev_id  = WAVE_MAPPER;
    std::uint16_t open_ch      = 0;
    std::uint32_t open_sr      = 0;

    auto close_wave = [&] {
        if (hwo != nullptr) {
            (void)::waveOutReset(hwo);
            (void)::waveOutClose(hwo);
            hwo         = nullptr;
            open_dev_id = WAVE_MAPPER;
            open_ch     = 0;
            open_sr     = 0;
        }
    };

    while (!stop_req_.load(std::memory_order_acquire)) {
        PlayChunk chunk;
        {
            std::unique_lock plock{play_mu_};
            if (play_queue_.empty()) {
                // Keep HWAVEOUT warm for 1.5s across back-to-back sentences/utterances, then close cleanly.
                if (hwo != nullptr) {
                    (void)play_cv_.wait_for(plock, std::chrono::milliseconds(1500), [&] {
                        return stop_req_.load(std::memory_order_acquire) || !play_queue_.empty();
                    });
                    if (play_queue_.empty()) {
                        plock.unlock();
                        close_wave();
                        continue;
                    }
                } else {
                    play_cv_.wait(plock, [&] {
                        return stop_req_.load(std::memory_order_acquire) || !play_queue_.empty();
                    });
                }
            }
            if (stop_req_.load(std::memory_order_acquire)) { break; }
            if (play_queue_.empty()) { continue; }
            chunk = std::move(play_queue_.front());
            play_queue_.pop_front();
        }

        if (cancel_cur_.load(std::memory_order_acquire)) {
            close_wave();
            continue;
        }

        const float gain = std::clamp(chunk.volume, 0.0f, 1.0f);
        if (gain < 0.995f) {
            for (std::int16_t& s : chunk.samples) {
                s = static_cast<std::int16_t>(std::lround(static_cast<float>(s) * gain));
            }
        }

        const bool want_specific = !chunk.output_device_name.empty() &&
                                   chunk.output_device_name != "System Default Audio Output";
        const UINT dev_id        = want_specific ? resolve_waveout_device_id(chunk.output_device_name) : WAVE_MAPPER;
        if (want_specific && dev_id == WAVE_MAPPER) {
            close_wave();
            const std::string err = std::format("Audio output device '{}' not available for TTS", chunk.output_device_name);
            core::log::warn("TTS", "{}", err);
            std::function<void()> notify_cb;
            {
                const std::lock_guard lock{mu_};
                last_error_ = err;
                notify_cb   = on_update_;
            }
            if (notify_cb) { notify_cb(); }
            continue;
        }

        if (hwo == nullptr || open_dev_id != dev_id || open_ch != chunk.channels || open_sr != chunk.sample_rate) {
            close_wave();
            WAVEFORMATEX wfx{};
            wfx.wFormatTag      = WAVE_FORMAT_PCM;
            wfx.nChannels       = chunk.channels;
            wfx.nSamplesPerSec  = chunk.sample_rate;
            wfx.wBitsPerSample  = 16;
            wfx.nBlockAlign     = static_cast<WORD>(wfx.nChannels * 2);
            wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

            const DWORD_PTR cb_arg = done_ev ? reinterpret_cast<DWORD_PTR>(done_ev) : 0;
            const DWORD     flags  = done_ev ? CALLBACK_EVENT : CALLBACK_NULL;
            if (::waveOutOpen(&hwo, dev_id, &wfx, cb_arg, 0, flags) != MMSYSERR_NOERROR || !hwo) {
                hwo = nullptr;
                core::log::warn("TTS", "Could not open Windows audio output device for TTS");
                continue;
            }
            open_dev_id = dev_id;
            open_ch     = chunk.channels;
            open_sr     = chunk.sample_rate;
        }

        WAVEHDR hdr{};
        hdr.lpData         = reinterpret_cast<LPSTR>(chunk.samples.data());
        hdr.dwBufferLength = static_cast<DWORD>(chunk.samples.size() * sizeof(std::int16_t));

        speaking_.store(true, std::memory_order_release);
        last_spoken_ms_.store(steady_ms_now(), std::memory_order_release);
        if (done_ev) { ::ResetEvent(done_ev); }

        if (::waveOutPrepareHeader(hwo, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR) {
            if (::waveOutWrite(hwo, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR) {
                HANDLE handles[2]{done_ev, static_cast<HANDLE>(play_wake_event_)};
                const DWORD n_handles = (done_ev && play_wake_event_) ? 2u : (done_ev ? 1u : 0u);
                while ((hdr.dwFlags & WHDR_DONE) == 0 &&
                       !stop_req_.load(std::memory_order_acquire) &&
                       !cancel_cur_.load(std::memory_order_acquire)) {
                    last_spoken_ms_.store(steady_ms_now(), std::memory_order_release);
                    if (n_handles > 0) {
                        (void)::WaitForMultipleObjects(n_handles, handles, FALSE, 120);
                    } else {
                        std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    }
                }
                if ((hdr.dwFlags & WHDR_DONE) == 0) {
                    (void)::waveOutReset(hwo);
                }
            }
            (void)::waveOutUnprepareHeader(hwo, &hdr, sizeof(hdr));
        }

        bool more_queued = false;
        {
            const std::lock_guard plock{play_mu_};
            more_queued = !play_queue_.empty();
        }
        if (!more_queued || cancel_cur_.load(std::memory_order_acquire)) {
            speaking_.store(false, std::memory_order_release);
        }
        last_spoken_ms_.store(steady_ms_now(), std::memory_order_release);
    }

    close_wave();
    speaking_.store(false, std::memory_order_release);
    if (done_ev) { ::CloseHandle(done_ev); }
}

bool TtsEngine::speak_sherpa_local(const TtsConfig& cfg, const Job& job, std::string& err_out)
{
    if (cfg.sherpa_dll_path.empty()) {
        err_out = "Sherpa-ONNX Audio Runtime is not installed (download in Models -> Local Engine Runtimes).";
        return false;
    }
    if (cfg.sherpa_model_dir.empty() || cfg.sherpa_model_id.empty()) {
        err_out = std::format("No local Sherpa TTS model installed for '{}'. Download one in Models -> Local TTS.",
                              job.lang_code);
        return false;
    }

    SherpaSynthStats stats{};
    bool             any_chunk = false;
    {
        const std::lock_guard lock{local_mu_};
        if (!sherpa_tts_.load_model(cfg.sherpa_dll_path,
                                    cfg.sherpa_model_dir,
                                    cfg.sherpa_model_id,
                                    cfg.sherpa_threads,
                                    cfg.sherpa_silence_scale,
                                    &err_out)) {
            return false;
        }

        const int sid = parse_speaker_id_or_default(cfg.voice, 0);
        const bool ok = sherpa_tts_.synthesize_streaming(
            job.text,
            job.lang_code,
            sid,
            cfg.speed,
            cfg.sherpa_silence_scale,
            cfg.sherpa_flow_steps,
            cfg.ref_audio_path,
            cfg.ref_text,
            [&](std::vector<std::int16_t> chunk, int sr) -> bool {
                if (stop_req_.load(std::memory_order_acquire) || cancel_cur_.load(std::memory_order_acquire)) {
                    return false;
                }
                any_chunk = true;
                enqueue_playback_chunk(PlayChunk{
                    .samples            = std::move(chunk),
                    .channels           = 1,
                    .sample_rate        = static_cast<std::uint32_t>(sr),
                    .volume             = cfg.volume,
                    .output_device_name = cfg.output_device_name,
                });
                return true;
            },
            &cancel_cur_,
            err_out,
            &stats);

        if (!ok) {
            return any_chunk && (stop_req_.load(std::memory_order_acquire) || cancel_cur_.load(std::memory_order_acquire));
        }
    }

    const double rtf = (stats.audio_s > 0.0) ? ((stats.total_ms / 1000.0) / stats.audio_s) : 0.0;
    core::log::info("TTS", "Sherpa ({}): TTFA={:.0f} ms, total={:.0f} ms, audio={:.2f} s (RTF={:.2f}, chunks={})",
                    cfg.sherpa_model_id, stats.ttfa_ms, stats.total_ms, stats.audio_s, rtf, stats.chunks);
    return true;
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
    return play_pcm_samples(std::move(pcm.samples), pcm.channels, pcm.sample_rate,
                            volume, output_device_name, err_out);
}

bool TtsEngine::play_pcm_samples(std::vector<std::int16_t> samples,
                                 std::uint16_t             channels,
                                 std::uint32_t             sample_rate,
                                 float                     volume,
                                 std::string_view          output_device_name,
                                 std::string&              err_out)
{
    if (samples.empty() || channels == 0 || sample_rate < 8000) {
        err_out = "TTS generated invalid or empty PCM buffer";
        return false;
    }
    const bool want_specific = !output_device_name.empty() && output_device_name != "System Default Audio Output";
    if (want_specific && resolve_waveout_device_id(output_device_name) == WAVE_MAPPER) {
        err_out = std::format("Audio output device '{}' not available for TTS", output_device_name);
        return false;
    }
    enqueue_playback_chunk(PlayChunk{
        .samples            = std::move(samples),
        .channels           = channels,
        .sample_rate        = sample_rate,
        .volume             = volume,
        .output_device_name = std::string{output_device_name},
    });
    return true;
}

} // namespace vrctt::audio
