#pragma once

#include "Diagnostics/DetailCaptureBuffer.h"
#include "Diagnostics/ShaderWork.h"
#include "Diagnostics/SkylightingSchedule.h"
#include "Utils/PassTimingCapture.h"
#include <type_traits>

namespace CSX::ProfilerRecording::SkylightingDetail
{
	inline constexpr size_t kMaximumCaptures = 4;
	enum Stage : size_t
	{
		Total,
		Reset,
		ProjectionSetup,
		MaskSetup,
		MaskRender,
		Restoration,
		StageCount
	};
	inline constexpr std::array kStageNames{ "Skylighting::SkylightingMask", "Skylighting::CaptureReset", "Skylighting::ProjectionSetup", "Skylighting::MaskSetup", "Skylighting::OcclusionMask", "Skylighting::Restoration" };
	inline constexpr const char* kCoverage = "Skylighting capture attempts after resource checks, including skipped scheduling decisions. Reasons can overlap. Setup, mask render and restoration timings are nested inside SkylightingMask; do not sum them with parent totals. Shader counts observe State::Draw inside RenderMask, not hardware draws or per-category GPU cost. Extra timings share the bounded world-detail scope/query budget. Missing stages are explicit. This is separate from the engine BSCubeMapCamera invocation.";
	struct Capture final : ShaderWork
	{
		uint32_t frame = 0, ordinal = 0;
		SkylightingSchedule schedule;
		bool completed = false;
		std::array<Util::PassTimingHandle, StageCount> timings{};
		std::array<bool, StageCount> entered{}, admitted{};
		Capture()
		{
			for (auto& timing : timings)
				timing = std::make_shared<Util::PassTimingCapture>();
		}
	};
	using Buffer = DetailCaptureBuffer<Capture, kMaximumCaptures>;
	using Frame = Buffer::Frame;
	/** The ordinary render specialization owns no diagnostic storage. */
	template <bool detailed>
	using CaptureHandle = std::conditional_t<detailed, std::shared_ptr<Capture>, std::nullptr_t>;
	inline std::shared_ptr<Capture> Begin(uint32_t frame) noexcept { return Buffer::Begin(frame); }
	inline Frame Take(uint32_t frame) noexcept { return Buffer::Take(frame); }
	/** Attach metadata to an existing scope without consuming another GPU query. */
	template <bool detailed>
	inline Util::PassTimingHandle Existing(const CaptureHandle<detailed>& capture, Stage stage) noexcept
	{
		if constexpr (detailed) {
			if (capture) {
				capture->entered[stage] = capture->admitted[stage] = true;
				return capture->timings[stage];
			}
		}
		return {};
	}
}
