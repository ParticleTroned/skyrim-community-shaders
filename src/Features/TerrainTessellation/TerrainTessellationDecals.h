#pragma once

#include "TerrainTessellationDecalDiagnostics.h"
#include "TerrainTessellationDecalSurface.h"

#include <RE/B/BSGeometry.h>
#include <RE/N/NiSmartPointer.h>
#include <cstddef>
#include <memory>
#include <vector>

namespace RE
{
	class BSGeometry;
}

namespace TerrainTessellationDecals
{
	/** Immutable native decal state; retaining geometry does not retain the owning decal. */
	struct Surface
	{
		RE::NiPointer<RE::BSGeometry> geometry;
		RE::NiBound nativeBound;
		RE::NiTransform transform;
		Footprint footprint;
	};
	struct Snapshot
	{
		std::shared_ptr<const Surface> surface;
		size_t sourceCount = 0;
		Footprint footprint;
	};
	struct Snapshots
	{
		std::array<Snapshot, MaximumFootprints> entries{};
		size_t count = 0;
		bool protectChunk = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
		Reason reason = Reason::UnknownCoverage;
#endif
	};
	struct Candidate
	{
		std::shared_ptr<const Surface> surface;
		RE::NiPointer<RE::BSGeometry> terrain;
	};
	struct Status
	{
		bool installed = false;
		bool failed = false;
		size_t trackedDecals = 0;
		size_t protectedQuads = 0;
		size_t associations = 0;
	};

	/** Installs collector and lifetime hooks before any game terrain or decals are loaded. */
	bool Install();
	/** Retires expired protection at the render frame boundary, before depth and colour passes. */
	void AdvanceFrame() noexcept;
	/** Enables bounded surface snapshots only while a decal surface mode is requested. */
	void RequestSurfaceTracking(bool enabled) noexcept;
	/** Reports whether native decal lifetime tracking can safely admit smoothing. */
	bool IsAvailable() noexcept;
	/** Requires native rendering for protected geometry or when tracking is unavailable. */
	bool IsProtected(RE::BSGeometry* geometry) noexcept;
	/** Copies bounded immutable decal coverage for one terrain chunk under the tracking lock. */
	Snapshots GetSnapshots(RE::BSGeometry* geometry);
	/** Retains single-source candidates for render-thread preparation before scene culling. */
	void GetFollowingCandidates(std::vector<Candidate>& candidates);
	/** Reports protection readiness and retained geometry without touching rendering state. */
	Status GetStatus();
}
