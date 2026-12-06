#include "translate/google_translator.hpp"

#include "core/http_client.hpp"
#include "core/json.hpp"
#include "core/languages.hpp"
#include "core/text.hpp"

#include <chrono>
#include <cstdio>
#include <format>

namespace vrctt::translate {

namespace {

std::string_view google_lang_code(std::string_view iso) noexcept
{
    if (iso == "zh")    { return "zh-CN"; }
    if (iso == "zh-tw") { return "zh-TW"; }
    return iso;
}

} // namespace

std::string url_encode_utf8(std::string_view input)
{
    static constexpr char k_hex[] = "0123456789ABCDEF";
    std::string           out;
    out.reserve(input.size() * 2);
    for (unsigned char c : input) {
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                                c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(k_hex[(c >> 4) & 0x0Fu]);
            out.push_back(k_hex[c & 0x0Fu]);
        }
    }
    return out;
}

std::string parse_google_translate_response(std::string_view json_body)
{
    const auto parsed = core::Json::parse(json_body);
    if (!parsed || !parsed->is_array()) { return {}; }
    const auto* root = parsed->as_array();
    if (!root || root->empty() || !(*root)[0].is_array()) { return {}; }

    std::string out;
    for (const auto& seg : *(*root)[0].as_array()) {
        if (!seg.is_array()) { continue; }
        const auto* parts = seg.as_array();
        if (!parts || parts->empty() || !(*parts)[0].is_string()) { continue; }
        out.append((*parts)[0].as_string());
    }
    return std::string{core::text::trim(out)};
}

TranslationResult run_google_free_translation(const TranslationRequest& req,
                                              const core::Settings&     settings,
                                              std::atomic<bool>*        cancel_flag)
{
    TranslationResult out;
    out.engine_used = "Google Free";

    if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
        out.error = "Cancelled";
        return out;
    }

    const std::string_view trimmed = core::text::trim(req.source_text);
    if (trimmed.empty()) {
        out.error = "Input text is empty";
        return out;
    }

    const bool             outgoing = (req.dir == core::UtteranceDirection::outgoing);
    const std::string_view sl       = outgoing
        ? google_lang_code(settings.my_language)
        : (!req.source_lang_override.empty() ? google_lang_code(req.source_lang_override)
                                             : google_lang_code(settings.target_language));
    const std::string_view tl       = google_lang_code(outgoing ? settings.target_language : settings.my_language);

    const std::string url = std::format(
        "https://translate.googleapis.com/translate_a/single?client=gtx&sl={}&tl={}&dt=t&q={}",
        sl, tl, url_encode_utf8(trimmed));

    const auto t0 = std::chrono::steady_clock::now();
    const auto res = core::http_get(
        url,
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36",
        std::clamp(settings.cloud_timeout_ms, 2000, 12000));
    const auto t1 = std::chrono::steady_clock::now();
    out.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    if (!res.ok()) {
        out.error = res.error.empty() ? std::format("HTTP {}", res.status_code) : res.error;
        return out;
    }

    const std::string translated = parse_google_translate_response(res.body);
    if (translated.empty()) {
        out.error = "Google Translate returned empty response";
        return out;
    }

    out.ok          = true;
    out.translation = translated;
    return out;
}

} // namespace vrctt::translate
