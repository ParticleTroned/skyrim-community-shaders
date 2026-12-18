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
			ProtectionRegistry<RE::NiPointer<RE::BSGeometry>, std::shared_ptr<const Surface>> registry;
			SourceObservation* observations = nullptr;
			std::atomic_bool observing{ false };
			std::atomic_bool installed{ false };
			std::atomic_bool failed{ false };
			std::atomic_bool retirementPending{ false };
			std::atomic_size_t protectedQuads{ 0 };
			std::atomic_size_t trackedDecals{ 0 };
			std::atomic_bool surfaceTracking{ false };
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
			const bool terrain = property && property->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kMultiTextureLandscape);
			if (!terrain && !state->observing.load(std::memory_order_acquire) && state->trackedDecals.load(std::memory_order_acquire) == 0)
				return;
			try {
				std::unique_lock lock(state->mutex);
				if (state->failed.load(std::memory_order_acquire))
					return;
				auto* observation = SourceObservation::Find(state->observations, decal);
				if (observation) {
					observation->terrainOnly &= terrain;
					observation->terrainSeen |= terrain;
				}
				if (!terrain) {
					if (observation && !observation->terrainSeen)
						return;
					state->registry.ObserveOtherSource(decal);
					return;
				}
				const bool terrainOnly = observation && observation->terrainOnly;
				if (!state->registry.Capture(decal, shape, RE::NiPointer<RE::BSGeometry>(shape), terrainOnly)) {
					lock.unlock();
					Fail("decal tracking capacity exceeded");
					return;
				}
				state->trackedDecals.store(state->registry.DecalCount(), std::memory_order_release);
				state->protectedQuads.store(state->registry.QuadCount(), std::memory_order_release);
			} catch (...) {
				Fail("cannot retain terrain used by a decal");
			}
		}

		void Release(RE::BSTempEffectSimpleDecal* decal) noexcept
		{
			if (!state || state->trackedDecals.load(std::memory_order_acquire) == 0)
				return;
			try {
				std::shared_ptr<const Surface> retained;
				std::unique_lock lock(state->mutex);
				if (const auto* surface = state->registry.Data(decal))
					retained = *surface;
				if (state->registry.Release(decal))
					state->retirementPending.store(true, std::memory_order_release);
				state->trackedDecals.store(state->registry.DecalCount(), std::memory_order_release);
				lock.unlock();
			} catch (...) {
				Fail("cannot release expired decal tracking");
			}
		}

		void CaptureSurface(RE::BSTempEffectSimpleDecal* decal) noexcept
		{
			if (!state || !state->surfaceTracking.load(std::memory_order_acquire) || state->protectedQuads.load(std::memory_order_acquire) == 0)
				return;
			try {
				std::shared_ptr<const Surface> previous;
				uint64_t generation = 0;
				{
					std::shared_lock lock(state->mutex);
					const auto* entry = state->registry.Data(decal);
					if (!entry)
						return;
					previous = *entry;
					generation = state->registry.Generation(decal);
				}
				auto geometry = decal->effect3D;
				if (!geometry)
					return;
				const auto transform = geometry->world;
				if (previous && previous->geometry == geometry && previous->transform == transform && previous->footprint.valid)
					return;
				const auto bound = previous && previous->geometry == geometry && previous->footprint.valid ? previous->nativeBound : geometry->GetModelData().modelBound;
				const auto center = transform * bound.center;
				auto surface = std::make_shared<Surface>(Surface{ geometry, bound, transform,
					Footprint::FromSphere(center.x, center.y, std::abs(transform.scale) * bound.radius) });
				{
					std::unique_lock lock(state->mutex);
					state->registry.PublishData(decal, generation, previous, surface);
				}
			} catch (...) {
				Fail("cannot snapshot decal coverage");
			}
		}

		class SourceLifetime
		{
		public:
			explicit SourceLifetime(const void* decal) noexcept : observation(decal)
			{
				if (!state || state->failed.load(std::memory_order_acquire))
					return;
				try {
					std::unique_lock lock(state->mutex);
					if (state->failed.load(std::memory_order_acquire))
						return;
					observation.Link(state->observations);
					state->observing.store(true, std::memory_order_release);
					linked = true;
				} catch (...) {
					Fail("cannot begin decal source observation");
				}
			}
			~SourceLifetime()
			{
				if (!linked)
					return;
				try {
					std::unique_lock lock(state->mutex);
					// Failed protection can still have a collector holding this observation.
					observation.Unlink(state->observations);
					state->observing.store(state->observations != nullptr, std::memory_order_release);
				} catch (...) {
					Fail("cannot end decal source observation");
				}
			}

		private:
			SourceObservation observation;
			bool linked = false;
		};

		struct InitializeHook
		{
			static void thunk(RE::BSTempEffectSimpleDecal* decal)
			{
				SourceLifetime observation(decal);
				original(decal);
				CaptureSurface(decal);
			}
			static inline decltype(&thunk) original = nullptr;
		};
		struct UpdateHook
		{
			static bool thunk(RE::BSTempEffectSimpleDecal* decal, float delta)
			{
				const bool result = original(decal, delta);
				CaptureSurface(decal);
				return result;
			}
			static inline decltype(&thunk) original = nullptr;
		};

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
		const auto initialize = Util::InstallNativeVirtualFunctionHook(
			RE::VTABLE_BSTempEffectSimpleDecal[0].address(), 0x25,
			reinterpret_cast<void**>(&InitializeHook::original), reinterpret_cast<void*>(&InitializeHook::thunk));
		const auto update = Util::InstallNativeVirtualFunctionHook(
			RE::VTABLE_BSTempEffectSimpleDecal[0].address(), 0x28,
			reinterpret_cast<void**>(&UpdateHook::original), reinterpret_cast<void*>(&UpdateHook::thunk));
		if (initialize.error != NO_ERROR || update.error != NO_ERROR) {
			Fail("cannot install decal surface hooks");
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

	void RequestSurfaceTracking(bool enabled) noexcept
	{
		if (state)
			state->surfaceTracking.store(enabled, std::memory_order_release);
	}

	void AdvanceFrame() noexcept
	{
		if (!state || !state->retirementPending.load(std::memory_order_acquire) ||
			!state->retirementPending.exchange(false, std::memory_order_acq_rel))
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

	Snapshots GetSnapshots(RE::BSGeometry* geometry)
	{
		Snapshots result;
		if (!IsAvailable()) {
			result.protectChunk = true;
#ifdef DEVBENCH_BRIDGE_ENABLED
			result.reason = Reason::TrackingUnavailable;
#endif
			return result;
		}
		if (state->protectedQuads.load(std::memory_order_acquire) == 0)
			return result;
		{
			std::shared_lock lock(state->mutex);
			if (!state->registry.Contains(geometry))
				return result;
			state->registry.Visit(geometry, [&](const auto& surface, size_t count) {
				if (!surface || result.count == result.entries.size()) {
					result.protectChunk = true;
#ifdef DEVBENCH_BRIDGE_ENABLED
					result.reason = !surface ? Reason::UnknownCoverage : Reason::FootprintCapacity;
#endif
				} else
					result.entries[result.count++] = { surface, count, {} };
			});
		}
		for (size_t index = 0; index < result.count; ++index) {
			auto& snapshot = result.entries[index];
			const auto& decal = *snapshot.surface->geometry;
			const auto& bound = decal.GetModelData().modelBound;
			const auto center = decal.world * bound.center;
			// Live bounds may grow without a transform change; owned expansion is conservative for fallback.
			snapshot.footprint = Footprint::FromSphere(center.x, center.y, std::abs(decal.world.scale) * bound.radius);
		}
		result.protectChunk |= result.count == 0;
		return result;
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

	void GetFollowingCandidates(std::vector<Candidate>& result)
	{
		result.clear();
		if (!IsAvailable() || state->protectedQuads.load(std::memory_order_acquire) == 0)
			return;
		std::shared_lock lock(state->mutex);
		state->registry.VisitSingleSource([&](const auto& surface, const auto& terrain) {
			if (surface && surface->footprint.valid)
				result.push_back({ surface, terrain });
		});
	}
}
