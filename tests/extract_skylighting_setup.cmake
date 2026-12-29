include("${CMAKE_CURRENT_LIST_DIR}/extract_source_region.cmake")
file(READ "${PROJECT_ROOT}/src/Features/Skylighting.cpp" source)
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
extract_between("${source}"
    "template <bool detailed>\nRE::BSShaderProperty::RenderPassArray* Skylighting::BSLightingShaderProperty_GetPrecipitationOcclusionMapRenderPassesImpl::thunk("
    "void Skylighting::SetViewFrustumVR::thunk("
    "skylighting_setup_property_under_test.h")
file(READ "${PROJECT_ROOT}/src/Diagnostics/SkylightingSetupDetailRuntime.cpp" source)
extract_between("${source}" "\tvoid RunMaskSetup(" "\n}\n"
    "skylighting_setup_runtime_under_test.h")
