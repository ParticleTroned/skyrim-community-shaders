include("${PROJECT_ROOT}/tests/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Features/GrassCollision.cpp" _source)
extract_between("${_source}" "void GrassCollision::QueueCollisions()"
    "\nvoid GrassCollision::QueueBasicActor(" grass_candidates_queue.h)
extract_between("${_source}" "static constexpr uint MAX_BOUNDING_BOXES"
    "static constexpr auto kEnabledTooltip" grass_candidates_constants.h)
file(READ "${PROJECT_ROOT}/src/Features/GrassCollision.h" _header)
extract_between("${_header}" "\tstatic constexpr uint32_t kFieldSize"
    "\tRE::NiPoint3 queuedCamera" grass_candidates_storage.h)
extract_between("${_header}" "\tstruct alignas(16) BoundingBoxPacked"
    "\tstruct alignas(16) PerFrame" grass_candidates_payload.h)
file(READ "${PROJECT_ROOT}/extern/CommonLibSSE-NG/include/RE/N/NiSmartPointer.h" _pointer)
extract_between("${_pointer}" "template <class T>\n\tclass NiPointer"
    "\n\t//static_assert" grass_candidates_pointer.h)
file(READ "${PROJECT_ROOT}/extern/CommonLibSSE-NG/include/SKSE/Impl/PCH.h" _scope)
extract_between("${_scope}" "template <class EF>"
    "\n\t\t//" grass_candidates_scope.h)
