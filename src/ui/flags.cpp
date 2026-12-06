#include "ui/flags.hpp"

#include "core/languages.hpp"
#include "strata/texture.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

namespace vrctt::ui {

namespace {

using strata::u8;
using strata::u32;

constexpr u32 k_flag_w = 64;
constexpr u32 k_flag_h = 44;
constexpr u32 k_pad    = 2; // edge-extruded gutter per side so mipmaps never bleed between cells
constexpr u32 k_cell_w = k_flag_w + k_pad * 2;
constexpr u32 k_cell_h = k_flag_h + k_pad * 2;
constexpr u32 k_cols   = 6;
constexpr u32 k_rows   = 5; // 30 slots
constexpr float k_pi   = std::numbers::pi_v<float>;

struct RGB {
    float r, g, b;
};

constexpr RGB hex(std::uint32_t c) noexcept
{
    return {
        static_cast<float>((c >> 16) & 0xffu) / 255.0f,
        static_cast<float>((c >> 8) & 0xffu) / 255.0f,
        static_cast<float>(c & 0xffu) / 255.0f,
    };
}

// Crisp authentic flag colors (gently calibrated for dark UI legibility)
constexpr RGB k_white   = hex(0xf6f7fa);
constexpr RGB k_black   = hex(0x14161c);
constexpr RGB k_blue    = hex(0x0052b4);
constexpr RGB k_sky     = hex(0x005bbb);
constexpr RGB k_yellow  = hex(0xffd500);
constexpr RGB k_dkgreen = hex(0x006c35);
constexpr RGB k_saffron = hex(0xff9933);
constexpr RGB k_indgrn  = hex(0x138808);

[[nodiscard]] bool in_star5(float x, float y, float cx, float cy, float R, float rot = -k_pi * 0.5f) noexcept
{
    const float dx = x - cx;
    const float dy = y - cy;
    const float r  = std::hypot(dx, dy);
    if (r > R) { return false; }
    const float r_in = R * 0.38196601f; // sin(18 deg) / sin(54 deg)
    if (r <= r_in) { return true; }
    float a = std::atan2(dy, dx) - rot;
    // Wrap into [0, 2*pi/5)
    constexpr float sector = 2.0f * k_pi / 5.0f;
    a = std::fmod(a, sector);
    if (a < 0.0f) { a += sector; }
    if (a > sector * 0.5f) { a = sector - a; }
    // Ray from center at angle a intersects edge from (R, 0) to (r_in*cos(36), r_in*sin(36))
    constexpr float half_sec = k_pi / 5.0f;
    const float x1 = R, y1 = 0.0f;
    const float x2 = r_in * std::cos(half_sec), y2 = r_in * std::sin(half_sec);
    const float ex = x2 - x1, ey = y2 - y1;
    const float px = r * std::cos(a) - x1, py = r * std::sin(a) - y1;
    // Cross product >= 0 means inside (winding from (R,0) to inner vertex)
    return (ex * py - ey * px) >= 0.0f;
}

[[nodiscard]] bool in_triangle(float px, float py,
                               float ax, float ay,
                               float bx, float by,
                               float cx, float cy) noexcept
{
    const auto cross = [](float x1, float y1, float x2, float y2, float x3, float y3) {
        return (x1 - x3) * (y2 - y3) - (x2 - x3) * (y1 - y3);
    };
    const float d1 = cross(px, py, ax, ay, bx, by);
    const float d2 = cross(px, py, bx, by, cx, cy);
    const float d3 = cross(px, py, cx, cy, ax, ay);
    const bool  has_neg = (d1 < 0.0f) || (d2 < 0.0f) || (d3 < 0.0f);
    const bool  has_pos = (d1 > 0.0f) || (d2 > 0.0f) || (d3 > 0.0f);
    return !(has_neg && has_pos);
}

// Evaluates flag color in aspect-preserving coordinates: x in [0, 1.5], y in [0, 1.0].
[[nodiscard]] RGB sample_flag(std::string_view code, float x, float y) noexcept
{
    const float u = x / 1.5f; // [0, 1]
    const float v = y;        // [0, 1]

    if (code == "ru") {
        if (v < 1.0f / 3.0f) { return k_white; }
        if (v < 2.0f / 3.0f) { return hex(0x0039a6); }
        return hex(0xd52b1e);
    }
    if (code == "ja") {
        return (std::hypot(x - 0.75f, y - 0.5f) <= 0.30f) ? hex(0xbc002d) : k_white;
    }
    if (code == "en") {
        // United States: 13 stripes + navy canton + clean 5-4-5-4-5 star field
        if (u < 0.42f && v < 7.0f / 13.0f) {
            // 5 rows of stars (alternating 5 and 4) for crisp legibility at icon sizes
            const float cu = u / 0.42f;
            const float cv = v / (7.0f / 13.0f);
            for (int row = 0; row < 5; ++row) {
                const bool  even = (row % 2 == 0);
                const int   cols = even ? 5 : 4;
                const float sy   = (static_cast<float>(row) + 0.5f) / 5.0f;
                for (int col = 0; col < cols; ++col) {
                    const float sx = even ? (static_cast<float>(col) + 0.5f) / 5.0f
                                          : (static_cast<float>(col) + 1.0f) / 5.0f;
                    if (in_star5(cu * 0.42f * 1.5f, cv * (7.0f / 13.0f),
                                 sx * 0.42f * 1.5f, sy * (7.0f / 13.0f), 0.036f)) {
                        return k_white;
                    }
                }
            }
            return hex(0x3c3b6e);
        }
        const int stripe = static_cast<int>(v * 13.0f);
        return (stripe % 2 == 0) ? hex(0xb22234) : k_white;
    }
    if (code == "ko") {
        // South Korea: Taegeuk + 4 trigrams
        const float cx = 0.75f, cy = 0.5f;
        const float dx = x - cx, dy = y - cy;
        const float r  = std::hypot(dx, dy);
        constexpr float R = 0.24f;
        const float ang   = std::atan2(1.0f, 1.5f); // diagonal angle (~33.69 deg)
        const float ca = std::cos(ang), sa = std::sin(ang);
        if (r <= R) {
            // Rotate into Taegeuk axis
            const float rx = dx * ca + dy * sa;
            const float ry = -dx * sa + dy * ca;
            const bool  in_red_lobe  = std::hypot(rx + R * 0.5f, ry) <= R * 0.5f;
            const bool  in_blue_lobe = std::hypot(rx - R * 0.5f, ry) <= R * 0.5f;
            if (in_red_lobe)  { return hex(0xcd2e3a); }
            if (in_blue_lobe) { return hex(0x0047a0); }
            return (ry < 0.0f) ? hex(0xcd2e3a) : hex(0x0047a0);
        }
        // 4 trigrams at corners
        auto draw_trigram = [&](float sx, float sy, bool b0, bool b1, bool b2) -> bool {
            // Axis pointing from center toward corner (sx, sy)
            const float ax = sx * ca, ay = sy * sa;
            const float px = -ay, py = ax; // perpendicular along bars
            const float dist = dx * ax + dy * ay;
            const float perp = dx * px + dy * py;
            if (std::abs(perp) > 0.145f) { return false; }
            for (int k = 0; k < 3; ++k) {
                const float bar_c = 0.365f + static_cast<float>(k) * 0.058f;
                if (std::abs(dist - bar_c) <= 0.019f) {
                    const bool broken = (k == 0 ? b0 : (k == 1 ? b1 : b2));
                    if (!broken || std::abs(perp) > 0.020f) { return true; }
                }
            }
            return false;
        };
        if (draw_trigram(-1.0f, -1.0f, false, false, false)) { return k_black; } // Geon (TL)
        if (draw_trigram( 1.0f,  1.0f, true,  true,  true )) { return k_black; } // Gon  (BR)
        if (draw_trigram( 1.0f, -1.0f, true,  false, true )) { return k_black; } // Gam  (TR)
        if (draw_trigram(-1.0f,  1.0f, false, true,  false)) { return k_black; } // Ri   (BL)
        return k_white;
    }
    if (code == "zh") {
        // China: red field + 1 large star + 4 small stars
        if (in_star5(x, y, 0.25f, 0.25f, 0.135f)) { return k_yellow; }
        constexpr float sx[4] = {0.48f, 0.57f, 0.57f, 0.48f};
        constexpr float sy[4] = {0.11f, 0.21f, 0.35f, 0.45f};
        for (int i = 0; i < 4; ++i) {
            const float rot = std::atan2(0.25f - sy[i], 0.25f - sx[i]);
            if (in_star5(x, y, sx[i], sy[i], 0.048f, rot)) { return k_yellow; }
        }
        return hex(0xde2910);
    }
    if (code == "zh-tw") {
        // Taiwan: crimson field + navy canton + 12-ray white sun
        if (x < 0.75f && y < 0.50f) {
            const float dx = x - 0.375f, dy = y - 0.25f;
            const float r  = std::hypot(dx, dy);
            if (r <= 0.088f) { return k_white; }
            if (r <= 0.106f) { return hex(0x000095); }
            if (r <= 0.190f) {
                float a = std::atan2(dy, dx);
                constexpr float sec = 2.0f * k_pi / 12.0f;
                a = std::fmod(a + k_pi, sec);
                const float d = std::abs(a - sec * 0.5f) / (sec * 0.5f); // 0 at tip, 1 at valley
                const float edge_r = 0.190f * (1.0f - d) + 0.106f * d;
                if (r <= edge_r) { return k_white; }
            }
            return hex(0x000095);
        }
        return hex(0xfe0000);
    }
    if (code == "de") {
        if (v < 1.0f / 3.0f) { return k_black; }
        if (v < 2.0f / 3.0f) { return hex(0xdd0000); }
        return hex(0xffce00);
    }
    if (code == "fr") {
        if (u < 1.0f / 3.0f) { return hex(0x002395); }
        if (u < 2.0f / 3.0f) { return k_white; }
        return hex(0xed2939);
    }
    if (code == "es") {
        if (v < 0.25f || v > 0.75f) { return hex(0xaa151b); }
        // Simplified crisp coat of arms emblem at (0.46, 0.50)
        const float dx = (x - 0.45f) / 0.11f;
        const float dy = (y - 0.51f) / 0.14f;
        if (dx * dx + dy * dy <= 0.85f && dy > -0.75f) {
            if (std::abs(dx) < 0.22f && dy > -0.2f && dy < 0.3f) { return hex(0x0039a6); }
            return (dx * dy > 0.0f) ? hex(0xaa151b) : hex(0xe8a825);
        }
        if (std::abs(x - 0.45f) < 0.09f && y > 0.34f && y < 0.40f) { return hex(0xaa151b); }
        return hex(0xf1bf00);
    }
    if (code == "pt") {
        // Brazil: emerald green + gold rhombus + blue globe + white curved band
        const float dx = x - 0.75f, dy = y - 0.50f;
        const float r  = std::hypot(dx, dy);
        if (r <= 0.245f) {
            // Curved equatorial white band
            const float band_y = 0.08f * (dx / 0.245f) + 0.05f * (dx * dx) / (0.245f * 0.245f) - 0.01f;
            if (std::abs(dy - band_y) < 0.032f) { return k_white; }
            return hex(0x002776);
        }
        if (std::abs(dx) / 0.58f + std::abs(dy) / 0.38f <= 1.0f) { return hex(0xffdf00); }
        return hex(0x009c3b);
    }
    if (code == "it") {
        if (u < 1.0f / 3.0f) { return hex(0x009246); }
        if (u < 2.0f / 3.0f) { return k_white; }
        return hex(0xce2b37);
    }
    if (code == "pl") {
        return (v < 0.5f) ? k_white : hex(0xdc143c);
    }
    if (code == "uk") {
        return (v < 0.5f) ? k_sky : k_yellow;
    }
    if (code == "tr") {
        // Turkey: crimson + crescent + rotated 5-point star
        const float d_out = std::hypot(x - 0.56f, y - 0.50f);
        const float d_in  = std::hypot(x - 0.625f, y - 0.50f);
        if (d_out <= 0.245f && d_in > 0.195f) { return k_white; }
        if (in_star5(x, y, 0.875f, 0.50f, 0.115f, k_pi)) { return k_white; }
        return hex(0xe30a17);
    }
    if (code == "vi") {
        return in_star5(x, y, 0.75f, 0.50f, 0.28f) ? k_yellow : hex(0xda251d);
    }
    if (code == "th") {
        if (v < 1.0f / 6.0f || v >= 5.0f / 6.0f) { return hex(0xa51931); }
        if (v < 2.0f / 6.0f || v >= 4.0f / 6.0f) { return k_white; }
        return hex(0x2d2a4a);
    }
    if (code == "id") {
        return (v < 0.5f) ? hex(0xce1126) : k_white;
    }
    if (code == "tl") {
        // Philippines: hoist white triangle + sun + 3 stars + blue/red halves
        if (in_triangle(x, y, 0.0f, 0.0f, 0.68f, 0.50f, 0.0f, 1.0f)) {
            const float dx = x - 0.23f, dy = y - 0.50f;
            const float r  = std::hypot(dx, dy);
            if (r <= 0.095f) { return hex(0xfcd116); }
            if (r <= 0.175f) {
                float a = std::fmod(std::atan2(dy, dx) + k_pi, k_pi * 0.25f);
                if (std::abs(a - k_pi * 0.125f) < 0.14f) { return hex(0xfcd116); }
            }
            if (in_star5(x, y, 0.09f, 0.17f, 0.052f) ||
                in_star5(x, y, 0.09f, 0.83f, 0.052f) ||
                in_star5(x, y, 0.52f, 0.50f, 0.052f)) {
                return hex(0xfcd116);
            }
            return k_white;
        }
        return (v < 0.5f) ? hex(0x0038a8) : hex(0xce1126);
    }
    if (code == "nl") {
        if (v < 1.0f / 3.0f) { return hex(0xae1c28); }
        if (v < 2.0f / 3.0f) { return k_white; }
        return hex(0x21468b);
    }
    if (code == "sv") {
        const bool cross = (x >= 0.45f && x <= 0.65f) || (y >= 0.40f && y <= 0.60f);
        return cross ? hex(0xfecc02) : hex(0x006aa7);
    }
    if (code == "fi") {
        const bool cross = (x >= 0.42f && x <= 0.68f) || (y >= 0.37f && y <= 0.63f);
        return cross ? hex(0x003580) : k_white;
    }
    if (code == "no") {
        const bool inner = (x >= 0.47f && x <= 0.61f) || (y >= 0.43f && y <= 0.57f);
        if (inner) { return hex(0x00205b); }
        const bool outer = (x >= 0.41f && x <= 0.67f) || (y >= 0.37f && y <= 0.63f);
        if (outer) { return k_white; }
        return hex(0xba0c2f);
    }
    if (code == "da") {
        const bool cross = (x >= 0.46f && x <= 0.61f) || (y >= 0.425f && y <= 0.575f);
        return cross ? k_white : hex(0xc8102e);
    }
    if (code == "cs") {
        if (in_triangle(x, y, 0.0f, 0.0f, 0.72f, 0.50f, 0.0f, 1.0f)) { return hex(0x11457e); }
        return (v < 0.5f) ? k_white : hex(0xd7141a);
    }
    if (code == "hu") {
        if (v < 1.0f / 3.0f) { return hex(0xcd2a3e); }
        if (v < 2.0f / 3.0f) { return k_white; }
        return hex(0x436f4d);
    }
    if (code == "ro") {
        if (u < 1.0f / 3.0f) { return hex(0x002b7f); }
        if (u < 2.0f / 3.0f) { return hex(0xfcd116); }
        return hex(0xce1126);
    }
    if (code == "el") {
        // Greece: 9 stripes + blue canton with crisp white cross
        constexpr float sh = 1.0f / 9.0f;
        if (x < sh * 5.0f && y < sh * 5.0f) {
            const bool cross = (x >= sh * 2.0f && x <= sh * 3.0f) || (y >= sh * 2.0f && y <= sh * 3.0f);
            return cross ? k_white : hex(0x0d5eaf);
        }
        const int stripe = static_cast<int>(y / sh);
        return (stripe % 2 == 0) ? hex(0x0d5eaf) : k_white;
    }
    if (code == "ar") {
        // Saudi Arabia: emerald green + stylized calligraphy band + horizontal sword
        if (x > 0.30f && x < 1.20f && y > 0.66f && y < 0.72f) { return k_white; } // sword blade
        if (x > 1.14f && x < 1.21f && y > 0.62f && y < 0.76f) { return k_white; } // sword hilt
        if (x > 0.28f && x < 1.22f && y > 0.30f && y < 0.54f) {
            const float wave = 0.42f + 0.045f * std::sin((x - 0.28f) * 26.0f);
            if (std::abs(y - wave) < 0.036f ||
                (std::fmod(x * 10.0f, 1.0f) < 0.22f && y > 0.32f && y < 0.50f)) {
                return k_white;
            }
        }
        return k_dkgreen;
    }
    if (code == "hi") {
        // India: saffron / white / green + Ashoka Chakra
        if (v < 1.0f / 3.0f) { return k_saffron; }
        if (v > 2.0f / 3.0f) { return k_indgrn; }
        const float dx = x - 0.75f, dy = y - 0.50f;
        const float r  = std::hypot(dx, dy);
        if (r <= 0.138f && r >= 0.110f) { return hex(0x000080); }
        if (r <= 0.032f) { return hex(0x000080); }
        if (r < 0.110f) {
            float a = std::fmod(std::atan2(dy, dx) + k_pi, k_pi / 6.0f);
            if (std::abs(a - k_pi / 12.0f) < 0.08f) { return hex(0x000080); }
        }
        return k_white;
    }
    if (code == "he") {
        // Israel: white + 2 blue stripes + hollow 6-point Star of David
        if ((v >= 0.10f && v <= 0.23f) || (v >= 0.77f && v <= 0.90f)) { return hex(0x0038b8); }
        constexpr float R = 0.21f;
        constexpr float t = 0.74f; // inner cutout ratio
        auto tri_up = [&](float rad) {
            const float w = rad * 0.8660254f;
            return in_triangle(x, y, 0.75f, 0.50f - rad, 0.75f - w, 0.50f + rad * 0.5f, 0.75f + w, 0.50f + rad * 0.5f);
        };
        auto tri_dn = [&](float rad) {
            const float w = rad * 0.8660254f;
            return in_triangle(x, y, 0.75f, 0.50f + rad, 0.75f - w, 0.50f - rad * 0.5f, 0.75f + w, 0.50f - rad * 0.5f);
        };
        const bool ring_up = tri_up(R) && !tri_up(R * t);
        const bool ring_dn = tri_dn(R) && !tri_dn(R * t);
        if (ring_up || ring_dn) { return hex(0x0038b8); }
        return k_white;
    }

    return k_blue;
}

[[nodiscard]] u8 to_u8(float f) noexcept
{
    return static_cast<u8>(std::clamp(std::lround(f * 255.0f), 0l, 255l));
}

} // namespace

bool FlagAtlas::upload(strata::d3d11_renderer& renderer)
{
    reset(&renderer);

    const auto langs = core::supported_languages();
    atlas_w_         = k_cols * k_cell_w;
    atlas_h_         = k_rows * k_cell_h;
    std::vector<u8> pixels(static_cast<std::size_t>(atlas_w_) * atlas_h_ * 4u, 0u);

    const std::size_t count = std::min<std::size_t>(langs.size(), k_cols * k_rows);
    for (std::size_t idx = 0; idx < count; ++idx) {
        const u32              col  = static_cast<u32>(idx % k_cols);
        const u32              row  = static_cast<u32>(idx / k_cols);
        const u32              ox   = col * k_cell_w;
        const u32              oy   = row * k_cell_h;
        const std::string_view code = langs[idx].code;

        for (u32 py = 0; py < k_cell_h; ++py) {
            // Clamp gutter pixels to edge of flag so bilinear & mipmaps never bleed
            const int fy = std::clamp(static_cast<int>(py) - static_cast<int>(k_pad), 0, static_cast<int>(k_flag_h) - 1);
            for (u32 px = 0; px < k_cell_w; ++px) {
                const int fx = std::clamp(static_cast<int>(px) - static_cast<int>(k_pad), 0, static_cast<int>(k_flag_w) - 1);

                // 4x4 stratified supersampling per pixel
                float sr = 0.0f, sg = 0.0f, sb = 0.0f;
                for (int sy = 0; sy < 4; ++sy) {
                    const float y = (static_cast<float>(fy) + (static_cast<float>(sy) + 0.5f) * 0.25f) / static_cast<float>(k_flag_h);
                    for (int sx = 0; sx < 4; ++sx) {
                        const float x = 1.5f * (static_cast<float>(fx) + (static_cast<float>(sx) + 0.5f) * 0.25f) / static_cast<float>(k_flag_w);
                        const RGB c = sample_flag(code, x, y);
                        sr += c.r;
                        sg += c.g;
                        sb += c.b;
                    }
                }
                const std::size_t dst_i = (static_cast<std::size_t>(oy + py) * atlas_w_ + (ox + px)) * 4u;
                pixels[dst_i + 0]       = to_u8(sr * (1.0f / 16.0f));
                pixels[dst_i + 1]       = to_u8(sg * (1.0f / 16.0f));
                pixels[dst_i + 2]       = to_u8(sb * (1.0f / 16.0f));
                pixels[dst_i + 3]       = 255u;
            }
        }
    }

    strata::texture_desc desc{};
    desc.width      = atlas_w_;
    desc.height     = atlas_h_;
    desc.format     = strata::texture_format::rgba8;
    desc.mip_levels = 0; // full mipmap chain for razor-sharp downscaling at any DPI
    desc.updatable  = false;

    tex_ = renderer.create_texture(desc, pixels);
    return tex_ != 0;
}

void FlagAtlas::reset(strata::d3d11_renderer* renderer) noexcept
{
    if (tex_ != 0 && renderer != nullptr && renderer->valid()) {
        renderer->destroy_texture(tex_);
    }
    tex_ = 0;
}

void FlagAtlas::draw(strata::draw_list& dl, const strata::rect& dst, std::string_view lang_code, float radius) const
{
    const int idx = core::find_language_index(lang_code);
    if (tex_ == 0 || atlas_w_ == 0 || atlas_h_ == 0 || idx < 0 || static_cast<u32>(idx) >= k_cols * k_rows) {
        // Headless / fallback clean colored pill
        dl.rect_filled(dst, {86, 118, 178, 220}, radius);
        dl.rect_outline(dst, {255, 255, 255, 48}, radius, 1.0f);
        return;
    }

    const u32   col = static_cast<u32>(idx) % k_cols;
    const u32   row = static_cast<u32>(idx) / k_cols;
    const float u0  = static_cast<float>(col * k_cell_w + k_pad) / static_cast<float>(atlas_w_);
    const float v0  = static_cast<float>(row * k_cell_h + k_pad) / static_cast<float>(atlas_h_);
    const float u1  = static_cast<float>(col * k_cell_w + k_pad + k_flag_w) / static_cast<float>(atlas_w_);
    const float v1  = static_cast<float>(row * k_cell_h + k_pad + k_flag_h) / static_cast<float>(atlas_h_);

    const std::array<strata::f32, 4> rad{radius, radius, radius, radius};
    dl.image(dst, tex_, {u0, v0}, {u1, v1}, {255, 255, 255, 255}, rad);
    // Subtle translucent rim so white-edged flags (JA, KO, PL, FI, HE) stay crisp on dark cards
    dl.rect_outline(dst, {255, 255, 255, 38}, radius, 1.0f);
}

} // namespace vrctt::ui
