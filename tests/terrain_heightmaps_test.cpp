#ifdef NDEBUG
#	undef NDEBUG
#endif

#include "Utils/StringUtils.h"

#include <cassert>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace logger
{
	std::vector<std::string> warnings;
	void debug(auto&&...) {}
	void info(auto&&...) {}

	template <class... Args>
	void warn(std::format_string<Args...> message, Args&&... args)
	{
		warnings.push_back(std::format(message, std::forward<Args>(args)...));
	}
}

struct float2
{
	float x, y;
};
struct float3
{
	float x, y, z;
};
struct ID3D11Device
{};
namespace globals::d3d
{
	ID3D11Device* device = nullptr;
}
struct Texture
{
	bool resource = true, srv = true;
	struct
	{
		unsigned Width = 1, Height = 1;
	} desc;
};
struct ConstantBuffer
{
	inline static unsigned creations = 0;
	ConstantBuffer(auto, const char*) { ++creations; }
};
template <class T>
struct ConstantBufferDesc
{};

struct TerrainShadows
{
#include "terrain_heightmap_members.h"
	struct ShadowUpdateCB
	{};
	struct
	{
		bool loaded = false;
		void Reset() { loaded = false; }
	} shadowUpdateProgram;
	std::unique_ptr<Texture> texHeightMap, texShadowHeight;
	std::unique_ptr<ConstantBuffer> shadowUpdateCB;
	bool shadowHeightValid = false, needPrecompute = false, resourceFailureReported = false;
	unsigned resourceRetryFrames = 0, shaderSetups = 0, shaderCompiles = 0;
	void CompileComputeShaders()
	{
		++shaderSetups;
		if (!std::exchange(shadowUpdateProgram.loaded, true))
			++shaderCompiles;
	}
	void SetupResources();
};

#include "terrain_heightmap_setup.h"

int main()
{
	const auto previous = fs::current_path();
	const auto shipped = previous / "features/Terrain Shadows - Heightmaps/textures/terrain/HeightMaps";
	const auto root = fs::temp_directory_path() / std::format("csx-heightmaps-{}", std::chrono::steady_clock::now().time_since_epoch().count());
	if (!fs::create_directory(root))
		throw std::runtime_error("Height map test directory already exists");
	fs::current_path(root);
	const auto createMap = [](const fs::path& path) {
		std::ofstream file(path);
		assert(file.good());
	};

	ID3D11Device first, second;
	globals::d3d::device = &first;
	TerrainShadows empty;
	empty.SetupResources();
	const fs::path generated = L"Data\\textures\\Terrain\\HeightMaps";
	fs::create_directories(generated);
	size_t count = 0;
	for (const auto& file : fs::directory_iterator(shipped)) {
		if (file.path().extension() == ".dds") {
			createMap(generated / file.path().filename());
			++count;
		}
	}
	empty.SetupResources();
	assert(empty.heightmaps.empty());

	const fs::path overrides = L"Data\\textures\\heightmaps";
	fs::create_directories(overrides);
	for (const auto* invalid : {
			 "Tamriel.HeightMap.0.0.1junk.1.-10.10.0.1.dds",
			 "Tamriel.HeightMap.0.0.1.1.-10.10.1.1.dds",
			 "Tamriel.HeightMap.0.0.1.1.10.10.0.1.dds",
			 "Tamriel.HeightMap.1.0.0.1.-10.10.0.1.dds",
			 "Tamriel.HeightMap.0.2.1.1.-10.10.0.1.dds",
			 "Tamriel.HeightMap.0.0.2147483648.1.-10.10.0.1.dds",
			 "Tamriel.HeightMap.0.0.1.1.-10.10.0.1.2.dds",
			 "Tamriel.Terrain.HeightMap.0.0.1.1.0.1.dds" })
		createMap(overrides / invalid);
	fs::create_directory(overrides / "Tamriel.HeightMap.0.0.1.1.-10.10.0.1.dds");

	TerrainShadows shadows;
	shadows.SetupResources();
	assert(count && shadows.heightmaps.size() == count);
	shadows.cachedHeightmap = &shadows.heightmaps.at("Tamriel");
	const auto original = shadows.cachedHeightmap->path;
	assert(original.parent_path() == generated);
	assert(shadows.cachedHeightmap->pos0.z == -32767 * 8.f && shadows.cachedHeightmap->pos1.z == 32767 * 8.f);
	shadows.ParseHeightmapPath(original, true);
	assert(logger::warnings.empty());
	const auto custom = overrides / "Tamriel.HeightMap.-1.-2.4.5.-1024.1024.-33.99.dds";
	createMap(custom);
	shadows.texHeightMap = std::make_unique<Texture>();
	shadows.texShadowHeight = std::make_unique<Texture>();
	shadows.shadowHeightValid = true;
	std::jthread([&] { shadows.SetupResources(); }).join();
	assert(shadows.cachedHeightmap == &shadows.heightmaps.at("Tamriel"));
	assert(shadows.cachedHeightmap->path == original && logger::warnings.empty());
	assert(shadows.IsHeightMapReadyFor("Tamriel") && !shadows.IsHeightMapReadyFor("Blackreach"));
	assert(shadows.texShadowHeight && shadows.shadowHeightValid);
	assert(shadows.shaderSetups == 2 && shadows.shaderCompiles == 1 && ConstantBuffer::creations == 4);

	globals::d3d::device = &second;
	shadows.resourceRetryFrames = 120;
	shadows.resourceFailureReported = true;
	shadows.SetupResources();
	assert(!shadows.cachedHeightmap && !shadows.texHeightMap && !shadows.texShadowHeight);
	assert(!shadows.shadowHeightValid && !shadows.resourceRetryFrames && !shadows.resourceFailureReported);
	assert(shadows.heightmaps.at("Tamriel").path == original && logger::warnings.empty());
	assert(shadows.shaderCompiles == 2 && ConstantBuffer::creations == 5);

	TerrainShadows overridden;
	overridden.SetupResources();
	overridden.SetupResources();
	assert(overridden.heightmaps.size() == count);
	const auto& selected = overridden.heightmaps.at("Tamriel");
	assert(selected.path == custom);
	assert(selected.pos0.x == -4096.f && selected.pos0.y == 6 * 4096.f && selected.pos0.z == -1024 * 8.f);
	assert(selected.pos1.x == 5 * 4096.f && selected.pos1.y == -2 * 4096.f && selected.pos1.z == 1024 * 8.f);
	assert(selected.zRange.x == -33 * 8.f && selected.zRange.y == 99 * 8.f);
	assert(logger::warnings.size() == 1);
	assert(logger::warnings.front().contains(Util::PathToUtf8(original)));
	assert(logger::warnings.front().contains(Util::PathToUtf8(custom)));

	fs::current_path(previous);
	fs::remove_all(root);
}
