#pragma once

#include "TerrainTessellationCache.h"
#include "TerrainTessellationDecals.h"

#include <optional>
#include <unordered_map>

/** Projects native decals through matching terrain patches; owned by the render thread. */
class TerrainTessellationDecalPatches
{
public:
	struct Draw
	{
		std::shared_ptr<const TerrainTessellationDecals::Surface> surface;
		std::shared_ptr<const TerrainTessellationCache::Quad> quad;
		RE::NiTransform transform;
		winrt::com_ptr<ID3D11ShaderResourceView> patches;
		winrt::com_ptr<ID3D11Buffer> vertices, indices;
		std::array<TerrainTessellationDecals::Vector, 3> terrainToDecal{};
		RE::BSGraphics::TriShape* renderer = nullptr;
		uint64_t descriptor = 0;
		uint64_t frame = 0;
		uint32_t triangles = 0, vertexCount = 0, stride = 0;
		bool ready = false, rejected = false, followThisFrame = false, retryable = false, waitingForShaders = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
		TerrainTessellationDecals::Reason reason = TerrainTessellationDecals::Reason::Geometry;
		uint64_t diagnosedFrame = 0;
#endif
		~Draw();
		/** Rejects changed engine bindings and culling state before replacing a draw. */
		bool Valid() const;

	private:
		friend class TerrainTessellationDecalPatches;
		RE::NiBound originalBound{}, expandedBound{};
		std::optional<RE::BSGeometry::VR_MODEL_BOUND_BOX> originalBox, expandedBox;
		std::vector<TerrainTessellationBounds::Lease> leases;
	};

	/** Publishes resources and bounds at the frame boundary; false restores native decal bounds. */
	void Prepare(ID3D11Device* device, TerrainTessellationCache& cache, float playerX, float playerY, float range, bool enabled, bool shadersPending);
	/** Looks up only candidates successfully prepared for this frame. */
	Draw* Find(RE::BSGeometry* geometry) const;
	bool CanFollow(const TerrainTessellationDecals::Surface& surface, const TerrainTessellationCache::Quad& quad) const;
	bool NeedsRetry() const;
#ifdef DEVBENCH_BRIDGE_ENABLED
	/** Explains a footprint fallback without inspecting or preparing GPU resources. */
	TerrainTessellationDecals::Reason FollowingFailure(const TerrainTessellationDecals::Surface& surface, const TerrainTessellationCache::Quad& quad) const;
#endif
	void Clear();

private:
	std::unique_ptr<Draw> Build(ID3D11Device& device, TerrainTessellationCache& cache, std::shared_ptr<const TerrainTessellationDecals::Surface> surface,
		std::shared_ptr<const TerrainTessellationCache::Quad> quad);
	std::unordered_map<RE::BSGeometry*, std::unique_ptr<Draw>> draws;
	std::vector<TerrainTessellationDecals::Candidate> candidates;
	uint64_t frame = 0;
};
