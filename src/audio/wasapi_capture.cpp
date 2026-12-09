#include "audio/wasapi_capture.hpp"

#include "audio/noise_suppressor.hpp"
#include "audio/resampler.hpp"
#include "core/log.hpp"
#include "core/text.hpp"

#include <windows.h>
#include <wrl/client.h>
#include <wrl/implements.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <initguid.h>
#include <functiondiscoverykeys_devpkey.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace vrctt::audio {

namespace {

using Microsoft::WRL::ComPtr;

struct CoInitGuard {
    bool init{};
    explicit CoInitGuard(DWORD flags = COINIT_MULTITHREADED) noexcept
    {
        const HRESULT hr = ::CoInitializeEx(nullptr, flags);
        init             = SUCCEEDED(hr);
    }
    ~CoInitGuard()
    {
        if (init) { ::CoUninitialize(); }
    }
};

std::string get_device_friendly_name(IMMDevice* dev)
{
    ComPtr<IPropertyStore> props;
    if (FAILED(dev->OpenPropertyStore(STGM_READ, &props)) || !props) { return "Unknown Device"; }
    PROPVARIANT pv;
    ::PropVariantInit(&pv);
    std::string out = "Unknown Device";
    if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal != nullptr) {
        out = core::text::narrow(pv.pwszVal);
    }
    ::PropVariantClear(&pv);
    return out;
}

std::string get_device_id(IMMDevice* dev)
{
    LPWSTR raw = nullptr;
    std::string out;
    if (SUCCEEDED(dev->GetId(&raw)) && raw != nullptr) {
        out = core::text::narrow(raw);
        ::CoTaskMemFree(raw);
    }
    return out;
}

std::vector<AudioDeviceInfo> enumerate_flow(IMMDeviceEnumerator* en, EDataFlow flow)
{
    std::vector<AudioDeviceInfo> out;
    std::string                  def_id;
    {
        ComPtr<IMMDevice> def;
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(flow, eConsole, &def)) && def) {
            def_id = get_device_id(def.Get());
        }
    }

    ComPtr<IMMDeviceCollection> col;
    if (FAILED(en->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &col)) || !col) { return out; }
    UINT count = 0;
    (void)col->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> dev;
        if (FAILED(col->Item(i, &dev)) || !dev) { continue; }
        AudioDeviceInfo info;
        info.id         = get_device_id(dev.Get());
        info.name       = get_device_friendly_name(dev.Get());
        info.is_default = (!def_id.empty() && info.id == def_id);
        out.push_back(std::move(info));
    }
    return out;
}

class ActivationHandler final
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          Microsoft::WRL::FtmBase,
          IAgileObject,
          IActivateAudioInterfaceCompletionHandler> {
public:
    HANDLE              done_event{};
    HRESULT             activate_hr{E_FAIL};
    ComPtr<IAudioClient> client;

    ActivationHandler() { done_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    ~ActivationHandler() override
    {
        if (done_event != nullptr) { ::CloseHandle(done_event); }
    }

    STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation* op) override
    {
        HRESULT hr_async = E_FAIL;
        ComPtr<IUnknown> unk;
        if (op != nullptr && SUCCEEDED(op->GetActivateResult(&hr_async, &unk)) && SUCCEEDED(hr_async) && unk) {
            activate_hr = unk.As(&client);
        } else {
            activate_hr = FAILED(hr_async) ? hr_async : E_FAIL;
        }
        if (done_event != nullptr) { ::SetEvent(done_event); }
        return S_OK;
    }
};

enum class SampleFormat : std::uint8_t { float32, pcm16, pcm24, pcm32 };

struct InputFormatDesc {
    int          sample_rate{48000};
    int          channels{2};
    SampleFormat fmt{SampleFormat::float32};
};

bool parse_wave_format(const WAVEFORMATEX* wf, InputFormatDesc& out)
{
    if (!wf || wf->nChannels == 0 || wf->nSamplesPerSec == 0) { return false; }
    out.sample_rate = static_cast<int>(wf->nSamplesPerSec);
    out.channels    = static_cast<int>(wf->nChannels);

    WORD tag = wf->wFormatTag;
    if (tag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) {
        const auto* ex = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
        if (ex->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) { tag = WAVE_FORMAT_IEEE_FLOAT; }
        else if (ex->SubFormat == KSDATAFORMAT_SUBTYPE_PCM) { tag = WAVE_FORMAT_PCM; }
    }

    if (tag == WAVE_FORMAT_IEEE_FLOAT && wf->wBitsPerSample == 32) {
        out.fmt = SampleFormat::float32;
        return true;
    }
    if (tag == WAVE_FORMAT_PCM) {
        if (wf->wBitsPerSample == 16) { out.fmt = SampleFormat::pcm16; return true; }
        if (wf->wBitsPerSample == 24) { out.fmt = SampleFormat::pcm24; return true; }
        if (wf->wBitsPerSample == 32) { out.fmt = SampleFormat::pcm32; return true; }
    }
    return false;
}

void decode_to_mono(const BYTE*         data,
                    UINT32              frames,
                    const InputFormatDesc& fmt,
                    float               gain,
                    std::vector<float>& mono_out,
                    std::vector<float>* raw_interleaved_out = nullptr)
{
    mono_out.resize(frames);
    const int   ch     = fmt.channels;
    const float inv_ch = 1.0f / static_cast<float>(ch);
    if (raw_interleaved_out != nullptr) {
        raw_interleaved_out->resize(static_cast<std::size_t>(frames) * static_cast<std::size_t>(ch));
    }

    for (UINT32 f = 0; f < frames; ++f) {
        float sum = 0.0f;
        for (int c = 0; c < ch; ++c) {
            const std::size_t idx = static_cast<std::size_t>(f) * ch + c;
            float             v   = 0.0f;
            switch (fmt.fmt) {
            case SampleFormat::float32: {
                std::memcpy(&v, data + idx * 4, 4);
                if (!std::isfinite(v)) { v = 0.0f; }
                break;
            }
            case SampleFormat::pcm16: {
                std::int16_t s{};
                std::memcpy(&s, data + idx * 2, 2);
                v = static_cast<float>(s) / 32768.0f;
                break;
            }
            case SampleFormat::pcm24: {
                const BYTE* p = data + idx * 3;
                const std::int32_t s = static_cast<std::int32_t>(
                    (static_cast<std::uint32_t>(p[0]) << 8) |
                    (static_cast<std::uint32_t>(p[1]) << 16) |
                    (static_cast<std::uint32_t>(p[2]) << 24)) >> 8;
                v = static_cast<float>(s) / 8388608.0f;
                break;
            }
            case SampleFormat::pcm32: {
                std::int32_t s{};
                std::memcpy(&s, data + idx * 4, 4);
                v = static_cast<float>(static_cast<double>(s) / 2147483648.0);
                break;
            }
            }
            if (raw_interleaved_out != nullptr) {
                (*raw_interleaved_out)[idx] = v;
            }
            sum += v;
        }
        mono_out[f] = std::clamp(sum * inv_ch * gain, -1.0f, 1.0f);
    }
}

bool init_process_loopback_client(std::uint32_t pid,
                                  ComPtr<IAudioClient>& out_client,
                                  InputFormatDesc& out_fmt,
                                  bool& out_uses_event,
                                  bool log_errors = true)
{
    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    params.ActivationType                                 = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId          = pid;
    params.ProcessLoopbackParams.ProcessLoopbackMode      = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;

    PROPVARIANT prop{};
    prop.vt            = VT_BLOB;
    prop.blob.cbSize   = sizeof(params);
    prop.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

    auto handler = Microsoft::WRL::Make<ActivationHandler>();
    if (!handler || handler->done_event == nullptr) { return false; }

    ComPtr<IActivateAudioInterfaceAsyncOperation> op;
    const HRESULT hr = ::ActivateAudioInterfaceAsync(
        VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
        __uuidof(IAudioClient),
        &prop,
        handler.Get(),
        &op);
    if (FAILED(hr)) {
        if (log_errors) {
            core::log::warn("AUDIO", "ActivateAudioInterfaceAsync(PROCESS_LOOPBACK, PID {}) failed: hr=0x{:08X}",
                            pid, static_cast<unsigned>(hr));
        }
        return false;
    }

    const DWORD wait_r = ::WaitForSingleObject(handler->done_event, 3000);
    if (wait_r != WAIT_OBJECT_0 || FAILED(handler->activate_hr) || !handler->client) {
        if (log_errors) {
            core::log::warn("AUDIO", "Process loopback activation failed (PID {}): wait={} hr=0x{:08X}",
                            pid, static_cast<unsigned>(wait_r), static_cast<unsigned>(handler->activate_hr));
        }
        return false;
    }

    WAVEFORMATEX wf{};
    wf.wFormatTag      = WAVE_FORMAT_IEEE_FLOAT;
    wf.nChannels       = 2;
    wf.nSamplesPerSec  = 48000;
    wf.wBitsPerSample  = 32;
    wf.nBlockAlign     = wf.nChannels * (wf.wBitsPerSample / 8);
    wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;

    // Official ApplicationLoopback recommends hnsBufferDuration=0 with EVENTCALLBACK; fall back if driver requires 20 ms or polling.
    HRESULT init_hr = handler->client->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
        0, 0, &wf, nullptr);
    bool uses_event = true;

    if (FAILED(init_hr)) {
        init_hr = handler->client->Initialize(
            AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
            200000, 0, &wf, nullptr);
    }
    if (FAILED(init_hr)) {
        uses_event = false;
        init_hr    = handler->client->Initialize(
            AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_LOOPBACK,
            200000, 0, &wf, nullptr);
    }
    if (FAILED(init_hr)) {
        if (log_errors) {
            core::log::warn("AUDIO", "Process loopback IAudioClient::Initialize failed (PID {}): hr=0x{:08X}",
                            pid, static_cast<unsigned>(init_hr));
        }
        return false;
    }

    out_client     = handler->client;
    out_fmt        = {48000, 2, SampleFormat::float32};
    out_uses_event = uses_event;
    return true;
}

bool init_device_client(CaptureKind kind,
                        std::string_view device_id,
                        ComPtr<IAudioClient>& out_client,
                        InputFormatDesc& out_fmt,
                        std::string* out_name = nullptr)
{
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) || !en) {
        return false;
    }

    const EDataFlow flow = (kind == CaptureKind::microphone) ? eCapture : eRender;
    ComPtr<IMMDevice> dev;
    if (!device_id.empty()) {
        if (FAILED(en->GetDevice(core::text::widen(device_id).c_str(), &dev)) || !dev) {
            (void)en->GetDefaultAudioEndpoint(flow, eConsole, &dev);
        }
    } else {
        (void)en->GetDefaultAudioEndpoint(flow, eConsole, &dev);
    }
    if (!dev) { return false; }
    if (out_name != nullptr) { *out_name = get_device_friendly_name(dev.Get()); }

    if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(out_client.GetAddressOf()))) || !out_client) {
        return false;
    }

    WAVEFORMATEX* mix = nullptr;
    if (FAILED(out_client->GetMixFormat(&mix)) || mix == nullptr) { return false; }
    const bool ok_fmt = parse_wave_format(mix, out_fmt);

    DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    if (kind != CaptureKind::microphone) { flags = AUDCLNT_STREAMFLAGS_LOOPBACK; }

    constexpr REFERENCE_TIME dur = 200000; // 20 ms
    const HRESULT hr = ok_fmt ? out_client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, dur, 0, mix, nullptr) : E_FAIL;
    ::CoTaskMemFree(mix);
    return SUCCEEDED(hr);
}

} // namespace

EnumeratedDevices enumerate_audio_devices()
{
    CoInitGuard co;
    EnumeratedDevices res;
    ComPtr<IMMDeviceEnumerator> en;
    if (SUCCEEDED(::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) && en) {
        res.capture_devices = enumerate_flow(en.Get(), eCapture);
        res.render_devices  = enumerate_flow(en.Get(), eRender);
    }
    return res;
}

std::uint32_t find_process_id_by_name(std::string_view exe_name)
{
    const HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) { return 0; }
    const std::wstring target = core::text::widen(exe_name);
    PROCESSENTRY32W    pe{};
    pe.dwSize = sizeof(pe);
    std::uint32_t pid = 0;
    if (::Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, target.c_str()) == 0) {
                pid = pe.th32ProcessID;
                break;
            }
        } while (::Process32NextW(snap, &pe));
    }
    ::CloseHandle(snap);
    return pid;
}

bool probe_process_loopback_support()
{
    auto probe_in_mta = []() -> bool {
        CoInitGuard          co{COINIT_MULTITHREADED};
        ComPtr<IAudioClient> client;
        InputFormatDesc      fmt{};
        bool                 uses_event = false;
        return init_process_loopback_client(::GetCurrentProcessId(), client, fmt, uses_event, false);
    };

    // If caller thread is already initialized as STA (e.g. main UI thread),
    // run the 1-2ms probe on a clean MTA worker thread to avoid any STA marshaling stall.
    const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (hr == RPC_E_CHANGED_MODE) {
        bool supported = false;
        std::jthread worker{[&] { supported = probe_in_mta(); }};
        worker.join();
        return supported;
    }
    const bool did_init = SUCCEEDED(hr);
    ComPtr<IAudioClient> client;
    InputFormatDesc      fmt{};
    bool                 uses_event = false;
    const bool           supported  = init_process_loopback_client(::GetCurrentProcessId(), client, fmt, uses_event, false);
    client.Reset();
    if (did_init) { ::CoUninitialize(); }
    return supported;
}

WasapiCaptureStream::~WasapiCaptureStream()
{
    stop();
}

bool WasapiCaptureStream::start(CaptureConfig cfg, AudioCallback on_audio, RawAudioCallback on_raw)
{
    stop();
    stop_req_.store(false, std::memory_order_release);
    gain_.store(cfg.gain, std::memory_order_relaxed);
    thread_ = std::jthread{[this, cfg = std::move(cfg), cb = std::move(on_audio), raw_cb = std::move(on_raw)]() mutable {
        run_loop(cfg, cb, raw_cb);
    }};
    return true;
}

void WasapiCaptureStream::stop()
{
    stop_req_.store(true, std::memory_order_release);
    if (thread_.joinable()) { thread_.join(); }
    running_.store(false, std::memory_order_release);
    active_process_loopback_.store(false, std::memory_order_release);
}

std::string WasapiCaptureStream::status_label() const
{
    const std::lock_guard lock{status_mu_};
    return status_label_;
}

void WasapiCaptureStream::run_loop(CaptureConfig cfg, AudioCallback on_audio, RawAudioCallback on_raw)
{
    CoInitGuard co;
    DWORD       mmcss_idx = 0;
    HANDLE      avrt      = ::AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmcss_idx);
    running_.store(true, std::memory_order_release);

    auto set_status = [&](std::string s) {
        const std::lock_guard lock{status_mu_};
        status_label_ = std::move(s);
    };

    SincResampler      resampler;
    HighPassFilter     hpf;
    StereoCenterFocus  center_focus;
    std::vector<float> raw_interleaved;
    std::vector<float> mono_in;
    std::vector<float> mono_16k;
    std::uint32_t      attached_pid = 0;

    while (!stop_req_.load(std::memory_order_acquire)) {
        ComPtr<IAudioClient>        client;
        ComPtr<IAudioCaptureClient> cap;
        InputFormatDesc             fmt{};
        bool                        is_proc = false;
        bool                        uses_event = false;

        if (cfg.kind == CaptureKind::vrchat_process_loopback) {
            const std::uint32_t pid = find_process_id_by_name(cfg.target_process_name);
            if (pid != 0 && init_process_loopback_client(pid, client, fmt, uses_event)) {
                is_proc      = true;
                attached_pid = pid;
                set_status(std::format("{} (PID {})", cfg.target_process_name, pid));
                core::log::info("AUDIO", "Direct process loopback attached to {} (PID {}, event={})",
                                cfg.target_process_name, pid, uses_event ? "yes" : "poll");
            } else if (cfg.fallback_to_device_loopback && init_device_client(CaptureKind::device_loopback, cfg.device_id, client, fmt)) {
                attached_pid = 0;
                set_status(pid == 0 ? "System Audio (VRChat not running)" : "System Audio Fallback");
                core::log::info("AUDIO", "Legacy speaker loopback active (target PID={})", pid);
            } else {
                set_status(pid == 0
                    ? std::format("Waiting for {}", cfg.target_process_name)
                    : std::format("Connecting to {} (PID {})...", cfg.target_process_name, pid));
                for (int i = 0; i < 4 && !stop_req_.load(std::memory_order_acquire); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));
                }
                continue;
            }
        } else {
            std::string dev_name;
            if (!init_device_client(cfg.kind, cfg.device_id, client, fmt, &dev_name)) {
                set_status("Audio device unavailable");
                core::log::warn("AUDIO", "{} device unavailable (id={})",
                                cfg.kind == CaptureKind::microphone ? "Mic" : "Speaker",
                                cfg.device_id.empty() ? "default" : cfg.device_id);
                std::this_thread::sleep_for(std::chrono::milliseconds(1000));
                continue;
            }
            uses_event = (cfg.kind == CaptureKind::microphone);
            set_status(cfg.kind == CaptureKind::microphone ? "Mic Active" : "Speaker Loopback");
            core::log::info("AUDIO", "{} active: {} ({} Hz, {} ch)",
                            cfg.kind == CaptureKind::microphone ? "Mic" : "Speaker Loopback",
                            dev_name.empty() ? "Default" : dev_name, fmt.sample_rate, fmt.channels);
        }

        active_process_loopback_.store(is_proc, std::memory_order_release);

        HANDLE ev = nullptr;
        if (uses_event) {
            ev = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!ev || FAILED(client->SetEventHandle(ev))) {
                if (ev) { ::CloseHandle(ev); }
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                continue;
            }
        }

        if (FAILED(client->GetService(IID_PPV_ARGS(&cap))) || !cap || FAILED(client->Start())) {
            if (ev) { ::CloseHandle(ev); }
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        resampler.configure(fmt.sample_rate, 16000);
        hpf.configure(16000.0f, 80.0f);
        center_focus.reset();

        auto last_pid_poll  = std::chrono::steady_clock::now();
        auto last_packet_at = std::chrono::steady_clock::now();
        int  pkt_err_streak = 0;
        bool need_reopen    = false;

        const auto is_reopen_hr = [](HRESULT hr) noexcept {
            return hr == AUDCLNT_E_DEVICE_INVALIDATED ||
                   hr == AUDCLNT_E_SERVICE_NOT_RUNNING ||
                   hr == AUDCLNT_E_RESOURCES_INVALIDATED ||
                   hr == AUDCLNT_E_BUFFER_ERROR;
        };

        while (!stop_req_.load(std::memory_order_acquire) && !need_reopen) {
            if (ev != nullptr) {
                ::WaitForSingleObject(ev, 50);
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(12));
            }

            const auto now = std::chrono::steady_clock::now();

            // If target process starts, exits, or restarts, smoothly re-attach.
            if (cfg.kind == CaptureKind::vrchat_process_loopback) {
                if (now - last_pid_poll > std::chrono::milliseconds(1500)) {
                    last_pid_poll = now;
                    const std::uint32_t cur_pid = find_process_id_by_name(cfg.target_process_name);
                    if (!is_proc && cur_pid != 0) {
                        need_reopen = true;
                        break;
                    }
                    if (is_proc && cur_pid != attached_pid) {
                        core::log::info("AUDIO", "{} exited/restarted (old PID {}, new PID {})",
                                        cfg.target_process_name, attached_pid, cur_pid);
                        need_reopen = true;
                        break;
                    }
                }
            }

            bool got_packet_this_tick = false;
            for (;;) {
                UINT32        packet = 0;
                const HRESULT pkt_hr = cap->GetNextPacketSize(&packet);
                if (FAILED(pkt_hr)) {
                    if (is_reopen_hr(pkt_hr) || ++pkt_err_streak >= 5) {
                        core::log::warn("AUDIO", "{} GetNextPacketSize failed (hr=0x{:08X}), reopening capture",
                                        cfg.kind == CaptureKind::microphone ? "Mic" : "Peer",
                                        static_cast<unsigned>(pkt_hr));
                        need_reopen = true;
                    }
                    break;
                }
                pkt_err_streak = 0;
                if (packet == 0) { break; }
                BYTE*         data   = nullptr;
                UINT32        frames = 0;
                DWORD         flags  = 0;
                const HRESULT hr     = cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                if (FAILED(hr)) {
                    if (is_reopen_hr(hr) || ++pkt_err_streak >= 5) {
                        core::log::warn("AUDIO", "{} GetBuffer failed (hr=0x{:08X}), reopening capture",
                                        cfg.kind == CaptureKind::microphone ? "Mic" : "Peer",
                                        static_cast<unsigned>(hr));
                        need_reopen = true;
                    }
                    break;
                }
                got_packet_this_tick = true;

                const bool is_muted = muted_.load(std::memory_order_relaxed);
                if (frames > 0 && !is_muted) {
                    const int  cf_lvl   = center_focus_level_.load(std::memory_order_acquire);
                    const bool use_cf   = (cf_lvl > 0 && fmt.channels >= 2);
                    const bool want_raw = static_cast<bool>(on_raw) && raw_tap_enabled_.load(std::memory_order_acquire);
                    const float g       = gain_.load(std::memory_order_relaxed);
                    center_focus.set_level(use_cf ? cf_lvl : 0);

                    if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr) {
                        mono_in.assign(frames, 0.0f);
                        if (want_raw) {
                            raw_interleaved.assign(static_cast<std::size_t>(frames) * static_cast<std::size_t>(fmt.channels), 0.0f);
                            on_raw(raw_interleaved, fmt.sample_rate, fmt.channels);
                        }
                    } else {
                        decode_to_mono(data, frames, fmt, g,
                                       mono_in, (want_raw || use_cf) ? &raw_interleaved : nullptr);
                        if (want_raw) {
                            on_raw(raw_interleaved, fmt.sample_rate, fmt.channels);
                        }
                        if (use_cf) {
                            center_focus.process_stereo_to_mono(raw_interleaved, fmt.channels, g, mono_in);
                        }
                    }
                    mono_16k.clear();
                    resampler.process(mono_in, mono_16k);
                    if (!mono_16k.empty()) {
                        hpf.process_inplace(mono_16k);
                        const LevelMetrics lv = measure_levels(mono_16k);
                        if (on_audio) { on_audio(mono_16k, lv.rms); }
                    }
                }
                (void)cap->ReleaseBuffer(frames);
            }

            if (got_packet_this_tick) {
                last_packet_at = now;
            } else if (!need_reopen && cfg.kind == CaptureKind::microphone &&
                       now - last_packet_at > std::chrono::seconds(4)) {
                core::log::warn("AUDIO", "Mic WASAPI stream stalled (no packets for 4s); reopening endpoint");
                need_reopen = true;
            }
        }

        (void)client->Stop();
        if (ev != nullptr) { ::CloseHandle(ev); }
        active_process_loopback_.store(false, std::memory_order_release);
        if (!stop_req_.load(std::memory_order_acquire) && need_reopen) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    }

    if (avrt != nullptr) { ::AvRevertMmThreadCharacteristics(avrt); }
    running_.store(false, std::memory_order_release);
    set_status("Stopped");
}

} // namespace vrctt::audio
