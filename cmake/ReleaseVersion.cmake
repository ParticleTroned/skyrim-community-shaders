function(csx_resolve_release_version value core_version out_version out_label)
    if(
        NOT
            "${value}"
            MATCHES
            [[^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$]]
    )
        message(
            FATAL_ERROR
            "CSX_RELEASE_VERSION must be a canonical major.minor.patch version."
        )
    endif()
    set(_major "${CMAKE_MATCH_1}")
    set(_minor "${CMAKE_MATCH_2}")
    set(_patch "${CMAKE_MATCH_3}")
    if(_major GREATER 65535 OR _minor GREATER 65535 OR _patch GREATER 65535)
        message(
            FATAL_ERROR
            "CSX_RELEASE_VERSION exceeds the Windows resource version range."
        )
    endif()
    if(NOT "${core_version}" MATCHES "^${_major}\\.${_minor}-(SE|VR)$")
        message(
            FATAL_ERROR
            "Release version and core compatibility version must share a major/minor line."
        )
    endif()
    set("${out_version}" "${value}" PARENT_SCOPE)
    set("${out_label}" "${value}-${CMAKE_MATCH_1}" PARENT_SCOPE)
endfunction()

# Resolve checked-in local versions without retaining a stale patch in CMakeCache.
function(csx_resolve_local_version manifest_path core_version out_version)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${manifest_path}")
    file(READ "${manifest_path}" _manifest)
    string(JSON _type TYPE "${_manifest}")
    if(NOT _type STREQUAL "OBJECT")
        message(FATAL_ERROR "Local build versions must be a JSON object.")
    endif()
    string(JSON _version ERROR_VARIABLE _error GET "${_manifest}" "${core_version}")
    if(_error)
        # Unlisted compatibility lines retain the established zero-patch default.
        string(REGEX REPLACE "-(SE|VR)$" ".0" _version "${core_version}")
    else()
        string(JSON _type TYPE "${_manifest}" "${core_version}")
        if(NOT _type STREQUAL "STRING")
            message(FATAL_ERROR "Local build versions must be strings.")
        endif()
    endif()
    csx_resolve_release_version("${_version}" "${core_version}" _version _label)
    set("${out_version}" "${_version}" PARENT_SCOPE)
endfunction()
