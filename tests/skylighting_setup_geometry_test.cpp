#include "Diagnostics/SkylightingSetupDetail.h"
#include <cmath>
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
		std::optional<float> occlusionCullBelowZ;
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
}

void TestSkylightingSetupGeometry()
{
	using namespace GeometryTest;
	using F = RE::BSShaderProperty;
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
