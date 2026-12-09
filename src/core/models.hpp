#pragma once

#include "core/http_client.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace vrctt::core {

enum class ModelKind : std::uint8_t {
    whisper_asr,
    silero_vad,
    local_llm_gguf,
    llama_runtime,
    sherpa_runtime,
    audio_enhancer,
    tts_model,
    tts_server,
};

struct ModelCatalogEntry {
    std::string   id;
    std::string   name;
    std::string   tier_badge;
    std::string   description;
    ModelKind     kind{ModelKind::whisper_asr};
    std::string   filename;
    std::string   url;
    std::string   extra_filename;
    std::string   extra_url;
    std::uint64_t expected_bytes{};
    bool          recommended_cpu{};
    bool          recommended_balanced{};
    bool          recommended_high{};
    std::string   supported_lang; // empty = multilingual (any language); else ISO code ("ja") or comma list ("ru,en,de,...")

    [[nodiscard]] bool supports_language(std::string_view lang_code) const noexcept
    {
        if (supported_lang.empty()) { return true; }
        std::size_t pos = 0;
        while (pos < supported_lang.size()) {
            std::size_t comma = supported_lang.find(',', pos);
            if (comma == std::string::npos) { comma = supported_lang.size(); }
            if (std::string_view{supported_lang}.substr(pos, comma - pos) == lang_code) { return true; }
            pos = comma + 1;
        }
        return false;
    }

    [[nodiscard]] bool is_single_language() const noexcept
    {
        return !supported_lang.empty() && supported_lang.find(',') == std::string::npos;
    }
};

enum class DownloadState : std::uint8_t {
    idle,
    downloading,
    extracting,
    done,
    cancelled,
    failed,
};

struct ActiveDownloadSnapshot {
    std::string   entry_id;
    std::string   entry_name;
    DownloadState state{DownloadState::idle};
    std::uint64_t bytes_done{};
    std::uint64_t bytes_total{};
    std::string   status_detail;
    std::string   error;
};

class ModelManager {
public:
    ModelManager();
    ~ModelManager();
    ModelManager(const ModelManager&)            = delete;
    ModelManager& operator=(const ModelManager&) = delete;

    [[nodiscard]] const std::vector<ModelCatalogEntry>& catalog() const noexcept { return catalog_; }
    [[nodiscard]] const ModelCatalogEntry* find(std::string_view id) const noexcept;

    [[nodiscard]] std::string   path_for(const ModelCatalogEntry& e) const;
    [[nodiscard]] std::string   path_for_id(std::string_view id) const;
    [[nodiscard]] std::string   extra_path_for_id(std::string_view id) const;
    [[nodiscard]] bool          is_installed(std::string_view id) const;
    [[nodiscard]] bool          is_asr_runnable(std::string_view id) const;
    [[nodiscard]] bool          is_tts_runnable(std::string_view id) const;
    [[nodiscard]] std::string   resolve_asr_model(std::string_view lang_code,
                                                  std::string_view preferred_id,
                                                  std::string_view fallback_id = {}) const;
    [[nodiscard]] std::string   resolve_tts_model(std::string_view lang_code,
                                                  std::string_view preferred_id = {}) const;
    [[nodiscard]] std::uint64_t installed_size_bytes(std::string_view id) const;
    void                        refresh_install_cache() const;
    [[nodiscard]] std::string   llama_server_exe_path() const;
    [[nodiscard]] std::string   sherpa_dll_path() const;
    [[nodiscard]] std::string   aivisspeech_exe_path() const;
    [[nodiscard]] std::string   voicevox_exe_path() const;
    [[nodiscard]] std::string   gptsovits_exe_path() const;
    [[nodiscard]] std::string   gptsovits_root_dir() const;
    [[nodiscard]] std::string   fish_speech_exe_path() const;
    [[nodiscard]] std::string   fish_speech_root_dir() const;
    [[nodiscard]] bool          sherpa_runtime_has_tts() const;
    [[nodiscard]] static bool   is_tts_enabled_sherpa_path(std::string_view dll_path) noexcept;

    // Starts concurrent background download for `id`. Returns false only if `id` (or another runtime sharing `runtime/`) is active.
    // `on_finished(id, ok)` runs on the worker thread; `on_wake()` pings UI.
    bool start_download(std::string_view id,
                        std::function<void()> on_wake,
                        std::function<void(std::string id, bool ok)> on_finished = {});

    // Immediately aborts the active download for `id` and cleans partial `.tmp` files.
    void cancel_download(std::string_view id);
    // Aborts all active downloads and joins worker threads cleanly (safe on shutdown).
    void cancel_all_downloads();

    // Deletes an installed model or runtime cleanly from disk and resets its transient download status.
    // Caller must unload the model first if currently active!
    bool delete_installed(std::string_view id, std::string* err_out = nullptr);

    [[nodiscard]] ActiveDownloadSnapshot              status_for(std::string_view id) const;
    [[nodiscard]] std::vector<ActiveDownloadSnapshot> active_downloads() const;
    [[nodiscard]] ActiveDownloadSnapshot              snapshot() const;

private:
    struct DownloadTask {
        ActiveDownloadSnapshot              snap;
        std::shared_ptr<CancelableDownload> ctrl;
        std::jthread                        worker;
    };

    struct CachedInstallInfo {
        bool          installed{};
        std::uint64_t size_bytes{};
    };

    [[nodiscard]] CachedInstallInfo probe_install_uncached(const ModelCatalogEntry& e) const;
    [[nodiscard]] std::string       probe_sherpa_dll_uncached() const;
    [[nodiscard]] bool              probe_sherpa_has_tts_uncached(std::string_view dll_path) const;
    [[nodiscard]] std::string       probe_aivisspeech_exe_uncached() const;
    [[nodiscard]] std::string       probe_voicevox_exe_uncached() const;
    [[nodiscard]] std::pair<std::string, std::string> probe_gptsovits_uncached() const;
    [[nodiscard]] std::pair<std::string, std::string> probe_fish_speech_uncached() const;

    std::vector<ModelCatalogEntry>                       catalog_;
    mutable std::mutex                                   mu_;
    mutable std::unordered_map<std::string, CachedInstallInfo> install_cache_;
    mutable std::string                                  cached_sherpa_dll_path_;
    mutable bool                                         cached_sherpa_has_tts_{false};
    mutable std::string                                  cached_aivis_exe_path_;
    mutable std::string                                  cached_voicevox_exe_path_;
    mutable std::string                                  cached_gptsovits_exe_path_;
    mutable std::string                                  cached_gptsovits_root_dir_;
    mutable std::string                                  cached_fish_exe_path_;
    mutable std::string                                  cached_fish_root_dir_;
    std::unordered_map<std::string, std::shared_ptr<DownloadTask>> tasks_;
};

// Resolves the best runnable S2T model ID for `lang_code`:
//   1. Keeps `preferred_id` if compatible & runnable.
//   2. Keeps `fallback_id` (e.g. previous active model before a stale pair profile) if compatible & runnable.
//   3. Picks `find_language(lang_code).recommended_asr_id` if runnable.
//   4. Picks the best runnable compatible S2T model in `catalog`.
//   5. If nothing compatible is runnable, preserves compatible `preferred_id`, else `recommended_asr_id`.
[[nodiscard]] std::string resolve_asr_model_for_language(
    const std::vector<ModelCatalogEntry>&           catalog,
    std::string_view                                lang_code,
    std::string_view                                preferred_id,
    std::string_view                                fallback_id,
    const std::function<bool(std::string_view id)>& is_runnable);

// Resolves the best Sherpa-ONNX TTS model ID for `lang_code` (prefers runnable installed models first,
// then falls back to the best catalog recommendation for that language).
[[nodiscard]] std::string resolve_tts_model_for_language(
    const std::vector<ModelCatalogEntry>&           catalog,
    std::string_view                                lang_code,
    std::string_view                                preferred_id,
    const std::function<bool(std::string_view id)>& is_runnable);

} // namespace vrctt::core
