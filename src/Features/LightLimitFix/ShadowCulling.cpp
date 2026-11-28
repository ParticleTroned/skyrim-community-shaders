#include "ShadowCulling.h"
#include "ActorShadowHistory.h"
#include "EngineFixes/VRShadowBatchPolicy.h"
#include "Globals.h"
#include "Menu/SettingsPage.h"
#include "ShadowCullingDrawScope.h"
#include "ShadowCullingSnapshot.h"
#include "ShadowCullingSubtreePolicy.h"
#include "State.h"
#include "SunShadowReuse.h"
#include "Utils/Game.h"
#include "Utils/UI.h"
#include <RE/B/BSCullingProcess.h>
#include <RE/B/BSRenderPass.h>
#include <RE/B/BSShader.h>
#include <RE/B/BSShadowDirectionalLight.h>
#include <algorithm>
#include <atomic>
#include <memory>

namespace LightLimitFixDetail::ShadowCulling
{
	struct Camera
	{
		RE::NiPointer<RE::NiCamera> owner;
		RE::NiPointer<RE::BSShadowLight> pointOwner;
		RE::NiPointer<RE::NiLight> pointSource;
		Pass pass = Pass::Unknown;
		unsigned cascade = 0;
		RE::NiPoint3 lightPosition{};
		float lightRadius = 0;
	};
	struct Snapshot
	{
		Settings settings;
		RE::NiPointer<RE::ShadowSceneNode> scene;
		// The retained scene directly owns its sun; intrusive release would delete it prematurely.
		const RE::BSShadowLight* sunIdentity = nullptr;
		std::shared_ptr<ActorShadowHistory> actorPartHistory;
		std::array<Camera, 72> cameras;
		std::array<std::array<double, 3>, 2> eyes{};
		unsigned cameraCount = 0, eyeCount = 0;
		double sunSine = 0;
		bool interior = false;
		std::uint64_t sampledAt = 0;
		std::uint32_t frame = 0;
	};
	namespace
	{
		SnapshotPublication<Snapshot> snapshot;
		std::atomic_bool available{ false }, active{ false };
		bool conflict = false;
		std::string failure;
		using AppendFunction = void (*)(RE::BSCullingProcess*, RE::BSGeometry&, std::int32_t);
		AppendFunction appendOriginal = nullptr;
		using CollectionFunction = void (*)(RE::BSCullingProcess*, const RE::NiCamera*, RE::NiAVObject*, RE::NiVisibleArray*);
		CollectionFunction collectionOriginal = nullptr;
		using ProcessFunction = void (*)(RE::BSCullingProcess*, RE::NiAVObject*, std::int32_t);
		ProcessFunction processOriginal = nullptr;
		std::uintptr_t plainNodeVtable = 0;
		std::array<std::uintptr_t, 2> staticGeometryVtables{};
		std::atomic_bool subtreeAvailable{ false }, subtreeActive{ false };
		std::string subtreeFailure;
#ifdef DEVBENCH_BRIDGE_ENABLED
		std::atomic_uint64_t sunSkipped{ 0 }, torchSkipped{ 0 }, actorSkipped{ 0 }, pointDrawsTested{ 0 };
		std::atomic_uint64_t actorPartDrawsSkipped{ 0 }, flameHolderDrawsSkipped{ 0 };
		std::atomic_uint64_t subtreesTested{ 0 }, subtreesPruned{ 0 }, subtreeGeometriesSkipped{ 0 };
#endif
		struct Caster
		{
			bool actor = false, dynamic = true, protectedGeometry = true;
			const RE::NiAVObject* actorRoot = nullptr;
			RE::TESObjectREFR* actorReference = nullptr;
		};
		Caster Classify(const RE::BSGeometry& geometry)
		{
			Caster result;
			const auto& data = geometry.GetGeometryRuntimeData();
			const auto* property = data.shaderProperty.get();
			if (!property || !property->material)
				return result;
			using Flag = RE::BSShaderProperty::EShaderPropertyFlag;
			result.protectedGeometry = property->material->GetType() != RE::BSShaderMaterial::Type::kLighting ||
			                           property->GetControllers() != nullptr || geometry.GetControllers() != nullptr ||
			                           property->flags.any(Flag::kTreeAnim, Flag::kBillboard, Flag::kProjectedUV, Flag::kRefraction, Flag::kTempRefraction);
			if (result.protectedGeometry)
				return result;
			result.dynamic = data.skinInstance != nullptr || result.protectedGeometry ||
			                 netimmerse_cast<const RE::BSDynamicTriShape*>(&geometry) != nullptr;
			unsigned depthCounter = 0;
			for (const RE::NiAVObject* object = &geometry; object; object = object->parent) {
				result.dynamic |= object->GetControllers() != nullptr;
				if (auto* reference = Util::GetOwnUserData(object)) {
					result.actor = reference->IsActor();
					if (result.actor) {
						result.actorRoot = object;
						result.actorReference = reference;
					} else {
						const auto* base = reference->GetBaseObject();
						result.dynamic |= !base || (base->GetFormType() != RE::FormType::Static && base->GetFormType() != RE::FormType::Land);
					}
					return result;
				}
				if (++depthCounter >= 32)
					break;
			}
			result.dynamic = result.protectedGeometry = true;
			return result;
		}
		struct CasterCheck
		{
			Caster value;
			bool ready = false;
			const Caster& Get(const RE::BSGeometry& geometry)
			{
				if (!ready) {
					value = Classify(geometry);
					ready = true;
				}
				return value;
			}
		};
		std::shared_ptr<const Snapshot> CurrentSnapshot()
		{
			if (!active.load(std::memory_order_acquire) || !globals::state || globals::state->IsSaveLoadSafeModeActive())
				return {};
			thread_local SnapshotPublication<Snapshot>::Reader reader{ snapshot };
			const auto captured = reader.Acquire();
			const auto now = GetTickCount64();
			if (!captured || now < captured->sampledAt || now - captured->sampledAt > SnapshotMaxAgeMs)
				return {};
			return captured;
		}
		bool IsCurrent(const Snapshot* captured, std::uint64_t generation)
		{
			const auto now = GetTickCount64();
			return captured && snapshot.Generation() == generation && now >= captured->sampledAt && now - captured->sampledAt <= SnapshotMaxAgeMs;
		}
		struct CollectionScope
		{
			RE::BSCullingProcess* culler;
			CollectionScope* previous;
			std::shared_ptr<const Snapshot> captured;
			std::uint64_t generation;
			const Camera* camera = nullptr;
			static inline thread_local CollectionScope* current = nullptr;
			CollectionScope(RE::BSCullingProcess* process, const RE::NiCamera* nativeCamera) :
				culler(process), previous(std::exchange(current, this)), generation(snapshot.Generation())
			{
				captured = CurrentSnapshot();
				if (captured)
					for (unsigned index = 0; index < captured->cameraCount; ++index)
						if (captured->cameras[index].owner.get() == nativeCamera) {
							camera = &captured->cameras[index];
							break;
						}
			}
			~CollectionScope() { current = previous; }
			CollectionScope(const CollectionScope&) = delete;
			CollectionScope& operator=(const CollectionScope&) = delete;
		};
		void Collect(RE::BSCullingProcess* culler, const RE::NiCamera* camera, RE::NiAVObject* scene, RE::NiVisibleArray* visible)
		{
			if (!active.load(std::memory_order_acquire)) {
				collectionOriginal(culler, camera, scene, visible);
				return;
			}
			const CollectionScope scope{ culler, camera };
			collectionOriginal(culler, camera, scene, visible);
		}
		struct CollectionDemand
		{
			std::shared_ptr<const Snapshot> retained;
			const Snapshot* captured = nullptr;
			const Camera* camera = nullptr;
		};
		CollectionDemand ResolveCollection(const RE::BSCullingProcess& culler)
		{
			CollectionDemand result;
			if (!active.load(std::memory_order_acquire) || !globals::state || globals::state->IsSaveLoadSafeModeActive())
				return result;
			if (const auto* scope = CollectionScope::current; scope && scope->culler == &culler) {
				if (scope->camera && scope->camera->owner.get() == culler.camera && IsCurrent(scope->captured.get(), scope->generation)) {
					result.captured = scope->captured.get();
					result.camera = scope->camera;
				}
				return result;
			}
			// Direct native jobs without a collection scope retain the existing per-check ownership.
			result.retained = CurrentSnapshot();
			if (result.retained)
				for (unsigned index = 0; index < result.retained->cameraCount; ++index)
					if (result.retained->cameras[index].owner.get() == culler.camera) {
						result.captured = result.retained.get();
						result.camera = &result.retained->cameras[index];
						break;
					}
			return result;
		}
		std::shared_ptr<ActorShadowHistory> ActorPartHistoryFor(const Snapshot& captured, const std::shared_ptr<const Snapshot>& previous)
		{
			if (!captured.settings.ActorPartsEnabled())
				return {};
			if (previous && previous->settings == captured.settings && previous->scene.get() == captured.scene.get() &&
				previous->actorPartHistory && captured.frame >= previous->frame &&
				captured.sampledAt >= previous->sampledAt && captured.sampledAt - previous->sampledAt <= SnapshotMaxAgeMs)
				return previous->actorPartHistory;
			return std::make_shared<ActorShadowHistory>(ActorPartDistances(captured.settings));
		}
		bool BeyondActorPartDistance(const Snapshot& captured, const Caster& caster)
		{
			if (!captured.actorPartHistory || !caster.actorReference || caster.protectedGeometry)
				return false;
			const auto position = caster.actorReference->GetPosition();
			return captured.actorPartHistory->Beyond(caster.actorReference->GetHandle().native_handle(),
				{ position.x, position.y, position.z }, captured.eyes, captured.eyeCount, captured.sampledAt, captured.frame);
		}
		bool MatchesPointLight(const Camera& matched)
		{
			const auto* light = matched.pointOwner.get();
			return light && light->light && light->light.get() == matched.pointSource.get() &&
			       light->worldTranslate == matched.lightPosition && light->light->GetLightRuntimeData().radius.x == matched.lightRadius;
		}
		bool Skip(const Snapshot& captured, const Camera& matched, RE::BSGeometry& geometry, bool actorPart = false, CasterCheck* sharedCheck = nullptr)
		{
			Demand demand;
			demand.pass = matched.pass;
			demand.cascade = matched.cascade;
			demand.eyeCount = captured.eyeCount;
			demand.sunElevationSine = captured.sunSine;
			demand.interior = captured.interior;
			demand.radius = geometry.worldBound.radius;
			demand.actorPart = actorPart;
			CasterCheck localCheck;
			auto& check = sharedCheck ? *sharedCheck : localCheck;
			Caster caster;
			if (actorPart) {
				if (!PassMayCull(captured.settings, demand) || !captured.actorPartHistory ||
					!std::isfinite(demand.radius) || demand.radius <= 0 || demand.radius >= ShadowRadiusLimit(captured.settings, true, true) ||
					!geometry.GetGeometryRuntimeData().skinInstance)
					return false;
				caster = check.Get(geometry);
				// Observe nearby actors too, so returning inside the band clears every part's distance decision.
				if (!BeyondActorPartDistance(captured, caster))
					return false;
			}
			const std::array<double, 3> center{ geometry.worldBound.center.x, geometry.worldBound.center.y, geometry.worldBound.center.z };
			if (!BoundsMayCull(captured.settings, demand, center, captured.eyes))
				return false;
			if (matched.pass == Pass::Point && !MatchesPointLight(matched))
				return false;
			if (!actorPart)
				caster = check.Get(geometry);
			demand.actor = caster.actor;
			demand.dynamic = caster.dynamic;
			demand.protectedGeometry = caster.protectedGeometry;
			const auto minimumShadowRadius = demand.pass == Pass::Sun ? demand.radius / demand.sunElevationSine : demand.radius;
			if (!CasterMayCull(captured.settings, demand) || minimumShadowRadius >= ShadowRadiusLimit(captured.settings, demand.actor, actorPart))
				return false;
			std::array<double, 3> actorRoot{};
			if (caster.actorRoot) {
				const auto& point = caster.actorRoot->world.translate;
				actorRoot = { point.x, point.y, point.z };
			}
			const auto distance = [&](const std::array<double, 3>& position) {
				return SurfaceDistance(center, demand.radius, position, caster.actorRoot ? &actorRoot : nullptr);
			};
			for (unsigned i = 0; i < demand.eyeCount; ++i)
				demand.eyeDistance[i] = distance(captured.eyes[i]) - EyeDistanceMargin;
			if (demand.pass == Pass::Point) {
				demand.lightDistance = distance({ matched.lightPosition.x, matched.lightPosition.y, matched.lightPosition.z });
				demand.lightRadius = matched.lightRadius;
			}
			const bool skip = ShouldCull(captured.settings, demand);
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (skip) {
				if (actorPart)
					actorPartDrawsSkipped.fetch_add(1, std::memory_order_relaxed);
				else {
					(demand.pass == Pass::Sun ? sunSkipped : torchSkipped).fetch_add(1, std::memory_order_relaxed);
					if (demand.actor)
						actorSkipped.fetch_add(1, std::memory_order_relaxed);
				}
			}
#endif
			return skip;
		}
		void Append(RE::BSCullingProcess* culler, RE::BSGeometry& geometry, std::int32_t alphaGroup)
		{
			if (culler) {
				const auto demand = ResolveCollection(*culler);
				// Point-light collection also assigns illumination; only sun casters may be omitted here.
				if (demand.camera && demand.camera->pass == Pass::Sun && Skip(*demand.captured, *demand.camera, geometry))
					return;
			}
			appendOriginal(culler, geometry, alphaGroup);
		}
		bool HasEligibleCamera(const Snapshot& captured) noexcept
		{
			Demand demand;
			demand.eyeCount = captured.eyeCount;
			demand.sunElevationSine = captured.sunSine;
			demand.interior = captured.interior;
			demand.dynamic = false;
			// Keep the bounded camera order intact, including first-match identity semantics.
			return std::any_of(captured.cameras.begin(), captured.cameras.begin() + captured.cameraCount, [&](const Camera& camera) {
				if (camera.pass == Pass::Point && (captured.settings.skipFlameEnclosure || captured.settings.carriedLightNearCutoff))
					return true;
				demand.pass = camera.pass;
				demand.cascade = camera.cascade;
				demand.actorPart = true;
				demand.actor = true;
				if (PassMayCull(captured.settings, demand) && CasterMayCull(captured.settings, demand))
					return true;
				demand.actorPart = false;
				if (!PassMayCull(captured.settings, demand))
					return false;
				demand.actor = false;
				if (CasterMayCull(captured.settings, demand))
					return true;
				demand.actor = true;
				return CasterMayCull(captured.settings, demand);
			});
		}
		void CaptureLight(Snapshot& output, RE::BSShadowLight* light, Pass pass)
		{
			if (!light)
				return;
			const auto append = [&](const RE::NiPointer<RE::NiCamera>& camera, unsigned cascade) {
				if (!camera || output.cameraCount >= output.cameras.size())
					return;
				auto& target = output.cameras[output.cameraCount++];
				target.owner = camera;
				target.pass = pass;
				target.cascade = cascade;
				if (pass == Pass::Point) {
					target.pointOwner.reset(light);
					target.pointSource = light->light;
				}
				target.lightPosition = light->worldTranslate;
				if (light->light)
					target.lightRadius = light->light->GetLightRuntimeData().radius.x;
			};
			unsigned cascade = 0;
			if (globals::game::isVR) {
				for (const auto& descriptor : light->GetVRRuntimeData().shadowmapDescriptors) {
					if (descriptor.isEnabled)
						for (const auto& camera : descriptor.camera)
							append(camera, cascade);
					++cascade;
				}
			} else {
				for (const auto& descriptor : light->GetRuntimeData().shadowmapDescriptors) {
					if (descriptor.isEnabled)
						append(descriptor.camera, cascade);
					++cascade;
				}
			}
		}
		bool IsPlainNode(const RE::NiAVObject* object) noexcept
		{
			return *reinterpret_cast<const std::uintptr_t*>(object) == plainNodeVtable;
		}
		unsigned ProveSunSubtree(RE::NiAVObject* root, const SubtreePolicy::Bound& bound)
		{
			return SubtreePolicy::Prove(root, [&](RE::NiAVObject* object, const auto& enqueue) {
				using Visit = SubtreePolicy::Visit;
				const auto& nativeBound = object->worldBound;
				if (!SubtreePolicy::Contains(bound, { { nativeBound.center.x, nativeBound.center.y, nativeBound.center.z }, nativeBound.radius }) ||
					object->GetFlags().any(RE::NiAVObject::Flag::kAlwaysDraw, RE::NiAVObject::Flag::kPreProcessedNode))
					return Visit::Reject;
				if (!IsPlainNode(object)) {
					const auto vtable = *reinterpret_cast<const std::uintptr_t*>(object);
					if (std::ranges::find(staticGeometryVtables, vtable) == staticGeometryVtables.end())
						return Visit::Reject;
					const auto* geometry = object->AsGeometry();
					if (!geometry)
						return Visit::Reject;
					const auto caster = Classify(*geometry);
					return caster.actor || caster.dynamic || caster.protectedGeometry ? Visit::Reject : Visit::Geometry;
				}
				auto* node = static_cast<RE::NiNode*>(object);
				if (node->GetControllers())
					return Visit::Reject;
				const auto& children = node->GetChildren();
				const auto slots = children.free_idx(), count = children.size();
				const auto* data = children.begin();
				if (slots > children.capacity() || count > slots || slots > SubtreePolicy::MaximumObjects ||
					(children.capacity() && !Util::IsLikelyValidPointer(data)))
					return Visit::Reject;
				unsigned observed = 0;
				for (unsigned index = 0; index < slots; ++index) {
					if (auto* child = data[index].get()) {
						if (++observed > count || !Util::IsLikelyValidPointer(child) || child->parent != node)
							return Visit::Reject;
						enqueue(child);
					}
				}
				return observed == count ? Visit::Branch : Visit::Reject;
			});
		}
		bool CanPruneSunSubtree(const RE::BSCullingProcess& culler, RE::NiAVObject* root)
		{
			const auto radius = root->worldBound.radius;
			if (!Util::IsFinite(radius) || radius <= 0 || radius >= ObjectShadowRadius)
				return false;
			// Preserve native visibility updates, special frustums and alpha grouping.
			if (!culler.recurseToGeometry || !culler.useVirtualAppend || culler.cameraRelatedUpdates || culler.updateAccumulateFlag ||
				culler.doCustomCullPlanes || culler.isGroupingAlphas || culler.compoundFrustum || culler.portalGraphEntry ||
				culler.cullMode.get() != RE::BSCullingProcess::BSCPCullingType::kNormal)
				return false;
			const auto context = ResolveCollection(culler);
			const auto* captured = context.captured;
			if (!context.camera || !captured->settings.sun || !captured->settings.sunSubtreePruning)
				return false;
			const auto& camera = *context.camera;
			if (camera.pass != Pass::Sun || camera.cascade < 1)
				return false;
			const auto& nativeBound = root->worldBound;
			const auto bound = SubtreePolicy::Inflate({ { nativeBound.center.x, nativeBound.center.y, nativeBound.center.z }, nativeBound.radius });
			if (!bound)
				return false;
			Demand demand;
			demand.pass = Pass::Sun;
			demand.cascade = camera.cascade;
			demand.eyeCount = captured->eyeCount;
			demand.sunElevationSine = captured->sunSine;
			demand.radius = bound->radius;
			demand.dynamic = false;
			if (!BoundsMayCull(captured->settings, demand, bound->center, captured->eyes))
				return false;
			for (unsigned eye = 0; eye < demand.eyeCount; ++eye)
				demand.eyeDistance[eye] = SurfaceDistance(bound->center, bound->radius, captured->eyes[eye]) - EyeDistanceMargin;
			if (!ShouldCull(captured->settings, demand))
				return false;
#ifdef DEVBENCH_BRIDGE_ENABLED
			subtreesTested.fetch_add(1, std::memory_order_relaxed);
#endif
			const auto geometries = ProveSunSubtree(root, *bound);
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (geometries) {
				subtreesPruned.fetch_add(1, std::memory_order_relaxed);
				subtreeGeometriesSkipped.fetch_add(geometries, std::memory_order_relaxed);
			}
#endif
			return geometries != 0;
		}
		void Process(RE::BSCullingProcess* culler, RE::NiAVObject* object, std::int32_t alphaGroup)
		{
			if (subtreeActive.load(std::memory_order_acquire) && culler && object && IsPlainNode(object) && CanPruneSunSubtree(*culler, object))
				return;
			processOriginal(culler, object, alphaGroup);
		}
	}
	bool NeedsSunDrawScope()
	{
		const auto captured = CurrentSnapshot();
		return captured && captured->settings.ActorPartsEnabled() && captured->sunIdentity;
	}
	bool UseCarriedLightNearCutoff(RE::BSShadowLight* light)
	{
		const auto captured = CurrentSnapshot();
		if (!light || !captured || !captured->settings.carriedLightNearCutoff)
			return false;
		for (unsigned i = 0; i < captured->cameraCount; ++i) {
			const auto& camera = captured->cameras[i];
			if (camera.pass == Pass::Point && camera.pointOwner.get() == light)
				return std::isfinite(camera.lightRadius) && camera.lightRadius > 0 && MatchesPointLight(camera) && IsCarriedShadowLight(*light);
		}
		return false;
	}
	bool SkipShadowDraw(const RE::BSRenderPass* pass, std::uint32_t technique)
	{
		auto* scope = DrawScope::current;
		const auto* light = scope ? scope->light : nullptr;
		if (!light || !pass)
			return false;
		// Inactive or unknown light scopes leave queued render-pass state untouched.
		if (!active.load(std::memory_order_acquire) || !globals::state || globals::state->IsSaveLoadSafeModeActive())
			return false;
		const auto generation = snapshot.Generation();
		if (!scope->captured || scope->generation != generation) {
			scope->captured = CurrentSnapshot();
			scope->generation = generation;
			scope->cameraIndex = UINT32_MAX;
			scope->sun = scope->captured && scope->captured->sunIdentity == light;
			if (scope->captured && !scope->sun) {
				for (unsigned i = 0; i < scope->captured->cameraCount; ++i) {
					const auto& candidate = scope->captured->cameras[i];
					if (candidate.pass == Pass::Point && candidate.pointOwner.get() == light) {
						scope->cameraIndex = i;
						break;
					}
				}
			}
		}
		const auto* captured = scope->captured.get();
		if (!IsCurrent(captured, generation))
			return false;
		const bool sun = scope->sun;
		if (sun && !captured->settings.ActorPartsEnabled())
			return false;
		const Camera sunCamera{ .pass = Pass::Sun };
		const Camera* camera = sun ? &sunCamera : scope->cameraIndex < captured->cameraCount ? &captured->cameras[scope->cameraIndex] :
		                                                                                       nullptr;
		if (!camera || !pass->shader || !pass->geometry ||
			!VRShadowBatch::IsIsolatedShadowPass(pass->shader->shaderType.get() == RE::BSShader::Type::Utility,
				technique, pass->numLights, pass->numShadowLights))
			return false;
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (!sun)
			pointDrawsTested.fetch_add(1, std::memory_order_relaxed);
#endif
		if (!sun && captured->settings.skipFlameEnclosure && MatchesPointLight(*camera) &&
			ShouldSkipFlameHolder(*DrawScope::FlameHolder(), *camera->pointOwner.get(), *pass->geometry)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
			flameHolderDrawsSkipped.fetch_add(1, std::memory_order_relaxed);
#endif
			return true;
		}
		CasterCheck caster;
		return (!sun && Skip(*captured, *camera, *pass->geometry, false, &caster)) ||
		       (captured->settings.ActorPartsEnabled() && Skip(*captured, *camera, *pass->geometry, true, &caster));
	}
	void Install()
	{
		if (appendOriginal || conflict)
			return;
		conflict = GetModuleHandleW(L"SPS.dll") != nullptr;
		if (conflict) {
			logger::warn("[LightLimitFix] CSX native shadow culling disabled because SPS.dll is loaded; SPS retains its hooks");
			return;
		}
		try {
			REL::Relocation<std::uintptr_t> normal{ RE::VTABLE_BSCullingProcess[0] };
			appendOriginal = reinterpret_cast<AppendFunction>(reinterpret_cast<const std::uintptr_t*>(normal.address())[0x18]);
			normal.write_vfunc(0x18, &Append);
			available = true;
		} catch (const std::exception& error) {
			failure = error.what();
			logger::warn("[LightLimitFix] Native shadow culling unavailable: {}", failure);
		}
		if (!available.load())
			return;
		try {
			REL::Relocation<std::uintptr_t> normal{ RE::VTABLE_BSCullingProcess[0] };
			if (globals::game::isVR && (REL::Module::get().version() != SKSE::RUNTIME_VR_1_4_15 ||
										   *reinterpret_cast<const std::uintptr_t*>(normal.address() + 0x17 * sizeof(std::uintptr_t)) != REL::Module::get().base() + 0xD99E90))
				throw std::runtime_error("Unrecognized VR shadow collection entry");
			collectionOriginal = reinterpret_cast<CollectionFunction>(reinterpret_cast<const std::uintptr_t*>(normal.address())[0x17]);
			normal.write_vfunc(0x17, &Collect);
		} catch (const std::exception& error) {
			logger::warn("[LightLimitFix] Shadow collection context unavailable; retaining per-caster checks: {}", error.what());
		}
		try {
			REL::Relocation<std::uintptr_t> normal{ RE::VTABLE_BSCullingProcess[0] };
			if (globals::game::isVR && (REL::Module::get().version() != SKSE::RUNTIME_VR_1_4_15 ||
										   *reinterpret_cast<const std::uintptr_t*>(normal.address() + 0x16 * sizeof(std::uintptr_t)) != REL::Module::get().base() + 0xD99B60))
				throw std::runtime_error("Unrecognized VR shadow traversal entry");
			plainNodeVtable = REL::Relocation<std::uintptr_t>{ RE::VTABLE_NiNode[0] }.address();
			staticGeometryVtables = { REL::Relocation<std::uintptr_t>{ RE::VTABLE_BSTriShape[0] }.address(),
				REL::Relocation<std::uintptr_t>{ RE::VTABLE_BSSubIndexTriShape[0] }.address() };
			processOriginal = reinterpret_cast<ProcessFunction>(reinterpret_cast<const std::uintptr_t*>(normal.address())[0x16]);
			normal.write_vfunc(0x16, &Process);
			subtreeAvailable.store(true, std::memory_order_release);
		} catch (const std::exception& error) {
			subtreeFailure = error.what();
			logger::warn("[LightLimitFix] Sun-shadow subtree pruning unavailable: {}", subtreeFailure);
		}
	}
	void Update(const Settings& settings, bool featureEnabled)
	{
		subtreeActive.store(false, std::memory_order_release);
		if (!available.load() || !featureEnabled || !settings.Active() || !globals::game::smState || !globals::game::shadowState || !globals::state ||
			globals::state->IsSaveLoadSafeModeActive() || (globals::game::ui && globals::game::ui->GameIsPaused())) {
			active.store(false, std::memory_order_release);
			snapshot.Publish({});
			return;
		}
		try {
			auto captured = std::make_shared<Snapshot>();
			captured->settings = settings;
			captured->sampledAt = GetTickCount64();
			captured->frame = globals::state->frameCount;
			captured->eyeCount = globals::game::isVR ? 2 : 1;
			for (unsigned i = 0; i < captured->eyeCount; ++i) {
				const auto position = Util::GetEyePosition(i);
				captured->eyes[i] = { position.x, position.y, position.z };
				const auto view = Util::GetCameraData(i);
				if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z) ||
					!std::isfinite(view.projMatrixUnjittered._11) || view.projMatrixUnjittered._11 == 0 ||
					!std::isfinite(view.projMatrixUnjittered._22) || view.projMatrixUnjittered._22 == 0) {
					active.store(false, std::memory_order_release);
					snapshot.Publish({});
					return;
				}
			}
			auto* scene = globals::game::smState->shadowSceneNode[0];
			if (!scene) {
				active.store(false, std::memory_order_release);
				snapshot.Publish({});
				return;
			}
			captured->scene.reset(scene);
			if (settings.ActorPartsEnabled())
				captured->actorPartHistory = ActorPartHistoryFor(*captured, snapshot.Read());
			captured->interior = globals::game::smState->interior;
			auto& data = scene->GetRuntimeData();
			{
				const RE::BSSpinLockGuard lock{ data.lightQueueLock };
				if (const auto* sun = data.sunShadowDirLight) {
					const auto& direction = sun->GetShadowDirectionalLightRuntimeData().sunVector;
					const double length = std::hypot(double(direction.x), double(direction.y), double(direction.z));
					captured->sunSine = std::isfinite(length) && length > 0 ? std::abs(direction.z) / length : 0;
					CaptureLight(*captured, data.sunShadowDirLight, Pass::Sun);
					if (captured->cameraCount)
						captured->sunIdentity = data.sunShadowDirLight;
				}
				for (const auto& light : data.activeShadowLights)
					if (light && light.get() != data.sunShadowDirLight)
						CaptureLight(*captured, light.get(), Pass::Point);
			}
			if (!HasEligibleCamera(*captured)) {
				active.store(false, std::memory_order_release);
				snapshot.Publish({});
				return;
			}
			snapshot.Publish(std::move(captured));
			active.store(true, std::memory_order_release);
			subtreeActive.store(subtreeAvailable.load() && settings.sun && settings.sunSubtreePruning, std::memory_order_release);
		} catch (const std::exception& error) {
			active.store(false, std::memory_order_release);
			snapshot.Publish({});
			failure = error.what();
			available = false;
			logger::warn("[LightLimitFix] Native shadow culling suspended: {}", failure);
		}
	}
	void DrawSettings(Settings& settings, bool advanced)
	{
		const bool unavailable = conflict || !available.load();
		{
			const auto disabled = Util::DisableGuard(unavailable);
			MenuUI::SectionHeading("Shadow culling", "Native shadow maps; independent of contact shadows.");
		}
		if (conflict)
			Util::Text::WrappedWarning("SPS is active, so CSX native shadow culling is inactive. Disable SPS and restart the game to use CSX native shadow culling.");
		else if (!failure.empty())
			MenuUI::PageNotice("Native shadow culling is unavailable.", MenuUI::NoticeKind::Error, failure);
		SunShadowReuse::DrawSettings(settings.sunRedrawInterval);
		const auto disabled = Util::DisableGuard(unavailable);
		Util::Widgets::Checkbox("Sun shadows", &settings.sun);
		Util::AddTooltip("Skip tiny distant sun-shadow casters. Both VR eyes and long shadows near the horizon remain protected.");
		Util::Widgets::SliderFloat("Sun shadow distance", &settings.sunDistanceMeters, MinimumDistanceMeters, MaximumDistanceMeters, "%.0f m");
		Util::AddTooltip("Minimum distance from the caster's bound. Default: 20 m. The nearest sun cascade and an additional stereo movement margin remain protected.");
		ImGui::Spacing();
		Util::Widgets::Checkbox("Torch shadows", &settings.torch);
		Util::AddTooltip("Skip tiny distant torch/fire shadow casters. Objects close to a light and large projected shadows remain protected.");
		Util::Widgets::SliderFloat("Torch shadow distance", &settings.torchDistanceMeters, MinimumDistanceMeters, MaximumDistanceMeters, "%.0f m");
		Util::AddTooltip("Minimum distance from the caster's bound. Default: 15 m. Light magnification and an additional stereo movement margin can retain more shadows.");
		ImGui::Spacing();
		Util::Widgets::Checkbox("Skip a light's own flame holder", &settings.skipFlameEnclosure);
		Util::AddTooltip("Prevent a light's own holder from blocking its light. On by default, indoors and outdoors, independently of distance culling. Placed lights omit only small holders around or beneath their flame. Carried lights also omit rigid meshes belonging to the same actor when their bounding sphere encloses the light; skinned hands and bodies retain their shadows. Disable if a fixture or overlapping held mesh loses a wanted shadow.");
		Util::Widgets::Checkbox("Carried light near-shadow cutoff", &settings.carriedLightNearCutoff);
		Util::AddTooltip("Reduce hand and held-item self-shadowing around actor-carried point lights. Off by default. Removes shadow fragments within the smaller of 12 game units (17 cm) and 4.6875% of the light radius, including nearby walls or objects. Placed lights are unaffected. Changes apply without shader recompilation.");
		ImGui::Spacing();
		Util::Widgets::Checkbox("Distant NPC shadows", &settings.actors);
		Util::AddTooltip("Also omit distant NPC shadows. Characters and their texture detail stay visible.");
		Util::Widgets::SliderFloat("NPC distance", &settings.actorDistanceMeters, MinimumDistanceMeters, MaximumDistanceMeters, "%.0f m");
		Util::AddTooltip("Default: 50 m. Nearby actor roots and large projected shadows remain protected.");
		if (advanced) {
			ImGui::Spacing();
			{
				const auto subtreeDisabled = Util::DisableGuard(!subtreeAvailable.load());
				Util::Widgets::Checkbox("Prune sun-shadow groups", &settings.sunSubtreePruning);
				Util::AddTooltip("Experimental; off by default. Skip complete static groups only when their bounds and every child satisfy sun-shadow safeguards. Actors, animation, unknown nodes and the nearest cascade retain native traversal.");
			}
			if (!subtreeFailure.empty())
				MenuUI::PageNotice("Sun-shadow group pruning is unavailable.", MenuUI::NoticeKind::Error, subtreeFailure);
			Util::Widgets::Checkbox("Small actor part shadows", &settings.smallActorParts);
			Util::AddTooltip("Omit tiny skinned actor-part shadows only while drawing shadow maps. Separate cutoff and return distances reduce repeated switching; both eyes, nearby lights and large projected shadows remain protected. On by default.");
			Util::Widgets::SliderFloat("Small part radius", &settings.actorPartRadiusCentimeters, 0, MaximumActorPartRadiusCentimeters, "%.2f cm", ImGuiSliderFlags_AlwaysClamp);
			Util::AddTooltip("0 disables small actor-part shadow culling. Positive values set the maximum bounding-sphere radius of an eligible part and its projected shadow, not its diameter. Default: about 11.42 cm. Larger values allow more parts to qualify. Distance, both-eye, near-light and projected-size safeguards still apply.");
			if (Util::Widgets::SliderFloat("Small part cutoff distance", &settings.actorPartDistanceMeters, 0, MaximumDistanceMeters, "%.2f m", ImGuiSliderFlags_AlwaysClamp) && settings.actorPartDistanceMeters > 0)
				settings.actorPartReturnDistanceMeters = std::min(settings.actorPartReturnDistanceMeters, settings.actorPartDistanceMeters);
			Util::AddTooltip("0 disables small actor-part shadow culling without changing the return distance. Positive values start omitting eligible shadows beyond this actor distance, plus the fixed movement margin. Default: 7.14 m before the margin. A positive cutoff below the return distance also lowers the return distance. All three small-part sliders must be positive to enable this rule.");
			Util::Widgets::SliderFloat("Small part return distance", &settings.actorPartReturnDistanceMeters, 0, settings.actorPartDistanceMeters > 0 ? settings.actorPartDistanceMeters : MaximumDistanceMeters, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
			Util::AddTooltip("0 disables small actor-part shadow culling. Positive values restore shadows when the actor returns within this distance, plus the fixed movement margin. Default: 6.426 m before the margin. Equal positive cutoff and return distances remove the return band. All three small-part sliders must be positive to enable this rule.");
			if (settings.ActorPartsEnabled())
				ImGui::TextWrapped("With movement margin: cutoff %.2f m / return %.2f m. Other shadow safeguards may retain shadows.",
					settings.actorPartDistanceMeters + EyeDistanceMargin * MetersPerUnit, settings.actorPartReturnDistanceMeters + EyeDistanceMargin * MetersPerUnit);
			else
				ImGui::TextWrapped("Small actor-part culling is off. Enable its checkbox and set all three sliders above 0.");
			Util::Widgets::Checkbox("Indoor torches", &settings.interiorTorches);
			Util::AddTooltip("Allow torch, NPC and small actor-part shadow culling indoors. Near lights and large projected shadows remain protected.");
		}
	}
	nlohmann::json Status(const Settings& settings)
	{
		nlohmann::json result{ { "settings", settings }, { "available", available.load() }, { "spsConflict", conflict }, { "error", failure } };
		result["sunShadowReuse"] = SunShadowReuse::Status();
		const auto captured = snapshot.Read();
		result["active"] = active.load() && captured != nullptr;
		result["shadowCameras"] = captured ? captured->cameraCount : 0;
		result["eyes"] = captured ? captured->eyeCount : 0;
		result["subtreeAvailable"] = subtreeAvailable.load();
		result["subtreeError"] = subtreeFailure;
#ifdef DEVBENCH_BRIDGE_ENABLED
		result["subtreesTested"] = subtreesTested.load();
		result["subtreesPruned"] = subtreesPruned.load();
		result["subtreeGeometriesSkipped"] = subtreeGeometriesSkipped.load();
		result["sunSkipped"] = sunSkipped.load();
		result["torchSkipped"] = torchSkipped.load();
		result["pointDrawsTested"] = pointDrawsTested.load();
		result["actorPartDrawsSkipped"] = actorPartDrawsSkipped.load();
		result["flameHolderDrawsSkipped"] = flameHolderDrawsSkipped.load();
		result["npcSkipped"] = actorSkipped.load();
#endif
		return result;
	}
}
