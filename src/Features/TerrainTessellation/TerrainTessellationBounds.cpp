#include "TerrainTessellationBounds.h"

#include "Utils/Finite.h"

#include <RE/B/BSGeometry.h>
#include <RE/B/BSMultiBound.h>
#include <RE/B/BSMultiBoundAABB.h>
#include <RE/B/BSMultiBoundNode.h>
#include <RE/N/NiPoint3.h>
#include <RE/N/NiSmartPointer.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace
{
	constexpr size_t MaximumAncestors = 128;
	constexpr size_t MaximumBounds = 16384;

	bool Finite(const RE::NiPoint3& value)
	{
		return Util::IsFinite(value.x) && Util::IsFinite(value.y) && Util::IsFinite(value.z);
	}

	bool Same(const RE::NiPoint3& first, const RE::NiPoint3& second)
	{
		return first.x == second.x && first.y == second.y && first.z == second.z;
	}

	bool ValidBox(const RE::NiPoint3& minimum, const RE::NiPoint3& maximum)
	{
		return Finite(minimum) && Finite(maximum) && minimum.x <= maximum.x && minimum.y <= maximum.y && minimum.z <= maximum.z;
	}

	float Padding(const RE::NiPoint3& center, const RE::NiPoint3& size)
	{
		const float magnitude = std::max({ std::abs(center.x), std::abs(center.y), std::abs(center.z), size.x, size.y, size.z });
		return std::max(1.0f, magnitude * (16.0f * std::numeric_limits<float>::epsilon()));
	}

	bool VerifiedAABB(RE::BSMultiBoundAABB& box)
	{
		if (!Finite(box.center) || !Finite(box.size) || box.size.x < 0 || box.size.y < 0 || box.size.z < 0 || !box.GetWithinPoint(box.center))
			return false;
		// CommonLib specifies world coordinates; the native query verifies the half-extent contract.
		const float padding = Padding(box.center, box.size);
		for (int axis = 0; axis < 3; ++axis) {
			for (float direction : { -1.0f, 1.0f }) {
				auto inside = box.center;
				auto outside = box.center;
				inside[axis] += direction * box.size[axis] * 0.9f;
				outside[axis] += direction * (box.size[axis] + padding);
				if (!Finite(inside) || !Finite(outside) || !box.GetWithinPoint(inside) || box.GetWithinPoint(outside))
					return false;
			}
		}
		return true;
	}

	RE::NiPoint3 Expanded(const RE::NiPoint3& center, const RE::NiPoint3& size,
		const RE::NiPoint3& minimum, const RE::NiPoint3& maximum)
	{
		const float padding = Padding(center, size);
		return { std::max({ size.x, std::abs(minimum.x - center.x) + padding, std::abs(maximum.x - center.x) + padding }),
			std::max({ size.y, std::abs(minimum.y - center.y) + padding, std::abs(maximum.y - center.y) + padding }),
			std::max({ size.z, std::abs(minimum.z - center.z) + padding, std::abs(maximum.z - center.z) + padding }) };
	}

}

struct TerrainTessellationBounds::LeaseState
{
	RE::NiPointer<RE::BSMultiBoundAABB> shape;
	std::vector<RE::NiPointer<RE::BSMultiBoundNode>> nodes;
	RE::NiPoint3 center;
	RE::NiPoint3 originalSize;
	RE::NiPoint3 expandedSize;
	bool published = false;

	~LeaseState()
	{
		if (!published || !Same(shape->center, center) || !Same(shape->size, expandedSize))
			return;
		shape->size = originalSize;
		for (const auto& node : nodes)
			TerrainTessellationBounds::RefreshWorldBounds(*node);
	}
};

bool TerrainTessellationBounds::Acquire(RE::BSGeometry& geometry, const RE::NiPoint3& worldMinimum,
	const RE::NiPoint3& worldMaximum, std::vector<Lease>& leases)
{
	if (!leases.empty() || !ValidBox(worldMinimum, worldMaximum))
		return false;
	struct Pending
	{
		Lease lease;
		RE::NiPoint3 size;
	};
	std::vector<Pending> pending;
	std::vector<Lease> acquired;
	std::array<RE::NiNode*, MaximumAncestors> visited{};
	size_t depth = 0;
	for (auto* parent = geometry.parent; parent; parent = parent->parent) {
		if (depth == MaximumAncestors || std::find(visited.begin(), visited.begin() + depth, parent) != visited.begin() + depth)
			return false;
		visited[depth++] = parent;
		auto* node = parent->AsMultiBoundNode();
		if (!node)
			continue;
		const auto bound = node->GetRuntimeData().multiBound;
		if (!bound || !bound->data)
			continue;
		auto* shape = bound->data.get();
		static const auto* aabbRTTI = REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSMultiBoundAABB }.get();
		if (shape->GetRTTI() != aabbRTTI || shape->GetType() != 1)
			return false;
		auto* box = static_cast<RE::BSMultiBoundAABB*>(shape);
		Lease record;
		if (const auto found = records.find(shape); found != records.end())
			record = found->second.lock();
		if (record) {
			if (!Same(box->center, record->center) || !Same(box->size, record->expandedSize))
				return false;
		} else {
			if (!VerifiedAABB(*box))
				return false;
			if (records.size() >= MaximumBounds)
				Prune();
			if (records.size() >= MaximumBounds)
				return false;
			record = std::make_shared<LeaseState>();
			record->shape.reset(box);
			record->center = box->center;
			record->originalSize = record->expandedSize = box->size;
			records.insert_or_assign(shape, record);
		}
		if (std::ranges::none_of(record->nodes, [node](const auto& existing) { return existing.get() == node; })) {
			if (record->nodes.size() >= MaximumAncestors)
				return false;
			record->nodes.emplace_back(node);
		}
		const auto expanded = Expanded(record->center, record->expandedSize, worldMinimum, worldMaximum);
		if (!Finite(expanded))
			return false;
		pending.push_back({ record, expanded });
		acquired.push_back(std::move(record));
	}
	// All ancestors and allocations are validated before publishing any culling changes.
	for (const auto& item : pending) {
		item.lease->shape->size = item.size;
		item.lease->expandedSize = item.size;
		item.lease->published = true;
	}
	leases = std::move(acquired);
	return true;
}

void TerrainTessellationBounds::Prune()
{
	std::erase_if(records, [](const auto& entry) { return entry.second.expired(); });
}

bool TerrainTessellationBounds::Validate(RE::BSGeometry& geometry, const std::vector<Lease>& leases)
{
	size_t depth = 0, index = 0;
	for (auto* parent = geometry.parent; parent; parent = parent->parent) {
		if (++depth > MaximumAncestors)
			return false;
		auto* node = parent->AsMultiBoundNode();
		if (!node)
			continue;
		const auto& bound = node->GetRuntimeData().multiBound;
		if (!bound || !bound->data)
			continue;
		if (index == leases.size())
			return false;
		const auto& record = leases[index++];
		if (bound->data.get() != record->shape.get() || !Same(record->shape->center, record->center) ||
			!Same(record->shape->size, record->expandedSize))
			return false;
	}
	return index == leases.size();
}

void TerrainTessellationBounds::RefreshWorldBounds(RE::NiAVObject& object)
{
	object.UpdateWorldBound();
	auto* parent = object.parent;
	for (size_t depth = 0; parent && depth < MaximumAncestors; ++depth, parent = parent->parent)
		parent->UpdateWorldBound();
}
