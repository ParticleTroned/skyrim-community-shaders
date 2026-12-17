#include "Diagnostics/AsyncShaderDetail.h"
#include "Features/DetailMapsPolicy.h"
#include "Features/Upscaling/NeuralRendering/CharacterSettingsJson.h"
#include "Features/Upscaling/NeuralRendering/PipelinePolicy.h"
#include "ShaderCompilationEstimate.h"
#include "ShaderCompilationPriors.h"
#include "ShaderCompilationSchedulingPolicy.h"
#include "Utils/RetiredShader.h"
#include "Utils/ShaderTrackingKeyCache.h"
#include "character_settings_fixture.h"
#include <Windows.h>
#include <ankerl/unordered_dense.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <source_location>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
	void Require(bool a_condition, const std::source_location& a_location = std::source_location::current())
	{
		if (!a_condition)
			throw std::runtime_error("Shader variant check failed at line " + std::to_string(a_location.line()));
	}

	struct RuntimeShader
	{
		RuntimeShader* shader = this;
		unsigned* releases;
		explicit RuntimeShader(unsigned& a_releases) : releases(&a_releases) {}
		void Release() { ++*releases; }
	};
}

namespace logger
{
	template <class... Args>
	void debug(const char*, Args&&...)
	{}
	template <class... Args>
	void warn(const char*, Args&&...)
	{}
	template <class... Args>
	void info(const char*, Args&&...)
	{}
}

namespace RE
{
	struct BSShader
	{
		enum Type
		{
			None,
			Grass,
			Sky,
			Water,
			BloodSplatter,
			ImageSpace,
			Lighting,
			Effect,
			Utility,
			DistantTree,
			Particle,
			Total
		};
		struct TypeValue
		{
			Type value;
			Type get() const { return value; }
			bool operator==(Type other) const { return value == other; }
		} shaderType{ Lighting };
		std::string fxpFilename = "Shared";
		std::array<D3D_SHADER_MACRO, 64> macros{};
		struct NativePixelShader
		{
			uint32_t id;
		};
		std::vector<NativePixelShader*> pixelShaders;
	};
}

struct Feature
{
	bool loaded = true;
	unsigned clears = 0;
	void ClearShaderCacheScoped() { ++clears; }
	static std::vector<Feature*>& GetFeatureList()
	{
		static std::vector<Feature*> features;
		return features;
	}
};

namespace SIE
{
	namespace AsyncDetail = CSX::ProfilerRecording::AsyncShaderDetail;
#include "shader_task_declarations.h"
#include "shader_task_identity_under_test.h"

	ShaderCompilationTask::ShaderCompilationTask(ShaderClass a_class, const RE::BSShader& a_shader, uint32_t a_descriptor, bool a_precompile) :
		shaderClass(a_class), shader(a_shader), descriptor(a_descriptor), cachedPriority(a_shader.shaderType.get() == RE::BSShader::Lighting ? 600 : 1), precompile(a_precompile)
	{}

	namespace SShaderCache
	{
		unsigned keyBuilds = 0;
		void GetShaderDefines(const RE::BSShader& a_shader, uint32_t, std::span<D3D_SHADER_MACRO> a_defines)
		{
			std::copy(a_shader.macros.begin(), a_shader.macros.end(), a_defines.begin());
		}
		std::string GetShaderString(ShaderClass a_class, const RE::BSShader& a_shader, uint32_t, bool,
			const std::array<D3D_SHADER_MACRO, 64>& a_defines)
		{
			++keyBuilds;
			auto key = a_shader.fxpFilename + std::to_string(static_cast<int>(a_class));
			for (const auto& macro : a_defines) {
				if (!macro.Name)
					break;
				key += ":" + std::string(macro.Name) + "=" + (macro.Definition ? macro.Definition : "");
			}
			return key;
		}
		std::string GetShaderString(ShaderClass a_class, const RE::BSShader& a_shader, uint32_t a_descriptor, bool a_hashKey)
		{
			return GetShaderString(a_class, a_shader, a_descriptor, a_hashKey, a_shader.macros);
		}
		std::wstring GetDiskPath(const std::string& a_name, uint32_t a_descriptor, ShaderClass a_class)
		{
			return std::wstring(a_name.begin(), a_name.end()) + L"/" + std::to_wstring(a_descriptor) + L"/" + std::to_wstring(static_cast<int>(a_class));
		}
	}
}

#include "shader_task_comparison.h"

namespace SIE
{
	constexpr int kHeavyPriorityThreshold = 500;
	// Engine and disk boundaries are stubbed; queue scheduling and bookkeeping
	// come from production source along with capture, tracking and eviction.
	struct CompilationSet
	{
		CompilationSet() { QueryPerformanceFrequency(&frequency); }
		std::mutex compilationMutex;
		std::condition_variable_any conditionVariable;
		std::set<ShaderCompilationTask, TaskPriorityLess> availableTasks, demandedTasks, tasksInProgress, processedTasks;
		std::atomic<uint64_t> generation{ 9 }, totalTasks{ 0 };
		std::unique_ptr<ShaderCompilationEstimate::Estimator> estimate = std::make_unique<ShaderCompilationEstimate::Estimator>();
		int64_t estimateBatchStartQpc = 0, estimateBatchEndQpc = 0;
		std::array<std::atomic<uint64_t>, RE::BSShader::Total> typeEpochs{};
		std::atomic<uint32_t> dispatchedTasksInFlight{ 0 }, heavyTasksInFlight{ 0 };
#include "shader_queue_generation.h"
		std::atomic<int64_t> lastResetQpc{ 0 };
		LARGE_INTEGER frequency{}, lastReset{}, lastCalculation{};
		std::unordered_set<size_t> forgotten;
		void Add(const ShaderCompilationTask& task);
		std::optional<ShaderCompilationTask> WaitTake(std::stop_token stoken);
		void DropPrecompilesLocked();
		void NotifyIfComplete() {}
		void ClearTypeLocked(RE::BSShader::Type a_type);
		void ReleaseDispatchSlot(const ShaderCompilationTask& a_task);
		bool IsInProgress(size_t a_id)
		{
			std::lock_guard lock(compilationMutex);
			return std::any_of(tasksInProgress.begin(), tasksInProgress.end(), [&](const auto& a_task) { return a_task.GetId() == a_id; });
		}
		void Forget(const std::unordered_set<size_t>& a_ids)
		{
			forgotten.insert(a_ids.begin(), a_ids.end());
		}
	};

	struct ShaderCache
	{
#include "shader_capture_declarations.h"
#include "shader_capture_state.h"
#include "shader_category_flag.h"
#include "shader_grass_variants.h"
#include "shader_pbr_lighting_flags.h"
#include "shader_pbr_utility_flags.h"
		enum class VertexShaderLookup
		{
			Compile,
			Precompile,
			Draw
		};
		std::vector<uint32_t> vertexRequests;
		void GetVertexShader(const RE::BSShader& shader, uint32_t descriptor, VertexShaderLookup lookup)
		{
			if (lookup == VertexShaderLookup::Precompile && backgroundCompilation.load())
				return;
			vertexRequests.push_back(descriptor);
			compilationSet.Add({ ShaderClass::Vertex, shader, descriptor, lookup == VertexShaderLookup::Precompile });
		}
		std::vector<uint32_t> pixelRequests;
		std::atomic_bool backgroundCompilation{ false };
		int compilationThreadCount = 4, backgroundCompilationThreadCount = 2;
		struct Pool
		{
			size_t get_thread_count() const { return 4; }
		} compilationPool;
		bool IsCompiling() const { return compilationSet.totalTasks != 0; }
		void* GetPixelShader(const RE::BSShader& shader, uint32_t descriptor, PixelShaderLookup a_lookup = PixelShaderLookup::Compile)
		{
			// Assume an asynchronous cache miss; keep production intent and queue admission.
#include "shader_prewarm_lookup_gate.h"
			pixelRequests.push_back(descriptor);
#include "shader_prewarm_lookup_queue.h"
			return nullptr;
		}
		bool SetBackgroundCompilation(bool value);
		void PrewarmDeferredPixelShaders(const RE::BSShader& shader, uint32_t descriptor, bool categories, bool a_precompile = false);
		void PrewarmRuntimeShaderVariants(const RE::BSShader& shader);
		struct Blob
		{
			ShaderCompilationTask::Status status = ShaderCompilationTask::Completed;
		};
		std::unordered_map<std::string, Blob> shaderMap;
		std::unordered_set<std::string> deferredEvictions;
		std::mutex mapMutex, vertexShadersMutex, pixelShadersMutex, computeShadersMutex;
		using RuntimeMaps = std::array<std::unordered_map<uint32_t, std::unique_ptr<RuntimeShader>>, RE::BSShader::Total>;
		RuntimeMaps vertexShaders, pixelShaders, computeShaders;
		std::vector<Util::RetiredShader<std::unique_ptr<RuntimeShader>>> retired;
		void RetireShader(std::unique_ptr<RuntimeShader>& a_shader) { retired.emplace_back(std::move(a_shader)); }
		template <typename ShaderType, typename MutexType>
		void ReleaseShader(ShaderType&, MutexType&, RE::BSShader::Type, uint32_t, std::atomic_uint64_t* = nullptr);
		std::atomic_uint64_t graphicsShaderRevision{ 0 };
		CompilationSet compilationSet;
		std::vector<std::wstring> deletedPaths;
		unsigned bytecodeQueries = 0;
		bool GetCompletedShader(const ShaderCompilationTask&)
		{
			++bytecodeQueries;
			return !shaderMap.empty();
		}
		void StartActiveShaderCaptureWindow(ActiveShaderCaptureStage a_stage);
		void EvictShaderResources(RE::BSShader::Type a_type, uint32_t a_descriptor, ShaderClass a_shaderClass);
		void EvictShader(const std::string& a_key, RE::BSShader::Type a_type, uint32_t a_descriptor, ShaderClass a_shaderClass);
		void DeleteScopedDiskCacheEntries(const std::vector<std::wstring>& a_paths)
		{
			deletedPaths.insert(deletedPaths.end(), a_paths.begin(), a_paths.end());
		}
	};
}

namespace globals
{
	namespace features
	{
		struct GrassCollisionState
		{
			bool loaded = true;
		} grassCollision;
		struct TruePBRState
		{
			bool loaded = true;
		} truePBR;
	}
	struct State
	{
		bool developer = false;
		bool IsDeveloperMode() const { return developer; }
		uint64_t definesGeneration = 0;
		uint64_t GetShaderDefinesGeneration() const { return definesGeneration; }
		void ModifyShaderLookup(const RE::BSShader&, uint32_t&, uint32_t&, bool a_forceDeferred = false);
	} stateStorage;
	struct Deferred
	{
		unsigned clears = 0;
		bool deferredPass = false;
		void ClearShaderCache() { ++clears; }
	} deferredStorage;
	State* state = &stateStorage;
	Deferred* deferred = &deferredStorage;
	SIE::ShaderCache* shaderCache = nullptr;

	void State::ModifyShaderLookup(const RE::BSShader& a_shader, uint32_t& a_vertexDescriptor, uint32_t& a_pixelDescriptor, bool a_forceDeferred)
	{
		switch (a_shader.shaderType.get()) {
#include "shader_lighting_lookup.h"
		default:
			break;
		}
	}
}

namespace SIE
{
#include "shader_background_mode.h"
#include "shader_capture_tracking_under_test.h"
#include "shader_capture_under_test.h"
#include "shader_category_prewarm.h"
#include "shader_estimate_category.h"
#include "shader_eviction_under_test.h"
#include "shader_queue_add_under_test.h"
#include "shader_queue_clear_type.h"
#include "shader_queue_dispatch.h"
#include "shader_queue_release_slot.h"
}

struct Upscaling
{
	struct Settings : TestFixtures::FlatCharacterSettings
	{
		bool foveatedPeripheryMaskVisualization = false;
		bool neuralCharacterCurrentContextEnabled = false;
		bool neuralCharacterGpuMaskSupportEnabled = false;
	};
	bool loaded = true;
	Settings settings;
	uint32_t frame = 0;
	mutable unsigned policyResolutions = 0;
	mutable NeuralRendering::CharacterCategoryFramePolicy framePolicy;
	bool NeedsCharacterCategoryShaders() const;
	bool IsCharacterNeuralRenderingRouteConfigured() const;
	enum class UpscaleMethod
	{
		kDLSS,
		kFSR
	};
	bool IsNeuralRenderingRequested() const { return true; }
	NeuralRendering::RenderingMode GetNeuralRenderingMode() const { return NeuralRendering::RenderingMode::FullResolution; }
	UpscaleMethod GetRuntimeUpscaleMethod() const { return UpscaleMethod::kDLSS; }
	bool IsFoveatedVendorDispatchEnabled(UpscaleMethod) const { return false; }
	bool IsNeuralRenderingFrameGenerationBlocked() const { return false; }
	NeuralRendering::CharacterSettings GetCharacterNeuralRenderingSettings() const;
};
namespace
{
#include "shader_category_configured.h"
}
NeuralRendering::CharacterSettings Upscaling::GetCharacterNeuralRenderingSettings() const
{
	++policyResolutions;
	return framePolicy.Resolve(frame, BuildConfiguredCharacterSettings(settings));
}
#include "shader_category_demand.h"

namespace globals::features
{
	Upscaling upscaling;
	struct DetailMaps
	{
		bool precompile = false;
		bool ShouldPrecompileShaders() const { return precompile; }
	} detailMaps;
	struct TerrainBlending
	{
		bool loaded = true;
		struct
		{
			bool Enabled = true, LandscapeSeams = false;
		} settings;
	} terrainBlending;
}
struct TruePBR
{
	bool loaded = true;
	struct
	{
		bool Enabled = true;
	} settings;
	void GenerateShaderPermutations(RE::BSShader* shader);
};
#include "shader_pbr_pixel_technique.h"
#include "shader_pbr_prewarm.h"
struct GrassOptimizations
{
	void GenerateShaderPermutations(RE::BSShader* shader);
};
#include "shader_grass_prewarm.h"
namespace SIE
{
#include "shader_runtime_prewarm.h"
}

namespace
{
	using SIE::ShaderCache;
	using SIE::ShaderClass;
	using SIE::ShaderCompilationTask;
	using Stage = ShaderCache::ActiveShaderCaptureStage;

	void FinishWindow(ShaderCache& a_cache, bool a_menuVisible)
	{
		a_cache.activeShaderCaptureFramesRemaining.store(1);
		a_cache.TickActiveShaderCapture(a_menuVisible);
		a_cache.retired.clear();
	}

	void TestTrackingKeyInputs()
	{
		Util::ShaderTrackingKeyCache keys;
		unsigned builds = 0;
		const auto build = [&] { return std::to_string(++builds); };
		char name[] = "FEATURE_A";
		char value[] = "0";
		std::array<D3D_SHADER_MACRO, 3> macros{ { { name, value }, { nullptr, nullptr }, { "IGNORED", nullptr } } };
		Require(keys.GetOrCreate(1, "Lighting", macros, build) == "1");
		Require(keys.GetOrCreate(1, "Lighting", macros, build) == "1");
		value[0] = '1';
		Require(keys.GetOrCreate(1, "Lighting", macros, build) == "2");
		name[8] = 'B';
		Require(keys.GetOrCreate(1, "Lighting", macros, build) == "3");
		macros[1] = { "ENABLESSR", nullptr };
		macros[2] = { nullptr, nullptr };
		Require(keys.GetOrCreate(1, "Lighting", macros, build) == "4");
		macros[1].Definition = "";
		Require(keys.GetOrCreate(1, "Lighting", macros, build) == "4");
		Require(keys.GetOrCreate(1, "OtherSource", macros, build) == "5");
		Require(keys.GetOrCreate(2, "OtherSource", macros, build) == "6");
		macros[1] = { nullptr, nullptr };
		Require(keys.GetOrCreate(1, "OtherSource", macros, build) == "7");
		keys.Clear();
		Require(keys.GetOrCreate(1, "OtherSource", macros, build) == "8");
	}

	void TestTrackingKeyRetention()
	{
		Util::ShaderTrackingKeyCache keys;
		unsigned builds = 0;
		const auto build = [&] { return std::to_string(++builds); };
		for (std::uint64_t id = 0; id < Util::ShaderTrackingKeyCache::kMaxEntries; ++id)
			keys.GetOrCreate(id, "Lighting", {}, build);
		bool threw = false;
		try {
			keys.GetOrCreate(Util::ShaderTrackingKeyCache::kMaxEntries, "Lighting", {}, []() -> std::string {
				throw std::runtime_error("injected key-build failure");
			});
		} catch (const std::runtime_error&) {
			threw = true;
		}
		Require(threw && keys.GetOrCreate(0, "Lighting", {}, build) == "1");
		const auto last = keys.GetOrCreate(Util::ShaderTrackingKeyCache::kMaxEntries, "Lighting", {}, build);
		Require(builds == Util::ShaderTrackingKeyCache::kMaxEntries + 1);
		keys.GetOrCreate(0, "Lighting", {}, build);
		Require(builds == Util::ShaderTrackingKeyCache::kMaxEntries + 2);
		Require(keys.GetOrCreate(Util::ShaderTrackingKeyCache::kMaxEntries, "Lighting", {}, build) == last);
	}

	void TestTrackingKeyIntegration()
	{
		ShaderCache cache;
		RE::BSShader shader;
		globals::state->developer = false;
		SIE::SShaderCache::keyBuilds = 0;
		cache.TrackActiveShader(ShaderClass::Pixel, shader, 10);
		Require(SIE::SShaderCache::keyBuilds == 0 && cache.activeShaders.empty());
		globals::state->developer = true;
		cache.TrackActiveShader(ShaderClass::Pixel, shader, 10);
		cache.TrackActiveShader(ShaderClass::Pixel, shader, 10);
		Require(SIE::SShaderCache::keyBuilds == 1 && cache.activeShaders.size() == 1);
		Require(cache.activeShaders.begin()->second.drawCalls == 2);
		shader.macros[0] = { "ENABLESSR", nullptr };
		cache.TrackActiveShader(ShaderClass::Pixel, shader, 10);
		Require(SIE::SShaderCache::keyBuilds == 2 && cache.activeShaders.size() == 2);
		++globals::state->definesGeneration;
		cache.TrackActiveShader(ShaderClass::Pixel, shader, 10);
		Require(SIE::SShaderCache::keyBuilds == 3);
		globals::state->developer = false;
		cache.BeginActiveShaderCapture();
		cache.TrackActiveShader(ShaderClass::Pixel, shader, 10);
		Require(SIE::SShaderCache::keyBuilds == 3 && cache.capturedShaders.size() == 1);
		std::thread bulkLoad([&] { cache.TrackActiveShader(ShaderClass::Pixel, shader, 99); });
		bulkLoad.join();
		Require(SIE::SShaderCache::keyBuilds == 3 && cache.capturedShaders.size() == 1);
	}

	void TestQueueWithSharedBytecode()
	{
		ShaderCache cache;
		globals::shaderCache = &cache;
		cache.shaderMap["shared"] = {};
		RE::BSShader shader;
		ShaderCompilationTask first(ShaderClass::Pixel, shader, 10);
		ShaderCompilationTask second(ShaderClass::Pixel, shader, 11);
		auto& queue = cache.compilationSet;
		queue.Add(first);
		queue.Add(first);
		queue.Add(second);
		Require(queue.availableTasks.size() == 2 && queue.totalTasks == 2);
		Require(queue.estimate->PendingTasks() == 2 && cache.bytecodeQueries == 0);
		for (const auto& task : queue.availableTasks) {
			Require(task.GetGeneration() == 9 && task.GetEnqueuedQpc() > 0);
		}
		const auto sessionStart = queue.lastResetQpc.load();
		queue.availableTasks.clear();
		queue.tasksInProgress.insert(first);
		queue.processedTasks.insert(second);
		queue.Add(first);
		queue.Add(second);
		Require(queue.availableTasks.empty() && queue.totalTasks == 2);
		Require(queue.lastResetQpc == sessionStart);
		globals::shaderCache = nullptr;
	}

	void TestEstimateCategories()
	{
		RE::BSShader shader;
		const auto land = static_cast<uint32_t>(ShaderCache::LightingShaderTechniques::MTLand) << 24;
		const auto pbr = static_cast<uint32_t>(ShaderCache::LightingShaderFlags::TruePbr);
		const auto ordinary = ShaderCompilationTask(ShaderClass::Pixel, shader, 0).GetEstimateCategory();
		const auto landscape = ShaderCompilationTask(ShaderClass::Pixel, shader, land | pbr).GetEstimateCategory();
		const auto vertex = ShaderCompilationTask(ShaderClass::Vertex, shader, land | pbr).GetEstimateCategory();
		Require(ordinary.index != landscape.index && vertex.index != landscape.index);
		Require(landscape.fallbackMs > ordinary.fallbackMs && vertex.fallbackMs < landscape.fallbackMs);
		for (uint32_t technique = 0; technique < 64; ++technique) {
			for (auto stage : { ShaderClass::Vertex, ShaderClass::Pixel, ShaderClass::Compute }) {
				const auto category = ShaderCompilationTask(stage, shader, (technique << 24) | 0xFFFFFFu).GetEstimateCategory();
				Require(category.index < ShaderCompilationEstimate::kCategoryCount && category.fallbackMs > 0);
			}
		}
		shader.shaderType.value = RE::BSShader::Grass;
		const auto grass = ShaderCompilationTask(ShaderClass::Pixel, shader, 0).GetEstimateCategory();
		shader.shaderType.value = RE::BSShader::Sky;
		const auto sky = ShaderCompilationTask(ShaderClass::Pixel, shader, 0).GetEstimateCategory();
		Require(grass.fallbackMs > 20 * sky.fallbackMs && grass.useStageCalibration && sky.useStageCalibration);
		for (auto type : { RE::BSShader::BloodSplatter, RE::BSShader::DistantTree }) {
			shader.shaderType.value = type;
			const auto category = ShaderCompilationTask(ShaderClass::Pixel, shader, 0).GetEstimateCategory();
			Require(category.fallbackMs == 800 && !category.useStageCalibration);
		}
	}

	void TestAsyncQueueLifecycle()
	{
		namespace Async = CSX::ProfilerRecording::AsyncShaderDetail;
		namespace Detail = CSX::ProfilerRecording::RuntimeDetail;
		auto session = std::make_shared<Async::Session>(std::make_shared<Async::Signal>());
		Async::current.store(session);
		Detail::Start();
		Detail::SetEnabled(true);
		ShaderCache cache;
		globals::shaderCache = &cache;
		RE::BSShader shader;
		auto& queue = cache.compilationSet;
		ShaderCompilationTask speculative(ShaderClass::Pixel, shader, 10, true);
		queue.Add(speculative);
		auto* job = queue.availableTasks.find(speculative)->diagnosticJob.get();
		Require(job != nullptr);
		queue.Add(speculative);
		queue.Add({ ShaderClass::Pixel, shader, 10 });
		Require(queue.availableTasks.find(speculative)->diagnosticJob.get() == job && session->Counters().jobs == 1);
		cache.backgroundCompilation = true;
		queue.Add({ ShaderClass::Pixel, shader, 10 });
		Require(queue.demandedTasks.find(speculative)->diagnosticJob.get() == job && session->Counters().jobs == 1);
		queue.ClearTypeLocked(shader.shaderType.get());
		const auto events = session->Drain();
		Require(events.size() == 2 && std::string_view(events[0].state) == "queued" &&
				std::string_view(events[1].state) == "cancelled" && events[0].id == events[1].id);
		Require(events[0].task == speculative.GetId() && events[0].queuedQpc > 0 && events[0].queueObserved);
		Async::Stop(session);
		Detail::Stop();
		queue.Add({ ShaderClass::Pixel, shader, 11 });
		Require(!queue.demandedTasks.begin()->diagnosticJob && session->Counters().jobs == 1);
		globals::shaderCache = nullptr;
	}
	void TestGameplayQueueDoesNotRestartEstimate()
	{
		ShaderCache cache;
		globals::shaderCache = &cache;
		auto& queue = cache.compilationSet;
		queue.estimate.reset();
		RE::BSShader shader;
		queue.Add(ShaderCompilationTask(ShaderClass::Pixel, shader, 10));
		queue.Add(ShaderCompilationTask(ShaderClass::Pixel, shader, 11, true));
		Require(!queue.estimate && queue.availableTasks.size() == 2 && queue.totalTasks == 2);
		Require(queue.estimateBatchStartQpc == 0 && queue.estimateBatchEndQpc == 0);
		queue.DropPrecompilesLocked();
		Require(queue.availableTasks.size() == 1 && queue.totalTasks == 1);
		queue.ClearTypeLocked(RE::BSShader::Lighting);
		Require(!queue.estimate && queue.availableTasks.empty() && queue.totalTasks == 0);
		queue.Add(ShaderCompilationTask(ShaderClass::Pixel, shader, 10));
		Require(!queue.estimate && queue.availableTasks.size() == 1);
		globals::shaderCache = nullptr;
	}

	void TestDemandPreservesQueuedWork()
	{
		ShaderCache cache;
		globals::shaderCache = &cache;
		RE::BSShader shader;
		auto& queue = cache.compilationSet;
		ShaderCompilationTask unused(ShaderClass::Pixel, shader, 10, true);
		ShaderCompilationTask demanded(ShaderClass::Pixel, shader, 11, true);
		ShaderCompilationTask running(ShaderClass::Pixel, shader, 12, true);
		queue.Add(unused);
		queue.Add(demanded);
		queue.Add(running);
		const auto original = *queue.availableTasks.find(demanded);
		queue.Add({ ShaderClass::Pixel, shader, 11 });
		const auto promoted = *queue.availableTasks.find(demanded);
		Require(!promoted.IsPrecompile() && promoted.GetGeneration() == original.GetGeneration());
		Require(promoted.GetEnqueuedQpc() == original.GetEnqueuedQpc() && queue.totalTasks == 3);
		queue.tasksInProgress.insert(*queue.availableTasks.find(running));
		queue.availableTasks.erase(running);
		cache.backgroundCompilation = true;
		queue.DropPrecompilesLocked();
		Require(queue.availableTasks.size() == 1 && queue.availableTasks.contains(demanded));
		Require(queue.tasksInProgress.contains(running) && queue.totalTasks == 2);
		Require(queue.estimate->PendingTasks() == 2);
		queue.Add(unused);
		Require(queue.totalTasks == 2);
		queue.Add({ ShaderClass::Pixel, shader, 10 });
		Require(queue.totalTasks == 3 && !queue.demandedTasks.find(unused)->IsPrecompile());
		cache.backgroundCompilation = false;
		queue.Add({ ShaderClass::Vertex, shader, 13, true });
		Require(queue.totalTasks == 4);
		globals::shaderCache = nullptr;
	}

	void TestDemandDispatchAndInvalidation()
	{
		ShaderCache cache;
		globals::shaderCache = &cache;
		auto& queue = cache.compilationSet;
		RE::BSShader heavy, light;
		light.shaderType.value = RE::BSShader::ImageSpace;
		ShaderCompilationTask retainedHeavy(ShaderClass::Pixel, heavy, 1);
		ShaderCompilationTask retainedLight(ShaderClass::Pixel, light, 1);
		ShaderCompilationTask currentLight(ShaderClass::Pixel, light, 2);
		ShaderCompilationTask currentHeavy(ShaderClass::Pixel, heavy, 2);
		queue.Add(retainedHeavy);
		queue.Add(retainedLight);
		queue.Add(currentLight);
		const auto original = *queue.availableTasks.find(currentLight);
		cache.SetBackgroundCompilation(true);
		queue.Add(currentLight);
		queue.Add(currentLight);
		queue.Add(currentHeavy);
		Require(queue.totalTasks == 4 && queue.estimate->PendingTasks() == 4);
		Require(queue.availableTasks.size() == 2 && queue.demandedTasks.size() == 2);
		const auto promoted = *queue.demandedTasks.find(currentLight);
		Require(promoted.GetGeneration() == original.GetGeneration());
		Require(promoted.GetEnqueuedQpc() == original.GetEnqueuedQpc() && !promoted.IsPrecompile());
		cache.SetBackgroundCompilation(false);
		queue.Add(currentLight);
		queue.Add({ ShaderClass::Pixel, light, 2, true });
		Require(queue.totalTasks == 4 && queue.availableTasks.size() == 2 && queue.demandedTasks.size() == 2);
		cache.SetBackgroundCompilation(true);
		std::stop_source stopped;
		stopped.request_stop();
		// A stopped token makes missing work or exhausted capacity return instead of hanging.
		const auto first = queue.WaitTake(stopped.get_token());
		const auto second = queue.WaitTake(stopped.get_token());
		Require(first && second && first->GetId() == currentHeavy.GetId() && second->GetId() == currentLight.GetId());
		Require(!queue.WaitTake(stopped.get_token()) && queue.dispatchedTasksInFlight == 2);
		Require(queue.heavyTasksInFlight == 1 && queue.estimate->PendingTasks() == 4);
		queue.Add(currentLight);
		Require(queue.totalTasks == 4 && queue.demandedTasks.empty());
		queue.ReleaseDispatchSlot(*first);
		const auto third = queue.WaitTake(stopped.get_token());
		Require(third && third->GetId() == retainedHeavy.GetId());
		queue.ReleaseDispatchSlot(*second);
		queue.ReleaseDispatchSlot(*third);
		queue.Add(retainedLight);
		Require(queue.demandedTasks.contains(retainedLight) && queue.availableTasks.empty());
		{
			std::scoped_lock lock(queue.compilationMutex);
			queue.ClearTypeLocked(RE::BSShader::ImageSpace);
		}
		Require(queue.demandedTasks.empty() && queue.totalTasks == 2 && queue.estimate->PendingTasks() == 2);
		Require(!queue.IsCurrentGeneration(*second) && queue.IsCurrentGeneration(*first));
		queue.Add(retainedLight);
		const auto replacement = queue.WaitTake(stopped.get_token());
		Require(replacement && replacement->GetId() == retainedLight.GetId() && queue.IsCurrentGeneration(*replacement));
		queue.ReleaseDispatchSlot(*replacement);
		globals::shaderCache = nullptr;
	}

	void TestStartupDispatchOrdering()
	{
		ShaderCache cache;
		globals::shaderCache = &cache;
		RE::BSShader heavy, light;
		light.shaderType.value = RE::BSShader::ImageSpace;
		auto& queue = cache.compilationSet;
		queue.Add({ ShaderClass::Pixel, light, 1 });
		queue.Add({ ShaderClass::Pixel, heavy, 1, true });
		std::stop_source stopped;
		stopped.request_stop();
		const auto first = queue.WaitTake(stopped.get_token());
		const auto second = queue.WaitTake(stopped.get_token());
		Require(first && second && first->GetType() == RE::BSShader::Lighting && second->GetType() == RE::BSShader::ImageSpace);
		Require(!queue.WaitTake(stopped.get_token()));
		queue.ReleaseDispatchSlot(*first);
		queue.ReleaseDispatchSlot(*second);
		globals::shaderCache = nullptr;
	}

	void TestCaptureAndClearVariants(bool a_developer)
	{
		ShaderCache cache;
		globals::state->developer = a_developer;
		globals::deferred->clears = 0;
		Feature loaded, unloaded;
		unloaded.loaded = false;
		Feature::GetFeatureList() = { &loaded, &unloaded };
		RE::BSShader shader;
		const auto key = SIE::SShaderCache::GetShaderString(ShaderClass::Pixel, shader, 10, true);
		if (a_developer)
			cache.TrackActiveShader(ShaderClass::Pixel, shader, 99);
		cache.BeginActiveShaderCapture();
		cache.BeginActiveShaderCapture();
		for (uint32_t descriptor : { 10u, 11u, 10u })
			cache.TrackActiveShader(ShaderClass::Pixel, shader, descriptor);
		Require(cache.capturedShaders.size() == 2);
		Require(cache.activeShaders.size() == (a_developer ? 1u : 0u));
		if (a_developer)
			Require(cache.activeShaders.at(key).descriptor == 99 && cache.activeShaders.at(key).drawCalls == 4);
		unsigned releases = 0;
		for (uint32_t descriptor : { 10u, 11u }) {
			const auto id = ShaderCompilationTask::MakeId(ShaderClass::Pixel, shader.shaderType.get(), descriptor);
			const auto& info = cache.capturedShaders.at(id);
			Require(info.descriptor == descriptor && info.key == key);
			Require(info.diskPath == SIE::SShaderCache::GetDiskPath(shader.fxpFilename, descriptor, ShaderClass::Pixel));
			cache.pixelShaders[RE::BSShader::Lighting][descriptor] = std::make_unique<RuntimeShader>(releases);
		}
		std::thread bulkLoad([&] { cache.TrackActiveShader(ShaderClass::Pixel, shader, 88); });
		bulkLoad.join();
		Require(cache.capturedShaders.size() == 2);
		cache.shaderMap[key] = {};
		FinishWindow(cache, true);
		Require(cache.activeShaderCaptureStage == Stage::AwaitingMenuClose);
		Require(cache.lastScopedClearCount == 2 && releases == 2 && cache.graphicsShaderRevision == 2);
		Require(cache.shaderMap.empty() && cache.clearedBytecodeThisCaptureCycle.size() == 1);
		Require(cache.compilationSet.forgotten.size() == 2 && cache.deletedPaths.size() == 2);
		Require(cache.deletedPaths[0] != cache.deletedPaths[1]);
		Require(globals::deferred->clears == 1 && loaded.clears == 1 && unloaded.clears == 0);

		cache.shaderMap[key] = {};
		cache.pixelShaders[RE::BSShader::Lighting][10] = std::make_unique<RuntimeShader>(releases);
		cache.pixelShaders[RE::BSShader::Lighting][12] = std::make_unique<RuntimeShader>(releases);
		cache.TickActiveShaderCapture(false);
		Require(cache.activeShaderCaptureStage == Stage::SecondWindow);
		cache.TrackActiveShader(ShaderClass::Pixel, shader, 10);
		cache.TrackActiveShader(ShaderClass::Pixel, shader, 12);
		FinishWindow(cache, false);
		Require(cache.activeShaderCaptureStage == Stage::Idle);
		Require(cache.lastScopedClearCount == 1 && releases == 3 && cache.graphicsShaderRevision == 3);
		Require(cache.shaderMap.contains(key) && cache.pixelShaders[RE::BSShader::Lighting].contains(10));
		Require(cache.compilationSet.forgotten.size() == 3 && cache.deletedPaths.size() == 3);
		Require(globals::deferred->clears == 1 && loaded.clears == 1);
		cache.BeginActiveShaderCapture();
		Require(cache.clearedThisCaptureCycle.empty() && cache.clearedBytecodeThisCaptureCycle.empty());
		cache.TrackActiveShader(ShaderClass::Pixel, shader, 10);
		FinishWindow(cache, true);
		Require(releases == 4 && cache.shaderMap.empty() && cache.graphicsShaderRevision == 4);
		Feature::GetFeatureList().clear();
	}

	void TestProtectedVariants()
	{
		for (unsigned protection = 0; protection < 3; ++protection) {
			ShaderCache cache;
			globals::state->developer = false;
			RE::BSShader shader;
			const auto key = SIE::SShaderCache::GetShaderString(ShaderClass::Pixel, shader, 7, true);
			cache.shaderMap[key] = {};
			unsigned releases = 0;
			cache.pixelShaders[RE::BSShader::Lighting][7] = std::make_unique<RuntimeShader>(releases);
			if (protection == 0)
				cache.shaderMap[key].status = ShaderCompilationTask::Pending;
			else if (protection == 1)
				cache.compilationSet.tasksInProgress.emplace(ShaderClass::Pixel, shader, 7);
			else
				cache.deferredEvictions.insert(key);
			cache.BeginActiveShaderCapture();
			cache.TrackActiveShader(ShaderClass::Pixel, shader, 7);
			FinishWindow(cache, true);
			Require(releases == 0 && cache.shaderMap.contains(key));
			Require(cache.clearedThisCaptureCycle.empty() && cache.clearedBytecodeThisCaptureCycle.empty());
			Require(cache.compilationSet.forgotten.empty() && cache.deletedPaths.empty());
			cache.shaderMap[key].status = ShaderCompilationTask::Completed;
			cache.compilationSet.tasksInProgress.clear();
			cache.deferredEvictions.clear();
			cache.TickActiveShaderCapture(false);
			cache.TrackActiveShader(ShaderClass::Pixel, shader, 7);
			FinishWindow(cache, false);
			Require(releases == 1 && cache.shaderMap.empty());
		}
	}

	void TestScopedInvalidation()
	{
		ShaderCache cache;
		globals::shaderCache = &cache;
		RE::BSShader lighting, imageSpace;
		imageSpace.shaderType.value = RE::BSShader::ImageSpace;
		SIE::CompilationSet queue;
		ShaderCompilationTask lightingRequest(ShaderClass::Pixel, lighting, 1);
		ShaderCompilationTask lightingQueued(ShaderClass::Vertex, lighting, 2);
		ShaderCompilationTask imageRequest(ShaderClass::Pixel, imageSpace, 3);
		ShaderCompilationTask imageQueued(ShaderClass::Vertex, imageSpace, 4);
		ShaderCompilationTask imageFinished(ShaderClass::Pixel, imageSpace, 5);
		for (const auto& task : { lightingRequest, lightingQueued, imageRequest, imageQueued, imageFinished })
			queue.Add(task);
		auto dispatch = [&](const ShaderCompilationTask& task) {
			auto entry = queue.availableTasks.extract(task);
			auto dispatched = entry.value();
			queue.tasksInProgress.insert(std::move(entry));
			queue.estimate->Start(dispatched.GetId(), dispatched.GetEstimateCategory(), 0);
			++queue.dispatchedTasksInFlight;
			if (dispatched.GetPriority() >= SIE::kHeavyPriorityThreshold)
				++queue.heavyTasksInFlight;
			return dispatched;
		};
		const auto lightingRunning = dispatch(lightingRequest);
		const auto imageRunning = dispatch(imageRequest);
		queue.processedTasks.insert(queue.availableTasks.extract(imageFinished));
		queue.estimate->Start(imageFinished.GetId(), imageFinished.GetEstimateCategory(), 0);
		queue.estimate->Complete(imageFinished.GetId(), 1, ShaderCompilationEstimate::Outcome::Disk, true);
		const auto standaloneGeneration = queue.generation.load();
		{
			std::lock_guard lock(queue.compilationMutex);
			queue.ClearTypeLocked(RE::BSShader::ImageSpace);
		}
		Require(queue.availableTasks.size() == 1 && queue.availableTasks.contains(lightingQueued));
		Require(queue.tasksInProgress.size() == 1 && queue.tasksInProgress.contains(lightingRunning));
		Require(queue.processedTasks.empty());
		// Finished work stays in cumulative progress; only canceled unfinished work is removed.
		Require(queue.totalTasks == 3 && queue.estimate->PendingTasks() == 2);
		Require(queue.dispatchedTasksInFlight == 2 && queue.heavyTasksInFlight == 1);
		Require(queue.generation == standaloneGeneration);
		Require(queue.IsCurrentGeneration(lightingRunning) && !queue.IsCurrentGeneration(imageRunning));
		queue.Add(imageRunning);
		const auto replacement = *queue.availableTasks.find(imageRunning);
		Require(queue.IsCurrentGeneration(replacement));
		Require(replacement.GetGeneration() != imageRunning.GetGeneration());
		queue.ReleaseDispatchSlot(imageRunning);
		Require(queue.tasksInProgress.contains(lightingRunning) && queue.availableTasks.contains(replacement));
		Require(queue.dispatchedTasksInFlight == 1 && queue.heavyTasksInFlight == 1);
		queue.ReleaseDispatchSlot(lightingRunning);
		Require(queue.dispatchedTasksInFlight == 0 && queue.heavyTasksInFlight == 0);
		++queue.generation;
		Require(!queue.IsCurrentGeneration(lightingRunning) && !queue.IsCurrentGeneration(replacement));
		Require(queue.generation != standaloneGeneration);
		globals::shaderCache = nullptr;
	}

	void TestUntruncatedTypeEpoch()
	{
		SIE::CompilationSet queue;
		queue.typeEpochs[RE::BSShader::ImageSpace] = (uint64_t{ 1 } << 24) - 1;
		const auto previous = queue.LiveGeneration(RE::BSShader::ImageSpace);
		const auto other = queue.LiveGeneration(RE::BSShader::Lighting);
		{
			std::lock_guard lock(queue.compilationMutex);
			queue.ClearTypeLocked(RE::BSShader::ImageSpace);
		}
		Require(queue.LiveGeneration(RE::BSShader::ImageSpace) == previous + 1);
		Require(queue.LiveGeneration(RE::BSShader::Lighting) == other);
		Require(queue.totalTasks == 0 && queue.estimate->PendingTasks() == 0);
	}

	void TestCategoryVariantIdentity()
	{
		ShaderCache cache;
		globals::shaderCache = &cache;
		for (const auto type : { RE::BSShader::Lighting, RE::BSShader::Grass,
				 RE::BSShader::DistantTree, RE::BSShader::Sky, RE::BSShader::Effect }) {
			const auto flag = ShaderCache::GetCharacterCategoryFlag(type);
			Require(flag != 0 && (flag & (flag - 1)) == 0);
			RE::BSShader shader;
			shader.shaderType.value = type;
			const uint32_t baseline = 1u;
			ShaderCompilationTask plain(ShaderClass::Pixel, shader, baseline);
			ShaderCompilationTask categories(ShaderClass::Pixel, shader, baseline | flag);
			Require(plain.GetId() != categories.GetId());
			SIE::CompilationSet queue;
			queue.Add(plain);
			queue.Add(categories);
			queue.Add(plain);
			Require(queue.availableTasks.size() == 2);
		}
		Require(ShaderCache::GetCharacterCategoryFlag(RE::BSShader::ImageSpace) == 0);
		globals::shaderCache = nullptr;
	}

	void TestCategoryPrewarm()
	{
		for (unsigned mode = 0; mode < 32; ++mode) {
			Upscaling upscaling;
			upscaling.loaded = (mode & 1) != 0;
			upscaling.settings.neuralRenderingEnabled = (mode & 2) != 0;
			upscaling.settings.neuralCharacterRenderingEnabled = (mode & 4) != 0;
			upscaling.settings.neuralCharacterSceneStrengthsEnabled = (mode & 8) != 0;
			upscaling.settings.neuralCharacterVisualIsolationEnabled = (mode & 16) != 0;
			const bool expected = mode == 23 || mode == 27 || mode == 31;
			NeuralRendering::CharacterSettings priorSettings;
			priorSettings.enabled = !expected;
			std::ignore = upscaling.framePolicy.Resolve(upscaling.frame, priorSettings);
			Require(upscaling.NeedsCharacterCategoryShaders() == expected);
			Require(upscaling.policyResolutions == 0);
			Require(upscaling.GetCharacterNeuralRenderingSettings().enabled == !expected);
			Require(upscaling.IsCharacterNeuralRenderingRouteConfigured() ==
					(upscaling.loaded && upscaling.settings.neuralRenderingEnabled &&
						upscaling.settings.neuralCharacterVisualIsolationEnabled && !expected));
			for (const auto type : { RE::BSShader::Lighting, RE::BSShader::Grass,
					 RE::BSShader::DistantTree, RE::BSShader::Sky, RE::BSShader::Effect, RE::BSShader::ImageSpace }) {
				RE::BSShader shader;
				shader.shaderType.value = type;
				const auto flag = ShaderCache::GetCharacterCategoryFlag(type);
				for (const bool priorCategoryLayout : { false, true }) {
					ShaderCache cache;
					globals::shaderCache = &cache;
					constexpr uint32_t descriptor = 0x10001u;
					cache.PrewarmDeferredPixelShaders(shader, descriptor | (priorCategoryLayout ? flag : 0),
						upscaling.NeedsCharacterCategoryShaders());
					Require(cache.pixelRequests.size() == (expected && flag ? 2u : 1u));
					Require(cache.pixelRequests.front() == descriptor);
					if (expected && flag)
						Require(cache.pixelRequests.back() == (descriptor | flag));
					globals::shaderCache = nullptr;
				}
			}
		}
	}

	void TestCategoryPrewarmNormalization()
	{
		Upscaling upscaling;
		auto& settings = upscaling.settings;
		settings.neuralRenderingEnabled = true;
		settings.neuralCharacterSceneStrengthsEnabled = true;
		settings.neuralCharacterFacesEnabled = true;
		settings.neuralCharacterSkinEnabled = false;
		settings.neuralCharacterHairEnabled = false;
		settings.neuralCharacterArmorEnabled = false;
		settings.neuralCharacterWeaponsEnabled = false;
		for (const float strength : { 1.0f, 2.0f, std::numeric_limits<float>::quiet_NaN(),
				 std::numeric_limits<float>::infinity() }) {
			settings.neuralCharacterFaceStrength = strength;
			Require(!upscaling.NeedsCharacterCategoryShaders());
		}
		settings.neuralCharacterFaceStrength = 0.5f;
		Require(upscaling.NeedsCharacterCategoryShaders());
		settings.neuralCharacterFacesEnabled = false;
		Require(!upscaling.NeedsCharacterCategoryShaders());
		settings.neuralCharacterDebugView = UINT32_MAX;
		settings.neuralCharacterMaskTestMode = UINT32_MAX;
		Require(!upscaling.NeedsCharacterCategoryShaders());
		settings.neuralCharacterDebugView = static_cast<uint32_t>(NeuralRendering::CharacterDebugView::CharacterMask);
		settings.neuralCharacterMaskTestMode = 0;
		Require(upscaling.NeedsCharacterCategoryShaders() == NeuralRendering::kDevelopmentDiagnostics);
		Require(upscaling.policyResolutions == 0);
	}

	void TestGrassPrewarmAfterSettingsLoad()
	{
		for (bool background : { false, true }) {
			Upscaling upscaling;
			Require(!NeuralRendering::IsCharacterMaskActive(upscaling.GetCharacterNeuralRenderingSettings()));
			upscaling.settings.neuralRenderingEnabled = true;
			upscaling.settings.neuralCharacterRenderingEnabled = true;
			upscaling.settings.neuralCharacterVisualIsolationEnabled = true;
			RE::BSShader grass;
			grass.shaderType.value = RE::BSShader::Grass;
			ShaderCache cache;
			globals::shaderCache = &cache;
			cache.backgroundCompilation = background;
			const auto category = ShaderCache::GetCharacterCategoryFlag(RE::BSShader::Grass);
			for (const uint32_t descriptor : { 1u, 0x10001u }) {
				cache.PrewarmDeferredPixelShaders(grass, descriptor, upscaling.NeedsCharacterCategoryShaders(), true);
				if (!background) {
					Require(cache.compilationSet.availableTasks.contains({ ShaderClass::Pixel, grass, descriptor }));
					Require(cache.compilationSet.availableTasks.contains({ ShaderClass::Pixel, grass, descriptor | category }));
				}
			}
			Require(cache.compilationSet.totalTasks == (background ? 0u : 4u));
			Require(!NeuralRendering::IsCharacterMaskActive(upscaling.GetCharacterNeuralRenderingSettings()));
			Require(!upscaling.IsCharacterNeuralRenderingRouteConfigured());
			++upscaling.frame;
			Require(NeuralRendering::IsCharacterMaskActive(upscaling.GetCharacterNeuralRenderingSettings()));
			Require(upscaling.IsCharacterNeuralRenderingRouteConfigured());
			if (!background) {
				for (const uint32_t descriptor : { 1u, 0x10001u })
					cache.GetPixelShader(grass, descriptor | category, ShaderCache::PixelShaderLookup::Draw);
				Require(cache.compilationSet.totalTasks == 4);
			}
			globals::shaderCache = nullptr;
		}
	}

	void TestPBRBackgroundAdmission()
	{
		constexpr auto deferred = static_cast<uint32_t>(ShaderCache::LightingShaderFlags::Deferred);
		constexpr auto seams = static_cast<uint32_t>(ShaderCache::LightingShaderFlags::LandscapeSeams);
		constexpr auto land = static_cast<uint32_t>(ShaderCache::LightingShaderTechniques::MTLand) << 24;
		const auto category = ShaderCache::GetCharacterCategoryFlag(RE::BSShader::Lighting);
		for (const auto type : { RE::BSShader::Lighting, RE::BSShader::Utility }) {
			for (bool categories : { false, true }) {
				for (bool landscapeSeams : { false, true }) {
					ShaderCache cache;
					globals::shaderCache = &cache;
					globals::features::upscaling.settings.neuralRenderingEnabled = categories;
					globals::features::upscaling.settings.neuralCharacterRenderingEnabled = categories;
					globals::features::upscaling.settings.neuralCharacterVisualIsolationEnabled = categories;
					globals::features::terrainBlending.settings.LandscapeSeams = landscapeSeams;
					RE::BSShader shader;
					shader.shaderType.value = type;
					RE::BSShader::NativePixelShader nativeLand{ land | 1u };
					shader.pixelShaders = { &nativeLand };
					TruePBR pbr;
					pbr.GenerateShaderPermutations(&shader);
					auto& queue = cache.compilationSet;
					const auto generated = queue.availableTasks.size();
					Require(generated > 2 && queue.totalTasks == generated);
					const std::set<uint32_t> requested(cache.pixelRequests.begin(), cache.pixelRequests.end());
					Require(requested.size() == generated);
					bool sawForward = false, sawDeferred = false, sawCategory = false, sawSeams = false;
					for (const auto descriptor : requested) {
						const auto task = queue.availableTasks.find({ ShaderClass::Pixel, shader, descriptor });
						Require(task != queue.availableTasks.end() && task->IsPrecompile() && task->GetType() == type);
						sawForward |= !(descriptor & deferred);
						sawDeferred |= (descriptor & deferred) != 0;
						sawCategory |= (descriptor & category) != 0;
						sawSeams |= (descriptor & seams) != 0;
					}
					if (type == RE::BSShader::Lighting) {
						Require(sawForward && sawDeferred && sawCategory == categories && sawSeams == landscapeSeams);
						if (landscapeSeams) {
							Require(queue.availableTasks.contains({ ShaderClass::Pixel, shader, nativeLand.id | seams }));
							Require(queue.availableTasks.contains({ ShaderClass::Pixel, shader, nativeLand.id | seams | deferred }));
						}
					} else {
						Require(generated == 8);
					}
					const auto running = *queue.availableTasks.find({ ShaderClass::Pixel, shader, *requested.begin() });
					queue.tasksInProgress.insert(queue.availableTasks.extract(running));
					const auto demandedDescriptor = *std::next(requested.begin());
					const auto demanded = *queue.availableTasks.find({ ShaderClass::Pixel, shader, demandedDescriptor });
					cache.GetPixelShader(shader, demandedDescriptor, ShaderCache::PixelShaderLookup::Draw);
					Require(!queue.availableTasks.find(demanded)->IsPrecompile());
					Require(!cache.SetBackgroundCompilation(true));
					Require(queue.availableTasks.size() == 1 && queue.availableTasks.contains(demanded));
					Require(queue.tasksInProgress.size() == 1 && queue.tasksInProgress.contains(running));
					Require(queue.totalTasks == 2 && queue.estimate->PendingTasks() == 2);
					pbr.GenerateShaderPermutations(&shader);
					Require(queue.availableTasks.size() == 1 && queue.totalTasks == 2);
					queue.Add({ ShaderClass::Pixel, shader, 0xDEADBEEFu, true });
					Require(queue.availableTasks.size() == 1 && queue.totalTasks == 2);
					Require(cache.SetBackgroundCompilation(false));
					pbr.GenerateShaderPermutations(&shader);
					Require(queue.availableTasks.size() == generated - 1 && queue.totalTasks == generated);
					Require(!queue.availableTasks.find(demanded)->IsPrecompile());
					globals::shaderCache = nullptr;
				}
			}
		}
	}

	void TestPBRDetailPrewarming()
	{
		for (bool detail : { false, true }) {
			for (bool categories : { false, true }) {
				ShaderCache cache;
				globals::shaderCache = &cache;
				globals::features::detailMaps.precompile = detail;
				auto& upscaling = globals::features::upscaling;
				upscaling.settings.neuralRenderingEnabled = categories;
				upscaling.settings.neuralCharacterRenderingEnabled = categories;
				upscaling.settings.neuralCharacterVisualIsolationEnabled = categories;
				RE::BSShader shader;
				TruePBR pbr;
				pbr.GenerateShaderPermutations(&shader);
				const auto& queue = cache.compilationSet.availableTasks;
				const auto total = cache.compilationSet.totalTasks.load();
				pbr.GenerateShaderPermutations(&shader);
				Require(cache.compilationSet.totalTasks == total && queue.size() == total);
				const auto category = ShaderCache::GetCharacterCategoryFlag(RE::BSShader::Lighting);
				for (uint32_t descriptor : { 0x4009u, 0x4019u, 0x104009u, 0x104019u }) {
					Require(queue.contains({ ShaderClass::Pixel, shader, descriptor }) == detail);
					Require(queue.contains({ ShaderClass::Pixel, shader, descriptor & ~DetailMapsPolicy::ShaderFlag }));
					Require(queue.contains({ ShaderClass::Pixel, shader, descriptor | category }) ==
							(detail && categories && (descriptor & 0x10u)));
				}
				size_t detailTasks = 0;
				for (const auto& task : queue) {
					const auto descriptor = static_cast<uint32_t>(task.GetId());
					if (descriptor & DetailMapsPolicy::ShaderFlag) {
						++detailTasks;
						Require(detail && task.IsPrecompile());
						Require(DetailMapsPolicy::IsEligible(descriptor & ~DetailMapsPolicy::ShaderFlag, true));
					}
				}
				Require(detailTasks == (detail ? (categories ? 36u : 24u) : 0u));
				cache.SetBackgroundCompilation(true);
				pbr.GenerateShaderPermutations(&shader);
				Require(cache.compilationSet.availableTasks.empty());
			}
		}
		globals::features::detailMaps.precompile = false;
		globals::shaderCache = nullptr;
	}

	void TestBucketStartupCoverage()
	{
		for (const bool collisionLoaded : { false, true }) {
			globals::features::grassCollision.loaded = collisionLoaded;
			for (const bool background : { false, true }) {
				ShaderCache cache;
				globals::shaderCache = &cache;
				cache.backgroundCompilation.store(background);
				RE::BSShader shader;
				shader.shaderType.value = RE::BSShader::Grass;
				GrassOptimizations feature;
				feature.GenerateShaderPermutations(&shader);
				const std::set<uint32_t> pixels(cache.pixelRequests.begin(), cache.pixelRequests.end());
				const std::set<uint32_t> vertices(cache.vertexRequests.begin(), cache.vertexRequests.end());
				Require(pixels == (background ? std::set<uint32_t>{} : std::set<uint32_t>{ 0, 0x200, 8, 0x208, 0x10000, 0x10200, 0x10008, 0x10208 }));
				Require(vertices == (background ? std::set<uint32_t>{} : collisionLoaded ? std::set<uint32_t>{ 0, 8, 0x400, 0x408, 0x800, 0x808 } :
																						   std::set<uint32_t>{ 0x400, 0x408 }));
				const auto expected = background ? 0u : collisionLoaded ? 14u :
				                                                          10u;
				Require(cache.compilationSet.totalTasks == expected);
				for (const auto& task : cache.compilationSet.availableTasks)
					Require(task.IsPrecompile());
				shader.shaderType.value = RE::BSShader::Lighting;
				feature.GenerateShaderPermutations(&shader);
				Require(cache.compilationSet.totalTasks == expected);
				globals::shaderCache = nullptr;
			}
		}
		globals::features::grassCollision.loaded = true;
	}

	void TestLightingStartupMaterialParity()
	{
		RE::BSShader shader;
		shader.shaderType.value = RE::BSShader::Lighting;
		for (const bool loaded : { false, true }) {
			globals::features::truePBR.loaded = loaded;
			for (const auto native : { 0x6108013u, 0x6118013u, 0x10000003u, 0x5000007u }) {
				auto startup = native, vertex = native;
				globals::state->ModifyShaderLookup(shader, vertex, startup);
				auto draw = loaded ? BSLightingShader_GetPixelTechnique::thunk(native) : native;
				globals::state->ModifyShaderLookup(shader, vertex, draw);
				Require(startup == draw);
				Require((startup & 2u) == ((!loaded || (native & 4u)) ? 2u : 0u));
			}
		}
		globals::features::truePBR.loaded = true;
		const uint32_t extensions = 0xC0000000u | 0x40u | 0x20u | 0x10u | 8u;
		Require(ShaderCache::NormalizeLightingPixelMaterialDescriptor(extensions | 2u) == (extensions | 1u));
	}

	void TestSupplementalStartupCoverage()
	{
		for (const bool background : { false, true }) {
			ShaderCache cache;
			globals::shaderCache = &cache;
			cache.backgroundCompilation.store(background);
			globals::features::upscaling.settings.neuralRenderingEnabled = false;
			RE::BSShader shader;
			shader.shaderType.value = RE::BSShader::Lighting;
			cache.PrewarmRuntimeShaderVariants(shader);
			Require(std::set<uint32_t>(cache.pixelRequests.begin(), cache.pixelRequests.end()) ==
					(background ? std::set<uint32_t>{} : std::set<uint32_t>{ 0x158001, 0x158011 }));
			Require(cache.vertexRequests == (background ? std::vector<uint32_t>{} : std::vector<uint32_t>{ 0x48003 }));
			cache.vertexRequests.clear();
			shader.shaderType.value = RE::BSShader::Utility;
			cache.PrewarmRuntimeShaderVariants(shader);
			Require(std::set<uint32_t>(cache.vertexRequests.begin(), cache.vertexRequests.end()) ==
					(background ? std::set<uint32_t>{} : std::set<uint32_t>{ 0x4002083, 0xC086 }));
			Require(cache.compilationSet.totalTasks == (background ? 0u : 5u));
			for (const auto& task : cache.compilationSet.availableTasks)
				Require(task.IsPrecompile());
		}
		globals::shaderCache = nullptr;
	}

	void TestStageAndTypeIdentity()
	{
		ShaderCache cache;
		globals::state->developer = false;
		RE::BSShader lighting, imageSpace;
		imageSpace.shaderType.value = RE::BSShader::ImageSpace;
		cache.TrackActiveShader(ShaderClass::Vertex, lighting, 4);
		Require(cache.capturedShaders.empty() && cache.activeShaders.empty());
		cache.BeginActiveShaderCapture();
		cache.TrackActiveShader(ShaderClass::Vertex, lighting, 4);
		cache.TrackActiveShader(ShaderClass::Pixel, lighting, 4);
		cache.TrackActiveShader(ShaderClass::Compute, imageSpace, 4);
		cache.TrackActiveShader(ShaderClass::Pixel, imageSpace, 4);
		Require(cache.capturedShaders.size() == 4);
		unsigned releases = 0;
		cache.vertexShaders[RE::BSShader::Lighting][4] = std::make_unique<RuntimeShader>(releases);
		cache.pixelShaders[RE::BSShader::Lighting][4] = std::make_unique<RuntimeShader>(releases);
		cache.pixelShaders[RE::BSShader::ImageSpace][4] = std::make_unique<RuntimeShader>(releases);
		cache.computeShaders[RE::BSShader::ImageSpace][4] = std::make_unique<RuntimeShader>(releases);
		FinishWindow(cache, true);
		Require(releases == 4 && cache.compilationSet.forgotten.size() == 4);
		Require(cache.deletedPaths.size() == 3);
	}
}

int main()
{
	try {
		TestTrackingKeyInputs();
		TestTrackingKeyRetention();
		TestTrackingKeyIntegration();
		TestQueueWithSharedBytecode();
		TestEstimateCategories();
		TestAsyncQueueLifecycle();
		TestGameplayQueueDoesNotRestartEstimate();
		TestDemandPreservesQueuedWork();
		TestDemandDispatchAndInvalidation();
		TestStartupDispatchOrdering();
		TestCaptureAndClearVariants(false);
		TestCaptureAndClearVariants(true);
		TestProtectedVariants();
		TestStageAndTypeIdentity();
		TestScopedInvalidation();
		TestUntruncatedTypeEpoch();
		TestCategoryVariantIdentity();
		TestCategoryPrewarm();
		TestCategoryPrewarmNormalization();
		TestGrassPrewarmAfterSettingsLoad();
		TestPBRBackgroundAdmission();
		TestPBRDetailPrewarming();
		TestBucketStartupCoverage();
		TestLightingStartupMaterialParity();
		TestSupplementalStartupCoverage();
		std::cout << "Shader cache variant checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
