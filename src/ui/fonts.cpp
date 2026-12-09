#include "ui/fonts.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <string_view>

namespace vrctt::ui {

namespace {

[[nodiscard]] bool system_font_exists(const char* file_name)
{
    wchar_t dir[MAX_PATH]{};
    if (::GetWindowsDirectoryW(dir, MAX_PATH) == 0) { return false; }
    std::wstring path = std::wstring{dir} + L"\\Fonts\\";
    for (const char* c = file_name; *c != '\0'; ++c) { path.push_back(static_cast<wchar_t>(c[0])); }
    return ::GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

} // namespace

std::expected<strata::context, strata::font_error> create_context(const strata::style& style, float scale)
{
    using namespace strata;

    static constexpr std::array<std::string_view, 7> fallbacks{
        "Yu Gothic UI",
        "Microsoft YaHei UI",
        "Malgun Gothic",
        "Leelawadee UI",
        "Nirmala UI",
        "Segoe UI Symbol",
        "Segoe UI Emoji",
    };

    const bool             variable  = system_font_exists("SegUIVar.ttf");
    const std::string_view text_face = variable ? "Segoe UI Variable Text" : "Segoe UI";
    const std::string_view icon_face = system_font_exists("SegoeIcons.ttf") ? "Segoe Fluent Icons" : "Segoe MDL2 Assets";

    static constexpr std::array<std::uint32_t, 46> icon_codepoints{
        0xe706, // sun (theme)
        0xe70d, // chevron down
        0xe70f, // edit
        0xe710, // add
        0xe711, // close / cancel
        0xe712, // more
        0xe713, // settings
        0xe714, // hud / display
        0xe718, // pin
        0xe71b, // link (OSC / endpoint)
        0xe71c, // filter
        0xe720, // mic
        0xe721, // search
        0xe724, // send
        0xe72c, // refresh
        0xe72e, // lock
        0xe73e, // check
        0xe74d, // delete
        0xe753, // cloud
        0xe767, // speaker volume
        0xe768, // play
        0xe769, // pause
        0xe76c, // chevron right
        0xe774, // network / globe
        0xe7ba, // warning / alert
        0xe7c1, // edit / translate
        0xe7f4, // desktop / monitor
        0xe80a, // grid / models
        0xe896, // download
        0xe8a5, // document / transcript
        0xe8ab, // switch / swap
        0xe8bd, // message / chat
        0xe8bb, // window close X
        0xe8c8, // copy
        0xe8fd, // list / glossary
        0xe921, // minimize
        0xe922, // maximize
        0xe923, // restore
        0xe943, // code / diagnostics
        0xe945, // lightning / test
        0xe946, // info
        0xe950, // chip / hardware
        0xe9d9, // speed / performance
        0xe9e9, // sliders / audio tuning
        0xea18, // shield / blocklist
        0xf0b5, // mic off / mute fallback
    };

    static const std::array<codepoint_range, icon_codepoints.size()> icon_ranges = [] {
        std::array<codepoint_range, icon_codepoints.size()> r{};
        for (std::size_t i = 0; i < r.size(); ++i) { r[i] = {icon_codepoints[i], icon_codepoints[i]}; }
        return r;
    }();

    static constexpr std::array<codepoint_range, 1> base_ranges{
        codepoint_range{0x0020, 0x007e},
    };

    font_config body{};
    body.face           = text_face;
    body.pixel_height   = 13.5f;
    body.ranges         = base_ranges;
    body.kerning        = false;
    body.fallback_faces = fallbacks;

    std::array<font_config, 8> extra{};
    extra[0].face           = icon_face; // 1: icons
    extra[0].pixel_height   = 15.0f;
    extra[0].ranges         = icon_ranges;

    extra[1].face           = text_face; // 2: bold
    extra[1].pixel_height   = 13.5f;
    extra[1].bold           = true;
    extra[1].kerning        = false;
    extra[1].ranges         = base_ranges;
    extra[1].fallback_faces = fallbacks;

    extra[2].face           = text_face; // 3: caption
    extra[2].pixel_height   = 11.5f;
    extra[2].kerning        = false;
    extra[2].ranges         = base_ranges;
    extra[2].fallback_faces = fallbacks;

    extra[3].face           = icon_face; // 4: tile
    extra[3].pixel_height   = 11.5f;
    extra[3].ranges         = icon_ranges;

    extra[4].face           = text_face; // 5: large (primary translated text)
    extra[4].pixel_height   = 15.5f;
    extra[4].kerning        = false;
    extra[4].ranges         = base_ranges;
    extra[4].fallback_faces = fallbacks;

    extra[5].face           = text_face; // 6: title
    extra[5].pixel_height   = 17.0f;
    extra[5].bold           = true;
    extra[5].kerning        = false;
    extra[5].ranges         = base_ranges;
    extra[5].fallback_faces = fallbacks;

    extra[6].face           = "Consolas"; // 7: mono
    extra[6].pixel_height   = 12.0f;
    extra[6].kerning        = false;
    extra[6].ranges         = base_ranges;
    extra[6].fallback_faces = fallbacks;

    extra[7].face           = text_face; // 8: xlarge (large HUD / VR primary translated text)
    extra[7].pixel_height   = 19.0f;
    extra[7].kerning        = false;
    extra[7].ranges         = base_ranges;
    extra[7].fallback_faces = fallbacks;

    context_config cfg{};
    cfg.font              = body;
    cfg.extra_fonts       = extra;
    cfg.theme             = style;
    cfg.max_atlas_size    = 4096;
    cfg.dynamic_glyphs    = true;
    cfg.capacity.windows  = 32;
    cfg.capacity.tables   = 16;
    cfg.capacity.children = 1024;
    cfg.capacity.cards    = 512;
    cfg.scale             = std::clamp(scale, 0.5f, 4.0f);

    return context::create(cfg);
}

} // namespace vrctt::ui
