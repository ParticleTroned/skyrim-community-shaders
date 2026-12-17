#pragma once

#include "TerrainTessellationCache.h"

#include <unordered_map>

class TerrainTessellationPipelines;
namespace RE
{
	class BSRenderPass;
	class BSShader;
}

/** Caches pass readiness for chunk admission and compatible shared borders on the render thread. */
class TerrainTessellationBorders
{
public:
	/** Retires inactive state; per-frame preparation is bounded and shared by all passes. */
	void BeginFrame(bool enabled, uint64_t frame, uint32_t cullingMode, float playerX, float playerY, float range, bool prepareDraws = false);
	/** Checks every terrain pass before displacement; a decal-first admission has no current terrain pass. */
	bool Ready(const TerrainTessellationCache::Quad& quad, const RE::BSRenderPass* current,
		TerrainTessellationPipelines& pipelines, bool footprints, bool material);
	/** Joins only a complete cell with ready shaders, common heights and no decal protection. */
	bool Shared(const TerrainTessellationCache::Quad& quad, const RE::BSRenderPass& pass,
		TerrainTessellationCache& cache, TerrainTessellationPipelines& pipelines);
	void Clear();
#ifdef DEVBENCH_BRIDGE_ENABLED
	uint32_t JoinedCells() const { return joinedCells; }
#endif

private:
	struct Plan
	{
		std::array<std::shared_ptr<const TerrainTessellationCache::Quad>, 4> quads{};
		uint64_t frame = 0;
		uint64_t compatibleFrame = 0;
		bool ready = false;
	};
	struct ShaderReadiness
	{
		uint64_t frame = 0, revision = 0;
		const RE::BSShader* shader = nullptr;
		std::array<uint32_t, 3> descriptors{};
		bool ready = false;
	};
	bool Prepare(Plan& plan, const RE::BSRenderPass& current, TerrainTessellationPipelines& pipelines);
	bool PrepareGeometry(const RE::BSGeometry& geometry, const RE::BSRenderPass* current,
		TerrainTessellationPipelines& pipelines, bool footprints, bool material);
	bool Ready(const RE::BSRenderPass& pass, TerrainTessellationPipelines& pipelines, bool footprints, bool material);
	std::unordered_map<const TerrainTessellationCache::Cell*, Plan> plans;
	std::unordered_map<uint64_t, ShaderReadiness> shaders;
	uint64_t frame = 0, shaderRevision = 0;
	uint32_t cullingMode = 0;
	float playerX = 0, playerY = 0, range = 0;
	bool enabled = false, preparing = false, failed = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
	uint32_t joinedCells = 0;
#endif
};
