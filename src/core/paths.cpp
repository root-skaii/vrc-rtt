#include "core/paths.hpp"

#include "core/text.hpp"

#include <windows.h>
#include <shlobj.h>

#include <filesystem>

namespace vrctt::core::paths {

namespace {

[[nodiscard]] std::string known_folder(REFKNOWNFOLDERID id)
{
    PWSTR raw = nullptr;
    std::string out;
    if (SUCCEEDED(::SHGetKnownFolderPath(id, 0, nullptr, &raw)) && raw != nullptr) {
        out = text::narrow(raw);
    }
    if (raw != nullptr) { ::CoTaskMemFree(raw); }
    return out;
}

[[nodiscard]] bool file_exists(std::string_view utf8_path)
{
    const std::wstring w = text::widen(utf8_path);
    const DWORD        a = ::GetFileAttributesW(w.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

} // namespace

std::string exe_dir()
{
    wchar_t buf[MAX_PATH]{};
    const DWORD n = ::GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0) { return cwd(); }
    std::filesystem::path p{std::wstring_view{buf, n}};
    return text::narrow(p.parent_path().wstring());
}

std::string cwd()
{
    std::error_code ec;
    auto p = std::filesystem::current_path(ec);
    return ec ? std::string{"."} : text::narrow(p.wstring());
}

bool is_portable()
{
    const std::string dir = exe_dir();
    return file_exists(join(dir, "vrc-rtt.ini")) || file_exists(join(dir, "portable.flag"));
}

std::string config_dir()
{
    if (is_portable()) { return exe_dir(); }
    std::string appdata = known_folder(FOLDERID_RoamingAppData);
    if (appdata.empty()) { return exe_dir(); }
    return join(appdata, "VRC-RTT");
}

std::string models_dir()
{
    if (is_portable()) { return join(exe_dir(), "models"); }
    std::string local = known_folder(FOLDERID_LocalAppData);
    if (local.empty()) { return join(exe_dir(), "models"); }
    return join(join(local, "VRC-RTT"), "models");
}

std::string llama_runtime_dir()
{
    return join(models_dir(), "llama-runtime");
}

std::string sherpa_runtime_dir()
{
    return join(models_dir(), "sherpa-runtime");
}

std::string logs_dir()
{
    return join(config_dir(), "logs");
}

std::string sessions_dir()
{
    return join(config_dir(), "sessions");
}

std::string recordings_dir()
{
    if (is_portable()) { return join(exe_dir(), "recordings"); }
    std::string local = known_folder(FOLDERID_LocalAppData);
    if (local.empty()) { return join(exe_dir(), "recordings"); }
    return join(join(local, "VRC-RTT"), "recordings");
}

std::string settings_file()
{
    if (is_portable() && file_exists(join(exe_dir(), "vrc-rtt.ini"))) {
        return join(exe_dir(), "vrc-rtt.ini");
    }
    return join(config_dir(), "settings.ini");
}

std::string ui_state_file() { return join(config_dir(), "ui.ini"); }
std::string glossary_file() { return join(config_dir(), "glossary.json"); }
std::string log_file()      { return join(logs_dir(), "vrc-rtt.log"); }

std::string resolve_env_file()
{
    const std::string exe_env = join(exe_dir(), ".env");
    if (file_exists(exe_env)) { return exe_env; }
    const std::string cwd_env = join(cwd(), ".env");
    if (file_exists(cwd_env)) { return cwd_env; }
    const std::string cfg_env = join(config_dir(), ".env");
    if (file_exists(cfg_env)) { return cfg_env; }
    // Also check parent folders when running from build/<preset>/bin/
    std::filesystem::path p = text::widen(exe_dir());
    for (int i = 0; i < 4 && p.has_parent_path(); ++i) {
        p = p.parent_path();
        const std::string cand = join(text::narrow(p.wstring()), ".env");
        if (file_exists(cand)) { return cand; }
    }
    return cfg_env;
}

bool ensure_dir(std::string_view dir)
{
    if (dir.empty()) { return false; }
    std::error_code ec;
    const std::filesystem::path p{text::widen(dir)};
    if (std::filesystem::is_directory(p, ec)) { return true; }
    return std::filesystem::create_directories(p, ec);
}

std::string join(std::string_view a, std::string_view b)
{
    if (a.empty()) { return std::string{b}; }
    if (b.empty()) { return std::string{a}; }
    std::string out{a};
    while (!out.empty() && (out.back() == '\\' || out.back() == '/')) { out.pop_back(); }
    while (!b.empty() && (b.front() == '\\' || b.front() == '/')) { b.remove_prefix(1); }
    out.push_back('\\');
    out.append(b);
    return out;
}

} // namespace vrctt::core::paths
