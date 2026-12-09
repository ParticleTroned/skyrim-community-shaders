#pragma once
#include "Categories.h"
#include "MaterialDiagnostics.h"
#include "Policy.h"
#include "Utils/GeometryBounds.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace RE
{
	class BSGeometry;
	class NiAVObject;
	class TESObjectREFR;
	class BSLightingShaderMaterialBase;
	class NiSourceTexture;
}
namespace StreamingTextures
{
	/** Inherited ownership class; optional coverage never clears protected ancestry. */
	struct SceneCoverage
	{
		bool staticOwner = false, actorOwner = false, worldObjectOwner = false;
		bool animatedHierarchy = false, protectedHierarchy = false;
		void Observe(const RE::NiAVObject* object, const RE::TESObjectREFR* player);
		[[nodiscard]] bool RequiresWorldObjects(const RE::BSGeometry* geometry) const;
	};
	struct ReferenceBounds
	{
		std::array<double, 3> center{};
		double radius = 0;
	};
	/** Resolve attached non-player actor geometry and conservatively cover its animated extent. */
	std::optional<ReferenceBounds> ActorBoundsFor(RE::BSGeometry* geometry);
	/** Validate a live non-actor reference and current rigid or complete skinned bounds. */
	std::optional<ReferenceBounds> WorldObjectBoundsFor(RE::BSGeometry* geometry, Util::GeometryBoundsBudget& budget);
	/** One renderer-owned material snapshot; aliases require every matching slot's consent. */
	struct MaterialTextureSlots
	{
		struct Slot
		{
			const RE::NiSourceTexture* texture;
			const void* resource;
			std::uint32_t categories;
		};
		static constexpr std::size_t Capacity = 32;
		std::array<Slot, Capacity> slots;
		std::size_t count = 0;
		bool valid = true;
		/** Add a known slot without allocation; overflow protects the complete material. */
		void Add(const RE::NiSourceTexture* texture, std::uint32_t categories);
		/** Unknown slots and protected aliases cannot authorize a reduction. */
		[[nodiscard]] std::optional<std::uint32_t> CategoriesFor(const RE::NiSourceTexture* texture) const;
	};
	/** Classify supported static or validated moving materials and required consent bits; unknown and animated sampling stays protected. */
	RE::BSLightingShaderMaterialBase* StreamingMaterial(RE::BSGeometry* geometry, std::uint32_t* categories = nullptr, bool actor = false, MaterialTextureSlots* slots = nullptr, bool worldObject = false
#ifdef DEVBENCH_BRIDGE_ENABLED
		,
		MaterialInspection* inspection = nullptr
#endif
	);
	struct DemandContext
	{
		static constexpr std::uint64_t MaximumAgeMs = 250;
		std::array<TextureStreamingPolicy::Eye, 2> eyes{};
		std::array<std::array<float, 3>, 2> positions{}, forward{};
		unsigned eyeCount = 0;
		double mipBias = 0;
		std::uint32_t frame = UINT32_MAX;
		std::uint64_t sampledAtMs = 0;
		/** Unknown eyes and stale snapshots cannot establish current texture demand. */
		[[nodiscard]] bool Fresh(std::uint32_t currentFrame, std::uint64_t now) const noexcept
		{
			return eyeCount && eyeCount <= eyes.size() && frame != UINT32_MAX && currentFrame - frame <= 1 &&
			       now >= sampledAtMs && now - sampledAtMs <= MaximumAgeMs;
		}
	};
	/** Estimate texture demand from projected world bounds, both eyes and effective shader bias. */
	double RequiredEdge(RE::BSGeometry* geometry, const DemandContext& demand);
	/** Reuse StreamingMaterial's result for this geometry only within the same evaluation and renderer ownership. */
	double RequiredEdgeForValidatedMaterial(RE::BSGeometry* geometry, const RE::BSLightingShaderMaterialBase* material, const DemandContext& demand, const ReferenceBounds* bounds = nullptr);
}
