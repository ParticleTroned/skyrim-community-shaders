if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()
file(READ "${PROJECT_ROOT}/src/Features/Upscaling/ResourceChecks.cpp" _source)
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
include("${CMAKE_CURRENT_LIST_DIR}/extract_source_region.cmake")
extract_between("${_source}" "void Upscaling::ServiceVRMenuShaders()"
    "bool UpscalingTextures::TextureSourceDescription::Capture("
    "vr_menu_shader_service_under_test.h")
