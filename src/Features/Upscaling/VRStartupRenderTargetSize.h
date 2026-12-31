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
		bool loaded = false;               // The feature is loaded
		bool isVR = false;                 // The game is Skyrim VR
		bool requested = false;            // The user switched the option on
		bool shadersRequested = false;     // The master shader switch is on; without it Render Scale stays native
		bool renderScaleEligible = false;  // Render Scale can run with the saved settings
		bool upscalingBlocked = false;     // OpenComposite or RenderDoc rules out upscaling
		bool establishedContract = false;  // Render Scale already owns a size, so there is nothing to decide
	};

	/** True only if everything needed for smaller startup targets is in place. */
	[[nodiscard]] static constexpr bool IsAdmitted(const Admission& a_state) noexcept
	{
		return a_state.loaded && a_state.isVR && a_state.requested &&
		       a_state.shadersRequested && a_state.renderScaleEligible && !a_state.upscalingBlocked &&
		       !a_state.establishedContract;
	}

	/** Decide once, on the first size query. Returns true only when this call admits a reduced size. */
	bool Decide(bool a_admitted, uint32_t a_displayWidth, uint32_t a_displayHeight, uint32_t a_width, uint32_t a_height) noexcept
	{
		// exchange() lets exactly one caller through, also if two threads ask at once.
		if (decided.exchange(true, std::memory_order_acq_rel))
			return false;
		// A size that is empty or not smaller than the display gains nothing.
		if (!a_admitted || !a_width || !a_height ||
			a_width >= a_displayWidth || a_height >= a_displayHeight) {
			return false;
		}
		// Width and height share one value, so a reader never sees a mix of old and new.
		size.store((static_cast<uint64_t>(a_width) << 32) | a_height, std::memory_order_release);
		return true;
	}

	[[nodiscard]] bool IsDecided() const noexcept { return decided.load(std::memory_order_acquire); }

	/** True while the targets that exist still have the reduced startup size. */
	[[nodiscard]] bool IsReduced() const noexcept { return size.load(std::memory_order_acquire) != 0; }

	/** Fills in the startup size. Returns false and changes nothing if there is none. */
	bool TryGet(uint32_t& a_width, uint32_t& a_height) const noexcept
	{
		const auto packed = size.load(std::memory_order_acquire);
		if (!packed)
			return false;
		a_width = static_cast<uint32_t>(packed >> 32);
		a_height = static_cast<uint32_t>(packed);
		return true;
	}

	/** CSX is about to replace the startup targets; its own contract or the native size applies from here on. */
	void Retire() noexcept
	{
		decided.store(true, std::memory_order_release);
		size.store(0, std::memory_order_release);
	}

private:
	std::atomic_bool decided{ false };  // The first question was answered, whatever the answer was
	std::atomic_uint64_t size{ 0 };     // Width in the upper half, height in the lower; 0 means none
};
