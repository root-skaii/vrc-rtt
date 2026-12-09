add_library(vrc_rtt_bzip2 STATIC
    core/bzip2/blocksort.c
    core/bzip2/bzlib.c
    core/bzip2/compress.c
    core/bzip2/crctable.c
    core/bzip2/decompress.c
    core/bzip2/huffman.c
    core/bzip2/randtable.c
)
target_compile_definitions(vrc_rtt_bzip2 PRIVATE BZ_NO_STDIO _CRT_SECURE_NO_WARNINGS)
if(MSVC)
    target_compile_options(vrc_rtt_bzip2 PRIVATE /w)
endif()

set(VRCRTT_CORE_SOURCES
    core/archive.cpp
    core/crash.cpp
    core/env.cpp
    core/glossary.cpp
    core/http_client.cpp
    core/json.cpp
    core/languages.cpp
    core/log.cpp
    core/models.cpp
    core/paths.cpp
    core/session_store.cpp
    core/settings.cpp
    core/sysinfo.cpp
    core/text.cpp
    core/vr_overlay_logic.cpp
    audio/flight_recorder.cpp
    audio/noise_suppressor.cpp
    audio/resampler.cpp
    audio/sherpa_tts_engine.cpp
    audio/tts_engine.cpp
    audio/tts_server_mgr.cpp
    audio/wasapi_capture.cpp
    asr/hallucination_filter.cpp
    asr/qwen_asr_engine.cpp
    asr/sherpa_engine.cpp
    asr/vad_segmenter.cpp
    asr/whisper_engine.cpp
    platform/job_object.cpp
    platform/screen_bounds.cpp
    translate/deepl_translator.cpp
    translate/google_translator.cpp
    translate/llama_server_mgr.cpp
    translate/openai_translator.cpp
    translate/prompt_builder.cpp
    translate/router.cpp
    osc/osc_packet.cpp
    osc/osc_query.cpp
    osc/vrchat_osc.cpp
    pipeline/coordinator.cpp
)

set(VRCRTT_UI_SOURCES
    platform/gpu.cpp
    platform/hud_window.cpp
    platform/instance.cpp
    platform/vr_overlay.cpp
    platform/window.cpp
    ui/diagnostics_view.cpp
    ui/flags.cpp
    ui/fonts.cpp
    ui/glossary_view.cpp
    ui/hud_feed.cpp
    ui/live_view.cpp
    ui/models_view.cpp
    ui/painter.cpp
    ui/providers_view.cpp
    ui/shell.cpp
    ui/theme.cpp
    ui/title_bar.cpp
)

add_executable(vrc-rtt WIN32
    main.cpp
    ${VRCRTT_CORE_SOURCES}
    ${VRCRTT_UI_SOURCES}
    "${CMAKE_CURRENT_SOURCE_DIR}/vrc_rtt.manifest"
)

target_include_directories(vrc-rtt PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(vrc-rtt PRIVATE
    strata::strata
    vrc_rtt_options
    vrc_rtt_bzip2
    d3d11.lib dxgi.lib dwmapi.lib shcore.lib shell32.lib ole32.lib user32.lib gdi32.lib comdlg32.lib
    shlwapi.lib advapi32.lib winhttp.lib ws2_32.lib bcrypt.lib avrt.lib mmdevapi.lib winmm.lib
)

if(TARGET openvr_api AND COMMAND strata_openvr_copy_dll)
    strata_openvr_copy_dll(vrc-rtt)
endif()

if(VRCRTT_BUILD_WHISPER)
    target_link_libraries(vrc-rtt PRIVATE whisper_headers)
    target_compile_definitions(vrc-rtt PRIVATE VRCRTT_HAS_WHISPER_HEADERS=1)
    add_custom_command(TARGET vrc-rtt POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${VRCRTT_WHISPER_STAGE_DIR}/bin"
                "$<TARGET_FILE_DIR:vrc-rtt>"
        COMMENT "Staging whisper.cpp + ggml runtime DLLs"
    )
endif()

add_executable(vrc_rtt_selftest
    "${CMAKE_CURRENT_SOURCE_DIR}/../tests/selftest.cpp"
    ${VRCRTT_CORE_SOURCES}
)
target_include_directories(vrc_rtt_selftest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(vrc_rtt_selftest PRIVATE
    strata::strata
    vrc_rtt_options
    vrc_rtt_bzip2
    shell32.lib ole32.lib user32.lib shlwapi.lib advapi32.lib winhttp.lib ws2_32.lib bcrypt.lib avrt.lib mmdevapi.lib winmm.lib
)

if(VRCRTT_BUILD_WHISPER)
    target_link_libraries(vrc_rtt_selftest PRIVATE whisper_headers)
    target_compile_definitions(vrc_rtt_selftest PRIVATE VRCRTT_HAS_WHISPER_HEADERS=1)
endif()

add_test(NAME vrc_rtt_selftest COMMAND vrc_rtt_selftest)

add_executable(vrc_rtt_ui_lint
    "${CMAKE_CURRENT_SOURCE_DIR}/../tests/ui_lint.cpp"
    ${VRCRTT_CORE_SOURCES}
    ${VRCRTT_UI_SOURCES}
)
target_include_directories(vrc_rtt_ui_lint PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(vrc_rtt_ui_lint PRIVATE
    strata::strata
    vrc_rtt_options
    vrc_rtt_bzip2
    d3d11.lib dxgi.lib dwmapi.lib shcore.lib shell32.lib ole32.lib user32.lib gdi32.lib comdlg32.lib
    shlwapi.lib advapi32.lib winhttp.lib ws2_32.lib bcrypt.lib avrt.lib mmdevapi.lib winmm.lib
)

if(VRCRTT_BUILD_WHISPER)
    target_link_libraries(vrc_rtt_ui_lint PRIVATE whisper_headers)
    target_compile_definitions(vrc_rtt_ui_lint PRIVATE VRCRTT_HAS_WHISPER_HEADERS=1)
endif()

add_test(NAME vrc_rtt_ui_lint COMMAND vrc_rtt_ui_lint)

add_executable(vrc_rtt_bench
    "${CMAKE_CURRENT_SOURCE_DIR}/../tests/bench_cli.cpp"
    ${VRCRTT_CORE_SOURCES}
)
target_include_directories(vrc_rtt_bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(vrc_rtt_bench PRIVATE
    strata::strata
    vrc_rtt_options
    vrc_rtt_bzip2
    shell32.lib ole32.lib user32.lib shlwapi.lib advapi32.lib winhttp.lib ws2_32.lib bcrypt.lib avrt.lib mmdevapi.lib winmm.lib
)

if(VRCRTT_BUILD_WHISPER)
    target_link_libraries(vrc_rtt_bench PRIVATE whisper_headers)
    target_compile_definitions(vrc_rtt_bench PRIVATE VRCRTT_HAS_WHISPER_HEADERS=1)
endif()
