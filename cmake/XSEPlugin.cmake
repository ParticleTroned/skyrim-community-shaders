add_compile_definitions(SKYRIM)
set(CommonLibPath "extern/CommonLibSSE-NG")
set(CommonLibName "CommonLibSSE")

add_library("${PROJECT_NAME}" SHARED)

target_compile_features(
	"${PROJECT_NAME}"
	PRIVATE
	cxx_std_23
)

# CSX does not use C++20 modules.  Leaving CMake's automatic module scan
# enabled makes parallel MSVC compilations race on the same fallback .d.json
# dependency file for some translation-unit batches.
set_property(TARGET "${PROJECT_NAME}" PROPERTY CXX_SCAN_FOR_MODULES OFF)

set_property(GLOBAL PROPERTY USE_FOLDERS ON)

include(AddCXXFiles)
add_cxx_files("${PROJECT_NAME}")

# Keep AVX2 and link-time code generation out of baseline CPU dispatch.
set_source_files_properties(
	"${PROJECT_SOURCE_DIR}/src/Utils/PointerSearchAvx2.cpp"
	PROPERTIES
		SKIP_PRECOMPILE_HEADERS ON
		SKIP_UNITY_BUILD_INCLUSION ON
		COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:MSVC>:/arch:AVX2;/GL->"
)

configure_file(
	${CMAKE_CURRENT_SOURCE_DIR}/cmake/Plugin.h.in
	${CMAKE_CURRENT_BINARY_DIR}/cmake/Plugin.h
	@ONLY
)

configure_file(
	${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.rc.in
	${CMAKE_CURRENT_BINARY_DIR}/cmake/version.rc
	@ONLY
)

target_sources(
	"${PROJECT_NAME}"
	PRIVATE
	${CMAKE_CURRENT_BINARY_DIR}/cmake/Plugin.h
	${CMAKE_CURRENT_BINARY_DIR}/cmake/version.rc
)

target_precompile_headers(
	"${PROJECT_NAME}"
	PRIVATE
	include/PCH.h
)

set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_DEBUG OFF)

set(Boost_USE_STATIC_LIBS ON)
set(Boost_USE_STATIC_RUNTIME ON)

set(BUILD_TESTS OFF)

# Define _WINDOWS for all Windows builds (required by FidelityFX API loader)
if(WIN32)
	add_compile_definitions(_WINDOWS)
endif()

if(CMAKE_GENERATOR MATCHES "Visual Studio")
	add_compile_definitions(_UNICODE)

	target_compile_definitions(${PROJECT_NAME} PRIVATE "$<$<CONFIG:DEBUG>:DEBUG>")

	set(SC_DEBUG_OPTS "/fp:strict;/ZI;/Od;/Gy")
	set(SC_RELEASE_OPTS "/Zi;/fp:fast;/GL;/Gy-;/Gm-;/Gw;/sdl-;/GS-;/guard:cf-;/O2;/Ob2;/Oi;/Ot;/Oy;/fp:except-")

	target_compile_options(
		"${PROJECT_NAME}"
		PRIVATE
		/MP
		/W4
		/WX
		/permissive-
		/Zc:alignedNew
		/Zc:auto
		/Zc:__cplusplus
		/Zc:externC
		/Zc:externConstexpr
		/Zc:forScope
		/Zc:hiddenFriend
		/Zc:implicitNoexcept
		/Zc:lambda
		/Zc:noexceptTypes
		/Zc:preprocessor
		/Zc:referenceBinding
		/Zc:rvalueCast
		/Zc:sizedDealloc
		/Zc:strictStrings
		/Zc:ternary
		/Zc:threadSafeInit
		/Zc:trigraphs
		/Zc:wchar_t
		/wd4200 # nonstandard extension used : zero-sized array in struct/union
	)

	target_compile_options(${PROJECT_NAME} PUBLIC "$<$<CONFIG:DEBUG>:${SC_DEBUG_OPTS}>")
	target_compile_options(${PROJECT_NAME} PUBLIC "$<$<CONFIG:RELEASE>:${SC_RELEASE_OPTS}>")

	target_link_options(
		${PROJECT_NAME}
		PRIVATE
		/WX
		"$<$<CONFIG:DEBUG>:/INCREMENTAL;/OPT:NOREF;/OPT:NOICF>"
		"$<$<CONFIG:RELEASE>:/LTCG;/INCREMENTAL:NO;/OPT:REF;/OPT:ICF;/DEBUG:FULL>"
	)
endif()

if(MSVC)
	# Debug information can push large translation units past MSVC's default COFF section limit.
	target_compile_options(
		"${PROJECT_NAME}"
		PRIVATE
		"$<$<AND:$<CONFIG:DEBUG>,$<COMPILE_LANGUAGE:CXX>>:/bigobj>"
	)
endif()

# CSX installs several runtime guards generated with Xbyak and calls the
# corresponding CommonLib trampoline overloads. CommonLib keeps that API
# optional, so make the requirement explicit for clean configurations.
set(SKSE_SUPPORT_XBYAK ON CACHE BOOL "Enable CommonLib trampoline support for Xbyak." FORCE)

# Upstream bundles omit the pinned fork's runtime and initialization fixes.
set(COMMONLIB_BUILD_FROM_SOURCE ON)

# CommonLib's runtime selection fixes layouts for the library and every consumer.
set(ENABLE_SKYRIM_SE OFF CACHE INTERNAL "Skyrim VR only" FORCE)
set(ENABLE_SKYRIM_AE OFF CACHE INTERNAL "Skyrim VR only" FORCE)
set(ENABLE_SKYRIM_VR ON CACHE INTERNAL "Skyrim VR only" FORCE)

# CommonLib's policy baseline predates CMP0135. Fresh extraction times let archive updates trigger rebuilds.
block()
	set(CMAKE_POLICY_DEFAULT_CMP0135 NEW)
	add_subdirectory(${CommonLibPath} ${CommonLibName} EXCLUDE_FROM_ALL)
endblock()

find_package(spdlog CONFIG REQUIRED)

target_include_directories(
	${PROJECT_NAME}
	PUBLIC
	${CMAKE_CURRENT_SOURCE_DIR}/include
	PRIVATE
	${CMAKE_CURRENT_BINARY_DIR}/cmake
	${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(
	${PROJECT_NAME}
	PUBLIC
	CommonLibSSE::CommonLibSSE
)
