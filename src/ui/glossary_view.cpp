#include "ui/shell.hpp"

#include "core/languages.hpp"
#include "core/paths.hpp"
#include "core/text.hpp"
#include "ui/panel.hpp"

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <unordered_set>

namespace vrctt::ui {

using namespace strata;

namespace {

std::string detect_local_tts_server_exe(bool is_aivis)
{
    auto env_dir = [](const wchar_t* name) -> std::filesystem::path {
        wchar_t buf[MAX_PATH]{};
        const DWORD n = ::GetEnvironmentVariableW(name, buf, MAX_PATH);
        return (n > 0 && n < MAX_PATH) ? std::filesystem::path{buf} : std::filesystem::path{};
    };
    const auto local_app = env_dir(L"LOCALAPPDATA");
    const auto prog_files = env_dir(L"ProgramFiles");
    const auto models_dir = std::filesystem::path{core::text::widen(core::paths::models_dir())};

    std::vector<std::filesystem::path> candidates;
    if (is_aivis) {
        if (!local_app.empty()) {
            candidates.push_back(local_app / L"Programs" / L"AivisSpeech" / L"AivisSpeech-Engine" / L"run.exe");
            candidates.push_back(local_app / L"AivisSpeech" / L"AivisSpeech-Engine" / L"run.exe");
        }
        if (!prog_files.empty()) {
            candidates.push_back(prog_files / L"AivisSpeech" / L"AivisSpeech-Engine" / L"run.exe");
        }
        candidates.push_back(models_dir / L"AivisSpeech-Engine" / L"run.exe");
    } else {
        if (!local_app.empty()) {
            candidates.push_back(local_app / L"Programs" / L"VOICEVOX" / L"vv-engine" / L"run.exe");
            candidates.push_back(local_app / L"VOICEVOX" / L"vv-engine" / L"run.exe");
        }
        if (!prog_files.empty()) {
            candidates.push_back(prog_files / L"VOICEVOX" / L"vv-engine" / L"run.exe");
        }
        candidates.push_back(models_dir / L"VOICEVOX" / L"vv-engine" / L"run.exe");
    }

    std::error_code ec;
    for (const auto& p : candidates) {
        if (std::filesystem::is_regular_file(p, ec)) {
            return core::text::narrow(p.wstring());
        }
    }
    return {};
}

std::string browse_open_file(const wchar_t* title, const wchar_t* filter)
{
    wchar_t file_buf[4096]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrTitle  = title;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile   = file_buf;
    ofn.nMaxFile    = static_cast<DWORD>(std::size(file_buf));
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (::GetOpenFileNameW(&ofn)) {
        return core::text::narrow(file_buf);
    }
    return {};
}

std::vector<std::string> enumerate_target_processes()
{
    std::vector<std::string> out{
        "VRChat.exe",
        "Discord.exe",
        "ChilloutVR.exe",
        "Resonite.exe",
        "obs64.exe",
    };
    std::unordered_set<std::string> seen;
    for (const auto& s : out) {
        seen.insert(core::text::to_lower_ascii(s));
    }

    // Gather visible top-level window PIDs so the dropdown stays clean (desktop apps/games, not 200 svchosts).
    std::unordered_set<DWORD> visible_pids;
    ::EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            if (!::IsWindowVisible(hwnd) || ::GetWindowTextLengthW(hwnd) == 0) { return TRUE; }
            DWORD pid = 0;
            ::GetWindowThreadProcessId(hwnd, &pid);
            if (pid != 0) {
                reinterpret_cast<std::unordered_set<DWORD>*>(lp)->insert(pid);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&visible_pids));

    HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        std::vector<std::string> live;
        if (::Process32FirstW(snap, &pe)) {
            do {
                if (!visible_pids.contains(pe.th32ProcessID)) { continue; }
                const std::string name = core::text::narrow(pe.szExeFile);
                const std::string lo   = core::text::to_lower_ascii(name);
                if (lo.empty() || lo == "explorer.exe" || lo == "applicationframehost.exe" ||
                    lo == "textinputhost.exe" || lo == "vrc-rtt.exe") {
                    continue;
                }
                if (seen.insert(lo).second) {
                    live.push_back(name);
                }
            } while (::Process32NextW(snap, &pe));
        }
        ::CloseHandle(snap);
        std::sort(live.begin(), live.end(), [](const std::string& a, const std::string& b) {
            return core::text::to_lower_ascii(a) < core::text::to_lower_ascii(b);
        });
        out.insert(out.end(), live.begin(), live.end());
    }
    return out;
}

std::pair<std::string, std::string> detect_local_gptsovits()
{
    auto env_dir = [](const wchar_t* name) -> std::filesystem::path {
        wchar_t buf[MAX_PATH]{};
        const DWORD n = ::GetEnvironmentVariableW(name, buf, MAX_PATH);
        return (n > 0 && n < MAX_PATH) ? std::filesystem::path{buf} : std::filesystem::path{};
    };
    std::vector<std::filesystem::path> roots{
        L"C:\\GPT-SoVITS",
        L"D:\\GPT-SoVITS",
    };
    if (auto u = env_dir(L"USERPROFILE"); !u.empty()) {
        roots.push_back(u / L"GPT-SoVITS");
        roots.push_back(u / L"Desktop" / L"GPT-SoVITS");
    }
    if (auto la = env_dir(L"LOCALAPPDATA"); !la.empty()) {
        roots.push_back(la / L"GPT-SoVITS");
    }
    std::error_code ec;
    auto check = [&](const std::filesystem::path& dir) -> std::pair<std::string, std::string> {
        const auto py  = dir / L"runtime" / L"python.exe";
        const auto api = dir / L"api_v2.py";
        if (std::filesystem::is_regular_file(py, ec) && std::filesystem::is_regular_file(api, ec)) {
            return {core::text::narrow(py.wstring()), core::text::narrow(dir.wstring())};
        }
        return {};
    };
    for (const auto& r : roots) {
        if (!std::filesystem::is_directory(r, ec)) { continue; }
        if (auto hit = check(r); !hit.first.empty()) { return hit; }
        for (const auto& entry : std::filesystem::directory_iterator(r, ec)) {
            if (!entry.is_directory(ec)) { continue; }
            if (auto hit = check(entry.path()); !hit.first.empty()) { return hit; }
        }
    }
    return {};
}

std::pair<std::string, std::string> detect_local_fish_speech()
{
    auto env_dir = [](const wchar_t* name) -> std::filesystem::path {
        wchar_t buf[MAX_PATH]{};
        const DWORD n = ::GetEnvironmentVariableW(name, buf, MAX_PATH);
        return (n > 0 && n < MAX_PATH) ? std::filesystem::path{buf} : std::filesystem::path{};
    };
    std::vector<std::filesystem::path> roots{
        L"C:\\fish-speech",
        L"D:\\fish-speech",
    };
    if (auto u = env_dir(L"USERPROFILE"); !u.empty()) {
        roots.push_back(u / L"fish-speech");
    }
    std::error_code ec;
    for (const auto& dir : roots) {
        const auto py  = dir / L".venv" / L"Scripts" / L"python.exe";
        const auto api = dir / L"tools" / L"api_server.py";
        if (std::filesystem::is_regular_file(py, ec) && std::filesystem::is_regular_file(api, ec)) {
            return {core::text::narrow(py.wstring()), core::text::narrow(dir.wstring())};
        }
    }
    return {};
}

std::string read_sibling_transcript(std::string_view audio_path)
{
    std::error_code ec;
    const std::filesystem::path ap{core::text::widen(audio_path)};
    for (const wchar_t* ext : {L".txt", L".lab"}) {
        auto tp = ap;
        tp.replace_extension(ext);
        if (std::filesystem::is_regular_file(tp, ec)) {
            std::ifstream ifs{tp, std::ios::binary};
            if (ifs.is_open()) {
                std::string line;
                std::getline(ifs, line);
                // Strip UTF-8 BOM if present
                if (line.size() >= 3 &&
                    static_cast<unsigned char>(line[0]) == 0xEF &&
                    static_cast<unsigned char>(line[1]) == 0xBB &&
                    static_cast<unsigned char>(line[2]) == 0xBF) {
                    line.erase(0, 3);
                }
                return std::string{core::text::trim(line)};
            }
        }
    }
    return {};
}

std::vector<std::pair<std::string, std::string>> scan_reference_voice_clips(std::string_view gsv_root)
{
    std::vector<std::pair<std::string, std::string>> out;
    std::unordered_set<std::string> seen;
    std::error_code ec;

    std::vector<std::filesystem::path> dirs{
        std::filesystem::path{core::text::widen(core::paths::join(core::paths::models_dir(), "voices"))},
    };
    if (!gsv_root.empty()) {
        const std::filesystem::path gr{core::text::widen(gsv_root)};
        dirs.push_back(gr / L"ref");
        dirs.push_back(gr / L"reference");
        dirs.push_back(gr / L"reference_audio");
        dirs.push_back(gr / L"raw");
        dirs.push_back(gr / L"output");
    }

    for (const auto& d : dirs) {
        if (!std::filesystem::is_directory(d, ec)) { continue; }
        for (const auto& entry : std::filesystem::recursive_directory_iterator(d, ec)) {
            if (!entry.is_regular_file(ec)) { continue; }
            const std::string ext = core::text::to_lower_ascii(core::text::narrow(entry.path().extension().wstring()));
            if (ext != ".wav" && ext != ".mp3" && ext != ".flac") { continue; }
            const std::string full = core::text::narrow(entry.path().wstring());
            const std::string key  = core::text::to_lower_ascii(full);
            if (!seen.insert(key).second) { continue; }
            std::string label = core::text::narrow(entry.path().stem().wstring());
            if (entry.path().has_parent_path()) {
                const std::string pdir = core::text::narrow(entry.path().parent_path().filename().wstring());
                if (!pdir.empty() && core::text::to_lower_ascii(pdir) != "voices") {
                    label = std::format("{} ({})", label, pdir);
                }
            }
            out.emplace_back(std::move(label), full);
            if (out.size() >= 120) { break; }
        }
        if (out.size() >= 120) { break; }
    }
    return out;
}

std::vector<std::string> scan_fish_reference_ids(std::string_view fish_root)
{
    std::vector<std::string> out;
    if (fish_root.empty()) { return out; }
    std::error_code ec;
    const auto refs = std::filesystem::path{core::text::widen(fish_root)} / L"references";
    if (!std::filesystem::is_directory(refs, ec)) { return out; }
    for (const auto& entry : std::filesystem::directory_iterator(refs, ec)) {
        if (!entry.is_directory(ec)) { continue; }
        const std::string name = core::text::narrow(entry.path().filename().wstring());
        if (!name.empty() && name.front() != '.') {
            out.push_back(name);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace

void Shell::draw_glossary_settings_view(Painter& p, const pipeline::PipelineSnapshot& snap, const rect& area)
{
    context&       ui  = p.ui();
    const Palette& pal = p.pal();
    const auto&    my_lang  = core::find_language(settings_.my_language);
    const auto&    tgt_lang = core::find_language(settings_.target_language);

    const float header_h = ui.frame_height() + tokens::space_lg * 2.0f;
    const rect  top_r{area.min, {area.max.x, std::min(area.max.y, area.min.y + header_h)}};
    const rect  body_r{{area.min.x, top_r.max.y}, area.max};

    // Static top 3-tab bar (never scrolls away)
    {
        PanelScope hdr{ui, "##settings_top", top_r, tokens::space_lg, tokens::space_sm};
        if (hdr) {
            p.centered_column(tokens::max_page_col, [&] {
                ui.set_next_item_width(std::min(420.0f, ui.content_width()));
                (void)ui.segmented("##settings_subtab", {"Audio & VRChat", "Translation & OSC", "Glossary & Filter"}, settings_subtab_);
            });
        }
    }

    // Single scrollable settings body panel
    PanelScope body{ui, "##ws_settings", body_r, tokens::space_lg, tokens::space_md};
    if (body) {
        p.centered_column(tokens::max_page_col, [&] {
            if (settings_subtab_ == 0) {
                // Sub-tab 1: Microphone & Direct VRChat.exe Process Audio
                if (auto c = p.card(std::format("Your Microphone ({} -> {})", my_lang.short_code, tgt_lang.short_code), glyph::mic)) {
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("Microphone Input Device");
                    }
                    if (auto r = ui.row({col_weight(1.0f), col_fixed(156.0f)}, tokens::space_md)) {
                        ui.set_next_item_width(-1.0f);
                        if (ui.combo("##mic_combo", mic_idx_,
                                     item_list{devices_.capture_devices, &audio::AudioDeviceInfo::name})) {
                            if (mic_idx_ >= 0 && mic_idx_ < static_cast<int>(devices_.capture_devices.size())) {
                                settings_.mic_device_id = devices_.capture_devices[static_cast<std::size_t>(mic_idx_)].id;
                                (void)settings_.save(core::paths::settings_file());
                                coord_.apply_audio_and_osc_settings();
                            }
                        }
                        ui.row_next();
                        ui.set_next_item_align(halign::stretch);
                        if (p.icon_btn(glyph::refresh, "Refresh Devices", button_variant::outline)) {
                            refresh_audio_devices();
                        }
                    }

                    int mic_mode_idx = static_cast<int>(settings_.mic_mode);
                    ui.set_next_item_width(std::min(380.0f, ui.content_width()));
                    if (ui.segmented("##mic_mode", {"Voice Auto (VAD)", "Push-to-Talk", "Push-to-Mute"}, mic_mode_idx)) {
                        settings_.mic_mode = static_cast<core::MicCaptureMode>(mic_mode_idx);
                        (void)settings_.save(core::paths::settings_file());
                    }
                    if (settings_.mic_mode != core::MicCaptureMode::voice_activity) {
                        ui.set_next_item_width(std::min(380.0f, ui.content_width()));
                        if (ui.hotkey_chord("PTT / Mute Key (works inside VRChat)", settings_.ptt_chord)) {
                            (void)settings_.save(core::paths::settings_file());
                        }
                    }

                    if (ui.toggle("Auto-pause Mic when muted inside VRChat", settings_.sync_vrchat_mute)) {
                        (void)settings_.save(core::paths::settings_file());
                        coord_.apply_audio_and_osc_settings();
                    }

                    ui.separator();
                    // Live Mic Input Meter + Silero VAD Sensitivity right together for easy tuning!
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_colored(snap.mic_speaking ? pal.success : pal.text_dim,
                                        snap.mic_speaking ? "Live Mic Level · Speech Detected (VAD Gate Open)"
                                                          : "Live Mic Level · Idle (speak to check gain & gate)");
                    }
                    {
                        const item_result mslot = ui.custom_item("##cfg_mic_meter", {0.0f, 14.0f});
                        const rect        bar   = mslot.bounds;
                        const float       norm  = std::clamp(std::sqrt(std::max(0.0f, snap.mic_rms)) * 2.2f, 0.0f, 1.0f);
                        const float       anim  = ui.animate("##cfg_mic_meter_v", norm, 20.0f);
                        p.dl().rect_filled(bar, pal.raised, 4.0f);
                        p.dl().rect_outline(bar, pal.border, 4.0f, 1.0f);
                        if (anim > 0.01f && settings_.mic_enabled) {
                            const rect fill{{bar.min.x + 1.0f, bar.min.y + 1.0f},
                                            {bar.min.x + 1.0f + (bar.width() - 2.0f) * anim, bar.max.y - 1.0f}};
                            p.dl().rect_filled(fill, snap.mic_speaking ? pal.success : pal.accent, 3.0f);
                        }
                        const float gate_t = std::clamp((settings_.vad_threshold - 0.15f) / 0.75f, 0.05f, 0.95f);
                        const float gx     = std::round(bar.min.x + bar.width() * gate_t);
                        p.dl().rect_filled({{gx - 1.0f, bar.min.y - 1.0f}, {gx + 1.0f, bar.max.y + 1.0f}},
                                           pal.warning, 1.0f);
                    }

                    bool commit_mic = false;
                    (void)ui.slider("Mic Gain", settings_.mic_gain, 0.2f, 3.0f);
                    commit_mic |= ui.item_deactivated_after_edit();
                    (void)ui.slider("Mic VAD Sensitivity (yellow marker)", settings_.vad_threshold, 0.20f, 0.85f);
                    commit_mic |= ui.item_deactivated_after_edit();
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("Mic Noise Suppression");
                    }
                    ui.set_next_item_width(std::min(420.0f, ui.content_width()));
                    if (ui.segmented("##mic_ns", {"Off", "HPF 85Hz", "Standard", "Strong"}, settings_.mic_noise_suppression)) {
                        commit_mic = true;
                    }
                    if (ui.toggle("GTCRN Neural Mic Denoiser (optional heavy denoiser for noisy mics; adds ~0.09x RTF CPU)",
                                  settings_.gtcrn_mic_denoiser)) {
                        (void)settings_.save(core::paths::settings_file());
                        coord_.reload_asr_models(false);
                    }
                    if (ui.toggle("Echo Guard (blocks VRChat audio from bleeding into your mic)",
                                  settings_.echo_guard_enabled)) {
                        commit_mic = true;
                    }
                    if (settings_.echo_guard_enabled) {
                        (void)ui.slider("Echo Guard Boost", settings_.echo_guard_boost, 0.05f, 0.50f);
                        commit_mic |= ui.item_deactivated_after_edit();
                    }
                    if (commit_mic) {
                        (void)settings_.save(core::paths::settings_file());
                        coord_.apply_audio_and_osc_settings();
                    }
                }

                if (auto c = p.card(std::format("Direct VRChat Audio Capture ({} -> {})", tgt_lang.short_code, my_lang.short_code), glyph::speaker)) {
                    const bool proc_ok = coord_.sysinfo().supports_process_loopback;
                    if (proc_ok) {
                        ui.text_wrapped_colored(snap.peer_process_loopback ? pal.success : pal.accent_hover,
                                                snap.peer_process_loopback
                                                    ? std::format("Process Isolation Active: capturing only {}", snap.peer_status)
                                                    : std::format("Process Isolation Ready: {}", snap.peer_status));
                        ui.text_wrapped_colored(
                            pal.text_dim,
                            "Captures sound directly from the target app so Discord, browsers, and music do not interrupt.");
                    } else {
                        ui.text_wrapped_colored(
                            pal.warning,
                            "Windows 10 2004+ (updated) or Windows 11 is required for per-process isolation; using device capture.");
                    }

                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_colored(snap.peer_speaking ? pal.peer_accent : pal.text_dim,
                                        snap.peer_speaking ? "Live VRChat Audio · Hearing Voices"
                                                           : "Live VRChat Audio · Idle");
                    }
                    {
                        const item_result pslot = ui.custom_item("##cfg_peer_meter", {0.0f, 12.0f});
                        const rect        bar   = pslot.bounds;
                        const float       norm  = std::clamp(std::sqrt(std::max(0.0f, snap.peer_rms)) * 2.2f, 0.0f, 1.0f);
                        const float       anim  = ui.animate("##cfg_peer_meter_v", norm, 20.0f);
                        p.dl().rect_filled(bar, pal.raised, 4.0f);
                        p.dl().rect_outline(bar, pal.border, 4.0f, 1.0f);
                        if (anim > 0.01f && settings_.peer_enabled) {
                            const rect fill{{bar.min.x + 1.0f, bar.min.y + 1.0f},
                                            {bar.min.x + 1.0f + (bar.width() - 2.0f) * anim, bar.max.y - 1.0f}};
                            p.dl().rect_filled(fill, snap.peer_speaking ? pal.success : pal.peer_accent, 3.0f);
                        }
                        const float gate_t = std::clamp((settings_.peer_vad_threshold - 0.15f) / 0.75f, 0.05f, 0.95f);
                        const float gx     = std::round(bar.min.x + bar.width() * gate_t);
                        p.dl().rect_filled({{gx - 1.0f, bar.min.y - 1.0f}, {gx + 1.0f, bar.max.y + 1.0f}},
                                           pal.warning, 1.0f);
                    }

                    bool commit_peer = false;
                    (void)ui.slider("VRChat Audio Gain", settings_.peer_gain, 0.2f, 3.5f);
                    commit_peer |= ui.item_deactivated_after_edit();
                    (void)ui.slider("VRChat VAD Sensitivity (yellow marker)", settings_.peer_vad_threshold, 0.20f, 0.85f);
                    commit_peer |= ui.item_deactivated_after_edit();
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("VRChat Audio Noise Suppression");
                    }
                    ui.set_next_item_width(std::min(420.0f, ui.content_width()));
                    if (ui.segmented("##peer_ns", {"Off", "HPF 85Hz", "Standard", "Strong"}, settings_.peer_noise_suppression)) {
                        commit_peer = true;
                    }
                    if (ui.toggle("Auto-Boost Quiet VRChat Voices (noise-floor-aware AGC)", settings_.peer_auto_gain)) {
                        commit_peer = true;
                    }
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("VRChat 3D Stereo Center-Focus (crowded lobbies  focuses on the avatar you face)");
                    }
                    ui.set_next_item_width(std::min(300.0f, ui.content_width()));
                    if (ui.segmented("##peer_cf", {"Off", "Gentle", "Focused"}, settings_.peer_center_focus)) {
                        commit_peer = true;
                    }
                    if (settings_.peer_ced_tagger_enabled) {
                        if (ui.toggle("Skip pure non-speech soundpad / instrumental bursts (keeps singing)",
                                      settings_.peer_skip_pure_sfx)) {
                            commit_peer = true;
                        }
                    }
                    if (ui.toggle("Auto-detect incoming VRChat language (multilingual lobbies; skips own language)",
                                  settings_.peer_auto_detect_lang)) {
                        commit_peer = true;
                    }
                    if (commit_peer) {
                        (void)settings_.save(core::paths::settings_file());
                        coord_.apply_audio_and_osc_settings();
                    }

                    if (!target_procs_loaded_) {
                        target_procs_        = enumerate_target_processes();
                        target_procs_loaded_ = true;
                    }
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("Target Game / Voice App Process (for process loopback audio)");
                    }
                    {
                        std::vector<std::string> p_labels = target_procs_;
                        int p_idx = -1;
                        const std::string cur_proc_lo = core::text::to_lower_ascii(core::text::trim(settings_.target_process_name));
                        for (std::size_t i = 0; i < p_labels.size(); ++i) {
                            if (core::text::to_lower_ascii(p_labels[i]) == cur_proc_lo) {
                                p_idx = static_cast<int>(i);
                                break;
                            }
                        }
                        const int custom_idx = static_cast<int>(p_labels.size());
                        p_labels.emplace_back("Custom executable...");
                        if (p_idx < 0 || target_proc_custom_) {
                            p_idx = custom_idx;
                        }
                        if (auto r = ui.row({col_weight(1.0f), col_fixed(92.0f)}, tokens::space_sm, valign::center)) {
                            ui.set_next_item_width(-1.0f);
                            if (ui.combo("##target_proc_cb", p_idx, item_list{p_labels})) {
                                if (p_idx == custom_idx) {
                                    target_proc_custom_ = true;
                                } else if (p_idx >= 0 && p_idx < custom_idx) {
                                    target_proc_custom_           = false;
                                    settings_.target_process_name = p_labels[static_cast<std::size_t>(p_idx)];
                                    (void)settings_.save(core::paths::settings_file());
                                    coord_.apply_audio_and_osc_settings();
                                }
                            }
                            ui.row_next();
                            ui.set_next_item_align(halign::stretch);
                            if (p.icon_btn(glyph::refresh, "Refresh##proc", button_variant::outline)) {
                                target_procs_ = enumerate_target_processes();
                            }
                        }
                        if (p_idx == custom_idx) {
                            ui.set_next_item_width(std::min(280.0f, ui.content_width()));
                            (void)ui.input_text("##target_proc_custom", settings_.target_process_name, "VRChat.exe");
                            if (ui.item_deactivated_after_edit()) {
                                if (core::text::trim(settings_.target_process_name).empty()) {
                                    settings_.target_process_name = "VRChat.exe";
                                }
                                (void)settings_.save(core::paths::settings_file());
                                coord_.apply_audio_and_osc_settings();
                            }
                        }
                    }

                    if (ui.toggle("Use GPU for Speech Recognition", settings_.whisper_use_gpu)) {
                        (void)settings_.save(core::paths::settings_file());
                        coord_.reload_asr_models();
                    }
                    if (ui.toggle("Show live partial words while speaking", settings_.live_partial_preview)) {
                        (void)settings_.save(core::paths::settings_file());
                        coord_.apply_audio_and_osc_settings();
                    }
                }

                if (auto c = p.card("Performance & VRChat Low-Lag Optimization", glyph::speed)) {
                    bool save_perf   = false;
                    bool apply_audio = false;
                    bool reload_asr  = false;
                    bool apply_tts   = false;
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("Performance Profile (balances speed vs. VRChat smoothness)");
                    }
                    int prof_idx = std::clamp(settings_.perf_profile, 0, 2);
                    ui.set_next_item_width(std::min(420.0f, ui.content_width()));
                    if (ui.segmented("##perf_prof", {"Balanced", "VRChat Low-Lag", "Max Speed"}, prof_idx)) {
                        settings_.apply_performance_profile(prof_idx, coord_.sysinfo().cpu_threads);
                        save_perf   = true;
                        apply_audio = true;
                        reload_asr  = true;
                        apply_tts   = true;
                    }

                    if (ui.toggle("Dynamic Speech Window (optional ~2x faster on CPU; may repeat on short Whisper clips)",
                                  settings_.whisper_dynamic_ctx)) {
                        save_perf = true;
                    }
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("Speech Recognition Quality (higher improves muffled voices)");
                    }
                    int beam_idx = std::clamp(settings_.whisper_beam_size - 1, 0, 2);
                    ui.set_next_item_width(std::min(420.0f, ui.content_width()));
                    if (ui.segmented("##asr_beam", {"Fast", "Balanced", "High Accuracy"}, beam_idx)) {
                        settings_.whisper_beam_size = beam_idx + 1;
                        save_perf                   = true;
                    }
                    if (ui.toggle("Rolling Speech Context (optional topic priming; may skip repeated opening phrases)",
                                  settings_.asr_rolling_context)) {
                        save_perf = true;
                    }
                    if (ui.toggle("Pause live previews while target app is running (fewer GPU/CPU spikes)",
                                  settings_.pause_partials_in_vrchat)) {
                        save_perf = true;
                    }
                    if (ui.toggle("Low-Priority AI Workers (keeps VRChat smooth)",
                                  settings_.low_priority_ai)) {
                        save_perf  = true;
                        reload_asr = true;
                        apply_tts  = true;
                    }
                    if (ui.toggle("Leave 1 CPU Core Free (reduces audio & game stutter)",
                                  settings_.reserve_vrchat_cores)) {
                        save_perf  = true;
                        reload_asr = true;
                        apply_tts  = true;
                    }

                    const auto& gpus = coord_.sysinfo().gpus;
                    if (!gpus.empty()) {
                        std::vector<std::string> gpu_labels;
                        gpu_labels.reserve(gpus.size() + 1);
                        gpu_labels.emplace_back("Auto (Default GPU)");
                        for (const auto& g : gpus) {
                            gpu_labels.push_back(std::format("GPU #{}: {} ({} MB{})",
                                                             g.index, g.name, g.vram_mb,
                                                             g.is_igpu ? " · iGPU" : ""));
                        }
                        const item_list gpu_items{gpu_labels};
                        int s2t_gpu_idx = std::clamp(settings_.whisper_gpu_device + 1, 0, static_cast<int>(gpus.size()));
                        int llm_gpu_idx = std::clamp(settings_.local_llm_gpu_device + 1, 0, static_cast<int>(gpus.size()));

                        if (auto r = ui.row({col_weight(1.0f), col_weight(1.0f)}, tokens::space_md)) {
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim("S2T GPU Device");
                            }
                            ui.set_next_item_width(-1.0f);
                            if (ui.combo("##s2t_gpu_dev", s2t_gpu_idx, gpu_items)) {
                                settings_.whisper_gpu_device = s2t_gpu_idx - 1;
                                save_perf  = true;
                                reload_asr = true;
                            }
                            ui.row_next();
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim("Local LLM GPU Device");
                            }
                            ui.set_next_item_width(-1.0f);
                            if (ui.combo("##llm_gpu_dev", llm_gpu_idx, gpu_items)) {
                                settings_.local_llm_gpu_device = llm_gpu_idx - 1;
                                save_perf = true;
                            }
                        }
                    }

                    const int max_t = std::clamp(static_cast<int>(coord_.sysinfo().cpu_threads), 2, 16);
                    (void)ui.slider("Speech Recognition CPU Threads", settings_.whisper_threads, 1, max_t);
                    save_perf |= ui.item_deactivated_after_edit();
                    (void)ui.slider("Local Runtime CPU Threads", settings_.local_llm_threads, 1, max_t);
                    if (ui.item_deactivated_after_edit()) {
                        save_perf  = true;
                        reload_asr = true;
                    }
                    (void)ui.slider("Auto-Unload Idle Local Model (min · 0 = Never)", settings_.local_llm_idle_unload_min, 0, 30);
                    save_perf |= ui.item_deactivated_after_edit();

                    if (save_perf) { (void)settings_.save(core::paths::settings_file()); }
                    if (apply_audio) { coord_.apply_audio_and_osc_settings(); }
                    if (reload_asr) { coord_.reload_asr_models(); }
                    if (apply_tts) { coord_.sync_language_and_tts(); }
                }

                if (auto c = p.card("Advanced Audio & Fallback", glyph::sliders)) {
                    if (ui.collapsing_header("Phrase Pause Timing & Optional Speaker Fallback")) {
                        bool commit_pause = false;
                        (void)ui.slider("Mic Phrase Pause End (ms)", settings_.vad_min_silence_ms, 180, 1200);
                        commit_pause |= ui.item_deactivated_after_edit();
                        (void)ui.slider("VRChat Pause Patience (ms · bridges voice dropouts)",
                                        settings_.peer_vad_min_silence_ms, 180, 1500);
                        commit_pause |= ui.item_deactivated_after_edit();
                        if (ui.toggle("Adaptive Fast Endpointing (optional ~30% faster on <1.8s replies; may split brief pauses)",
                                      settings_.adaptive_endpoint)) {
                            commit_pause = true;
                        }
                        if (commit_pause) {
                            (void)settings_.save(core::paths::settings_file());
                            coord_.apply_audio_and_osc_settings();
                        }

                        ui.separator();
                        if (ui.toggle("Fallback to System Speakers when target app is closed",
                                      settings_.allow_speaker_fallback)) {
                            (void)settings_.save(core::paths::settings_file());
                            coord_.apply_audio_and_osc_settings();
                        }
                        if (settings_.allow_speaker_fallback || !coord_.sysinfo().supports_process_loopback) {
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim("Fallback Playback Device");
                            }
                            ui.set_next_item_width(-1.0f);
                            if (ui.combo("##spk_combo", spk_idx_,
                                         item_list{devices_.render_devices, &audio::AudioDeviceInfo::name})) {
                                if (spk_idx_ >= 0 && spk_idx_ < static_cast<int>(devices_.render_devices.size())) {
                                    settings_.speaker_device_id = devices_.render_devices[static_cast<std::size_t>(spk_idx_)].id;
                                    (void)settings_.save(core::paths::settings_file());
                                    coord_.apply_audio_and_osc_settings();
                                }
                            }
                        }
                    }
                }
            } else if (settings_subtab_ == 1) {
                // Sub-tab 2: Translation Behavior, VRChat OSC & Mini-HUD
                if (auto c = p.card("Translation & VRChat Chatbox", glyph::translate)) {
                    int fmt_idx = static_cast<int>(settings_.chatbox_format);
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("VRChat Chatbox Output Format");
                    }
                    const std::string fmt_only = std::format("{} Only", tgt_lang.name);
                    const std::string fmt_both = std::format("{} + {}", tgt_lang.name, my_lang.name);
                    ui.set_next_item_width(std::min(340.0f, ui.content_width()));
                    if (ui.segmented("##cfg_fmt", {fmt_only, fmt_both}, fmt_idx)) {
                        settings_.chatbox_format = static_cast<core::ChatboxFormat>(fmt_idx);
                        settings_.save_current_pair_profile();
                        (void)settings_.save(core::paths::settings_file());
                    }

                    int gen_idx = static_cast<int>(settings_.gender);
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("Your Speaker Gender (for grammatical agreement & nuance)");
                    }
                    ui.set_next_item_width(std::min(300.0f, ui.content_width()));
                    if (ui.segmented("##gender_seg", {"Neutral", "Male", "Female"}, gen_idx)) {
                        settings_.gender = static_cast<core::SpeakerGender>(gen_idx);
                        (void)settings_.save(core::paths::settings_file());
                    }

                    (void)ui.slider("Conversation Context Window (turns)", settings_.context_turns, 0, 12);
                    if (ui.item_deactivated_after_edit()) { (void)settings_.save(core::paths::settings_file()); }

                    const std::string back_chk_lbl = tgt_lang.needs_romanization
                        ? std::format("Show romanization + {} back-check on outgoing {} -> {}",
                                      my_lang.name, my_lang.short_code, tgt_lang.short_code)
                        : std::format("Show {} meaning back-check on outgoing {} -> {}",
                                      my_lang.name, my_lang.short_code, tgt_lang.short_code);
                    if (ui.toggle(back_chk_lbl, settings_.show_back_check)) {
                        settings_.save_current_pair_profile();
                        (void)settings_.save(core::paths::settings_file());
                    }
                    if (ui.toggle("Per-Language-Pair Profiles (remember Tone, Format, S2T & TTS voice per pair)",
                                  settings_.per_pair_profiles)) {
                        settings_.save_current_pair_profile();
                        (void)settings_.save(core::paths::settings_file());
                    }
                    if (ui.toggle("OSCQuery Auto-Discovery (auto-connects alongside other OSC apps)",
                                  settings_.osc_query_enabled)) {
                        (void)settings_.save(core::paths::settings_file());
                        coord_.apply_audio_and_osc_settings();
                    }
                    if (ui.toggle("Send VRChat typing indicator (...) while speaking", settings_.osc_typing_indicator)) {
                        (void)settings_.save(core::paths::settings_file());
                    }
                    if (ui.toggle("Play VRChat chatbox notification sound", settings_.osc_play_sfx)) {
                        (void)settings_.save(core::paths::settings_file());
                    }
                    (void)ui.slider("Auto-clear VRChat Chatbox after silence (sec · 0 = Off)",
                                    settings_.osc_auto_clear_sec, 0, 60);
                    if (ui.item_deactivated_after_edit()) {
                        (void)settings_.save(core::paths::settings_file());
                        coord_.apply_audio_and_osc_settings();
                    }

                    ui.separator();
                    if (ui.toggle("Use custom System Prompt override", settings_.use_custom_prompt)) {
                        (void)settings_.save(core::paths::settings_file());
                    }
                    if (settings_.use_custom_prompt) {
                        if (ui.input_multiline("##custom_prompt", settings_.custom_system_prompt, {0.0f, 110.0f},
                                               input_flags::none, "Custom translator system prompt...")) {
                            (void)settings_.save(core::paths::settings_file());
                        }
                    }
                }

                if (auto c = p.card("Voice Readback / TTS (Optional)", glyph::speaker)) {
                    bool commit_tts = false;
                    if (!tts_enum_loaded_) { refresh_tts_devices(); }

                    const auto& active_tts_lang = (settings_.tts_direction == 1) ? tgt_lang : my_lang;
                    std::string resolved_tts_id = models_.resolve_tts_model(active_tts_lang.code, settings_.tts_sherpa_model_id);
                    if (!models_.is_tts_runnable(resolved_tts_id) && settings_.tts_direction == 2) {
                        const std::string alt_id = models_.resolve_tts_model(tgt_lang.code, settings_.tts_sherpa_model_id);
                        if (models_.is_tts_runnable(alt_id)) { resolved_tts_id = alt_id; }
                    }
                    std::string rec_tts_id = models_.resolve_tts_model(active_tts_lang.code, {});
                    if (rec_tts_id.empty() && settings_.tts_direction == 2) {
                        rec_tts_id = models_.resolve_tts_model(tgt_lang.code, {});
                    }
                    const std::string vac_name = audio::detect_virtual_audio_cable(tts_outputs_);

                    auto draw_output_device_picker = [&](bool show_route_btn) {
                        {
                            auto cf = ui.with_font(fonts_.caption);
                            ui.text_dim((settings_.tts_direction == 1 || settings_.tts_direction == 2)
                                            ? "Virtual Mic / Playback Output Device"
                                            : "Playback Output Device");
                        }
                        if (auto r = ui.row({col_weight(1.0f), col_fixed(92.0f)}, tokens::space_sm, valign::center)) {
                            ui.set_next_item_width(-1.0f);
                            if (ui.combo("##tts_out_dev", tts_out_idx_, item_list{tts_outputs_})) {
                                if (tts_out_idx_ <= 0 || tts_out_idx_ >= static_cast<int>(tts_outputs_.size())) {
                                    settings_.tts_output_device.clear();
                                } else {
                                    settings_.tts_output_device = tts_outputs_[static_cast<std::size_t>(tts_out_idx_)];
                                }
                                commit_tts = true;
                            }
                            ui.row_next();
                            ui.set_next_item_align(halign::stretch);
                            if (p.icon_btn(glyph::refresh, "Refresh", button_variant::outline)) {
                                refresh_tts_devices();
                            }
                        }
                        if (show_route_btn && (settings_.tts_direction == 1 || settings_.tts_direction == 2) &&
                            settings_.tts_output_device.empty() && !vac_name.empty()) {
                            if (ui.button(std::format("Route Outgoing TTS via {}", vac_name), button_variant::outline)) {
                                settings_.tts_output_device = vac_name;
                                for (std::size_t i = 0; i < tts_outputs_.size(); ++i) {
                                    if (tts_outputs_[i] == vac_name) { tts_out_idx_ = static_cast<int>(i); break; }
                                }
                                commit_tts = true;
                            }
                        }
                    };

                    auto draw_sherpa_speaker_picker = [&](bool allow_manual_fallback) {
                        const auto* res_entry = models_.find(resolved_tts_id);
                        const std::string res_name = res_entry ? res_entry->name : resolved_tts_id;
                        const bool model_matches = !resolved_tts_id.empty() &&
                                                   snap.tts_loaded_model_id == resolved_tts_id;

                        if (model_matches && snap.tts_sherpa_speakers.size() > 1) {
                            tts_sherpa_spk_idx_ = std::clamp(
                                audio::parse_speaker_id_or_default(settings_.tts_voice, 0),
                                0,
                                static_cast<int>(snap.tts_sherpa_speakers.size()) - 1);
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim(std::format("Voice / Speaker Style ({})", res_name));
                            }
                            ui.set_next_item_width(-1.0f);
                            if (ui.combo("##tts_sh_spk", tts_sherpa_spk_idx_, item_list{snap.tts_sherpa_speakers})) {
                                settings_.tts_voice = std::to_string(tts_sherpa_spk_idx_);
                                commit_tts = true;
                            }
                        } else if (model_matches && snap.tts_sherpa_speakers.size() == 1) {
                            auto cf = ui.with_font(fonts_.caption);
                            ui.text_wrapped_colored(pal.text_dim,
                                                    std::format("Voice / Speaker Style: Single-voice model ({})", res_name));
                        } else if (snap.tts_local_loading ||
                                   (settings_.tts_provider == 4 && models_.is_tts_runnable(resolved_tts_id) &&
                                    !model_matches && snap.tts_error.empty())) {
                            if (auto h = ui.hstack("##tts_spk_load", {.gap = tokens::space_sm, .align_y = valign::center})) {
                                ui.spinner(12.0f, pal.accent);
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim(std::format("Loading voices for {}...", res_name));
                            }
                        } else if (allow_manual_fallback) {
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim("Speaker ID (numeric, e.g. 0)");
                            }
                            ui.set_next_item_width(-1.0f);
                            (void)ui.input_text("##tts_sh_sid", settings_.tts_voice, "0");
                            commit_tts |= ui.item_deactivated_after_edit();
                        }
                    };

                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_wrapped_colored(
                            pal.text_dim,
                            std::format("Voice Readback Engine (saved per pair {} <-> {})",
                                        my_lang.short_code, tgt_lang.short_code));
                    }
                    ui.set_next_item_width(std::min(680.0f, ui.content_width()));
                    if (ui.segmented("##tts_prov", {"Off", "Windows", "VOICEVOX / Aivis", "OpenAI / API", "Sherpa Local"},
                                     settings_.tts_provider)) {
                        if (settings_.tts_provider != 0) {
                            auto_sync_tts_cable_for_direction();
                        }
                        commit_tts = true;
                    }

                    if (settings_.tts_provider != 0) {
                        // Always-visible live TTS engine status strip so users never guess whether a server is starting/synthesizing/ready/errored
                        {
                            const bool tts_busy = (snap.tts_sidecar_starting || snap.tts_local_loading || snap.tts_synthesizing);
                            const color st_col  = tts_busy ? pal.accent_hover
                                                : !snap.tts_error.empty() ? pal.warning
                                                : (snap.tts_speaking || snap.tts_sidecar_running || snap.tts_local_loaded ||
                                                   settings_.tts_provider == 1)
                                                      ? pal.success
                                                      : pal.text_dim;
                            if (auto h = ui.hstack("##tts_live_st", {.gap = tokens::space_sm, .align_y = valign::center})) {
                                if (tts_busy) {
                                    ui.spinner(12.0f, pal.accent);
                                }
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_colored(st_col, std::format("Engine Status: {}", snap.tts_status_text));
                            }
                        }

                        {
                            auto cf = ui.with_font(fonts_.caption);
                            ui.text_wrapped_colored(
                                pal.text_dim,
                                "Speak Direction (Incoming = heard audio -> you · Outgoing = translated mic -> output)");
                        }
                        ui.set_next_item_width(std::min(360.0f, ui.content_width()));
                        if (ui.segmented("##tts_dir", {"Incoming", "Outgoing", "Both"}, settings_.tts_direction)) {
                            auto_sync_tts_cable_for_direction();
                            commit_tts = true;
                        }

                        if (settings_.tts_direction == 1 || settings_.tts_direction == 2) {
                            if (!vac_name.empty()) {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_wrapped_colored(
                                    pal.success,
                                    std::format("Virtual Mic Ready: {} (select the matching Cable Output as your mic in your voice app or game)",
                                                vac_name));
                            } else {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_wrapped_colored(
                                    pal.warning,
                                    "No Virtual Audio Cable detected. Install free VB-Cable so other voice apps or games can hear your translated outgoing speech.");
                                if (auto h = ui.hstack("##tts_vbc_row", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                                    if (p.icon_btn(glyph::globe, "Get VB-Cable", button_variant::outline)) {
                                        ::ShellExecuteW(nullptr, L"open", L"https://vb-audio.com/Cable/", nullptr, nullptr, SW_SHOWNORMAL);
                                    }
                                    if (p.icon_btn(glyph::refresh, "Refresh Audio", button_variant::subtle)) {
                                        refresh_tts_devices();
                                        auto_sync_tts_cable_for_direction();
                                    }
                                }
                            }
                        }

                        if (settings_.tts_provider == 1) {
                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim("Windows Voice");
                            }
                            if (auto r = ui.row({col_weight(1.0f), col_fixed(130.0f)}, tokens::space_sm, valign::center)) {
                                ui.set_next_item_width(-1.0f);
                                if (ui.combo("##tts_win_voice", tts_voice_idx_, item_list{tts_voice_labels_})) {
                                    if (tts_voice_idx_ <= 0 ||
                                        tts_voice_idx_ > static_cast<int>(tts_voices_.size())) {
                                        settings_.tts_voice.clear();
                                    } else {
                                        settings_.tts_voice = tts_voices_[static_cast<std::size_t>(tts_voice_idx_ - 1)].name;
                                    }
                                    commit_tts = true;
                                }
                                ui.row_next();
                                ui.set_next_item_align(halign::stretch);
                                if (ui.button("Refresh Voices", button_variant::outline)) {
                                    refresh_tts_devices();
                                }
                            }
                            if (tts_voice_idx_ == 0) {
                                std::string missing_langs;
                                const auto  check_lang = [&](const core::LanguageSpec& ls) {
                                    if (!audio::windows_tts_has_language(tts_voices_, ls.code)) {
                                        if (!missing_langs.empty()) { missing_langs += ", "; }
                                        missing_langs += std::format("{} ({})", ls.name, ls.short_code);
                                    }
                                };
                                if (settings_.tts_direction == 0 || settings_.tts_direction == 2) { check_lang(my_lang); }
                                if (settings_.tts_direction == 1 || settings_.tts_direction == 2) { check_lang(tgt_lang); }
                                if (!missing_langs.empty()) {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_wrapped_colored(
                                        pal.warning,
                                        std::format("No Windows voice installed for {}. Install its Speech pack in "
                                                    "Windows Settings -> Time & language -> Language, or switch to Sherpa Local.",
                                                    missing_langs));
                                }
                            }
                        } else if (settings_.tts_provider == 2) {
                            const bool        is_aivis      = (settings_.tts_voicevox_url.find("10101") != std::string::npos);
                            const std::string managed_aivis = models_.aivisspeech_exe_path();
                            const std::string managed_vv    = models_.voicevox_exe_path();
                            const auto        dl_aivis      = models_.status_for("aivisspeech-engine");
                            const auto        dl_vv         = models_.status_for("voicevox-engine");
                            const bool        dl_aivis_busy = (dl_aivis.state == core::DownloadState::downloading ||
                                                               dl_aivis.state == core::DownloadState::extracting);
                            const bool        dl_vv_busy    = (dl_vv.state == core::DownloadState::downloading ||
                                                               dl_vv.state == core::DownloadState::extracting);
                            const bool        has_gpu_vram  = (coord_.sysinfo().gpu_vram_mb >= 2048);

                            auto apply_vv_preset = [&](bool aivis) {
                                const std::string new_url = aivis ? "http://127.0.0.1:10101" : "http://127.0.0.1:50021";
                                settings_.tts_voicevox_url = new_url;
                                settings_.tts_voice.clear();
                                last_tts_voice_probe_key_.clear();
                                std::string detected = aivis ? managed_aivis : managed_vv;
                                if (detected.empty()) {
                                    detected = detect_local_tts_server_exe(aivis);
                                }
                                if (!detected.empty()) {
                                    settings_.tts_sidecar_enabled    = true;
                                    settings_.tts_sidecar_exe        = detected;
                                    settings_.tts_sidecar_args       = aivis
                                        ? (has_gpu_vram ? "--use_gpu --host 127.0.0.1 --port 10101" : "--host 127.0.0.1 --port 10101")
                                        : (has_gpu_vram ? "--use_gpu --host 127.0.0.1 --port 50021" : "--host 127.0.0.1 --port 50021");
                                    settings_.tts_sidecar_health_url = aivis
                                        ? "http://127.0.0.1:10101/version"
                                        : "http://127.0.0.1:50021/version";
                                    if (snap.tts_sidecar_running &&
                                        !audio::tts_sidecar_matches_endpoint(snap.tts_sidecar_health_url, new_url)) {
                                        coord_.stop_tts_sidecar();
                                    }
                                    ui.toast("Engine Auto-Configured",
                                             std::format("Detected {} and enabled auto-launch sidecar",
                                                         aivis ? "AivisSpeech" : "VOICEVOX"),
                                             toast_kind::success, 3.2f);
                                } else {
                                    const std::string cur_exe_lo = core::text::to_lower_ascii(settings_.tts_sidecar_exe);
                                    const bool        sc_mismatch =
                                        (!settings_.tts_sidecar_health_url.empty() &&
                                         !audio::tts_sidecar_matches_endpoint(settings_.tts_sidecar_health_url, new_url)) ||
                                        (!aivis && cur_exe_lo.find("aivis") != std::string::npos) ||
                                        (aivis && (cur_exe_lo.find("voicevox") != std::string::npos ||
                                                   cur_exe_lo.find("vv-engine") != std::string::npos));
                                    if (sc_mismatch) {
                                        settings_.tts_sidecar_enabled = false;
                                        settings_.tts_sidecar_exe.clear();
                                        settings_.tts_sidecar_args.clear();
                                        settings_.tts_sidecar_health_url.clear();
                                    }
                                    if (snap.tts_sidecar_running &&
                                        !audio::tts_sidecar_matches_endpoint(snap.tts_sidecar_health_url, new_url)) {
                                        coord_.stop_tts_sidecar();
                                    }
                                    ui.toast("Preset Applied",
                                             aivis ? "Click Auto-Install AivisSpeech (~222 MB) below, or enter your own URL in Advanced."
                                                   : "Set to VOICEVOX (:50021). Start VOICEVOX or set your own URL in Advanced.",
                                             toast_kind::info, 3.2f);
                                }
                                commit_tts = true;
                            };

                            if (auto h = ui.hstack("##tts_vv_eng", {.gap = tokens::space_xs, .align_y = valign::center, .wrap = true})) {
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim("Engine:");
                                }
                                if (ui.button("AivisSpeech (Natural JA)", is_aivis ? button_variant::primary : button_variant::outline)) {
                                    apply_vv_preset(true);
                                }
                                if (ui.button("VOICEVOX (Anime)", !is_aivis ? button_variant::primary : button_variant::outline)) {
                                    apply_vv_preset(false);
                                }
                            }

                            std::string norm_url = std::string{core::text::trim(settings_.tts_voicevox_url)};
                            while (!norm_url.empty() && norm_url.back() == '/') { norm_url.pop_back(); }
                            const bool sidecar_matches_cur =
                                snap.tts_sidecar_running &&
                                audio::tts_sidecar_matches_endpoint(snap.tts_sidecar_health_url, norm_url);
                            const bool sidecar_cfg_matches =
                                settings_.tts_sidecar_enabled &&
                                !core::text::trim(settings_.tts_sidecar_exe).empty() &&
                                (settings_.tts_sidecar_health_url.empty() ||
                                 audio::tts_sidecar_matches_endpoint(settings_.tts_sidecar_health_url, norm_url));

                            if (dl_aivis_busy) {
                                const std::uint64_t total_b = (dl_aivis.bytes_total > 0) ? dl_aivis.bytes_total : 232904630ULL;
                                const float frac = (dl_aivis.state == core::DownloadState::extracting)
                                    ? 1.0f
                                    : std::clamp(static_cast<float>(dl_aivis.bytes_done) / static_cast<float>(total_b), 0.0f, 1.0f);
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_wrapped_colored(
                                        pal.accent_hover,
                                        dl_aivis.state == core::DownloadState::extracting
                                            ? "Extracting AivisSpeech Engine 1.3.1 (setting up GPU sidecar)..."
                                            : std::format("Downloading AivisSpeech Engine 1.3.1: {:.1f} / {:.1f} MB",
                                                          static_cast<double>(dl_aivis.bytes_done) / (1024.0 * 1024.0),
                                                          static_cast<double>(total_b) / (1024.0 * 1024.0)));
                                }
                                ui.progress_bar(frac);
                                if (dl_aivis.state == core::DownloadState::downloading &&
                                    p.icon_btn(glyph::close, "Cancel Download", button_variant::danger)) {
                                    models_.cancel_download("aivisspeech-engine");
                                }
                            } else if (dl_vv_busy) {
                                const std::uint64_t total_b = (dl_vv.bytes_total > 0) ? dl_vv.bytes_total : 1903367709ULL;
                                const float frac = (dl_vv.state == core::DownloadState::extracting)
                                    ? 1.0f
                                    : std::clamp(static_cast<float>(dl_vv.bytes_done) / static_cast<float>(total_b), 0.0f, 1.0f);
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_wrapped_colored(
                                        pal.accent_hover,
                                        dl_vv.state == core::DownloadState::extracting
                                            ? "Extracting VOICEVOX Engine 0.26.2 (setting up ONNX DirectML sidecar)..."
                                            : std::format("Downloading VOICEVOX Engine 0.26.2: {:.1f} / {:.1f} MB",
                                                          static_cast<double>(dl_vv.bytes_done) / (1024.0 * 1024.0),
                                                          static_cast<double>(total_b) / (1024.0 * 1024.0)));
                                }
                                ui.progress_bar(frac);
                                if (dl_vv.state == core::DownloadState::downloading &&
                                    p.icon_btn(glyph::close, "Cancel Download##vv", button_variant::danger)) {
                                    models_.cancel_download("voicevox-engine");
                                }
                            } else if (is_aivis && managed_aivis.empty() && !sidecar_cfg_matches) {
                                if (auto h = ui.hstack("##tts_aivis_dl", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                                    if (p.icon_btn(glyph::download, "Auto-Install AivisSpeech (~222 MB)", button_variant::primary)) {
                                        if (const auto* ae = models_.find("aivisspeech-engine")) {
                                            queue_model_download(*ae);
                                        }
                                    }
                                    if (p.icon_btn(glyph::globe, "Browse Anime Voices (AivisHub)", button_variant::subtle)) {
                                        ::ShellExecuteW(nullptr, L"open", L"https://hub.aivis-project.com/", nullptr, nullptr, SW_SHOWNORMAL);
                                    }
                                }
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_wrapped_colored(
                                        pal.text_dim,
                                        "Downloads & configures AivisSpeech ONNX automatically (44.1 kHz natural Japanese + AivisHub anime voices). Advanced users can point to their own server in Advanced below.");
                                }
                                if (dl_aivis.state == core::DownloadState::failed && !dl_aivis.error.empty()) {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_wrapped_colored(pal.danger, dl_aivis.error);
                                }
                            } else if (is_aivis && !managed_aivis.empty()) {
                                if (auto h = ui.hstack("##tts_aivis_hub", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                                    if (p.icon_btn(glyph::globe, "Browse More Anime Voices (AivisHub)", button_variant::subtle)) {
                                        ::ShellExecuteW(nullptr, L"open", L"https://hub.aivis-project.com/", nullptr, nullptr, SW_SHOWNORMAL);
                                    }
                                }
                            } else if (!is_aivis && managed_vv.empty() && !sidecar_cfg_matches && !sidecar_matches_cur) {
                                if (auto h = ui.hstack("##tts_vv_dl", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                                    if (p.icon_btn(glyph::download, "Auto-Install VOICEVOX ONNX (~1.8 GB)", button_variant::primary)) {
                                        if (const auto* ve = models_.find("voicevox-engine")) {
                                            queue_model_download(*ve);
                                        }
                                    }
                                    if (p.icon_btn(glyph::globe, "Website", button_variant::subtle)) {
                                        ::ShellExecuteW(nullptr, L"open", L"https://voicevox.hiroshiba.jp/", nullptr, nullptr, SW_SHOWNORMAL);
                                    }
                                }
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_wrapped_colored(
                                        pal.text_dim,
                                        "Downloads & configures official VOICEVOX ONNX DirectML engine automatically (30+ iconic cute Japanese anime voices: Kasukabe Tsumugi, Zundamon, Shikoku Metan, Amehare Hau, etc.).");
                                }
                                if (dl_vv.state == core::DownloadState::failed && !dl_vv.error.empty()) {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_wrapped_colored(pal.danger, dl_vv.error);
                                }
                            }

                            // Auto-probe live voices once per endpoint (and automatically when matching sidecar starts)
                            const std::string probe_key = std::format("2|{}", norm_url);
                            const bool sidecar_just_started = (sidecar_matches_cur && !prev_tts_sidecar_running_);
                            prev_tts_sidecar_running_       = sidecar_matches_cur;
                            if (last_tts_voice_probe_key_ != probe_key || sidecar_just_started) {
                                last_tts_voice_probe_key_ = probe_key;
                                coord_.fetch_remote_tts_voices_async(false, false);
                            }

                            const auto rv = coord_.remote_tts_voices_snapshot();
                            const bool has_live = (rv.provider == 2 && rv.endpoint_url == norm_url && !rv.voices.empty());

                            std::vector<std::string> v_ids{""};
                            std::vector<std::string> v_labels{"Auto (Default Voice)"};
                            if (has_live) {
                                for (const auto& v : rv.voices) {
                                    v_ids.push_back(v.id);
                                    v_labels.push_back(v.label);
                                }
                            } else if (is_aivis) {
                                v_ids.emplace_back("888753760");  v_labels.emplace_back("まお - ノーマル (Default)");
                                v_ids.emplace_back("888753761");  v_labels.emplace_back("まお - ふつー");
                                v_ids.emplace_back("888753762");  v_labels.emplace_back("まお - あまあま");
                                v_ids.emplace_back("888753763");  v_labels.emplace_back("まお - おちつき");
                                v_ids.emplace_back("1717361472"); v_labels.emplace_back("みちのくあいり - 標準");
                                v_ids.emplace_back("1878365376"); v_labels.emplace_back("コハク - ノーマル");
                            } else {
                                v_ids.emplace_back("3"); v_labels.emplace_back("Zundamon - Normal");
                                v_ids.emplace_back("2"); v_labels.emplace_back("Shikoku Metan - Normal");
                                v_ids.emplace_back("8"); v_labels.emplace_back("Kasukabe Tsumugi - Normal");
                            }

                            int v_idx = 0;
                            if (!settings_.tts_voice.empty()) {
                                bool found = false;
                                for (std::size_t i = 1; i < v_ids.size(); ++i) {
                                    if (v_ids[i] == settings_.tts_voice) {
                                        v_idx = static_cast<int>(i);
                                        found = true;
                                        break;
                                    }
                                }
                                if (!found) {
                                    v_idx = static_cast<int>(v_ids.size());
                                    v_ids.push_back(settings_.tts_voice);
                                    v_labels.push_back(std::format("Custom Speaker ({})", settings_.tts_voice));
                                }
                            }

                            {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_dim(has_live
                                                ? std::format("Voice / Speaker ({} available from server)", rv.voices.size())
                                                : "Voice / Speaker");
                            }
                            if (auto r = ui.row({col_weight(1.0f), col_fixed(134.0f)}, tokens::space_sm, valign::center)) {
                                ui.set_next_item_width(-1.0f);
                                if (ui.combo("##tts_vv_voice_cb", v_idx, item_list{v_labels})) {
                                    settings_.tts_voice = (v_idx > 0 && v_idx < static_cast<int>(v_ids.size()))
                                        ? v_ids[static_cast<std::size_t>(v_idx)]
                                        : std::string{};
                                    commit_tts = true;
                                }
                                ui.row_next();
                                ui.set_next_item_align(halign::stretch);
                                auto d = ui.disabled_if(rv.loading);
                                if (p.icon_btn(glyph::refresh,
                                               rv.loading ? "Loading..." : (has_live ? "Refresh" : "Load Voices"),
                                               button_variant::outline)) {
                                    coord_.fetch_remote_tts_voices_async(sidecar_cfg_matches, true);
                                }
                            }
                            if (rv.loading && rv.provider == 2 && rv.endpoint_url == norm_url) {
                                if (auto h = ui.hstack("##tts_vv_ld", {.gap = tokens::space_sm, .align_y = valign::center})) {
                                    ui.spinner(12.0f, pal.accent);
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim(sidecar_cfg_matches && !sidecar_matches_cur
                                                    ? "Starting engine & loading voices.."
                                                    : "Loading voices from server..");
                                }
                            } else if (rv.provider == 2 && rv.endpoint_url == norm_url && !rv.error.empty()) {
                                auto cf = ui.with_font(fonts_.caption);
                                ui.text_wrapped_colored(pal.warning, rv.error);
                            }

                            {
                                const std::string active_sc_origin = audio::extract_url_origin(snap.tts_sidecar_health_url);
                                if (snap.tts_sidecar_starting) {
                                    if (auto h = ui.hstack("##tts_vv_sc_st", {.gap = tokens::space_sm, .align_y = valign::center})) {
                                        ui.spinner(12.0f, pal.accent);
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_colored(pal.accent_hover,
                                                        snap.tts_sidecar_status.empty() ? "Starting managed sidecar..." : snap.tts_sidecar_status);
                                    }
                                } else {
                                    auto cf = ui.with_font(fonts_.caption);
                                    if (sidecar_matches_cur) {
                                        ui.text_colored(pal.success,
                                                        std::format("Managed Sidecar Running · {}", norm_url));
                                    } else if (snap.tts_sidecar_running && !active_sc_origin.empty()) {
                                        ui.text_wrapped_colored(
                                            pal.warning,
                                            std::format("Managed sidecar is running on {} (does not match {})",
                                                        active_sc_origin, norm_url));
                                    } else if (is_aivis && !managed_aivis.empty()) {
                                        ui.text_colored(
                                            pal.success,
                                            "Managed AivisSpeech Ready (auto-launches on first speech or Load Voices)");
                                    } else if (!is_aivis && sidecar_cfg_matches) {
                                        ui.text_colored(
                                            pal.success,
                                            "Managed VOICEVOX Sidecar Ready (auto-launches on first speech or Load Voices)");
                                    } else {
                                        ui.text_wrapped_colored(
                                            pal.text_dim,
                                            std::format("Endpoint: {} ({} or configure custom server/sidecar in Advanced below)",
                                                        norm_url, is_aivis ? "start AivisSpeech" : "start VOICEVOX"));
                                    }
                                }
                            }

                            // 1-click Expression Presets + optional fine-tuning (reduces flat/robotic VOICEVOX delivery)
                            {
                                auto apply_vv_preset = [&](float inton, float pitch, float pause, float tempo, bool upspeak) {
                                    settings_.tts_voicevox_intonation     = inton;
                                    settings_.tts_voicevox_pitch          = pitch;
                                    settings_.tts_voicevox_pause_scale    = pause;
                                    settings_.tts_voicevox_tempo_dynamics = tempo;
                                    settings_.tts_voicevox_upspeak        = upspeak;
                                    commit_tts                            = true;
                                };
                                auto near_f = [](float a, float b) { return std::abs(a - b) < 0.015f; };
                                const bool is_natural = near_f(settings_.tts_voicevox_intonation, 1.18f) &&
                                                        near_f(settings_.tts_voicevox_pitch, 0.0f) &&
                                                        near_f(settings_.tts_voicevox_pause_scale, 1.10f);
                                const bool is_lively  = near_f(settings_.tts_voicevox_intonation, 1.30f) &&
                                                        near_f(settings_.tts_voicevox_pitch, 0.02f);
                                const bool is_calm    = near_f(settings_.tts_voicevox_intonation, 1.05f) &&
                                                        near_f(settings_.tts_voicevox_pitch, -0.02f);
                                const bool is_default = near_f(settings_.tts_voicevox_intonation, 1.00f) &&
                                                        near_f(settings_.tts_voicevox_pitch, 0.0f) &&
                                                        near_f(settings_.tts_voicevox_pause_scale, 1.00f);

                                if (auto h = ui.hstack("##vv_presets", {.gap = tokens::space_xs, .align_y = valign::center, .wrap = true})) {
                                    {
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_dim("Expression:");
                                    }
                                    if (ui.button("Natural##vvp", is_natural ? button_variant::primary : button_variant::outline)) {
                                        apply_vv_preset(1.18f, 0.0f, 1.10f, 1.10f, true);
                                    }
                                    if (ui.button("Lively Anime##vvp", is_lively ? button_variant::primary : button_variant::outline)) {
                                        apply_vv_preset(1.30f, 0.02f, 1.05f, 1.25f, true);
                                    }
                                    if (ui.button("Calm##vvp", is_calm ? button_variant::primary : button_variant::outline)) {
                                        apply_vv_preset(1.05f, -0.02f, 1.20f, 0.95f, true);
                                    }
                                    if (ui.button("Engine Default##vvp", is_default ? button_variant::primary : button_variant::subtle)) {
                                        apply_vv_preset(1.00f, 0.0f, 1.00f, 1.00f, true);
                                    }
                                }

                                if (ui.collapsing_header("Fine-Tune Voice Expression (Intonation, Pitch, Pauses)##vv_expr")) {
                                    (void)ui.slider("Intonation / Expressiveness (1.15-1.30 reduces robotic flatness)",
                                                    settings_.tts_voicevox_intonation, 0.50f, 1.60f);
                                    commit_tts |= ui.item_deactivated_after_edit();
                                    (void)ui.slider("Pitch Shift (keep near 0.00 to avoid robotic distortion)",
                                                    settings_.tts_voicevox_pitch, -0.10f, 0.10f);
                                    commit_tts |= ui.item_deactivated_after_edit();
                                    (void)ui.slider("Pause Length at Punctuation",
                                                    settings_.tts_voicevox_pause_scale, 0.50f, 1.80f);
                                    commit_tts |= ui.item_deactivated_after_edit();
                                    if (is_aivis) {
                                        (void)ui.slider("Tempo Dynamics / Cadence (AivisSpeech)",
                                                        settings_.tts_voicevox_tempo_dynamics, 0.50f, 1.80f);
                                        commit_tts |= ui.item_deactivated_after_edit();
                                    }
                                    if (ui.toggle("Natural Question Upspeak (raise pitch on '?' sentences)",
                                                  settings_.tts_voicevox_upspeak)) {
                                        commit_tts = true;
                                    }
                                }

                                if (!is_aivis) {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_wrapped_colored(
                                        pal.text_faint,
                                        "Tip: AivisSpeech (Natural JA) above uses 44.1 kHz Style-Bert-VITS2 and sounds noticeably more human than classic 24 kHz VOICEVOX.");
                                }
                            }
                        } else if (settings_.tts_provider == 3) {
                            const std::string oa_mod_lo  = core::text::to_lower_ascii(core::text::trim(settings_.tts_openai_model));
                            const std::string oa_url_lo  = core::text::to_lower_ascii(core::text::trim(settings_.tts_openai_url));
                            const bool is_fish_speech    = (oa_mod_lo == "fish-speech" || oa_url_lo.ends_with("/v1/tts"));
                            const bool is_gptsovits      = !is_fish_speech && (oa_mod_lo == "gpt-sovits" || oa_url_lo.ends_with("/tts"));
                            const bool is_kokoro         = !is_fish_speech && !is_gptsovits &&
                                                           (oa_url_lo.find("127.0.0.1") != std::string::npos ||
                                                            oa_url_lo.find("localhost") != std::string::npos);
                            const bool is_openai_cloud   = !is_fish_speech && !is_gptsovits && !is_kokoro;

                            const std::string managed_gsv_exe   = models_.gptsovits_exe_path();
                            const std::string managed_gsv_root  = models_.gptsovits_root_dir();
                            const auto        dl_gsv            = models_.status_for("gptsovits-engine");
                            const bool        dl_gsv_busy       = (dl_gsv.state == core::DownloadState::downloading ||
                                                                   dl_gsv.state == core::DownloadState::extracting);
                            const std::string managed_fish_exe  = models_.fish_speech_exe_path();
                            const std::string managed_fish_root = models_.fish_speech_root_dir();
                            const auto        dl_fish           = models_.status_for("fish-speech-engine");
                            const bool        dl_fish_busy      = (dl_fish.state == core::DownloadState::downloading ||
                                                                   dl_fish.state == core::DownloadState::extracting);

                            auto apply_api_preset = [&](std::string url, std::string model, bool disable_sidecar) {
                                settings_.tts_openai_url   = std::move(url);
                                settings_.tts_openai_model = std::move(model);
                                settings_.tts_voice.clear();
                                last_tts_voice_probe_key_.clear();
                                voice_refs_loaded_ = false;
                                gsv_ref_custom_    = false;
                                fish_ref_custom_   = false;

                                bool configured_sc = false;
                                if (!disable_sidecar && settings_.tts_openai_model == "gpt-sovits") {
                                    std::string exe  = managed_gsv_exe;
                                    std::string root = managed_gsv_root;
                                    if (exe.empty()) {
                                        auto loc = detect_local_gptsovits();
                                        exe  = std::move(loc.first);
                                        root = std::move(loc.second);
                                    }
                                    if (!exe.empty() && !root.empty()) {
                                        settings_.tts_sidecar_enabled    = true;
                                        settings_.tts_sidecar_exe        = exe;
                                        settings_.tts_sidecar_args       = std::format("\"{}\" -a 127.0.0.1 -p 9880",
                                                                                       core::paths::join(root, "api_v2.py"));
                                        settings_.tts_sidecar_health_url = "http://127.0.0.1:9880/openapi.json";
                                        configured_sc                    = true;
                                        ui.toast("GPT-SoVITS Auto-Configured",
                                                 "Detected GPT-SoVITS and enabled auto-launch GPU sidecar on :9880",
                                                 toast_kind::success, 3.2f);
                                    }
                                } else if (!disable_sidecar && settings_.tts_openai_model == "fish-speech") {
                                    std::string exe = managed_fish_exe;
                                    if (exe.empty()) {
                                        exe = detect_local_fish_speech().first;
                                    }
                                    if (!exe.empty()) {
                                        settings_.tts_sidecar_enabled    = true;
                                        settings_.tts_sidecar_exe        = exe;
                                        settings_.tts_sidecar_args       =
                                            "-m tools.api_server --listen 127.0.0.1:8080 "
                                            "--llama-checkpoint-path checkpoints/fish-speech-1.5 "
                                            "--decoder-checkpoint-path checkpoints/fish-speech-1.5/firefly-gan-vq-fsq-8x1024-21hz-generator.pth";
                                        settings_.tts_sidecar_health_url = "http://127.0.0.1:8080/v1/health";
                                        configured_sc                    = true;
                                        ui.toast("Fish Speech Auto-Configured",
                                                 "Detected Fish Speech and enabled auto-launch GPU sidecar on :8080",
                                                 toast_kind::success, 3.2f);
                                    }
                                }

                                if (!configured_sc &&
                                    (disable_sidecar ||
                                     (!settings_.tts_sidecar_health_url.empty() &&
                                      !audio::tts_sidecar_matches_endpoint(settings_.tts_sidecar_health_url, settings_.tts_openai_url)))) {
                                    settings_.tts_sidecar_enabled = false;
                                    if (!disable_sidecar) {
                                        settings_.tts_sidecar_exe.clear();
                                        settings_.tts_sidecar_args.clear();
                                        settings_.tts_sidecar_health_url.clear();
                                    }
                                }
                                if (snap.tts_sidecar_running &&
                                    (disable_sidecar ||
                                     !audio::tts_sidecar_matches_endpoint(snap.tts_sidecar_health_url, settings_.tts_openai_url))) {
                                    coord_.stop_tts_sidecar();
                                }
                                commit_tts = true;
                            };

                            if (auto h = ui.hstack("##tts_oa_eng", {.gap = tokens::space_xs, .align_y = valign::center, .wrap = true})) {
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim("Preset:");
                                }
                                if (ui.button("GPT-SoVITS (:9880)", is_gptsovits ? button_variant::primary : button_variant::outline)) {
                                    apply_api_preset("http://127.0.0.1:9880/tts", "gpt-sovits", false);
                                }
                                if (ui.button("Fish Speech (:8080)", is_fish_speech ? button_variant::primary : button_variant::outline)) {
                                    apply_api_preset("http://127.0.0.1:8080/v1/tts", "fish-speech", false);
                                }
                                if (ui.button("Kokoro Local (:8880)", is_kokoro ? button_variant::primary : button_variant::outline)) {
                                    apply_api_preset("http://127.0.0.1:8880/v1", "kokoro", false);
                                }
                                if (ui.button("OpenAI Cloud (tts-1)", is_openai_cloud ? button_variant::primary : button_variant::outline)) {
                                    apply_api_preset("https://api.openai.com/v1", "tts-1", true);
                                }
                            }

                            std::string norm_url = std::string{core::text::trim(settings_.tts_openai_url)};
                            while (!norm_url.empty() && norm_url.back() == '/') { norm_url.pop_back(); }
                            const bool sidecar_matches_cur =
                                snap.tts_sidecar_running &&
                                audio::tts_sidecar_matches_endpoint(snap.tts_sidecar_health_url, norm_url);
                            const bool sidecar_cfg_matches =
                                settings_.tts_sidecar_enabled &&
                                !core::text::trim(settings_.tts_sidecar_exe).empty() &&
                                (settings_.tts_sidecar_health_url.empty() ||
                                 audio::tts_sidecar_matches_endpoint(settings_.tts_sidecar_health_url, norm_url));

                            if (is_gptsovits) {
                                if (dl_gsv_busy) {
                                    const std::uint64_t total_b = (dl_gsv.bytes_total > 0) ? dl_gsv.bytes_total : 8185086602ULL;
                                    const float frac = (dl_gsv.state == core::DownloadState::extracting)
                                        ? 1.0f
                                        : std::clamp(static_cast<float>(dl_gsv.bytes_done) / static_cast<float>(total_b), 0.0f, 1.0f);
                                    {
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_wrapped_colored(
                                            pal.accent_hover,
                                            dl_gsv.state == core::DownloadState::extracting
                                                ? "Extracting GPT-SoVITS v2Pro portable package (this takes 1-3 min)..."
                                                : std::format("Downloading GPT-SoVITS v2Pro: {:.2f} / {:.2f} GB",
                                                              static_cast<double>(dl_gsv.bytes_done) / (1024.0 * 1024.0 * 1024.0),
                                                              static_cast<double>(total_b) / (1024.0 * 1024.0 * 1024.0)));
                                    }
                                    ui.progress_bar(frac);
                                    if (dl_gsv.state == core::DownloadState::downloading &&
                                        p.icon_btn(glyph::close, "Cancel Download##gsv", button_variant::danger)) {
                                        models_.cancel_download("gptsovits-engine");
                                    }
                                } else if (managed_gsv_exe.empty() && !sidecar_cfg_matches) {
                                    if (auto h = ui.hstack("##tts_gsv_dl", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                                        if (p.icon_btn(glyph::download, "Auto-Install GPT-SoVITS v2Pro (~7.6 GB)", button_variant::primary)) {
                                            if (const auto* ge = models_.find("gptsovits-engine")) {
                                                queue_model_download(*ge);
                                            }
                                        }
                                        if (p.icon_btn(glyph::globe, "GitHub", button_variant::subtle)) {
                                            ::ShellExecuteW(nullptr, L"open", L"https://github.com/RVC-Boss/GPT-SoVITS", nullptr, nullptr, SW_SHOWNORMAL);
                                        }
                                    }
                                    {
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_wrapped_colored(
                                            pal.text_dim,
                                            "Downloads & configures portable GPT-SoVITS v2Pro automatically (best Chinese/Japanese anime character voices). Advanced users can point to their own server in Advanced below.");
                                    }
                                    if (dl_gsv.state == core::DownloadState::failed && !dl_gsv.error.empty()) {
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_wrapped_colored(pal.danger, dl_gsv.error);
                                    }
                                }

                                if (!voice_refs_loaded_) {
                                    const std::string gr = !managed_gsv_root.empty()
                                        ? managed_gsv_root
                                        : audio::infer_sidecar_working_dir(settings_.tts_sidecar_exe);
                                    gsv_ref_clips_     = scan_reference_voice_clips(gr);
                                    fish_ref_ids_      = scan_fish_reference_ids(managed_fish_root);
                                    voice_refs_loaded_ = true;
                                }

                                std::vector<std::string> clip_labels{"Select a voice clip (or Browse WAV)..."};
                                std::vector<std::string> clip_paths{""};
                                int clip_idx = 0;
                                for (const auto& [lbl, path] : gsv_ref_clips_) {
                                    if (core::text::to_lower_ascii(path) == core::text::to_lower_ascii(settings_.tts_ref_audio_path)) {
                                        clip_idx = static_cast<int>(clip_labels.size());
                                    }
                                    clip_labels.push_back(lbl);
                                    clip_paths.push_back(path);
                                }
                                const int custom_clip_idx = static_cast<int>(clip_labels.size());
                                clip_labels.emplace_back("Custom WAV path...");
                                if (!settings_.tts_ref_audio_path.empty() && clip_idx == 0) {
                                    clip_idx = custom_clip_idx;
                                } else if (gsv_ref_custom_) {
                                    clip_idx = custom_clip_idx;
                                }

                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim("Character Reference Voice Clip (5-10s clean WAV)");
                                }
                                if (auto r = ui.row({col_weight(1.0f), col_fixed(104.0f), col_fixed(116.0f)}, tokens::space_sm, valign::center)) {
                                    ui.set_next_item_width(-1.0f);
                                    if (ui.combo("##tts_gsv_clip_cb", clip_idx, item_list{clip_labels})) {
                                        if (clip_idx == custom_clip_idx) {
                                            gsv_ref_custom_ = true;
                                        } else if (clip_idx > 0 && clip_idx < custom_clip_idx) {
                                            gsv_ref_custom_             = false;
                                            settings_.tts_ref_audio_path = clip_paths[static_cast<std::size_t>(clip_idx)];
                                            if (const std::string tr = read_sibling_transcript(settings_.tts_ref_audio_path); !tr.empty()) {
                                                settings_.tts_ref_text = tr;
                                            }
                                            commit_tts = true;
                                        } else {
                                            gsv_ref_custom_ = false;
                                            settings_.tts_ref_audio_path.clear();
                                            commit_tts = true;
                                        }
                                    }
                                    ui.row_next();
                                    ui.set_next_item_align(halign::stretch);
                                    if (ui.button("Browse WAV", button_variant::outline)) {
                                        if (const std::string picked = browse_open_file(
                                                L"Select Character Voice Sample (5-10s WAV/MP3/FLAC)",
                                                L"Audio Files (*.wav;*.mp3;*.flac)\0*.wav;*.mp3;*.flac\0All Files (*.*)\0*.*\0");
                                            !picked.empty()) {
                                            settings_.tts_ref_audio_path = picked;
                                            if (const std::string tr = read_sibling_transcript(picked); !tr.empty()) {
                                                settings_.tts_ref_text = tr;
                                            }
                                            voice_refs_loaded_ = false;
                                            commit_tts         = true;
                                        }
                                    }
                                    ui.row_next();
                                    ui.set_next_item_align(halign::stretch);
                                    if (ui.button("Voices Folder", button_variant::subtle)) {
                                        const std::string vdir = core::paths::join(core::paths::models_dir(), "voices");
                                        (void)core::paths::ensure_dir(vdir);
                                        ::ShellExecuteW(nullptr, L"open", core::text::widen(vdir).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                                        voice_refs_loaded_ = false;
                                    }
                                }
                                if (clip_idx == custom_clip_idx) {
                                    ui.set_next_item_width(-1.0f);
                                    (void)ui.input_text("##tts_gsv_wav", settings_.tts_ref_audio_path, "C:\\path\\to\\anime_girl.wav");
                                    commit_tts |= ui.item_deactivated_after_edit();
                                }
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim("Reference Audio Transcript (auto-loaded from matching .txt if present)");
                                }
                                ui.set_next_item_width(-1.0f);
                                (void)ui.input_text("##tts_gsv_txt", settings_.tts_ref_text, "你好呀，今天也一起去冒险吧！");
                                commit_tts |= ui.item_deactivated_after_edit();
                                if (core::text::trim(settings_.tts_ref_text).empty()) {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_wrapped_colored(
                                        pal.warning,
                                        "Tip: Enter the exact words spoken in your 3-10s clean WAV clip (no music/silence tail)  leaving transcript blank makes GPT-SoVITS sound breathy or trail off.");
                                }
                            } else if (is_fish_speech) {
                                if (dl_fish_busy) {
                                    const std::uint64_t total_b = (dl_fish.bytes_total > 0) ? dl_fish.bytes_total : 22000000ULL;
                                    const float frac = (dl_fish.state == core::DownloadState::extracting)
                                        ? 0.65f
                                        : std::clamp(static_cast<float>(dl_fish.bytes_done) / static_cast<float>(total_b) * 0.25f, 0.0f, 0.25f);
                                    {
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_wrapped_colored(
                                            pal.accent_hover,
                                            dl_fish.state == core::DownloadState::extracting
                                                ? (!dl_fish.status_detail.empty()
                                                       ? dl_fish.status_detail
                                                       : std::string{"Setting up isolated Python 3.12 & Fish Speech 1.5..."})
                                                : std::format("Downloading Fish Speech bootstrap: {:.1f} / {:.1f} MB",
                                                              static_cast<double>(dl_fish.bytes_done) / (1024.0 * 1024.0),
                                                              static_cast<double>(total_b) / (1024.0 * 1024.0)));
                                    }
                                    ui.progress_bar(frac);
                                    if (p.icon_btn(glyph::close, "Cancel Setup##fish", button_variant::danger)) {
                                        models_.cancel_download("fish-speech-engine");
                                    }
                                } else if (managed_fish_exe.empty() && !sidecar_cfg_matches) {
                                    if (auto h = ui.hstack("##tts_fish_dl", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                                        if (p.icon_btn(glyph::download, "Auto-Install Fish Speech 1.5 (~1.5 GB+)", button_variant::primary)) {
                                            if (const auto* fe = models_.find("fish-speech-engine")) {
                                                queue_model_download(*fe);
                                            }
                                        }
                                        if (p.icon_btn(glyph::globe, "GitHub", button_variant::subtle)) {
                                            ::ShellExecuteW(nullptr, L"open", L"https://github.com/fishaudio/fish-speech", nullptr, nullptr, SW_SHOWNORMAL);
                                        }
                                    }
                                    {
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_wrapped_colored(
                                            pal.text_dim,
                                            "Automatically installs isolated Python 3.12 + PyTorch + Fish Speech 1.5 weights (zero manual setup). Advanced users can point to their own server or api.fish.audio in Advanced below.");
                                    }
                                    if (dl_fish.state == core::DownloadState::failed && !dl_fish.error.empty()) {
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_wrapped_colored(pal.danger, dl_fish.error);
                                    }
                                }

                                if (!voice_refs_loaded_) {
                                    const std::string fr = !managed_fish_root.empty()
                                        ? managed_fish_root
                                        : audio::infer_sidecar_working_dir(settings_.tts_sidecar_exe);
                                    fish_ref_ids_      = scan_fish_reference_ids(fr);
                                    gsv_ref_clips_     = scan_reference_voice_clips(managed_gsv_root);
                                    voice_refs_loaded_ = true;
                                }

                                std::vector<std::string> ref_labels{"Default Voice (Built-in)"};
                                std::vector<std::string> ref_ids{""};
                                int ref_idx = 0;
                                for (const auto& id : fish_ref_ids_) {
                                    if (id == settings_.tts_voice) {
                                        ref_idx = static_cast<int>(ref_labels.size());
                                    }
                                    ref_labels.push_back(id);
                                    ref_ids.push_back(id);
                                }
                                const int custom_ref_idx = static_cast<int>(ref_labels.size());
                                ref_labels.emplace_back("Custom Reference ID...");
                                if (!settings_.tts_voice.empty() && ref_idx == 0) {
                                    ref_idx = custom_ref_idx;
                                } else if (fish_ref_custom_) {
                                    ref_idx = custom_ref_idx;
                                }

                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim("Voice Reference (drop voice folders into References Folder, or pick Custom ID)");
                                }
                                if (auto r = ui.row({col_weight(1.0f), col_fixed(92.0f), col_fixed(136.0f)}, tokens::space_sm, valign::center)) {
                                    ui.set_next_item_width(-1.0f);
                                    if (ui.combo("##tts_fish_ref_cb", ref_idx, item_list{ref_labels})) {
                                        if (ref_idx == custom_ref_idx) {
                                            fish_ref_custom_ = true;
                                        } else if (ref_idx > 0 && ref_idx < custom_ref_idx) {
                                            fish_ref_custom_    = false;
                                            settings_.tts_voice = ref_ids[static_cast<std::size_t>(ref_idx)];
                                            commit_tts          = true;
                                        } else {
                                            fish_ref_custom_ = false;
                                            settings_.tts_voice.clear();
                                            commit_tts = true;
                                        }
                                    }
                                    ui.row_next();
                                    ui.set_next_item_align(halign::stretch);
                                    if (p.icon_btn(glyph::refresh, "Refresh##fref", button_variant::outline)) {
                                        voice_refs_loaded_ = false;
                                    }
                                    ui.row_next();
                                    ui.set_next_item_align(halign::stretch);
                                    if (ui.button("References Folder", button_variant::subtle)) {
                                        const std::string fr = !managed_fish_root.empty()
                                            ? managed_fish_root
                                            : audio::infer_sidecar_working_dir(settings_.tts_sidecar_exe);
                                        const std::string rdir = !fr.empty() && fr != "."
                                            ? core::paths::join(fr, "references")
                                            : core::paths::join(core::paths::models_dir(), "voices");
                                        (void)core::paths::ensure_dir(rdir);
                                        ::ShellExecuteW(nullptr, L"open", core::text::widen(rdir).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                                        voice_refs_loaded_ = false;
                                    }
                                }
                                if (ref_idx == custom_ref_idx) {
                                    ui.set_next_item_width(-1.0f);
                                    (void)ui.input_text("##tts_fish_ref", settings_.tts_voice, "reference_id (e.g. furina)");
                                    commit_tts |= ui.item_deactivated_after_edit();
                                }
                            } else {
                                const std::string probe_key = std::format("3|{}", norm_url);
                                const bool sidecar_just_started = (sidecar_matches_cur && !prev_tts_sidecar_running_);
                                prev_tts_sidecar_running_       = sidecar_matches_cur;
                                if (is_kokoro && (last_tts_voice_probe_key_ != probe_key || sidecar_just_started)) {
                                    last_tts_voice_probe_key_ = probe_key;
                                    coord_.fetch_remote_tts_voices_async(false, false);
                                }

                                const auto rv = coord_.remote_tts_voices_snapshot();
                                const bool has_live = (rv.provider == 3 && rv.endpoint_url == norm_url && !rv.voices.empty());

                                std::vector<std::string> v_ids{""};
                                std::vector<std::string> v_labels{"Auto (Match Language)"};
                                if (has_live) {
                                    for (const auto& v : rv.voices) {
                                        v_ids.push_back(v.id);
                                        v_labels.push_back(v.label);
                                    }
                                } else if (is_kokoro) {
                                    const std::pair<const char*, const char*> k_def[] = {
                                        {"af_heart", "af_heart (EN-US Female)"},
                                        {"af_bella", "af_bella (EN-US Female)"},
                                        {"am_adam",  "am_adam (EN-US Male)"},
                                        {"bf_emma",  "bf_emma (EN-UK Female)"},
                                        {"jf_alpha", "jf_alpha (JA Female)"},
                                        {"jf_gongitsune", "jf_gongitsune (JA Female)"},
                                        {"jm_kumo",  "jm_kumo (JA Male)"},
                                        {"zf_xiaobei", "zf_xiaobei (ZH Female)"},
                                        {"zm_yunjian", "zm_yunjian (ZH Male)"},
                                    };
                                    for (const auto& [id, lbl] : k_def) {
                                        v_ids.emplace_back(id);
                                        v_labels.emplace_back(lbl);
                                    }
                                } else {
                                    const char* k_oa[] = {"nova", "alloy", "ash", "coral", "echo", "fable", "onyx", "sage", "shimmer"};
                                    for (const char* name : k_oa) {
                                        v_ids.emplace_back(name);
                                        v_labels.emplace_back(name);
                                    }
                                }

                                int v_idx = 0;
                                if (!settings_.tts_voice.empty()) {
                                    bool found = false;
                                    for (std::size_t i = 1; i < v_ids.size(); ++i) {
                                        if (v_ids[i] == settings_.tts_voice) {
                                            v_idx = static_cast<int>(i);
                                            found = true;
                                            break;
                                        }
                                    }
                                    if (!found) {
                                        v_idx = static_cast<int>(v_ids.size());
                                        v_ids.push_back(settings_.tts_voice);
                                        v_labels.push_back(std::format("Custom ({})", settings_.tts_voice));
                                    }
                                }

                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim(has_live
                                                    ? std::format("Voice ({} available from server)", rv.voices.size())
                                                    : "Voice");
                                }
                                if (auto r = ui.row({col_weight(1.0f), col_fixed(134.0f)}, tokens::space_sm, valign::center)) {
                                    ui.set_next_item_width(-1.0f);
                                    if (ui.combo("##tts_oa_voice_cb", v_idx, item_list{v_labels})) {
                                        settings_.tts_voice = (v_idx > 0 && v_idx < static_cast<int>(v_ids.size()))
                                            ? v_ids[static_cast<std::size_t>(v_idx)]
                                            : std::string{};
                                        commit_tts = true;
                                    }
                                    ui.row_next();
                                    ui.set_next_item_align(halign::stretch);
                                    auto d = ui.disabled_if(rv.loading);
                                    if (p.icon_btn(glyph::refresh,
                                                   rv.loading ? "Loading..." : (has_live ? "Refresh" : "Load Voices"),
                                                   button_variant::outline)) {
                                        coord_.fetch_remote_tts_voices_async(sidecar_cfg_matches, true);
                                    }
                                }
                                if (rv.loading && rv.provider == 3 && rv.endpoint_url == norm_url) {
                                    if (auto h = ui.hstack("##tts_oa_ld", {.gap = tokens::space_sm, .align_y = valign::center})) {
                                        ui.spinner(12.0f, pal.accent);
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_dim("Loading voices from server...");
                                    }
                                } else if (rv.provider == 3 && rv.endpoint_url == norm_url && !rv.error.empty()) {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_wrapped_colored(pal.warning, rv.error);
                                }
                            }
                            {
                                if (snap.tts_sidecar_starting) {
                                    if (auto h = ui.hstack("##tts_oa_sc_st", {.gap = tokens::space_sm, .align_y = valign::center})) {
                                        ui.spinner(12.0f, pal.accent);
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_colored(pal.accent_hover,
                                                        snap.tts_sidecar_status.empty() ? "Starting managed sidecar..." : snap.tts_sidecar_status);
                                    }
                                } else {
                                    auto cf = ui.with_font(fonts_.caption);
                                    if (sidecar_matches_cur) {
                                        ui.text_colored(pal.success,
                                                        std::format("Managed Sidecar Running · {} · Model: {}",
                                                                    norm_url, settings_.tts_openai_model));
                                    } else if (is_gptsovits && (!managed_gsv_exe.empty() || sidecar_cfg_matches)) {
                                        ui.text_colored(pal.success,
                                                        "Managed GPT-SoVITS Ready (auto-launches on first speech)");
                                    } else if (is_fish_speech && (!managed_fish_exe.empty() || sidecar_cfg_matches)) {
                                        ui.text_colored(pal.success,
                                                        "Managed Fish Speech Ready (auto-launches on first speech)");
                                    } else {
                                        ui.text_dim(std::format("Endpoint: {} · Model: {}",
                                                                norm_url, settings_.tts_openai_model));
                                    }
                                }
                            }
                        } else if (settings_.tts_provider == 4) {
                            const bool rt_ok    = models_.sherpa_runtime_has_tts();
                            const bool model_ok = !resolved_tts_id.empty() && models_.is_installed(resolved_tts_id);
                            const auto dl_rt    = models_.status_for("sherpa-runtime");
                            const auto dl_mod   = rec_tts_id.empty() ? core::ActiveDownloadSnapshot{} : models_.status_for(rec_tts_id);
                            const bool dl_rt_busy = (dl_rt.state == core::DownloadState::downloading ||
                                                     dl_rt.state == core::DownloadState::extracting);
                            const bool dl_m_busy  = (dl_mod.state == core::DownloadState::downloading ||
                                                     dl_mod.state == core::DownloadState::extracting);
                            const bool dl_busy    = dl_rt_busy || dl_m_busy;
                            const auto* rec_entry = models_.find(rec_tts_id);
                            const std::string rec_name = rec_entry ? rec_entry->name : rec_tts_id;

                            if (dl_busy) {
                                std::uint64_t done_b  = 0;
                                std::uint64_t total_b = 0;
                                if (dl_rt_busy) {
                                    done_b  += dl_rt.bytes_done;
                                    total_b += (dl_rt.bytes_total > 0) ? dl_rt.bytes_total : 8500000ULL;
                                }
                                if (dl_m_busy) {
                                    done_b  += dl_mod.bytes_done;
                                    total_b += (dl_mod.bytes_total > 0) ? dl_mod.bytes_total : (rec_entry ? rec_entry->expected_bytes : 120000000ULL);
                                }
                                const float frac = (total_b > 0)
                                    ? std::clamp(static_cast<float>(done_b) / static_cast<float>(total_b), 0.0f, 1.0f)
                                    : 0.0f;
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_wrapped_colored(
                                        pal.accent_hover,
                                        std::format("Setting up voice ({}): {:.1f} / {:.1f} MB",
                                                    rec_name,
                                                    static_cast<double>(done_b) / (1024.0 * 1024.0),
                                                    static_cast<double>(total_b) / (1024.0 * 1024.0)));
                                }
                                ui.progress_bar(frac);
                                if (p.icon_btn(glyph::close, "Cancel Setup", button_variant::danger)) {
                                    if (dl_rt_busy) { models_.cancel_download("sherpa-runtime"); }
                                    if (dl_m_busy)  { models_.cancel_download(rec_tts_id); }
                                    pending_auto_tts_activate_ = false;
                                    pending_auto_tts_model_id_.clear();
                                }
                            } else if (!rt_ok || !model_ok) {
                                std::uint64_t need_bytes = (!rt_ok ? 8551938ULL : 0ULL) +
                                                           ((!model_ok && rec_entry) ? rec_entry->expected_bytes : 0ULL);
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_wrapped_colored(
                                        pal.warning,
                                        std::format("Ready for 1-click setup: downloads ~{:.0f} MB ({}) for {} (0 VRAM).",
                                                    std::max(1.0, static_cast<double>(need_bytes) / (1024.0 * 1024.0)),
                                                    rec_name, active_tts_lang.name));
                                }
                                if (auto h = ui.hstack("##tts_sh_setup", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                                    if (p.icon_btn(glyph::download, "Auto-Setup Voice", button_variant::primary)) {
                                        start_auto_tts_setup();
                                    }
                                    if (p.icon_btn(glyph::models, "Browse Models", button_variant::outline)) {
                                        tab_ = NavTab::models;
                                    }
                                }
                            } else {
                                auto model_supports_active_tts = [&](const core::ModelCatalogEntry& me) -> bool {
                                    const auto sup_lang = [&](std::string_view code) {
                                        return me.supports_language(code) || (code == "zh-tw" && me.supports_language("zh"));
                                    };
                                    if (sup_lang(active_tts_lang.code)) { return true; }
                                    if (settings_.tts_direction == 2 && sup_lang(tgt_lang.code)) { return true; }
                                    return false;
                                };

                                std::vector<std::string> tts_ids{""};
                                std::vector<std::string> tts_names{"Auto (Match Language)"};
                                int                      sel_mod = 0;
                                for (const auto& me : models_.catalog()) {
                                    if (me.kind != core::ModelKind::tts_model || !models_.is_installed(me.id)) { continue; }
                                    if (me.id == settings_.tts_sherpa_model_id) {
                                        sel_mod = static_cast<int>(tts_ids.size());
                                    }
                                    tts_ids.push_back(me.id);
                                    if (model_supports_active_tts(me)) {
                                        tts_names.push_back(me.name);
                                    } else {
                                        tts_names.push_back(std::format("{} (not for {})", me.name, active_tts_lang.short_code));
                                    }
                                }

                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim("Local Sherpa-ONNX Voice Model");
                                }
                                ui.set_next_item_width(-1.0f);
                                if (ui.combo("##tts_sh_mod", sel_mod, item_list{tts_names})) {
                                    settings_.tts_sherpa_model_id =
                                        (sel_mod > 0 && sel_mod < static_cast<int>(tts_ids.size()))
                                            ? tts_ids[static_cast<std::size_t>(sel_mod)]
                                            : std::string{};
                                    settings_.tts_voice.clear();
                                    commit_tts = true;
                                }
                                if (!settings_.tts_sherpa_model_id.empty() &&
                                    !resolved_tts_id.empty() &&
                                    resolved_tts_id != settings_.tts_sherpa_model_id) {
                                    const auto* pref_e = models_.find(settings_.tts_sherpa_model_id);
                                    const auto* res_e  = models_.find(resolved_tts_id);
                                    auto        cf     = ui.with_font(fonts_.caption);
                                    ui.text_wrapped_colored(
                                        pal.warning,
                                        std::format("{} does not support {} - using {} instead.",
                                                    pref_e ? pref_e->name : settings_.tts_sherpa_model_id,
                                                    active_tts_lang.name,
                                                    res_e ? res_e->name : resolved_tts_id));
                                }

                                draw_sherpa_speaker_picker(true);
                            }
                        }

                        draw_output_device_picker(true);

                        (void)ui.slider("TTS Volume", settings_.tts_volume, 0.10f, 1.0f);
                        commit_tts |= ui.item_deactivated_after_edit();
                        (void)ui.slider("TTS Speed", settings_.tts_speed, 0.70f, 1.50f);
                        commit_tts |= ui.item_deactivated_after_edit();

                        if (auto h = ui.hstack("##tts_btns", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                            if (ui.button("Test Voice", button_variant::outline)) {
                                const auto& sample_l = (settings_.tts_direction == 1) ? tgt_lang : my_lang;
                                coord_.test_tts(std::string{sample_l.sample_phrase}, std::string{sample_l.code});
                            }
                            if (ui.button("Stop TTS", button_variant::subtle)) {
                                coord_.stop_tts();
                            }
                            if (settings_.tts_direction == 1 || settings_.tts_direction == 2) {
                                if (ui.button(settings_.tts_mic_passthrough ? "Resume TTS" : "Mic Passthrough",
                                              settings_.tts_mic_passthrough ? button_variant::outline : button_variant::subtle)) {
                                    coord_.toggle_tts_passthrough();
                                }
                            }
                        }

                        if (!snap.tts_error.empty()) {
                            auto cf = ui.with_font(fonts_.caption);
                            ui.text_wrapped_colored(pal.warning, snap.tts_error);
                        }

                        if (ui.collapsing_header("Advanced TTS & Sidecar Settings")) {
                            if (ui.toggle("Wait for peer silence before speaking", settings_.tts_wait_for_peer_silence)) {
                                commit_tts = true;
                            }
                            if (settings_.tts_direction == 1 || settings_.tts_direction == 2) {
                                if (ui.toggle("Mic Passthrough (pause outgoing TTS temporarily)", settings_.tts_mic_passthrough)) {
                                    commit_tts = true;
                                }
                                if (ui.toggle("Enable global hotkey to toggle Mic Passthrough", settings_.tts_passthrough_hotkey_enabled)) {
                                    commit_tts = true;
                                }
                                if (settings_.tts_passthrough_hotkey_enabled) {
                                    ui.set_next_item_width(std::min(380.0f, ui.content_width()));
                                    if (ui.hotkey_chord("Passthrough Toggle Key", settings_.tts_passthrough_chord)) {
                                        commit_tts = true;
                                    }
                                }
                            }

                            if (settings_.tts_provider == 2) {
                                ui.separator();
                                if (auto r = ui.row({col_weight(1.3f), col_weight(0.7f)}, tokens::space_md)) {
                                    {
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_dim("VOICEVOX / AivisSpeech Server URL");
                                    }
                                    ui.set_next_item_width(-1.0f);
                                    (void)ui.input_text("##tts_vv_url", settings_.tts_voicevox_url, "http://127.0.0.1:10101");
                                    commit_tts |= ui.item_deactivated_after_edit();
                                    ui.row_next();
                                    {
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_dim("Speaker ID");
                                    }
                                    ui.set_next_item_width(-1.0f);
                                    (void)ui.input_text("##tts_vv_spk", settings_.tts_voice, "888753760");
                                    commit_tts |= ui.item_deactivated_after_edit();
                                }
                            } else if (settings_.tts_provider == 3) {
                                ui.separator();
                                if (auto r = ui.row({col_weight(1.2f), col_weight(0.8f), col_weight(0.8f)}, tokens::space_md)) {
                                    {
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_dim("OpenAI-Compatible Base URL");
                                    }
                                    ui.set_next_item_width(-1.0f);
                                    (void)ui.input_text("##tts_oa_url", settings_.tts_openai_url, "http://127.0.0.1:8880/v1");
                                    commit_tts |= ui.item_deactivated_after_edit();
                                    ui.row_next();
                                    {
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_dim("Model");
                                    }
                                    ui.set_next_item_width(-1.0f);
                                    (void)ui.input_text("##tts_oa_mod", settings_.tts_openai_model, "kokoro");
                                    commit_tts |= ui.item_deactivated_after_edit();
                                    ui.row_next();
                                    {
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_dim("Voice");
                                    }
                                    ui.set_next_item_width(-1.0f);
                                    (void)ui.input_text("##tts_oa_v", settings_.tts_voice, "af_heart");
                                    commit_tts |= ui.item_deactivated_after_edit();
                                }
                            } else if (settings_.tts_provider == 4) {
                                ui.separator();
                                const auto fam = audio::classify_sherpa_tts_id(resolved_tts_id);
                                (void)ui.slider("Sherpa TTS CPU Threads", settings_.tts_sherpa_threads, 1, 8);
                                commit_tts |= ui.item_deactivated_after_edit();
                                if (fam == audio::SherpaTtsFamily::supertonic || fam == audio::SherpaTtsFamily::zipvoice ||
                                    fam == audio::SherpaTtsFamily::unknown) {
                                    (void)ui.slider("Supertonic / Flow Denoise Steps", settings_.tts_sherpa_steps, 2, 16);
                                    commit_tts |= ui.item_deactivated_after_edit();
                                }
                                (void)ui.slider("Sentence Silence Scale", settings_.tts_sherpa_silence_scale, 0.05f, 0.60f);
                                commit_tts |= ui.item_deactivated_after_edit();

                                if (fam == audio::SherpaTtsFamily::pocket || fam == audio::SherpaTtsFamily::zipvoice) {
                                    {
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_dim("Reference Audio WAV Path (optional 3-10s clean voice sample)");
                                    }
                                    if (auto r = ui.row({col_weight(1.0f), col_fixed(96.0f)}, tokens::space_sm, valign::center)) {
                                        ui.set_next_item_width(-1.0f);
                                        (void)ui.input_text("##tts_ref_wav", settings_.tts_ref_audio_path, "C:\\path\\to\\voice_sample.wav");
                                        commit_tts |= ui.item_deactivated_after_edit();
                                        ui.row_next();
                                        ui.set_next_item_align(halign::stretch);
                                        if (ui.button("Browse##ref", button_variant::outline)) {
                                            if (const std::string picked = browse_open_file(
                                                    L"Select Reference Voice WAV",
                                                    L"Audio Files (*.wav;*.mp3;*.flac)\0*.wav;*.mp3;*.flac\0All Files (*.*)\0*.*\0");
                                                !picked.empty()) {
                                                settings_.tts_ref_audio_path = picked;
                                                commit_tts = true;
                                            }
                                        }
                                    }
                                    {
                                        auto cf = ui.with_font(fonts_.caption);
                                        ui.text_dim("Reference Audio Transcript (needed for ZipVoice)");
                                    }
                                    ui.set_next_item_width(-1.0f);
                                    (void)ui.input_text("##tts_ref_txt", settings_.tts_ref_text, "Exact words spoken inside WAV");
                                    commit_tts |= ui.item_deactivated_after_edit();
                                }
                            }

                            if (settings_.tts_provider == 2 || settings_.tts_provider == 3) {
                                ui.separator();
                                if (ui.toggle("Auto-launch & manage external TTS server (GPU Sidecar)", settings_.tts_sidecar_enabled)) {
                                    commit_tts = true;
                                }
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim("Sidecar Executable / Python Path");
                                }
                                if (auto r = ui.row({col_weight(1.0f), col_fixed(96.0f)}, tokens::space_sm, valign::center)) {
                                    ui.set_next_item_width(-1.0f);
                                    (void)ui.input_text("##tts_sc_exe", settings_.tts_sidecar_exe, "C:\\path\\to\\run.exe or python.exe");
                                    commit_tts |= ui.item_deactivated_after_edit();
                                    ui.row_next();
                                    ui.set_next_item_align(halign::stretch);
                                    if (ui.button("Browse##sc", button_variant::outline)) {
                                        if (const std::string picked = browse_open_file(
                                                L"Select Sidecar Executable",
                                                L"Executables (*.exe;*.bat;*.cmd)\0*.exe;*.bat;*.cmd\0All Files (*.*)\0*.*\0");
                                            !picked.empty()) {
                                            settings_.tts_sidecar_exe = picked;
                                            commit_tts = true;
                                        }
                                    }
                                }
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim("Command Arguments");
                                }
                                ui.set_next_item_width(-1.0f);
                                (void)ui.input_text("##tts_sc_arg", settings_.tts_sidecar_args, "--use_gpu --host 127.0.0.1 --port 10101");
                                commit_tts |= ui.item_deactivated_after_edit();
                                {
                                    auto cf = ui.with_font(fonts_.caption);
                                    ui.text_dim("Health Check URL (empty = auto)");
                                }
                                ui.set_next_item_width(-1.0f);
                                (void)ui.input_text("##tts_sc_hlth", settings_.tts_sidecar_health_url, "http://127.0.0.1:10101/version");
                                commit_tts |= ui.item_deactivated_after_edit();
                                (void)ui.slider("Auto-Unload Idle Sidecar (min · 0 = Never)", settings_.tts_sidecar_idle_unload_min, 0, 30);
                                commit_tts |= ui.item_deactivated_after_edit();

                                if (auto h = ui.hstack("##tts_sc_bar", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                                    if (snap.tts_sidecar_starting) {
                                        ui.spinner(12.0f, pal.accent);
                                    }
                                    {
                                        auto cf = ui.with_font(fonts_.caption);
                                        const color sc_col = snap.tts_sidecar_starting ? pal.accent_hover
                                                           : snap.tts_sidecar_running  ? pal.success
                                                                                       : pal.text_dim;
                                        ui.text_colored(
                                            sc_col,
                                            std::format("Sidecar Status: {}",
                                                        snap.tts_sidecar_status.empty() ? "Standby" : snap.tts_sidecar_status));
                                    }
                                    if ((snap.tts_sidecar_running || snap.tts_sidecar_starting) &&
                                        ui.button("Stop Sidecar", button_variant::subtle)) {
                                        coord_.stop_tts_sidecar();
                                    }
                                }
                            }
                        }
                    }

                    if (commit_tts) {
                        settings_.save_current_pair_profile();
                        (void)settings_.save(core::paths::settings_file());
                        coord_.sync_language_and_tts();
                    }
                }

                if (auto c = p.card("Desktop Mini-HUD & Window", glyph::hud)) {
                    if (ui.toggle("Show Always-on-Top Mini-HUD (Ctrl+H)", settings_.show_hud)) {
                        hud_.set_visible(settings_.show_hud);
                        (void)settings_.save(core::paths::settings_file());
                    }
                    if (ui.toggle("Mini-HUD Click-Through (Ctrl+Shift+H · mouse passes through)", settings_.hud_click_through)) {
                        hud_.set_click_through(settings_.hud_click_through);
                        (void)settings_.save(core::paths::settings_file());
                    }
                    if (ui.toggle("Mini-HUD Auto-scroll to bottom", settings_.hud_auto_scroll)) {
                        hud_.set_auto_scroll(settings_.hud_auto_scroll);
                        (void)settings_.save(core::paths::settings_file());
                    }
                    {
                        int f_idx = std::clamp(settings_.hud_font_delta + 1, 0, 2);
                        {
                            auto cf = ui.with_font(fonts_.caption);
                            ui.text_dim("Mini-HUD Caption Text Size");
                        }
                        ui.set_next_item_width(std::min(280.0f, ui.content_width()));
                        if (ui.segmented("##hud_fsz", {"Compact", "Normal", "Large"}, f_idx)) {
                            settings_.hud_font_delta = f_idx - 1;
                            hud_.set_font_delta(settings_.hud_font_delta);
                            (void)settings_.save(core::paths::settings_file());
                        }
                    }
                    if (ui.slider("Mini-HUD Opacity", settings_.hud_opacity, 0.30f, 1.0f)) {
                        hud_.set_opacity(settings_.hud_opacity);
                    }
                    if (ui.item_deactivated_after_edit()) { (void)settings_.save(core::paths::settings_file()); }

                    ui.separator();
                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_dim("Live Quick Language Presets (shown on Live top bar)");
                    }
                    {
                        auto presets = core::parse_language_presets(settings_.language_presets);
                        bool changed = false;
                        int  del_idx = -1;
                        ui.begin_flex({.gap_x = tokens::space_sm, .gap_y = tokens::space_sm});
                        for (std::size_t i = 0; i < presets.size(); ++i) {
                            const auto& a = core::find_language(presets[i].my_lang);
                            const auto& b = core::find_language(presets[i].target_lang);
                            chip_options opts;
                            opts.closable = presets.size() > 1;
                            ui.push_id(static_cast<int>(i) + 900);
                            if (ui.chip(std::format("{} ↔ {}", a.short_code, b.short_code), opts).closed) {
                                del_idx = static_cast<int>(i);
                            }
                            ui.pop_id();
                        }
                        ui.end_flex();
                        if (del_idx >= 0) {
                            presets.erase(presets.begin() + del_idx);
                            changed = true;
                        }
                        if (auto h = ui.hstack("##lp_btns", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                            if (p.icon_btn(glyph::pin, std::format("Pin {} ↔ {}", my_lang.short_code, tgt_lang.short_code),
                                           button_variant::outline)) {
                                bool exists = false;
                                for (const auto& pr : presets) {
                                    if (pr.my_lang == my_lang.code && pr.target_lang == tgt_lang.code) {
                                        exists = true;
                                        break;
                                    }
                                }
                                if (!exists && presets.size() < 6) {
                                    presets.push_back({std::string{my_lang.code}, std::string{tgt_lang.code}});
                                    changed = true;
                                }
                            }
                            if (ui.button("Reset Presets", button_variant::subtle)) {
                                settings_.language_presets = "ru:ja,ru:en,en:ja";
                                (void)settings_.save(core::paths::settings_file());
                            }
                        }
                        if (changed) {
                            settings_.language_presets = core::serialize_language_presets(presets);
                            (void)settings_.save(core::paths::settings_file());
                        }
                    }

                    (void)ui.slider("UI Scale (%)", settings_.ui_scale_pct, 80, 150);
                    if (ui.item_deactivated_after_edit()) {
                        scale_req_ = settings_.ui_scale_pct;
                        (void)settings_.save(core::paths::settings_file());
                    }

                    if (auto h = ui.hstack("##hud_btns", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                        if (ui.button("Export Session (Markdown)", button_variant::outline)) {
                            (void)ui.copy_text(coord_.export_markdown());
                            ui.toast("Exported", "Markdown transcript copied to clipboard", toast_kind::success, 2.5f);
                        }
                        if (ui.button("Open Config Folder", button_variant::standard)) {
                            const std::wstring dir = core::text::widen(core::paths::config_dir());
                            ::ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                        }
                    }
                }

                if (auto c = p.card("SteamVR In-VR Overlay", glyph::hud)) {
                    const platform::VrOverlayStateSnapshot vr_st =
                        (vr_overlay_ != nullptr) ? vr_overlay_->state() : platform::VrOverlayStateSnapshot{};

                    {
                        auto cf = ui.with_font(fonts_.caption);
                        ui.text_wrapped_colored(
                            pal.text_dim,
                            "Renders live translations inside SteamVR via OpenVR IVROverlay (out-of-process, EAC-safe, never hooks VRChat). "
                            "Attaches automatically once SteamVR is running without auto-launching SteamVR.");
                    }

                    if (auto sr = ui.hstack("##vr_status_row", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                        const strata::color st_col =
                            (vr_st.status == platform::VrOverlayStatus::connected) ? pal.success
                            : (vr_st.status == platform::VrOverlayStatus::waiting_for_steamvr) ? pal.warning
                            : (vr_st.status == platform::VrOverlayStatus::error) ? pal.danger
                                                                                 : pal.text_dim;
                        ui.text_colored(st_col, std::format("Status: {}", vr_st.message.empty() ? "Disabled" : vr_st.message));
                        if (settings_.vr_overlay_enabled && vr_overlay_ != nullptr &&
                            vr_st.status != platform::VrOverlayStatus::connected) {
                            if (ui.button("Retry Connect", button_variant::subtle)) {
                                vr_overlay_->request_reconnect();
                            }
                        }
                    }

                    if (ui.toggle("Enable SteamVR Overlay (Ctrl+Shift+V)", settings_.vr_overlay_enabled)) {
                        if (vr_overlay_ != nullptr) {
                            vr_overlay_->request_reconnect();
                            vr_overlay_->mark_dirty();
                        }
                        (void)settings_.save(core::paths::settings_file());
                    }

                    {
                        {
                            auto cf = ui.with_font(fonts_.caption);
                            ui.text_dim("Overlay Location / Anchor (each location remembers its own position & angle)");
                        }
                        int anc_idx = std::clamp(static_cast<int>(settings_.vr_overlay_anchor), 0, 4);
                        static constexpr std::string_view k_vr_anchors[] = {
                            "Stick to Face (Rigid)",
                            "Follow Face (Smooth)",
                            "Left Arm / Wrist",
                            "Right Arm / Wrist",
                            "Fixed in Space (World)",
                        };
                        ui.set_next_item_width(std::min(320.0f, ui.content_width()));
                        if (ui.combo("##vr_anchor_combo", anc_idx, item_list{k_vr_anchors})) {
                            settings_.vr_overlay_anchor = static_cast<core::VrAnchorMode>(std::clamp(anc_idx, 0, 4));
                            if (vr_overlay_ != nullptr) { vr_overlay_->mark_dirty(); }
                            (void)settings_.save(core::paths::settings_file());
                        }
                    }

                    const core::VrAnchorMode anc = settings_.vr_overlay_anchor;
                    auto&                    tr  = settings_.active_vr_transform();

                    if (anc == core::VrAnchorMode::left_arm || anc == core::VrAnchorMode::right_arm) {
                        if (auto h = ui.hstack("##vr_arm_presets", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                            if (ui.button("Inner Wrist Preset", button_variant::outline)) {
                                tr = core::vr_arm_preset(anc, core::VrArmPreset::inner_wrist);
                                if (vr_overlay_ != nullptr) { vr_overlay_->mark_dirty(); }
                                (void)settings_.save(core::paths::settings_file());
                            }
                            if (ui.button("Back of Hand Preset", button_variant::outline)) {
                                tr = core::vr_arm_preset(anc, core::VrArmPreset::back_of_hand);
                                if (vr_overlay_ != nullptr) { vr_overlay_->mark_dirty(); }
                                (void)settings_.save(core::paths::settings_file());
                            }
                        }
                        if (ui.toggle("Wrist Gaze Fade (fade in when raised toward your eyes)", settings_.vr_overlay_gaze_fade)) {
                            if (vr_overlay_ != nullptr) { vr_overlay_->mark_dirty(); }
                            (void)settings_.save(core::paths::settings_file());
                        }
                        if (settings_.vr_overlay_gaze_fade) {
                            if (ui.slider("Lowered Arm Opacity", settings_.vr_overlay_gaze_min_opacity, 0.0f, 0.60f)) {
                                if (vr_overlay_ != nullptr) { vr_overlay_->mark_dirty(); }
                            }
                            if (ui.item_deactivated_after_edit()) { (void)settings_.save(core::paths::settings_file()); }
                        }
                    } else if (anc == core::VrAnchorMode::world) {
                        if (auto h = ui.hstack("##vr_world_actions", {.gap = tokens::space_sm, .align_y = valign::center, .wrap = true})) {
                            if (ui.button("Place in Front of Me", button_variant::primary)) {
                                if (vr_overlay_ != nullptr) { vr_overlay_->request_recenter_world(); }
                            }
                        }
                        if (ui.toggle("In-VR Grab & Move Mode (aim + hold Trigger/Grip, stick pushes closer/farther)",
                                      settings_.vr_overlay_world_grab)) {
                            if (vr_overlay_ != nullptr) { vr_overlay_->mark_dirty(); }
                            (void)settings_.save(core::paths::settings_file());
                        }
                    } else if (anc == core::VrAnchorMode::face_smooth) {
                        if (ui.slider("Follow Responsiveness", settings_.vr_overlay_smooth_speed, 1.5f, 16.0f)) {
                            if (vr_overlay_ != nullptr) { vr_overlay_->mark_dirty(); }
                        }
                        if (ui.item_deactivated_after_edit()) { (void)settings_.save(core::paths::settings_file()); }
                    }

                    ui.separator();

                    const bool  is_world = (anc == core::VrAnchorMode::world);
                    const bool  is_arm   = (anc == core::VrAnchorMode::left_arm || anc == core::VrAnchorMode::right_arm);
                    const float x_lim    = is_world ? 2.5f : (is_arm ? 0.35f : 0.70f);
                    const float y_min    = is_world ? 0.2f : (is_arm ? -0.35f : -0.65f);
                    const float y_max    = is_world ? 2.6f : (is_arm ? 0.35f : 0.55f);
                    const float z_min    = is_world ? -3.0f : (is_arm ? -0.35f : -2.50f);
                    const float z_max    = is_world ? 3.0f : (is_arm ? 0.35f : -0.35f);

                    bool vr_edited = false;
                    if (ui.slider("Position X (Left / Right, m)", tr.pos_x, -x_lim, x_lim)) { vr_edited = true; }
                    if (ui.item_deactivated_after_edit()) { (void)settings_.save(core::paths::settings_file()); }
                    if (ui.slider("Position Y (Down / Up, m)", tr.pos_y, y_min, y_max)) { vr_edited = true; }
                    if (ui.item_deactivated_after_edit()) { (void)settings_.save(core::paths::settings_file()); }
                    if (ui.slider("Position Z (Near / Far, m)", tr.pos_z, z_min, z_max)) { vr_edited = true; }
                    if (ui.item_deactivated_after_edit()) { (void)settings_.save(core::paths::settings_file()); }

                    if (ui.slider("Tilt / Pitch (deg)", tr.rot_pitch, -90.0f, 90.0f)) { vr_edited = true; }
                    if (ui.item_deactivated_after_edit()) { (void)settings_.save(core::paths::settings_file()); }
                    if (ui.slider("Turn / Yaw (deg)", tr.rot_yaw, -180.0f, 180.0f)) { vr_edited = true; }
                    if (ui.item_deactivated_after_edit()) { (void)settings_.save(core::paths::settings_file()); }
                    if (ui.slider("Roll (deg)", tr.rot_roll, -180.0f, 180.0f)) { vr_edited = true; }
                    if (ui.item_deactivated_after_edit()) { (void)settings_.save(core::paths::settings_file()); }

                    if (ui.slider("Width (m)", tr.width_m, 0.15f, 1.50f)) { vr_edited = true; }
                    if (ui.item_deactivated_after_edit()) { (void)settings_.save(core::paths::settings_file()); }
                    if (ui.slider("Curvature", tr.curvature, 0.0f, 0.60f)) { vr_edited = true; }
                    if (ui.item_deactivated_after_edit()) { (void)settings_.save(core::paths::settings_file()); }
                    if (ui.slider("VR Overlay Opacity", settings_.vr_overlay_opacity, 0.20f, 1.0f)) { vr_edited = true; }
                    if (ui.item_deactivated_after_edit()) { (void)settings_.save(core::paths::settings_file()); }

                    if (vr_edited && vr_overlay_ != nullptr) { vr_overlay_->mark_dirty(); }

                    {
                        int vfs = std::clamp(settings_.vr_overlay_font_delta + 1, 0, 2);
                        {
                            auto cf = ui.with_font(fonts_.caption);
                            ui.text_dim("VR Caption Text Size");
                        }
                        ui.set_next_item_width(std::min(280.0f, ui.content_width()));
                        if (ui.segmented("##vr_fsz", {"Compact", "Normal", "Large"}, vfs)) {
                            settings_.vr_overlay_font_delta = vfs - 1;
                            if (vr_overlay_ != nullptr) { vr_overlay_->mark_dirty(); }
                            (void)settings_.save(core::paths::settings_file());
                        }
                    }

                    if (ui.slider("Auto-Hide After Silence (0 = Never, sec)", settings_.vr_overlay_auto_hide_sec, 0, 30)) {
                        if (vr_overlay_ != nullptr) { vr_overlay_->mark_dirty(); }
                    }
                    if (ui.item_deactivated_after_edit()) { (void)settings_.save(core::paths::settings_file()); }

                    if (ui.button("Reset Current Anchor to Default", button_variant::subtle)) {
                        tr = core::default_vr_transform(anc);
                        if (vr_overlay_ != nullptr) { vr_overlay_->mark_dirty(); }
                        (void)settings_.save(core::paths::settings_file());
                    }
                }
            } else {
                // Sub-tab 3: Compact Multi-Language Glossary & Hallucination Filter
                if (auto c = p.card("Custom Glossary (Multi-Language & S2T Fixes)", glyph::glossary)) {
                    const std::string mode_labels[] = {
                        std::format("{} ↔ {}", my_lang.short_code, tgt_lang.short_code),
                        std::format("{} → {}", my_lang.short_code, tgt_lang.short_code),
                        std::format("{} → {}", tgt_lang.short_code, my_lang.short_code),
                        std::format("{} · S2T", my_lang.short_code),
                        std::format("{} · S2T", tgt_lang.short_code),
                        "Any → Any",
                    };
                    const item_list mode_items{mode_labels};
                    new_glossary_mode_ = std::clamp(new_glossary_mode_, 0, 5);
                    const bool is_s2t_mode = (new_glossary_mode_ == 3 || new_glossary_mode_ == 4);

                    if (auto r = ui.row({col_fixed(108.0f), col_weight(1.0f), col_weight(1.0f), col_fixed(92.0f)},
                                        tokens::space_sm)) {
                        ui.set_next_item_width(-1.0f);
                        (void)ui.combo("##g_mode", new_glossary_mode_, mode_items);
                        ui.row_next();
                        ui.set_next_item_width(-1.0f);
                        (void)ui.input_text("##g_src", new_source_,
                                            is_s2t_mode ? "Heard typos (a, b)..." : "Source term...");
                        ui.row_next();
                        ui.set_next_item_width(-1.0f);
                        (void)ui.input_text("##g_dst", new_target_,
                                            is_s2t_mode ? "Fixed word..." : "Preferred output...");
                        ui.row_next();
                        ui.set_next_item_align(halign::stretch);
                        const std::string_view src_trim = core::text::trim(new_source_);
                        const std::string_view dst_trim = core::text::trim(new_target_);
                        const bool             is_edit  = (editing_glossary_idx_ >= 0);
                        if (ui.button(is_edit ? "Save" : "Add", button_variant::primary) &&
                            !src_trim.empty() && !dst_trim.empty()) {
                            core::GlossaryEntry entry;
                            entry.source  = std::string{src_trim};
                            entry.target  = std::string{dst_trim};
                            entry.enabled = true;
                            switch (new_glossary_mode_) {
                            case 0:
                                entry.src_lang = my_lang.code;
                                entry.dst_lang = tgt_lang.code;
                                entry.bidi     = true;
                                break;
                            case 1:
                                entry.src_lang = my_lang.code;
                                entry.dst_lang = tgt_lang.code;
                                break;
                            case 2:
                                entry.src_lang = tgt_lang.code;
                                entry.dst_lang = my_lang.code;
                                break;
                            case 3:
                                entry.src_lang    = my_lang.code;
                                entry.asr_replace = true;
                                break;
                            case 4:
                                entry.src_lang    = tgt_lang.code;
                                entry.asr_replace = true;
                                break;
                            case 5:
                            default:
                                break;
                            }
                            {
                                auto lk = glossary_.lock();
                                if (is_edit && editing_glossary_idx_ < static_cast<int>(glossary_.entries.size())) {
                                    entry.enabled = glossary_.entries[static_cast<std::size_t>(editing_glossary_idx_)].enabled;
                                    glossary_.entries[static_cast<std::size_t>(editing_glossary_idx_)] = std::move(entry);
                                } else {
                                    glossary_.entries.push_back(std::move(entry));
                                }
                            }
                            (void)glossary_.save(core::paths::glossary_file());
                            editing_glossary_idx_ = -1;
                            new_source_.clear();
                            new_target_.clear();
                        }
                    }

                    if (auto r = ui.row({col_weight(1.0f), col_fixed(172.0f)}, tokens::space_sm)) {
                        ui.set_next_item_width(-1.0f);
                        (void)ui.search_input("##g_filter", glossary_filter_, "Filter rules...");
                        ui.row_next();
                        ui.set_next_item_width(-1.0f);
                        (void)ui.segmented("##g_scope",
                                           {std::format("{} ↔ {}", my_lang.short_code, tgt_lang.short_code), "All"},
                                           glossary_scope_filter_);
                    }

                    const std::string q             = core::fold_utf8_case_same_len(core::text::trim(glossary_filter_));
                    bool              save_glossary = false;
                    int               remove_idx    = -1;
                    int               edit_req_idx  = -1;
                    std::size_t       shown_count   = 0;
                    std::size_t       total_count   = 0;
                    std::vector<std::size_t> visible;

                    {
                        auto lk     = glossary_.lock();
                        total_count = glossary_.entries.size();
                        visible.reserve(total_count);
                        for (std::size_t i = 0; i < total_count; ++i) {
                            const auto& e = glossary_.entries[i];
                            if (glossary_scope_filter_ == 0 && !e.matches_pair_filter(my_lang.code, tgt_lang.code)) {
                                continue;
                            }
                            if (!q.empty()) {
                                const std::string f_src = core::fold_utf8_case_same_len(e.source);
                                const std::string f_dst = core::fold_utf8_case_same_len(e.target);
                                if (f_src.find(q) == std::string::npos && f_dst.find(q) == std::string::npos) {
                                    continue;
                                }
                            }
                            visible.push_back(i);
                        }
                        shown_count = visible.size();

                        if (!visible.empty()) {
                            ui.begin_flex({.gap_x = tokens::space_sm, .gap_y = tokens::space_sm});
                            for (const std::size_t idx : visible) {
                                auto& e = glossary_.entries[idx];

                                std::string scope_tag;
                                if (e.asr_replace) {
                                    const std::string_view sl = e.src_lang.empty()
                                        ? "*"
                                        : core::find_language(e.src_lang).short_code;
                                    scope_tag = std::format("{}·S2T", sl);
                                } else if (e.src_lang.empty() && e.dst_lang.empty()) {
                                    scope_tag = "ALL";
                                } else {
                                    const std::string_view sl = e.src_lang.empty()
                                        ? "*"
                                        : core::find_language(e.src_lang).short_code;
                                    const std::string_view dl = e.dst_lang.empty()
                                        ? "*"
                                        : core::find_language(e.dst_lang).short_code;
                                    scope_tag = std::format("{}{}{}", sl, e.bidi ? "↔" : "→", dl);
                                }

                                const std::string_view psrc = e.primary_source();
                                int extra_aliases = 0;
                                for (char ch : e.source) {
                                    if (ch == ',' || ch == ';') { ++extra_aliases; }
                                }
                                const std::string src_disp = (extra_aliases > 0)
                                    ? std::format("{} (+{})", psrc, extra_aliases)
                                    : std::string{psrc};

                                std::string pill_txt = std::format("[{}] {} {} {}",
                                                                   scope_tag, src_disp, e.bidi ? "↔" : "→", e.target);
                                if (core::text::utf8_char_count(pill_txt) > 36) {
                                    pill_txt = core::text::utf8_truncate_chars(pill_txt, 35) + "…";
                                }

                                chip_options opts;
                                opts.closable = true;
                                opts.selected = &e.enabled;
                                opts.tint     = (static_cast<int>(idx) == editing_glossary_idx_)
                                    ? pal.warning
                                    : (e.asr_replace ? pal.peer_accent : pal.accent);

                                ui.push_id(static_cast<int>(idx));
                                const chip_result cr = ui.chip(pill_txt, opts);
                                if (ui.item_clicked(mouse_button::right)) {
                                    edit_req_idx = static_cast<int>(idx);
                                }
                                if (ui.item_hovered()) {
                                    ui.tooltip(std::format("{}: {} {} {}\nClick: {} · Right-click: edit · ×: remove",
                                                           e.asr_replace ? "S2T Fix" : "Glossary",
                                                           e.source, e.bidi ? "↔" : "→", e.target,
                                                           e.enabled ? "disable" : "enable"));
                                }
                                ui.pop_id();

                                if (cr.clicked) { save_glossary = true; }
                                if (cr.closed) { remove_idx = static_cast<int>(idx); }
                            }
                            ui.end_flex();
                        }

                        if (edit_req_idx >= 0 && edit_req_idx < static_cast<int>(glossary_.entries.size())) {
                            if (edit_req_idx == editing_glossary_idx_) {
                                editing_glossary_idx_ = -1;
                                new_source_.clear();
                                new_target_.clear();
                            } else {
                                const auto& ed        = glossary_.entries[static_cast<std::size_t>(edit_req_idx)];
                                editing_glossary_idx_ = edit_req_idx;
                                new_source_           = ed.source;
                                new_target_           = ed.target;
                                if (ed.asr_replace) {
                                    new_glossary_mode_ = (ed.src_lang == tgt_lang.code) ? 4 : 3;
                                } else if (ed.src_lang.empty() && ed.dst_lang.empty()) {
                                    new_glossary_mode_ = 5;
                                } else if (ed.bidi && ((ed.src_lang == my_lang.code && ed.dst_lang == tgt_lang.code) ||
                                                       (ed.src_lang == tgt_lang.code && ed.dst_lang == my_lang.code))) {
                                    new_glossary_mode_ = 0;
                                } else if (ed.src_lang == tgt_lang.code && ed.dst_lang == my_lang.code) {
                                    new_glossary_mode_ = 2;
                                } else {
                                    new_glossary_mode_ = 1;
                                }
                            }
                        }

                        if (remove_idx >= 0) {
                            glossary_.entries.erase(glossary_.entries.begin() + remove_idx);
                            if (editing_glossary_idx_ == remove_idx) {
                                editing_glossary_idx_ = -1;
                                new_source_.clear();
                                new_target_.clear();
                            } else if (editing_glossary_idx_ > remove_idx) {
                                --editing_glossary_idx_;
                            }
                            save_glossary = true;
                        }
                    }

                    if (save_glossary) {
                        (void)glossary_.save(core::paths::glossary_file());
                    }

                    if (auto fh = ui.hstack("##g_footer",
                                            {.gap = tokens::space_sm, .mode = justify::space_between, .align_y = valign::center})) {
                        {
                            auto cf = ui.with_font(fonts_.caption);
                            if (total_count == 0) {
                                ui.text_dim("No glossary rules yet.");
                            } else if (shown_count == 0) {
                                ui.text_dim("No rules match the current filter.");
                            } else {
                                ui.text_dim(std::format("{}/{} rules · Click: toggle · Right-click: edit",
                                                        shown_count, total_count));
                            }
                        }
                        if (auto bh = ui.hstack("##g_fbtns", {.gap = tokens::space_sm, .align_y = valign::center})) {
                            if (editing_glossary_idx_ >= 0 && ui.button("Cancel", button_variant::subtle)) {
                                editing_glossary_idx_ = -1;
                                new_source_.clear();
                                new_target_.clear();
                            }
                            if (ui.button("Reset Defaults", button_variant::subtle)) {
                                {
                                    auto lk = glossary_.lock();
                                    glossary_.entries = core::Glossary::defaults().entries;
                                }
                                editing_glossary_idx_ = -1;
                                new_source_.clear();
                                new_target_.clear();
                                (void)glossary_.save(core::paths::glossary_file());
                                ui.toast("Glossary Reset", "Restored curated VRChat & S2T defaults", toast_kind::info, 2.5f);
                            }
                        }
                    }
                }

                if (auto c = p.card("Hallucination Filter Blocklist", glyph::shield)) {
                    bool save_blk = false;
                    if (auto r = ui.row({col_weight(1.0f), col_fixed(92.0f)}, tokens::space_sm)) {
                        ui.set_next_item_width(-1.0f);
                        (void)ui.input_text("##blk_add", new_block_phrase_, "Phantom phrase to drop...");
                        ui.row_next();
                        ui.set_next_item_align(halign::stretch);
                        if (ui.button("Block", button_variant::outline) && !core::text::trim(new_block_phrase_).empty()) {
                            {
                                auto lk = glossary_.lock();
                                glossary_.blocked_hallucinations.push_back(new_block_phrase_);
                            }
                            save_blk = true;
                            new_block_phrase_.clear();
                        }
                    }
                    {
                        auto lk = glossary_.lock();
                        if (glossary_.blocked_hallucinations.empty()) {
                            ui.text_dim("No blocked phrases configured.");
                        } else {
                            int del_blk = -1;
                            chip_options blk_opts;
                            blk_opts.closable = true;
                            ui.begin_flex({.gap_x = tokens::space_sm, .gap_y = tokens::space_sm});
                            for (std::size_t i = 0; i < glossary_.blocked_hallucinations.size(); ++i) {
                                ui.push_id(static_cast<int>(i));
                                if (ui.chip(glossary_.blocked_hallucinations[i], blk_opts).closed) {
                                    del_blk = static_cast<int>(i);
                                }
                                ui.pop_id();
                            }
                            ui.end_flex();
                            if (del_blk >= 0) {
                                glossary_.blocked_hallucinations.erase(glossary_.blocked_hallucinations.begin() + del_blk);
                                save_blk = true;
                            }
                        }
                    }
                    if (save_blk) {
                        (void)glossary_.save(core::paths::glossary_file());
                    }
                }
            }
        });
    }
}

} // namespace vrctt::ui
