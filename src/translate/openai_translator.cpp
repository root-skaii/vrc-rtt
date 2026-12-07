#include "translate/openai_translator.hpp"

#include "core/http_client.hpp"
#include "core/json.hpp"
#include "core/languages.hpp"
#include "core/text.hpp"

#include <chrono>
#include <format>
#include <mutex>
#include <unordered_set>

namespace vrctt::translate {

namespace {

std::mutex                      g_no_think_mu;
std::unordered_set<std::string> g_endpoints_without_thinking_param;

std::string build_chat_url(std::string_view base)
{
    std::string b{base};
    while (!b.empty() && b.back() == '/') { b.pop_back(); }
    if (b.ends_with("/chat/completions")) { return b; }
    return b + "/chat/completions";
}

bool contains_param_error(std::string_view body)
{
    const std::string lo = core::text::to_lower_ascii(body);
    return lo.find("thinking") != std::string::npos || lo.find("reasoning") != std::string::npos ||
           lo.find("extra_body") != std::string::npos || lo.find("unknown") != std::string::npos ||
           lo.find("unrecognized") != std::string::npos || lo.find("unsupported") != std::string::npos;
}

} // namespace

core::Json build_qwen_mt_payload(std::string_view          model,
                                 const TranslationRequest& req,
                                 const core::Settings&     settings,
                                 const core::Glossary&     glossary)
{
    const auto& my_lang  = core::find_language(settings.my_language);
    const auto& tgt_lang = core::find_language(settings.target_language);
    const bool  outgoing = (req.dir == core::UtteranceDirection::outgoing);
    const auto& src_lang = outgoing
        ? my_lang
        : (!req.source_lang_override.empty() ? core::find_language(req.source_lang_override) : tgt_lang);
    const auto& dst_lang = outgoing ? tgt_lang : my_lang;

    core::Json msgs = core::Json::array();
    {
        core::Json u = core::Json::object();
        u.set("role", "user");
        u.set("content", core::text::sanitize_utf8(req.source_text));
        msgs.push(std::move(u));
    }

    core::Json tr_opts = core::Json::object();
    tr_opts.set("source_lang", std::string{src_lang.name});
    tr_opts.set("target_lang", std::string{dst_lang.name});

    std::string domain = "Live VRChat spoken voice conversation; keep phrasing natural and concise";
    switch (settings.tone) {
    case core::TonePreset::casual:  domain += ", casual friendly spoken tone."; break;
    case core::TonePreset::polite:  domain += ", polite courteous spoken tone."; break;
    case core::TonePreset::easy_ja: domain += ", simple clear everyday words."; break;
    case core::TonePreset::match:
    default:                        domain += ", match the speaker's natural register."; break;
    }
    tr_opts.set("domains", std::move(domain));

    if (!glossary.entries.empty()) {
        core::Json terms = core::Json::array();
        std::size_t added = 0;
        for (const auto& e : glossary.entries) {
            if (added >= 40) { break; }
            std::string_view g_src;
            std::string_view g_dst;
            if (!e.matches_direction(src_lang.code, dst_lang.code, g_src, g_dst)) { continue; }
            core::Json t = core::Json::object();
            t.set("source", std::string{g_src});
            t.set("target", std::string{g_dst});
            terms.push(std::move(t));
            ++added;
        }
        if (added > 0) {
            tr_opts.set("terms", std::move(terms));
        }
    }

    core::Json payload = core::Json::object();
    payload.set("model", std::string{model});
    payload.set("messages", std::move(msgs));
    payload.set("stream", true);
    payload.set("translation_options", std::move(tr_opts));
    return payload;
}

TranslationResult run_openai_compat_translation(
    const EndpointSpec&                             ep,
    const TranslationRequest&                       req,
    const core::Settings&                           settings,
    const core::Glossary&                           glossary,
    const std::function<void(std::string_view acc)>& on_partial_text,
    std::atomic<bool>*                              cancel_flag,
    const std::function<void(std::string_view txt)>& on_translation_ready)
{
    TranslationResult out;
    out.engine_used = ep.name;

    if (ep.base_url.empty() || ep.model.empty()) {
        out.error = "Endpoint URL or model is empty";
        return out;
    }

    const std::string url        = build_chat_url(ep.base_url);
    const std::string no_thk_key = url + "|" + ep.model;
    bool use_think_disable = ep.try_disable_thinking && !ep.qwen_mt_format;
    {
        const std::lock_guard lock{g_no_think_mu};
        if (g_endpoints_without_thinking_param.contains(no_thk_key)) { use_think_disable = false; }
    }

    const core::Json msgs = ep.qwen_mt_format
        ? core::Json::array()
        : (ep.plamo3_format
               ? build_plamo3_messages(req, settings, glossary)
               : (ep.hymt15_format
                      ? build_hymt15_messages(req, settings, glossary)
                      : build_chat_messages(req, settings, glossary, ep.compact_prompt)));

    auto attempt = [&](bool with_no_think, std::string& raw_out, int& http_code, std::string& err_body) -> bool {
        core::Json payload = ep.qwen_mt_format
            ? build_qwen_mt_payload(ep.model, req, settings, glossary)
            : core::Json::object();
        if (!ep.qwen_mt_format) {
            payload.set("model", ep.model);
            payload.set("messages", msgs);
            if (ep.plamo3_format) {
                payload.set("temperature", 0.0);
                payload.set("max_tokens", 256);
            } else if (ep.hymt15_format) {
                payload.set("temperature", 0.10);
                payload.set("top_p", 0.6);
                payload.set("top_k", 20);
                payload.set("repeat_penalty", 1.05);
                payload.set("max_tokens", 192);
            } else {
                payload.set("temperature", 0.2);
                payload.set("max_tokens", 160);
            }
            payload.set("stream", true);
            if (ep.plamo3_format) {
                core::Json stops = core::Json::array();
                stops.push("<|plamo:tag|>");
                stops.push("<|plamo:bos|>");
                payload.set("stop", std::move(stops));
            } else if (with_no_think) {
                if (ep.dashscope_no_think) {
                    payload.set("enable_thinking", false);
                } else if (ep.llama_no_think) {
                    core::Json kw = core::Json::object();
                    kw.set("enable_thinking", false);
                    payload.set("chat_template_kwargs", std::move(kw));
                } else {
                    core::Json th = core::Json::object();
                    th.set("type", "disabled");
                    payload.set("thinking", std::move(th));
                    payload.set("reasoning_effort", "none");
                }
            }
        }

        std::vector<std::pair<std::string, std::string>> headers;
        if (!ep.api_key.empty()) {
            headers.emplace_back("Authorization", "Bearer " + ep.api_key);
        }
        if (ep.send_opencode_header) {
            headers.emplace_back("x-opencode-session", "vrc-rtt-session");
        }

        raw_out.clear();
        const auto attempt_t0  = std::chrono::steady_clock::now();
        bool       got_first   = false;
        bool       fired_line1 = false;
        const bool expect_check_line = !ep.qwen_mt_format && !ep.plamo3_format && !ep.hymt15_format &&
                                       !ep.compact_prompt && settings.show_back_check &&
                                       (req.dir == core::UtteranceDirection::outgoing);
        const auto sse = core::http_post_sse(
            url, payload.dump(false), headers,
            [&](std::string_view data_line) -> bool {
                const auto chunk = core::Json::parse(data_line);
                if (!chunk) { return true; }
                const auto* choices = chunk->find("choices");
                if (!choices || !choices->is_array() || choices->as_array()->empty()) { return true; }
                const auto& c0 = (*choices->as_array())[0];
                if (const auto* delta = c0.find("delta"); delta != nullptr) {
                    if (const auto* content = delta->find("content"); content != nullptr && content->is_string()) {
                        const std::string_view piece = content->as_string();
                        if (!piece.empty()) {
                            if (!got_first) {
                                got_first   = true;
                                out.ttft_ms = std::chrono::duration<double, std::milli>(
                                                  std::chrono::steady_clock::now() - attempt_t0)
                                                  .count();
                            }
                            raw_out.append(piece);
                            const bool inside_think = (raw_out.find("<think>") != std::string::npos &&
                                                       raw_out.find("</think>") == std::string::npos);
                            if (!inside_think) {
                                const auto parsed = parse_translation_output(raw_out);
                                if (!parsed.translation.empty()) {
                                    if (on_partial_text) { on_partial_text(parsed.translation); }
                                    if (expect_check_line && !fired_line1 && raw_out.find('\n') != std::string::npos) {
                                        fired_line1  = true;
                                        out.line1_ms = std::chrono::duration<double, std::milli>(
                                                           std::chrono::steady_clock::now() - attempt_t0)
                                                           .count();
                                        if (on_translation_ready) { on_translation_ready(parsed.translation); }
                                    }
                                }
                            }
                        }
                    }
                } else if (const auto* msg = c0.find("message"); msg != nullptr) {
                    if (const auto* content = msg->find("content"); content != nullptr && content->is_string()) {
                        raw_out.append(content->as_string());
                    }
                }
                return true;
            },
            [&](std::string_view full_body) {
                const auto j = core::Json::parse(full_body);
                if (!j) { return; }
                const auto* choices = j->find("choices");
                if (!choices || !choices->is_array() || choices->as_array()->empty()) { return; }
                const auto& c0 = (*choices->as_array())[0];
                if (const auto* msg = c0.find("message"); msg != nullptr) {
                    if (const auto* content = msg->find("content"); content != nullptr && content->is_string()) {
                        raw_out = std::string{content->as_string()};
                    }
                }
            },
            cancel_flag,
            ep.timeout_ms);

        http_code = sse.status_code;
        err_body  = sse.raw_error_body;
        if (!sse.ok()) {
            out.error = sse.cancelled ? "Cancelled" : (sse.error.empty() ? "HTTP error" : sse.error);
            if (!err_body.empty()) { out.error += ": " + err_body.substr(0, 140); }
            return false;
        }
        return true;
    };

    const auto  t0 = std::chrono::steady_clock::now();
    std::string raw_text;
    int         status   = 0;
    std::string err_body;

    bool ok = attempt(use_think_disable, raw_text, status, err_body);
    if (!ok && use_think_disable && status == 400 && contains_param_error(err_body)) {
        {
            const std::lock_guard lock{g_no_think_mu};
            g_endpoints_without_thinking_param.insert(no_thk_key);
        }
        out.error.clear();
        ok = attempt(false, raw_text, status, err_body);
    }

    const auto t1  = std::chrono::steady_clock::now();
    out.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    if (!ok) { return out; }

    const ParsedTranslation parsed = parse_translation_output(raw_text);
    if (parsed.translation.empty()) {
        out.error = "Model returned empty translation";
        return out;
    }

    out.ok               = true;
    out.translation      = parsed.translation;
    out.reading_or_check = parsed.reading_or_check;
    return out;
}

} // namespace vrctt::translate
