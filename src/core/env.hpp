#pragma once

#include <string>
#include <string_view>

namespace vrctt::core {

struct EnvConfig {
    std::string env_path;
    bool        env_found{};

    std::string opencode_api_key;
    std::string opencode_base_url{"https://opencode.ai/zen/go/v1"};
    std::string opencode_model{"deepseek-v4.1-flash"};

    std::string dashscope_api_key;
    std::string dashscope_region{"intl"}; // "intl" (Singapore) or "cn" (Beijing)
    std::string dashscope_mt_model{"qwen-mt-flash"};
    std::string dashscope_chat_model{"qwen-flash"};

    std::string openai_compat_base_url;
    std::string openai_compat_api_key;
    std::string openai_compat_model;

    std::string deepl_api_key;
};

[[nodiscard]] EnvConfig   load_env(std::string_view explicit_path = {});
[[nodiscard]] bool        save_env_keys(std::string_view path, const EnvConfig& cfg);
[[nodiscard]] std::string mask_secret(std::string_view key);
[[nodiscard]] std::string dashscope_base_url(std::string_view region);

} // namespace vrctt::core
