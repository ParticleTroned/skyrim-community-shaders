set(_upscaling_contract_headers
    Features/Upscaling/VRRelatchTypes.h
    Features/Upscaling/VRRenderScaleTypes.h
    Features/Upscaling/VRRenderScaleResourceTypes.h
    Features/Upscaling/VRRenderScaleProfiles.h
    Features/Upscaling/VRRenderScaleTransitionTypes.h
    Features/Upscaling/VRRenderScalePreparationTypes.h
    Features/Upscaling/VRPresentationTypes.h
    Features/Upscaling/VRSubmitSourceTypes.h
    Features/Upscaling/VRSubmitPresentationTypes.h
    Features/Upscaling/VendorDispatchInputs.h
    Features/Upscaling/VRRenderScaleContractChecks.h
    Features/Upscaling/Detail/ProviderSelection.h
    Features/Upscaling/Detail/VRPreparation.h
    Utils/ShaderCompileTiming.h
)
if(WIN32)
    list(APPEND _upscaling_contract_headers
        Features/Upscaling/VRRenderScaleResourceOwners.h
    )
endif()

foreach(_variant IN ITEMS production devbench)
    set(_target upscaling_contracts_${_variant}_test)
    add_controller_test(
        ${_target} UpscalingContracts_${_variant}
        tests/upscaling_contracts_test.cpp
    )
    target_sources(${_target} PRIVATE
        src/Features/Upscaling/VRRenderScaleContractChecks.cpp
    )
    set_target_properties(${_target} PROPERTIES
        DISABLE_PRECOMPILE_HEADERS ON UNITY_BUILD OFF
    )
    foreach(_header IN LISTS _upscaling_contract_headers)
        get_filename_component(_name "${_header}" NAME_WE)
        # MSBuild keys module dependencies by basename, including the linked contract implementation.
        set(_source
            "${CMAKE_CURRENT_BINARY_DIR}/upscaling_contracts/${_variant}/${_name}HeaderTest.cpp"
        )
        file(GENERATE OUTPUT "${_source}" CONTENT "#include \"${_header}\"\n")
        target_sources(${_target} PRIVATE "${_source}")
    endforeach()
    if(_variant STREQUAL "devbench")
        target_compile_definitions(${_target} PRIVATE DEVBENCH_BRIDGE_ENABLED=1)
    endif()
    if(WIN32)
        target_compile_definitions(${_target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_link_libraries(${_target} PRIVATE windowsapp.lib)
    endif()
endforeach()
