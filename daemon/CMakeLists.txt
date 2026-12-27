cmake_minimum_required(VERSION 3.18)
project(openstationd LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(ANDROID OR OPENSTATION_PLATFORM_MIDI)
    set(_default_build_tests OFF)
else()
    set(_default_build_tests ON)
endif()
option(OPENSTATION_BUILD_TESTS "Build daemon unit tests and register with CTest" ${_default_build_tests})
option(OPENSTATION_ENABLE_SANITIZERS "Enable ASan + UBSan on unit tests" OFF)
option(OPENSTATION_PLATFORM_MIDI "Build native Linux aarch64 daemon for Yandex Station Midi (YNDX-00054 / cucumber)" OFF)
if(OPENSTATION_PLATFORM_MIDI)
    add_compile_definitions(_LARGEFILE64_SOURCE)
endif()

# Static MbedTLS 3.6.7 for TLS/WSS voice clients (Gemini Live, OpenAI Realtime) and HTTP
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls" "${CMAKE_CURRENT_BINARY_DIR}/mbedtls" EXCLUDE_FROM_ALL)

# Abseil + WebRTC Audio Processing v1.3 (AEC3 + NS2 + HPF) for microphone capture
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(ABSL_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(ABSL_PROPAGATE_CXX_STD ON CACHE BOOL "" FORCE)
set(ABSL_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/third_party/abseil-cpp" "${CMAKE_CURRENT_BINARY_DIR}/abseil-cpp" EXCLUDE_FROM_ALL)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/third_party/webrtc_apm" "${CMAKE_CURRENT_BINARY_DIR}/webrtc_apm" EXCLUDE_FROM_ALL)

# Allocate AEC3 with the exact compile flags of the bundled library, even
# for regression tests that explicitly enable assertions in their callers.
target_sources(webrtc_apm PRIVATE src/hw/station_echo_control.cpp)

# This distribution includes portable and ARM NEON WebRTC sources only.
# Use the portable implementations for the Linux x86 CI tests and keep
# the same inline definitions in the library and its test consumers.
if(OPENSTATION_BUILD_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux"
   AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|i.86)$")
    target_compile_options(webrtc_apm PUBLIC
        "-include" "${CMAKE_CURRENT_SOURCE_DIR}/tests/webrtc_portable.h")
endif()

if(ANDROID OR OPENSTATION_PLATFORM_MIDI)
    # Generate embedded Web UI C++ header from daemon/web_ui/
    set(WEB_UI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/web_ui")
    set(WEB_ASSETS_HDR "${CMAKE_CURRENT_BINARY_DIR}/generated/web_assets.hpp")
    file(GLOB_RECURSE WEB_UI_ASSETS CONFIGURE_DEPENDS "${WEB_UI_DIR}/*")

    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_custom_command(
        OUTPUT "${WEB_ASSETS_HDR}"
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_web.py"
                "${WEB_UI_DIR}" "${WEB_ASSETS_HDR}"
        DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_web.py"
            ${WEB_UI_ASSETS}
        COMMENT "Embedding Web UI assets into web_assets.hpp"
        VERBATIM
    )

    add_executable(openstationd
        src/main.cpp
        src/config.cpp
        src/system/station_helpers.cpp
        src/system/accessibility_guard.cpp
        src/system/tv_app_control.cpp
        src/system/tv_video.cpp
        src/system/smart_home.cpp
        src/hw/alsa_mixer.cpp
        src/hw/framebuffer_hw.cpp
        src/hw/hardvol_policy.cpp
        src/hw/uinput_keys.cpp
        src/hw/input_monitor.cpp
        src/hw/webrtc_apm_filter.cpp
        src/hw/audio_engine.cpp
        src/assistant/tls_ws_client.cpp
        src/assistant/proxy_selector.cpp
        src/assistant/assistant_catalog.cpp
        src/assistant/agent_runner.cpp
        src/assistant/gemini_live_parser.cpp
        src/assistant/openai_realtime.cpp
        src/assistant/chatgpt_oauth.cpp
        src/assistant/giga_ezh_spotter.cpp
        src/assistant/giga_am_asr.cpp
        src/assistant/wake_word.cpp
        src/assistant/dictation_manager.cpp
        src/assistant/timer_manager.cpp
        src/assistant/assistant_manager.cpp
        src/assistant/live_helper.cpp
        src/assistant/live_trial.cpp
        src/assistant/factory_speech.cpp
        src/wyoming/wyoming_server.cpp
        src/pulsar/pulsar_lan.cpp
        src/pulsar/pulsar_wake.cpp
        src/net/adb_manager.cpp
        src/net/mdns_responder.cpp
        src/net/local_home_assistant.cpp
        src/net/media_receivers.cpp
        src/net/mqtt_client.cpp
        src/net/http_client.cpp
        src/net/internet_radio.cpp
        src/net/local_radio_player.cpp
        src/net/spotify_music.cpp
        src/net/soundcloud_music.cpp
        src/net/qobuz_music.cpp
        src/net/tidal_music.cpp
        src/net/web_tools.cpp
        src/net/grounded_search.cpp
        src/zigbee/zigbee_manager.cpp
        src/ota/ota_manager.cpp
        src/plugins/plugin_manager.cpp
        src/plugins/dsp_plugin.cpp
        src/plugins/volume_curve_plugin.cpp
        src/plugins/stereo_pair_plugin.cpp
        src/plugins/volume_display_plugin.cpp
        src/plugins/new_year_plugin.cpp
        src/plugins/pc_power_plugin.cpp
        src/plugins/accessibility_plugin.cpp
        src/plugins/google_calendar_plugin.cpp
        src/hw/stock_volume_animation.cpp
        src/plugins/live_personas_plugin.cpp
        src/plugins/alerts_plugin.cpp
        src/web/http_ws_server.cpp
        third_party/libhelix-aac/aacdec.c
        third_party/libhelix-aac/aactabs.c
        third_party/libhelix-aac/bitstream.c
        third_party/libhelix-aac/buffers.c
        third_party/libhelix-aac/dct4.c
        third_party/libhelix-aac/decelmnt.c
        third_party/libhelix-aac/dequant.c
        third_party/libhelix-aac/fft.c
        third_party/libhelix-aac/filefmt.c
        third_party/libhelix-aac/huffman.c
        third_party/libhelix-aac/hufftabs.c
        third_party/libhelix-aac/imdct.c
        third_party/libhelix-aac/noiseless.c
        third_party/libhelix-aac/pns.c
        third_party/libhelix-aac/sbr.c
        third_party/libhelix-aac/sbrfft.c
        third_party/libhelix-aac/sbrfreq.c
        third_party/libhelix-aac/sbrhfadj.c
        third_party/libhelix-aac/sbrhfgen.c
        third_party/libhelix-aac/sbrhuff.c
        third_party/libhelix-aac/sbrimdct.c
        third_party/libhelix-aac/sbrmath.c
        third_party/libhelix-aac/sbrqmf.c
        third_party/libhelix-aac/sbrside.c
        third_party/libhelix-aac/sbrtabs.c
        third_party/libhelix-aac/stproc.c
        third_party/libhelix-aac/tns.c
        third_party/libhelix-aac/trigtabs.c
        "${WEB_ASSETS_HDR}"
    )

    set(HELIX_AAC_SOURCES
        third_party/libhelix-aac/aacdec.c
        third_party/libhelix-aac/aactabs.c
        third_party/libhelix-aac/bitstream.c
        third_party/libhelix-aac/buffers.c
        third_party/libhelix-aac/dct4.c
        third_party/libhelix-aac/decelmnt.c
        third_party/libhelix-aac/dequant.c
        third_party/libhelix-aac/fft.c
        third_party/libhelix-aac/filefmt.c
        third_party/libhelix-aac/huffman.c
        third_party/libhelix-aac/hufftabs.c
        third_party/libhelix-aac/imdct.c
        third_party/libhelix-aac/noiseless.c
        third_party/libhelix-aac/pns.c
        third_party/libhelix-aac/sbr.c
        third_party/libhelix-aac/sbrfft.c
        third_party/libhelix-aac/sbrfreq.c
        third_party/libhelix-aac/sbrhfadj.c
        third_party/libhelix-aac/sbrhfgen.c
        third_party/libhelix-aac/sbrhuff.c
        third_party/libhelix-aac/sbrimdct.c
        third_party/libhelix-aac/sbrmath.c
        third_party/libhelix-aac/sbrqmf.c
        third_party/libhelix-aac/sbrside.c
        third_party/libhelix-aac/sbrtabs.c
        third_party/libhelix-aac/stproc.c
        third_party/libhelix-aac/tns.c
        third_party/libhelix-aac/trigtabs.c
    )
    set_source_files_properties(${HELIX_AAC_SOURCES} PROPERTIES
        COMPILE_DEFINITIONS "ARDUINO;USE_DEFAULT_STDLIB;HELIX_LOGGING_ACTIVE=0"
        COMPILE_OPTIONS "-w")

    # The 2.x OTA client only updates the daemon, not lib/*.so. Bind
    # the KWS runtime to the daemon so rollback restores the pair too.
    if(ANDROID_ABI STREQUAL "arm64-v8a")
        set(KWS_RUNTIME "${CMAKE_CURRENT_SOURCE_DIR}/../assets/alice/lib/arm64-v8a/libsherpa-onnx-c-api.so")
        set_source_files_properties(src/assistant/wake_word.cpp PROPERTIES
            OBJECT_DEPENDS "${KWS_RUNTIME}"
            COMPILE_DEFINITIONS "OPENSTATION_KWS_RUNTIME=\"${KWS_RUNTIME}\"")
    endif()

    target_include_directories(openstationd PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/include"
        "${CMAKE_CURRENT_BINARY_DIR}/generated"
    )

    target_compile_options(openstationd PRIVATE
        -O2
        -Wall
        -Wextra
        -Wno-unused-parameter
        -ffunction-sections
        -fdata-sections
    )

    target_link_options(openstationd PRIVATE
        -Wl,--gc-sections
    )

    if(OPENSTATION_PLATFORM_MIDI)
        target_compile_definitions(openstationd PRIVATE OPENSTATION_PLATFORM_MIDI=1)
        target_link_libraries(openstationd PRIVATE pthread)
        target_link_options(openstationd PRIVATE -static)
    endif()

    target_link_libraries(openstationd PRIVATE
        mbedtls
        mbedx509
        mbedcrypto
        webrtc_apm
        dl
        m
    )

    if(ANDROID)
    # Manual replay with the device's installed Max command model.
    add_executable(reply_stop_probe EXCLUDE_FROM_ALL
        tests/reply_stop_probe.cpp
        src/assistant/factory_speech.cpp
    )
    target_include_directories(reply_stop_probe PRIVATE src third_party/mbedtls/include)
    target_link_libraries(reply_stop_probe PRIVATE mbedcrypto log m)

    add_executable(openstation_bootlogod
        bootlogod/bootlogod.cpp
    )

    set_target_properties(openstation_bootlogod PROPERTIES
        OUTPUT_NAME "bootlogod"
    )

    target_compile_options(openstation_bootlogod PRIVATE
        -O2
        -Wall
        -Wextra
        -ffunction-sections
        -fdata-sections
    )

    target_link_options(openstation_bootlogod PRIVATE
        -static
        -Wl,--gc-sections
    )

    target_link_libraries(openstation_bootlogod PRIVATE
        m
    )
    endif()
endif()

if(OPENSTATION_BUILD_TESTS)
    include(CTest)
    enable_testing()

    function(openstation_add_test name)
        add_executable(${name} ${ARGN})
        target_include_directories(${name} PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mbedtls/include"
        )
        if(MSVC)
            target_compile_options(${name} PRIVATE /UNDEBUG /W4)
        else()
            target_compile_options(${name} PRIVATE -UNDEBUG -Wall -Wextra -Wno-unused-parameter)
        endif()
        if(OPENSTATION_ENABLE_SANITIZERS)
            target_compile_options(${name} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g)
            target_link_options(${name} PRIVATE -fsanitize=address,undefined)
        endif()
        add_test(NAME ${name} COMMAND ${name})
    endfunction()

    set(OPENSTATION_HEADER_ONLY_TESTS
        log_export_test
        volume_command_test
        wake_feedback_test
        dialogue_policy_test
        compound_command_test
        native_alarm_change_test
        conversation_context_test
        wake_interrupt_policy_test
        factory_policy_test
        factory_detection_test
        factory_vad_test
        wake_input_boundary_test
        live_trial_test
        live_standby_test
        live_catalogue_test
        grounded_command_test
        live_apps_test
        live_alarms_test
        live_actions_test
        room_light_test
        mic_capture_path_test
        alarm_stop_policy_test
        wake_recovery_test
        music_speech_gate_test
        music_router_test
        artist_request_test
        soundcloud_selection_test
        deepseek_voice_test
        music_reply_policy_test
        ws_extra_headers_test
        resampler_16_24_test
        assistant_voices_test
        barge_onset_buffer_test
        audio_engine_policy_test
        alarm_output_test
        native_alarms_test
        tv_widget_test
        tv_glance_test
        reply_caption_test
        realtime_standby_test
        tv_power_policy_test
        yandex_iot_test
        daemon_instance_lock_test
        aec_filter_test
        alsa_card_discovery_test
        alarm_schedule_test
        alsa_mixer_policy_test
        apk_path_test
        app_permission_policy_test
        apps_catalog_policy_test
        assistant_intents_test
        audio_recovery_policy_test
        dictation_policy_test
        framebuffer_pixel_test
        ha_client_test
        hardvol_policy_test
        hdmi_route_worker_test
        http_chunked_test
        http_origin_policy_test
        hwcomposer_patch_test
        json_min_test
        led_ring_policy_test
        listening_deadline_test
        live_turn_policy_test
        live_personas_test
        utf8_text_test
        face_styles_test
        alerts_logic_test
        local_address_test
        loopback_channels_test
        ota_health_test
        playback_gap_policy_test
        quick_media_commands_test
        video_request_test
        tv_video_test
        youtube_match_test
        remote_keys_test
        rtw_sdio_heal_test
        safe_mode_keys_test
        screen_animation_policy_test
        smart_dns_test
        soundcloud_music_test
        speaker_classifier_test
        external_media_session_test
        spotify_runtime_patch_test
        spotify_track_match_test
        startup_volume_policy_test
        sntp_packet_test
        timezone_db_test
        tiny_jpeg_test
        voice_gain_policy_test
        wake_word_policy_test
        wake_word_tokens_test
        zigbee_mqtt_test
        zigbee_probe_policy_test
        clarity_vx_f64_test
        pro_dynamics_f64_test
        room_calibration_f64_test
        wave1_4_regressions_test
    )
    foreach(t IN LISTS OPENSTATION_HEADER_ONLY_TESTS)
        openstation_add_test(${t} tests/${t}.cpp)
    endforeach()

    if(NOT ANDROID)
        openstation_add_test(live_helper_test tests/live_helper_test.cpp src/assistant/live_helper.cpp)
        target_compile_definitions(live_helper_test PRIVATE OPENSTATION_LIVE_HELPER_TEST=1)
    endif()
    openstation_add_test(tv_app_control_test tests/tv_app_control_test.cpp src/system/tv_app_control.cpp)
    openstation_add_test(grounded_search_test tests/grounded_search_test.cpp src/net/grounded_search.cpp)
    openstation_add_test(short_music_command_test tests/short_music_command_test.cpp
        src/assistant/gemini_live_parser.cpp src/assistant/assistant_catalog.cpp)
    openstation_add_test(live_event_gemini_parser_test tests/live_event_gemini_parser_test.cpp
        src/assistant/gemini_live_parser.cpp src/assistant/assistant_catalog.cpp)
    openstation_add_test(native_alarm_sound_test tests/native_alarm_sound_test.cpp
        src/assistant/assistant_catalog.cpp src/assistant/openai_realtime.cpp)
    openstation_add_test(openai_realtime_test tests/openai_realtime_test.cpp src/assistant/openai_realtime.cpp)
    openstation_add_test(golden_setup tests/tools/dump_legacy_setup.cpp src/assistant/assistant_catalog.cpp)
    set_tests_properties(golden_setup PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/..")
    find_program(OPENSTATION_NODE_EXECUTABLE NAMES node nodejs)
    if(OPENSTATION_NODE_EXECUTABLE)
        add_test(NAME web_search_sources_test
            COMMAND "${OPENSTATION_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/web_search_sources_test.cjs")
        set_tests_properties(web_search_sources_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/..")
        add_test(NAME yandex_home_web_test
            COMMAND "${OPENSTATION_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/yandex_home_web_test.cjs")
        set_tests_properties(yandex_home_web_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/..")
        add_test(NAME ota_install_ui_test
            COMMAND "${OPENSTATION_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ota_install_ui_test.cjs")
        set_tests_properties(ota_install_ui_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/..")
        add_test(NAME plugin_install_ui_test
            COMMAND "${OPENSTATION_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/plugin_install_ui_test.cjs")
        set_tests_properties(plugin_install_ui_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/..")
        add_test(NAME local_ha_test
            COMMAND "${OPENSTATION_NODE_EXECUTABLE}" --test "${CMAKE_CURRENT_SOURCE_DIR}/tests/local_ha_test.js")
        set_tests_properties(local_ha_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/..")
    endif()

    openstation_add_test(room_measurement_test tests/room_measurement_test.cpp)
    openstation_add_test(stability_test
        tests/stability_test.cpp
        src/config.cpp
    )
    target_link_libraries(stability_test PRIVATE mbedcrypto m)

    openstation_add_test(connect_test tests/connect_test.cpp src/config.cpp)
    openstation_add_test(native_vqe_config_test tests/native_vqe_config_test.cpp src/config.cpp)
    openstation_add_test(persona_settings_test tests/persona_settings_test.cpp src/plugins/live_personas_plugin.cpp)
    openstation_add_test(native_wake_dispatcher_test tests/native_wake_dispatcher_test.cpp)
    find_package(Threads REQUIRED)
    target_link_libraries(native_wake_dispatcher_test PRIVATE Threads::Threads)
    openstation_add_test(smart_home_test tests/smart_home_test.cpp src/system/smart_home.cpp)
    openstation_add_test(local_commands_test tests/local_commands_test.cpp src/config.cpp)
    openstation_add_test(assistant_personality_config_test
        tests/assistant_personality_config_test.cpp
        src/config.cpp
    )
    if(APPLE)
        # Config validation calls canonical_a11y_component. Keep the parser
        # and strip unused Android service code in all config host tests.
        foreach(config_test IN ITEMS assistant_personality_config_test stability_test connect_test
                                     native_vqe_config_test local_commands_test)
            target_sources(${config_test} PRIVATE src/system/accessibility_guard.cpp)
            target_link_options(${config_test} PRIVATE "-Wl,-dead_strip")
        endforeach()
    endif()

    openstation_add_test(volume_display_test
        tests/volume_display_test.cpp
        src/plugins/volume_display_plugin.cpp
        src/hw/stock_volume_animation.cpp
    )
    openstation_add_test(volume_curve_test
        tests/volume_curve_test.cpp
        src/plugins/volume_curve_plugin.cpp
    )

    openstation_add_test(zigbee_protocol_test
        tests/zigbee_protocol_test.cpp
    )
    if(MSVC)
        target_link_libraries(zigbee_protocol_test PRIVATE mbedcrypto)
    else()
        target_link_libraries(zigbee_protocol_test PRIVATE mbedcrypto m)
    endif()

    if(UNIX AND NOT APPLE)
        openstation_add_test(zigbee_button_test tests/zigbee_button_test.cpp src/zigbee/zigbee_manager.cpp)
        target_link_libraries(zigbee_button_test PRIVATE mbedcrypto m)
        openstation_add_test(zigbee_color_test tests/zigbee_color_test.cpp src/zigbee/zigbee_manager.cpp)
        target_link_libraries(zigbee_color_test PRIVATE mbedcrypto m)
        openstation_add_test(mqtt_bridge_test
            tests/mqtt_bridge_test.cpp
            src/net/mqtt_client.cpp
        )
        openstation_add_test(framebuffer_scroll_test
            tests/framebuffer_scroll_test.cpp
            src/hw/framebuffer_hw.cpp
            src/hw/stock_volume_animation.cpp
        )
        target_link_libraries(framebuffer_scroll_test PRIVATE m)

        openstation_add_test(webrtc_apm_filter_test
            tests/webrtc_apm_filter_test.cpp
            src/hw/webrtc_apm_filter.cpp
        )
        target_link_libraries(webrtc_apm_filter_test PRIVATE webrtc_apm m)

        if(ANDROID OR OPENSTATION_PLATFORM_MIDI)
            openstation_add_test(audio_capture_test
                tests/audio_capture_test.cpp
                src/hw/audio_engine.cpp
                src/hw/webrtc_apm_filter.cpp
            )
            target_link_libraries(audio_capture_test PRIVATE webrtc_apm dl m)

            # Manual, audible test. Never run as part of ctest.
            add_executable(audio_acoustic_probe EXCLUDE_FROM_ALL
                tests/audio_acoustic_probe.cpp
                src/hw/audio_engine.cpp
                src/hw/webrtc_apm_filter.cpp
            )
            target_include_directories(audio_acoustic_probe PRIVATE src third_party)
            target_link_libraries(audio_acoustic_probe PRIVATE webrtc_apm dl m)
        endif()

        openstation_add_test(timer_manager_test
            tests/timer_manager_test.cpp
            src/assistant/timer_manager.cpp
        )
        find_package(Threads REQUIRED)
        target_link_libraries(timer_manager_test PRIVATE Threads::Threads)

        openstation_add_test(wyoming_handshake_test
            tests/wyoming_handshake_test.cpp
            src/wyoming/wyoming_server.cpp
        )
        target_link_libraries(wyoming_handshake_test PRIVATE Threads::Threads)

        openstation_add_test(pulsar_protocol_test tests/pulsar_protocol_test.cpp)
        target_include_directories(pulsar_protocol_test PRIVATE src/pulsar)
        openstation_add_test(pulsar_config_test tests/pulsar_config_test.cpp src/config.cpp)
        openstation_add_test(pulsar_lan_test tests/pulsar_lan_test.cpp src/pulsar/pulsar_lan.cpp)
        openstation_add_test(pulsar_wake_test
            tests/pulsar_wake_test.cpp
            src/assistant/giga_ezh_spotter.cpp
        src/assistant/giga_am_asr.cpp
            src/assistant/wake_word.cpp
            src/pulsar/pulsar_lan.cpp
            src/pulsar/pulsar_wake.cpp
            src/wyoming/wyoming_server.cpp
        )
        foreach(t pulsar_lan_test pulsar_wake_test)
            target_include_directories(${t} PRIVATE src/pulsar)
            target_compile_definitions(${t} PRIVATE PULSAR_LAN_TEST_LOOPBACK)
            target_link_libraries(${t} PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
            set_tests_properties(${t} PROPERTIES RESOURCE_LOCK pulsar_loopback TIMEOUT 30)
        endforeach()

        openstation_add_test(plugin_manager_test
            tests/plugin_manager_test.cpp
            src/plugins/plugin_manager.cpp
            src/net/http_client.cpp
        )
        target_link_libraries(plugin_manager_test PRIVATE mbedtls mbedx509 mbedcrypto Threads::Threads)

        openstation_add_test(plugin_install_regression_test
            tests/plugin_install_regression_test.cpp
            src/plugins/plugin_manager.cpp
            src/net/http_client.cpp
        )
        target_link_libraries(plugin_install_regression_test PRIVATE mbedtls mbedx509 mbedcrypto Threads::Threads)

        openstation_add_test(plugin_host_test
            tests/plugin_host_test.cpp
            src/plugins/plugin_manager.cpp
            src/net/http_client.cpp
        )
        target_link_libraries(plugin_host_test PRIVATE mbedtls mbedx509 mbedcrypto Threads::Threads)

        openstation_add_test(plugins_integration_test
            tests/plugins_integration_test.cpp
            src/plugins/plugin_manager.cpp
            src/plugins/live_personas_plugin.cpp
            src/plugins/alerts_plugin.cpp
            src/net/http_client.cpp
        )
        target_link_libraries(plugins_integration_test PRIVATE mbedtls mbedx509 mbedcrypto Threads::Threads)

        openstation_add_test(dsp_plugin_test
            tests/dsp_plugin_test.cpp
            src/plugins/dsp_plugin.cpp
            src/plugins/plugin_manager.cpp
            src/net/http_client.cpp
        )
        target_link_libraries(dsp_plugin_test PRIVATE mbedtls mbedx509 mbedcrypto Threads::Threads)

        openstation_add_test(internet_radio_test
            tests/internet_radio_test.cpp
            src/net/internet_radio.cpp
            src/net/http_client.cpp
        )
        target_link_libraries(internet_radio_test PRIVATE mbedtls mbedx509 mbedcrypto Threads::Threads)

        foreach(t spotify_live_state_test spotify_voice_search_test)
            openstation_add_test(${t}
                tests/${t}.cpp
                src/net/spotify_music.cpp
                src/net/http_client.cpp
                src/assistant/proxy_selector.cpp
                src/assistant/tls_ws_client.cpp
                src/system/station_helpers.cpp
            )
            target_link_libraries(${t} PRIVATE mbedtls mbedx509 mbedcrypto Threads::Threads)
        endforeach()

        openstation_add_test(pcm_duck_proxy_test
            tests/pcm_duck_proxy_test.cpp
        )

        openstation_add_test(agent_runner_test
            tests/agent_runner_test.cpp
            src/assistant/agent_runner.cpp
            src/assistant/assistant_catalog.cpp
            src/net/http_client.cpp
            src/system/station_helpers.cpp
            src/assistant/proxy_selector.cpp
            src/assistant/tls_ws_client.cpp
        )
        target_link_libraries(agent_runner_test PRIVATE mbedtls mbedx509 mbedcrypto Threads::Threads)

        openstation_add_test(chatgpt_oauth_test
            tests/chatgpt_oauth_test.cpp
            src/assistant/chatgpt_oauth.cpp
            src/assistant/openai_realtime.cpp
            src/assistant/proxy_selector.cpp
            src/assistant/tls_ws_client.cpp
            src/net/http_client.cpp
            src/system/station_helpers.cpp
        )
        target_link_libraries(chatgpt_oauth_test PRIVATE mbedtls mbedx509 mbedcrypto Threads::Threads)

        openstation_add_test(hdmi_max_route_test
            ../extras/hdmi-max/route_test.cpp
        )
        target_link_libraries(hdmi_max_route_test PRIVATE Threads::Threads)
    endif()
endif()
