if(NOT DEFINED PROJECT_ROOT OR NOT DEFINED OUTPUT_DIRECTORY)
    message(FATAL_ERROR "PROJECT_ROOT and OUTPUT_DIRECTORY are required")
endif()
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Features/UnifiedWater/Flowmap.cpp" _flowmap)
file(READ "${PROJECT_ROOT}/src/Features/UnifiedWater.cpp" _water)
file(READ "${PROJECT_ROOT}/src/Hooks.cpp" _hooks)

function(extract_between source start end output)
    string(FIND "${source}" "${start}" _start)
    if(_start LESS 0)
        message(FATAL_ERROR "Cannot find ${start}")
    endif()
    string(SUBSTRING "${source}" ${_start} -1 _remaining)
    string(FIND "${_remaining}" "${end}" _end)
    if(_end LESS 0)
        message(FATAL_ERROR "Cannot find ${end}")
    endif()
    string(SUBSTRING "${_remaining}" 0 ${_end} _body)
    file(APPEND "${OUTPUT_DIRECTORY}/${output}" "${_body}\n")
endfunction()

file(WRITE "${OUTPUT_DIRECTORY}/unified_water_flowmap_under_test.h" "")
extract_between("${_flowmap}" "bool Flowmap::IsValid()" "bool Flowmap::GenerateFlowmap(" "unified_water_flowmap_under_test.h")
extract_between("${_water}" "void UnifiedWater::DataLoaded()" "RE::BSEventNotifyControl UnifiedWater::MenuOpenCloseEventHandler::ProcessEvent(" "unified_water_flowmap_under_test.h")
extract_between("${_water}" "void UnifiedWater::SetFlowmapTex() const" "void UnifiedWater::PostPostLoad()" "unified_water_flowmap_under_test.h")
extract_between("${_water}" "bool UnifiedWater::IsWaterDataReady() const" "bool UnifiedWater::IsExteriorWorldspaceActive() const" "unified_water_flowmap_under_test.h")

file(READ "${PROJECT_ROOT}/src/Utils/FileSystem.cpp" _filesystem)
file(WRITE "${OUTPUT_DIRECTORY}/flowmap_file_helpers_under_test.h" "namespace Util::FileHelpers {\n")
extract_between("${_filesystem}" "\t\t\tbool WriteTextFileDirect(" "\n\t\t}\n" "flowmap_file_helpers_under_test.h")
extract_between("${_filesystem}" "\t\tJsonFileReadResult ReadJsonFile(" "\t\tbool WriteTextFileAtomic(" "flowmap_file_helpers_under_test.h")
extract_between("${_filesystem}" "\t\tbool WriteTextFileAtomic(" "\t\tstd::string SanitizeFileName(" "flowmap_file_helpers_under_test.h")
file(APPEND "${OUTPUT_DIRECTORY}/flowmap_file_helpers_under_test.h" "}\n")

file(READ "${PROJECT_ROOT}/src/Utils/DdsResource.cpp" _dds)
file(WRITE "${OUTPUT_DIRECTORY}/flowmap_dds_loader_under_test.h" "namespace Util {\n")
extract_between("${_dds}" "\tHRESULT LoadDDSImageFromResource(" "\twinrt::com_ptr<ID3D11ShaderResourceView> CreateDDSTextureFromImage(" "flowmap_dds_loader_under_test.h")
file(APPEND "${OUTPUT_DIRECTORY}/flowmap_dds_loader_under_test.h" "}\n")
file(READ "${OUTPUT_DIRECTORY}/flowmap_dds_loader_under_test.h" _dds_loader)
string(REPLACE "DirectX::LoadFromDDSMemory(" "DecodeValidatedDDS(" _dds_loader "${_dds_loader}")
file(WRITE "${OUTPUT_DIRECTORY}/flowmap_dds_loader_under_test.h" "${_dds_loader}")

string(FIND "${_flowmap}" "bool Flowmap::GenerateFlowmap(" _generation_start)
if(_generation_start LESS 0)
    message(FATAL_ERROR "Cannot find flowmap generation")
endif()
string(SUBSTRING "${_flowmap}" ${_generation_start} -1 _generation)
file(WRITE "${OUTPUT_DIRECTORY}/flowmap_context_setup_under_test.h" "")
extract_between("${_generation}" "if (!dvc || !ctx)" "const auto tamriel" "flowmap_context_setup_under_test.h")
file(READ "${OUTPUT_DIRECTORY}/flowmap_context_setup_under_test.h" _context_setup)
string(REPLACE "globals::game::renderer" "renderer" _context_setup "${_context_setup}")
string(REPLACE "winrt::com_ptr" "Microsoft::WRL::ComPtr" _context_setup "${_context_setup}")
string(REPLACE "deferredCtx.put()" "deferredCtx.GetAddressOf()" _context_setup "${_context_setup}")
# Assert ownership at the validation call before forwarding to real D3D11.
string(REPLACE "Util::ValidateImmediateContext(ctx)" "ValidateOwnedFlowmapContext(ctx, renderer)" _context_setup "${_context_setup}")
file(WRITE "${OUTPUT_DIRECTORY}/flowmap_context_setup_under_test.h" "${_context_setup}")

# Keep the fallback at binding sites so startup cache warming still runs.
string(
    REGEX MATCHALL "!UseNativeWaterShaders\\(\\*currentShader\\)"
    _bindings
    "${_hooks}"
)
list(LENGTH _bindings _binding_count)
if(
    NOT _binding_count EQUAL 2
    OR NOT _hooks MATCHES "!UseNativeWaterShaders\\(\\*shader\\)"
)
    message(
        FATAL_ERROR
        "Native water fallback must cover all three shader binding paths"
    )
endif()
