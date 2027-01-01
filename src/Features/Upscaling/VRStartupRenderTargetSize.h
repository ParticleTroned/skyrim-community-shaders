#pragma once

#include <atomic>
#include <cstdint>

/**
 * Per-eye size of render targets that Skyrim VR creates before Render Scale owns
 * a physical contract. The headset-size query must keep describing the targets
 * that exist, so an admitted size stays fixed until CSX itself recreates them.
 */
class VRStartupRenderTargetSize
{
public:
	struct Admission
	{
		bool loaded = false;
		bool requested = false;
		bool shadersRequested = false;
		bool nativeFallback = false;
		bool establishedContract = false;
	};

	/** Check startup ownership before resolving the configured provider and scale. */
	[[nodiscard]] static constexpr bool IsAdmitted(const Admission& a_state) noexcept
	{
		return a_state.loaded && a_state.requested && a_state.shadersRequested &&
		       !a_state.nativeFallback && !a_state.establishedContract;
	}

	/** Decide once, on the first size query. Returns true only when this call admits a reduced size. */
	bool Decide(bool a_admitted, uint32_t a_displayWidth, uint32_t a_displayHeight, uint32_t a_width, uint32_t a_height) noexcept
	{
		const bool reduced = a_admitted && a_width && a_height &&
		                     a_width < a_displayWidth && a_height < a_displayHeight;
		const uint64_t value = reduced ? (static_cast<uint64_t>(a_width) << 32) | a_height : kNative;
		uint64_t expected = kUndecided;
		return size.compare_exchange_strong(expected, value, std::memory_order_acq_rel) && reduced;
	}

	[[nodiscard]] bool IsDecided() const noexcept { return size.load(std::memory_order_acquire) != kUndecided; }

	/** True while the targets that exist still have the reduced startup size. */
	[[nodiscard]] bool IsReduced() const noexcept { return size.load(std::memory_order_acquire) > kNative; }

	/** Fills in the startup size. Returns false and changes nothing if there is none. */
	bool TryGet(uint32_t& a_width, uint32_t& a_height) const noexcept
	{
		const auto packed = size.load(std::memory_order_acquire);
		if (packed <= kNative)
			return false;
		a_width = static_cast<uint32_t>(packed >> 32);
		a_height = static_cast<uint32_t>(packed);
		return true;
	}

	/** Prevent a late query from re-admitting reduced targets after a rebuild. */
	void Retire() noexcept { size.store(kNative, std::memory_order_release); }

private:
	// Both sentinels have zero width. Publish the decision and dimensions together.
	static constexpr uint64_t kUndecided = 0;
	static constexpr uint64_t kNative = 1;
	std::atomic_uint64_t size{ kUndecided };
};
