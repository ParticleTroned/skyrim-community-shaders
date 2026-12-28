set(CSX_FFX_SHORT_ROOT "" CACHE PATH "Optional short local directory for FidelityFX junctions")

function(csx_ffx_paths source_out binary_out sdk binary)
    if(CMAKE_HOST_WIN32)
        # The DX11 rules also use sibling DX12 passes via unnormalized ../dx12 paths.
        set(dx11 "${sdk}/src/backends/dx11")
        file(GLOB passes RELATIVE "${dx11}"
            "${dx11}/shaders/*/*.hlsl" "${dx11}/../dx12/shaders/*/*.hlsl"
        )
        if(NOT passes)
            message(FATAL_ERROR "No FidelityFX shader passes found under '${sdk}/src/backends'.")
        endif()

        # The longest input path and the longest generated filename can differ.
        set(input_suffix 0)
        set(header_suffix 0)
        string(REPEAT 0 32 digest)
        foreach(pass IN LISTS passes)
            string(LENGTH "/src/backends/dx11/${pass}" input)
            cmake_path(GET pass STEM LAST_ONLY name)
            string(LENGTH "/src/backends/shaders/dx11/${name}_wave64_16bit_${digest}.h" header)
            if(input GREATER input_suffix)
                set(input_suffix ${input})
            endif()
            if(header GREATER header_suffix)
                set(header_suffix ${header})
            endif()
        endforeach()

        file(MAKE_DIRECTORY "${binary}")
        csx_ffx_path(sdk "${sdk}" ${input_suffix})
        csx_ffx_path(binary "${binary}" ${header_suffix})
    endif()
    set(${source_out} "${sdk}" PARENT_SCOPE)
    set(${binary_out} "${binary}" PARENT_SCOPE)
endfunction()

# FidelityFX_SC uses legacy Windows file APIs for shader inputs and generated
# hash-named headers. Keep the terminating NUL inside the 260-character limit.
function(csx_ffx_path output directory suffix_length)
    string(LENGTH "${directory}" length)
    math(EXPR limit "259 - ${suffix_length}")
    if(length LESS_EQUAL limit)
        set(${output} "${directory}" PARENT_SCOPE)
        return()
    endif()

    # Junctions keep the SDK and its intermediates in their original trees.
    string(SHA256 key "${directory}")
    string(SUBSTRING "${key}" 0 20 key)
    if(CSX_FFX_SHORT_ROOT)
        set(root "${CSX_FFX_SHORT_ROOT}")
    else()
        set(root "${CMAKE_SOURCE_DIR}/build/.ffx")
        string(LENGTH "${root}/${key}" alias_length)
        if(alias_length GREATER limit AND DEFINED ENV{LOCALAPPDATA})
            file(TO_CMAKE_PATH "$ENV{LOCALAPPDATA}/CSX/ffx" root)
        endif()
    endif()
    cmake_path(IS_ABSOLUTE root absolute)
    set(alias "${root}/${key}")
    string(LENGTH "${alias}" alias_length)
    if(NOT absolute OR alias_length GREATER limit)
        message(FATAL_ERROR
            "FidelityFX cannot use '${alias}' (limit ${limit} characters). "
            "Set CSX_FFX_SHORT_ROOT to a short absolute local directory."
        )
    endif()

    if(NOT IS_SYMLINK "${alias}" AND NOT EXISTS "${alias}")
        find_program(CSX_PWSH NAMES pwsh REQUIRED)
        file(MAKE_DIRECTORY "${root}")
        execute_process(
            COMMAND "${CSX_PWSH}" -NoProfile -NonInteractive -File
                "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/FidelityFX-Junction.ps1"
                "${alias}" "${directory}"
            COMMAND_ERROR_IS_FATAL ANY
        )
    endif()

    # Validate both new and reused links before the SDK can write through them.
    set(target "")
    if(IS_SYMLINK "${alias}")
        file(READ_SYMLINK "${alias}" target)
        cmake_path(CONVERT "${target}" TO_CMAKE_PATH_LIST target NORMALIZE)
    endif()
    if(NOT target STREQUAL directory OR NOT IS_DIRECTORY "${alias}")
        message(FATAL_ERROR
            "FidelityFX requires '${alias}' to point to '${directory}'. "
            "Select another CSX_FFX_SHORT_ROOT."
        )
    endif()
    message(STATUS "FidelityFX path: ${alias} -> ${directory}")
    set(${output} "${alias}" PARENT_SCOPE)
endfunction()
