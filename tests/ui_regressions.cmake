set(_ui_regression_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/ui-regressions")
set(_ui_regression_headers)
foreach(name IN ITEMS json_read unique_json settings_migration spid_parse editor_id_storage editor_id_find editor_id_hooks editor_id_lookup widget_editor_id)
    list(APPEND _ui_regression_headers "${_ui_regression_dir}/ui_${name}.h")
endforeach()
foreach(name IN ITEMS wand_types wand_pose vr_runtime_state vr_trigger_release vr_input_mappings vr_navigation_release vr_scroll_types vr_scroll_refresh vr_scroll_poll vr_cursor_delta vr_scroll vr_input_release escape input_queue input_queue_finish input_queue_push markers editor_serialization editor_persistence editor_settings header_button docked_icon_size docked_header theme_save atomic_write filename blur_initialization blur_lifecycle)
    list(APPEND _ui_regression_headers "${_ui_regression_dir}/ui_${name}.h")
endforeach()
foreach(name IN ITEMS header_backing header_sizes header_right_inset stable_header)
    list(APPEND _ui_regression_headers "${_ui_regression_dir}/ui_${name}.h")
endforeach()
add_custom_command(
    OUTPUT ${_ui_regression_headers}
    COMMAND "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_ui_regression_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_ui_regressions.cmake"
    DEPENDS src/Features/VR/WandPointing.cpp src/Features/VR/Input.cpp src/Menu.cpp
        src/CSEditor/EditorWindow.cpp src/CSEditor/EditorWindow.h src/CSEditor/Widget.h src/Menu/MenuHeaderRenderer.cpp
        src/Menu/ThemeManager.cpp src/Menu/BackgroundBlur.cpp src/Utils/FileSystem.cpp src/Utils/VRUtils.cpp
        src/Utils/Form.cpp src/Utils/EditorIDCache.cpp src/SettingsSerialization.cpp
        tests/extract_ui_regressions.cmake tests/extract_source_region.cmake
    VERBATIM
)
add_custom_target(ui_regression_sources DEPENDS ${_ui_regression_headers})
add_controller_test(editor_id_cache_test EditorIDCache tests/editor_id_cache_test.cpp)
add_controller_test(editor_id_lookup_test EditorIDLookup tests/editor_id_lookup_test.cpp)
foreach(target IN ITEMS editor_id_cache_test editor_id_lookup_test)
    add_dependencies(${target} ui_regression_sources)
    target_include_directories(${target} PRIVATE "${_ui_regression_dir}" "${PROJECT_SOURCE_DIR}/src")
endforeach()
add_test(NAME EditorIDLookupAE COMMAND editor_id_lookup_test ae)
set_tests_properties(EditorIDLookupAE PROPERTIES LABELS "ControllerTests")
add_controller_test(ui_input_regression_test UIInputRegression tests/ui_input_regression_test.cpp)
add_controller_test(vr_menu_scroll_test VRMenuScroll tests/vr_menu_scroll_test.cpp)
add_controller_test(ui_persistence_regression_test UIPersistenceRegression tests/ui_persistence_regression_test.cpp)
foreach(target IN ITEMS ui_input_regression_test ui_persistence_regression_test vr_menu_scroll_test)
    add_dependencies(${target} ui_regression_sources)
    target_include_directories(${target} PRIVATE "${_ui_regression_dir}")
    target_link_libraries(${target} PRIVATE imgui::imgui nlohmann_json::nlohmann_json)
endforeach()
add_controller_test(device_context_state_test DeviceContextState tests/device_context_state_test.cpp)
target_include_directories(device_context_state_test PRIVATE "${RENDERDOC_INCLUDE_DIRS}")
target_link_libraries(device_context_state_test PRIVATE d3d11 d3dcompiler dxguid runtimeobject)
add_test(NAME DeviceContextManualState COMMAND device_context_state_test --manual)
set_tests_properties(DeviceContextManualState PROPERTIES LABELS "ControllerTests")
mark_shader_compile_tests(DeviceContextState DeviceContextManualState)
add_controller_test(renderdoc_frame_capture_test RenderDocStereoCapture tests/renderdoc_frame_capture_test.cpp)
add_d3d_test(device_context_hook_test DeviceContextHook tests/device_context_hook_test.cpp)
target_include_directories(device_context_hook_test PRIVATE ${DETOURS_INCLUDE_DIRS})
target_compile_definitions(device_context_hook_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(device_context_hook_test PRIVATE ${DETOURS_LIBRARY} windowsapp.lib)
add_test(NAME DeviceContextHookVTable COMMAND device_context_hook_test vtable)
add_test(NAME DeviceContextHookClone COMMAND device_context_hook_test clone)
add_test(NAME DeviceContextHookPublicationFailure COMMAND device_context_hook_test publication_failure)
set_tests_properties(DeviceContextHookVTable DeviceContextHookClone DeviceContextHookPublicationFailure PROPERTIES
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" LABELS "ControllerTests" TIMEOUT 60)

add_controller_test(background_blur_initialization_test BackgroundBlurInitialization tests/background_blur_initialization_test.cpp)
add_dependencies(background_blur_initialization_test ui_regression_sources)
target_include_directories(background_blur_initialization_test PRIVATE "${_ui_regression_dir}")
target_compile_definitions(background_blur_initialization_test PRIVATE CSX_BLUR_SHADER_DIR="${PROJECT_SOURCE_DIR}/package/Shaders/Menu")
target_link_libraries(background_blur_initialization_test PRIVATE d3d11 d3dcompiler dxguid runtimeobject)
mark_shader_compile_tests(BackgroundBlurInitialization)
