#include "TerrainTessellationDecals.h"

#include "TerrainTessellationDecalProtection.h"
#include "Utils/VirtualFunctionHook.h"

#include <RE/B/BSShaderProperty.h>
#include <RE/B/BSTempEffectSimpleDecal.h>
#include <RE/B/BSTriShape.h>
#include <RE/N/NiSmartPointer.h>

#include <atomic>
#include <mutex>
#include <shared_mutex>

// Collector identity and signature: hakasapl/SmoothTerrain, GPL-3.0, revision
// a19950eaac1c461b720c324b5b9b513bc1c0c35b. See the packaged TerrainTessellation NOTICE.
namespace TerrainTessellationDecals
{
	namespace
	{
		struct State
		{
			std::shared_mutex mutex;
			ProtectionRegistry<RE::NiPointer<RE::BSGeometry>> registry;
			std::atomic_bool installed{ false };
			std::atomic_bool failed{ false };
			std::atomic_bool retirementPending{ false };
			std::atomic_size_t protectedQuads{ 0 };
		};

		State* state = nullptr;

		void Fail(const char* reason) noexcept
		{
			if (!state || state->failed.exchange(true, std::memory_order_acq_rel))
				return;
			try {
				logger::error("Terrain Tessellation decal protection failed; native terrain retained: {}", reason);
			} catch (...) {
				// The native fallback must remain available even when logging cannot allocate.
			}
		}

		void Capture(RE::BSTempEffectSimpleDecal* decal, RE::BSTriShape* shape) noexcept
		{
			if (!state || state->failed.load(std::memory_order_acquire) || !decal || !shape)
				return;
			const auto* property = shape->GetGeometryRuntimeData().shaderProperty.get();
			if (!property || !property->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kMultiTextureLandscape))
				return;
			try {
				std::unique_lock lock(state->mutex);
				if (!state->registry.Capture(decal, shape, RE::NiPointer<RE::BSGeometry>(shape))) {
					lock.unlock();
					Fail("decal tracking capacity exceeded");
					return;
				}
				state->protectedQuads.store(state->registry.QuadCount(), std::memory_order_release);
			} catch (...) {
				Fail("cannot retain terrain used by a decal");
			}
		}

		void Release(RE::BSTempEffectSimpleDecal* decal) noexcept
		{
			if (!state || state->protectedQuads.load(std::memory_order_acquire) == 0)
				return;
			try {
				std::unique_lock lock(state->mutex);
				if (state->registry.Release(decal))
					state->retirementPending.store(true, std::memory_order_release);
			} catch (...) {
				Fail("cannot release expired decal tracking");
			}
		}

		struct CollectHook
		{
			static uintptr_t thunk(RE::BSTempEffectSimpleDecal* decal, RE::BSTriShape* shape)
			{
				Capture(decal, shape);
				return original(decal, shape);
			}
			static inline decltype(&thunk) original = nullptr;
		};

		struct DestroyHook
		{
			static void* thunk(RE::BSTempEffectSimpleDecal* decal, uint32_t flags)
			{
				Release(decal);
				return original(decal, flags);
			}
			static inline decltype(&thunk) original = nullptr;
		};
	}

	bool Install()
	try {
		// Native hooks can still run during static teardown, so their state has process lifetime.
		if (!state)
			state = new State;
		if (state->installed.load(std::memory_order_acquire))
			return !state->failed.load(std::memory_order_acquire);
		if (state->failed.load(std::memory_order_acquire))
			return false;
		if ((!REL::Module::IsSE() && !REL::Module::IsAE() && !REL::Module::IsVR()) ||
			(REL::Module::IsVR() && REL::Module::get().version() != SKSE::RUNTIME_VR_1_4_15)) {
			Fail("unsupported runtime");
			return false;
		}
		const auto lifetime = Util::InstallNativeVirtualFunctionHook(
			RE::VTABLE_BSTempEffectSimpleDecal[0].address(), 0,
			reinterpret_cast<void**>(&DestroyHook::original), reinterpret_cast<void*>(&DestroyHook::thunk));
		if (lifetime.error != NO_ERROR) {
			Fail("cannot install decal lifetime hook");
			return false;
		}
		const auto collector = Util::InstallDetour(REL::VariantID(29259, 30114, 0x45F2D0).address(),
			reinterpret_cast<void**>(&CollectHook::original), reinterpret_cast<void*>(&CollectHook::thunk));
		if (collector.error != NO_ERROR) {
			Fail("cannot install terrain decal collector hook");
			return false;
		}
		state->installed.store(true, std::memory_order_release);
		return true;
	} catch (...) {
		Fail("cannot initialize decal protection");
		return false;
	}

	void AdvanceFrame() noexcept
	{
		if (!state || !state->retirementPending.exchange(false, std::memory_order_acq_rel))
			return;
		try {
			for (;;) {
				std::unique_lock lock(state->mutex);
				auto retired = state->registry.TakeRetired();
				state->protectedQuads.store(state->registry.QuadCount(), std::memory_order_release);
				lock.unlock();
				if (retired.empty())
					break;
			}
		} catch (...) {
			Fail("cannot retire unused decal geometry");
		}
	}

	bool IsAvailable() noexcept
	{
		return state && state->installed.load(std::memory_order_acquire) && !state->failed.load(std::memory_order_acquire);
	}

	bool IsProtected(RE::BSGeometry* geometry) noexcept
	{
		if (!IsAvailable())
			return true;
		if (state->protectedQuads.load(std::memory_order_acquire) == 0)
			return false;
		try {
			std::shared_lock lock(state->mutex);
			return state->registry.Contains(geometry);
		} catch (...) {
			Fail("cannot query terrain decal protection");
			return true;
		}
	}

	Status GetStatus()
	{
		if (!state)
			return {};
#ifdef DEVBENCH_BRIDGE_ENABLED
		std::shared_lock lock(state->mutex);
		return { state->installed.load(std::memory_order_acquire), state->failed.load(std::memory_order_acquire),
			state->registry.DecalCount(), state->registry.QuadCount(), state->registry.AssociationCount() };
#else
		return { state->installed.load(std::memory_order_acquire), state->failed.load(std::memory_order_acquire) };
#endif
	}
}
