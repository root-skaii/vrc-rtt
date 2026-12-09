#pragma once

#include "audio/wasapi_capture.hpp"
#include "core/env.hpp"
#include "core/glossary.hpp"
#include "core/models.hpp"
#include "core/settings.hpp"
#include "pipeline/coordinator.hpp"
#include "platform/hud_window.hpp"
#include "platform/vr_overlay.hpp"
#include "platform/window.hpp"
#include "strata/log.hpp"
#include "ui/flags.hpp"
#include "ui/fonts.hpp"
#include "ui/painter.hpp"
#include "ui/theme.hpp"
#include "ui/title_bar.hpp"

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace vrctt::ui {

enum class NavTab : int {
    live        = 0,
    providers   = 1,
    models      = 2,
    settings    = 3,
    diagnostics = 4,
};

class Shell {
public:
    Shell(platform::Window&      win,
          platform::HudWindow&   hud,
          const Theme&           theme,
          core::Settings&        settings,
          core::EnvConfig&       env,
          core::Glossary&        glossary,
          core::ModelManager&    models,
          pipeline::Coordinator& coord,
          platform::VrOverlay*   vr_overlay = nullptr);

    void frame(strata::context& ui);
    void init_gpu_assets(strata::d3d11_renderer& renderer);
    void release_gpu_assets(strata::d3d11_renderer* renderer = nullptr) noexcept;
    [[nodiscard]] platform::HitZone hit_test(strata::vec2 pt) const;

    [[nodiscard]] int take_scale_request() noexcept { return std::exchange(scale_req_, 0); }

    void refresh_audio_devices();
    void refresh_tts_devices();

    [[nodiscard]] NavTab tab() const noexcept { return tab_; }
    void                 set_tab(NavTab t) noexcept { tab_ = t; }
    void                 set_settings_subtab(int idx) noexcept { settings_subtab_ = idx; }
    void                 set_diag_subtab(int idx) noexcept { diag_subtab_ = idx; }

private:
    struct FinishedDownload {
        std::string     id;
        core::ModelKind kind{core::ModelKind::whisper_asr};
        bool            ok{true};
    };

    void drain_finished_downloads();
    void queue_model_download(const core::ModelCatalogEntry& entry);
    void start_auto_tts_setup();
    void auto_sync_tts_cable_for_direction();
    void sync_tts_voice_idx();
    void draw_rail(Painter& p, const strata::rect& area);
    void draw_live_view(Painter& p, const pipeline::PipelineSnapshot& snap, const strata::rect& area);
    void draw_providers_view(Painter& p, const pipeline::PipelineSnapshot& snap);
    void draw_models_view(Painter& p, const pipeline::PipelineSnapshot& snap);
    void draw_diagnostics_view(Painter& p, const pipeline::PipelineSnapshot& snap);
    void draw_glossary_settings_view(Painter& p, const pipeline::PipelineSnapshot& snap, const strata::rect& area);
    bool draw_language_picker(Painter&         p,
                              std::string_view id,
                              std::string_view current_code,
                              std::string&     selected_code,
                              bool             show_full_name,
                              std::string_view tooltip_text = {});

    void toggle_mic();
    void toggle_peer();
    void toggle_hud();
    void toggle_vr_overlay();
    void toggle_compact();
    void reconcile_asr_for_languages(std::string_view prev_mic_asr = {}, std::string_view prev_peer_asr = {});
    void select_language_pair(std::string_view my_code, std::string_view tgt_code);
    void swap_languages();
    void sync_env_buffers_from_config();
    void apply_env_buffers_to_config();

    platform::Window&      win_;
    platform::HudWindow&   hud_;
    platform::VrOverlay*   vr_overlay_{nullptr};
    const Theme&           theme_;
    core::Settings&        settings_;
    core::EnvConfig&       env_;
    core::Glossary&        glossary_;
    core::ModelManager&    models_;
    pipeline::Coordinator& coord_;

    FontSet            fonts_{};
    FlagAtlas          flags_{};
    TitleBar           title_bar_;
    strata::log_buffer log_buf_{5000};

    NavTab tab_{NavTab::live};
    int    settings_subtab_{0};
    int    diag_subtab_{0};       // 0 = Telemetry & Logs, 1 = Audio Recorder
    bool   pending_delete_recordings_{false};
    int    models_s2t_tab_{0};    // 0 = My Mic S2T, 1 = VRChat Target S2T
    int    models_s2t_filter_{0}; // 0 = Compatible, 1 = All, 2 = Installed
    int    models_llm_filter_{0}; // 0 = All, 1 = Dedicated MT, 2 = Chat LLM, 3 = Installed
    int    models_tts_filter_{0}; // 0 = Compatible, 1 = All, 2 = Installed
    int    scale_req_{0};

    // Models search buffers
    std::string models_s2t_search_;
    std::string models_llm_search_;
    std::string models_tts_search_;

    // Language popover search state
    std::string lang_search_;
    bool        focus_lang_search_{false};

    // Live view state
    std::string        compose_input_;
    std::size_t        last_feed_sig_{0};
    int                feed_settle_frames_{0};
    float              last_live_bottom_h_{78.0f};
    bool               focus_compose_next_{false};
    std::string        pending_delete_id_;
    std::vector<float> model_row_heights_;
    std::mutex         finished_dl_mu_;
    std::vector<FinishedDownload> finished_downloads_;

    // Providers & .env form buffers
    std::string env_dashscope_key_;
    int         env_dashscope_region_{0}; // 0 = intl (Singapore), 1 = cn (Beijing)
    std::string env_dashscope_mt_model_;
    std::string env_dashscope_chat_model_;
    std::string env_opencode_key_;
    std::string env_opencode_url_;
    std::string env_opencode_model_;
    int         opencode_fetched_idx_{0};
    std::string env_custom_url_;
    std::string env_custom_key_;
    std::string env_custom_model_;
    int         custom_fetched_idx_{0};
    std::string env_deepl_key_;
    std::string provider_test_input_;
    std::string api_test_status_;

    // Glossary add/filter form
    int         new_glossary_mode_{0};
    int         editing_glossary_idx_{-1};
    std::string new_source_;
    std::string new_target_;
    std::string glossary_filter_;
    int         glossary_scope_filter_{0}; // 0: Active pair, 1: All languages
    std::string new_block_phrase_;

    // Enumerated audio devices cache
    audio::EnumeratedDevices devices_;
    int                      mic_idx_{0};
    int                      spk_idx_{0};

    // Enumerated TTS voices & playback outputs cache
    bool                             tts_enum_loaded_{false};
    std::vector<audio::TtsVoiceInfo> tts_voices_;
    std::vector<std::string>         tts_voice_labels_;
    std::vector<std::string>         tts_outputs_;
    int                              tts_voice_idx_{0};
    int                              tts_out_idx_{0};
    int                              tts_sherpa_spk_idx_{0};
    bool                             pending_auto_tts_activate_{false};
    std::string                      pending_auto_tts_model_id_;
    std::string                      last_tts_voice_probe_key_;
    bool                             prev_tts_sidecar_running_{false};

    // Cached dropdown lists for zero-typing automation (refreshed on demand)
    bool                                        target_procs_loaded_{false};
    std::vector<std::string>                    target_procs_;
    bool                                        target_proc_custom_{false};
    bool                                        voice_refs_loaded_{false};
    std::vector<std::pair<std::string, std::string>> gsv_ref_clips_; // {label, full_path}
    std::vector<std::string>                    fish_ref_ids_;
    bool                                        gsv_ref_custom_{false};
    bool                                        fish_ref_custom_{false};
    bool                                        oc_model_custom_{false};
    bool                                        ds_mt_model_custom_{false};
    bool                                        ds_chat_model_custom_{false};
    bool                                        custom_model_custom_{false};
};

} // namespace vrctt::ui
