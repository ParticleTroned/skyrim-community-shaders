set(_plugin_load_test_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/plugin-load")
add_custom_command(
    OUTPUT "${_plugin_load_test_dir}/plugin_load_under_test.h"
        "${_plugin_load_test_dir}/commonlib_trampoline_under_test.h"
    COMMAND
        "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_plugin_load_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_plugin_load.cmake"
    DEPENDS src/XSEPlugin.cpp tests/extract_plugin_load.cmake
        extern/CommonLibSSE-NG/src/SKSE/API.cpp
    VERBATIM
)
add_controller_test(plugin_load_test PluginLoad tests/plugin_load_test.cpp)
foreach(_startup_case RANGE 1 5)
    add_test(NAME PluginLoad${_startup_case} COMMAND plugin_load_test ${_startup_case})
    set_tests_properties(PluginLoad${_startup_case} PROPERTIES LABELS "ControllerTests")
endforeach()
target_sources(
    plugin_load_test
    PRIVATE "${_plugin_load_test_dir}/plugin_load_under_test.h"
        "${_plugin_load_test_dir}/commonlib_trampoline_under_test.h"
)
target_include_directories(plugin_load_test PRIVATE "${_plugin_load_test_dir}")

# Exercise DLL initialization and shutdown outside the game, including global destructors.
file(MAKE_DIRECTORY "${_plugin_load_test_dir}")
add_executable(
    plugin_query_test EXCLUDE_FROM_ALL
    tools/dll-load-smoke/host.cpp tools/dll-load-smoke/host.rc
)
target_compile_features(plugin_query_test PRIVATE cxx_std_20)
add_dependencies(plugin_query_test ${PROJECT_NAME})
add_test(NAME PluginQuery COMMAND plugin_query_test "$<TARGET_FILE:${PROJECT_NAME}>")
set_tests_properties(
    PluginQuery
    PROPERTIES LABELS "ControllerTests" TIMEOUT 20 WORKING_DIRECTORY "${_plugin_load_test_dir}"
)
