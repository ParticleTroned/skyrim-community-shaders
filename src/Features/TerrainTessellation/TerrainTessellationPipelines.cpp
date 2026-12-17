#include "TerrainTessellationPipelines.h"

#include <fstream>

#include "ShaderCache.h"
#include "State.h"
#include "Utils/D3D.h"

#include <stdexcept>

const TerrainTessellationPipelines::Pipeline* TerrainTessellationPipelines::Get(const RE::BSShader& shader, uint32_t descriptor, bool offsetDepth, bool footprints, bool decal, uint32_t cullingMode, bool materialDisplacement, bool* preparing)
{
	if (preparing)
		*preparing = false;
	if (cullingMode > 2)
		return nullptr;
	if (decal)
		cullingMode = 0;
	const auto type = shader.shaderType.get();
	const auto key = Key(uint32_t(type), descriptor, offsetDepth, footprints, decal, cullingMode, materialDisplacement, reusePatchSurfaceEnabled);
	if (const auto found = pipelines.find(key); found != pipelines.end()) {
		if (preparing)
			*preparing = !ReadyForDraws();
		return ReadyForDraws() ? &found->second : nullptr;
	}
	if (const auto found = rejected.find(key); found != rejected.end()) {
		if (found->second)
			std::rethrow_exception(found->second);
		return nullptr;
	}
	if (preparing)
		*preparing = asynchronous;
	if (pendingKeys.contains(key))
		return nullptr;
	if (pipelines.size() + rejected.size() + pendingKeys.size() >= 3840)
		throw std::runtime_error("Terrain shader variant limit exceeded");
	Request request{ uint32_t(type), descriptor, offsetDepth, footprints, decal, cullingMode, materialDisplacement, reusePatchSurfaceEnabled,
		SIE::ShaderCache::GetDescriptorDefines(shader, descriptor) };
	if (asynchronous) {
		pending.push_back(std::move(request));
		pendingKeys.insert(key);
		return nullptr;
	}
	return Build(request);
}

bool TerrainTessellationPipelines::IsShadowMap(const RE::BSShader& shader, uint32_t descriptor) noexcept
{
	using enum SIE::ShaderCache::UtilityShaderFlags;
	constexpr auto cameraFlags = uint32_t(RenderDepth) | uint32_t(OpaqueEffect) | uint32_t(RenderShadowmask) |
	                             uint32_t(RenderShadowmaskSpot) | uint32_t(RenderShadowmaskPb) | uint32_t(RenderShadowmaskDpb);
	return shader.shaderType.get() == RE::BSShader::Type::Utility && (descriptor & uint32_t(RenderShadowmap)) != 0 && (descriptor & cameraFlags) == 0;
}

uint64_t TerrainTessellationPipelines::Key(uint32_t type, uint32_t descriptor, bool offsetDepth, bool footprints, bool decal, uint32_t cullingMode, bool materialDisplacement, bool reusePatchSurface)
{
	return (uint64_t(offsetDepth) << 63) | (uint64_t(footprints) << 62) | (uint64_t(decal) << 61) |
	       (uint64_t(cullingMode) << 59) | (uint64_t(materialDisplacement) << 58) | (uint64_t(reusePatchSurface) << 57) | (uint64_t(type) << 32) | descriptor;
}

uint64_t TerrainTessellationPipelines::Request::Key() const
{
	return TerrainTessellationPipelines::Key(type, descriptor, offsetDepth, footprints, decal, cullingMode, materialDisplacement, reusePatchSurface);
}

const TerrainTessellationPipelines::Pipeline* TerrainTessellationPipelines::Build(const Request& request)
{
	const auto& [typeValue, descriptor, offsetDepth, footprints, decal, cullingMode, materialDisplacement, reusePatchSurface, definitions] = request;
	const auto type = static_cast<RE::BSShader::Type>(typeValue);
	const auto nativeKey = Key(typeValue, descriptor, offsetDepth, footprints, decal, 0, materialDisplacement, reusePatchSurface);
	const auto key = request.Key();
	if (const auto found = pipelines.find(key); found != pipelines.end())
		return &found->second;
	const auto has = [&](std::string_view name) {
		return std::ranges::any_of(definitions, [&](const auto& define) { return define.first == name; });
	};
	if (offsetDepth && (type != RE::BSShader::Type::Utility || !has("RENDER_DEPTH")))
		return nullptr;
	if (has("SKINNED") || has("LOD_LANDSCAPE") || has("LODLANDSCAPE") || has("LODLANDNOISE") ||
		has("LOD_OBJECT") || has("WORLD_MAP") || has("MODELSPACENORMALS") || has("TREE_ANIM"))
		return nullptr;
	const wchar_t* path = nullptr;
	auto pass = Pass::Utility;
	if (decal && type == RE::BSShader::Type::Lighting) {
		if (offsetDepth || has("LANDSCAPE") || has("EYE") || has("FUR_SHELLS") || has("LODOBJECTS") || has("LODOBJECTSHD"))
			return nullptr;
		path = L"Data\\Shaders\\TerrainTessellation\\TerrainDecalLighting.hlsl";
		pass = Pass::Decal;
	} else if (type == RE::BSShader::Type::Lighting && has("LANDSCAPE")) {
		path = L"Data\\Shaders\\TerrainTessellation\\TerrainLighting.hlsl";
		pass = Pass::Material;
	} else if (type == RE::BSShader::Type::Utility) {
		const bool shadowMask = has("RENDER_SHADOWMASK") || has("RENDER_SHADOWMASKSPOT") || has("RENDER_SHADOWMASKPB") || has("RENDER_SHADOWMASKDPB");
		const bool screenFilter = std::ranges::any_of(definitions, [](const auto& define) { return define.first == "SHADOWFILTER" && define.second == "2"; });
		if ((shadowMask && has("RENDER_DEPTH")) || screenFilter ||
			has("STENCIL_ABOVE_WATER") || has("RENDER_NORMAL_CLEAR") || has("LOCALMAP_FOGOFWAR"))
			return nullptr;
		if (!has("TEXTURE") && (has("RENDER_NORMAL") || has("RENDER_BASE_TEXTURE") || has("ALPHA_TEST") || has("DEBUG_SHADOWSPLIT")))
			return nullptr;
		path = L"Data\\Shaders\\TerrainTessellation\\TerrainUtility.hlsl";
		pass = offsetDepth ? Pass::OffsetDepth : has("RENDER_DEPTH") ? Pass::Depth :
		                                     has("RENDER_SHADOWMAP") ? Pass::ShadowMap :
		                                     shadowMask              ? Pass::ShadowMask :
		                                                               Pass::Utility;
	}
	if (!path)
		return nullptr;
	if (decal && type == RE::BSShader::Type::Utility && path) {
		path = L"Data\\Shaders\\TerrainTessellation\\TerrainDecalUtility.hlsl";
		pass = Pass::Decal;
	}
	const Pipeline* base = nullptr;
	if (offsetDepth) {
		auto baseRequest = request;
		baseRequest.offsetDepth = false;
		base = Build(baseRequest);
	}
	if (offsetDepth && !base)
		return nullptr;
	const Pipeline* shared = nullptr;
	for (uint32_t mode = 0; mode < 3; ++mode)
		if (const auto found = pipelines.find(nativeKey | (uint64_t(mode) << 59)); found != pipelines.end()) {
			shared = &found->second;
			break;
		}
	const Pipeline* vertexShared = shared;
	if (!vertexShared)
		for (uint64_t variant = 1; variant < 4 && !vertexShared; ++variant)
			for (uint32_t mode = 0; mode < 3; ++mode)
				if (const auto found = pipelines.find((nativeKey ^ (variant << 57)) | (uint64_t(mode) << 59)); found != pipelines.end()) {
					vertexShared = &found->second;
					break;
				}
	if (decal && !vertexShared && decalCount >= 64)
		return nullptr;
	if (!decal && !vertexShared && terrainCount >= 256)
		throw std::runtime_error("Terrain shader variant limit exceeded");
	const bool patchCulling = cullingMode != 0 && !has("RENDER_SHADOWMAP_PB");
	std::vector<std::pair<const char*, const char*>> defines;
	defines.reserve(definitions.size() + size_t(offsetDepth) + size_t(footprints) + size_t(patchCulling) + size_t(materialDisplacement) + size_t(reusePatchSurface));
	for (const auto& [name, value] : definitions)
		defines.emplace_back(name.c_str(), value.c_str());
	if (offsetDepth)
		defines.emplace_back("OFFSET_DEPTH", "");
	if (footprints)
		defines.emplace_back("TERRAIN_DECAL_FOOTPRINTS", "");
	if (materialDisplacement)
		defines.emplace_back("TERRAIN_MATERIAL_DISPLACEMENT", "");
	Pipeline pipeline;
	pipeline.pass = pass;
	pipeline.patchCulling = patchCulling;
	if (base) {
		// Only the domain entry point applies the depth offset to the evaluated surface.
		pipeline.vertex = base->vertex;
		pipeline.hull = base->hull;
	} else {
		if (vertexShared)
			pipeline.vertex = vertexShared->vertex;
		else
			pipeline.vertex.attach(static_cast<ID3D11VertexShader*>(Compile(path, defines, "vs_5_0", "TerrainVS")));
		if (reusePatchSurface)
			defines.emplace_back("TERRAIN_REUSE_PATCH_SURFACE", "");
		if (shared && !patchCulling && !shared->patchCulling)
			pipeline.hull = shared->hull;
		else {
			if (patchCulling)
				defines.emplace_back("TERRAIN_CULLING_MODE", cullingMode == 2 ? "2" : "1");
			pipeline.hull.attach(static_cast<ID3D11HullShader*>(Compile(path, defines, "hs_5_0", "TerrainHS")));
			if (patchCulling)
				defines.pop_back();
		}
	}
	if (base && reusePatchSurface)
		defines.emplace_back("TERRAIN_REUSE_PATCH_SURFACE", "");
	if (shared)
		pipeline.domain = shared->domain;
	else
		pipeline.domain.attach(static_cast<ID3D11DomainShader*>(Compile(path, defines, "ds_5_0", "TerrainDS")));
	if (!pipeline.vertex || !pipeline.hull || !pipeline.domain)
		throw std::runtime_error("Terrain vertex/hull/domain shader compilation failed");
	const auto* published = &pipelines.emplace(key, std::move(pipeline)).first->second;
	decalCount += decal && !vertexShared;
	terrainCount += !decal && !vertexShared;
	return published;
}

TerrainTessellationPipelines::~TerrainTessellationPipelines()
{
	if (worker)
		worker->cancelled.store(true, std::memory_order_release);
	if (job.valid())
		job.wait();
}

void TerrainTessellationPipelines::CancelPreparation()
{
	if (worker)
		worker->cancelled.store(true, std::memory_order_release);
	worker.reset();
	frameReady = false;
	prewarmStarted = false;
	pending.clear();
	pendingKeys.clear();
}

void TerrainTessellationPipelines::Clear()
{
	CancelPreparation();
	pipelines.clear();
	rejected.clear();
	decalCount = terrainCount = 0;
}

void TerrainTessellationPipelines::SetReusePatchSurface(bool enabled)
{
	if (reusePatchSurfaceEnabled == enabled)
		return;
	CancelPreparation();
	reusePatchSurfaceEnabled = enabled;
}

void TerrainTessellationPipelines::SetAsynchronous(bool enabled)
{
	if (asynchronous == enabled)
		return;
	CancelPreparation();
	asynchronous = enabled;
}

ID3D11DeviceChild* TerrainTessellationPipelines::Compile(const wchar_t* path,
	const std::vector<std::pair<const char*, const char*>>& defines, const char* profile, const char* entry)
{
	if (Cancelled())
		throw std::runtime_error("Terrain shader preparation cancelled");
	auto* shader = compileContext ? Util::CompileShader(*compileContext, path, defines, profile, entry) :
	                                Util::CompileShader(path, defines, profile, entry);
	if (!shader)
		throw std::runtime_error("Terrain shader stage preparation failed");
	return shader;
}

bool TerrainTessellationPipelines::Cancelled() const
{
	if (cancelled.load(std::memory_order_acquire) || compilationStop.stop_requested())
		return true;
	if (compileContext && (!globals::shaderCache->IsEnabled() || globals::state->IsSaveLoadSafeModeActive())) {
		// Re-enabling rendering cannot revive a partially compiled generation.
		cancelled.store(true, std::memory_order_release);
		return true;
	}
	return false;
}

void TerrainTessellationPipelines::AdvanceFrame()
{
	frameReady = false;
	if (job.valid()) {
		if (job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
			frameReady = jobPrewarmOnly && pending.empty();
			return;
		}
		std::shared_ptr<TerrainTessellationPipelines> finished;
		try {
			finished = job.get();
		} catch (...) {
			if (worker) {
				if (!worker->Cancelled())
					throw;
				CancelPreparation();
				return;
			}
		}
		if (finished && finished == worker && finished->Cancelled()) {
			CancelPreparation();
			return;
		}
		if (finished && finished == worker) {
			if (finished->failure)
				std::rethrow_exception(finished->failure);
			prewarmStarted = finished->prewarmFinished;
			if (!jobPrewarmOnly) {
				for (const auto& [key, pipeline] : finished->pipelines)
					pipelines.try_emplace(key, pipeline);
				for (const auto& [key, error] : finished->rejected) {
					rejected.try_emplace(key, error);
					pendingKeys.erase(key);
				}
				decalCount = finished->decalCount;
				terrainCount = finished->terrainCount;
				for (const auto& [key, pipeline] : pipelines)
					pendingKeys.erase(key);
			}
		}
	}
	if (!asynchronous || (pending.empty() && (prewarmStarted || !CanPrewarm()))) {
		frameReady = true;
		return;
	}
	const auto stop = globals::shaderCache->managementJthread.get_stop_token();
	if (stop.stop_requested() || !globals::shaderCache->IsEnabled() || globals::state->IsSaveLoadSafeModeActive())
		return;
	if (!worker) {
		worker = std::make_shared<TerrainTessellationPipelines>();
		worker->compilationStop = stop;
		worker->compileContext = Util::CaptureShaderCompileContext();
		if (!worker->compileContext->device || (worker->compileContext->device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED))
			throw std::runtime_error("Asynchronous terrain preparation requires a multithread-capable D3D11 device");
		worker->pipelines = pipelines;
		worker->rejected = rejected;
		worker->decalCount = decalCount;
		worker->terrainCount = terrainCount;
	}
	const bool warm = !prewarmStarted && pending.empty();
	frameReady = jobPrewarmOnly = warm;
	prewarmStarted = true;
	auto requests = std::move(pending);
	pending.clear();
	job = globals::shaderCache->compilationPool.submit_task([target = worker, requests = std::move(requests), warm] {
		try {
			for (const auto& request : requests) {
				if (target->Cancelled())
					break;
				try {
					if (!target->Build(request))
						target->rejected.try_emplace(request.Key(), nullptr);
				} catch (...) {
					if (target->Cancelled())
						break;
					target->rejected.try_emplace(request.Key(), std::current_exception());
				}
			}
			if (warm && !target->Cancelled())
				target->Prewarm();
		} catch (...) {
			if (!target->Cancelled())
				target->failure = std::current_exception();
		}
		return target;
	});
}

bool TerrainTessellationPipelines::CanPrewarm()
{
	return globals::shaderCache->IsDiskCacheActive() && globals::shaderCache->IsSkipUnchangedShaders();
}

void TerrainTessellationPipelines::Prewarm()
{
	if (!CanPrewarm())
		return;
	prewarmFinished = true;
	try {
		if (!prewarmLoaded) {
			prewarmLoaded = true;
			const std::filesystem::path path = L"Data/SKSE/Plugins/CommunityShaders/TerrainTessellationPrewarm.json";
			if (!std::filesystem::exists(path))
				return;
			if (std::filesystem::file_size(path) > TerrainTessellationPrewarm::MaximumBytes)
				throw std::runtime_error("Terrain prewarm manifest exceeds its size limit");
			std::ifstream stream(path, std::ios::binary);
			std::string contents(TerrainTessellationPrewarm::MaximumBytes + 1, '\0');
			stream.read(contents.data(), contents.size());
			if (stream.bad() || stream.gcount() > TerrainTessellationPrewarm::MaximumBytes)
				throw std::runtime_error("Cannot read bounded terrain prewarm manifest");
			contents.resize(static_cast<size_t>(stream.gcount()));
			prewarmRecords = TerrainTessellationPrewarm::Parse(nlohmann::json::parse(contents,
				[](int depth, nlohmann::json::parse_event_t, nlohmann::json&) {
					if (depth > 8)
						throw std::runtime_error("Terrain prewarm manifest nesting exceeds its limit");
					return true;
				}));
		}
		if (Cancelled())
			return;
		// One speculative stage per task lets newly requested draws take the next pool slot.
		if (prewarmCursor < prewarmRecords.size()) {
			const auto& record = prewarmRecords[prewarmCursor++];
			if (!TerrainTessellationPrewarm::Compatible(record, *compileContext)) {
				++prewarmSkipped;
			} else {
				const auto source = std::filesystem::path(L"Data/Shaders/TerrainTessellation") / record.shader;
				std::vector<std::pair<const char*, const char*>> defines;
				for (const auto& [name, value] : record.defines)
					defines.emplace_back(name.c_str(), value.c_str());
				if (Util::PrecacheShader(*compileContext, source.c_str(), defines, record.profile.c_str(), record.entry.c_str()))
					++prewarmPrepared;
				else if (!CanPrewarm()) {
					// A cache-policy pause must not consume an unprepared recording entry.
					--prewarmCursor;
					prewarmFinished = false;
					return;
				} else
					++prewarmFailed;
			}
		}
		prewarmFinished = prewarmCursor == prewarmRecords.size();
		if (prewarmFinished) {
			logger::info("Terrain recorded prewarm: {} prepared, {} incompatible, {} failed", prewarmPrepared, prewarmSkipped, prewarmFailed);
			prewarmRecords.clear();
		}
	} catch (const std::exception& error) {
		logger::warn("Terrain recorded prewarm skipped: {}", error.what());
	}
}
