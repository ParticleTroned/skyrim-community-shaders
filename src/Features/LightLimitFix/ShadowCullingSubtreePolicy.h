#pragma once

#include "Utils/Finite.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>

namespace LightLimitFixDetail::ShadowCulling::SubtreePolicy
{
	inline constexpr unsigned MaximumObjects = 64, MaximumDepth = 8;
	struct Bound
	{
		std::array<double, 3> center{};
		double radius = 0;
	};
	/** Account for rounded native bounds before proving containment and evaluating culling. */
	inline std::optional<Bound> Inflate(Bound bound)
	{
		if (!Util::IsFinite(bound.radius) || bound.radius <= 0 ||
			!std::ranges::all_of(bound.center, [](double value) { return Util::IsFinite(value); }))
			return std::nullopt;
		bound.radius += std::max(0.001, bound.radius * 0.00001);
		return Util::IsFinite(bound.radius) ? std::optional(bound) : std::nullopt;
	}
	/** Only complete child spheres inside the tested parent can inherit its keep-or-cull proof. */
	inline bool Contains(const Bound& parent, const Bound& child)
	{
		if (!Util::IsFinite(parent.radius) || !Util::IsFinite(child.radius) || child.radius <= 0 || child.radius > parent.radius)
			return false;
		const auto reach = parent.radius - child.radius;
		double squared = 0;
		for (unsigned axis = 0; axis < parent.center.size(); ++axis) {
			if (!Util::IsFinite(parent.center[axis]) || !Util::IsFinite(child.center[axis]))
				return false;
			const auto delta = child.center[axis] - parent.center[axis];
			if (!Util::IsFinite(delta) || std::abs(delta) > reach)
				return false;
			squared += delta * delta;
		}
		const auto squaredReach = reach * reach;
		return Util::IsFinite(squared) && Util::IsFinite(squaredReach) && squared <= squaredReach;
	}
	enum class Visit
	{
		Reject,
		Branch,
		Geometry
	};
	/** A bounded proof never retains engine objects or trusts a result from an earlier traversal. */
	template <class Object, class Inspector>
	unsigned Prove(Object* root, Inspector&& inspect)
	{
		struct Entry
		{
			Object* object;
			unsigned depth;
		};
		// Every live stack entry is initialized when it is pushed.
		std::array<Entry, MaximumObjects> pending;
		unsigned remaining = 1, visited = 0, geometries = 0;
		pending[0] = { root, 0 };
		while (remaining) {
			const auto entry = pending[--remaining];
			if (!entry.object || visited++ >= MaximumObjects)
				return 0;
			bool valid = true;
			const auto enqueue = [&](Object* child) {
				if (!child || entry.depth >= MaximumDepth || remaining >= pending.size()) {
					valid = false;
					return;
				}
				pending[remaining++] = { child, entry.depth + 1 };
			};
			const auto result = inspect(entry.object, enqueue);
			if (!valid || result == Visit::Reject)
				return 0;
			geometries += result == Visit::Geometry;
		}
		return geometries >= 2 ? geometries : 0;
	}
}
