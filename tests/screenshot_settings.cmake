set(_api_discovery_test_dir
    "${CMAKE_CURRENT_BINARY_DIR}/generated/api-discovery"
)
set(_api_discovery_header
    "${_api_discovery_test_dir}/api_discovery_under_test.h"
)
add_custom_command(
    OUTPUT "${_api_discovery_header}"
    COMMAND
        "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_api_discovery_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_api_discovery.cmake"
    DEPENDS src/XSEPlugin.cpp tests/extract_api_discovery.cmake
    VERBATIM
)
add_controller_test(api_discovery_lifecycle_test ApiDiscoveryLifecycle tests/api_discovery_lifecycle_test.cpp)
target_sources(api_discovery_lifecycle_test PRIVATE "${_api_discovery_header}")
target_include_directories(
    api_discovery_lifecycle_test
    PRIVATE "${_api_discovery_test_dir}"
)

include("${PROJECT_SOURCE_DIR}/tests/plugin_load.cmake")

set(_screenshot_settings_test_dir
    "${CMAKE_CURRENT_BINARY_DIR}/generated/screenshot-settings"
)
set(_screenshot_settings_headers
    "${_screenshot_settings_test_dir}/screenshot_settings_types.h"
    "${_screenshot_settings_test_dir}/screenshot_settings_under_test.h"
    "${_screenshot_settings_test_dir}/screenshot_build_limits.h"
    "${_screenshot_settings_test_dir}/screenshot_build_admission.h"
    "${_screenshot_settings_test_dir}/menu_hotkey_settings.h"
    "${_screenshot_settings_test_dir}/menu_hotkeys_under_test.h"
    "${_screenshot_settings_test_dir}/menu_hotkey_keydown_under_test.h"
)
add_custom_command(
    OUTPUT ${_screenshot_settings_headers}
    COMMAND
        "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_screenshot_settings_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_screenshot_settings.cmake"
    DEPENDS
        src/Features/ScreenshotApi.cpp
        src/Features/ScreenshotApi.h
        src/Features/ScreenshotFeature.cpp
        src/Features/ScreenshotFeature.h
        src/Features/RenderDoc.cpp
        src/Menu.cpp
        src/Menu.h
        tests/extract_screenshot_settings.cmake
    VERBATIM
)
add_custom_target(screenshot_settings_headers DEPENDS ${_screenshot_settings_headers})
foreach(_variant IN ITEMS production devbench)
    set(_target screenshot_settings_test)
    set(_test ScreenshotSettings)
    if(_variant STREQUAL "devbench")
        set(_target screenshot_settings_devbench_test)
        set(_test ScreenshotSettingsDevBench)
    endif()
    add_controller_test(${_target} ${_test} tests/screenshot_settings_test.cpp)
    add_dependencies(${_target} screenshot_settings_headers)
    target_include_directories(${_target} PRIVATE "${_screenshot_settings_test_dir}")
    target_link_libraries(${_target} PRIVATE nlohmann_json::nlohmann_json magic_enum::magic_enum)
    # The extracted production path uses u8path with deprecation warnings disabled.
    target_compile_definitions(${_target} PRIVATE _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING NOMINMAX WIN32_LEAN_AND_MEAN)
    if(_variant STREQUAL "devbench")
        target_compile_definitions(${_target} PRIVATE DEVBENCH_BRIDGE_ENABLED)
    endif()
endforeach()

set(_framing_header "${_screenshot_settings_test_dir}/screenshot_framing_under_test.h")
add_custom_command(
    OUTPUT "${_framing_header}"
    COMMAND
        "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_screenshot_settings_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_screenshot_framing.cmake"
    DEPENDS src/Features/ScreenshotFeature.cpp tests/extract_screenshot_framing.cmake
    VERBATIM
)
add_controller_test(screenshot_framing_test ScreenshotFraming tests/screenshot_framing_test.cpp)
add_controller_test(screenshot_framing_policy_test ScreenshotFramingPolicy tests/screenshot_framing_policy_test.cpp)
target_sources(screenshot_framing_test PRIVATE "${_framing_header}")
target_include_directories(
    screenshot_framing_test
    PRIVATE "${_screenshot_settings_test_dir}"
            "${PROJECT_SOURCE_DIR}/extern/CommonLibSSE-NG/extern/openvr/headers"
)
target_link_libraries(screenshot_framing_test PRIVATE Microsoft::DirectXTex ole32 windowscodecs)
