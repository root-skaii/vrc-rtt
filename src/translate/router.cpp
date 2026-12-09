#include "translate/router.hpp"

#include "core/http_client.hpp"
#include "core/json.hpp"
#include "core/log.hpp"
#include "core/text.hpp"
#include "translate/deepl_translator.hpp"
#include "translate/google_translator.hpp"

#include <algorithm>
#include <array>
#include <format>

namespace vrctt::translate {

namespace {

std::uint64_t glossary_fingerprint(const core::Glossary& g) noexcept
{
    std::uint64_t h = 1469598103934665603ull;
    auto mix = [&](std::string_view s) {
        for (unsigned char c : s) { h = (h ^ c) * 1099511628211ull; }
        h = (h ^ 0xffu) * 1099511628211ull;
    };
    for (const auto& e : g.entries) {
        if (!e.enabled || e.asr_replace) { continue; }
        mix(e.src_lang);
        mix(e.dst_lang);
        mix(e.source);
        mix(e.target);
        h = (h ^ (e.bidi ? 1u : 0u)) * 1099511628211ull;
    }
    return h;
}

std::string active_model_id_for_cache(core::TranslatorProvider prov,
                                      const core::Settings&    settings,
                                      const core::EnvConfig&   env)
{
    switch (prov) {
    case core::TranslatorProvider::opencode:          return env.opencode_model;
    case core::TranslatorProvider::dashscope_qwen_mt: return env.dashscope_mt_model;
    case core::TranslatorProvider::dashscope_qwen:    return env.dashscope_chat_model;
    case core::TranslatorProvider::google_free:       return "gtx";
    case core::TranslatorProvider::local_llm:         return settings.active_local_llm_id;
    case core::TranslatorProvider::custom_openai:     return env.openai_compat_model;
    case core::TranslatorProvider::deepl:             return "deepl-v2";
    }
    return {};
}

std::string make_cache_key(const TranslationRequest& req,
                           const core::Settings&     settings,
                           const core::EnvConfig&    env,
                           const core::Glossary&     glossary)
{
    const bool             outgoing = (req.dir == core::UtteranceDirection::outgoing);
    const std::string_view src_code = outgoing
        ? std::string_view{settings.my_language}
        : (!req.source_lang_override.empty() ? std::string_view{req.source_lang_override}
                                             : std::string_view{settings.target_language});
    const std::string_view dst_code = outgoing ? std::string_view{settings.target_language}
                                               : std::string_view{settings.my_language};
    const std::string      folded   = core::fold_utf8_case_same_len(core::text::trim(req.source_text));
    return std::format("{}|{}|{}->{}|t{}g{}b{}p{}|{:x}|{}",
                       static_cast<int>(settings.primary_provider),
                       active_model_id_for_cache(settings.primary_provider, settings, env),
                       src_code, dst_code,
                       static_cast<int>(settings.tone),
                       static_cast<int>(settings.gender),
                       (outgoing && settings.show_back_check) ? 1 : 0,
                       settings.use_custom_prompt ? 1 : 0,
                       glossary_fingerprint(glossary),
                       folded);
}

// Ambiguous 1-2 word particles/fillers whose meaning shifts heavily with recent conversation context
// (e.g. Russian "ну"/"всё", Japanese "でも"/"まあ"/"そう", Chinese "那个"/"就是"). Skipping cache when
// live history exists lets the translator pick the context-accurate sense instead of repeating a frozen guess.
bool is_context_dependent_short_filler(std::string_view trimmed)
{
    const std::string folded = core::fold_utf8_case_same_len(trimmed);
    std::string       tok;
    tok.reserve(folded.size());
    for (std::size_t i = 0; i < folded.size();) {
        const auto b = static_cast<unsigned char>(folded[i]);
        if (b == '.' || b == ',' || b == '!' || b == '?' || b == ' ' || b == '-') {
            ++i;
            continue;
        }
        // Strip common CJK punctuation (。 、 ！ ？)
        if (i + 2 < folded.size() && b == 0xe3u && static_cast<unsigned char>(folded[i + 1]) == 0x80u &&
            (static_cast<unsigned char>(folded[i + 2]) == 0x81u || static_cast<unsigned char>(folded[i + 2]) == 0x82u)) {
            i += 3;
            continue;
        }
        if (i + 2 < folded.size() && b == 0xefu && static_cast<unsigned char>(folded[i + 1]) == 0xbcu &&
            (static_cast<unsigned char>(folded[i + 2]) == 0x81u || static_cast<unsigned char>(folded[i + 2]) == 0x9fu)) {
            i += 3;
            continue;
        }
        tok.push_back(static_cast<char>(b));
        ++i;
    }
    static constexpr std::array<std::string_view, 24> k_ambiguous = {
        "ну", "всё", "все", "так", "тактак", "вот", "короче", "типа", "нуда",
        "でも", "まあ", "なんか", "えっと", "あの", "ちょっと", "そう",
        "那个", "就是", "然后", "好吧",
        "well", "so", "like", "right",
    };
    return std::find(k_ambiguous.begin(), k_ambiguous.end(), tok) != k_ambiguous.end();
}

} // namespace

std::vector<std::string> parse_openai_models_list(std::string_view json_body)
{
    std::vector<std::string> out;
    const auto               parsed = core::Json::parse(json_body);
    if (!parsed) { return out; }

    const core::Json* arr = nullptr;
    if (const auto* data = parsed->find("data"); data && data->is_array()) {
        arr = data;
    } else if (parsed->is_array()) {
        arr = &*parsed;
    }
    if (!arr || !arr->is_array()) { return out; }

    for (const auto& item : *arr->as_array()) {
        std::string_view id;
        if (item.is_string()) {
            id = core::text::trim(item.as_string());
        } else if (const auto* idf = item.find("id"); idf && idf->is_string()) {
            id = core::text::trim(idf->as_string());
        }
        if (id.empty()) { continue; }
        if (std::find(out.begin(), out.end(), id) == out.end()) {
            out.emplace_back(id);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool ShortPhraseCache::lookup(const std::string& key, Entry& out)
{
    const std::lock_guard lock{mu_};
    const auto            it = index_.find(key);
    if (it == index_.end()) { return false; }

    const auto now = std::chrono::steady_clock::now();
    if (now - it->second->second.inserted_at > std::chrono::minutes(k_ttl_minutes)) {
        lru_.erase(it->second);
        index_.erase(it);
        return false;
    }

    lru_.splice(lru_.begin(), lru_, it->second);
    out = it->second->second;
    hits_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void ShortPhraseCache::put(const std::string& key, Entry entry)
{
    const std::lock_guard lock{mu_};
    if (auto it = index_.find(key); it != index_.end()) {
        it->second->second = std::move(entry);
        lru_.splice(lru_.begin(), lru_, it->second);
        return;
    }
    lru_.emplace_front(key, std::move(entry));
    index_[key] = lru_.begin();
    while (lru_.size() > k_max_entries) {
        index_.erase(lru_.back().first);
        lru_.pop_back();
    }
}

void ShortPhraseCache::clear()
{
    const std::lock_guard lock{mu_};
    lru_.clear();
    index_.clear();
}

std::size_t ShortPhraseCache::size() const
{
    const std::lock_guard lock{mu_};
    return lru_.size();
}

bool TranslationRouter::prewarm_local(const core::Settings& settings, std::string* err_out)
{
    const std::string exe  = models_.llama_server_exe_path();
    const std::string gguf = models_.path_for_id(settings.active_local_llm_id);
    if (exe.empty() || gguf.empty()) { return false; }

    LlamaLaunchOptions lopts{};
    lopts.port                 = settings.local_llm_port;
    lopts.use_gpu              = settings.local_llm_gpu;
    lopts.gpu_layers           = settings.local_llm_gpu_layers;
    lopts.gpu_device           = settings.local_llm_gpu_device;
    lopts.cpu_threads          = settings.local_llm_threads;
    lopts.context_size         = (settings.perf_profile == 1) ? 1024 : 2048;
    lopts.low_priority         = settings.low_priority_ai;
    lopts.reserve_vrchat_cores = settings.reserve_vrchat_cores;
    lopts.low_lag_microbatch   = (settings.perf_profile != 2);

    const bool was_running = llama_.is_running() && llama_.loaded_model_path() == gguf;
    if (!llama_.ensure_running(exe, gguf, lopts, err_out)) {
        return false;
    }
    if (!was_running && lopts.use_gpu) {
        // Trigger a tiny 1-token decode so Vulkan pipelines compile in the background instead of stalling sentence #1.
        core::Json msgs = core::Json::array();
        {
            core::Json u = core::Json::object();
            u.set("role", "user");
            u.set("content", "Hi");
            msgs.push(std::move(u));
        }
        core::Json payload = core::Json::object();
        payload.set("model", "local");
        payload.set("messages", std::move(msgs));
        payload.set("max_tokens", 1);
        payload.set("temperature", 0.0);
        payload.set("stream", false);
        (void)core::http_post_json(llama_.endpoint_url() + "/chat/completions", payload.dump(false), {}, 15000);
        llama_.touch_activity();
    }
    return true;
}

TranslationResult TranslationRouter::try_local(
    const TranslationRequest&                       req,
    const core::Settings&                           settings,
    const core::Glossary&                           glossary,
    const std::function<void(std::string_view acc)>& on_partial_text,
    std::atomic<bool>*                              cancel_flag,
    const std::function<void(std::string_view txt)>& on_translation_ready)
{
    TranslationResult out;
    const std::string exe  = models_.llama_server_exe_path();
    const std::string gguf = models_.path_for_id(settings.active_local_llm_id);

    LlamaLaunchOptions lopts{};
    lopts.port                 = settings.local_llm_port;
    lopts.use_gpu              = settings.local_llm_gpu;
    lopts.gpu_layers           = settings.local_llm_gpu_layers;
    lopts.gpu_device           = settings.local_llm_gpu_device;
    lopts.cpu_threads          = settings.local_llm_threads;
    lopts.context_size         = (settings.perf_profile == 1) ? 1024 : 2048;
    lopts.low_priority         = settings.low_priority_ai;
    lopts.reserve_vrchat_cores = settings.reserve_vrchat_cores;
    lopts.low_lag_microbatch   = (settings.perf_profile != 2);

    std::string boot_err;
    if (!llama_.ensure_running(exe, gguf, lopts, &boot_err)) {
        out.engine_used = "Local GGUF";
        out.error       = boot_err;
        return out;
    }
    llama_.touch_activity();

    EndpointSpec ep;
    ep.name                 = "Local (" + settings.active_local_llm_id + ")";
    ep.base_url             = llama_.endpoint_url();
    ep.model                = "local";
    ep.timeout_ms           = 30000;
    ep.plamo3_format        = settings.active_local_llm_id.starts_with("plamo-3-translate");
    ep.hymt15_format        = settings.active_local_llm_id.starts_with("hymt-") ||
                              settings.active_local_llm_id.starts_with("hymt3-");
    ep.llama_no_think       = settings.active_local_llm_id.starts_with("qwen3.5-") ||
                              settings.active_local_llm_id.starts_with("qwen3-") ||
                              settings.active_local_llm_id.starts_with("gemma-4-") ||
                              settings.active_local_llm_id.starts_with("hymt3-");
    ep.try_disable_thinking = ep.llama_no_think;
    ep.compact_prompt       = !ep.plamo3_format && !ep.hymt15_format &&
                              (settings.active_local_llm_id.find("0.8b") != std::string::npos ||
                               settings.active_local_llm_id.find("1.8b") != std::string::npos ||
                               settings.active_local_llm_id.find("-2b-") != std::string::npos ||
                               settings.active_local_llm_id.starts_with("tiny-aya-"));

    return run_openai_compat_translation(ep, req, settings, glossary, on_partial_text, cancel_flag, on_translation_ready);
}

TranslationResult TranslationRouter::translate_with_provider(
    core::TranslatorProvider                        provider,
    const TranslationRequest&                       req,
    const core::Settings&                           settings,
    const core::EnvConfig&                          env,
    const core::Glossary&                           glossary,
    const std::function<void(std::string_view acc)>& on_partial_text,
    std::atomic<bool>*                              cancel_flag,
    const std::function<void(std::string_view txt)>& on_translation_ready)
{
    switch (provider) {
    case core::TranslatorProvider::google_free:
        return run_google_free_translation(req, settings, cancel_flag);

    case core::TranslatorProvider::deepl:
        return run_deepl_translation(req, settings, env.deepl_api_key, cancel_flag);

    case core::TranslatorProvider::local_llm:
        return try_local(req, settings, glossary, on_partial_text, cancel_flag, on_translation_ready);

    case core::TranslatorProvider::dashscope_qwen_mt: {
        const std::string model = env.dashscope_mt_model.empty() ? std::string{"qwen-mt-flash"} : env.dashscope_mt_model;
        EndpointSpec      ep;
        ep.name                 = "Qwen-MT (" + model + ")";
        ep.base_url             = core::dashscope_base_url(env.dashscope_region);
        ep.api_key              = env.dashscope_api_key;
        ep.model                = model;
        ep.timeout_ms           = settings.cloud_timeout_ms;
        ep.try_disable_thinking = false;
        ep.qwen_mt_format       = true;
        if (ep.api_key.empty()) {
            TranslationResult r;
            r.engine_used = ep.name;
            r.error       = "DASHSCOPE_API_KEY not configured in Providers";
            return r;
        }
        return run_openai_compat_translation(ep, req, settings, glossary, on_partial_text, cancel_flag, on_translation_ready);
    }

    case core::TranslatorProvider::dashscope_qwen: {
        const std::string model = env.dashscope_chat_model.empty() ? std::string{"qwen-flash"} : env.dashscope_chat_model;
        EndpointSpec      ep;
        ep.name                 = "Qwen (" + model + ")";
        ep.base_url             = core::dashscope_base_url(env.dashscope_region);
        ep.api_key              = env.dashscope_api_key;
        ep.model                = model;
        ep.timeout_ms           = settings.cloud_timeout_ms;
        ep.try_disable_thinking = true;
        ep.dashscope_no_think   = true;
        if (ep.api_key.empty()) {
            TranslationResult r;
            r.engine_used = ep.name;
            r.error       = "DASHSCOPE_API_KEY not configured in Providers";
            return r;
        }
        return run_openai_compat_translation(ep, req, settings, glossary, on_partial_text, cancel_flag, on_translation_ready);
    }

    case core::TranslatorProvider::custom_openai: {
        EndpointSpec ep;
        ep.name                 = env.openai_compat_model.empty() ? "Custom API" : ("Custom (" + env.openai_compat_model + ")");
        ep.base_url             = env.openai_compat_base_url;
        ep.api_key              = env.openai_compat_api_key;
        ep.model                = env.openai_compat_model;
        ep.timeout_ms           = settings.cloud_timeout_ms;
        ep.try_disable_thinking = true;
        if (ep.base_url.empty() || ep.model.empty()) {
            TranslationResult r;
            r.engine_used = ep.name;
            r.error       = "Custom OpenAI Base URL or Model not configured in Providers";
            return r;
        }
        return run_openai_compat_translation(ep, req, settings, glossary, on_partial_text, cancel_flag, on_translation_ready);
    }

    case core::TranslatorProvider::opencode:
    default: {
        EndpointSpec ep;
        ep.name                 = "OpenCode (" + env.opencode_model + ")";
        ep.base_url             = env.opencode_base_url;
        ep.api_key              = env.opencode_api_key;
        ep.model                = env.opencode_model;
        ep.timeout_ms           = settings.cloud_timeout_ms;
        ep.try_disable_thinking = true;
        ep.send_opencode_header = true;
        if (ep.api_key.empty()) {
            TranslationResult r;
            r.engine_used = ep.name;
            r.error       = "OPENCODE_API_KEY not configured in Providers";
            return r;
        }
        return run_openai_compat_translation(ep, req, settings, glossary, on_partial_text, cancel_flag, on_translation_ready);
    }
    }
}

TranslationResult TranslationRouter::translate(
    const TranslationRequest&                       req,
    const core::Settings&                           settings,
    const core::EnvConfig&                          env,
    const core::Glossary&                           glossary,
    const std::function<void(std::string_view acc)>& on_partial_text,
    std::atomic<bool>*                              cancel_flag,
    const std::function<void(std::string_view txt)>& on_translation_ready)
{
    const std::string_view trimmed = core::text::trim(req.source_text);
    const bool             skip_ctx_filler = !req.history.empty() && is_context_dependent_short_filler(trimmed);
    const bool             cacheable = settings.translation_cache_enabled && !trimmed.empty() && !skip_ctx_filler &&
                                       core::text::utf8_char_count(trimmed) <= ShortPhraseCache::k_max_utf8_len;
    std::string            cache_key;
    if (cacheable) {
        cache_key = make_cache_key(req, settings, env, glossary);
        ShortPhraseCache::Entry hit;
        if (cache_.lookup(cache_key, hit)) {
            if (on_partial_text) { on_partial_text(hit.translation); }
            TranslationResult res;
            res.ok               = true;
            res.translation      = std::move(hit.translation);
            res.reading_or_check = std::move(hit.reading_or_check);
            res.engine_used      = hit.engine_used + " (cached)";
            res.elapsed_ms       = 0.0;
            return res;
        }
    }

    auto r = translate_with_provider(settings.primary_provider, req, settings, env, glossary, on_partial_text, cancel_flag, on_translation_ready);
    if (r.ok) {
        if (cacheable) {
            cache_.put(cache_key, {r.translation, r.reading_or_check, r.engine_used, std::chrono::steady_clock::now()});
        }
        return r;
    }
    if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) { return r; }

    core::TranslatorProvider fb_prov = settings.primary_provider;
    bool                     has_fb  = false;
    if (settings.fallback_provider == core::FallbackProvider::local_llm &&
        settings.primary_provider != core::TranslatorProvider::local_llm) {
        fb_prov = core::TranslatorProvider::local_llm;
        has_fb  = true;
    } else if (settings.fallback_provider == core::FallbackProvider::google_free &&
               settings.primary_provider != core::TranslatorProvider::google_free) {
        fb_prov = core::TranslatorProvider::google_free;
        has_fb  = true;
    }

    if (!has_fb) { return r; }

    core::log::warn("LLM", "{} unavailable ({}), falling back to {}",
                    r.engine_used, r.error, core::provider_short_name(fb_prov));
    auto fb = translate_with_provider(fb_prov, req, settings, env, glossary, on_partial_text, cancel_flag, on_translation_ready);
    if (fb.ok) { return fb; }
    return (r.error.find("not configured") != std::string::npos && !fb.error.empty()) ? fb : r;
}

} // namespace vrctt::translate
