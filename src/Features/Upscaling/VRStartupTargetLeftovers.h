#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <utility>
#include <vector>

/** The recreation lock owns discovery. DataLoaded publishes one batch to the render thread. */
class VRStartupTargetLeftovers
{
public:
	static constexpr std::size_t kPointersPerRenderTarget = 6;
	static constexpr std::size_t kUAVOffset = 5;

	/** The engine cleans the other render-target slots before its second startup creation. */
	[[nodiscard]] static constexpr bool IsSkippedByCleanup(std::size_t a_slot, std::size_t a_renderTargetPointerCount) noexcept
	{
		return a_slot >= a_renderTargetPointerCount || a_slot % kPointersPerRenderTarget == kUAVOffset;
	}

	/** Freeze the saved choice on first use. A third creation has no proven cleanup pattern. */
	[[nodiscard]] bool Begin(bool a_enabled) noexcept
	{
		if (sealed || abandoned)
			return false;
		if (creations == 0 && !a_enabled) {
			sealed = true;
			return false;
		}
		if (creations == 2) {
			Abandon();
			return false;
		}
		++creations;
		return true;
	}

	/** Claim only exact outputs from one renderer. Never restore cleared startup slots. */
	template <class Snapshot, class Provenance>
	[[nodiscard]] bool Record(const Snapshot& a_snapshot, Provenance& a_provenance, std::size_t a_renderTargetPointers)
	{
		if (IsSettled() || !a_snapshot.renderer || !a_snapshot.device || a_snapshot.slots.size() != a_provenance.size())
			return false;
		if (creations == 1) {
			renderer = a_snapshot.renderer;
			device = a_snapshot.device;
		} else if (creations != 2 || !Matches(a_snapshot.renderer, a_snapshot.device)) {
			return false;
		}

		// Check live outputs and displaced references together. A moved or shared pointer
		// cannot establish independent ownership for either startup or the first rebuild.
		std::vector<void*> pointers;
		pointers.reserve(a_snapshot.slots.size() + a_snapshot.provenPointerCount);
		references.reserve(a_snapshot.provenPointerCount);
		for (const auto& slot : a_snapshot.slots) {
			void* current = slot.read(slot.address);
			if (current)
				pointers.push_back(current);
			if (current == slot.previous)
				continue;
			if (current && slot.provenReference) {
				if (creations != 2 || !IsSkippedByCleanup(slot.provenanceIndex, a_renderTargetPointers))
					return false;
				if (a_snapshot.aliasedPointerCount && std::ranges::any_of(a_snapshot.slots, [&](const auto& other) {
						return other.address != slot.address && other.previous == slot.previous;
					}))
					return false;
				pointers.push_back(slot.provenReference);
				references.push_back(slot.provenReference);
			}
			a_provenance[slot.provenanceIndex] = { slot.address, current };
		}
		std::ranges::sort(pointers);
		return std::ranges::adjacent_find(pointers) == pointers.end();
	}

	[[nodiscard]] bool Matches(const void* a_renderer, const void* a_device) const noexcept
	{
		return renderer == a_renderer && device == a_device;
	}

	void Abandon() noexcept
	{
		abandoned = true;
		references.clear();
	}

	/** Close the startup window under the same lock as creation. */
	void Seal() noexcept
	{
		if (sealed)
			return;
		sealed = true;
		pending.store(!references.empty(), std::memory_order_release);
	}

	[[nodiscard]] bool IsSettled() const noexcept { return sealed || abandoned; }
	[[nodiscard]] bool IsAbandoned() const noexcept { return abandoned; }
	[[nodiscard]] bool Pending() const noexcept { return pending.load(std::memory_order_acquire); }

	/** The render thread takes the batch once, immediately before fenced retirement. */
	[[nodiscard]] std::vector<void*> Take() noexcept
	{
		if (!pending.exchange(false, std::memory_order_acq_rel))
			return {};
		return std::exchange(references, {});
	}

private:
	const void* renderer = nullptr;
	const void* device = nullptr;
	std::vector<void*> references;
	std::atomic_bool pending{ false };
	unsigned creations = 0;
	bool sealed = false;
	bool abandoned = false;
};
