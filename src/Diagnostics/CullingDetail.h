#pragma once

#include "Diagnostics/FrameDetailBuffer.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>

namespace CSX::ProfilerRecording::CullingDetail
{
	inline constexpr std::size_t MaximumNativeBatches = 12;
	enum class NativeStage : std::uint8_t
	{
		Submitted,
		Readback,
		Retained,
		Final
	};
	constexpr const char* StageName(NativeStage stage) noexcept
	{
		switch (stage) {
		case NativeStage::Submitted:
			return "submitted";
		case NativeStage::Readback:
			return "readback";
		case NativeStage::Retained:
			return "retained";
		case NativeStage::Final:
			return "final";
		}
		return "unknown";
	}
	struct NativeBatch
	{
		NativeStage stage{};
		std::uint64_t culler{}, sequence{}, results{}, transforms{};
		std::uint32_t count{}, capacity{}, selector{}, hidden{}, visible{}, producerFrame{};
		bool valid = false, producerKnown = false, balanced = false, uploaded = false;
	};
	struct Frame
	{
		std::uint32_t frame{}, nativeCount{}, nativeOmitted{};
		std::uint64_t generation{}, otherThreadObservations{};
		std::array<NativeBatch, MaximumNativeBatches> native{};
	};
	using Buffer = FrameDetailBuffer<Frame>;
	inline auto& publicationFailures = Buffer::publicationFailures;
	inline void SetEnabled(bool value) noexcept { Buffer::SetEnabled(value); }
	[[nodiscard]] inline bool Enabled() noexcept { return Buffer::Enabled(); }
	inline Frame* Current(std::uint32_t frame) noexcept { return Buffer::Current(frame); }
	inline void Publish(std::uint32_t frame) noexcept { Buffer::Publish(frame); }
	inline std::shared_ptr<const Frame> Latest() noexcept { return Buffer::Latest(); }

	inline void RecordNative(Frame& frame, NativeBatch batch) noexcept
	{
		if (frame.nativeCount < frame.native.size())
			frame.native[frame.nativeCount++] = batch;
		else
			++frame.nativeOmitted;
	}
}
