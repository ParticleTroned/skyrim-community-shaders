#pragma once

#include "TerrainTessellationBounds.h"
#include "TerrainTessellationSurface.h"

#include <RE/T/TESObjectLAND.h>
#include <d3d11.h>
#include <winrt/base.h>

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

/** Immutable terrain snapshots; engine geometry and its bounds remain owned until frame retirement. */
class TerrainTessellationCache
{
public:
	static constexpr uint32_t VertexCount = TerrainTessellationSurface::VertexCount;
	static constexpr uint32_t NativeIndexCount = TerrainTessellationSurface::NativeIndexCount;
	static constexpr uint32_t PatchIndexCount = TerrainTessellationSurface::PatchIndexCount;
	static constexpr uint32_t VertexStride = TerrainTessellationSurface::VertexStride;

	struct Cell
	{
		// Native identity checks use unfiltered knots; the immutable SRV holds every smoothing radius.
		TerrainTessellationSurface::Heights heights{};
		// Identities are resolved under the cache lock before any geometry is accessed.
		std::array<RE::BSGeometry*, 4> geometries{};
		winrt::com_ptr<ID3D11ShaderResourceView> heightView, patchBoundsView;
	};

	struct Quad
	{
		RE::NiPointer<RE::BSGeometry> geometry;
		std::shared_ptr<const Cell> cell;
		winrt::com_ptr<ID3D11Buffer> patchIndices;
		winrt::com_ptr<ID3D11Buffer> sourceVertices;
		winrt::com_ptr<ID3D11Buffer> sourceIndices;
		RE::BSGraphics::TriShape* originalRenderer = nullptr;
		ID3D11Buffer* originalVertexBuffer = nullptr;
		ID3D11Buffer* originalIndexBuffer = nullptr;
		uint64_t vertexDescriptor = 0;
		RE::NiPoint2 modelMinimum;
		RE::NiPoint2 modelMaximum;
		RE::NiPoint3 worldOrigin;
		TerrainTessellationSurface::Interval heightBounds{};
		uint32_t quadIndex = 0;
	};

	struct Status
	{
		bool enabled = false;
		bool failed = false;
		bool deviceRemoved = false;
		size_t cachedQuads = 0;
		size_t readyQuads = 0;
		uint64_t rejectedQuads = 0;
	};

	/** Seeds existing cells and publishes/restores bounds at the scene's frame boundary. */
	void Update(bool requested, bool resetFailure = false, bool materialDisplacement = false);
	/** Reads the frame-published admission gate without locking. */
	bool IsEnabled() const { return enabled.load(std::memory_order_acquire); }
	/** Retains one device for all captures; a changed device requires a new cache instance. */
	bool InitializeDevice(ID3D11Device* initialDevice);
	/** Copies validated LAND data; safe for concurrent landscape setup callbacks. */
	void CaptureLand(RE::TESObjectLAND* land);
	/** Returns only fully published quads whose native vertex data is still the captured layout. */
	std::shared_ptr<const Quad> Find(RE::BSGeometry* geometry) const;
	/** Retains a complete, matching cell under one lock for shared-border admission. */
	std::array<std::shared_ptr<const Quad>, 4> FindCell(const Quad& quad) const;
	/** Restores owned bounds and retires retained resources. Frame thread only. */
	void Clear();
	/** Reads cache state without GPU work. */
	Status GetStatus() const;
	/** Validates model and VR bounds before taking ownership of their expansion. */
	static bool CanExpandBounds(RE::BSGeometry& geometry);
	/** Shares ancestor ownership with decals displaced by this terrain cache. Render thread only. */
	bool AcquireDependentBounds(RE::BSGeometry& geometry, const RE::NiPoint3& minimum, const RE::NiPoint3& maximum,
		std::vector<TerrainTessellationBounds::Lease>& leases)
	{
		return multiBounds.Acquire(geometry, minimum, maximum, leases);
	}

private:
	struct Entry
	{
		std::shared_ptr<Quad> quad;
		RE::NiBound originalBound;
		RE::NiBound expandedBound;
		std::optional<RE::BSGeometry::VR_MODEL_BOUND_BOX> originalBox;
		std::optional<RE::BSGeometry::VR_MODEL_BOUND_BOX> expandedBox;
		std::vector<TerrainTessellationBounds::Lease> multiBoundLeases;
		bool ready = false;
	};
	struct Pending
	{
		RE::NiPointer<RE::BSGeometry> geometry;
		std::shared_ptr<Quad> quad;
		uint64_t generation = 0;
		bool complete = false;
	};
	struct Observation
	{
		RE::NiPointer<RE::BSGeometry> geometry;
		RE::BSGraphics::TriShape* renderer = nullptr;
		ID3D11Buffer* vertices = nullptr;
		ID3D11Buffer* indices = nullptr;
		const uint8_t* rawVertices = nullptr;
		const uint16_t* rawIndices = nullptr;
		uint64_t descriptor = 0;
		uint64_t rendererDescriptor = 0;
		std::array<uint32_t, 13> transform{};
		uint32_t vertexCount = 0, triangleCount = 0;
		uint64_t frame = 0;
	};

	void ObserveLoadedTerrain();
	void PublishAndRetire();
	void Capture(RE::TESObjectLAND* land, uint64_t expectedEpoch);
	void CheckResult(HRESULT result, const char* operation);
	winrt::com_ptr<ID3D11Buffer> GetPatchIndices(uint64_t expectedEpoch, ID3D11Device& captureDevice);
	void Reject(uint32_t count = 1);
	void Fail(uint64_t expectedEpoch, const char* reason) noexcept;
	void ApplyBounds(Entry& entry);
	static void RestoreBounds(Entry& entry);
	static bool Matches(const Quad& quad, bool verifyOrigin = false);
	static bool BoundsValid(const Entry& entry);

	std::atomic_bool enabled{ false };
	std::atomic_bool materialDisplacement{ false };
	std::atomic_bool failed{ false };
	std::atomic_bool deviceRemoved{ false };
	std::atomic_uint64_t epoch{ 0 };
#ifdef DEVBENCH_BRIDGE_ENABLED
	std::atomic_uint64_t rejectedQuads{ 0 };
#endif
	mutable std::shared_mutex mutex;
	std::unordered_map<RE::BSGeometry*, Entry> quads;
	std::unordered_map<RE::BSGeometry*, Pending> pendingQuads;
	uint64_t nextCaptureGeneration = 0;
	std::unordered_map<RE::BSGeometry*, Observation> observations;
	uint64_t observationFrame = 0;
	TerrainTessellationBounds multiBounds;
	winrt::com_ptr<ID3D11Buffer> patchIndexBuffer;
	winrt::com_ptr<ID3D11Device> device;
};
