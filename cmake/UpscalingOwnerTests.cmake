set(_submit_owner_test_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/vr-submit-owners")
set(_submit_owner_headers
    "${_submit_owner_test_dir}/vr_submit_source_owner.h"
    "${_submit_owner_test_dir}/vr_paired_submit_owner.h"
    "${_submit_owner_test_dir}/vr_submit_source_region.h"
    "${_submit_owner_test_dir}/vr_submit_source_lifetime.h"
    "${_submit_owner_test_dir}/vr_submit_source_capture.h"
    "${_submit_owner_test_dir}/vr_paired_submit_publication.h"
    "${_submit_owner_test_dir}/vr_paired_submit_lifetime.h"
)
add_custom_command(
    OUTPUT ${_submit_owner_headers}
    COMMAND
        "${CMAKE_COMMAND}" "-DPROJECT_ROOT=${PROJECT_SOURCE_DIR}"
        "-DOUTPUT_DIRECTORY=${_submit_owner_test_dir}" -P
        "${PROJECT_SOURCE_DIR}/tests/extract_vr_submit_owners.cmake"
    DEPENDS
        src/Features/Upscaling.h
        src/Features/Upscaling/VRSubmitSource.cpp
        src/Features/Upscaling/VRSubmit.cpp
        tests/extract_vr_submit_owners.cmake
        tests/extract_source_region.cmake
    VERBATIM
)

set(_startup_submit_headers
    "${_submit_owner_test_dir}/vr_startup_submit_types.h"
    "${_submit_owner_test_dir}/vr_startup_submit_helpers.h"
    "${_submit_owner_test_dir}/vr_startup_submit_methods.h"
    "${_submit_owner_test_dir}/vr_startup_input_sanitation.h"
)
# The extractor resolves each definition in the split host units and rejects duplicates.
file(GLOB _startup_submit_host_units CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/src/Features/Upscaling/*.cpp"
)
add_custom_command(
    OUTPUT ${_startup_submit_headers}
    COMMAND
        "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/extract_vr_startup_submit.py"
        --project-root "${PROJECT_SOURCE_DIR}"
        --output-directory "${_submit_owner_test_dir}"
    DEPENDS
        ${_startup_submit_host_units}
        src/Features/Upscaling.cpp
        src/Features/Upscaling.h
        src/Features/Upscaling/Detail/VRProof.h
        tests/extract_vr_startup_submit.py
        tests/skylighting_settings_test.py
    VERBATIM
)

add_custom_target(vr_submit_owner_test_headers
    DEPENDS ${_submit_owner_headers} ${_startup_submit_headers}
)

foreach(_owner_bridge IN ITEMS off on)
    add_controller_test(
        vr_submit_owners_${_owner_bridge}_test VRSubmitOwners_${_owner_bridge}
        tests/vr_submit_owners_test.cpp
    )
    add_controller_test(
        vr_startup_submit_${_owner_bridge}_test VRStartupSubmit_${_owner_bridge}
        tests/vr_startup_submit_test.cpp
    )
    target_sources(vr_startup_submit_${_owner_bridge}_test PRIVATE
        src/Features/Upscaling/VRLoadingState.cpp
    )
    set_tests_properties(VRSubmitOwners_${_owner_bridge} VRStartupSubmit_${_owner_bridge}
        PROPERTIES TIMEOUT 20
    )
    foreach(_owner_target IN ITEMS vr_submit_owners_${_owner_bridge}_test vr_startup_submit_${_owner_bridge}_test)
        add_dependencies(${_owner_target} vr_submit_owner_test_headers)
        target_include_directories(${_owner_target} PRIVATE "${_submit_owner_test_dir}")
        if(_owner_bridge STREQUAL "on")
            target_compile_definitions(${_owner_target} PRIVATE DEVBENCH_BRIDGE_ENABLED)
        endif()
    endforeach()
endforeach()
