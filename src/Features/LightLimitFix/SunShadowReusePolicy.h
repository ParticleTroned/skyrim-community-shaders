#pragma once

// Adapted from Faster Shadows (Skyrim), Copyright (c) 2026 Asciimov, MIT.
// See package/SKSE/Plugins/CommunityShaders/Licenses/FasterShadows/.
#include "Utils/Finite.h"
#include <array>
#include <cmath>
#include <cstdint>

namespace LightLimitFixDetail::SunShadowReuse
{
	inline constexpr int MaximumInterval = 8;
	inline constexpr int DefaultInterval = 4;
	inline constexpr unsigned MaximumCascades = 3;
	using Vector = std::array<float, 3>;
	using Rotation = std::array<float, 9>;
	using Frustum = std::array<float, 6>;

	struct CameraView
	{
		Vector position{};
		Rotation rotation{};
		Frustum frustum{};
		bool orthographic = false;
		bool operator==(const CameraView&) const = default;
	};
	struct View
	{
		CameraView camera;
		CameraView secondEye;
		bool stereo = false;
		Vector sun{};
		std::uintptr_t light = 0, cell = 0, scene = 0, viewCamera = 0;
		std::array<std::uintptr_t, 2> cameras{}, accumulators{};
		std::uint32_t frame = 0, count = 0, slice = 0, target = 0;
		float splitStart = 0, splitEnd = 0;
	};
	using Util::IsFinite;
	template <std::size_t N>
	inline bool IsFinite(const std::array<float, N>& values) noexcept
	{
		for (float value : values)
			if (!IsFinite(value))
				return false;
		return true;
	}
	inline bool Valid(const CameraView& camera) noexcept
	{
		const auto& f = camera.frustum;
		if (!IsFinite(camera.position) || !IsFinite(camera.rotation) || !IsFinite(f) || !(f[0] < f[1] && f[3] < f[2] && f[4] < f[5]))
			return false;
		for (unsigned a = 0; a < 3; ++a) {
			for (unsigned b = a; b < 3; ++b) {
				double dot = 0;
				for (unsigned row = 0; row < 3; ++row)
					dot += double(camera.rotation[row * 3 + a]) * camera.rotation[row * 3 + b];
				if (std::abs(dot - (a == b ? 1.0 : 0.0)) > 0.001)
					return false;
			}
		}
		return true;
	}
	inline bool Valid(const View& view) noexcept
	{
		return view.light && view.cell && view.scene && view.viewCamera && view.cameras[0] && view.accumulators[0] && view.count >= 2 &&
		       view.count <= MaximumCascades && view.slice + 1 == view.count && Valid(view.camera) && IsFinite(view.sun) &&
		       (!view.stereo || (view.cameras[1] && view.accumulators[1] && Valid(view.secondEye))) &&
		       IsFinite(view.splitStart) && IsFinite(view.splitEnd) && view.splitStart >= 0 && view.splitEnd > view.splitStart;
	}
	/** Require the complete engine view slice to remain inside the retained orthographic shadow camera. */
	inline bool Covers(const View& view, const CameraView& shadow) noexcept
	{
		if (!Valid(view) || !Valid(shadow) || !shadow.orthographic)
			return false;
		for (unsigned eye = 0; eye < (view.stereo ? 2u : 1u); ++eye) {
			const auto& camera = eye ? view.secondEye : view.camera;
			for (float depth : { view.splitStart, view.splitEnd }) {
				for (float up : { camera.frustum[3], camera.frustum[2] }) {
					for (float right : { camera.frustum[0], camera.frustum[1] }) {
						std::array<double, 3> point{};
						for (unsigned axis = 0; axis < 3; ++axis) {
							const auto* r = camera.rotation.data() + axis * 3;
							const double scale = camera.orthographic ? 1 : depth;
							point[axis] = double(camera.position[axis]) - shadow.position[axis] + double(depth) * r[0] + scale * (double(up) * r[1] + double(right) * r[2]);
						}
						std::array<double, 3> local{};
						for (unsigned axis = 0; axis < 3; ++axis)
							for (unsigned row = 0; row < 3; ++row)
								local[axis] += point[row] * shadow.rotation[row * 3 + axis];
						const auto& f = shadow.frustum;
						if (!(local[0] >= f[4] && local[0] <= f[5] && local[1] >= f[3] && local[1] <= f[2] && local[2] >= f[0] && local[2] <= f[1]))
							return false;
					}
				}
			}
		}
		return true;
	}
	/** Both native map passes must use the receivers for which their shared plan was made. */
	inline bool SameReceivers(const View& first, const View& second) noexcept
	{
		return first.camera == second.camera && first.stereo == second.stereo && (!first.stereo || first.secondEye == second.secondEye) &&
		       first.light == second.light && first.cell == second.cell && first.scene == second.scene && first.viewCamera == second.viewCamera &&
		       first.cameras == second.cameras && first.accumulators == second.accumulators && first.frame == second.frame &&
		       first.count == second.count && first.slice == second.slice && first.target == second.target && first.splitStart == second.splitStart && first.splitEnd == second.splitEnd;
	}
	inline bool StableCamera(const CameraView& drawn, const CameraView& now) noexcept
	{
		if (drawn.orthographic != now.orthographic)
			return false;
		for (unsigned plane = 0; plane < now.frustum.size(); ++plane)
			if (plane != 4 && drawn.frustum[plane] != now.frustum[plane])
				return false;
		double moveSquared = 0, rotationTrace = 0;
		for (unsigned axis = 0; axis < 3; ++axis) {
			const double delta = double(now.position[axis]) - drawn.position[axis];
			moveSquared += delta * delta;
		}
		for (unsigned i = 0; i < now.rotation.size(); ++i)
			rotationTrace += double(drawn.rotation[i]) * now.rotation[i];
		return moveSquared <= 64.0 * 64.0 && (rotationTrace - 1) * 0.5 >= 0.9993908270190958;
	}
	/** Reuse only the farthest cascade, at a strict frame interval, with matching ownership and view coverage. */
	inline bool CanReuse(const View& drawn, const View& now, const CameraView& shadow, int interval) noexcept
	{
		if (interval <= 1 || interval > MaximumInterval || !Valid(drawn) || !Valid(now) || now.frame <= drawn.frame ||
			now.frame - drawn.frame >= static_cast<unsigned>(interval) || drawn.light != now.light || drawn.cell != now.cell ||
			drawn.scene != now.scene || drawn.viewCamera != now.viewCamera || drawn.stereo != now.stereo || drawn.count != now.count || drawn.slice != now.slice || drawn.cameras != now.cameras ||
			drawn.accumulators != now.accumulators || drawn.target != now.target || now.splitStart < drawn.splitStart || now.splitEnd > drawn.splitEnd ||
			!StableCamera(drawn.camera, now.camera) || (now.stereo && !StableCamera(drawn.secondEye, now.secondEye)))
			return false;
		double sunDot = 0, sunOldSquared = 0, sunNewSquared = 0;
		for (unsigned axis = 0; axis < 3; ++axis) {
			sunDot += double(drawn.sun[axis]) * now.sun[axis];
			sunOldSquared += double(drawn.sun[axis]) * drawn.sun[axis];
			sunNewSquared += double(now.sun[axis]) * now.sun[axis];
		}
		return sunOldSquared > 0 && sunNewSquared > 0 &&
		       sunDot >= 0.9999996192282494 * std::sqrt(sunOldSquared * sunNewSquared) && Covers(now, shadow);
	}
}
