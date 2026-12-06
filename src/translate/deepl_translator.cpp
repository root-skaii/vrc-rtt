#include "translate/deepl_translator.hpp"

#include "core/http_client.hpp"
#include "core/json.hpp"
#include "core/languages.hpp"
#include "core/text.hpp"

#include <chrono>

namespace vrctt::translate {

std::string map_deepl_lang_code(std::string_view iso_code, bool is_target)
{
    const std::string lo = core::text::to_lower_ascii(core::text::trim(iso_code));
    if (lo == "zh")    { return is_target ? "ZH-HANS" : "ZH"; }
    if (lo == "zh-tw") { return is_target ? "ZH-HANT" : "ZH"; }
    if (lo == "en")    { return is_target ? "EN-US" : "EN"; }
    if (lo == "pt")    { return is_target ? "PT-BR" : "PT"; }
    if (lo == "no")    { return "NB"; }

    std::string up = lo;
    for (char& c : up) {
        if (c >= 'a' && c <= 'z') { c = static_cast<char>(c - 'a' + 'A'); }
    }
    return up;
}

std::string deepl_endpoint_url(std::string_view api_key)
{
    const std::string_view k = core::text::trim(api_key);
    if (k.ends_with(":fx") || k.ends_with(":FX")) {
        return "https://api-free.deepl.com/v2/translate";
    }
    return "https://api.deepl.com/v2/translate";
}

core::Json build_deepl_payload(const TranslationRequest& req, const core::Settings& settings)
{
    const bool             outgoing = (req.dir == core::UtteranceDirection::outgoing);
    const std::string_view src_code = outgoing
        ? std::string_view{settings.my_language}
        : (!req.source_lang_override.empty() ? std::string_view{req.source_lang_override}
                                             : std::string_view{settings.target_language});
    const std::string_view dst_code = outgoing ? std::string_view{settings.target_language}
                                               : std::string_view{settings.my_language};

    core::Json texts = core::Json::array();
    texts.push(core::text::sanitize_utf8(req.source_text));

    core::Json payload = core::Json::object();
    payload.set("text", std::move(texts));
    if (!src_code.empty() && src_code != "auto") {
        payload.set("source_lang", map_deepl_lang_code(src_code, false));
    }
    payload.set("target_lang", map_deepl_lang_code(dst_code, true));

    if (settings.tone == core::TonePreset::polite) {
        payload.set("formality", "prefer_more");
    } else if (settings.tone == core::TonePreset::casual) {
        payload.set("formality", "prefer_less");
    }

    if (!req.history.empty()) {
        std::string ctx;
        const std::size_t start = req.history.size() > 2 ? req.history.size() - 2 : 0;
        for (std::size_t i = start; i < req.history.size(); ++i) {
            if (!req.history[i].source.empty()) {
                if (!ctx.empty()) { ctx += " "; }
                ctx += core::text::sanitize_utf8(req.history[i].source);
            }
        }
        if (!ctx.empty()) {
            payload.set("context", std::move(ctx));
        }
    }
    return payload;
}

TranslationResult run_deepl_translation(const TranslationRequest& req,
                                        const core::Settings&     settings,
                                        std::string_view          api_key,
                                        std::atomic<bool>*        cancel_flag)
{
    TranslationResult out;
    out.engine_used = "DeepL";

    const std::string_view key = core::text::trim(api_key);
    if (key.empty()) {
        out.error = "DEEPL_API_KEY not configured in Engines";
        return out;
    }
    if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
        out.error = "Cancelled";
        return out;
    }

    const std::string url     = deepl_endpoint_url(key);
    const core::Json  payload = build_deepl_payload(req, settings);
    const std::vector<std::pair<std::string, std::string>> headers{
        {"Authorization", "DeepL-Auth-Key " + std::string{key}},
    };

    const auto t0 = std::chrono::steady_clock::now();
    const auto r  = core::http_post_json(url, payload.dump(false), headers, settings.cloud_timeout_ms);
    const auto t1 = std::chrono::steady_clock::now();
    out.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    if (!r.ok()) {
        out.error = r.error.empty() ? ("HTTP " + std::to_string(r.status_code)) : r.error;
        if (!r.body.empty()) { out.error += ": " + r.body.substr(0, 140); }
        return out;
    }

    const auto j = core::Json::parse(r.body);
    if (!j) {
        out.error = "Invalid JSON from DeepL";
        return out;
    }
    const auto* arr = j->find("translations");
    if (!arr || !arr->is_array() || arr->as_array()->empty()) {
        out.error = "DeepL returned no translations";
        return out;
    }
    const auto* txt = (*arr->as_array())[0].find("text");
    if (!txt || !txt->is_string() || core::text::trim(txt->as_string()).empty()) {
        out.error = "DeepL returned empty text";
        return out;
    }

    out.ok          = true;
    out.translation = std::string{core::text::trim(core::text::sanitize_utf8(txt->as_string()))};
    return out;
}

} // namespace vrctt::translate
