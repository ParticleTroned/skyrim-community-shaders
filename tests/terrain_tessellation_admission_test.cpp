#include "Features/TerrainTessellation/TerrainTessellationCullingPolicy.h"
#include "Features/TerrainTessellation/TerrainTessellationDecalDiagnostics.h"
#include "Features/TerrainTessellation/TerrainTessellationMaterialPolicy.h"
#include "Features/TerrainTessellationSettings.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#define CS_PROFILE_CPU_SCOPE(name) ((void)0)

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
		Type type = Type::Lighting;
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
	inline float2 dynamicScale{ 1, 1 };
	float2 ConvertToDynamic(float2 value) { return { value.x * dynamicScale.x, value.y * dynamicScale.y }; }
}
namespace globals
{
	struct ShaderCache
	{
		bool enabled = true, compiling = false, async = true;
		bool IsEnabled() const { return enabled; }
		bool IsCompiling() const { return compiling; }
		bool IsAsync() const { return async; }
	};
	struct State
	{
		uint32_t currentVertexDescriptor = 0;
		float2 screenSize{ 1920, 1080 };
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
			std::array<Util::Frustum::Matrix, 2> views{};
			std::array<Util::Frustum::Matrix, 2> cameraViews{};
			const auto& GetCameraView(uint32_t eye = 0) const { return cameraViews[eye]; }
			std::array<float4, 2> origins{};
			const auto& GetCameraViewProj(uint32_t eye = 0) const { return views[eye]; }
			const auto& GetCameraPosAdjust(uint32_t eye = 0) const { return origins[eye]; }
		};
		inline FrameBuffer frameBufferCached;
		struct Graphics
		{
			int screenWidth = 1920, screenHeight = 1080;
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
	inline bool available = true, protectedGeometry = false, tracking = false;
	void RequestSurfaceTracking(bool enabled) { tracking = enabled; }
	struct Surface
	{
		Footprint footprint;
		std::shared_ptr<RE::BSGeometry> geometry;
	};
	struct Snapshot
	{
		std::shared_ptr<const Surface> surface;
		size_t sourceCount = 1;
		Footprint footprint;
	};
	struct Snapshots
	{
		std::array<Snapshot, MaximumFootprints> entries{};
		size_t count = 0;
		bool protectChunk = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
		Reason reason = Reason::UnknownCoverage;
#endif
	};
	inline Snapshots snapshots;
	Snapshots GetSnapshots(RE::BSGeometry*) { return snapshots; }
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
		std::shared_ptr<RE::BSGeometry> geometry;
		RE::NiPoint3 worldOrigin;
		float2 modelMinimum{}, modelMaximum{ 2048, 2048 };
		TerrainTessellationSurface::Interval heightBounds{ -64, 64 };
	};
	std::unordered_map<RE::BSGeometry*, std::shared_ptr<const Quad>> quads;
	bool enabled = false, failed = false, deviceRemoved = false;
	struct Status
	{
		bool failed, deviceRemoved;
	};
	Status GetStatus() const { return { failed, deviceRemoved }; }
	void Update(bool requested, bool resetFailure = false, bool = false)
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
struct TerrainTessellationBorders
{
	bool joined = false, preparing = false;
	const TerrainTessellationCache::Quad* missing = nullptr;
	uint32_t preparations = 0;
	bool preparedFootprints = false, preparedMaterial = false;
	uint32_t clears = 0;
	uint32_t JoinedCells() const { return 0; }
	void Clear()
	{
		joined = false;
		++clears;
	}
	void BeginFrame(bool, uint64_t, uint32_t, float, float, float, bool prepare)
	{
		joined = false;
		preparing = prepare;
	}
	bool Ready(const TerrainTessellationCache::Quad& quad, const RE::BSRenderPass*, auto&, bool footprints, bool material)
	{
		if (!preparing)
			return true;
		++preparations;
		preparedFootprints = footprints;
		preparedMaterial = material;
		return &quad != missing;
	}
	bool Shared(const TerrainTessellationCache::Quad&, const RE::BSRenderPass&, TerrainTessellationCache&, auto&) { return joined; }
};
struct TerrainTessellationDecalPatches
{
	struct Draw
	{
		std::shared_ptr<const TerrainTessellationCache::Quad> quad;
		bool rejected = false, waitingForShaders = false;
	};
	int clears = 0;
	bool active = false, rejected = false;
	Draw draw;
	RE::BSGeometry* geometry = nullptr;
	void Clear()
	{
		++clears;
		active = rejected = false;
	}
	void Prepare(ID3D11Device*, TerrainTessellationCache&, float, float, float, bool enabled, bool)
	{
		if (!enabled)
			Clear();
	}
	bool NeedsRetry() const { return rejected; }
	Draw* Find(RE::BSGeometry* candidate) { return active && candidate == geometry ? &draw : nullptr; }
	bool CanFollow(const TerrainTessellationDecals::Surface&, const TerrainTessellationCache::Quad&) const { return active && !rejected; }
#ifdef DEVBENCH_BRIDGE_ENABLED
	TerrainTessellationDecals::Reason FollowingFailure(const TerrainTessellationDecals::Surface&, const TerrainTessellationCache::Quad&) const { return TerrainTessellationDecals::Reason::Projection; }
#endif
};
struct TerrainTessellationPipelines
{
	static bool IsShadowMap(const RE::BSShader& shader, uint32_t descriptor) { return shader.type == RE::BSShader::Type::Utility && descriptor == 1; }
	bool async = false, pending = false, reusePatchSurface = false, retiring = false;
	void SetReusePatchSurface(bool value)
	{
		if (reusePatchSurface != value)
			CancelPreparation();
		reusePatchSurface = value;
	}
	void SetAsynchronous(bool value)
	{
		if (async != value)
			CancelPreparation();
		async = value;
	}
	void CancelPreparation() { pending = false; }
	void AdvanceFrame() { retiring = false; }
	bool Waiting() const { return pending || retiring; }
	bool PreparingDraws() const { return pending; }
	int clears = 0;
	void Clear()
	{
		++clears;
		CancelPreparation();
	}
};

struct TerrainTessellationMaterial
{
	struct Frame
	{
		uint32_t mode = 0, factor = 8;
		float strength = 0;
		bool variation = false;
		bool automatic = false;
		bool operator==(const Frame&) const = default;
	};
	enum class Reason
	{
		Ready,
		Unsupported,
		AutomaticCost = 6
	};
	inline static const std::array<std::string_view, 7> ReasonNames{ "ready", "unsupported", "layers", "attributes", "UV", "texture", "cost" };
	struct Surface
	{
		bool ready = false;
		uint32_t revision = 0;
		float activeLayers = 1;
		struct Parameters
		{
			std::array<std::array<float, 4>, 6> layers{};
			std::array<float, 4> geometry{ 128, 1, 0, 32 };
		} parameters;
		TerrainTessellationMaterialWork::Regions detailRegions = [] {
			TerrainTessellationMaterialWork::Regions result;
			for (auto& region : result) region = { 1, -64, 64 };
			return result;
		}();
		Reason reason = Reason::Unsupported;
	};
	inline static bool supported = true;
	inline static uint32_t revision = 0;
	int prepares = 0;
	uint32_t preparedFactor = 0;
	static Frame CaptureFrame(const TerrainTessellationPolicy::Settings& settings)
	{
		return { settings.MaterialDisplacement ? (settings.AggressiveMaterialDisplacement ? 2u : 1u) : 0u, settings.MaterialFactor, 1, false, settings.AutomaticMaterialDisplacement };
	}
	bool Prepare(std::shared_ptr<Surface>& surface, const TerrainTessellationCache::Quad&, const Frame& frame,
		ID3D11Device&, ID3D11DeviceContext1&, bool& changed)
	{
		++prepares;
		preparedFactor = frame.factor;
		changed = surface && surface->ready && (!supported || surface->revision != revision);
		if (!surface)
			surface = std::make_shared<Surface>();
		surface->revision = revision;
		surface->parameters.layers[0][0] = 1;
		surface->reason = supported ? Reason::Ready : Reason::Unsupported;
		return surface->ready = supported;
	}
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
	std::atomic_bool requestedEnabled{ true }, settingsPending{ true };
	mutable unsigned settingsReads = 0;
	Settings GetSettings() const
	{
		++settingsReads;
		return requestedSettings;
	}
	void Reset();
	void BeginPass(RE::BSShader*, RE::BSRenderPass*);
	void EndPass();
	bool RetainNativeDraw();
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
	void ApplySettingsPatch(const json& patch)
	{
		requestedSettings = TerrainTessellationPolicy::Parse(patch, requestedSettings);
		requestedEnabled.store(requestedSettings.Enabled);
		settingsPending.store(true);
	}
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
namespace MenuUI
{
	const char* mutationBlockReason = nullptr;
	const char* GetFeatureMutationBlockReason(TerrainTessellation*) { return mutationBlockReason; }
}
struct PerformanceTuningRenderer
{
	inline static unsigned settingsChanges = 0;
	static void NotifyFeatureSettingsChanged(TerrainTessellation*) { ++settingsChanges; }
};
namespace globals
{
	struct Menu
	{
		bool available = true;
		unsigned dirtyChecks = 0;
		bool PrepareSettingsMutation() const { return available; }
		void RequestSettingsDirtyCheck() { ++dirtyChecks; }
	} menuState;
	auto* menu = &menuState;
}
#pragma warning(push)
#pragma warning(disable: 4324)
#include "terrain_tessellation_runtime_under_test.h"
#pragma warning(pop)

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
			globals::game::graphics = {};
			Util::dynamicScale = { 1, 1 };
			globals::game::frameBufferCached = {};
			globals::game::isVR = false;
			globals::features::upscaling = {};
			globals::d3d::deviceValue = {};
			globals::d3d::device = &globals::d3d::deviceValue;
			globals::d3d::context = &globals::d3d::contextValue;
			TerrainTessellationDecals::available = true;
			TerrainTessellationDecals::protectedGeometry = false;
			TerrainTessellationDecals::queries = 0;
			TerrainTessellationDecals::snapshots = {};
			RE::PlayerCharacter::singleton = &player;
			RE::PlayerCamera::singleton = &camera;
			feature.requestedSettings.Enabled = true;
			feature.requestedSettings.SharedBorders = false;
			feature.requestedSettings.AggressiveCulling = false;
			feature.requestedSettings.AggressiveMaterialDisplacement = false;
			feature.requestedSettings.MaterialFactor = 8;
			feature.requestedSettings.AdaptiveErrorPixels = 4;
			feature.requestedSettings.ReusePatchSurface = false;
			feature.requestedSettings.SeparateShadowDetail = false;
			feature.requestedSettings.FadeFraction = 0.25f;
			feature.requestedSettings.RiseLimit = 5;
			feature.requestedSettings.SmoothingRadius = 75;
			feature.requestedSettings.SmoothingAmount = 0.15f;
			feature.requestedSettings.DecalMode = TerrainTessellationDecals::ProtectChunk;
			feature.runtime->ready.store(true);
			feature.runtime->setupDevice = globals::d3d::device;
			feature.runtime->setupContext = globals::d3d::context;
			feature.runtime->context = std::make_shared<ID3D11DeviceContext1>();
			TerrainTessellationMaterial::supported = true;
			TerrainTessellationMaterial::revision = 0;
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

	void TestLocalShaderAdmission()
	{
		Fixture fixture;
		auto& feature = fixture.feature;
		feature.Reset();
		auto& data = *feature.runtime;
		Require(data.borders.preparing, "Async readiness must remain active with shared borders off");
		data.borders.missing = data.cache.quads.at(&fixture.geometry).get();
		feature.BeginPass(&fixture.shader, &fixture.pass);
		Require(feature.activePass.load() && data.admissions.at(&fixture.geometry).nativeFallback && !data.warming.load(),
			"Incomplete terrain passes must retain native geometry before the first draw");
		data.borders.missing = nullptr;
		feature.BeginPass(&fixture.shader, &fixture.pass);
		Require(data.admission->nativeFallback && data.borders.preparations == 1,
			"A chunk's native decision must remain frozen through every pass in this frame");
		RE::BSGeometry other;
		data.cache.quads[&other] = std::make_shared<TerrainTessellationCache::Quad>();
		fixture.pass.geometry = &other;
		fixture.DrawSmoothed();
		Require(data.borders.preparations == 2, "An unrelated ready chunk must retain smoothing");
		fixture.pass.geometry = &fixture.geometry;
		feature.Reset();
		fixture.DrawSmoothed();
		Require(!data.admission && !data.admissions.at(&fixture.geometry).previousSmoothed,
			"Recovered terrain must use its native previous surface for motion vectors");
	}

	void TestFallbackReadinessStatus()
	{
		for (bool ordinaryShaders : { false, true }) {
			Fixture fixture;
			auto& feature = fixture.feature;
			auto& data = *feature.runtime;
			feature.Reset();
			data.borders.missing = data.cache.quads.at(&fixture.geometry).get();
			data.pipelines.pending = !ordinaryShaders;
			globals::shaderCache->compiling = ordinaryShaders;
			feature.BeginPass(&fixture.shader, &fixture.pass);
			Require(data.admission->nativeFallback && data.warming.load() && !feature.IsPerformanceCostMeasurementReady(),
				"Missing ordinary or terrain shaders must report preparation and defer measurement");
			data.pipelines.pending = false;
			globals::shaderCache->compiling = false;
			feature.Reset();
			feature.BeginPass(&fixture.shader, &fixture.pass);
			Require(data.admission->nativeFallback && !data.warming.load() && feature.IsPerformanceCostMeasurementReady(),
				"Unsupported native passes must not report pending compilation or block measurement indefinitely");
		}
	}

	void TestNativeFallbackWorkload()
	{
		for (int mode = 0; mode < 3; ++mode) {
			Fixture fixture;
			auto& feature = fixture.feature;
			auto& data = *feature.runtime;
			feature.requestedSettings.MaterialDisplacement = mode != 0;
			feature.requestedSettings.AutomaticMaterialDisplacement = mode == 2;
			feature.Reset();
			data.borders.missing = data.cache.quads.at(&fixture.geometry).get();
			feature.BeginPass(&fixture.shader, &fixture.pass);
			Require(feature.activePass.load() && data.admission->nativeFallback,
				"Native fallback must retain CPU draw accounting without displacement");
			auto& work = data.admission->materialPasses;
			Require(!data.RecordDraw(1) && !data.RecordDraw(1), "Lighting draws must retain camera classification");
			fixture.shader.type = RE::BSShader::Type::Utility;
			globals::state->currentVertexDescriptor = 1;
			feature.BeginPass(&fixture.shader, &fixture.pass);
			Require(data.RecordDraw(1) == (mode == 2), "Only active material or shadow-detail controls need shadow classification");
			if (mode == 2) {
				Require(work.count == 2 && work.observed == 2 && work.cameraInstances == 2 && work.shadowInstances == 1,
					"Native draws must retain separate stereo camera and shadow costs, counting each pass once");
				data.decal = &data.decals.draw;
				data.RecordDraw(2);
				Require(work.observed == 2 && work.cameraInstances == 2 && work.shadowInstances == 1,
					"Decal draws must not inflate terrain workload observations");
			} else {
				Require(work.count == 0 && work.observed == 0 && work.cameraInstances == 0 && work.shadowInstances == 0,
					"Disabled or forced material displacement must not record automatic-policy work");
				data.shadowMaxFactor = 4;
				Require(data.RecordDraw(1), "Separate shadow detail must classify shadows without material accounting");
			}
			feature.EndPass();
			feature.Reset();
			feature.BeginPass(&fixture.shader, &fixture.pass);
			Require(work.observed == 0 && work.cameraInstances == 0 && work.shadowInstances == 0,
				"Native workload observations must retire at the frame boundary");
		}
	}

	void TestSharedCellAdmission()
	{
		Fixture fixture;
		auto& feature = fixture.feature;
		feature.requestedSettings.SharedBorders = true;
		feature.Reset();
		feature.runtime->borders.joined = true;
		fixture.DrawSmoothed();
		RE::BSGeometry sibling;
		feature.runtime->cache.quads[&sibling] = std::make_shared<TerrainTessellationCache::Quad>();
		fixture.pass.geometry = &sibling;
		TerrainTessellationDecals::protectedGeometry = true;
		fixture.DrawSmoothed();
		const auto& admission = feature.runtime->admissions.at(&sibling);
		Require(admission.sharedBorders && !admission.decalProtected && admission.footprints.count == 0,
			"Late decal tracking must not split an already joined cell within one frame");
		Require(TerrainTessellationDecals::queries == 0, "Joined cells must reuse their decal-free cell snapshot");
		feature.Reset();
		feature.BeginPass(&fixture.shader, &fixture.pass);
		Require(!feature.activePass.load(), "New decal protection must apply when the next frame closes shared borders");
	}

	void TestAsyncAvailabilityAndFallback()
	{
		for (int gate = 0; gate < 8; ++gate) {
			Fixture fixture;
			auto& feature = fixture.feature;
			feature.Reset();
			Require(feature.runtime->pipelines.async && feature.runtime->asyncPreparation.load(), "Terrain did not inherit global async by default");
			feature.runtime->pipelines.pending = true;
			switch (gate) {
			case 0:
				globals::shaderCache->enabled = false;
				break;
			case 1:
				globals::state->safeMode = true;
				break;
			case 2:
				globals::state->loading = true;
				break;
			case 3:
				globals::state->isMapMenuOpen = true;
				break;
			case 4:
				globals::state->enableVShaders = false;
				break;
			case 5:
				globals::state->enablePShaders = false;
				break;
			case 6:
				globals::state->shaderEnabled = false;
				break;
			case 7:
				globals::shaderCache->async = false;
				Require(!feature.IsPerformanceCostMeasurementReady(), "Measurement admitted an unapplied global async change");
				break;
			}
			feature.Reset();
			Require(!feature.runtime->pipelines.async && !feature.runtime->asyncPreparation.load() && !feature.runtime->pipelines.pending,
				"Unavailable native rendering retained background preparation");
			if (gate == 7) {
				Require(feature.IsPerformanceCostMeasurementReady(), "Synchronous terrain did not become measurement-ready");
				globals::shaderCache->async = true;
				Require(!feature.IsPerformanceCostMeasurementReady(), "Measurement admitted an unapplied async restart");
				feature.Reset();
				Require(feature.runtime->pipelines.async && feature.runtime->asyncPreparation.load() && feature.IsPerformanceCostMeasurementReady(),
					"Terrain did not resume async preparation through the global control");
			}
		}
		Fixture fixture;
		auto& feature = fixture.feature;
		feature.Reset();
		feature.BeginPass(&fixture.shader, &fixture.pass);
		Require(!feature.RetainNativeDraw() && feature.runtime->admission->nativeFallback && !feature.runtime->admission->smoothed,
			"A pending terrain draw did not preserve native rendering");
		feature.EndPass();
		feature.BeginPass(&fixture.shader, &fixture.pass);
		Require(feature.runtime->admission->nativeFallback,
			"A later pass must retain the chunk's native decision for draw accounting");
		feature.Reset();
		feature.BeginPass(&fixture.shader, &fixture.pass);
		Require(!feature.runtime->admission->nativeFallback, "Native fallback leaked into the next frame");
		feature.runtime->decal = &feature.runtime->decals.draw;
		Require(!feature.RetainNativeDraw() && feature.runtime->decal->waitingForShaders, "A pending decal on native terrain was hidden or not protected");
		feature.runtime->admission->smoothed = true;
		Require(feature.RetainNativeDraw() && !feature.runtime->historyReset, "A pending decal must stay hidden without resetting frame history");
		Require(!feature.runtime->decal->rejected && !feature.runtime->failed.load(), "Pending decals became permanent failures");
	}

	void TestChunkHistoryContinuity()
	{
		using namespace TerrainTessellationDecals;
		for (bool vr : { false, true }) {
			for (bool normals : { false, true }) {
				Fixture fixture;
				auto& feature = fixture.feature;
				globals::game::isVR = vr;
				feature.requestedSettings.SurfaceNormals = normals;
				feature.requestedSettings.SharedBorders = true;
				feature.requestedSettings.DecalMode = ProtectFootprint;
				feature.Reset();
				fixture.DrawSmoothed();
				const auto initialResets = globals::features::upscaling.resets;
				const auto checkHistory = [&] {
					Require(globals::features::upscaling.resets == initialResets &&
								globals::state->permutationData.TerrainHistoryReset == 0,
						"Routine chunk transitions must preserve vendor and native TAA frame history");
				};
				auto surface = std::make_shared<Surface>();
				for (int frame = 0; frame < 8; ++frame) {
					const auto previous = feature.runtime->admissions.at(&fixture.geometry);
					feature.Reset();
					feature.runtime->borders.joined = frame < 4 && frame % 2 == 0;
					snapshots.count = frame == 7 ? 0 : 1;
					snapshots.entries[0] = { surface, 1, Footprint::FromSphere(512 + frame * TerrainTessellationSurface::Spacing, 512, 20) };
					fixture.DrawSmoothed();
					const auto& current = feature.runtime->admissions.at(&fixture.geometry);
					Require(current.previousSmoothed && current.previousSharedBorders == previous.sharedBorders &&
								current.previousFootprints == previous.footprints,
						"Border and footprint changes must retain the actual previous surface for motion vectors");
					if (!current.sharedBorders)
						Require(current.footprints != previous.footprints, "Footprint coverage must change even without a border transition");
					checkHistory();
				}
				snapshots = {};
				feature.runtime->borders.joined = false;
				const auto quad = feature.runtime->cache.quads.at(&fixture.geometry);
				for (int transition = 0; transition < 6; ++transition) {
					if (transition % 2 == 0)
						fixture.player.position = { 8192, 8192, 0 };
					else
						feature.runtime->cache.quads.clear();
					feature.Reset();
					feature.BeginPass(&fixture.shader, &fixture.pass);
					Require(!feature.activePass.load(), "Missing or out-of-range terrain must remain native");
					checkHistory();
					fixture.player.position = {};
					feature.runtime->cache.quads[&fixture.geometry] = quad;
					feature.Reset();
					fixture.DrawSmoothed();
					Require(!feature.runtime->admissions.at(&fixture.geometry).previousSmoothed,
						"Returning chunks must start with native previous-frame geometry");
					checkHistory();
				}
				for (int transition = 0; transition < 4; ++transition) {
					feature.Reset();
					if (transition % 2 != 0)
						fixture.DrawSmoothed();
					feature.BeginPass(&fixture.shader, &fixture.pass);
					Require(feature.runtime->admission->previousSmoothed, "Fallback scenario needs previously smoothed terrain");
					Require(!feature.RetainNativeDraw() && feature.runtime->admission->nativeFallback,
						"Unavailable pipelines must retain the native draw");
					if (transition % 2 != 0) {
						feature.runtime->decal = &feature.runtime->decals.draw;
						Require(feature.RetainNativeDraw() && feature.runtime->admission->smoothed,
							"Mixed ground passes must still suppress unsafe native decals");
					}
					feature.EndPass();
					checkHistory();
					feature.Reset();
					fixture.DrawSmoothed();
					Require(!feature.runtime->admissions.at(&fixture.geometry).previousSmoothed,
						"Resumed tessellation must use the preceding native frame for motion vectors");
					checkHistory();
				}
			}
		}
	}

	void TestRenderTargetCoverage()
	{
		for (bool vr : { false, true })
			for (const auto scale : { float2{ 1, 1 }, float2{ .5f, .75f } }) {
				Fixture fixture;
				auto& feature = fixture.feature;
				globals::game::isVR = vr;
				Util::dynamicScale = scale;
				globals::state->screenSize = { 3796, 2106 };
				globals::game::graphics.screenWidth = globals::game::graphics.screenHeight = 64;
				feature.requestedSettings.MaterialDisplacement = true;
				feature.requestedSettings.AggressiveMaterialDisplacement = true;
				feature.requestedSettings.Range = 0;
				for (auto& matrix : globals::game::frameBufferCached.views)
					matrix = { 1.0f / 1024, 0, 0, -1, 0, 1.0f / 1024, 0, -1, 0, 0, .001f, .5f, 0, 0, 0, 1 };
				feature.Reset();
				fixture.DrawSmoothed();
				auto& data = *feature.runtime;
				auto& admission = data.admissions.at(&fixture.geometry);
				const float expectedPixels = 3796.0f * 2106 * scale.x * scale.y;
				Require(std::abs(data.MaterialCoverage(admission) - expectedPixels) < 1,
					"Material coverage must use the dynamic render target and count stereo pixels only once");
				Require(admission.materialFullDetail && data.frame.surface.w == 1053 * scale.y,
					"A small desktop preview must not suppress profitable material work or adaptive detail");
				globals::game::graphics.screenWidth = globals::game::graphics.screenHeight = 8192;
				feature.Reset();
				fixture.DrawSmoothed();
				Require(std::abs(data.MaterialCoverage(admission) - expectedPixels) < 1 && admission.materialFullDetail &&
							data.frame.surface.w == 1053 * scale.y,
					"Resizing the desktop preview must not change terrain selection or detail");
				globals::state->screenSize = { 128, 128 };
				feature.Reset();
				fixture.DrawSmoothed();
				Require(!admission.materialFullDetail && data.frame.surface.w == 64 * scale.y,
					"Render-target resizing must refresh material costs and adaptive detail");
				globals::state->screenSize.y = 0;
				feature.Reset();
				Require(!data.frameEnabled, "Unavailable render-target height must retain native rendering");
			}
	}

	void TestMaterialPassHistory()
	{
		Fixture fixture;
		auto& feature = fixture.feature;
		feature.Reset();
		fixture.DrawSmoothed();
		auto& admission = feature.runtime->admissions.at(&fixture.geometry);
		Require(admission.materialPasses.count == 0, "Disabled material work must not collect pass history");
		feature.requestedSettings.MaterialDisplacement = true;
		feature.requestedSettings.AutomaticMaterialDisplacement = false;
		feature.Reset();
		fixture.DrawSmoothed();
		Require(admission.materialPasses.count == 0, "Forced material work must not collect automatic-policy history");
		feature.requestedSettings.AutomaticMaterialDisplacement = true;
		feature.Reset();
		fixture.DrawSmoothed();
		admission.materialPasses.Record(true, 1);
		fixture.DrawSmoothed();
		admission.materialPasses.Record(false, 2);
		Require(admission.materialPasses.count == 2 && admission.materialPasses.observed == 2 &&
					admission.materialPasses.cameraInstances == 2 && admission.materialPasses.shadowInstances == 1,
			"One frame must retain distinct camera and shadow workload");
		feature.Reset();
		fixture.DrawSmoothed();
		Require(admission.materialPasses.count == 1 && admission.materialPasses.observed == 0 && admission.materialPasses.cameraInstances == 0 &&
					admission.materialPasses.shadowInstances == 0,
			"Observed draw instances must not leak into a later frame");
	}

	void TestMaterialDetailFastPaths()
	{
		for (uint32_t mode = 0; mode < 4; ++mode) {
			Fixture fixture;
			auto& feature = fixture.feature;
			auto& data = *feature.runtime;
			feature.requestedSettings.MaterialDisplacement = true;
			feature.requestedSettings.AutomaticMaterialDisplacement = mode != 1;
			feature.requestedSettings.MaterialFactor = mode == 0 ? 4 : 16;
			TerrainTessellationMaterial::supported = mode != 2;
			feature.Reset();
			if (mode == 3)
				data.materialFrame.strength = 0;
			feature.BeginPass(&fixture.shader, &fixture.pass);
			Require(data.cullViewGeneration == 0, "Inactive, forced, unsupported or minimum detail must not project material coverage");
			Require(data.materials.prepares == (mode == 3 ? 0 : 1), "Inactive displacement must not prepare material resources");
			fixture.shader.type = RE::BSShader::Type::Utility;
			globals::state->currentVertexDescriptor = 1;
			Require(!data.RecordDraw(1) && data.admission->materialPasses.count == 0 && data.admission->materialPasses.observed == 0,
				"A fixed detail cap must skip material draw accounting and optional shadow classification");
			data.shadowMaxFactor = 2;
			Require(data.RecordDraw(1), "Separate shadow detail still needs pass classification at a fixed material cap");
		}
	}

	void TestInvalidMaterialView()
	{
		for (bool vr : { false, true }) {
			Fixture fixture;
			auto& feature = fixture.feature;
			auto& data = *feature.runtime;
			globals::game::isVR = vr;
			feature.requestedSettings.MaterialDisplacement = true;
			feature.requestedSettings.Range = 0;
			globals::game::frameBufferCached.views[0][0] = std::numeric_limits<float>::quiet_NaN();
			feature.Reset();
			fixture.DrawSmoothed();
			const auto& admission = data.admissions.at(&fixture.geometry);
			const auto detail = data.DetailConstants(admission);
			Require(admission.materialSelected && admission.materialFactor == 4 && detail.materialBlend.x == 1,
				"Unavailable view estimates must reduce detail without removing the surface");
		}
	}

	void TestAutomaticMaterialTransitions()
	{
		for (bool vr : { false, true })
			for (bool aggressive : { false, true })
				for (uint32_t decalMode = 0; decalMode <= TerrainTessellationDecals::FollowTerrain; ++decalMode)
					for (uint32_t maximum : { 4u, 5u, 8u, 15u, 16u }) {
						Fixture fixture;
						auto& feature = fixture.feature;
						auto& data = *feature.runtime;
						globals::game::isVR = vr;
						feature.requestedSettings.MaterialDisplacement = true;
						feature.requestedSettings.AggressiveMaterialDisplacement = aggressive;
						feature.requestedSettings.MaterialFactor = maximum;
						feature.requestedSettings.DecalMode = decalMode;
						feature.requestedSettings.Strength = 0;
						feature.requestedSettings.Range = 0;
						globals::state->screenSize = { 4096, 4096 };
						auto quad = std::make_shared<TerrainTessellationCache::Quad>();
						quad->geometry = std::shared_ptr<RE::BSGeometry>(&fixture.geometry, [](auto*) {});
						data.cache.quads[&fixture.geometry] = quad;
						RE::BSGeometry decalGeometry;
						RE::BSShaderProperty decalProperty;
						decalProperty.flags.landscape = false;
						RE::BSRenderPass decalPass{ &decalGeometry, &decalProperty };
						for (uint32_t frame = 0; frame < 5; ++frame) {
							const bool visible = frame % 2 != 0;
							for (auto& matrix : globals::game::frameBufferCached.views)
								matrix = { 1.0f / 1024, 0, 0, visible ? -1.0f : 4.0f, 0, 1.0f / 1024, 0, -1, 0, 0, .001f, .5f, 0, 0, 0, 1 };
							feature.Reset();
							if (decalMode == TerrainTessellationDecals::FollowTerrain && frame % 2 == 0) {
								data.decals.active = true;
								data.decals.geometry = &decalGeometry;
								data.decals.draw.quad = quad;
								feature.BeginPass(&fixture.shader, &decalPass);
								Require(feature.activePass.load() && data.admission->materialSelected && !data.admission->smoothed,
									"Decal-first material admission must retain the shared surface");
								feature.EndPass();
							}
							fixture.DrawSmoothed();
							auto& admission = data.admissions.at(&fixture.geometry);
							const auto constants = data.DetailConstants(admission);
							Require(admission.materialSelected && constants.material.x == (aggressive ? 2 : 1) && constants.material.z == 1 && constants.materialBlend.x == 1,
								"Head turns and cold offscreen admission must retain full material displacement");
							Require(admission.materialFactor == (visible ? maximum : 4) && constants.material.y == admission.materialFactor,
								"Automatic cost must adjust only the material detail cap");
							Require(constants.materialBlend.y == (frame > 0 ? 1 : 0) && constants.previousMaterial.x == (frame > 0 ? (aggressive ? 2 : 1) : 0),
								"Detail changes must retain the actually rendered previous surface");
							Require(data.materials.prepares == int(frame + 1) && data.materials.preparedFactor == maximum,
								"Each frame must prepare one snapshot with the configured mip-selection factor");
							fixture.DrawSmoothed();
							Require(data.materials.prepares == int(frame + 1), "Additional passes must reuse the material snapshot");
							const auto shadow = data.DetailConstants(admission, 2);
							Require(shadow.material.y == 2 && shadow.material.z == 1 && shadow.materialBlend.x == 1,
								"Shadow caps must leave displacement strength intact");
							if (decalMode == TerrainTessellationDecals::FollowTerrain) {
								data.decals.active = true;
								data.decals.geometry = &decalGeometry;
								data.decals.draw.quad = quad;
								feature.BeginPass(&fixture.shader, &decalPass);
								Require(feature.activePass.load() && data.admission == &admission && data.decal == &data.decals.draw,
									"Following decals must reuse the terrain admission after a head turn");
								const auto following = data.DetailConstants(*data.admission);
								Require(std::memcmp(&constants, &following, sizeof(constants)) == 0,
									"Following decals must use identical detail and surface constants");
								feature.EndPass();
							}
							admission.materialApplied = true;
						}
						Require(globals::features::upscaling.resets == 0, "Automatic detail changes must not invalidate temporal history");
						data.admissions.clear();
						feature.Reset();
						fixture.DrawSmoothed();
						const auto cold = data.DetailConstants(data.admissions.at(&fixture.geometry));
						Require(cold.materialBlend.x == 1 && cold.materialBlend.y == 0 && cold.previousMaterial.x == 0,
							"Re-admitted chunks must retain displacement without inventing previous geometry");
						if (decalMode != TerrainTessellationDecals::ProtectChunk) {
							auto surface = std::make_shared<TerrainTessellationDecals::Surface>();
							surface->footprint = TerrainTessellationDecals::Footprint::FromSphere(512, 512, 100);
							TerrainTessellationDecals::snapshots.entries[0] = { surface, 1, surface->footprint };
							TerrainTessellationDecals::snapshots.count = 1;
							data.decals.active = false;
							feature.Reset();
							fixture.DrawSmoothed();
							const auto& protectedAdmission = data.admissions.at(&fixture.geometry);
							Require(protectedAdmission.footprints.count == 1 && protectedAdmission.materialSelected &&
										data.DetailConstants(protectedAdmission).materialBlend.x == 1,
								"Footprint protection must not suppress material displacement across the entire chunk");
						}
						feature.requestedSettings.AutomaticMaterialDisplacement = false;
						feature.Reset();
						fixture.DrawSmoothed();
						Require(data.admissions.at(&fixture.geometry).materialFactor == maximum,
							"Forced material detail must retain the configured cap even offscreen");
					}
	}

	void TestMaterialAdmission()
	{
		Fixture fixture;
		auto& feature = fixture.feature;
		feature.requestedSettings.MaterialDisplacement = true;
		feature.requestedSettings.AutomaticMaterialDisplacement = false;
		feature.requestedSettings.Strength = 0;
		feature.Reset();
		fixture.DrawSmoothed();
		Require(feature.runtime->materials.prepares == 1 && feature.runtime->admissions.at(&fixture.geometry).material->ready,
			"Material-only terrain must prepare one supported snapshot");
		TerrainTessellationMaterial::supported = false;
		fixture.DrawSmoothed();
		Require(feature.runtime->materials.prepares == 1, "Depth and colour must retain one material snapshot even when its source changes");
		feature.runtime->admissions.at(&fixture.geometry).materialApplied = true;
		feature.Reset();
		feature.BeginPass(&fixture.shader, &fixture.pass);
		Require(!feature.activePass.load() && feature.runtime->materials.prepares == 2 &&
					globals::state->permutationData.TerrainHistoryReset == 1 && globals::features::upscaling.resets == 1,
			"Unavailable height inputs must invalidate previously displaced history and retain native rendering");
		feature.requestedSettings.Strength = 1;
		feature.Reset();
		fixture.DrawSmoothed();
		Require(!feature.runtime->admissions.at(&fixture.geometry).material->ready, "Unsupported material must retain ordinary smoothing");
		feature.requestedSettings.MaterialDisplacement = false;
		feature.Reset();
		fixture.DrawSmoothed();
		Require(!feature.runtime->admissions.at(&fixture.geometry).material, "Disabling material displacement must release its snapshots");
	}

	void TestMaterialHistoryInvalidation()
	{
		for (bool vr : { false, true }) {
			for (bool applied : { false, true }) {
				for (bool replacement : { false, true }) {
					Fixture fixture;
					auto& feature = fixture.feature;
					globals::game::isVR = vr;
					feature.requestedSettings.MaterialDisplacement = true;
					feature.requestedSettings.AutomaticMaterialDisplacement = false;
					feature.Reset();
					fixture.DrawSmoothed();
					feature.runtime->admissions.at(&fixture.geometry).materialApplied = applied;
					if (replacement)
						++TerrainTessellationMaterial::revision;
					else
						TerrainTessellationMaterial::supported = false;
					feature.Reset();
					for (int pass = 0; pass < 2; ++pass) {
						fixture.DrawSmoothed();
						Require(globals::features::upscaling.resets == int(applied) &&
									globals::state->permutationData.TerrainHistoryReset == uint32_t(applied),
							"Changed height inputs must reset history once only when displacement was previously drawn");
					}
					feature.Reset();
					fixture.DrawSmoothed();
					Require(globals::features::upscaling.resets == int(applied) &&
								globals::state->permutationData.TerrainHistoryReset == 0,
						"Stable material inputs must resume history on the next frame");
				}
			}
		}
	}

	void TestAutomaticCulling()
	{
		Fixture fixture;
		auto& feature = fixture.feature;
		const auto initialSettings = feature.requestedSettings;
		auto& data = *feature.runtime;
		auto& views = globals::game::frameBufferCached.views;
		for (auto& view : views)
			view = { 1.0f / 1024, 0, 0, -1, 0, 1.0f / 1024, 0, -1, 0, 0, .001f, 0, 0, 0, 0, 1 };
		const auto next = [&] { feature.Reset(); feature.BeginPass(&fixture.shader, &fixture.pass); };
		next();
		Require(data.SelectCullingMode(true, 2) == 0, "Contained draws must select the off hull");
		const auto generation = data.cullViewGeneration;
		Require(data.SelectCullingMode(true, 2) == 0 && data.cullViewGeneration == generation, "Unchanged view must reuse its prepared classification");
		views[0][3] = 1;
		Require(data.SelectCullingMode(true, 2) == 1 && data.cullViewGeneration != generation, "A changed view must invalidate the chunk decision");
		Require(data.SelectCullingMode(false, 2) == 0, "An unmatched pass buffer must bypass even a cached positive decision");
		Require(data.SelectCullingMode(true, 2) == 1, "An unmatched pass must not overwrite the matching camera decision");
		feature.requestedSettings.FixedFactor = 1;
		next();
		Require(data.SelectCullingMode(true, 2) == 0, "A new frame must reconsider changed subdivision work even with the same view");
		feature.requestedSettings.AutomaticCulling = false;
		next();
		Require(data.SelectCullingMode(true, 2) == 1, "Forced-on must bypass the automatic workload gate");
		Require(data.SelectCullingMode(false, 1) == 1, "Forced-on must retain its native GPU path for unmatched pass buffers");
		feature.requestedSettings.AggressiveCulling = true;
		next();
		Require(data.SelectCullingMode(true, 2) == 2, "Aggressive forced-on must retain its separate hull variant");
		feature.requestedSettings.PatchCulling = false;
		next();
		Require(data.SelectCullingMode(true, 2) == 0, "PatchCulling off must override both other switches");
		feature.requestedSettings = initialSettings;
		feature.requestedSettings.FixedFactor = 16;
		feature.requestedSettings.Range = 1000;
		views[0][3] = -.49f;
		next();
		Require(data.SelectCullingMode(true, 2) == 0, "A partly native chunk must not use the high-factor threshold");
		feature.requestedSettings.Range = 0;
		next();
		Require(data.SelectCullingMode(true, 2) == 1, "A fully subdivided chunk must use its fixed workload threshold");
		Require(data.SelectCullingMode(true, 2, 1) == 0, "A shadow cap must use the reduced workload threshold");
		Require(data.SelectCullingMode(true, 2) == 1, "Shadow culling selection must not leak into camera passes");
		feature.requestedSettings.Mode = TerrainTessellationPolicy::AdaptiveMode;
		next();
		Require(data.SelectCullingMode(true, 2) == 0, "An adaptive cap cannot establish the actual subdivision workload");
		feature.requestedSettings.Mode = TerrainTessellationPolicy::FixedMode;
		globals::game::isVR = true;
		next();
		Require(data.SelectCullingMode(true, 2) == 0, "Conservative selection must account for the visible second eye");
		feature.requestedSettings.AggressiveCulling = true;
		next();
		Require(data.SelectCullingMode(true, 2) == 2, "Aggressive selection must account for separately rejected eye work");
		Require(data.SelectCullingMode(true, 1) == 0, "Single-instance draws cannot claim savings from the other eye");
		Require(data.SelectCullingMode(true, 2) == 2, "Instance count changes must invalidate cached workload decisions");
		std::swap(views[0], views[1]);
		Require(data.SelectCullingMode(true, 2) == 0, "Two instances cannot prove stereo is enabled for an otherwise visible mono eye");
		std::swap(views[0], views[1]);
		views[1][3] = views[0][3];
		Require(data.SelectCullingMode(true, 1) == 2, "Single-instance draws may still cull work hidden in either eye selection");
		views[1][3] = -1;
		views[0][0] = std::numeric_limits<float>::quiet_NaN();
		Require(data.SelectCullingMode(true, 2) == 0, "An invalid view must select the original workload");
		views[0][0] = 1.0f / 1024;
		uint64_t checksum = 0;
		for (bool cached : { false, true }) {
			constexpr uint32_t draws = 200000;
			const auto begin = std::chrono::steady_clock::now();
			for (uint32_t i = 0; i < draws; ++i) {
				std::atomic_signal_fence(std::memory_order_seq_cst);
				if (!cached)
					data.admission->cullView = 0;
				checksum += data.SelectCullingMode(true, 2);
			}
			const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - begin).count() / draws;
			std::printf("CPU automatic selector (%s): %.1f ns/draw\n", cached ? "cached chunk" : "new chunk", ns);
		}
		Require(checksum == 800000, "Selector benchmark must retain the expected chosen hull");
	}

	void TestDecalModes()
	{
		using namespace TerrainTessellationDecals;
		Fixture fixture;
		auto& feature = fixture.feature;
		feature.Reset();
		fixture.DrawSmoothed();
		Require(!tracking, "Default policy must avoid decal surface collection");
		auto surface = std::make_shared<Surface>();
		surface->footprint = Footprint::FromSphere(512, 512, 20);
		snapshots.entries[0] = { surface, 1, surface->footprint };
		snapshots.count = 1;
		protectedGeometry = true;
		feature.requestedSettings.DecalMode = ProtectFootprint;
		feature.Reset();
		fixture.DrawSmoothed();
		auto& admission = feature.runtime->admissions.at(&fixture.geometry);
		Require(tracking && admission.footprints.count == 1 && !admission.decalProtected,
			"Footprint policy must admit terrain with a bounded local mask");
		const auto initialFootprint = surface->footprint.Aligned(0, 0);
		snapshots.entries[0].footprint = Footprint::FromSphere(512, 512, 200);
		fixture.DrawSmoothed();
		Require(admission.footprints.bounds[0] == initialFootprint.bounds, "A changed bound must not split this frame's passes");
		feature.Reset();
#ifdef DEVBENCH_BRIDGE_ENABLED
		const auto& recorded = feature.runtime->publishedDecalDiagnostics;
		Require(recorded.footprints == 1 && recorded.chunks == 0 && recorded.reasons[size_t(Reason::FootprintMode)] == 1,
			"Debug coverage must publish a completed frame and count each association only once across passes");
		Require(recorded.frame + 1 == feature.runtime->frameIndex, "Debug coverage must identify the completed frame");
		Diagnostics draws;
		draws.frame = 1;
		uint64_t lastFrame = 0;
		draws.Follow(lastFrame);
		draws.Follow(lastFrame);
		Require(draws.following == 1, "A decal's depth, colour and shadow passes must count only once");
#endif
		fixture.DrawSmoothed();
		Require(admission.footprints.bounds[0] == snapshots.entries[0].footprint.Aligned(0, 0).bounds &&
					admission.previousFootprints.bounds[0] == initialFootprint.bounds,
			"Current bounds must refresh protection even when the immutable surface identity did not change");
		snapshots = {};
		feature.BeginPass(&fixture.shader, &fixture.pass);
		Require(feature.runtime->admission->footprints.count == 1, "Late decal changes must not change this frame's surface");
		feature.EndPass();
		feature.Reset();
		fixture.DrawSmoothed();
		Require(admission.footprints.count == 0 && admission.previousFootprints.count == 1,
			"Expired footprints must retain the previous displacement for motion vectors");
		snapshots.protectChunk = true;
		feature.Reset();
		feature.BeginPass(&fixture.shader, &fixture.pass);
		Require(!feature.activePass.load(), "Unknown decal coverage must retain the whole native chunk");
		snapshots.protectChunk = false;
		snapshots.count = 1;
		snapshots.entries[0] = { surface, 1, surface->footprint };
		feature.requestedSettings.DecalMode = FollowTerrain;
		feature.Reset();
#ifdef DEVBENCH_BRIDGE_ENABLED
		Require(recorded.chunks == 1 && recorded.footprints == 0 && recorded.reasons[size_t(Reason::UnknownCoverage)] == 1,
			"Unknown coverage must report whole-chunk fallback rather than a partial footprint");
#endif
		auto& manager = feature.runtime->decals;
		manager.active = true;
		RE::BSGeometry decalGeometry;
		RE::BSShaderProperty decalProperty;
		decalProperty.flags.landscape = false;
		RE::BSRenderPass decalPass{ &decalGeometry, &decalProperty };
		auto quad = std::make_shared<TerrainTessellationCache::Quad>();
		quad->geometry = std::shared_ptr<RE::BSGeometry>(&fixture.geometry, [](auto*) {});
		feature.runtime->cache.quads[&fixture.geometry] = quad;
		manager.geometry = &decalGeometry;
		manager.draw.quad = quad;
		feature.BeginPass(&fixture.shader, &decalPass);
		Require(feature.activePass.load() && feature.runtime->decal == &manager.draw && !feature.runtime->admission->smoothed,
			"Decal admission must not depend on terrain/decal pass ordering");
		feature.EndPass();
		fixture.DrawSmoothed();
		Require(admission.footprints.count == 0, "Prepared follow decals must not exclude their footprint");
		manager.rejected = true;
		feature.Reset();
		fixture.DrawSmoothed();
		Require(admission.footprints.count == 1 && feature.GetRecoveryStatus().retryAvailable,
			"Rejected follow decals must gain footprint protection and explicit recovery");
#ifdef DEVBENCH_BRIDGE_ENABLED
		Require(feature.runtime->decalDiagnostics.footprints == 1 &&
					feature.runtime->decalDiagnostics.reasons[size_t(Reason::Projection)] == 1,
			"Unsupported following must report its actual rejection reason");
#endif
		Require(feature.RequestRetry(), "Decal-only failures must remain retryable without latching terrain off");
		feature.Reset();
		Require(!feature.GetRecoveryStatus().retryPending && !feature.GetRecoveryStatus().retryAvailable,
			"Retry must clear rejected decal resources");
		feature.requestedSettings.DecalMode = ProtectChunk;
		feature.Reset();
		Require(!tracking && !manager.active, "Returning to default must retire follow resources and surface capture");
	}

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
					const bool enabled = settings.Enabled && settings.Strength > 0 &&
					                     (factor > 1 || (settings.SmoothingRadius > 0 && settings.SmoothingAmount > 0) || settings.SurfaceNormals);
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
								frame.shape.z == settings.SmoothingAmount && frame.shape.w == float(settings.SurfaceNormals) &&
								frame.worldOrigin.w == (settings.PatchCulling ? (settings.AggressiveCulling ? 3.0f : 1.0f) : 0.0f),
						"A control did not reach its matching frame constant");
					feature.runtime->cache.quads[&fixture.geometry] = std::make_shared<TerrainTessellationCache::Quad>();
					fixture.DrawSmoothed();
				}
			}
		}
		globals::game::isVR = false;
	}

	void TestShadowDetail()
	{
		DrawConstants original{};
		original.quality = { 8, 16, .5f, 1 };
		original.material = { 1, 8, 1, 1 };
		original.previousMaterial = { 1, 8, .75f, 1 };
		for (uint32_t maximum = 0; maximum <= 16; ++maximum)
			for (bool shadowMap : { false, true }) {
				auto actual = original;
				ApplyShadowDetail(actual, shadowMap ? maximum : 0u);
				auto expected = original;
				if (shadowMap && maximum) {
					expected.quality.x = std::min(8.0f, float(maximum));
					expected.quality.y = float(maximum);
					expected.material.y = std::min(8.0f, float(maximum));
				}
				Require(std::memcmp(&actual, &expected, sizeof(actual)) == 0,
					"Shadow caps must affect only subdivision maxima on shadow-map draws");
			}
		Fixture fixture;
		auto& feature = fixture.feature;
		feature.Reset();
		fixture.DrawSmoothed();
		const auto clears = feature.runtime->pipelines.clears;
		feature.Control({ { "terrainTessellation", { { "SeparateShadowDetail", true }, { "ShadowMaxFactor", 2 } } } });
		Require(feature.runtime->shadowMaxFactor == 0, "Shadow changes must wait for the frame boundary");
		feature.Reset();
		Require(feature.runtime->shadowMaxFactor == 2 && globals::features::upscaling.resets == 1 && feature.runtime->pipelines.clears == clears,
			"Shadow changes must invalidate lighting history without clearing shaders");
		feature.Reset();
		Require(globals::features::upscaling.resets == 1, "Unchanged shadow budgets must retain temporal history");
		feature.Control({ { "terrainTessellation", { { "SeparateShadowDetail", false } } } });
		feature.Reset();
		Require(feature.runtime->shadowMaxFactor == 0 && globals::features::upscaling.resets == 2,
			"Disabling the shadow budget must restore normal detail and invalidate lighting history");
	}

	void TestPatchSurfaceReuse()
	{
		Fixture fixture;
		auto& feature = fixture.feature;
		feature.Reset();
		fixture.DrawSmoothed();
		const auto clears = feature.runtime->pipelines.clears;
		for (bool enabled : { true, false }) {
			const auto resets = globals::features::upscaling.resets;
			const auto borderClears = feature.runtime->borders.clears;
			feature.Control({ { "terrainTessellation", { { "ReusePatchSurface", enabled } } } });
			Require(feature.runtime->reusePatchSurface != enabled, "Patch reuse must wait for frame publication");
			feature.Reset();
			Require(feature.runtime->reusePatchSurface == enabled && feature.runtime->pipelines.reusePatchSurface == enabled &&
						globals::features::upscaling.resets == resets + 1 && feature.runtime->pipelines.clears == clears && feature.runtime->borders.clears == borderClears + 1,
				"Patch reuse must publish consistently, retain compiled variants and reset temporal history");
			feature.Reset();
			Require(globals::features::upscaling.resets == resets + 1, "Unchanged patch reuse must retain history");
		}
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
		for (const auto& patch : { json{ { "Curvature", 1.75f } }, json{ { "SmoothingRadius", 384.0f } },
				 json{ { "SmoothingAmount", 0.75f } }, json{ { "Strength", 0.5f } }, json{ { "RiseLimit", 12.0f } },
				 json{ { "Range", 512.0f } }, json{ { "FadeFraction", 0.5f } } }) {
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
		feature.requestedSettings.SmoothingAmount = 0;
		feature.Reset();
		fixture.DrawSmoothed();
		const auto resets = globals::features::upscaling.resets;
		feature.Control({ { "terrainTessellation", { { "SmoothingRadius", 384.0f }, { "FadeFraction", 0.25f } } } });
		feature.Reset();
		Require(globals::features::upscaling.resets == resets, "Inactive broad and range controls must retain history");
		feature.Control({ { "terrainTessellation", { { "Curvature", 1.75f } } } });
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

	void TestControlOwnership()
	{
		Fixture fixture;
		auto& feature = fixture.feature;
		feature.Fail("retryable failure");
		const auto before = feature.GetSettings();
		const auto changes = PerformanceTuningRenderer::settingsChanges;
		MenuUI::mutationBlockReason = "Performance comparison owns the settings";
		const auto inspected = feature.Control(json::object());
		Require(!inspected.contains("error") && !inspected.at("retryPending").get<bool>(), "Measurement locks must allow read-only terrain inspection");
		for (const auto& args : { json{ { "terrainTessellation", { { "Curvature", 0.75f } } } }, json{ { "terrainOperation", "retry" } } }) {
			const auto result = feature.Control(args);
			Require(result.value("errorCode", "") == "settings_locked" && result.at("error") == MenuUI::mutationBlockReason,
				"Terrain mutations bypassed shared ownership or hid the rejection reason");
		}
		Require(feature.GetSettings() == before && !feature.GetRecoveryStatus().retryPending && PerformanceTuningRenderer::settingsChanges == changes,
			"A blocked terrain mutation changed settings, queued work or invalidated timings");
		MenuUI::mutationBlockReason = nullptr;
		const auto dirtyChecks = globals::menu->dirtyChecks;
		globals::menu->available = false;
		Require(feature.Control({ { "terrainTessellation", { { "Curvature", 0.75f } } } }).at("errorCode") == "settings_unavailable" &&
					feature.GetSettings() == before && PerformanceTuningRenderer::settingsChanges == changes,
			"Terrain edited settings without preserving their saved baseline");
		globals::menu->available = true;
		feature.Control({ { "terrainTessellation", { { "Curvature", 0.75f } } } });
		Require(PerformanceTuningRenderer::settingsChanges == changes + 1 && globals::menu->dirtyChecks == dirtyChecks + 1,
			"A terrain edit did not invalidate old tuning results or refresh unsaved settings");
		feature.Control({ { "terrainTessellation", { { "Curvature", 0.75f } } } });
		Require(PerformanceTuningRenderer::settingsChanges == changes + 1 && globals::menu->dirtyChecks == dirtyChecks + 1,
			"A no-op terrain edit invalidated tuning results or dirty state");
		feature.Control({ { "terrainOperation", "retry" } });
		Require(PerformanceTuningRenderer::settingsChanges == changes + 2, "Terrain resource recovery retained stale tuning results");
	}
}

void TestDisabledFrameWork()
{
	for (bool vr : { false, true }) {
		Fixture fixture;
		globals::game::isVR = vr;
		auto& feature = fixture.feature;
		feature.ApplySettingsPatch({ { "Enabled", false } });
		feature.Reset();
		const auto settingsReads = feature.settingsReads;
		const auto frame = feature.runtime->frameIndex;
		for (unsigned index = 0; index < 5000; ++index) {
			feature.Reset();
			feature.BeginPass(&fixture.shader, &fixture.pass);
			feature.EndPass();
		}
		Require(feature.settingsReads == settingsReads && feature.runtime->frameIndex == frame &&
					!feature.activePass.load() && TerrainTessellationDecals::queries == 0,
			"Settled disabled terrain must skip settings locks, frame preparation and draw admission");
		feature.ApplySettingsPatch({ { "Range", 4096 } });
		feature.Reset();
		Require(feature.settingsReads == settingsReads + 1 && !feature.settingsPending.load(),
			"Disabled settings edits must still be consumed once");
		feature.ApplySettingsPatch({ { "Enabled", true } });
		feature.Reset();
		Require(feature.runtime->frameEnabled && feature.runtime->frame.playerRange.w == 4096,
			"Reactivation must apply the latest disabled settings");
		fixture.DrawSmoothed();
		feature.ApplySettingsPatch({ { "Enabled", false } });
		feature.Reset();
		Require(!feature.runtime->frameEnabled && feature.runtime->admissions.empty() &&
					globals::state->permutationData.TerrainHistoryReset == 1,
			"Disabling an active surface must release admissions and retire its temporal history");
		const auto resets = globals::features::upscaling.resets;
		feature.Reset();
		Require(globals::state->permutationData.TerrainHistoryReset == 0 && globals::features::upscaling.resets == resets,
			"The disabled fast path must clear the one-frame history flag");
		feature.runtime->pipelines.retiring = true;
		feature.Reset();
		Require(!feature.runtime->pipelines.retiring && !feature.runtime->warming.load(),
			"Disabled terrain must drain cancelled preparation before becoming idle");
		const auto clears = feature.runtime->pipelines.clears;
		feature.runtime->clearShaders.store(true);
		feature.Reset();
		Require(feature.runtime->pipelines.clears == clears + 1 && !feature.runtime->clearShaders.load(),
			"Disabled terrain must consume explicit shader invalidation");
		feature.runtime->retireResources.store(true);
		feature.Reset();
		Require(!feature.runtime->context && !feature.runtime->retireResources.load(),
			"Disabled terrain must still retire invalidated device resources");
	}
	globals::game::isVR = false;
}

int main()
{
	try {
		TestDisabledFrameWork();
		{
			Fixture fixture;
			auto& feature = fixture.feature;
			feature.Reset();
			feature.BeginPass(&fixture.shader, &fixture.pass);
			Require(bool(feature.runtime->quad), "Failure cleanup fixture did not retain a draw admission");
			feature.Fail("test draw failure");
			feature.BeginPass(&fixture.shader, &fixture.pass);
			Require(!feature.runtime->quad && !feature.runtime->admission && !feature.runtime->shader,
				"A failed draw must still release its admission before the next native pass");
		}
		TestAsyncAvailabilityAndFallback();
		TestChunkHistoryContinuity();
		TestLocalShaderAdmission();
		TestFallbackReadinessStatus();
		TestNativeFallbackWorkload();
		TestSharedCellAdmission();
		TestRenderTargetCoverage();
		TestMaterialPassHistory();
		TestMaterialDetailFastPaths();
		TestInvalidMaterialView();
		TestAutomaticMaterialTransitions();
		TestMaterialAdmission();
		TestMaterialHistoryInvalidation();
		TestAutomaticCulling();
		TestShadowDetail();
		TestPatchSurfaceReuse();
		TestDecalModes();
		TestControlTransitions();
		TestShapeHistory();
		TestSurfaceLightingEdits();
		TestRecovery();
		TestRecoverySafety();
		TestRecoveryControl();
		TestControlOwnership();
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
			Require(!feature.activePass.load() && globals::features::upscaling.resets == 0, "A newly protected quad must draw native without resetting frame history");
			feature.BeginPass(&fixture.shader, &fixture.pass);
			Require(globals::features::upscaling.resets == 0, "Repeated native passes must retain vendor history");
			Require(globals::state->permutationData.TerrainHistoryReset == 0, "Local decal protection must retain native TAA history");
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
				Require(feature.IsPerformanceCostMeasurementReady(), "Factor-one smoothing must remain measurable for culling comparisons");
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
			if (transition == 2) {
				feature.requestedSettings.FixedFactor = 1;
				feature.requestedSettings.SmoothingAmount = 0;
			}
			if (transition == 3) {
				feature.requestedSettings.Mode = TerrainTessellationPolicy::AdaptiveMode;
				feature.requestedSettings.AdaptiveMaxFactor = 1;
				feature.requestedSettings.SmoothingAmount = 0;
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
			Require(!feature.activePass.load() && globals::features::upscaling.resets == 0, "Missing or out-of-range formerly smoothed quads must return native without a frame history reset");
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
