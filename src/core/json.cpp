#include "core/json.hpp"

#include "core/text.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>

namespace vrctt::core {

namespace {

struct Parser {
    std::string_view s;
    std::size_t      pos{};

    void skip_ws() noexcept
    {
        while (pos < s.size() && static_cast<unsigned char>(s[pos]) <= ' ') { ++pos; }
    }

    [[nodiscard]] char peek() const noexcept { return pos < s.size() ? s[pos] : '\0'; }

    bool consume(char c) noexcept
    {
        skip_ws();
        if (pos < s.size() && s[pos] == c) {
            ++pos;
            return true;
        }
        return false;
    }

    std::optional<std::uint16_t> parse_hex4() noexcept
    {
        if (pos + 4 > s.size()) { return std::nullopt; }
        std::uint16_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s[pos++];
            v <<= 4;
            if (c >= '0' && c <= '9') { v |= static_cast<std::uint16_t>(c - '0'); }
            else if (c >= 'a' && c <= 'f') { v |= static_cast<std::uint16_t>(10 + c - 'a'); }
            else if (c >= 'A' && c <= 'F') { v |= static_cast<std::uint16_t>(10 + c - 'A'); }
            else { return std::nullopt; }
        }
        return v;
    }

    std::optional<std::string> parse_string()
    {
        if (pos >= s.size() || s[pos] != '"') { return std::nullopt; }
        ++pos;
        std::string out;
        while (pos < s.size()) {
            const char c = s[pos++];
            if (c == '"') { return out; }
            if (static_cast<unsigned char>(c) < 0x20) { return std::nullopt; }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos >= s.size()) { return std::nullopt; }
            const char esc = s[pos++];
            switch (esc) {
            case '"':  out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/':  out.push_back('/'); break;
            case 'b':  out.push_back('\b'); break;
            case 'f':  out.push_back('\f'); break;
            case 'n':  out.push_back('\n'); break;
            case 'r':  out.push_back('\r'); break;
            case 't':  out.push_back('\t'); break;
            case 'u': {
                const auto u1 = parse_hex4();
                if (!u1) { return std::nullopt; }
                char32_t cp = *u1;
                if (cp >= 0xd800 && cp <= 0xdbff && pos + 2 <= s.size() && s[pos] == '\\' && s[pos + 1] == 'u') {
                    pos += 2;
                    const auto u2 = parse_hex4();
                    if (!u2 || *u2 < 0xdc00 || *u2 > 0xdfff) { return std::nullopt; }
                    cp = 0x10000 + (((cp - 0xd800) << 10) | (*u2 - 0xdc00));
                }
                out.append(text::encode_utf8(cp));
                break;
            }
            default: return std::nullopt;
            }
        }
        return std::nullopt;
    }

    std::optional<Json> parse_value(int depth = 0)
    {
        if (depth > 128) { return std::nullopt; }
        skip_ws();
        if (pos >= s.size()) { return std::nullopt; }
        const char c = s[pos];
        if (c == '"') {
            auto str = parse_string();
            if (!str) { return std::nullopt; }
            return Json{std::move(*str)};
        }
        if (c == '{') {
            ++pos;
            JsonObject obj;
            skip_ws();
            if (peek() == '}') {
                ++pos;
                return Json{std::move(obj)};
            }
            for (;;) {
                skip_ws();
                auto key = parse_string();
                if (!key || !consume(':')) { return std::nullopt; }
                auto val = parse_value(depth + 1);
                if (!val) { return std::nullopt; }
                obj.emplace_back(std::move(*key), std::move(*val));
                skip_ws();
                if (peek() == '}') {
                    ++pos;
                    return Json{std::move(obj)};
                }
                if (!consume(',')) { return std::nullopt; }
            }
        }
        if (c == '[') {
            ++pos;
            JsonArray arr;
            skip_ws();
            if (peek() == ']') {
                ++pos;
                return Json{std::move(arr)};
            }
            for (;;) {
                auto val = parse_value(depth + 1);
                if (!val) { return std::nullopt; }
                arr.push_back(std::move(*val));
                skip_ws();
                if (peek() == ']') {
                    ++pos;
                    return Json{std::move(arr)};
                }
                if (!consume(',')) { return std::nullopt; }
            }
        }
        if (s.substr(pos).starts_with("true")) {
            pos += 4;
            return Json{true};
        }
        if (s.substr(pos).starts_with("false")) {
            pos += 5;
            return Json{false};
        }
        if (s.substr(pos).starts_with("null")) {
            pos += 4;
            return Json{nullptr};
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            const char* begin = s.data() + pos;
            const char* end   = s.data() + s.size();
            double      v     = 0.0;
            auto [ptr, ec]    = std::from_chars(begin, end, v);
            if (ec != std::errc{} || ptr == begin || !std::isfinite(v)) { return std::nullopt; }
            pos = static_cast<std::size_t>(ptr - s.data());
            return Json{v};
        }
        return std::nullopt;
    }
};

void escape_string(std::string_view sv, std::string& out)
{
    out.push_back('"');
    const std::size_t n = sv.size();
    std::size_t       i = 0;
    auto is_cont = [&](std::size_t idx) -> bool {
        return idx < n && (static_cast<unsigned char>(sv[idx]) & 0xc0u) == 0x80u;
    };
    while (i < n) {
        const auto c = static_cast<unsigned char>(sv[i]);
        if (c >= 0x80u) {
            if (c >= 0xC2u && c <= 0xDFu && is_cont(i + 1)) {
                out.append(sv.substr(i, 2));
                i += 2;
                continue;
            }
            if (c >= 0xE0u && c <= 0xEFu && is_cont(i + 1) && is_cont(i + 2)) {
                const auto b1 = static_cast<unsigned char>(sv[i + 1]);
                if (!(c == 0xE0u && b1 < 0xA0u) && !(c == 0xEDu && b1 > 0x9Fu)) {
                    out.append(sv.substr(i, 3));
                    i += 3;
                    continue;
                }
            }
            if (c >= 0xF0u && c <= 0xF4u && is_cont(i + 1) && is_cont(i + 2) && is_cont(i + 3)) {
                const auto b1 = static_cast<unsigned char>(sv[i + 1]);
                if (!(c == 0xF0u && b1 < 0x90u) && !(c == 0xF4u && b1 > 0x8Fu)) {
                    out.append(sv.substr(i, 4));
                    i += 4;
                    continue;
                }
            }
            // Drop malformed/truncated UTF-8 byte so downstream JSON parsers (llama-server nlohmann::json) never fail with 400 parse_error.
            ++i;
            continue;
        }
        switch (c) {
        case '"':  out.append("\\\""); break;
        case '\\': out.append("\\\\"); break;
        case '\b': out.append("\\b"); break;
        case '\f': out.append("\\f"); break;
        case '\n': out.append("\\n"); break;
        case '\r': out.append("\\r"); break;
        case '\t': out.append("\\t"); break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out.append(buf);
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
        ++i;
    }
    out.push_back('"');
}

void dump_impl(const Json& j, std::string& out, bool pretty, int indent)
{
    auto pad = [&](int lvl) {
        if (pretty) { out.append(static_cast<std::size_t>(lvl * 2), ' '); }
    };
    switch (j.kind()) {
    case Json::Kind::null: out.append("null"); break;
    case Json::Kind::boolean: out.append(j.as_bool() ? "true" : "false"); break;
    case Json::Kind::number: {
        const double d = j.as_number();
        if (!std::isfinite(d)) {
            out.append("null");
            break;
        }
        if (d == std::trunc(d) && d >= -9e15 && d <= 9e15) {
            char buf[32];
            auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), static_cast<std::int64_t>(d));
            out.append(buf, p);
        } else {
            char buf[48];
            auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), d);
            out.append(buf, p);
        }
        break;
    }
    case Json::Kind::string: escape_string(j.as_string(), out); break;
    case Json::Kind::array: {
        const auto* a = j.as_array();
        if (a->empty()) {
            out.append("[]");
            break;
        }
        out.push_back('[');
        for (std::size_t i = 0; i < a->size(); ++i) {
            if (i > 0) { out.push_back(','); }
            if (pretty) {
                out.push_back('\n');
                pad(indent + 1);
            }
            dump_impl((*a)[i], out, pretty, indent + 1);
        }
        if (pretty) {
            out.push_back('\n');
            pad(indent);
        }
        out.push_back(']');
        break;
    }
    case Json::Kind::object: {
        const auto* o = j.as_object();
        if (o->empty()) {
            out.append("{}");
            break;
        }
        out.push_back('{');
        for (std::size_t i = 0; i < o->size(); ++i) {
            if (i > 0) { out.push_back(','); }
            if (pretty) {
                out.push_back('\n');
                pad(indent + 1);
            }
            escape_string((*o)[i].first, out);
            out.append(pretty ? ": " : ":");
            dump_impl((*o)[i].second, out, pretty, indent + 1);
        }
        if (pretty) {
            out.push_back('\n');
            pad(indent);
        }
        out.push_back('}');
        break;
    }
    }
}

} // namespace

bool Json::as_bool(bool def) const noexcept
{
    return std::holds_alternative<bool>(data) ? std::get<bool>(data) : def;
}

double Json::as_number(double def) const noexcept
{
    return std::holds_alternative<double>(data) ? std::get<double>(data) : def;
}

std::int64_t Json::as_int(std::int64_t def) const noexcept
{
    return std::holds_alternative<double>(data) ? static_cast<std::int64_t>(std::llround(std::get<double>(data))) : def;
}

std::string_view Json::as_string(std::string_view def) const noexcept
{
    return std::holds_alternative<std::string>(data) ? std::string_view{std::get<std::string>(data)} : def;
}

const JsonArray* Json::as_array() const noexcept { return std::get_if<JsonArray>(&data); }
JsonArray*       Json::as_array() noexcept { return std::get_if<JsonArray>(&data); }
const JsonObject* Json::as_object() const noexcept { return std::get_if<JsonObject>(&data); }
JsonObject*       Json::as_object() noexcept { return std::get_if<JsonObject>(&data); }

const Json* Json::find(std::string_view key) const noexcept
{
    const auto* o = as_object();
    if (o == nullptr) { return nullptr; }
    for (const auto& [k, v] : *o) {
        if (k == key) { return &v; }
    }
    return nullptr;
}

Json* Json::find(std::string_view key) noexcept
{
    auto* o = as_object();
    if (o == nullptr) { return nullptr; }
    for (auto& [k, v] : *o) {
        if (k == key) { return &v; }
    }
    return nullptr;
}

void Json::set(std::string key, Json val)
{
    if (!is_object()) { data = JsonObject{}; }
    auto* o = as_object();
    for (auto& [k, v] : *o) {
        if (k == key) {
            v = std::move(val);
            return;
        }
    }
    o->emplace_back(std::move(key), std::move(val));
}

void Json::push(Json val)
{
    if (!is_array()) { data = JsonArray{}; }
    as_array()->push_back(std::move(val));
}

std::string Json::dump(bool pretty, int indent) const
{
    std::string out;
    dump_impl(*this, out, pretty, indent);
    return out;
}

std::optional<Json> Json::parse(std::string_view text)
{
    Parser p{text, 0};
    auto   v = p.parse_value();
    if (!v) { return std::nullopt; }
    p.skip_ws();
    if (p.pos != text.size()) { return std::nullopt; }
    return v;
}

std::optional<Json> Json::parse_resilient(std::string_view raw)
{
    std::string cleaned{raw};
    // Strip <think>...</think> blocks
    for (;;) {
        const auto a = cleaned.find("<think>");
        if (a == std::string::npos) { break; }
        const auto b = cleaned.find("</think>", a);
        if (b == std::string::npos) {
            cleaned.erase(a);
            break;
        }
        cleaned.erase(a, (b + 8) - a);
    }
    // Strip markdown code fences
    for (std::string_view fence : {"```json", "```JSON", "```"}) {
        for (;;) {
            const auto pos = cleaned.find(fence);
            if (pos == std::string::npos) { break; }
            cleaned.erase(pos, fence.size());
        }
    }
    if (auto j = parse(cleaned)) { return j; }
    const auto start = cleaned.find('{');
    const auto end   = cleaned.rfind('}');
    if (start != std::string::npos && end != std::string::npos && end > start) {
        return parse(std::string_view{cleaned}.substr(start, end - start + 1));
    }
    return std::nullopt;
}

} // namespace vrctt::core
