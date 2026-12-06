#include "ui/painter.hpp"

#include <algorithm>
#include <cmath>

namespace vrctt::ui {

using namespace strata;

std::string_view glyph_utf8(char32_t cp, char (&buf)[5]) noexcept
{
    std::size_t n = 0;
    if (cp < 0x80) {
        buf[n++] = static_cast<char>(cp);
    } else if (cp < 0x800) {
        buf[n++] = static_cast<char>(0xc0u | (cp >> 6));
        buf[n++] = static_cast<char>(0x80u | (cp & 0x3fu));
    } else if (cp < 0x10000) {
        buf[n++] = static_cast<char>(0xe0u | (cp >> 12));
        buf[n++] = static_cast<char>(0x80u | ((cp >> 6) & 0x3fu));
        buf[n++] = static_cast<char>(0x80u | (cp & 0x3fu));
    } else {
        buf[n++] = static_cast<char>(0xf0u | (cp >> 18));
        buf[n++] = static_cast<char>(0x80u | ((cp >> 12) & 0x3fu));
        buf[n++] = static_cast<char>(0x80u | ((cp >> 6) & 0x3fu));
        buf[n++] = static_cast<char>(0x80u | (cp & 0x3fu));
    }
    buf[n] = '\0';
    return {buf, n};
}

float Painter::text_left(const rect& r, std::string_view s, color c, font_id f, float pad) const
{
    const vec2  cap = ui_.font().cap_bounds(f);
    const float y   = (cap.y > cap.x)
        ? std::round(r.center().y - (cap.x + cap.y) * 0.5f)
        : std::round(r.min.y + (r.height() - line_height(f)) * 0.5f);
    return ui_.label_clipped({r.min.x + pad, y}, std::max(0.0f, r.width() - pad), c, s, f);
}

float Painter::text_right(const rect& r, std::string_view s, color c, font_id f, float pad) const
{
    const vec2  sz  = measure(f, s);
    const float w   = std::min(sz.x, std::max(0.0f, r.width() - pad));
    const vec2  cap = ui_.font().cap_bounds(f);
    const float y   = (cap.y > cap.x)
        ? std::round(r.center().y - (cap.x + cap.y) * 0.5f)
        : std::round(r.min.y + (r.height() - line_height(f)) * 0.5f);
    return ui_.label_clipped({r.max.x - pad - w, y}, w, c, s, f);
}

void Painter::text_center(const rect& r, std::string_view s, color c, font_id f) const
{
    const vec2  sz  = measure(f, s);
    const float w   = std::min(sz.x, r.width());
    const vec2  cap = ui_.font().cap_bounds(f);
    const float y   = (cap.y > cap.x)
        ? std::round(r.center().y - (cap.x + cap.y) * 0.5f)
        : std::round(r.min.y + (r.height() - line_height(f)) * 0.5f);
    (void)ui_.label_clipped({std::round(r.center().x - w * 0.5f), y}, w, c, s, f);
}

void Painter::glyph_center(const rect& r, char32_t g, color c, font_id f) const
{
    char                   buf[5];
    const std::string_view s  = glyph_utf8(g, buf);
    const vec2             sz = measure(f, s);
    dl().text({std::round(r.center().x - sz.x * 0.5f), std::round(r.center().y - line_height(f) * 0.5f)}, c, s, f);
}

} // namespace vrctt::ui
