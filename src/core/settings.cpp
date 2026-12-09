#include "core/settings.hpp"

#include "core/paths.hpp"
#include "core/text.hpp"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <format>

namespace vrctt::core {

const char* provider_display_name(TranslatorProvider p) noexcept
{
    switch (p) {
    case TranslatorProvider::opencode:          return "OpenCode Go";
    case TranslatorProvider::dashscope_qwen_mt: return "Alibaba Qwen-MT";
    case TranslatorProvider::dashscope_qwen:    return "Alibaba Qwen Chat";
    case TranslatorProvider::google_free:       return "Google Translate (Free)";
    case TranslatorProvider::local_llm:         return "Local GGUF";
    case TranslatorProvider::custom_openai:     return "Custom OpenAI API";
    case TranslatorProvider::deepl:             return "DeepL API";
    }
    return "OpenCode Go";
}

const char* provider_short_name(TranslatorProvider p) noexcept
{
    switch (p) {
    case TranslatorProvider::opencode:          return "OpenCode";
    case TranslatorProvider::dashscope_qwen_mt: return "Qwen-MT";
    case TranslatorProvider::dashscope_qwen:    return "Qwen Chat";
    case TranslatorProvider::google_free:       return "Google Free";
    case TranslatorProvider::local_llm:         return "Local GGUF";
    case TranslatorProvider::custom_openai:     return "Custom API";
    case TranslatorProvider::deepl:             return "DeepL";
    }
    return "OpenCode";
}

const char* fallback_display_name(FallbackProvider f) noexcept
{
    switch (f) {
    case FallbackProvider::none:        return "None";
    case FallbackProvider::local_llm:   return "Local GGUF";
    case FallbackProvider::google_free: return "Google Free";
    }
    return "None";
}

std::vector<LanguagePreset> parse_language_presets(std::string_view csv)
{
    std::vector<LanguagePreset> out;
    std::size_t                 pos = 0;
    while (pos < csv.size()) {
        std::size_t end = csv.find(',', pos);
        if (end == std::string_view::npos) { end = csv.size(); }
        const std::string_view item = text::trim(csv.substr(pos, end - pos));
        pos                         = end + 1;
        const std::size_t sep       = item.find(':');
        if (sep == std::string_view::npos || sep == 0 || sep + 1 >= item.size()) { continue; }
        std::string a = text::to_lower_ascii(text::trim(item.substr(0, sep)));
        std::string b = text::to_lower_ascii(text::trim(item.substr(sep + 1)));
        if (a.empty() || b.empty()) { continue; }
        bool dup = false;
        for (const auto& ex : out) {
            if (ex.my_lang == a && ex.target_lang == b) { dup = true; break; }
        }
        if (!dup) {
            out.push_back({std::move(a), std::move(b)});
            if (out.size() >= 6) { break; }
        }
    }
    if (out.empty()) {
        out = {{"ru", "ja"}, {"ru", "en"}, {"en", "ja"}};
    }
    return out;
}

std::string serialize_language_presets(const std::vector<LanguagePreset>& presets)
{
    std::string out;
    for (std::size_t i = 0; i < presets.size(); ++i) {
        if (i > 0) { out.push_back(','); }
        out += presets[i].my_lang + ":" + presets[i].target_lang;
    }
    return out;
}

namespace {

std::string sanitize_pipe_field(std::string_view s)
{
    std::string out{s};
    for (char& ch : out) {
        if (ch == '|' || ch == '\r' || ch == '\n') { ch = ' '; }
    }
    return out;
}

std::string encode_pair_profile(const LanguagePairProfile& p)
{
    return std::format("{}|{}|{}|{}|{}|{}|{}|{}|{}",
                       sanitize_pipe_field(p.pair_key),
                       static_cast<int>(p.tone),
                       static_cast<int>(p.chatbox_format),
                       p.show_back_check ? 1 : 0,
                       sanitize_pipe_field(p.mic_asr_id),
                       sanitize_pipe_field(p.peer_asr_id),
                       sanitize_pipe_field(p.tts_voice),
                       p.tts_provider,
                       sanitize_pipe_field(p.tts_model_id));
}

bool decode_pair_profile(std::string_view raw, LanguagePairProfile& out)
{
    std::vector<std::string_view> parts;
    std::size_t                   pos = 0;
    while (pos <= raw.size()) {
        std::size_t bar = raw.find('|', pos);
        if (bar == std::string_view::npos) {
            parts.push_back(raw.substr(pos));
            break;
        }
        parts.push_back(raw.substr(pos, bar - pos));
        pos = bar + 1;
    }
    if (parts.size() < 6 || parts[0].empty()) { return false; }

    auto parse_int = [](std::string_view v, int def) {
        int val = def;
        if (v.empty()) { return def; }
        int sign = 1;
        std::size_t i = 0;
        if (v[0] == '-') { sign = -1; i = 1; }
        int acc = 0;
        bool any = false;
        for (; i < v.size(); ++i) {
            if (v[i] < '0' || v[i] > '9') { return def; }
            acc = acc * 10 + (v[i] - '0');
            any = true;
        }
        return any ? sign * acc : val;
    };

    out.pair_key       = std::string{parts[0]};
    out.tone           = static_cast<TonePreset>(std::clamp(parse_int(parts[1], 0), 0, 3));
    out.chatbox_format = static_cast<ChatboxFormat>(std::clamp(parse_int(parts[2], 0), 0, 1));
    out.show_back_check = parse_int(parts[3], 1) != 0;
    out.mic_asr_id     = std::string{parts[4]};
    out.peer_asr_id    = std::string{parts[5]};
    out.tts_voice      = (parts.size() >= 7) ? std::string{parts[6]} : std::string{};
    out.tts_provider   = (parts.size() >= 8) ? std::clamp(parse_int(parts[7], -1), -1, 4) : -1;
    out.tts_model_id   = (parts.size() >= 9) ? std::string{parts[8]} : std::string{};
    return true;
}

std::string encode_vr_transform(const VrTransformConfig& t)
{
    return std::format("{:.4f}|{:.4f}|{:.4f}|{:.2f}|{:.2f}|{:.2f}|{:.3f}|{:.3f}",
                       t.pos_x, t.pos_y, t.pos_z,
                       t.rot_pitch, t.rot_yaw, t.rot_roll,
                       t.width_m, t.curvature);
}

bool decode_vr_transform(std::string_view raw, VrTransformConfig& out)
{
    std::vector<std::string_view> parts;
    std::size_t                   pos = 0;
    while (pos <= raw.size()) {
        std::size_t bar = raw.find('|', pos);
        if (bar == std::string_view::npos) {
            parts.push_back(raw.substr(pos));
            break;
        }
        parts.push_back(raw.substr(pos, bar - pos));
        pos = bar + 1;
    }
    if (parts.size() < 8) { return false; }

    auto parse_f = [](std::string_view sv, float& dst) -> bool {
        float val = 0.0f;
        const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
        if (ec != std::errc{} || ptr != sv.data() + sv.size()) { return false; }
        dst = val;
        return true;
    };

    VrTransformConfig t{};
    if (!parse_f(parts[0], t.pos_x) || !parse_f(parts[1], t.pos_y) || !parse_f(parts[2], t.pos_z) ||
        !parse_f(parts[3], t.rot_pitch) || !parse_f(parts[4], t.rot_yaw) || !parse_f(parts[5], t.rot_roll) ||
        !parse_f(parts[6], t.width_m) || !parse_f(parts[7], t.curvature)) {
        return false;
    }
    t.pos_x     = std::clamp(t.pos_x, -5.0f, 5.0f);
    t.pos_y     = std::clamp(t.pos_y, -3.0f, 5.0f);
    t.pos_z     = std::clamp(t.pos_z, -5.0f, 5.0f);
    t.rot_pitch = std::clamp(t.rot_pitch, -180.0f, 180.0f);
    t.rot_yaw   = std::clamp(t.rot_yaw, -180.0f, 180.0f);
    t.rot_roll  = std::clamp(t.rot_roll, -180.0f, 180.0f);
    t.width_m   = std::clamp(t.width_m, 0.12f, 2.50f);
    t.curvature = std::clamp(t.curvature, 0.0f, 0.85f);
    out         = t;
    return true;
}

} // namespace

void Settings::apply_performance_profile(int profile, unsigned logical_cpus)
{
    perf_profile = std::clamp(profile, 0, 2);
    const unsigned cpus = std::max(2u, logical_cpus);
    if (perf_profile == 1) {
        // VRChat Low-Lag: protect VRChat's single main thread and GPU frame pacing above all else.
        whisper_dynamic_ctx       = true;
        whisper_beam_size         = 1;
        live_partial_preview      = false;
        pause_partials_in_vrchat  = true;
        low_priority_ai           = true;
        reserve_vrchat_cores      = true;
        whisper_threads           = static_cast<int>(std::clamp(cpus / 3u, 2u, 4u));
        local_llm_threads         = static_cast<int>(std::clamp(cpus / 3u, 2u, 4u));
        tts_sherpa_threads        = 2;
        local_llm_idle_unload_min = 3;
    } else if (perf_profile == 2) {
        // Max Speed: lowest end-to-end latency for benchmarking or high-end PCs.
        whisper_dynamic_ctx       = true;
        whisper_beam_size         = 1;
        live_partial_preview      = true;
        pause_partials_in_vrchat  = false;
        low_priority_ai           = false;
        reserve_vrchat_cores      = false;
        whisper_threads           = static_cast<int>(std::clamp(cpus / 2u, 4u, 8u));
        local_llm_threads         = static_cast<int>(std::clamp(cpus / 2u, 4u, 8u));
        tts_sherpa_threads        = static_cast<int>(std::clamp(cpus / 2u, 4u, 6u));
        local_llm_idle_unload_min = 0;
    } else {
        // Balanced (default): fast + clean accuracy + smooth with VRChat.
        whisper_dynamic_ctx       = true;
        whisper_beam_size         = 1;
        live_partial_preview      = true;
        pause_partials_in_vrchat  = true;
        low_priority_ai           = true;
        reserve_vrchat_cores      = true;
        whisper_threads           = static_cast<int>(std::clamp(cpus / 2u, 2u, 6u));
        local_llm_threads         = static_cast<int>(std::clamp(cpus / 2u, 2u, 6u));
        tts_sherpa_threads        = static_cast<int>(std::clamp(cpus / 3u, 2u, 4u));
        local_llm_idle_unload_min = 5;
    }
}

void Settings::save_current_pair_profile()
{
    if (!per_pair_profiles || my_language.empty() || target_language.empty()) { return; }
    const std::string key = my_language + ":" + target_language;
    LanguagePairProfile prof{};
    prof.pair_key        = key;
    prof.tone            = tone;
    prof.chatbox_format  = chatbox_format;
    prof.show_back_check = show_back_check;
    prof.mic_asr_id      = active_whisper_id;
    prof.peer_asr_id     = active_peer_asr_id;
    prof.tts_voice       = tts_voice;
    prof.tts_provider    = tts_provider;
    prof.tts_model_id    = tts_sherpa_model_id;

    for (auto& existing : pair_profiles) {
        if (existing.pair_key == key) {
            existing = std::move(prof);
            return;
        }
    }
    if (pair_profiles.size() >= 32) { pair_profiles.erase(pair_profiles.begin()); }
    pair_profiles.push_back(std::move(prof));
}

bool Settings::apply_pair_profile(std::string_view my_lang, std::string_view target_lang)
{
    if (!per_pair_profiles) { return false; }
    const std::string key = std::string{my_lang} + ":" + std::string{target_lang};
    for (const auto& prof : pair_profiles) {
        if (prof.pair_key == key) {
            tone            = prof.tone;
            chatbox_format  = prof.chatbox_format;
            show_back_check = prof.show_back_check;
            if (!prof.mic_asr_id.empty()) { active_whisper_id = prof.mic_asr_id; }
            active_peer_asr_id = prof.peer_asr_id;
            tts_voice          = prof.tts_voice;
            if (prof.tts_provider >= 0) {
                tts_provider        = prof.tts_provider;
                tts_sherpa_model_id = prof.tts_model_id;
            }
            return true;
        }
    }
    return false;
}

void Settings::scrub_deleted_asr_model(std::string_view deleted_id)
{
    if (deleted_id.empty()) { return; }
    for (auto& prof : pair_profiles) {
        if (prof.mic_asr_id == deleted_id)  { prof.mic_asr_id.clear(); }
        if (prof.peer_asr_id == deleted_id) { prof.peer_asr_id.clear(); }
    }
}

void Settings::scrub_deleted_tts_model(std::string_view deleted_id)
{
    if (deleted_id.empty()) { return; }
    if (tts_sherpa_model_id == deleted_id) { tts_sherpa_model_id.clear(); }
    for (auto& prof : pair_profiles) {
        if (prof.tts_model_id == deleted_id) { prof.tts_model_id.clear(); }
    }
}

bool Settings::load(std::string_view path)
{
    strata::config cfg;
    if (!cfg.load_file(path)) { return false; }

    window_w     = std::clamp(cfg.get_int("window", "width", window_w), 760, 3840);
    window_h     = std::clamp(cfg.get_int("window", "height", window_h), 480, 2160);
    ui_scale_pct = std::clamp(cfg.get_int("window", "scale_pct", ui_scale_pct), 75, 200);
    show_hud     = cfg.get_bool("hud", "show", show_hud);
    hud_click_through = cfg.get_bool("hud", "click_through", hud_click_through);
    hud_auto_scroll   = cfg.get_bool("hud", "auto_scroll", hud_auto_scroll);
    hud_font_delta    = std::clamp(cfg.get_int("hud", "font_delta", hud_font_delta), -1, 1);
    live_auto_scroll  = cfg.get_bool("window", "live_auto_scroll", live_auto_scroll);
    live_compact_mode = cfg.get_bool("window", "live_compact_mode", live_compact_mode);
    voice_typing_mode = cfg.get_bool("window", "voice_typing_mode", voice_typing_mode);
    hud_x        = std::clamp(cfg.get_int("hud", "x", hud_x), -16384, 16384);
    hud_y        = std::clamp(cfg.get_int("hud", "y", hud_y), -8192, 8192);
    hud_w        = std::clamp(cfg.get_int("hud", "w", hud_w), 260, 2560);
    hud_h        = std::clamp(cfg.get_int("hud", "h", hud_h), 120, 1440);
    hud_opacity  = std::clamp(cfg.get_float("hud", "opacity", hud_opacity), 0.25f, 1.0f);

    vr_overlay_enabled = cfg.get_bool("vr_overlay", "enabled", vr_overlay_enabled);
    vr_overlay_anchor  = static_cast<VrAnchorMode>(
        std::clamp(cfg.get_int("vr_overlay", "anchor", static_cast<int>(vr_overlay_anchor)), 0, 4));
    vr_overlay_opacity          = std::clamp(cfg.get_float("vr_overlay", "opacity", vr_overlay_opacity), 0.15f, 1.0f);
    vr_overlay_font_delta       = std::clamp(cfg.get_int("vr_overlay", "font_delta", vr_overlay_font_delta), -1, 1);
    vr_overlay_gaze_fade        = cfg.get_bool("vr_overlay", "gaze_fade", vr_overlay_gaze_fade);
    vr_overlay_gaze_min_opacity = std::clamp(cfg.get_float("vr_overlay", "gaze_min_opacity", vr_overlay_gaze_min_opacity), 0.0f, 0.90f);
    vr_overlay_smooth_speed     = std::clamp(cfg.get_float("vr_overlay", "smooth_speed", vr_overlay_smooth_speed), 1.0f, 20.0f);
    vr_overlay_auto_hide_sec    = std::clamp(cfg.get_int("vr_overlay", "auto_hide_sec", vr_overlay_auto_hide_sec), 0, 120);
    vr_overlay_world_grab       = cfg.get_bool("vr_overlay", "world_grab", vr_overlay_world_grab);
    for (std::size_t i = 0; i < vr_transforms.size(); ++i) {
        const auto raw = cfg.get("vr_overlay", std::format("anchor_{}", i));
        VrTransformConfig parsed{};
        if (!raw.empty() && decode_vr_transform(raw, parsed)) {
            vr_transforms[i] = parsed;
        }
    }

    mic_device_id     = std::string{cfg.get("audio", "mic_device_id", mic_device_id)};
    speaker_device_id = std::string{cfg.get("audio", "speaker_device_id", speaker_device_id)};
    mic_enabled       = cfg.get_bool("audio", "mic_enabled", mic_enabled);
    peer_enabled      = cfg.get_bool("audio", "peer_enabled", peer_enabled);
    prefer_vrchat_process_loopback = cfg.get_bool("audio", "prefer_process_loopback", prefer_vrchat_process_loopback);
    allow_speaker_fallback         = cfg.get_bool("audio", "allow_speaker_fallback", allow_speaker_fallback);
    if (auto p = cfg.get("audio", "target_process", target_process_name); !p.empty()) {
        target_process_name = std::string{p};
    }
    mic_mode = static_cast<MicCaptureMode>(std::clamp(cfg.get_int("audio", "mic_mode", static_cast<int>(mic_mode)), 0, 2));
    if (auto s = cfg.get("audio", "ptt_chord"); !s.empty()) {
        strata::key_chord c{};
        if (strata::chord_from_string(s, c)) { ptt_chord = c; }
    }
    mic_gain               = std::clamp(cfg.get_float("audio", "mic_gain", mic_gain), 0.1f, 4.0f);
    peer_gain              = std::clamp(cfg.get_float("audio", "peer_gain", peer_gain), 0.1f, 4.0f);
    mic_noise_suppression  = std::clamp(cfg.get_int("audio", "mic_noise_suppression", mic_noise_suppression), 0, 3);
    peer_noise_suppression = std::clamp(cfg.get_int("audio", "peer_noise_suppression", peer_noise_suppression), 0, 3);
    vad_threshold          = std::clamp(cfg.get_float("audio", "vad_threshold", vad_threshold), 0.15f, 0.90f);
    peer_vad_threshold    = std::clamp(cfg.get_float("audio", "peer_vad_threshold", peer_vad_threshold), 0.15f, 0.90f);
    echo_guard_enabled    = cfg.get_bool("audio", "echo_guard_enabled", echo_guard_enabled);
    echo_guard_boost      = std::clamp(cfg.get_float("audio", "echo_guard_boost", echo_guard_boost), 0.05f, 0.50f);
    peer_auto_detect_lang = cfg.get_bool("audio", "peer_auto_detect_lang", peer_auto_detect_lang);
    vad_min_silence_ms      = std::clamp(cfg.get_int("audio", "vad_min_silence_ms", vad_min_silence_ms), 150, 1500);
    peer_vad_min_silence_ms = std::clamp(cfg.get_int("audio", "peer_vad_min_silence_ms", peer_vad_min_silence_ms), 180, 1500);
    vad_min_speech_ms  = std::clamp(cfg.get_int("audio", "vad_min_speech_ms", vad_min_speech_ms), 80, 800);
    vad_max_speech_ms  = std::clamp(cfg.get_int("audio", "vad_max_speech_ms", vad_max_speech_ms), 3000, 20000);
    adaptive_endpoint       = cfg.get_bool("audio", "adaptive_endpoint", adaptive_endpoint);
    peer_auto_gain          = cfg.get_bool("audio", "peer_auto_gain", peer_auto_gain);
    peer_center_focus       = std::clamp(cfg.get_int("audio", "peer_center_focus", peer_center_focus), 0, 2);
    peer_dpdfnet_enabled    = cfg.get_bool("audio", "peer_dpdfnet_enabled", peer_dpdfnet_enabled);
    peer_ced_tagger_enabled = cfg.get_bool("audio", "peer_ced_tagger_enabled", peer_ced_tagger_enabled);
    peer_skip_pure_sfx      = cfg.get_bool("audio", "peer_skip_pure_sfx", peer_skip_pure_sfx);
    gtcrn_mic_denoiser      = cfg.get_bool("audio", "gtcrn_mic_denoiser", gtcrn_mic_denoiser);
    sync_vrchat_mute   = cfg.get_bool("audio", "sync_vrchat_mute", sync_vrchat_mute);

    if (auto w = cfg.get("asr", "whisper_id", active_whisper_id); !w.empty()) { active_whisper_id = std::string{w}; }
    active_peer_asr_id = std::string{cfg.get("asr", "peer_asr_id", active_peer_asr_id)};
    if (auto v = cfg.get("asr", "vad_id", active_vad_id); !v.empty()) { active_vad_id = std::string{v}; }
    whisper_use_gpu          = cfg.get_bool("asr", "use_gpu", whisper_use_gpu);
    whisper_gpu_device       = std::clamp(cfg.get_int("asr", "gpu_device", whisper_gpu_device), -1, 15);
    whisper_dynamic_ctx      = cfg.get_bool("asr", "dynamic_ctx", whisper_dynamic_ctx);
    whisper_beam_size        = std::clamp(cfg.get_int("asr", "beam_size", whisper_beam_size), 1, 3);
    asr_rolling_context      = cfg.get_bool("asr", "rolling_context", asr_rolling_context);
    whisper_threads          = std::clamp(cfg.get_int("asr", "threads", whisper_threads), 1, 16);
    live_partial_preview     = cfg.get_bool("asr", "live_partial_preview", live_partial_preview);
    pause_partials_in_vrchat = cfg.get_bool("asr", "pause_partials_in_vrchat", pause_partials_in_vrchat);

    perf_profile              = std::clamp(cfg.get_int("perf", "profile", perf_profile), 0, 2);
    low_priority_ai           = cfg.get_bool("perf", "low_priority_ai", low_priority_ai);
    reserve_vrchat_cores      = cfg.get_bool("perf", "reserve_vrchat_cores", reserve_vrchat_cores);
    local_llm_gpu_device      = std::clamp(cfg.get_int("perf", "local_llm_gpu_device", local_llm_gpu_device), -1, 15);
    local_llm_threads         = std::clamp(cfg.get_int("perf", "local_llm_threads", local_llm_threads), 1, 16);
    local_llm_idle_unload_min = std::clamp(cfg.get_int("perf", "local_llm_idle_unload_min", local_llm_idle_unload_min), 0, 60);

    if (auto ml = cfg.get("translate", "my_language", my_language); !ml.empty()) { my_language = std::string{ml}; }
    if (auto tl = cfg.get("translate", "target_language", target_language); !tl.empty()) { target_language = std::string{tl}; }
    if (auto lp = cfg.get("translate", "language_presets", language_presets); !lp.empty()) {
        language_presets = std::string{lp};
    }
    per_pair_profiles = cfg.get_bool("translate", "per_pair_profiles", per_pair_profiles);
    pair_profiles.clear();
    const int pcount = std::clamp(cfg.get_int("pair_profiles", "count", 0), 0, 32);
    for (int i = 0; i < pcount; ++i) {
        const std::string k   = std::format("p{}", i);
        const auto        raw = cfg.get("pair_profiles", k);
        LanguagePairProfile prof{};
        if (!raw.empty() && decode_pair_profile(raw, prof)) {
            pair_profiles.push_back(std::move(prof));
        }
    }
    translator_mode = static_cast<TranslatorMode>(
        std::clamp(cfg.get_int("translate", "mode", static_cast<int>(translator_mode)), 0, 3));
    if (!cfg.get("translate", "primary_provider").empty()) {
        primary_provider = static_cast<TranslatorProvider>(
            std::clamp(cfg.get_int("translate", "primary_provider", static_cast<int>(primary_provider)), 0, 6));
        fallback_provider = static_cast<FallbackProvider>(
            std::clamp(cfg.get_int("translate", "fallback_provider", static_cast<int>(fallback_provider)), 0, 2));
    } else {
        // Migrate legacy TranslatorMode seamlessly.
        switch (translator_mode) {
        case TranslatorMode::local_only:
            primary_provider  = TranslatorProvider::local_llm;
            fallback_provider = FallbackProvider::none;
            break;
        case TranslatorMode::cloud_only:
            primary_provider  = TranslatorProvider::opencode;
            fallback_provider = FallbackProvider::none;
            break;
        case TranslatorMode::custom_api:
            primary_provider  = TranslatorProvider::custom_openai;
            fallback_provider = FallbackProvider::local_llm;
            break;
        case TranslatorMode::cloud_first:
        default:
            primary_provider  = TranslatorProvider::opencode;
            fallback_provider = FallbackProvider::local_llm;
            break;
        }
    }
    if (auto l = cfg.get("translate", "local_llm_id", active_local_llm_id); !l.empty()) {
        // Migrate removed/redundant local GGUF IDs cleanly to their direct successors.
        if (l == "hymt3-1.8b-q8" || l == "qwen3.5-2b-q4") {
            active_local_llm_id = "hymt3-1.8b-q4";
        } else if (l == "hymt3-30b-a3b-q4") {
            active_local_llm_id = "hymt3-7b-q4";
        } else if (l == "plamo-3-translate-8b-q4") {
            active_local_llm_id = "plamo-3-translate-2b-q4";
        } else if (l == "tiny-aya-global-q4") {
            active_local_llm_id = "gemma-4-e2b-it-q4";
        } else if (l == "qwen3.5-0.8b-q4") {
            active_local_llm_id = "plamo-3-translate-0.8b-q4";
        } else if (l == "qwen3.5-9b-q4") {
            active_local_llm_id = "qwen3.5-4b-q4";
        } else {
            active_local_llm_id = std::string{l};
        }
    }
    local_llm_gpu        = cfg.get_bool("translate", "local_llm_gpu", local_llm_gpu);
    local_llm_gpu_layers = std::clamp(cfg.get_int("translate", "local_llm_gpu_layers", local_llm_gpu_layers), 0, 99);
    local_llm_port       = std::clamp(cfg.get_int("translate", "local_llm_port", local_llm_port), 1024, 65535);
    cloud_timeout_ms     = std::clamp(cfg.get_int("translate", "cloud_timeout_ms", cloud_timeout_ms), 1000, 15000);
    context_turns        = std::clamp(cfg.get_int("translate", "context_turns", context_turns), 0, 12);
    tone                 = static_cast<TonePreset>(std::clamp(cfg.get_int("translate", "tone", static_cast<int>(tone)), 0, 3));
    gender               = static_cast<SpeakerGender>(std::clamp(cfg.get_int("translate", "gender", static_cast<int>(gender)), 0, 2));
    show_back_check           = cfg.get_bool("translate", "show_back_check", show_back_check);
    translation_cache_enabled = cfg.get_bool("translate", "cache_enabled", translation_cache_enabled);
    use_custom_prompt         = cfg.get_bool("translate", "use_custom_prompt", use_custom_prompt);
    custom_system_prompt      = std::string{cfg.get("translate", "custom_system_prompt", custom_system_prompt)};

    osc_enabled          = cfg.get_bool("osc", "enabled", osc_enabled);
    osc_query_enabled    = cfg.get_bool("osc", "osc_query", osc_query_enabled);
    if (auto h = cfg.get("osc", "host", osc_host); !h.empty()) { osc_host = std::string{h}; }
    osc_send_port        = std::clamp(cfg.get_int("osc", "send_port", osc_send_port), 1, 65535);
    osc_recv_port        = std::clamp(cfg.get_int("osc", "recv_port", osc_recv_port), 1, 65535);
    osc_typing_indicator = cfg.get_bool("osc", "typing_indicator", osc_typing_indicator);
    osc_play_sfx         = cfg.get_bool("osc", "play_sfx", osc_play_sfx);
    osc_auto_clear_sec   = std::clamp(cfg.get_int("osc", "auto_clear_sec", osc_auto_clear_sec), 0, 120);
    chatbox_format       = static_cast<ChatboxFormat>(
        std::clamp(cfg.get_int("osc", "chatbox_format", static_cast<int>(chatbox_format)), 0, 1));

    tts_provider      = std::clamp(cfg.get_int("tts", "provider", tts_provider), 0, 4);
    tts_direction     = std::clamp(cfg.get_int("tts", "direction", tts_direction), 0, 2);
    tts_setup_mode    = std::clamp(cfg.get_int("tts", "setup_mode", tts_setup_mode), 0, 1);
    tts_voice         = std::string{cfg.get("tts", "voice", tts_voice)};
    if (auto u = cfg.get("tts", "openai_url", tts_openai_url); !u.empty()) { tts_openai_url = std::string{u}; }
    if (auto m = cfg.get("tts", "openai_model", tts_openai_model); !m.empty()) { tts_openai_model = std::string{m}; }
    if (auto v = cfg.get("tts", "voicevox_url", tts_voicevox_url); !v.empty()) { tts_voicevox_url = std::string{v}; }
    tts_output_device        = std::string{cfg.get("tts", "output_device", tts_output_device)};
    tts_volume               = std::clamp(cfg.get_float("tts", "volume", tts_volume), 0.0f, 1.0f);
    tts_speed                = std::clamp(cfg.get_float("tts", "speed", tts_speed), 0.6f, 1.6f);
    tts_voicevox_intonation     = std::clamp(cfg.get_float("tts", "voicevox_intonation", tts_voicevox_intonation), 0.5f, 1.6f);
    tts_voicevox_pitch          = std::clamp(cfg.get_float("tts", "voicevox_pitch", tts_voicevox_pitch), -0.15f, 0.15f);
    tts_voicevox_pause_scale    = std::clamp(cfg.get_float("tts", "voicevox_pause_scale", tts_voicevox_pause_scale), 0.5f, 2.0f);
    tts_voicevox_tempo_dynamics = std::clamp(cfg.get_float("tts", "voicevox_tempo_dynamics", tts_voicevox_tempo_dynamics), 0.5f, 2.0f);
    tts_voicevox_upspeak        = cfg.get_bool("tts", "voicevox_upspeak", tts_voicevox_upspeak);
    tts_sherpa_model_id      = std::string{cfg.get("tts", "sherpa_model_id", tts_sherpa_model_id)};
    tts_sherpa_threads       = std::clamp(cfg.get_int("tts", "sherpa_threads", tts_sherpa_threads), 1, 8);
    tts_sherpa_steps         = std::clamp(cfg.get_int("tts", "sherpa_steps", tts_sherpa_steps), 1, 16);
    tts_sherpa_silence_scale = std::clamp(cfg.get_float("tts", "sherpa_silence_scale", tts_sherpa_silence_scale), 0.0f, 1.0f);
    tts_ref_audio_path       = std::string{cfg.get("tts", "ref_audio_path", tts_ref_audio_path)};
    tts_ref_text             = std::string{cfg.get("tts", "ref_text", tts_ref_text)};
    tts_wait_for_peer_silence = cfg.get_bool("tts", "wait_for_peer_silence", tts_wait_for_peer_silence);
    tts_mic_passthrough      = cfg.get_bool("tts", "mic_passthrough", tts_mic_passthrough);
    tts_passthrough_hotkey_enabled = cfg.get_bool("tts", "passthrough_hotkey_enabled", tts_passthrough_hotkey_enabled);
    if (auto ch = cfg.get("tts", "passthrough_chord", {}); !ch.empty()) {
        strata::key_chord parsed{};
        if (strata::chord_from_string(ch, parsed)) { tts_passthrough_chord = parsed; }
    }
    tts_sidecar_enabled         = cfg.get_bool("tts", "sidecar_enabled", tts_sidecar_enabled);
    tts_sidecar_exe             = std::string{cfg.get("tts", "sidecar_exe", tts_sidecar_exe)};
    tts_sidecar_args            = std::string{cfg.get("tts", "sidecar_args", tts_sidecar_args)};
    tts_sidecar_health_url      = std::string{cfg.get("tts", "sidecar_health_url", tts_sidecar_health_url)};
    tts_sidecar_idle_unload_min = std::clamp(cfg.get_int("tts", "sidecar_idle_unload_min", tts_sidecar_idle_unload_min), 0, 60);

    file_log_enabled   = cfg.get_bool("logs", "file_log", file_log_enabled);
    save_session_jsonl = cfg.get_bool("logs", "save_session_jsonl", save_session_jsonl);

    recorder_ring_enabled        = cfg.get_bool("recorder", "ring_enabled", recorder_ring_enabled);
    recorder_ring_seconds        = std::clamp(cfg.get_int("recorder", "ring_seconds", recorder_ring_seconds), 15, 90);
    recorder_include_mic         = cfg.get_bool("recorder", "include_mic", recorder_include_mic);
    recorder_clip_hotkey_enabled = cfg.get_bool("recorder", "clip_hotkey_enabled", recorder_clip_hotkey_enabled);
    if (auto ch = cfg.get("recorder", "clip_chord", {}); !ch.empty()) {
        strata::key_chord parsed{};
        if (strata::chord_from_string(ch, parsed)) { recorder_clip_chord = parsed; }
    }
    recorder_session_quality = std::clamp(cfg.get_int("recorder", "session_quality", recorder_session_quality), 0, 1);
    recorder_max_disk_mb     = std::clamp(cfg.get_int("recorder", "max_disk_mb", recorder_max_disk_mb), 128, 65536);
    return true;
}

bool Settings::save(std::string_view path) const
{
    const std::filesystem::path p{text::widen(path)};
    if (p.has_parent_path()) { (void)paths::ensure_dir(text::narrow(p.parent_path().wstring())); }

    strata::config cfg;
    cfg.set_int("window", "width", window_w);
    cfg.set_int("window", "height", window_h);
    cfg.set_int("window", "scale_pct", ui_scale_pct);
    cfg.set_bool("window", "live_auto_scroll", live_auto_scroll);
    cfg.set_bool("window", "live_compact_mode", live_compact_mode);
    cfg.set_bool("window", "voice_typing_mode", voice_typing_mode);

    cfg.set_bool("hud", "show", show_hud);
    cfg.set_bool("hud", "click_through", hud_click_through);
    cfg.set_bool("hud", "auto_scroll", hud_auto_scroll);
    cfg.set_int("hud", "font_delta", hud_font_delta);
    cfg.set_int("hud", "x", hud_x);
    cfg.set_int("hud", "y", hud_y);
    cfg.set_int("hud", "w", hud_w);
    cfg.set_int("hud", "h", hud_h);
    cfg.set_float("hud", "opacity", hud_opacity);

    cfg.set_bool("vr_overlay", "enabled", vr_overlay_enabled);
    cfg.set_int("vr_overlay", "anchor", static_cast<int>(vr_overlay_anchor));
    cfg.set_float("vr_overlay", "opacity", vr_overlay_opacity);
    cfg.set_int("vr_overlay", "font_delta", vr_overlay_font_delta);
    cfg.set_bool("vr_overlay", "gaze_fade", vr_overlay_gaze_fade);
    cfg.set_float("vr_overlay", "gaze_min_opacity", vr_overlay_gaze_min_opacity);
    cfg.set_float("vr_overlay", "smooth_speed", vr_overlay_smooth_speed);
    cfg.set_int("vr_overlay", "auto_hide_sec", vr_overlay_auto_hide_sec);
    cfg.set_bool("vr_overlay", "world_grab", vr_overlay_world_grab);
    for (std::size_t i = 0; i < vr_transforms.size(); ++i) {
        cfg.set("vr_overlay", std::format("anchor_{}", i), encode_vr_transform(vr_transforms[i]));
    }

    cfg.set("audio", "mic_device_id", mic_device_id);
    cfg.set("audio", "speaker_device_id", speaker_device_id);
    cfg.set_bool("audio", "mic_enabled", mic_enabled);
    cfg.set_bool("audio", "peer_enabled", peer_enabled);
    cfg.set_bool("audio", "prefer_process_loopback", prefer_vrchat_process_loopback);
    cfg.set_bool("audio", "allow_speaker_fallback", allow_speaker_fallback);
    cfg.set("audio", "target_process", target_process_name);
    cfg.set_int("audio", "mic_mode", static_cast<int>(mic_mode));
    cfg.set("audio", "ptt_chord", strata::chord_to_string(ptt_chord));
    cfg.set_float("audio", "mic_gain", mic_gain);
    cfg.set_float("audio", "peer_gain", peer_gain);
    cfg.set_int("audio", "mic_noise_suppression", mic_noise_suppression);
    cfg.set_int("audio", "peer_noise_suppression", peer_noise_suppression);
    cfg.set_float("audio", "vad_threshold", vad_threshold);
    cfg.set_float("audio", "peer_vad_threshold", peer_vad_threshold);
    cfg.set_bool("audio", "echo_guard_enabled", echo_guard_enabled);
    cfg.set_float("audio", "echo_guard_boost", echo_guard_boost);
    cfg.set_bool("audio", "peer_auto_detect_lang", peer_auto_detect_lang);
    cfg.set_int("audio", "vad_min_silence_ms", vad_min_silence_ms);
    cfg.set_int("audio", "peer_vad_min_silence_ms", peer_vad_min_silence_ms);
    cfg.set_int("audio", "vad_min_speech_ms", vad_min_speech_ms);
    cfg.set_int("audio", "vad_max_speech_ms", vad_max_speech_ms);
    cfg.set_bool("audio", "adaptive_endpoint", adaptive_endpoint);
    cfg.set_bool("audio", "peer_auto_gain", peer_auto_gain);
    cfg.set_int("audio", "peer_center_focus", peer_center_focus);
    cfg.set_bool("audio", "peer_dpdfnet_enabled", peer_dpdfnet_enabled);
    cfg.set_bool("audio", "peer_ced_tagger_enabled", peer_ced_tagger_enabled);
    cfg.set_bool("audio", "peer_skip_pure_sfx", peer_skip_pure_sfx);
    cfg.set_bool("audio", "gtcrn_mic_denoiser", gtcrn_mic_denoiser);
    cfg.set_bool("audio", "sync_vrchat_mute", sync_vrchat_mute);

    cfg.set("asr", "whisper_id", active_whisper_id);
    cfg.set("asr", "peer_asr_id", active_peer_asr_id);
    cfg.set("asr", "vad_id", active_vad_id);
    cfg.set_bool("asr", "use_gpu", whisper_use_gpu);
    cfg.set_int("asr", "gpu_device", whisper_gpu_device);
    cfg.set_bool("asr", "dynamic_ctx", whisper_dynamic_ctx);
    cfg.set_int("asr", "beam_size", whisper_beam_size);
    cfg.set_bool("asr", "rolling_context", asr_rolling_context);
    cfg.set_int("asr", "threads", whisper_threads);
    cfg.set_bool("asr", "live_partial_preview", live_partial_preview);
    cfg.set_bool("asr", "pause_partials_in_vrchat", pause_partials_in_vrchat);

    cfg.set_int("perf", "profile", perf_profile);
    cfg.set_bool("perf", "low_priority_ai", low_priority_ai);
    cfg.set_bool("perf", "reserve_vrchat_cores", reserve_vrchat_cores);
    cfg.set_int("perf", "local_llm_gpu_device", local_llm_gpu_device);
    cfg.set_int("perf", "local_llm_threads", local_llm_threads);
    cfg.set_int("perf", "local_llm_idle_unload_min", local_llm_idle_unload_min);

    cfg.set("translate", "my_language", my_language);
    cfg.set("translate", "target_language", target_language);
    cfg.set("translate", "language_presets", language_presets);
    cfg.set_bool("translate", "per_pair_profiles", per_pair_profiles);
    cfg.set_int("pair_profiles", "count", static_cast<int>(pair_profiles.size()));
    for (std::size_t i = 0; i < pair_profiles.size(); ++i) {
        cfg.set("pair_profiles", std::format("p{}", i), encode_pair_profile(pair_profiles[i]));
    }
    cfg.set_int("translate", "mode", static_cast<int>(translator_mode));
    cfg.set_int("translate", "primary_provider", static_cast<int>(primary_provider));
    cfg.set_int("translate", "fallback_provider", static_cast<int>(fallback_provider));
    cfg.set("translate", "local_llm_id", active_local_llm_id);
    cfg.set_bool("translate", "local_llm_gpu", local_llm_gpu);
    cfg.set_int("translate", "local_llm_gpu_layers", local_llm_gpu_layers);
    cfg.set_int("translate", "local_llm_port", local_llm_port);
    cfg.set_int("translate", "cloud_timeout_ms", cloud_timeout_ms);
    cfg.set_int("translate", "context_turns", context_turns);
    cfg.set_int("translate", "tone", static_cast<int>(tone));
    cfg.set_int("translate", "gender", static_cast<int>(gender));
    cfg.set_bool("translate", "show_back_check", show_back_check);
    cfg.set_bool("translate", "cache_enabled", translation_cache_enabled);
    cfg.set_bool("translate", "use_custom_prompt", use_custom_prompt);
    cfg.set("translate", "custom_system_prompt", custom_system_prompt);

    cfg.set_bool("osc", "enabled", osc_enabled);
    cfg.set_bool("osc", "osc_query", osc_query_enabled);
    cfg.set("osc", "host", osc_host);
    cfg.set_int("osc", "send_port", osc_send_port);
    cfg.set_int("osc", "recv_port", osc_recv_port);
    cfg.set_bool("osc", "typing_indicator", osc_typing_indicator);
    cfg.set_bool("osc", "play_sfx", osc_play_sfx);
    cfg.set_int("osc", "auto_clear_sec", osc_auto_clear_sec);
    cfg.set_int("osc", "chatbox_format", static_cast<int>(chatbox_format));

    cfg.set_int("tts", "provider", tts_provider);
    cfg.set_int("tts", "direction", tts_direction);
    cfg.set_int("tts", "setup_mode", tts_setup_mode);
    cfg.set("tts", "voice", tts_voice);
    cfg.set("tts", "openai_url", tts_openai_url);
    cfg.set("tts", "openai_model", tts_openai_model);
    cfg.set("tts", "voicevox_url", tts_voicevox_url);
    cfg.set("tts", "output_device", tts_output_device);
    cfg.set_float("tts", "volume", tts_volume);
    cfg.set_float("tts", "speed", tts_speed);
    cfg.set_float("tts", "voicevox_intonation", tts_voicevox_intonation);
    cfg.set_float("tts", "voicevox_pitch", tts_voicevox_pitch);
    cfg.set_float("tts", "voicevox_pause_scale", tts_voicevox_pause_scale);
    cfg.set_float("tts", "voicevox_tempo_dynamics", tts_voicevox_tempo_dynamics);
    cfg.set_bool("tts", "voicevox_upspeak", tts_voicevox_upspeak);
    cfg.set("tts", "sherpa_model_id", tts_sherpa_model_id);
    cfg.set_int("tts", "sherpa_threads", tts_sherpa_threads);
    cfg.set_int("tts", "sherpa_steps", tts_sherpa_steps);
    cfg.set_float("tts", "sherpa_silence_scale", tts_sherpa_silence_scale);
    cfg.set("tts", "ref_audio_path", tts_ref_audio_path);
    cfg.set("tts", "ref_text", tts_ref_text);
    cfg.set_bool("tts", "wait_for_peer_silence", tts_wait_for_peer_silence);
    cfg.set_bool("tts", "mic_passthrough", tts_mic_passthrough);
    cfg.set_bool("tts", "passthrough_hotkey_enabled", tts_passthrough_hotkey_enabled);
    cfg.set("tts", "passthrough_chord", strata::chord_to_string(tts_passthrough_chord));
    cfg.set_bool("tts", "sidecar_enabled", tts_sidecar_enabled);
    cfg.set("tts", "sidecar_exe", tts_sidecar_exe);
    cfg.set("tts", "sidecar_args", tts_sidecar_args);
    cfg.set("tts", "sidecar_health_url", tts_sidecar_health_url);
    cfg.set_int("tts", "sidecar_idle_unload_min", tts_sidecar_idle_unload_min);

    cfg.set_bool("logs", "file_log", file_log_enabled);
    cfg.set_bool("logs", "save_session_jsonl", save_session_jsonl);

    cfg.set_bool("recorder", "ring_enabled", recorder_ring_enabled);
    cfg.set_int("recorder", "ring_seconds", recorder_ring_seconds);
    cfg.set_bool("recorder", "include_mic", recorder_include_mic);
    cfg.set_bool("recorder", "clip_hotkey_enabled", recorder_clip_hotkey_enabled);
    cfg.set("recorder", "clip_chord", strata::chord_to_string(recorder_clip_chord));
    cfg.set_int("recorder", "session_quality", recorder_session_quality);
    cfg.set_int("recorder", "max_disk_mb", recorder_max_disk_mb);

    return cfg.save_file(path);
}

} // namespace vrctt::core
