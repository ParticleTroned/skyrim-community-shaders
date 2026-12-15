#pragma once

#include "Diagnostics/DetailCaptureBuffer.h"
#include "Diagnostics/ShaderWork.h"
#include "Diagnostics/SkylightingSchedule.h"
#include "Diagnostics/SkylightingSetupDetail.h"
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
		SkylightingSetupDetail::Capture setupCpu;
		bool completed = false, finished = false;
		std::array<Util::PassTimingHandle, StageCount> timings{};
		std::array<bool, StageCount> entered{}, admitted{};
		Capture()
		{
			for (auto& timing : timings)
				timing = std::make_shared<Util::PassTimingCapture>();
		}
	};
	using Buffer = DetailCaptureBuffer<Capture, kMaximumCaptures>;
	struct Frame : Buffer::Frame
	{
		uint32_t unfinishedCaptures = 0;
	};
	/** The ordinary render specialization owns no diagnostic storage. */
	template <bool detailed>
	using CaptureHandle = std::conditional_t<detailed, std::shared_ptr<Capture>, std::nullptr_t>;
	inline std::shared_ptr<Capture> Begin(uint32_t frame) noexcept
	{
		const auto generation = WorldDetail::generation.load(std::memory_order_relaxed);
		auto capture = Buffer::Begin(frame);
		if (capture)
			capture->setupCpu.generation = generation;
		return capture;
	}
	/** Publish only after every stage and restoration has stopped mutating the capture. */
	template <bool detailed>
	class Completion;
	template <>
	class Completion<false>
	{
	public:
		constexpr explicit Completion(std::nullptr_t) noexcept {}
	};
	template <>
	class Completion<true>
	{
	public:
		explicit Completion(const std::shared_ptr<Capture>& capture) noexcept : capture(capture.get()) {}
		~Completion()
		{
			if (capture)
				capture->finished = true;
		}
		Completion(const Completion&) = delete;
		Completion& operator=(const Completion&) = delete;

	private:
		Capture* capture;
	};
	inline Frame Take(uint32_t frame) noexcept
	{
		Frame result;
		static_cast<Buffer::Frame&>(result) = Buffer::Take(frame);
		const auto count = std::exchange(result.count, 0u);
		for (uint32_t i = 0; i < count; ++i) {
			auto capture = std::move(result.captures[i]);
			if (capture && capture->finished)
				result.captures[result.count++] = std::move(capture);
			else
				++result.unfinishedCaptures;
		}
		return result;
	}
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
