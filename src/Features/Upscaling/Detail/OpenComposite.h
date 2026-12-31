#pragma once

#include "Utils/D3D.h"
#include "Utils/FileSystem.h"
#include "Utils/Game.h"
#include "Utils/OpenCompositeInterop.h"
#include <filesystem>
#include <string>
#include <string_view>

namespace UpscalingDetail
{
	bool IsOpenCompositeExternalUpscalerActive(const Util::OCUExternalUpscalerState& a_state);

	void TraceOCUExternalMipBiasState(const Util::OCUExternalUpscalerState& a_state);

	std::string_view TrimAsciiWhitespace(std::string_view value);

	bool TryParseAsciiBoolSetting(std::string value, bool& outValue);

	void AddUniquePath(std::vector<std::filesystem::path>& paths, const std::filesystem::path& path);
}
