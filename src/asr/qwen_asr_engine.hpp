#pragma once

#include "asr/whisper_engine.hpp"
#include "platform/job_object.hpp"

#include <atomic>
#include <mutex>
#include <span>
#include <string>
#include <string_view>

namespace vrctt::asr {

// Encodes 16 kHz mono float PCM into an in-memory 16-bit PCM WAV buffer and returns Base64 text.
[[nodiscard]] std::string encode_pcm16k_wav_base64(std::span<const float> samples_16k);

// Cleans raw Qwen3-ASR output (strips `<think>...</think>`, `language X<asr_text>`, leading `language X\n`).
[[nodiscard]] std::string parse_qwen_asr_output(std::string_view raw);

// Maps an ISO language code ("ru", "ja", "zh", ...) to Qwen3-ASR's native language name ("Russian", "Japanese", ...)
// used in assistant prefill (`language <Name><asr_text>`). Returns empty for `"auto"` or unsupported codes.
[[nodiscard]] std::string_view qwen_forced_lang_name(std::string_view iso_code) noexcept;

// Returns a GBNF script grammar restricting Qwen3-ASR's generated transcript tokens (after `language X<asr_text>`)
// to the target language's writing system + punctuation, preventing short/slurred words from flipping to foreign scripts
// (e.g. Russian "Чел" -> "Chell" / "céu" / "唉"). Returns empty for `"auto"` or unsupported codes.
[[nodiscard]] std::string_view qwen_script_grammar(std::string_view iso_code) noexcept;

// Parses an OpenAI-compatible `/v1/chat/completions` JSON response from Qwen3-ASR (`content` + `reasoning_content` fallback).
[[nodiscard]] bool parse_qwen_chat_completion(std::string_view json_body,
                                              std::string&     text_out,
                                              std::string&     error_out,
                                              float*           avg_logprob_out   = nullptr,
                                              std::string*     detected_lang_out = nullptr);

// Local Qwen3-ASR backend powered by `llama-server.exe` (`-m <gguf> -mm <mmproj>`) on a dedicated port.
class QwenAsrEngine {
public:
    QwenAsrEngine() = default;
    ~QwenAsrEngine();
    QwenAsrEngine(const QwenAsrEngine&)            = delete;
    QwenAsrEngine& operator=(const QwenAsrEngine&) = delete;

    [[nodiscard]] bool load_model(std::string_view llama_exe_path,
                                  std::string_view gguf_path,
                                  std::string_view mmproj_path,
                                  bool             use_gpu,
                                  int              port                 = 18792,
                                  std::string*     err_out              = nullptr,
                                  int              cpu_threads          = 4,
                                  int              gpu_device           = -1,
                                  bool             low_priority         = true,
                                  bool             reserve_vrchat_cores = true);
    void unload_model();

    [[nodiscard]] bool        is_model_loaded() const noexcept { return model_loaded_.load(std::memory_order_acquire); }
    [[nodiscard]] bool        is_loading() const noexcept { return loading_.load(std::memory_order_acquire); }
    [[nodiscard]] bool        using_gpu() const noexcept { return active_gpu_.load(std::memory_order_acquire); }
    [[nodiscard]] std::string loaded_model_path() const;
    [[nodiscard]] std::string runtime_backend_label() const;

    [[nodiscard]] TranscribeResult transcribe(const TranscribeRequest& req);

private:
    bool health_ping(int port);
    bool start_server_locked(std::string_view llama_exe_path,
                             std::string_view gguf_path,
                             std::string_view mmproj_path,
                             bool             use_gpu,
                             int              port,
                             int              cpu_threads,
                             int              gpu_device,
                             bool             low_priority,
                             bool             reserve_vrchat_cores,
                             bool             safe_fallback,
                             std::string*     err_out);
    void stop_server_locked();

    mutable std::mutex  mu_;
    platform::JobObject job_;
    void*               proc_{nullptr};
    int                 port_{18792};
    std::string         llama_exe_path_;
    std::string         model_path_;
    std::string         mmproj_path_;
    int                 consecutive_failures_{0};
    std::atomic<bool>   model_loaded_{false};
    std::atomic<bool>   active_gpu_{false};
    std::atomic<bool>   loading_{false};
};

} // namespace vrctt::asr
