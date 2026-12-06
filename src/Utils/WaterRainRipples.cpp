#include "WaterRainRipples.h"
#include "WaterRainRipplesController.h"

namespace WaterRainRipples
{
	namespace
	{
		enum class HookOwner
		{
			Uninitialized,
			CSX,
			SplashesOfStorms
		};

		std::atomic<HookOwner> owner{ HookOwner::Uninitialized };
		std::atomic<bool> refreshQueued{ false };
		Controller controller;

		// Native ripple culling adapted from powerof3's MIT-licensed Splashes of Storms.
		// https://github.com/powerof3/SplashesOfStorms/blob/master/src/Hooks.cpp
		struct ToggleWaterSplashes
		{
			static void Apply(RE::TESWaterSystem* waterSystem, bool enabled, float fadeAmount)
			{
				if (!waterSystem)
					return;
				RE::BSSpinLockGuard guard(waterSystem->lock);
				func(waterSystem, enabled, fadeAmount);
				for (auto& waterObject : waterSystem->waterObjects) {
					if (waterObject && waterObject->waterRippleObject)
						waterObject->waterRippleObject->SetAppCulled(!enabled);
				}
			}

			static void thunk(RE::TESWaterSystem* waterSystem, bool enabled, float fadeAmount)
			{
				controller.RecordWeather(enabled, fadeAmount);
				controller.Refresh([waterSystem](bool effectiveEnabled, float fade) {
					Apply(waterSystem, effectiveEnabled, fade);
				});
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	void Install()
	{
		if (owner.load(std::memory_order_acquire) != HookOwner::Uninitialized)
			return;
		if (GetModuleHandleW(L"po3_SplashesOfStorms.dll")) {
			owner.store(HookOwner::SplashesOfStorms, std::memory_order_release);
			logger::info("[WaterRainRipples] Native ripples are controlled by Splashes of Storms");
			return;
		}
		REL::Relocation<std::uintptr_t> target{ RELOCATION_ID(25638, 26179), REL::VariantOffset(0x238, 0x223, 0x238) };
		stl::write_thunk_call<ToggleWaterSplashes>(target.address());
		owner.store(HookOwner::CSX, std::memory_order_release);
		logger::info("[WaterRainRipples] Installed native rain-ripple control");
	}

	bool IsExternallyControlled()
	{
		return owner.load(std::memory_order_acquire) == HookOwner::SplashesOfStorms;
	}

	void UpdateSettings(bool featureEnabled, bool vanillaRipplesEnabled)
	{
		if (!controller.Publish(featureEnabled, vanillaRipplesEnabled) ||
			owner.load(std::memory_order_acquire) != HookOwner::CSX)
			return;
		auto* tasks = SKSE::GetTaskInterface();
		if (!tasks) {
			logger::warn("[WaterRainRipples] Task interface unavailable; visibility will refresh on the next weather update");
			return;
		}
		if (refreshQueued.exchange(true, std::memory_order_acq_rel))
			return;
		try {
			tasks->AddTask([] {
				// Acquire coalesced publications before reading policy; new edits can queue the next refresh.
				(void)refreshQueued.exchange(false, std::memory_order_acq_rel);
				controller.Refresh([](bool enabled, float fade) {
					ToggleWaterSplashes::Apply(globals::game::waterSystem, enabled, fade);
				});
			});
		} catch (const std::exception& e) {
			refreshQueued.store(false, std::memory_order_release);
			logger::warn("[WaterRainRipples] Could not queue visibility refresh ({}); waiting for the next weather update", e.what());
		}
	}
}
