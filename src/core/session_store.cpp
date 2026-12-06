#include "core/session_store.hpp"

#include "core/json.hpp"
#include "core/languages.hpp"
#include "core/paths.hpp"
#include "core/text.hpp"
#include "strata/log.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <format>

namespace vrctt::core {

void SessionStore::start_new_session(std::string_view sessions_dir, bool persist_jsonl)
{
    persist_ = persist_jsonl;
    if (!persist_jsonl) {
        path_.clear();
        return;
    }
    (void)paths::ensure_dir(sessions_dir);
    const auto        now = std::chrono::system_clock::now();
    const std::time_t t   = std::chrono::system_clock::to_time_t(now);
    std::tm           tm{};
    localtime_s(&tm, &t);
    char name[64];
    std::snprintf(name, sizeof(name), "session_%04d-%02d-%02d_%02d-%02d-%02d.jsonl",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    path_ = paths::join(sessions_dir, name);
}

void SessionStore::append(const UtteranceRecord& rec)
{
    if (!persist_ || path_.empty()) { return; }
    Json j = Json::object();
    j.set("id", static_cast<std::int64_t>(rec.id));
    j.set("wall_ms", rec.wall_ms);
    j.set("clock", strata::log_buffer::clock_text(rec.wall_ms));
    const bool             is_out = (rec.dir == UtteranceDirection::outgoing);
    const std::string_view src    = rec.src_lang.empty()
        ? (is_out ? std::string_view{"ru"} : std::string_view{"ja"})
        : std::string_view{rec.src_lang};
    const std::string_view dst    = rec.dst_lang.empty()
        ? (is_out ? std::string_view{"ja"} : std::string_view{"ru"})
        : std::string_view{rec.dst_lang};
    j.set("dir", std::format("{}->{}", src, dst));
    j.set("source", rec.source_text);
    j.set("translation", rec.translated_text);
    if (!rec.reading_or_check.empty()) { j.set("check", rec.reading_or_check); }
    j.set("engine", rec.engine_name);
    j.set("asr_ms", rec.asr_ms);
    j.set("translate_ms", rec.translate_ms);
    j.set("osc_sent", rec.osc_sent);

    std::string line = j.dump(false);
    line.push_back('\n');

    FILE* f = nullptr;
    _wfopen_s(&f, text::widen(path_).c_str(), L"ab");
    if (f != nullptr) {
        std::fwrite(line.data(), 1, line.size(), f);
        std::fclose(f);
    }
}

std::string SessionStore::export_markdown(const std::vector<UtteranceRecord>& items) const
{
    std::string out = "# VRC-RTT Session Transcript\n\n";
    for (const auto& r : items) {
        const bool             is_out   = (r.dir == UtteranceDirection::outgoing);
        const std::string_view src_code = r.src_lang.empty()
            ? (is_out ? std::string_view{"ru"} : std::string_view{"ja"})
            : std::string_view{r.src_lang};
        const std::string_view dst_code = r.dst_lang.empty()
            ? (is_out ? std::string_view{"ja"} : std::string_view{"ru"})
            : std::string_view{r.dst_lang};
        const std::string who = std::format("{} ({} -> {})",
                                            is_out ? "You" : "VRChat",
                                            find_language(src_code).short_code,
                                            find_language(dst_code).short_code);
        out += std::format("- **[{}] {}**: {}\n  - Original: {}\n",
                           strata::log_buffer::clock_text(r.wall_ms),
                           who,
                           r.translated_text,
                           r.source_text);
        if (!r.reading_or_check.empty()) {
            out += std::format("  - Check: {}\n", r.reading_or_check);
        }
    }
    return out;
}

} // namespace vrctt::core
