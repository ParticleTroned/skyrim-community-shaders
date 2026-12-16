#pragma once

#include <atomic>
#include <cstdint>

namespace VRMapGrass
{
	// The render thread already samples MapMenu in State::Reset. Events
	// arriving after that snapshot take precedence until the next sample.
	enum class Edge : uint8_t { None, Open, Close };
	inline std::atomic<Edge> pending{ Edge::None };

	inline void OnMenuEvent(bool opening)
	{
		pending.store(opening ? Edge::Open : Edge::Close, std::memory_order_relaxed);
	}

	inline void BeginSnapshot()
	{
		// Clear before reading the UI so a concurrent event wins.
		auto edge = pending.load(std::memory_order_relaxed);
		if (edge != Edge::None)
			pending.compare_exchange_strong(edge, Edge::None, std::memory_order_relaxed);
	}

	inline bool IsOpen(bool cached)
	{
		const auto edge = pending.load(std::memory_order_relaxed);
		return edge == Edge::None ? cached : edge == Edge::Open;
	}
}
