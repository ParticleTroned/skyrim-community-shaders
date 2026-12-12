#pragma once

#include <cstddef>

namespace RE
{
	class BSGeometry;
}

namespace TerrainTessellationDecals
{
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
	/** Reports whether native decal lifetime tracking can safely admit smoothing. */
	bool IsAvailable() noexcept;
	/** Requires native rendering for protected geometry or when tracking is unavailable. */
	bool IsProtected(RE::BSGeometry* geometry) noexcept;
	/** Reports protection readiness and retained geometry without touching rendering state. */
	Status GetStatus();
}
