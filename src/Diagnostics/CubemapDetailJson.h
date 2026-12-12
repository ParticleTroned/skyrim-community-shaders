#pragma once

#include "Diagnostics/CubemapDetail.h"
#include "Diagnostics/DetailTimingJson.h"
#include "Diagnostics/ShaderWorkJson.h"
#include <cmath>
#include <nlohmann/json.hpp>

namespace CSX::ProfilerRecording::CubemapDetail
{
	inline nlohmann::json TimingJson(const Capture& capture)
	{
		return DetailTimingJson(capture.timing, capture.frame, capture.scopeAdmitted);
	}

	/** Counts describe observed work, while input roots and face requests retain their narrower meanings. */
	inline nlohmann::json ToJson(const Frame& frame, uint32_t expectedFrame)
	{
		using Json = nlohmann::json;
		Json captures = Json::array();
		for (uint32_t i = 0; i < std::min<size_t>(frame.count, frame.captures.size()); ++i) {
			const auto& capture = frame.captures[i];
			if (!capture || capture->frame != expectedFrame)
				continue;
			Json roots = Json::array(), faces = Json::array();
			for (size_t j = 0; j < std::min<size_t>(capture->sceneRootCount, kMaximumSceneRoots); ++j) {
				const auto& root = capture->sceneRoots[j];
				roots.push_back({ { "identity", root.identity }, { "name", root.name.data() }, { "nameTruncated", root.nameTruncated } });
			}
			constexpr std::array faceNames{ "+X", "-X", "+Y", "-Y", "+Z", "-Z" };
			for (size_t j = 0; j < faceNames.size(); ++j)
				if (capture->requestedFaceMask & (1u << j))
					faces.push_back(faceNames[j]);
			Json saved{ { "ordinal", capture->ordinal }, { "engineFrame", capture->frame }, { "timing", TimingJson(*capture) },
				{ "cameraIdentity", capture->cameraIdentity }, { "cameraName", capture->cameraName.data() }, { "cameraNameTruncated", capture->cameraNameTruncated },
				{ "caller", capture->callerAvailable ? Json{ { "module", capture->callerModule.data() }, { "moduleTruncated", capture->callerModuleTruncated }, { "offset", capture->callerOffset } } : Json(nullptr) },
				{ "purpose", "unresolved_engine_capture" }, { "scopeAdmitted", capture->scopeAdmitted }, { "requestedFaceMask", capture->requestedFaceMask }, { "requestedFaces", std::move(faces) },
				{ "unknownFaceMaskBits", capture->requestedFaceMask & ~0x3Fu },
				{ "silhouette", capture->silhouette }, { "clearScenes", capture->clearScenes }, { "argument4", capture->argument4 }, { "inWorld", capture->inWorld },
				{ "sceneRootCount", capture->sceneRootCount }, { "sceneRoots", std::move(roots) }, { "sceneRootsOmitted", capture->sceneRootCount > kMaximumSceneRoots ? capture->sceneRootCount - kMaximumSceneRoots : 0 },
				{ "faceWork", FaceWorkJson(*capture) } };
			saved.update(ShaderWorkJson(*capture));
			captures.push_back(std::move(saved));
		}
		return { { "captures", std::move(captures) }, { "omittedCaptures", frame.omitted }, { "allocationFailures", frame.allocationFailures } };
	}
}
