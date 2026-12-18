#pragma once

#include <BS_thread_pool.hpp>
#include <ankerl/unordered_dense.h>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <efsw/efsw.hpp>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <winrt/base.h>
#include <wrl/client.h>

#include "ShaderCompilationEstimate.h"
#include "ShaderCompilationSchedulingPolicy.h"
#include "Utils/CacheInvalidation.h"
#include "Utils/CacheRollbackState.h"
#include "Utils/ContentHash.h"
#include "Utils/RetiredShader.h"
#include "Utils/ShaderAllocation.h"
#include "Utils/ShaderContentReuse.h"
#include "Utils/ShaderTrackingKeyCache.h"
#include "Utils/SharedShaderBlob.h"
#include "Utils/WinApi.h"

using namespace std::chrono;

namespace Util
{
	struct StandaloneShaderRequest;
}

namespace Util::ShaderCachePack
{
	enum class InstallationIssue;
}

namespace ShaderConstants
{
	struct LightingPS
	{
		static const LightingPS& Get()
		{
			static LightingPS instance = REL::Module::IsVR() ? GetVR() : GetFlat();
			return instance;
		}

		static LightingPS GetFlat()
		{
			return LightingPS{};
		}

		static LightingPS GetVR()
		{
			return LightingPS{
				.AmbientColor = 24,
				.FogColor = 25,
				.ColourOutputClamp = 26,
				.EnvmapData = 27,
				.ParallaxOccData = 28,
				.TintColor = 29,
				.LODTexParams = 30,
				.SpecularColor = 31,
				.SparkleParams = 32,
				.MultiLayerParallaxData = 33,
				.LightingEffectParams = 34,
				.IBLParams = 35,
				.LandscapeTexture1to4IsSnow = 36,
				.LandscapeTexture5to6IsSnow = 37,
				.LandscapeTexture1to4IsSpecPower = 38,
				.LandscapeTexture5to6IsSpecPower = 39,
				.SnowRimLightParameters = 40,
				.CharacterLightParams = 41,
				.PBRFlags = 44,
				.PBRParams1 = 45,
				.LandscapeTexture2PBRParams = 46,
				.LandscapeTexture3PBRParams = 47,
				.LandscapeTexture4PBRParams = 48,
				.LandscapeTexture5PBRParams = 49,
				.LandscapeTexture6PBRParams = 50,
				.PBRParams2 = 51,
				.LandscapeTexture1GlintParameters = 52,
				.LandscapeTexture2GlintParameters = 53,
				.LandscapeTexture3GlintParameters = 54,
				.LandscapeTexture4GlintParameters = 55,
				.LandscapeTexture5GlintParameters = 56,
				.LandscapeTexture6GlintParameters = 57,
				.MaterialObjectRGBScale = 58,  // RGB multipliers for material objects

				.ShadowSampleParam = 18,
				.EndSplitDistances = 19,
				.StartSplitDistances = 20,
				.DephBiasParam = 21,
				.ShadowLightParam = 22,
				.ShadowMapProj = 23,
				.InvWorldMat = 42,
				.PreviousWorldMat = 43,
			};
		}

		const int32_t NumLightNumShadowLight = 0;
		const int32_t PointLightPosition = 1;
		const int32_t PointLightColor = 2;
		const int32_t DirLightDirection = 3;
		const int32_t DirLightColor = 4;
		const int32_t DirectionalAmbient = 5;
		const int32_t AmbientSpecularTintAndFresnelPower = 6;
		const int32_t MaterialData = 7;
		const int32_t EmitColor = 8;
		const int32_t AlphaTestRef = 9;
		const int32_t ShadowLightMaskSelect = 10;
		const int32_t VPOSOffset = 11;
		const int32_t ProjectedUVParams = 12;
		const int32_t ProjectedUVParams2 = 13;
		const int32_t ProjectedUVParams3 = 14;
		const int32_t SplitDistance = 15;
		const int32_t SSRParams = 16;
		const int32_t WorldMapOverlayParametersPS = 17;
		const int32_t AmbientColor = 18;
		const int32_t FogColor = 19;
		const int32_t ColourOutputClamp = 20;
		const int32_t EnvmapData = 21;
		const int32_t ParallaxOccData = 22;
		const int32_t TintColor = 23;
		const int32_t LODTexParams = 24;
		const int32_t SpecularColor = 25;
		const int32_t SparkleParams = 26;
		const int32_t MultiLayerParallaxData = 27;
		const int32_t LightingEffectParams = 28;
		const int32_t IBLParams = 29;
		const int32_t LandscapeTexture1to4IsSnow = 30;
		const int32_t LandscapeTexture5to6IsSnow = 31;
		const int32_t LandscapeTexture1to4IsSpecPower = 32;
		const int32_t LandscapeTexture5to6IsSpecPower = 33;
		const int32_t SnowRimLightParameters = 34;
		const int32_t CharacterLightParams = 35;
		const int32_t PBRFlags = 36;
		const int32_t PBRParams1 = 37;
		const int32_t LandscapeTexture2PBRParams = 38;
		const int32_t LandscapeTexture3PBRParams = 39;
		const int32_t LandscapeTexture4PBRParams = 40;
		const int32_t LandscapeTexture5PBRParams = 41;
		const int32_t LandscapeTexture6PBRParams = 42;
		const int32_t PBRParams2 = 43;
		const int32_t LandscapeTexture1GlintParameters = 44;
		const int32_t LandscapeTexture2GlintParameters = 45;
		const int32_t LandscapeTexture3GlintParameters = 46;
		const int32_t LandscapeTexture4GlintParameters = 47;
		const int32_t LandscapeTexture5GlintParameters = 48;
		const int32_t LandscapeTexture6GlintParameters = 49;
		const int32_t MaterialObjectRGBScale = 50;  // RGB multipliers for material objects

		const int32_t ShadowSampleParam = -1;
		const int32_t EndSplitDistances = -1;
		const int32_t StartSplitDistances = -1;
		const int32_t DephBiasParam = -1;
		const int32_t ShadowLightParam = -1;
		const int32_t ShadowMapProj = -1;
		const int32_t InvWorldMat = -1;
		const int32_t PreviousWorldMat = -1;
	};

	/** Reflection indices for grass material constants; geometry indices stay native. */
	struct GrassPS
	{
		static const GrassPS& Get()
		{
			static const GrassPS instance;
			return instance;
		}
		const int32_t PBRFlags = 15;
		const int32_t PBRParams1 = 16;
		const int32_t PBRParams2 = 17;
		const int32_t PBRParams3 = 18;
		const int32_t PBRParams4 = 19;
		const int32_t PBRParams5 = 20;
	};

	struct EffectPS
	{
		static const EffectPS& Get()
		{
			static EffectPS instance = REL::Module::IsVR() ? GetVR() : GetFlat();
			return instance;
		}

		static EffectPS GetFlat()
		{
			return EffectPS{};
		}

		static EffectPS GetVR()
		{
			return EffectPS{};
		}

		const int32_t PropertyColor = 0;
		const int32_t AlphaTestRef = 1;
		const int32_t MembraneRimColor = 2;
		const int32_t MembraneVars = 3;
		const int32_t PLightPositionX = 4;
		const int32_t PLightPositionY = 5;
		const int32_t PLightPositionZ = 6;
		const int32_t PLightingRadiusInverseSquared = 7;
		const int32_t PLightColorR = 8;
		const int32_t PLightColorG = 9;
		const int32_t PLightColorB = 10;
		const int32_t DLightColor = 11;
		const int32_t VPOSOffset = 12;
		const int32_t CameraData = 13;
		const int32_t FilteringParam = 14;
		const int32_t BaseColor = 15;
		const int32_t BaseColorScale = 16;
		const int32_t LightingInfluence = 17;
		const int32_t ExtendedFlags = 18;
	};
}

namespace CSX::ProfilerRecording::AsyncShaderDetail
{
	class Job;
}

namespace SIE
{
	enum class ShaderClass
	{
		Vertex,
		Pixel,
		Compute,
		Total,
	};

	class ShaderCompilationTask
	{
	public:
		enum Status
		{
			Pending,
			Failed,
			Completed
		};
		ShaderCompilationTask(ShaderClass shaderClass, const RE::BSShader& shader,
			uint32_t descriptor, bool a_precompile = false);
		bool Perform() const;
		/** Optional recording ownership; excluded from scheduling identity. */
		mutable std::shared_ptr<CSX::ProfilerRecording::AsyncShaderDetail::Job> diagnosticJob;

		size_t GetId() const;
		static size_t MakeId(ShaderClass shaderClass, RE::BSShader::Type shaderType, uint32_t descriptor);
		std::string GetString() const;
		/** @brief Returns the HLSL source path compiled by this task. */
		std::wstring GetSourcePath() const;

		/// LPT scheduling score: higher = more expensive = should be dispatched first.
		/// Based on shader type, class, descriptor complexity, and known heavy defines.
		/// Computed once at construction and cached.
		int GetPriority() const { return cachedPriority; }
		/** Estimated cost category, independent of scheduling priority. */
		ShaderCompilationEstimate::Category GetEstimateCategory() const;
		void SetEnqueuedQpc(int64_t qpc) { enqueuedQpc = qpc; }
		int64_t GetEnqueuedQpc() const { return enqueuedQpc; }
		/** @brief Records the compilation batch that owns this task. */
		void SetGeneration(uint64_t a_generation) { generation = a_generation; }
		/** @brief Returns the compilation batch that owns this task. */
		uint64_t GetGeneration() const { return generation; }
		/** @brief Returns the shader category whose invalidation owns this task. */
		RE::BSShader::Type GetType() const { return shader.shaderType.get(); }
		/** @brief True for speculative startup work that rendering has not requested. */
		bool IsPrecompile() const { return precompile; }
		/** @brief Retains queued startup work when a draw or explicit compile requests it. */
		void RequireForRendering() { precompile = false; }

		bool operator==(const ShaderCompilationTask& other) const;

	protected:
		ShaderClass shaderClass;
		const RE::BSShader& shader;
		uint32_t descriptor;

	private:
		static int ComputePriority(ShaderClass shaderClass, const RE::BSShader& shader, uint32_t descriptor);
		int cachedPriority;
		int64_t enqueuedQpc = 0;
		uint64_t generation = 0;
		bool precompile = false;
	};
}

template <>
struct std::hash<SIE::ShaderCompilationTask>
{
	std::size_t operator()(const SIE::ShaderCompilationTask& task) const noexcept
	{
		return task.GetId();
	}
};

struct TaskPriorityLess
{
	bool operator()(const SIE::ShaderCompilationTask& a, const SIE::ShaderCompilationTask& b) const
	{
		if (a.GetPriority() != b.GetPriority()) {
			return a.GetPriority() < b.GetPriority();
		}
		return a.GetId() < b.GetId();
	}
};

namespace SIE
{
	/// Threshold above which a shader task is considered "heavy" and benefits
	/// from P-core placement on hybrid CPUs. Used for thread-priority hints,
	/// telemetry, and developer-facing diagnostics.
	constexpr int kHeavyPriorityThreshold = 500;

	class CompilationSet
	{
		friend class ShaderCache;

	public:
		LARGE_INTEGER lastReset;
		std::atomic<int64_t> lastResetQpc{ 0 };
		LARGE_INTEGER lastCalculation;
		std::atomic<int64_t> completionTime;  // When compilation completed (QuadPart equivalent)
		LARGE_INTEGER frequency;
		LARGE_INTEGER totalTime = { 0 };

		CompilationSet()
		{
			QueryPerformanceFrequency(&frequency);
			QueryPerformanceCounter(&lastReset);
			lastResetQpc.store(lastReset.QuadPart, std::memory_order_relaxed);
			QueryPerformanceCounter(&lastCalculation);
			completionTime.store(0, std::memory_order_relaxed);
		}

		std::optional<ShaderCompilationTask> WaitTake(std::stop_token stoken);
		void Add(const ShaderCompilationTask& task);
		/** @brief Drops unstarted speculative tasks while compilationMutex is held. */
		void DropPrecompilesLocked();
		void Complete(const ShaderCompilationTask& task, double a_elapsedMs,
			bool a_sourceCompiled, std::string_view a_estimateContext);
		/** Loads bounded, optional startup timing priors before workers start. */
		void LoadEstimateHistory();
		/** Selects compatible timing priors for a current task without changing its scheduling. */
		std::string PrepareEstimate(const ShaderCompilationTask& a_task, std::string_view a_context);
		/** Marks actual source work so cache-hit rates cannot discount a running compile. */
		void MarkEstimateSourceCompile(const ShaderCompilationTask& a_task);
		/** @brief Frees a dispatch slot and wakes WaitTake(). Call for every
		 *  dispatched task, including stale-generation and stopped tasks. */
		void ReleaseDispatchSlot(const ShaderCompilationTask& a_task);
		/** @brief Counts a cache hit if it belongs to the active generation. */
		void IncCacheHit(RE::BSShader::Type a_type, std::optional<uint64_t> a_taskGeneration);
		/** @brief Counts a source compile if it belongs to the active generation. */
		void IncSourceCompile(RE::BSShader::Type a_type, std::optional<uint64_t> a_taskGeneration);
		/** @brief Counts shared bytecode reuse only for the active generation. */
		void IncContentDedupe(RE::BSShader::Type a_type, std::optional<uint64_t> a_taskGeneration);
		/** @brief Records verified disk content reuse for the active generation. */
		void IncContentReuse(bool a_previous, RE::BSShader::Type a_type, std::optional<uint64_t> a_taskGeneration);
		/** @brief Records source work for current-generation batch lifecycle reporting. */
		void MarkPhaseStarted(RE::BSShader::Type a_type, std::optional<uint64_t> a_taskGeneration);
		/** @brief Combines global and category invalidation without truncating either epoch. */
		uint64_t LiveGeneration(RE::BSShader::Type a_type) const
		{
			const auto global = generation.load(std::memory_order_acquire);
			const auto index = static_cast<size_t>(a_type);
			return global + (index < typeEpochs.size() ? typeEpochs[index].load(std::memory_order_acquire) : 0);
		}
		/** @brief Accepts an untracked request or a task still current for its category. */
		bool IsCurrentGeneration(RE::BSShader::Type a_type, std::optional<uint64_t> a_taskGeneration) const
		{
			return !a_taskGeneration || *a_taskGeneration == LiveGeneration(a_type);
		}
		/** @brief Returns whether a task still belongs to the active compilation batch. */
		bool IsCurrentGeneration(const ShaderCompilationTask& task) const
		{
			return IsCurrentGeneration(task.GetType(), task.GetGeneration());
		}
		void Clear();
		/** @brief Invalidates active tasks before cache maps begin clearing. */
		void BumpGeneration();
		bool IsInProgress(size_t a_taskId);
		void Forget(const std::unordered_set<size_t>& a_taskIds);
		static std::string GetHumanTime(double a_totalMs);
		/** Thread-safe startup estimate; gameplay reports only basic progress and elapsed time. */
		ShaderCompilationEstimate::Snapshot GetEstimate();
		std::string GetStatsString(bool a_timeOnly = false, bool a_elapsedOnly = false);
		std::atomic<uint64_t> completedTasks = 0;
		std::atomic<uint64_t> totalTasks = 0;
		std::atomic<uint64_t> failedTasks = 0;
		std::atomic<uint32_t> dispatchedTasksInFlight = 0;  // tasks admitted by WaitTake's throttle
		std::atomic<uint64_t> cacheHitTasks = 0;            // number of compiles of a previously seen shader combo
		std::atomic<uint64_t> diskHitTasks = 0;             // tasks resolved from disk cache rather than compiled
		std::atomic<uint64_t> sourceCompileTasks = 0;       // actual compiler invocations after cache lookup
		std::atomic<uint64_t> contentDedupeTasks = 0;       // tasks reusing identical preprocessed bytecode
		std::atomic<uint64_t> activeReuseTasks = 0;         // content hits in installed packs or active loose cache
		std::atomic<uint64_t> previousReuseTasks = 0;       // content hits in the complete loose rollback cache
		std::atomic<bool> compilationPhaseStarted = false;  // set when first actual compilation begins
		std::atomic<uint64_t> slowTasks = 0;                // shaders taking >= 2s
		std::atomic<uint64_t> verySlowTasks = 0;            // shaders taking >= 8s
		std::atomic<uint32_t> heavyTasksInFlight = 0;       // number of dispatched heavy (>= kHeavyPriorityThreshold) tasks still running
		std::atomic<uint64_t> generation = 0;               // incremented by Clear() to invalidate detached workers
		mutable std::mutex compilationMutex;

		/// Per-task timing record stored for post-mortem analysis and developer UI.
		struct SlowTaskRecord
		{
			std::string key;  // ShaderCompilationTask::GetString() — "fxpFile:Class:defines"
			double elapsedMs = 0.0;
			double queueWaitMs = 0.0;
			int priority = 0;               // estimated compile weight (see ComputePriority)
			int defineCount = 0;            // popcount of descriptor — active define permutations
			uintmax_t sourceSizeBytes = 0;  // HLSL source file size at compile time
			uint32_t threadId = 0;          // worker thread id at compile time
			int64_t startQpc = 0;           // QueryPerformanceCounter ticks at compile start
		};

		/// On-demand parallelism metrics derived from task timings.
		struct ParallelismStats
		{
			double workMs = 0.0;                  // W = sum of all task times
			double spanMs = 0.0;                  // S ~= longest single task
			double makespanMs = 0.0;              // T_p = wall-clock compile duration
			double avgParallelism = 0.0;          // W / S
			double infiniteCoreEfficiency = 0.0;  // S / T_p
			double infiniteCoreGapPercent = 0.0;  // 100 * (1 - S / T_p)
			double avgQueueWaitMs = 0.0;          // average enqueue -> dispatch delay
			double maxQueueWaitMs = 0.0;          // worst enqueue -> dispatch delay
			size_t sampleCount = 0;
		};

		/// All per-task timing records for this build (appended from multiple threads).
		/// Protected by slowTasksMutex.
		std::vector<SlowTaskRecord> slowTaskRecords;
		mutable std::mutex slowTasksMutex;

		/// Returns a copy of the N records with the highest elapsedMs, sorted descending.
		std::vector<SlowTaskRecord> GetTopSlowTasks(size_t n = 3) const;
		/** @brief Returns every task record collected for the current build. */
		std::vector<SlowTaskRecord> GetAllTaskRecords() const;
		/** @brief Returns the QPC tick used as the current build generation marker. */
		int64_t GetLastResetQpc() const { return lastResetQpc.load(std::memory_order_relaxed); }
		/** @brief Returns QPC ticks per second for task timestamp conversion. */
		int64_t GetQpcFrequency() const { return frequency.QuadPart; }

		/// Computes parallelism metrics on demand from collected task timings.
		std::optional<ParallelismStats> GetParallelismStats() const;

	private:
		/** Flushes pending timing updates and releases the startup model before gameplay. */
		void FinishStartupEstimate();
		/** Checkpoints changed priors outside the queue lock; finalization waits for any active writer. */
		void SaveEstimateHistory(bool a_finish = false);
		/** Checks the checkpoint deadline while compilationMutex is already held. */
		bool IsEstimateHistorySaveDue(int64_t a_nowQpc) const;
		std::unique_ptr<ShaderCompilationEstimate::Estimator> estimate = std::make_unique<ShaderCompilationEstimate::Estimator>();
		std::string estimateContext;
		std::string savedEstimateContext;
		std::vector<ShaderCompilationEstimate::HistoryEntry> savedEstimateHistory;
		bool estimateHistoryDirty = false;
		std::filesystem::path estimateHistoryPath;
		std::mutex estimateHistoryMutex;
		int64_t estimateHistoryNextSaveQpc = 0;
		int64_t estimateBatchStartQpc = 0;
		int64_t estimateBatchEndQpc = 0;
		/** @brief Invalidates one category and removes its tasks; caller holds compilationMutex and cache map locks. */
		void ClearTypeLocked(RE::BSShader::Type a_type);
		/** @brief Finalizes progress after completion or cancellation removes the last pending task. */
		void NotifyIfComplete();
		std::array<std::atomic<uint64_t>, RE::BSShader::Type::Total> typeEpochs{};
		/// Tasks awaiting dispatch, ordered by cached priority and task id.
		std::set<ShaderCompilationTask, TaskPriorityLess> availableTasks;
		/// Rendering requests admitted in background mode take precedence over retained work.
		std::set<ShaderCompilationTask, TaskPriorityLess> demandedTasks;
		std::set<ShaderCompilationTask, TaskPriorityLess> tasksInProgress;
		std::set<ShaderCompilationTask, TaskPriorityLess> processedTasks;  // completed or failed
		std::condition_variable_any conditionVariable;
	};

	struct ShaderCacheResult
	{
		winrt::com_ptr<Util::SharedShaderBlob> blob;
		ShaderCompilationTask::Status status;
		system_clock::time_point compileTime = system_clock::now();
		bool loadedFromDisk = false;  ///< true when the shader blob was read from the disk cache rather than compiled
		/** Generation that owns a Pending entry. Completed entries remain valid until cleared. */
		uint64_t generation = 0;
	};

	class UpdateListener;

	class ShaderCache
	{
		friend class CompilationSet;

	public:
		/** Read-only global compiler provenance; no shader-specific completeness claim. */
		struct CompileContextSnapshot
		{
			bool developerMode = false;
			bool virtualReality = false;
			bool partialPrecision = false;
			bool avoidFlowControl = false;
			std::string shaderDefinesCanonical;
			std::string shaderDefinesSuffix;
			std::string globalCompileStateDigest;
			std::string shaderCacheAbiId;
			std::string shaderCompilerIdentity;
		};

		static ShaderCache& Instance()
		{
			static ShaderCache instance;
			return instance;
		}

		inline static bool IsSupportedShader(const RE::BSShader::Type type)
		{
			if (!REL::Module::IsVR())
				return type == RE::BSShader::Type::Lighting ||
				       type == RE::BSShader::Type::BloodSplatter ||
				       type == RE::BSShader::Type::DistantTree ||
				       type == RE::BSShader::Type::Sky ||
				       type == RE::BSShader::Type::Grass ||
				       type == RE::BSShader::Type::Particle ||
				       type == RE::BSShader::Type::Water ||
				       type == RE::BSShader::Type::Effect ||
				       type == RE::BSShader::Type::Utility ||
				       type == RE::BSShader::Type::ImageSpace;
			return type == RE::BSShader::Type::Lighting ||
			       type == RE::BSShader::Type::BloodSplatter ||
			       type == RE::BSShader::Type::DistantTree ||
			       type == RE::BSShader::Type::Sky ||
			       type == RE::BSShader::Type::Grass ||
			       type == RE::BSShader::Type::Particle ||
			       type == RE::BSShader::Type::Water ||
			       type == RE::BSShader::Type::Effect ||
			       type == RE::BSShader::Type::Utility ||
			       type == RE::BSShader::Type::ImageSpace;
		}

		/** @brief Whether the cache replaces this shader's concrete technique. */
		static bool IsSupportedShader(const RE::BSShader& shader);

		inline static bool IsShaderSourceAvailable(const RE::BSShader& shader);

		bool IsCompiling();
		/** Observes the same estimate used by the compilation UI; never dispatches work. */
		ShaderCompilationEstimate::Snapshot GetCompilationEstimate() { return compilationSet.GetEstimate(); }
		/** Stops ETA collection at DataLoaded, even if startup compilation continues in the background. */
		void FinishStartupCompilationEstimate() { compilationSet.FinishStartupEstimate(); }
		void TryCompleteStartupCompilationPhase();
		bool IsEnabled() const;
		bool IsEnableRequested() const;
		/** Restores the persisted startup state without scheduling runtime transitions. */
		void RestoreEnabledSetting(bool value);
		void SetEnabled(bool value);
		/** @brief Commit deferred disable under render-scale request authority. */
		void ServicePendingDisable();
		bool IsAsync() const;
		void SetAsync(bool value);
		bool IsDump() const;
		void SetDump(bool value);
		void StopCompilation();

		bool IsDiskCache() const;
		/** Capture current global compile inputs without compiling or changing cache policy. */
		CompileContextSnapshot GetCompileContextSnapshot() const;
		void SetDiskCache(bool value);
		/** Reuses verified standalone bytecode, retrying source when device creation rejects a hit.
		 * Callbacks run synchronously; the snapshot callback must compile the supplied expanded text.
		 * Only accepted bytecode with stable source inputs is persisted. */
		bool CompileStandaloneShaderCached(
			const Util::StandaloneShaderRequest& a_request,
			const std::function<winrt::com_ptr<ID3DBlob>()>& a_compile,
			const std::function<bool(ID3DBlob*)>& a_createShader,
			const std::function<winrt::com_ptr<ID3DBlob>(const std::string&)>& a_compileSnapshot = {});
		void PersistCompiledShaderBlob(
			Util::SharedShaderBlob* a_shaderBlob,
			bool a_developerMode,
			const std::wstring& a_diskPath,
			const std::filesystem::path& a_shaderPath,
			const Util::ContentHash::Hash128& a_compileStateDigest,
			const Util::ContentHash::Hash128& a_packCompileStateDigest,
			const Util::ContentHash::Hash128& a_sourceDigest,
			uint64_t a_diskCacheGeneration,
			bool a_flushManifest = false,
			std::optional<Util::ShaderContentReuse::Identity> a_contentIdentity = std::nullopt);
		void SetSaveLoadDiskPersistenceBlocked(bool a_blocked);
		void DeleteDiskCache();
		void ValidateDiskCache();
		void CommitFeatureSetChange();
		bool RestorePreviousDiskCache();
		void WriteDiskCacheInfo();

		using CacheMismatch = Util::CacheInvalidation::CacheMismatch;

		using RollbackFlags = Util::CacheRollbackState::Flags;
		using RollbackState = Util::CacheRollbackState::Snapshot;

		/** @brief Read coherent rollback flags without locking or copying mismatch lists. */
		RollbackFlags GetRollbackFlags() const { return rollbackState.GetFlags(); }
		/** @brief Copy rollback flags and owned mismatch details from one publication. */
		RollbackState GetRollbackState() const { return rollbackState.GetSnapshot(); }
		/** @brief Read the boot admission issue without initiating I/O; NotChecked until admission completes. */
		Util::ShaderCachePack::InstallationIssue GetDiskCacheInstallationIssue() const;
		bool HasFeatureSetChanges() const { return GetRollbackFlags().featureSetChanged; }
		bool HasFeatureSetRevertPending() const { return GetRollbackFlags().featureSetRevertPending; }
		bool HasFeatureSetCacheBackup() const { return GetRollbackFlags().featureSetCacheBackedUp; }
		bool HasSelectivelySeededFeatureSetCache() const { return GetRollbackFlags().featureSetCacheSelectivelySeeded; }
		bool HasPreviousDiskCache() const { return GetRollbackFlags().previousDiskCacheAvailable; }
		bool IsDiskCacheHeld() const { return GetRollbackFlags().diskCacheHeld; }
		bool IsDiskCacheActive() const
		{
			return isDiskCache.load(std::memory_order_acquire) && GetRollbackFlags().AllowsDiskCache();
		}
		void AcceptCacheRebuild();

		bool IsSkipUnchangedShaders() const;
		void SetSkipUnchangedShaders(bool value);
		bool UseFileWatcher() const;
		void SetFileWatcher(bool value);

		void StartFileWatcher();
		void StopFileWatcher();

		/**
		 * @brief Updates the shader modification time for the given shader type.
		 *
		 * This function checks if the shader's file modification time has changed or
		 * forces an update based on the a_forceUpdate flag. If the file does not exist,
		 * or the shader type is invalid, the update is skipped.
		 *
		 * @param a_type The shader type as a string (case insensitive).
		 * @param a_forceUpdate If true, forces an update regardless of the actual file modification time.
		 * @return true if the shader modification time was updated, false otherwise.
		 */
		bool UpdateShaderModifiedTime(const std::string& a_type, boolean a_forceUpdate = false);
		/**
		 * @brief Checks if the shader has been modified since the given time.
		 *
		 * This function compares the shader's last modification time against the provided
		 * time point to determine if it has been updated.
		 *
		 * @param a_type The shader type as a string (case insensitive).
		 * @param a_current The time point to compare against.
		 * @return true if the shader has been modified after the given time point, false otherwise.
		 */
		bool ShaderModifiedSince(const std::string& a_type, system_clock::time_point a_current);

		/** Full clears invalidate standalone programs; feature-only rebuilds may preserve exact inputs. */
		enum class ClearReason
		{
			Explicit,
			FeatureChange
		};
		void Clear(ClearReason a_reason = ClearReason::Explicit);
		void Clear(RE::BSShader::Type a_type);
		/** @brief Requests a full cache clear on the render thread. */
		void RequestClear();
		/** @brief Drains a pending full-clear request on the render thread. */
		void ProcessPendingClear();
		/**
   		* @brief Clears and marks shaders for recompilation based on the given path.
 		*
 		* This function looks up the provided `a_path` in the `hlslToShaderMap`.
		* If the path exists in the map, it iterates through all the shader entries associated
		* with that path, clears the shaders, and marks them for recompilation by updating their
		* modified times, and logs the operation.
		*
		* @param a_path The file path associated with the shaders to be marked for recompilation.
		*
		* @returns bool whether a shader was found in the `hlslToShaderMap`
		*
		* @note The function assumes that `a_path` corresponds to shaders stored in `hlslToShaderMap`.
		* If the path is not found in the map, the function does nothing. Also, only files compiled
		* during session will be identified. Disk cached shaders will not be cleared and a further
		* cache clear may be necessary.
		*
		* @threadsafe The function locks the internal map (`mapMutex`) to ensure thread safety when
		* accessing or modifying shared shader map data.
		*/
		bool Clear(const std::string& a_path);

		/** @brief Publishes a result unless its task is stale or an eviction consumes it.
		 *  @return True when a_blob remains usable by the caller. */
		bool AddCompletedShader(
			const std::string& key,
			ShaderClass shaderClass,
			const RE::BSShader& shader,
			uint32_t descriptor,
			const winrt::com_ptr<Util::SharedShaderBlob>& a_blob,
			const std::wstring& a_diskPath,
			const Util::ContentHash::Hash128& a_compileStateDigest,
			const Util::ContentHash::Hash128& a_packCompileStateDigest,
			bool a_developerMode,
			bool fromDisk = false,
			std::optional<uint64_t> a_taskGeneration = std::nullopt,
			std::optional<Util::ContentHash::Hash128> a_sourceDigest = std::nullopt,
			std::optional<Util::ShaderContentReuse::Identity> a_contentIdentity = std::nullopt);

		enum class ClaimResult
		{
			CacheHit,  // Already compiled; use the returned blob
			Failed,    // Retry only after the entry is invalidated
			Claimed,   // Claimed as Pending; caller must compile and call AddCompletedShader
			RejectedStale
		};
		std::pair<ClaimResult, winrt::com_ptr<Util::SharedShaderBlob>> ClaimCompilation(
			const std::string& key,
			RE::BSShader::Type a_type,
			std::optional<uint64_t> a_taskGeneration = std::nullopt);
		void ResolvePendingFailure(
			const std::string& key,
			RE::BSShader::Type a_type,
			std::optional<uint64_t> a_taskGeneration = std::nullopt);

		winrt::com_ptr<Util::SharedShaderBlob> GetCompletedShader(const std::string& a_key);
		winrt::com_ptr<Util::SharedShaderBlob> GetCompletedShader(const SIE::ShaderCompilationTask& a_task);
		winrt::com_ptr<Util::SharedShaderBlob> GetCompletedShader(ShaderClass shaderClass, const RE::BSShader& shader, uint32_t descriptor);
		bool IsShaderLoadedFromDisk(const std::string& a_key);
		ShaderCompilationTask::Status GetShaderStatus(const std::string& a_key);
		std::string GetShaderStatsString(bool a_timeOnly = false, bool a_elapsedOnly = false);

		/** @brief Warms AO-only shaders and, when requested, their deferred category variants. */
		void PrewarmDeferredPixelShaders(const RE::BSShader& shader, uint32_t descriptor, bool categories, bool a_precompile = false);
		/** @brief Warm material and utility combinations synthesized outside native shader tables. */
		void PrewarmRuntimeShaderVariants(const RE::BSShader& shader);

		enum class VertexShaderLookup
		{
			Compile,
			Precompile,
			Draw
		};

		/** @brief Precompile lookups skip background mode; Reverse Z draws require a compatible stage. */
		RE::BSGraphics::VertexShader* GetVertexShader(const RE::BSShader& shader, uint32_t descriptor,
			VertexShaderLookup a_lookup = VertexShaderLookup::Draw);
		/** Return an existing vertex shader by exact descriptor without compiling or scheduling work. */
		RE::BSGraphics::VertexShader* GetVertexShaderIfCached(const RE::BSShader& shader, uint32_t descriptor);
		/** @brief Retain a requested graphics shader under the cache lock, safe against concurrent eviction. */
		winrt::com_ptr<ID3D11VertexShader> RetainVertexShader(const RE::BSShader& shader, uint32_t descriptor);
#ifdef DEVBENCH_BRIDGE_ENABLED
		/** @brief Copy bytecode for an exact retained vertex shader under the cache lock, without compiling. */
		bool CopyDiagnosticVertexBytecode(RE::BSShader::Type type, ID3D11VertexShader* shader, std::vector<uint8_t>& bytes, uint32_t& descriptor);
#endif
		/** @brief Retain the exact requested pixel variant without deferred category fallback. */
		winrt::com_ptr<ID3D11PixelShader> RetainPixelShader(const RE::BSShader& shader, uint32_t descriptor);
		/** @brief Changes when cached graphics resources are removed or replaced, including targeted clears. */
		uint64_t GetGraphicsShaderRevision() const noexcept { return graphicsShaderRevision.load(std::memory_order_acquire); }
		/** Reserved pixel descriptor bit for the authored category output layout. */
		static constexpr uint32_t GetCharacterCategoryFlag(RE::BSShader::Type type)
		{
			switch (type) {
			case RE::BSShader::Type::Lighting:
				return 1u << 5;
			case RE::BSShader::Type::Grass:
			case RE::BSShader::Type::DistantTree:
			case RE::BSShader::Type::Sky:
			case RE::BSShader::Type::Effect:
				return 1u << 9;
			default:
				return 0;
			}
		}

		/** Cached lookups never schedule compilation; draw lookups permit compatible deferred fallback. */
		enum class PixelShaderLookup
		{
			Compile,
			Precompile,
			Draw,
			Cached
		};

		/** Draw lookups may use the other deferred category layout while the exact variant compiles. */
		RE::BSGraphics::PixelShader* GetPixelShader(const RE::BSShader& shader,
			uint32_t descriptor, PixelShaderLookup a_lookup = PixelShaderLookup::Compile);
		enum class ComputeShaderLookup
		{
			Draw,
			Precompile
		};
		/** @brief Prewarm compute work asynchronously; Reverse Z draws still require a compatible stage. */
		RE::BSGraphics::ComputeShader* GetComputeShader(const RE::BSShader& shader,
			uint32_t descriptor, ComputeShaderLookup a_lookup = ComputeShaderLookup::Draw);

		RE::BSGraphics::VertexShader* MakeAndAddVertexShader(const RE::BSShader& shader,
			uint32_t descriptor, std::optional<uint64_t> a_taskGeneration = std::nullopt);
		RE::BSGraphics::PixelShader* MakeAndAddPixelShader(const RE::BSShader& shader,
			uint32_t descriptor, std::optional<uint64_t> a_taskGeneration = std::nullopt);
		RE::BSGraphics::ComputeShader* MakeAndAddComputeShader(const RE::BSShader& shader,
			uint32_t descriptor, std::optional<uint64_t> a_taskGeneration = std::nullopt);

		static std::string GetDefinesString(const RE::BSShader& shader, uint32_t descriptor);
		/** @brief Copy the descriptor macros for another stage sharing the engine shader contract. */
		static std::vector<std::pair<std::string, std::string>> GetDescriptorDefines(const RE::BSShader& shader, uint32_t descriptor);

		uint64_t GetCachedHitTasks();
		uint64_t GetCompletedTasks();
		uint64_t GetFailedTasks();
		/**
		 * @brief Count currently failed shader entries in the shader map.
		 *
		 * This inspects the `shaderMap` under lock and returns the number of
		 * entries whose status is `ShaderCompilationTask::Status::Failed`.
		 */
		uint64_t GetCurrentFailedCount();
		/** @brief Diagnostic details retained for a failed source compilation. */
		struct CompileFailure
		{
			std::string key;
			std::string path;
			std::string error;
			uint64_t epoch = 0;
			uint32_t frame = 0;
		};
		/** @brief Adds a failure to the bounded, thread-safe diagnostic history. */
		void RecordCompileFailure(std::string a_key, std::string a_path, std::string a_error);
		/** @brief Returns recent failures from oldest to newest. */
		std::vector<CompileFailure> GetRecentCompileFailures() const
		{
			std::lock_guard lock(compileFailuresMutex);
			return { recentCompileFailures.begin(), recentCompileFailures.end() };
		}
		uint64_t GetTotalTasks();
		uint64_t GetDiskHitTasks();
		uint64_t GetSourceCompileTasks();
		/** @brief Returns tasks reusing bytecode from another shader key. */
		uint64_t GetContentDedupeTasks();
		/** @brief Returns verified content hits in installed packs or the active loose cache. */
		uint64_t GetActiveReuseTasks();
		/** @brief Returns verified content hits in the loose rollback cache. */
		uint64_t GetPreviousReuseTasks();
		/** @brief Counts reuse without charging stale tasks to a new batch. */
		void IncContentReuseTasks(bool a_previous, RE::BSShader::Type a_type, std::optional<uint64_t> a_taskGeneration = std::nullopt);
		/** @brief Records shared bytecode reuse for the active generation. */
		void IncContentDedupeTasks(RE::BSShader::Type a_type, std::optional<uint64_t> a_taskGeneration = std::nullopt);
		void IncCacheHitTasks(RE::BSShader::Type a_type, std::optional<uint64_t> a_taskGeneration = std::nullopt);
		void IncSourceCompileTasks(RE::BSShader::Type a_type, std::optional<uint64_t> a_taskGeneration = std::nullopt);
		/** @brief Marks the start of a real source compilation. */
		void MarkCompilationPhaseStarted(RE::BSShader::Type a_type, std::optional<uint64_t> a_taskGeneration = std::nullopt);
		void ToggleErrorMessages();
		void DisableShaderBlocking();
		void IterateShaderBlock(bool a_forward = true);
		bool IsHideErrors();

		// Overlay stats
		int GetHeavyTasksInFlight();
		uint64_t GetSlowTasks();
		uint64_t GetVerySlowTasks();

		/// Returns a copy of the top-N slowest task records from the last build, sorted descending.
		std::vector<CompilationSet::SlowTaskRecord> GetTopSlowTasks(size_t n = 3);
		/** @brief Returns every task record collected for the current build. */
		std::vector<CompilationSet::SlowTaskRecord> GetAllTaskRecords();
		/** @brief Returns the current build's QPC generation marker. */
		int64_t GetLastResetQpc();
		/** @brief Returns QPC ticks per second for task timestamp conversion. */
		int64_t GetQpcFrequency();
		std::optional<CompilationSet::ParallelismStats> GetParallelismStats();

		/**
		 * @brief Writes current-build task records in Chrome Trace Event Format.
		 * @return True on success; false for an empty record set or write failure.
		 */
		bool ExportCompileTrace(const std::filesystem::path& a_path);

		void InsertModifiedShaderMap(const std::string& a_shader, std::chrono::time_point<std::chrono::system_clock> a_time);
		std::chrono::time_point<std::chrono::system_clock> GetModifiedShaderMapTime(const std::string& a_shader);

		ShaderFileDependencyTracker* GetDependencyTracker() { return dependencyTracker.get(); }

		static int32_t GetDefaultCompilationThreadCount()
		{
			return ShaderCompilationSchedulingPolicy::CalculateDefaultCompilationThreadCount(
				static_cast<int32_t>(std::thread::hardware_concurrency()));
		}

	private:
		// Pool capacity allows higher dispatch limits while retaining CPU headroom.
		int32_t compilationThreadCount = GetDefaultCompilationThreadCount();
		int32_t backgroundCompilationThreadCount = std::max(static_cast<int32_t>(Util::GetPerformanceCoreCount()) / 2, 1);

	public:
		/** Clamps both dispatch limits to pool capacity and publishes them atomically to ready workers. */
		void SetCompilationThreadLimits(int32_t normal, int32_t background);
		std::pair<int32_t, int32_t> GetCompilationThreadLimits() const;
		BS::thread_pool<> compilationPool{ static_cast<std::size_t>(
			ShaderCompilationSchedulingPolicy::CalculateMaximumCompilationThreadCount(
				static_cast<int32_t>(std::thread::hardware_concurrency()))) };
		std::jthread managementJthread;  // dedicated thread for ManageCompilationSet (not in pool)
		/** @brief Sets compilation mode and wakes the dispatcher; returns the previous mode. */
		bool SetBackgroundCompilation(bool value);
		std::atomic<bool> backgroundCompilation = false;
		std::atomic<bool> menuLoaded = false;
		// Set only after DataLoaded and the initial compilation batch have both
		// completed. Keep this distinct from menu/UI lifecycle state so early menu
		// initialization or background-mode entry cannot raise worker priority.
		std::atomic<bool> startupCompilationComplete = false;

		enum class LightingShaderTechniques
		{
			None = 0,
			Envmap = 1,
			Glowmap = 2,
			Parallax = 3,
			Facegen = 4,
			FacegenRGBTint = 5,
			Hair = 6,
			ParallaxOcc = 7,
			MTLand = 8,
			LODLand = 9,
			Snow = 10,  // unused
			MultilayerParallax = 11,
			TreeAnim = 12,
			LODObjects = 13,
			MultiIndexSparkle = 14,
			LODObjectHD = 15,
			Eye = 16,
			Cloud = 17,  // unused
			LODLandNoise = 18,
			MTLandLODBlend = 19,
		};

		/** Extracts the technique field from a shader descriptor. */
		static constexpr uint32_t GetTechnique(uint32_t a_descriptor)
		{
			return 0x3F & (a_descriptor >> 24);
		}

		static constexpr uint32_t LightingTechniqueStart = 0x4800002D;

		/** Decodes the lighting technique from a shader descriptor. */
		static constexpr LightingShaderTechniques GetLightingTechnique(uint32_t a_descriptor)
		{
			return static_cast<LightingShaderTechniques>(GetTechnique(a_descriptor));
		}

		/** Decodes the lighting technique from an engine pass enum. */
		static constexpr LightingShaderTechniques GetLightingPassTechnique(uint32_t a_passEnum)
		{
			return GetLightingTechnique(a_passEnum - LightingTechniqueStart);
		}

		enum class LightingShaderFlags : uint32_t
		{
			VC = 1 << 0,
			Skinned = 1 << 1,
			ModelSpaceNormals = 1 << 2,
			// flags 3 to 8 are unused by vanilla
			// CSX start
			TruePbr = 1 << 3,
			Deferred = 1 << 4,
			// Bit 5 belongs to the character-category output layout.
			LandscapeSeams = 1 << 6,
			// Native DefShadow is stripped before custom pixel variants are selected.
			DetailMaps = 1 << 14,
			// CSX end
			Specular = 1 << 9,
			SoftLighting = 1 << 10,
			RimLighting = 1 << 11,
			BackLighting = 1 << 12,
			ShadowDir = 1 << 13,
			DefShadow = 1 << 14,
			ProjectedUV = 1 << 15,
			AnisoLighting = 1 << 16,  // Reused for glint with PBR
			AmbientSpecular = 1 << 17,
			WorldMap = 1 << 18,
			BaseObjectIsSnow = 1 << 19,
			DoAlphaTest = 1 << 20,
			Snow = 1 << 21,
			CharacterLight = 1 << 22,
			AdditionalAlphaMask = 1 << 23,
			// Fur variants occupy the two bits above the lighting technique field.
			FurShells = 1u << 30,
			FurShellsDepth = 1u << 31
		};

		/** @brief Match True PBR material lookup without stripping CSX permutation bits. */
		static constexpr uint32_t NormalizeLightingPixelMaterialDescriptor(uint32_t descriptor)
		{
			if (!(descriptor & static_cast<uint32_t>(LightingShaderFlags::ModelSpaceNormals)))
				descriptor &= ~static_cast<uint32_t>(LightingShaderFlags::Skinned);
			return descriptor | static_cast<uint32_t>(LightingShaderFlags::VC);
		}

		enum class BloodSplatterShaderTechniques
		{
			Splatter = 0,
			Flare = 1,
		};

		enum class DistantTreeShaderTechniques
		{
			DistantTreeBlock = 0,
			Depth = 1,
		};

		enum class DistantTreeShaderFlags
		{
			Deferred = 1 << 8,
			AlphaTest = 1 << 16,
		};

		enum class SkyShaderTechniques
		{
			SunOcclude = 0,
			SunGlare = 1,
			MoonAndStarsMask = 2,
			Stars = 3,
			Clouds = 4,
			CloudsLerp = 5,
			CloudsFade = 6,
			Texture = 7,
			Sky = 8,
		};

		enum class GrassShaderTechniques
		{
			RenderDepth = 8,
		};

		enum class GrassShaderFlags
		{
			NoCollision = 1u << 10,
			BasicCollision = 1u << 11,
			AlphaTest = 0x10000,
		};

		/** @brief Fixed bucket draw variants shared by startup and frame admission. */
		static constexpr std::array<uint32_t, 2> GrassDrawVertexDescriptors{
			0u, static_cast<uint32_t>(GrassShaderTechniques::RenderDepth)
		};
		static constexpr std::array<uint32_t, 8> GetGrassDrawPixelDescriptors()
		{
			std::array<uint32_t, 8> descriptors{};
			for (uint32_t depth = 0; depth < 2; ++depth)
				for (uint32_t alpha = 0; alpha < 2; ++alpha)
					for (uint32_t category = 0; category < 2; ++category)
						descriptors[depth * 4 + alpha * 2 + category] = GrassDrawVertexDescriptors[depth] |
						                                                (alpha ? static_cast<uint32_t>(GrassShaderFlags::AlphaTest) : 0u) |
						                                                (category ? GetCharacterCategoryFlag(RE::BSShader::Type::Grass) : 0u);
			return descriptors;
		}

		enum class ParticleShaderTechniques
		{
			Particles = 0,
			ParticlesGryColor = 1,
			ParticlesGryAlpha = 2,
			ParticlesGryColorAlpha = 3,
			EnvCubeSnow = 4,
			EnvCubeRain = 5,
		};

		enum class WaterShaderTechniques
		{
			Underwater = 8,  // 0x8
			Lod = 9,         // 0x9
			Stencil = 10,    // 0xA
			Simple = 11,     // 0xB
		};

		enum class WaterShaderFlags
		{
			Vc = 1 << 0,                // 0x1
			NormalTexCoord = 1 << 1,    // 0x2
			Reflections = 1 << 2,       // 0x4
			Refractions = 1 << 3,       // 0x8
			Depth = 1 << 4,             // 0x10
			Interior = 1 << 5,          // 0x20
			Wading = 1 << 6,            // 0x40
			VertexAlphaDepth = 1 << 7,  // 0x80
			Cubemap = 1 << 8,           // 0x100
			Flowmap = 1 << 9,           // 0x200
			BlendNormals = 1 << 10,     // 0x400
			NativeWater = 1 << 15,      // Custom depth-compatible shaders without UW resources.
		};

		enum class EffectShaderFlags
		{
			Vc = 1 << 0,
			TexCoord = 1 << 1,
			TexCoordIndex = 1 << 2,
			Skinned = 1 << 3,
			Normals = 1 << 4,
			BinormalTangent = 1 << 5,
			Texture = 1 << 6,
			IndexedTexture = 1 << 7,
			Falloff = 1 << 8,
			AddBlend = 1 << 10,
			MultBlend = 1 << 11,
			Particles = 1 << 12,
			StripParticles = 1 << 13,
			Blood = 1 << 14,
			Membrane = 1 << 15,
			Lighting = 1 << 16,
			ProjectedUv = 1 << 17,
			Soft = 1 << 18,
			GrayscaleToColor = 1 << 19,
			GrayscaleToAlpha = 1 << 20,
			IgnoreTexAlpha = 1 << 21,
			MultBlendDecal = 1 << 22,
			AlphaTest = 1 << 23,
			SkyObject = 1 << 24,
			MsnSpuSkinned = 1 << 25,
			MotionVectorsNormals = 1 << 26,
			Deferred = 1 << 27
		};

		/** Compile keys omit flags that cannot affect the selected Effect stage. */
		static constexpr uint32_t EffectVertexIgnoredFlags =
			static_cast<uint32_t>(EffectShaderFlags::GrayscaleToColor) |
			static_cast<uint32_t>(EffectShaderFlags::GrayscaleToAlpha) |
			static_cast<uint32_t>(EffectShaderFlags::IgnoreTexAlpha) |
			static_cast<uint32_t>(EffectShaderFlags::IndexedTexture) |
			static_cast<uint32_t>(EffectShaderFlags::AddBlend) |
			static_cast<uint32_t>(EffectShaderFlags::MultBlend) |
			static_cast<uint32_t>(EffectShaderFlags::Particles) |
			static_cast<uint32_t>(EffectShaderFlags::Blood) |
			static_cast<uint32_t>(EffectShaderFlags::MultBlendDecal) |
			static_cast<uint32_t>(EffectShaderFlags::MsnSpuSkinned);
		static constexpr uint32_t EffectPixelIgnoredFlags =
			static_cast<uint32_t>(EffectShaderFlags::GrayscaleToColor) |
			static_cast<uint32_t>(EffectShaderFlags::GrayscaleToAlpha) |
			static_cast<uint32_t>(EffectShaderFlags::IgnoreTexAlpha) |
			static_cast<uint32_t>(EffectShaderFlags::StripParticles) |
			static_cast<uint32_t>(EffectShaderFlags::BinormalTangent) |
			static_cast<uint32_t>(EffectShaderFlags::SkyObject) |
			static_cast<uint32_t>(EffectShaderFlags::MsnSpuSkinned);

		enum class UtilityShaderFlags : uint64_t
		{
			Vc = 1 << 0,
			Texture = 1 << 1,
			Skinned = 1 << 2,
			Normals = 1 << 3,
			BinormalTangent = 1 << 4,
			AlphaTest = 1 << 7,
			LodLandscape = 1 << 8,
			RenderNormal = 1 << 9,
			RenderNormalFalloff = 1 << 10,
			RenderNormalClamp = 1 << 11,
			RenderNormalClear = 1 << 12,
			RenderDepth = 1 << 13,
			RenderShadowmap = 1 << 14,
			RenderShadowmapClamped = 1 << 15,
			GrayscaleToAlpha = 1 << 15,
			RenderShadowmapPb = 1 << 16,
			AdditionalAlphaMask = 1 << 16,
			DepthWriteDecals = 1 << 17,
			DebugShadowSplit = 1 << 18,
			DebugColor = 1 << 19,
			GrayscaleMask = 1 << 20,
			RenderShadowmask = 1 << 21,
			RenderShadowmaskSpot = 1 << 22,
			RenderShadowmaskPb = 1 << 23,
			RenderShadowmaskDpb = 1 << 24,
			RenderBaseTexture = 1 << 25,
			TreeAnim = 1 << 26,
			LodObject = 1 << 27,
			LocalMapFogOfWar = 1 << 28,
			OpaqueEffect = 1 << 29,
			TruePbr = 1u << 30,
		};

		// Shader blocking data for developer mode
		int blockedKeyIndex = -1;  // index in shaderMap; negative value indicates disabled
		std::string blockedKey = "";
		std::vector<uint32_t> blockedIDs;  // more than one descriptor could be blocked based on shader hash

		// Active shader tracking for developer mode and bounded smart-cache captures
		struct ActiveShaderInfo
		{
			std::string key;
			RE::BSShader::Type shaderType;
			ShaderClass shaderClass;
			uint32_t descriptor;
			std::wstring diskPath;
			uint32_t drawCalls = 0;
			bool isActive = false;  // Used in current/recent frames
			std::chrono::steady_clock::time_point lastUsed;

			bool operator<(const ActiveShaderInfo& other) const
			{
				return key < other.key;
			}
		};

		ankerl::unordered_dense::map<std::string, ActiveShaderInfo> activeShaders;
		Util::ShaderTrackingKeyCache activeShaderKeys;
		uint64_t activeShaderKeysDefinesGeneration = 0;
		mutable std::mutex activeShadersMutex;

		void TrackActiveShader(ShaderClass shaderClass, const RE::BSShader& shader, uint32_t descriptor);
		void ResetFrameShaderTracking();
		std::vector<ActiveShaderInfo> GetActiveShaders() const;

		enum class ActiveShaderCaptureStage
		{
			Idle,
			FirstWindow,
			AwaitingMenuClose,
			SecondWindow
		};

		// One second at 60 Hz and roughly two-thirds of a second at 90 Hz VR.
		static constexpr uint32_t kActiveShaderCaptureFrames = 60;
		static constexpr std::chrono::milliseconds kActiveShaderCaptureTimeout{ 2000 };

		void BeginActiveShaderCapture();
		bool IsCapturingActiveShaders() const;
		uint32_t GetActiveShaderCaptureFramesRemaining() const;
		bool IsAwaitingMenuCloseCapture() const;
		void TickActiveShaderCapture(bool a_menuVisible);
		bool IsTrackingActiveShaders() const;
		size_t ClearActive(bool a_clearFeatures = true);
		size_t GetLastScopedClearCount() const { return lastScopedClearCount; }
		double GetLastScopedClearMs() const { return lastScopedClearMs; }

		HANDLE managementThread = nullptr;

	private:
		/** @brief Returns true when Clear() invalidated an asynchronous task. */
		bool IsTaskStale(std::optional<uint64_t> a_taskGeneration) const
		{
			return a_taskGeneration &&
			       *a_taskGeneration != compilationSet.generation.load(std::memory_order_acquire);
		}
		/** @brief Checks engine tasks against both full and category-scoped invalidation. */
		bool IsTaskStale(std::optional<uint64_t> a_taskGeneration, RE::BSShader::Type a_type) const
		{
			return !compilationSet.IsCurrentGeneration(a_type, a_taskGeneration);
		}

		void StartActiveShaderCaptureWindow(ActiveShaderCaptureStage a_stage);
		/** @brief Releases one runtime variant; callers own bytecode, disk and task eviction. */
		void EvictShaderResources(
			RE::BSShader::Type a_type,
			uint32_t a_descriptor,
			ShaderClass a_shaderClass);
		void EvictShader(
			const std::string& a_key,
			RE::BSShader::Type a_type,
			uint32_t a_descriptor,
			ShaderClass a_shaderClass);
		void DeleteScopedDiskCacheEntries(const std::vector<std::wstring>& a_diskPaths);

		std::atomic<uint32_t> activeShaderCaptureFramesRemaining{ 0 };
		ActiveShaderCaptureStage activeShaderCaptureStage = ActiveShaderCaptureStage::Idle;
		std::chrono::steady_clock::time_point activeShaderCaptureDeadline;
		bool activeShaderCaptureMenuWasVisible = false;
		std::atomic<std::thread::id> activeShaderCaptureThread{};
		ankerl::unordered_dense::map<size_t, ActiveShaderInfo> capturedShaders;
		std::unordered_set<size_t> clearedThisCaptureCycle;
		std::unordered_set<std::string> clearedBytecodeThisCaptureCycle;
		size_t lastScopedClearCount = 0;
		double lastScopedClearMs = 0.0;

		struct hlslRecord
		{
			std::string key;
			RE::BSShader::Type type;
			std::uint32_t descriptor;
			SIE::ShaderClass shaderClass;
			std::wstring diskPath;
			Util::ContentHash::Hash128 compileStateDigest;
			Util::ContentHash::Hash128 packCompileStateDigest;
			bool developerMode = false;
			std::optional<Util::ContentHash::Hash128> sourceDigest;
			Microsoft::WRL::ComPtr<Util::SharedShaderBlob> compiledBlob;
			std::optional<Util::ShaderContentReuse::Identity> contentIdentity;

			bool operator<(const hlslRecord& other) const
			{
				return key < other.key;
			}
		};
		struct DeferredEviction
		{
			hlslRecord record;
			bool waitForTaskCompletion = false;
			bool applying = false;
		};

		/** @brief Parks a_record while its shader-map entry is pending. */
		bool TryDeferEviction(const hlslRecord& a_record);
		/** @brief Applies a parked eviction when its owning compile may be retired. */
		bool ApplyDeferredEviction(const std::string& a_key, bool a_taskCompleted = false);

		struct DeferredDiskWrite
		{
			Microsoft::WRL::ComPtr<Util::SharedShaderBlob> shaderBlob;
			std::wstring diskPath;
			std::filesystem::path shaderPath;
			Util::ContentHash::Hash128 compileStateDigest;
			Util::ContentHash::Hash128 packCompileStateDigest;
			Util::ContentHash::Hash128 sourceDigest;
			bool developerMode = false;
			uint64_t diskCacheGeneration = 0;
			std::optional<Util::ShaderContentReuse::Identity> contentIdentity;
		};
		ShaderCache();
		void ManageCompilationSet(std::stop_token stoken);
		void ProcessCompilationSet(std::stop_token stoken, SIE::ShaderCompilationTask task);
		void ProcessDeferredDiskWrites(std::stop_token stoken);
		bool BackupActiveDiskCache(const std::vector<std::string>& a_changedDefines, RollbackState& a_state);
		void DeleteActiveDiskCache();
		void RefreshPreviousDiskCacheInfo(RollbackState& a_state,
			std::optional<std::vector<CacheMismatch>> a_retained = std::nullopt);

		~ShaderCache();

		template <typename ShaderType, typename Deleter = std::default_delete<ShaderType>>
		using ShaderMapArray = std::array<
			ankerl::unordered_dense::map<uint32_t, std::unique_ptr<ShaderType, Deleter>>,
			RE::BSShader::Type::Total>;

		ShaderMapArray<RE::BSGraphics::VertexShader,
			Util::ShaderAllocation::TrailingBytesDeleter<RE::BSGraphics::VertexShader>>
			vertexShaders;
		ShaderMapArray<RE::BSGraphics::PixelShader> pixelShaders;
		ShaderMapArray<RE::BSGraphics::ComputeShader> computeShaders;

		template <class Owner>
		void RetireShader(Owner& a_shader)
		{
			if (!a_shader)
				return;
			std::lock_guard lock(retiredShadersMutex);
			if constexpr (std::is_same_v<typename Owner::element_type, RE::BSGraphics::VertexShader>)
				retiredVertexShaders.emplace_back(std::move(a_shader));
			else if constexpr (std::is_same_v<typename Owner::element_type, RE::BSGraphics::PixelShader>)
				retiredPixelShaders.emplace_back(std::move(a_shader));
			else
				retiredComputeShaders.emplace_back(std::move(a_shader));
			pendingShaderRetirement.store(true, std::memory_order_release);
		}
		void DrainRetiredShaders();
		template <typename ShaderType, typename MutexType>
		void ReleaseShader(ShaderType& shaders, MutexType& mutex, RE::BSShader::Type type,
			uint32_t descriptor, std::atomic_uint64_t* revision = nullptr);
		std::mutex retiredShadersMutex;
		std::atomic_bool pendingShaderRetirement{ false };
		std::vector<Util::RetiredShader<Util::ShaderAllocation::TrailingBytesOwner<RE::BSGraphics::VertexShader>>> retiredVertexShaders;
		std::vector<Util::RetiredShader<std::unique_ptr<RE::BSGraphics::PixelShader>>> retiredPixelShaders;
		std::vector<Util::RetiredShader<std::unique_ptr<RE::BSGraphics::ComputeShader>>> retiredComputeShaders;

		std::atomic_bool isEnabled{ true };
		std::atomic_bool enableRequested{ true };
		std::atomic_bool pendingDisableAfterVRNativeRestore{ false };
		std::atomic_bool isDiskCache{ true };
		// Lifecycle writers serialize before taking compilation or disk locks.
		// Published-state readers never hold this mutex or perform disk I/O.
		std::mutex cacheLifecycleMutex;
		Util::CacheRollbackState rollbackState;
		static constexpr size_t kMaxRecentCompileFailures = 32;
		mutable std::mutex compileFailuresMutex;
		std::deque<CompileFailure> recentCompileFailures;
		std::vector<std::string> heldMismatchDefines;
		std::atomic<bool> isSkipUnchangedShaders = true;  ///< Permit verified disk hits; false compiles from source while retaining disk writes.
		std::atomic<bool> isAsync = true;
		bool isDump = false;
		bool hideError = false;
		std::atomic<bool> useFileWatcher = false;
		std::atomic_bool pendingClear{ false };

		bool ShouldUseAsyncCompilation() const;

		std::stop_source ssource;
		std::atomic_uint64_t graphicsShaderRevision{ 0 };
		std::mutex vertexShadersMutex;
		std::mutex pixelShadersMutex;
		std::mutex computeShadersMutex;
		CompilationSet compilationSet;
		ankerl::unordered_dense::map<std::string, ShaderCacheResult> shaderMap{};
		std::mutex mapMutex;                                                                      // guard for shaderMap
		std::condition_variable mapCV;                                                            // signalled when a Pending entry transitions to Completed/Failed
		ankerl::unordered_dense::map<std::string, system_clock::time_point> modifiedShaderMap{};  // hashmap when a shader source file last modified
		std::mutex modifiedMapMutex;                                                              // guard for modifiedShaderMap
		ankerl::unordered_dense::map<std::string, std::set<hlslRecord>> hlslToShaderMap{};        // hashmap linking specific hlsl files to shader keys in shaderMap
		std::mutex hlslMapMutex;                                                                  // guard for hlslToShaderMap
		ankerl::unordered_dense::map<std::string, DeferredEviction> deferredEvictions;            // pending hot-reload evictions; guarded by mapMutex
		std::atomic<size_t> deferredEvictionCount{ 0 };                                           // lock-free empty fast path

		std::unordered_map<std::string, DeferredDiskWrite> deferredDiskWrites;
		std::deque<std::string> deferredDiskWriteOrder;
		static constexpr std::size_t kMaximumDeferredDiskWrites = 8192;
		static constexpr std::size_t kDeferredDiskWriteBatchSize = 64;
		std::mutex deferredDiskWritesMutex;
		std::condition_variable_any deferredDiskWritesCV;
		std::jthread deferredDiskWriterJthread;
		std::atomic_bool acceptDeferredDiskWrites{ true };
		std::atomic_bool deferredDiskWriteLimitReported{ false };
		std::atomic_bool saveLoadDiskPersistenceBlocked{ false };
		std::size_t deferredDiskWritesInFlight = 0;  // guarded by deferredDiskWritesMutex
		bool deferredManifestFlushPending = false;   // guarded by deferredDiskWritesMutex

		// efsw file watcher
		std::mutex fileWatcherMutex;
		std::unique_ptr<efsw::FileWatcher> fileWatcher;
		efsw::WatchID watchID = 0;
		std::unique_ptr<UpdateListener> listener;

		std::unique_ptr<ShaderFileDependencyTracker> dependencyTracker;
	};

	// Inherits from the abstract listener class, and implements the the file action handler
	class UpdateListener : public efsw::FileWatchListener
	{
	public:
		UpdateListener(ShaderFileDependencyTracker* deps, std::atomic_bool& a_enabled);
		~UpdateListener() override;
		void Start();
		void Stop();
		bool HasFailed() const { return failed.load(std::memory_order_acquire); }
		/**
		 * @brief Updates the shader cache for a specific file path and determines whether to clear the cache.
		 *
		 * This function checks if the given file exists and is a shader file (with the ".hlsl" extension).
		 * It then updates the cache with the modified time for the shader file and marks shaders for recompilation
		 * based on the given path. If a specific shader is not found in the cache, it may trigger a cache clear.
		 *
		 * @param filePath The path of the shader file to update.
		 * @param cache Reference to the shader cache to update.
		 * @param clearCache A boolean flag indicating whether the entire cache should be cleared.
		 * @param fileDone A boolean flag that signals whether the update process is done for the current file.
		 *
		 * @note The function only processes files with an ".hlsl" extension and ignores directories.
		 * It assumes case-insensitive handling for shader types and extensions.
		 *
		 * @return Void. Updates internal state and modifies `clearCache` and `fileDone` by reference.
		 */
		void UpdateCache(const std::filesystem::path& filePath, SIE::ShaderCache* cache, bool& retFlag);
		void processQueue(std::stop_token a_stop);
		void handleFileAction(efsw::WatchID, const std::string& dir, const std::string& filename, efsw::Action action, std::string) override;

	private:
		ShaderFileDependencyTracker* deps;
		std::atomic_bool& enabled;
		struct fileAction
		{
			efsw::WatchID watchID;
			std::string dir;
			std::string filename;
			efsw::Action action;
			std::string oldFilename;
		};
		std::mutex actionMutex;
		std::vector<fileAction> queue{};
		std::condition_variable_any actionCV;
		std::atomic_bool failed{ false };
		std::jthread fileWatcherThread;
	};
}
