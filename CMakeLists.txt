cmake_minimum_required(VERSION 4.2)
cmake_policy(SET CMP0116 NEW)
set(CMAKE_POLICY_WARNING_CMP0116 OFF)

# The bridge is optional at build time and inert when the devbench SKSE host is
# absent. Select the manifest feature before project() loads the vcpkg toolchain.
option(
    DEVBENCH_BRIDGE
    "Expose render-scale iteration controls through the devbench MCP host"
    OFF
)
if(DEVBENCH_BRIDGE)
    list(APPEND VCPKG_MANIFEST_FEATURES "devbench-bridge")
endif()

if(
    CMAKE_BINARY_DIR MATCHES [[[/\\]build[/\\]AIO-Release$]]
    OR (DEFINED ENABLE_SKYRIM_VR AND NOT ENABLE_SKYRIM_VR)
)
    set(_CSX_VERSION_DEFAULT "3.15-SE")
else()
    set(_CSX_VERSION_DEFAULT "3.22-VR")
endif()

# Automatic regeneration retains the previous preset. Older local caches
# with a nonzero patch used the mapped VR line.
if(
    CSX_VERSION
        STREQUAL
        "${CMAKE_PROJECT_VERSION_MAJOR}.${CMAKE_PROJECT_VERSION_MINOR}-VR"
    AND NOT CSX_VERSION STREQUAL _CSX_VERSION_DEFAULT
    AND _CSX_VERSION_DEFAULT MATCHES "-VR$"
    AND NOT CSX_RELEASE_VERSION
    AND NOT CSX_TEST_BUILD
    AND (
        CSX_VERSION STREQUAL _CSX_PREVIOUS_DEFAULT
        OR (
            NOT DEFINED _CSX_PREVIOUS_DEFAULT
            AND CMAKE_PROJECT_VERSION_PATCH GREATER 0
        )
    )
)
    unset(CSX_VERSION CACHE)
endif()
set(_CSX_PREVIOUS_DEFAULT
    "${_CSX_VERSION_DEFAULT}"
    CACHE INTERNAL
    "Last CSX default compatibility line."
)
set(CSX_VERSION
    "${_CSX_VERSION_DEFAULT}"
    CACHE STRING
    "Display version for Community Shaders Expanded."
)
if(NOT CSX_VERSION MATCHES [[^([0-9]+)\.([0-9]+)-(SE|VR)$]])
    message(
        FATAL_ERROR
        "CSX_VERSION must use the <major>.<minor>-<SE|VR> format."
    )
endif()
set(CSX_RUNTIME "${CMAKE_MATCH_3}")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/ReleaseVersion.cmake")
csx_resolve_local_version(
    "${CMAKE_CURRENT_LIST_DIR}/version/local-build.json"
    "${CSX_VERSION}" _CSX_PROJECT_VERSION
)
set(CSX_RELEASE_VERSION
    ""
    CACHE STRING
    "Stable version supplied by release automation."
)
if(NOT "${CSX_RELEASE_VERSION}" STREQUAL "")
    csx_resolve_release_version(
        "${CSX_RELEASE_VERSION}" "${CSX_VERSION}"
        _CSX_PROJECT_VERSION _CSX_RELEASE_LABEL
    )
endif()

# Test distributions carry an independently allocated build identity. Persist
# the numeric plugin version without the test identifier in settings and caches.
set(CSX_TEST_BUILD
    ""
    CACHE STRING
    "Optional test distribution identity, for example RC218-2026-09-07."
)
include("${CMAKE_CURRENT_LIST_DIR}/cmake/TestBuildVersion.cmake")
csx_parse_test_build(
    "${CSX_TEST_BUILD}"
    CSX_TEST_BUILD_NUMBER
    CSX_TEST_BUILD_DATE
)
if(NOT "${CSX_TEST_BUILD}" STREQUAL "")
    if(NOT "${CSX_RELEASE_VERSION}" STREQUAL "")
        message(
            FATAL_ERROR
            "Release and test-build identities cannot be combined."
        )
    endif()
    set(CSX_BUILD_VERSION
        "${CSX_VERSION} ${CSX_TEST_BUILD_NUMBER} (${CSX_TEST_BUILD_DATE})"
    )
elseif(NOT "${CSX_RELEASE_VERSION}" STREQUAL "")
    set(CSX_BUILD_VERSION "${_CSX_RELEASE_LABEL}")
else()
    set(CSX_BUILD_VERSION "${_CSX_PROJECT_VERSION}-${CSX_RUNTIME}")
endif()
set(CSX_PLUGIN_VERSION "CSX ${_CSX_PROJECT_VERSION}-${CSX_RUNTIME}")
set(CSX_BUILD_LABEL "CSX ${CSX_BUILD_VERSION}")
option(CSX_APPEND_COMMIT "Append the source commit to display build labels" OFF)

project(
    # gersemi: ignore
    CommunityShaders
    VERSION "${_CSX_PROJECT_VERSION}"
    DESCRIPTION "Community Shaders Expanded (CSX)"
    LANGUAGES CXX
)

set(CSX_PACKAGE_NAME "CSX")
set(PLUGIN_LOG_NAME "CSX")

# default install path
if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set_property(
        CACHE CMAKE_INSTALL_PREFIX
        PROPERTY VALUE "${CMAKE_CURRENT_BINARY_DIR}/aio"
    )
endif()

# Reject incomplete runtime payloads before any install action can alter staging.
set(CSX_RUNTIME_INSTALL_GUARD
    "${CMAKE_CURRENT_BINARY_DIR}/runtime_payload_install_guard.cmake"
)
install(SCRIPT "${CSX_RUNTIME_INSTALL_GUARD}" ALL_COMPONENTS)

# Register the destructive reset before dependency subdirectories can emit install actions.
set(AIO_DIR "${CMAKE_CURRENT_BINARY_DIR}/aio")
install(
    CODE
        "
    if(NOT \"\${CMAKE_INSTALL_PREFIX}\" STREQUAL \"${AIO_DIR}\")
        message(FATAL_ERROR
            \"Refusing to install: --prefix must be \\\"${AIO_DIR}\\\" \"
            \"(got \\\"\${CMAKE_INSTALL_PREFIX}\\\"). This target recursively \"
            \"deletes its entire --prefix directory before staging the AIO \"
            \"package, so it must never be pointed at a live game install. \"
            \"Use BuildRelease.bat <PRESET>-WITH-AUTO-DEPLOYMENT or the \"
            \"DEPLOY_ALL/COPY_SHADERS targets to deploy to a game folder.\")
    endif()
    file(REMOVE_RECURSE \"\${CMAKE_INSTALL_PREFIX}\")
"
)

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")

# ########################################################################################################################
# ## Build options
# ########################################################################################################################
message("Options:")
option(
    AUTO_PLUGIN_DEPLOYMENT
    "Copy the build output and addons to env:CommunityShadersOutputDir."
    OFF
)
option(
    ZIP_TO_DIST
    "Zip the base mod and addons to their own 7z file in dist."
    ON
)
option(
    AIO_ZIP_TO_DIST
    "Zip the base mod and addons to a AIO 7z file in dist."
    ON
)
option(
    SKIP_RUNTIME_DOWNLOADS
    "Skip upscaler runtime downloads/extraction for DLL-only development. Missing payloads prevent runtime installation and packaging."
    OFF
)
option(TRACY_SUPPORT "Enable support for tracy profiler" OFF)
option(NVPERF_SUPPORT "Build developer-only NVIDIA D3D11 hardware counters" OFF)
option(
    CSX_GPU_CRASH_LOGGING
    "Enable GPU crash diagnostics at startup in developer builds"
    OFF
)
if(CSX_GPU_CRASH_LOGGING AND NOT DEVBENCH_BRIDGE)
    message(
        FATAL_ERROR
        "CSX_GPU_CRASH_LOGGING requires DEVBENCH_BRIDGE=ON; crash diagnostics are developer-only"
    )
endif()
set(NVPERF_SDK_ROOT
    ""
    CACHE PATH
    "Nsight Perf SDK directory containing include/nvperf_host.h"
)
if(NVPERF_SUPPORT AND NOT DEVBENCH_BRIDGE)
    message(
        FATAL_ERROR
        "NVPERF_SUPPORT requires DEVBENCH_BRIDGE=ON; hardware counters are developer-only"
    )
endif()
option(
    BUILD_SHADER_TESTS
    "Build shader unit tests (runs automatically before packaging)"
    ON
)
option(
    BUILD_CONTROLLER_TESTS
    "Build dependency-free controller state regression tests"
    OFF
)
option(
    CSX_REQUIRE_CLEAN_PROVENANCE
    "Reject DLL builds from dirty sources or mismatched/dirty submodules"
    OFF
)
option(
    SHADER_VALIDATION_INCLUDE_NON_SHIPPED_FEATURES
    "Stage non-shipped feature shaders for the validation-only prepare_shaders target."
    OFF
)
option(
    AIO_EXCLUDE_HIDDEN_FEATURE_PACKAGES
    "Exclude feature packages hidden from user-facing feature lists from AIO and package outputs."
    OFF
)
set(AIO_EXCLUDED_FEATURE_PACKAGES
    ""
    CACHE STRING
    "Additional semicolon-separated feature package directories to exclude from AIO and package outputs."
)
set(AIO_NON_SHIPPED_FEATURE_PACKAGES "Wetness Effects")
message("\tAuto plugin deployment: ${AUTO_PLUGIN_DEPLOYMENT}")
message("\tZip to dist: ${ZIP_TO_DIST}")
message("\tAIO Zip to dist: ${AIO_ZIP_TO_DIST}")
message("\tSkip runtime downloads: ${SKIP_RUNTIME_DOWNLOADS}")
message("\tTracy profiler: ${TRACY_SUPPORT}")
message("\tGPU crash logging: ${CSX_GPU_CRASH_LOGGING}")
message("\tShader tests: ${BUILD_SHADER_TESTS}")
message("\tController tests: ${BUILD_CONTROLLER_TESTS}")
message(
    "\tExclude hidden AIO feature packages: ${AIO_EXCLUDE_HIDDEN_FEATURE_PACKAGES}"
)
message(
    "\tAdditional excluded AIO feature packages: ${AIO_EXCLUDED_FEATURE_PACKAGES}"
)
message(
    "\tNon-shipped AIO feature packages: ${AIO_NON_SHIPPED_FEATURE_PACKAGES}"
)

# #######################################################################################################################
# # Build version info from git
# #######################################################################################################################
find_package(Git QUIET)
if(GIT_FOUND)
    execute_process(
        COMMAND ${GIT_EXECUTABLE} describe --tags --dirty --always
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        OUTPUT_VARIABLE GIT_DESCRIBE
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
else()
    set(GIT_DESCRIBE "unknown")
endif()
message("\tConfigure-time build version: ${GIT_DESCRIBE}")
message("\tCommunity Shaders Expanded version: ${CSX_BUILD_LABEL}")

# #######################################################################################################################
# # Add CMake features
# #######################################################################################################################
include(XSEPlugin)

# CommonLib resolves runtime defaults; every VR-capable DLL includes the guard.
set(CSX_NVIDIA_BINDING_WORKAROUND
    "${ENABLE_SKYRIM_VR}"
    CACHE INTERNAL
    "Include the verified NVIDIA VR binding workaround"
    FORCE
)

# Refresh provenance immediately before every DLL compilation. This is an
# always-run target by design: configure-time git metadata becomes stale after
# a checkout, submodule update, or local edit in an existing build directory.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ControlCatalog.cmake")
set(CSX_PROVENANCE_SCRIPT "${CMAKE_SOURCE_DIR}/tools/build_provenance.py")
set(CSX_PROVENANCE_DIR
    "${CMAKE_CURRENT_BINARY_DIR}/generated/BuildProvenance/$<CONFIG>"
)
set(CSX_PROVENANCE_HEADER "${CSX_PROVENANCE_DIR}/BuildProvenance.generated.h")
set(CSX_PROVENANCE_BASE_MANIFEST
    "${CSX_PROVENANCE_DIR}/CSX.BuildManifest.base.json"
)
set(CSX_PROVENANCE_FINAL_MANIFEST
    "$<TARGET_FILE_DIR:${PROJECT_NAME}>/CSX.BuildManifest.json"
)
set(_CSX_PROVENANCE_CLEAN_ARG)
if(CSX_REQUIRE_CLEAN_PROVENANCE)
    set(_CSX_PROVENANCE_CLEAN_ARG --require-clean)
endif()
add_custom_target(
    refresh_build_provenance
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CSX_PROVENANCE_DIR}"
    COMMAND
        "${Python3_EXECUTABLE}" "${CSX_PROVENANCE_SCRIPT}" generate --source-dir
        "${CMAKE_SOURCE_DIR}" --output-header "${CSX_PROVENANCE_HEADER}"
        --output-manifest "${CSX_PROVENANCE_BASE_MANIFEST}" --runtime
        "${CSX_RUNTIME}" --plugin-version "${CSX_PLUGIN_VERSION}"
        --configuration "$<CONFIG>" --artifact-name
        "$<TARGET_FILE_NAME:${PROJECT_NAME}>" --compiler-id
        "${CMAKE_CXX_COMPILER_ID}" --compiler-version
        "${CMAKE_CXX_COMPILER_VERSION}" --compiler-path "${CMAKE_CXX_COMPILER}"
        --generator "${CMAKE_GENERATOR}" --generator-platform
        "${CMAKE_GENERATOR_PLATFORM}" --generator-toolset
        "${CMAKE_GENERATOR_TOOLSET}" --windows-sdk-version
        "${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}" --cmake-version
        "${CMAKE_VERSION}" --target-triplet "${VCPKG_TARGET_TRIPLET}"
        --toolchain-file "${CMAKE_TOOLCHAIN_FILE}" --overlay-dir
        "${VCPKG_OVERLAY_PORTS}" --build-option
        "DEVBENCH_BRIDGE=${DEVBENCH_BRIDGE}" --build-option
        "CSX_RELEASE_VERSION=${CSX_RELEASE_VERSION}" --build-option
        "CSX_APPEND_COMMIT=$<BOOL:${CSX_APPEND_COMMIT}>" --build-option
        "TRACY_SUPPORT=${TRACY_SUPPORT}" --build-option
        "NVPERF_SUPPORT=${NVPERF_SUPPORT}" --build-option
        "CSX_GPU_CRASH_LOGGING=${CSX_GPU_CRASH_LOGGING}" --build-option
        "CSX_NVIDIA_BINDING_WORKAROUND=${CSX_NVIDIA_BINDING_WORKAROUND}"
        --build-option "ENABLE_SKYRIM_AE=${ENABLE_SKYRIM_AE}" --build-option
        "ENABLE_SKYRIM_SE=${ENABLE_SKYRIM_SE}" --build-option
        "ENABLE_SKYRIM_VR=${ENABLE_SKYRIM_VR}" --build-option
        "MSVC_RUNTIME=${CMAKE_MSVC_RUNTIME_LIBRARY}"
        ${_CSX_PROVENANCE_CLEAN_ARG}
    VERBATIM
    COMMENT "Refreshing canonical CSX build provenance"
)
add_dependencies(${PROJECT_NAME} refresh_build_provenance)
target_include_directories(${PROJECT_NAME} PRIVATE "${CSX_PROVENANCE_DIR}")
add_custom_command(
    TARGET ${PROJECT_NAME}
    POST_BUILD
    COMMAND
        "${Python3_EXECUTABLE}" "${CSX_PROVENANCE_SCRIPT}" finalize
        --base-manifest "${CSX_PROVENANCE_BASE_MANIFEST}" --artifact
        "$<TARGET_FILE:${PROJECT_NAME}>" --output-manifest
        "${CSX_PROVENANCE_FINAL_MANIFEST}"
    VERBATIM
    COMMENT "Binding CSX build manifest to linked DLL"
)

# #######################################################################################################################
# # Find dependencies
# #######################################################################################################################
find_path(BSHOSHANY_THREAD_POOL_INCLUDE_DIRS "BS_thread_pool.hpp")
find_package(magic_enum CONFIG REQUIRED)
find_package(xbyak CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)
find_package(EASTL CONFIG REQUIRED)
find_package(directxtk CONFIG REQUIRED)
find_package(directxtex CONFIG REQUIRED)
find_path(CLIB_UTIL_INCLUDE_DIRS "ClibUtil/utils.hpp")
find_package(pystring CONFIG REQUIRED)
find_package(cppwinrt CONFIG REQUIRED)
find_package(unordered_dense CONFIG REQUIRED)
find_package(efsw CONFIG REQUIRED)
find_package(xxHash CONFIG REQUIRED)
find_package(Tracy CONFIG REQUIRED)
find_package(directx-headers CONFIG REQUIRED)
find_path(RENDERDOC_INCLUDE_DIRS "Renderdoc/renderdoc_app.h" REQUIRED)
if(DEVBENCH_BRIDGE)
    find_package(devbench-api CONFIG REQUIRED)
endif()
add_subdirectory(${CMAKE_SOURCE_DIR}/cmake/Streamline)

find_path(DETOURS_INCLUDE_DIRS "detours/detours.h")
find_library(DETOURS_LIBRARY detours REQUIRED)
include(FidelityFX-SDK)
include(FidelityFX-Runtime)
include(Streamline-Runtime)
include(RenderDoc-Runtime)
include(NeuralRendering-Runtime)
include(ValidateNeuralColor)
csx_validate_neural_color("${CMAKE_CURRENT_SOURCE_DIR}")
csx_configure_runtime_payload()

string(
    REPLACE "."
    ";"
    _streamline_runtime_version_parts
    "${STREAMLINE_RUNTIME_VERSION}"
)
list(GET _streamline_runtime_version_parts 0 _streamline_runtime_version_major)
list(GET _streamline_runtime_version_parts 1 _streamline_runtime_version_minor)
list(GET _streamline_runtime_version_parts 2 _streamline_runtime_version_patch)
target_compile_definitions(
    ${PROJECT_NAME}
    PRIVATE
        CSX_STREAMLINE_RUNTIME_VERSION_MAJOR=${_streamline_runtime_version_major}
        CSX_STREAMLINE_RUNTIME_VERSION_MINOR=${_streamline_runtime_version_minor}
        CSX_STREAMLINE_RUNTIME_VERSION_PATCH=${_streamline_runtime_version_patch}
)

include(TracySupport)
csx_configure_tracy(${PROJECT_NAME})
if(WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE bcrypt shell32 wintrust)
endif()

file(
    GLOB FEATURE_SHADER_DIRS
    RELATIVE "${CMAKE_SOURCE_DIR}"
    "${CMAKE_SOURCE_DIR}/features/*/Shaders"
)

foreach(_dir IN LISTS FEATURE_SHADER_DIRS)
    target_include_directories(
        ${PROJECT_NAME}
        PRIVATE "${CMAKE_SOURCE_DIR}/${_dir}"
    )
endforeach()

if(NOT EXISTS "${CMAKE_SOURCE_DIR}/extern/AntiLag2-SDK/ffx_antilag2_dx12.h")
    message(
        FATAL_ERROR
        "Anti-Lag 2 SDK missing: git submodule update --init extern/AntiLag2-SDK"
    )
endif()
target_include_directories(
    ${PROJECT_NAME}
    SYSTEM
    PRIVATE "${CMAKE_SOURCE_DIR}/extern/AntiLag2-SDK"
)

target_include_directories(
    ${PROJECT_NAME}
    BEFORE
    PRIVATE
        ${RENDERDOC_INCLUDE_DIRS}
        ${BSHOSHANY_THREAD_POOL_INCLUDE_DIRS}
        ${CLIB_UTIL_INCLUDE_DIRS}
        "${CMAKE_SOURCE_DIR}/package/Shaders"
        "${CMAKE_SOURCE_DIR}/extern/nvapi"
        ${DETOURS_INCLUDE_DIRS}
)

target_link_libraries(
    ${PROJECT_NAME}
    PRIVATE
        Microsoft::CppWinRT
        magic_enum::magic_enum
        xbyak::xbyak
        nlohmann_json::nlohmann_json
        imgui::imgui
        EASTL
        Microsoft::DirectXTK
        Microsoft::DirectXTex
        pystring::pystring
        unordered_dense::unordered_dense
        efsw::efsw
        xxHash::xxhash
        Streamline
        d3d12.lib
        gdi32.lib
        bcrypt.lib
        Microsoft::DirectX-Headers
        ${DETOURS_LIBRARY}
)

if(DEVBENCH_BRIDGE)
    target_link_libraries(${PROJECT_NAME} PRIVATE DevBench::API advapi32)
    target_compile_definitions(${PROJECT_NAME} PRIVATE DEVBENCH_BRIDGE_ENABLED)
endif()
if(CSX_NVIDIA_BINDING_WORKAROUND)
    target_compile_definitions(
        ${PROJECT_NAME}
        PRIVATE CSX_NVIDIA_BINDING_WORKAROUND
    )
    enable_testing()
    add_executable(
        nvidia_binding_workaround_test
        EXCLUDE_FROM_ALL
        tests/nvidia_binding_workaround_test.cpp
        src/Utils/CryptoHash.cpp
    )
    target_include_directories(
        nvidia_binding_workaround_test
        PRIVATE src ${DETOURS_INCLUDE_DIRS}
    )
    target_compile_features(nvidia_binding_workaround_test PRIVATE cxx_std_23)
    target_compile_definitions(
        nvidia_binding_workaround_test
        PRIVATE CSX_NVIDIA_BINDING_WORKAROUND NOMINMAX
    )
    target_link_libraries(
        nvidia_binding_workaround_test
        PRIVATE
            spdlog::spdlog
            Microsoft::CppWinRT
            ${DETOURS_LIBRARY}
            bcrypt
            d3d11
            dxgi
    )
    add_test(
        NAME NvidiaBindingWorkaround
        COMMAND nvidia_binding_workaround_test
    )
    add_library(
        nvidia_binding_workaround_disabled
        OBJECT
        EXCLUDE_FROM_ALL
        src/Utils/NvidiaBindingWorkaround.cpp
    )
    target_include_directories(nvidia_binding_workaround_disabled PRIVATE src)
    target_compile_features(
        nvidia_binding_workaround_disabled
        PRIVATE cxx_std_23
    )
endif()
if(CSX_GPU_CRASH_LOGGING)
    set_property(
        SOURCE
            "${CMAKE_CURRENT_SOURCE_DIR}/src/Diagnostics/GpuCrashDiagnostics.cpp"
        APPEND
        PROPERTY COMPILE_DEFINITIONS CSX_GPU_CRASH_LOGGING_BOOT_ENABLED=1
    )
endif()

include(NvPerf)
csx_configure_nvperf(${PROJECT_NAME})

# https://gitlab.kitware.com/cmake/cmake/-/issues/24922#note_1371990
if(MSVC_VERSION GREATER_EQUAL 1936 AND MSVC_IDE) # 17.6+
    # When using /std:c++latest, "Build ISO C++23 Standard Library Modules" defaults to "Yes".
    # Default to "No" instead.
    #
    # As of CMake 3.26.4, there isn't a way to control this property
    # (https://gitlab.kitware.com/cmake/cmake/-/issues/24922),
    # We'll use the MSBuild project system instead
    # (https://learn.microsoft.com/en-us/cpp/build/reference/vcxproj-file-structure)
    file(
        CONFIGURE
        OUTPUT "${CMAKE_BINARY_DIR}/Directory.Build.props"
        CONTENT
            [==[
<Project>
  <ItemDefinitionGroup>
    <ClCompile>
      <BuildStlModules>false</BuildStlModules>
    </ClCompile>
  </ItemDefinitionGroup>
</Project>
]==]
        @ONLY
    )
endif()

# #######################################################################################################################
# # Feature version detection
# #######################################################################################################################
file(
    GLOB_RECURSE FEATURE_CONFIG_FILES
    LIST_DIRECTORIES false
    CONFIGURE_DEPENDS
    "features/*/Shaders/Features/*.ini"
)

foreach(FEATURE_PATH ${FEATURE_CONFIG_FILES})
    get_filename_component(FEATURE ${FEATURE_PATH} NAME_WE)
    file(READ "${FEATURE_PATH}" CONFIG_VALUE)
    string(STRIP "${CONFIG_VALUE}" CONFIG_VALUE)
    if(CONFIG_VALUE)
        string(
            REGEX MATCH "[Vv]ersion[ \t]*=[ \t]*([0-9]+)-([0-9]+)-([0-9]+)"
            _VERSION_MATCH
            "${CONFIG_VALUE}"
        )
        if(_VERSION_MATCH)
            set(ver_major ${CMAKE_MATCH_1})
            set(ver_minor ${CMAKE_MATCH_2})
            set(ver_patch ${CMAKE_MATCH_3})
            list(
                APPEND FEATURE_VERSIONS
                "\t\t{\"${FEATURE}\"sv, {${ver_major},${ver_minor},${ver_patch}}}"
            )
        else()
            message(
                WARNING
                "Feature config file '${FEATURE_PATH}' does not contain a valid version string. Skipping."
            )
        endif()
    else()
        message(
            WARNING
            "Feature config file '${FEATURE_PATH}' is empty or contains only whitespace. Skipping version detection for this feature."
        )
    endif()

    # Detect core features by checking for the CORE marker file in the
    # feature root (features/<Folder>/CORE). FEATURE_PATH is
    # features/<Folder>/Shaders/Features/<ShortName>.ini, so the feature
    # root is three directories up.
    get_filename_component(_FEATURE_DIR "${FEATURE_PATH}" DIRECTORY)
    get_filename_component(_FEATURE_DIR "${_FEATURE_DIR}" DIRECTORY)
    get_filename_component(_FEATURE_DIR "${_FEATURE_DIR}" DIRECTORY)
    set("FEATURE_DIR_FOR_SHORT_NAME_${FEATURE}" "${_FEATURE_DIR}")
    if(EXISTS "${_FEATURE_DIR}/CORE")
        list(APPEND FEATURE_CORE_NAMES "\t\t\"${FEATURE}\"sv")
    endif()
endforeach()

set_property(
    DIRECTORY
    APPEND
    PROPERTY CMAKE_CONFIGURE_DEPENDS "${FEATURE_CONFIG_FILES}"
)

string(REPLACE ";" ",\n" FEATURE_VERSIONS "${FEATURE_VERSIONS}")
string(REPLACE ";" ",\n" FEATURE_CORE_NAMES "${FEATURE_CORE_NAMES}")

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/FeatureVersions.h.in
    ${CMAKE_CURRENT_BINARY_DIR}/cmake/FeatureVersions.h
    @ONLY
)

target_sources(
    "${PROJECT_NAME}"
    PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/cmake/FeatureVersions.h
)

# #######################################################################################################################
# # Theme presets
# #######################################################################################################################
set(THEMES_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/package/SKSE/Plugins/CommunityShaders/Themes"
)
file(GLOB THEME_JSON_FILES CONFIGURE_DEPENDS "${THEMES_DIR}/*.json")
set(THEME_PRESET_NAMES_LIST "")
foreach(f IN LISTS THEME_JSON_FILES)
    get_filename_component(name "${f}" NAME_WE)
    list(APPEND THEME_PRESET_NAMES_LIST "${name}")
endforeach()
list(SORT THEME_PRESET_NAMES_LIST)
list(LENGTH THEME_PRESET_NAMES_LIST THEME_PRESET_COUNT)
set(THEME_PRESET_NAMES "")
foreach(p IN LISTS THEME_PRESET_NAMES_LIST)
    set(THEME_PRESET_NAMES "${THEME_PRESET_NAMES}\t\t\"${p}\",\n")
endforeach()
string(REGEX REPLACE ",\n$" "" THEME_PRESET_NAMES "${THEME_PRESET_NAMES}")

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/ThemePresets.h.in
    ${CMAKE_CURRENT_BINARY_DIR}/cmake/ThemePresets.h
    @ONLY
)

target_sources(
    "${PROJECT_NAME}"
    PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/cmake/ThemePresets.h
)

# #######################################################################################################################
# # clang-format
# #######################################################################################################################

find_program(CLANG_FORMAT_PATH clang-format)
if(CLANG_FORMAT_PATH)
    add_custom_target(
        FORMAT_CODE
        COMMAND ${CLANG_FORMAT_PATH} -i -style=file ${CPP_SOURCES};${HLSL_FILES}
        COMMENT "Running clang format for cpp and hlsl files"
    )
endif()

# #######################################################################################################################
# # HLSL additional include directories for VS intellisense
# #######################################################################################################################

set(HLSL_INCLUDE_DIRS ${FEATURE_SHADER_DIRS} "package/Shaders")

set(HLSL_INCLUDE_JSON "")
foreach(dir IN LISTS HLSL_INCLUDE_DIRS)
    if(HLSL_INCLUDE_JSON STREQUAL "")
        set(HLSL_INCLUDE_JSON "    \"${dir}\"")
    else()
        set(HLSL_INCLUDE_JSON "${HLSL_INCLUDE_JSON},\n    \"${dir}\"")
    endif()
endforeach()

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/shadertoolsconfig.json.in"
    "${CMAKE_CURRENT_SOURCE_DIR}/shadertoolsconfig.json"
    @ONLY
)

# #######################################################################################################################
# # Shader validation config generation
# #######################################################################################################################

# Add target to generate shader validation configuration files
# This requires hlslkit and valid Skyrim installations with recent log files
find_program(POWERSHELL_PATH pwsh powershell)
if(POWERSHELL_PATH)
    add_custom_target(
        generate_shader_configs
        COMMAND
            ${POWERSHELL_PATH} -ExecutionPolicy Bypass -File
            "${CMAKE_SOURCE_DIR}/.github/configs/generate-shader-configs.ps1"
            -OutputDir "${CMAKE_SOURCE_DIR}/.github/configs"
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        COMMENT
            "Generating shader validation configuration files from Skyrim log files"
    )
endif()

# #######################################################################################################################
# # Automatic deployment
# #######################################################################################################################
file(
    GLOB FEATURE_PATHS
    LIST_DIRECTORIES true
    CONFIGURE_DEPENDS
    ${CMAKE_SOURCE_DIR}/features/*
)
set(_ALL_FEATURE_PATHS ${FEATURE_PATHS})

set(_AIO_FEATURE_DIR_NAMES_TO_EXCLUDE
    ${AIO_NON_SHIPPED_FEATURE_PACKAGES}
    ${AIO_EXCLUDED_FEATURE_PACKAGES}
)

if(AIO_EXCLUDE_HIDDEN_FEATURE_PACKAGES)
    file(
        GLOB_RECURSE _AIO_FEATURE_HEADER_FILES
        LIST_DIRECTORIES false
        CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/src/Features/*.h"
    )

    set(_AIO_HIDDEN_FEATURE_SHORT_NAMES)
    foreach(_feature_header IN LISTS _AIO_FEATURE_HEADER_FILES)
        file(READ "${_feature_header}" _feature_header_contents)
        string(
            REGEX MATCH
                "IsHiddenFromUserView[^{]*\\{[ \t\r\n]*return[ \t\r\n]*true[ \t\r\n]*;"
            _hidden_feature_match
            "${_feature_header_contents}"
        )
        string(
            REGEX MATCH
                "HasFeaturePackage[^{]*\\{[ \t\r\n]*return[ \t\r\n]*false[ \t\r\n]*;"
            _builtin_feature_match
            "${_feature_header_contents}"
        )
        if(_hidden_feature_match AND NOT _builtin_feature_match)
            set(_hidden_feature_short_name "")
            string(
                REGEX MATCH
                    "GetShortName[^{]*\\{[ \t\r\n]*return[ \t\r\n]*\"([^\"]+)\""
                _short_name_match
                "${_feature_header_contents}"
            )
            if(_short_name_match)
                set(_hidden_feature_short_name "${CMAKE_MATCH_1}")
            else()
                string(
                    REGEX MATCH
                        "kFeatureShortName[ \t\r\n]*=[ \t\r\n]*\"([^\"]+)\""
                    _short_name_constant_match
                    "${_feature_header_contents}"
                )
                if(_short_name_constant_match)
                    set(_hidden_feature_short_name "${CMAKE_MATCH_1}")
                endif()
            endif()
            if(_hidden_feature_short_name)
                list(
                    APPEND _AIO_HIDDEN_FEATURE_SHORT_NAMES
                    "${_hidden_feature_short_name}"
                )
            else()
                message(
                    WARNING
                    "Could not detect short name for hidden feature header: ${_feature_header}"
                )
            endif()
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _AIO_HIDDEN_FEATURE_SHORT_NAMES)

    foreach(_feature_short_name IN LISTS _AIO_HIDDEN_FEATURE_SHORT_NAMES)
        if(DEFINED FEATURE_DIR_FOR_SHORT_NAME_${_feature_short_name})
            set(_hidden_feature_dir
                "${FEATURE_DIR_FOR_SHORT_NAME_${_feature_short_name}}"
            )
            get_filename_component(
                _feature_dir_name
                "${_hidden_feature_dir}"
                NAME
            )
            list(
                APPEND _AIO_FEATURE_DIR_NAMES_TO_EXCLUDE
                "${_feature_dir_name}"
            )
            message(
                STATUS
                "Detected hidden feature for AIO/package exclusion: ${_feature_short_name} (${_feature_dir_name})"
            )
        else()
            message(
                WARNING
                "Hidden feature short name does not match a packaged feature config: ${_feature_short_name}"
            )
        endif()
    endforeach()
endif()

if(_AIO_FEATURE_DIR_NAMES_TO_EXCLUDE)
    list(REMOVE_DUPLICATES _AIO_FEATURE_DIR_NAMES_TO_EXCLUDE)
    set(_VISIBLE_FEATURE_PATHS)
    set(_UNMATCHED_AIO_FEATURE_DIR_NAMES_TO_EXCLUDE
        ${AIO_NON_SHIPPED_FEATURE_PACKAGES}
        ${AIO_EXCLUDED_FEATURE_PACKAGES}
    )
    foreach(_fpath IN LISTS FEATURE_PATHS)
        get_filename_component(_feature_dir_name "${_fpath}" NAME)
        if(_feature_dir_name IN_LIST _AIO_FEATURE_DIR_NAMES_TO_EXCLUDE)
            list(
                REMOVE_ITEM _UNMATCHED_AIO_FEATURE_DIR_NAMES_TO_EXCLUDE
                "${_feature_dir_name}"
            )
            message(
                STATUS
                "Excluding feature from AIO/package outputs: ${_feature_dir_name}"
            )
            continue()
        endif()
        list(APPEND _VISIBLE_FEATURE_PATHS "${_fpath}")
    endforeach()
    set(FEATURE_PATHS "${_VISIBLE_FEATURE_PATHS}")
    foreach(
        _feature_dir_name
        IN
        LISTS _UNMATCHED_AIO_FEATURE_DIR_NAMES_TO_EXCLUDE
    )
        message(
            WARNING
            "Configured AIO feature exclusion does not match a feature package: ${_feature_dir_name}"
        )
    endforeach()
endif()
string(TIMESTAMP UTC_NOW "%Y-%m-%dT%H-%MZ" UTC)
if(NOT "${CSX_TEST_BUILD}" STREQUAL "")
    set(CSX_PACKAGE_STAMP "${CSX_VERSION}-${CSX_TEST_BUILD}")
elseif(NOT "${CSX_RELEASE_VERSION}" STREQUAL "")
    set(CSX_PACKAGE_STAMP "${_CSX_RELEASE_LABEL}")
else()
    set(CSX_PACKAGE_STAMP "${UTC_NOW}")
endif()

# Robocopy wrapper for Windows incremental file copy (used by deployment targets).
# Invoke through cmd /c with the absolute path: CMake may strip binary-dir
# command paths in generated MSBuild rules, and Windows will not run a script
# from the current directory without an explicit path prefix.
if(WIN32)
    set(ROBOCOPY_WRAPPER_PATH "${CMAKE_BINARY_DIR}/robocopy_wrapper.cmd")
    file(
        WRITE "${ROBOCOPY_WRAPPER_PATH}"
        "@echo off\r\nrem Robocopy wrapper: forwards all args to robocopy and normalizes exit codes\r\nrobocopy %*\r\nset rc=%ERRORLEVEL%\r\nif %rc% GEQ 8 exit /b %rc%\r\nexit /b 0\r\n"
    )
    set(ROBOCOPY_WRAPPER cmd /c "${ROBOCOPY_WRAPPER_PATH}")
endif()

# #######################################################################################################################
# # CMake install() infrastructure for manual packaging
# #######################################################################################################################

# Append a '/' to the end of each feature path for installation all its contents but not itself
list(APPEND FEATURE_PATHS "${RENDERDOC_RUNTIME_FEATURE_ROOT}")
set(FEATURE_PATHS_SLASH ${FEATURE_PATHS})
list(TRANSFORM FEATURE_PATHS_SLASH APPEND /)

# Install payload for the isolated AIO staging package.
set(CSX_PROJECT_LICENSE_DESTINATION SKSE/Plugins/CommunityShaders/Licenses)
set(CSX_PROJECT_LICENSE_FILES
    "${CMAKE_SOURCE_DIR}/COPYING"
    "${CMAKE_SOURCE_DIR}/COPYING.LESSER"
    "${CMAKE_SOURCE_DIR}/EXCEPTIONS.md"
)
install(
    FILES ${CSX_PROJECT_LICENSE_FILES}
    DESTINATION ${CSX_PROJECT_LICENSE_DESTINATION}
    COMPONENT SKSE
)
install(TARGETS ${PROJECT_NAME} RUNTIME DESTINATION SKSE/Plugins COMPONENT SKSE)
install(
    FILES "${CSX_PROVENANCE_FINAL_MANIFEST}"
    DESTINATION SKSE/Plugins
    COMPONENT SKSE
)
install(
    FILES $<TARGET_PDB_FILE:${PROJECT_NAME}>
    DESTINATION SKSE/Plugins
    COMPONENT SKSE
)
install(
    DIRECTORY ${CMAKE_SOURCE_DIR}/package/ ${FEATURE_PATHS_SLASH}
    DESTINATION .
    COMPONENT Shaders
    PATTERN "Tests" EXCLUDE
    PATTERN "Streamline" EXCLUDE
)
install(
    FILES ${FFX_RUNTIME_PAYLOAD_FILES}
    DESTINATION Shaders/Upscaling/FidelityFX
    COMPONENT FidelityFXRuntime
)
install(
    FILES ${STREAMLINE_RUNTIME_PAYLOAD_FILES}
    DESTINATION Shaders/Upscaling/Streamline
    COMPONENT StreamlineRuntime
)
install(
    SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/nr_release_install_guard.cmake"
    COMPONENT StreamlineRuntime
)
install(CODE "file(REMOVE \${CMAKE_INSTALL_PREFIX}/Core)" COMPONENT Shaders)
install(
    CODE
        "set(NR_PACKAGE_ROOT \"\${CMAKE_INSTALL_PREFIX}\")\ninclude(\"${CMAKE_SOURCE_DIR}/cmake/VerifyNeuralRenderingPayload.cmake\")"
    ALL_COMPONENTS
)

# #######################################################################################################################
# # Automatic AIO preparation (incremental copy system)
# #######################################################################################################################

# Validation staging is available independently of packaging and deployment.
include("${CMAKE_SOURCE_DIR}/cmake/ShaderStaging.cmake")

if(AUTO_PLUGIN_DEPLOYMENT OR AIO_ZIP_TO_DIST)
    message("Preparing AIO package in ${AIO_DIR}")

    # Prepare AIO only when sources change. Gather package + feature files as
    # inputs so the prepare step runs only when something actually changed.
    # Shader files are intentionally excluded: copy_shaders.stamp owns those
    # destinations, and parallel copy_if_different calls can race on Windows.
    file(
        GLOB_RECURSE _AIO_PACKAGE_FILES
        LIST_DIRECTORIES FALSE
        "${CMAKE_SOURCE_DIR}/package/*"
    )
    list(FILTER _AIO_PACKAGE_FILES EXCLUDE REGEX "/Tests/")
    list(FILTER _AIO_PACKAGE_FILES EXCLUDE REGEX "/Shaders/")
    foreach(_fpath IN LISTS FEATURE_PATHS)
        file(GLOB_RECURSE _tmp LIST_DIRECTORIES FALSE "${_fpath}/*")
        list(FILTER _tmp EXCLUDE REGEX "/Shaders/")
        list(APPEND _AIO_PACKAGE_FILES ${_tmp})
    endforeach()
    list(APPEND _AIO_PACKAGE_FILES ${CSX_PROJECT_LICENSE_FILES})

    # Prepare AIO by copying files only when different. This avoids updating
    # timestamps for unchanged files and prevents downstream incremental
    # deploys from copying everything every build.
    set(_prepare_aio_cmds
        COMMAND
        ${CMAKE_COMMAND}
        "-DCMAKE_INSTALL_PREFIX=${AIO_DIR}"
        -P
        "${CSX_RUNTIME_INSTALL_GUARD}"
    )
    # Write the list to a file instead of passing an escaped-semicolon value
    # through -D. Ninja misquotes list entries containing spaces.
    set(_feature_paths_list_file
        "${CMAKE_CURRENT_BINARY_DIR}/feature_paths.txt"
    )
    set(_aio_source_paths
        ${FEATURE_PATHS}
        "${FFX_RUNTIME_FEATURE_ROOT}"
        "${STREAMLINE_RUNTIME_FEATURE_ROOT}"
    )
    string(REPLACE ";" "\n" _feature_paths_file_content "${_aio_source_paths}")
    file(WRITE "${_feature_paths_list_file}" "${_feature_paths_file_content}")

    # Ensure SKSE/Plugins dir exists
    # Note: DLL and PDB are copied via POST_BUILD command to avoid race conditions
    list(
        APPEND _prepare_aio_cmds
        COMMAND
        ${CMAKE_COMMAND}
        -E
        make_directory
        "${AIO_DIR}/SKSE/Plugins"
    )
    list(
        APPEND _prepare_aio_cmds
        COMMAND
        ${CMAKE_COMMAND}
        -DMODE=AIO
        -DAIO_DIR="${AIO_DIR}"
        -DSOURCE_DIR="${CMAKE_SOURCE_DIR}"
        -DFEATURE_PATHS_FILE="${_feature_paths_list_file}"
        -DSKIP_RUNTIME_DOWNLOADS=${SKIP_RUNTIME_DOWNLOADS}
        -P
        "${CMAKE_SOURCE_DIR}/cmake/CleanupStaleEntries.cmake"
    )
    # Copy package files (exclude test files and shaders from production
    # non-shader copy; shader copying is handled by copy_shaders.stamp).
    file(
        GLOB_RECURSE _AIO_PACKAGE_SOURCE_FILES
        LIST_DIRECTORIES FALSE
        "${CMAKE_SOURCE_DIR}/package/*"
    )
    list(FILTER _AIO_PACKAGE_SOURCE_FILES EXCLUDE REGEX "/Tests/")
    list(FILTER _AIO_PACKAGE_SOURCE_FILES EXCLUDE REGEX "/Shaders/")
    append_copy_if_different(_prepare_aio_cmds _AIO_PACKAGE_SOURCE_FILES "${CMAKE_SOURCE_DIR}/package" "${AIO_DIR}")
    append_copy_if_different(_prepare_aio_cmds CSX_PROJECT_LICENSE_FILES "${CMAKE_SOURCE_DIR}" "${AIO_DIR}/${CSX_PROJECT_LICENSE_DESTINATION}")

    # Copy feature folders (only files, preserve existing files in AIO).
    # Shader files are excluded because copy_shaders.stamp owns Shaders/.
    #
    # CORE markers are excluded from the per-feature copy: each marker would
    # write to the same ${AIO_DIR}/CORE path, and the cleanup below removes it
    # anyway. Parallel MSBuild copies can otherwise race on that shared file.
    foreach(_fpath IN LISTS FEATURE_PATHS)
        if(EXISTS "${_fpath}")
            file(
                GLOB_RECURSE _feature_files
                LIST_DIRECTORIES FALSE
                "${_fpath}/*"
            )
            list(FILTER _feature_files EXCLUDE REGEX "/Shaders/")
            list(FILTER _feature_files EXCLUDE REGEX "/CORE$")
            append_copy_if_different(_prepare_aio_cmds _feature_files "${_fpath}" "${AIO_DIR}")
        endif()
    endforeach()

    # Remove stale CORE markers from older builds that predate the exclusion
    # above. Cheap, idempotent.
    list(
        APPEND _prepare_aio_cmds
        COMMAND
        ${CMAKE_COMMAND}
        -E
        remove
        "${AIO_DIR}/CORE"
    )
    list(
        APPEND _prepare_aio_cmds
        COMMAND
        ${CMAKE_COMMAND}
        -E
        touch
        ${CMAKE_CURRENT_BINARY_DIR}/prepare_aio.stamp
    )

    add_custom_command(
        OUTPUT
            ${CMAKE_CURRENT_BINARY_DIR}/prepare_aio.stamp
            ${_prepare_aio_cmds}
        DEPENDS
            ${_AIO_PACKAGE_FILES}
            ${PROJECT_NAME}
            ${_feature_paths_list_file}
            ${CSX_RUNTIME_INSTALL_GUARD}
            ${CMAKE_SOURCE_DIR}/cmake/PreservedRuntimePaths.cmake
            ${CMAKE_SOURCE_DIR}/cmake/CleanupStaleEntries.cmake
    )

    # If AIO was manually or programmatically deleted, the stamps are stale.
    # Clear them so the next build recreates the directory.
    if(NOT EXISTS "${AIO_DIR}")
        file(
            REMOVE
            "${CMAKE_CURRENT_BINARY_DIR}/prepare_aio.stamp"
            "${CMAKE_CURRENT_BINARY_DIR}/copy_shaders.stamp"
        )
    endif()

    add_custom_target(
        PREPARE_AIO
        ALL
        DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/prepare_aio.stamp
    )

    # Copy DLL and PDB using POST_BUILD to avoid race conditions with file locking
    # This ensures the linker has fully released the files before we attempt to copy them
    add_custom_command(
        TARGET ${PROJECT_NAME}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${AIO_DIR}/SKSE/Plugins"
        COMMAND
            ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:${PROJECT_NAME}>"
            "${AIO_DIR}/SKSE/Plugins/$<TARGET_FILE_NAME:${PROJECT_NAME}>"
        COMMAND
            ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_PDB_FILE:${PROJECT_NAME}>"
            "${AIO_DIR}/SKSE/Plugins/$<TARGET_PDB_FILE_NAME:${PROJECT_NAME}>"
        COMMENT "Copying built DLL and PDB to AIO package"
        VERBATIM
    )

    csx_stage_nvperf(${PROJECT_NAME})
endif()

# Automatic deployment to CommunityShaders output directory.
if(AUTO_PLUGIN_DEPLOYMENT)
    # Detect git HEAD changes (branch switch or new commit) and invalidate stale
    # deploy state. Preserve AIO/Shaders: the shader deploy hop below compares
    # content, so recreating unchanged staged files would only produce false
    # runtime FileWatcher events. Non-shader content remains timestamp-deployed.
    execute_process(
        COMMAND git rev-parse --short HEAD
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        OUTPUT_VARIABLE _git_head
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    if(_git_head)
        set(_git_head_stamp "${CMAKE_BINARY_DIR}/git-head.stamp")
        set(_prev_git_head "")
        if(EXISTS "${_git_head_stamp}")
            file(READ "${_git_head_stamp}" _prev_git_head)
            string(STRIP "${_prev_git_head}" _prev_git_head)
        endif()
        if(NOT "${_git_head}" STREQUAL "${_prev_git_head}")
            message(
                STATUS
                "Git HEAD changed (${_prev_git_head} -> ${_git_head}): reconciling shaders and clearing non-shader deploy state"
            )
            # Delete everything under AIO except Shaders. The shader staging
            # stamp is still cleared so deletion-only changes are reconciled;
            # copy_if_different preserves the mtimes of unchanged files.
            file(GLOB _aio_top_entries "${AIO_DIR}/*")
            foreach(_entry IN LISTS _aio_top_entries)
                get_filename_component(_entry_name "${_entry}" NAME)
                if(NOT _entry_name STREQUAL "Shaders")
                    file(REMOVE_RECURSE "${_entry}")
                endif()
            endforeach()
            file(
                GLOB _build_stamps
                "${CMAKE_BINARY_DIR}/*_deploy.stamp"
                "${CMAKE_BINARY_DIR}/*_plugin.stamp"
                "${CMAKE_BINARY_DIR}/*_shaders.stamp"
                "${CMAKE_BINARY_DIR}/*_shaders_full.stamp"
                "${CMAKE_BINARY_DIR}/*_shaders_only.stamp"
                "${CMAKE_BINARY_DIR}/prepare_aio.stamp"
                "${CMAKE_BINARY_DIR}/copy_shaders.stamp"
            )
            foreach(_stamp IN LISTS _build_stamps)
                file(REMOVE "${_stamp}")
            endforeach()
        endif()
        file(WRITE "${_git_head_stamp}" "${_git_head}")
    endif()

    set(DEPLOY_TARGET_HASHES)
    if(WIN32)
        foreach(DEPLOY_TARGET $ENV{CommunityShadersOutputDir})
            message("Deploying AIO to ${DEPLOY_TARGET} (incremental)")

            # Ensure destination root exists
            add_custom_command(
                TARGET ${PROJECT_NAME}
                POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory "${DEPLOY_TARGET}"
            )

            string(MD5 DEPLOY_TARGET_HASH ${DEPLOY_TARGET})

            # Incremental copy (non-shaders) - produce a stamp so the COPY_SHADERS
            # target can depend on both shader and non-shader deploy steps.
            add_custom_command(
                OUTPUT ${DEPLOY_TARGET_HASH}_deploy.stamp
                COMMAND ${CMAKE_COMMAND} -E make_directory "${DEPLOY_TARGET}"
                # No /XO: a previous manual or external deploy can leave dest
                # files with mtime > source. /XO then skips them even when
                # source content changed, so build output silently diverges from
                # what runs in-game. Without /XO, robocopy's default
                # name+size+timestamp delta catches newer-source and
                # size-mismatch cases.
                COMMAND
                    ${ROBOCOPY_WRAPPER} "${AIO_DIR}" "${DEPLOY_TARGET}" "/E"
                    "/XD" "${AIO_DIR}/Shaders" "/COPY:DAT" "/R:1" "/W:1" "/NFL"
                    "/NDL" "/NJH" "/NJS"
                COMMAND
                    ${CMAKE_COMMAND} -E touch ${DEPLOY_TARGET_HASH}_deploy.stamp
                # Depend on both staging targets: robocopy still enumerates the
                # excluded Shaders directory, so it must not overlap its writers.
                # The PREPARE_AIO stamp retains the mtime edge for non-shader
                # changes because target-only dependencies are order-only.
                DEPENDS
                    PREPARE_AIO
                    prepare_shaders
                    ${CMAKE_CURRENT_BINARY_DIR}/prepare_aio.stamp
                COMMENT
                    "Incremental deploy (excluding Shaders) to ${DEPLOY_TARGET} (robocopy-wrapper)"
            )

            # Ensure plugin DLL/PDB are copied directly to the target SKSE/Plugins
            # folder in case robocopy rules do not copy them as expected.
            add_custom_command(
                OUTPUT ${DEPLOY_TARGET_HASH}_plugin.stamp
                COMMAND
                    ${CMAKE_COMMAND} -E make_directory
                    "${DEPLOY_TARGET}/SKSE/Plugins"
                COMMAND
                    ${CMAKE_COMMAND} -E copy_if_different
                    $<TARGET_FILE:${PROJECT_NAME}>
                    "${DEPLOY_TARGET}/SKSE/Plugins/$<TARGET_FILE_NAME:${PROJECT_NAME}>"
                COMMAND
                    ${CMAKE_COMMAND} -E copy_if_different
                    $<TARGET_PDB_FILE:${PROJECT_NAME}>
                    "${DEPLOY_TARGET}/SKSE/Plugins/$<TARGET_PDB_FILE_NAME:${PROJECT_NAME}>"
                COMMAND
                    ${CMAKE_COMMAND} -E copy_if_different
                    "${CSX_PROVENANCE_FINAL_MANIFEST}"
                    "${DEPLOY_TARGET}/SKSE/Plugins/CSX.BuildManifest.json"
                COMMAND
                    ${CMAKE_COMMAND} -E touch ${DEPLOY_TARGET_HASH}_plugin.stamp
                # Target-only dependencies are order-only, so also depend on
                # the built DLL file to retrigger deployment when it changes.
                DEPENDS
                    PREPARE_AIO
                    ${PROJECT_NAME}
                    $<TARGET_FILE:${PROJECT_NAME}>
                COMMENT "Copy plugin DLL/PDB to ${DEPLOY_TARGET}/SKSE/Plugins"
            )

            list(APPEND DEPLOY_TARGET_HASHES ${DEPLOY_TARGET_HASH}_plugin.stamp)

            # One canonical shader-sync rule serves shader-only and full
            # deploys. This avoids concurrent writers to the same ownership
            # manifest while preserving the fast path's DLL-free dependency
            # graph. Files are copied only when their content differs.
            add_custom_command(
                OUTPUT ${DEPLOY_TARGET_HASH}_shaders.stamp
                COMMAND
                    ${CMAKE_COMMAND} -DSRC_DIR="${AIO_DIR}/Shaders"
                    -DDST_DIR="${DEPLOY_TARGET}/Shaders"
                    -DMANIFEST_FILE="${CMAKE_CURRENT_BINARY_DIR}/${DEPLOY_TARGET_HASH}_shaders.manifest"
                    -DSKIP_RUNTIME_DOWNLOADS=${SKIP_RUNTIME_DOWNLOADS} -P
                    "${CMAKE_SOURCE_DIR}/cmake/SyncShaderDeploy.cmake"
                COMMAND
                    ${CMAKE_COMMAND} -E touch
                    ${DEPLOY_TARGET_HASH}_shaders.stamp
                # Direct source dependencies retain the mtime edge without
                # naming copy_shaders.stamp here. Naming another custom
                # command's output can make Visual Studio duplicate that rule
                # into DEPLOY_ALL.vcxproj and race the real staging writer.
                DEPENDS
                    prepare_shaders
                    ${_all_shader_sources}
                    ${FFX_RUNTIME_FILES}
                    ${STREAMLINE_RUNTIME_FILES}
                    ${_feature_shader_paths_list_file}
                    ${CMAKE_SOURCE_DIR}/cmake/SyncShaderDeploy.cmake
                    ${CSX_RUNTIME_INSTALL_GUARD}
                    ${CMAKE_SOURCE_DIR}/cmake/PreservedRuntimePaths.cmake
                COMMENT
                    "Content-based shader deploy to ${DEPLOY_TARGET}/Shaders"
                VERBATIM
            )

            list(APPEND SHADER_ONLY_HASHES ${DEPLOY_TARGET_HASH}_shaders.stamp)

            list(APPEND DEPLOY_TARGET_HASHES ${DEPLOY_TARGET_HASH}_deploy.stamp)
            list(
                APPEND DEPLOY_TARGET_HASHES
                ${DEPLOY_TARGET_HASH}_shaders.stamp
            )
        endforeach()
    else()
        # AUTO_PLUGIN_DEPLOYMENT is enabled but the host is not Windows. Do
        # not attempt to deploy to local Skyrim directories on non-Windows
        # systems; instead provide a minimal COPY_SHADERS target so CI jobs
        # that only prepare shaders still work.
        message(
            WARNING
            "AUTO_PLUGIN_DEPLOYMENT is enabled but not supported on this platform; skipping deployment to CommunityShadersOutputDir"
        )
    endif()

    # Lightweight target for fast shader dev iteration
    # Deploys ONLY shaders to game directory (no DLL build, no tests)
    add_custom_target(
        COPY_SHADERS
        DEPENDS ${SHADER_ONLY_HASHES}
        COMMENT "Fast shader-only deploy to game directory (no DLL, no tests)"
    )

    # Full deployment target for packaging/CI
    # Builds DLL, prepares AIO, deploys everything, runs tests
    # Depend on the prepare_shaders target (not its copy_shaders.stamp
    # output file): the per-deploy-target stamps above already order
    # themselves after prepare_shaders/PREPARE_AIO by target name, and
    # listing the raw file here too would make the VS generator duplicate
    # the shader-copy rule into DEPLOY_ALL.vcxproj, letting that duplicate
    # race the real one in prepare_shaders.vcxproj for the same AIO tree.
    add_custom_target(
        DEPLOY_ALL
        ALL
        DEPENDS prepare_shaders ${DEPLOY_TARGET_HASHES}
        COMMENT "Full deployment: DLL + shaders + all files to game directory"
    )
endif()

if(NOT DEFINED ENV{CommunityShadersOutputDir})
    message(
        "When using AUTO_PLUGIN_DEPLOYMENT option, you need to set environment variable 'CommunityShadersOutputDir'"
    )
endif()

# Zip base CommunityShaders and all addons as their own 7z in dist folder
if(ZIP_TO_DIST)
    set(ZIP_DIR "${CMAKE_CURRENT_BINARY_DIR}/zip")
    message("Copying base CommunityShader into ${ZIP_DIR}.")
    add_custom_command(
        TARGET ${PROJECT_NAME}
        POST_BUILD
        COMMAND
            ${CMAKE_COMMAND} -E remove_directory "${ZIP_DIR}"
            ${CMAKE_SOURCE_DIR}/dist
        COMMAND
            ${CMAKE_COMMAND} -E make_directory "${ZIP_DIR}/SKSE/Plugins"
            ${CMAKE_SOURCE_DIR}/dist
        COMMAND
            ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/package
            "${ZIP_DIR}"
        COMMAND
            ${CMAKE_COMMAND} -E make_directory
            "${ZIP_DIR}/${CSX_PROJECT_LICENSE_DESTINATION}"
        COMMAND
            ${CMAKE_COMMAND} -E copy_if_different ${CSX_PROJECT_LICENSE_FILES}
            "${ZIP_DIR}/${CSX_PROJECT_LICENSE_DESTINATION}/"
        COMMAND
            ${CMAKE_COMMAND} -E copy $<TARGET_FILE:${PROJECT_NAME}>
            "${ZIP_DIR}/SKSE/Plugins/"
        COMMAND
            ${CMAKE_COMMAND} -E copy $<TARGET_PDB_FILE:${PROJECT_NAME}>
            "${ZIP_DIR}/SKSE/Plugins/"
        COMMAND
            ${CMAKE_COMMAND} -E copy "${CSX_PROVENANCE_FINAL_MANIFEST}"
            "${ZIP_DIR}/SKSE/Plugins/CSX.BuildManifest.json"
    )
    foreach(FEATURE_PATH ${FEATURE_PATHS})
        if(EXISTS "${FEATURE_PATH}/CORE")
            add_custom_command(
                TARGET ${PROJECT_NAME}
                POST_BUILD
                COMMAND
                    ${CMAKE_COMMAND} -E copy_directory ${FEATURE_PATH}
                    "${ZIP_DIR}"
            )
        endif()
    endforeach()
    add_custom_command(
        TARGET ${PROJECT_NAME}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E remove "${ZIP_DIR}/CORE"
        COMMAND ${CMAKE_COMMAND} -E remove_directory "${ZIP_DIR}/Shaders/Tests"
    )

    set(TARGET_ZIP "${CSX_PACKAGE_NAME}-${CSX_PACKAGE_STAMP}.7z")
    message("Zipping ${ZIP_DIR} to ${CMAKE_SOURCE_DIR}/dist/${TARGET_ZIP}")
    add_custom_command(
        TARGET ${PROJECT_NAME}
        POST_BUILD
        COMMAND
            ${CMAKE_COMMAND} "-DNR_PACKAGE_ROOT=${ZIP_DIR}" -P
            "${CMAKE_SOURCE_DIR}/cmake/VerifyNeuralRenderingPayload.cmake"
        COMMAND
            ${CMAKE_COMMAND} -E tar cf ${CMAKE_SOURCE_DIR}/dist/${TARGET_ZIP}
            --format=7zip -- .
        WORKING_DIRECTORY ${ZIP_DIR}
    )

    foreach(FEATURE_PATH ${FEATURE_PATHS})
        if(EXISTS "${FEATURE_PATH}/CORE")
            continue()
        endif()
        get_filename_component(FEATURE ${FEATURE_PATH} NAME)
        message(
            "Zipping ${FEATURE_PATH} to ${CMAKE_SOURCE_DIR}/dist/${FEATURE}-${CSX_PACKAGE_STAMP}.7z"
        )
        if(FEATURE STREQUAL "Upscaling")
            set(FEATURE_ZIP_STAGE
                "${CMAKE_CURRENT_BINARY_DIR}/feature_zip/${FEATURE}"
            )
            add_custom_command(
                TARGET ${PROJECT_NAME}
                POST_BUILD
                COMMAND
                    ${CMAKE_COMMAND} -E remove_directory "${FEATURE_ZIP_STAGE}"
                COMMAND
                    ${CMAKE_COMMAND} -E copy_directory "${FEATURE_PATH}"
                    "${FEATURE_ZIP_STAGE}"
                COMMAND
                    ${CMAKE_COMMAND} --install ${CMAKE_BINARY_DIR} --prefix
                    "${FEATURE_ZIP_STAGE}" --component FidelityFXRuntime
                COMMAND
                    ${CMAKE_COMMAND} --install ${CMAKE_BINARY_DIR} --prefix
                    "${FEATURE_ZIP_STAGE}" --component StreamlineRuntime
                COMMAND
                    ${CMAKE_COMMAND} "-DNR_PACKAGE_ROOT=${FEATURE_ZIP_STAGE}" -P
                    "${CMAKE_SOURCE_DIR}/cmake/VerifyNeuralRenderingPayload.cmake"
                COMMAND
                    ${CMAKE_COMMAND} -E chdir "${FEATURE_ZIP_STAGE}"
                    ${CMAKE_COMMAND} -E tar cf
                    ${CMAKE_SOURCE_DIR}/dist/${FEATURE}-${CSX_PACKAGE_STAMP}.7z
                    --format=7zip -- .
            )
        else()
            add_custom_command(
                TARGET ${PROJECT_NAME}
                POST_BUILD
                COMMAND
                    ${CMAKE_COMMAND} "-DNR_PACKAGE_ROOT=${FEATURE_PATH}" -P
                    "${CMAKE_SOURCE_DIR}/cmake/VerifyNeuralRenderingPayload.cmake"
                COMMAND
                    ${CMAKE_COMMAND} -E tar cf
                    ${CMAKE_SOURCE_DIR}/dist/${FEATURE}-${CSX_PACKAGE_STAMP}.7z
                    --format=7zip -- .
                WORKING_DIRECTORY ${FEATURE_PATH}
            )
        endif()
    endforeach()
endif()

# Create a AIO zip for easier testing
if(AIO_ZIP_TO_DIST)
    if(NOT ZIP_TO_DIST)
        add_custom_command(
            TARGET ${PROJECT_NAME}
            POST_BUILD
            COMMAND
                ${CMAKE_COMMAND} -E remove_directory ${CMAKE_SOURCE_DIR}/dist
            COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_SOURCE_DIR}/dist
        )
    endif()
endif()

if(NOT DEFINED ENV{CommunityShadersOutputDir})
    message(
        "When using AUTO_PLUGIN_DEPLOYMENT option, you need to set environment variable 'CommunityShadersOutputDir'"
    )
endif()

# #######################################################################################################################
# # Manual packaging targets (Package-XXX)
# #######################################################################################################################

set(DIST_PATH "${CMAKE_SOURCE_DIR}/dist")
file(MAKE_DIRECTORY "${CMAKE_SOURCE_DIR}/dist")

set(CORE_PACKAGE "${DIST_PATH}/${CSX_PACKAGE_NAME}-${CSX_PACKAGE_STAMP}.7z")

# CORE_SOURCES = all content copied to the AIO directory + the SKSE plugin dll
file(
    GLOB_RECURSE CORE_SOURCES
    CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/package/*"
)
# Add SKSE plugin dll as dependency (use target-file generator expression so CMake
# knows the actual output path of the target at build time)
list(APPEND CORE_SOURCES "$<TARGET_FILE:${PROJECT_NAME}>")
list(APPEND CORE_SOURCES "${CSX_PROVENANCE_FINAL_MANIFEST}")
list(APPEND CORE_SOURCES ${CSX_PROJECT_LICENSE_FILES})

set(CORE_FEATURE_PATHS "${CMAKE_SOURCE_DIR}/package/")

foreach(FEATURE_PATH ${FEATURE_PATHS})
    if(EXISTS "${FEATURE_PATH}/CORE")
        list(APPEND CORE_FEATURE_PATHS "${FEATURE_PATH}/")
        file(GLOB_RECURSE FEATURE_SOURCES CONFIGURE_DEPENDS "${FEATURE_PATH}/*")
        list(APPEND CORE_SOURCES ${FEATURE_SOURCES})
    endif()
endforeach()

# Core package
list(
    APPEND CORE_SOURCES
    "${CSX_RUNTIME_INSTALL_GUARD}"
    "${CMAKE_SOURCE_DIR}/cmake/VerifyNeuralRenderingPayload.cmake"
)
list(
    APPEND CORE_SOURCES
    "${CMAKE_CURRENT_BINARY_DIR}/nr_release_install_guard.cmake"
    "${CMAKE_SOURCE_DIR}/cmake/VerifyNrReleasePayload.cmake"
)
set(FEATURE_PATH "${CMAKE_BINARY_DIR}/Core")
file(MAKE_DIRECTORY ${FEATURE_PATH})
add_custom_command(
    OUTPUT ${CORE_PACKAGE}
    # The install step consumes the built DLL. Depend on the target itself so
    # a newly registered feature cannot be packaged with a stale core binary.
    DEPENDS
        ${PROJECT_NAME}
        ${CORE_SOURCES}
        ${FFX_RUNTIME_FILES}
        ${STREAMLINE_RUNTIME_FILES}
    COMMAND
        ${CMAKE_COMMAND} "-DCMAKE_INSTALL_PREFIX=${FEATURE_PATH}" -P
        "${CSX_RUNTIME_INSTALL_GUARD}"
    COMMAND
        ${CMAKE_COMMAND} --install ${CMAKE_BINARY_DIR} --prefix ${FEATURE_PATH}
        --component SKSE
    COMMAND
        ${CMAKE_COMMAND} -E copy_directory ${CORE_FEATURE_PATHS} ${FEATURE_PATH}
    COMMAND
        ${CMAKE_COMMAND} --install ${CMAKE_BINARY_DIR} --prefix ${FEATURE_PATH}
        --component FidelityFXRuntime
    COMMAND
        ${CMAKE_COMMAND} --install ${CMAKE_BINARY_DIR} --prefix ${FEATURE_PATH}
        --component StreamlineRuntime
    COMMAND ${CMAKE_COMMAND} -E rm -f -- ${FEATURE_PATH}/Core
    COMMAND ${CMAKE_COMMAND} -E remove_directory "${FEATURE_PATH}/Shaders/Tests"
    COMMAND
        ${CMAKE_COMMAND} "-DNR_PACKAGE_ROOT=${FEATURE_PATH}" -P
        "${CMAKE_SOURCE_DIR}/cmake/VerifyNeuralRenderingPayload.cmake"
    COMMAND ${CMAKE_COMMAND} -E tar cfv ${CORE_PACKAGE} --format=7zip -- .
    WORKING_DIRECTORY ${FEATURE_PATH}
    COMMENT "Creating Core zip package"
)
add_custom_target("Package-Core" DEPENDS ${CORE_PACKAGE})

# Feature packages
foreach(FEATURE_PATH ${FEATURE_PATHS})
    if(EXISTS "${FEATURE_PATH}/CORE")
        continue()
    endif()

    list(APPEND CORE_FEATURE_PATHS "${FEATURE_PATH}/")
    file(GLOB_RECURSE FEATURE_SOURCES CONFIGURE_DEPENDS "${FEATURE_PATH}/*")
    list(APPEND CORE_SOURCES ${FEATURE_SOURCES})

    get_filename_component(FEATURE ${FEATURE_PATH} NAME)
    set(FEATURE_PACKAGE "${DIST_PATH}/${FEATURE}-${CSX_PACKAGE_STAMP}.7z")

    if(FEATURE STREQUAL "Upscaling")
        set(FEATURE_PACKAGE_STAGE
            "${CMAKE_CURRENT_BINARY_DIR}/feature_package/${FEATURE}"
        )
        add_custom_command(
            OUTPUT ${FEATURE_PACKAGE}
            COMMAND
                ${CMAKE_COMMAND} -E remove_directory "${FEATURE_PACKAGE_STAGE}"
            COMMAND
                ${CMAKE_COMMAND} -E copy_directory "${FEATURE_PATH}"
                "${FEATURE_PACKAGE_STAGE}"
            COMMAND
                ${CMAKE_COMMAND} --install ${CMAKE_BINARY_DIR} --prefix
                "${FEATURE_PACKAGE_STAGE}" --component FidelityFXRuntime
            COMMAND
                ${CMAKE_COMMAND} --install ${CMAKE_BINARY_DIR} --prefix
                "${FEATURE_PACKAGE_STAGE}" --component StreamlineRuntime
            COMMAND
                ${CMAKE_COMMAND} "-DNR_PACKAGE_ROOT=${FEATURE_PACKAGE_STAGE}" -P
                "${CMAKE_SOURCE_DIR}/cmake/VerifyNeuralRenderingPayload.cmake"
            COMMAND
                ${CMAKE_COMMAND} -E chdir "${FEATURE_PACKAGE_STAGE}"
                ${CMAKE_COMMAND} -E tar cfv ${FEATURE_PACKAGE} --format=7zip --
                .
            DEPENDS
                ${FEATURE_SOURCES}
                ${CSX_RUNTIME_INSTALL_GUARD}
                "${CMAKE_SOURCE_DIR}/cmake/VerifyNeuralRenderingPayload.cmake"
                ${FFX_RUNTIME_FILES}
                ${STREAMLINE_RUNTIME_FILES}
            COMMENT "Creating ${FEATURE} zip package"
        )
    else()
        add_custom_command(
            OUTPUT ${FEATURE_PACKAGE}
            COMMAND
                ${CMAKE_COMMAND} "-DNR_PACKAGE_ROOT=${FEATURE_PATH}" -P
                "${CMAKE_SOURCE_DIR}/cmake/VerifyNeuralRenderingPayload.cmake"
            COMMAND
                ${CMAKE_COMMAND} -E tar cfv ${FEATURE_PACKAGE} --format=7zip --
                .
            WORKING_DIRECTORY "${FEATURE_PATH}"
            DEPENDS
                ${FEATURE_SOURCES}
                "${CMAKE_SOURCE_DIR}/cmake/VerifyNeuralRenderingPayload.cmake"
            COMMENT "Creating ${FEATURE} zip package"
        )
    endif()

    string(REPLACE " " "" FEATURE ${FEATURE})
    string(REPLACE "-" "" FEATURE ${FEATURE})
    add_custom_target("Package-${FEATURE}" DEPENDS ${FEATURE_PACKAGE})
endforeach()

# AIO Folder target (always refresh)
#
# Keep this as a command-style custom target (no OUTPUT) so invoking target AIO
# always performs a full install step. The install script already clears the
# prefix first, which guarantees a fresh AIO folder each run.
add_custom_target(
    "AIO"
    COMMAND
        ${CMAKE_COMMAND} --install ${CMAKE_BINARY_DIR} --prefix ${AIO_DIR}
        --config $<CONFIG>
    DEPENDS ${PROJECT_NAME} ${FFX_RUNTIME_FILES} ${STREAMLINE_RUNTIME_FILES}
    COMMENT "Installing fresh AIO folder"
    VERBATIM
)

# Manual AIO package target
set(AIO_PACKAGE "${DIST_PATH}/${CSX_PACKAGE_NAME}_AIO-${CSX_PACKAGE_STAMP}.7z")
add_custom_command(
    OUTPUT ${AIO_PACKAGE}
    # Package-AIO-Manual can be invoked directly and AIO_ZIP_PACKAGE builds in
    # parallel. Keep the install/archive rule ordered after the core target so
    # feature INIs and the compiled FeatureVersions registry always agree.
    DEPENDS
        ${PROJECT_NAME}
        ${CORE_SOURCES}
        ${FFX_RUNTIME_FILES}
        ${STREAMLINE_RUNTIME_FILES}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${AIO_DIR}
    COMMAND
        ${CMAKE_COMMAND} --install ${CMAKE_BINARY_DIR} --prefix ${AIO_DIR}
        --config $<CONFIG>
    COMMAND
        ${CMAKE_COMMAND} "-DNR_PACKAGE_ROOT=${AIO_DIR}" -P
        "${CMAKE_SOURCE_DIR}/cmake/VerifyNeuralRenderingPayload.cmake"
    COMMAND
        ${CMAKE_COMMAND} -E chdir ${AIO_DIR} ${CMAKE_COMMAND} -E tar cfv
        ${AIO_PACKAGE} --format=7zip -- .
    COMMENT "Creating AIO zip package (manual)"
)
add_custom_target("Package-AIO-Manual" DEPENDS ${AIO_PACKAGE})

if(AIO_ZIP_TO_DIST)
    add_custom_target(AIO_ZIP_PACKAGE ALL)
    add_dependencies(AIO_ZIP_PACKAGE Package-AIO-Manual)
endif()

# #######################################################################################################################
# # Shader Unit Tests
# #######################################################################################################################
if(BUILD_SHADER_TESTS)
    message(STATUS "Adding shader tests subdirectory")
    enable_testing() # Enable CTest integration for shader tests
    add_subdirectory(tests/shaders)

    # Add a custom target that runs the shader tests
    # Users can run this manually with: cmake --build <build-dir> --target run_shader_tests
    # Runs the test executable directly (not via CTest) to show discovery count
    add_custom_target(
        run_shader_tests
        COMMAND $<TARGET_FILE:shader_tests> --reporter compact
        DEPENDS shader_tests
        WORKING_DIRECTORY $<TARGET_FILE_DIR:shader_tests>
        COMMENT "Running shader unit tests..."
        VERBATIM
    )

    # Make all package targets depend on shader tests passing
    add_dependencies("Package-Core" run_shader_tests)
    add_dependencies("Package-AIO-Manual" run_shader_tests)
    foreach(FEATURE_PATH ${FEATURE_PATHS})
        get_filename_component(FEATURE ${FEATURE_PATH} NAME)
        string(REPLACE " " "" FEATURE ${FEATURE})
        string(REPLACE "-" "" FEATURE ${FEATURE})
        if(TARGET "Package-${FEATURE}")
            add_dependencies("Package-${FEATURE}" run_shader_tests)
        endif()
    endforeach()

    # Make shader deployment targets depend on tests passing
    if(TARGET prepare_shaders)
        add_dependencies(prepare_shaders run_shader_tests)
    endif()
    if(TARGET DEPLOY_ALL)
        add_dependencies(DEPLOY_ALL run_shader_tests)
    endif()

    message(
        STATUS
        "Package and shader deployment targets will automatically run shader tests before deploying"
    )
endif()

if(BUILD_CONTROLLER_TESTS)
    enable_testing()
    add_test(
        NAME ShaderStaging
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/Testing/ShaderStaging"
            "-DTEST_GENERATOR=${CMAKE_GENERATOR}" -P
            "${PROJECT_SOURCE_DIR}/tests/shader_staging_test.cmake"
    )
    add_test(
        NAME RuntimeDownloadPolicy
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/Testing/RuntimeDownloadPolicy"
            -P "${PROJECT_SOURCE_DIR}/tests/runtime_download_policy_test.cmake"
    )
    get_property(
        _targets_before_controller_tests
        DIRECTORY
        PROPERTY BUILDSYSTEM_TARGETS
    )

    add_executable(water_horizon_draw_test tests/water_horizon_draw_test.cpp)
    target_compile_features(water_horizon_draw_test PRIVATE cxx_std_20)
    target_include_directories(water_horizon_draw_test PRIVATE src)
    target_link_libraries(water_horizon_draw_test PRIVATE d3d11 d3dcompiler)
    add_test(
        NAME WaterHorizonDraw
        COMMAND water_horizon_draw_test "${PROJECT_SOURCE_DIR}/package/Shaders"
    )
    set_tests_properties(
        WaterHorizonDraw
        PROPERTIES LABELS "ControllerTests;ShaderTests"
    )

    add_test(
        NAME ScreenshotApiContract
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}" -P
            "${PROJECT_SOURCE_DIR}/tests/screenshot_api_contract_test.cmake"
    )
    add_test(
        NAME MenuDevBenchPreflightContract
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}" -P
            "${PROJECT_SOURCE_DIR}/tests/menu_devbench_preflight_contract_test.cmake"
    )
    add_test(
        NAME FeaturePresetCompatibilityContract
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}" -P
            "${PROJECT_SOURCE_DIR}/tests/feature_preset_compatibility_contract_test.cmake"
    )
    add_test(
        NAME PerformanceTuningDevBenchContract
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}" -P
            "${PROJECT_SOURCE_DIR}/tests/performance_tuning_devbench_contract_test.cmake"
    )
    add_test(
        NAME VRMenuUiContract
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}" -P
            "${PROJECT_SOURCE_DIR}/tests/vr_menu_ui_contract_test.cmake"
    )
    set_tests_properties(
        MenuDevBenchPreflightContract
        PerformanceTuningDevBenchContract
        VRMenuUiContract
        FeaturePresetCompatibilityContract
        PROPERTIES LABELS "ControllerTests"
    )
    add_test(
        NAME EditorLightPickerContract
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}" -P
            "${PROJECT_SOURCE_DIR}/tests/editor_light_picker_contract_test.cmake"
    )
    set_tests_properties(
        EditorLightPickerContract
        PROPERTIES LABELS "ControllerTests"
    )
    add_test(
        NAME NvidiaPipelineContract
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}" -P
            "${PROJECT_SOURCE_DIR}/tests/nvidia_pipeline_contract_test.cmake"
    )
    set_tests_properties(
        NvidiaPipelineContract
        PROPERTIES LABELS "ControllerTests"
    )
    add_test(
        NAME StreamlineCompatibleHeaders
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/Testing/StreamlineCompatibleHeaders"
            "-DTEST_GENERATOR=${CMAKE_GENERATOR}" -P
            "${PROJECT_SOURCE_DIR}/tests/streamline_compatible_headers_test.cmake"
    )
    set_tests_properties(
        StreamlineCompatibleHeaders
        PROPERTIES LABELS "ControllerTests"
    )

    add_test(
        NAME BuildProvenance
        COMMAND
            "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/build_provenance_test.py"
    )
    set_tests_properties(BuildProvenance PROPERTIES LABELS "ControllerTests")

    function(add_controller_test TARGET_NAME TEST_NAME SOURCE_FILE)
        add_executable(${TARGET_NAME} EXCLUDE_FROM_ALL ${SOURCE_FILE})
        target_compile_features(${TARGET_NAME} PRIVATE cxx_std_23)
        target_include_directories(
            ${TARGET_NAME}
            PRIVATE "${PROJECT_SOURCE_DIR}/src"
        )
        add_test(NAME ${TEST_NAME} COMMAND ${TARGET_NAME})
        set_tests_properties(${TEST_NAME} PROPERTIES LABELS "ControllerTests")
    endfunction()

    include(tests/upscaling_contracts.cmake)

    set(_feature_control_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/feature-control"
    )
    add_custom_command(
        OUTPUT "${_feature_control_test_dir}/feature_control_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_feature_control_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_feature_control.cmake"
        DEPENDS
            src/Api/FeatureSettingsMutation.h
            tests/extract_feature_control.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(feature_control_mutation_test FeatureControlMutation tests/feature_control_mutation_test.cpp)
    target_sources(
        feature_control_mutation_test
        PRIVATE "${_feature_control_test_dir}/feature_control_under_test.h"
    )
    target_include_directories(
        feature_control_mutation_test
        PRIVATE "${_feature_control_test_dir}"
    )
    target_link_libraries(
        feature_control_mutation_test
        PRIVATE nlohmann_json::nlohmann_json
    )

    add_controller_test(startup_memory_test StartupMemory tests/startup_memory_test.cpp)
    set(_startup_memory_ui_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/startup-memory-ui"
    )
    add_custom_command(
        OUTPUT
            "${_startup_memory_ui_dir}/startup_memory_helpers.h"
            "${_startup_memory_ui_dir}/startup_memory_draw.h"
            "${_startup_memory_ui_dir}/startup_memory_keyboard.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_startup_memory_ui_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_startup_memory_ui.cmake"
        DEPENDS
            src/Menu/StartupMemoryWarning.cpp
            src/Menu.cpp
            tests/extract_startup_memory_ui.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(startup_memory_ui_test StartupMemoryUI tests/startup_memory_ui_test.cpp)
    target_sources(
        startup_memory_ui_test
        PRIVATE
            "${_startup_memory_ui_dir}/startup_memory_helpers.h"
            "${_startup_memory_ui_dir}/startup_memory_draw.h"
            "${_startup_memory_ui_dir}/startup_memory_keyboard.h"
    )
    target_include_directories(
        startup_memory_ui_test
        PRIVATE "${_startup_memory_ui_dir}"
    )
    target_link_libraries(startup_memory_ui_test PRIVATE imgui::imgui)

    set(_water_taa_test_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/water-taa")
    set(_water_taa_test_header "${_water_taa_test_dir}/water_taa_under_test.h")
    add_custom_command(
        OUTPUT "${_water_taa_test_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_water_taa_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_water_taa.cmake"
        DEPENDS
            src/Features/Upscaling.cpp
            tests/extract_water_taa.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(water_taa_test WaterTAA tests/water_taa_test.cpp)
    target_sources(water_taa_test PRIVATE "${_water_taa_test_header}")
    target_include_directories(water_taa_test PRIVATE "${_water_taa_test_dir}")

    add_controller_test(settings_search_test SettingsSearch tests/settings_search_test.cpp)
    add_test(
        NAME ControlCatalog
        COMMAND
            "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/control_catalog_test.py"
    )
    set_tests_properties(ControlCatalog PROPERTIES LABELS "ControllerTests")

    set(_performance_cost_defines_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/performance-cost-defines"
    )
    set(_performance_cost_defines_header
        "${_performance_cost_defines_dir}/performance_cost_defines_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_performance_cost_defines_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_performance_cost_defines_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_performance_cost_defines.cmake"
        DEPENDS
            src/State.cpp
            tests/extract_performance_cost_defines.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    foreach(_suffix IN ITEMS on off)
        add_controller_test(performance_cost_experiments_${_suffix}_test PerformanceCostExperiments_${_suffix} tests/performance_cost_experiments_test.cpp)
        target_sources(
            performance_cost_experiments_${_suffix}_test
            PRIVATE "${_performance_cost_defines_header}"
        )
        target_include_directories(
            performance_cost_experiments_${_suffix}_test
            PRIVATE "${_performance_cost_defines_dir}"
        )
        target_link_libraries(
            performance_cost_experiments_${_suffix}_test
            PRIVATE pystring::pystring
        )
        if(_suffix STREQUAL "on")
            target_compile_definitions(
                performance_cost_experiments_${_suffix}_test
                PRIVATE DEVBENCH_BRIDGE_ENABLED
            )
            target_link_libraries(
                performance_cost_experiments_${_suffix}_test
                PRIVATE nlohmann_json::nlohmann_json
            )
        endif()
    endforeach()
    add_controller_test(shader_descriptor_test ShaderDescriptor tests/shader_descriptor_test.cpp)
    add_controller_test(rigid_motion_history_test RigidMotionHistory tests/rigid_motion_history_test.cpp)
    set(_rigid_motion_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/rigid-motion-test"
    )
    add_custom_command(
        OUTPUT "${_rigid_motion_test_dir}/rigid_motion_runtime_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_rigid_motion_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_rigid_motion_runtime.cmake"
        DEPENDS
            src/EngineFixes/VRRigidMotionHistory.cpp
            tests/extract_rigid_motion_runtime.cmake
        VERBATIM
    )
    add_controller_test(rigid_motion_runtime_test RigidMotionRuntime tests/rigid_motion_runtime_test.cpp)
    target_sources(
        rigid_motion_runtime_test
        PRIVATE "${_rigid_motion_test_dir}/rigid_motion_runtime_under_test.h"
    )
    target_include_directories(
        rigid_motion_runtime_test
        PRIVATE "${_rigid_motion_test_dir}"
    )
    target_link_libraries(
        rigid_motion_runtime_test
        PRIVATE unordered_dense::unordered_dense
    )
    target_compile_options(
        rigid_motion_runtime_test
        PRIVATE "$<$<AND:$<CXX_COMPILER_ID:MSVC>,$<CONFIG:Release>>:/fp:fast>"
    )
    add_controller_test(texture_alpha_test TextureAlpha tests/texture_alpha_test.cpp)
    target_link_libraries(
        texture_alpha_test
        PRIVATE Microsoft::DirectXTex ole32 windowscodecs
    )
    set(_empty_overlay_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/empty-overlay-test"
    )
    add_custom_command(
        OUTPUT "${_empty_overlay_test_dir}/empty_overlay_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_empty_overlay_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_empty_overlay.cmake"
        DEPENDS
            src/EngineFixes/EmptyOverlayCullFix.cpp
            tests/extract_empty_overlay.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(empty_overlay_test EmptyOverlay tests/empty_overlay_test.cpp)
    target_sources(
        empty_overlay_test
        PRIVATE "${_empty_overlay_test_dir}/empty_overlay_under_test.h"
    )
    target_include_directories(
        empty_overlay_test
        PRIVATE "${_empty_overlay_test_dir}"
    )

    set(_tooltip_test_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/tooltip-test")
    add_custom_command(
        OUTPUT
            "${_tooltip_test_dir}/tooltip_under_test.h"
            "${_tooltip_test_dir}/tooltip_wrapper_under_test.h"
            "${_tooltip_test_dir}/tooltip_wrapper_declaration.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_tooltip_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_tooltip.cmake"
        DEPENDS
            src/Utils/UI.cpp
            src/Utils/UI.h
            tests/extract_tooltip.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(tooltip_layout_test TooltipLayout tests/tooltip_layout_test.cpp)
    add_controller_test(culling_detail_test CullingDetail tests/culling_detail_test.cpp)
    target_link_libraries(
        culling_detail_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_controller_test(sun_receiver_trace_test SunReceiverTrace tests/sun_receiver_trace_test.cpp)
    target_link_libraries(sun_receiver_trace_test PRIVATE xbyak::xbyak)
    add_controller_test(sun_receiver_policy_test SunReceiverPolicy tests/sun_receiver_policy_test.cpp)
    add_controller_test(sun_receiver_log_test SunReceiverLog tests/sun_receiver_log_test.cpp)
    set(_sun_receiver_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/sun-receiver-test"
    )
    set(_sun_receiver_test_headers
        "${_sun_receiver_test_dir}/sun_receiver_state_under_test.h"
        "${_sun_receiver_test_dir}/sun_receiver_pass_under_test.h"
        "${_sun_receiver_test_dir}/sun_receiver_status_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_sun_receiver_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_sun_receiver_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_sun_receiver_runtime.cmake"
        DEPENDS
            src/EngineFixes/SunShadowReceiverFix.cpp
            tests/extract_sun_receiver_runtime.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_custom_target(
        sun_receiver_test_sources
        DEPENDS ${_sun_receiver_test_headers}
    )
    add_controller_test(sun_receiver_runtime_test SunReceiverRuntime tests/sun_receiver_runtime_test.cpp)
    add_controller_test(sun_receiver_runtime_devbench_test SunReceiverRuntimeDevBench tests/sun_receiver_runtime_test.cpp)
    foreach(
        target
        IN
        ITEMS sun_receiver_runtime_test sun_receiver_runtime_devbench_test
    )
        add_dependencies(${target} sun_receiver_test_sources)
        target_include_directories(
            ${target}
            PRIVATE "${_sun_receiver_test_dir}"
        )
        target_compile_options(
            ${target}
            PRIVATE
                "$<$<AND:$<CXX_COMPILER_ID:MSVC>,$<CONFIG:Release>>:/O2;/fp:fast>"
        )
    endforeach()
    target_compile_definitions(
        sun_receiver_runtime_devbench_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED
    )
    set(_plugin_compatibility_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/plugin-compatibility-test"
    )
    add_custom_command(
        OUTPUT
            "${_plugin_compatibility_test_dir}/plugin_compatibility_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_plugin_compatibility_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_plugin_compatibility.cmake"
        DEPENDS
            "${PROJECT_SOURCE_DIR}/src/XSEPlugin.cpp"
            "${PROJECT_SOURCE_DIR}/tests/extract_plugin_compatibility.cmake"
            "${PROJECT_SOURCE_DIR}/tests/extract_source_region.cmake"
        VERBATIM
    )
    add_controller_test(plugin_compatibility_test PluginCompatibility tests/plugin_compatibility_test.cpp)
    set_tests_properties(
        PluginCompatibility
        PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    )
    target_sources(
        plugin_compatibility_test
        PRIVATE
            "${_plugin_compatibility_test_dir}/plugin_compatibility_under_test.h"
    )
    target_include_directories(
        plugin_compatibility_test
        PRIVATE "${_plugin_compatibility_test_dir}"
    )
    target_link_libraries(
        sun_receiver_policy_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    target_sources(
        tooltip_layout_test
        PRIVATE
            "${_tooltip_test_dir}/tooltip_under_test.h"
            "${_tooltip_test_dir}/tooltip_wrapper_under_test.h"
            "${_tooltip_test_dir}/tooltip_wrapper_declaration.h"
    )
    target_include_directories(
        tooltip_layout_test
        PRIVATE "${_tooltip_test_dir}"
    )
    target_link_libraries(tooltip_layout_test PRIVATE imgui::imgui)

    file(
        GLOB_RECURSE _settings_ui_sources
        CONFIGURE_DEPENDS
        "${PROJECT_SOURCE_DIR}/src/*.cpp"
    )
    set(_settings_ui_dir "${CMAKE_CURRENT_BINARY_DIR}/settings_ui_test")
    add_custom_command(
        OUTPUT
            "${_settings_ui_dir}/settings_page_under_test.h"
            "${_settings_ui_dir}/settings_widget_under_test.h"
            "${_settings_ui_dir}/settings_widget_declarations.h"
            "${_settings_ui_dir}/settings_notices_under_test.h"
            "${_settings_ui_dir}/settings_lighting_pages_under_test.h"
            "${_settings_ui_dir}/settings_grass_under_test.h"
            "${_settings_ui_dir}/settings_shadow_culling_under_test.h"
            "${_settings_ui_dir}/settings_llf_shadows_under_test.h"
            "${_settings_ui_dir}/settings_llf_contact_shadows_under_test.h"
            "${_settings_ui_dir}/settings_model_resolution_under_test.h"
            "${_settings_ui_dir}/menu_settings_under_test.h"
            "${_settings_ui_dir}/settings_footer_under_test.h"
            "${_settings_ui_dir}/settings_global_actions_under_test.h"
            "${_settings_ui_dir}/feature_settings_save_under_test.h"
            "${_settings_ui_dir}/settings_restore_under_test.h"
            "${_settings_ui_dir}/settings_renderdoc_under_test.h"
            "${_settings_ui_dir}/settings_renderdoc_frames_under_test.h"
            "${_settings_ui_dir}/settings_annotations_under_test.h"
            "${_settings_ui_dir}/settings_profiling_enabled_under_test.h"
            "${_settings_ui_dir}/settings_performance_counters_under_test.h"
            "${_settings_ui_dir}/settings_external_actions_under_test.h"
            "${_settings_ui_dir}/settings_stabilizer_navigation_under_test.h"
            "${_settings_ui_dir}/settings_uint_checkbox_under_test.h"
            "${_settings_ui_dir}/settings_foliage_under_test.h"
            "${_settings_ui_dir}/settings_foliage_fields_under_test.h"
            "${_settings_ui_dir}/settings_skin_controls_under_test.h"
            "${_settings_ui_dir}/settings_skin_under_test.h"
            "${_settings_ui_dir}/settings_skin_fields_under_test.h"
            "${_settings_ui_dir}/settings_advanced_skin_fields_under_test.h"
            "${_settings_ui_dir}/settings_advanced_skin_metadata_under_test.h"
            "${_settings_ui_dir}/settings_advanced_skin_save_under_test.h"
            "${_settings_ui_dir}/settings_advanced_skin_under_test.h"
            "${_settings_ui_dir}/settings_ui_inventory_under_test.h"
            "${_settings_ui_dir}/settings_shell_under_test.h"
            "${_settings_ui_dir}/settings_recording_files_under_test.h"
            "${_settings_ui_dir}/settings_capture_feedback_under_test.h"
            "${_settings_ui_dir}/settings_constraint_warning_under_test.h"
            "${_settings_ui_dir}/settings_performance_navigation_under_test.h"
            "${_settings_ui_dir}/settings_recording_owner_under_test.h"
            "${_settings_ui_dir}/settings_recording_controls_under_test.h"
            "${_settings_ui_dir}/settings_measurement_ownership_under_test.h"
            "${_settings_ui_dir}/settings_adaptive_presets_under_test.h"
            "${_settings_ui_dir}/settings_results_under_test.h"
        COMMAND
            "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/ui_page_inventory.py" --root
            "${PROJECT_SOURCE_DIR}" --header
            "${_settings_ui_dir}/settings_ui_inventory_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_settings_ui_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_settings_ui.cmake"
        DEPENDS
            src/Menu/FeatureListRenderer.cpp
            src/Menu/SettingsActions.cpp
            src/Menu/ProfileExchange.cpp
            src/State.cpp
            src/Menu/ExternalSettingsPage.h
            src/Menu/StabilizerPage.cpp
            src/Menu/SettingsPage.cpp
            src/Menu.h
            src/Menu.cpp
            src/Features/VolumetricLighting.cpp
            src/Features/LightLimitFix.cpp
            src/Features/LightLimitFix/ShadowCulling.cpp
            src/Features/FoliageLighting.cpp
            src/Features/FoliageLighting.h
            src/Features/SubsurfaceScattering.cpp
            src/Features/SubsurfaceScattering.h
            src/Features/Skin.cpp
            src/Features/Skin.h
            src/Features/DynamicCubemaps.cpp
            src/Utils/UI.cpp
            src/Utils/WinApi.cpp
            src/Features/Upscaling.cpp
            src/Features/Upscaling/NeuralRendering/HostSettingsUI.cpp
            tests/extract_source_region.cmake
            src/Utils/Slider.cpp
            src/Utils/UI.h
            tests/extract_settings_ui.cmake
            tests/ui_page_inventory.py
            ${_settings_ui_sources}
        VERBATIM
    )
    add_controller_test(settings_ui_test SettingsUI tests/settings_ui_test.cpp)
    target_sources(
        settings_ui_test
        PRIVATE
            "${_settings_ui_dir}/settings_page_under_test.h"
            "${_settings_ui_dir}/settings_widget_under_test.h"
            "${_settings_ui_dir}/settings_widget_declarations.h"
            "${_settings_ui_dir}/settings_notices_under_test.h"
            "${_settings_ui_dir}/settings_lighting_pages_under_test.h"
            "${_settings_ui_dir}/settings_grass_under_test.h"
            "${_settings_ui_dir}/settings_shadow_culling_under_test.h"
            "${_settings_ui_dir}/settings_llf_shadows_under_test.h"
            "${_settings_ui_dir}/settings_llf_contact_shadows_under_test.h"
            "${_settings_ui_dir}/settings_model_resolution_under_test.h"
            "${_settings_ui_dir}/menu_settings_under_test.h"
            "${_settings_ui_dir}/settings_footer_under_test.h"
            "${_settings_ui_dir}/settings_global_actions_under_test.h"
            "${_settings_ui_dir}/feature_settings_save_under_test.h"
            "${_settings_ui_dir}/settings_restore_under_test.h"
            "${_settings_ui_dir}/settings_renderdoc_under_test.h"
            "${_settings_ui_dir}/settings_renderdoc_frames_under_test.h"
            "${_settings_ui_dir}/settings_annotations_under_test.h"
            "${_settings_ui_dir}/settings_profiling_enabled_under_test.h"
            "${_settings_ui_dir}/settings_performance_counters_under_test.h"
            "${_settings_ui_dir}/settings_external_actions_under_test.h"
            "${_settings_ui_dir}/settings_stabilizer_navigation_under_test.h"
            "${_settings_ui_dir}/settings_uint_checkbox_under_test.h"
            "${_settings_ui_dir}/settings_foliage_under_test.h"
            "${_settings_ui_dir}/settings_foliage_fields_under_test.h"
            "${_settings_ui_dir}/settings_skin_controls_under_test.h"
            "${_settings_ui_dir}/settings_skin_under_test.h"
            "${_settings_ui_dir}/settings_skin_fields_under_test.h"
            "${_settings_ui_dir}/settings_advanced_skin_fields_under_test.h"
            "${_settings_ui_dir}/settings_advanced_skin_metadata_under_test.h"
            "${_settings_ui_dir}/settings_advanced_skin_save_under_test.h"
            "${_settings_ui_dir}/settings_advanced_skin_under_test.h"
            "${_settings_ui_dir}/settings_ui_inventory_under_test.h"
            "${_settings_ui_dir}/settings_shell_under_test.h"
            "${_settings_ui_dir}/settings_capture_feedback_under_test.h"
            "${_settings_ui_dir}/settings_constraint_warning_under_test.h"
            "${_settings_ui_dir}/settings_performance_navigation_under_test.h"
            "${_settings_ui_dir}/settings_recording_owner_under_test.h"
            "${_settings_ui_dir}/settings_recording_controls_under_test.h"
            "${_settings_ui_dir}/settings_measurement_ownership_under_test.h"
            "${_settings_ui_dir}/settings_adaptive_presets_under_test.h"
            "${_settings_ui_dir}/settings_results_under_test.h"
    )
    target_sources(
        settings_ui_test
        PRIVATE
            src/Menu/PerformanceResults.cpp
            src/Menu/PerformanceResultsReport.cpp
            src/Menu/PerformanceResultsCharts.cpp
            src/PresetCompatibility.cpp
            src/Presets/SettingsDomains.cpp
            src/Features/SeasonalWeatherConfig.cpp
            src/Features/SnowCover/Config.cpp
    )
    target_include_directories(settings_ui_test PRIVATE "${_settings_ui_dir}")
    find_package(fmt CONFIG REQUIRED)
    target_link_libraries(
        settings_ui_test
        PRIVATE imgui::imgui nlohmann_json::nlohmann_json fmt::fmt
    )
    target_compile_definitions(settings_ui_test PRIVATE DEVBENCH_BRIDGE_ENABLED)
    set_tests_properties(SettingsUI PROPERTIES TIMEOUT 30)

    set(_menu_ui_navigation_dir
        "${CMAKE_CURRENT_BINARY_DIR}/menu_ui_navigation_test"
    )
    add_custom_command(
        OUTPUT
            "${_menu_ui_navigation_dir}/menu_ui_navigation_under_test.h"
            "${_menu_ui_navigation_dir}/menu_overview_preference_under_test.h"
            "${_menu_ui_navigation_dir}/feature_settings_action_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_menu_ui_navigation_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_menu_ui_navigation.cmake"
        DEPENDS
            src/MenuDevBenchBridge.cpp
            src/Menu/SettingsNavigation.h
            tests/extract_menu_ui_navigation.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(menu_ui_navigation_test MenuUINavigation tests/menu_ui_navigation_test.cpp)
    target_sources(
        menu_ui_navigation_test
        PRIVATE
            "${_menu_ui_navigation_dir}/menu_ui_navigation_under_test.h"
            "${_menu_ui_navigation_dir}/feature_settings_action_under_test.h"
    )
    target_include_directories(
        menu_ui_navigation_test
        PRIVATE "${_menu_ui_navigation_dir}"
    )
    target_link_libraries(
        menu_ui_navigation_test
        PRIVATE nlohmann_json::nlohmann_json
    )

    set(_vr_interface_settings_dir
        "${CMAKE_CURRENT_BINARY_DIR}/vr_interface_settings_test"
    )
    add_custom_command(
        OUTPUT
            "${_vr_interface_settings_dir}/vr_interface_settings_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_vr_interface_settings_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_vr_interface_settings.cmake"
        DEPENDS
            src/Features/VR.cpp
            src/Features/VR.h
            tests/extract_vr_interface_settings.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(vr_interface_settings_test VRInterfaceSettings tests/vr_interface_settings_test.cpp)
    target_sources(
        vr_interface_settings_test
        PRIVATE
            "${_vr_interface_settings_dir}/vr_interface_settings_under_test.h"
    )
    target_include_directories(
        vr_interface_settings_test
        PRIVATE "${_vr_interface_settings_dir}"
    )
    target_link_libraries(
        vr_interface_settings_test
        PRIVATE nlohmann_json::nlohmann_json
    )

    add_test(
        NAME SceneNumericCatalog
        COMMAND
            "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/scene_numeric_catalog_test.py"
    )
    set_tests_properties(
        SceneNumericCatalog
        PROPERTIES LABELS "ControllerTests"
    )

    add_controller_test(scene_numeric_ranges_test SceneNumericRanges tests/scene_numeric_ranges_test.cpp)
    add_dependencies(scene_numeric_ranges_test csx_scene_numeric_ranges)
    target_sources(
        scene_numeric_ranges_test
        PRIVATE
            src/Presets/LookScenes.cpp
            src/Presets/SceneNumericRanges.cpp
            src/Presets/SettingsDomains.cpp
            src/Features/SeasonalWeatherConfig.cpp
            src/Features/SnowCover/Config.cpp
            "${CSX_SCENE_NUMERIC_RANGES}"
    )
    target_link_libraries(
        scene_numeric_ranges_test
        PRIVATE nlohmann_json::nlohmann_json
    )

    add_controller_test(look_scene_runtime_test LookSceneRuntime tests/look_scene_runtime_test.cpp)
    add_dependencies(look_scene_runtime_test csx_scene_numeric_ranges)
    set(_look_scene_test
        "${CMAKE_CURRENT_BINARY_DIR}/look_scene_runtime_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_look_scene_test}"
        COMMAND
            ${CMAKE_COMMAND} -DPROJECT_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
            -DOUTPUT_FILE=${_look_scene_test} -P
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/extract_look_scene_runtime.cmake"
        DEPENDS
            src/Presets/LookSceneRuntime.cpp
            src/SceneSettingsManager.cpp
            tests/extract_look_scene_runtime.cmake
        VERBATIM
    )
    target_sources(
        look_scene_runtime_test
        PRIVATE
            "${_look_scene_test}"
            src/Presets/LookScenes.cpp
            src/Presets/SceneNumericRanges.cpp
            "${CSX_SCENE_NUMERIC_RANGES}"
            src/Presets/SettingsDomains.cpp
            src/Features/SeasonalWeatherConfig.cpp
            src/Features/SnowCover/Config.cpp
    )
    target_include_directories(
        look_scene_runtime_test
        PRIVATE "${CMAKE_CURRENT_BINARY_DIR}"
    )
    target_link_libraries(
        look_scene_runtime_test
        PRIVATE nlohmann_json::nlohmann_json
    )

    add_controller_test(path_validation_test PathValidation tests/path_validation_test.cpp)
    set(_shadow_caster_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/shadow-caster-test"
    )
    add_custom_command(
        OUTPUT "${_shadow_caster_test_dir}/shadow_caster_flag_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_shadow_caster_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_shadow_caster_flag.cmake"
        DEPENDS
            src/EngineFixes/ShadowCasterFlagFix.cpp
            tests/extract_shadow_caster_flag.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    foreach(_variant production devbench)
        set(_target "shadow_caster_flag_${_variant}_test")
        add_controller_test(${_target} "ShadowCasterFlag-${_variant}" tests/shadow_caster_flag_test.cpp)
        target_sources(
            ${_target}
            PRIVATE "${_shadow_caster_test_dir}/shadow_caster_flag_under_test.h"
        )
        target_include_directories(
            ${_target}
            PRIVATE "${_shadow_caster_test_dir}"
        )
        if(_variant STREQUAL "devbench")
            target_compile_definitions(
                ${_target}
                PRIVATE DEVBENCH_BRIDGE_ENABLED
            )
        endif()
    endforeach()
    add_controller_test(look_profiles_test LookProfiles tests/look_profiles_test.cpp)
    add_dependencies(look_profiles_test csx_scene_numeric_ranges)
    set(_look_profiles_test
        "${CMAKE_CURRENT_BINARY_DIR}/look_profiles_under_test.h"
    )
    file(GLOB _visuals_serializers CONFIGURE_DEPENDS "src/Features/*.cpp")
    add_custom_command(
        OUTPUT "${_look_profiles_test}"
        COMMAND
            ${CMAKE_COMMAND} -DPROJECT_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
            -DOUTPUT_FILE=${_look_profiles_test} -P
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/extract_look_profiles.cmake"
        DEPENDS
            src/Presets/LookProfiles.cpp
            src/Presets/ModlistProfiles.cpp
            src/Features/AdaptiveBrightness.cpp
            src/Features/AdaptiveBrightness.h
            src/SettingsMigrations.cpp
            src/Features/Bloom.cpp
            tests/extract_look_profiles.cmake
            tests/extract_visuals_export.cmake
            src/Features/Upscaling/SettingsSerialization.cpp
            src/Menu.cpp
            src/TruePBR.cpp
            src/Features/DetailMapsConfig.h
            src/Features/Upscaling/NeuralRendering/CharacterSettingsJson.h
            ${_visuals_serializers}
        VERBATIM
    )
    target_sources(
        look_profiles_test
        PRIVATE
            "${_look_profiles_test}"
            src/Presets/SettingsDomains.cpp
            src/Features/SeasonalWeatherConfig.cpp
            src/Features/SnowCover/Config.cpp
            src/Presets/LookScenes.cpp
            src/Presets/SceneNumericRanges.cpp
            "${CSX_SCENE_NUMERIC_RANGES}"
            src/Presets/LookPack.cpp
            src/Presets/ModlistSettings.cpp
            src/PresetCompatibility.cpp
            src/Utils/PathValidation.cpp
    )
    target_include_directories(
        look_profiles_test
        PRIVATE "${CMAKE_CURRENT_BINARY_DIR}"
    )
    target_link_libraries(
        look_profiles_test
        PRIVATE nlohmann_json::nlohmann_json
    )

    add_controller_test(performance_profiles_test PerformanceProfiles tests/performance_profiles_test.cpp)
    set(_performance_profiles_dir
        "${CMAKE_CURRENT_BINARY_DIR}/performance-profiles"
    )
    add_custom_command(
        OUTPUT
            "${_performance_profiles_dir}/performance_profile_actions_under_test.h"
            "${_performance_profiles_dir}/ssgi_presets_under_test.h"
            "${_performance_profiles_dir}/vr_profile_toggle_under_test.h"
            "${_performance_profiles_dir}/performance_feature_toggle_under_test.h"
            "${_performance_profiles_dir}/performance_feature_transaction_under_test.h"
        BYPRODUCTS
            "${_performance_profiles_dir}/ssgi_settings.h"
            "${_performance_profiles_dir}/ssgi_settings_json.h"
            "${_performance_profiles_dir}/ssgi_settings_reload.h"
        COMMAND
            ${CMAKE_COMMAND} -DPROJECT_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
            -DOUTPUT_DIRECTORY=${_performance_profiles_dir} -P
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/extract_performance_profiles.cmake"
        DEPENDS
            src/Menu/PerformancePage.cpp
            src/Menu/FeaturePresets.cpp
            src/Menu/PerformanceTuningRenderer.cpp
            src/Features/ScreenSpaceGI.cpp
            src/Features/ScreenSpaceGI.h
            src/Features/VR.cpp
            tests/extract_performance_profiles.cmake
            tests/extract_ssgi_settings_reload.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    target_sources(
        performance_profiles_test
        PRIVATE
            src/Utils/HardwareClassification.cpp
            src/Presets/SettingsDomains.cpp
            src/Features/SeasonalWeatherConfig.cpp
            src/Features/SnowCover/Config.cpp
            "${_performance_profiles_dir}/performance_profile_actions_under_test.h"
            "${_performance_profiles_dir}/ssgi_presets_under_test.h"
            "${_performance_profiles_dir}/vr_profile_toggle_under_test.h"
            "${_performance_profiles_dir}/performance_feature_toggle_under_test.h"
            "${_performance_profiles_dir}/performance_feature_transaction_under_test.h"
    )
    target_include_directories(
        performance_profiles_test
        PRIVATE "${_performance_profiles_dir}"
    )
    target_link_libraries(
        performance_profiles_test
        PRIVATE nlohmann_json::nlohmann_json imgui::imgui
    )

    add_controller_test(grass_placement_test GrassPlacement tests/grass_placement_test.cpp)
    set(_grass_placement_dir "${CMAKE_CURRENT_BINARY_DIR}/grass-placement-test")
    set(_grass_placement_sources
        "${_grass_placement_dir}/grass_placement_cell_profile.h"
        "${_grass_placement_dir}/grass_placement_invalidation.h"
        "${_grass_placement_dir}/grass_placement_cells.h"
        "${_grass_placement_dir}/grass_placement_configuration.h"
        "${_grass_placement_dir}/grass_placement_model.h"
        "${_grass_placement_dir}/grass_placement_offsets.h"
    )
    add_custom_command(
        OUTPUT ${_grass_placement_sources}
        COMMAND
            ${CMAKE_COMMAND} "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_grass_placement_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_grass_placement.cmake"
        DEPENDS
            src/Features/GrassPlacement.cpp
            tests/extract_grass_placement.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    target_sources(grass_placement_test PRIVATE ${_grass_placement_sources})
    target_include_directories(
        grass_placement_test
        PRIVATE "${_grass_placement_dir}"
    )
    target_link_libraries(
        grass_placement_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_controller_test(grass_draw_batch_test GrassOptimizationPolicy tests/grass_draw_batch_test.cpp)
    add_controller_test(depth_pyramid_policy_test DepthPyramidPolicy tests/depth_pyramid_policy_test.cpp)
    add_controller_test(render_extent_test RenderExtent tests/render_extent_test.cpp)
    add_controller_test(grass_pass_cache_test GrassPassCache tests/grass_pass_cache_test.cpp)
    add_controller_test(grass_bucket_preparation_test GrassBucketPreparation tests/grass_bucket_preparation_test.cpp)
    add_controller_test(grass_capture_preparation_test GrassCapturePreparation tests/grass_capture_preparation_test.cpp)
    add_controller_test(grass_telemetry_test GrassTelemetry tests/grass_telemetry_test.cpp)
    target_compile_definitions(
        grass_telemetry_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED
    )
    add_controller_test(grass_runtime_layout_test GrassRuntimeLayout tests/grass_runtime_layout_test.cpp)
    target_link_libraries(
        grass_runtime_layout_test
        PRIVATE CommonLibSSE::CommonLibSSE
    )

    add_controller_test(
        vr_fps_stabilizer_config_test
        VRFpsStabilizerConfig
        tests/vr_fps_stabilizer_config_test.cpp
    )
    add_controller_test(
        vr_loading_state_test
        VRLoadingState
        tests/vr_loading_state_test.cpp
    )
    target_sources(
        vr_loading_state_test PRIVATE
        tests/vr_loading_state_peer.cpp
        src/Features/Upscaling/VRLoadingState.cpp
    )
    set_tests_properties(VRLoadingState PROPERTIES TIMEOUT 15)
    add_controller_test(
        vr_fps_stabilizer_integration_test
        VRFpsStabilizerIntegration
        tests/vr_fps_stabilizer_integration_test.cpp
    )
    add_controller_test(
        vr_fps_stabilizer_profile_editor_test
        VRFpsStabilizerProfileEditor
        tests/vr_fps_stabilizer_profile_editor_test.cpp
    )
    add_controller_test(
        vr_fps_stabilizer_api_test
        VRFpsStabilizerAPI
        tests/vr_fps_stabilizer_api_test.cpp
    )
    set(_stabilizer_api_test_header
        "${CMAKE_CURRENT_BINARY_DIR}/generated/stabilizer_api_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_stabilizer_api_test_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_FILE=${_stabilizer_api_test_header}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_stabilizer_api.cmake"
        DEPENDS
            src/Features/Upscaling/NeuralRendering/HostConfiguration.cpp
            src/Features/Upscaling/VRMenuPresentation.cpp
            src/Features/Upscaling/VRStabilizer.cpp
            include/VRAPI/CSpluginapi.h
            tests/extract_stabilizer_api.cmake
        VERBATIM
    )
    target_sources(
        vr_fps_stabilizer_api_test
        PRIVATE "${_stabilizer_api_test_header}"
    )
    target_include_directories(
        vr_fps_stabilizer_api_test
        PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated"
    )
    set(_stabilizer_profile_editor_test_header
        "${CMAKE_CURRENT_BINARY_DIR}/generated/stabilizer_profile_editor_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_stabilizer_profile_editor_test_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_FILE=${_stabilizer_profile_editor_test_header}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_stabilizer_profile_editor.cmake"
        DEPENDS
            src/Menu/StabilizerPage.cpp
            src/Features/Upscaling/VRStabilizer.cpp
            tests/extract_stabilizer_profile_editor.cmake
        VERBATIM
    )
    target_sources(
        vr_fps_stabilizer_profile_editor_test
        PRIVATE "${_stabilizer_profile_editor_test_header}"
    )
    target_include_directories(
        vr_fps_stabilizer_profile_editor_test
        PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated"
    )
    set(_stabilizer_test_header
        "${CMAKE_CURRENT_BINARY_DIR}/generated/stabilizer_integration_under_test.h"
    )
    set(_stabilizer_intent_test_header
        "${CMAKE_CURRENT_BINARY_DIR}/generated/stabilizer_intent_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_stabilizer_test_header}" "${_stabilizer_intent_test_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_FILE=${_stabilizer_test_header}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_stabilizer_integration.cmake"
        DEPENDS
            src/Features/VR/StabilizerIntegration.cpp
            src/Menu/StabilizerPage.cpp
            src/Features/Upscaling/VRStabilizer.cpp
            tests/extract_stabilizer_integration.cmake
        VERBATIM
    )
    target_sources(
        vr_fps_stabilizer_integration_test
        PRIVATE "${_stabilizer_test_header}" "${_stabilizer_intent_test_header}"
    )
    target_include_directories(
        vr_fps_stabilizer_integration_test
        PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated"
    )

    function(add_tracy_boundary_test enabled)
        set(_tracy_boundary_target tracy_boundary_${enabled}_test)
        add_controller_test(
            ${_tracy_boundary_target}
            TracyBuildBoundary_${enabled}
            tests/tracy_build_boundary_test.cpp
        )
        set(TRACY_SUPPORT ${enabled})
        csx_configure_tracy(${_tracy_boundary_target})
        target_compile_definitions(
            ${_tracy_boundary_target}
            PRIVATE EXPECT_TRACY=$<BOOL:${enabled}>
        )
    endfunction()
    add_tracy_boundary_test(OFF)
    add_tracy_boundary_test(ON)
    target_sources(
        tracy_boundary_OFF_test
        PRIVATE
            src/Diagnostics/D3DTextureLifetimeTracker.cpp
            src/Utils/ResourceSize.cpp
            src/Diagnostics/VRPipelineDiagnostics.cpp
    )

    include("${PROJECT_SOURCE_DIR}/tests/gameft_stack_wait.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/engine_stutters.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/game_setting_persistence.cmake")
    include("${PROJECT_SOURCE_DIR}/cmake/StateDrawTests.cmake")
    set(_shared_sun_test_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/shared_sun")
    set(_shared_sun_test_header
        "${_shared_sun_test_dir}/shared_sun_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_shared_sun_test_header}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_shared_sun_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_shared_sun.cmake"
        DEPENDS
            src/State.cpp
            tests/extract_source_region.cmake
            tests/extract_shared_sun.cmake
        VERBATIM
    )
    add_controller_test(shared_sun_test SharedSun tests/shared_sun_test.cpp)
    target_sources(shared_sun_test PRIVATE ${_shared_sun_test_header})
    target_include_directories(
        shared_sun_test
        PRIVATE "${_shared_sun_test_dir}"
    )

    add_controller_test(alpha_pass_list_test AlphaPassList tests/alpha_pass_list_test.cpp)
    add_controller_test(alpha_sort_test AlphaSort tests/alpha_sort_test.cpp)
    target_link_libraries(alpha_sort_test PRIVATE xbyak::xbyak)
    target_compile_options(
        alpha_sort_test
        PRIVATE "$<$<AND:$<CXX_COMPILER_ID:MSVC>,$<CONFIG:Release>>:/fp:fast>"
    )
    target_compile_definitions(
        alpha_sort_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )
    set_tests_properties(AlphaSort PROPERTIES TIMEOUT 30)
    target_link_libraries(
        alpha_pass_list_test
        PRIVATE unordered_dense::unordered_dense
    )
    set_tests_properties(AlphaPassList PROPERTIES TIMEOUT 30)

    add_controller_test(alpha_pass_list_hooks_test AlphaPassListHooks tests/alpha_pass_list_hooks_test.cpp)
    set(_alpha_pass_list_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/alpha-pass-list"
    )
    add_custom_command(
        OUTPUT "${_alpha_pass_list_test_dir}/alpha_pass_list_hooks.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_alpha_pass_list_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_alpha_pass_list.cmake"
        DEPENDS
            src/EngineFixes/VRAlphaPassListFix.cpp
            tests/extract_alpha_pass_list.cmake
        VERBATIM
    )
    target_sources(
        alpha_pass_list_hooks_test
        PRIVATE "${_alpha_pass_list_test_dir}/alpha_pass_list_hooks.h"
    )
    target_include_directories(
        alpha_pass_list_hooks_test
        PRIVATE "${_alpha_pass_list_test_dir}"
    )
    target_link_libraries(
        alpha_pass_list_hooks_test
        PRIVATE unordered_dense::unordered_dense nlohmann_json::nlohmann_json
    )
    target_compile_definitions(
        alpha_pass_list_hooks_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED NOMINMAX WIN32_LEAN_AND_MEAN
    )
    set_tests_properties(AlphaPassListHooks PROPERTIES TIMEOUT 30)

    add_controller_test(alpha_sort_hooks_test AlphaSortHooks tests/alpha_sort_hooks_test.cpp)
    set(_alpha_sort_test_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/alpha-sort")
    add_custom_command(
        OUTPUT "${_alpha_sort_test_dir}/alpha_sort_hooks.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_alpha_sort_test_dir}"
            -DSOURCE_NAME=VRAlphaSort -DOUTPUT_NAME=alpha_sort_hooks.h -P
            "${PROJECT_SOURCE_DIR}/tests/extract_alpha_pass_list.cmake"
        DEPENDS
            src/EngineFixes/VRAlphaSort.cpp
            tests/extract_alpha_pass_list.cmake
        VERBATIM
    )
    target_sources(
        alpha_sort_hooks_test
        PRIVATE "${_alpha_sort_test_dir}/alpha_sort_hooks.h"
    )
    target_include_directories(
        alpha_sort_hooks_test
        PRIVATE "${_alpha_sort_test_dir}"
    )
    target_link_libraries(
        alpha_sort_hooks_test
        PRIVATE xbyak::xbyak nlohmann_json::nlohmann_json
    )
    target_compile_definitions(
        alpha_sort_hooks_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED NOMINMAX WIN32_LEAN_AND_MEAN
    )
    set_tests_properties(AlphaSortHooks PROPERTIES TIMEOUT 30)

    add_controller_test(
        shadow_batch_submissions_test
        ShadowBatchSubmissions
        tests/shadow_batch_submissions_test.cpp
    )
    target_link_libraries(
        shadow_batch_submissions_test
        PRIVATE unordered_dense::unordered_dense
    )
    set_tests_properties(ShadowBatchSubmissions PROPERTIES TIMEOUT 30)

    add_controller_test(
        shadow_batch_hooks_test
        ShadowBatchHooks
        tests/shadow_batch_hooks_test.cpp
    )
    set(_shadow_batch_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/shadow-batch"
    )
    add_custom_command(
        OUTPUT
            "${_shadow_batch_test_dir}/shadow_batch_hooks.h"
            "${_shadow_batch_test_dir}/shadow_batch_install.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_shadow_batch_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_shadow_batch.cmake"
        DEPENDS
            src/EngineFixes/VRShadowBatch.cpp
            tests/extract_shadow_batch.cmake
        VERBATIM
    )
    target_sources(
        shadow_batch_hooks_test
        PRIVATE "${_shadow_batch_test_dir}/shadow_batch_hooks.h"
    )
    target_include_directories(
        shadow_batch_hooks_test
        PRIVATE "${_shadow_batch_test_dir}"
    )
    target_link_libraries(
        shadow_batch_hooks_test
        PRIVATE unordered_dense::unordered_dense
    )
    set_tests_properties(ShadowBatchHooks PROPERTIES TIMEOUT 30)

    add_controller_test(
        shadow_batch_install_test
        ShadowBatchInstall
        tests/shadow_batch_install_test.cpp
    )
    target_sources(
        shadow_batch_install_test
        PRIVATE "${_shadow_batch_test_dir}/shadow_batch_install.h"
    )
    target_include_directories(
        shadow_batch_install_test
        PRIVATE "${_shadow_batch_test_dir}"
    )
    set_tests_properties(ShadowBatchInstall PROPERTIES TIMEOUT 30)

    set(_adaptive_balance_dof_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/adaptive-balance-dof"
    )
    set(_adaptive_balance_dof_test_headers
        "${_adaptive_balance_dof_test_dir}/adaptive_balance_dof_engine_types.h"
        "${_adaptive_balance_dof_test_dir}/adaptive_balance_dof_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_adaptive_balance_dof_test_headers}
        COMMAND
            "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/extract_adaptive_balance_dof.py"
            --source-dir "${PROJECT_SOURCE_DIR}" --output-dir
            "${_adaptive_balance_dof_test_dir}"
        DEPENDS
            src/Features/AdaptiveBalanceDepthOfField.cpp
            src/Features/AdaptiveBalanceDepthOfField.h
            src/Features/AdaptiveBrightness.cpp
            extern/CommonLibSSE-NG/include/RE/I/ImageSpaceData.h
            tests/extract_adaptive_balance_dof.py
            tests/extract_adaptive_balance_toggle.py
        VERBATIM
    )
    add_controller_test(adaptive_balance_dof_test AdaptiveBalanceDepthOfField tests/adaptive_balance_dof_test.cpp)
    target_sources(
        adaptive_balance_dof_test
        PRIVATE ${_adaptive_balance_dof_test_headers}
    )
    target_include_directories(
        adaptive_balance_dof_test
        PRIVATE "${_adaptive_balance_dof_test_dir}"
    )
    target_link_libraries(
        adaptive_balance_dof_test
        PRIVATE nlohmann_json::nlohmann_json
    )

    set(_legacy_utility_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/legacy-utility-compatibility"
    )
    set(_legacy_utility_test_header
        "${_legacy_utility_test_dir}/legacy_utility_compatibility_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_legacy_utility_test_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_legacy_utility_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_legacy_utility_compatibility.cmake"
        DEPENDS
            src/LegacyUtilityCompatibility.cpp
            src/LegacyUtilityCompatibility.h
            src/SettingsMigrations.h
            src/Features/AdaptiveBalanceDepthOfField.h
            tests/extract_legacy_utility_compatibility.cmake
        VERBATIM
    )
    add_controller_test(
        legacy_utility_compatibility_test
        LegacyUtilityCompatibility
        tests/legacy_utility_compatibility_test.cpp
    )
    target_sources(
        legacy_utility_compatibility_test
        PRIVATE "${_legacy_utility_test_header}"
    )
    target_include_directories(
        legacy_utility_compatibility_test
        PRIVATE "${_legacy_utility_test_dir}"
    )
    target_link_libraries(
        legacy_utility_compatibility_test
        PRIVATE nlohmann_json::nlohmann_json
    )

    set(_adaptive_balance_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/adaptive-balance-toggle"
    )
    set(_adaptive_balance_test_headers
        "${_adaptive_balance_test_dir}/linear_lighting_members.h"
        "${_adaptive_balance_test_dir}/adaptive_balance_effect_permutation_members.h"
        "${_adaptive_balance_test_dir}/adaptive_balance_members.h"
        "${_adaptive_balance_test_dir}/adaptive_balance_under_test.h"
        "${_adaptive_balance_test_dir}/adaptive_balance_point_lights_under_test.h"
        "${_adaptive_balance_test_dir}/adaptive_balance_point_light_members.h"
        "${_adaptive_balance_test_dir}/adaptive_balance_weather_hook_under_test.h"
        "${_adaptive_balance_test_dir}/adaptive_balance_travel_members.h"
        "${_adaptive_balance_test_dir}/adaptive_balance_travel_under_test.h"
        "${_adaptive_balance_test_dir}/adaptive_balance_travel_ui_under_test.h"
        "${_adaptive_balance_test_dir}/adaptive_balance_travel_menu_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_adaptive_balance_test_headers}
        COMMAND
            "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/extract_adaptive_balance_toggle.py"
            --source-dir "${PROJECT_SOURCE_DIR}" --output-dir
            "${_adaptive_balance_test_dir}"
        DEPENDS
            src/Features/AdaptiveBrightness.cpp
            src/Features/AdaptiveBrightness.h
            src/Features/LinearLighting.h
            src/Features/WaterHorizonRenderer.h
            src/Features/Bloom.cpp
            src/Features/WaterAppearance.cpp
            src/MenuDevBenchBridge.cpp
            src/SettingsMigrations.cpp
            src/State.cpp
            src/State.h
            tests/extract_adaptive_balance_toggle.py
        VERBATIM
    )
    add_controller_test(
        adaptive_balance_toggle_test
        AdaptiveBalanceToggle
        tests/adaptive_balance_toggle_test.cpp
    )
    add_custom_target(
        adaptive_balance_test_sources
        DEPENDS ${_adaptive_balance_test_headers}
    )
    add_dependencies(adaptive_balance_toggle_test adaptive_balance_test_sources)
    add_controller_test(
        adaptive_balance_location_travel_test
        AdaptiveBalanceLocationTravel
        tests/adaptive_balance_location_travel_test.cpp
    )
    add_dependencies(
        adaptive_balance_location_travel_test
        adaptive_balance_test_sources
    )
    target_include_directories(
        adaptive_balance_location_travel_test
        PRIVATE "${_adaptive_balance_test_dir}"
    )
    target_link_libraries(
        adaptive_balance_location_travel_test
        PRIVATE imgui::imgui nlohmann_json::nlohmann_json
    )
    target_include_directories(
        adaptive_balance_toggle_test
        PRIVATE "${_adaptive_balance_test_dir}"
    )
    target_link_libraries(
        adaptive_balance_toggle_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    if(MSVC)
        add_controller_test(
            adaptive_balance_point_lights_test
            AdaptiveBalancePointLights
            tests/adaptive_balance_point_lights_test.cpp
        )
        add_dependencies(
            adaptive_balance_point_lights_test
            adaptive_balance_test_sources
        )
        target_include_directories(
            adaptive_balance_point_lights_test
            PRIVATE "${_adaptive_balance_test_dir}"
        )
        # Extracted adjustment arithmetic must use the DLL's Release FP model.
        target_compile_options(
            adaptive_balance_toggle_test
            PRIVATE "$<$<CONFIG:Release>:/fp:fast>"
        )
    endif()

    add_controller_test(
        d3d_context_protection_test
        D3DContextProtection
        tests/d3d_context_protection_test.cpp
    )
    target_sources(
        d3d_context_protection_test
        PRIVATE src/Utils/D3DContextProtection.cpp
    )
    target_link_libraries(d3d_context_protection_test PRIVATE d3d11 dxgi user32)
    set_tests_properties(D3DContextProtection PROPERTIES TIMEOUT 60)

    include("${PROJECT_SOURCE_DIR}/tests/virtual_function_hook.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/engine_overflow_guards.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/facegen_copy.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/light_list_search.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/editor_focus.cmake")
    add_controller_test(editor_color_state_test EditorColorState tests/editor_color_state_test.cpp)
    target_link_libraries(editor_color_state_test PRIVATE imgui::imgui)
    include("${PROJECT_SOURCE_DIR}/tests/editor_time.cmake")
    add_controller_test(
        light_attach_gate_test
        LightAttachGate
        tests/light_attach_gate_test.cpp
    )
    include("${PROJECT_SOURCE_DIR}/tests/hang_guards.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/actor_shape_bounds.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/actor_collision_traversal.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/grass_collision_candidates.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/terrain_variation_mesh.cmake")
    add_controller_test(
        terrain_tessellation_settings_test
        TerrainTessellationSettings
        tests/terrain_tessellation_settings_test.cpp
    )
    target_link_libraries(
        terrain_tessellation_settings_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_controller_test(
        terrain_tessellation_settings_runtime_test
        TerrainTessellationSettingsRuntime
        tests/terrain_tessellation_settings_runtime_test.cpp
    )
    target_link_libraries(
        terrain_tessellation_settings_runtime_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    set(_terrain_tessellation_settings_runtime_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/terrain-tessellation-settings-runtime"
    )
    add_custom_command(
        OUTPUT
            "${_terrain_tessellation_settings_runtime_dir}/terrain_tessellation_settings_runtime_under_test.h"
            "${_terrain_tessellation_settings_runtime_dir}/terrain_tessellation_ui_under_test.h"
            "${_terrain_tessellation_settings_runtime_dir}/terrain_tessellation_performance_base_under_test.h"
            "${_terrain_tessellation_settings_runtime_dir}/terrain_tessellation_performance_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_terrain_tessellation_settings_runtime_dir}"
            -P
            "${PROJECT_SOURCE_DIR}/tests/extract_terrain_tessellation_settings_runtime.cmake"
        DEPENDS
            src/Feature.h
            src/Features/TerrainTessellation.h
            src/Features/TerrainTessellation.cpp
            src/Features/TerrainTessellationControls.cpp
            tests/extract_terrain_tessellation_settings_runtime.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    target_sources(
        terrain_tessellation_settings_runtime_test
        PRIVATE
            "${_terrain_tessellation_settings_runtime_dir}/terrain_tessellation_settings_runtime_under_test.h"
            "${_terrain_tessellation_settings_runtime_dir}/terrain_tessellation_ui_under_test.h"
            "${_terrain_tessellation_settings_runtime_dir}/terrain_tessellation_performance_base_under_test.h"
            "${_terrain_tessellation_settings_runtime_dir}/terrain_tessellation_performance_under_test.h"
    )
    target_include_directories(
        terrain_tessellation_settings_runtime_test
        PRIVATE "${_terrain_tessellation_settings_runtime_dir}"
    )
    set_tests_properties(
        TerrainTessellationSettingsRuntime
        PROPERTIES TIMEOUT 30
    )
    include("${PROJECT_SOURCE_DIR}/tests/terrain_tessellation_admission.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/terrain_tessellation_cache.cmake")
    add_controller_test(
        terrain_tessellation_culling_policy_test
        TerrainTessellationCullingPolicy
        tests/terrain_tessellation_culling_policy_test.cpp
    )
    foreach(
        _terrain_policy_target
        terrain_tessellation_culling_policy_test
        terrain_tessellation_admission_test
        terrain_tessellation_admission_debug_test
    )
        target_include_directories(
            ${_terrain_policy_target}
            PRIVATE "${PROJECT_SOURCE_DIR}/package/Shaders"
        )
        target_compile_options(
            ${_terrain_policy_target}
            PRIVATE
                "$<$<AND:$<CXX_COMPILER_ID:MSVC>,$<CONFIG:Release>>:/fp:fast>"
        )
    endforeach()
    add_controller_test(
        terrain_tessellation_surface_test
        TerrainTessellationSurface
        tests/terrain_tessellation_surface_test.cpp
    )
    add_controller_test(
        terrain_tessellation_decal_test
        TerrainTessellationDecal
        tests/terrain_tessellation_decal_test.cpp
    )
    target_compile_options(
        terrain_tessellation_decal_test
        PRIVATE "$<$<AND:$<CXX_COMPILER_ID:MSVC>,$<CONFIG:Release>>:/fp:fast>"
    )
    add_controller_test(terrain_decal_tracking_test TerrainDecalTracking tests/terrain_decal_tracking_test.cpp)
    set(_terrain_decal_tracking_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/terrain-decal-tracking"
    )
    set(_terrain_decal_tracking_headers
        "${_terrain_decal_tracking_dir}/terrain_decal_capture_under_test.h"
        "${_terrain_decal_tracking_dir}/terrain_decal_initialize_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_terrain_decal_tracking_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_terrain_decal_tracking_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_terrain_decal_tracking.cmake"
        DEPENDS
            src/Features/TerrainTessellation/TerrainTessellationDecals.cpp
            tests/extract_terrain_decal_tracking.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    target_sources(
        terrain_decal_tracking_test
        PRIVATE ${_terrain_decal_tracking_headers}
    )
    target_include_directories(
        terrain_decal_tracking_test
        PRIVATE "${_terrain_decal_tracking_dir}"
    )
    add_controller_test(
        terrain_tessellation_decal_preparation_test
        TerrainTessellationDecalPreparation
        tests/terrain_tessellation_decal_preparation_test.cpp
    )
    set(_terrain_decal_preparation_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/terrain-decal-preparation"
    )
    add_custom_command(
        OUTPUT
            "${_terrain_decal_preparation_test_dir}/terrain_tessellation_decal_preparation_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_terrain_decal_preparation_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_terrain_tessellation_decal_preparation.cmake"
        DEPENDS
            src/Features/TerrainTessellation/TerrainTessellationDecalPatches.cpp
            tests/extract_terrain_tessellation_decal_preparation.cmake
        VERBATIM
    )
    target_sources(
        terrain_tessellation_decal_preparation_test
        PRIVATE
            "${_terrain_decal_preparation_test_dir}/terrain_tessellation_decal_preparation_under_test.h"
    )
    target_include_directories(
        terrain_tessellation_decal_preparation_test
        PRIVATE "${_terrain_decal_preparation_test_dir}"
    )
    add_controller_test(
        terrain_tessellation_bounds_test
        TerrainTessellationBounds
        tests/terrain_tessellation_bounds_test.cpp
    )
    set(_terrain_tessellation_bounds_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/terrain-tessellation-bounds"
    )
    add_custom_command(
        OUTPUT
            "${_terrain_tessellation_bounds_test_dir}/terrain_tessellation_bounds_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_terrain_tessellation_bounds_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_terrain_tessellation_bounds.cmake"
        DEPENDS
            src/Features/TerrainTessellation/TerrainTessellationBounds.cpp
            tests/extract_terrain_tessellation_bounds.cmake
        VERBATIM
    )
    target_sources(
        terrain_tessellation_bounds_test
        PRIVATE
            "${_terrain_tessellation_bounds_test_dir}/terrain_tessellation_bounds_under_test.h"
    )
    target_include_directories(
        terrain_tessellation_bounds_test
        PRIVATE "${_terrain_tessellation_bounds_test_dir}"
    )
    if(MSVC)
        target_compile_options(
            terrain_tessellation_bounds_test
            PRIVATE "$<$<CONFIG:Release>:/fp:fast>"
        )
    endif()
    include("${PROJECT_SOURCE_DIR}/tests/fov_settings.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/volumetric_lighting_blur.cmake")

    add_controller_test(
        vr_loading_menu_clear_test
        VRLoadingMenuClear
        tests/vr_loading_menu_clear_test.cpp
    )
    set_tests_properties(VRLoadingMenuClear PROPERTIES TIMEOUT 30)

    set(_scene_depth_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/scene-depth"
    )
    add_custom_command(
        OUTPUT "${_scene_depth_test_dir}/scene_depth_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_scene_depth_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_scene_depth.cmake"
        DEPENDS
            src/Deferred.cpp
            src/Utils/D3D.cpp
            tests/extract_scene_depth.cmake
        VERBATIM
    )
    add_custom_target(
        scene_depth_test_sources
        DEPENDS "${_scene_depth_test_dir}/scene_depth_under_test.h"
    )
    foreach(_scene_depth_variant IN ITEMS plain devbench)
        add_controller_test(
            scene_depth_${_scene_depth_variant}_test
            SceneDepth_${_scene_depth_variant}
            tests/scene_depth_test.cpp
        )
        add_dependencies(
            scene_depth_${_scene_depth_variant}_test
            scene_depth_test_sources
        )
        target_include_directories(
            scene_depth_${_scene_depth_variant}_test
            PRIVATE "${_scene_depth_test_dir}"
        )
    endforeach()
    target_compile_definitions(
        scene_depth_devbench_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED
    )

    add_controller_test(
        shadow_culling_snapshot_test
        ShadowCullingSnapshot
        tests/shadow_culling_snapshot_test.cpp
    )
    set_tests_properties(ShadowCullingSnapshot PROPERTIES TIMEOUT 30)

    add_controller_test(
        scene_light_snapshot_test
        SceneLightSnapshot
        tests/scene_light_snapshot_test.cpp
    )
    set(_scene_light_snapshot_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/scene-light-snapshot"
    )
    add_custom_command(
        OUTPUT
            "${_scene_light_snapshot_test_dir}/scene_light_snapshot_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_scene_light_snapshot_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_scene_light_snapshot.cmake"
        DEPENDS
            src/Features/LightLimitFix.cpp
            tests/extract_scene_light_snapshot.cmake
        VERBATIM
    )
    target_sources(
        scene_light_snapshot_test
        PRIVATE
            "${_scene_light_snapshot_test_dir}/scene_light_snapshot_under_test.h"
    )
    target_include_directories(
        scene_light_snapshot_test
        PRIVATE
            "${_scene_light_snapshot_test_dir}"
            "${PROJECT_SOURCE_DIR}/extern/CommonLibSSE-NG/include"
    )
    set_tests_properties(SceneLightSnapshot PROPERTIES TIMEOUT 30)

    set(_billboard_light_tint_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/billboard-light-tint"
    )
    set(_billboard_light_tint_test_headers)
    foreach(
        _part
        IN
        ITEMS near_white fallback material vertex_color vertex_scan resolve
    )
        list(
            APPEND _billboard_light_tint_test_headers
            "${_billboard_light_tint_test_dir}/billboard_tint_${_part}_under_test.h"
        )
    endforeach()
    add_custom_command(
        OUTPUT ${_billboard_light_tint_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_billboard_light_tint_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_billboard_light_tint.cmake"
        DEPENDS
            src/Features/LightLimitFix.cpp
            tests/extract_billboard_light_tint.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_custom_target(
        billboard_light_tint_test_sources
        DEPENDS ${_billboard_light_tint_test_headers}
    )
    foreach(_variant IN ITEMS Standard FastFP)
        if(_variant STREQUAL "FastFP" AND NOT MSVC)
            continue()
        endif()
        if(_variant STREQUAL "FastFP")
            set(_billboard_target billboard_light_tint_fast_fp_test)
            set(_billboard_test BillboardLightTintFastFP)
        else()
            set(_billboard_target billboard_light_tint_test)
            set(_billboard_test BillboardLightTint)
        endif()
        add_controller_test(
            ${_billboard_target}
            ${_billboard_test}
            tests/billboard_light_tint_test.cpp
        )
        add_dependencies(${_billboard_target} billboard_light_tint_test_sources)
        target_sources(
            ${_billboard_target}
            PRIVATE ${_billboard_light_tint_test_headers}
        )
        target_include_directories(
            ${_billboard_target}
            PRIVATE "${_billboard_light_tint_test_dir}"
        )
        if(_variant STREQUAL "FastFP")
            target_compile_options(
                ${_billboard_target}
                PRIVATE "$<$<CONFIG:Release>:/fp:fast>"
            )
        endif()
        set_tests_properties(${_billboard_test} PROPERTIES TIMEOUT 30)
    endforeach()

    add_controller_test(
        room_ancestor_lookup_test
        RoomAncestorLookup
        tests/room_ancestor_lookup_test.cpp
    )
    set(_room_ancestor_lookup_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/room-ancestor-lookup"
    )
    set(_room_ancestor_lookup_test_headers
        "${_room_ancestor_lookup_test_dir}/room_ancestor_clear_under_test.h"
        "${_room_ancestor_lookup_test_dir}/room_ancestor_lookup_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_room_ancestor_lookup_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_room_ancestor_lookup_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_room_ancestor_lookup.cmake"
        DEPENDS
            src/Features/LightLimitFix.cpp
            tests/extract_room_ancestor_lookup.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    target_sources(
        room_ancestor_lookup_test
        PRIVATE ${_room_ancestor_lookup_test_headers}
    )
    target_include_directories(
        room_ancestor_lookup_test
        PRIVATE "${_room_ancestor_lookup_test_dir}"
    )
    set_tests_properties(RoomAncestorLookup PROPERTIES TIMEOUT 30)

    include(tests/strict_light_upload.cmake)
    include(tests/particle_light_cpu.cmake)
    include(tests/terrain_blending_cpu.cmake)

    set(_vr_scene_guards_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/vr-scene-guards"
    )
    add_custom_command(
        OUTPUT "${_vr_scene_guards_test_dir}/vr_scene_guards_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_vr_scene_guards_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_vr_scene_guards.cmake"
        DEPENDS
            src/Features/LightLimitFix.cpp
            tests/extract_vr_scene_guards.cmake
        VERBATIM
    )
    add_controller_test(vr_scene_guards_test VRSceneGuards tests/vr_scene_guards_test.cpp)
    target_sources(
        vr_scene_guards_test
        PRIVATE "${_vr_scene_guards_test_dir}/vr_scene_guards_under_test.h"
    )
    target_include_directories(
        vr_scene_guards_test
        PRIVATE "${_vr_scene_guards_test_dir}"
    )
    target_link_libraries(vr_scene_guards_test PRIVATE xbyak::xbyak)
    set_tests_properties(VRSceneGuards PROPERTIES TIMEOUT 30)

    set(_vr_grass_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/vr-grass-lifetime"
    )
    add_custom_command(
        OUTPUT "${_vr_grass_test_dir}/vr_grass_lifetime_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_vr_grass_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_vr_grass_lifetime.cmake"
        DEPENDS
            src/EngineFixes/VRGrassLifetimeFix.cpp
            tests/extract_vr_grass_lifetime.cmake
        VERBATIM
    )
    add_controller_test(vr_grass_lifetime_test VRGrassLifetime tests/vr_grass_lifetime_test.cpp)
    target_sources(
        vr_grass_lifetime_test
        PRIVATE "${_vr_grass_test_dir}/vr_grass_lifetime_under_test.h"
    )
    target_include_directories(
        vr_grass_lifetime_test
        PRIVATE "${_vr_grass_test_dir}"
    )
    set_tests_properties(VRGrassLifetime PROPERTIES TIMEOUT 30)

    add_controller_test(vr_task_queue_test VRTaskQueue tests/vr_task_queue_test.cpp)
    target_link_libraries(vr_task_queue_test PRIVATE xbyak::xbyak)
    set_tests_properties(VRTaskQueue PROPERTIES TIMEOUT 30)

    set(_native_lighting_material_guard_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/native-lighting-material-guard"
    )
    add_custom_command(
        OUTPUT
            "${_native_lighting_material_guard_test_dir}/native_lighting_material_guard_under_test.h"
            "${_native_lighting_material_guard_test_dir}/native_lighting_material_utilities_under_test.h"
            "${_native_lighting_material_guard_test_dir}/native_lighting_material_types_under_test.h"
            "${_native_lighting_material_guard_test_dir}/native_lighting_material_pbr_under_test.h"
            "${_native_lighting_material_guard_test_dir}/render_pass_admission_routing_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_native_lighting_material_guard_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_native_lighting_material_guard.cmake"
        DEPENDS
            src/Hooks.cpp
            src/Features/LightLimitFix.cpp
            src/Features/TerrainBlending.cpp
            src/TruePBR.cpp
            src/TruePBR.h
            src/ShaderCache.h
            src/Utils/Game.h
            src/Utils/D3D.h
            extern/CommonLibSSE-NG/include/RE/B/BSLightingShader.h
            tests/extract_native_lighting_material_guard.cmake
        VERBATIM
    )
    add_controller_test(
        native_lighting_material_guard_test
        NativeLightingMaterialGuard
        tests/native_lighting_material_guard_test.cpp
    )
    target_sources(
        native_lighting_material_guard_test
        PRIVATE
            "${_native_lighting_material_guard_test_dir}/native_lighting_material_guard_under_test.h"
            "${_native_lighting_material_guard_test_dir}/native_lighting_material_utilities_under_test.h"
            "${_native_lighting_material_guard_test_dir}/native_lighting_material_types_under_test.h"
            "${_native_lighting_material_guard_test_dir}/native_lighting_material_pbr_under_test.h"
    )
    target_include_directories(
        native_lighting_material_guard_test
        PRIVATE "${_native_lighting_material_guard_test_dir}"
    )
    set_tests_properties(NativeLightingMaterialGuard PROPERTIES TIMEOUT 30)

    add_controller_test(
        render_pass_admission_routing_test
        RenderPassAdmissionRouting
        tests/render_pass_admission_routing_test.cpp
    )
    target_sources(
        render_pass_admission_routing_test
        PRIVATE
            "${_native_lighting_material_guard_test_dir}/render_pass_admission_routing_under_test.h"
    )
    target_include_directories(
        render_pass_admission_routing_test
        PRIVATE "${_native_lighting_material_guard_test_dir}"
    )
    set_tests_properties(RenderPassAdmissionRouting PROPERTIES TIMEOUT 30)

    set(_ordinary_save_state_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/ordinary-save-state"
    )
    add_custom_command(
        OUTPUT
            "${_ordinary_save_state_test_dir}/ordinary_save_state_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_ordinary_save_state_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_ordinary_save_state.cmake"
        DEPENDS
            src/State.h
            src/State.cpp
            tests/extract_ordinary_save_state.cmake
        VERBATIM
    )
    add_controller_test(ordinary_save_state_test OrdinarySaveState tests/ordinary_save_state_test.cpp)
    target_sources(
        ordinary_save_state_test
        PRIVATE
            "${_ordinary_save_state_test_dir}/ordinary_save_state_under_test.h"
    )
    target_include_directories(
        ordinary_save_state_test
        PRIVATE "${_ordinary_save_state_test_dir}"
    )
    add_controller_test(vr_ordinary_save_recovery_test VROrdinarySaveRecovery tests/vr_ordinary_save_recovery_test.cpp)

    set(_ordinary_save_presentation_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/ordinary-save-presentation"
    )
    set(_ordinary_save_presentation_headers
        "${_ordinary_save_presentation_test_dir}/ordinary_save_presentation_under_test.h"
        "${_ordinary_save_presentation_test_dir}/ordinary_save_submit_finish_under_test.h"
        "${_ordinary_save_presentation_test_dir}/ordinary_save_submit_admission_under_test.h"
        "${_ordinary_save_presentation_test_dir}/ordinary_save_preview_output_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_ordinary_save_presentation_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_ordinary_save_presentation_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_ordinary_save_presentation.cmake"
        DEPENDS
            src/Features/Upscaling/VRSubmit.cpp
            src/Features/Upscaling/VRVendorLifecycle.cpp
            tests/extract_ordinary_save_presentation.cmake
        VERBATIM
    )
    add_controller_test(ordinary_save_presentation_test OrdinarySavePresentation tests/ordinary_save_presentation_test.cpp)
    target_sources(
        ordinary_save_presentation_test
        PRIVATE ${_ordinary_save_presentation_headers}
    )
    target_include_directories(
        ordinary_save_presentation_test
        PRIVATE "${_ordinary_save_presentation_test_dir}"
    )
    set_tests_properties(
        OrdinarySaveState
        OrdinarySavePresentation
        PROPERTIES TIMEOUT 30
    )

    set(_foveated_headset_geometry_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/foveated-headset-geometry-test"
    )
    set(_foveated_headset_geometry_header
        "${_foveated_headset_geometry_test_dir}/foveated_headset_geometry_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_foveated_headset_geometry_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_foveated_headset_geometry_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_foveated_headset_geometry.cmake"
        DEPENDS
            src/Features/Upscaling/Foveation/Calibration.cpp
            tests/extract_foveated_headset_geometry.cmake
        VERBATIM
    )
    add_controller_test(foveated_headset_calibration_test FoveatedHeadsetCalibration tests/foveated_headset_calibration_test.cpp)
    target_sources(
        foveated_headset_calibration_test
        PRIVATE "${_foveated_headset_geometry_header}"
    )
    target_include_directories(
        foveated_headset_calibration_test
        PRIVATE "${_foveated_headset_geometry_test_dir}"
    )
    target_link_libraries(
        foveated_headset_calibration_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_controller_test(foveated_mask_calibration_test FoveatedMaskCalibration tests/foveated_mask_calibration_test.cpp)
    target_link_libraries(
        foveated_mask_calibration_test
        PRIVATE nlohmann_json::nlohmann_json
    )

    set(_upscaling_settings_serialization_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/upscaling-settings-serialization"
    )
    set(_upscaling_settings_serialization_headers)
    foreach(_name IN ITEMS members enums sharpener serialization_under_test)
        list(
            APPEND _upscaling_settings_serialization_headers
            "${_upscaling_settings_serialization_dir}/upscaling_settings_${_name}.h"
        )
    endforeach()
    foreach(
        _name
        IN
        ITEMS
            feature_settings_load
            managed_feature_settings_overlay
            presets_complete_map
            presets_overlay
    )
        list(
            APPEND _upscaling_settings_serialization_headers
            "${_upscaling_settings_serialization_dir}/${_name}_under_test.h"
        )
    endforeach()
    add_custom_command(
        OUTPUT ${_upscaling_settings_serialization_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_upscaling_settings_serialization_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_upscaling_settings_serialization.cmake"
        DEPENDS
            src/Feature.cpp
            src/State.cpp
            src/Presets/SettingsDomains.cpp
            src/Features/Upscaling/SettingsSerialization.cpp
            src/Features/Upscaling.h
            src/Features/Upscaling/VRRenderScaleTypes.h
            tests/extract_upscaling_settings_serialization.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(upscaling_settings_serialization_test UpscalingSettingsSerialization tests/upscaling_settings_serialization_test.cpp)
    target_sources(
        upscaling_settings_serialization_test
        PRIVATE ${_upscaling_settings_serialization_headers}
    )
    target_include_directories(
        upscaling_settings_serialization_test
        PRIVATE "${_upscaling_settings_serialization_dir}"
    )
    target_link_libraries(
        upscaling_settings_serialization_test
        PRIVATE nlohmann_json::nlohmann_json
    )

    set(_foveated_mask_visualization_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/foveated-mask-visualization-test"
    )
    set(_foveated_mask_visualization_header
        "${_foveated_mask_visualization_test_dir}/foveated_mask_visualization_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_foveated_mask_visualization_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_foveated_mask_visualization_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_foveated_mask_visualization.cmake"
        DEPENDS
            src/Features/Upscaling/Foveation/MaskVisualization.cpp
            tests/extract_foveated_mask_visualization.cmake
        VERBATIM
    )
    foreach(_preview_variant IN ITEMS off on)
        add_controller_test(foveated_mask_visualization_${_preview_variant}_test FoveatedMaskVisualization_${_preview_variant} tests/foveated_mask_visualization_test.cpp)
        target_sources(
            foveated_mask_visualization_${_preview_variant}_test
            PRIVATE "${_foveated_mask_visualization_header}"
        )
        target_include_directories(
            foveated_mask_visualization_${_preview_variant}_test
            PRIVATE "${_foveated_mask_visualization_test_dir}"
        )
    endforeach()
    target_compile_definitions(
        foveated_mask_visualization_on_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED
    )

    add_test(
        NAME FoveatedMaskVisualizationIntegration
        COMMAND
            "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/foveated_mask_visualization_source_test.py"
    )
    set_tests_properties(
        FoveatedMaskVisualizationIntegration
        PROPERTIES LABELS "ControllerTests"
    )

    set(_foveated_save_reuse_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/foveated-save-reuse-test"
    )
    add_custom_command(
        OUTPUT
            "${_foveated_save_reuse_test_dir}/foveated_save_reuse_under_test.h"
            "${_foveated_save_reuse_test_dir}/foveated_prepare_region.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_foveated_save_reuse_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_foveated_save_reuse.cmake"
        DEPENDS
            src/Features/Upscaling/FoveatedResources.cpp
            src/Features/Upscaling/PeripheryTAA.cpp
            src/Features/Upscaling/FoveatedVendorDispatch.cpp
            src/Features/Upscaling/NeuralRendering/HostPasses.cpp
            tests/extract_foveated_save_reuse.cmake
        VERBATIM
    )
    add_controller_test(foveated_save_reuse_test FoveatedSaveReuse tests/foveated_save_reuse_test.cpp)
    target_sources(
        foveated_save_reuse_test
        PRIVATE
            "${_foveated_save_reuse_test_dir}/foveated_save_reuse_under_test.h"
            "${_foveated_save_reuse_test_dir}/foveated_prepare_region.h"
    )
    target_include_directories(
        foveated_save_reuse_test
        PRIVATE "${_foveated_save_reuse_test_dir}"
    )

    set(_fsr_save_reuse_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/fsr-save-reuse-test"
    )
    add_custom_command(
        OUTPUT "${_fsr_save_reuse_test_dir}/fsr_save_reuse_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_fsr_save_reuse_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_fsr_save_reuse.cmake"
        DEPENDS
            src/Features/Upscaling/FidelityFX.cpp
            tests/extract_fsr_save_reuse.cmake
        VERBATIM
    )
    add_controller_test(fsr_save_reuse_test FSRSaveReuse tests/fsr_save_reuse_test.cpp)
    target_sources(
        fsr_save_reuse_test
        PRIVATE "${_fsr_save_reuse_test_dir}/fsr_save_reuse_under_test.h"
    )
    target_include_directories(
        fsr_save_reuse_test
        PRIVATE "${_fsr_save_reuse_test_dir}"
    )

    set(_sky_fade_window_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/sky-fade-window-test"
    )
    add_custom_command(
        OUTPUT "${_sky_fade_window_test_dir}/sky_fade_window_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_sky_fade_window_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_sky_fade_window.cmake"
        DEPENDS
            src/Features/SkySync.cpp
            tests/extract_sky_fade_window.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(sky_fade_window_test SkyFadeWindow tests/sky_fade_window_test.cpp)
    target_sources(
        sky_fade_window_test
        PRIVATE "${_sky_fade_window_test_dir}/sky_fade_window_under_test.h"
    )
    target_include_directories(
        sky_fade_window_test
        PRIVATE "${_sky_fade_window_test_dir}"
    )

    set(_sky_worldspace_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/sky-worldspace-test"
    )
    add_custom_command(
        OUTPUT
            "${_sky_worldspace_test_dir}/sky_worldspace_list.h"
            "${_sky_worldspace_test_dir}/sky_worldspace_update.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_sky_worldspace_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_sky_worldspace.cmake"
        DEPENDS
            src/Features/SkySync.cpp
            tests/extract_sky_worldspace.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(sky_worldspace_test SkyWorldspace tests/sky_worldspace_test.cpp)
    target_sources(
        sky_worldspace_test
        PRIVATE
            "${_sky_worldspace_test_dir}/sky_worldspace_list.h"
            "${_sky_worldspace_test_dir}/sky_worldspace_update.h"
    )
    target_include_directories(
        sky_worldspace_test
        PRIVATE "${_sky_worldspace_test_dir}"
    )
    target_compile_definitions(
        sky_worldspace_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED
    )
    target_link_libraries(
        sky_worldspace_test
        PRIVATE nlohmann_json::nlohmann_json
    )

    add_controller_test(
        pbr_material_registry_test
        PBRMaterialRegistry
        tests/pbr_material_registry_test.cpp
    )
    set_tests_properties(PBRMaterialRegistry PROPERTIES TIMEOUT 30)
    add_controller_test(snow_cover_math_test SnowCoverMath tests/snow_cover_math_test.cpp)
    add_controller_test(snow_cover_settings_test SnowCoverSettings tests/snow_cover_settings_test.cpp)
    target_sources(
        snow_cover_settings_test
        PRIVATE src/Features/SnowCover/Config.cpp
    )
    target_link_libraries(
        snow_cover_settings_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    set_tests_properties(
        SnowCoverSettings
        PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    )
    set(_snow_settings_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/snow-settings-test"
    )
    set(_snow_settings_headers
        "${_snow_settings_test_dir}/snow_toggle_under_test.h"
        "${_snow_settings_test_dir}/snow_settings_under_test.h"
        "${_snow_settings_test_dir}/snow_apply_under_test.h"
        "${_snow_settings_test_dir}/snow_control_under_test.h"
        "${_snow_settings_test_dir}/snow_reload_under_test.h"
        "${_snow_settings_test_dir}/snow_survival_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_snow_settings_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_snow_settings_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_snow_settings.cmake"
        DEPENDS
            src/Features/SnowCover.cpp
            tests/extract_snow_settings.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_custom_target(
        snow_settings_test_sources
        DEPENDS ${_snow_settings_headers}
    )
    add_controller_test(snow_cover_persistence_test SnowCoverPersistence tests/snow_cover_persistence_test.cpp)
    add_dependencies(snow_cover_persistence_test snow_settings_test_sources)
    target_sources(
        snow_cover_persistence_test
        PRIVATE ${_snow_settings_headers} src/Features/SnowCover/Config.cpp
    )
    target_include_directories(
        snow_cover_persistence_test
        PRIVATE "${_snow_settings_test_dir}"
    )
    target_link_libraries(
        snow_cover_persistence_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    set_tests_properties(
        SnowCoverPersistence
        PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    )
    add_controller_test(snow_cover_survival_test SnowCoverSurvival tests/snow_cover_survival_test.cpp)
    add_dependencies(snow_cover_survival_test snow_settings_test_sources)
    target_sources(snow_cover_survival_test PRIVATE ${_snow_settings_headers})
    target_include_directories(
        snow_cover_survival_test
        PRIVATE "${_snow_settings_test_dir}"
    )
    set(_snow_pass_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/snow-pass-test"
    )
    set(_snow_pass_headers
        "${_snow_pass_test_dir}/snow_flags_under_test.h"
        "${_snow_pass_test_dir}/snow_mask_under_test.h"
        "${_snow_pass_test_dir}/snow_pass_under_test.h"
        "${_snow_pass_test_dir}/snow_equals_under_test.h"
        "${_snow_pass_test_dir}/snow_lod_tree_under_test.h"
        "${_snow_pass_test_dir}/snow_foliage_under_test.h"
        "${_snow_pass_test_dir}/snow_fire_geometry_under_test.h"
        "${_snow_pass_test_dir}/snow_textures_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_snow_pass_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_snow_pass_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_snow_pass.cmake"
        DEPENDS
            src/State.h
            src/Features/SnowCover.cpp
            tests/extract_snow_pass.cmake
            src/Features/SnowCover/Environment.cpp
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(snow_cover_pass_test SnowCoverPass tests/snow_cover_pass_test.cpp)
    target_sources(snow_cover_pass_test PRIVATE ${_snow_pass_headers})
    target_include_directories(
        snow_cover_pass_test
        PRIVATE "${_snow_pass_test_dir}"
    )
    add_controller_test(snow_cover_texture_load_test SnowCoverTextureLoad tests/snow_cover_texture_load_test.cpp)
    target_sources(snow_cover_texture_load_test PRIVATE ${_snow_pass_headers})
    target_include_directories(
        snow_cover_texture_load_test
        PRIVATE "${_snow_pass_test_dir}"
    )
    add_controller_test(snow_cover_fire_test SnowCoverFire tests/snow_cover_fire_test.cpp)
    target_sources(snow_cover_fire_test PRIVATE ${_snow_pass_headers})
    target_include_directories(
        snow_cover_fire_test
        PRIVATE "${_snow_pass_test_dir}"
    )
    add_controller_test(
        snow_cover_color_source_test SnowCoverColorSource
        tests/snow_cover_color_source_test.cpp
    )
    add_controller_test(
        seasonal_weather_policy_test
        SeasonalWeatherPolicy
        tests/seasonal_weather_policy_test.cpp
    )
    target_sources(
        seasonal_weather_policy_test
        PRIVATE src/Features/SeasonalWeatherConfig.cpp
    )
    target_link_libraries(
        seasonal_weather_policy_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    target_compile_definitions(
        seasonal_weather_policy_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )
    target_compile_options(
        seasonal_weather_policy_test
        PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/fp:fast>"
    )
    set(_seasonal_weather_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/tests/seasonal-weather"
    )
    set(_seasonal_weather_test_headers
        "${_seasonal_weather_test_dir}/seasonal_weather_list_under_test.h"
        "${_seasonal_weather_test_dir}/seasonal_weather_selection_under_test.h"
        "${_seasonal_weather_test_dir}/seasonal_weather_native_list_under_test.h"
        "${_seasonal_weather_test_dir}/seasonal_weather_apply_under_test.h"
        "${_seasonal_weather_test_dir}/seasonal_weather_detection_under_test.h"
        "${_seasonal_weather_test_dir}/seasonal_weather_plan_helpers_under_test.h"
        "${_seasonal_weather_test_dir}/seasonal_weather_plan_type_under_test.h"
        "${_seasonal_weather_test_dir}/seasonal_weather_plan_under_test.h"
        "${_seasonal_weather_test_dir}/seasonal_weather_calendar_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_seasonal_weather_test_headers}
        COMMAND
            "${CMAKE_COMMAND}"
            "-DSOURCE_FILE=${PROJECT_SOURCE_DIR}/src/Features/SeasonalWeather.cpp"
            "-DOUTPUT_DIRECTORY=${_seasonal_weather_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_seasonal_weather.cmake"
        DEPENDS
            src/Features/SeasonalWeather.cpp
            src/Features/SnowCover/Environment.cpp
            tests/extract_seasonal_weather.cmake
            tests/extract_source_region.cmake
            extern/CommonLibSSE-NG/include/RE/B/BSSimpleList.h
        VERBATIM
    )
    add_custom_target(
        seasonal_weather_test_sources
        DEPENDS ${_seasonal_weather_test_headers}
    )
    add_controller_test(seasonal_weather_selection_test SeasonalWeatherSelection tests/seasonal_weather_selection_test.cpp)
    add_dependencies(
        seasonal_weather_selection_test
        seasonal_weather_test_sources
    )
    set_tests_properties(SeasonalWeatherSelection PROPERTIES TIMEOUT 30)
    target_sources(
        seasonal_weather_selection_test
        PRIVATE
            "${_seasonal_weather_test_dir}/seasonal_weather_list_under_test.h"
            "${_seasonal_weather_test_dir}/seasonal_weather_selection_under_test.h"
            "${_seasonal_weather_test_dir}/seasonal_weather_native_list_under_test.h"
            "${_seasonal_weather_test_dir}/seasonal_weather_apply_under_test.h"
            "${_seasonal_weather_test_dir}/seasonal_weather_detection_under_test.h"
            src/Features/SeasonalWeatherConfig.cpp
    )
    target_link_libraries(
        seasonal_weather_selection_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    target_include_directories(
        seasonal_weather_selection_test
        PRIVATE "${_seasonal_weather_test_dir}"
    )
    add_controller_test(seasonal_weather_plan_test SeasonalWeatherPlan tests/seasonal_weather_plan_test.cpp)
    add_dependencies(seasonal_weather_plan_test seasonal_weather_test_sources)
    target_sources(
        seasonal_weather_plan_test
        PRIVATE
            "${_seasonal_weather_test_dir}/seasonal_weather_plan_helpers_under_test.h"
            "${_seasonal_weather_test_dir}/seasonal_weather_plan_type_under_test.h"
            "${_seasonal_weather_test_dir}/seasonal_weather_plan_under_test.h"
            "${_seasonal_weather_test_dir}/seasonal_weather_calendar_under_test.h"
    )
    target_link_libraries(
        seasonal_weather_plan_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    target_include_directories(
        seasonal_weather_plan_test
        PRIVATE "${_seasonal_weather_test_dir}"
    )
    target_compile_options(
        seasonal_weather_plan_test
        PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/fp:fast>"
    )
    target_compile_definitions(
        snow_cover_math_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )
    include("${PROJECT_SOURCE_DIR}/cmake/PBRTextureEnumerationTests.cmake")
    add_controller_test(
        perf_mode_restart_state_test
        PerfModeRestartState
        tests/perf_mode_restart_state_test.cpp
    )
    add_controller_test(
        motion_sharpening_policy_test
        MotionSharpeningPolicy
        tests/motion_sharpening_policy_test.cpp
    )
    add_controller_test(
        sharpener_bindings_test
        SharpenerBindings
        tests/sharpener_bindings_test.cpp
    )
    target_link_libraries(sharpener_bindings_test PRIVATE d3d11.lib)
    include("${PROJECT_SOURCE_DIR}/tests/d3d11_shader_test.cmake")
    add_d3d_shader_test(
        terrain_tessellation_material_state_test
        TerrainTessellationMaterialState
        tests/terrain_tessellation_material_state_test.cpp
    )
    target_link_libraries(
        terrain_tessellation_material_state_test
        PRIVATE nlohmann_json::nlohmann_json windowsapp.lib
    )
    set(_terrain_material_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/terrain-material"
    )
    add_custom_command(
        OUTPUT "${_terrain_material_dir}/terrain_material_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_terrain_material_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_terrain_tessellation_material.cmake"
        DEPENDS
            src/Features/TerrainTessellation/TerrainTessellationMaterial.h
            src/Features/TerrainTessellation/TerrainTessellationMaterial.cpp
            tests/extract_terrain_tessellation_material.cmake
        VERBATIM
    )
    target_sources(
        terrain_tessellation_material_state_test
        PRIVATE "${_terrain_material_dir}/terrain_material_under_test.h"
    )
    target_include_directories(
        terrain_tessellation_material_state_test
        PRIVATE
            "${_terrain_material_dir}"
            "${PROJECT_SOURCE_DIR}/package/Shaders"
    )
    target_compile_definitions(
        terrain_tessellation_material_state_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )
    add_d3d_shader_test(
        terrain_tessellation_taa_test
        TerrainTessellationTAA
        tests/terrain_tessellation_taa_test.cpp
    )
    add_d3d_shader_test(
        terrain_tessellation_shader_test
        TerrainTessellationShader
        tests/terrain_tessellation_shader_test.cpp
    )
    target_compile_definitions(
        terrain_tessellation_shader_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )
    target_link_libraries(terrain_tessellation_shader_test PRIVATE dxgi.lib)
    set_tests_properties(TerrainTessellationShader PROPERTIES TIMEOUT 600)
    add_test(
        NAME TerrainTessellationMaterial
        COMMAND terrain_tessellation_shader_test --material
    )
    set_tests_properties(
        TerrainTessellationMaterial
        PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" TIMEOUT 600
    )
    add_test(
        NAME TerrainTessellationPatchSurface
        COMMAND terrain_tessellation_shader_test --patch-surface
    )
    set_tests_properties(
        TerrainTessellationPatchSurface
        PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" TIMEOUT 600
    )
    add_test(
        NAME TerrainTessellationCulling
        COMMAND terrain_tessellation_shader_test --culling-only
    )
    set_tests_properties(
        TerrainTessellationCulling
        PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" TIMEOUT 600
    )
    add_d3d_shader_test(
        terrain_tessellation_pipeline_test
        TerrainTessellationPipeline
        tests/terrain_tessellation_pipeline_test.cpp
    )
    set(_terrain_pipeline_header
        "${CMAKE_CURRENT_BINARY_DIR}/generated/terrain-pipeline/terrain_pipeline_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_terrain_pipeline_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${CMAKE_CURRENT_BINARY_DIR}/generated/terrain-pipeline"
            -P
            "${PROJECT_SOURCE_DIR}/tests/extract_terrain_tessellation_pipeline.cmake"
        DEPENDS
            src/Features/TerrainTessellation/TerrainTessellationPipelines.cpp
            tests/extract_terrain_tessellation_pipeline.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    target_sources(
        terrain_tessellation_pipeline_test
        PRIVATE "${_terrain_pipeline_header}"
    )
    target_include_directories(
        terrain_tessellation_pipeline_test
        PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/terrain-pipeline"
    )
    target_compile_definitions(
        terrain_tessellation_pipeline_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )
    target_link_libraries(
        terrain_tessellation_pipeline_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    set_tests_properties(TerrainTessellationPipeline PROPERTIES TIMEOUT 600)
    add_test(
        NAME TerrainTessellationAsync
        COMMAND terrain_tessellation_pipeline_test --async-only
    )
    set_tests_properties(
        TerrainTessellationAsync
        PROPERTIES TIMEOUT 60 WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    )
    add_test(
        NAME TerrainPrewarmExport
        COMMAND
            "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/terrain_prewarm_export_test.py"
    )
    include(tests/cubemap_mip_constants.cmake)

    add_d3d_shader_test(terrain_blending_d3d_test TerrainBlendingD3D tests/terrain_blending_d3d_test.cpp)
    add_dependencies(terrain_blending_d3d_test terrain_blending_cpu_headers)
    target_include_directories(
        terrain_blending_d3d_test
        PRIVATE "${_terrain_blending_dir}"
    )
    target_compile_definitions(terrain_blending_d3d_test PRIVATE NOMINMAX)

    add_d3d_shader_test(terrain_blending_surface_shader_test TerrainBlendingSurfaceShader tests/terrain_blending_surface_shader_test.cpp)
    set_tests_properties(TerrainBlendingSurfaceShader PROPERTIES TIMEOUT 180)

    add_controller_test(skin_wetness_test SkinWetness tests/skin_wetness_test.cpp)
    add_controller_test(texture_path_test TexturePath tests/texture_path_test.cpp)
    set(_game_asset_path_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/game_asset_path"
    )
    set(_game_asset_path_test_header
        "${_game_asset_path_test_dir}/weather_texture_path_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_game_asset_path_test_header}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_game_asset_path_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_game_asset_path.cmake"
        DEPENDS
            src/CSEditor/WeatherUtils.cpp
            tests/extract_source_region.cmake
            tests/extract_game_asset_path.cmake
        VERBATIM
    )
    add_controller_test(game_asset_path_test GameAssetPath tests/game_asset_path_test.cpp)
    target_sources(game_asset_path_test PRIVATE ${_game_asset_path_test_header})
    target_include_directories(
        game_asset_path_test
        PRIVATE "${_game_asset_path_test_dir}"
    )
    add_controller_test(water_rain_ripples_test WaterRainRipples tests/water_rain_ripples_test.cpp)
    add_test(
        NAME WaterRainRipplesExternalOwner
        COMMAND water_rain_ripples_test external
    )
    set_tests_properties(
        WaterRainRipplesExternalOwner
        PROPERTIES LABELS "ControllerTests"
    )
    add_d3d_shader_test(skin_shader_test SkinShader tests/skin_shader_test.cpp)
    set_tests_properties(SkinShader PROPERTIES TIMEOUT 0)
    add_d3d_shader_test(perlin_noise_test PerlinNoise tests/perlin_noise_test.cpp)

    add_d3d_shader_test(skin_transmission_test SkinTransmission tests/skin_transmission_test.cpp)
    set(_skin_transmission_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/skin-transmission"
    )
    add_custom_command(
        OUTPUT
            "${_skin_transmission_dir}/skin_transmission_data.h"
            "${_skin_transmission_dir}/skin_transmission_packing.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_skin_transmission_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_skin_transmission.cmake"
        DEPENDS
            src/Features/Skin.h
            src/Features/Skin.cpp
            tests/extract_skin_transmission.cmake
        VERBATIM
    )
    target_sources(
        skin_transmission_test
        PRIVATE
            "${_skin_transmission_dir}/skin_transmission_data.h"
            "${_skin_transmission_dir}/skin_transmission_packing.h"
    )
    target_include_directories(
        skin_transmission_test
        PRIVATE
            "${_skin_transmission_dir}"
            "${PROJECT_SOURCE_DIR}/package/Shaders"
    )
    target_compile_options(
        skin_transmission_test
        PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/fp:fast>"
    )

    add_d3d_shader_test(commonlib_d3d_bridge_test CommonLibD3DBridge tests/commonlib_d3d_bridge_test.cpp)
    target_link_libraries(
        commonlib_d3d_bridge_test
        PRIVATE CommonLibSSE::CommonLibSSE
    )
    add_controller_test(detail_maps_policy_test DetailMapsPolicy tests/detail_maps_policy_test.cpp)
    add_controller_test(detail_maps_control_test DetailMapsControl tests/detail_maps_control_test.cpp)
    target_link_libraries(
        detail_maps_control_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_controller_test(detail_maps_content_test DetailMapsContent tests/detail_maps_content_test.cpp)
    target_link_libraries(
        detail_maps_content_test
        PRIVATE nlohmann_json::nlohmann_json unordered_dense::unordered_dense
    )
    set_tests_properties(
        DetailMapsContent
        PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    )
    add_controller_test(detail_maps_rule_cache_test DetailMapsRuleCache tests/detail_maps_rule_cache_test.cpp)
    target_link_libraries(
        detail_maps_rule_cache_test
        PRIVATE unordered_dense::unordered_dense
    )
    target_link_libraries(
        detail_maps_policy_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_d3d_shader_test(detail_maps_shader_test DetailMapsShader tests/detail_maps_shader_test.cpp)
    set_tests_properties(DetailMapsShader PROPERTIES TIMEOUT 0)
    add_controller_test(detail_maps_reload_test DetailMapsReload tests/detail_maps_reload_test.cpp)
    target_link_libraries(
        detail_maps_reload_test
        PRIVATE fmt::fmt nlohmann_json::nlohmann_json
    )
    target_link_libraries(
        detail_maps_reload_test
        PRIVATE unordered_dense::unordered_dense
    )
    set(_detail_maps_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/detail-maps"
    )
    set(_detail_maps_test_headers
        "${_detail_maps_test_dir}/detail_maps_reload_under_test.h"
        "${_detail_maps_test_dir}/detail_maps_bindings_under_test.h"
        "${_detail_maps_test_dir}/detail_maps_bindings_decl_under_test.h"
        "${_detail_maps_test_dir}/detail_maps_schema_under_test.h"
        "${_detail_maps_test_dir}/detail_maps_control_under_test.h"
        "${_detail_maps_test_dir}/detail_maps_content_helpers_under_test.h"
        "${_detail_maps_test_dir}/detail_maps_rules_under_test.h"
        "${_detail_maps_test_dir}/detail_maps_matching_under_test.h"
        "${_detail_maps_test_dir}/detail_maps_toggle_under_test.h"
        "${_detail_maps_test_dir}/detail_maps_sync_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_detail_maps_test_headers}
        COMMAND
            ${CMAKE_COMMAND} "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_detail_maps_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_detail_maps.cmake"
        DEPENDS
            src/Features/DetailMaps.cpp
            src/Features/DetailMaps.h
            tests/extract_detail_maps.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_custom_target(
        detail_maps_test_headers
        DEPENDS ${_detail_maps_test_headers}
    )
    foreach(
        _detail_target
        IN
        ITEMS
            detail_maps_shader_test
            detail_maps_reload_test
            detail_maps_policy_test
            detail_maps_control_test
            detail_maps_content_test
    )
        add_dependencies(${_detail_target} detail_maps_test_headers)
        target_include_directories(
            ${_detail_target}
            PRIVATE "${_detail_maps_test_dir}"
        )
    endforeach()
    add_d3d_shader_test(water_light_shader_test WaterLightShader tests/water_light_shader_test.cpp)
    add_d3d_shader_test(stereo_reflection_shader_test StereoReflectionShader tests/stereo_reflection_shader_test.cpp)
    add_d3d_shader_test(water_motion_shader_test WaterMotionShader tests/water_motion_shader_test.cpp)
    add_d3d_shader_test(water_history_shader_test WaterHistoryShader tests/water_history_shader_test.cpp)
    target_sources(
        water_history_shader_test
        PRIVATE src/Utils/ShaderInclude.cpp
    )
    target_link_libraries(
        water_history_shader_test
        PRIVATE spdlog::spdlog windowsapp.lib
    )
    add_d3d_shader_test(downsample_stereo_shader_test DownsampleStereoShader tests/downsample_stereo_shader_test.cpp)
    target_sources(
        downsample_stereo_shader_test
        PRIVATE src/Utils/ShaderInclude.cpp
    )
    target_link_libraries(
        downsample_stereo_shader_test
        PRIVATE spdlog::spdlog windowsapp.lib
    )
    set_tests_properties(DownsampleStereoShader PROPERTIES TIMEOUT 0)
    add_d3d_shader_test(carried_light_shadow_test CarriedLightShadow tests/carried_light_shadow_test.cpp)
    target_sources(
        carried_light_shadow_test
        PRIVATE src/Utils/ShaderInclude.cpp
    )
    target_link_libraries(
        carried_light_shadow_test
        PRIVATE spdlog::spdlog windowsapp.lib
    )
    set_tests_properties(CarriedLightShadow PROPERTIES TIMEOUT 0)
    add_d3d_shader_test(paraboloid_sampling_test ParaboloidSampling tests/paraboloid_sampling_test.cpp)
    target_sources(paraboloid_sampling_test PRIVATE src/Utils/ShaderInclude.cpp)
    target_link_libraries(
        paraboloid_sampling_test
        PRIVATE spdlog::spdlog windowsapp.lib
    )
    set_tests_properties(ParaboloidSampling PROPERTIES TIMEOUT 0)

    include("${PROJECT_SOURCE_DIR}/tests/volumetric_lighting_depth.cmake")
    add_d3d_shader_test(
        volumetric_lighting_stereo_test VolumetricLightingStereo
        tests/volumetric_lighting_stereo_test.cpp
    )
    include("${PROJECT_SOURCE_DIR}/tests/vanilla_ssao.cmake")
    add_d3d_shader_test(
        sss_skin_color_test SSSSkinColor tests/sss_skin_color_test.cpp
    )
    add_controller_test(
        shadow_dispatch_bounds_test ShadowDispatchBounds tests/shadow_dispatch_bounds_test.cpp
    )
    include("${PROJECT_SOURCE_DIR}/tests/shadow_group_culling.cmake")
    add_controller_test(
        sss_dispatch_regions_test SSSDispatchRegions tests/sss_dispatch_regions_test.cpp
    )
    add_d3d_shader_test(
        sss_deferred_input_test SSSDeferredInput tests/sss_deferred_input_test.cpp
    )
    set(_sss_deferred_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/sss-deferred"
    )
    set(_sss_deferred_upload_header
        "${_sss_deferred_test_dir}/sss_deferred_upload_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_sss_deferred_upload_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_sss_deferred_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_sss_deferred_input.cmake"
        DEPENDS
            src/Deferred.h
            src/Deferred.cpp
            tests/extract_sss_deferred_input.cmake
        VERBATIM
    )
    target_sources(
        sss_deferred_input_test
        PRIVATE "${_sss_deferred_upload_header}"
    )
    target_include_directories(
        sss_deferred_input_test
        PRIVATE "${_sss_deferred_test_dir}"
    )
    target_link_libraries(sss_deferred_input_test PRIVATE windowsapp.lib)
    include("${PROJECT_SOURCE_DIR}/tests/volumetric_shadows.cmake")
    add_d3d_shader_test(
        wetterness_highlights_test WetternessHighlights
        tests/wetterness_highlights_test.cpp
    )
    set_tests_properties(WetternessHighlights PROPERTIES TIMEOUT 300)
    add_test(
        NAME SmoothHighlights
        COMMAND wetterness_highlights_test --smooth-highlights-only
    )
    set_tests_properties(
        SmoothHighlights
        PROPERTIES
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
            TIMEOUT 60
            LABELS ControllerTests
    )
    include("${PROJECT_SOURCE_DIR}/tests/wetterness_runtime.cmake")
    add_controller_test(
        wetterness_snow_history_test WetternessSnowHistory
        tests/wetterness_snow_history_test.cpp
    )
    set(_snow_melt_runtime_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/snow-melt-runtime"
    )
    set(_snow_melt_runtime_header
        "${_snow_melt_runtime_dir}/snow_melt_runtime.h"
    )
    add_custom_command(
        OUTPUT "${_snow_melt_runtime_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_snow_melt_runtime_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_snow_melt_runtime.cmake"
        DEPENDS
            src/Features/Wetterness/SnowMelt.cpp
            tests/extract_snow_melt_runtime.cmake
        VERBATIM
    )
    add_controller_test(
        wetterness_snow_world_test WetternessSnowWorld
        tests/wetterness_snow_world_test.cpp
    )
    target_sources(
        wetterness_snow_world_test
        PRIVATE "${_snow_melt_runtime_header}"
    )
    target_include_directories(
        wetterness_snow_world_test
        PRIVATE "${_snow_melt_runtime_dir}"
    )
    add_d3d_shader_test(
        wetterness_snow_melt_test WetternessSnowMelt
        tests/wetterness_snow_melt_test.cpp
    )
    set_tests_properties(WetternessSnowMelt PROPERTIES TIMEOUT 300)
    add_d3d_shader_test(
        snow_cover_color_test SnowCoverColor tests/snow_cover_color_test.cpp
    )
    set_tests_properties(SnowCoverColor PROPERTIES TIMEOUT 300)
    add_d3d_shader_test(lazy_shader_test LazyShader tests/lazy_shader_test.cpp)
    target_link_libraries(
        lazy_shader_test
        PRIVATE CommonLibSSE::CommonLibSSE spdlog::spdlog windowsapp.lib
    )
    target_compile_definitions(lazy_shader_test PRIVATE NOMINMAX)
    add_d3d_shader_test(vr_menu_shaders_test VRMenuShaders tests/vr_menu_shaders_test.cpp)
    set(_menu_shader_service_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/vr-menu-shaders"
    )
    set(_menu_shader_service_header
        "${_menu_shader_service_dir}/vr_menu_shader_service_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_menu_shader_service_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_menu_shader_service_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_vr_menu_shaders.cmake"
        DEPENDS
            src/Features/Upscaling/ResourceChecks.cpp
            tests/extract_source_region.cmake
            tests/extract_vr_menu_shaders.cmake
        VERBATIM
    )
    target_sources(
        vr_menu_shaders_test
        PRIVATE
            src/Features/Upscaling/VRMenuShaders.cpp
            "${_menu_shader_service_header}"
    )
    target_include_directories(
        vr_menu_shaders_test
        PRIVATE "${_menu_shader_service_dir}"
    )
    target_link_libraries(vr_menu_shaders_test PRIVATE windowsapp.lib)
    target_compile_definitions(vr_menu_shaders_test PRIVATE NOMINMAX)
    include("${PROJECT_SOURCE_DIR}/tests/hmd_mask_resources.cmake")
    add_d3d_shader_test(
        actor_blending_shader_test ActorBlendingShader
        tests/actor_blending_shader_test.cpp
    )
    target_sources(
        actor_blending_shader_test
        PRIVATE src/Utils/ShaderInclude.cpp
    )
    target_link_libraries(
        actor_blending_shader_test
        PRIVATE spdlog::spdlog windowsapp.lib
    )
    include("${PROJECT_SOURCE_DIR}/tests/vr_depth_encode.cmake")
    add_d3d_shader_test(reverse_z_depth_test ReverseZDepth tests/reverse_z_depth_test.cpp)
    target_link_libraries(reverse_z_depth_test PRIVATE windowsapp.lib)
    set_tests_properties(ReverseZDepth PROPERTIES TIMEOUT 600)
    set(_reverse_z_state_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/reverse-z-state"
    )
    set(_reverse_z_state_headers)
    foreach(
        _part
        IN
        ITEMS
            storage
            comparison
            creation
            hooks
            clear
            getters
            targets
            views
            resources
            preparation
            diagnostics
    )
        list(
            APPEND _reverse_z_state_headers
            "${_reverse_z_state_dir}/reverse_z_state_${_part}.h"
        )
    endforeach()
    add_custom_command(
        OUTPUT ${_reverse_z_state_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_reverse_z_state_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_reverse_z_state.cmake"
        DEPENDS
            src/Features/ReverseZ.cpp
            tests/extract_reverse_z_state.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_d3d_shader_test(reverse_z_state_test ReverseZState tests/reverse_z_state_test.cpp)
    target_sources(reverse_z_state_test PRIVATE ${_reverse_z_state_headers})
    target_include_directories(
        reverse_z_state_test
        PRIVATE "${_reverse_z_state_dir}"
    )
    target_compile_definitions(reverse_z_state_test PRIVATE NOMINMAX)
    target_link_libraries(
        reverse_z_state_test
        PRIVATE windowsapp.lib nlohmann_json::nlohmann_json
    )
    add_d3d_shader_test(d3d_capture_hook_test D3DCaptureHook tests/d3d_capture_hook_test.cpp)
    target_include_directories(
        d3d_capture_hook_test
        PRIVATE "${DETOURS_INCLUDE_DIRS}"
    )
    target_link_libraries(
        d3d_capture_hook_test
        PRIVATE xbyak::xbyak "${DETOURS_LIBRARY}"
    )
    add_d3d_shader_test(grass_d3d_state_test GrassD3DState tests/grass_d3d_state_test.cpp)
    add_d3d_shader_test(grass_input_layout_test GrassInputLayout tests/grass_input_layout_test.cpp)
    add_d3d_shader_test(sun_glare_shader_test SunGlareShader tests/sun_glare_shader_test.cpp)
    add_d3d_shader_test(ssgi_radiance_shader_test SSGIRadianceShader tests/ssgi_radiance_shader_test.cpp)
    add_d3d_shader_test(ssgi_reprojection_shader_test SSGIReprojectionShader tests/ssgi_reprojection_shader_test.cpp)
    add_d3d_shader_test(ssgi_prepass_shader_test SSGIPrepassShader tests/ssgi_prepass_shader_test.cpp)
    set(_ssgi_camera_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/ssgi-camera"
    )
    set(_ssgi_camera_test_header
        "${_ssgi_camera_test_dir}/camera_upload_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_ssgi_camera_test_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_ssgi_camera_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_ssgi_camera.cmake"
        DEPENDS
            src/Features/ScreenSpaceGI.cpp
            tests/extract_ssgi_camera.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    target_sources(
        ssgi_reprojection_shader_test
        PRIVATE "${_ssgi_camera_test_header}"
    )
    target_include_directories(
        ssgi_reprojection_shader_test
        PRIVATE "${_ssgi_camera_test_dir}"
    )
    target_link_libraries(
        ssgi_reprojection_shader_test
        PRIVATE Microsoft::DirectXTK
    )
    add_d3d_shader_test(sky_depth_shader_test SkyDepthShader tests/sky_depth_shader_test.cpp)
    target_link_libraries(sun_glare_shader_test PRIVATE windowsapp.lib)
    target_compile_definitions(sun_glare_shader_test PRIVATE NOMINMAX)
    set(_fur_geometry_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/fur-geometry-test"
    )
    set(_fur_geometry_test_headers
        "${_fur_geometry_test_dir}/fur_entry_under_test.h"
        "${_fur_geometry_test_dir}/fur_geometry_under_test.h"
        "${_fur_geometry_test_dir}/fur_projection_under_test.h"
        "${_fur_geometry_test_dir}/fur_body_under_test.h"
        "${_fur_geometry_test_dir}/fur_pass_under_test.h"
        "${_fur_geometry_test_dir}/fur_overlay_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_fur_geometry_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_fur_geometry_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_fur_geometry.cmake"
        DEPENDS
            src/Features/FurShells.cpp
            src/Features/FurShells.h
            tests/extract_fur_geometry.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(fur_geometry_test FurGeometry tests/fur_geometry_test.cpp)
    target_sources(fur_geometry_test PRIVATE ${_fur_geometry_test_headers})
    target_include_directories(
        fur_geometry_test
        PRIVATE "${_fur_geometry_test_dir}"
    )
    add_d3d_shader_test(fur_touch_shader_test FurTouchShader tests/fur_touch_shader_test.cpp)
    add_d3d_shader_test(fur_root_occlusion_test FurRootOcclusion tests/fur_root_occlusion_test.cpp)
    add_d3d_shader_test(fur_shell_texture_test FurShellTexture tests/fur_shell_texture_test.cpp)
    add_d3d_shader_test(fur_depth_binding_test FurDepthBinding tests/fur_depth_binding_test.cpp)
    target_link_libraries(fur_depth_binding_test PRIVATE windowsapp.lib)
    target_compile_definitions(fur_depth_binding_test PRIVATE NOMINMAX)
    target_link_libraries(grass_d3d_state_test PRIVATE windowsapp.lib)
    target_compile_definitions(grass_d3d_state_test PRIVATE NOMINMAX)
    add_d3d_shader_test(grass_batch_shader_test GrassBatchShader tests/grass_batch_shader_test.cpp)
    target_sources(grass_batch_shader_test PRIVATE src/Utils/ShaderInclude.cpp)
    target_link_libraries(grass_batch_shader_test PRIVATE spdlog::spdlog)
    set_tests_properties(GrassBatchShader PROPERTIES TIMEOUT 180)
    add_d3d_shader_test(
        pbr_grass_shader_test
        PBRGrassShader
        tests/pbr_grass_shader_test.cpp
    )
    set_tests_properties(PBRGrassShader PROPERTIES TIMEOUT 180)
    add_d3d_shader_test(pbr_fuzz_shader_test PBRFuzzShader tests/pbr_fuzz_shader_test.cpp)
    set_tests_properties(PBRFuzzShader PROPERTIES TIMEOUT 180)
    add_test(NAME GrassLODLighting COMMAND pbr_grass_shader_test --lod-lighting)
    set_tests_properties(
        GrassLODLighting
        PROPERTIES
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
            TIMEOUT 180
            LABELS ControllerTests
    )
    add_d3d_shader_test(
        ambient_balance_shader_test
        AmbientBalanceShader
        tests/ambient_balance_shader_test.cpp
    )
    add_d3d_shader_test(
        skylighting_probe_slice_test
        SkylightingProbeSlice
        tests/skylighting_probe_slice_test.cpp
    )
    add_d3d_shader_test(skylighting_receiver_gpu_test SkylightingReceiverGPU tests/skylighting_receiver_gpu_test.cpp)
    target_link_libraries(skylighting_receiver_gpu_test PRIVATE dxgi.lib)
    set_tests_properties(SkylightingReceiverGPU PROPERTIES TIMEOUT 180)
    set_tests_properties(
        SkylightingProbeSlice
        PROPERTIES WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" TIMEOUT 30
    )
    set(_settings_test_launcher)
    if(MSVC)
        find_program(CSX_PWSH NAMES pwsh REQUIRED)
        set(_settings_test_launcher
            "${CSX_PWSH}"
            -NoProfile
            -File
            "${PROJECT_SOURCE_DIR}/tools/run-msvc-command.ps1"
        )
    endif()
    add_test(
        NAME FeatureIssueScanner
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/feature_issue_scanner_test.py"
    )
    set_tests_properties(
        FeatureIssueScanner
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT "CXX=${CMAKE_CXX_COMPILER}"
    )
    add_test(
        NAME ReverseZSettingsMutation
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/reverse_z_settings_mutation_test.py"
    )
    set_tests_properties(
        ReverseZSettingsMutation
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT
                "CXX=${CMAKE_CXX_COMPILER};CSX_JSON_INCLUDE=$<TARGET_PROPERTY:nlohmann_json::nlohmann_json,INTERFACE_INCLUDE_DIRECTORIES>"
    )
    add_test(
        NAME ScreenSpaceShadowsStereo
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/screen_space_shadows_stereo_test.py"
    )
    set_tests_properties(
        ScreenSpaceShadowsStereo
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT "CXX=${CMAKE_CXX_COMPILER}"
    )
    add_test(
        NAME PeripheryTAADepthBorrow
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/periphery_taa_depth_borrow_test.py"
    )
    set_tests_properties(
        PeripheryTAADepthBorrow
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT "CXX=${CMAKE_CXX_COMPILER}"
    )
    add_test(
        NAME FeatureVersionRegistry
        COMMAND
            "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/csx_distribution_test.py"
            CsxDistributionTests.test_all_feature_versions_and_core_flags_match_inis
    )
    set_tests_properties(
        FeatureVersionRegistry
        PROPERTIES LABELS "ControllerTests;PackagingTests"
    )
    add_test(
        NAME DetailMapsPackage
        COMMAND
            "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/csx_distribution_test.py"
            CsxDistributionTests.test_detail_maps_feature_contains_usable_content
    )
    set_tests_properties(
        DetailMapsPackage
        PROPERTIES LABELS "ControllerTests;PackagingTests"
    )
    add_test(
        NAME ReverseZInitialization
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/reverse_z_initialization_test.py"
    )
    set_tests_properties(
        ReverseZInitialization
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT
                "CXX=${CMAKE_CXX_COMPILER};CSX_JSON_INCLUDE=$<TARGET_PROPERTY:nlohmann_json::nlohmann_json,INTERFACE_INCLUDE_DIRECTORIES>"
    )
    add_test(
        NAME UnifiedWaterSettings
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/unified_water_settings_test.py"
    )
    set_tests_properties(
        UnifiedWaterSettings
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT
                "CXX=${CMAKE_CXX_COMPILER};CSX_JSON_INCLUDE=$<TARGET_PROPERTY:nlohmann_json::nlohmann_json,INTERFACE_INCLUDE_DIRECTORIES>"
    )
    add_test(
        NAME WaterShaderContract
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/water_shader_contract_test.py"
    )
    set_tests_properties(
        WaterShaderContract
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT "CXX=${CMAKE_CXX_COMPILER}"
    )
    add_test(
        NAME SkylightingSettings
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/skylighting_settings_test.py"
    )
    add_test(
        NAME GrassCollisionSettings
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/grass_collision_settings_test.py"
    )
    set_tests_properties(
        GrassCollisionSettings
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT
                "CXX=${CMAKE_CXX_COMPILER};CSX_JSON_INCLUDE=$<TARGET_PROPERTY:nlohmann_json::nlohmann_json,INTERFACE_INCLUDE_DIRECTORIES>"
    )
    add_test(
        NAME ExtendedMaterialsSettings
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/extended_materials_settings_test.py"
    )
    set_tests_properties(
        ExtendedMaterialsSettings
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT
                "CXX=${CMAKE_CXX_COMPILER};CSX_JSON_INCLUDE=$<TARGET_PROPERTY:nlohmann_json::nlohmann_json,INTERFACE_INCLUDE_DIRECTORIES>"
    )
    set_tests_properties(
        SkylightingSettings
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT
                "CXX=${CMAKE_CXX_COMPILER};CSX_JSON_INCLUDE=$<TARGET_PROPERTY:nlohmann_json::nlohmann_json,INTERFACE_INCLUDE_DIRECTORIES>"
    )
    add_test(
        NAME DepthOfFieldMigration
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/depth_of_field_migration_test.py"
    )
    set_tests_properties(
        DepthOfFieldMigration
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT
                "CXX=${CMAKE_CXX_COMPILER};CSX_JSON_INCLUDE=$<TARGET_PROPERTY:nlohmann_json::nlohmann_json,INTERFACE_INCLUDE_DIRECTORIES>"
    )
    add_test(
        NAME WaterAppearanceSettings
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/water_appearance_settings_test.py"
    )
    set_tests_properties(
        WaterAppearanceSettings
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT
                "CXX=${CMAKE_CXX_COMPILER};CSX_JSON_INCLUDE=$<TARGET_PROPERTY:nlohmann_json::nlohmann_json,INTERFACE_INCLUDE_DIRECTORIES>"
    )
    add_test(
        NAME TruePBRSettings
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/true_pbr_settings_test.py"
    )
    set_tests_properties(
        TruePBRSettings
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT
                "CXX=${CMAKE_CXX_COMPILER};CSX_JSON_INCLUDE=$<TARGET_PROPERTY:nlohmann_json::nlohmann_json,INTERFACE_INCLUDE_DIRECTORIES>"
    )
    add_test(
        NAME PBRGrassMaterial
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/pbr_grass_material_test.py"
    )
    set_tests_properties(
        PBRGrassMaterial
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT "CXX=${CMAKE_CXX_COMPILER}"
    )
    add_test(
        NAME GrassDrawLifecycle
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/grass_draw_lifecycle_test.py"
    )
    set_tests_properties(
        GrassDrawLifecycle
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT
                "CXX=${CMAKE_CXX_COMPILER};CSX_DENSE_INCLUDE=$<TARGET_PROPERTY:unordered_dense::unordered_dense,INTERFACE_INCLUDE_DIRECTORIES>"
    )
    add_test(
        NAME GpuCrashDiagnostics
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/gpu_crash_diagnostics_test.py"
    )
    set_tests_properties(
        GpuCrashDiagnostics
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT "CXX=${CMAKE_CXX_COMPILER}"
    )
    add_test(
        NAME GrassLODLifecycle
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/grass_lod_lifecycle_test.py"
    )
    set_tests_properties(
        GrassLODLifecycle
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT "CXX=${CMAKE_CXX_COMPILER}"
    )
    add_test(
        NAME GrassCaptureLifecycle
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/grass_capture_lifecycle_test.py"
    )
    set_tests_properties(
        GrassCaptureLifecycle
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT
                "CXX=${CMAKE_CXX_COMPILER};CSX_DENSE_INCLUDE=$<TARGET_PROPERTY:unordered_dense::unordered_dense,INTERFACE_INCLUDE_DIRECTORIES>"
    )
    add_test(
        NAME GrassPreparationLifecycle
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/grass_preparation_lifecycle_test.py"
    )
    set_tests_properties(
        GrassPreparationLifecycle
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT
                "CXX=${CMAKE_CXX_COMPILER};CSX_DENSE_INCLUDE=$<TARGET_PROPERTY:unordered_dense::unordered_dense,INTERFACE_INCLUDE_DIRECTORIES>"
    )
    add_test(
        NAME GrassBufferLifecycle
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/grass_buffer_lifecycle_test.py"
    )
    set_tests_properties(
        GrassBufferLifecycle
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT "CXX=${CMAKE_CXX_COMPILER}"
    )
    add_d3d_shader_test(
        motion_sharpening_runtime_compile_test
        MotionSharpeningRuntimeCompile
        tests/motion_sharpening_runtime_compile_test.cpp
    )
    add_d3d_shader_test(
        shader_resource_contract_test
        ShaderResourceContract
        tests/shader_resource_contract_test.cpp
    )
    set_tests_properties(ShaderResourceContract PROPERTIES TIMEOUT 180)
    set(_resource_contract_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/resource-contract"
    )
    set(_resource_contract_headers
        "${_resource_contract_dir}/composite_shader_selection.h"
        "${_resource_contract_dir}/composite_bindings.h"
        "${_resource_contract_dir}/lighting_environment_binding.h"
        "${_resource_contract_dir}/effect_material_binding.h"
        "${_resource_contract_dir}/optional_material_binding.h"
        "${_resource_contract_dir}/effect_flags.h"
        "${_resource_contract_dir}/pbr_displacement_query.h"
        "${_resource_contract_dir}/pbr_displacement_binding.h"
    )
    add_custom_command(
        OUTPUT ${_resource_contract_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_resource_contract_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_shader_resource_contract.cmake"
        DEPENDS
            src/Features/Upscaling/FoveatedVendorDispatch.cpp
            src/Features/Upscaling/ResourceChecks.cpp
            src/Hooks.cpp
            src/ShaderCache.h
            src/TruePBR.cpp
            tests/extract_shader_resource_contract.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    target_sources(
        shader_resource_contract_test
        PRIVATE ${_resource_contract_headers}
    )
    target_include_directories(
        shader_resource_contract_test
        PRIVATE "${_resource_contract_dir}"
    )
    set(_core_settings_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/core_settings_test"
    )
    set(_core_settings_test_headers
        "${_core_settings_test_dir}/subrect_settings_types.h"
        "${_core_settings_test_dir}/subrect_settings_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_core_settings_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_core_settings_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_core_settings.cmake"
        DEPENDS
            src/Utils/Subrect.cpp
            src/Utils/Subrect.h
            tests/extract_core_settings.cmake
        VERBATIM
    )
    add_custom_target(
        core_settings_test_sources
        DEPENDS ${_core_settings_test_headers}
    )
    add_controller_test(core_settings_test CoreSettings tests/core_settings_test.cpp)
    add_dependencies(core_settings_test core_settings_test_sources)
    target_include_directories(
        core_settings_test
        PRIVATE "${_core_settings_test_dir}"
    )
    target_link_libraries(
        core_settings_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_controller_test(
        motion_sharpening_settings_test
        MotionSharpeningSettings
        tests/motion_sharpening_settings_test.cpp
    )
    target_link_libraries(
        motion_sharpening_settings_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_controller_test(performance_results_test PerformanceResults tests/performance_results_test.cpp)
    target_compile_definitions(
        performance_results_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )
    target_sources(
        performance_results_test
        PRIVATE
            src/Menu/PerformanceResults.cpp
            src/Menu/PerformanceResultsReport.cpp
            src/Menu/PerformanceResultsCharts.cpp
            src/Menu/PerformanceFpsVR.cpp
    )
    target_link_libraries(
        performance_results_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_controller_test(
        performance_tuning_controller_test
        PerformanceTuningController
        tests/performance_tuning_controller_test.cpp
    )
    target_link_libraries(
        performance_tuning_controller_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_controller_test(
        performance_tuning_statistics_test
        PerformanceTuningStatistics
        tests/performance_tuning_statistics_test.cpp
    )
    add_controller_test(
        live_timing_feedback_test
        LiveTimingFeedback
        tests/live_timing_feedback_test.cpp
    )
    set(_cost_measurement_dir
        "${CMAKE_CURRENT_BINARY_DIR}/cost_measurement_test"
    )
    set(_cost_measurement_headers
        "${_cost_measurement_dir}/performance_tuning_measurement_under_test.h"
    )
    foreach(
        part
        IN
        ITEMS
            summary
            timing_validity
            cadence
            constants
            types
            active
            cooldown
            validity
            statistics
            samples
            phases
            phase_names
            trace_types
            trace_state
            trace_helpers
            status
            upscaling_settle
    )
        list(
            APPEND _cost_measurement_headers
            "${_cost_measurement_dir}/measurement_${part}.h"
        )
    endforeach()
    add_custom_command(
        OUTPUT ${_cost_measurement_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_cost_measurement_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_performance_tuning_measurement.cmake"
        DEPENDS
            src/Menu/PerformanceTuningRenderer.cpp
            src/Menu/ProfilingRenderer.cpp
            src/Menu/ProfilingRenderer.h
            src/Features/Upscaling.h
            tests/extract_performance_tuning_measurement.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(
        performance_tuning_measurement_test
        PerformanceTuningMeasurement
        tests/performance_tuning_measurement_test.cpp
    )
    add_controller_test(
        performance_tuning_measurement_devbench_test
        PerformanceTuningMeasurementDevBench
        tests/performance_tuning_measurement_test.cpp
    )
    target_compile_definitions(
        performance_tuning_measurement_devbench_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED
    )
    foreach(
        _measurement_target
        IN
        ITEMS
            performance_tuning_measurement_test
            performance_tuning_measurement_devbench_test
    )
        target_sources(
            ${_measurement_target}
            PRIVATE ${_cost_measurement_headers}
        )
        target_include_directories(
            ${_measurement_target}
            PRIVATE "${_cost_measurement_dir}"
        )
        target_link_libraries(
            ${_measurement_target}
            PRIVATE nlohmann_json::nlohmann_json
        )
    endforeach()
    add_controller_test(
        vr_vendor_relatch_policy_test
        VRVendorRelatchPolicy
        tests/vr_vendor_relatch_policy_test.cpp
    )
    add_test(
        NAME VRStabilizerReentry
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/vr_stabilizer_reentry_test.py"
    )
    set_tests_properties(
        VRStabilizerReentry
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT "CXX=${CMAKE_CXX_COMPILER}"
    )
    set(_dlss_provider_reuse_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/dlss-provider-reuse"
    )
    set(_dlss_provider_reuse_test_header
        "${_dlss_provider_reuse_test_dir}/dlss_provider_reuse_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_dlss_provider_reuse_test_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_dlss_provider_reuse_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_dlss_provider_reuse.cmake"
        DEPENDS
            src/Features/Upscaling/Streamline.cpp
            tests/extract_dlss_provider_reuse.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(dlss_provider_reuse_test DLSSProviderReuse tests/dlss_provider_reuse_test.cpp)
    target_sources(
        dlss_provider_reuse_test
        PRIVATE "${_dlss_provider_reuse_test_header}"
    )
    target_include_directories(
        dlss_provider_reuse_test
        PRIVATE "${_dlss_provider_reuse_test_dir}"
    )
    add_controller_test(hardware_detection_test HardwareDetection tests/hardware_detection_test.cpp)
    target_sources(
        hardware_detection_test
        PRIVATE
            src/Utils/HardwareClassification.cpp
            src/Utils/SystemMemory.cpp
            src/Utils/NvidiaApi.cpp
    )
    target_include_directories(
        hardware_detection_test
        PRIVATE "${PROJECT_SOURCE_DIR}/extern/nvapi"
    )
    target_link_libraries(
        hardware_detection_test
        PRIVATE
            CommonLibSSE::CommonLibSSE
            nlohmann_json::nlohmann_json
            spdlog::spdlog
    )
    target_compile_definitions(
        hardware_detection_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )

    add_controller_test(hardware_classification_test HardwareClassification tests/hardware_classification_test.cpp)
    target_sources(
        hardware_classification_test
        PRIVATE src/Utils/HardwareClassification.cpp
    )
    target_link_libraries(
        hardware_classification_test
        PRIVATE nlohmann_json::nlohmann_json
    )

    add_controller_test(
        system_memory_test
        SystemMemory
        tests/system_memory_test.cpp
    )
    target_link_libraries(system_memory_test PRIVATE spdlog::spdlog)
    target_compile_definitions(
        system_memory_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )
    add_controller_test(
        graphics_driver_info_test
        GraphicsDriverInfo
        tests/graphics_driver_info_test.cpp
    )
    target_compile_definitions(
        graphics_driver_info_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )
    target_link_libraries(graphics_driver_info_test PRIVATE dxgi.lib gdi32.lib)
    set(_graphics_adapter_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/graphics-adapter-initialization"
    )
    set(_graphics_adapter_test_headers
        "${_graphics_adapter_test_dir}/graphics_adapter_initialization_under_test.h"
        "${_graphics_adapter_test_dir}/graphics_adapter_name_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_graphics_adapter_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_graphics_adapter_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_graphics_adapter_initialization.cmake"
        DEPENDS
            src/Hooks.cpp
            src/State.cpp
            tests/extract_graphics_adapter_initialization.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(
        graphics_adapter_initialization_test
        GraphicsAdapterInitialization
        tests/graphics_adapter_initialization_test.cpp
    )
    target_sources(
        graphics_adapter_initialization_test
        PRIVATE ${_graphics_adapter_test_headers}
    )
    target_include_directories(
        graphics_adapter_initialization_test
        PRIVATE "${_graphics_adapter_test_dir}"
    )
    target_link_libraries(
        graphics_adapter_initialization_test
        PRIVATE CommonLibSSE::CommonLibSSE spdlog::spdlog windowsapp.lib
    )
    foreach(
        _scenario
        IN
        ITEMS
            quiet_error
            quiet_warn
            info
            unicode
            empty
            null_device
            device_failure
            adapter_failure
            description_failure
            unterminated
            driver_failure
    )
        add_test(
            NAME "GraphicsAdapterInitialization.${_scenario}"
            COMMAND graphics_adapter_initialization_test "${_scenario}"
        )
        set_tests_properties(
            "GraphicsAdapterInitialization.${_scenario}"
            PROPERTIES LABELS "ControllerTests"
        )
    endforeach()
    set(_vr_recovery_contract_test_header
        "${CMAKE_CURRENT_BINARY_DIR}/generated/vr_recovery_contract_under_test.h"
    )
    set(_vr_recovery_contract_test_headers
        "${_vr_recovery_contract_test_header}"
    )
    foreach(
        _name
        IN
        ITEMS preserve take pending select capture presentation
    )
        list(
            APPEND _vr_recovery_contract_test_headers
            "${CMAKE_CURRENT_BINARY_DIR}/generated/vr_recovery_${_name}.h"
        )
    endforeach()
    add_custom_command(
        OUTPUT ${_vr_recovery_contract_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_FILE=${_vr_recovery_contract_test_header}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_vr_recovery_contract.cmake"
        DEPENDS
            src/Features/Upscaling/VRPresentationProof.cpp
            src/Features/Upscaling/VRRenderScaleRelatch.cpp
            src/Features/Upscaling/VRRenderScaleTransitions.cpp
            tests/extract_vr_recovery_contract.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(
        vr_recovery_contract_test
        VRRecoveryContract
        tests/vr_recovery_contract_test.cpp
    )
    target_sources(
        vr_recovery_contract_test
        PRIVATE ${_vr_recovery_contract_test_headers}
    )
    target_include_directories(
        vr_recovery_contract_test
        PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated"
    )
    set(_vendor_texture_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/vendor-texture-validation"
    )
    set(_vendor_texture_test_headers)
    foreach(_name IN ITEMS scope_exit identity resource validation)
        list(
            APPEND _vendor_texture_test_headers
            "${_vendor_texture_test_dir}/vendor_texture_${_name}.h"
        )
    endforeach()
    add_custom_command(
        OUTPUT ${_vendor_texture_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_vendor_texture_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_vendor_texture_validation.cmake"
        DEPENDS
            src/Features/Upscaling.cpp
            src/Features/Upscaling/Detail/ScopeExit.h
            src/Features/Upscaling/VRVendorResources.cpp
            tests/extract_vendor_texture_validation.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_d3d_shader_test(
        vendor_texture_validation_test VendorTextureValidation
        tests/vendor_texture_validation_test.cpp
    )
    target_sources(
        vendor_texture_validation_test
        PRIVATE ${_vendor_texture_test_headers}
    )
    target_include_directories(
        vendor_texture_validation_test
        PRIVATE "${_vendor_texture_test_dir}"
    )
    add_controller_test(
        vr_relatch_drain_policy_test
        VRRelatchDrainPolicy
        tests/vr_relatch_drain_policy_test.cpp
    )
    set(_vr_relatch_drain_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/vr-relatch-drain"
    )
    set(_vr_relatch_drain_test_headers
        "${_vr_relatch_drain_test_dir}/vr_relatch_drain_controller_under_test.h"
        "${_vr_relatch_drain_test_dir}/vr_relatch_drain_state_under_test.h"
        "${_vr_relatch_drain_test_dir}/vr_relatch_drain_helpers_under_test.h"
        "${_vr_relatch_drain_test_dir}/vr_relatch_drain_cleanup_under_test.h"
        "${_vr_relatch_drain_test_dir}/vr_relatch_drain_providers_under_test.h"
        "${_vr_relatch_drain_test_dir}/vr_relatch_drain_consumable_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_vr_relatch_drain_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_vr_relatch_drain_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_vr_relatch_drain_controller.cmake"
        DEPENDS
            "${PROJECT_SOURCE_DIR}/src/Features/Upscaling/Detail/VRRelatch.h"
            "${PROJECT_SOURCE_DIR}/src/Features/Upscaling/Detail/WorkFrame.h"
            "${PROJECT_SOURCE_DIR}/src/Features/Upscaling/VRRenderScaleRelatch.cpp"
            "${PROJECT_SOURCE_DIR}/src/Features/Upscaling/VRRenderScaleResources.cpp"
            "${PROJECT_SOURCE_DIR}/src/Features/Upscaling.h"
            "${PROJECT_SOURCE_DIR}/src/Features/Upscaling/FidelityFX.cpp"
            "${PROJECT_SOURCE_DIR}/src/Features/Upscaling/Streamline.cpp"
            tests/extract_vr_relatch_drain_controller.cmake
        VERBATIM
    )
    add_controller_test(
        vr_relatch_drain_controller_test
        VRRelatchDrainController
        tests/vr_relatch_drain_controller_test.cpp
    )
    target_sources(
        vr_relatch_drain_controller_test
        PRIVATE ${_vr_relatch_drain_test_headers}
    )
    target_include_directories(
        vr_relatch_drain_controller_test
        PRIVATE "${_vr_relatch_drain_test_dir}"
    )
    target_compile_definitions(
        vr_relatch_drain_controller_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED=1
    )
    set_tests_properties(VRRelatchDrainController PROPERTIES TIMEOUT 15)
    add_controller_test(
        vr_relatch_release_policy_test
        VRRelatchReleasePolicy
        tests/vr_relatch_release_policy_test.cpp
    )
    set(_vr_presentation_recovery_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/vr-presentation-recovery"
    )
    set(_vr_presentation_recovery_test_headers
        "${_vr_presentation_recovery_test_dir}/vr_presentation_native_recovery_under_test.h"
        "${_vr_presentation_recovery_test_dir}/vr_presentation_mutexes_under_test.h"
        "${_vr_presentation_recovery_test_dir}/vr_presentation_hold_reset_under_test.h"
        "${_vr_presentation_recovery_test_dir}/vr_presentation_owner_under_test.h"
        "${_vr_presentation_recovery_test_dir}/vr_presentation_recovery_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_vr_presentation_recovery_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_vr_presentation_recovery_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_vr_presentation_recovery.cmake"
        DEPENDS
            src/Features/Upscaling/Detail/VRLoading.h
            src/Features/Upscaling/Detail/VRRelatch.h
            src/Features/Upscaling/VRCompositor.cpp
            src/Features/Upscaling/VRRenderScaleRecovery.cpp
            tests/extract_vr_presentation_recovery.cmake
            src/Features/Upscaling.h
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(
        vr_presentation_recovery_test
        VRPresentationRecovery
        tests/vr_presentation_recovery_test.cpp
    )
    target_sources(
        vr_presentation_recovery_test
        PRIVATE ${_vr_presentation_recovery_test_headers}
        src/Features/Upscaling/VRLoadingState.cpp
    )
    target_include_directories(
        vr_presentation_recovery_test
        PRIVATE "${_vr_presentation_recovery_test_dir}"
    )
    set_tests_properties(VRPresentationRecovery PROPERTIES TIMEOUT 15)
    set(_vr_relatch_promotion_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/vr-relatch-promotion"
    )
    set(_vr_relatch_promotion_test_headers
        "${_vr_relatch_promotion_test_dir}/vr_relatch_promotion_under_test.h"
        "${_vr_relatch_promotion_test_dir}/vr_relatch_promotion_helpers_under_test.h"
        "${_vr_relatch_promotion_test_dir}/vr_relatch_release_state_under_test.h"
        "${_vr_relatch_promotion_test_dir}/vr_relatch_release_under_test.h"
        "${_vr_relatch_promotion_test_dir}/vr_relatch_publication_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_vr_relatch_promotion_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_vr_relatch_promotion_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_vr_relatch_promotion.cmake"
        DEPENDS
            "${PROJECT_SOURCE_DIR}/src/Features/Upscaling/Detail/VRRelatch.h"
            "${PROJECT_SOURCE_DIR}/src/Features/Upscaling/Detail/WorkFrame.h"
            "${PROJECT_SOURCE_DIR}/src/Features/Upscaling/VRRenderScaleRelatch.cpp"
            "${PROJECT_SOURCE_DIR}/src/Features/Upscaling/VRRenderScaleResources.cpp"
            "${PROJECT_SOURCE_DIR}/src/Features/Upscaling/VRVendorLifecycle.cpp"
            "${PROJECT_SOURCE_DIR}/src/Features/Upscaling.h"
            tests/extract_vr_relatch_promotion.cmake
        VERBATIM
    )
    add_custom_target(
        generate_vr_relatch_promotion_test
        DEPENDS ${_vr_relatch_promotion_test_headers}
    )
    foreach(_bridge_variant ON OFF)
        string(TOLOWER "${_bridge_variant}" _bridge_suffix)
        set(_promotion_target "vr_relatch_promotion_${_bridge_suffix}_test")
        add_controller_test(
            ${_promotion_target}
            "VRRelatchPromotion${_bridge_variant}"
            tests/vr_relatch_promotion_test.cpp
        )
        add_dependencies(
            ${_promotion_target}
            generate_vr_relatch_promotion_test
        )
        target_include_directories(
            ${_promotion_target}
            PRIVATE "${_vr_relatch_promotion_test_dir}"
        )
        if(_bridge_variant STREQUAL "ON")
            target_compile_definitions(
                ${_promotion_target}
                PRIVATE DEVBENCH_BRIDGE_ENABLED=1
            )
        endif()
        set_tests_properties(
            "VRRelatchPromotion${_bridge_variant}"
            PROPERTIES TIMEOUT 15
        )
    endforeach()
    add_controller_test(
        vr_render_scale_frame_boundary_policy_test
        VRRenderScaleFrameBoundaryPolicy
        tests/vr_render_scale_frame_boundary_policy_test.cpp
    )
    set(_vr_relatch_native_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/vr-relatch-native"
    )
    set(_vr_relatch_native_test_headers
        "${_vr_relatch_native_test_dir}/vr_relatch_native_boundary_under_test.h"
        "${_vr_relatch_native_test_dir}/vr_relatch_native_eye_completion_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_vr_relatch_native_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_vr_relatch_native_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_vr_relatch_native_boundary.cmake"
        DEPENDS
            "${PROJECT_SOURCE_DIR}/src/Features/VR/InSceneOverlay.cpp"
            tests/extract_vr_relatch_native_boundary.cmake
        VERBATIM
    )
    add_controller_test(
        vr_relatch_native_boundary_test
        VRRelatchNativeBoundary
        tests/vr_relatch_native_boundary_test.cpp
    )
    target_sources(
        vr_relatch_native_boundary_test
        PRIVATE ${_vr_relatch_native_test_headers}
    )
    target_include_directories(
        vr_relatch_native_boundary_test
        PRIVATE
            "${_vr_relatch_native_test_dir}"
            "${PROJECT_SOURCE_DIR}/extern/CommonLibSSE-NG/extern/openvr/headers"
    )
    set_tests_properties(VRRelatchNativeBoundary PROPERTIES TIMEOUT 15)
    add_controller_test(
        vr_render_scale_authority_policy_test
        VRRenderScaleAuthorityPolicy
        tests/vr_render_scale_authority_policy_test.cpp
    )
    add_controller_test(
        vr_render_scale_mode_policy_test
        VRRenderScaleModePolicy
        tests/vr_render_scale_mode_policy_test.cpp
    )
    set(_render_scale_menu_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/render_scale_menu_test"
    )
    set(_render_scale_menu_test_header
        "${_render_scale_menu_test_dir}/render_scale_menu_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_render_scale_menu_test_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_render_scale_menu_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_render_scale_menu.cmake"
        DEPENDS
            src/Features/Upscaling/SettingsUI.cpp
            tests/extract_render_scale_menu.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(
        vr_render_scale_menu_test
        VRRenderScaleMenu
        tests/vr_render_scale_menu_test.cpp
    )
    target_sources(
        vr_render_scale_menu_test
        PRIVATE "${_render_scale_menu_test_header}"
    )
    target_include_directories(
        vr_render_scale_menu_test
        PRIVATE "${_render_scale_menu_test_dir}"
    )
    set(_upscaling_transition_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/upscaling_transition_test"
    )
    set(_upscaling_transition_test_headers
        "${_upscaling_transition_test_dir}/upscaling_transition_types.h"
        "${_upscaling_transition_test_dir}/upscaling_transition_under_test.h"
        "${_upscaling_transition_test_dir}/upscaling_pending_transition_under_test.h"
        "${_upscaling_transition_test_dir}/upscaling_relatch_noop_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_upscaling_transition_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_upscaling_transition_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_upscaling_transition.cmake"
        DEPENDS
            src/Features/Upscaling/VRRenderScalePolicy.cpp
            src/Features/Upscaling/VRRenderScaleRelatch.cpp
            src/Features/Upscaling/VRRenderScaleTransitions.cpp
            src/Features/Upscaling.h
            tests/extract_upscaling_transition.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(
        upscaling_transition_test
        UpscalingTransition
        tests/upscaling_transition_test.cpp
    )
    target_sources(
        upscaling_transition_test
        PRIVATE ${_upscaling_transition_test_headers}
        src/Features/Upscaling/VRLoadingState.cpp
    )
    target_include_directories(
        upscaling_transition_test
        PRIVATE "${_upscaling_transition_test_dir}"
    )
    set(_upscaling_restore_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/upscaling_restore_test"
    )
    set(_upscaling_restore_test_headers
        "${_upscaling_restore_test_dir}/upscaling_measurement_restore_types.h"
        "${_upscaling_restore_test_dir}/upscaling_measurement_restore_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_upscaling_restore_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_upscaling_restore_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_upscaling_measurement_restore.cmake"
        DEPENDS
            src/Features/Upscaling.cpp
            src/Features/Upscaling.h
            tests/extract_upscaling_measurement_restore.cmake
        VERBATIM
    )
    add_controller_test(
        upscaling_measurement_restore_test
        UpscalingMeasurementRestore
        tests/upscaling_measurement_restore_test.cpp
    )
    target_sources(
        upscaling_measurement_restore_test
        PRIVATE ${_upscaling_restore_test_headers}
    )
    target_include_directories(
        upscaling_measurement_restore_test
        PRIVATE "${_upscaling_restore_test_dir}"
    )
    target_link_libraries(
        upscaling_measurement_restore_test
        PRIVATE nlohmann_json::nlohmann_json magic_enum::magic_enum
    )
    add_test(
        NAME VRRenderScaleLinkContract
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" -P
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/render_scale_link_contract_test.cmake"
    )
    set_tests_properties(
        VRRenderScaleLinkContract
        PROPERTIES LABELS "ControllerTests"
    )
    add_controller_test(
        upscaling_provider_selection_policy_test
        UpscalingProviderSelectionPolicy
        tests/upscaling_provider_selection_policy_test.cpp
    )
    add_controller_test(
        vr_render_scale_qualification_policy_test
        VRRenderScaleQualificationPolicy
        tests/vr_render_scale_qualification_policy_test.cpp
    )
    add_controller_test(
        vr_render_scale_replacement_telemetry_policy_test
        VRRenderScaleReplacementTelemetryPolicy
        tests/vr_render_scale_replacement_telemetry_policy_test.cpp
    )
    add_controller_test(
        streamline_frame_token_publication_test
        StreamlineFrameTokenPublication
        tests/streamline_frame_token_publication_test.cpp
    )
    add_controller_test(
        dlss_result_policy_test
        DLSSResultPolicy
        tests/dlss_result_policy_test.cpp
    )
    target_link_libraries(dlss_result_policy_test PRIVATE Streamline)
    set(_frame_generation_inputs_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/frame-generation-inputs"
    )
    set(_frame_generation_inputs_test_headers
        "${_frame_generation_inputs_test_dir}/frame_generation_members.h"
        "${_frame_generation_inputs_test_dir}/frame_generation_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_frame_generation_inputs_test_headers}
        COMMAND
            "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/extract_frame_generation_inputs.py"
            --source-dir "${PROJECT_SOURCE_DIR}" --output-dir
            "${_frame_generation_inputs_test_dir}"
        DEPENDS
            src/Features/Upscaling.cpp
            src/Features/Upscaling/VRMenuPresentation.cpp
            src/Features/Upscaling.h
            src/Features/Upscaling/DX12SwapChain.cpp
            tests/extract_frame_generation_inputs.py
            tests/extract_adaptive_balance_toggle.py
        VERBATIM
    )
    add_controller_test(
        frame_generation_inputs_test
        FrameGenerationInputs
        tests/frame_generation_inputs_test.cpp
    )
    target_sources(
        frame_generation_inputs_test
        PRIVATE ${_frame_generation_inputs_test_headers}
    )
    target_include_directories(
        frame_generation_inputs_test
        PRIVATE "${_frame_generation_inputs_test_dir}"
    )
    set(_forced_weather_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/forced-weather"
    )
    set(_forced_weather_test_headers
        "${_forced_weather_test_dir}/forced_weather_hooks.h"
        "${_forced_weather_test_dir}/forced_weather_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_forced_weather_test_headers}
        COMMAND
            "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/extract_forced_weather.py" --source-dir
            "${PROJECT_SOURCE_DIR}" --output-dir "${_forced_weather_test_dir}"
        DEPENDS
            src/Utils/Game.cpp
            src/CSEditor/EditorWindow.cpp
            tests/extract_forced_weather.py
            tests/extract_adaptive_balance_toggle.py
        VERBATIM
    )
    add_controller_test(
        forced_weather_test
        ForcedWeather
        tests/forced_weather_test.cpp
    )
    target_sources(forced_weather_test PRIVATE ${_forced_weather_test_headers})
    target_include_directories(
        forced_weather_test
        PRIVATE "${_forced_weather_test_dir}"
    )
    add_test(
        NAME WeatherDrawUpdates
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/weather_draw_updates_test.py"
            --json-include
            "$<TARGET_PROPERTY:nlohmann_json::nlohmann_json,INTERFACE_INCLUDE_DIRECTORIES>"
    )
    set_tests_properties(
        WeatherDrawUpdates
        PROPERTIES
            LABELS "ControllerTests"
            ENVIRONMENT "CXX=${CMAKE_CXX_COMPILER}"
    )
    add_test(
        NAME VisualsWeather
        COMMAND
            ${_settings_test_launcher} "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/visuals_weather_test.py" --json-include
            "$<TARGET_PROPERTY:nlohmann_json::nlohmann_json,INTERFACE_INCLUDE_DIRECTORIES>"
    )
    set_tests_properties(VisualsWeather PROPERTIES LABELS "ControllerTests")
    add_controller_test(
        camera_reprojection_test
        CameraReprojection
        tests/camera_reprojection_test.cpp
    )
    target_link_libraries(camera_reprojection_test PRIVATE Microsoft::DirectXTK)
    add_controller_test(
        vr_submit_temporal_snapshot_test
        VRSubmitTemporalSnapshot
        tests/vr_submit_temporal_snapshot_test.cpp
    )
    include(cmake/UpscalingOwnerTests.cmake)
    add_controller_test(
        vr_submit_color_contract_test
        VRSubmitColorContract
        tests/vr_submit_color_contract_test.cpp
    )
    add_controller_test(
        vr_submit_stereo_batch_test
        VRSubmitStereoBatch
        tests/vr_submit_stereo_batch_test.cpp
    )
    set(_stereo_admission_dir "${CMAKE_CURRENT_BINARY_DIR}/vr_stereo_admission")
    add_custom_command(
        OUTPUT "${_stereo_admission_dir}/vr_stereo_admission_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_stereo_admission_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_vr_stereo_admission.cmake"
        DEPENDS
            src/Features/Upscaling/VRSubmit.cpp
            tests/extract_vr_stereo_admission.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    target_sources(
        vr_submit_stereo_batch_test
        PRIVATE "${_stereo_admission_dir}/vr_stereo_admission_under_test.h"
    )
    target_include_directories(
        vr_submit_stereo_batch_test
        PRIVATE "${_stereo_admission_dir}"
    )
    add_controller_test(
        main_thread_dispatch_policy_test
        MainThreadDispatchPolicy
        tests/main_thread_dispatch_policy_test.cpp
    )
    add_controller_test(
        colour_pipeline_probe_policy_test
        ColourPipelineProbePolicy
        tests/colour_pipeline_probe_policy_test.cpp
    )
    add_controller_test(
        vr_render_scale_preparation_policy_test
        VRRenderScalePreparationPolicy
        tests/vr_render_scale_preparation_policy_test.cpp
    )
    add_controller_test(
        menu_devbench_preflight_policy_test
        MenuDevBenchPreflightPolicy
        tests/menu_devbench_preflight_policy_test.cpp
    )
    add_controller_test(
        vr_presentation_stretch_telemetry_policy_test
        VRPresentationStretchTelemetryPolicy
        tests/vr_presentation_stretch_telemetry_policy_test.cpp
    )
    add_test(
        NAME VRRenderScaleDevBenchContract
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}" -P
            "${PROJECT_SOURCE_DIR}/tests/vr_render_scale_devbench_contract_test.cmake"
    )
    set_tests_properties(
        VRRenderScaleDevBenchContract
        PROPERTIES LABELS "ControllerTests"
    )
    add_test(
        NAME VRSubmitInputFreshnessContract
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}" -P
            "${PROJECT_SOURCE_DIR}/tests/vr_submit_input_freshness_contract_test.cmake"
    )
    set_tests_properties(
        VRSubmitInputFreshnessContract
        PROPERTIES LABELS "ControllerTests"
    )
    add_controller_test(anti_lag2_test AntiLag2 tests/anti_lag2_test.cpp)
    target_sources(anti_lag2_test PRIVATE src/Features/Upscaling/AntiLag2.cpp)
    target_include_directories(
        anti_lag2_test
        PRIVATE "${PROJECT_SOURCE_DIR}/extern/AntiLag2-SDK"
    )
    target_compile_definitions(
        anti_lag2_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )
    target_link_libraries(
        anti_lag2_test
        PRIVATE Microsoft::DirectX-Headers dxguid
    )
    add_controller_test(
        reflex_policy_test
        ReflexPolicy
        tests/reflex_policy_test.cpp
    )
    add_controller_test(
        reflex_backend_test
        ReflexBackend
        tests/reflex_backend_test.cpp
    )
    set(_reflex_test_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/reflex")
    set(_reflex_logging_header
        "${_reflex_test_dir}/reflex_logging_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_reflex_logging_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_reflex_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_reflex_logging.cmake"
        DEPENDS
            src/Features/Upscaling/Streamline.cpp
            tests/extract_reflex_logging.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    target_sources(
        reflex_backend_test
        PRIVATE
            src/Features/Upscaling/ReflexBackend.cpp
            src/Utils/NvidiaApi.cpp
            "${_reflex_logging_header}"
    )
    target_include_directories(
        reflex_backend_test
        PRIVATE "${PROJECT_SOURCE_DIR}/extern/nvapi" "${_reflex_test_dir}"
    )
    target_compile_definitions(
        reflex_backend_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )
    target_link_libraries(reflex_backend_test PRIVATE d3d11 dxguid)
    add_test(
        NAME ReflexBackendContract
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}" -P
            "${PROJECT_SOURCE_DIR}/tests/reflex_backend_contract_test.cmake"
    )
    set_tests_properties(
        ReflexBackendContract
        PROPERTIES LABELS "ControllerTests"
    )
    add_controller_test(
        light_limit_fix_vr_hook_policy_test
        LightLimitFixVRHookPolicy
        tests/light_limit_fix_vr_hook_policy_test.cpp
    )
    add_controller_test(
        light_limit_fix_effect_spotlight_test
        LightLimitFixEffectSpotlight
        tests/light_limit_fix_effect_spotlight_test.cpp
    )
    set(_fsr_selection_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/fsr-sdk-selection"
    )
    set(_fsr_selection_headers "")
    foreach(
        _header
        IN
        ITEMS
            fsr_sdk_versions.h
            fsr_version_under_test.h
            fsr_version_format_under_test.h
            fsr_runtime_route_under_test.h
            fsr_migration_under_test.h
            fsr_selection_schema.h
            fsr_runtime_query_under_test.h
            fsr_runtime_create_calls_under_test.h
            fsr_runtime_create_under_test.h
    )
        list(
            APPEND _fsr_selection_headers
            "${_fsr_selection_test_dir}/${_header}"
        )
    endforeach()
    add_custom_command(
        OUTPUT ${_fsr_selection_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_fsr_selection_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_fsr_sdk_selection.cmake"
        DEPENDS
            src/Features/Upscaling/FidelityFX.cpp
            src/Features/Upscaling/FidelityFX.h
            src/Features/Upscaling.cpp
            src/Features/Upscaling.h
            tests/extract_fsr_sdk_selection.cmake
        VERBATIM
    )
    add_controller_test(fsr_sdk_selection_test FSRSDKSelection tests/fsr_sdk_selection_test.cpp)
    target_sources(fsr_sdk_selection_test PRIVATE ${_fsr_selection_headers})
    target_include_directories(
        fsr_sdk_selection_test
        PRIVATE
            "${_fsr_selection_test_dir}"
            "${PROJECT_SOURCE_DIR}/include"
            "${PROJECT_SOURCE_DIR}/extern/FidelityFX-SDK/sdk/include"
    )
    add_controller_test(fsr_runtime_selection_test FSRRuntimeSelection tests/fsr_runtime_selection_test.cpp)
    target_sources(fsr_runtime_selection_test PRIVATE ${_fsr_selection_headers})
    target_include_directories(
        fsr_runtime_selection_test
        PRIVATE "${_fsr_selection_test_dir}" "${PROJECT_SOURCE_DIR}/include"
    )
    add_controller_test(
        fsr_host_lifecycle_policy_test
        FSRHostLifecyclePolicy
        tests/fsr_host_lifecycle_policy_test.cpp
    )
    add_controller_test(
        fsr_runtime_lifecycle_policy_test
        FSRRuntimeLifecyclePolicy
        tests/fsr_runtime_lifecycle_policy_test.cpp
    )
    set(_vendor_reset_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/vendor-reset"
    )
    set(_vendor_reset_headers
        "${_vendor_reset_test_dir}/vendor_lifecycle_under_test.h"
        "${_vendor_reset_test_dir}/vendor_reset_under_test.h"
        "${_vendor_reset_test_dir}/vendor_pending_reset_under_test.h"
        "${_vendor_reset_test_dir}/vendor_resources_current_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_vendor_reset_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_vendor_reset_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_vendor_reset.cmake"
        DEPENDS
            src/Features/Upscaling.cpp
            src/Features/Upscaling/ResourceChecks.cpp
            src/Features/Upscaling/VRVendorLifecycle.cpp
            tests/extract_vendor_reset.cmake
        VERBATIM
    )
    add_controller_test(vendor_runtime_reset_test VendorRuntimeReset tests/vendor_runtime_reset_test.cpp)
    target_sources(vendor_runtime_reset_test PRIVATE ${_vendor_reset_headers})
    target_include_directories(
        vendor_runtime_reset_test
        PRIVATE "${_vendor_reset_test_dir}"
    )
    add_controller_test(
        fsr_shared_guides_policy_test
        FSRSharedGuidesPolicy
        tests/fsr_shared_guides_policy_test.cpp
    )
    set(_fsr_shared_guide_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/fsr-shared-guide"
    )
    set(_fsr_shared_guide_headers
        "${_fsr_shared_guide_test_dir}/shared_guide_handle_under_test.h"
        "${_fsr_shared_guide_test_dir}/shared_guide_import_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_fsr_shared_guide_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_fsr_shared_guide_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_fsr_shared_guide_interop.cmake"
        DEPENDS
            src/Buffer.h
            src/Features/Upscaling/DX12SwapChain.cpp
            tests/extract_fsr_shared_guide_interop.cmake
        VERBATIM
    )
    add_executable(
        fsr_shared_guide_interop_test
        EXCLUDE_FROM_ALL
        tests/fsr_shared_guide_interop_test.cpp
        ${_fsr_shared_guide_headers}
    )
    target_compile_features(fsr_shared_guide_interop_test PRIVATE cxx_std_23)
    target_include_directories(
        fsr_shared_guide_interop_test
        PRIVATE "${_fsr_shared_guide_test_dir}"
    )
    target_link_libraries(
        fsr_shared_guide_interop_test
        PRIVATE d3d11 d3d12 dxgi runtimeobject Microsoft::DirectX-Headers
    )
    add_test(NAME FSRSharedGuideInterop COMMAND fsr_shared_guide_interop_test)
    add_test(
        NAME FSRSharedGuideInteropCapability
        COMMAND fsr_shared_guide_interop_test --capability-policy-only
    )
    set_tests_properties(
        FSRSharedGuideInteropCapability
        PROPERTIES LABELS "ControllerTests"
    )
    set_tests_properties(
        FSRSharedGuideInterop
        PROPERTIES LABELS "GraphicsTests" SKIP_RETURN_CODE 77
    )
    add_controller_test(
        fsr_temporal_tuning_policy_test
        FSRTemporalTuningPolicy
        tests/fsr_temporal_tuning_policy_test.cpp
    )
    set(_fsr_temporal_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/fsr-temporal-tuning"
    )
    set(_fsr_temporal_headers
        "${_fsr_temporal_test_dir}/temporal_settings_load_under_test.h"
        "${_fsr_temporal_test_dir}/temporal_provider_calls_under_test.h"
        "${_fsr_temporal_test_dir}/temporal_query_under_test.h"
        "${_fsr_temporal_test_dir}/temporal_provider_identity_under_test.h"
        "${_fsr_temporal_test_dir}/temporal_provider_label_format_under_test.h"
        "${_fsr_temporal_test_dir}/temporal_quarantine_under_test.h"
        "${_fsr_temporal_test_dir}/temporal_provider_name_under_test.h"
        "${_fsr_temporal_test_dir}/temporal_provider_result_under_test.h"
        "${_fsr_temporal_test_dir}/temporal_snapshot_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_fsr_temporal_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_fsr_temporal_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_fsr_temporal_tuning.cmake"
        DEPENDS
            src/Features/Upscaling/SettingsSerialization.cpp
            src/Features/Upscaling/FidelityFX.cpp
            src/Features/Upscaling/FidelityFX.h
            tests/extract_fsr_temporal_tuning.cmake
        VERBATIM
    )
    add_custom_target(
        fsr_temporal_tuning_test_headers
        DEPENDS ${_fsr_temporal_headers}
    )
    add_controller_test(fsr_temporal_tuning_serialization_test FSRTemporalTuningSerialization tests/fsr_temporal_tuning_serialization_test.cpp)
    add_controller_test(fsr_temporal_tuning_provider_test FSRTemporalTuningProvider tests/fsr_temporal_tuning_provider_test.cpp)
    foreach(
        _temporal_test
        fsr_temporal_tuning_serialization_test
        fsr_temporal_tuning_provider_test
    )
        add_dependencies(${_temporal_test} fsr_temporal_tuning_test_headers)
        target_include_directories(
            ${_temporal_test}
            PRIVATE "${_fsr_temporal_test_dir}"
        )
    endforeach()
    target_link_libraries(
        fsr_temporal_tuning_serialization_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    target_include_directories(
        fsr_temporal_tuning_provider_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include"
    )

    set(_fsr_eye_dispatch_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/fsr-eye-dispatch"
    )
    set(_fsr_eye_dispatch_test_headers
        "${_fsr_eye_dispatch_test_dir}/fsr_eye_dispatch_types_under_test.h"
        "${_fsr_eye_dispatch_test_dir}/fsr_eye_dispatch_params_under_test.h"
        "${_fsr_eye_dispatch_test_dir}/fsr_eye_dispatch_under_test.h"
        "${_fsr_eye_dispatch_test_dir}/fsr_deferred_presentation_under_test.h"
        "${_fsr_eye_dispatch_test_dir}/fsr_runtime_gate_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_fsr_eye_dispatch_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_fsr_eye_dispatch_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_fsr_eye_dispatch.cmake"
        DEPENDS
            src/Features/Upscaling/FoveatedVendorDispatch.cpp
            src/Features/Upscaling/VRSubmit.cpp
            src/Features/Upscaling.h
            src/Features/Upscaling/FidelityFX.cpp
            src/Features/Upscaling/FidelityFX.h
            tests/extract_fsr_eye_dispatch.cmake
        VERBATIM
    )
    add_controller_test(
        fsr_eye_dispatch_test
        FSREyeDispatch
        tests/fsr_eye_dispatch_test.cpp
    )
    target_sources(
        fsr_eye_dispatch_test
        PRIVATE ${_fsr_eye_dispatch_test_headers}
    )
    target_include_directories(
        fsr_eye_dispatch_test
        PRIVATE "${_fsr_eye_dispatch_test_dir}"
    )
    add_controller_test(
        vr_submit_input_freshness_policy_test
        VRSubmitInputFreshnessPolicy
        tests/vr_submit_input_freshness_policy_test.cpp
    )
    add_controller_test(
        vr_submit_input_freshness_composition_test
        VRSubmitInputFreshnessComposition
        tests/vr_submit_input_freshness_composition_test.cpp
    )
    target_include_directories(
        vr_submit_input_freshness_composition_test
        PRIVATE
            "${PROJECT_SOURCE_DIR}/extern/CommonLibSSE-NG/extern/openvr/headers"
    )
    add_controller_test(
        ocu_effect_foveation_policy_test
        OCUEffectFoveationPolicy
        tests/ocu_effect_foveation_policy_test.cpp
    )
    target_include_directories(
        ocu_effect_foveation_policy_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include"
    )
    add_controller_test(
        ocu_effect_foveation_client_test
        OCUEffectFoveationClient
        tests/ocu_effect_foveation_client_test.cpp
    )
    target_include_directories(
        ocu_effect_foveation_client_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include"
    )
    add_controller_test(
        ocu_pointer_client_test
        OCUPointerClient
        tests/ocu_pointer_client_test.cpp
    )
    target_include_directories(
        ocu_pointer_client_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include"
    )
    set(_ocu_effect_test_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/ocu-effect")
    set(_ocu_effect_test_headers
        "${_ocu_effect_test_dir}/ocu_shader_batch_under_test.h"
        "${_ocu_effect_test_dir}/ocu_setting_under_test.h"
        "${_ocu_effect_test_dir}/ocu_devbench_under_test.h"
        "${_ocu_effect_test_dir}/accepted_draw_publish_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_ocu_effect_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_ocu_effect_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_ocu_effect_integration.cmake"
        DEPENDS
            src/Features/ScreenSpaceGI.cpp
            src/ProfilerDevBenchBridge.cpp
            src/Api/AcceptedDrawService.cpp
            tests/extract_source_region.cmake
            tests/extract_ocu_effect_integration.cmake
        VERBATIM
    )
    set(_ssgi_reload_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/ssgi-reload")
    set(_ssgi_reload_headers
        "${_ssgi_reload_dir}/ssgi_settings.h"
        "${_ssgi_reload_dir}/ssgi_settings_json.h"
        "${_ssgi_reload_dir}/ssgi_settings_reload.h"
    )
    add_custom_command(
        OUTPUT ${_ssgi_reload_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_ssgi_reload_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_ssgi_settings_reload.cmake"
        DEPENDS
            src/Features/ScreenSpaceGI.cpp
            src/Features/ScreenSpaceGI.h
            tests/extract_ssgi_settings_reload.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(ssgi_settings_reload_test SSGISettingsReload tests/ssgi_settings_reload_test.cpp)
    target_sources(ssgi_settings_reload_test PRIVATE ${_ssgi_reload_headers})
    target_include_directories(
        ssgi_settings_reload_test
        PRIVATE "${_ssgi_reload_dir}"
    )
    target_link_libraries(
        ssgi_settings_reload_test
        PRIVATE nlohmann_json::nlohmann_json
    )

    add_controller_test(ocu_effect_integration_test OCUEffectIntegration tests/ocu_effect_integration_test.cpp)
    target_sources(
        ocu_effect_integration_test
        PRIVATE ${_ocu_effect_test_headers}
    )
    target_include_directories(
        ocu_effect_integration_test
        PRIVATE "${_ocu_effect_test_dir}"
    )
    target_link_libraries(
        ocu_effect_integration_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_controller_test(
        overlay_policy_test
        OverlayPolicy
        tests/overlay_policy_test.cpp
    )
    set(_loading_status_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/vr-loading-status"
    )
    set(_loading_status_headers)
    foreach(
        _part
        render
        route
        filter
        json
        schema
    )
        list(
            APPEND _loading_status_headers
            "${_loading_status_dir}/loading_status_${_part}.h"
        )
    endforeach()
    add_custom_command(
        OUTPUT ${_loading_status_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_loading_status_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_vr_loading_status.cmake"
        DEPENDS
            src/Features/VR.cpp
            src/Features/VR/InSceneOverlay.cpp
            src/Features/Upscaling/VRRenderScaleDevBenchBridge.cpp
            tests/extract_vr_loading_status.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(vr_loading_status_test VRLoadingStatus tests/vr_loading_status_test.cpp)
    target_sources(vr_loading_status_test PRIVATE ${_loading_status_headers})
    target_include_directories(
        vr_loading_status_test
        PRIVATE "${_loading_status_dir}"
    )
    target_link_libraries(
        vr_loading_status_test
        PRIVATE imgui::imgui nlohmann_json::nlohmann_json
    )
    add_controller_test(overlay_frame_timing_test OverlayFrameTiming tests/overlay_frame_timing_test.cpp)
    add_controller_test(cloud_occlusion_test CloudOcclusion tests/cloud_occlusion_test.cpp)
    set(_cloud_occlusion_dir "${CMAKE_CURRENT_BINARY_DIR}/cloud_occlusion_test")
    set(_cloud_occlusion_headers)
    foreach(_part members methods)
        list(
            APPEND _cloud_occlusion_headers
            "${_cloud_occlusion_dir}/cloud_occlusion_${_part}.h"
        )
    endforeach()
    list(
        APPEND _cloud_occlusion_headers
        "${_cloud_occlusion_dir}/cloud_frame_checker.h"
    )
    add_custom_command(
        OUTPUT ${_cloud_occlusion_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_cloud_occlusion_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_cloud_occlusion.cmake"
        DEPENDS
            tests/extract_cloud_occlusion.cmake
            src/Features/CloudShadows.cpp
            src/Features/CloudShadows.h
            src/Utils/Game.h
        VERBATIM
    )
    target_sources(cloud_occlusion_test PRIVATE ${_cloud_occlusion_headers})
    target_include_directories(
        cloud_occlusion_test
        PRIVATE "${_cloud_occlusion_dir}"
    )
    set(_stable_menu_test_dir "${CMAKE_CURRENT_BINARY_DIR}/vr_stable_menu_test")
    set(_stable_menu_test_headers)
    foreach(_part proof observation)
        list(
            APPEND _stable_menu_test_headers
            "${_stable_menu_test_dir}/vr_stable_menu_${_part}_under_test.h"
        )
    endforeach()
    add_custom_command(
        OUTPUT ${_stable_menu_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_stable_menu_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_vr_stable_menu_presentation.cmake"
        DEPENDS
            src/Features/Upscaling/VRPresentationProof.cpp
            src/Features/Upscaling/VRRenderScaleContractChecks.cpp
            src/Features/Upscaling.h
            tests/extract_vr_stable_menu_presentation.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    foreach(_variant IN ITEMS production devbench)
        add_controller_test(vr_stable_menu_presentation_${_variant}_test VRStableMenuPresentation_${_variant} tests/vr_stable_menu_presentation_test.cpp)
        target_sources(
            vr_stable_menu_presentation_${_variant}_test
            PRIVATE ${_stable_menu_test_headers}
        )
        target_include_directories(
            vr_stable_menu_presentation_${_variant}_test
            PRIVATE "${_stable_menu_test_dir}"
        )
    endforeach()
    target_compile_definitions(
        vr_stable_menu_presentation_devbench_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED=1
    )
    include(tests/menu_frame_stability.cmake)
    include(tests/menu_resize.cmake)
    include(tests/ui_regressions.cmake)
    add_controller_test(
        shader_cache_disable_policy_test
        ShaderCacheDisablePolicy
        tests/shader_cache_disable_policy_test.cpp
    )
    add_controller_test(
        shader_cache_enable_policy_test
        ShaderCacheEnablePolicy
        tests/shader_cache_enable_policy_test.cpp
    )
    add_controller_test(
        shader_cache_provenance_test
        ShaderCacheProvenance
        tests/shader_cache_provenance_test.cpp
    )
    include("${PROJECT_SOURCE_DIR}/tests/shader_cache_variants.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/perf_events.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/theme_dirty.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/shader_overrides.cmake")
    set(_shader_block_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/shader-block-formatting"
    )
    set(_shader_block_test_headers
        "${_shader_block_test_dir}/shader_block_vertex_under_test.h"
        "${_shader_block_test_dir}/shader_block_pixel_compute_under_test.h"
        "${_shader_block_test_dir}/shader_block_lookup_contract.h"
    )
    add_custom_command(
        OUTPUT ${_shader_block_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_shader_block_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_shader_block_formatting.cmake"
        DEPENDS
            src/ShaderCache.cpp
            src/ShaderCache.h
            tests/extract_shader_block_formatting.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(shader_block_formatting_test ShaderBlockFormatting tests/shader_block_formatting_test.cpp)
    target_sources(
        shader_block_formatting_test
        PRIVATE ${_shader_block_test_headers}
    )
    target_include_directories(
        shader_block_formatting_test
        PRIVATE "${_shader_block_test_dir}"
    )
    set_tests_properties(ShaderBlockFormatting PROPERTIES TIMEOUT 30)
    set(_shader_allocation_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/shader-allocation"
    )
    add_custom_command(
        OUTPUT
            "${_shader_allocation_dir}/shader_allocation_cache_under_test.h"
            "${_shader_allocation_dir}/shader_allocation_factory_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_shader_allocation_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_shader_allocation.cmake"
        DEPENDS
            src/ShaderCache.h
            src/ShaderCache.cpp
            tests/extract_shader_allocation.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(shader_allocation_test ShaderAllocation tests/shader_allocation_test.cpp)
    target_sources(
        shader_allocation_test
        PRIVATE
            "${_shader_allocation_dir}/shader_allocation_cache_under_test.h"
            "${_shader_allocation_dir}/shader_allocation_factory_under_test.h"
    )
    target_include_directories(
        shader_allocation_test
        PRIVATE "${_shader_allocation_dir}"
    )
    target_link_libraries(
        shader_allocation_test
        PRIVATE unordered_dense::unordered_dense
    )
    include("${PROJECT_SOURCE_DIR}/tests/shared_shader_compile.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/shader_content_reuse.cmake")
    add_controller_test(
        shader_compile_identity_test
        ShaderCompileIdentity
        tests/shader_compile_identity_test.cpp
    )
    target_link_libraries(
        shader_compile_identity_test
        PRIVATE xxHash::xxhash nlohmann_json::nlohmann_json d3dcompiler.lib
    )
    add_controller_test(
        shader_source_provenance_test
        ShaderSourceProvenance
        tests/shader_source_provenance_test.cpp
    )
    add_controller_test(
        generation_claim_test
        GenerationClaim
        tests/generation_claim_test.cpp
    )
    add_controller_test(
        cache_invalidation_test
        CacheInvalidation
        tests/cache_invalidation_test.cpp
    )
    add_controller_test(
        cache_rollback_state_test
        CacheRollbackState
        tests/cache_rollback_state_test.cpp
    )
    add_controller_test(
        shader_compilation_scheduling_policy_test
        ShaderCompilationSchedulingPolicy
        tests/shader_compilation_scheduling_policy_test.cpp
    )
    add_controller_test(
        shader_compilation_estimate_test
        ShaderCompilationEstimate
        tests/shader_compilation_estimate_test.cpp
    )
    include("${PROJECT_SOURCE_DIR}/tests/shader_compilation_history.cmake")
    add_controller_test(
        vr_depth_culling_cache_refresh_policy_test
        VRDepthCullingCacheRefreshPolicy
        tests/vr_depth_culling_cache_refresh_policy_test.cpp
    )
    add_controller_test(
        volumetric_lighting_tuning_policy_test
        VolumetricLightingTuningPolicy
        tests/volumetric_lighting_tuning_policy_test.cpp
    )
    target_link_libraries(
        volumetric_lighting_tuning_policy_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    include("${PROJECT_SOURCE_DIR}/tests/volumetric_lighting_runtime.cmake")
    add_controller_test(runtime_toggle_test RuntimeToggle tests/runtime_toggle_test.cpp)
    set(_light_count_dir
        "${CMAKE_CURRENT_BINARY_DIR}/light_count_diagnostics_test"
    )
    set(_light_count_headers
        "${_light_count_dir}/light_count_accessors.h"
        "${_light_count_dir}/light_count_collection.h"
        "${_light_count_dir}/light_count_api.h"
        "${_light_count_dir}/light_count_dispatch_start.h"
        "${_light_count_dir}/light_count_dispatch_action.h"
    )
    add_custom_command(
        OUTPUT ${_light_count_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${CMAKE_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_light_count_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_light_count_diagnostics.cmake"
        DEPENDS
            tests/extract_light_count_diagnostics.cmake
            tests/extract_source_region.cmake
            src/Features/LightLimitFix.cpp
            src/Api/FeatureDevBenchBridge.cpp
        VERBATIM
    )
    add_controller_test(light_count_diagnostics_test LightCountDiagnostics
        tests/light_count_diagnostics_test.cpp
    )
    target_sources(
        light_count_diagnostics_test
        PRIVATE ${_light_count_headers} src/Api/ServiceFoundation.cpp
    )
    target_include_directories(
        light_count_diagnostics_test
        PRIVATE "${_light_count_dir}"
    )
    target_link_libraries(
        light_count_diagnostics_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    target_compile_definitions(
        light_count_diagnostics_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED
    )
    add_controller_test(light_count_production_test LightCountProduction tests/light_count_diagnostics_test.cpp)

    set(_persistent_alpha_dir
        "${CMAKE_CURRENT_BINARY_DIR}/persistent_alpha_draw_test"
    )
    add_custom_command(
        OUTPUT "${_persistent_alpha_dir}/persistent_alpha_draw_scan.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_persistent_alpha_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_persistent_alpha_draw.cmake"
        DEPENDS
            src/Hooks.cpp
            tests/extract_persistent_alpha_draw.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(persistent_alpha_draw_test PersistentAlphaDraw tests/persistent_alpha_draw_test.cpp)
    target_sources(
        persistent_alpha_draw_test
        PRIVATE "${_persistent_alpha_dir}/persistent_alpha_draw_scan.h"
    )
    target_include_directories(
        persistent_alpha_draw_test
        PRIVATE "${_persistent_alpha_dir}" "${DETOURS_INCLUDE_DIRS}"
    )
    target_link_libraries(
        persistent_alpha_draw_test
        PRIVATE "${DETOURS_LIBRARY}"
    )
    target_compile_definitions(
        persistent_alpha_draw_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )

    include("${PROJECT_SOURCE_DIR}/tests/volumetric_lighting_composite.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/shader_include.cmake")
    include("${PROJECT_SOURCE_DIR}/tests/standalone_shader_cache.cmake")
    add_controller_test(
        vr_depth_culling_enable_policy_test
        VRDepthCullingEnablePolicy
        tests/vr_depth_culling_enable_policy_test.cpp
    )
    add_controller_test(
        vr_depth_culling_telemetry_policy_test
        VRDepthCullingTelemetryPolicy
        tests/vr_depth_culling_telemetry_policy_test.cpp
    )
    target_compile_definitions(
        vr_depth_culling_telemetry_policy_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED
    )
    set(_depth_culling_ui_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/depth-culling-ui"
    )
    set(_depth_culling_ui_test_headers
        "${_depth_culling_ui_test_dir}/vr_depth_culling_settings_members.h"
        "${_depth_culling_ui_test_dir}/vr_depth_culling_settings_ui_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_depth_culling_ui_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_depth_culling_ui_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_vr_depth_culling_settings.cmake"
        DEPENDS
            src/Features/VR.cpp
            src/Features/VR.h
            tests/extract_vr_depth_culling_settings.cmake
        VERBATIM
    )
    add_controller_test(
        vr_depth_culling_settings_ui_test
        VRDepthCullingSettingsUI
        tests/vr_depth_culling_settings_ui_test.cpp
    )
    target_sources(
        vr_depth_culling_settings_ui_test
        PRIVATE ${_depth_culling_ui_test_headers}
    )
    target_include_directories(
        vr_depth_culling_settings_ui_test
        PRIVATE "${_depth_culling_ui_test_dir}"
    )
    add_controller_test(
        vr_depth_culling_settings_test
        VRDepthCullingSettings
        tests/vr_depth_culling_settings_test.cpp
    )
    target_link_libraries(
        vr_depth_culling_settings_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_controller_test(
        menu_depth_culling_settings_policy_test
        MenuDepthCullingSettingsPolicy
        tests/menu_depth_culling_settings_policy_test.cpp
    )
    target_compile_definitions(
        menu_depth_culling_settings_policy_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED
    )
    target_link_libraries(
        menu_depth_culling_settings_policy_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_controller_test(
        menu_depth_of_field_settings_policy_test
        MenuDepthOfFieldSettingsPolicy
        tests/menu_depth_of_field_settings_policy_test.cpp
    )
    target_compile_definitions(
        menu_depth_of_field_settings_policy_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED
    )
    target_link_libraries(
        menu_depth_of_field_settings_policy_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_controller_test(
        vr_depth_culling_capacity_test
        VRDepthCullingCapacity
        tests/vr_depth_culling_capacity_test.cpp
    )
    add_controller_test(
        vr_depth_culling_temporal_policy_test
        VRDepthCullingTemporalPolicy
        tests/vr_depth_culling_temporal_policy_test.cpp
    )
    target_link_libraries(
        vr_depth_culling_temporal_policy_test
        PRIVATE unordered_dense::unordered_dense xxHash::xxhash
    )
    include("${PROJECT_SOURCE_DIR}/tests/vr_depth_culling_map_lifecycle.cmake")
    add_controller_test(
        vr_wand_interaction_policy_test
        VRWandInteractionPolicy
        tests/vr_wand_interaction_policy_test.cpp
    )
    add_controller_test(
        vr_wand_mouse_queue_test
        VRWandMouseQueue
        tests/vr_wand_mouse_queue_test.cpp
    )
    target_link_libraries(vr_wand_mouse_queue_test PRIVATE imgui::imgui)
    include(tests/vr_wand_input.cmake)
    add_controller_test(
        vr_wand_beam_test
        VRWandBeam
        tests/vr_wand_beam_test.cpp
    )
    target_link_libraries(vr_wand_beam_test PRIVATE d3dcompiler.lib)
    add_d3d_shader_test(
        vr_menu_overlay_test
        VRMenuOverlay
        tests/vr_menu_overlay_test.cpp
    )
    add_controller_test(
        vr_wand_cursor_filter_test
        VRWandCursorFilter
        tests/vr_wand_cursor_filter_test.cpp
    )
    add_controller_test(
        vr_wand_surface_geometry_test
        VRWandSurfaceGeometry
        tests/vr_wand_surface_geometry_test.cpp
    )
    include(tests/vr_menu_presentation.cmake)
    add_controller_test(
        vr_menu_positioning_policy_test
        VRMenuPositioningPolicy
        tests/vr_menu_positioning_policy_test.cpp
    )

    add_controller_test(
        water_appearance_migration_test
        WaterAppearanceMigration
        tests/water_appearance_migration_test.cpp
    )
    target_link_libraries(
        water_appearance_migration_test
        PRIVATE nlohmann_json::nlohmann_json
    )

    add_controller_test(unified_water_bounds_test UnifiedWaterBounds tests/unified_water_bounds_test.cpp)
    set(_flowmap_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/unified-water-flowmap"
    )
    set(_flowmap_test_header
        "${_flowmap_test_dir}/unified_water_flowmap_under_test.h"
    )
    set(_flowmap_context_header
        "${_flowmap_test_dir}/flowmap_context_setup_under_test.h"
    )
    set(_flowmap_file_helpers_header
        "${_flowmap_test_dir}/flowmap_file_helpers_under_test.h"
    )
    set(_flowmap_dds_header
        "${_flowmap_test_dir}/flowmap_dds_loader_under_test.h"
    )
    add_custom_command(
        OUTPUT
            "${_flowmap_test_header}"
            "${_flowmap_context_header}"
            "${_flowmap_file_helpers_header}"
            "${_flowmap_dds_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_flowmap_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_unified_water_flowmap.cmake"
        DEPENDS
            src/Features/UnifiedWater/Flowmap.cpp
            src/Features/UnifiedWater.cpp
            src/Utils/FileSystem.cpp
            src/Utils/DdsResource.cpp
            src/Hooks.cpp
            tests/extract_unified_water_flowmap.cmake
        VERBATIM
    )
    add_controller_test(unified_water_flowmap_test UnifiedWaterFlowmap tests/unified_water_flowmap_test.cpp)
    target_compile_definitions(
        unified_water_flowmap_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )
    target_link_libraries(
        unified_water_flowmap_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_controller_test(unified_water_dds_test UnifiedWaterDDS tests/unified_water_dds_test.cpp)
    target_compile_definitions(
        unified_water_dds_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )
    target_link_libraries(
        unified_water_dds_test
        PRIVATE Microsoft::DirectXTex ole32 windowscodecs
    )
    add_custom_target(
        unified_water_flowmap_test_sources
        DEPENDS
            "${_flowmap_test_header}"
            "${_flowmap_context_header}"
            "${_flowmap_file_helpers_header}"
            "${_flowmap_dds_header}"
    )
    add_dependencies(
        unified_water_flowmap_test
        unified_water_flowmap_test_sources
    )
    add_dependencies(unified_water_dds_test unified_water_flowmap_test_sources)
    target_include_directories(
        unified_water_dds_test
        PRIVATE "${_flowmap_test_dir}"
    )
    add_dependencies(
        d3d_context_protection_test
        unified_water_flowmap_test_sources
    )
    target_include_directories(
        unified_water_flowmap_test
        PRIVATE "${_flowmap_test_dir}"
    )
    target_include_directories(
        d3d_context_protection_test
        PRIVATE "${_flowmap_test_dir}"
    )
    set(_water_lod_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/unified-water-lod"
    )
    set(_water_lod_test_headers
        "${_water_lod_test_dir}/water_lod_ownership_under_test.h"
        "${_water_lod_test_dir}/water_flowmap_patch_under_test.h"
        "${_water_lod_test_dir}/water_node_cleanup_under_test.h"
        "${_water_lod_test_dir}/water_lod_visibility_under_test.h"
        "${_water_lod_test_dir}/water_lod_hooks_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_water_lod_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_water_lod_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_unified_water_lod.cmake"
        DEPENDS
            src/Features/UnifiedWater/WaterLOD.h
            src/Features/UnifiedWater.cpp
            tests/extract_unified_water_lod.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(unified_water_lod_test UnifiedWaterLOD tests/unified_water_lod_test.cpp)
    target_sources(unified_water_lod_test PRIVATE ${_water_lod_test_headers})
    target_include_directories(
        unified_water_lod_test
        PRIVATE "${_water_lod_test_dir}"
    )
    add_test(NAME UnifiedWaterLODAE COMMAND unified_water_lod_test AE)
    set(_reflection_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/unified-water-reflection"
    )
    set(_reflection_test_headers
        "${_reflection_test_dir}/reflection_capture_under_test.h"
        "${_reflection_test_dir}/reflection_maintenance_under_test.h"
        "${_reflection_test_dir}/water_entry_cleanup_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_reflection_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_reflection_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_unified_water_reflection.cmake"
        DEPENDS
            src/Features/UnifiedWater/ReflectionCapture.h
            src/Features/UnifiedWater.cpp
            tests/extract_unified_water_reflection.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(unified_water_reflection_test UnifiedWaterReflection tests/unified_water_reflection_test.cpp)
    target_sources(
        unified_water_reflection_test
        PRIVATE ${_reflection_test_headers}
    )
    target_include_directories(
        unified_water_reflection_test
        PRIVATE "${_reflection_test_dir}"
    )
    add_executable(
        accepted_draw_registry_test
        EXCLUDE_FROM_ALL
        tests/accepted_draw_registry_test.cpp
        src/Api/AcceptedDrawRegistry.cpp
    )
    target_compile_features(accepted_draw_registry_test PRIVATE cxx_std_23)
    target_include_directories(
        accepted_draw_registry_test
        PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include"
    )
    add_test(NAME AcceptedDrawRegistry COMMAND accepted_draw_registry_test)
    set_tests_properties(
        AcceptedDrawRegistry
        PROPERTIES LABELS "ControllerTests" TIMEOUT 30
    )
    add_controller_test(
        accepted_draw_service_test
        AcceptedDrawService
        tests/accepted_draw_service_test.cpp
    )
    target_sources(
        accepted_draw_service_test
        PRIVATE src/Api/AcceptedDrawRegistry.cpp ${_ocu_effect_test_headers}
    )
    target_include_directories(
        accepted_draw_service_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include" "${_ocu_effect_test_dir}"
    )
    set_tests_properties(AcceptedDrawService PROPERTIES TIMEOUT 30)
    include(tests/vr_menu_pointer.cmake)
    include(tests/vr_menu_layer_lifetime.cmake)
    include(tests/vr_menu_trace_boundary.cmake)
    include(tests/menu_lookup.cmake)
    add_executable(
        preset_compatibility_test
        EXCLUDE_FROM_ALL
        tests/preset_compatibility_test.cpp
        src/PresetCompatibility.cpp
    )
    target_compile_features(preset_compatibility_test PRIVATE cxx_std_23)
    target_include_directories(
        preset_compatibility_test
        PRIVATE "${PROJECT_SOURCE_DIR}/src"
    )
    target_link_libraries(
        preset_compatibility_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    if(MSVC)
        target_compile_options(preset_compatibility_test PRIVATE /UNDEBUG)
    else()
        target_compile_options(preset_compatibility_test PRIVATE -UNDEBUG)
    endif()
    add_test(NAME PresetCompatibility COMMAND preset_compatibility_test)
    set_tests_properties(
        PresetCompatibility
        PROPERTIES LABELS "ControllerTests"
    )

    add_executable(
        api_runtime_thread_affinity_test
        EXCLUDE_FROM_ALL
        tests/api_runtime_thread_affinity_test.cpp
        src/Api/RuntimeThreadAffinity.cpp
    )
    target_compile_features(api_runtime_thread_affinity_test PRIVATE cxx_std_23)
    target_include_directories(
        api_runtime_thread_affinity_test
        PRIVATE "${PROJECT_SOURCE_DIR}/src"
    )
    add_test(
        NAME ApiRuntimeThreadAffinity
        COMMAND api_runtime_thread_affinity_test
    )
    set_tests_properties(
        ApiRuntimeThreadAffinity
        PROPERTIES LABELS "ControllerTests"
    )

    add_executable(
        render_map_collector_test
        EXCLUDE_FROM_ALL
        tests/render_map_collector_test.cpp
        src/RenderMap/Collector.cpp
    )
    target_compile_features(render_map_collector_test PRIVATE cxx_std_23)
    target_include_directories(
        render_map_collector_test
        PRIVATE "${PROJECT_SOURCE_DIR}/src"
    )
    target_link_libraries(
        render_map_collector_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_test(NAME RenderMapCollector COMMAND render_map_collector_test)
    set_tests_properties(RenderMapCollector PROPERTIES LABELS "ControllerTests")

    add_executable(
        render_map_runtime_test
        EXCLUDE_FROM_ALL
        tests/render_map_runtime_test.cpp
        src/RenderMap/Collector.cpp
        src/RenderMap/Runtime.cpp
    )
    target_compile_features(render_map_runtime_test PRIVATE cxx_std_23)
    target_compile_definitions(
        render_map_runtime_test
        PRIVATE CSX_RENDER_MAP_TESTING=1
    )
    target_include_directories(
        render_map_runtime_test
        PRIVATE "${PROJECT_SOURCE_DIR}/src"
    )
    target_link_libraries(
        render_map_runtime_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_test(NAME RenderMapRuntime COMMAND render_map_runtime_test)
    set_tests_properties(RenderMapRuntime PROPERTIES LABELS "ControllerTests")

    add_executable(
        render_map_context_hooks_test
        EXCLUDE_FROM_ALL
        tests/render_map_context_hooks_test.cpp
        src/RenderMap/D3DContextHooks.cpp
        src/RenderMap/Runtime.cpp
        src/RenderMap/Collector.cpp
    )
    target_compile_features(render_map_context_hooks_test PRIVATE cxx_std_23)
    target_compile_definitions(
        render_map_context_hooks_test
        PRIVATE
            CSX_RENDER_MAP_TESTING=1
            CSX_RENDER_MAP_CONTEXT_TESTING=1
            CSX_RENDER_MAP_ACTIVATION_TESTING=1
            NOMINMAX
            WIN32_LEAN_AND_MEAN
    )
    target_include_directories(
        render_map_context_hooks_test
        PRIVATE "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/tests"
    )
    add_test(NAME RenderMapContextHooks COMMAND render_map_context_hooks_test)
    add_test(
        NAME RenderMapContextContract
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}" -P
            "${PROJECT_SOURCE_DIR}/tests/render_map_context_contract_test.cmake"
    )
    set_tests_properties(
        RenderMapContextHooks
        PROPERTIES LABELS "ControllerTests"
    )

    add_executable(
        render_map_controller_test
        EXCLUDE_FROM_ALL
        tests/render_map_controller_test.cpp
        src/RenderMap/Artifacts.cpp
        src/RenderMap/Collector.cpp
        src/RenderMap/Controller.cpp
        src/RenderMap/Runtime.cpp
        src/RenderMap/Serialization.cpp
        src/Utils/CryptoHash.cpp
    )
    target_compile_features(render_map_controller_test PRIVATE cxx_std_23)
    target_compile_definitions(
        render_map_controller_test
        PRIVATE CSX_RENDER_MAP_ACTIVATION_TESTING=1
    )
    target_include_directories(
        render_map_controller_test
        PRIVATE "${PROJECT_SOURCE_DIR}/src"
    )
    target_link_libraries(
        render_map_controller_test
        PRIVATE nlohmann_json::nlohmann_json bcrypt.lib
    )
    add_test(NAME RenderMapController COMMAND render_map_controller_test)
    set_tests_properties(
        RenderMapController
        PROPERTIES LABELS "ControllerTests"
    )

    add_executable(
        api_service_foundation_test
        EXCLUDE_FROM_ALL
        tests/api_service_foundation_test.cpp
        src/Api/ServiceFoundation.cpp
    )
    target_compile_features(api_service_foundation_test PRIVATE cxx_std_23)
    target_include_directories(
        api_service_foundation_test
        PRIVATE "${PROJECT_SOURCE_DIR}/src"
    )
    target_link_libraries(
        api_service_foundation_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_test(NAME ApiServiceFoundation COMMAND api_service_foundation_test)
    add_controller_test(
        screenshot_manifest_admission_test
        ScreenshotManifestAdmission
        tests/screenshot_manifest_admission_test.cpp
    )
    target_sources(
        screenshot_manifest_admission_test
        PRIVATE src/Api/ServiceFoundation.cpp
    )
    target_link_libraries(
        screenshot_manifest_admission_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    set_tests_properties(
        ApiServiceFoundation
        PROPERTIES LABELS "ControllerTests"
    )

    add_executable(
        api_service_registry_test
        EXCLUDE_FROM_ALL
        tests/api_service_registry_test.cpp
        src/Api/ServiceRegistry.cpp
    )
    target_compile_features(api_service_registry_test PRIVATE cxx_std_23)
    target_include_directories(
        api_service_registry_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/src"
    )
    add_test(NAME ApiServiceRegistry COMMAND api_service_registry_test)
    set_tests_properties(ApiServiceRegistry PROPERTIES LABELS "ControllerTests")

    add_executable(
        api_screenshot_contract_test
        EXCLUDE_FROM_ALL
        tests/api_screenshot_contract_test.cpp
    )
    target_compile_features(api_screenshot_contract_test PRIVATE cxx_std_23)
    target_include_directories(
        api_screenshot_contract_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include"
    )
    add_test(NAME ApiScreenshotContract COMMAND api_screenshot_contract_test)
    set_tests_properties(
        ApiScreenshotContract
        PROPERTIES LABELS "ControllerTests"
    )

    add_executable(
        main_thread_dispatch_state_test
        EXCLUDE_FROM_ALL
        tests/main_thread_dispatch_state_test.cpp
    )
    target_compile_features(main_thread_dispatch_state_test PRIVATE cxx_std_23)
    target_include_directories(
        main_thread_dispatch_state_test
        PRIVATE "${PROJECT_SOURCE_DIR}/src"
    )
    add_test(
        NAME MainThreadDispatchState
        COMMAND main_thread_dispatch_state_test
    )
    set_tests_properties(
        MainThreadDispatchState
        PROPERTIES LABELS "ControllerTests"
    )

    add_controller_test(
        devbench_main_thread_dispatch_test
        DevBenchMainThreadDispatch
        tests/devbench_main_thread_dispatch_test.cpp
    )
    target_link_libraries(
        devbench_main_thread_dispatch_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    set_tests_properties(DevBenchMainThreadDispatch PROPERTIES TIMEOUT 10)

    add_controller_test(resource_size_test ResourceSize tests/resource_size_test.cpp)
    target_sources(resource_size_test PRIVATE src/Utils/ResourceSize.cpp)
    target_compile_definitions(
        resource_size_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED NOMINMAX WIN32_LEAN_AND_MEAN
    )
    target_link_libraries(resource_size_test PRIVATE Microsoft::DirectXTex)

    add_controller_test(
        devbench_json_test
        DevBenchJson
        tests/devbench_json_test.cpp
    )
    target_compile_definitions(
        devbench_json_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED
    )
    target_link_libraries(
        devbench_json_test
        PRIVATE nlohmann_json::nlohmann_json
    )

    add_executable(
        screenshot_api_policy_test
        EXCLUDE_FROM_ALL
        tests/screenshot_api_policy_test.cpp
    )
    target_compile_features(screenshot_api_policy_test PRIVATE cxx_std_23)
    target_compile_definitions(
        screenshot_api_policy_test
        PRIVATE DEVBENCH_BRIDGE_ENABLED
    )
    target_include_directories(
        screenshot_api_policy_test
        PRIVATE "${PROJECT_SOURCE_DIR}/src"
    )
    add_test(NAME ScreenshotApiPolicy COMMAND screenshot_api_policy_test)
    set_tests_properties(
        ScreenshotApiPolicy
        PROPERTIES LABELS "ControllerTests"
    )

    add_executable(
        screenshot_manifest_snapshot_test
        EXCLUDE_FROM_ALL
        tests/screenshot_manifest_snapshot_test.cpp
    )
    target_compile_features(
        screenshot_manifest_snapshot_test
        PRIVATE cxx_std_23
    )
    target_include_directories(
        screenshot_manifest_snapshot_test
        PRIVATE "${PROJECT_SOURCE_DIR}/src"
    )
    target_link_libraries(
        screenshot_manifest_snapshot_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_test(
        NAME ScreenshotManifestSnapshot
        COMMAND screenshot_manifest_snapshot_test
    )
    set_tests_properties(
        ScreenshotManifestSnapshot
        PROPERTIES LABELS "ControllerTests"
    )

    add_executable(
        screenshot_native_png_test
        EXCLUDE_FROM_ALL
        tests/screenshot_native_png_test.cpp
    )
    target_compile_features(screenshot_native_png_test PRIVATE cxx_std_23)
    target_include_directories(
        screenshot_native_png_test
        PRIVATE "${PROJECT_SOURCE_DIR}/src"
    )
    target_link_libraries(
        screenshot_native_png_test
        PRIVATE Microsoft::DirectXTex ole32 windowscodecs
    )
    add_test(NAME ScreenshotNativePng COMMAND screenshot_native_png_test)
    set_tests_properties(
        ScreenshotNativePng
        PROPERTIES LABELS "ControllerTests"
    )

    add_executable(screenshot_readback_test tests/screenshot_readback_test.cpp)
    target_compile_features(screenshot_readback_test PRIVATE cxx_std_23)
    target_include_directories(
        screenshot_readback_test
        PRIVATE "${PROJECT_SOURCE_DIR}/src"
    )
    add_test(NAME ScreenshotReadback COMMAND screenshot_readback_test)
    set_tests_properties(ScreenshotReadback PROPERTIES LABELS "ControllerTests")

    set(_screenshot_readback_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/screenshot-readback"
    )
    set(_screenshot_readback_test_header
        "${_screenshot_readback_test_dir}/screenshot_readback_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_screenshot_readback_test_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_screenshot_readback_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_screenshot_readback.cmake"
        DEPENDS
            src/Features/ScreenshotFeature.cpp
            tests/extract_screenshot_readback.cmake
        VERBATIM
    )
    foreach(_readback_variant IN ITEMS production devbench)
        set(_readback_target "screenshot_readback_${_readback_variant}_test")
        add_executable(
            ${_readback_target}
            tests/screenshot_readback_lifecycle_test.cpp
            "${_screenshot_readback_test_header}"
        )
        target_compile_features(${_readback_target} PRIVATE cxx_std_23)
        target_include_directories(
            ${_readback_target}
            PRIVATE
                "${PROJECT_SOURCE_DIR}/src"
                "${_screenshot_readback_test_dir}"
        )
        if(_readback_variant STREQUAL "devbench")
            target_compile_definitions(
                ${_readback_target}
                PRIVATE DEVBENCH_BRIDGE_ENABLED=1
            )
        endif()
        add_test(
            NAME "ScreenshotReadback_${_readback_variant}"
            COMMAND ${_readback_target}
        )
        set_tests_properties(
            "ScreenshotReadback_${_readback_variant}"
            PROPERTIES LABELS "ControllerTests"
        )
    endforeach()

    set(_screenshot_capture_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/screenshot-capture"
    )
    set(_screenshot_capture_test_headers
        "${_screenshot_capture_test_dir}/screenshot_capture_types_under_test.h"
        "${_screenshot_capture_test_dir}/screenshot_capture_selection_under_test.h"
        "${_screenshot_capture_test_dir}/screenshot_capture_present_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_screenshot_capture_test_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_screenshot_capture_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_screenshot_capture_present.cmake"
        DEPENDS
            src/Features/ScreenshotFeature.cpp
            src/Features/ScreenshotFeature.h
            tests/extract_screenshot_capture_present.cmake
        VERBATIM
    )
    add_executable(
        screenshot_capture_present_test
        EXCLUDE_FROM_ALL
        tests/screenshot_capture_present_test.cpp
        ${_screenshot_capture_test_headers}
    )
    target_compile_features(screenshot_capture_present_test PRIVATE cxx_std_23)
    target_include_directories(
        screenshot_capture_present_test
        PRIVATE "${PROJECT_SOURCE_DIR}/src" "${_screenshot_capture_test_dir}"
    )
    add_test(
        NAME ScreenshotCapturePresent
        COMMAND screenshot_capture_present_test
    )
    set_tests_properties(
        ScreenshotCapturePresent
        PROPERTIES LABELS "ControllerTests"
    )

    include(tests/screenshot_settings.cmake)

    set(_screenshot_dispatch_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/screenshot-dispatch"
    )
    set(_screenshot_dispatch_test_header
        "${_screenshot_dispatch_test_dir}/screenshot_dispatch_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_screenshot_dispatch_test_header}"
        BYPRODUCTS
            "${_screenshot_dispatch_test_dir}/screenshot_burst_preparation_under_test.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_screenshot_dispatch_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_screenshot_dispatch.cmake"
        DEPENDS
            src/Features/ScreenshotApi.cpp
            tests/extract_screenshot_dispatch.cmake
        VERBATIM
    )
    add_executable(
        screenshot_dispatch_test
        EXCLUDE_FROM_ALL
        tests/screenshot_dispatch_test.cpp
        "${_screenshot_dispatch_test_header}"
    )
    target_compile_features(screenshot_dispatch_test PRIVATE cxx_std_23)
    target_include_directories(
        screenshot_dispatch_test
        PRIVATE "${PROJECT_SOURCE_DIR}/src" "${_screenshot_dispatch_test_dir}"
    )
    target_link_libraries(
        screenshot_dispatch_test
        PRIVATE nlohmann_json::nlohmann_json
    )
    add_test(NAME ScreenshotDispatch COMMAND screenshot_dispatch_test)

    add_executable(
        screenshot_storage_security_test
        EXCLUDE_FROM_ALL
        tests/screenshot_storage_security_test.cpp
    )
    target_compile_features(screenshot_storage_security_test PRIVATE cxx_std_23)
    target_compile_definitions(
        screenshot_storage_security_test
        PRIVATE CSX_SCREENSHOT_STORAGE_TESTING NOMINMAX WIN32_LEAN_AND_MEAN
    )
    target_include_directories(
        screenshot_storage_security_test
        PRIVATE "${PROJECT_SOURCE_DIR}/src"
    )
    target_link_libraries(screenshot_storage_security_test PRIVATE bcrypt)
    add_test(
        NAME ScreenshotStorageSecurity
        COMMAND screenshot_storage_security_test
    )
    set_tests_properties(
        ScreenshotStorageSecurity
        PROPERTIES LABELS "ControllerTests"
    )
    set_tests_properties(ScreenshotDispatch PROPERTIES LABELS "ControllerTests")

    set(_screenshot_finalization_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/screenshot-finalization"
    )
    set(_screenshot_finalization_test_header
        "${_screenshot_finalization_test_dir}/screenshot_finalization_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_screenshot_finalization_test_header}"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_screenshot_finalization_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_screenshot_finalization.cmake"
        DEPENDS
            src/Features/ScreenshotApi.cpp
            tests/extract_screenshot_finalization.cmake
        VERBATIM
    )
    add_executable(
        screenshot_finalization_test
        EXCLUDE_FROM_ALL
        tests/screenshot_finalization_test.cpp
        src/Api/ServiceFoundation.cpp
        src/Features/ScreenshotStorageSecurity.cpp
        "${_screenshot_finalization_test_header}"
    )
    target_compile_features(screenshot_finalization_test PRIVATE cxx_std_23)
    target_compile_definitions(
        screenshot_finalization_test
        PRIVATE
            CSX_SCREENSHOT_FINALIZATION_TESTING
            DEVBENCH_BRIDGE_ENABLED
            NOMINMAX
            WIN32_LEAN_AND_MEAN
    )
    target_include_directories(
        screenshot_finalization_test
        PRIVATE
            "${PROJECT_SOURCE_DIR}/src"
            "${_screenshot_finalization_test_dir}"
    )
    target_link_libraries(
        screenshot_finalization_test
        PRIVATE nlohmann_json::nlohmann_json bcrypt
    )
    add_test(NAME ScreenshotFinalization COMMAND screenshot_finalization_test)
    set_tests_properties(
        ScreenshotFinalization
        PROPERTIES LABELS "ControllerTests"
    )

    set(_skylighting_lifecycle_test_dir
        "${CMAKE_CURRENT_BINARY_DIR}/generated/skylighting-lifecycle"
    )
    set(_skylighting_lifecycle_headers
        "${_skylighting_lifecycle_test_dir}/skylighting_buffer_under_test.h"
        "${_skylighting_lifecycle_test_dir}/skylighting_lifecycle_under_test.h"
    )
    add_custom_command(
        OUTPUT ${_skylighting_lifecycle_headers}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_skylighting_lifecycle_test_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_skylighting_lifecycle.cmake"
        DEPENDS
            src/Features/Skylighting.cpp
            src/Features/Skylighting.h
            tests/extract_skylighting_lifecycle.cmake
        VERBATIM
    )
    add_controller_test(
        skylighting_lifecycle_test
        SkylightingLifecycle
        tests/skylighting_lifecycle_test.cpp
    )
    add_controller_test(skylighting_receiver_cull_test SkylightingReceiverCulling tests/skylighting_receiver_cull_test.cpp)
    target_sources(
        skylighting_lifecycle_test
        PRIVATE ${_skylighting_lifecycle_headers}
    )
    target_include_directories(
        skylighting_lifecycle_test
        PRIVATE "${_skylighting_lifecycle_test_dir}"
    )

    add_executable(
        api_upscaling_contract_test
        EXCLUDE_FROM_ALL
        tests/api_upscaling_contract_test.cpp
        src/Api/UpscalingContract.cpp
    )
    target_compile_features(api_upscaling_contract_test PRIVATE cxx_std_23)
    target_include_directories(
        api_upscaling_contract_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/src"
    )
    add_test(NAME ApiUpscalingContract COMMAND api_upscaling_contract_test)
    set_tests_properties(
        ApiUpscalingContract
        PROPERTIES LABELS "ControllerTests"
    )

    add_executable(
        api_upscaling_service_policy_test
        EXCLUDE_FROM_ALL
        tests/api_upscaling_service_policy_test.cpp
        src/Api/UpscalingServicePolicy.cpp
    )
    target_compile_features(
        api_upscaling_service_policy_test
        PRIVATE cxx_std_23
    )
    target_include_directories(
        api_upscaling_service_policy_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/src"
    )
    add_test(
        NAME ApiUpscalingServicePolicy
        COMMAND api_upscaling_service_policy_test
    )
    set_tests_properties(
        ApiUpscalingServicePolicy
        PROPERTIES LABELS "ControllerTests"
    )

    add_executable(
        api_shader_service_policy_test
        EXCLUDE_FROM_ALL
        tests/api_shader_service_policy_test.cpp
        src/Api/ShaderServicePolicy.cpp
    )
    target_compile_features(api_shader_service_policy_test PRIVATE cxx_std_23)
    target_include_directories(
        api_shader_service_policy_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/src"
    )
    add_test(NAME ApiShaderServicePolicy COMMAND api_shader_service_policy_test)
    set_tests_properties(
        ApiShaderServicePolicy
        PROPERTIES LABELS "ControllerTests"
    )

    add_executable(
        api_shader_compatibility_registry_test
        EXCLUDE_FROM_ALL
        tests/api_shader_compatibility_registry_test.cpp
        src/Api/ShaderCompatibilityRegistry.cpp
        src/Utils/CryptoHash.cpp
    )
    target_compile_features(
        api_shader_compatibility_registry_test
        PRIVATE cxx_std_23
    )
    target_include_directories(
        api_shader_compatibility_registry_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/src"
    )
    target_link_libraries(
        api_shader_compatibility_registry_test
        PRIVATE bcrypt.lib
    )
    add_test(
        NAME ApiShaderCompatibilityRegistry
        COMMAND api_shader_compatibility_registry_test
    )
    set_tests_properties(
        ApiShaderCompatibilityRegistry
        PROPERTIES LABELS "ControllerTests"
    )

    add_executable(
        shader_cache_pack_test
        EXCLUDE_FROM_ALL
        tests/shader_cache_pack_test.cpp
        src/Utils/ShaderCachePack.cpp
        src/Utils/CryptoHash.cpp
    )
    target_compile_features(shader_cache_pack_test PRIVATE cxx_std_23)
    target_compile_definitions(
        shader_cache_pack_test
        PRIVATE CSX_SHADER_CACHE_PACK_TESTING
    )
    target_include_directories(
        shader_cache_pack_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/src"
    )
    foreach(
        CACHE_TEST_TARGET
        api_shader_compatibility_registry_test
        shader_cache_pack_test
        shader_source_provenance_test
        shader_compile_identity_test
    )
        if(MSVC)
            target_compile_options(${CACHE_TEST_TARGET} PRIVATE /UNDEBUG)
        else()
            target_compile_options(${CACHE_TEST_TARGET} PRIVATE -UNDEBUG)
        endif()
    endforeach()
    target_link_libraries(
        shader_cache_pack_test
        PRIVATE bcrypt.lib nlohmann_json::nlohmann_json
    )
    add_test(NAME ShaderCachePack COMMAND shader_cache_pack_test)
    set_tests_properties(ShaderCachePack PROPERTIES LABELS "ControllerTests")

    add_test(
        NAME ShaderCachePackBuilder
        COMMAND
            "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/shader_cache_pack_builder_test.py"
            "$<TARGET_FILE:shader_cache_pack_test>"
    )
    set_tests_properties(
        ShaderCachePackBuilder
        PROPERTIES LABELS "ControllerTests"
    )

    add_test(
        NAME ShaderCacheDepthVariants
        COMMAND
            "${Python3_EXECUTABLE}"
            "${PROJECT_SOURCE_DIR}/tests/shader_cache_depth_variants_test.py"
            "$<TARGET_FILE:shader_cache_pack_test>"
    )
    set_tests_properties(
        ShaderCacheDepthVariants
        PROPERTIES LABELS "ControllerTests"
    )

    add_executable(
        api_weather_service_policy_test
        EXCLUDE_FROM_ALL
        tests/api_weather_service_policy_test.cpp
        src/Api/WeatherServicePolicy.cpp
    )
    target_compile_features(api_weather_service_policy_test PRIVATE cxx_std_23)
    target_include_directories(
        api_weather_service_policy_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/src"
    )
    add_test(
        NAME ApiWeatherServicePolicy
        COMMAND api_weather_service_policy_test
    )
    set_tests_properties(
        ApiWeatherServicePolicy
        PROPERTIES LABELS "ControllerTests"
    )

    add_controller_test(api_performance_contract_test ApiPerformanceContract tests/api_performance_contract_test.cpp)
    target_include_directories(
        api_performance_contract_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include"
    )
    target_link_libraries(
        api_performance_contract_test
        PRIVATE nlohmann_json::nlohmann_json
    )

    add_executable(
        api_profiler_contract_test
        EXCLUDE_FROM_ALL
        tests/api_profiler_contract_test.cpp
    )
    target_compile_features(api_profiler_contract_test PRIVATE cxx_std_23)
    target_include_directories(
        api_profiler_contract_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include"
    )
    add_test(NAME ApiProfilerContract COMMAND api_profiler_contract_test)
    set_tests_properties(
        ApiProfilerContract
        PROPERTIES LABELS "ControllerTests"
    )

    add_controller_test(
        vr_frame_timing_test
        VRFrameTiming
        tests/vr_frame_timing_test.cpp
    )
    add_controller_test(opencomposite_timing_test OpenCompositeTiming tests/opencomposite_timing_test.cpp)
    target_sources(
        opencomposite_timing_test
        PRIVATE src/Utils/OpenCompositeGpuQueries.cpp
    )
    target_compile_definitions(
        opencomposite_timing_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )
    target_link_libraries(
        opencomposite_timing_test
        PRIVATE d3d11.lib runtimeobject.lib spdlog::spdlog
    )
    set(_vr_live_timing_dir "${CMAKE_CURRENT_BINARY_DIR}/vr_live_timing_test")
    set(_vr_live_timing_header
        "${_vr_live_timing_dir}/vr_live_timing_under_test.h"
    )
    add_custom_command(
        OUTPUT "${_vr_live_timing_header}"
        BYPRODUCTS
            "${_vr_live_timing_dir}/vr_live_sampler_under_test.h"
            "${_vr_live_timing_dir}/vr_live_constants.h"
            "${_vr_live_timing_dir}/vr_live_cache.h"
            "${_vr_live_timing_dir}/vr_live_capture.h"
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_vr_live_timing_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_vr_live_timing.cmake"
        DEPENDS
            src/Menu/ProfilingRenderer.cpp
            src/Menu/ProfilingRenderer.h
            tests/extract_vr_live_timing.cmake
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(vr_live_timing_test VRLiveTiming tests/vr_live_timing_test.cpp)
    foreach(
        _target
        IN
        ITEMS
            vr_live_timing_test
            performance_tuning_measurement_test
            performance_tuning_measurement_devbench_test
    )
        target_sources(${_target} PRIVATE "${_vr_live_timing_header}")
        target_include_directories(
            ${_target}
            PRIVATE
                "${_vr_live_timing_dir}"
                "${PROJECT_SOURCE_DIR}/tests"
                "${PROJECT_SOURCE_DIR}/extern/CommonLibSSE-NG/extern/openvr/headers"
        )
        target_compile_definitions(${_target} PRIVATE ENABLE_SKYRIM_VR)
    endforeach()
    add_controller_test(
        profiler_timing_test
        ProfilerTiming
        tests/profiler_timing_test.cpp
    )
    target_sources(
        profiler_timing_test
        PRIVATE src/Profiler.cpp src/RenderTargetStats.cpp
    )
    target_compile_definitions(
        profiler_timing_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )
    target_link_libraries(
        profiler_timing_test
        PRIVATE d3d11.lib runtimeobject.lib spdlog::spdlog
    )

    set(_profiling_ui_dir
        "${CMAKE_CURRENT_BINARY_DIR}/feature_profiling_ui_test"
    )
    set(_profiling_ui_sources
        "${_profiling_ui_dir}/feature_profiling_under_test.h"
    )
    foreach(
        _part
        IN
        ITEMS
            constants
            validity
            helpers
            columns
            views
            controls
            counter
            normalize
            summary
            header
    )
        list(
            APPEND _profiling_ui_sources
            "${_profiling_ui_dir}/profiling_${_part}.h"
        )
    endforeach()
    add_custom_command(
        OUTPUT ${_profiling_ui_sources}
        COMMAND
            "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
            "-DOUTPUT_DIRECTORY=${_profiling_ui_dir}" -P
            "${PROJECT_SOURCE_DIR}/tests/extract_feature_profiling.cmake"
        DEPENDS
            src/Menu/ProfilingRenderer.cpp
            tests/extract_feature_profiling.cmake
            src/Menu/PerformanceTuningRenderer.cpp
            tests/extract_source_region.cmake
        VERBATIM
    )
    add_controller_test(feature_profiling_ui_test FeatureProfilingUI tests/feature_profiling_ui_test.cpp)
    target_sources(feature_profiling_ui_test PRIVATE ${_profiling_ui_sources})
    target_include_directories(
        feature_profiling_ui_test
        PRIVATE "${_profiling_ui_dir}"
    )
    target_link_libraries(feature_profiling_ui_test PRIVATE imgui::imgui)
    target_compile_definitions(
        feature_profiling_ui_test
        PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    )
    set_tests_properties(FeatureProfilingUI PROPERTIES TIMEOUT 30)

    include(tests/profiler_capture.cmake)
    include(tests/neural_gpu_timing.cmake)

    add_controller_test(
        ab_test_aggregator_test
        ABTestAggregator
        tests/ab_test_aggregator_test.cpp
    )
    target_sources(
        ab_test_aggregator_test
        PRIVATE src/Features/PerformanceOverlay/ABTesting/ABTestAggregator.cpp
    )

    add_controller_test(
        ab_comparison_test
        ABComparison
        tests/ab_comparison_test.cpp
    )
    target_sources(
        ab_comparison_test
        PRIVATE src/Features/PerformanceOverlay/ABTesting/ABComparison.cpp
    )
    target_compile_definitions(ab_comparison_test PRIVATE AB_COMPARISON_TEST)

    add_executable(
        api_editor_contract_test
        EXCLUDE_FROM_ALL
        tests/api_editor_contract_test.cpp
    )
    target_compile_features(api_editor_contract_test PRIVATE cxx_std_23)
    target_include_directories(
        api_editor_contract_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include"
    )
    add_test(NAME ApiEditorContract COMMAND api_editor_contract_test)
    set_tests_properties(ApiEditorContract PROPERTIES LABELS "ControllerTests")

    add_executable(
        api_feature_contract_test
        EXCLUDE_FROM_ALL
        tests/api_feature_contract_test.cpp
    )
    target_compile_features(api_feature_contract_test PRIVATE cxx_std_23)
    target_include_directories(
        api_feature_contract_test
        PRIVATE "${PROJECT_SOURCE_DIR}/include"
    )
    add_test(NAME ApiFeatureContract COMMAND api_feature_contract_test)
    set_tests_properties(ApiFeatureContract PROPERTIES LABELS "ControllerTests")

    include(NeuralRenderingTests)
    include(TextureStreamingTests)
    add_controller_test(devbench_viewport_off_test DevBenchViewportOff tests/devbench_viewport_off_test.cpp)

    # Derive the aggregate from this block so new test executables cannot be omitted.
    get_property(_controller_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    list(REMOVE_ITEM _controller_targets ${_targets_before_controller_tests})
    # Platform workaround tests are declared before the optional controller group.
    if(TARGET nvidia_binding_workaround_test)
        list(APPEND _controller_targets nvidia_binding_workaround_test)
    endif()
    add_custom_target(controller_tests)
    foreach(_target IN LISTS _controller_targets)
        get_target_property(_type ${_target} TYPE)
        if(_type STREQUAL "EXECUTABLE")
            add_dependencies(controller_tests ${_target})
        endif()
    endforeach()

    # Tests own their scratch files; inherited user temp paths may be inaccessible.
    set(_controller_temp "${CMAKE_BINARY_DIR}/test-temp")
    file(MAKE_DIRECTORY "${_controller_temp}")
    get_property(_controller_tests DIRECTORY PROPERTY TESTS)
    set_tests_properties(
        ${_controller_tests}
        PROPERTIES
            ENVIRONMENT_MODIFICATION
                "TEMP=set:${_controller_temp};TMP=set:${_controller_temp};TMPDIR=set:${_controller_temp}"
    )
endif()

message("*************************************************************")
message("Community Shaders Expanded configuration complete")
message("To prepare a ZIP package of AIO, Core, or Features")
message("  Build cmake targets:")
message("    - Package-Core: Core package")
message("    - Package-AIO-Manual: AIO package (manual)")
message("    - Package-<Feature>: Individual feature packages")
message("  To refresh the isolated AIO staging directory:")
message("    cmake --install ./build/<preset> --config <Debug|Release>")
message("  Deploy with an auto-deployment preset or copy build/<preset>/aio.")
if(BUILD_SHADER_TESTS)
    message("To run shader tests manually:")
    message(
        "  cmake --build build/<preset> --config <Debug|Release> --target run_shader_tests"
    )
endif()
message("Try switching to build preset 'Dev' for faster iteration time")
message("*************************************************************")
