#pragma once

#include "strata/backend/d3d11.hpp"
#include "strata/context.hpp"

#include <memory>

struct ID3D11Device;
struct ID3D11DeviceContext;

namespace vrctt::platform {

class Gpu {
public:
    using Renderer = strata::d3d11_renderer;
    struct SharedDevice;

    Gpu();
    ~Gpu();
    Gpu(const Gpu&)            = delete;
    Gpu& operator=(const Gpu&) = delete;

    [[nodiscard]] bool create_device();
    [[nodiscard]] bool use_shared_device(const std::shared_ptr<SharedDevice>& shared);
    [[nodiscard]] std::shared_ptr<SharedDevice> shared_device() const;
    [[nodiscard]] bool create_swap_chain(void* hwnd, bool alpha_transparent = false);
    [[nodiscard]] bool create_renderer(strata::context& ui);

    void resize();
    void set_immediate(bool on) noexcept;
    void pace_to_display() const noexcept;
    void wait_for_frame() const;
    [[nodiscard]] bool present(strata::context& ui, strata::color clear);
    [[nodiscard]] bool recreate(strata::context& ui);
    void update_atlas(strata::context& ui);

    [[nodiscard]] ID3D11Device*        device() const noexcept;
    [[nodiscard]] ID3D11DeviceContext* context() const noexcept;
    [[nodiscard]] Renderer&            renderer() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace vrctt::platform
