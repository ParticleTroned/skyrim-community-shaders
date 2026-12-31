#pragma once

#include "FoveatedMaskVisualization.h"
#include "Utils/Finite.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace FoveatedMaskCalibration
{
	constexpr uint32_t kReferenceVersion = 5;
	constexpr float kMinimumOffset = FoveatedCommon::kMaskOffsetMin;
	constexpr float kMaximumOffset = FoveatedCommon::kMaskOffsetMax;
	constexpr double kCoverageMargin = 1e-5;
	constexpr float kManualContourTolerance = 0.005f;
	constexpr float kMinimumPercent = 25.0f;
	constexpr float kMaximumPercent = 100.0f;
	// Manual references may retain an older baseline without changing their saved geometry.
	constexpr float kMaximumReferencePercent = 130.0f;
	constexpr size_t kMaximumHeadsetOutlineVertices = 256;
	enum class CaptureMode
	{
		Reuse,
		Manual,
		Headset
	};
	struct Point
	{
		double x = 0.0, y = 0.0;
		bool operator==(const Point&) const = default;
	};
	using Projection = std::array<double, 9>;
	using Polygon = std::vector<Point>;

	struct Geometry
	{
		float scale = 1.0f;
		float horizontalScale = 1.0f;
		std::array<float, 4> centers{ 0.5f, 0.5f, 0.5f, 0.5f };
		bool operator==(const Geometry&) const = default;
	};

	/** Full-strength outer fit and headset nasal limits; manual inward overlap is not a constraint. */
	struct Reference
	{
		uint32_t version = 0;
		Geometry outer;
		Projection leftToRight{};
		std::array<float, 2> innerLimits{ 1.0f, 0.0f };
		std::array<Polygon, 2> headsetOutlines;
		bool peripheryTaa = false;
		bool fullImage = false;
		float centerScale = 0.3f;
		// Compatibility tracks the configured fade independently of the full-strength outer fit.
		float feather = FoveatedCommon::kCenterFeather;
		/** Slider percentage at which the outer contour was captured. */
		float coveragePercent = 100.0f;
		bool operator==(const Reference&) const = default;
	};

	struct Solution
	{
		Geometry geometry;
		float areaPercent = 100.0f;
		bool fullImage = false;
	};

	/** Converts the preview's direction-only clip projection to eye UV coordinates. */
	template <class ClipMatrix>
	[[nodiscard]] inline Projection FromClipProjection(const ClipMatrix& m)
	{
		return {
			m._11 + m._41, -m._12 - m._42, 0.5 * (-m._11 + m._12 + 0.5 * m._13 + m._14 - m._41 + m._42 + 0.5 * m._43 + m._44),
			-m._21 + m._41, m._22 - m._42, 0.5 * (m._21 - m._22 - 0.5 * m._23 - m._24 - m._41 + m._42 + 0.5 * m._43 + m._44),
			2.0 * m._41, -2.0 * m._42, -m._41 + m._42 + 0.5 * m._43 + m._44
		};
	}

	[[nodiscard]] inline std::optional<Point> Project(const Projection& matrix, Point point)
	{
		const double w = matrix[6] * point.x + matrix[7] * point.y + matrix[8];
		if (!std::isfinite(w) || w <= 1e-6)
			return std::nullopt;
		Point result{ (matrix[0] * point.x + matrix[1] * point.y + matrix[2]) / w,
			(matrix[3] * point.x + matrix[4] * point.y + matrix[5]) / w };
		return std::isfinite(result.x) && std::isfinite(result.y) ? std::optional{ result } : std::nullopt;
	}

	[[nodiscard]] inline std::optional<Projection> Inverse(const Projection& m)
	{
		for (double value : m)
			if (!std::isfinite(value) || std::abs(value) > 100.0)
				return std::nullopt;
		Projection result{ m[4] * m[8] - m[5] * m[7], m[2] * m[7] - m[1] * m[8], m[1] * m[5] - m[2] * m[4],
			m[5] * m[6] - m[3] * m[8], m[0] * m[8] - m[2] * m[6], m[2] * m[3] - m[0] * m[5],
			m[3] * m[7] - m[4] * m[6], m[1] * m[6] - m[0] * m[7], m[0] * m[4] - m[1] * m[3] };
		const double determinant = m[0] * result[0] + m[1] * result[3] + m[2] * result[6];
		if (!std::isfinite(determinant) || std::abs(determinant) < 1e-6)
			return std::nullopt;
		for (double& value : result)
			value /= determinant;
		return result;
	}

	/** An empty outline pair denotes a manually captured outer fit. */
	[[nodiscard]] inline bool UsesHeadsetOutline(const Reference& reference)
	{
		return !reference.headsetOutlines[0].empty();
	}

	/** Bound persisted and runtime mesh data before constructing calibration targets. */
	[[nodiscard]] inline bool IsValidHeadsetOutline(const Polygon& outline)
	{
		if (outline.size() < 3 || outline.size() > kMaximumHeadsetOutlineVertices)
			return false;
		double area = 0;
		for (size_t i = 0; i < outline.size(); ++i) {
			const auto point = outline[i], next = outline[(i + 1) % outline.size()];
			if (!std::isfinite(point.x) || !std::isfinite(point.y) || point.x < 0 || point.x > 1 || point.y < 0 || point.y > 1)
				return false;
			area += point.x * next.y - next.x * point.y;
		}
		if (!std::isfinite(area) || std::abs(area) <= 1e-6)
			return false;
		for (size_t i = 0; i < outline.size(); ++i) {
			const auto a = outline[i], b = outline[(i + 1) % outline.size()];
			for (auto point : outline)
				if (((b.x - a.x) * (point.y - a.y) - (b.y - a.y) * (point.x - a.x)) * area < -1e-12)
					return false;
		}
		return true;
	}

	[[nodiscard]] inline bool IsValid(const Reference& reference)
	{
		const auto finiteRange = [](float value, float minimum, float maximum) {
			return std::isfinite(value) && value >= minimum && value <= maximum;
		};
		if (reference.version != kReferenceVersion || !Inverse(reference.leftToRight) ||
			!finiteRange(reference.outer.scale, 0.25f, 1.2f) ||
			!finiteRange(reference.outer.horizontalScale, 1.0f, 2.0f) ||
			!finiteRange(reference.centerScale, 0.25f, 1.0f) || !finiteRange(reference.feather, 0.0f, 0.1f) ||
			!finiteRange(reference.coveragePercent, kMinimumPercent, kMaximumReferencePercent))
			return false;
		if (reference.headsetOutlines[0].empty() != reference.headsetOutlines[1].empty())
			return false;
		if (UsesHeadsetOutline(reference)) {
			if (reference.fullImage || reference.coveragePercent != 100.0f)
				return false;
			for (const auto& outline : reference.headsetOutlines)
				if (!IsValidHeadsetOutline(outline))
					return false;
		}
		for (float limit : reference.innerLimits)
			if (!finiteRange(limit, 0.0f, 1.0f))
				return false;
		for (float value : reference.outer.centers)
			if (!finiteRange(value, 0.5f + kMinimumOffset, 0.5f + kMaximumOffset))
				return false;
		return true;
	}

	/** Changing mode or feather ownership invalidates the fitted reference. */
	[[nodiscard]] inline bool MatchesProfile(const Reference& reference, bool peripheryTaa, float centerScale, float feather)
	{
		return IsValid(reference) && reference.peripheryTaa == peripheryTaa && std::isfinite(feather) &&
		       std::abs(reference.feather - feather) <= 1e-6f &&
		       (!peripheryTaa || (std::isfinite(centerScale) && std::abs(reference.centerScale - centerScale) <= 1e-6f));
	}

	/** Frozen, bounded settings from before explicit mask confirmation was persisted. */
	struct LegacyTaaProfile
	{
		uint32_t version = 0;
		bool sharedBoundary = false;
		Geometry geometry;
		float outerFeather = FoveatedCommon::kCenterFeather;
		float centerScale = 0.3f;
		float outerScale = 0.8f;
		float innerFeather = FoveatedCommon::kCenterFeather;
		bool disableOuterFeather = false;
		bool operator==(const LegacyTaaProfile&) const = default;
	};

	/** User acceptance and legacy TAA compatibility have separate ownership. */
	struct SetupConfirmation
	{
		bool finished = false;
		Geometry geometry;
		float feather = FoveatedCommon::kCenterFeather;
		LegacyTaaProfile legacyTaa;
		bool operator==(const SetupConfirmation&) const = default;
	};

	/** Store unexpanded slider centres so every outer control participates in edit detection. */
	template <class Settings>
	[[nodiscard]] inline SetupConfirmation CaptureSetupConfirmation(const Settings& settings)
	{
		return { true, { settings.foveatedCenterArea, settings.foveatedCenterHorizontalScale, { settings.foveatedLeftEyeMaskOffsetX + 0.5f, settings.foveatedLeftEyeMaskOffsetY + 0.5f, settings.foveatedRightEyeMaskOffsetX + 0.5f, settings.foveatedRightEyeMaskOffsetY + 0.5f } },
			settings.foveatedOuterBlendFeather };
	}

	/** Capture every control that could change a retained legacy dispatch or mask. */
	template <class Settings>
	[[nodiscard]] inline LegacyTaaProfile CaptureLegacyTaaProfile(const Settings& settings, bool sharedBoundary)
	{
		return { 1, sharedBoundary, CaptureSetupConfirmation(settings).geometry,
			settings.foveatedOuterBlendFeather, settings.periphery_taa_center_area,
			settings.periphery_taa_outer_scale, settings.periphery_taa_center_blend_feather,
			settings.foveatedDisableOuterFeather };
	}

	/** Compatibility never authorizes edits or substitutes for a confirmed FOV-only fit. */
	template <class Settings>
	[[nodiscard]] inline bool HasLegacyTaaProfile(const Settings& settings)
	{
		const auto& saved = settings.foveatedMaskSetup.legacyTaa;
		const auto bounded = [](float value, float minimum, float maximum) {
			return Util::IsFinite(value) && value >= minimum && value <= maximum;
		};
		if (saved.version != 1)
			return false;
		if (saved.sharedBoundary) {
			const float support = saved.geometry.scale + 2.0f * FoveatedCommon::GetOuterFeather(saved.outerFeather, saved.disableOuterFeather);
			if (std::abs(saved.outerScale - std::min(support, 1.0f)) > 1e-6f ||
				!bounded(saved.centerScale, support > 1.0f ? saved.geometry.scale : FoveatedCommon::kCenterScaleMin, saved.geometry.scale))
				return false;
		}
		return !settings.foveatedMaskSetup.finished &&
		       saved == CaptureLegacyTaaProfile(settings, saved.sharedBoundary) &&
		       bounded(saved.geometry.scale, FoveatedCommon::kCenterScaleMin, 1.0f) &&
		       bounded(saved.geometry.horizontalScale, 1.0f, FoveatedCommon::kCenterHorizontalScaleMax) &&
		       bounded(saved.centerScale, FoveatedCommon::kCenterScaleMin, 1.0f) &&
		       bounded(saved.outerScale, std::max(saved.sharedBoundary ? FoveatedCommon::kCenterScaleMin : 0.3f, saved.centerScale), 1.0f) &&
		       bounded(saved.outerFeather, 0.0f, FoveatedCommon::kMaximumFeather) &&
		       bounded(saved.innerFeather, 0.0f, FoveatedCommon::kMaximumFeather) &&
		       std::all_of(saved.geometry.centers.begin(), saved.geometry.centers.end(), [&](float value) {
				   return bounded(value, 0.5f + kMinimumOffset, 0.5f + kMaximumOffset);
			   });
	}

	/** Retire outer fading without changing the saved fit or accepting edited legacy geometry. */
	template <class Settings>
	inline void EnforceHardOuterBoundary(Settings& settings)
	{
		const bool validLegacy = HasLegacyTaaProfile(settings);
		const bool sharedBoundary = settings.foveatedMaskSetup.legacyTaa.sharedBoundary;
		settings.foveatedDisableOuterFeather = true;
		if (validLegacy) {
			if (sharedBoundary)
				settings.periphery_taa_outer_scale = settings.foveatedCenterArea;
			settings.foveatedMaskSetup.legacyTaa = CaptureLegacyTaaProfile(settings, sharedBoundary);
			if (HasLegacyTaaProfile(settings))
				return;
		}
		settings.foveatedMaskSetup.legacyTaa = {};
	}

	/** Independent legacy profiles expand about their vendor centre and own their outer ring. */
	template <class Settings>
	[[nodiscard]] inline bool UsesIndependentLegacyTaaProfile(const Settings& settings)
	{
		return HasLegacyTaaProfile(settings) && !settings.foveatedMaskSetup.legacyTaa.sharedBoundary;
	}

	/** Geometry edits invalidate acceptance; retiring the outer fade preserves the saved fit. */
	template <class Settings>
	[[nodiscard]] inline bool HasFovOnlySetup(const Settings& settings)
	{
		const auto current = CaptureSetupConfirmation(settings);
		return settings.foveatedMaskSetup == current &&
		       FoveatedCommon::IsActiveCoverage(current.geometry.scale) &&
		       current.geometry.scale >= FoveatedCommon::kCenterScaleMin &&
		       current.geometry.horizontalScale >= FoveatedCommon::kCenterHorizontalScaleMin &&
		       current.geometry.horizontalScale <= FoveatedCommon::kCenterHorizontalScaleMax &&
		       current.feather >= 0.0f && current.feather <= FoveatedCommon::kMaximumFeather &&
		       std::all_of(current.geometry.centers.begin(), current.geometry.centers.end(), [](float value) {
				   return std::isfinite(value) && value >= 0.5f + kMinimumOffset && value <= 0.5f + kMaximumOffset;
			   });
	}

	/** Retained legacy TAA does not claim user confirmation of a new outer fit. */
	template <class Settings>
	[[nodiscard]] inline bool HasPeripheryTaaSetup(const Settings& settings)
	{
		return HasFovOnlySetup(settings) || HasLegacyTaaProfile(settings);
	}

	/** A hard outer boundary permits any valid centre size within it. */
	template <class Settings>
	[[nodiscard]] inline float MinimumInnerScale(const Settings&)
	{
		return FoveatedCommon::kCenterScaleMin;
	}

	/** Keeps the centre-to-TAA fade inside the inherited outer support. */
	template <class Settings>
	[[nodiscard]] inline float GetInnerFeather(const Settings& settings)
	{
		const bool independentLegacy = UsesIndependentLegacyTaaProfile(settings);
		// Independent legacy profiles may have explicitly disabled their inner transition.
		const float feather = independentLegacy ? FoveatedCommon::ClampBlendFeather(settings.periphery_taa_center_blend_feather) :
		                                          FoveatedCommon::GetOuterFeather(settings.periphery_taa_center_blend_feather);
		const float support = FoveatedCommon::ClampCenterScale(independentLegacy ? settings.periphery_taa_outer_scale : settings.foveatedCenterArea);
		const float available = std::max(0.0f, (support -
												   FoveatedCommon::ClampCenterScale(settings.periphery_taa_center_area)) *
												   0.5f);
		// Sub-minimum fades would be enlarged by the shader and cross the hard boundary.
		return available < FoveatedCommon::kMinimumFeather ? 0.0f : std::min(feather, available);
	}

	/** Derive TAA coverage without modifying the FOV-only fit or its reference. */
	template <class Settings>
	inline void InheritFovOnlyBoundary(Settings& settings)
	{
		EnforceHardOuterBoundary(settings);
		if (HasLegacyTaaProfile(settings))
			return;
		const float visibleScale = FoveatedCommon::ClampCenterScale(settings.foveatedCenterArea);
		settings.periphery_taa_outer_scale = visibleScale;
		settings.periphery_taa_center_blend_feather = FoveatedCommon::ClampBlendFeather(settings.periphery_taa_center_blend_feather);
		settings.periphery_taa_center_area = std::clamp(FoveatedCommon::ClampCenterScale(settings.periphery_taa_center_area),
			MinimumInnerScale(settings), visibleScale);
		if (!HasFovOnlySetup(settings)) {
			settings.foveatedMaskSetup = {};
			settings.periphery_taa_enable = false;
		}
	}

	inline Polygon ClipHalfPlane(Polygon polygon, double nx, double ny, double offset)
	{
		Polygon result;
		if (polygon.empty())
			return result;
		const auto distance = [&](Point point) { return nx * point.x + ny * point.y + offset; };
		Point previous = polygon.back();
		double previousDistance = distance(previous);
		for (Point point : polygon) {
			const double currentDistance = distance(point);
			if ((currentDistance >= 0.0) != (previousDistance >= 0.0)) {
				const double t = previousDistance / (previousDistance - currentDistance);
				result.push_back({ previous.x + t * (point.x - previous.x), previous.y + t * (point.y - previous.y) });
			}
			if (currentDistance >= 0.0)
				result.push_back(point);
			previous = point;
			previousDistance = currentDistance;
		}
		return result;
	}

	inline Polygon Clip(Polygon polygon, unsigned axis, double boundary, bool keepGreater)
	{
		const double direction = keepGreater ? 1.0 : -1.0;
		return ClipHalfPlane(std::move(polygon), axis == 0 ? direction : 0.0, axis == 1 ? direction : 0.0, -boundary * direction);
	}

	inline Polygon ClipEye(Polygon polygon)
	{
		for (unsigned axis = 0; axis < 2; ++axis) {
			polygon = Clip(std::move(polygon), axis, 0.0, true);
			polygon = Clip(std::move(polygon), axis, 1.0, false);
		}
		return polygon;
	}

	/** Clip in homogeneous space before dividing; monocular directions may lie behind the peer eye. */
	inline Polygon ClipProjectedEye(Polygon polygon, const Projection& matrix)
	{
		polygon = ClipHalfPlane(std::move(polygon), matrix[6], matrix[7], matrix[8] - 2e-6);
		for (unsigned row : { 0u, 3u }) {
			polygon = ClipHalfPlane(std::move(polygon), matrix[row], matrix[row + 1], matrix[row + 2]);
			polygon = ClipHalfPlane(std::move(polygon), matrix[6] - matrix[row], matrix[7] - matrix[row + 1], matrix[8] - matrix[row + 2]);
		}
		return polygon;
	}

	[[nodiscard]] inline Projection Multiply(const Projection& a, const Projection& b)
	{
		Projection result{};
		for (unsigned row = 0; row < 3; ++row)
			for (unsigned column = 0; column < 3; ++column)
				for (unsigned i = 0; i < 3; ++i)
					result[row * 3 + column] += a[row * 3 + i] * b[i * 3 + column];
		return result;
	}

	/** Saved mapping may be reused only while both eyes remain inside the fit margin. */
	[[nodiscard]] inline bool MatchesProjection(const Projection& saved, const Projection& current)
	{
		const auto savedInverse = Inverse(saved), currentInverse = Inverse(current);
		if (!savedInverse || !currentInverse)
			return false;
		const auto withinMargin = [](const Projection& saved, const Projection& current) {
			const auto normalize = [](Projection m) {
				const double w = m[6] * 0.5 + m[7] * 0.5 + m[8];
				for (double& value : m)
					value /= w;
				return m;
			};
			if (!Project(saved, { 0.5, 0.5 }) || !Project(current, { 0.5, 0.5 }))
				return false;
			const auto a = normalize(saved), b = normalize(current);
			double minW = 1.0, deltaW = 0.0;
			Point delta{}, maximum{};
			const Polygon eye{ { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
			auto overlap = ClipProjectedEye(eye, a);
			const auto currentOverlap = ClipProjectedEye(eye, b);
			overlap.insert(overlap.end(), currentOverlap.begin(), currentOverlap.end());
			if (overlap.empty())
				return a == b;
			for (Point point : overlap) {
				if (!Project(saved, point) || !Project(current, point))
					return false;
				const auto mapped = Project(a, point);
				if (!mapped)
					return false;
				maximum.x = std::max(maximum.x, std::abs(mapped->x));
				maximum.y = std::max(maximum.y, std::abs(mapped->y));
				minW = std::min(minW, b[6] * point.x + b[7] * point.y + b[8]);
				deltaW = std::max(deltaW, std::abs((b[6] - a[6]) * point.x + (b[7] - a[7]) * point.y + b[8] - a[8]));
				delta.x = std::max(delta.x, std::abs((b[0] - a[0]) * point.x + (b[1] - a[1]) * point.y + b[2] - a[2]));
				delta.y = std::max(delta.y, std::abs((b[3] - a[3]) * point.x + (b[4] - a[4]) * point.y + b[5] - a[5]));
			}
			// Linear denominators attain extrema at overlap vertices, bounding every shared direction.
			return (delta.x + maximum.x * deltaW) / minW <= kCoverageMargin * 0.25 &&
			       (delta.y + maximum.y * deltaW) / minW <= kCoverageMargin * 0.25;
		};
		return withinMargin(saved, current) && withinMargin(*savedInverse, *currentInverse);
	}

	inline Polygon ConvexHull(Polygon points)
	{
		if (points.size() < 3)
			return points;
		std::sort(points.begin(), points.end(), [](Point a, Point b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
		const auto cross = [](Point a, Point b, Point c) { return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x); };
		Polygon hull;
		for (Point point : points) {
			while (hull.size() >= 2 && cross(hull[hull.size() - 2], hull.back(), point) <= 0.0)
				hull.pop_back();
			hull.push_back(point);
		}
		const auto lowerSize = hull.size();
		for (auto it = points.rbegin() + 1; it != points.rend(); ++it) {
			while (hull.size() > lowerSize && cross(hull[hull.size() - 2], hull.back(), *it) <= 0.0)
				hull.pop_back();
			hull.push_back(*it);
		}
		if (!hull.empty())
			hull.pop_back();
		return hull;
	}

	/** Circumscribed support lines preserve the curved outer contour between samples. */
	inline Polygon OuterHalf(const Reference& reference, unsigned eye, bool clipToEye = true)
	{
		const double cx = reference.outer.centers[eye * 2], cy = reference.outer.centers[eye * 2 + 1];
		const double rx = reference.outer.scale * reference.outer.horizontalScale * 0.5;
		const double ry = reference.outer.scale * 0.5;
		Polygon polygon{ { cx - rx, cy - ry }, { cx + rx, cy - ry }, { cx + rx, cy + ry }, { cx - rx, cy + ry } };
		if (!reference.fullImage) {
			constexpr unsigned kSupportLines = 64;
			for (unsigned i = 0; i < kSupportLines; ++i) {
				const double angle = i * 6.283185307179586 / kSupportLines;
				const double nx = std::cos(angle), ny = std::sin(angle);
				const double support = std::pow(std::pow(std::abs(nx * rx), 4.0 / 3.0) + std::pow(std::abs(ny * ry), 4.0 / 3.0), 0.75);
				polygon = ClipHalfPlane(std::move(polygon), -nx, -ny, support + nx * cx + ny * cy);
			}
		}
		polygon = Clip(std::move(polygon), 0, cx, eye != 0);
		return clipToEye ? ClipEye(std::move(polygon)) : polygon;
	}

	/** Scale only the captured outer fit; the headset's nose-side bounds stay fixed. */
	[[nodiscard]] inline Reference ScaleOuterReference(const Reference& reference, float percent)
	{
		auto scaled = reference;
		if (reference.fullImage)
			scaled.outer = {};
		const float scale = percent / reference.coveragePercent;
		scaled.outer.scale *= scale;
		for (auto& center : scaled.outer.centers)
			center = 0.5f + (center - 0.5f) * scale;
		return scaled;
	}

	/** Use each valid contour's bounding centre, independent of the texture midpoint. */
	[[nodiscard]] inline Point OutlineCenter(const Polygon& outline)
	{
		Point minimum{ 1, 1 }, maximum{};
		for (auto point : outline) {
			minimum.x = std::min(minimum.x, point.x);
			minimum.y = std::min(minimum.y, point.y);
			maximum.x = std::max(maximum.x, point.x);
			maximum.y = std::max(maximum.y, point.y);
		}
		return { (minimum.x + maximum.x) * 0.5, (minimum.y + maximum.y) * 0.5 };
	}

	/** Preserve each eye's contour and centre while reducing its complete footprint uniformly. */
	[[nodiscard]] inline std::array<Polygon, 2> ScaleHeadsetOutlines(const Reference& reference, float percent)
	{
		std::array<Polygon, 2> targets;
		const double scale = static_cast<double>(percent) / reference.coveragePercent;
		for (unsigned eye = 0; eye < 2; ++eye) {
			const auto center = OutlineCenter(reference.headsetOutlines[eye]);
			for (auto point : reference.headsetOutlines[eye])
				targets[eye].push_back({ center.x + (point.x - center.x) * scale, center.y + (point.y - center.y) * scale });
		}
		return targets;
	}

	/** Complete a validated reference's nasal bridge while retaining its scaled temporal targets. */
	[[nodiscard]] inline std::array<Polygon, 2> CompleteHeadsetTargets(const Reference& reference, const std::array<Polygon, 2>& outlines)
	{
		const auto inverse = *Inverse(reference.leftToRight);
		auto targets = outlines;
		for (unsigned eye = 0; eye < 2; ++eye) {
			const auto& mapping = eye == 0 ? inverse : reference.leftToRight;
			auto points = outlines[eye];
			for (auto point : ClipProjectedEye(outlines[1 - eye], mapping))
				if (auto projected = Project(mapping, point))
					points.push_back(*projected);
			auto bridge = ConvexHull(std::move(points));
			const auto& bounds = reference.headsetOutlines[eye];
			double winding = 0;
			for (size_t i = 0; i < bounds.size(); ++i)
				winding += bounds[i].x * bounds[(i + 1) % bounds.size()].y - bounds[(i + 1) % bounds.size()].x * bounds[i].y;
			const double direction = winding > 0 ? 1.0 : -1.0;
			for (size_t i = 0; i < bounds.size(); ++i) {
				const auto a = bounds[i], b = bounds[(i + 1) % bounds.size()];
				const double nx = (a.y - b.y) * direction, ny = (b.x - a.x) * direction;
				bridge = ClipHalfPlane(std::move(bridge), nx, ny, -nx * a.x - ny * a.y);
			}
			bridge = Clip(std::move(bridge), 0, OutlineCenter(bounds).x, eye == 0);
			targets[eye].insert(targets[eye].end(), bridge.begin(), bridge.end());
			targets[eye] = ClipEye(ConvexHull(std::move(targets[eye])));
		}
		return targets;
	}

	/** Complete each eye's curved outer fit to its own headset nasal bound at full strength. */
	[[nodiscard]] inline std::optional<std::array<Polygon, 2>> BuildTargets(const Reference& reference, float percent)
	{
		if (!IsValid(reference) || !std::isfinite(percent) || percent < kMinimumPercent || percent > kMaximumPercent)
			return std::nullopt;
		if (UsesHeadsetOutline(reference)) {
			auto targets = CompleteHeadsetTargets(reference, ScaleHeadsetOutlines(reference, percent));
			if (targets[0].size() < 3 || targets[1].size() < 3)
				return std::nullopt;
			return targets;
		}
		if (reference.fullImage && percent >= reference.coveragePercent)
			return std::array<Polygon, 2>{ Polygon{ { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } }, Polygon{ { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } } };
		const auto scaled = ScaleOuterReference(reference, percent);
		const double outerRadius = scaled.outer.scale * scaled.outer.horizontalScale * 0.5;
		std::array<Polygon, 2> targets;
		for (unsigned eye = 0; eye < 2; ++eye) {
			const double cx = scaled.outer.centers[eye * 2];
			const double innerRadius = std::max(0.0, (reference.innerLimits[eye] - cx) * (eye == 0 ? 1.0 : -1.0));
			auto points = OuterHalf(scaled, eye, false);
			const auto outer = points;
			for (const auto point : outer)
				points.push_back({ cx - (point.x - cx) * innerRadius / outerRadius, point.y });
			targets[eye] = ClipEye(ConvexHull(std::move(points)));
			if (targets[eye].size() < 3)
				return std::nullopt;
		}
		return targets;
	}

	/** Preserve the fitted outer fade without treating that fade as full-strength centre coverage. */
	[[nodiscard]] inline std::array<Polygon, 2> BuildOuterSupport(const Reference& reference, float percent)
	{
		if (UsesHeadsetOutline(reference))
			return {};
		auto support = ScaleOuterReference(reference, percent);
		support.outer.scale += 2.0f * reference.feather;
		return { OuterHalf(support, 0), OuterHalf(support, 1) };
	}

	struct CoverageCheck
	{
		bool available = false;
		bool hasGap = false;
		std::array<uint32_t, 2> checkedVertices{};
		std::array<uint32_t, 2> uncoveredVertices{};
	};

	/** Checks the required footprint; shared-only checks exclude directions outside the peer eye. */
	[[nodiscard]] inline CoverageCheck CheckCoverage(const Reference& reference, float percent,
		const Geometry& geometry, float visibleScale, bool fullImage, bool sharedOnly, float tolerance = 0.0f)
	{
		if ((fullImage && FoveatedCommon::IsActiveCoverage(geometry.scale)) || !std::isfinite(visibleScale) || visibleScale <= 0.0f || visibleScale > 1.2f ||
			!std::isfinite(geometry.scale) || geometry.scale < FoveatedCommon::kCenterScaleMin || geometry.scale > FoveatedCommon::kCenterScaleMax ||
			!std::isfinite(geometry.horizontalScale) || geometry.horizontalScale < FoveatedCommon::kCenterHorizontalScaleMin || geometry.horizontalScale > FoveatedCommon::kCenterHorizontalScaleMax ||
			!std::isfinite(tolerance) || tolerance < 0.0f || tolerance > kManualContourTolerance)
			return {};
		for (float center : geometry.centers)
			if (!std::isfinite(center) || center < 0.5f + kMinimumOffset || center > 0.5f + kMaximumOffset)
				return {};
		const auto targets = BuildTargets(reference, percent);
		if (!targets)
			return {};
		const auto inverse = *Inverse(reference.leftToRight);
		CoverageCheck result{ .available = true };
		const auto checkPolygon = [&](const Polygon& required, unsigned eye, float coverageScale) {
			for (Point point : required) {
				++result.checkedVertices[eye];
				const float distance = FoveatedCommon::MaskDistanceUV(static_cast<float>(point.x), static_cast<float>(point.y),
										   geometry.scale, geometry.horizontalScale, geometry.centers[eye * 2] - 0.5f, geometry.centers[eye * 2 + 1] - 0.5f) *
				                       geometry.scale / coverageScale;
				// A convex superellipse containing every vertex also contains the polygon interior.
				if (!fullImage && distance > 1.0f + tolerance) {
					++result.uncoveredVertices[eye];
					result.hasGap = true;
				}
			}
		};
		for (unsigned eye = 0; eye < 2; ++eye)
			checkPolygon(sharedOnly ? ClipProjectedEye((*targets)[eye], eye == 0 ? reference.leftToRight : inverse) : (*targets)[eye], eye, visibleScale);
		if (!sharedOnly && !reference.peripheryTaa && !fullImage) {
			const auto support = BuildOuterSupport(reference, percent);
			for (unsigned eye = 0; eye < 2; ++eye)
				checkPolygon(support[eye], eye, visibleScale + 2.0f * reference.feather);
		}
		return result;
	}

	/** Fits a convex target inside a fixed superellipse within both offset limits. */
	inline std::optional<Point> FitEye(const Polygon& points, double radiusY, double horizontalScale, double centerScale, unsigned eye, const Polygon& support = {}, double supportPadding = 0.0)
	{
		const double outward = centerScale * 0.5 * (horizontalScale - 1.0) * (eye == 0 ? -1.0 : 1.0);
		const double minX = std::max(0.5 + kMinimumOffset, 0.5 + kMinimumOffset + outward), maxX = std::min(0.5 + kMaximumOffset, 0.5 + kMaximumOffset + outward);
		double minY = 0.5 + kMinimumOffset, maxY = 0.5 + kMaximumOffset;
		const std::array groups{ std::pair{ &points, radiusY }, std::pair{ &support, radiusY + supportPadding } };
		for (const auto& [polygon, radius] : groups) {
			for (Point point : *polygon) {
				minY = std::max(minY, point.y - radius);
				maxY = std::min(maxY, point.y + radius);
			}
		}
		if (minX > maxX || minY > maxY)
			return std::nullopt;
		const auto interval = [&](double cy) {
			double left = minX, right = maxX;
			for (const auto& [polygon, radius] : groups) {
				for (Point point : *polygon) {
					const double y = (point.y - cy) / radius;
					const double halfWidth = radius * horizontalScale * std::sqrt(std::sqrt(std::max(0.0, 1.0 - y * y * y * y)));
					left = std::max(left, point.x - halfWidth);
					right = std::min(right, point.x + halfWidth);
				}
			}
			return std::array{ left, right };
		};
		// The gap between intersected centre intervals is convex in centre Y.
		for (unsigned step = 0; step < 28; ++step) {
			const double a = (2.0 * minY + maxY) / 3.0, b = (minY + 2.0 * maxY) / 3.0;
			const auto ia = interval(a), ib = interval(b);
			if (ia[0] - ia[1] < ib[0] - ib[1])
				maxY = b;
			else
				minY = a;
		}
		const double cy = (minY + maxY) * 0.5;
		const auto range = interval(cy);
		if (range[0] > range[1])
			return std::nullopt;
		return Point{ (range[0] + range[1]) * 0.5, cy };
	}

	/** Bounded width search with a convex position fit and binary scale refinement. */
	[[nodiscard]] inline std::optional<Solution> Solve(const Reference& reference, float percent)
	{
		const auto targets = BuildTargets(reference, percent);
		if (!targets)
			return std::nullopt;
		const auto support = reference.peripheryTaa ? std::array<Polygon, 2>{} : BuildOuterSupport(reference, percent);
		Solution best{ .geometry = {}, .areaPercent = 100.0f, .fullImage = true };
		const float minimumScale = reference.peripheryTaa ? std::min(1.0f, std::max(0.3f, reference.centerScale)) : 0.25f;
		const auto fit = [&](float scale, float horizontal) -> std::optional<Solution> {
			const float center = reference.peripheryTaa ? reference.centerScale : scale;
			// FOV-only targets need full reconstruction; feather support still contains untreated scene pixels.
			const float visible = reference.peripheryTaa ? std::max(scale, center + 2.0f * std::max(reference.feather, FoveatedCommon::kMinimumFeather)) : scale;
			Solution result{ .geometry = { scale, horizontal, {} }, .areaPercent = 0.0f };
			for (unsigned eye = 0; eye < 2; ++eye) {
				const auto position = FitEye((*targets)[eye], visible * 0.5 - kCoverageMargin, horizontal, center, eye, support[eye], reference.feather);
				if (!position)
					return std::nullopt;
				result.geometry.centers[eye * 2] = static_cast<float>(position->x);
				result.geometry.centers[eye * 2 + 1] = static_cast<float>(position->y);
			}
			return result;
		};
		float firstWidth = 1.0f, lastWidth = 2.0f, increment = 0.025f;
		for (unsigned pass = 0; pass < 3; ++pass) {
			for (float horizontal = firstWidth; horizontal <= lastWidth + increment * 0.1f; horizontal += increment) {
				horizontal = std::min(horizontal, 2.0f);
				float low = minimumScale, high = reference.peripheryTaa ? 1.0f : 0.9989f;
				auto candidate = fit(high, horizontal);
				if (!candidate)
					continue;
				for (unsigned step = 0; step < 15; ++step) {
					const float middle = (low + high) * 0.5f;
					if (const auto current = fit(middle, horizontal)) {
						high = middle;
						candidate = current;
					} else {
						low = middle;
					}
				}
				const float center = reference.peripheryTaa ? reference.centerScale : candidate->geometry.scale;
				for (unsigned eye = 0; eye < 2; ++eye)
					candidate->areaPercent += FoveatedMaskVisualization::MeasureCoverage(center, reference.feather, horizontal,
												  candidate->geometry.centers[eye * 2] - 0.5f, candidate->geometry.centers[eye * 2 + 1] - 0.5f,
												  reference.peripheryTaa, candidate->geometry.scale)
					                              .totalPercent *
					                          0.5f;
				// A full-image TAA fit is valid even when it saves no area.
				if (candidate->areaPercent < best.areaPercent || (reference.peripheryTaa && best.fullImage))
					best = *candidate;
			}
			firstWidth = std::max(1.0f, best.geometry.horizontalScale - increment);
			lastWidth = std::min(2.0f, best.geometry.horizontalScale + increment);
			increment /= 5.0f;
		}
		if (best.fullImage && reference.peripheryTaa && FoveatedCommon::IsActiveCoverage(reference.centerScale))
			return std::nullopt;
		return best;
	}
}
