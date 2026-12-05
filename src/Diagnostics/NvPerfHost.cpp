#include "Diagnostics/NvPerfHost.h"

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Api/ServiceFoundation.h"
#	include "BuildProvenance.h"
#	include "Features/RenderDoc.h"
#	include "Globals.h"
#	include "State.h"
#	include "Utils/FileSystem.h"
#	include <nlohmann/json.hpp>

namespace NvPerf::Host
{
	ID3D11Device* Device() { return globals::d3d::device; }
	ID3D11DeviceContext* Context() { return globals::d3d::context; }

	std::uint64_t FrameCount(std::uint64_t fallback)
	{
		return globals::state ? globals::state->frameCount : fallback;
	}

	std::filesystem::path CsvPath()
	{
		const auto log = Util::PathHelpers::GetLogPath();
		return log.empty() ? std::filesystem::path{} : log.parent_path() / "NvPerf";
	}

	std::filesystem::path NewCapturePath()
	{
		const auto directory = CsvPath();
		return directory.empty() ? std::filesystem::path{} : directory / (CSX::Api::ServiceFoundation::NewId() + ".csv");
	}

	std::filesystem::path DataDirectory() { return Util::PathHelpers::GetCommunityShaderPath(); }
	bool CaptureToolActive() { return globals::features::renderDoc.IsAvailable(); }
	std::string_view BuildId() { return BuildProvenance::GetBuildId(); }
	nlohmann::json Producer() { return BuildProvenance::GetProducer(); }

	const char* BuildHint()
	{
		return "configure with -DDEVBENCH_BRIDGE=ON -DNVPERF_SUPPORT=ON -DNVPERF_SDK_ROOT=<sdk>";
	}
}
#endif
