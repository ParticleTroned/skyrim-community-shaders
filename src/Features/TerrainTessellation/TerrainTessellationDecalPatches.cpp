#include "TerrainTessellationDecalPatches.h"

#include "Globals.h"
#include "Utils/D3D.h"
#include "Utils/Finite.h"

#include <DirectXPackedVector.h>
#include <RE/B/BSTriShape.h>
#include <cstring>

namespace
{
	using namespace TerrainTessellationDecals;
	constexpr uint32_t MaximumTriangles = 128;
	constexpr size_t MaximumPreparedDecals = 256;

	bool SameBound(const RE::NiBound& a, const RE::NiBound& b)
	{
		return a.center == b.center && a.radius == b.radius;
	}
	bool SameBox(const RE::BSGeometry::VR_MODEL_BOUND_BOX& a, const RE::BSGeometry::VR_MODEL_BOUND_BOX& b)
	{
		return a.center == b.center && a.halfExtents == b.halfExtents;
	}
	bool ValidTransform(const RE::NiTransform& transform)
	{
		if (!Util::IsFinite(transform.scale) || transform.scale < 0.0001f || transform.scale > 10000 ||
			!Util::IsFinite(transform.translate.x) || !Util::IsFinite(transform.translate.y) || !Util::IsFinite(transform.translate.z))
			return false;
		for (size_t row = 0; row < 3; ++row)
			for (size_t other = 0; other < 3; ++other) {
				float dot = 0;
				for (size_t column = 0; column < 3; ++column)
					dot += transform.rotate.entry[row][column] * transform.rotate.entry[other][column];
				if (!Util::IsFinite(dot) || std::abs(dot - (row == other ? 1.0f : 0.0f)) > 0.001f)
					return false;
			}
		return true;
	}
	Vector UnpackBytes(const char* source)
	{
		Vector result;
		for (size_t index = 0; index < result.size(); ++index)
			result[index] = static_cast<unsigned char>(source[index]) / 255.0f;
		return result;
	}
}

TerrainTessellationDecalPatches::Draw::~Draw()
{
	leases.clear();
	if (!ready)
		return;
	auto& geometry = *surface->geometry;
	bool restored = false;
	if (SameBound(geometry.GetModelData().modelBound, expandedBound)) {
		geometry.GetModelData().modelBound = originalBound;
		restored = true;
	}
	if (auto* box = geometry.GetVRModelBoundBox(); box && expandedBox && SameBox(*box, *expandedBox)) {
		*box = *originalBox;
		restored = true;
	}
	if (restored)
		TerrainTessellationBounds::RefreshWorldBounds(geometry);
}

bool TerrainTessellationDecalPatches::Draw::Valid() const
{
	if (!ready || rejected || surface->geometry->world != transform)
		return false;
	auto& geometry = *surface->geometry;
	const auto& data = geometry.GetGeometryRuntimeData();
	const auto* shape = geometry.AsTriShape();
	if (!shape || shape->GetTrishapeRuntimeData().triangleCount != triangles || shape->GetTrishapeRuntimeData().vertexCount != vertexCount || data.rendererData != renderer ||
		!renderer || REX::W32::AsReal(renderer->vertexBuffer) != vertices.get() || REX::W32::AsReal(renderer->indexBuffer) != indices.get() ||
		std::bit_cast<uint64_t>(data.vertexDesc) != descriptor || std::bit_cast<uint64_t>(renderer->vertexDesc) != descriptor ||
		!SameBound(geometry.GetModelData().modelBound, expandedBound))
		return false;
	if (const auto* box = geometry.GetVRModelBoundBox(); expandedBox && (!box || !SameBox(*box, *expandedBox)))
		return false;
	return TerrainTessellationBounds::Validate(geometry, leases);
}

std::unique_ptr<TerrainTessellationDecalPatches::Draw> TerrainTessellationDecalPatches::Build(
	ID3D11Device& device, TerrainTessellationCache& cache, std::shared_ptr<const Surface> surface, std::shared_ptr<const TerrainTessellationCache::Quad> quad)
{
	auto& geometry = *surface->geometry;
	// Attachment can position permanent decals after their last native update.
	const auto transform = geometry.world;
	const auto& data = geometry.GetGeometryRuntimeData();
	const auto* renderer = data.rendererData;
	if (!renderer || !renderer->vertexBuffer || !renderer->indexBuffer)
		return nullptr;
	auto result = std::make_unique<Draw>();
	result->surface = std::move(surface);
	result->quad = std::move(quad);
	result->transform = transform;
	result->rejected = true;
	const auto* property = data.shaderProperty.get();
	if (geometry.GetType() != RE::BSGeometry::Type::kTriShape ||
		!property || property->GetRTTI() != globals::rtti::BSLightingShaderPropertyRTTI.get())
		return result;
#ifdef DEVBENCH_BRIDGE_ENABLED
	result->reason = Reason::TransformOrBounds;
#endif
	if (!ValidTransform(transform) || !cache.CanExpandBounds(geometry))
		return result;
#ifdef DEVBENCH_BRIDGE_ENABLED
	result->reason = Reason::Layout;
#endif
	const auto& counts = geometry.AsTriShape()->GetTrishapeRuntimeData();
	if (!counts.vertexCount || !counts.triangleCount || counts.triangleCount > MaximumTriangles ||
		!renderer->rawVertexData || !renderer->rawIndexData)
		return result;
	using Attribute = RE::BSGraphics::Vertex;
	const auto& descriptor = data.vertexDesc;
	for (auto flag : { Attribute::VF_VERTEX, Attribute::VF_UV, Attribute::VF_NORMAL, Attribute::VF_TANGENT })
		if (!descriptor.HasFlag(flag))
			return result;
	if (descriptor.HasFlag(Attribute::VF_SKINNED) || descriptor.HasFlag(Attribute::VF_INSTANCEDATA))
		return result;
	result->descriptor = std::bit_cast<uint64_t>(descriptor);
	result->stride = static_cast<uint32_t>(result->descriptor & 15) * 4;
	const uint32_t uv = descriptor.GetAttributeOffset(Attribute::VA_TEXCOORD0);
	const uint32_t normal = descriptor.GetAttributeOffset(Attribute::VA_NORMAL);
	const uint32_t tangent = descriptor.GetAttributeOffset(Attribute::VA_BINORMAL);
	const bool colors = descriptor.HasFlag(Attribute::VF_COLORS);
	const uint32_t color = descriptor.GetAttributeOffset(Attribute::VA_COLOR);
	if (std::bit_cast<uint64_t>(renderer->vertexDesc) != result->descriptor || result->stride < 28 ||
		uv < 16 || normal < 16 || tangent < 16 || uv + 4 > result->stride || normal + 4 > result->stride || tangent + 4 > result->stride ||
		(colors && (color < 16 || color + 4 > result->stride)))
		return result;
	result->vertices.copy_from(REX::W32::AsReal(renderer->vertexBuffer));
	result->indices.copy_from(REX::W32::AsReal(renderer->indexBuffer));
	D3D11_BUFFER_DESC buffer{};
	result->vertices->GetDesc(&buffer);
	if (buffer.ByteWidth < counts.vertexCount * result->stride || !(buffer.BindFlags & D3D11_BIND_VERTEX_BUFFER))
		return result;
	result->indices->GetDesc(&buffer);
	if (buffer.ByteWidth < counts.triangleCount * 3u * sizeof(uint16_t) || !(buffer.BindFlags & D3D11_BIND_INDEX_BUFFER))
		return result;
	std::vector<Patch> patches(counts.triangleCount);
	for (size_t index = 0; index < patches.size(); ++index) {
		auto& patch = patches[index];
		for (size_t corner = 0; corner < 3; ++corner) {
			const uint16_t vertexIndex = renderer->rawIndexData[index * 3 + corner];
			if (vertexIndex >= counts.vertexCount)
				return result;
			const auto* source = reinterpret_cast<const char*>(renderer->rawVertexData) + vertexIndex * result->stride;
			auto& vertex = patch.vertices[corner];
			std::memcpy(vertex.position.data(), source, sizeof(Vector));
			std::array<uint16_t, 2> packedUv;
			std::memcpy(packedUv.data(), source + uv, sizeof(packedUv));
			vertex.texcoord = { DirectX::PackedVector::XMConvertHalfToFloat(packedUv[0]), DirectX::PackedVector::XMConvertHalfToFloat(packedUv[1]), 0, 0 };
			vertex.normal = UnpackBytes(source + normal);
			vertex.bitangent = UnpackBytes(source + tangent);
			vertex.color = colors ? UnpackBytes(source + color) : Vector{ 1, 1, 1, 1 };
			if (!std::ranges::all_of(vertex.position, [](float value) { return Util::IsFinite(value); }) ||
				!std::ranges::all_of(vertex.texcoord, [](float value) { return Util::IsFinite(value); }))
				return result;
			const auto world = transform * RE::NiPoint3{ vertex.position[0], vertex.position[1], vertex.position[2] };
			const auto position = world - result->quad->worldOrigin;
			patch.triangle[corner] = { position.x, position.y, position.z, 1 };
		}
		if (!BuildPatch(patch, result->quad->cell->heights, result->quad->quadIndex)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
			result->reason = Reason::Projection;
#endif
			return result;
		}
	}
	const auto inverse = transform.Invert();
	const auto translation = inverse * result->quad->worldOrigin;
	const std::array translated{ translation.x, translation.y, translation.z };
	for (size_t row = 0; row < 3; ++row)
		result->terrainToDecal[row] = { inverse.rotate.entry[row][0] * inverse.scale, inverse.rotate.entry[row][1] * inverse.scale,
			inverse.rotate.entry[row][2] * inverse.scale, translated[row] };
	D3D11_BUFFER_DESC description{};
	description.ByteWidth = static_cast<UINT>(patches.size() * sizeof(Patch));
	description.Usage = D3D11_USAGE_IMMUTABLE;
	description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	description.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	description.StructureByteStride = sizeof(Patch);
	D3D11_SUBRESOURCE_DATA initial{ patches.data(), 0, 0 };
	winrt::com_ptr<ID3D11Buffer> resource;
	DX::ThrowIfFailed(device.CreateBuffer(&description, &initial, resource.put()));
	Util::SetResourceName(resource.get(), "TerrainTessellation::DecalPatches");
	DX::ThrowIfFailed(device.CreateShaderResourceView(resource.get(), nullptr, result->patches.put()));
	Util::SetResourceName(result->patches.get(), "TerrainTessellation::DecalPatches SRV");
	result->originalBound = geometry.GetModelData().modelBound;
	result->expandedBound = result->originalBound;
	const auto center = transform * result->originalBound.center;
	const float displacement = std::max(std::abs(result->quad->heightBounds.minimum + result->quad->worldOrigin.z - center.z),
								   std::abs(result->quad->heightBounds.maximum + result->quad->worldOrigin.z - center.z)) +
	                           result->originalBound.radius * transform.scale + MaximumProjectionOffset;
	result->expandedBound.radius += displacement / transform.scale;
	const float radius = result->expandedBound.radius * transform.scale;
	const float nativeRadius = result->originalBound.radius * transform.scale;
	const RE::NiPoint3 extent{ nativeRadius, nativeRadius, radius };
#ifdef DEVBENCH_BRIDGE_ENABLED
	result->reason = Reason::TransformOrBounds;
#endif
	if (!Util::IsFinite(radius) || !cache.AcquireDependentBounds(geometry, center - extent, center + extent, result->leases))
		return result;
	geometry.GetModelData().modelBound = result->expandedBound;
	if (auto* box = geometry.GetVRModelBoundBox()) {
		result->originalBox = *box;
		result->expandedBox = *box;
		const float growth = displacement / transform.scale;
		result->expandedBox->halfExtents += RE::NiPoint3{ std::abs(inverse.rotate.entry[0][2]) * growth,
			std::abs(inverse.rotate.entry[1][2]) * growth, std::abs(inverse.rotate.entry[2][2]) * growth };
		*box = *result->expandedBox;
	}
	result->triangles = counts.triangleCount;
	result->vertexCount = counts.vertexCount;
	result->renderer = data.rendererData;
	result->ready = true;
	result->rejected = false;
	TerrainTessellationBounds::RefreshWorldBounds(geometry);
	return result;
}

void TerrainTessellationDecalPatches::Prepare(ID3D11Device* device, TerrainTessellationCache& cache, float playerX, float playerY, float range, bool enabled, bool shadersPending)
{
	if (!enabled || !device) {
		Clear();
		return;
	}
	++frame;
	GetFollowingCandidates(candidates);
	for (const auto& candidate : candidates) {
		auto quad = cache.Find(candidate.terrain.get());
		if (!quad)
			continue;
		if (!TerrainTessellationSurface::RangeIntersects(
				{ quad->modelMinimum.x, quad->modelMinimum.y, quad->modelMaximum.x, quad->modelMaximum.y },
				playerX - quad->worldOrigin.x, playerY - quad->worldOrigin.y, range))
			continue;
		auto* geometry = candidate.surface->geometry.get();
		auto found = draws.find(geometry);
		if (found != draws.end() && (found->second->surface != candidate.surface || found->second->quad != quad ||
										(found->second->rejected ? found->second->transform != geometry->world && ValidTransform(geometry->world) : !found->second->Valid()))) {
			draws.erase(found);
			found = draws.end();
		}
		if (found == draws.end() && draws.size() < MaximumPreparedDecals) {
			try {
				auto draw = Build(*device, cache, candidate.surface, quad);
				if (draw)
					found = draws.emplace(geometry, std::move(draw)).first;
			} catch (const std::exception& error) {
				auto rejected = std::make_unique<Draw>();
				rejected->surface = candidate.surface;
				rejected->quad = quad;
				rejected->transform = geometry->world;
				rejected->rejected = true;
				rejected->retryable = true;
#ifdef DEVBENCH_BRIDGE_ENABLED
				rejected->reason = Reason::Resources;
#endif
				found = draws.emplace(geometry, std::move(rejected)).first;
				logger::warn("Terrain Tessellation retained decal footprint protection: {}", error.what());
			}
		}
		if (found != draws.end() && found->second->ready && found->second->rejected) {
			auto fallback = std::make_unique<Draw>();
			fallback->surface = found->second->surface;
			fallback->quad = found->second->quad;
			fallback->transform = found->second->transform;
			fallback->rejected = true;
			fallback->retryable = found->second->retryable;
#ifdef DEVBENCH_BRIDGE_ENABLED
			fallback->reason = found->second->reason;
#endif
			found->second = std::move(fallback);
		}
		if (found != draws.end()) {
			found->second->frame = frame;
			if (!shadersPending)
				found->second->waitingForShaders = false;
			found->second->followThisFrame = found->second->ready && !found->second->rejected && !found->second->waitingForShaders;
		}
	}
	candidates.clear();
	std::erase_if(draws, [&](const auto& entry) { return entry.second->frame != frame; });
}

TerrainTessellationDecalPatches::Draw* TerrainTessellationDecalPatches::Find(RE::BSGeometry* geometry) const
{
	const auto found = draws.find(geometry);
	return found != draws.end() && found->second->followThisFrame ? found->second.get() : nullptr;
}

bool TerrainTessellationDecalPatches::CanFollow(const Surface& surface, const TerrainTessellationCache::Quad& quad) const
{
	const auto* draw = Find(surface.geometry.get());
	return draw && draw->surface.get() == &surface && draw->quad.get() == &quad;
}

void TerrainTessellationDecalPatches::Clear()
{
	candidates.clear();
	draws.clear();
}

bool TerrainTessellationDecalPatches::NeedsRetry() const
{
	return std::ranges::any_of(draws, [](const auto& entry) { return entry.second->retryable; });
}

#ifdef DEVBENCH_BRIDGE_ENABLED
TerrainTessellationDecals::Reason TerrainTessellationDecalPatches::FollowingFailure(const Surface& surface, const TerrainTessellationCache::Quad& quad) const
{
	const auto found = draws.find(surface.geometry.get());
	if (found == draws.end())
		return draws.size() >= MaximumPreparedDecals ? Reason::PreparationCapacity : Reason::NotPrepared;
	if (found->second->surface.get() != &surface || found->second->quad.get() != &quad)
		return Reason::SnapshotChanged;
	return found->second->waitingForShaders ? Reason::ShaderPreparation : found->second->reason;
}
#endif
