#include "Features/TerrainTessellation/TerrainTessellationSurface.h"

#include <cstdio>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace RE
{
	struct NiTransform
	{
		int placement = 0;
		bool valid = true;
		bool operator==(const NiTransform&) const = default;
	};
	struct BSGeometry
	{
		struct Renderer
		{
			bool vertexBuffer = true, indexBuffer = true;
		} renderer;
		struct Data
		{
			Renderer* rendererData;
		} data{ &renderer };
		NiTransform world;
		const Data& GetGeometryRuntimeData() const { return data; }
	};
}
struct ID3D11Device
{};
struct TerrainTessellationCache
{
	struct Quad
	{
		struct Point
		{
			float x = 0, y = 0;
		} modelMinimum, modelMaximum{ 2048, 2048 }, worldOrigin;
	};
	std::shared_ptr<const Quad> quad = std::make_shared<Quad>();
	std::shared_ptr<const Quad> Find(RE::BSGeometry*) { return quad; }
};
namespace TerrainTessellationDecals
{
	struct Surface
	{
		std::shared_ptr<RE::BSGeometry> geometry;
		RE::NiTransform transform;
	};
	struct Candidate
	{
		std::shared_ptr<const Surface> surface;
		std::shared_ptr<RE::BSGeometry> terrain;
	};
	inline std::vector<Candidate> source;
	inline unsigned candidateReads = 0;
	void GetFollowingCandidates(std::vector<Candidate>& result)
	{
		++candidateReads;
		result = source;
	}
}
namespace logger
{
	void warn(const char*, const char*) {}
}
using namespace TerrainTessellationDecals;
constexpr size_t MaximumPreparedDecals = 256;
bool ValidTransform(const RE::NiTransform& transform) { return transform.valid; }
struct TerrainTessellationDecalPatches
{
	struct Draw
	{
		std::shared_ptr<const Surface> surface;
		std::shared_ptr<const TerrainTessellationCache::Quad> quad;
		RE::NiTransform transform;
		uint64_t frame = 0;
		bool ready = false, rejected = false, followThisFrame = false, retryable = false, waitingForShaders = false;
		bool Valid() const;
	};
	std::unordered_map<RE::BSGeometry*, std::unique_ptr<Draw>> draws;
	std::vector<Candidate> candidates;
	uint64_t frame = 0;
	unsigned builds = 0;
	bool rejectBuild = false, throwBuild = false;
	std::unique_ptr<Draw> Build(ID3D11Device&, TerrainTessellationCache&, std::shared_ptr<const Surface>, std::shared_ptr<const TerrainTessellationCache::Quad>);
	void Prepare(ID3D11Device*, TerrainTessellationCache&, float, float, float, bool, bool);
	void Clear()
	{
		draws.clear();
		candidates.clear();
	}
};
#include "terrain_tessellation_decal_preparation_under_test.h"

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

int main()
try {
	ID3D11Device device;
	TerrainTessellationCache cache;
	TerrainTessellationDecalPatches patches;
	auto geometry = std::make_shared<RE::BSGeometry>();
	auto surface = std::make_shared<Surface>(Surface{ geometry, {} });
	source.push_back({ surface, geometry });
	const auto prepare = [&] { patches.Prepare(&device, cache, 0, 0, 0, true, false); };
	const auto draw = [&]() -> auto& { return *patches.draws.at(geometry.get()); };
	geometry->world.placement = 64;
	prepare();
	Require(draw().transform == geometry->world && draw().Valid() && draw().followThisFrame,
		"Late attachment must prepare the current placement without changing the source snapshot");
	Require(surface->transform.placement == 0, "Preparation must retain immutable provenance");
	prepare();
	Require(patches.builds == 1, "Stable decals must reuse prepared resources");
	geometry->world.placement = 128;
	Require(!draw().Valid(), "A moved decal must stop following before re-preparation");
	prepare();
	Require(patches.builds == 2 && draw().Valid(), "A changed placement must rebuild once");
	patches.rejectBuild = true;
	geometry->world.placement = 192;
	prepare();
	Require(draw().rejected && !draw().followThisFrame, "Unsupported geometry must retain footprint fallback");
	prepare();
	Require(patches.builds == 3, "Stable rejections must not retry every frame");
	geometry->world.valid = false;
	geometry->world.placement = 224;
	prepare();
	prepare();
	Require(patches.builds == 3, "Invalid changed transforms must retain protection without rebuilding");
	geometry->world.valid = true;
	patches.rejectBuild = false;
	geometry->world.placement = 256;
	prepare();
	Require(patches.builds == 4 && draw().followThisFrame, "Changed rejected placement must be reconsidered");
	draw().rejected = true;
	prepare();
	prepare();
	Require(patches.builds == 4 && !draw().ready && draw().transform == geometry->world,
		"Retiring a rejected ready draw must retain its placement and prevent repeated preparation");
	patches.throwBuild = true;
	geometry->world.placement = 320;
	prepare();
	prepare();
	Require(patches.builds == 5 && draw().retryable && draw().transform == geometry->world,
		"Resource failures must preserve stable footprint fallback without repeated allocations");
	const auto reads = candidateReads;
	patches.Prepare(&device, cache, 0, 0, 0, false, false);
	Require(patches.draws.empty() && patches.builds == 5 && candidateReads == reads,
		"Disabled following must clear resources without inspecting candidates");
	std::puts("Decal placement preparation, invalidation and fallback passed");
	return 0;
} catch (const std::exception& error) {
	std::fprintf(stderr, "%s\n", error.what());
	return 1;
}
