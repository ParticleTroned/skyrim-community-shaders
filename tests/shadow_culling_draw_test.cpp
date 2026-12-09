#include "EngineFixes/VRShadowBatchPolicy.h"
#include "Features/LightLimitFix/ActorShadowHistory.h"
#include "Features/LightLimitFix/ShadowCullingDrawScope.h"
#include "Features/LightLimitFix/ShadowCullingPolicy.h"
#include "Features/LightLimitFix/ShadowCullingSnapshot.h"

#include <array>
#include <atomic>
#include <iostream>
#include <memory>
#include <source_location>
#include <stdexcept>
#include <thread>
#include <utility>

namespace RE
{
	class NiVisibleArray;
	template <class T>
	struct NiPointer
	{
		T* value = nullptr;
		T* get() const { return value; }
		T* operator->() const { return value; }
		explicit operator bool() const { return value != nullptr; }
	};
	struct NiPoint3
	{
		float x = 0, y = 0, z = 0;
		bool operator==(const NiPoint3&) const = default;
	};
	struct NiAVObject
	{
		struct
		{
			NiPoint3 translate;
		} world;
	};
	struct NiCamera
	{};
	struct ShadowSceneNode
	{};
	struct TESObjectREFR
	{
		NiPoint3 position;
		struct Handle
		{
			std::uint32_t value = 1;
			std::uint32_t native_handle() const { return value; }
		} handle;
		NiPoint3 GetPosition() const { return position; }
		Handle GetHandle() const { return handle; }
	};
	class NiLight
	{
	public:
		struct Data
		{
			NiPoint3 radius;
		} data;
		const Data& GetLightRuntimeData() const { return data; }
	};
	class BSShadowLight
	{
	public:
		NiPointer<NiLight> light;
		NiPoint3 worldTranslate;
	};
	class BSGeometry
	{
	public:
		struct
		{
			NiPoint3 center;
			float radius;
		} worldBound;
		bool actor = false, dynamic = false, protectedGeometry = false;
		NiAVObject* actorRoot = nullptr;
		unsigned lightAssignments = 0;
		TESObjectREFR* actorReference = nullptr;
		struct Data
		{
			void* skinInstance = nullptr;
		} data;
		const Data& GetGeometryRuntimeData() const { return data; }
	};
	struct BSCullingProcess
	{
		const NiCamera* camera = nullptr;
	};
	struct BSShader
	{
		enum class Type
		{
			Lighting,
			Utility
		};
		struct TypeValue
		{
			Type value = Type::Utility;
			mutable unsigned reads = 0;
			Type get() const
			{
				++reads;
				return value;
			}
		} shaderType;
	};
	class BSRenderPass
	{
	public:
		BSShader* shader = nullptr;
		BSGeometry* geometry = nullptr;
		std::uint8_t numLights = 0, numShadowLights = 0;
	};
}
namespace globals
{
	struct State
	{
		bool loading = false;
		bool IsSaveLoadSafeModeActive() const { return loading; }
	} testState;
	auto* state = &testState;
}
std::uint64_t clockMs = 1000;
std::uint64_t GetTickCount64() { return clockMs; }

namespace LightLimitFixDetail::ShadowCulling
{
#include "shadow_culling_state.h"
	unsigned classifyCalls = 0;
	Caster Classify(const RE::BSGeometry& geometry, bool worldObjects)
	{
		++classifyCalls;
		if (!geometry.GetGeometryRuntimeData().skinInstance && worldObjects)
			return { false, false, geometry.protectedGeometry };
		return { geometry.actor, geometry.dynamic, geometry.protectedGeometry, geometry.actorRoot, geometry.actor ? geometry.actorReference : nullptr, geometry.protectedGeometry };
	}
	bool carriedLightMatches = false;
	unsigned carriedLightCalls = 0;
	bool IsCarriedShadowLight(RE::BSShadowLight&) noexcept
	{
		++carriedLightCalls;
		return carriedLightMatches;
	}
	bool flameHolderMatches = false;
	unsigned flameHolderCalls = 0;
	bool ShouldSkipFlameHolder(FlameHolderContext&, RE::BSShadowLight&, const RE::BSGeometry&) noexcept
	{
		++flameHolderCalls;
		return flameHolderMatches;
	}
#include "shadow_culling_collection.h"
#include "shadow_culling_draw.h"
}
namespace C = LightLimitFixDetail::ShadowCulling;

void Require(bool condition, std::source_location location = std::source_location::current())
{
	if (!condition)
		throw std::runtime_error("Shadow draw regression at line " + std::to_string(location.line()));
}

void CheckActorPartHistory()
{
	C::ActorShadowHistory history(C::ActorPartDistances({}));
	std::array<std::array<double, 3>, 2> eyes{};
	const auto beyond = [&](std::uint32_t handle, double distance, std::uint64_t time = 1000) {
		return history.Beyond(handle, { distance + C::EyeDistanceMargin, 0, 0 }, eyes, 2, time, 0);
	};
	Require(!beyond(1, 475));
	Require(beyond(1, 501));
	Require(beyond(1, 475));
	Require(!beyond(1, 450));
	Require(!beyond(1, 475));
	Require(beyond(1, 501));
	Require(!beyond(2, 475));
	Require(!beyond(513, 475));
	Require(beyond(513, 501));
	Require(beyond(1, 475));
	Require(beyond(1, 501));
	Require(!beyond(1, 475, 1251));
	Require(beyond(1, 501, 1252));
	Require(!beyond(1, 475, 1251));
	Require(!beyond(0, 10000));
	Require(!beyond(1, std::numeric_limits<double>::quiet_NaN(), 1253));
	Require(!beyond(1, 475, 1254));
	eyes[1] = { 1500, 0, 0 };
	Require(!beyond(1, 1000, 1255));
	eyes = {};
	Require(!history.Beyond(1, { 2000, 0, 0 }, eyes, 0, 1256, 0));
	Require(!history.Beyond(1, { 2000, 0, 0 }, eyes, 3, 1257, 0));

	// Coarse clock ticks cannot order two frames with different eye positions.
	C::ActorShadowHistory ordered(C::ActorPartDistances({}));
	Require(ordered.Beyond(1, { 2000, 0, 0 }, eyes, 2, 1300, 10));
	eyes[1] = { 1500, 0, 0 };
	Require(!ordered.Beyond(1, { 2000, 0, 0 }, eyes, 2, 1300, 11));
	eyes = {};
	Require(!ordered.Beyond(1, { 2000, 0, 0 }, eyes, 2, 1300, 10));
	Require(!ordered.Beyond(1, { 987, 0, 0 }, eyes, 2, 1300, 11));
	Require(ordered.Beyond(513, { 2000, 0, 0 }, eyes, 2, 1550, 12));
	Require(ordered.Beyond(513, { 2000, 0, 0 }, eyes, 2, 1551, 13));
	Require(ordered.Beyond(1, { 2000, 0, 0 }, eyes, 2, 1551, 13));

	std::atomic_bool allCorrect{ true };
	std::array<std::thread, 4> workers;
	for (unsigned index = 0; index < workers.size(); ++index)
		workers[index] = std::thread([&, handle = 1 + index * 512] {
			for (unsigned i = 0; i < 1000; ++i)
				if (!beyond(handle, 1000, 1300))
					allCorrect = false;
		});
	for (auto& worker : workers)
		worker.join();
	Require(allCorrect);
	Require(beyond(1, 475, 1300));
	Require(!beyond(513, 475, 1300));

	for (bool parts : { false, true }) {
		const auto member = parts ? &C::Snapshot::actorPartHistory : &C::Snapshot::actorHistory;
		RE::ShadowSceneNode scene, otherScene;
		auto previous = std::make_shared<C::Snapshot>();
		previous->scene.value = &scene;
		previous->sampledAt = 1000;
		previous->frame = 20;
		previous.get()->*member = C::ActorHistoryFor(*previous, {}, parts);
		auto next = *previous;
		const auto preserved = [&] { return C::ActorHistoryFor(next, previous, parts) == previous.get()->*member; };
		Require(preserved());
		for (auto flag : { &C::Settings::pointLightFastPath, &C::Settings::worldObjects, &C::Settings::sun, &C::Settings::torch, &C::Settings::interiorTorches }) {
			next = *previous;
			next.settings.*flag = !(next.settings.*flag);
			Require(preserved());
		}
		for (auto threshold : { &C::Settings::sunRadiusLimit, &C::Settings::torchRadiusLimit, &C::Settings::sunAngularSize, &C::Settings::torchAngularSize }) {
			next = *previous;
			next.settings.*threshold *= 1.1;
			Require(preserved());
		}
		next = *previous;
		Require(C::ActorHistoryFor(next, {}, parts) != previous.get()->*member);
		next.frame += 1;
		Require(preserved());
		next.frame = previous->frame - 1;
		Require(!preserved());
		previous->frame = UINT32_MAX;
		next.frame = 0;
		Require(!preserved());
		previous->frame = 20;
		next = *previous;
		next.sampledAt += C::SnapshotMaxAgeMs + 1;
		Require(!preserved());
		next.sampledAt = previous->sampledAt - 1;
		Require(!preserved());
		next = *previous;
		next.scene.value = &otherScene;
		Require(!preserved());
		for (auto distance : { &C::Settings::actorDistanceMeters, &C::Settings::actorPartDistanceMeters, &C::Settings::actorPartReturnDistanceMeters }) {
			next = *previous;
			next.settings.*distance += 0.1f;
			Require(preserved() == (parts == (distance == &C::Settings::actorDistanceMeters)));
		}
		next = *previous;
		next.settings.actorPartRadiusCentimeters += 0.1f;
		Require(preserved());
		if (parts)
			for (auto setting : { &C::Settings::actorPartDistanceMeters, &C::Settings::actorPartReturnDistanceMeters, &C::Settings::actorPartRadiusCentimeters }) {
				next = *previous;
				next.settings.*setting = 0;
				Require(!C::ActorHistoryFor(next, previous, parts));
			}
		next = *previous;
		(parts ? next.settings.smallActorParts : next.settings.actors) = false;
		Require(!C::ActorHistoryFor(next, previous, parts));
	}

	C::ActorShadowHistory tuned(C::ActorPartDistances(C::Parse({ { "actorPartDistanceMeters", 20 }, { "actorPartReturnDistanceMeters", 10 } })));
	const auto tunedBeyond = [&](double meters) {
		return tuned.Beyond(1, { meters / C::MetersPerUnit + C::EyeDistanceMargin, 0, 0 }, eyes, 2, 2000, 1);
	};
	Require(!tunedBeyond(19));
	Require(tunedBeyond(21));
	Require(tunedBeyond(15));
	Require(!tunedBeyond(9));
	Require(!tunedBeyond(15));
}

void CheckDistantActorPolicy()
{
	RE::TESObjectREFR actor;
	RE::BSGeometry geometry{ { { 10000, 0, 0 }, 1000 } };
	geometry.actor = true;
	geometry.actorReference = &actor;
	geometry.data.skinInstance = &actor;
	C::Snapshot captured;
	captured.settings.sun = captured.settings.torch = captured.settings.interiorTorches = false;
	captured.interior = true;
	captured.eyeCount = 2;
	captured.sunSine = 1;
	captured.actorHistory = C::ActorHistoryFor(captured, {}, false);
	RE::NiLight source{ { { 10000, 0, 0 } } };
	RE::BSShadowLight light{ { &source }, { 10000, 0, 0 } };
	for (const auto pass : { C::Pass::Sun, C::Pass::Point }) {
		C::Camera camera{ {}, { &light }, { &source }, pass, 0, light.worldTranslate, 10000 };
		for (const auto [distance, culled] : { std::pair{ 47., false }, { 51., true }, { 47., true }, { 44., false }, { 47., false } }) {
			actor.position.x = static_cast<float>(distance / C::MetersPerUnit);
			Require(C::Skip(captured, camera, geometry) == culled);
		}
		actor.position.x = 10000;
		Require(C::Skip(captured, camera, geometry));
		captured.eyes[1] = { 9990, 0, 0 };
		Require(!C::Skip(captured, camera, geometry));
		captured.eyes = {};
		captured.settings.actors = false;
		Require(!C::Skip(captured, camera, geometry));
		captured.settings.actors = true;
		geometry.actorReference = nullptr;
		Require(!C::Skip(captured, camera, geometry));
		geometry.actorReference = &actor;
		geometry.worldBound.radius = std::numeric_limits<float>::quiet_NaN();
		Require(!C::Skip(captured, camera, geometry));
		geometry.worldBound.radius = 1000;
		captured.sunSine = 0;
		Require(C::Skip(captured, camera, geometry) == (pass == C::Pass::Point));
		captured.sunSine = 1;
		actor.position.x = std::numeric_limits<float>::quiet_NaN();
		Require(!C::Skip(captured, camera, geometry));
		actor.position.x = 10000;
		if (pass == C::Pass::Point) {
			source.data.radius.x += 1;
			Require(!C::Skip(captured, camera, geometry));
			source.data.radius.x -= 1;
			light.light.value = nullptr;
			Require(!C::Skip(captured, camera, geometry));
			light.light.value = &source;
			Require(C::Skip(captured, camera, geometry));
		}
	}
	captured.settings.actors = false;
	Require(!C::ActorHistoryFor(captured, {}, false));
}

void CheckPointLightFastDraws()
{
	RE::NiCamera camera;
	RE::NiLight source{ { { 10000, 0, 0 } } };
	RE::BSShadowLight light{ { &source }, { 20010, 0, 0 } };
	RE::TESObjectREFR actor{ { 20000, 0, 0 } };
	RE::BSGeometry geometry{ { { 20000, 0, 0 }, 40 } };
	RE::BSShader shader;
	RE::BSRenderPass pass{ &shader, &geometry };
	const auto technique = VRShadowBatch::kUtilityTechniqueStart + VRShadowBatch::kRenderShadowmap;
	const auto draw = [&](bool enabled, bool actors = true, bool validLight = true, bool closeSecondEye = false) {
		auto captured = std::make_shared<C::Snapshot>();
		captured->settings.pointLightFastPath = enabled;
		captured->settings.skipFlameEnclosure = false;
		captured->settings.actors = actors;
		captured->sampledAt = clockMs;
		captured->frame = 1;
		captured->eyeCount = 2;
		if (closeSecondEye)
			captured->eyes[1] = { geometry.worldBound.center.x, geometry.worldBound.center.y, geometry.worldBound.center.z };
		captured->cameraCount = 1;
		captured->actorPartHistory = std::make_shared<C::ActorShadowHistory>(C::ActorPartDistances(captured->settings));
		captured->cameras[0] = { { &camera }, { &light }, { validLight ? &source : nullptr }, C::Pass::Point, 0, light.worldTranslate, 10000 };
		C::snapshot.Publish(captured);
		C::active = true;
		C::classifyCalls = 0;
		const C::DrawScope scope{ &light };
		const bool culled = C::SkipShadowDraw(&pass, technique);
		return std::pair{ culled, captured };
	};
#ifdef DEVBENCH_BRIDGE_ENABLED
	const auto initialKeeps = C::pointLightFastKeeps.load();
#endif
	for (bool enabled : { false, true }) {
		Require(!draw(enabled).first && C::classifyCalls == (enabled ? 0u : 1u));
		Require(!draw(enabled, true, false).first && C::classifyCalls == 0);
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	Require(C::pointLightFastKeeps.load() == initialKeeps + 1);
#endif
	{
		auto captured = std::make_shared<C::Snapshot>(*draw(true).second);
		captured->settings.skipFlameEnclosure = true;
		C::snapshot.Publish(captured);
		C::flameHolderMatches = true;
		C::classifyCalls = 0;
		const C::DrawScope scope{ &light };
		Require(C::SkipShadowDraw(&pass, technique) && C::classifyCalls == 0);
		C::flameHolderMatches = false;
	}
	light.worldTranslate = {};
	for (bool enabled : { false, true }) {
		Require(draw(enabled).first && C::classifyCalls == 1);
		Require(!draw(enabled, true, true, true).first && C::classifyCalls == 0);
	}
	// Rigid actor attachments follow ordinary object thresholds, as in SPS.
	light.worldTranslate.x = 17960;
	geometry.actor = true;
	for (bool enabled : { false, true })
		Require(!draw(enabled).first && C::classifyCalls == (enabled ? 0u : 1u));
	geometry.actorReference = &actor;
	geometry.data.skinInstance = &actor;
	geometry.worldBound.radius = 4;
	light.worldTranslate.x = 20004;
	for (bool enabled : { false, true }) {
		const auto [culled, captured] = draw(enabled);
		Require(!culled && C::classifyCalls == 1);
		Require(captured->actorPartHistory->Beyond(1, { 475 + C::EyeDistanceMargin, 0, 0 },
			captured->eyes, 2, clockMs + 1, 2));
	}
	C::snapshot.Publish({});
	C::active = false;
}

void CheckActorPartDraws()
{
	RE::NiCamera sunCamera, pointCamera;
	RE::NiLight source{ { { 1000, 0, 0 } } };
	RE::BSShadowLight light{ { &source }, {} }, sun, unknown;
	RE::TESObjectREFR actor{ { 2000, 0, 0 } };
	RE::BSGeometry geometry{ { { 2000, 0, 0 }, 4 } };
	geometry.actor = true;
	geometry.actorReference = &actor;
	geometry.data.skinInstance = &actor;
	RE::BSShader shader;
	RE::BSRenderPass pass{ &shader, &geometry };
	const auto technique = VRShadowBatch::kUtilityTechniqueStart + VRShadowBatch::kRenderShadowmap;
	C::Snapshot desired;
	desired.settings.sun = desired.settings.torch = desired.settings.actors = desired.settings.smallActorParts = desired.settings.skipFlameEnclosure = false;
	desired.sunIdentity = &sun;
	desired.eyeCount = 2;
	desired.sunSine = 1;
	desired.cameraCount = 2;
	desired.cameras[0] = { { &sunCamera }, {}, {}, C::Pass::Sun };
	desired.cameras[1] = { { &pointCamera }, { &light }, { &source }, C::Pass::Point, 0, light.worldTranslate, 1000 };
	std::shared_ptr<const C::Snapshot> captured;
	const auto publish = [&] {
		auto next = std::make_shared<C::Snapshot>(desired);
		next->sampledAt = ++clockMs;
		next->frame = captured ? captured->frame + 1 : 1;
		next->actorPartHistory = C::ActorHistoryFor(*next, captured, true);
		captured = std::move(next);
		C::snapshot.Publish(captured);
	};
	const auto draw = [&](RE::BSShadowLight* owner) {
		const C::DrawScope scope{ owner == &sun && !C::NeedsSunDrawScope() ? nullptr : owner };
		return C::SkipShadowDraw(&pass, technique);
	};
	C::active = true;
	publish();
	Require(!C::NeedsSunDrawScope());
	Require(!draw(&sun) && !draw(&light));
	desired.settings.smallActorParts = true;
	publish();
	Require(C::NeedsSunDrawScope());
	Require(draw(&sun) && draw(&light));
	Require(!draw(nullptr) && !draw(&unknown));
	C::appendOriginal = [](RE::BSCullingProcess*, RE::BSGeometry& object, std::int32_t) { ++object.lightAssignments; };
	for (auto* camera : { &sunCamera, &pointCamera }) {
		RE::BSCullingProcess culler{ camera };
		C::Append(&culler, geometry, 0);
	}
	Require(geometry.lightAssignments == 2);

	// All eligible parts follow the reference position, including animation on the far side of the band.
	actor.position.x = 1013;
	Require(draw(&sun));
	actor.position.x = 990;
	geometry.worldBound.center.x = 2100;
	Require(draw(&light));
	actor.position.x = 961;
	Require(!draw(&sun));
	actor.position.x = 990;
	Require(!draw(&light));
	actor.position.x = 2000;
	Require(draw(&sun));
	actor.position.x = 990;
	actor.handle.value = 2;
	Require(!draw(&sun));
	actor.position.x = 2000;

	// A delayed draw from the same clock tick cannot re-arm a newer frame's return band.
	const auto delayed = captured;
	auto newer = std::make_shared<C::Snapshot>(*captured);
	++newer->frame;
	captured = std::move(newer);
	C::snapshot.Publish(captured);
	actor.position.x = 961;
	Require(!draw(&sun));
	actor.position.x = 2000;
	Require(!C::Skip(*delayed, delayed->cameras[0], geometry, true));
	actor.position.x = 990;
	Require(!draw(&sun));
	actor.position.x = 2000;

	// A settings change must reach the draw policy and discard the previous return band.
	desired.settings.actorPartDistanceMeters = 30;
	desired.settings.actorPartReturnDistanceMeters = 5;
	publish();
	Require(!draw(&sun) && !draw(&light));
	desired.settings.actorPartDistanceMeters = 10;
	publish();
	Require(draw(&sun) && draw(&light));
	desired.settings.actorPartReturnDistanceMeters = 10;
	actor.position.x = 1100;
	publish();
	Require(!draw(&sun) && !draw(&light));
	desired.settings.actorPartDistanceMeters = C::DefaultActorPartDistanceMeters;
	desired.settings.actorPartReturnDistanceMeters = C::DefaultActorPartReturnDistanceMeters;
	actor.position.x = 2000;
	publish();

	for (auto member : { &C::Settings::actorPartDistanceMeters, &C::Settings::actorPartReturnDistanceMeters, &C::Settings::actorPartRadiusCentimeters }) {
		const auto original = desired.settings.*member;
		desired.settings.*member = 0;
		publish();
		Require(!C::NeedsSunDrawScope() && !draw(&sun) && !draw(&light));
		Require(!captured->actorPartHistory);
		desired.settings.*member = original;
		publish();
		Require(C::NeedsSunDrawScope() && draw(&sun) && draw(&light));
	}
	desired.settings.actorPartRadiusCentimeters = 5;
	publish();
	Require(!draw(&sun) && !draw(&light));
	desired.settings.actorPartRadiusCentimeters = 20;
	geometry.worldBound.radius = 8;
	publish();
	Require(draw(&sun) && draw(&light));
	desired.settings.actorPartRadiusCentimeters = C::DefaultActorPartRadiusCentimeters;
	geometry.worldBound.radius = 4;
	publish();

	for (auto* owner : { &sun, &light }) {
		geometry.actor = false;
		Require(!draw(owner));
		geometry.actor = true;
		geometry.data.skinInstance = nullptr;
		Require(!draw(owner));
		geometry.data.skinInstance = &actor;
		geometry.protectedGeometry = true;
		Require(!draw(owner));
		geometry.protectedGeometry = false;
		geometry.worldBound.radius = 8;
		Require(!draw(owner));
		geometry.worldBound.radius = std::numeric_limits<float>::quiet_NaN();
		Require(!draw(owner));
		geometry.worldBound.radius = 4;
		shader.shaderType.value = RE::BSShader::Type::Lighting;
		Require(!draw(owner));
		shader.shaderType.value = RE::BSShader::Type::Utility;
		pass.numLights = 1;
		Require(!draw(owner));
		pass.numLights = 0;
		Require(draw(owner));
	}
	desired.eyes[1] = { 1950, 0, 0 };
	publish();
	Require(!draw(&sun) && !draw(&light));
	desired.eyes = {};
	desired.sunSine = 0.2;
	publish();
	Require(!draw(&sun));
	desired.sunSine = 1;
	desired.interior = true;
	desired.settings.interiorTorches = false;
	publish();
	Require(!draw(&light) && draw(&sun));
	desired.settings.interiorTorches = true;
	desired.cameras[1].lightRadius = source.data.radius.x = 10000;
	publish();
	Require(!draw(&light));
	desired.cameras[1].lightRadius = source.data.radius.x = 1000;
	desired.cameras[1].lightPosition = light.worldTranslate = { 2090, 0, 0 };
	publish();
	Require(!draw(&light));
	light.worldTranslate.x += 1;
	Require(!draw(&light));
	globals::state->loading = true;
	Require(!draw(&sun));
	globals::state->loading = false;
	clockMs += C::SnapshotMaxAgeMs + 1;
	Require(!draw(&sun));
#ifdef DEVBENCH_BRIDGE_ENABLED
	Require(C::actorPartDrawsSkipped.load() > 0);
#endif
	C::snapshot.Publish({});
	C::active = false;
}

void CheckFlameHolderDraws()
{
	RE::NiCamera camera;
	RE::NiLight source{ { { 1000, 0, 0 } } };
	RE::BSShadowLight light{ { &source }, {} };
	RE::BSGeometry geometry{ { {}, 5 } };
	RE::BSShader shader;
	RE::BSRenderPass pass{ &shader, &geometry };
	auto captured = std::make_shared<C::Snapshot>();
	captured->sampledAt = clockMs;
	captured->eyeCount = 2;
	captured->cameraCount = 1;
	captured->settings.sun = captured->settings.torch = captured->settings.actors = captured->settings.smallActorParts = false;
	captured->settings.interiorTorches = false;
	captured->interior = true;
	captured->cameras[0] = { { &camera }, { &light }, { &source }, C::Pass::Point, 0, {}, 1000 };
	C::snapshot.Publish(captured);
	C::active = C::flameHolderMatches = true;
	const auto technique = VRShadowBatch::kUtilityTechniqueStart + VRShadowBatch::kRenderShadowmap;
	C::flameHolderCalls = 0;
	Require(!C::SkipShadowDraw(&pass, technique) && C::flameHolderCalls == 0);
	{
		const C::DrawScope scope{ &light };
		Require(C::SkipShadowDraw(&pass, technique) && C::flameHolderCalls == 1);
		for (const bool shadowLights : { false, true }) {
			(shadowLights ? pass.numShadowLights : pass.numLights) = 1;
			Require(!C::SkipShadowDraw(&pass, technique) && C::flameHolderCalls == 1);
			pass.numLights = pass.numShadowLights = 0;
		}
		light.worldTranslate.x = 1;
		Require(!C::SkipShadowDraw(&pass, technique) && C::flameHolderCalls == 1);
		light.worldTranslate.x = 0;
		auto disabled = std::make_shared<C::Snapshot>(*captured);
		disabled->settings.skipFlameEnclosure = false;
		C::snapshot.Publish(disabled);
		Require(!C::SkipShadowDraw(&pass, technique) && C::flameHolderCalls == 1);
	}
	C::flameHolderMatches = false;
	C::active = false;
	C::snapshot.Publish({});
}

void CheckCarriedLightCutoff()
{
	RE::NiCamera camera;
	RE::NiLight source{ { { 1000, 0, 0 } } }, otherSource;
	RE::BSShadowLight light{ { &source }, {} }, otherLight;
	auto captured = std::make_shared<C::Snapshot>();
	captured->sampledAt = clockMs;
	captured->cameraCount = 1;
	captured->cameras[0] = { { &camera }, { &light }, { &source }, C::Pass::Point, 0, {}, 1000 };
	C::snapshot.Publish(captured);
	C::active = C::carriedLightMatches = true;
	C::carriedLightCalls = 0;
	Require(!C::UseCarriedLightNearCutoff(&light) && C::carriedLightCalls == 0);
	auto enabled = std::make_shared<C::Snapshot>(*captured);
	enabled->settings.carriedLightNearCutoff = true;
	C::snapshot.Publish(enabled);
	Require(!C::UseCarriedLightNearCutoff(nullptr) && !C::UseCarriedLightNearCutoff(&otherLight));
	Require(C::carriedLightCalls == 0);
	Require(C::UseCarriedLightNearCutoff(&light) && C::carriedLightCalls == 1);
	C::carriedLightMatches = false;
	Require(!C::UseCarriedLightNearCutoff(&light));
	C::carriedLightMatches = true;
	light.light.value = &otherSource;
	const auto calls = C::carriedLightCalls;
	Require(!C::UseCarriedLightNearCutoff(&light) && C::carriedLightCalls == calls);
	light.light.value = &source;
	light.worldTranslate.x = 1;
	Require(!C::UseCarriedLightNearCutoff(&light));
	light.worldTranslate.x = 0;
	clockMs += C::SnapshotMaxAgeMs + 1;
	Require(!C::UseCarriedLightNearCutoff(&light));
	clockMs -= C::SnapshotMaxAgeMs + 1;
	globals::state->loading = true;
	Require(!C::UseCarriedLightNearCutoff(&light));
	globals::state->loading = false;
	C::active = false;
	Require(!C::UseCarriedLightNearCutoff(&light));
	C::snapshot.Publish({});
}

void CheckPassContexts()
{
	RE::NiCamera camera, otherCamera;
	RE::NiLight source{ { { 10000, 0, 0 } } };
	RE::BSShadowLight light{ { &source }, { 1000, 0, 0 } };
	RE::BSGeometry geometry{ { { 10000, 0, 0 }, 1 } };
	RE::BSCullingProcess culler{ &camera };
	auto captured = std::make_shared<C::Snapshot>();
	captured->sampledAt = clockMs;
	captured->eyeCount = 2;
	captured->sunSine = 1;
	captured->cameraCount = 1;
	captured->cameras[0] = { { &camera }, { &light }, { &source }, C::Pass::Sun, 1, light.worldTranslate, 10000 };
	C::snapshot.Publish(captured);
	C::active = true;
	C::appendOriginal = [](RE::BSCullingProcess*, RE::BSGeometry& object, std::int32_t) { ++object.lightAssignments; };
	{
		const C::CollectionScope scope{ &culler, &camera };
		const auto owners = captured.use_count();
		for (unsigned i = 0; i < 100; ++i) {
			const auto demand = C::ResolveCollection(culler);
			Require(!demand.retained && demand.captured == captured.get() && demand.camera == &captured->cameras[0]);
			C::Append(&culler, geometry, 0);
			Require(captured.use_count() == owners && geometry.lightAssignments == 0);
		}
		C::collectionOriginal = [](RE::BSCullingProcess*, const RE::NiCamera*, RE::NiAVObject*, RE::NiVisibleArray*) {
			Require(C::CollectionScope::current->camera == nullptr);
			throw 1;
		};
		try {
			C::Collect(&culler, &otherCamera, nullptr, nullptr);
		} catch (int) {}
		Require(C::CollectionScope::current == &scope);
		{
			const C::CollectionScope unknown{ &culler, &otherCamera };
			C::Append(&culler, geometry, 0);
			Require(geometry.lightAssignments == 1);
		}
		culler.camera = &otherCamera;
		Require(!C::ResolveCollection(culler).camera);
		culler.camera = &camera;
		C::snapshot.Publish({});
		Require(!C::ResolveCollection(culler).camera);
	}
	Require(!C::CollectionScope::current && captured.use_count() == 1);
	captured->cameras[0].pass = C::Pass::Point;
	captured->settings.actors = false;
	captured->actorPartHistory = std::make_shared<C::ActorShadowHistory>(C::ActorPartDistances(captured->settings));
	RE::TESObjectREFR actor{ { 10000, 0, 0 } };
	geometry.actor = geometry.dynamic = true;
	geometry.actorReference = &actor;
	geometry.data.skinInstance = &geometry;
	RE::BSShader shader;
	RE::BSRenderPass pass{ &shader, &geometry };
	C::snapshot.Publish(captured);
	{
		const C::DrawScope scope{ &light };
		C::classifyCalls = 0;
		const auto technique = VRShadowBatch::kUtilityTechniqueStart + VRShadowBatch::kRenderShadowmap;
		Require(C::SkipShadowDraw(&pass, technique) && C::classifyCalls == 1);
		const auto owners = captured.use_count();
		Require(C::SkipShadowDraw(&pass, technique) && C::classifyCalls == 2 && captured.use_count() == owners);
		C::snapshot.Publish({});
		Require(!C::SkipShadowDraw(&pass, technique));
	}
	Require(captured.use_count() == 1);
	C::active = false;
}

int main()
{
	try {
		CheckFlameHolderDraws();
		CheckCarriedLightCutoff();
		CheckPassContexts();
		CheckActorPartHistory();
		CheckDistantActorPolicy();
		CheckPointLightFastDraws();
		CheckActorPartDraws();
		RE::NiCamera camera;
		RE::NiLight source{ { { 10000, 0, 0 } } };
		RE::BSShadowLight light{ { &source }, { 1000, 0, 0 } }, otherLight;
		RE::BSGeometry geometry{ { { 10000, 0, 0 }, 1 } };
		RE::TESObjectREFR actorReference{ { 10000, 0, 0 } };
		geometry.actorReference = &actorReference;
		RE::BSShader shader;
		RE::BSRenderPass pass{ &shader, &geometry };
		RE::BSCullingProcess culler{ &camera };
		const auto shadowTechnique = VRShadowBatch::kUtilityTechniqueStart + VRShadowBatch::kRenderShadowmap;
		auto captured = std::make_shared<C::Snapshot>();
		captured->sampledAt = clockMs;
		captured->eyeCount = 2;
		captured->cameraCount = 1;
		captured->sunSine = 1;
		captured->cameras[0] = { { &camera }, { &light }, { &source }, C::Pass::Point, 1, light.worldTranslate, 10000 };
		C::snapshot.Publish(captured);
		C::active = true;
		C::appendOriginal = [](RE::BSCullingProcess*, RE::BSGeometry& object, std::int32_t group) {
			Require(group == 3);
			++object.lightAssignments;
		};
		const auto requireNoShaderRead = [&] {
			const auto reads = shader.shaderType.reads;
			Require(!C::SkipShadowDraw(&pass, shadowTechnique));
			Require(shader.shaderType.reads == reads);
		};

		// Both ordinary and actor casters keep native light assignment even when their shadow is culled.
		for (const bool actor : { false, true }) {
			geometry.actor = actor;
			geometry.data.skinInstance = actor ? &geometry : nullptr;
			captured->actorHistory = C::ActorHistoryFor(*captured, {}, false);
			Require(C::Skip(*captured, captured->cameras[0], geometry));
			const auto assignments = geometry.lightAssignments;
			C::Append(&culler, geometry, 3);
			Require(geometry.lightAssignments == assignments + 1);
			Require(!C::SkipShadowDraw(&pass, shadowTechnique));
			{
				const C::DrawScope scope{ &light };
				Require(C::SkipShadowDraw(&pass, shadowTechnique));
			}
			Require(!C::SkipShadowDraw(&pass, shadowTechnique));
		}
		geometry.actor = false;
		geometry.data.skinInstance = nullptr;
		{
			const C::DrawScope scope{ &light };
			shader.shaderType.value = RE::BSShader::Type::Lighting;
			Require(!C::SkipShadowDraw(&pass, shadowTechnique));
			shader.shaderType.value = RE::BSShader::Type::Utility;
			for (const auto technique : { 0u, VRShadowBatch::kUtilityTechniqueStart - 1,
					 VRShadowBatch::kUtilityTechniqueStart + (1u << 13), VRShadowBatch::kUtilityTechniqueStart + (1u << 21) })
				Require(!C::SkipShadowDraw(&pass, technique));
			pass.numLights = 1;
			Require(!C::SkipShadowDraw(&pass, shadowTechnique));
			pass.numLights = 0;
			pass.numShadowLights = 1;
			Require(!C::SkipShadowDraw(&pass, shadowTechnique));
			pass.numShadowLights = 0;
			Require(!C::SkipShadowDraw(nullptr, shadowTechnique));
			pass.geometry = nullptr;
			Require(!C::SkipShadowDraw(&pass, shadowTechnique));
			pass.geometry = &geometry;
			pass.shader = nullptr;
			Require(!C::SkipShadowDraw(&pass, shadowTechnique));
			pass.shader = &shader;

			for (auto* nestedLight : { static_cast<RE::BSShadowLight*>(nullptr), &otherLight }) {
				try {
					const C::DrawScope nested{ nestedLight };
					requireNoShaderRead();
					throw 1;
				} catch (int) {}
				Require(C::SkipShadowDraw(&pass, shadowTechnique));
			}
			bool workerKept = false;
			std::thread worker([&] { workerKept = !C::SkipShadowDraw(&pass, shadowTechnique); });
			worker.join();
			Require(workerKept);

			C::active = false;
			requireNoShaderRead();
			C::active = true;
			globals::state->loading = true;
			requireNoShaderRead();
			globals::state->loading = false;
			globals::state = nullptr;
			requireNoShaderRead();
			globals::state = &globals::testState;
			clockMs += 251;
			requireNoShaderRead();
			clockMs = captured->sampledAt - 1;
			requireNoShaderRead();
			clockMs = captured->sampledAt;
			light.worldTranslate.x += 1;
			Require(!C::SkipShadowDraw(&pass, shadowTechnique));
			light.worldTranslate.x -= 1;
			source.data.radius.x += 1;
			Require(!C::SkipShadowDraw(&pass, shadowTechnique));
			source.data.radius.x -= 1;
			light.light.value = nullptr;
			Require(!C::SkipShadowDraw(&pass, shadowTechnique));
			light.light.value = &source;

			auto closeEye = std::make_shared<C::Snapshot>(*captured);
			closeEye->eyes[1] = { 9999, 0, 0 };
			C::snapshot.Publish(closeEye);
			Require(!C::SkipShadowDraw(&pass, shadowTechnique));
			C::snapshot.Publish({});
			requireNoShaderRead();
			C::snapshot.Publish(captured);
			Require(C::SkipShadowDraw(&pass, shadowTechnique));
		}

		// Ordinary sun filtering remains a collection policy and never inherits the point-draw context.
		auto sun = std::make_shared<C::Snapshot>(*captured);
		sun->cameras[0].pass = C::Pass::Sun;
		C::snapshot.Publish(sun);
		const auto assignments = geometry.lightAssignments;
		C::Append(&culler, geometry, 3);
		Require(geometry.lightAssignments == assignments);
		{
			const C::DrawScope scope{ &light };
			requireNoShaderRead();
		}
		C::active = false;
		C::Append(&culler, geometry, 3);
		Require(geometry.lightAssignments == assignments + 1);
		std::cout << "Shadow collection, actor-part history and draw routing passed\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
