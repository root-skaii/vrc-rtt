#include "core/sysinfo.hpp"

#include "audio/wasapi_capture.hpp"
#include "core/text.hpp"

#include <windows.h>
#include <dxgi1_4.h>
#include <intrin.h>
#include <psapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <format>

namespace vrctt::core {

namespace {

bool detect_avx2() noexcept
{
    int regs[4]{};
    __cpuid(regs, 0);
    if (regs[0] < 7) { return false; }
    __cpuidex(regs, 7, 0);
    return (regs[1] & (1 << 5)) != 0;
}

} // namespace

SystemInfo probe_system_info()
{
    SystemInfo info;

    SYSTEM_INFO si{};
    ::GetNativeSystemInfo(&si);
    info.cpu_threads = std::max(1u, static_cast<unsigned>(si.dwNumberOfProcessors));
    info.has_avx2    = detect_avx2();

    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (::GlobalMemoryStatusEx(&mem)) {
        info.ram_total_mb = mem.ullTotalPhys >> 20;
        info.ram_avail_mb = mem.ullAvailPhys >> 20;
    }

    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW os{};
    os.dwOSVersionInfoSize = sizeof(os);
    if (const auto fn = reinterpret_cast<RtlGetVersionFn>(
            reinterpret_cast<void*>(::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")))) {
        fn(&os);
    }
    info.os_build                  = os.dwBuildNumber;
    info.os_version                = std::format("Windows {}.{} (Build {})", os.dwMajorVersion, os.dwMinorVersion, os.dwBuildNumber);
    // Probe VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK directly instead of hardcoding Build >= 20348,
    // because Windows 10 2004/22H2 (e.g. Build 19045) supports per-process loopback natively.
    info.supports_process_loopback = audio::probe_process_loopback_support();

    HMODULE vk = ::LoadLibraryW(L"vulkan-1.dll");
    if (vk != nullptr) {
        info.has_vulkan = true;
        ::FreeLibrary(vk);
    }

    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (SUCCEEDED(::CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        int hw_idx = 0;
        for (UINT idx = 0; factory->EnumAdapters1(idx, &adapter) != DXGI_ERROR_NOT_FOUND; ++idx) {
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc))) {
                if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
                    adapter.Reset();
                    continue;
                }
                const std::string   name    = text::narrow(desc.Description);
                const std::string   lo      = text::to_lower_ascii(name);
                const std::uint64_t vram_mb = static_cast<std::uint64_t>(desc.DedicatedVideoMemory) >> 20;
                const bool is_igpu = (vram_mb <= 1024) ||
                                     (desc.VendorId == 0x8086 && lo.find("arc") == std::string::npos) ||
                                     (desc.VendorId == 0x1002 && vram_mb <= 2048 && lo.find("radeon(tm) graphics") != std::string::npos);
                info.gpus.push_back(GpuAdapterInfo{
                    .index   = hw_idx++,
                    .name    = name,
                    .vram_mb = vram_mb,
                    .is_igpu = is_igpu,
                });
                if (vram_mb >= info.gpu_vram_mb) {
                    info.gpu_vram_mb = vram_mb;
                    info.gpu_name    = name;
                }
            }
            adapter.Reset();
        }
    }

    if (info.has_vulkan && info.gpu_vram_mb >= 6000) {
        info.recommended_tier       = HardwareTier::gpu_high;
        info.recommended_whisper_id = "whisper-large-v3-turbo-q8_0";
        info.recommended_llm_id     = "hymt3-1.8b-q4";
    } else if (info.has_vulkan && info.gpu_vram_mb >= 2000) {
        info.recommended_tier       = HardwareTier::gpu_balanced;
        info.recommended_whisper_id = "whisper-large-v3-turbo-q5_0";
        info.recommended_llm_id     = "hymt3-1.8b-q4";
    } else {
        info.recommended_tier       = HardwareTier::cpu_light;
        info.recommended_whisper_id = "whisper-small-q5_1";
        info.recommended_llm_id     = "hymt3-1.8b-q4";
    }

    return info;
}

const char* tier_label(HardwareTier t) noexcept
{
    switch (t) {
    case HardwareTier::cpu_light:    return "CPU / Low-VRAM";
    case HardwareTier::gpu_balanced: return "Balanced GPU";
    case HardwareTier::gpu_high:     return "RTX / High-VRAM";
    }
    return "Unknown";
}

LiveMemoryStats probe_live_memory(int gpu_index)
{
    LiveMemoryStats stats{};
    PROCESS_MEMORY_COUNTERS pmc{};
    pmc.cb = sizeof(pmc);
    if (::K32GetProcessMemoryInfo(::GetCurrentProcess(), &pmc, sizeof(pmc))) {
        stats.app_ram_mb = static_cast<std::uint64_t>(pmc.WorkingSetSize) >> 20;
    }

    Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
    if (SUCCEEDED(::CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        int           hw_idx      = 0;
        std::uint64_t best_budget = 0;
        for (UINT idx = 0; factory->EnumAdapters1(idx, &adapter) != DXGI_ERROR_NOT_FOUND; ++idx) {
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
                const bool want = (gpu_index >= 0) ? (hw_idx == gpu_index) : true;
                if (want) {
                    Microsoft::WRL::ComPtr<IDXGIAdapter3> a3;
                    if (SUCCEEDED(adapter.As(&a3))) {
                        DXGI_QUERY_VIDEO_MEMORY_INFO vmi{};
                        if (SUCCEEDED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vmi))) {
                            const std::uint64_t budget_mb = static_cast<std::uint64_t>(vmi.Budget) >> 20;
                            const std::uint64_t usage_mb  = static_cast<std::uint64_t>(vmi.CurrentUsage) >> 20;
                            if (gpu_index >= 0 || budget_mb > best_budget) {
                                best_budget          = budget_mb;
                                stats.vram_used_mb   = usage_mb;
                                stats.vram_budget_mb = budget_mb;
                                stats.has_vram       = (budget_mb > 0);
                            }
                        }
                    }
                    if (gpu_index >= 0) { break; }
                }
                ++hw_idx;
            }
            adapter.Reset();
        }
    }
    return stats;
}

std::uint64_t compute_vrc_safe_affinity_mask(unsigned logical_cpus) noexcept
{
    if (logical_cpus < 6u) { return 0; }
    const unsigned capped = std::min(logical_cpus, 64u);
    std::uint64_t  mask   = (capped == 64u) ? ~std::uint64_t{0} : ((std::uint64_t{1} << capped) - 1u);
    // Reserve logical CPUs 0 and 1 (Core 0 + its SMT sibling) for VRChat's main Unity thread & audio/GPU DPCs.
    mask &= ~std::uint64_t{0b11u};
    return mask;
}

} // namespace vrctt::core
