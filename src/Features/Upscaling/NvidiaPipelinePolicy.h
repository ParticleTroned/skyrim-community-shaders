#pragma once

#include <atomic>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>

namespace CSX::NvidiaPipelinePolicy
{
	inline constexpr std::uint32_t kRenderTargetOutputUsage = 0x20;

	enum class BoundedCopyResult : std::uint8_t
	{
		Complete,
		Truncated,
		Unreadable,
	};

	[[nodiscard]] constexpr BoundedCopyResult ClassifyBoundedCopy(
		bool a_readable,
		bool a_terminatedWithinLimit) noexcept
	{
		if (!a_readable)
			return BoundedCopyResult::Unreadable;
		return a_terminatedWithinLimit ?
		           BoundedCopyResult::Complete :
		           BoundedCopyResult::Truncated;
	}

	[[nodiscard]] constexpr bool MustRetainModuleAfterShutdown(
		bool a_shutdownWasRequired,
		bool a_shutdownSucceeded) noexcept
	{
		return a_shutdownWasRequired && !a_shutdownSucceeded;
	}

	struct OptionalRuntimeAvailability
	{
		bool core = false;
		bool dlss = false;
		bool reflex = false;
		bool pcl = false;
	};

	[[nodiscard]] constexpr OptionalRuntimeAvailability ResolveRuntimeAvailability(
		bool a_coreFilesValid,
		bool a_dlssFilesValid,
		bool a_reflexFilesValid,
		bool a_pclFilesValid) noexcept
	{
		return {
			.core = a_coreFilesValid,
			.dlss = a_coreFilesValid && a_dlssFilesValid,
			.reflex = a_coreFilesValid && a_reflexFilesValid,
			.pcl = a_coreFilesValid && a_pclFilesValid,
		};
	}
}
