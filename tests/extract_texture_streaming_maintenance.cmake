include("${CMAKE_CURRENT_LIST_DIR}/extract_source_region.cmake")
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
file(READ "${PROJECT_ROOT}/src/Features/TextureStreaming.cpp" source)
extract_between("${source}" "StreamingTextures::InventoryWork TextureStreaming::State::InventoryMode()"
    "void TextureStreaming::State::UpdatePressureDiagnostics(" "streaming_tick_under_test.h")
extract_between("${source}" "std::optional<StreamingTextures::RestorationPriority> TextureStreaming::State::EvaluateCandidate("
    "void TextureStreaming::State::Publish(" "streaming_select_under_test.h")
extract_between("${source}" "bool TextureStreaming::State::HasRetirements()"
    "void TextureStreaming::State::QueueRetirement()" "streaming_retirement_policy_under_test.h")
extract_between("${source}" "bool TextureStreaming::State::HasRetirements()"
    "StreamingTextures::InventoryWork TextureStreaming::State::InventoryMode()" "streaming_transaction_under_test.h")
