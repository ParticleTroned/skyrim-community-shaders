#include "Flowmap.h"

#include "CellBounds.h"
#include "FlowmapLayout.h"

#include "Utils/D3DContextProtection.h"
#include "Utils/DdsResource.h"
#include "Utils/FileSystem.h"
#include "Utils/RendererContextAccess.h"
#include "Utils/ResourceName.h"
#include "Utils/StringUtils.h"
#include <DDSTextureLoader.h>
#include <DirectXTex.h>
#include <algorithm>
#include <nlohmann/json.hpp>
#include <vector>

bool Flowmap::IsValid() const
{
	return width > 0 && height > 0 && flowmapTex && flowmapTex->rendererTexture &&
	       flowmapTex->rendererTexture->texture && flowmapTex->rendererTexture->resourceView;
}

bool Flowmap::TryGetFlowmap(RE::NiPointer<RE::NiSourceTexture>& outFlowmapTex) const
{
	if (!IsValid())
		return false;

	outFlowmapTex = this->flowmapTex;
	return true;
}

namespace
{
	constexpr unsigned kSelectionSchemaVersion = 1;
	constexpr std::size_t kMaxSelectionBytes = 1024;

	std::filesystem::path FlowmapDirectory()
	{
		return Util::PathHelpers::GetDataPath() / "textures" / "water" / "flowmaps";
	}

	std::filesystem::path SelectionPath()
	{
		return Util::PathHelpers::GetCommunityShaderPath() / "UWFlowmap.json";
	}
}

bool Flowmap::LoadOrGenerateFlowmap(bool useMips)
{
	if (!LoadFlowmap()) {
		logger::info("[Unified Water] [Flowmap] Could not load flowmap - regenerating...");
		return RegenerateAndLoadFlowmap(useMips);
	}

	return true;
}

bool Flowmap::RegenerateAndLoadFlowmap(bool useMips)
{
	std::filesystem::path generatedPath;
	if (!GenerateFlowmap(useMips, generatedPath)) {
		logger::error("[Unified Water] [Flowmap] Failed to generate flowmap");
		return false;
	}

	// Virtual filesystem enumeration may lag or change filename casing.
	// Load the exact producer path without discarding the active map.
	if (!LoadFlowmap(generatedPath)) {
		logger::error("[Unified Water] [Flowmap] Failed to load generated flowmap '{}'; retaining the previous map", generatedPath.string());
		return false;
	}

	// Retain older files unless the next launch can identify the validated replacement.
	std::vector<std::filesystem::path> cachedPaths;
	if (SaveSelection(generatedPath) && FindFlowmaps(cachedPaths)) {
		const auto generatedName = Util::ToLowerAscii(generatedPath.filename().string());
		for (const auto& path : cachedPaths) {
			if (Util::ToLowerAscii(path.filename().string()) == generatedName)
				continue;
			std::error_code ec;
			std::filesystem::remove(path, ec);
			if (ec)
				logger::warn("[Unified Water] [Flowmap] Cannot remove obsolete cache '{}': {}", path.string(), ec.message());
		}
	}
	logger::debug("[Unified Water] [Flowmap] Flowmap regenerated and loaded");
	return true;
}

bool Flowmap::FindFlowmaps(std::vector<std::filesystem::path>& paths)
{
	namespace fs = std::filesystem;
	const fs::path dir = FlowmapDirectory();
	std::error_code ec;
	fs::directory_iterator entry(dir, ec);
	const fs::directory_iterator end;
	for (; !ec && entry != end; entry.increment(ec)) {
		if (!WaterFlowmapLayout::ParseFilename(entry->path().filename().string()))
			continue;
		if (entry->is_regular_file(ec))
			paths.push_back(entry->path());
		if (ec)
			break;
	}
	if (ec) {
		logger::warn("[Unified Water] [Flowmap] Cannot enumerate '{}': {}", dir.string(), ec.message());
		return false;
	}
	return true;
}

bool Flowmap::LoadFlowmap()
{
	nlohmann::json selection;
	std::string error;
	const auto read = Util::FileHelpers::ReadJsonFile(SelectionPath(), selection, error, kMaxSelectionBytes);
	if (read == Util::FileHelpers::JsonFileReadResult::Success) {
		const auto schema = selection.find("schema");
		const auto identity = selection.find("identity");
		const auto filename = selection.find("filename");
		if (selection.is_object() && schema != selection.end() && schema->is_number_unsigned() && *schema == kSelectionSchemaVersion &&
			identity != selection.end() && identity->is_number_unsigned() && *identity == cacheIdentity &&
			filename != selection.end() && filename->is_string()) {
			const auto& name = filename->get_ref<const std::string&>();
			if (WaterFlowmapLayout::ParseFilename(name))
				return LoadFlowmap(FlowmapDirectory() / name);
		}
		logger::warn("[Unified Water] [Flowmap] Cached selection is invalid or belongs to a different load order");
		return false;
	}
	if (read == Util::FileHelpers::JsonFileReadResult::Error) {
		logger::warn("[Unified Water] [Flowmap] Cannot read cached selection: {}", error);
		return false;
	}

	std::vector<std::filesystem::path> candidates;
	if (!FindFlowmaps(candidates))
		return false;
	// Timestamps cannot establish which retained cache matches the current data.
	if (candidates.size() != 1) {
		logger::warn("[Unified Water] [Flowmap] Expected one cached flowmap, found {}; regeneration required", candidates.size());
		return false;
	}
	if (!LoadFlowmap(candidates.front()))
		return false;
	SaveSelection(candidates.front());
	return true;
}

bool Flowmap::SaveSelection(const std::filesystem::path& path) const
{
	const nlohmann::json selection{ { "schema", kSelectionSchemaVersion }, { "identity", cacheIdentity }, { "filename", path.filename().string() } };
	std::string error;
	if (!Util::FileHelpers::WriteTextFileAtomic(SelectionPath(), selection.dump(), error, false)) {
		logger::warn("[Unified Water] [Flowmap] Cannot persist cached selection; retaining older maps: {}", error);
		return false;
	}
	return true;
}

bool Flowmap::LoadFlowmap(const std::filesystem::path& file)
{
	const auto layout = WaterFlowmapLayout::ParseFilename(file.filename().string());
	if (!layout) {
		logger::error("[Unified Water] [Flowmap] Invalid file name '{}'", file.string());
		return false;
	}

	DirectX::TexMetadata metadata{};
	if (FAILED(DirectX::GetMetadataFromDDSFile(file.c_str(), DirectX::DDS_FLAGS_NONE, metadata)) ||
		metadata.dimension != DirectX::TEX_DIMENSION_TEXTURE2D || metadata.arraySize != 1 || metadata.IsCubemap() ||
		metadata.width != static_cast<std::size_t>(layout->width) * UnifiedWaterBounds::FlowTilePixels ||
		metadata.height != static_cast<std::size_t>(layout->height) * UnifiedWaterBounds::FlowTilePixels ||
		metadata.format != DXGI_FORMAT_B8G8R8A8_UNORM || metadata.mipLevels == 0 || metadata.mipLevels > WaterFlowmapLayout::MipCount) {
		logger::error("[Unified Water] [Flowmap] DDS metadata does not match the generated atlas layout: {}", file.string());
		return false;
	}

	auto path = std::format(R"(textures\water\flowmaps\{})", file.filename().string());
	RE::NiPointer<RE::NiTexture> tex;
	RE::BSShaderManager::GetTexture(path.c_str(), true, tex, false);
	if (!tex || tex->GetRTTI() != globals::rtti::NiSourceTextureRTTI.get()) {
		logger::error("[Unified Water] [Flowmap] Failed to load flowmap from {}", path);
		return false;
	}

	const auto sourceTex = static_cast<RE::NiSourceTexture*>(tex.get());
	if (!sourceTex->rendererTexture || !sourceTex->rendererTexture->texture || !sourceTex->rendererTexture->resourceView) {
		logger::error("[Unified Water] [Flowmap] Flowmap texture or view invalid: {}", path);
		return false;
	}

	D3D11_RESOURCE_DIMENSION resourceDimension;
	REX::W32::AsReal(sourceTex->rendererTexture->texture)->GetType(&resourceDimension);
	if (resourceDimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
		logger::error("[Unified Water] [Flowmap] Resource is not a 2D texture: {}", path);
		return false;
	}
	D3D11_TEXTURE2D_DESC desc;
	static_cast<ID3D11Texture2D*>(REX::W32::AsReal(sourceTex->rendererTexture->texture))->GetDesc(&desc);
	if (!WaterFlowmapLayout::MatchesTexture(desc.Width, desc.Height, *layout) ||
		desc.ArraySize != 1 || desc.SampleDesc.Count != 1 || desc.MipLevels == 0 || desc.MipLevels > WaterFlowmapLayout::MipCount) {
		logger::error("[Unified Water] [Flowmap] Texture size/type does not match cell dimensions: {} ({}x{}, cells {}x{})", path, desc.Width, desc.Height, layout->width, layout->height);
		return false;
	}

	D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc;
	REX::W32::AsReal(sourceTex->rendererTexture->resourceView)->GetDesc(&viewDesc);
	if (viewDesc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || viewDesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
		viewDesc.Texture2D.MostDetailedMip >= desc.MipLevels || viewDesc.Texture2D.MipLevels == 0 ||
		(viewDesc.Texture2D.MipLevels != UINT32_MAX && viewDesc.Texture2D.MipLevels > desc.MipLevels - viewDesc.Texture2D.MostDetailedMip)) {
		logger::error("[Unified Water] [Flowmap] Texture view format or mip range is invalid: {}", path);
		return false;
	}

	// Publish dimensions and texture only after the entire replacement validates.
	flowmapTex = RE::NiPointer(sourceTex);
	width = layout->width;
	height = layout->height;
	offsetX = layout->offsetX;
	offsetY = layout->offsetY;
	invWidth = 1.0f / static_cast<float>(width);
	invHeight = 1.0f / static_cast<float>(height);

	logger::debug("[Unified Water] [Flowmap] Flowmap loaded from {}", file.string());
	return true;
}

bool Flowmap::GenerateFlowmap(bool useMips, std::filesystem::path& generatedPath)
{
	static_assert(WaterFlowmapLayout::MaxCells * UnifiedWaterBounds::FlowTilePixels == D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION);
	const auto t0 = std::chrono::steady_clock::now();

	auto dvc = globals::d3d::device;
	auto ctx = globals::d3d::context;
	if (!dvc || !ctx) {
		logger::error("[Unified Water] [Flowmap] D3D device/context not available");
		return false;
	}

	winrt::com_ptr<ID3D11DeviceContext> deferredCtx;
	if (FAILED(dvc->CreateDeferredContext(0, deferredCtx.put()))) {
		logger::error("[Unified Water] [Flowmap] Failed to create deferred context");
		return false;
	}

	{
		// Context getters require the same ownership as rendering.
		const Util::RendererOwnership ownership(Util::GetRendererContextLock(globals::game::renderer, ctx), true);
		if (!ownership) {
			logger::error("[Unified Water] [Flowmap] Renderer ownership is unavailable");
			return false;
		}
		if (FAILED(Util::ValidateImmediateContext(ctx))) {
			logger::error("[Unified Water] [Flowmap] Immediate context is not eligible for shared access");
			return false;
		}
	}

	const auto tamriel = RE::TESForm::LookupByEditorID<RE::TESWorldSpace>("Tamriel");
	if (!tamriel) {
		logger::error("[Unified Water] [Flowmap] Failed to load Tamriel WorldSpace");
		return false;
	}

	UnifiedWaterBounds::CellBounds bounds;
	if (!UnifiedWaterBounds::TryCellBounds(tamriel->minimumCoords.x, tamriel->minimumCoords.y,
			tamriel->maximumCoords.x, tamriel->maximumCoords.y, bounds)) {
		logger::error("[Unified Water] [Flowmap] Invalid Tamriel coordinates; retaining the previous map");
		return false;
	}
	bool clamped = false;
	if (!UnifiedWaterBounds::ClampFlowScanBounds(bounds, clamped)) {
		logger::error("[Unified Water] [Flowmap] Tamriel bounds have no supported flow cells; retaining the previous map");
		return false;
	}
	if (clamped)
		logger::warn("[Unified Water] [Flowmap] Tamriel flow scan clamped to ({}, {}) through ({}, {}) exclusive; source tiles outside this range are ignored",
			bounds.minX, bounds.minY, bounds.maxX, bounds.maxY);
	const auto [worldMinX, worldMinY, worldMaxX, worldMaxY] = bounds;
	constexpr int32_t maxMapCells = WaterFlowmapLayout::MaxCells;

	struct FlowCell
	{
		int32_t x;
		int32_t y;
		winrt::com_ptr<ID3D11Texture2D> tex;
	};

	int32_t mapMinX = INT_MAX;
	int32_t mapMinY = INT_MAX;
	int32_t mapMaxX = INT_MIN;
	int32_t mapMaxY = INT_MIN;

	auto cells = std::vector<FlowCell>();
	cells.reserve(1024);
	const Util::DDSResourceLimits sourceLimits{
		.maxBytes = WaterFlowmapLayout::MaxSourceFileBytes,
		.requiredWidth = UnifiedWaterBounds::FlowTilePixels,
		.requiredHeight = UnifiedWaterBounds::FlowTilePixels,
		.minMipLevels = useMips ? WaterFlowmapLayout::MipCount : 1,
		.maxMipLevels = WaterFlowmapLayout::SourceMipCount
	};

	{
		for (auto y = worldMinY; y < worldMaxY; ++y) {
			for (auto x = worldMinX; x < worldMaxX; ++x) {
				auto path = std::format(R"(Textures\Water\skyrim.esm\flow.{}.{}.dds)", x, y);
				DirectX::ScratchImage src;
				auto hr = Util::LoadDDSImageFromResource(path.c_str(), src, sourceLimits);
				if (FAILED(hr)) {
					if (hr != HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND))
						logger::warn("[Unified Water] [Flowmap] Flow texture at {},{} is invalid or unreadable (hr={:08X})", x, y, static_cast<uint32_t>(hr));
					continue;
				}

				const auto& meta = src.GetMetadata();
				DirectX::ScratchImage conv;
				if (DirectX::IsCompressed(meta.format)) {
					hr = DirectX::Decompress(src.GetImages(), src.GetImageCount(), src.GetMetadata(), DXGI_FORMAT_B8G8R8A8_UNORM, conv);
					if (FAILED(hr)) {
						logger::warn("[Unified Water] [Flowmap] Flow texture at {},{} failed to decompress", x, y);
						continue;
					}
				} else if (meta.format != DXGI_FORMAT_B8G8R8A8_UNORM) {
					hr = DirectX::Convert(src.GetImages(), src.GetImageCount(), src.GetMetadata(), DXGI_FORMAT_B8G8R8A8_UNORM, DirectX::TEX_FILTER_DEFAULT, 0.0f, conv);
					if (FAILED(hr)) {
						logger::warn("[Unified Water] [Flowmap] Flow texture at {},{} failed to convert to the correct format", x, y);
						continue;
					}
				} else {
					conv = std::move(src);
				}

				int32_t candidateWidth, candidateHeight;
				if (!UnifiedWaterBounds::TryExtent(std::min(mapMinX, x), std::max(mapMaxX, x), maxMapCells, candidateWidth) ||
					!UnifiedWaterBounds::TryExtent(std::min(mapMinY, y), std::max(mapMaxY, y), maxMapCells, candidateHeight)) {
					logger::error("[Unified Water] [Flowmap] Source coverage exceeds the D3D11 atlas limit; retaining the previous map");
					return false;
				}

				winrt::com_ptr<ID3D11Resource> res;
				hr = DirectX::CreateTexture(dvc, conv.GetImages(), conv.GetImageCount(), conv.GetMetadata(), res.put());
				if (FAILED(hr) || !res) {
					logger::warn("[Unified Water] [Flowmap] Flow texture at {},{} creation failed", x, y);
					continue;
				}

				winrt::com_ptr<ID3D11Texture2D> tex;
				hr = res->QueryInterface(IID_PPV_ARGS(tex.put()));
				if (FAILED(hr)) {
					logger::warn("[Unified Water] [Flowmap] Flow texture at {},{} is not a Texture2D", x, y);
					continue;
				}

				D3D11_TEXTURE2D_DESC d{};
				tex->GetDesc(&d);
				if (d.Width != UnifiedWaterBounds::FlowTilePixels || d.Height != UnifiedWaterBounds::FlowTilePixels ||
					d.Format != DXGI_FORMAT_B8G8R8A8_UNORM || d.ArraySize != 1 || d.SampleDesc.Count != 1 ||
					d.MipLevels < sourceLimits.minMipLevels || d.MipLevels > sourceLimits.maxMipLevels) {
					logger::warn("[Unified Water] [Flowmap] Flow texture at {},{} is invalid", x, y);
					continue;
				}
				Util::SetResourceName(tex.get(), "UnifiedWater::FlowCell");

				mapMinX = std::min(mapMinX, x);
				mapMinY = std::min(mapMinY, y);
				mapMaxX = std::max(mapMaxX, x);
				mapMaxY = std::max(mapMaxY, y);

				cells.emplace_back(FlowCell{ x, y, tex });
			}
		}
	}

	if (cells.empty()) {
		logger::error("[Unified Water] [Flowmap] No source flow textures found");
		return false;
	}

	int32_t width, height;
	if (!UnifiedWaterBounds::TryExtent(mapMinX, mapMaxX, maxMapCells, width) ||
		!UnifiedWaterBounds::TryExtent(mapMinY, mapMaxY, maxMapCells, height)) {
		logger::error("[Unified Water] [Flowmap] Invalid populated atlas extent");
		return false;
	}
	const auto offsetX = -mapMinX;
	const auto offsetY = -mapMinY;

	logger::debug("[Unified Water] [Flowmap] Loaded {} flow textures, creating a {}x{} flow map...", cells.size(), width, height);

	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = width * UnifiedWaterBounds::FlowTilePixels;
	desc.Height = height * UnifiedWaterBounds::FlowTilePixels;
	desc.MipLevels = useMips ? WaterFlowmapLayout::MipCount : 1;
	desc.ArraySize = 1;
	desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	desc.SampleDesc = { 1, 0 };
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	desc.MiscFlags = 0;

	winrt::com_ptr<ID3D11Texture2D> flowmap;
	if (FAILED(dvc->CreateTexture2D(&desc, nullptr, flowmap.put()))) {
		logger::error("[Unified Water] [Flowmap] Failed to create texture");
		return false;
	}
	Util::SetResourceName(flowmap.get(), "UnifiedWater::Flowmap");

	for (const auto& [x, y, flowTex] : cells) {
		D3D11_TEXTURE2D_DESC srcDesc{};
		flowTex->GetDesc(&srcDesc);

		const UINT sx = static_cast<UINT>(x + offsetX);
		const UINT sy = static_cast<UINT>(y + offsetY);
		const UINT dstX0 = sx * UnifiedWaterBounds::FlowTilePixels;

		for (UINT mipLevel = 0; mipLevel < desc.MipLevels; ++mipLevel) {
			const UINT srcSub = D3D11CalcSubresource(mipLevel, 0, srcDesc.MipLevels);
			const UINT dstSub = D3D11CalcSubresource(mipLevel, 0, desc.MipLevels);
			const UINT tileSize = std::max(1u, static_cast<UINT>(UnifiedWaterBounds::FlowTilePixels) >> mipLevel);
			const UINT flowmapHeight = std::max(1u, desc.Height >> mipLevel);
			const UINT dstX = dstX0 >> mipLevel;
			const UINT dstY = flowmapHeight - (sy + 1) * tileSize;

			deferredCtx->CopySubresourceRegion(flowmap.get(), dstSub, dstX, dstY, 0, flowTex.get(), srcSub, nullptr);
		}
	}

	winrt::com_ptr<ID3D11CommandList> commandList;
	if (deferredCtx && FAILED(deferredCtx->FinishCommandList(FALSE, commandList.put()))) {
		logger::error("[Unified Water] [Flowmap] FinishCommandList failed");
		return false;
	}

	{
		const Util::RendererOwnership ownership(Util::GetRendererContextLock(globals::game::renderer, ctx), true);
		if (!ownership) {
			logger::error("[Unified Water] [Flowmap] Renderer ownership is unavailable");
			return false;
		}
		ctx->ExecuteCommandList(commandList.get(), TRUE);
	}

	{
		// A new resource name avoids cached engine textures and preserves the old DDS.
		const auto generation = static_cast<uint64_t>(t0.time_since_epoch().count());
		const auto filename = std::format(L"Tamriel-Flowmap.{}.{}.{}.{}.{:016X}.dds", width, height, offsetX, offsetY, generation);
		const auto path = FlowmapDirectory() / filename;
		const auto hr = Util::SaveTextureToFile(dvc, ctx, path, flowmap.get());

		if (FAILED(hr)) {
			logger::error("[Unified Water] [Flowmap] Failed to save flowmap to {}: hr={:08X}", path.string().c_str(), static_cast<uint32_t>(hr));
			return false;
		}
		generatedPath = path;
	}

	const auto t1 = std::chrono::steady_clock::now();
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
	logger::info("[Unified Water] [Flowmap] Generated in {} ms", ms);

	return true;
}
