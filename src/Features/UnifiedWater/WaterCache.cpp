#include "WaterCache.h"

#include "CellBounds.h"
#include "LoadWatchdog.h"

#include <BS_thread_pool.hpp>
#include <cmath>
#include <limits>
#include <new>
#include <stdexcept>
#include <string_view>
#include <unordered_set>

#include "Utils/WinApi.h"

namespace
{
	void ReportCacheFailure(std::string_view stage, std::string_view detail) noexcept
	{
		try {
			logger::error("[Unified Water] [Cache] {}: {}", stage, detail);
		} catch (...) {
			OutputDebugStringA("[Unified Water] Cache operation and diagnostic logging failed\n");
		}
	}

	bool NotifyCacheCompletion(WaterCache::CompletionCallback& callback, bool succeeded) noexcept
	{
		auto completion = std::move(callback);
		callback = nullptr;
		try {
			if (completion)
				completion(succeeded);
			return true;
		} catch (const std::exception& error) {
			ReportCacheFailure("Completion callback failed", error.what());
		} catch (...) {
			ReportCacheFailure("Completion callback failed", "Unknown exception");
		}
		return false;
	}

	// Far beyond normal terrain heights, but below sentinel/garbage values
	constexpr float kMaxValidCellHeight = 50000.0f;

	bool IsValidCellHeight(const float height)
	{
		// Cell records may use sentinel or garbage heights for absent water data
		return std::isfinite(height) &&
		       height != FLT_MIN &&
		       height != FLT_MAX &&
		       std::fabs(height) < kMaxValidCellHeight;
	}

	RE::TESWaterForm* LookupWaterForm(const RE::FormID formID)
	{
		if (!formID)
			return nullptr;

		auto* form = RE::TESWaterForm::LookupByID<RE::TESWaterForm>(formID);
		if (!form || form->formType != RE::FormType::Water)
			return nullptr;

		return form;
	}

	bool TryGetWorldSpaceCellBounds(const RE::TESWorldSpace* worldSpace, int32_t& minX, int32_t& minY, int32_t& maxX, int32_t& maxY, int32_t& width, int32_t& height)
	{
		if (!worldSpace)
			return false;

		UnifiedWaterBounds::CellBounds bounds;
		if (!UnifiedWaterBounds::TryCellBounds(worldSpace->minimumCoords.x, worldSpace->minimumCoords.y,
				worldSpace->maximumCoords.x, worldSpace->maximumCoords.y, bounds) ||
			!UnifiedWaterBounds::TryExtent(bounds.minX, bounds.maxX, UnifiedWaterBounds::MaxWorldspaceCells, width) ||
			!UnifiedWaterBounds::TryExtent(bounds.minY, bounds.maxY, UnifiedWaterBounds::MaxWorldspaceCells, height))
			return false;
		minX = bounds.minX;
		minY = bounds.minY;
		maxX = bounds.maxX;
		maxY = bounds.maxY;
		return true;
	}

	template <class T>
	T* ResolveWaterDataWorldSpace(T* worldSpace)
	{
		while (worldSpace && worldSpace->parentWorld && worldSpace->parentUseFlags.all(RE::TESWorldSpace::ParentUseFlag::kUseWaterData)) {
			worldSpace = worldSpace->parentWorld;
		}
		return worldSpace;
	}

	struct WorldSpaceCellBounds
	{
		int32_t minX = 0;
		int32_t minY = 0;
		int32_t maxX = 0;
		int32_t maxY = 0;
		int32_t width = 0;
		int32_t height = 0;
	};

	bool TryGetWorldSpaceCellBounds(const RE::TESWorldSpace* worldSpace, WorldSpaceCellBounds& bounds)
	{
		return TryGetWorldSpaceCellBounds(worldSpace, bounds.minX, bounds.minY, bounds.maxX, bounds.maxY, bounds.width, bounds.height);
	}
}

bool WaterCache::SetCurrentWorldSpace(const RE::TESWorldSpace* worldSpace)
{
	std::scoped_lock lock(currentCacheMutex);
	return SetCurrentWorldSpaceLocked(worldSpace);
}

bool WaterCache::SetCurrentWorldSpaceLocked(const RE::TESWorldSpace* worldSpace)
{
	auto clearCurrentCache = [this] {
		currentCache.reset();
		currentCacheSnapshot.reset();
		currentWorldSpaceForm = nullptr;
		currentWorldSpace.clear();
	};

	if (!worldSpace) {
		clearCurrentCache();
		return false;
	}

	worldSpace = ResolveWaterDataWorldSpace(worldSpace);
	const auto snap = std::atomic_load_explicit(&cacheMap, std::memory_order_acquire);
	if (!snap) {
		logger::error("[Unified Water] [Cache] Failed to get cache snapshot");
		clearCurrentCache();
		return false;
	}

	if (currentCache &&
		currentWorldSpaceForm == worldSpace) {
		if (const auto currentSnapshot = currentCacheSnapshot.lock(); currentSnapshot == snap) {
			return true;
		}
	}

	const auto newWorldSpace = worldSpace->GetFormEditorID();
	if (!newWorldSpace || !*newWorldSpace) {
		logger::error("[Unified Water] [Cache] WorldSpace has no EditorID");
		clearCurrentCache();
		return false;
	}

	std::string key{ newWorldSpace };

	const auto it = snap->find(key);
	if (it == snap->end()) {
		logger::error("[Unified Water] [Cache] Failed to get runtime cache for {}", key);
		clearCurrentCache();
		return false;
	}

	currentCache = it->second;
	currentCacheSnapshot = snap;
	currentWorldSpaceForm = worldSpace;
	currentWorldSpace = std::move(key);
	logger::debug("[Unified Water] [Cache] Runtime cache for {} activated", currentWorldSpace);

	return true;
}

WaterCache::InstructionResult WaterCache::GetInstructions(const RE::TESWorldSpace* worldSpace, const uint32_t lodLevel, const uint32_t x, const uint32_t y)
{
	std::scoped_lock lock(currentCacheMutex);

	if (!SetCurrentWorldSpaceLocked(worldSpace)) {
		const auto editorID = worldSpace ? worldSpace->GetFormEditorID() : nullptr;
		logger::error("[Unified Water] [Cache] Failed to set current cache to {} while getting instructions", editorID ? editorID : "<null>");
		return {};
	}

	InstructionResult result;
	result.cache = currentCache;
	result.instructions = currentCache->GetInstructions(lodLevel, x, y);
	return result;
}

std::vector<WaterCache::Instruction>* WaterCache::RuntimeCache::GetInstructions(const int32_t lodLevel, const int32_t x, const int32_t y)
{
	if (lodLevel <= 0)
		return nullptr;

	const auto lodIndex = std::countr_zero(static_cast<uint32_t>(lodLevel)) - 2;
	if (lodIndex < 0 || lodIndex >= instructions.size())
		return nullptr;

	auto& lodInstructions = instructions[lodIndex];

	const auto& bounds = header.bounds;
	int32_t lodCellX, lodCellY, lodMinX, lodMinY, lodMaxX, lodMaxY;
	GetLODCoords(lodLevel, x, y, lodCellX, lodCellY);
	GetLODCoords(lodLevel, bounds.minX, bounds.minY, lodMinX, lodMinY);
	GetLODCoords(lodLevel, bounds.maxX, bounds.maxY, lodMaxX, lodMaxY);
	const int32_t lodWidth = lodMaxX - lodMinX + 1;

	const auto lodCellIndex = (lodCellY - lodMinY) * lodWidth + lodCellX - lodMinX;
	if (lodCellIndex < 0 || lodCellIndex >= lodInstructions.size())
		return nullptr;

	return &lodInstructions[lodCellIndex];
}

void WaterCache::GenerateTamrielPrecache()
{
	// This function is strictly for developer use for building an offline pre-cache using sheson's SSE Terrain Tamriel Full Extend
	// which adds back missing terrain mesh data
	const auto tamriel = RE::TESForm::LookupByEditorID<RE::TESWorldSpace>("Tamriel");
	if (!tamriel) {
		logger::error("[Unified Water] [Cache] Failed to load Tamriel WorldSpace");
		return;
	}

	PreCache cache;
	WorldSpaceHeader& hdr = cache.header;
	hdr.bounds.minX = -96;
	hdr.bounds.minY = -96;
	hdr.bounds.maxX = 95;
	hdr.bounds.maxY = 96;
	hdr.width = cache.header.bounds.maxX - cache.header.bounds.minX + 1;
	hdr.height = cache.header.bounds.maxY - cache.header.bounds.minY + 1;
	hdr.dataCount = hdr.width * hdr.height;

	cache.heights.resize(hdr.dataCount);

	BuildPreCache(tamriel, cache);

	TryWriteCacheToFile("Tamriel_precache.wpc", hdr, cache.heights);
}

bool WaterCache::LoadOrGenerateCaches()
{
	if (!LoadCaches()) {
		logger::info("[Unified Water] [Cache] Could not load caches - regenerating...");
		return RegenerateCaches();
	}

	return true;
}

bool WaterCache::RegenerateCaches(CompletionCallback a_onComplete)
{
	if (async.running.load(std::memory_order_acquire)) {
		logger::warn("[Unified Water] [Cache] Build already running");
		return false;
	}

	CS_WATER_LOAD_SCOPE(watchdog, "clearing worldspace caches", "Virtual filesystem or file removal may be delayed");
	logger::info("[Unified Water] [Cache] Clearing and regenerating caches...");

	namespace fs = std::filesystem;
	const fs::path dir = Util::PathHelpers::GetUnifiedWaterCachePath();

	std::error_code ec;
	fs::create_directories(dir, ec);

	for (const auto& entry : fs::directory_iterator(dir, ec)) {
		if (ec)
			break;
		if (!entry.is_regular_file())
			continue;

		const auto& path = entry.path();
		if (path.extension() != ".wc")
			continue;
		std::error_code rec;
		fs::remove(path, rec);
		if (rec) {
			logger::warn("[Unified Water] [Cache] Failed to remove '{}': {}", path.string(), rec.message());
		}
	}

	return GenerateCaches(std::move(a_onComplete));
}

bool WaterCache::LoadCaches(bool a_requireComplete)
{
	CS_WATER_LOAD_SCOPE(watchdog, "loading worldspace caches", "Reading and validating cache files");
	const auto t0 = std::chrono::steady_clock::now();

	auto worldSpaces = GetValidWorldSpaces();

	auto newCacheMap = std::make_shared<CacheMap>();
	uint32_t unavailableCount = 0;

	for (auto& worldSpace : worldSpaces) {
		const auto editorID = worldSpace ? worldSpace->GetFormEditorID() : nullptr;
		if (!worldSpace || !editorID || !*editorID) {
			logger::warn("[Unified Water] [Cache] WorldSpace has no EditorID - skipping");
			continue;
		}

		std::string key{ editorID };

		if (newCacheMap->contains(key))
			continue;

		CS_WATER_LOAD_STEP(watchdog, "loading worldspace cache", key);
		DiskCache diskCache;
		const auto fileName = std::format("{}_cache.wc", key);
		if (!TryReadCacheFromFile(fileName, diskCache.header, diskCache.instructions)) {
			logger::info("[Unified Water] [Cache] Could not locate disk cache for {}", key);
			unavailableCount++;
			continue;
		}

		logger::debug("[Unified Water] [Cache] Loaded cache for {} - Bounds {},{}  {},{} - Instructions {}", editorID, diskCache.header.bounds.minX, diskCache.header.bounds.minY, diskCache.header.bounds.maxX, diskCache.header.bounds.maxY, diskCache.header.dataCount);

		auto newCache = std::make_unique<RuntimeCache>();
		if (!TryBuildRuntimeCache(diskCache, *newCache)) {
			logger::warn("[Unified Water] [Cache] Failed to build runtime cache for {}", key);
			unavailableCount++;
			continue;
		}

		newCacheMap->emplace(std::move(key), std::move(newCache));
	}

	if (unavailableCount) {
		logger::info("[Unified Water] [Cache] Loaded {} / {} worldspace caches ({} unavailable)", newCacheMap->size(), worldSpaces.size(), unavailableCount);
	}

	if (newCacheMap->empty()) {
		return false;
	}

	std::atomic_store_explicit(&cacheMap, std::const_pointer_cast<const CacheMap>(newCacheMap), std::memory_order_release);

	const auto t1 = std::chrono::steady_clock::now();
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
	logger::info("[Unified Water] [Cache] Caches loaded in {} ms", ms);

	return !a_requireComplete || unavailableCount == 0;
}

bool WaterCache::GenerateCaches(CompletionCallback a_onComplete)
{
	if (async.running.load()) {
		logger::warn("[Unified Water] [Cache] Build already running");
		return false;
	}

	CS_WATER_LOAD_SCOPE(watchdog, "preparing worldspace cache build", "Collecting worldspaces and creating cache workers");
	const auto worldSpaces = GetValidWorldSpaces();

	{
		namespace fs = std::filesystem;
		std::error_code ec;
		fs::create_directories(Util::PathHelpers::GetUnifiedWaterCachePath(), ec);
		if (ec) {
			logger::error("[Unified Water] [Cache] Failed to ensure output directory: {}", ec.message());
			return false;
		}
	}

	// Use P-core logical count on Intel hybrid CPUs; falls back to hardware_concurrency() on non-hybrid.
	const unsigned hw = Util::GetPerformanceCoreCount();
	const unsigned threads = std::max(1u, hw > 4 ? hw - 4 : (hw * 3) / 4);
	async.pool = std::make_unique<BS::thread_pool<>>(threads);

	async.failed.store(false);
	buildProgress.Start(static_cast<uint32_t>(worldSpaces.size()));
	async.running.store(true);
	CS_WATER_LOAD_STEP(watchdog, "building worldspace caches", "Background workers are active; individual operations identify worldspaces");

	logger::info("[Unified Water] [Cache] Starting async disk cache build for {} WorldSpaces on {} threads", buildProgress.total.load(), threads);

	try {
		for (auto& worldSpace : worldSpaces) {
			const auto* editorIDView = worldSpace ? worldSpace->GetFormEditorID() : nullptr;
			if (!worldSpace || !editorIDView || !*editorIDView) {
				logger::warn("[Unified Water] [Cache] WorldSpace has no EditorID - skipping");
				buildProgress.Done(true);
				continue;
			}

			std::string editorID{ editorIDView };
			async.pool->detach_task([this, worldSpace, editorID = std::move(editorID)] {
				CS_WATER_LOAD_SCOPE(worldWatchdog, "building worldspace cache", editorID);
				bool success = false;
				const auto finish = SKSE::stl::scope_exit([&] {
					if (!success)
						async.failed.store(true, std::memory_order_relaxed);
					buildProgress.Done(success);
				});
				try {
					DiskCache cache = {};
					const auto name = std::format("{}_cache.wc", editorID);
					if (BuildDiskCache(worldSpace, cache)) {
						CS_WATER_LOAD_STEP(worldWatchdog, "writing worldspace cache", editorID);
						success = TryWriteCacheToFile(name, cache.header, cache.instructions);
					}
					if (success)
						logger::debug("[Unified Water] [Cache] {} generation complete", editorID.c_str());
					else
						ReportCacheFailure(editorID, "Cache generation failed");
				} catch (const std::exception& error) {
					ReportCacheFailure(editorID, error.what());
				} catch (...) {
					ReportCacheFailure(editorID, "Unknown cache generation exception");
				}
			});
		}

		async.monitor = std::jthread([this, onComplete = std::move(a_onComplete) CS_WATER_LOAD_CAPTURE(watchdog)]() mutable {
			try {
				// Every task is queued before this monitor starts; the pool signals completion.
				if (async.pool)
					async.pool->wait();
				buildProgress.Stop();
				logger::info("[Unified Water] [Cache] Disk caches generated in {} ms  ({} / {} complete - {} failed)", buildProgress.ElapsedMs(), buildProgress.completed.load(), buildProgress.total.load(), buildProgress.failed.load());

				auto* taskInterface = SKSE::GetTaskInterface();
				if (!taskInterface)
					throw std::runtime_error("Game-thread cache publication is unavailable");

				CS_WATER_LOAD_STEP(watchdog, "queued cache publication", "Waiting for the game thread to publish completed caches");
				taskInterface->AddTask([this, onComplete CS_WATER_LOAD_CAPTURE(watchdog)]() mutable {
					const auto finish = SKSE::stl::scope_exit([this] { async.running.store(false, std::memory_order_release); });
					CS_WATER_LOAD_STEP(watchdog, "publishing worldspace caches", "Validating generated files and publishing runtime caches");
					try {
						const bool publishedCompletely = LoadCaches(true);
						if (!publishedCompletely) {
							async.failed.store(true, std::memory_order_release);
							logger::error("[Unified Water] [Cache] Generated caches could not be published completely");
						}
						if (!NotifyCacheCompletion(onComplete, publishedCompletely && !async.failed.load(std::memory_order_acquire)))
							async.failed.store(true, std::memory_order_release);
					} catch (const std::exception& error) {
						async.failed.store(true, std::memory_order_release);
						ReportCacheFailure("Publication failed", error.what());
						NotifyCacheCompletion(onComplete, false);
					} catch (...) {
						async.failed.store(true, std::memory_order_release);
						ReportCacheFailure("Publication failed", "Unknown exception");
						NotifyCacheCompletion(onComplete, false);
					}
				});
			} catch (const std::exception& error) {
				async.failed.store(true, std::memory_order_release);
				buildProgress.Stop();
				async.running.store(false, std::memory_order_release);
				ReportCacheFailure("Completion failed", error.what());
				NotifyCacheCompletion(onComplete, false);
			} catch (...) {
				async.failed.store(true, std::memory_order_release);
				buildProgress.Stop();
				async.running.store(false, std::memory_order_release);
				ReportCacheFailure("Completion failed", "Unknown exception");
				NotifyCacheCompletion(onComplete, false);
			}
		});
	} catch (const std::exception& error) {
		async.pool->wait();
		async.failed.store(true, std::memory_order_release);
		buildProgress.Stop();
		async.running.store(false, std::memory_order_release);
		ReportCacheFailure("Cache scheduling failed", error.what());
		return false;
	} catch (...) {
		async.pool->wait();
		async.failed.store(true, std::memory_order_release);
		buildProgress.Stop();
		async.running.store(false, std::memory_order_release);
		ReportCacheFailure("Cache scheduling failed", "Unknown exception");
		return false;
	}

	return true;
}

void WaterCache::BuildPreCache(RE::TESWorldSpace* worldSpace, PreCache& cache)
{
	const auto& hdr = cache.header;
	const auto& [minX, minY, maxX, maxY] = hdr.bounds;
	auto& heights = cache.heights;

	const auto files = worldSpace->sourceFiles.array;

	for (auto y = minY; y <= maxY; ++y) {
		for (auto x = minX; x <= maxX; ++x) {
			const int32_t idx = (y - minY) * hdr.width + x - minX;
			RE::FormID rawFormID;
			float landHeight, waterHeight;

			TryGetCellData(worldSpace, files, x, y, rawFormID, waterHeight, landHeight, false);
			heights[idx] = { landHeight, waterHeight };
		}
	}
}

bool WaterCache::BuildDiskCache(RE::TESWorldSpace* worldSpace, DiskCache& diskCache)
{
	const auto t0 = std::chrono::steady_clock::now();

	diskCache.header = {};
	diskCache.instructions = {};
	auto& hdr = diskCache.header;
	auto& [minX, minY, maxX, maxY] = diskCache.header.bounds;

	const auto editorID = worldSpace->editorID;

	bool hasPrecache = false;
	PreCache preCache;

	if (editorID == "Tamriel") {
		if (TryReadCacheFromFile("Tamriel_precache.wpc", preCache.header, preCache.heights)) {
			diskCache.header = preCache.header;
			hasPrecache = true;
		} else {
			logger::warn("[Unified Water] [Cache] Tamriel: Failed to load precache, falling back to generation");
		}
	}

	if (!hasPrecache) {
		WorldSpaceCellBounds bounds;
		if (!TryGetWorldSpaceCellBounds(worldSpace, bounds)) {
			logger::warn("[Unified Water] [Cache] {}: Invalid WorldSpace - skipping", editorID.c_str());
			diskCache = {};
			return false;
		}

		minX = bounds.minX;
		minY = bounds.minY;
		maxX = bounds.maxX;
		maxY = bounds.maxY;
		hdr.width = bounds.width;
		hdr.height = bounds.height;
	}
	hdr.dataCount = 0;

	logger::debug("[Unified Water] [Cache] {}: Building disk cache...", editorID.c_str());

	const auto files = worldSpace->sourceFiles.array;

	auto cellData = std::vector<CellData>(hdr.width * hdr.height);

	int32_t waterCellCount = 0;
	int32_t precacheFallbackCount = 0;
	int32_t skippedMissingCellDataCount = 0;
	int32_t skippedInvalidHeightCount = 0;
	int32_t skippedUnresolvedFormCount = 0;
	int32_t firstUnresolvedFormX = 0;
	int32_t firstUnresolvedFormY = 0;
	RE::FormID firstUnresolvedFormID = 0;

	for (auto y = minY; y <= maxY; ++y) {
		for (auto x = minX; x <= maxX; ++x) {
			const int32_t idx = (y - minY) * hdr.width + x - minX;

			RE::FormID formID = 0;
			float landHeight = FLT_MAX;
			float waterHeight = FLT_MAX;

			if (!TryGetCellData(worldSpace, files, x, y, formID, waterHeight, landHeight, true)) {
				if (!hasPrecache) {
					skippedMissingCellDataCount++;
					cellData[idx] = {};
					continue;
				}

				const auto precacheIdx = static_cast<size_t>(idx);
				if (precacheIdx >= preCache.heights.size()) {
					// Corrupt precache files can have headers that outlive their payload
					skippedMissingCellDataCount++;
					cellData[idx] = {};
					continue;
				}

				const auto [land, water] = preCache.heights[precacheIdx];
				landHeight = land;
				waterHeight = water;
				precacheFallbackCount++;
			}

			const bool validHeights = IsValidCellHeight(waterHeight) && IsValidCellHeight(landHeight);

			if (validHeights && waterHeight > landHeight) {
				if (!formID && worldSpace->worldWater)
					formID = worldSpace->worldWater->formID;  // Use default world water if no water form set
			} else {
				if (!validHeights)
					skippedInvalidHeightCount++;
				// Discard invalid tiles before they can generate floating water planes
				formID = 0;
			}

			const RE::FormID requestedFormID = formID;
			RE::TESWaterForm* form = LookupWaterForm(formID);

			if (!form && requestedFormID && worldSpace->worldWater && requestedFormID != worldSpace->worldWater->formID) {
				formID = worldSpace->worldWater->formID;
				form = LookupWaterForm(formID);
			}

			if (requestedFormID && !form) {
				if (!skippedUnresolvedFormCount) {
					firstUnresolvedFormX = x;
					firstUnresolvedFormY = y;
					firstUnresolvedFormID = requestedFormID;
				}
				skippedUnresolvedFormCount++;
				cellData[idx] = {};
				continue;
			}

			if (form)
				waterCellCount++;

			cellData[idx] = { landHeight, waterHeight, formID, form };
		}
	}

	if (skippedUnresolvedFormCount) {
		logger::warn("[Unified Water] [Cache] {}: Skipped {} cells due to unresolvable water forms (first at {},{} form {:08X})",
			editorID.c_str(), skippedUnresolvedFormCount, firstUnresolvedFormX, firstUnresolvedFormY, firstUnresolvedFormID);
	}

	if (precacheFallbackCount || skippedMissingCellDataCount || skippedInvalidHeightCount) {
		logger::debug("[Unified Water] [Cache] {}: {} cells used precache fallback, {} cells skipped due to missing data, {} cells skipped due to invalid heights",
			editorID.c_str(), precacheFallbackCount, skippedMissingCellDataCount, skippedInvalidHeightCount);
	}

	logger::debug("[Unified Water] [Cache] {}: Generating instructions for {} water cells...", editorID.c_str(), waterCellCount);

	int32_t instructionCount;
	GenerateInstructions(4, diskCache, cellData, instructionCount);
	logger::debug("[Unified Water] [Cache] {}: LOD4 - {} instructions generated", editorID.c_str(), instructionCount);

	GenerateInstructions(8, diskCache, cellData, instructionCount);
	logger::debug("[Unified Water] [Cache] {}: LOD8 - {} instructions generated", editorID.c_str(), instructionCount);

	GenerateInstructions(16, diskCache, cellData, instructionCount);
	logger::debug("[Unified Water] [Cache] {}: LOD16 - {} instructions generated", editorID.c_str(), instructionCount);

	GenerateInstructions(32, diskCache, cellData, instructionCount);
	logger::debug("[Unified Water] [Cache] {}: LOD32 - {} instructions generated", editorID.c_str(), instructionCount);

	diskCache.header.dataCount = static_cast<int32_t>(diskCache.instructions.size());

	const auto t1 = std::chrono::steady_clock::now();
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
	logger::info("[Unified Water] [Cache] {}: Cache generated in {} ms", worldSpace->GetFormEditorID(), ms);
	return true;
}

void WaterCache::GenerateInstructions(const int32_t lodLevel, DiskCache& diskCache, const std::vector<CellData>& cellData, int32_t& instructionCount)
{
	instructionCount = 0;
	const auto& hdr = diskCache.header;
	const auto& [minX, minY, maxX, maxY] = hdr.bounds;
	int32_t lodMinX, lodMinY, lodMaxX, lodMaxY;
	GetLODCoords(lodLevel, minX, minY, lodMinX, lodMinY);
	GetLODCoords(lodLevel, maxX, maxY, lodMaxX, lodMaxY);

	auto& instructions = diskCache.instructions;
	instructions.reserve(lodLevel == 4 ? cellData.size() : cellData.size() / 5);
	std::vector<bool> processed(lodLevel * lodLevel);

	// Loop over all lod chunks
	for (int32_t lodY = lodMinY; lodY <= lodMaxY; ++lodY) {
		for (int32_t lodX = lodMinX; lodX <= lodMaxX; ++lodX) {
			// Chunk base coordinates
			const int32_t baseX = lodX * lodLevel - minX;
			const int32_t baseY = lodY * lodLevel - minY;

			int32_t cellsRemaining = lodLevel * lodLevel;
			std::ranges::fill(processed, false);

			// Loop over all cells within the chunk
			for (int32_t localY = 0; localY < lodLevel; ++localY) {
				for (int32_t localX = 0; localX < lodLevel; ++localX) {
					const size_t localIndex = localY * lodLevel + localX;
					// Skip any processed cells
					if (processed[localIndex])
						continue;

					// Array relative cell coordinates
					const int32_t cellX = baseX + localX;
					const int32_t cellY = baseY + localY;

					// Skip any cells outside the map
					if (cellX < 0 || cellX >= hdr.width || cellY < 0 || cellY >= hdr.height) {
						processed[localIndex] = true;
						cellsRemaining--;
						continue;
					}

					const int32_t cellIndex = cellY * hdr.width + cellX;
					const auto& [heights, formID, form] = cellData[cellIndex];

					// Skip any cells without water
					if (!form) {
						processed[localIndex] = true;
						cellsRemaining--;
						continue;
					}

					// Neighbouring cells must match target values to merge
					const float targetHeight = heights.water;
					const auto targetType = formID;
					const uint8_t targetFlags = form->flags.underlying();

					int32_t size = 1;
					int32_t maxSize = 1;
					if (lodLevel > 4) {
						// For LOD 4 we don't want combined meshes, they need to be toggled off as real cells load
						// For others, size can only grow to what's left in the chunk or the maximum map dimensions
						maxSize = std::min(lodLevel - localX, lodLevel - localY);
						maxSize = std::min(maxSize, hdr.width - cellX);
						maxSize = std::min(maxSize, hdr.height - cellY);
					}

					// Try to grow to the largest square possible starting at localX/localY
					for (int32_t candidateSize = 2; candidateSize <= maxSize; ++candidateSize) {
						bool failed = false;

						// Check new top row
						const int32_t newRowY = localY + candidateSize - 1;
						for (int32_t dx = 0; dx < candidateSize; ++dx) {
							const int32_t rx = baseX + (localX + dx);
							const int32_t ry = baseY + newRowY;
							const int32_t idx = ry * hdr.width + rx;
							const int32_t cLocalIdx = newRowY * lodLevel + localX + dx;
							const auto& [cHeights, cFormID, cForm] = cellData[idx];
							if (processed[cLocalIdx] || !cForm || cHeights.water != targetHeight || cFormID != targetType || cForm->flags.underlying() != targetFlags) {
								failed = true;
								break;
							}
						}

						if (failed)
							break;

						// Check new right column, excluding the corner already checked above
						const int32_t newColX = localX + candidateSize - 1;
						for (int32_t dy = 0; dy < candidateSize - 1; ++dy) {
							const int32_t rx = baseX + newColX;
							const int32_t ry = baseY + (localY + dy);
							const int32_t idx = ry * hdr.width + rx;
							const int32_t cLocalIdx = (localY + dy) * lodLevel + newColX;
							const auto& [cHeights, cFormID, cForm] = cellData[idx];
							if (processed[cLocalIdx] || !cForm || cHeights.water != targetHeight || cFormID != targetType || cForm->flags.underlying() != targetFlags) {
								failed = true;
								break;
							}
						}

						if (failed)
							break;

						// Success for this candidate size
						size = candidateSize;
					}

					// Mark all cells within this group as processed
					for (int32_t yy = localY; yy < localY + size; ++yy) {
						for (int32_t xx = localX; xx < localX + size; ++xx) {
							processed[yy * lodLevel + xx] = true;
						}
					}
					cellsRemaining -= size * size;
					instructionCount++;

					Instruction instruction;
					instruction.lodLevel = lodLevel;
					instruction.form.id = formID;
					// Convert back to game cell coords
					instruction.x = cellX + minX;
					instruction.y = cellY + minY;
					instruction.size = size;
					instruction.waterHeight = targetHeight;

					// Add new instruction to list
					instructions.push_back(instruction);

					if (cellsRemaining <= 0)
						break;
				}

				if (cellsRemaining <= 0)
					break;
			}
		}
	}
}

bool WaterCache::TryBuildRuntimeCache(const DiskCache& diskCache, RuntimeCache& cache)
{
	// For LOD4, 8, 16 and 32
	cache.instructions = std::vector<std::vector<std::vector<Instruction>>>(4);

	const auto& hdr = diskCache.header;
	const auto& [minX, minY, maxX, maxY] = hdr.bounds;

	cache.header = hdr;

	int32_t diskReadIndex = 0;
	int32_t skippedInvalidInstructionCount = 0;
	int32_t skippedUnresolvedFormCount = 0;

	for (int32_t lodLevelIdx = 0; lodLevelIdx < 4; ++lodLevelIdx) {
		auto& lodInstructions = cache.instructions[lodLevelIdx];

		const int32_t lodLevel = 1 << (lodLevelIdx + 2);
		int32_t lodMinX, lodMinY, lodMaxX, lodMaxY;
		GetLODCoords(lodLevel, minX, minY, lodMinX, lodMinY);
		GetLODCoords(lodLevel, maxX, maxY, lodMaxX, lodMaxY);
		const int32_t lodWidth = lodMaxX - lodMinX + 1;
		const int32_t lodHeight = lodMaxY - lodMinY + 1;

		lodInstructions.resize(lodWidth * lodHeight);

		while (diskReadIndex < diskCache.instructions.size()) {
			auto instruction = diskCache.instructions[diskReadIndex];
			if (instruction.lodLevel != static_cast<uint32_t>(lodLevel))
				break;

			if (!IsValidCellHeight(instruction.waterHeight)) {
				// Keep old or malformed disk caches from restoring bad water tiles
				skippedInvalidInstructionCount++;
				diskReadIndex++;
				continue;
			}

			int32_t lodX, lodY;
			GetLODCoords(lodLevel, instruction.x, instruction.y, lodX, lodY);
			lodX -= lodMinX;
			lodY -= lodMinY;

			if (lodX < 0 || lodY < 0 || lodX >= lodWidth || lodY >= lodHeight) {
				logger::warn("[Unified Water] [Cache] Skipping out-of-bounds LOD{} instruction at {},{}", lodLevel, instruction.x, instruction.y);
				diskReadIndex++;
				continue;
			}

			instruction.form.ptr = LookupWaterForm(instruction.form.id);
			if (!instruction.form.ptr) {
				if (!skippedUnresolvedFormCount) {
					logger::warn("[Unified Water] [Cache] Failed to load WaterForm {:08X} at LOD{} cell {},{} - skipping instruction",
						instruction.form.id, lodLevel, instruction.x, instruction.y);
				}
				skippedUnresolvedFormCount++;
				diskReadIndex++;
				continue;
			}

			if (!instruction.form.ptr->IsInitialized()) {
				logger::warn("[Unified Water] [Cache] WaterForm {:08X} is not initialized", instruction.form.id);
				instruction.form.ptr->InitItemImpl();
			}

			lodInstructions[lodY * lodWidth + lodX].push_back(instruction);

			diskReadIndex++;
		}
	}

	if (skippedInvalidInstructionCount) {
		logger::debug("[Unified Water] [Cache] Skipped {} cached instructions with invalid water heights", skippedInvalidInstructionCount);
	}

	if (skippedUnresolvedFormCount > 1) {
		logger::warn("[Unified Water] [Cache] Skipped {} cached instructions with unresolvable water forms", skippedUnresolvedFormCount);
	}

	return true;
}

std::vector<RE::TESWorldSpace*> WaterCache::GetValidWorldSpaces()
{
	auto worldSpaces = RE::TESDataHandler::GetSingleton()->GetFormArray<RE::TESWorldSpace>();
	auto validWorldSpaces = std::vector<RE::TESWorldSpace*>();
	validWorldSpaces.reserve(worldSpaces.size());

	std::unordered_set<RE::TESWorldSpace*> seenWorldSpaces;
	seenWorldSpaces.reserve(worldSpaces.size());

	for (auto& worldSpace : worldSpaces) {
		worldSpace = ResolveWaterDataWorldSpace(worldSpace);

		if (!worldSpace || !worldSpace->worldWater)
			continue;

		if (!seenWorldSpaces.insert(worldSpace).second)
			continue;

		WorldSpaceCellBounds bounds;
		if (!TryGetWorldSpaceCellBounds(worldSpace, bounds)) {
			const auto editorID = worldSpace->GetFormEditorID();
			logger::debug("[Unified Water] [Cache] Skipping invalid WorldSpace {}", editorID ? editorID : "<null>");
			continue;
		}

		validWorldSpaces.push_back(worldSpace);
	}

	return validWorldSpaces;
}

void WaterCache::GetLODCoords(const int32_t lodLevel, const int32_t x, const int32_t y, int32_t& outX, int32_t& outY)
{
	outX = x >= 0 ? x / lodLevel : (x - (lodLevel - 1)) / lodLevel;
	outY = y >= 0 ? y / lodLevel : (y - (lodLevel - 1)) / lodLevel;
}

bool WaterCache::TryGetCellData(RE::TESWorldSpace* worldSpace, RE::TESFileArray* files, const int32_t x, const int32_t y, RE::FormID& outFormID, float& outWaterHeight, float& outLandHeight, bool resolveFormID)
{
	outFormID = 0;
	outWaterHeight = FLT_MAX;
	outLandHeight = FLT_MAX;

	if (!worldSpace || !files || files->empty())
		return false;

	const auto size = static_cast<int32_t>(files->size());
	const auto arrayData = files->data();
	if (!arrayData)
		return false;

	auto duplicateFile = [arrayData](const int32_t index) -> RE::TESFile* {
		const auto source = arrayData[index];
		return source ? source->Duplicate() : nullptr;
	};

	int32_t fileIndex = size - 1;
	RE::TESFile* file = duplicateFile(fileIndex);
	bool foundWaterData = false;
	bool foundLandData = false;

	// Search through the files in reverse load order to find the cell and read the water height and waterForm FormID
	do {
		if (file && file->SeekCell(worldSpace, x, y)) {
			float waterHeight = FLT_MAX;
			RE::FormID formID = 0;
			if (ReadWaterData(file, waterHeight, formID)) {
				outWaterHeight = waterHeight;
				outFormID = formID;
				foundWaterData = true;
				break;
			}
		}
		file = --fileIndex >= 0 ? duplicateFile(fileIndex) : nullptr;
	} while (fileIndex >= 0);

	if (resolveFormID && outFormID && file)
		outFormID = file->GetRuntimeFormID(outFormID);

	// Continue searching from the previous file to find the original record for the cell, this always has the landscape data - extract land height
	do {
		if (file && file->SeekCell(worldSpace, x, y) && file->SeekLandscapeForCurrentCell()) {
			float landHeight = FLT_MAX;
			if (ReadMinLandHeightData(file, landHeight)) {
				outLandHeight = landHeight;
				foundLandData = true;
				break;
			}
		}
		file = --fileIndex >= 0 ? duplicateFile(fileIndex) : nullptr;
	} while (fileIndex >= 0);

	if (!foundWaterData || !foundLandData) {
		outFormID = 0;
		outWaterHeight = FLT_MIN;
		outLandHeight = 0;
		return false;
	}

	if (outWaterHeight == FLT_MAX)
		outWaterHeight = worldSpace->defaultWaterHeight;
	if (outLandHeight == FLT_MAX)
		outLandHeight = worldSpace->defaultLandHeight;

	return foundWaterData && foundLandData;
}

bool WaterCache::ReadWaterData(RE::TESFile* file, float& waterHeight, RE::FormID& formID)
{
	if (!file->SeekNextSubrecordType(Util::FCC("XCLW")))
		return true;

	if (!file->ReadData(&waterHeight, static_cast<std::uint32_t>(sizeof(waterHeight))))
		return false;
	if (file->isBigEndian)
		waterHeight = std::bit_cast<float>(_byteswap_ulong(std::bit_cast<uint32_t>(waterHeight)));

	if (!file->SeekNextSubrecordType(Util::FCC("XCWT")))
		return true;

	if (!file->ReadData(&formID, static_cast<std::uint32_t>(sizeof(formID))))
		return false;
	if (file->isBigEndian)
		formID = _byteswap_ulong(formID);

	return true;
}

bool WaterCache::ReadMinLandHeightData(RE::TESFile* file, float& minHeight)
{
	if (!file->SeekNextSubrecordType(Util::FCC("VHGT")))
		return true;

	struct VHGTData
	{
		float offset;
		int8_t deltas[1089];
		byte padding[3];
	};
	static_assert(sizeof(VHGTData) == 1096);
	VHGTData data{};

	if (!file->ReadData(&data, static_cast<std::uint32_t>(sizeof(data))))
		return false;

	float offset = data.offset;
	if (file->isBigEndian)
		offset = std::bit_cast<float>(_byteswap_ulong(std::bit_cast<std::uint32_t>(offset)));

	for (size_t y = 0; y < 33; y++) {
		float rowOffset = 0;
		offset += static_cast<float>(data.deltas[y * 33]);

		for (size_t x = 0; x < 33; x++) {
			const size_t index = y * 33 + x;

			if (x != 0)
				rowOffset += static_cast<float>(data.deltas[index]);

			const float height = (rowOffset + offset) * 8.0f;
			minHeight = std::min(height, minHeight);
		}
	}

	return true;
}

template <typename T>
bool WaterCache::TryWriteCacheToFile(const std::string& name, const WorldSpaceHeader& header, const std::vector<T>& vec)
{
	namespace fs = std::filesystem;
	const fs::path path = Util::PathHelpers::GetUnifiedWaterCachePath() / name;

	std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
	if (!ofs) {
		logger::error("[Unified Water] [Cache] Failed to open '{}' for writing", path.string());
		return false;
	}

	ofs.write(reinterpret_cast<const char*>(&header), sizeof(header));
	ofs.write(reinterpret_cast<const char*>(vec.data()), vec.size() * sizeof(T));

	if (!ofs.good()) {
		logger::error("[Unified Water] [Cache] Failed to write cache '{}'", path.string());
		return false;
	}
	return true;
}

template <typename T>
bool WaterCache::TryReadCacheFromFile(const std::string& name, WorldSpaceHeader& header, std::vector<T>& vec)
{
	namespace fs = std::filesystem;
	const fs::path path = Util::PathHelpers::GetUnifiedWaterCachePath() / name;
	std::error_code error;
	if (!fs::exists(path, error)) {
		if (error)
			logger::error("[Unified Water] [Cache] Cannot inspect '{}': {}", path.string(), error.message());
		return false;
	}

	std::ifstream ifs(path, std::ios::binary | std::ios::ate);
	if (!ifs) {
		logger::error("[Unified Water] [Cache] Failed to open '{}' for reading", path.string());
		return false;
	}

	// Size and payload must come from the same opened file, before allocating from its header.
	const std::streamoff fileSize = ifs.tellg();
	if (fileSize < static_cast<std::streamoff>(sizeof(WorldSpaceHeader))) {
		logger::error("[Unified Water] [Cache] Missing or unreadable header for '{}'", path.string());
		return false;
	}
	ifs.seekg(0, std::ios::beg);
	WorldSpaceHeader candidateHeader{};
	ifs.read(reinterpret_cast<char*>(&candidateHeader), sizeof(candidateHeader));
	if (!ifs || candidateHeader.label != Util::FCC("WTCH") || candidateHeader.dataCount < 0) {
		logger::error("[Unified Water] [Cache] Invalid or corrupt header for '{}'", path.string());
		return false;
	}

	const auto count = static_cast<std::uintmax_t>(candidateHeader.dataCount);
	const auto payloadBytes = static_cast<std::uintmax_t>(fileSize) - sizeof(candidateHeader);
	if (count > payloadBytes / sizeof(T) || count > vec.max_size() ||
		count > static_cast<std::uintmax_t>((std::numeric_limits<std::streamsize>::max)()) / sizeof(T)) {
		logger::error("[Unified Water] [Cache] Payload size mismatch for '{}'", path.string());
		return false;
	}

	std::vector<T> candidate;
	try {
		candidate.resize(static_cast<std::size_t>(count));
	} catch (const std::bad_alloc& exception) {
		logger::error("[Unified Water] [Cache] Cannot allocate payload for '{}': {}", path.string(), exception.what());
		return false;
	}
	if (!candidate.empty()) {
		ifs.read(reinterpret_cast<char*>(candidate.data()), static_cast<std::streamsize>(count * sizeof(T)));
		if (!ifs.good()) {
			logger::error("[Unified Water] [Cache] Failed to read payload for '{}'", path.string());
			return false;
		}
	}
	header = candidateHeader;
	vec = std::move(candidate);
	return true;
}
