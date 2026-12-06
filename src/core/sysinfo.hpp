#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace vrctt::core {

enum class HardwareTier : std::uint8_t {
    cpu_light,    // < 2 GB VRAM or no Vulkan GPU
    gpu_balanced, // 2..5 GB VRAM GPU
    gpu_high,     // >= 6 GB VRAM GPU (e.g. RTX 4060 8 GB)
};

struct GpuAdapterInfo {
    int           index{};      // Hardware adapter index (matches ggml/Vulkan GPU device index)
    std::string   name;
    std::uint64_t vram_mb{};
    bool          is_igpu{};
};

struct LiveMemoryStats {
    std::uint64_t app_ram_mb{};
    std::uint64_t vram_used_mb{};
    std::uint64_t vram_budget_mb{};
    bool          has_vram{};
};

struct SystemInfo {
    std::string  os_version;
    std::uint32_t os_build{};
    bool         supports_process_loopback{}; // Runtime-probed VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK
    std::uint32_t cpu_threads{};
    bool         has_avx2{};
    std::uint64_t ram_total_mb{};
    std::uint64_t ram_avail_mb{};

    std::string                 gpu_name{"Unknown / Software"};
    std::uint64_t               gpu_vram_mb{};
    bool                        has_vulkan{};
    std::vector<GpuAdapterInfo> gpus;

    HardwareTier recommended_tier{HardwareTier::cpu_light};
    std::string  recommended_whisper_id{"whisper-small-q5_1"};
    std::string  recommended_llm_id{"hymt-1.8b-q4"};
};

[[nodiscard]] SystemInfo      probe_system_info();
[[nodiscard]] LiveMemoryStats probe_live_memory(int gpu_index = -1);
[[nodiscard]] const char*     tier_label(HardwareTier t) noexcept;

// Computes a Windows CPU affinity mask leaving Logical CPUs 0..1 free for VRChat's single main thread
// when >= 6 logical CPUs exist. Returns 0 when no restriction should be applied.
[[nodiscard]] std::uint64_t compute_vrc_safe_affinity_mask(unsigned logical_cpus) noexcept;

} // namespace vrctt::core
