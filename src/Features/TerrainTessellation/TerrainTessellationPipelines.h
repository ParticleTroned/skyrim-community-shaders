#pragma once

#include "TerrainTessellationPrewarm.h"

#include <atomic>
#include <d3d11.h>
#include <future>
#include <memory>
#include <optional>
#include <stop_token>
#include <unordered_map>
#include <unordered_set>
#include <winrt/base.h>

/** Owns complete immutable VS/HS/DS variants; publication and lookups belong to the render thread. */
class TerrainTessellationPipelines
{
public:
	/** Stable timer categories, classified once when a shader variant is created. */
	enum class Pass
	{
		Material,
		Depth,
		OffsetDepth,
		ShadowMap,
		ShadowMask,
		Utility,
		Decal
	};
	struct Pipeline
	{
		winrt::com_ptr<ID3D11VertexShader> vertex;
		winrt::com_ptr<ID3D11HullShader> hull;
		winrt::com_ptr<ID3D11DomainShader> domain;
		Pass pass = Pass::Utility;
		bool patchCulling = false;
	};
	~TerrainTessellationPipelines();
	/** Applies the global async mode; changes cancel pending publication without waiting for compilation. */
	void SetAsynchronous(bool enabled);
	/** Selects matching hull/domain variants for patch reuse at a render-frame boundary. */
	void SetReusePatchSurface(bool enabled);
	/** Publish completed work and dispatch at most one bounded batch on the existing shader pool. */
	void AdvanceFrame();
	bool IsAsynchronous() const { return asynchronous; }
	/** Complete cached bundles may draw only after the current publication barrier. */
	bool ReadyForDraws() const { return !asynchronous || frameReady; }
	bool Waiting() const { return !pending.empty() || job.valid(); }
	bool PreparingDraws() const { return !pending.empty() || (job.valid() && !jobPrewarmOnly); }
	/** Returns complete stages; preparing distinguishes a pending async draw from an unsupported pass. */
	const Pipeline* Get(const RE::BSShader& shader, uint32_t descriptor, bool offsetDepth = false, bool footprints = false, bool decal = false, uint32_t cullingMode = 0, bool materialDisplacement = false, bool* preparing = nullptr);
	/** Classifies shadow casters before variant selection, excluding camera-depth, mask and opaque-effect draws. */
	static bool IsShadowMap(const RE::BSShader& shader, uint32_t descriptor) noexcept;
	/** Cancel old settings work without discarding already matching shader variants. */
	void CancelPreparation();
	void Clear();
	size_t Size() const { return pipelines.size(); }

private:
	static uint64_t Key(uint32_t type, uint32_t descriptor, bool offsetDepth, bool footprints, bool decal, uint32_t cullingMode, bool materialDisplacement, bool reusePatchSurface);
	struct Request
	{
		uint32_t type;
		uint32_t descriptor;
		bool offsetDepth, footprints, decal;
		uint32_t cullingMode;
		bool materialDisplacement, reusePatchSurface;
		std::vector<std::pair<std::string, std::string>> definitions;
		uint64_t Key() const;
	};
	const Pipeline* Build(const Request& request);
	ID3D11DeviceChild* Compile(const wchar_t* path, const std::vector<std::pair<const char*, const char*>>& defines,
		const char* profile, const char* entry);
	bool asynchronous = false, frameReady = false;
	bool reusePatchSurfaceEnabled = false;
	bool prewarmStarted = false, jobPrewarmOnly = false;
	bool prewarmLoaded = false, prewarmFinished = false;
	std::vector<TerrainTessellationPrewarm::Record> prewarmRecords;
	size_t prewarmCursor = 0, prewarmPrepared = 0, prewarmSkipped = 0, prewarmFailed = 0;
	std::exception_ptr failure;
	static bool CanPrewarm();
	void Prewarm();
	mutable std::atomic_bool cancelled{ false };
	std::stop_token compilationStop;
	bool Cancelled() const;
	std::shared_ptr<TerrainTessellationPipelines> worker;
	std::future<std::shared_ptr<TerrainTessellationPipelines>> job;
	std::vector<Request> pending;
	std::unordered_set<uint64_t> pendingKeys;
	std::optional<Util::ShaderCompileContext> compileContext;
	std::unordered_map<uint64_t, Pipeline> pipelines;
	std::unordered_map<uint64_t, std::exception_ptr> rejected;
	size_t decalCount = 0;
	// Culling shares vertex/domain stages; patch reuse shares only vertex stages and native capacity.
	size_t terrainCount = 0;
};
