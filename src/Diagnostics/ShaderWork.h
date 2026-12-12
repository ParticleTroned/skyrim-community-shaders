#pragma once

#include "Diagnostics/WorldDetail.h"
#include "Profiler.h"
#include <array>
#include <limits>

namespace CSX::ProfilerRecording
{
	inline constexpr std::array kShaderNames{ "None", "Grass", "Sky", "Water", "BloodSplatter", "ImageSpace", "Lighting", "Effect", "Utility", "DistantTree", "Particle", "Unknown" };
	/** Work observed at State::Draw, excluding compute, foreign threads and bypassing engine paths. */
	struct ShaderWork : Profiler::DrawObserver
	{
		std::array<uint64_t, kShaderNames.size()> shaderObservations{};
		std::array<uint64_t, 6> faceObservations{};
		uint64_t unmappedFaceObservations = 0;
		void Observe(uint32_t shaderType, uint32_t cubeFace = std::numeric_limits<uint32_t>::max()) noexcept override
		{
			if (!WorldDetail::IsActiveOnOwnerThread())
				return;
			++shaderObservations[shaderType < kShaderNames.size() - 1 ? shaderType : kShaderNames.size() - 1];
			if (cubeFace < faceObservations.size())
				++faceObservations[cubeFace];
			else
				++unmappedFaceObservations;
		}
	};
}
