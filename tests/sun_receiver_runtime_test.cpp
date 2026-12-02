#include "EngineFixes/SunReceiverPolicy.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "EngineFixes/SunReceiverLog.h"
#endif
#include <array>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>

namespace RE
{
	struct NiPoint3
	{
		float x{}, y{}, z{};
	};
	struct NiAVObject
	{
		struct Transform
		{
			NiPoint3 translate;
		} world;
		NiAVObject* parent{};
	};
	struct BSGeometry : NiAVObject
	{
		struct Bound
		{
			NiPoint3 center{ 109, 0, 0 };
			float radius = 10;
		} worldBound;
		std::string name = "receiver";
	};
	struct BSShaderProperty
	{
		enum class EShaderPropertyFlag : std::uint64_t
		{
			kReceiveShadows = 1 << 8
		};
		struct RenderPassArray
		{};
	};
	struct BSShaderPropertyLightData
	{
		std::uint32_t activeLightMask = 2;
	};
	struct BSLightingShaderProperty
	{
		struct Flags
		{
			std::uint64_t value = SunShadowReceiver::Policy::ReceiveShadows;
			std::uint64_t underlying() const { return value; }
		} flags;
		BSShaderPropertyLightData* lightData{};
	};
	struct BSShaderAccumulator
	{
		NiAVObject* camera{};
	};
	struct BSShadowLight
	{};
	struct BSShadowDirectionalLight : BSShadowLight
	{};
	struct ShadowSceneNode
	{
		struct Data
		{
			BSShadowDirectionalLight* sunShadowDirLight{};
			struct Lights
			{
				std::array<BSShadowLight*, 40> values{};
				mutable unsigned reads{};
				std::uint32_t count = 40;
				const auto* data() const
				{
					++reads;
					return values.data();
				}
				std::uint32_t size() const { return count; }
			} shadowLightsAccum;
		} data;
		const Data& GetRuntimeData() const { return data; }
	};
	struct ShaderState
	{
		bool interior{};
		ShadowSceneNode* shadowSceneNode[1]{};
	};
}
namespace globals
{
	struct State
	{
		std::atomic_uint32_t frameCountAtomic{};
		bool safeMode{};
		unsigned queries{};
		void (*onQuery)(){};
		bool IsSaveLoadSafeModeActive()
		{
			++queries;
			if (onQuery)
				onQuery();
			return safeMode;
		}
	};
	State* state{};
	namespace game
	{
		RE::ShaderState* smState{};
		bool isVR{};
	}
}
#ifdef DEVBENCH_BRIDGE_ENABLED
namespace spdlog
{
	struct logger
	{};
}
using PTP_TIMER = void*;
namespace Util
{
	struct Reference
	{
		std::uint32_t GetFormID() const { return 0; }
	};
	const Reference* GetOwnUserData(const RE::NiAVObject*) { return nullptr; }
}
#endif
namespace SunShadowReceiver
{
	using PassFunction = RE::BSShaderProperty::RenderPassArray* (*)(RE::BSLightingShaderProperty*, RE::BSGeometry*, std::uint32_t, RE::BSShaderAccumulator*);
	namespace
	{
#include "sun_receiver_state_under_test.h"
	}
#include "sun_receiver_pass_under_test.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "sun_receiver_status_under_test.h"
#endif
}
namespace
{
	using namespace SunShadowReceiver;
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	struct Forwarded
	{
		RE::BSLightingShaderProperty* property{};
		RE::BSGeometry* geometry{};
		std::uint32_t mode{};
		RE::BSShaderAccumulator* accumulator{};
		unsigned calls{};
	} forwarded;
	RE::BSShaderProperty::RenderPassArray passes;
	RE::BSShaderProperty::RenderPassArray* Original(RE::BSLightingShaderProperty* property, RE::BSGeometry* geometry,
		std::uint32_t mode, RE::BSShaderAccumulator* accumulator)
	{
		forwarded = { property, geometry, mode, accumulator, forwarded.calls + 1 };
		return &passes;
	}
	void Run(RE::BSLightingShaderProperty* property, RE::BSGeometry* geometry, std::uint32_t mode, RE::BSShaderAccumulator* accumulator)
	{
		const auto calls = forwarded.calls;
		Require(ProcessPasses(property, geometry, mode, accumulator, Original) == &passes, "native result must be preserved");
		Require(forwarded.calls == calls + 1 && forwarded.property == property && forwarded.geometry == geometry &&
					forwarded.mode == mode && forwarded.accumulator == accumulator,
			"every path must forward the original arguments exactly once");
	}
	struct Fixture
	{
		Runtime repair;
		globals::State state;
		RE::ShaderState shader;
		RE::ShadowSceneNode scene;
		RE::BSShadowDirectionalLight sun;
		RE::BSShaderPropertyLightData light;
		RE::BSLightingShaderProperty property;
		RE::BSGeometry geometry;
		RE::NiAVObject camera;
		RE::BSShaderAccumulator accumulator{ &camera };
		RE::BSShaderAccumulator* primary = &accumulator;
		float distance = 100;
		bool suppressed{}, drawShadows = true;
		explicit Fixture(bool vr = false)
		{
			runtime = &repair;
			globals::state = &state;
			globals::game::smState = &shader;
			globals::game::isVR = vr;
			repair.installed = true;
			repair.primaryAccumulator = &primary;
			repair.shadowDistance = &distance;
			repair.nativeShadowSuppressed = &suppressed;
			repair.vrDrawShadows = vr ? &drawShadows : nullptr;
			shader.shadowSceneNode[0] = &scene;
			scene.data.sunShadowDirLight = &sun;
			scene.data.shadowLightsAccum.values[3] = scene.data.shadowLightsAccum.values[8] = &sun;
			property.lightData = &light;
		}
		~Fixture()
		{
			runtime = nullptr;
			globals::state = nullptr;
			globals::game::smState = nullptr;
		}
		void Draw() { Run(&property, &geometry, 0, &accumulator); }
	};
	void FrameCache()
	{
		Update();
		for (const bool vr : { false, true }) {
			Fixture f(vr);
			f.Draw();
			Require(f.light.activeLightMask == 2, "unpublished cache must not repair");
			Update();
			const auto expected = vr ? 8u : 264u;
			Require(f.repair.sunMask == expected, "frame mapping must preserve VR and flat rules");
			for (unsigned i = 0; i < 64; ++i) {
				f.light.activeLightMask = 2;
				f.Draw();
				Require(f.light.activeLightMask == (2 | expected), "cached repair must preserve non-sun bits");
			}
			Require(f.scene.data.shadowLightsAccum.reads == 1, "pass generation must not scan the sun slots");
			f.scene.data.shadowLightsAccum.values.fill(nullptr);
			f.scene.data.shadowLightsAccum.values[5] = &f.sun;
			Update();
			f.light.activeLightMask = 2;
			f.Draw();
			Require(f.light.activeLightMask == 34, "next frame must replace the old slot mapping");
			for (unsigned gate = 0; gate < 7; ++gate) {
				f.state.safeMode = gate == 0;
				f.shader.interior = gate == 1;
				f.suppressed = gate == 2;
				f.shader.shadowSceneNode[0] = gate == 3 ? nullptr : &f.scene;
				f.scene.data.sunShadowDirLight = gate == 4 ? nullptr : &f.sun;
				globals::game::smState = gate == 5 ? nullptr : &f.shader;
				f.scene.data.shadowLightsAccum.count = gate == 6 ? 0 : 40;
				Update();
				Require(f.repair.sunMask == 0, "unavailable frame must clear the previous mapping");
				f.light.activeLightMask = 2;
				f.Draw();
				Require(f.light.activeLightMask == 2, "unavailable frame must retain the native mask");
			}
			f.scene.data.shadowLightsAccum.count = 40;
			Update();
			Require(f.repair.sunMask == 32, "valid frames must recover after invalidation");
			if (vr) {
				f.drawShadows = false;
				Update();
				Require(f.repair.sunMask == 0, "VR shadow disable must invalidate the cache");
			}
		}
	}
	void EligibilityParity()
	{
		Fixture f;
		Update();
		for (const auto flags : { std::uint64_t{}, Policy::ReceiveShadows, Policy::ReceiveShadows | Policy::ExcludedLod })
			for (const auto mask : { 0u, 2u, 8u, 256u })
				for (const auto x : { 109.0f, 110.0f, std::numeric_limits<float>::quiet_NaN() })
					for (const bool blocked : { false, true }) {
						f.property.flags.value = flags;
						f.light.activeLightMask = mask;
						f.geometry.worldBound.center.x = x;
						f.state.safeMode = blocked;
						Policy::Input input;
						input.primaryPass = input.identityStable = input.shadowsEnabled = true;
						input.available = !blocked;
						input.flags = flags;
						input.activeMask = mask;
						input.sunMask = 264;
						input.center = { x, 0, 0 };
						input.radius = 10;
						input.shadowDistance = 100;
						const bool candidate = Policy::Evaluate(input).reason == Policy::Reason::candidate;
#ifdef DEVBENCH_BRIDGE_ENABLED
						std::uintptr_t sun{};
						const auto captured = ReadInputs(&f.property, &f.geometry, 0, &f.accumulator, sun);
						Require((Policy::Evaluate(captured).reason == Policy::Reason::candidate) == candidate,
							"developer capture and shared policy must agree");
#endif
						f.Draw();
						Require(f.light.activeLightMask == (candidate ? mask | 264u : mask), "fast path and shared policy must agree");
					}
	}
	void Passthrough()
	{
		Fixture f(true);
		Update();
		Run(nullptr, &f.geometry, 0, &f.accumulator);
		Run(&f.property, nullptr, 0, &f.accumulator);
		Run(&f.property, &f.geometry, 0, nullptr);
		Run(&f.property, &f.geometry, 7, &f.accumulator);
		f.primary = nullptr;
		f.Draw();
		f.primary = &f.accumulator;
		f.property.lightData = nullptr;
		f.Draw();
		f.property.lightData = &f.light;
		f.accumulator.camera = nullptr;
		f.Draw();
		f.accumulator.camera = &f.camera;
		for (bool* gate : { &f.state.safeMode, &f.suppressed, &f.shader.interior }) {
			*gate = true;
			f.Draw();
			*gate = false;
		}
		f.drawShadows = false;
		f.Draw();
		Require(f.light.activeLightMask == 2, "live gates must reject an otherwise valid cached mapping");
#ifdef DEVBENCH_BRIDGE_ENABLED
		f.drawShadows = true;
		f.repair.enabled = false;
		const auto queries = f.state.queries;
		f.Draw();
		Require(f.light.activeLightMask == 2 && f.state.queries == queries, "disabled repair must bypass receiver input work");
#endif
	}
	void ChangedReceiver()
	{
		Fixture f;
		Update();
		static Fixture* current{};
		current = &f;
		f.state.onQuery = [] { current->light.activeLightMask = 0x4000; };
		f.Draw();
		Require(f.light.activeLightMask == 0x4000, "changed native mask must invalidate the repair decision");
		RE::BSShaderPropertyLightData replacement;
		static RE::BSShaderPropertyLightData* newLight{};
		newLight = &replacement;
		f.light.activeLightMask = replacement.activeLightMask = 2;
		f.state.onQuery = [] { current->property.lightData = newLight; };
		f.Draw();
		Require(f.light.activeLightMask == 2 && replacement.activeLightMask == 2,
			"replacement light data must not receive the old receiver decision");
	}
}
int main()
{
	try {
#ifdef DEVBENCH_BRIDGE_ENABLED
		Require(!SunShadowReceiver::Available() && SunShadowReceiver::PrimaryAccumulator() == nullptr &&
					!SunShadowReceiver::InstallationError().empty(),
			"pre-install developer queries must fail gracefully");
#endif
		FrameCache();
		EligibilityParity();
		Passthrough();
		ChangedReceiver();
		std::cout << "PASS: native receiver dispatch, cache refresh/invalidation, policy parity and passthrough\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
