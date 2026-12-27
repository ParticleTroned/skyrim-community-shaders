# Only for token inventories. Extract ordered sections from their own unit.
function(read_upscaling_sources output)
    set(root "${PROJECT_ROOT}/src/Features/Upscaling")
    set(units
        "${root}.cpp"
        "${root}/FoveatedResources.cpp"
        "${root}/FoveatedVendorDispatch.cpp"
        "${root}/Foveation/Calibration.cpp"
        "${root}/Foveation/MaskVisualization.cpp"
        "${root}/Foveation/SettingsUI.cpp"
        "${root}/FoveationHost.cpp"
        "${root}/NeuralRendering/HostConfiguration.cpp"
        "${root}/NeuralRendering/HostPasses.cpp"
        "${root}/NeuralRendering/HostRouting.cpp"
        "${root}/NeuralRendering/HostSettingsUI.cpp"
        "${root}/PeripheryTAA.cpp"
        "${root}/ResourceChecks.cpp"
        "${root}/SettingsSerialization.cpp"
        "${root}/SettingsUI.cpp"
        "${root}/VRCompositor.cpp"
        "${root}/VRLoadPresentationProbe.cpp"
        "${root}/VRMenuPresentation.cpp"
        "${root}/VRMenuTrace.cpp"
        "${root}/VRPresentation.cpp"
        "${root}/VRPresentationProof.cpp"
        "${root}/VRRenderScaleContractChecks.cpp"
        "${root}/VRRenderScalePolicy.cpp"
        "${root}/VRRenderScaleRecovery.cpp"
        "${root}/VRRenderScaleRelatch.cpp"
        "${root}/VRRenderScaleResources.cpp"
        "${root}/VRRenderScaleTelemetry.cpp"
        "${root}/VRRenderScaleTransitions.cpp"
        "${root}/VRStabilizer.cpp"
        "${root}/VRLoadingState.cpp"
        "${root}/VRSubmit.cpp"
        "${root}/VRSubmitInputs.cpp"
        "${root}/VRSubmitSource.cpp"
        "${root}/VRVendorLifecycle.cpp"
        "${root}/VRVendorResources.cpp"
    )
    set(contents "")
    foreach(unit IN LISTS units)
        file(READ "${unit}" source)
        string(APPEND contents "${source}\n")
    endforeach()
    set(${output} "${contents}" PARENT_SCOPE)
endfunction()
