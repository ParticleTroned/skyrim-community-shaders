#pragma once

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

/**
 * References that Skyrim VR loses when it creates its render targets twice during
 * startup. Its cleanup in between releases most slots but skips the UAV of every
 * render target and all depth stencils; the second creation then overwrites them.
 * Anything outside that known pattern abandons the whole list and keeps vanilla behavior.
 */
class VRStartupTargetLeftovers
{
public:
	static constexpr std::size_t kPointersPerRenderTarget = 6;
	static constexpr std::size_t kUAVOffset = 5;

	/** Slots are numbered as in the engine table: render targets first, then depth stencils. */
	[[nodiscard]] static constexpr bool IsSkippedByCleanup(std::size_t a_slot, std::size_t a_renderTargetPointerCount) noexcept
	{
		return a_slot >= a_renderTargetPointerCount || a_slot % kPointersPerRenderTarget == kUAVOffset;
	}

	/** Note one overwritten reference that the engine creator had written to this slot itself. */
	void Add(void* a_reference, bool a_skippedByCleanup)
	{
		if (settled || abandoned || !a_reference)
			return;
		if (!a_skippedByCleanup || std::ranges::find(references, a_reference) != references.end()) {
			Abandon();
			return;
		}
		references.push_back(a_reference);
	}

	void Abandon() noexcept
	{
		abandoned = true;
		references.clear();
	}

	/** Hand over the references to release. Startup is over afterwards; nothing more is collected. */
	[[nodiscard]] std::vector<void*> Settle() noexcept
	{
		settled = true;
		return std::exchange(references, {});
	}

	[[nodiscard]] bool IsSettled() const noexcept { return settled; }
	[[nodiscard]] bool IsAbandoned() const noexcept { return abandoned; }

private:
	std::vector<void*> references;
	bool settled = false;
	bool abandoned = false;
};
