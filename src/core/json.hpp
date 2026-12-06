#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace vrctt::core {

struct Json;
using JsonArray  = std::vector<Json>;
using JsonObject = std::vector<std::pair<std::string, Json>>;

struct Json {
    enum class Kind : std::uint8_t { null, boolean, number, string, array, object };

    std::variant<std::nullptr_t, bool, double, std::string, JsonArray, JsonObject> data{nullptr};

    Json() noexcept = default;
    Json(std::nullptr_t) noexcept : data{nullptr} {}
    Json(bool b) noexcept : data{b} {}
    Json(int i) noexcept : data{static_cast<double>(i)} {}
    Json(std::int64_t i) noexcept : data{static_cast<double>(i)} {}
    Json(double d) noexcept : data{d} {}
    Json(const char* s) : data{std::string{s ? s : ""}} {}
    Json(std::string s) noexcept : data{std::move(s)} {}
    Json(std::string_view s) : data{std::string{s}} {}
    Json(JsonArray a) noexcept : data{std::move(a)} {}
    Json(JsonObject o) noexcept : data{std::move(o)} {}

    [[nodiscard]] static Json array() { return Json{JsonArray{}}; }
    [[nodiscard]] static Json object() { return Json{JsonObject{}}; }

    [[nodiscard]] Kind kind() const noexcept { return static_cast<Kind>(data.index()); }
    [[nodiscard]] bool is_null() const noexcept { return kind() == Kind::null; }
    [[nodiscard]] bool is_bool() const noexcept { return kind() == Kind::boolean; }
    [[nodiscard]] bool is_number() const noexcept { return kind() == Kind::number; }
    [[nodiscard]] bool is_string() const noexcept { return kind() == Kind::string; }
    [[nodiscard]] bool is_array() const noexcept { return kind() == Kind::array; }
    [[nodiscard]] bool is_object() const noexcept { return kind() == Kind::object; }

    [[nodiscard]] bool             as_bool(bool def = false) const noexcept;
    [[nodiscard]] double           as_number(double def = 0.0) const noexcept;
    [[nodiscard]] std::int64_t     as_int(std::int64_t def = 0) const noexcept;
    [[nodiscard]] std::string_view as_string(std::string_view def = {}) const noexcept;
    [[nodiscard]] const JsonArray* as_array() const noexcept;
    [[nodiscard]] JsonArray*       as_array() noexcept;
    [[nodiscard]] const JsonObject* as_object() const noexcept;
    [[nodiscard]] JsonObject*       as_object() noexcept;

    [[nodiscard]] const Json* find(std::string_view key) const noexcept;
    [[nodiscard]] Json*       find(std::string_view key) noexcept;
    void                      set(std::string key, Json val);
    void                      push(Json val);

    [[nodiscard]] std::string dump(bool pretty = false, int indent = 0) const;

    [[nodiscard]] static std::optional<Json> parse(std::string_view text);
    // Strips <think>...</think> and markdown ```json fences, then extracts outer {...}.
    [[nodiscard]] static std::optional<Json> parse_resilient(std::string_view raw);
};

} // namespace vrctt::core
