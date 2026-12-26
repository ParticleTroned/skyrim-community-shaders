include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Features/Upscaling/NeuralRendering/HostRouting.cpp" source)
extract_between("${source}"
    "void Upscaling::UpdateNeuralCombatState()"
    "#ifdef DEVBENCH_BRIDGE_ENABLED\nUpscaling::VRRenderScaleStressSessionSnapshot"
    "neural_combat_pause_under_test.h")
