#include "Diagnostics/SkylightingSetupDetail.h"
#include "Features/Skylighting/ReceiverCulling.h"
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>

namespace GeometryTest
{
	namespace D = CSX::ProfilerRecording::SkylightingSetupDetail;
	namespace W = CSX::ProfilerRecording::WorldDetail;
	namespace stl
	{
		template <class E>
		struct enumeration
		{
			uint32_t bits = 0;
			void set(E value) { bits |= static_cast<uint32_t>(value); }
			template <class... T>
			bool any(T... values) const
			{
				return (bits & (static_cast<uint32_t>(values) | ...)) != 0;
			}
			template <class... T>
			bool none(T... values) const
			{
				return !any(values...);
			}
			uint32_t underlying() const { return bits; }
		};
	}
	namespace RE
	{
		struct BSShaderProperty
		{
			enum EShaderPropertyFlag : uint32_t
			{
				kSkinned = 1,
				kTreeAnim = 2,
				kZBufferWrite = 4,
				kRefraction = 8,
				kTempRefraction = 16,
				kLODLandscape = 32,
				kEyeReflect = 64,
				kDecal = 128,
				kDynamicDecal = 256,
				kMultiTextureLandscape = 512,
				kNoLODLandBlend = 1024,
				kVertexColors = 2048,
				kLODObjects = 4096,
				kHDLODObjects = 8192
			};
			struct RenderPassArray
			{
				unsigned clears = 0, passes = 0, technique = 0;
				void Clear()
				{
					++clears;
					passes = 0;
				}
				template <class T>
				void EmplacePass(int, T*, auto*, unsigned value)
				{
					++passes;
					technique = value;
				}
			};
		};
		struct BSLightingShaderProperty : BSShaderProperty
		{
			stl::enumeration<EShaderPropertyFlag> flags{ kZBufferWrite };
			RenderPassArray occlusionPasses;
		};
		struct BSUtilityShader
		{
			enum Flags : uint32_t
			{
				RenderDepth = 1,
				Vc = 2,
				Texture = 4,
				AlphaTest = 8,
				LodObject = 16,
				TreeAnim = 32
			};
		};
		struct BSXFlags
		{
			enum Flag : int32_t
			{
				kRagdoll = 1,
				kDynamic = 2,
				kAddon = 4,
				kNeedsTransformUpdate = 8,
				kMagicShaderParticles = 16,
				kLights = 32,
				kBreakable = 64,
				kSearchedBreakable = 128,
				kEditorMarker = 256
			};
			int32_t value = 0;
		};
		struct BSFixedString
		{
			const char* text;
		};
		struct BSFadeNode;
		struct NiNode
		{
			NiNode* parent = nullptr;
			BSFadeNode* fade = nullptr;
			BSFadeNode* AsFadeNode() { return fade; }
		};
		struct BSFadeNode : NiNode
		{
			BSXFlags extra;
			BSXFlags* GetExtraData(const BSFixedString&) { return &extra; }
		};
		struct NiAlphaProperty
		{
			bool GetAlphaTesting() const { return true; }
		};
		struct BSGeometry
		{
			struct Bound
			{
				struct
				{
					float x = 0, y = 0, z = 0;
				} center;
				float radius = 64;
			} worldBound;
			NiNode* parent = nullptr;
			bool userData = true;
			bool GetUserData() const { return userData; }
			struct Runtime
			{
				std::shared_ptr<NiAlphaProperty> alphaProperty;
			} runtime;
			Runtime& GetGeometryRuntimeData() { return runtime; }
		};
		namespace BSGraphics
		{
			struct BSShaderAccumulator
			{
				struct Group
				{
					unsigned flags = 3;
				} group;
				struct Batch
				{
					std::array<Group*, 15> geometryGroups{};
				} batch;
				struct Runtime
				{
					Batch* batchRenderer;
				} runtime{ &batch };
				BSShaderAccumulator() { batch.geometryGroups[14] = &group; }
				Runtime& GetRuntimeData() { return runtime; }
			};
		}
	}
	struct Skylighting
	{
		bool active = true, inOcclusion = true;
		uint32_t frameCount = 0;
		std::optional<float> occlusionCullBelowZ;
		std::optional<SkylightingReceiverCulling::Capture> receiverCapture;
		void* receiverCamera = nullptr;
		unsigned receiverCompletions = 0;
		std::function<void()> completeReceiver;
		void CompleteReceiverCulling()
		{
			receiverCamera = nullptr;
			++receiverCompletions;
			if (completeReceiver)
				completeReceiver();
		}
		struct
		{
			bool IncludeMarkedRoofOccluders = false;
		} settings;
		bool IsRuntimeActive() const { return active; }
		struct BSLightingShaderProperty_GetPrecipitationOcclusionMapRenderPassesImpl
		{
			template <bool detailed>
			static RE::BSShaderProperty::RenderPassArray* thunk(RE::BSLightingShaderProperty*, RE::BSGeometry*, uint32_t, RE::BSGraphics::BSShaderAccumulator*);
			static RE::BSShaderProperty::RenderPassArray* DetailedThunk(RE::BSLightingShaderProperty*, RE::BSGeometry*, uint32_t, RE::BSGraphics::BSShaderAccumulator*);
			static RE::BSShaderProperty::RenderPassArray* func(RE::BSLightingShaderProperty* property, RE::BSGeometry*, uint32_t, RE::BSGraphics::BSShaderAccumulator*) { return &property->occlusionPasses; }
		};
	};
	namespace globals
	{
		namespace features
		{
			Skylighting skylighting;
		}
		namespace game
		{
			int utilityShader = 0;
		}
	}
	enum class ShaderTechnique : uint32_t
	{
		UtilityGeneralStart = 100
	};
#include "skylighting_setup_property_under_test.h"

	uint32_t clocks = 0;
	int64_t Clock() noexcept { return ++clocks; }
	void Check(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}
	template <class Configure>
	void Case(Configure configure, std::optional<D::Outcome> outcome)
	{
		using Property = Skylighting::BSLightingShaderProperty_GetPrecipitationOcclusionMapRenderPassesImpl;
		for (const bool detailed : { false, true }) {
			W::Start(detailed);
			W::BindOwner();
			globals::features::skylighting = {};
			RE::BSLightingShaderProperty property;
			RE::BSGeometry geometry;
			RE::BSFadeNode node;
			node.fade = &node;
			geometry.parent = &node;
			RE::BSGraphics::BSShaderAccumulator accumulator;
			configure(globals::features::skylighting, property, geometry, node);
			D::Capture capture;
			capture.clock = Clock;
			capture.generation = W::generation.load();
			D::Context context{ capture, nullptr, &accumulator };
			D::Activation activation(detailed ? &context : nullptr);
			clocks = 0;
			auto* result = detailed ? Property::DetailedThunk(&property, &geometry, 0, &accumulator) : Property::thunk<false>(&property, &geometry, 0, &accumulator);
			Check(result == &property.occlusionPasses, "property returned another pass array");
			Check(result->clears == (outcome ? 1u : 0u), "cleanup or inactive delegation changed");
			Check(result->passes == (outcome == D::Outcome::Accepted ? 1u : 0u), "instrumentation changed geometry acceptance");
			for (size_t i = 0; i < capture.outcomes.size(); ++i)
				Check(capture.outcomes[i] == (detailed && outcome && i == static_cast<size_t>(*outcome) ? 1u : 0u), "rejection was missing, misclassified or counted more than once");
			Check(detailed || clocks == 0, "ordinary property read diagnostic clocks");
			Check(!capture.scope, "property leaked a timing scope");
			if (result->passes)
				Check((result->technique - 100) & RE::BSUtilityShader::RenderDepth, "accepted pass lost depth technique");
		}
	}
	void Sampling()
	{
		using Property = Skylighting::BSLightingShaderProperty_GetPrecipitationOcclusionMapRenderPassesImpl;
		constexpr unsigned visits = 7906, accepted = 5371;
		std::array<unsigned, visits> sampled{};
		for (unsigned phase = 0; phase < D::kPropertyTimingStride; ++phase) {
			W::Start(true);
			W::BindOwner();
			globals::features::skylighting = {};
			globals::features::skylighting.frameCount = phase;
			RE::BSLightingShaderProperty property;
			RE::BSGeometry geometry;
			RE::BSGraphics::BSShaderAccumulator accumulator;
			D::Capture capture;
			capture.clock = Clock;
			capture.generation = W::generation.load();
			D::Context context{ capture, nullptr, &accumulator };
			D::Activation activation(&context);
			for (unsigned i = 0; i < visits; ++i) {
				geometry.worldBound.radius = i < accepted ? 64.f : 16.f;
				const auto before = clocks;
				const auto* result = Property::DetailedThunk(&property, &geometry, 0, &accumulator);
				Check(result->passes == (i < accepted ? 1u : 0u), "sampling changed occlusion geometry");
				sampled[i] += clocks != before;
			}
			Check(capture.outcomes[0] == accepted && capture.outcomes[2] == visits - accepted, "sampling lost geometry counts");
			Check(capture.stages[D::kPropertyHook].calls + capture.untimedCalls[D::kPropertyHook] == visits, "sampling lost builder calls");
			Check(capture.stages[D::kPropertyHook].calls <= (visits + 15) / 16 && !capture.omittedScopes, "sampling exceeded its timing rate");
			Check(!capture.scope && !capture.propertyDepth && capture.timeProperty, "sampling leaked nested state");
		}
		for (const auto count : sampled)
			Check(count == 1, "rotating samples missed or favored a stable geometry ordinal");
		W::Start(false);
		globals::features::skylighting = {};
		RE::BSLightingShaderProperty property;
		RE::BSGeometry geometry;
		RE::BSGraphics::BSShaderAccumulator accumulator;
		const auto before = clocks;
		for (unsigned i = 0; i < visits; ++i)
			Property::thunk<false>(&property, &geometry, 0, &accumulator);
		Check(clocks == before, "ordinary gameplay ran sampled instrumentation");
	}
}

void TestSkylightingSetupGeometry()
{
	using namespace GeometryTest;
	namespace RE = GeometryTest::RE;
	using F = RE::BSShaderProperty;
	Sampling();
	for (unsigned reason = 0; reason < 6; ++reason) {
		const std::array<std::optional<D::Outcome>, 6> outcomes{
			std::nullopt, D::Outcome::Accepted, D::Outcome::Skinned,
			D::Outcome::Accepted, D::Outcome::SmallBound, D::Outcome::MaterialFlags
		};
		Case([&](auto& s, auto& p, auto& g, auto&) {
			s.receiverCapture.emplace();
			s.receiverCamera = &s;
			s.completeReceiver = [] { throw std::runtime_error("ineligible geometry inspected the capture camera"); };
			switch (reason) {
			case 0:
				s.active = false;
				break;
			case 1:
				s.inOcclusion = false;
				break;
			case 2:
				p.flags.set(F::kSkinned);
				break;
			case 3:
				p.flags.set(F::kTreeAnim);
				break;
			case 4:
				g.worldBound.radius = 32;
				break;
			case 5:
				p.flags.set(F::kRefraction);
				break;
			}
		},
			outcomes[reason]);
	}
	for (bool selective : { false, true }) {
		Case([&](auto& s, auto&, auto& g, auto&) {
			s.receiverCapture.emplace();
			s.receiverCamera = &s;
			g.worldBound.center.x = 100000;
			s.completeReceiver = [&s, selective] {
				if (selective) {
					SkylightingReceiverCulling::Grid grid{ { 8, 8, 8 }, {}, 0, 2, 10240, {} };
					SkylightingReceiverCulling::Matrix projection{ 0.001f, 0, 0, 0, 0, 0.001f, 0, 0, 0, 0, 0.001f, 0, 0, 0, 0, 1 };
					s.receiverCapture->footprint = SkylightingReceiverCulling::Footprint::Build(grid, projection, 1024);
				} else {
					s.receiverCapture.reset();
				}
			};
		},
			selective ? D::Outcome::OutsideReceivers : D::Outcome::Accepted);
		auto& s = globals::features::skylighting;
		Check(s.receiverCompletions == 1 && !s.receiverCamera, "first eligible geometry did not finish receiver preparation");
		RE::BSLightingShaderProperty property;
		RE::BSGeometry geometry;
		RE::BSGraphics::BSShaderAccumulator accumulator;
		Skylighting::BSLightingShaderProperty_GetPrecipitationOcclusionMapRenderPassesImpl::thunk<false>(&property, &geometry, 0, &accumulator);
		Check(s.receiverCompletions == 1, "subsequent geometry repeated receiver preparation");
	}
	for (bool animated : { false, true }) {
		Case([&](auto& s, auto& p, auto& g, auto&) {
			SkylightingReceiverCulling::Grid grid{ { 8, 8, 8 }, {}, 0, 2, 10240, {} };
			SkylightingReceiverCulling::Matrix projection{ 0.001f, 0, 0, 0, 0, 0.001f, 0, 0, 0, 0, 0.001f, 0, 0, 0, 0, 1 };
			s.receiverCapture = SkylightingReceiverCulling::Capture{ grid, SkylightingReceiverCulling::Footprint::Build(grid, projection, 1024), 0, 1024 };
			g.worldBound.center.x = 100000;
			if (animated)
				p.flags.set(F::kTreeAnim);
		},
			animated ? D::Outcome::Accepted : D::Outcome::OutsideReceivers);
	}
	Case([](auto&, auto&, auto&, auto&) {}, D::Outcome::Accepted);
	Case([](auto& s, auto&, auto&, auto&) { s.active = false; }, std::nullopt);
	for (bool occlusion : { false, true })
		Case([&](auto& s, auto& p, auto&, auto&) { s.inOcclusion = occlusion; p.flags.set(F::kSkinned); }, D::Outcome::Skinned);
	Case([](auto&, auto& p, auto&, auto&) { p.flags.set(F::kSkinned); p.flags.set(F::kTreeAnim); }, D::Outcome::Accepted);
	for (float radius : { 0.f, 32.f, std::numeric_limits<float>::quiet_NaN() })
		Case([&](auto&, auto&, auto& g, auto&) { g.worldBound.radius = radius; }, D::Outcome::SmallBound);
	for (auto flag : { F::kRefraction, F::kTempRefraction, F::kLODLandscape, F::kEyeReflect, F::kDecal, F::kDynamicDecal })
		Case([&](auto&, auto& p, auto&, auto&) { p.flags.set(flag); }, D::Outcome::MaterialFlags);
	Case([](auto&, auto& p, auto&, auto&) { p.flags.bits = 0; }, D::Outcome::MaterialFlags);
	Case([](auto& s, auto& p, auto&, auto&) { s.inOcclusion = false; p.flags.set(F::kMultiTextureLandscape); }, D::Outcome::MaterialFlags);
	Case([](auto&, auto& p, auto&, auto&) { p.flags.set(F::kMultiTextureLandscape); }, D::Outcome::Accepted);
	Case([](auto& s, auto&, auto&, auto&) { s.occlusionCullBelowZ = 100.0f; }, D::Outcome::BelowGrid);
	Case([](auto& s, auto&, auto&, auto&) { s.occlusionCullBelowZ = 64.0f; }, D::Outcome::Accepted);
	Case([](auto& s, auto&, auto& g, auto&) { s.occlusionCullBelowZ = 100.0f; g.worldBound.center.x = std::numeric_limits<float>::quiet_NaN(); }, D::Outcome::Accepted);
	for (int32_t flags : { RE::BSXFlags::kRagdoll, RE::BSXFlags::kDynamic, RE::BSXFlags::kEditorMarker })
		Case([&](auto&, auto&, auto&, auto& n) { n.extra.value = flags; }, D::Outcome::BsxFlags);
	Case([](auto& s, auto&, auto&, auto& n) { s.settings.IncludeMarkedRoofOccluders = true; n.extra.value = RE::BSXFlags::kEditorMarker; }, D::Outcome::Accepted);
	W::Start(false);
}
