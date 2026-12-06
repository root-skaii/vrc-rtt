#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace vrctt::osc {

using OscArg = std::variant<bool, std::int32_t, float, std::string>;

struct OscMessage {
    std::string         address;
    std::vector<OscArg> args;
};

[[nodiscard]] std::vector<std::uint8_t> encode_chatbox_input(std::string_view utf8_text, bool immediate, bool play_sfx);
[[nodiscard]] std::vector<std::uint8_t> encode_chatbox_typing(bool typing);
[[nodiscard]] std::vector<std::uint8_t> encode_message(std::string_view address, std::span<const OscArg> args);

// Decodes one OSC message or bundle into `out` (returns false if malformed).
bool decode_packet(std::span<const std::uint8_t> bytes, std::vector<OscMessage>& out);

} // namespace vrctt::osc
