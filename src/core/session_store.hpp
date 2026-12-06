#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vrctt::core {

enum class UtteranceDirection : std::uint8_t {
    outgoing          = 0, // Local mic / typed input -> target language -> VRChat OSC
    incoming          = 1, // VRChat audio -> native language -> UI & Mini-HUD
    outgoing_ru_to_ja = outgoing,
    incoming_ja_to_ru = incoming,
};

struct UtteranceRecord {
    std::uint64_t      id{};
    std::int64_t       wall_ms{};
    UtteranceDirection dir{UtteranceDirection::outgoing};
    std::string        source_text;
    std::string        translated_text;
    std::string        reading_or_check; // Romanization or brief back-check
    std::string        engine_name;
    double             asr_ms{};
    double             translate_ms{};
    bool               osc_sent{};
    bool               pinned{};
    std::string        src_lang; // ISO 639-1 source language for this utterance
    std::string        dst_lang; // ISO 639-1 target language for this utterance
};

class SessionStore {
public:
    void start_new_session(std::string_view sessions_dir, bool persist_jsonl);
    void append(const UtteranceRecord& rec);

    [[nodiscard]] std::string export_markdown(const std::vector<UtteranceRecord>& items) const;
    [[nodiscard]] const std::string& session_path() const noexcept { return path_; }

private:
    std::string path_;
    bool        persist_{};
};

} // namespace vrctt::core
