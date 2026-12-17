#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace RE
{
	struct BSShader
	{
		enum class Type
		{
			ImageSpace,
			Lighting
		};
		Type shaderType = Type::ImageSpace;
		const char* fxpFilename = nullptr;
	};
	struct BSComputeShader
	{};
	struct BSImagespaceShader : BSShader
	{
		const char* name = nullptr;
		const char* originalShaderName = nullptr;
		BSComputeShader* computeShader = nullptr;
		bool isComputeShader = false;
		static inline bool allocationSucceeds = true;
		static inline unsigned allocationAttempts = 0;
		static inline std::vector<std::unique_ptr<BSImagespaceShader>> allocations;
		static BSImagespaceShader* Create()
		{
			++allocationAttempts;
			if (!allocationSucceeds)
				return nullptr;
			return allocations.emplace_back(std::make_unique<BSImagespaceShader>()).get();
		}
	};
}
namespace logger
{
	unsigned errors = 0;
	template <class... Args>
	void error(const char*, Args&&...)
	{
		++errors;
	}
}
namespace SIE
{
	struct ShaderCache
	{
		enum class ComputeShaderLookup
		{
			Draw,
			Precompile
		};
		struct Request
		{
			const RE::BSImagespaceShader* shader;
			uint32_t descriptor;
			ComputeShaderLookup lookup;
		};
		std::atomic_bool backgroundCompilation{ false };
		std::vector<Request> requests;
		void GetComputeShader(const RE::BSImagespaceShader& shader, uint32_t descriptor, ComputeShaderLookup lookup)
		{
			requests.push_back({ &shader, descriptor, lookup });
		}
	};
}

// Engine stand-ins exercise production bounds and dispatch policy without D3D.
struct float2
{
	float x, y;
};
struct float4
{
	float x, y, z, w;
};
constexpr int D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION = 16384;
struct State
{
	float2 screenSize{ 2000, 1000 };
};
namespace globals
{
	inline SIE::ShaderCache cacheStorage;
	inline SIE::ShaderCache* shaderCache = &cacheStorage;
	inline State storage;
	inline State* state = &storage;
	namespace game
	{
		inline bool isVR = false;
		inline int graphicsStorage = 0;
		inline int* graphicsState = &graphicsStorage;
		inline float nearStorage = 1, farStorage = 1000;
		inline float* cameraNear = &nearStorage;
		inline float* cameraFar = &farStorage;
	}
}
namespace Util
{
	inline float2 renderSize{ 1000, 500 };
	float2 ConvertToDynamic(float2) { return renderSize; }
	inline float4 cameraData{ 1000, 1, 0, 999 };
	float4 GetCameraData() { return cameraData; }
}
struct ConstantBuffer
{
	int updates = 0;
	template <class T>
	void Update(const T&)
	{
		++updates;
	}
};
struct VolumetricLighting
{
	struct VLData
	{
		int32_t screenX, screenY, screenXMin1, screenYMin1, eyeWidth;
		uint32_t horizontalGroupsPerEye, pad[2];
		float4 cameraData;
	} vlData{};
	ConstantBuffer* vlDataCB = nullptr;
	bool blurDimensionsValid = false;
	static constexpr int32_t BlurThreadGroupSizeX = 256;
	static constexpr int32_t BlurThreadGroupSizeY = 256;
	static constexpr int32_t BlurWindow = 12;
#include "volumetric_wrappers_under_test.h"
	ComputeShaderWrapper generateCS, raymarchCS, blurHCS, blurVCS;
	RE::BSImagespaceShader* GetOrCreateGenerateCS(RE::BSComputeShader*);
	RE::BSImagespaceShader* GetOrCreateRaymarchCS(RE::BSComputeShader*);
	RE::BSImagespaceShader* GetOrCreateBlurHCS(RE::BSComputeShader*);
	RE::BSImagespaceShader* GetOrCreateBlurVCS(RE::BSComputeShader*);
	void GenerateShaderPermutations(RE::BSShader*);
	void UpdateBlurDimensions();
	void SetGroupCountsHCS(uint32_t&, uint32_t&) const;
	void SetGroupCountsVCS(uint32_t&, uint32_t&) const;
};
#include "volumetric_blur_under_test.h"
#include "volumetric_wrapper_factory_under_test.h"

#define CHECK(condition)                                                 \
	do {                                                                 \
		if (!(condition)) {                                              \
			std::fprintf(stderr, "Line %d: %s\n", __LINE__, #condition); \
			return 1;                                                    \
		}                                                                \
	} while (false)

int main()
{
	ConstantBuffer buffer;
	VolumetricLighting lighting;
	lighting.vlDataCB = &buffer;
	RE::BSShader native;
	auto& cache = globals::cacheStorage;
	for (const auto* name : { static_cast<const char*>(nullptr), "", "Unrelated" }) {
		native.fxpFilename = name;
		lighting.GenerateShaderPermutations(&native);
	}
	native.fxpFilename = "ISVolumetricLighting";
	native.shaderType = RE::BSShader::Type::Lighting;
	lighting.GenerateShaderPermutations(&native);
	native.shaderType = RE::BSShader::Type::ImageSpace;
	cache.backgroundCompilation = true;
	lighting.GenerateShaderPermutations(&native);
	CHECK(RE::BSImagespaceShader::allocationAttempts == 0 && cache.requests.empty());
	cache.backgroundCompilation = false;
	lighting.GenerateShaderPermutations(&native);
	CHECK(RE::BSImagespaceShader::allocationAttempts == 4 && cache.requests.size() == 4);
	constexpr std::array names{ "Generate", "Raymarch", "BlurH", "BlurV" };
	std::array<RE::BSComputeShader, 4> computes;
	const std::array wrappers{
		lighting.GetOrCreateGenerateCS(&computes[0]), lighting.GetOrCreateRaymarchCS(&computes[1]),
		lighting.GetOrCreateBlurHCS(&computes[2]), lighting.GetOrCreateBlurVCS(&computes[3])
	};
	lighting.GenerateShaderPermutations(&native);
	CHECK(RE::BSImagespaceShader::allocationAttempts == 4 && cache.requests.size() == 8);
	for (size_t i = 0; i < wrappers.size(); ++i) {
		CHECK(cache.requests[i].shader == wrappers[i] && cache.requests[i + 4].shader == wrappers[i]);
		CHECK(wrappers[i]->computeShader == &computes[i] && wrappers[i]->isComputeShader);
		CHECK(wrappers[i]->shaderType == RE::BSShader::Type::ImageSpace);
		const auto source = std::string("ISVolumetricLighting") + names[i] + "CS";
		const auto name = std::string("BSImagespaceShaderVolumetricLighting") + names[i] + "CS";
		CHECK(wrappers[i]->fxpFilename == source && wrappers[i]->originalShaderName == source && wrappers[i]->name == name);
		CHECK(cache.requests[i].descriptor == 0 && cache.requests[i].lookup == SIE::ShaderCache::ComputeShaderLookup::Precompile);
	}
	VolumetricLighting recovering;
	RE::BSImagespaceShader::allocationSucceeds = false;
	recovering.GenerateShaderPermutations(&native);
	recovering.GenerateShaderPermutations(&native);
	CHECK(logger::errors == 4 && cache.requests.size() == 8);
	RE::BSImagespaceShader::allocationSucceeds = true;
	recovering.GenerateShaderPermutations(&native);
	CHECK(cache.requests.size() == 12 && logger::errors == 4);
	CHECK(!recovering.generateCS.allocationFailureLogged && !recovering.raymarchCS.allocationFailureLogged &&
		  !recovering.blurHCS.allocationFailureLogged && !recovering.blurVCS.allocationFailureLogged);
	struct Case
	{
		bool vr;
		int width, height;
		uint32_t horizontalGroups, verticalGroups;
	};
	for (const auto& test : std::array{
			 Case{ false, 1, 1, 1, 1 },
			 Case{ false, 232, 232, 1, 1 },
			 Case{ false, 233, 233, 2, 2 },
			 Case{ true, 2, 1, 2, 1 },
			 Case{ true, 464, 232, 2, 1 },
			 Case{ true, 465, 233, 4, 2 },
			 Case{ true, 1001, 697, 6, 4 } }) {
		globals::game::isVR = test.vr;
		Util::renderSize = { float(test.width), float(test.height) };
		lighting.UpdateBlurDimensions();
		CHECK(lighting.blurDimensionsValid);
		CHECK(lighting.vlData.screenXMin1 == test.width - 1);
		CHECK(lighting.vlData.screenYMin1 == test.height - 1);
		CHECK(lighting.vlData.eyeWidth == (test.vr ? test.width / 2 : test.width));
		uint32_t x = 999, y = 999;
		lighting.SetGroupCountsHCS(x, y);
		CHECK(x == test.horizontalGroups && y == uint32_t(test.height));
		lighting.SetGroupCountsVCS(x, y);
		CHECK(x == uint32_t(test.width) && y == test.verticalGroups);
	}

	Util::renderSize = { 500.9f, 250.9f };
	lighting.UpdateBlurDimensions();
	CHECK(lighting.vlData.screenX == 500 && lighting.vlData.screenY == 250);
	CHECK(lighting.blurHCS.shader == wrappers[2] && lighting.blurVCS.shader == wrappers[3]);
	globals::storage.screenSize.x = 1999;
	lighting.UpdateBlurDimensions();
	CHECK(lighting.blurHCS.shader == wrappers[2] && lighting.blurVCS.shader == wrappers[3]);

	const auto valid = lighting.vlData;
	const int updates = buffer.updates;
	const float nan = std::numeric_limits<float>::quiet_NaN();
	const float infinity = std::numeric_limits<float>::infinity();
	for (float invalid : { nan, infinity, -infinity, -1.0f, 0.0f, 0.5f, 1.0f, 2000.0f }) {
		Util::renderSize = { invalid, 250 };
		lighting.UpdateBlurDimensions();
		CHECK(!lighting.blurDimensionsValid && buffer.updates == updates);
		CHECK(lighting.vlData.screenX == valid.screenX && lighting.vlData.screenY == valid.screenY);
	}
	for (float invalid : { nan, infinity, -1.0f, 0.0f, 0.5f, 1001.0f }) {
		Util::renderSize = { 500, invalid };
		lighting.UpdateBlurDimensions();
		CHECK(!lighting.blurDimensionsValid && buffer.updates == updates);
	}
	Util::renderSize = { 500, 250 };
	for (float invalid : { nan, infinity, -1.0f, 0.0f, 1.0f, 16385.0f }) {
		globals::storage.screenSize.x = invalid;
		lighting.UpdateBlurDimensions();
		CHECK(!lighting.blurDimensionsValid && buffer.updates == updates);
	}
	globals::storage.screenSize = { 16384, 16384 };
	Util::renderSize = globals::storage.screenSize;
	lighting.UpdateBlurDimensions();
	CHECK(lighting.blurDimensionsValid);
	uint32_t x = 0, y = 0;
	lighting.SetGroupCountsHCS(x, y);
	CHECK(x == 72 && y == 16384);
	lighting.SetGroupCountsVCS(x, y);
	CHECK(x == 16384 && y == 71);
	lighting.vlDataCB = nullptr;
	lighting.UpdateBlurDimensions();
	CHECK(!lighting.blurDimensionsValid);
	lighting.vlDataCB = &buffer;
	globals::game::graphicsState = nullptr;
	lighting.UpdateBlurDimensions();
	CHECK(!lighting.blurDimensionsValid);
	globals::game::graphicsState = &globals::game::graphicsStorage;
	globals::state = nullptr;
	lighting.UpdateBlurDimensions();
	CHECK(!lighting.blurDimensionsValid);
	globals::state = &globals::storage;
	lighting.UpdateBlurDimensions();
	CHECK(lighting.blurDimensionsValid);
	const auto validCamera = Util::cameraData;
	const auto cameraUpdates = buffer.updates;
	for (float4 invalidCamera : { float4{ 1, 1, 0, 1 }, float4{ 1000, 0, 0, 1000 },
			 float4{ infinity, 1, 0, 1 }, float4{ 1000, nan, 0, 1 }, float4{ 1000, 1, 0, 0 } }) {
		Util::cameraData = invalidCamera;
		lighting.UpdateBlurDimensions();
		CHECK(!lighting.blurDimensionsValid && buffer.updates == cameraUpdates);
	}
	Util::cameraData = validCamera;
	for (auto** missing : { &globals::game::cameraNear, &globals::game::cameraFar }) {
		const auto saved = *missing;
		*missing = nullptr;
		lighting.UpdateBlurDimensions();
		CHECK(!lighting.blurDimensionsValid && buffer.updates == cameraUpdates);
		*missing = saved;
	}
	lighting.UpdateBlurDimensions();
	CHECK(lighting.blurDimensionsValid && lighting.vlData.cameraData.x == validCamera.x);
	std::puts("Volumetric blur bounds, dispatch and cache regression cases passed.");
}
