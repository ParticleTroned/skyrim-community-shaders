#pragma once

#include "Common/TerrainMaterialSubdivision.hlsli"
#include "TerrainTessellationSurface.h"
#include "Utils/Finite.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>

namespace TerrainTessellationMaterialWork
{
	using Point = std::array<float, 3>;
	using Vector = std::array<float, 4>;
	inline constexpr uint32_t RegionDimension = 4;
	inline constexpr uint32_t RegionPatches = (TerrainTessellationSurface::QuadDimension - 1) / RegionDimension;
	static_assert(RegionPatches * RegionDimension == TerrainTessellationSurface::QuadDimension - 1);
	inline constexpr uint32_t MaximumPasses = 64;
	inline constexpr uint32_t InitialPasses = 6;

	struct Region
	{
		uint32_t layers = 0;
		float minimumHeight = std::numeric_limits<float>::infinity();
		float maximumHeight = -std::numeric_limits<float>::infinity();
	};
	using Regions = std::array<Region, RegionDimension * RegionDimension>;

	/** Captures overlapping native-corner bounds once with the immutable material attributes. */
	inline bool AddVertex(Regions& regions, uint32_t vertex, uint32_t layers, float height)
	{
		if (vertex >= TerrainTessellationSurface::VertexCount || (layers & ~63u) != 0 || !Util::IsFinite(height))
			return false;
		const auto x = vertex % TerrainTessellationSurface::QuadDimension;
		const auto y = vertex / TerrainTessellationSurface::QuadDimension;
		for (uint32_t row = (y ? y - 1 : 0) / RegionPatches; row <= std::min(y / RegionPatches, RegionDimension - 1); ++row)
			for (uint32_t column = (x ? x - 1 : 0) / RegionPatches; column <= std::min(x / RegionPatches, RegionDimension - 1); ++column) {
				auto& region = regions[row * RegionDimension + column];
				region.layers |= layers;
				region.minimumHeight = std::min(region.minimumHeight, height);
				region.maximumHeight = std::max(region.maximumHeight, height);
			}
		return true;
	}

	struct Passes
	{
		uint32_t count = 0, observed = 0, cameraInstances = 0, shadowInstances = 0;
		bool currentObserved = false;
		void Begin()
		{
			count = std::min(count + 1, MaximumPasses + 1);
			currentObserved = false;
		}
		void Record(bool shadow, uint32_t instances)
		{
			if (!currentObserved) {
				observed = std::min(observed + 1, MaximumPasses + 1);
				currentObserved = true;
			}
			auto& total = shadow ? shadowInstances : cameraInstances;
			total = instances > 2 || instances == 0 ? MaximumPasses * 2 + 1 : std::min(total + instances, MaximumPasses * 2 + 1);
		}
	};

	struct Detail
	{
		Point origin{}, eye{};
		Vector bounds{}, playerRange{}, previousPlayerRange{};
		std::array<float, 6> potential{};
		float pixelScale = 0, errorPixels = 4, fade = .25f, previousFade = .25f;
		uint32_t materialMaximum = 8, smoothingMaximum = 1, shadowMaximum = 0;
	};
	struct Vertices
	{
		double camera = 0, shadow = 0;
	};

	/** Upper-bounds selective detail over sixteen cached regions; no per-patch scans or GPU queries. */
	inline Vertices Estimate(const Regions& regions, const Detail& detail)
	{
		const auto invalid = [] { return Vertices{ std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity() }; };
		if (!Util::IsFinite(detail.pixelScale) || detail.pixelScale <= 0 || !Util::IsFinite(detail.errorPixels) || detail.errorPixels < .125f ||
			detail.materialMaximum < 4 || detail.materialMaximum > 16 || detail.smoothingMaximum < 1 || detail.smoothingMaximum > 16 || detail.shadowMaximum > 16)
			return invalid();
		for (float value : detail.origin)
			if (!Util::IsFinite(value))
				return invalid();
		for (float value : detail.eye)
			if (!Util::IsFinite(value))
				return invalid();
		for (float value : detail.bounds)
			if (!Util::IsFinite(value))
				return invalid();
		for (float value : detail.playerRange)
			if (!Util::IsFinite(value))
				return invalid();
		for (float value : detail.previousPlayerRange)
			if (!Util::IsFinite(value))
				return invalid();
		for (float value : detail.potential)
			if (!Util::IsFinite(value) || value < 0 || value > TerrainTessellationLimits::MaximumMaterialOffset)
				return invalid();
		if (detail.playerRange[3] < 0 || detail.previousPlayerRange[3] < 0 || !Util::IsFinite(detail.fade) || !Util::IsFinite(detail.previousFade) ||
			detail.fade < 0 || detail.previousFade < 0 || detail.bounds[2] - detail.bounds[0] != TerrainTessellationSurface::QuadSize ||
			detail.bounds[3] - detail.bounds[1] != TerrainTessellationSurface::QuadSize)
			return invalid();
		const auto influence = [&](const Vector& bounds, const Vector& player, float fade) {
			if (player[3] == 0)
				return 1.0f;
			const float dx = player[0] - std::clamp(player[0], bounds[0], bounds[2]);
			const float dy = player[1] - std::clamp(player[1], bounds[1], bounds[3]);
			const float t = std::clamp((player[3] - std::sqrt(dx * dx + dy * dy)) / std::max(1.0f, player[3] * fade), 0.0f, 1.0f);
			return t * t * (3 - 2 * t);
		};
		Vertices result;
		for (uint32_t index = 0; index < regions.size(); ++index) {
			const auto& region = regions[index];
			if (!Util::IsFinite(region.minimumHeight) || !Util::IsFinite(region.maximumHeight) || region.minimumHeight > region.maximumHeight || (region.layers & ~63u) != 0)
				return invalid();
			constexpr float size = RegionPatches * TerrainTessellationSurface::Spacing;
			const float x = detail.origin[0] + detail.bounds[0] + (index % RegionDimension) * size;
			const float y = detail.origin[1] + detail.bounds[1] + (index / RegionDimension) * size;
			const Vector bounds{ x, y, x + size, y + size };
			if (!Util::IsFinite(x + size) || !Util::IsFinite(y + size))
				return invalid();
			float camera = 1, shadow = 1;
			if (TerrainTessellationSurface::RangeIntersects(bounds, detail.playerRange[0], detail.playerRange[1], detail.playerRange[3])) {
				float potential = 0;
				for (uint32_t layer = 0; layer < detail.potential.size(); ++layer)
					if (region.layers & (1u << layer))
						potential = std::max(potential, detail.potential[layer]);
				const float activity = potential * std::max(influence(bounds, detail.playerRange, detail.fade), influence(bounds, detail.previousPlayerRange, detail.previousFade));
				float material = 1, shadowMaterial = 1;
				if (activity > 0) {
					const float dx = detail.eye[0] - std::clamp(detail.eye[0], bounds[0], bounds[2]);
					const float dy = detail.eye[1] - std::clamp(detail.eye[1], bounds[1], bounds[3]);
					const float dz = detail.eye[2] - std::clamp(detail.eye[2], detail.origin[2] + region.minimumHeight, detail.origin[2] + region.maximumHeight);
					const float distanceSquared = dx * dx + dy * dy + dz * dz;
					if (!Util::IsFinite(distanceSquared))
						return invalid();
					const float pixels = detail.pixelScale / std::max(32.0f, std::sqrt(distanceSquared));
					material = TerrainMaterialSubdivision::Factor(float(detail.materialMaximum), TerrainTessellationSurface::Spacing, pixels, detail.errorPixels, activity);
					if (detail.shadowMaximum >= detail.materialMaximum)
						shadowMaterial = material;
					else if (detail.shadowMaximum > 1)
						shadowMaterial = TerrainMaterialSubdivision::Factor(float(std::min(detail.materialMaximum, detail.shadowMaximum)), TerrainTessellationSurface::Spacing, pixels, detail.errorPixels, activity);
				}
				camera = std::max(float(detail.smoothingMaximum), material);
				if (detail.shadowMaximum) {
					shadow = std::max(float(std::min(detail.smoothingMaximum, detail.shadowMaximum)), shadowMaterial);
				} else {
					shadow = camera;
				}
			}
			// Preserve the measured uniform-work calibration, including its geometry reserve.
			constexpr float patchWeight = 384.0f / (RegionDimension * RegionDimension);
			result.camera += patchWeight * (camera + 1) * (camera + 1);
			result.shadow += patchWeight * (shadow + 1) * (shadow + 1);
		}
		return result;
	}

	/** Unknown passes retain full camera detail and stereo reserve until their draws are observed. */
	inline double InstanceWork(const Vertices& vertices, const Passes& passes, uint32_t eyes)
	{
		if (passes.count == 0 || passes.count > MaximumPasses || passes.observed > passes.count ||
			passes.cameraInstances > MaximumPasses * 2 || passes.shadowInstances > MaximumPasses * 2 ||
			passes.cameraInstances + passes.shadowInstances < passes.observed || eyes == 0 || eyes > 2 ||
			!Util::IsFinite(vertices.camera) || !Util::IsFinite(vertices.shadow) || vertices.camera <= 0 || vertices.shadow <= 0)
			return std::numeric_limits<double>::infinity();
		return vertices.camera * (passes.cameraInstances + (passes.count - passes.observed) * eyes) + vertices.shadow * passes.shadowInstances;
	}
}
