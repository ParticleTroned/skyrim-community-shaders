#pragma once

#include "Diagnostics/DetailCaptureBuffer.h"
#include "Diagnostics/ShaderWork.h"
#include "Utils/PassTimingCapture.h"

#include <algorithm>
#include <array>
#include <memory>
#include <utility>

namespace CSX::ProfilerRecording::CubemapDetail
{
	inline constexpr size_t kMaximumCaptures = 8, kMaximumSceneRoots = 8;
	inline constexpr const char* kCoverage = "One engine BSCubeMapCamera render invocation. Requested faces are not verified completed faces. faceWork counts shader observations with a valid active cube target and face index; empty faces and engine paths bypassing State::Draw cannot be counted. Face index order is +X,-X,+Y,-Y,+Z,-Z. Scene roots are inputs, not a list of drawn objects. Shader counts observe CSX State::Draw while the capture runs; they are not hardware draw counts or per-shader GPU timings and omit paths bypassing that boundary. Nested captures have separate counts. Caller module/offset identifies the immediate call site, not a proven consumer such as water. Timings overlap existing pass totals; do not add them again.";

	template <size_t N>
	bool CopyText(std::array<char, N>& destination, const char* source) noexcept
	{
		static_assert(N > 0);
		size_t i = 0;
		if (source)
			for (; i + 1 < N && source[i]; ++i)
				destination[i] = source[i];
		destination[i] = '\0';
		return source && source[i] != '\0';
	}

	struct SceneRoot
	{
		uint64_t identity = 0;
		std::array<char, 96> name{};
		bool nameTruncated = false;
	};

	struct Capture final : ShaderWork
	{
		uint32_t frame = 0, ordinal = 0, requestedFaceMask = 0, sceneRootCount = 0;
		uint64_t cameraIdentity = 0, callerOffset = 0;
		bool callerAvailable = false, silhouette = false, clearScenes = false, argument4 = false, inWorld = false;
		bool scopeAdmitted = false;
		bool cameraNameTruncated = false, callerModuleTruncated = false;
		std::array<char, 96> cameraName{};
		std::array<char, 128> callerModule{};
		std::array<SceneRoot, kMaximumSceneRoots> sceneRoots{};
		Util::PassTimingHandle timing = std::make_shared<Util::PassTimingCapture>();
	};

	using Buffer = DetailCaptureBuffer<Capture, kMaximumCaptures>;
	using Frame = Buffer::Frame;
	inline std::shared_ptr<Capture> Begin(uint32_t frame) noexcept { return Buffer::Begin(frame); }
	inline Frame Take(uint32_t frame) noexcept { return Buffer::Take(frame); }
}
