if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/extract_source_region.cmake")
file(READ "${PROJECT_ROOT}/src/Features/Upscaling/VRMenuTrace.cpp" trace)
file(READ "${PROJECT_ROOT}/src/Features/Upscaling/Detail/VRMenuTrace.h" header)
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
extract_between("${trace}"
    "bool AreVRMenuBridgeDrawScopesClosed() noexcept"
    "\n\tbool IsVRMenuBridgeHigherHookInstalled()"
    "vr_menu_trace_bridge_scope_under_test.h")
extract_between("${trace}"
    "void WriteVRMenuPresentationTrace("
    "\n\tVRMenuPresentationTraceAccumulatorContext* GetCurrent"
    "vr_menu_trace_writer_under_test.h")
extract_between("${trace}"
    "VRMenuDrawInterfaceTrace BeginVRMenuDrawInterfaceTraceImpl("
    "\n\tvoid EndVRMenuDrawInterfaceTraceImpl("
    "vr_menu_trace_begin_under_test.h")
extract_between("${trace}"
    "void EndVRMenuDrawInterfaceTraceImpl("
    "\n}\n"
    "vr_menu_trace_end_under_test.h")

# The forensic build deliberately changes the same compile-time gate as a
# dedicated developer capture, without adding a production runtime switch.
set(gate "inline constexpr bool kEnableVRMenuPresentationTraceDiagnostics = false;")
string(FIND "${header}" "${gate}" gate_position)
if(gate_position EQUAL -1)
    message(FATAL_ERROR "Menu trace forensic gate not found")
endif()
string(REPLACE "${gate}"
    "inline constexpr bool kEnableVRMenuPresentationTraceDiagnostics = true;"
    enabled_header "${header}")
file(WRITE "${OUTPUT_DIRECTORY}/vr_menu_trace_forensic_under_test.h" "${enabled_header}")
