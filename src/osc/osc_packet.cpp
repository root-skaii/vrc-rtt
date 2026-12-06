#include "osc/osc_packet.hpp"

#include <cstring>

namespace vrctt::osc {

namespace {

void append_padded_str(std::vector<std::uint8_t>& buf, std::string_view s)
{
    buf.insert(buf.end(), s.begin(), s.end());
    buf.push_back(0);
    while ((buf.size() & 3u) != 0) { buf.push_back(0); }
}

void append_be_i32(std::vector<std::uint8_t>& buf, std::int32_t v)
{
    const auto u = static_cast<std::uint32_t>(v);
    buf.push_back(static_cast<std::uint8_t>((u >> 24) & 0xffu));
    buf.push_back(static_cast<std::uint8_t>((u >> 16) & 0xffu));
    buf.push_back(static_cast<std::uint8_t>((u >> 8) & 0xffu));
    buf.push_back(static_cast<std::uint8_t>(u & 0xffu));
}

bool read_padded_str(std::span<const std::uint8_t> bytes, std::size_t& pos, std::string& out)
{
    std::size_t end = pos;
    while (end < bytes.size() && bytes[end] != 0) { ++end; }
    if (end >= bytes.size()) { return false; }
    out.assign(reinterpret_cast<const char*>(bytes.data() + pos), end - pos);
    pos = (end + 1 + 3u) & ~std::size_t{3};
    return pos <= bytes.size();
}

std::int32_t read_be_i32(const std::uint8_t* p) noexcept
{
    const std::uint32_t u = (static_cast<std::uint32_t>(p[0]) << 24) |
                            (static_cast<std::uint32_t>(p[1]) << 16) |
                            (static_cast<std::uint32_t>(p[2]) << 8) |
                            static_cast<std::uint32_t>(p[3]);
    return static_cast<std::int32_t>(u);
}

bool decode_single_msg(std::span<const std::uint8_t> bytes, std::vector<OscMessage>& out)
{
    std::size_t pos = 0;
    OscMessage  msg;
    if (!read_padded_str(bytes, pos, msg.address) || msg.address.empty() || msg.address.front() != '/') {
        return false;
    }
    std::string tags;
    if (!read_padded_str(bytes, pos, tags) || tags.empty() || tags.front() != ',') {
        return false;
    }

    for (std::size_t i = 1; i < tags.size(); ++i) {
        switch (tags[i]) {
        case 'T': msg.args.emplace_back(true); break;
        case 'F': msg.args.emplace_back(false); break;
        case 'i': {
            if (pos + 4 > bytes.size()) { return false; }
            msg.args.emplace_back(read_be_i32(bytes.data() + pos));
            pos += 4;
            break;
        }
        case 'f': {
            if (pos + 4 > bytes.size()) { return false; }
            const std::int32_t bits = read_be_i32(bytes.data() + pos);
            float              f    = 0.0f;
            std::memcpy(&f, &bits, 4);
            msg.args.emplace_back(f);
            pos += 4;
            break;
        }
        case 's': {
            std::string s;
            if (!read_padded_str(bytes, pos, s)) { return false; }
            msg.args.emplace_back(std::move(s));
            break;
        }
        case 'b': {
            if (pos + 4 > bytes.size()) { return false; }
            const std::uint32_t len = static_cast<std::uint32_t>(read_be_i32(bytes.data() + pos));
            pos += 4;
            const std::size_t aligned = (static_cast<std::size_t>(len) + 3u) & ~std::size_t{3};
            if (pos + aligned > bytes.size()) { return false; }
            pos += aligned;
            break;
        }
        default:
            out.push_back(std::move(msg));
            return true;
        }
    }
    out.push_back(std::move(msg));
    return true;
}

} // namespace

std::vector<std::uint8_t> encode_message(std::string_view address, std::span<const OscArg> args)
{
    std::vector<std::uint8_t> buf;
    buf.reserve(address.size() + 64);
    append_padded_str(buf, address);

    std::string tags = ",";
    for (const auto& a : args) {
        if (std::holds_alternative<bool>(a)) {
            tags.push_back(std::get<bool>(a) ? 'T' : 'F');
        } else if (std::holds_alternative<std::int32_t>(a)) {
            tags.push_back('i');
        } else if (std::holds_alternative<float>(a)) {
            tags.push_back('f');
        } else if (std::holds_alternative<std::string>(a)) {
            tags.push_back('s');
        }
    }
    append_padded_str(buf, tags);

    for (const auto& a : args) {
        if (std::holds_alternative<std::int32_t>(a)) {
            append_be_i32(buf, std::get<std::int32_t>(a));
        } else if (std::holds_alternative<float>(a)) {
            std::int32_t bits = 0;
            const float  f    = std::get<float>(a);
            std::memcpy(&bits, &f, 4);
            append_be_i32(buf, bits);
        } else if (std::holds_alternative<std::string>(a)) {
            append_padded_str(buf, std::get<std::string>(a));
        }
    }
    return buf;
}

std::vector<std::uint8_t> encode_chatbox_input(std::string_view utf8_text, bool immediate, bool play_sfx)
{
    const OscArg args[3] = {std::string{utf8_text}, immediate, play_sfx};
    return encode_message("/chatbox/input", args);
}

std::vector<std::uint8_t> encode_chatbox_typing(bool typing)
{
    const OscArg args[1] = {typing};
    return encode_message("/chatbox/typing", args);
}

bool decode_packet(std::span<const std::uint8_t> bytes, std::vector<OscMessage>& out)
{
    if (bytes.empty()) { return false; }
    if (bytes.size() >= 16 && std::memcmp(bytes.data(), "#bundle\0", 8) == 0) {
        std::size_t pos = 16; // skip "#bundle\0" + 8-byte timetag
        bool        any = false;
        while (pos + 4 <= bytes.size()) {
            const std::uint32_t sz = static_cast<std::uint32_t>(read_be_i32(bytes.data() + pos));
            pos += 4;
            if (sz == 0 || pos + sz > bytes.size()) { break; }
            if (decode_packet(bytes.subspan(pos, sz), out)) { any = true; }
            pos += sz;
        }
        return any;
    }
    return decode_single_msg(bytes, out);
}

} // namespace vrctt::osc
