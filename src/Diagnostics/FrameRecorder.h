#pragma once

#ifdef DEVBENCH_BRIDGE_ENABLED

#	include <cstddef>
#	include <cstdint>
#	include <optional>
#	include <string>
#	include <vector>

/** @brief Explicitly started, bounded Present interval capture for DevBench. */
namespace CSX::Diagnostics::FrameRecorder
{
	inline constexpr std::size_t MaxFrames = 16384;
	inline constexpr std::size_t MaxReadPage = 128;

	struct Frame
	{
		std::uint64_t ordinal = 0;
		std::uint32_t gameFrame = 0;
		std::uint32_t presentThreadId = 0;
		std::optional<std::uint32_t> observedCompositorFrame;
		bool presentSucceeded = false;
		bool frameGeneration = false;
		std::int64_t qpc = 0;
		std::int64_t qpcDelta = 0;
		std::uint64_t tsc = 0;
		std::optional<std::uint64_t> tscDelta;
		std::optional<std::uint64_t> threadCycleDelta;
		std::optional<std::uint64_t> processCycleDelta;
	};

	struct Status
	{
		std::uint64_t id = 0;
		bool recording = false;
		bool pending = false;
		bool full = false;
		std::size_t frames = 0;
		std::uint32_t presentThreadId = 0;
		std::string error;
	};

	struct Page
	{
		Status status;
		std::int64_t qpcFrequency = 0;
		double estimatedTscHz = 0.0;
		std::size_t offset = 0;
		std::vector<Frame> frames;
	};

	/** @brief Queue a fresh capture; return a checked ID or an error. */
	bool Start(std::uint64_t& id, std::string& error);
	/** @brief Stop only the matching capture, including one pending its first Present. */
	bool Stop(std::uint64_t id);
	/** @brief Read status without copying frame records. */
	Status GetStatus();
	/** @brief Copy at most MaxReadPage records under the capture lock. */
	Page Read(std::size_t offset, std::size_t limit);
	/** @brief Complete one Present on the render thread; inert in production builds. */
	void OnPresentEnd(std::uint32_t gameFrame, bool presentSucceeded) noexcept;
	/** @brief Register the developer-only DevBench tool when its host is ready. */
	void InstallDevBench();
}

#endif
