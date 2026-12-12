#pragma once

#include "Diagnostics/ShaderWork.h"
#include <nlohmann/json.hpp>

namespace CSX::ProfilerRecording
{
	/** Observed face work is not proof of completion; bypassed paths and empty faces are unobserved. */
	inline nlohmann::json FaceWorkJson(const ShaderWork& work)
	{
		nlohmann::json faces = nlohmann::json::array();
		uint32_t mask = 0, count = 0;
		for (size_t i = 0; i < work.faceObservations.size(); ++i) {
			faces.push_back(work.faceObservations[i]);
			if (work.faceObservations[i]) {
				mask |= 1u << i;
				++count;
			}
		}
		return { { "observedFaceMask", mask }, { "observedFaceCount", count }, { "observationsByFaceIndex", std::move(faces) }, { "unmappedFaceObservations", work.unmappedFaceObservations } };
	}
	inline nlohmann::json ShaderWorkJson(const ShaderWork& work)
	{
		nlohmann::json shaders = nlohmann::json::object();
		uint64_t total = 0;
		for (size_t i = 0; i < kShaderNames.size(); ++i) {
			shaders[kShaderNames[i]] = work.shaderObservations[i];
			total += work.shaderObservations[i];
		}
		return { { "drawObservations", total }, { "shaderObservations", std::move(shaders) } };
	}
}
