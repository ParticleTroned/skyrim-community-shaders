#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <optional>

/** @brief Coalesces only the native two-call update; other batch shapes pass through. */
class ReflectionFaceSchedule
{
public:
	struct Draw
	{
		int faceMask;
		bool silhouettes;
		bool clearScenes;
		bool extra;
	};

	template <class Render>
	void Submit(Draw draw, Render&& render)
	{
		const bool first = !inBatch;
		inBatch = !draw.clearScenes;
		if (first && inBatch && IsSingleFace(draw.faceMask)) {
			pending = draw;
			return;
		}
		if (pending) {
			const auto held = *pending;
			pending.reset();
			if (draw.clearScenes && IsSingleFace(draw.faceMask)) {
				draw.faceMask = 1 << faceOrder[nextFace];
				nextFace = (nextFace + 1) % faceOrder.size();
			} else {
				render(held);
			}
		}
		render(draw);
	}

	/** @brief A short or interrupted update must not retain an engine draw across frames. */
	template <class Render>
	void Finish(Render&& render)
	{
		if (pending) {
			const auto held = *pending;
			pending.reset();
			render(held);
		}
		inBatch = false;
	}

private:
	static bool IsSingleFace(int mask)
	{
		const auto bits = static_cast<unsigned int>(mask);
		return bits < 64u && std::has_single_bit(bits);
	}
	static constexpr std::array faceOrder{ 0, 1, 4, 2, 3, 5 };
	std::size_t nextFace = faceOrder.size() - 1;
	std::optional<Draw> pending;
	bool inBatch = false;
};
