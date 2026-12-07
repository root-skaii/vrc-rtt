#pragma once

#include "core/env.hpp"
#include "core/models.hpp"
#include "translate/llama_server_mgr.hpp"
#include "translate/openai_translator.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <list>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace vrctt::translate {

// Parses an OpenAI-compatible `GET /models` JSON response into a sorted, deduplicated list of model IDs.
[[nodiscard]] std::vector<std::string> parse_openai_models_list(std::string_view json_body);

// Thread-safe bounded LRU + TTL cache for short repeated VRChat phrases (0 ms lookup).
class ShortPhraseCache {
public:
    struct Entry {
        std::string                            translation;
        std::string                            reading_or_check;
        std::string                            engine_used;
        std::chrono::steady_clock::time_point  inserted_at;
    };

    static constexpr std::size_t k_max_entries   = 256;
    static constexpr std::size_t k_max_utf8_len  = 80;
    static constexpr int         k_ttl_minutes   = 15;

    [[nodiscard]] bool        lookup(const std::string& key, Entry& out);
    void                      put(const std::string& key, Entry entry);
    void                      clear();
    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] std::uint64_t hits() const noexcept { return hits_.load(std::memory_order_relaxed); }

private:
    using List = std::list<std::pair<std::string, Entry>>;
    mutable std::mutex                                 mu_;
    List                                               lru_;
    std::unordered_map<std::string, List::iterator>    index_;
    std::atomic<std::uint64_t>                         hits_{0};
};

class TranslationRouter {
public:
    explicit TranslationRouter(core::ModelManager& models) : models_{models} {}

    // Translates an utterance using `settings.primary_provider` with optional `settings.fallback_provider`.
    [[nodiscard]] TranslationResult translate(
        const TranslationRequest&                       req,
        const core::Settings&                           settings,
        const core::EnvConfig&                          env,
        const core::Glossary&                           glossary,
        const std::function<void(std::string_view acc)>& on_partial_text      = {},
        std::atomic<bool>*                              cancel_flag          = nullptr,
        const std::function<void(std::string_view txt)>& on_translation_ready = {});

    // Translates directly via a single explicitly chosen provider (used for inline testing & benchmarking).
    [[nodiscard]] TranslationResult translate_with_provider(
        core::TranslatorProvider                        provider,
        const TranslationRequest&                       req,
        const core::Settings&                           settings,
        const core::EnvConfig&                          env,
        const core::Glossary&                           glossary,
        const std::function<void(std::string_view acc)>& on_partial_text      = {},
        std::atomic<bool>*                              cancel_flag          = nullptr,
        const std::function<void(std::string_view txt)>& on_translation_ready = {});

    void stop_local() { llama_.stop(); }
    // Boots `llama-server` in the background and runs a 1-token warmup pass on GPU so utterance #1 has no cold-start stall.
    bool prewarm_local(const core::Settings& settings, std::string* err_out = nullptr);
    bool unload_local_if_idle(int idle_minutes) { return llama_.unload_if_idle(idle_minutes); }
    void clear_cache() { cache_.clear(); }
    [[nodiscard]] std::size_t   cache_size() const { return cache_.size(); }
    [[nodiscard]] std::uint64_t cache_hits() const noexcept { return cache_.hits(); }
    [[nodiscard]] bool local_running() { return llama_.is_running(); }
    [[nodiscard]] std::string local_loaded_path() const { return llama_.loaded_model_path(); }

private:
    TranslationResult try_local(const TranslationRequest&                       req,
                                  const core::Settings&                           settings,
                                  const core::Glossary&                           glossary,
                                  const std::function<void(std::string_view acc)>& on_partial_text,
                                  std::atomic<bool>*                              cancel_flag,
                                  const std::function<void(std::string_view txt)>& on_translation_ready);

    core::ModelManager& models_;
    LlamaServerManager  llama_;
    ShortPhraseCache    cache_;
};

} // namespace vrctt::translate
