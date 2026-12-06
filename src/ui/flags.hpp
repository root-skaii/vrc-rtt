#pragma once

#include "strata/backend/d3d11.hpp"
#include "strata/draw_list.hpp"
#include "strata/types.hpp"

#include <string_view>

namespace vrctt::ui {

// Procedural 4x-supersampled, mipmapped country flag atlas (single GPU texture, zero external files).
// Draws crisp colored rounded-rectangle flags via Strata's SDF-rounded `draw_list::image`.
class FlagAtlas {
public:
    FlagAtlas() = default;

    // Generates and uploads the mipmapped RGBA8 flag atlas to the given D3D11 renderer.
    bool upload(strata::d3d11_renderer& renderer);

    // Releases the texture handle (call before destroying/recreating the renderer).
    void reset(strata::d3d11_renderer* renderer = nullptr) noexcept;

    [[nodiscard]] bool valid() const noexcept { return tex_ != 0; }

    // Draws the flag for `lang_code` (e.g. "ru", "ja", "zh-tw") into `dst` with rounded corners and subtle border.
    void draw(strata::draw_list& dl, const strata::rect& dst, std::string_view lang_code, float radius = 2.5f) const;

private:
    strata::texture_id tex_{0};
    strata::u32        atlas_w_{0};
    strata::u32        atlas_h_{0};
};

} // namespace vrctt::ui
