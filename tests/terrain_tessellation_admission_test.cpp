#include "Features/TerrainTessellationSettings.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>

struct float2
{
	float x{}, y{};
};
struct float4
{
	float x{}, y{}, z{}, w{};
};
struct ID3D11Device
{};
struct ID3D11DeviceContext
{};
struct ID3D11DeviceContext1
{};
struct ID3D11Buffer
{};
namespace winrt
{
	template <class T>
	using com_ptr = std::shared_ptr<T>;
}
namespace RE
{
	struct NiPoint3
	{
		float x{}, y{}, z{};
	};
	struct BSGeometry
	{};
	struct BSShader
	{
		enum class Type
		{
			Lighting,
			Utility
		};
	};
	struct BSShaderProperty
	{
		enum class EShaderPropertyFlag
		{
			kMultiTextureLandscape
		};
		struct Flags
		{
			bool landscape = true;
			bool all(EShaderPropertyFlag) const { return landscape; }
		} flags;
	};
	struct BSRenderPass
	{
		BSGeometry* geometry{};
		BSShaderProperty* shaderProperty{};
	};
	struct CameraRoot
	{
		struct World
		{
			NiPoint3 translate;
		} world;
	};
	struct PlayerCharacter
	{
		inline static PlayerCharacter* singleton{};
		static PlayerCharacter* GetSingleton() { return singleton; }
		NiPoint3 GetPosition() const { return position; }
		NiPoint3 position;
	};
	struct PlayerCamera
	{
		inline static PlayerCamera* singleton{};
		static PlayerCamera* GetSingleton() { return singleton; }
		CameraRoot* cameraRoot{};
	};
}
namespace Util
{
	float2 ConvertToDynamic(float2 value) { return value; }
}
namespace globals
{
	struct ShaderCache
	{
		bool enabled = true, compiling = false;
		bool IsEnabled() const { return enabled; }
		bool IsCompiling() const { return compiling; }
	};
	struct State
	{
		struct Permutation
		{
			uint32_t TerrainHistoryReset = 0;
		} permutationData;
		bool enableVShaders = true, enablePShaders = true, shaderEnabled = true;
		bool loading = false, safeMode = false, isMapMenuOpen = false;
		bool ShaderEnabled(RE::BSShader::Type) const { return shaderEnabled; }
		bool IsMainOrLoadingMenuOpen() const { return loading; }
		bool IsSaveLoadSafeModeActive() const { return safeMode; }
		uint64_t GetShaderDefinesGeneration() const { return 1; }
	};
	inline ShaderCache shaderCacheState;
	inline ShaderCache* shaderCache = &shaderCacheState;
	inline State stateValue;
	inline State* state = &stateValue;
	namespace game
	{
		inline bool isVR = false;
		struct FrameBuffer
		{
			struct Projection
			{
				float _22 = 1;
			} projection;
			Projection GetCameraProjUnjittered(int = 0) const { return projection; }
		};
		inline FrameBuffer frameBufferCached;
		struct Graphics
		{
			int screenHeight = 1080;
		};
		inline Graphics graphics;
		inline Graphics* graphicsState = &graphics;
	}
	namespace features
	{
		struct Upscaling
		{
			bool loaded = true;
			int resets = 0;
			void RequestHistoryReset() { ++resets; }
		};
		inline Upscaling upscaling;
	}
}
namespace TerrainTessellationDecals
{
	inline bool available = true, protectedGeometry = false;
	inline int queries = 0;
	void AdvanceFrame() {}
	bool IsAvailable() noexcept { return available; }
	bool IsProtected(RE::BSGeometry*) noexcept
	{
		++queries;
		return !available || protectedGeometry;
	}
}
struct TerrainTessellationCache
{
	struct Quad
	{
		RE::NiPoint3 worldOrigin;
		float2 modelMinimum{}, modelMaximum{ 2048, 2048 };
	};
	std::unordered_map<RE::BSGeometry*, std::shared_ptr<const Quad>> quads;
	bool enabled = false, failed = false;
	void Update(bool requested, bool = false) { enabled = requested && !failed; }
	bool IsEnabled() const noexcept { return enabled; }
	void Clear()
	{
		enabled = false;
		quads.clear();
	}
	std::shared_ptr<const Quad> Find(RE::BSGeometry* geometry) const
	{
		const auto found = quads.find(geometry);
		return enabled && found != quads.end() ? found->second : nullptr;
	}
};
struct TerrainTessellationPipelines
{
	void Clear() {}
};

struct TerrainTessellation
{
	using Settings = TerrainTessellationPolicy::Settings;
	struct Runtime;
	TerrainTessellation();
	Settings requestedSettings;
	bool loaded = true;
	std::unique_ptr<Runtime> runtime;
	std::atomic_bool activePass{ false };
	Settings GetSettings() const { return requestedSettings; }
	void Reset();
	void BeginPass(RE::BSShader*, RE::BSRenderPass*);
	void EndPass();
	void ResetTemporalHistory() noexcept;
	bool IsPerformanceCostMeasurementReady() const;
	void Fail(std::string_view) noexcept;
};

namespace
{
#include "terrain_tessellation_frame_helpers_under_test.h"
}
#include "terrain_tessellation_runtime_under_test.h"

#include "terrain_tessellation_admission_under_test.h"
#include "terrain_tessellation_history_under_test.h"
#include "terrain_tessellation_readiness_under_test.h"
#include "terrain_tessellation_reset_under_test.h"

TerrainTessellation::TerrainTessellation() : runtime(std::make_unique<Runtime>()) {}
void TerrainTessellation::Fail(std::string_view) noexcept
{
	runtime->failed.store(true);
	runtime->frameEnabled = false;
	activePass.store(false);
}

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	struct Fixture
	{
		RE::PlayerCharacter player;
		RE::CameraRoot cameraRoot;
		RE::PlayerCamera camera{ &cameraRoot };
		RE::BSGeometry geometry;
		RE::BSShader shader;
		RE::BSShaderProperty property;
		RE::BSRenderPass pass{ &geometry, &property };
		TerrainTessellation feature;
		Fixture()
		{
			globals::shaderCacheState = {};
			globals::stateValue = {};
			globals::features::upscaling = {};
			TerrainTessellationDecals::available = true;
			TerrainTessellationDecals::protectedGeometry = false;
			TerrainTessellationDecals::queries = 0;
			RE::PlayerCharacter::singleton = &player;
			RE::PlayerCamera::singleton = &camera;
			feature.requestedSettings.Enabled = true;
			feature.runtime->ready.store(true);
			feature.runtime->cache.quads[&geometry] = std::make_shared<TerrainTessellationCache::Quad>();
		}
		void DrawSmoothed()
		{
			feature.BeginPass(&shader, &pass);
			Require(feature.activePass.load() && feature.runtime->admission, "Eligible native terrain must be admitted");
			feature.runtime->admission->smoothed = true;
			feature.EndPass();
		}
	};
}

int main()
{
	try {
		{
			Fixture fixture;
			auto& feature = fixture.feature;
			feature.Reset();
			Require(feature.IsPerformanceCostMeasurementReady(), "An enabled prepared surface must be measurable");
			fixture.DrawSmoothed();
			TerrainTessellationDecals::protectedGeometry = true;
			fixture.DrawSmoothed();
			Require(TerrainTessellationDecals::queries == 1, "All passes in one frame must share one decal admission snapshot");
			feature.Reset();
			feature.BeginPass(&fixture.shader, &fixture.pass);
			Require(!feature.activePass.load() && globals::features::upscaling.resets == 1, "A newly protected quad must draw native and invalidate old smooth history");
			feature.BeginPass(&fixture.shader, &fixture.pass);
			Require(globals::features::upscaling.resets == 1, "Repeated native passes must not repeat a frame history reset");
			Require(globals::state->permutationData.TerrainHistoryReset == 1, "Native TAA must receive the terrain history reset");
			TerrainTessellationDecals::protectedGeometry = false;
			feature.Reset();
			Require(globals::state->permutationData.TerrainHistoryReset == 0, "Native TAA reset must clear at the next frame boundary");
			feature.BeginPass(&fixture.shader, &fixture.pass);
			Require(feature.activePass.load() && !feature.runtime->admission->previousSmoothed, "Unprotected terrain must resume from native previous-frame geometry");
		}
		{
			Fixture fixture;
			fixture.feature.Reset();
			fixture.DrawSmoothed();
			globals::features::upscaling.loaded = false;
			fixture.feature.requestedSettings.Enabled = false;
			fixture.feature.Reset();
			Require(globals::state->permutationData.TerrainHistoryReset == 1 && globals::features::upscaling.resets == 0,
				"Native TAA reset must work without Upscaling loaded");
		}
		for (int transition = 0; transition < 4; ++transition) {
			Fixture fixture;
			auto& feature = fixture.feature;
			feature.Reset();
			fixture.DrawSmoothed();
			if (transition == 0)
				feature.requestedSettings.Enabled = false;
			if (transition == 1)
				feature.requestedSettings.Strength = 0;
			if (transition == 2)
				feature.requestedSettings.FixedFactor = 1;
			if (transition == 3) {
				feature.requestedSettings.Mode = TerrainTessellationPolicy::AdaptiveMode;
				feature.requestedSettings.AdaptiveMaxFactor = 1;
			}
			Require(!feature.IsPerformanceCostMeasurementReady(), "Native settings must wait until the frame boundary before measurement");
			feature.Reset();
			Require(feature.IsPerformanceCostMeasurementReady(), "Applied native settings must be measurable");
			feature.BeginPass(&fixture.shader, &fixture.pass);
			Require(!feature.runtime->frameEnabled && !feature.runtime->cache.enabled && !feature.runtime->stagesRequired.load() && !feature.activePass.load(),
				"Disabled or factor-one terrain must issue native draws immediately without transition tessellation");
			Require(globals::features::upscaling.resets == 1, "Disabling an active smooth surface must reset temporal history");
		}
		for (int transition = 0; transition < 2; ++transition) {
			Fixture fixture;
			auto& feature = fixture.feature;
			feature.Reset();
			fixture.DrawSmoothed();
			if (transition == 0)
				fixture.player.position = { 8192, 8192, 0 };
			else
				feature.runtime->cache.quads.clear();
			feature.Reset();
			feature.BeginPass(&fixture.shader, &fixture.pass);
			Require(!feature.activePass.load() && globals::features::upscaling.resets == 1, "Missing or out-of-range formerly smoothed quads must return native with a history reset");
		}
		for (int failure = 0; failure < 2; ++failure) {
			Fixture fixture;
			auto& feature = fixture.feature;
			feature.Reset();
			fixture.DrawSmoothed();
			if (failure == 0)
				TerrainTessellationDecals::available = false;
			else
				feature.runtime->cache.failed = true;
			feature.Reset();
			Require(!feature.runtime->frameEnabled && !feature.runtime->stagesRequired.load() && globals::features::upscaling.resets == 1,
				"Unavailable surface dependencies must disable synchronous shader demand and reset old history");
			Require(!feature.IsPerformanceCostMeasurementReady(), "Unavailable dependencies must prevent an enabled measurement");
		}
		std::puts("Terrain tessellation frame admission and native transitions passed");
		return 0;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
