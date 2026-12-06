#include "core/env.hpp"

#include "core/paths.hpp"
#include "core/text.hpp"

#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <unordered_map>

namespace vrctt::core {

namespace {

[[nodiscard]] std::string strip_quotes(std::string_view v)
{
    v = text::trim(v);
    if (v.size() >= 2 && ((v.front() == '"' && v.back() == '"') || (v.front() == '\'' && v.back() == '\''))) {
        v.remove_prefix(1);
        v.remove_suffix(1);
    }
    return std::string{v};
}

[[nodiscard]] std::string read_file_utf8(std::string_view path)
{
    FILE* f = nullptr;
    _wfopen_s(&f, text::widen(path).c_str(), L"rb");
    if (f == nullptr) { return {}; }
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::string out;
    if (sz > 0 && sz < 1024 * 1024) {
        out.resize(static_cast<std::size_t>(sz));
        const std::size_t n = std::fread(out.data(), 1, out.size(), f);
        out.resize(n);
    }
    std::fclose(f);
    return out;
}

[[nodiscard]] std::string get_process_env(const char* name)
{
    wchar_t buf[2048]{};
    const std::wstring wname = text::widen(name);
    const DWORD n = ::GetEnvironmentVariableW(wname.c_str(), buf, 2048);
    if (n == 0 || n >= 2048) { return {}; }
    return text::narrow(std::wstring_view{buf, n});
}

} // namespace

EnvConfig load_env(std::string_view explicit_path)
{
    EnvConfig cfg;
    cfg.env_path = explicit_path.empty() ? paths::resolve_env_file() : std::string{explicit_path};

    const std::string raw = read_file_utf8(cfg.env_path);
    cfg.env_found         = !raw.empty();

    std::unordered_map<std::string, std::string> parsed;
    std::size_t pos = 0;
    while (pos < raw.size()) {
        std::size_t end = raw.find('\n', pos);
        if (end == std::string::npos) { end = raw.size(); }
        std::string_view line = std::string_view{raw}.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') { line.remove_suffix(1); }
        line = text::trim(line);
        pos  = end + 1;

        if (line.empty() || line.front() == '#') { continue; }
        if (line.starts_with("export ")) { line = text::trim(line.substr(7)); }
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos || eq == 0) { continue; }
        const std::string key = std::string{text::trim(line.substr(0, eq))};
        std::string       val = strip_quotes(line.substr(eq + 1));
        parsed[key]           = std::move(val);
    }

    auto pick = [&](const char* key, std::string_view def = {}) -> std::string {
        if (const auto it = parsed.find(key); it != parsed.end() && !it->second.empty()) { return it->second; }
        if (std::string p = get_process_env(key); !p.empty()) { return p; }
        return std::string{def};
    };

    cfg.opencode_api_key       = pick("OPENCODE_API_KEY");
    cfg.opencode_base_url      = pick("OPENCODE_BASE_URL", "https://opencode.ai/zen/go/v1");
    cfg.opencode_model         = pick("OPENCODE_MODEL", "deepseek-v4.1-flash");
    cfg.dashscope_api_key      = pick("DASHSCOPE_API_KEY");
    cfg.dashscope_region       = pick("DASHSCOPE_REGION", "intl");
    cfg.dashscope_mt_model     = pick("DASHSCOPE_MT_MODEL", "qwen-mt-flash");
    cfg.dashscope_chat_model   = pick("DASHSCOPE_CHAT_MODEL", "qwen-flash");
    cfg.openai_compat_base_url = pick("OPENAI_COMPAT_BASE_URL");
    cfg.openai_compat_api_key  = pick("OPENAI_COMPAT_API_KEY");
    cfg.openai_compat_model    = pick("OPENAI_COMPAT_MODEL");
    cfg.deepl_api_key          = pick("DEEPL_API_KEY");
    return cfg;
}

bool save_env_keys(std::string_view path, const EnvConfig& cfg)
{
    if (path.empty()) { return false; }
    const std::filesystem::path p{text::widen(path)};
    if (p.has_parent_path()) { (void)paths::ensure_dir(text::narrow(p.parent_path().wstring())); }

    std::string out;
    out += "# Local credentials for VRC-RTT (never commit this file)\n";
    out += "DASHSCOPE_API_KEY=" + cfg.dashscope_api_key + "\n";
    out += "DASHSCOPE_REGION=" + (cfg.dashscope_region == "cn" ? std::string{"cn"} : std::string{"intl"}) + "\n";
    out += "DASHSCOPE_MT_MODEL=" + (cfg.dashscope_mt_model.empty() ? std::string{"qwen-mt-flash"} : cfg.dashscope_mt_model) + "\n";
    out += "DASHSCOPE_CHAT_MODEL=" + (cfg.dashscope_chat_model.empty() ? std::string{"qwen-flash"} : cfg.dashscope_chat_model) + "\n";
    out += "OPENCODE_API_KEY=" + cfg.opencode_api_key + "\n";
    out += "OPENCODE_BASE_URL=" + cfg.opencode_base_url + "\n";
    out += "OPENCODE_MODEL=" + cfg.opencode_model + "\n";
    if (!cfg.openai_compat_base_url.empty() || !cfg.openai_compat_api_key.empty() || !cfg.openai_compat_model.empty()) {
        out += "OPENAI_COMPAT_BASE_URL=" + cfg.openai_compat_base_url + "\n";
        out += "OPENAI_COMPAT_API_KEY=" + cfg.openai_compat_api_key + "\n";
        out += "OPENAI_COMPAT_MODEL=" + cfg.openai_compat_model + "\n";
    }
    if (!cfg.deepl_api_key.empty()) {
        out += "DEEPL_API_KEY=" + cfg.deepl_api_key + "\n";
    }

    FILE* f = nullptr;
    _wfopen_s(&f, p.c_str(), L"wb");
    if (f == nullptr) { return false; }
    const std::size_t n = std::fwrite(out.data(), 1, out.size(), f);
    std::fclose(f);
    return n == out.size();
}

std::string mask_secret(std::string_view key)
{
    if (key.empty()) { return "(not set)"; }
    if (key.size() <= 8) { return "****"; }
    return std::string{key.substr(0, 4)} + "..." + std::string{key.substr(key.size() - 4)};
}

std::string dashscope_base_url(std::string_view region)
{
    if (text::to_lower_ascii(text::trim(region)) == "cn") {
        return "https://dashscope.aliyuncs.com/compatible-mode/v1";
    }
    return "https://dashscope-intl.aliyuncs.com/compatible-mode/v1";
}

} // namespace vrctt::core
