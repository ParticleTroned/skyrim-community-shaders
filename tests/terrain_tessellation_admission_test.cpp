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
#include <vector>

struct float2
{
	float x{}, y{};
};
struct float4
{
	float x{}, y{}, z{}, w{};
};
struct ID3D11Device
{
	int removedReason = 0;
	int GetDeviceRemovedReason() const { return removedReason; }
};
bool FAILED(int result) { return result < 0; }
using json = nlohmann::json;
namespace logger
{
	template <class... Args>
	void info(Args&&...)
	{}
	template <class... Args>
	void error(Args&&...)
	{}
}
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
	namespace d3d
	{
		inline ID3D11Device deviceValue;
		inline ID3D11DeviceContext contextValue;
		inline ID3D11Device* device = &deviceValue;
		inline ID3D11DeviceContext* context = &contextValue;
	}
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
	bool enabled = false, failed = false, deviceRemoved = false;
	struct Status
	{
		bool failed, deviceRemoved;
	};
	Status GetStatus() const { return { failed, deviceRemoved }; }
	void Update(bool requested, bool resetFailure = false)
	{
		if (resetFailure && !requested && !deviceRemoved)
			failed = false;
		if (!requested && enabled)
			Clear();
		enabled = requested && !failed && !deviceRemoved;
	}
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
	int clears = 0;
	void Clear() { ++clears; }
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
	void Fail(std::string_view, bool requiresRestart = false) noexcept;
	struct RecoveryStatus
	{
		bool retryAvailable = false, retryPending = false, restartRequired = false;
	};
	RecoveryStatus GetRecoveryStatus() const;
	bool RequestRetry();
	void ProcessRetry();
	json Control(const json& args);
	void ApplySettingsPatch(const json& patch) { requestedSettings = TerrainTessellationPolicy::Parse(patch, requestedSettings); }
	json GetStatus() const
	{
		const auto status = GetRecoveryStatus();
		return { { "retryPending", status.retryPending }, { "restartRequired", status.restartRequired } };
	}
};

namespace
{
#include "terrain_tessellation_frame_helpers_under_test.h"
}
#include "terrain_tessellation_runtime_under_test.h"

#include "terrain_tessellation_admission_under_test.h"
#include "terrain_tessellation_control_under_test.h"
#include "terrain_tessellation_failure_under_test.h"
#include "terrain_tessellation_history_under_test.h"
#include "terrain_tessellation_readiness_under_test.h"
#include "terrain_tessellation_recovery_under_test.h"
#include "terrain_tessellation_reset_under_test.h"

TerrainTessellation::TerrainTessellation() : runtime(std::make_unique<Runtime>()) {}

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
			globals::d3d::deviceValue = {};
			globals::d3d::device = &globals::d3d::deviceValue;
			globals::d3d::context = &globals::d3d::contextValue;
			TerrainTessellationDecals::available = true;
			TerrainTessellationDecals::protectedGeometry = false;
			TerrainTessellationDecals::queries = 0;
			RE::PlayerCharacter::singleton = &player;
			RE::PlayerCamera::singleton = &camera;
			feature.requestedSettings.Enabled = true;
			feature.runtime->ready.store(true);
			feature.runtime->setupDevice = globals::d3d::device;
			feature.runtime->setupContext = globals::d3d::context;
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

	void TestControlTransitions()
	{
		using namespace TerrainTessellationPolicy;
		Settings baseline;
		baseline.Enabled = true;
		std::vector<Settings> configurations;
		for (uint32_t mode : { FixedMode, AdaptiveMode }) {
			auto base = baseline;
			base.Mode = mode;
			for (const auto& [field, schema] : Schema().at("properties").items()) {
				json values;
				if (schema.at("type") == "boolean")
					values = { false, true };
				else if (schema.contains("enum"))
					values = schema.at("enum");
				else if (schema.at("type") == "integer") {
					values = json::array();
					for (uint32_t value = schema.at("minimum"); value <= schema.at("maximum").get<uint32_t>(); ++value)
						values.push_back(value);
				} else
					values = { schema.at("minimum"), schema.at("default"), schema.at("maximum") };
				for (const auto& value : values)
					configurations.push_back(Parse({ { field, value } }, base));
			}
		}
		for (bool vr : { false, true }) {
			Fixture fixture;
			globals::game::isVR = vr;
			auto& feature = fixture.feature;
			feature.Reset();
			const auto shaderClears = feature.runtime->pipelines.clears;
			for (const auto& configuration : configurations) {
				for (const auto& settings : { configuration, baseline }) {
					feature.Control({ { "terrainTessellation", settings } });
					feature.Reset();
					const auto& frame = feature.runtime->frame;
					const auto factor = settings.Mode == FixedMode ? settings.FixedFactor : settings.AdaptiveMaxFactor;
					const bool enabled = settings.Enabled && settings.Strength > 0 && factor > 1;
					Require(feature.runtime->frameEnabled == enabled && feature.runtime->stagesRequired.load() == enabled &&
								!feature.runtime->failed.load() && !feature.GetRecoveryStatus().retryPending,
						"A valid control transition did not resume without retry");
					Require(feature.runtime->pipelines.clears == shaderClears, "A slider edit invalidated compiled terrain stages");
					if (!enabled)
						continue;
					Require(frame.quality.x == settings.FixedFactor && frame.quality.y == settings.AdaptiveMaxFactor &&
								frame.quality.z == settings.AdaptiveErrorPixels && frame.quality.w == settings.Mode &&
								frame.surface.x == settings.Strength && frame.surface.y == settings.RiseLimit &&
								frame.surface.z == settings.FadeFraction && frame.playerRange.w == settings.Range &&
								frame.shape.x == settings.Curvature && frame.shape.y == settings.SmoothingRadius &&
								frame.shape.z == settings.SmoothingAmount && frame.shape.w == float(settings.SurfaceNormals),
						"A control did not reach its matching frame constant");
					feature.runtime->cache.quads[&fixture.geometry] = std::make_shared<TerrainTessellationCache::Quad>();
					fixture.DrawSmoothed();
				}
			}
		}
		globals::game::isVR = false;
	}

	void TestShapeHistory()
	{
		Fixture fixture;
		auto& feature = fixture.feature;
		feature.Reset();
		const auto originalShape = feature.runtime->frame.shape;
		const auto clears = feature.runtime->pipelines.clears;
		fixture.DrawSmoothed();
		feature.Control({ { "terrainTessellation", { { "Curvature", 1.75f }, { "SmoothingRadius", 384.0f }, { "SmoothingAmount", 0.6f } } } });
		feature.Reset();
		const auto& previous = feature.runtime->frame.previousShape;
		Require(previous.x == originalShape.x && previous.y == originalShape.y && previous.z == originalShape.z,
			"Shape edits must retain the previous surface for motion vectors");
		Require(feature.runtime->pipelines.clears == clears && globals::features::upscaling.resets == 0,
			"Shape edits must use motion history without rebuilding shaders");
		feature.Control({ { "terrainTessellation", { { "SurfaceNormals", true } } } });
		feature.Reset();
		Require(globals::state->permutationData.TerrainHistoryReset == 1 && globals::features::upscaling.resets == 1,
			"Normal changes without geometry motion must invalidate old lighting history");
		feature.Reset();
		Require(globals::state->permutationData.TerrainHistoryReset == 0 && globals::features::upscaling.resets == 1,
			"Unchanged normals must retain temporal history");
		feature.requestedSettings.Enabled = false;
		feature.Reset();
		feature.requestedSettings.Enabled = true;
		feature.requestedSettings.Curvature = 0.5f;
		feature.Reset();
		Require(feature.runtime->frame.previousSurface.x == 0 && feature.runtime->frame.previousShape.x == 0.5f,
			"Re-enabled terrain must start with native previous geometry and valid shape constants");
		Require(globals::state->permutationData.TerrainHistoryReset == 1 && globals::features::upscaling.resets == 3,
			"Re-enabled surface normals must invalidate lighting at unchanged native-height knots");
		Fixture firstFrame;
		firstFrame.feature.requestedSettings.SurfaceNormals = true;
		firstFrame.feature.Reset();
		Require(globals::state->permutationData.TerrainHistoryReset == 1 && globals::features::upscaling.resets == 1,
			"Surface normals enabled at startup must invalidate native lighting history");
	}

	void TestSurfaceLightingEdits()
	{
		for (const auto& patch : { json{ { "Curvature", 1.5f } }, json{ { "SmoothingRadius", 384.0f } },
				 json{ { "SmoothingAmount", 0.75f } }, json{ { "Strength", 0.5f } }, json{ { "RiseLimit", 12.0f } },
				 json{ { "Range", 512.0f } }, json{ { "FadeFraction", 0.25f } } }) {
			Fixture fixture;
			auto& feature = fixture.feature;
			feature.requestedSettings.SurfaceNormals = true;
			feature.requestedSettings.FixedFactor = 1;
			feature.requestedSettings.SmoothingAmount = 0.5f;
			feature.Reset();
			fixture.DrawSmoothed();
			const auto resets = globals::features::upscaling.resets;
			feature.Control({ { "terrainTessellation", patch } });
			feature.Reset();
			Require(globals::features::upscaling.resets == resets + 1,
				"Shape controls can change surface lighting at stationary knots and must reset history");
			feature.Reset();
			Require(globals::features::upscaling.resets == resets + 1,
				"Unchanged surface lighting must not repeatedly reset history");
		}
		Fixture fixture;
		auto& feature = fixture.feature;
		feature.requestedSettings.SurfaceNormals = true;
		feature.requestedSettings.FixedFactor = 1;
		feature.requestedSettings.Range = 0;
		feature.Reset();
		fixture.DrawSmoothed();
		const auto resets = globals::features::upscaling.resets;
		feature.Control({ { "terrainTessellation", { { "SmoothingRadius", 384.0f }, { "FadeFraction", 0.25f } } } });
		feature.Reset();
		Require(globals::features::upscaling.resets == resets, "Inactive broad and range controls must retain history");
		feature.Control({ { "terrainTessellation", { { "Curvature", 1.5f } } } });
		feature.Reset();
		Require(globals::features::upscaling.resets == resets + 1,
			"Factor-one curvature changes affect normals even when every vertex height stays native");
		feature.requestedSettings.SurfaceNormals = false;
		feature.requestedSettings.FixedFactor = 4;
		feature.Reset();
		const auto nativeNormalResets = globals::features::upscaling.resets;
		feature.Control({ { "terrainTessellation", { { "Curvature", 0.5f }, { "SmoothingAmount", 0.5f } } } });
		feature.Reset();
		Require(globals::features::upscaling.resets == nativeNormalResets, "Native lighting must retain geometry motion history");
	}

	void TestRecovery()
	{
		Fixture fixture;
		auto& feature = fixture.feature;
		feature.Reset();
		fixture.DrawSmoothed();
		const auto settings = feature.GetSettings();
		feature.Fail("pixel binding unavailable");
		Require(!feature.runtime->frameEnabled && !feature.runtime->stagesRequired.load(), "Failure must immediately retain native draws");
		Require(feature.RequestRetry() && !feature.RequestRetry(), "Only one explicit retry may be pending");
		Require(feature.runtime->failed.load(), "Queuing recovery must not clear a failure on the caller thread");
		globals::state->loading = true;
		feature.Reset();
		Require(feature.GetRecoveryStatus().retryPending && feature.runtime->failed.load(), "Loading must postpone recovery");
		globals::state->loading = false;
		globals::state->safeMode = true;
		feature.Reset();
		Require(feature.GetRecoveryStatus().retryPending && feature.runtime->failed.load(), "Save/load safe mode must postpone recovery");
		globals::state->safeMode = false;
		globals::state->isMapMenuOpen = true;
		feature.Reset();
		Require(feature.GetRecoveryStatus().retryPending && feature.runtime->failed.load(), "The map must postpone recovery");
		globals::state->isMapMenuOpen = false;
		globals::shaderCache->compiling = true;
		feature.Reset();
		Require(feature.GetRecoveryStatus().retryPending && !feature.runtime->frameEnabled, "Compilation must postpone recovery with native terrain");
		globals::shaderCache->compiling = false;
		const auto clears = feature.runtime->pipelines.clears;
		feature.Reset();
		Require(!feature.runtime->failed.load() && feature.runtime->failure.empty() && !feature.GetRecoveryStatus().retryPending,
			"A validated retry must clear the old failure and consume the request");
		Require(feature.runtime->pipelines.clears == clears + 1 && feature.runtime->admissions.empty(), "Retry must rebuild stages and retire stale admissions");
		Require(globals::state->permutationData.TerrainHistoryReset == 1, "A regenerated surface must invalidate temporal history");
		Require(feature.GetSettings() == settings && feature.runtime->frameEnabled && feature.runtime->stagesRequired.load(),
			"Retry must retain settings and resume ordinary admission");
		feature.runtime->cache.quads[&fixture.geometry] = std::make_shared<TerrainTessellationCache::Quad>();
		feature.BeginPass(&fixture.shader, &fixture.pass);
		Require(feature.activePass.load() && !feature.runtime->admission->previousSmoothed, "The recovered surface must start with native previous-frame geometry");
		feature.EndPass();
		Require(!feature.RequestRetry(), "A healthy surface must not accept redundant rebuilds");
		feature.Fail("persistent mismatch");
		feature.Reset();
		Require(feature.runtime->failed.load() && !feature.GetRecoveryStatus().retryPending, "A repeated failure must not create an automatic retry loop");
		Require(feature.RequestRetry(), "A repeated recoverable failure must remain explicitly retryable");
	}

	void TestRecoverySafety()
	{
		for (int failure = 0; failure < 4; ++failure) {
			Fixture fixture;
			auto& feature = fixture.feature;
			feature.Fail("initial failure");
			if (failure == 0) {
				feature.Fail("hook failure", true);
				Require(feature.runtime->failure == "hook failure", "A permanent failure must supersede a recoverable failure");
			} else if (failure == 1)
				feature.runtime->cache.deviceRemoved = true;
			else if (failure == 2)
				TerrainTessellationDecals::available = false;
			else
				feature.runtime->ready.store(false);
			Require(feature.GetRecoveryStatus().restartRequired && !feature.RequestRetry(), "Unavailable device or safety resources must require restart");
		}
		for (int failure = 0; failure < 3; ++failure) {
			Fixture fixture;
			auto& feature = fixture.feature;
			feature.Fail("retryable failure");
			Require(feature.RequestRetry(), "A recoverable failure must queue");
			if (failure == 0)
				globals::d3d::context = nullptr;
			else if (failure == 1)
				globals::d3d::deviceValue.removedReason = -1;
			else {
				TerrainTessellationDecals::available = false;
				globals::state->loading = true;
			}
			feature.Reset();
			const auto status = feature.GetRecoveryStatus();
			Require(status.restartRequired && !status.retryPending && !feature.runtime->frameEnabled, "Pending recovery must revalidate dependencies and retain native fallback");
		}
		Fixture fixture;
		auto& feature = fixture.feature;
		feature.runtime->cache.failed = true;
		Require(feature.RequestRetry(), "A recoverable terrain cache failure must also be retryable");
		feature.Reset();
		Require(!feature.runtime->cache.failed && feature.runtime->frameEnabled, "Cache recovery must use the existing reset path");
	}

	void TestRecoveryControl()
	{
		json spec{ { "description", "" } };
#include "terrain_tessellation_schema_under_test.h"
		Require(spec["inputSchema"]["properties"]["terrainOperation"]["enum"] == json::array({ "inspect", "retry" }), "The registered schema must expose the recovery action");
		for (const auto* field : { "retryAvailable", "retryPending", "restartRequired" })
			Require(terrainStatus[field]["type"] == "boolean", "The registered schema must describe recovery status");
		Fixture fixture;
		auto& feature = fixture.feature;
		feature.Fail("retryable failure");
		const auto settings = feature.GetSettings();
		for (const auto& args : { json{ { "terrainOperation", "unknown" } }, json{ { "terrainOperation", 1 } },
				 json{ { "terrainOperation", "retry" }, { "terrainTessellation", { { "Enabled", false } } } }, json{ { "retry", true } } }) {
			bool rejected = false;
			try {
				feature.Control(args);
			} catch (const std::exception&) {
				rejected = true;
			}
			Require(rejected && feature.GetSettings() == settings && !feature.GetRecoveryStatus().retryPending, "Invalid recovery controls must not partially apply settings or queue work");
		}
		Require(!feature.Control(json::object()).at("retryPending").get<bool>(), "Inspection must not queue recovery");
		const auto queued = feature.Control({ { "terrainOperation", "retry" } });
		Require(queued.at("retryPending").get<bool>() && queued.at("sessionOnly").get<bool>(), "The control must report queued recovery without persisting it");
		Require(feature.Control({ { "terrainOperation", "retry" } }).at("errorCode") == "retry_unavailable", "Duplicate requests must return an explicit rejection");
		Require(feature.GetSettings() == settings, "Recovery controls must preserve settings");
	}
}

int main()
{
	try {
		TestControlTransitions();
		TestShapeHistory();
		TestSurfaceLightingEdits();
		TestRecovery();
		TestRecoverySafety();
		TestRecoveryControl();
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
		for (uint32_t mode : { TerrainTessellationPolicy::FixedMode, TerrainTessellationPolicy::AdaptiveMode }) {
			for (bool normals : { false, true }) {
				Fixture fixture;
				auto& feature = fixture.feature;
				feature.requestedSettings.Mode = mode;
				feature.requestedSettings.FixedFactor = 1;
				feature.requestedSettings.AdaptiveMaxFactor = 1;
				feature.requestedSettings.SurfaceNormals = normals;
				feature.requestedSettings.SmoothingAmount = normals ? 0.0f : 0.5f;
				feature.Reset();
				fixture.DrawSmoothed();
				Require(feature.runtime->frameEnabled && feature.runtime->stagesRequired.load(),
					"Factor one must retain broad knot displacement and surface lighting");
				feature.requestedSettings.SurfaceNormals = false;
				feature.requestedSettings.SmoothingRadius = 0;
				feature.Reset();
				Require(!feature.runtime->frameEnabled, "Factor one without effective shape controls must retain the native fast path");
			}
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
