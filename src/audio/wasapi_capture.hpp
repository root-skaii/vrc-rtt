#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace vrctt::audio {

struct AudioDeviceInfo {
    std::string id;
    std::string name;
    bool        is_default{};
};

struct EnumeratedDevices {
    std::vector<AudioDeviceInfo> capture_devices;
    std::vector<AudioDeviceInfo> render_devices;
};

[[nodiscard]] EnumeratedDevices enumerate_audio_devices();
[[nodiscard]] std::uint32_t     find_process_id_by_name(std::string_view exe_name);
[[nodiscard]] bool              probe_process_loopback_support();

enum class CaptureKind : std::uint8_t {
    microphone,
    device_loopback,
    vrchat_process_loopback,
};

struct CaptureConfig {
    CaptureKind kind{CaptureKind::microphone};
    std::string device_id;            // empty = default device (mic or optional legacy speaker loopback)
    std::string target_process_name{"VRChat.exe"};
    bool        fallback_to_device_loopback{false}; // false = strictly capture target_process_name only
    float       gain{1.0f};
};

class WasapiCaptureStream {
public:
    using AudioCallback    = std::function<void(std::span<const float> mono_16k, float rms_level)>;
    using RawAudioCallback = std::function<void(std::span<const float> interleaved_raw, int sample_rate, int channels)>;

    WasapiCaptureStream() = default;
    ~WasapiCaptureStream();
    WasapiCaptureStream(const WasapiCaptureStream&)            = delete;
    WasapiCaptureStream& operator=(const WasapiCaptureStream&) = delete;

    bool start(CaptureConfig cfg, AudioCallback on_audio, RawAudioCallback on_raw = {});
    void stop();

    void set_gain(float g) noexcept { gain_.store(g, std::memory_order_relaxed); }
    void set_muted(bool m) noexcept { muted_.store(m, std::memory_order_relaxed); }
    void set_raw_tap_enabled(bool on) noexcept { raw_tap_enabled_.store(on, std::memory_order_release); }
    void set_center_focus_level(int level) noexcept { center_focus_level_.store(level, std::memory_order_release); }
    [[nodiscard]] bool muted() const noexcept { return muted_.load(std::memory_order_relaxed); }

    [[nodiscard]] bool        running() const noexcept { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] std::string status_label() const;
    [[nodiscard]] bool        using_process_loopback() const noexcept { return active_process_loopback_.load(std::memory_order_acquire); }

private:
    void run_loop(CaptureConfig cfg, AudioCallback on_audio, RawAudioCallback on_raw);

    std::atomic<bool>  stop_req_{false};
    std::atomic<bool>  running_{false};
    std::atomic<bool>  muted_{false};
    std::atomic<bool>  raw_tap_enabled_{false};
    std::atomic<int>   center_focus_level_{0};
    std::atomic<bool>  active_process_loopback_{false};
    std::atomic<float> gain_{1.0f};
    std::jthread       thread_;

    mutable std::mutex status_mu_;
    std::string        status_label_{"Idle"};
};

} // namespace vrctt::audio
