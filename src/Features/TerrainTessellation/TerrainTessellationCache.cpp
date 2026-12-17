#include "TerrainTessellationCache.h"

#include "Globals.h"
#include "Utils/D3D.h"
#include "Utils/Finite.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <mutex>
#include <stdexcept>

namespace
{
	using namespace TerrainTessellationSurface;
	constexpr size_t MaximumCachedQuads = 4096;
	constexpr float MaximumHeight = 1000000.0f;

	bool TranslationOnly(const RE::NiTransform& transform)
	{
		if (transform.scale != 1.0f || !Util::IsFinite(transform.translate.x) ||
			!Util::IsFinite(transform.translate.y) || !Util::IsFinite(transform.translate.z))
			return false;
		for (uint32_t row = 0; row < 3; ++row)
			for (uint32_t column = 0; column < 3; ++column)
				if (transform.rotate.entry[row][column] != (row == column ? 1.0f : 0.0f))
					return false;
		return true;
	}

	RE::BSGeometry* GetGeometry(RE::TESObjectLAND::LoadedLandData& land, uint32_t quad)
	{
		auto* node = land.mesh[quad];
		if (!node)
			return nullptr;
		const auto& children = node->GetChildren();
		return !children.empty() && children[0] ? children[0]->AsGeometry() : nullptr;
	}

	bool ValidBounds(RE::BSGeometry& geometry)
	{
		const auto& bound = geometry.GetModelData().modelBound;
		if (!Util::IsFinite(bound.center.x) || !Util::IsFinite(bound.center.y) || !Util::IsFinite(bound.center.z) ||
			!Util::IsFinite(bound.radius) || bound.radius < 0)
			return false;
		if (const auto* box = geometry.GetVRModelBoundBox())
			if (!Util::IsFinite(box->center.x) || !Util::IsFinite(box->center.y) || !Util::IsFinite(box->center.z) ||
				!Util::IsFinite(box->halfExtents.x) || !Util::IsFinite(box->halfExtents.y) || !Util::IsFinite(box->halfExtents.z) ||
				box->halfExtents.x < 0 || box->halfExtents.y < 0 || box->halfExtents.z < 0)
				return false;
		return true;
	}

	bool ValidLayout(RE::BSGeometry* geometry, uint32_t quad, const Heights& heights)
	{
		auto* shape = geometry ? geometry->AsTriShape() : nullptr;
		if (!shape)
			return false;
		const auto& counts = shape->GetTrishapeRuntimeData();
		const auto& data = shape->GetGeometryRuntimeData();
		const auto* renderer = data.rendererData;
		if (counts.vertexCount != VertexCount || counts.triangleCount * 3u != NativeIndexCount ||
			!renderer || !renderer->rawVertexData || !renderer->vertexBuffer || !renderer->indexBuffer)
			return false;
		const auto descriptor = std::bit_cast<uint64_t>(data.vertexDesc);
		if ((descriptor & 15) * 4 != VertexStride ||
			descriptor != std::bit_cast<uint64_t>(renderer->vertexDesc))
			return false;
		using Vertex = RE::BSGraphics::Vertex;
		for (auto flag : { Vertex::VF_VERTEX, Vertex::VF_UV, Vertex::VF_NORMAL, Vertex::VF_TANGENT, Vertex::VF_COLORS, Vertex::VF_LANDDATA })
			if (!data.vertexDesc.HasFlag(flag))
				return false;
		if (data.vertexDesc.HasFlag(Vertex::VF_SKINNED) || data.vertexDesc.HasFlag(Vertex::VF_INSTANCEDATA) ||
			data.vertexDesc.GetAttributeOffset(Vertex::VA_TEXCOORD0) != 16 ||
			data.vertexDesc.GetAttributeOffset(Vertex::VA_NORMAL) != 20 ||
			data.vertexDesc.GetAttributeOffset(Vertex::VA_BINORMAL) != 24 ||
			data.vertexDesc.GetAttributeOffset(Vertex::VA_COLOR) != 28 ||
			data.vertexDesc.GetAttributeOffset(Vertex::VA_LANDDATA) != 32)
			return false;

		D3D11_BUFFER_DESC buffer{};
		REX::W32::AsReal(renderer->vertexBuffer)->GetDesc(&buffer);
		if (buffer.ByteWidth < VertexCount * VertexStride || !(buffer.BindFlags & D3D11_BIND_VERTEX_BUFFER))
			return false;
		REX::W32::AsReal(renderer->indexBuffer)->GetDesc(&buffer);
		if (buffer.ByteWidth < NativeIndexCount * sizeof(uint16_t) || !(buffer.BindFlags & D3D11_BIND_INDEX_BUFFER))
			return false;
		if (renderer->rawIndexData && !HasNativeIndices(renderer->rawIndexData))
			return false;

		const uint32_t offsetX = (quad & 1) * 16;
		const uint32_t offsetY = (quad >> 1) * 16;
		for (uint32_t y = 0; y < QuadDimension; ++y) {
			for (uint32_t x = 0; x < QuadDimension; ++x) {
				std::array<float, 3> position{};
				std::memcpy(position.data(), renderer->rawVertexData + (y * QuadDimension + x) * VertexStride, sizeof(position));
				if (position[0] != static_cast<float>(offsetX + x) * Spacing - QuadSize ||
					position[1] != static_cast<float>(offsetY + y) * Spacing - QuadSize ||
					position[2] != heights[(offsetY + y) * CellDimension + offsetX + x])
					return false;
			}
		}
		return true;
	}

	bool CopyHeights(const RE::TESObjectLAND::LoadedLandData& land, Heights& heights)
	{
		std::array<bool, CellDimension * CellDimension> assigned{};
		for (uint32_t quad = 0; quad < 4; ++quad) {
			const uint32_t offsetX = (quad & 1) * 16;
			const uint32_t offsetY = (quad >> 1) * 16;
			for (uint32_t y = 0; y < QuadDimension; ++y) {
				for (uint32_t x = 0; x < QuadDimension; ++x) {
					const float height = land.heights[quad][y * QuadDimension + x];
					const uint32_t index = (offsetY + y) * CellDimension + offsetX + x;
					if (!Util::IsFinite(height) || std::abs(height) > MaximumHeight || (assigned[index] && heights[index] != height))
						return false;
					heights[index] = height;
					assigned[index] = true;
				}
			}
		}
		return true;
	}

	bool SameBound(const RE::NiBound& a, const RE::NiBound& b)
	{
		return a.radius == b.radius && a.center.x == b.center.x && a.center.y == b.center.y && a.center.z == b.center.z;
	}

	bool SameBox(const RE::BSGeometry::VR_MODEL_BOUND_BOX& a, const RE::BSGeometry::VR_MODEL_BOUND_BOX& b)
	{
		return a.center.x == b.center.x && a.center.y == b.center.y && a.center.z == b.center.z &&
		       a.halfExtents.x == b.halfExtents.x && a.halfExtents.y == b.halfExtents.y && a.halfExtents.z == b.halfExtents.z;
	}
}

bool TerrainTessellationCache::InitializeDevice(ID3D11Device* initialDevice)
{
	const std::unique_lock lock(mutex);
	if (!initialDevice || (device && device.get() != initialDevice))
		return false;
	if (!device)
		device.copy_from(initialDevice);
	return true;
}

void TerrainTessellationCache::Reject(uint32_t count)
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	rejectedQuads.fetch_add(count, std::memory_order_relaxed);
#else
	(void)count;
#endif
}

void TerrainTessellationCache::Fail(uint64_t expectedEpoch, const char* reason) noexcept
{
	try {
		{
			const std::unique_lock lock(mutex);
			if (epoch.load(std::memory_order_acquire) != expectedEpoch || !enabled.load(std::memory_order_acquire) ||
				failed.exchange(true, std::memory_order_acq_rel))
				return;
		}
		try {
			logger::error("[Terrain Tessellation] Disabled after cache failure: {}", reason);
		} catch (...) {
			// Native fallback must survive an unavailable logging sink or allocation failure.
		}
	} catch (...) {
		failed.store(true, std::memory_order_release);
	}
}

void TerrainTessellationCache::CheckResult(HRESULT result, const char* operation)
{
	if (SUCCEEDED(result))
		return;
	if (result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET || result == DXGI_ERROR_DEVICE_HUNG)
		deviceRemoved.store(true, std::memory_order_release);
	throw std::runtime_error(std::format("{} failed with HRESULT {:#x}", operation, static_cast<uint32_t>(result)));
}

winrt::com_ptr<ID3D11Buffer> TerrainTessellationCache::GetPatchIndices(uint64_t expectedEpoch, ID3D11Device& captureDevice)
{
	{
		const std::shared_lock lock(mutex);
		if (patchIndexBuffer)
			return patchIndexBuffer;
	}
	constexpr auto indices = TerrainTessellationSurface::PatchIndices();
	D3D11_BUFFER_DESC description{};
	description.ByteWidth = sizeof(indices);
	description.Usage = D3D11_USAGE_IMMUTABLE;
	description.BindFlags = D3D11_BIND_INDEX_BUFFER;
	D3D11_SUBRESOURCE_DATA data{};
	data.pSysMem = indices.data();
	winrt::com_ptr<ID3D11Buffer> created;
	CheckResult(captureDevice.CreateBuffer(&description, &data, created.put()), "Create patch indices");
	Util::SetResourceName(created.get(), "TerrainTessellation::PatchIndices");
	const std::unique_lock lock(mutex);
	if (epoch.load(std::memory_order_acquire) != expectedEpoch || !enabled.load(std::memory_order_acquire))
		return created;
	if (!patchIndexBuffer)
		patchIndexBuffer = std::move(created);
	return patchIndexBuffer;
}

void TerrainTessellationCache::Capture(RE::TESObjectLAND* land, uint64_t expectedEpoch)
{
	if (!land || !land->loadedData || !land->parentCell || !land->parentCell->IsExteriorCell())
		return;
	std::array<RE::NiPointer<RE::BSGeometry>, 4> geometrySnapshot;
	for (uint32_t index = 0; index < geometrySnapshot.size(); ++index)
		geometrySnapshot[index].reset(GetGeometry(*land->loadedData, index));
	uint64_t captureGeneration;
	winrt::com_ptr<ID3D11Device> captureDevice;
	{
		const std::unique_lock lock(mutex);
		if (epoch.load(std::memory_order_acquire) != expectedEpoch || !enabled.load(std::memory_order_acquire))
			return;
		captureDevice = device;
		if (!captureDevice)
			throw std::runtime_error("Terrain cache has no initialized graphics device");
		const size_t newEntries = std::ranges::count_if(geometrySnapshot, [&](const auto& geometry) { return geometry && !pendingQuads.contains(geometry.get()); });
		if (pendingQuads.size() + newEntries > MaximumCachedQuads)
			throw std::runtime_error("Terrain capture count exceeds its bounded limit");
		captureGeneration = ++nextCaptureGeneration;
		// Loader callbacks must not change admission between the frame's depth and colour passes.
		for (const auto& geometry : geometrySnapshot) {
			if (!geometry)
				continue;
			pendingQuads[geometry.get()] = { geometry, {}, captureGeneration, false };
		}
	}
	const SKSE::stl::scope_exit finishCapture([&]() noexcept {
		try {
			const std::unique_lock lock(mutex);
			for (const auto& geometry : geometrySnapshot)
				if (const auto found = pendingQuads.find(geometry.get()); found != pendingQuads.end() && found->second.generation == captureGeneration)
					found->second.complete = true;
		} catch (...) {
			failed.store(true, std::memory_order_release);
		}
	});
	auto cell = std::make_shared<Cell>();
	for (size_t index = 0; index < cell->geometries.size(); ++index)
		cell->geometries[index] = geometrySnapshot[index].get();
	if (!CopyHeights(*land->loadedData, cell->heights)) {
		Reject(4);
		return;
	}
	std::vector<std::shared_ptr<Quad>> captured;
	captured.reserve(4);
	std::optional<HeightTexture> heightTexture;
	std::optional<PatchBoundsTexture> patchBounds;
	for (uint32_t index = 0; index < 4; ++index) {
		auto* geometry = geometrySnapshot[index].get();
		if (!ValidLayout(geometry, index, cell->heights)) {
			Reject();
			continue;
		}
		{
			const std::shared_lock lock(mutex);
			if (const auto found = quads.find(geometry); found != quads.end()) {
				const auto& existing = found->second.quad;
				const auto& native = geometry->GetGeometryRuntimeData();
				if (native.rendererData == existing->originalRenderer &&
					REX::W32::AsReal(native.rendererData->vertexBuffer) == existing->originalVertexBuffer &&
					REX::W32::AsReal(native.rendererData->indexBuffer) == existing->originalIndexBuffer &&
					std::bit_cast<uint64_t>(native.vertexDesc) == existing->vertexDescriptor &&
					existing->quadIndex == index && existing->cell->heights == cell->heights) {
					captured.push_back(existing);
					continue;
				}
			}
		}
		auto quad = std::make_shared<Quad>();
		quad->geometry.reset(geometry);
		quad->cell = cell;
		quad->originalRenderer = geometry->GetGeometryRuntimeData().rendererData;
		quad->originalVertexBuffer = REX::W32::AsReal(quad->originalRenderer->vertexBuffer);
		quad->originalIndexBuffer = REX::W32::AsReal(quad->originalRenderer->indexBuffer);
		quad->sourceVertices.copy_from(quad->originalVertexBuffer);
		quad->sourceIndices.copy_from(quad->originalIndexBuffer);
		quad->vertexDescriptor = std::bit_cast<uint64_t>(geometry->GetGeometryRuntimeData().vertexDesc);
		quad->quadIndex = index;
		quad->modelMinimum = { static_cast<float>(index & 1) * QuadSize - QuadSize, static_cast<float>(index >> 1) * QuadSize - QuadSize };
		quad->modelMaximum = { quad->modelMinimum.x + QuadSize, quad->modelMinimum.y + QuadSize };
		if (!heightTexture) {
			heightTexture = BuildHeightTexture(cell->heights);
			patchBounds = BuildPatchBounds(*heightTexture);
			if (materialDisplacement.load(std::memory_order_acquire))
				for (auto& bounds : *patchBounds) {
					bounds.minimum -= TerrainTessellationLimits::MaximumMaterialOffset;
					bounds.maximum += TerrainTessellationLimits::MaximumMaterialOffset;
				}
		}
		quad->heightBounds = QuadBounds(*patchBounds, index);
		captured.push_back(std::move(quad));
	}
	if (captured.empty())
		return;

	if (heightTexture) {
		D3D11_TEXTURE2D_DESC description{};
		description.Width = TextureDimension;
		description.Height = TextureDimension;
		description.MipLevels = 1;
		description.ArraySize = 1;
		description.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		description.SampleDesc = { 1, 0 };
		description.Usage = D3D11_USAGE_IMMUTABLE;
		description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		D3D11_SUBRESOURCE_DATA data{};
		data.pSysMem = heightTexture->data();
		data.SysMemPitch = TextureDimension * sizeof(HeightChannels);
		winrt::com_ptr<ID3D11Texture2D> texture;
		CheckResult(captureDevice->CreateTexture2D(&description, &data, texture.put()), "Create terrain heights");
		Util::SetResourceName(texture.get(), "TerrainTessellation::Heights");
		CheckResult(captureDevice->CreateShaderResourceView(texture.get(), nullptr, cell->heightView.put()), "Create terrain height view");
		Util::SetResourceName(cell->heightView.get(), "TerrainTessellation::Heights SRV");
		description.Width = description.Height = PatchDimension;
		description.Format = DXGI_FORMAT_R32G32_FLOAT;
		data.pSysMem = patchBounds->data();
		data.SysMemPitch = PatchDimension * sizeof(Interval);
		texture = nullptr;
		CheckResult(captureDevice->CreateTexture2D(&description, &data, texture.put()), "Create terrain patch bounds");
		Util::SetResourceName(texture.get(), "TerrainTessellation::PatchBounds");
		CheckResult(captureDevice->CreateShaderResourceView(texture.get(), nullptr, cell->patchBoundsView.put()), "Create terrain patch bounds view");
		Util::SetResourceName(cell->patchBoundsView.get(), "TerrainTessellation::PatchBounds SRV");
		const auto indices = GetPatchIndices(expectedEpoch, *captureDevice.get());
		for (auto& quad : captured)
			if (quad->cell.get() == cell.get())
				quad->patchIndices = indices;
	}

	const std::unique_lock lock(mutex);
	if (!enabled.load(std::memory_order_acquire) || failed.load(std::memory_order_acquire) || epoch.load(std::memory_order_acquire) != expectedEpoch)
		return;
	for (auto& quad : captured) {
		const auto pending = pendingQuads.find(quad->geometry.get());
		if (pending == pendingQuads.end() || pending->second.generation != captureGeneration)
			continue;
		pending->second.quad = std::move(quad);
	}
}

void TerrainTessellationCache::CaptureLand(RE::TESObjectLAND* land)
{
	const auto expectedEpoch = epoch.load(std::memory_order_acquire);
	if (!enabled.load(std::memory_order_acquire) || failed.load(std::memory_order_acquire))
		return;
	try {
		Capture(land, expectedEpoch);
	} catch (const std::exception& error) {
		Fail(expectedEpoch, error.what());
	} catch (...) {
		Fail(expectedEpoch, "Unexpected terrain capture exception");
	}
}

bool TerrainTessellationCache::Matches(const Quad& quad, bool verifyOrigin)
{
	const auto& geometry = *quad.geometry;
	const auto& data = geometry.GetGeometryRuntimeData();
	const auto* renderer = data.rendererData;
	const auto& origin = geometry.world.translate;
	return renderer == quad.originalRenderer && renderer && REX::W32::AsReal(renderer->vertexBuffer) == quad.originalVertexBuffer &&
	       REX::W32::AsReal(renderer->indexBuffer) == quad.originalIndexBuffer &&
	       std::bit_cast<uint64_t>(data.vertexDesc) == quad.vertexDescriptor &&
	       std::bit_cast<uint64_t>(renderer->vertexDesc) == quad.vertexDescriptor && TranslationOnly(geometry.world) &&
	       (!verifyOrigin || (origin.x == quad.worldOrigin.x && origin.y == quad.worldOrigin.y && origin.z == quad.worldOrigin.z));
}

std::shared_ptr<const TerrainTessellationCache::Quad> TerrainTessellationCache::Find(RE::BSGeometry* geometry) const
{
	if (!geometry || !enabled.load(std::memory_order_acquire))
		return {};
	const std::shared_lock lock(mutex);
	const auto found = quads.find(geometry);
	if (found == quads.end() || !found->second.ready || !Matches(*found->second.quad, true))
		return {};
	return found->second.quad;
}

std::array<std::shared_ptr<const TerrainTessellationCache::Quad>, 4> TerrainTessellationCache::FindCell(const Quad& quad) const
{
	std::array<std::shared_ptr<const Quad>, 4> result{};
	if (!IsEnabled())
		return result;
	const std::shared_lock lock(mutex);
	for (size_t index = 0; index < result.size(); ++index) {
		const auto found = quads.find(quad.cell->geometries[index]);
		if (found == quads.end() || !found->second.ready)
			return {};
		const auto& sibling = found->second.quad;
		if (sibling->cell != quad.cell || sibling->quadIndex != index ||
			sibling->worldOrigin.x != quad.worldOrigin.x || sibling->worldOrigin.y != quad.worldOrigin.y || sibling->worldOrigin.z != quad.worldOrigin.z ||
			!Matches(*sibling, true) || !BoundsValid(found->second))
			return {};
		result[index] = sibling;
	}
	return result;
}

void TerrainTessellationCache::ApplyBounds(Entry& entry)
{
	auto& quad = *entry.quad;
	auto& geometry = *quad.geometry;
	if (!Matches(quad) || !ValidBounds(geometry))
		return;
	quad.worldOrigin = geometry.world.translate;
	entry.originalBound = geometry.GetModelData().modelBound;
	entry.expandedBound = entry.originalBound;
	const auto& center = entry.originalBound.center;
	const float x = std::max(std::abs(quad.modelMinimum.x - center.x), std::abs(quad.modelMaximum.x - center.x));
	const float y = std::max(std::abs(quad.modelMinimum.y - center.y), std::abs(quad.modelMaximum.y - center.y));
	const float z = std::max(std::abs(quad.heightBounds.minimum - center.z), std::abs(quad.heightBounds.maximum - center.z));
	entry.expandedBound.radius = std::max(entry.expandedBound.radius, std::sqrt(x * x + y * y + z * z) + 1.0f);
	const RE::NiPoint3 worldMinimum{ quad.modelMinimum.x + quad.worldOrigin.x, quad.modelMinimum.y + quad.worldOrigin.y, quad.heightBounds.minimum + quad.worldOrigin.z };
	const RE::NiPoint3 worldMaximum{ quad.modelMaximum.x + quad.worldOrigin.x, quad.modelMaximum.y + quad.worldOrigin.y, quad.heightBounds.maximum + quad.worldOrigin.z };
	if (!Util::IsFinite(entry.expandedBound.radius) || !multiBounds.Acquire(geometry, worldMinimum, worldMaximum, entry.multiBoundLeases)) {
		Reject();
		return;
	}
	geometry.GetModelData().modelBound = entry.expandedBound;
	if (auto* box = geometry.GetVRModelBoundBox()) {
		entry.originalBox = *box;
		entry.expandedBox = *box;
		auto& expanded = *entry.expandedBox;
		expanded.halfExtents.x = std::max({ expanded.halfExtents.x, std::abs(quad.modelMinimum.x - expanded.center.x), std::abs(quad.modelMaximum.x - expanded.center.x) });
		expanded.halfExtents.y = std::max({ expanded.halfExtents.y, std::abs(quad.modelMinimum.y - expanded.center.y), std::abs(quad.modelMaximum.y - expanded.center.y) });
		expanded.halfExtents.z = std::max({ expanded.halfExtents.z, std::abs(quad.heightBounds.minimum - expanded.center.z), std::abs(quad.heightBounds.maximum - expanded.center.z) });
		*box = expanded;
	}
	TerrainTessellationBounds::RefreshWorldBounds(geometry);
	entry.ready = true;
}

void TerrainTessellationCache::RestoreBounds(Entry& entry)
{
	entry.multiBoundLeases.clear();
	if (!entry.ready)
		return;
	auto& geometry = *entry.quad->geometry;
	bool restored = false;
	if (SameBound(geometry.GetModelData().modelBound, entry.expandedBound)) {
		geometry.GetModelData().modelBound = entry.originalBound;
		restored = true;
	}
	if (auto* box = geometry.GetVRModelBoundBox(); box && entry.expandedBox && SameBox(*box, *entry.expandedBox)) {
		*box = *entry.originalBox;
		restored = true;
	}
	if (restored)
		TerrainTessellationBounds::RefreshWorldBounds(geometry);
	entry.ready = false;
}

bool TerrainTessellationCache::BoundsValid(const Entry& entry)
{
	auto& geometry = *entry.quad->geometry;
	if (!SameBound(geometry.GetModelData().modelBound, entry.expandedBound))
		return false;
	if (const auto* box = geometry.GetVRModelBoundBox(); entry.expandedBox && (!box || !SameBox(*box, *entry.expandedBox)))
		return false;
	return TerrainTessellationBounds::Validate(geometry, entry.multiBoundLeases);
}

void TerrainTessellationCache::PublishAndRetire()
{
	std::vector<Entry> retiredEntries;
	std::vector<Pending> retiredPending;
	const std::unique_lock lock(mutex);
	bool boundsChanged = false;
	const auto isAttached = [&](RE::BSGeometry* geometry) {
		// Other terrain features retain NiPointers too, so reference counts cannot identify detached cells.
		const auto found = observations.find(geometry);
		return found != observations.end() && found->second.frame == observationFrame;
	};
	for (auto it = quads.begin(); it != quads.end();) {
		auto& entry = it->second;
		if (!isAttached(it->first) || !Matches(*entry.quad, true)) {
			RestoreBounds(entry);
			boundsChanged = true;
			retiredEntries.push_back(std::move(entry));
			it = quads.erase(it);
		} else {
			if (entry.ready && !BoundsValid(entry)) {
				RestoreBounds(entry);
				boundsChanged = true;
				Reject();
			}
			++it;
		}
	}
	for (auto it = pendingQuads.begin(); it != pendingQuads.end();) {
		auto& pending = it->second;
		if (!pending.complete) {
			++it;
			continue;
		}
		if (const auto old = quads.find(it->first); old != quads.end()) {
			if (old->second.quad == pending.quad && old->second.ready) {
				retiredPending.push_back(std::move(pending));
				it = pendingQuads.erase(it);
				continue;
			}
			if (old->second.quad == pending.quad)
				pending.quad = std::make_shared<Quad>(*pending.quad);
			RestoreBounds(old->second);
			boundsChanged = true;
			retiredEntries.push_back(std::move(old->second));
			quads.erase(old);
		}
		if (pending.quad && isAttached(it->first) && Matches(*pending.quad)) {
			if (quads.size() >= MaximumCachedQuads)
				throw std::runtime_error("Terrain cache exceeds the bounded geometry count");
			if (pending.quad.use_count() > 1)
				pending.quad = std::make_shared<Quad>(*pending.quad);
			auto& entry = quads[it->first];
			entry.quad = std::move(pending.quad);
			ApplyBounds(entry);
			boundsChanged = true;
		}
		retiredPending.push_back(std::move(pending));
		it = pendingQuads.erase(it);
	}
	if (boundsChanged)
		multiBounds.Prune();
}

void TerrainTessellationCache::ObserveLoadedTerrain()
{
	++observationFrame;
	auto* tes = globals::game::tes;
	if (!tes || !tes->gridCells || !tes->gridCells->cells)
		return;
	auto* grid = tes->gridCells;
	if (grid->length > 32)
		throw std::runtime_error("Loaded terrain grid exceeds the bounded geometry count");
	// The grid-wide land flag can remain clear while individual cells have attached terrain.
	for (uint32_t x = 0; x < grid->length; ++x)
		for (uint32_t y = 0; y < grid->length; ++y)
			if (auto* cell = grid->GetCell(x, y); cell && cell->IsAttached()) {
				auto* land = cell->GetRuntimeData().cellLand;
				if (!land || !land->loadedData)
					continue;
				bool needsCapture = false;
				for (uint32_t quad = 0; quad < 4; ++quad)
					if (auto* geometry = GetGeometry(*land->loadedData, quad)) {
						Observation current;
						const auto& native = geometry->GetGeometryRuntimeData();
						current.renderer = native.rendererData;
						current.vertices = current.renderer ? REX::W32::AsReal(current.renderer->vertexBuffer) : nullptr;
						current.indices = current.renderer ? REX::W32::AsReal(current.renderer->indexBuffer) : nullptr;
						current.rawVertices = current.renderer ? current.renderer->rawVertexData : nullptr;
						current.rawIndices = current.renderer ? current.renderer->rawIndexData : nullptr;
						current.descriptor = std::bit_cast<uint64_t>(native.vertexDesc);
						current.rendererDescriptor = current.renderer ? std::bit_cast<uint64_t>(current.renderer->vertexDesc) : 0;
						if (const auto* shape = geometry->AsTriShape()) {
							current.vertexCount = shape->GetTrishapeRuntimeData().vertexCount;
							current.triangleCount = shape->GetTrishapeRuntimeData().triangleCount;
						}
						const auto& transform = geometry->world;
						for (uint32_t row = 0; row < 3; ++row)
							for (uint32_t column = 0; column < 3; ++column)
								current.transform[row * 3 + column] = std::bit_cast<uint32_t>(transform.rotate.entry[row][column]);
						current.transform[9] = std::bit_cast<uint32_t>(transform.translate.x);
						current.transform[10] = std::bit_cast<uint32_t>(transform.translate.y);
						current.transform[11] = std::bit_cast<uint32_t>(transform.translate.z);
						current.transform[12] = std::bit_cast<uint32_t>(transform.scale);
						auto [found, inserted] = observations.try_emplace(geometry);
						auto& observed = found->second;
						if (inserted || observed.renderer != current.renderer || observed.vertices != current.vertices ||
							observed.indices != current.indices || observed.descriptor != current.descriptor ||
							observed.rawVertices != current.rawVertices || observed.rawIndices != current.rawIndices ||
							observed.rendererDescriptor != current.rendererDescriptor ||
							observed.transform != current.transform || observed.vertexCount != current.vertexCount || observed.triangleCount != current.triangleCount) {
							if (!inserted) {
								needsCapture = true;
							} else {
								const std::shared_lock lock(mutex);
								needsCapture |= !pendingQuads.contains(geometry);
							}
							current.geometry.reset(geometry);
							observed = std::move(current);
						}
						observed.frame = observationFrame;
					}
				if (needsCapture)
					CaptureLand(land);
			}
}

void TerrainTessellationCache::Clear()
{
	decltype(quads) loaded;
	decltype(pendingQuads) pending;
	{
		const std::unique_lock lock(mutex);
		enabled.store(false, std::memory_order_release);
		epoch.fetch_add(1, std::memory_order_acq_rel);
		loaded.swap(quads);
		pending.swap(pendingQuads);
		patchIndexBuffer = nullptr;
	}
	for (auto& [geometry, entry] : loaded)
		RestoreBounds(entry);
	multiBounds.Prune();
	observations.clear();
}

void TerrainTessellationCache::Update(bool requested, bool resetFailure, bool material)
{
	if (materialDisplacement.exchange(material, std::memory_order_acq_rel) != material)
		Clear();
	if (!requested && !enabled.load(std::memory_order_acquire) && !failed.load(std::memory_order_acquire))
		return;
	if (resetFailure && !requested && !deviceRemoved.load(std::memory_order_acquire))
		failed.store(false, std::memory_order_release);
	const bool target = requested && !failed.load(std::memory_order_acquire) && !deviceRemoved.load(std::memory_order_acquire);
	const bool previous = enabled.exchange(target, std::memory_order_acq_rel);
	if (!target) {
		if (previous)
			Clear();
		return;
	}
	try {
		ObserveLoadedTerrain();
		PublishAndRetire();
		std::erase_if(observations, [&](const auto& entry) { return entry.second.frame != observationFrame; });
	} catch (const std::exception& error) {
		Fail(epoch.load(std::memory_order_acquire), error.what());
	} catch (...) {
		Fail(epoch.load(std::memory_order_acquire), "Unexpected cache maintenance exception");
	}
	if (failed.load(std::memory_order_acquire)) {
		enabled.store(false, std::memory_order_release);
		Clear();
	}
}

TerrainTessellationCache::Status TerrainTessellationCache::GetStatus() const
{
	Status result{ enabled.load(std::memory_order_acquire), failed.load(std::memory_order_acquire), deviceRemoved.load(std::memory_order_acquire) };
#ifdef DEVBENCH_BRIDGE_ENABLED
	const std::shared_lock lock(mutex);
	result.cachedQuads = quads.size();
	result.rejectedQuads = rejectedQuads.load(std::memory_order_relaxed);
	for (const auto& [geometry, entry] : quads)
		result.readyQuads += entry.ready ? 1u : 0u;
#endif
	return result;
}

bool TerrainTessellationCache::CanExpandBounds(RE::BSGeometry& geometry)
{
	return ValidBounds(geometry);
}
