#include "GrassBucketRenderer.h"
#include "Diagnostics/GrassUploadDetail.h"

#include "Buffer.h"
#include "Features/AdaptiveBrightness.h"
#include "Features/GrassCollision.h"
#include "Features/GrassLighting.h"
#include "Features/GrassOptimizations.h"
#include "Features/GrassPlacement.h"
#include "Globals.h"
#include "GpuPass.h"
#include "GrassBucketPreparation.h"
#include "GrassCapturePreparation.h"
#include "GrassCullView.h"
#include "GrassCullingHierarchy.h"
#include "GrassD3DState.h"
#include "GrassFadeHistory.h"
#include "GrassFadePolicy.h"
#include "GrassFrustum.h"
#include "GrassHiZ.h"
#include "GrassHiZPolicy.h"
#include "GrassInstancePacking.h"
#include "GrassLODCache.h"
#include "GrassOcclusionPolicy.h"
#include "GrassPassCache.h"
#include "GrassRecordLayout.h"
#include "GrassRecordRanges.h"
#include "GrassRuntime.h"
#include "GrassTelemetry.h"
#include "GrassTextureCache.h"
#include "Hooks.h"
#include "ShaderCache.h"
#include "State.h"
#include "TruePBR.h"
#include "Util.h"
#include "Utils/Finite.h"
#include "Utils/LazyShader.h"
#include "Utils/ShaderCompiler.h"
#include "Utils/VRMapGrass.h"
#include <DirectXPackedVector.h>

#include <BS_thread_pool.hpp>
#include <ankerl/unordered_dense.h>
#include <bit>
#include <chrono>
#include <cstring>
#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <detours/detours.h>
#include <filesystem>
#include <future>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string_view>
#include <tuple>
#include <unordered_map>
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <unordered_set>
#endif

namespace GrassUploadDetail = CSX::ProfilerRecording::GrassUploadDetail;

namespace
{
#if defined(ENABLE_SKYRIM_SE) || defined(ENABLE_SKYRIM_AE)
	uintptr_t FindFlatGrassDrawCall(uintptr_t function, uintptr_t target)
	{
		// These bounds enclose the native SE/AE loop, not an individual draw call.
		const auto begin = function + REL::Relocate(0x660, 0x648);
		const auto end = function + REL::Relocate(0x759, 0x73A);
		constexpr size_t maxInstructionBytes = 15;
		const auto text = REL::Module::get().segment(REL::Segment::textx);
		if (begin < text.address() || end <= begin || end - text.address() > text.size() ||
			text.size() - (end - text.address()) < maxInstructionBytes)
			return 0;
		uintptr_t match = 0;
		__try {
			for (auto instruction = begin; instruction < end;) {
				void* destination = nullptr;
				const auto next = reinterpret_cast<uintptr_t>(DetourCopyInstruction(nullptr, nullptr, reinterpret_cast<void*>(instruction), &destination, nullptr));
				if (next <= instruction || next - instruction > maxInstructionBytes || next > end)
					return 0;
				if (next - instruction == 5 && *reinterpret_cast<const uint8_t*>(instruction) == 0xE8 && reinterpret_cast<uintptr_t>(destination) == target) {
					if (match)
						return 0;
					match = instruction;
				}
				instruction = next;
			}
		} __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
			return 0;
		}
		return match;
	}
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
	inline constexpr UINT kCullUAVCount = 4;
#else
	inline constexpr UINT kCullUAVCount = 3;
#endif
	struct QueueGroup : GrassPolicy::FrameQueue<RE::BSMultiStreamInstanceTriShape>
	{
		std::vector<RE::BSMultiStreamInstanceTriShape*> members;
		uint32_t instances = 0, slices = 0;
		bool batching = true;
		std::atomic_bool compatible{ true };
		GrassPolicy::WindHistory windHistory;  // Render-thread owned; visibility only selects the representative.
	};
	struct QueuedGroup;
	struct Lifetime
	{
		std::atomic_bool alive{ true };
		std::atomic_uint64_t generation{ 0 };
		std::atomic_uint64_t observedFrame{ UINT64_MAX };
		GrassPolicy::FadeHistory<RE::BSGraphics::VertexBuffer*> fadeHistory;
		uint64_t queuedEpoch = 0;
		size_t queuedIndex = 0;
	};
	struct QueuedShape
	{
		RE::NiPointer<RE::BSMultiStreamInstanceTriShape> shape;
		std::shared_ptr<Lifetime> lifetime;
	};
	struct QueuedGroup
	{
		uint32_t frame;
		RE::BSMultiStreamInstanceTriShape* representative;
		std::shared_ptr<QueueGroup> queue;
		std::vector<QueuedShape> members;
	};
	struct Group
	{
		RE::BSGraphics::VertexBuffer* identity;
		winrt::com_ptr<ID3D11Buffer> buffer;
		uint32_t count;
		float fade;
		bool visible;
		std::shared_ptr<const std::vector<uint8_t>> bytes;
		std::shared_ptr<const std::vector<GrassInstancePacking::Record>> compact;
		std::array<float, 3> lo{}, hi{};
		float minVariance = 0, maxVariance = 0, maxBasisNorm = 0;
		bool boundsKnown = false;
		float birthTime = 0;
		uint32_t engineIndex = 0;
	};
	struct Source
	{
		RE::BSMultiStreamInstanceTriShape* identity;
		std::shared_ptr<Lifetime> lifetime;
		RE::NiPointer<RE::BSShaderProperty> property;
		RE::NiPointer<RE::NiAlphaProperty> alphaProperty;
		uint16_t alphaFlags = 0;
		uint8_t alphaThreshold = 0;
		RE::NiPointer<RE::NiSourceTexture> texture;
		GrassRuntime::GroupLayout groupLayout;
		RE::BSShaderMaterial* material;
		RE::BSGraphics::TriShape* mesh;
		winrt::com_ptr<ID3D11Buffer> vertices, indices;
		uint64_t descriptor, flags;
		uint32_t triangles, vertexCount, vertexBytes, indexBytes, capturedFrame;
		GrassPolicy::Residency residency;
		uint64_t generation = 0;
		uint64_t nativeVisibleFrame = UINT64_MAX;
		uint64_t cpuRecordBytes = 0;
		bool compactRecords = false;
		float wavePeriod, renderDistance;
		RE::NiPoint3 origin;
		std::vector<RE::BSLight*> lights;
		uint32_t lightMask;
		RE::NiBound bound;
		std::string model;
		std::vector<Group> groups;
		std::shared_ptr<QueueGroup> queue;
	};
	struct Slice
	{
		uint32_t first, count, end;
		float previousPlacementDelta = 0;
		std::array<float, 4> originFade;
	};
	static_assert(sizeof(Slice) == 32);
	struct FrustumParameters
	{
		std::array<std::array<float, 4>, 12> planes{};
		uint32_t valid = 0;
		std::array<uint32_t, 3> padding{};
	};
	static_assert(sizeof(FrustumParameters) == 208);
	struct Parameters
	{
		uint32_t instances, slices, capacity, eyes;
		uint32_t frustum, density, midEnabled, farEnabled;
		float minPixels, fullPixels, minDensity, bandPixels;
		float midPixels, farPixels, bias, height;
		std::array<float, 4> origin, bound;
		uint32_t depthWidth, depthHeight, depthMips, collision;
		std::array<float, 4> depthScale;
		float meshCostBias, costBiasStartDistance, invisibleFadeCull, renderDistance;
		float edgeFadeStart, simpleShadingPixelSize, qualityRadius;
		uint32_t projectionModes;
		uint32_t overrideDistance;
		float collisionDistance;
		uint32_t sliceOffset = 0;
		float collisionStrength = GrassCollision::kDefaultCollisionStrength;
		std::array<uint32_t, 4> indexCounts{};
		std::array<float, 4> meshWeights{};
		std::array<float, 4> farDensity{};
		uint32_t farPolicy = 0, proportionalFade = 0;
		std::array<float, 2> projectionAsymptote{};
		float alphaThreshold = 0;
		uint32_t refineHiZ = 0;
		float occlusionTightness = 1.0f;
		uint32_t padding = 0;
	};
	static_assert(sizeof(Parameters) == 256 && offsetof(Parameters, projectionModes) == 156 && offsetof(Parameters, collisionStrength) == 172 &&
				  offsetof(Parameters, indexCounts) == 176 && offsetof(Parameters, meshWeights) == 192 &&
				  offsetof(Parameters, farDensity) == 208 && offsetof(Parameters, farPolicy) == 224 &&
				  offsetof(Parameters, projectionAsymptote) == 232 && offsetof(Parameters, alphaThreshold) == 240 && offsetof(Parameters, refineHiZ) == 244 &&
				  offsetof(Parameters, occlusionTightness) == 248);
	using LODLookup = std::tuple<std::string_view, uint64_t, uintptr_t, uint32_t>;
	struct LODKey
	{
		std::string model;
		uint64_t descriptor;
		RE::NiPointer<RE::NiSourceTexture> texture;
		uint32_t tier;
		LODLookup Lookup() const
		{
			return { model, descriptor, reinterpret_cast<uintptr_t>(texture.get()), tier };
		}
		bool operator<(const LODKey& other) const { return Lookup() < other.Lookup(); }
		bool operator<(const LODLookup& other) const { return Lookup() < other; }
		friend bool operator<(const LODLookup& left, const LODKey& right) { return left < right.Lookup(); }
	};
	struct DrawConstants
	{
		uint32_t enabled, eye, base;
		float collisionDistance;
		std::array<float, 4> origin;
		float canopyHeight = -1.f;
		std::array<float, 3> padding{};
	};
	static_assert(sizeof(DrawConstants) == 48 && offsetof(DrawConstants, collisionDistance) == 12 && offsetof(DrawConstants, canopyHeight) == 32);
	struct Mesh
	{
		RE::NiPointer<RE::NiNode> owner;
		winrt::com_ptr<ID3D11Buffer> vertices, indices;
		uint64_t descriptor = 0;
		uint32_t indexCount = 0;
		float radius = 0;
		float coverageRadius = 0;
		float canopyHeight = -1.f;
		bool farLOD = false;
	};
	using Outcome = GrassPassCache::Outcome;
	using PassKey = GrassPassCache::Key;
#ifdef DEVBENCH_BRIDGE_ENABLED
	inline constexpr uint32_t kDiagnosticCounterCount = 22;
	enum class CaptureRejection : size_t
	{
		Unavailable,
		Geometry,
		Source,
		Mesh,
		Fade,
		GroupCapacity,
		GroupBuffer,
		Empty,
		FrameCapacity,
		Allocation,
		Stale,
		Destroyed,
		PreparationPending,
		Count
	};
	enum class DrawRejection : size_t
	{
		Shader,
		Capacity,
		DepthTarget,
		Destroyed,
		Regenerated,
		Resources,
		Layout,
		GeometryConstants,
		StereoConstants,
		Viewport,
		QueueMembership,
		Count
	};
#endif
	struct Admission
	{
		size_t bucket, source;
	};
	using SliceRun = GrassPreparation::Run;
	struct RecordAllocation
	{
		uint32_t base = UINT32_MAX;
		uint32_t stride = GrassPolicy::kRecordBytes;
	};
	struct CullResult
	{
		uint32_t capacity = 0, slots = 0;
	};
	struct CullBuffers
	{
		std::unique_ptr<Buffer> output, extras, arguments;
		uint32_t capacity = 0, argumentCapacity = 0;
		bool packed = false;
		GrassPolicy::CullCapacityRetention retention;
	};
	struct CullBucketInput
	{
		uint32_t dispatchStart, recordBase, outputBase, argsBase;
		std::array<uint32_t, 4> counts;
		std::array<float, 4> origin, bound;
		std::array<uint32_t, 4> indexCounts;
		std::array<float, 4> meshWeights;
		float qualityRadius, farCoverage, alphaThreshold;
		uint32_t flags;
		std::array<float, 76> geometry;
		FrustumParameters frustum;
	};
	static_assert(sizeof(CullBucketInput) == 624 && offsetof(CullBucketInput, geometry) == 112 && offsetof(CullBucketInput, frustum) == 416);
	struct SharedCullBucketInput
	{
		std::array<uint32_t, 28> metadata;
		GrassCullView::Local view;
	};
	static_assert(sizeof(SharedCullBucketInput) == 288 && offsetof(SharedCullBucketInput, view) == 112);
	struct DispatchParameters
	{
		uint32_t buckets, firstGroup, groups, rowWidth;
		uint32_t disableAlphaRejection = 0;
		std::array<uint32_t, 3> padding{};
	};
	static_assert(sizeof(DispatchParameters) == 32);
	struct CullPlan
	{
		std::array<float, 152> geometry{};
		FrustumParameters frustum;
		Parameters params{};
		std::array<Mesh, 3> meshes;
		std::array<winrt::com_ptr<ID3D11InputLayout>, 3> layouts;
		uint32_t slot = 0, outputBase = 0, argsBase = 0, dispatchStart = 0;
		bool prepared = false, empty = false, alphaDepthWritten = false;
		RE::BSShader* setupShader = nullptr;
		RE::BSMultiStreamInstanceTriShape* setupShape = nullptr;
		uint32_t setupFlags = 0;
		/** @brief Release draw owners; constants are overwritten before the plan is prepared again. */
		void Retire()
		{
			meshes = {};
			layouts = {};
			prepared = empty = alphaDepthWritten = false;
			setupShader = nullptr;
			setupShape = nullptr;
			params.alphaThreshold = 0;
		}
	};
	inline constexpr uint32_t kCullArgumentBytes = 6 * 32;
	inline constexpr uint32_t kFrameSlotBytes = 2304, kSlotsPerPage = 28, kDrawOffset = 768;
	static_assert(kFrameSlotBytes * kSlotsPerPage <= D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16);
	static_assert(GrassPolicy::kMaxResidentRecordBytes / GrassInstancePacking::kStride <= (1u << 24));
	struct Bucket
	{
		Bucket() = default;
		Bucket(Bucket&&) = default;
		Bucket& operator=(Bucket&&) = default;
		Bucket(const Bucket&) = delete;
		Bucket& operator=(const Bucket&) = delete;
		std::vector<Source> sources;
		std::vector<SliceRun> runs;
		GrassCulling::Hierarchy culling, smallCulling;
		bool smallCullingFailed = false;
		uint32_t instances = 0;
		GrassPassCache::Cache outcomes;
		std::shared_ptr<RecordAllocation> records;
		CullResult result;
		CullPlan plan;
		uint32_t recordsCapacity = 0;
		GrassRecordRanges::Dirty dirtyRecords;
		uint32_t RecordStride() const { return records ? records->stride : GrassPolicy::kRecordBytes; }
		uint32_t RecordUnits() const { return recordsCapacity * RecordStride() / GrassInstancePacking::kStride; }
	};

	void CacheRuns(Bucket& bucket)
	{
		bucket.culling = {};
		bucket.smallCulling = {};
		bucket.smallCullingFailed = false;
		GrassPreparation::BuildRuns(bucket.runs, bucket.sources.size(), [&](size_t source) -> const Source& { return bucket.sources[source]; });
	}

	GrassCulling::Bounds MakeCullBounds(const GrassPreparation::Run& run, const Source& source,
		float radius, float qualityRadius, const std::array<float, 3>& origin, const std::array<float, 3>& scaleMask)
	{
		float scale = 0;
		bool nonzeroScale = false, finiteScale = true;
		GrassCulling::Bounds bounds;
		for (size_t axis = 0; axis < 3; ++axis) {
			const float low = 1 + run.minVariance * scaleMask[axis], high = 1 + run.maxVariance * scaleMask[axis];
			finiteScale &= std::isfinite(low) && std::isfinite(high);
			nonzeroScale |= (low > 0 && high > 0) || (low < 0 && high < 0);
			scale = std::max({ scale, std::abs(low), std::abs(high) });
			const float offset = source.origin[axis] - origin[axis];
			bounds.lo[axis] = run.lo[axis] + offset;
			bounds.hi[axis] = run.hi[axis] + offset;
		}
		bounds.reach = (source.bound.center.Length() + radius) * scale * run.basis;
		bounds.known = run.known && finiteScale && nonzeroScale;
		bounds.minimumRadius = bounds.maximumRadius = nonzeroScale && finiteScale ?
		                                                  qualityRadius * std::max(1.0f, 1.0f + run.maxVariance) :
		                                                  0;
		return bounds;
	}

	void CacheCullBounds(Bucket& bucket, float radius, const std::array<float, 3>& origin, const std::array<float, 3>& scaleMask, size_t& spatialBudget)
	{
		GrassCulling::Hierarchy::Key key{ std::bit_cast<uint32_t>(radius) };
		for (size_t axis = 0; axis < 3; ++axis) {
			key[axis + 1] = std::bit_cast<uint32_t>(origin[axis]);
			key[axis + 4] = std::bit_cast<uint32_t>(scaleMask[axis]);
		}
		const bool orderingFailed = bucket.culling.SpatialOrderingFailed();
		bucket.culling.Update(key, bucket.runs.size(), [&](size_t index) {
			const auto& run = bucket.runs[index];
			const auto& source = bucket.sources[run.source];
            return MakeCullBounds(run, source, radius, bucket.sources.front().bound.radius, origin, scaleMask); }, &spatialBudget);
		if (!orderingFailed && bucket.culling.SpatialOrderingFailed())
			logger::warn("Grass spatial ordering allocation failed; retaining unsorted culling");
	}

	GrassCulling::Bounds SmallCullBounds(const Bucket& bucket, size_t chunk, float radius,
		const std::array<float, 3>& origin, const std::array<float, 3>& scaleMask)
	{
		const uint32_t first = uint32_t(chunk) * 64, end = std::min(first + 64, bucket.instances);
		uint32_t offset = 0;
		GrassCulling::Bounds total;
		bool any = false;
		for (const auto& source : bucket.sources) {
			for (const auto& group : source.groups) {
				const auto begin = std::max(first, offset), limit = std::min(end, offset + group.count);
				if (begin < limit) {
					if (!group.boundsKnown || (!group.compact && !group.bytes))
						return {};
					GrassPreparation::Run run{};
					run.lo.fill(std::numeric_limits<float>::max());
					run.hi.fill(std::numeric_limits<float>::lowest());
					run.minVariance = group.minVariance;
					run.maxVariance = group.maxVariance;
					run.basis = group.maxBasisNorm;
					run.known = true;
					for (uint32_t index = begin - offset; index < limit - offset; ++index) {
						std::array<uint16_t, 3> root{};
						if (group.compact) {
							const auto& record = (*group.compact)[index];
							root = { uint16_t(record[0]), uint16_t(record[0] >> 16), uint16_t(record[1]) };
						} else
							std::memcpy(root.data(), group.bytes->data() + size_t(index) * GrassPolicy::kRecordBytes, sizeof(root));
						for (size_t axis = 0; axis < 3; ++axis) {
							const float value = DirectX::PackedVector::XMConvertHalfToFloat(root[axis]);
							if (!std::isfinite(value))
								return {};
							run.lo[axis] = std::min(run.lo[axis], value);
							run.hi[axis] = std::max(run.hi[axis], value);
						}
					}
					const auto bounds = MakeCullBounds(run, source, radius, bucket.sources.front().bound.radius, origin, scaleMask);
					total = any ? GrassCulling::Union(total, bounds) : bounds;
					any = true;
				}
				offset += group.count;
				if (offset >= end)
					return total;
			}
		}
		return {};
	}

	uint32_t SourceRecordStride(const Bucket& bucket)
	{
		return std::ranges::all_of(bucket.sources, [](const Source& source) { return source.compactRecords; }) ?
		           GrassInstancePacking::kStride :
		           GrassPolicy::kRecordBytes;
	}
	struct RecordContent
	{
		enum class Kind : uint8_t
		{
			Compact,
			NativeBuffer,
			NativeBytes
		};
		const void* source;
		const void* lifetime;
		const void* data;
		const void* nativeGroup;
		uint64_t generation;
		uint32_t count;
		Kind kind;
		bool operator==(const RecordContent&) const = default;
	};
	RecordContent ContentOf(const Source& source, const Group& group, uint32_t stride)
	{
		if (stride == GrassInstancePacking::kStride)
			return { source.identity, source.lifetime.get(), group.compact.get(), nullptr, 0, group.count, RecordContent::Kind::Compact };
		if (group.buffer)
			return { source.identity, source.lifetime.get(), group.buffer.get(), group.identity, source.generation, group.count, RecordContent::Kind::NativeBuffer };
		return { source.identity, source.lifetime.get(), group.bytes.get(), nullptr, 0, group.count, RecordContent::Kind::NativeBytes };
	}
	struct RecordGroups
	{
		const Bucket& bucket;
		size_t source = 0, group = 0;
		uint32_t offset = 0;
		explicit RecordGroups(const Bucket& owner) : bucket(owner) { SkipEmpty(); }
		void SkipEmpty()
		{
			while (!Done() && group == bucket.sources[source].groups.size()) {
				++source;
				group = 0;
			}
		}
		bool Done() const { return source == bucket.sources.size(); }
		const Source& Owner() const { return bucket.sources[source]; }
		const Group& Value() const { return Owner().groups[group]; }
		uint32_t End() const
		{
			if (offset > bucket.instances || Value().count > bucket.instances - offset)
				throw std::length_error("Grass group exceeds its record range");
			return offset + Value().count;
		}
		void Next()
		{
			offset = End();
			++group;
			SkipEmpty();
		}
	};
	size_t RecordLayoutHash(const Bucket& bucket)
	{
		size_t value = bucket.instances;
		const auto combine = [&](size_t item) {
			value ^= item + 0x9e3779b9 + (value << 6) + (value >> 2);
		};
		const auto stride = SourceRecordStride(bucket);
		combine(stride);
		combine(bucket.sources.size());
		for (const auto& source : bucket.sources) {
			combine(source.groups.size());
			for (const auto& group : source.groups) {
				const auto key = ContentOf(source, group, stride);
				for (const auto pointer : { key.source, key.lifetime, key.data, key.nativeGroup })
					combine(std::hash<const void*>{}(pointer));
				combine(std::hash<uint64_t>{}(key.generation));
				combine(key.count);
				combine(static_cast<uint32_t>(key.kind));
			}
		}
		return value;
	}
	bool SameRecords(const Bucket& current, const Bucket& previous)
	{
		const auto stride = SourceRecordStride(current);
		if (current.sources.size() != previous.sources.size() || current.instances != previous.instances ||
			previous.dirtyRecords.Total() != previous.instances || stride != previous.RecordStride())
			return false;
		uint64_t total = 0;
		for (size_t i = 0; i < current.sources.size(); ++i) {
			const auto& a = current.sources[i];
			const auto& b = previous.sources[i];
			if (a.groups.size() != b.groups.size())
				return false;
			for (size_t j = 0; j < a.groups.size(); ++j) {
				const auto key = ContentOf(a, a.groups[j], stride);
				if (!key.data || !key.lifetime || key != ContentOf(b, b.groups[j], stride))
					return false;
				total += key.count;
			}
		}
		return total == current.instances;
	}
	GrassRecordRanges::Dirty ChangedRecordRanges(const Bucket& current, const Bucket& previous)
	{
		const auto stride = SourceRecordStride(current);
		if (!previous.records || previous.records->base == UINT32_MAX || stride != previous.RecordStride() || previous.dirtyRecords.Total() != previous.instances)
			return GrassRecordRanges::Dirty::Full(current.instances);
		GrassRecordRanges::Dirty changed(current.instances);
		const auto mergeGap = GrassRecordRanges::kMergeGapBytes / stride;
		const auto pending = previous.dirtyRecords.Ranges();
		size_t dirty = 0;
		RecordGroups before(previous), after(current);
		for (; !after.Done(); after.Next()) {
			const auto end = after.End();
			while (!before.Done() && before.offset < after.offset) before.Next();
			const auto key = ContentOf(after.Owner(), after.Value(), stride);
			if (before.Done() || before.offset != after.offset || !key.data || !key.lifetime ||
				key != ContentOf(before.Owner(), before.Value(), stride)) {
				changed.Add(after.offset, end, mergeGap);
				continue;
			}
			// Shared immutable ownership proves content identity; incomplete uploads still remain dirty.
			while (dirty < pending.size() && pending[dirty].end <= after.offset) ++dirty;
			for (size_t i = dirty; i < pending.size() && pending[i].first < end; ++i)
				changed.Add(std::max(after.offset, pending[i].first), std::min(end, pending[i].end), mergeGap);
		}
		if (after.offset != current.instances)
			throw std::length_error("Grass groups do not cover their record range");
		return changed;
	}
	template <bool Cancellable = false>
	void CacheRootBounds(Group& group, const void* bytes, std::stop_token stop = {})
	{
		if (!bytes || !group.count)
			return;
		group.compact.reset();
		group.boundsKnown = false;
		group.maxBasisNorm = 0;
		group.lo.fill(std::numeric_limits<float>::max());
		group.hi.fill(std::numeric_limits<float>::lowest());
		group.minVariance = std::numeric_limits<float>::max();
		group.maxVariance = std::numeric_limits<float>::lowest();
		std::shared_ptr<std::vector<GrassInstancePacking::Record>> compact;
		try {
			compact = std::make_shared<std::vector<GrassInstancePacking::Record>>(group.count);
		} catch (const std::bad_alloc&) {
			logger::warn("Grass instance compression unavailable; retaining native records");
		}
		bool nondegenerate = true;
		for (uint32_t instance = 0; instance < group.count; ++instance) {
			if constexpr (Cancellable) {
				if ((instance & 255) == 0 && stop.stop_requested())
					return;
			}
			std::array<uint16_t, 16> packed{};
			std::array<float, 16> record{};
			if (!GrassInstancePacking::Decode(static_cast<const uint8_t*>(bytes) + instance * GrassPolicy::kRecordBytes, packed, record))
				return;
			for (size_t axis = 0; axis < group.lo.size(); ++axis) {
				group.lo[axis] = std::min(group.lo[axis], record[axis]);
				group.hi[axis] = std::max(group.hi[axis], record[axis]);
			}
			group.minVariance = std::min(group.minVariance, record[13]);
			group.maxVariance = std::max(group.maxVariance, record[13]);
			const std::array<std::array<float, 3>, 3> rows{ std::array{ record[4], record[5], record[6] },
				std::array{ record[8], record[9], record[10] }, std::array{ record[12], record[7], record[11] } };
			const float norm = GrassPolicy::BasisNorm(rows);
			group.maxBasisNorm = std::max(group.maxBasisNorm, norm);
			nondegenerate &= std::isfinite(norm) && norm > 0;
			if (compact && !GrassInstancePacking::PackDecoded(packed, record, (*compact)[instance]))
				compact.reset();
		}
		if (compact) {
			group.compact = std::move(compact);
			group.maxBasisNorm += GrassInstancePacking::kBoundsSlack;
		}
		group.boundsKnown = nondegenerate;
	}
	GrassCapturePreparation::Key CaptureKey(const Lifetime& lifetime, uint64_t generation, const Group& group)
	{
		return { reinterpret_cast<uintptr_t>(&lifetime), reinterpret_cast<uintptr_t>(group.identity),
			reinterpret_cast<uintptr_t>(group.identity->m_data), reinterpret_cast<uintptr_t>(group.identity->buffer),
			generation, group.engineIndex, group.count };
	}
	void ApplyPreparedBounds(Group& group, const Group& prepared)
	{
		group.compact = prepared.compact;
		group.lo = prepared.lo;
		group.hi = prepared.hi;
		group.minVariance = prepared.minVariance;
		group.maxVariance = prepared.maxVariance;
		group.maxBasisNorm = prepared.maxBasisNorm;
		group.boundsKnown = prepared.boundsKnown;
	}
	void DiscardCompactRecords(Source& source)
	{
		for (auto& group : source.groups) {
			if (!group.compact)
				continue;
			source.cpuRecordBytes -= uint64_t(group.count) * GrassInstancePacking::kStride;
			group.compact.reset();
		}
		source.compactRecords = false;
	}
	bool ReuseGroupRecords(Group& snapshot, std::span<const Group> previousGroups, ID3D11Buffer* nativeBuffer)
	{
		const auto cached = std::lower_bound(previousGroups.begin(), previousGroups.end(), snapshot.engineIndex,
			[](const Group& previous, uint32_t key) { return previous.engineIndex < key; });
		if (cached == previousGroups.end() || cached->engineIndex != snapshot.engineIndex || cached->identity != snapshot.identity ||
			cached->count != snapshot.count || (cached->buffer && cached->buffer.get() != nativeBuffer))
			return false;
		const auto fade = snapshot.fade;
		const auto visible = snapshot.visible;
		snapshot = *cached;
		snapshot.fade = fade;
		snapshot.visible = visible;
		return true;
	}
	bool Finite(const RE::NiPoint3& point) { return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z); }
	bool ValidMeshDescriptor(uint64_t descriptor)
	{
		const auto desc = std::bit_cast<RE::BSGraphics::VertexDesc>(descriptor);
		using Vertex = RE::BSGraphics::Vertex;
		if (!desc.HasFlag(Vertex::VF_VERTEX) || !desc.HasFlag(Vertex::VF_UV) || !desc.HasFlag(Vertex::VF_NORMAL) || !desc.HasFlag(Vertex::VF_COLORS))
			return false;
		const bool fullPosition = desc.HasFlag(Vertex::VF_FULLPREC) || desc.GetAttributeOffset(Vertex::VA_TEXCOORD0) >= 16;
		return GrassPolicy::MeshAttributesValid(GrassPolicy::MeshStride(descriptor), fullPosition ? 16u : 8u,
			desc.GetAttributeOffset(Vertex::VA_TEXCOORD0), desc.GetAttributeOffset(Vertex::VA_NORMAL), desc.GetAttributeOffset(Vertex::VA_COLOR));
	}
	bool Identity(const RE::NiTransform& transform) { return GrassRuntime::HasTranslationOnly(transform); }

	bool CurrentContract(const Source& source)
	{
		if (!source.property || source.property->material != source.material || source.property->flags.underlying() != source.flags ||
			source.property->GetBaseTexture() != source.texture.get())
			return false;
		const auto& data = GrassRuntime::GetPropertyData(static_cast<const RE::BSGrassShaderProperty*>(source.property.get()), globals::game::isVR);
		return GrassRuntime::MatchesPersistentProperty(data, source.wavePeriod, source.lightMask, source.lights);
	}
	bool CurrentGroups(const Source& source)
	{
		return source.groupLayout == GrassRuntime::CaptureGroupLayout(source.identity->GetMultiStreamTrishapeRuntimeData());
	}
	// The capture lock and live lifetime token keep the native shape valid during these reads.
	bool CurrentGeometry(const Source& source)
	{
		auto& shape = *source.identity;
		const auto& geometry = shape.GetGeometryRuntimeData();
		const auto& runtime = shape.GetMultiStreamTrishapeRuntimeData();
		const auto& mesh = shape.GetTrishapeRuntimeData();
		const auto& bound = shape.GetModelData().modelBound;
		return geometry.shaderProperty.get() == source.property.get() &&
		       geometry.alphaProperty.get() == source.alphaProperty.get() &&
		       (!source.alphaProperty || (source.alphaProperty->alphaFlags == source.alphaFlags && source.alphaProperty->alphaThreshold == source.alphaThreshold)) &&
		       geometry.rendererData && geometry.rendererData == source.mesh &&
		       source.vertices.get() == reinterpret_cast<ID3D11Buffer*>(geometry.rendererData->vertexBuffer) &&
		       source.indices.get() == reinterpret_cast<ID3D11Buffer*>(geometry.rendererData->indexBuffer) &&
		       source.descriptor == std::bit_cast<uint64_t>(geometry.vertexDesc) &&
		       source.triangles == mesh.triangleCount && source.vertexCount == mesh.vertexCount &&
		       Identity(shape.world) && source.origin == shape.world.translate &&
		       source.bound.center == bound.center && source.bound.radius == bound.radius &&
		       source.renderDistance == runtime.renderDistance;
	}
	bool CompatibleCaptured(const Source& a, const Source& b)
	{
		const bool sameBuffers = a.vertices == b.vertices && a.indices == b.indices;
		const bool sameModelMesh = !a.model.empty() && a.model == b.model &&
		                           a.vertexCount == b.vertexCount && a.vertexBytes == b.vertexBytes && a.indexBytes == b.indexBytes;
		return (sameBuffers || sameModelMesh) && a.material == b.material &&
		       a.descriptor == b.descriptor && a.flags == b.flags && a.alphaFlags == b.alphaFlags && a.alphaThreshold == b.alphaThreshold && a.triangles == b.triangles &&
		       a.lights == b.lights && a.lightMask == b.lightMask && a.renderDistance == b.renderDistance && a.wavePeriod == b.wavePeriod && a.model == b.model &&
		       a.bound.radius == b.bound.radius && a.bound.center == b.bound.center;
	}
	bool Compatible(const Source& a, const Source& b)
	{
		return CurrentContract(a) && CurrentContract(b) && CompatibleCaptured(a, b);
	}
	bool HasNormalizedAlpha(ID3D11ShaderResourceView* view)
	{
		if (!view)
			return false;
		D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
		view->GetDesc(&desc);
		if (desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D)
			return false;
		switch (desc.Format) {
		case DXGI_FORMAT_R8G8B8A8_UNORM:
		case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
		case DXGI_FORMAT_B8G8R8A8_UNORM:
		case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
		case DXGI_FORMAT_B8G8R8X8_UNORM:
		case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
		case DXGI_FORMAT_R16G16B16A16_UNORM:
		case DXGI_FORMAT_R10G10B10A2_UNORM:
		case DXGI_FORMAT_BC1_UNORM:
		case DXGI_FORMAT_BC1_UNORM_SRGB:
		case DXGI_FORMAT_BC2_UNORM:
		case DXGI_FORMAT_BC2_UNORM_SRGB:
		case DXGI_FORMAT_BC3_UNORM:
		case DXGI_FORMAT_BC3_UNORM_SRGB:
		case DXGI_FORMAT_BC7_UNORM:
		case DXGI_FORMAT_BC7_UNORM_SRGB:
			return true;
		default:
			return false;
		}
	}

	float AlphaCullThreshold(const Source& source, float nativeReference)
	{
		const auto* alpha = source.alphaProperty.get();
		if (!alpha || !alpha->GetAlphaTesting() || alpha->GetAlphaBlending() || !std::isfinite(nativeReference) || nativeReference <= 0 || nativeReference > 1)
			return 0;
		const auto comparison = RE::NiAlphaProperty::TestFunction((source.alphaFlags >> 10) & 7);
		if (comparison != RE::NiAlphaProperty::TestFunction::kGreater && comparison != RE::NiAlphaProperty::TestFunction::kGreaterEqual)
			return 0;
		const auto* texture = source.texture ? source.texture->rendererTexture : nullptr;
		if (!texture || !HasNormalizedAlpha(reinterpret_cast<ID3D11ShaderResourceView*>(texture->resourceView)))
			return 0;
		// Both the material's cutout threshold and the active native reference bound rejection.
		return std::min(nativeReference, source.alphaThreshold / 255.0f);
	}

	size_t CompatibilityHash(const Source& source)
	{
		size_t value = 0;
		const auto combine = [&]<class T>(const T& item) {
			value ^= std::hash<T>{}(item) + 0x9e3779b9 + (value << 6) + (value >> 2);
		};
		if (source.model.empty()) {
			combine(source.vertices.get());
			combine(source.indices.get());
		} else {
			combine(source.vertexCount);
			combine(source.vertexBytes);
			combine(source.indexBytes);
		}
		combine(source.material);
		combine(source.descriptor);
		combine(source.flags);
		combine(source.alphaFlags);
		combine(source.alphaThreshold);
		combine(source.triangles);
		combine(source.model);
		return value;
	}
	std::unique_ptr<Buffer> RawBuffer(uint32_t bytes, UINT bind, UINT misc, const char* name, ID3D11Device* device = nullptr)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = bytes;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = bind;
		desc.MiscFlags = misc | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
		auto result = std::make_unique<Buffer>(desc, nullptr, name, device);
		if (bind & D3D11_BIND_SHADER_RESOURCE) {
			D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
			srv.Format = DXGI_FORMAT_R32_TYPELESS;
			srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
			srv.BufferEx.NumElements = bytes / 4;
			srv.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
			result->CreateSRV(srv, device);
		}
		if (bind & D3D11_BIND_UNORDERED_ACCESS) {
			D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};
			uav.Format = DXGI_FORMAT_R32_TYPELESS;
			uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			uav.Buffer.NumElements = bytes / 4;
			uav.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
			result->CreateUAV(uav, device);
		}
		return result;
	}
	template <class T>
	std::unique_ptr<Buffer> Structured(uint32_t count, bool output, bool dynamic, const char* name)
	{
		auto result = std::make_unique<Buffer>(StructuredBufferDesc<T>(uint64_t(count), output, dynamic), nullptr, name);
		D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
		srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srv.Buffer.NumElements = count;
		result->CreateSRV(srv);
		if (output) {
			D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};
			uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			uav.Buffer.NumElements = count;
			result->CreateUAV(uav);
		}
		return result;
	}
	void Upload(ID3D11DeviceContext* ctx, Buffer& buffer, const void* bytes, size_t size)
	{
		if (size > buffer.desc.ByteWidth)
			throw std::length_error("Grass upload exceeds resource capacity");
		D3D11_MAPPED_SUBRESOURCE mapped{};
		DX::ThrowIfFailed(ctx->Map(buffer.resource.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
		std::memcpy(mapped.pData, bytes, size);
		ctx->Unmap(buffer.resource.get(), 0);
	}
	RE::BSTriShape* SingleShape(RE::NiAVObject* object, unsigned depth = 0)
	{
		if (!object || depth > 16 || !Identity(object->local) || object->local.translate != RE::NiPoint3{})
			return nullptr;
		if (auto shape = object->AsTriShape())
			return shape;
		auto node = object->AsNode();
		if (!node)
			return nullptr;
		RE::BSTriShape* result = nullptr;
		for (auto& child : node->GetChildren()) {
			if (!child)
				continue;
			auto found = SingleShape(child.get(), depth + 1);
			if (!found || result)
				return nullptr;
			result = found;
		}
		return result;
	}
	struct NativeBufferDrawHook
	{
		static inline bool allocationFailed = false, deviceLost = false;
		static inline std::optional<uint32_t> failureFrame;
		static void Reset() noexcept
		{
			allocationFailed = deviceLost = false;
			failureFrame.reset();
		}
		static bool Ensure(RE::BSGraphics::VertexBuffer* native)
		{
			if (!native || native->buffer)
				return true;
			const auto bytes = uint32_t(native->byteWidth);
			if (!native->m_data || !bytes)
				return true;
			const auto frame = globals::state->frameCount;
			if (deviceLost || failureFrame == frame)
				return false;
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = bytes;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
			const D3D11_SUBRESOURCE_DATA data{ native->m_data, 0, 0 };
			winrt::com_ptr<ID3D11Buffer> buffer;
			const auto status = globals::d3d::device->CreateBuffer(&desc, &data, buffer.put());
			if (FAILED(status)) {
				failureFrame = frame;
				deviceLost = FAILED(globals::d3d::device->GetDeviceRemovedReason());
				if (!std::exchange(allocationFailed, true))
					logger::error("Grass native buffer allocation failed ({:08X}); retaining CPU data for recovery", uint32_t(status));
				return false;
			}
			allocationFailed = false;
			failureFrame.reset();
			Util::SetResourceName(buffer.get(), "GrassOptimizations::NativeInstances");
			// Native drawing owns this header; its normal destructor releases both allocations.
			native->buffer = reinterpret_cast<REX::W32::ID3D11Buffer*>(buffer.detach());
			return true;
		}
		static void thunk(RE::BSGraphics::Renderer* renderer, RE::BSGraphics::TriShape* mesh,
			uint32_t firstTriangle, uint32_t triangles, uint32_t instances,
			RE::BSGraphics::VertexDesc descriptor, RE::BSGraphics::VertexBuffer* buffer)
		{
			if (Ensure(buffer))
				original(renderer, mesh, firstTriangle, triangles, instances, descriptor, buffer);
		}
		static inline REL::Relocation<decltype(thunk)> original;
	};
	class CPUBufferScope
	{
	public:
		explicit CPUBufferScope(RE::BSMultiStreamInstanceTriShape* shape) : previous(active)
		{
			auto& feature = globals::features::grassOptimizations;
			const auto property = shape ? shape->GetGeometryRuntimeData().shaderProperty.get() : nullptr;
			active = installed.load(std::memory_order_acquire) && feature.loaded && feature.IsEnabled() &&
			         feature.GetRenderer().IsRenderingAvailable() && property &&
			         property->GetRTTI() == REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSGrassShaderProperty }.get();
		}
		~CPUBufferScope() { active = previous; }
		CPUBufferScope(const CPUBufferScope&) = delete;
		CPUBufferScope& operator=(const CPUBufferScope&) = delete;
		static inline std::atomic_bool installed{ false };
		static inline thread_local bool active = false;

	private:
		bool previous;
	};
	struct CreateInstanceBufferHook
	{
		static RE::BSGraphics::VertexBuffer* thunk(void* manager, uint32_t bytes, void* data, uint64_t descriptor)
		{
			if (!CPUBufferScope::active || !data || !bytes || bytes % GrassPolicy::kRecordBytes ||
				uint64_t(bytes) > uint64_t(GrassPolicy::kMaxBatchInstances) * GrassPolicy::kRecordBytes)
				return original(manager, bytes, data, descriptor);
			auto* native = static_cast<RE::BSGraphics::VertexBuffer*>(RE::malloc(sizeof(RE::BSGraphics::VertexBuffer)));
			void* copy = native ? RE::malloc(bytes) : nullptr;
			if (!copy) {
				RE::free(native);
				return original(manager, bytes, data, descriptor);
			}
			std::memcpy(copy, data, bytes);
			native->buffer = nullptr;
			native->m_data = copy;
			native->byteWidth = bytes;
			return native;
		}
		static inline REL::Relocation<decltype(thunk)> original;
	};
	struct RootVisibleHook
	{
		static inline std::atomic<RE::NiNode*> root{ nullptr };
		static void UpdateRoot()
		{
			const auto* manager = RE::BGSGrassManager::GetSingleton();
			root.store(manager ? manager->grassNode.get() : nullptr, std::memory_order_relaxed);
		}
		static void thunk(RE::NiNode* node, RE::NiCullingProcess* process, int32_t index)
		{
			auto& feature = globals::features::grassOptimizations;
			if (node == root.load(std::memory_order_relaxed) && process && feature.loaded &&
				feature.IsEnabled() && feature.GetRenderer().IsRenderingAvailable()) {
				if (feature.GetRenderer().QueueRoot(node, process, index))
					return;
			}
			original(node, process, index);
		}
		static inline REL::Relocation<decltype(thunk)> original;
	};
	struct VisibleHook
	{
		static void thunk(RE::BSMultiStreamInstanceTriShape* shape, RE::NiCullingProcess* process, int32_t index)
		{
			auto& feature = globals::features::grassOptimizations;
			auto& renderer = feature.GetRenderer();
			try {
				GrassPlacement::ObserveGroups(shape);
				if (process && feature.loaded && feature.IsEnabled() && renderer.IsRenderingAvailable() &&
					renderer.QueueVisible(shape, process, index))
					return;
			} catch (const std::exception& error) {
				logger::warn("Grass queue unavailable; retaining native rendering: {}", error.what());
			}
			original(shape, process, index);
		}
		static inline REL::Relocation<decltype(thunk)> original;
	};
	struct PlacementBoundHook
	{
		static void thunk(RE::BSMultiStreamInstanceTriShape* shape)
		{
			GrassPlacement::RestoreWorldBound(shape);
			original(shape);
			GrassPlacement::UpdateWorldBound(shape);
		}
		static inline REL::Relocation<decltype(thunk)> original;
	};
	struct DestroyHook
	{
		static void* thunk(RE::BSMultiStreamInstanceTriShape* shape, uint32_t flags)
		{
			GrassPlacement::RemoveShape(shape);
			globals::features::grassOptimizations.GetRenderer().RemoveShape(shape);
			// Preserve the deleting destructor's allocation flags across the hook.
			return original(shape, flags);
		}
		static inline REL::Relocation<decltype(thunk)> original;
	};
	struct RemovedGroupHook
	{
		static void thunk(RE::BSMultiStreamInstanceTriShape* shape, uint32_t group)
		{
			GrassPlacement::BeforeGroupMutation(shape, group);
			globals::features::grassOptimizations.GetRenderer().MarkGroupsChanged(shape, group);
			original(shape, group);
			globals::features::grassOptimizations.GetRenderer().MarkGroupsChanged(shape, group, false);
			GrassPlacement::ObserveGroups(shape);
		}
		static inline REL::Relocation<decltype(thunk)> original;
	};
	struct AddedGroupHook
	{
		static uint32_t thunk(RE::BSMultiStreamInstanceTriShape* shape, uint32_t count, uint16_t& data, uint32_t arg, float fade)
		{
			const CPUBufferScope cpuBuffers(shape);
			GrassPlacement::BeforeGroupMutation(shape);
			globals::features::grassOptimizations.GetRenderer().MarkGroupsChanged(shape);
			const auto group = original(shape, count, data, arg, fade);
			globals::features::grassOptimizations.GetRenderer().MarkGroupsChanged(shape, group, false);
			globals::features::grassOptimizations.GetRenderer().RecordGeneratedGroups(shape, { &group, 1 }, true);
			GrassPlacement::ObserveGroups(shape);
			globals::features::grassOptimizations.GetRenderer().QueueCapture(shape);
			return group;
		}
		static inline REL::Relocation<decltype(thunk)> original;
	};
	struct GeneratedHook
	{
		static void thunk(RE::BSMultiStreamInstanceTriShape* shape, RE::BSTArray<uint32_t>& instances)
		{
			const CPUBufferScope cpuBuffers(shape);
			GrassPlacement::BeforeGroupMutation(shape);
			auto& renderer = globals::features::grassOptimizations.GetRenderer();
			renderer.QueueCapture(shape, true);
			const auto previousCount = instances.size();
			original(shape, instances);
			if (instances.size() > previousCount)
				globals::features::grassOptimizations.GetRenderer().RecordGeneratedGroups(shape,
					{ instances.data() + previousCount, instances.size() - previousCount });
			GrassPlacement::ObserveGroups(shape);
			const bool deferred = instances.size() == previousCount;
			renderer.QueueCapture(shape, deferred);
			if (!deferred)
				renderer.CaptureAttached();
		}
		static inline REL::Relocation<decltype(thunk)> original;
	};
	struct QueuedBufferHook
	{
		static void thunk(RE::BSMultiStreamInstanceTriShape* shape, RE::BSMultiStreamInstanceTriShape::GroupHeader* header,
			uint16_t* data, RE::BSTArray<uint32_t>& indices)
		{
			const CPUBufferScope cpuBuffers(shape);
			auto& renderer = globals::features::grassOptimizations.GetRenderer();
			renderer.QueueCapture(shape, true);
			func(shape, header, data, indices);
			renderer.QueueCapture(shape, true);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
	struct QueuedFileHook
	{
		static void thunk(RE::BSMultiStreamInstanceTriShape* shape, RE::BSStream* stream, RE::BSTArray<uint32_t>& indices)
		{
			const CPUBufferScope cpuBuffers(shape);
			auto& renderer = globals::features::grassOptimizations.GetRenderer();
			renderer.QueueCapture(shape, true);
			func(shape, stream, indices);
			renderer.QueueCapture(shape, true);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
	struct AttachGroupsHook
	{
		static void thunk()
		{
			auto& renderer = globals::features::grassOptimizations.GetRenderer();
			const auto epoch = renderer.AttachmentEpoch();
			func();
			renderer.CaptureAttached(epoch);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
	struct DirectBufferHook
	{
		static uint32_t thunk(RE::BSMultiStreamInstanceTriShape* shape, RE::BSMultiStreamInstanceTriShape::GroupHeader* header, uint16_t* data)
		{
			const CPUBufferScope cpuBuffers(shape);
			const auto group = func(shape, header, data);
			auto& renderer = globals::features::grassOptimizations.GetRenderer();
			renderer.QueueCapture(shape);
			renderer.CaptureAttached();
			return group;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
	struct DirectFileHook
	{
		static void thunk(RE::BSMultiStreamInstanceTriShape* shape, RE::BSStream* stream)
		{
			const CPUBufferScope cpuBuffers(shape);
			func(shape, stream);
			auto& renderer = globals::features::grassOptimizations.GetRenderer();
			renderer.QueueCapture(shape);
			renderer.CaptureAttached();
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
	struct ModelHook
	{
		static RE::BSMultiStreamInstanceTriShape* thunk(RE::BGSGrassManager* manager, RE::GrassParam* param,
			uint32_t x, uint32_t y, uint64_t* key, RE::BSFixedString* path)
		{
			auto shape = func(manager, param, x, y, key, path);
			if (shape && path) {
				GrassPlacement::RecordModel(shape, path->c_str());
				globals::features::grassOptimizations.GetRenderer().RecordModel(shape, path->c_str());
				globals::features::grassOptimizations.GetRenderer().QueueCapture(shape);
				globals::features::grassOptimizations.GetRenderer().CaptureAttached();
			}
			return shape;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
	template <class Hook>
	void InstallCaptureCall(uintptr_t callsite)
	{
		const auto text = REL::Module::get().segment(REL::Segment::textx);
		if (text.size() < 5 || callsite < text.address() || callsite - text.address() > text.size() - 5 ||
			*reinterpret_cast<const uint8_t*>(callsite) != 0xE8) {
			logger::warn("Grass early capture call unavailable; retaining visibility capture");
			return;
		}
		int32_t displacement = 0;
		std::memcpy(&displacement, reinterpret_cast<const void*>(callsite + 1), sizeof(displacement));
		const auto target = callsite + 5 + displacement;
		if (target < text.address() || target - text.address() >= text.size()) {
			logger::warn("Grass early capture call is modified; retaining its existing owner");
			return;
		}
		stl::write_thunk_call<Hook>(callsite);
	}
	bool InstallCaptureHooks()
	{
		const auto address = REL::VariantID(74603, 76335, 0xD8FFE0).address();
		const auto attached = Util::InstallDetour(address, reinterpret_cast<void**>(&AttachGroupsHook::func), reinterpret_cast<void*>(AttachGroupsHook::thunk));
		if (attached.error != NO_ERROR) {
			logger::warn("Grass attachment capture unavailable (error {}); retaining visibility capture", attached.error);
			return false;
		}
		const auto bufferOffset = REL::Module::IsAE() ?
		                              (REL::Module::get().version() >= REL::Version{ 1, 7, 99, 0 } ? 0x768 : 0x756) :
		                              0x7FF;
		InstallCaptureCall<QueuedBufferHook>(REL::RelocationID(15205, 15373).address() + bufferOffset);
		InstallCaptureCall<QueuedFileHook>(REL::RelocationID(15206, 15374).address() + REL::Relocate(0x394, 0x384));
		InstallCaptureCall<DirectBufferHook>(REL::RelocationID(15205, 15373).address() + bufferOffset + 7);
		InstallCaptureCall<DirectFileHook>(REL::RelocationID(15206, 15374).address() + REL::Relocate(0x39B, 0x38B));
		return true;
	}
}

struct GrassBucketRenderer::Impl
{
	std::shared_mutex captureMutex;
	ankerl::unordered_dense::map<RE::BSMultiStreamInstanceTriShape*, Source> residents;
	std::unordered_multimap<size_t, std::weak_ptr<QueueGroup>> queues;
	std::vector<std::shared_ptr<const QueuedGroup>> queuedGroups;
	uint64_t queuedEpoch = 1;
	std::optional<uint32_t> mapGrassFrame;
	bool skipMapGrass = false;
	uint32_t nativeFallbackDepth = 0;
	uint64_t residentRevision = 0, preparedRevision = UINT64_MAX;
	uint64_t cpuRecordBytes = 0;
	bool preparedBatching = false;
	ankerl::unordered_dense::map<RE::BSMultiStreamInstanceTriShape*, std::pair<std::shared_ptr<Lifetime>, std::string>> identities;
	struct PendingCapture
	{
		std::shared_ptr<Lifetime> lifetime;
		uint64_t epoch;
		uint32_t nextGroup = 0;
		bool attached;
	};
	std::unordered_map<RE::BSMultiStreamInstanceTriShape*, PendingCapture> pendingCaptures;
	std::atomic_uint64_t attachmentEpoch{ 0 };
	std::atomic_bool capturesPending{ false }, capturePreparationFailed{ false }, attachmentHookInstalled{ false };
	uint32_t captureBudgetFrame = UINT32_MAX, captureBytes = 0, captureVisits = 0;
	GrassCapturePreparation::Queue<Group, GrassInstancePacking::kStride> recordCaptures{ [](std::span<const uint8_t> bytes, std::stop_token stop) {
		Group result{};
		result.count = uint32_t(bytes.size() / GrassPolicy::kRecordBytes);
		CacheRootBounds<true>(result, bytes.data(), stop);
		return result;
	} };
	std::vector<Bucket> buckets;
	std::vector<Bucket> dormantBuckets;
	ankerl::unordered_dense::map<RE::BSMultiStreamInstanceTriShape*, Admission> admitted;
	std::vector<Slice> cullingSlices, frameSlices;
	std::vector<std::unique_ptr<Buffer>> frameConstants;
	std::vector<Bucket*> cullingBuckets;
	bool cullingPrepared = false;
	size_t spatialSortBudget = GrassPolicy::kMaxBatchSlices;
	bool drawShadersChecked = false, drawShadersReady = false;
	uint64_t drawShaderRevision = 0;
	uint32_t drawCollisionFlag = 0;
	std::array<winrt::com_ptr<ID3D11VertexShader>, 2> drawVertexShaders;
	std::array<winrt::com_ptr<ID3D11PixelShader>, 8> drawPixelShaders;
	uint64_t resultBytes = 0;
	CullBuffers cullBuffers;
	std::unique_ptr<Buffer> recordPool, cullInputs, sharedCullViews, dispatchParameters, cullFrameParameters;
	std::vector<SharedCullBucketInput> sharedCullInputCPU;
	std::vector<GrassCullView::Shared> sharedCullViewCPU;
	bool recordLayoutDirty = true;
	struct RecordUpload
	{
		static constexpr uint32_t kPageBytes = GrassPolicy::kRecordMaintenanceBytes;
		static constexpr uint32_t kPages = GrassPolicy::kRecordUploadRingBytes / kPageBytes;
		static_assert(kPages > 0 && kPages * kPageBytes == GrassPolicy::kRecordUploadRingBytes);
		std::unique_ptr<Buffer> buffer;
		std::array<winrt::com_ptr<ID3D11Query>, kPages> completion;
		std::array<bool, kPages> pending{};
		uint32_t next = 0;
	};
	struct RecordBuffers
	{
		std::unique_ptr<Buffer> pool;
		std::unique_ptr<RecordUpload> upload;
	};
	struct RecordMove
	{
		std::shared_ptr<RecordAllocation> allocation;
		uint32_t destination;
		GrassRecordRanges::Dirty dirty;
		uint32_t interval = 0, copied = 0;
	};
	struct RecordTransfer
	{
		std::future<RecordBuffers> result;
		std::unique_ptr<Buffer> replacement;
		std::vector<RecordMove> moves;
		size_t next = 0;
	};
	std::unique_ptr<BS::thread_pool<>> recordWorker;
	std::unique_ptr<RecordTransfer> recordTransfer;
	std::unique_ptr<RecordUpload> recordUpload;
	std::optional<uint32_t> recordFailureFrame, recordUnderusedFrame;
	bool recordFailureReported = false;
	uint32_t recordUploadCursor = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
	std::atomic_uint32_t cullingControls{ 3 };
	bool frameCombinedCulling = true, frameAlphaRejection = true;
#endif
	GrassLOD::Cache<LODKey, Mesh> lodMeshes;
	static constexpr size_t kMaxLODLoads = 8;
	static constexpr uint32_t kLODRequestRetryFrames = 120;
	struct LODLoad
	{
		LODKey key;
		Mesh mesh;
		std::atomic_bool cancelled{ false };
		std::future<bool> result;
		bool completed = false, usable = false, publishFailed = false;
		explicit LODLoad(const LODKey& requested) : key(requested) {}
	};
	std::vector<std::unique_ptr<LODLoad>> lodLoads;
	std::unique_ptr<BS::thread_pool<>> lodWorker;
	std::optional<uint32_t> lodRequestFailureFrame;
	uint64_t lodRevision = UINT64_MAX;
	uint32_t lodMode = 0;
	ankerl::unordered_dense::map<uint64_t, winrt::com_ptr<ID3D11InputLayout>> layouts;
	winrt::com_ptr<ID3DBlob> signature;
	winrt::com_ptr<ID3D11DeviceContext1> context;
	Util::LazyShader<ID3D11ComputeShader> cullShader;
	GrassHiZ hiZ;
	GrassTextureCache textureCache;
	std::unique_ptr<Buffer> table, disabled;
	std::array<float, 152> geometryCPU{};
	bool geometryCPUValid = false;
	FrustumParameters frustumData;
	float nativeRenderDistance = 8000.0f;
	bool nativeSettingsReady = false;
	uint32_t nativeSettingsFrame = 0;
	RE::Setting* fadeInSetting = nullptr;
	GrassPolicy::FadePolicy fadePolicy;
	uint32_t frame = UINT32_MAX;
	uint64_t residentRecordBytes = 0;
	bool installed = false;
	std::atomic_bool failed{ false };
	RE::BSMultiStreamInstanceTriShape* current = nullptr;
	RE::BSRenderPass* currentSetupPass = nullptr;
	RE::BSShader* currentNativeShader = nullptr;
	GrassRuntime::SetupGeometry currentSetup = nullptr;
	uint32_t currentSetupFlags = 0;
	std::optional<uint32_t> currentNativeWindTimer;
	Admission currentAdmission{};
	uint32_t currentPass = 0;
	bool currentMainPass = false, currentDrawObserved = false;
	struct DeferredGeometry
	{
		RE::BSRenderPass* pass = nullptr;
		RE::BSShader* shader = nullptr;
		uint32_t flags = 0;
		GrassRuntime::SetupGeometry setup = nullptr;
		void (*prepareDrawState)(RE::BSRenderPass*) = nullptr;
	} deferredGeometry;
	RE::NiPoint3 currentOrigin;
	GrassPolicy::Settings frameSettings;
	bool framePackedSurvivors = false;
	float frameCollisionStrength = GrassCollision::kDefaultCollisionStrength;
	bool frameCollisionEnabled = false, frameCollisionBasic = false;
	struct PreparationJob
	{
		std::vector<Source> sources;
		uint64_t revision, request;
		bool batching;
		std::future<std::vector<GrassPreparation::Bucket>> result;
	};
	std::unique_ptr<PreparationJob> preparationJob;
	std::unique_ptr<BS::thread_pool<>> preparationWorker;
	std::atomic_uint64_t preparationRequest{ 1 }, preparationAppliedRequest{ 0 };
	std::atomic_bool preparationFailed{ false };
#ifdef DEVBENCH_BRIDGE_ENABLED
	std::atomic_bool preparationPending{ false }, preparationActive{ false };
	std::atomic_uint64_t preparationSubmitted{ 0 }, preparationPublished{ 0 }, preparationDiscarded{ 0 }, preparationRejectedBuckets{ 0 };
	std::atomic_uint64_t preparationRenderNanoseconds{ 0 }, preparationWorkerNanoseconds{ 0 }, preparationFrames{ 0 };
#endif
	uint64_t preparationValidatedRevision = UINT64_MAX;
	bool HasCurrentPreparation() const { return preparedRevision == residentRevision && preparedBatching == frameSettings.CrossCellBatching; }
	bool PrepareBackground();
	void SubmitBackgroundPreparation(uint64_t request);
	void FailBackgroundPreparation(const std::exception& error);
	void EndBackgroundPreparation(const GrassPolicy::Settings& settings, bool preparationChanged);
	bool CurrentBucket(std::span<const Source> sources) const;
	void ReindexBuckets();
#ifdef DEVBENCH_BRIDGE_ENABLED
	std::atomic_bool diagnostics{ false };
	GrassTelemetry::Channel telemetry;
	GrassTelemetry::Work frameWork;
	D3D11_VIEWPORT telemetryViewport{};
	uint32_t telemetryViewportCount = 0;
	std::atomic_uint64_t publishedResultBytes{ 0 };
	std::atomic_bool telemetryFailed{ false };
	void PublishTelemetry();
	Util::LazyShader<ID3D11ComputeShader> diagnosticShader;
	std::unique_ptr<Buffer> gpuCounters;
	std::array<winrt::com_ptr<ID3D11Buffer>, 4> readbacks;
	std::array<bool, 4> pendingReadbacks{};
	uint32_t counterFrame = UINT32_MAX;
	bool countersActive = false;
	std::array<std::atomic_uint64_t, kDiagnosticCounterCount> totals{};
	std::atomic_uint64_t hiZBatches{ 0 }, hiZUnavailable{ 0 };
	std::atomic_uint64_t nativeDraws{ 0 }, batches{ 0 }, combinedSources{ 0 }, combinedInstances{ 0 }, fallbacks{ 0 }, samples{ 0 }, droppedSamples{ 0 };
	std::atomic_uint64_t reusedRecordBuckets{ 0 }, uploadedRecordBuckets{ 0 }, uploadedRecordBytes{ 0 };
	std::atomic_uint64_t persistentBucketFrames{ 0 }, bucketRebuilds{ 0 }, cachedSources{ 0 };
	std::atomic_uint64_t pressureEvictions{ 0 };
	std::atomic_uint64_t nativeVisibilityBypassed{ 0 }, queuedRepresentatives{ 0 }, queueDuplicates{ 0 };
	std::atomic_uint64_t cullingDispatches{ 0 }, cullingUploadMaps{ 0 }, reusedCullingDraws{ 0 };
	std::atomic_uint64_t coarseRejectedSlices{ 0 }, coarseRejectedInstances{ 0 };
	std::atomic_uint64_t captureAttempts{ 0 }, capturedSources{ 0 }, admittedSources{ 0 }, drawAttempts{ 0 };
	std::atomic_uint64_t unidentifiedModels{ 0 }, sameModelPeers{ 0 }, sameModelCompatible{ 0 };
	std::array<std::atomic_uint64_t, 7> sameModelMismatches{};
	std::array<std::atomic_uint64_t, size_t(CaptureRejection::Count)> captureRejections{};
	std::array<std::atomic_uint64_t, size_t(DrawRejection::Count)> drawRejections{};
	void RejectCapture(CaptureRejection reason) { ++captureRejections[size_t(reason)]; }
	void RejectDraw(DrawRejection reason) { ++drawRejections[size_t(reason)]; }
	void PollCounters();
#endif
	bool RefreshSource(RE::BSMultiStreamInstanceTriShape* shape, bool nativeVisible);
	void CaptureAttachedLocked(uint64_t attachedEpoch, uint32_t now);
	/** @brief Refresh once per active frame while captureMutex is held exclusively. */
	void ReadNativeSettings();
	/** @brief Borrow a frame owner only while captureMutex is locked. */
	const QueuedGroup* QueuedFor(const Lifetime& lifetime, uint32_t now) const;
	const QueuedGroup* QueuedFor(RE::BSMultiStreamInstanceTriShape* shape, uint32_t now) const;
	bool MatchesQueuedSources(const Bucket& bucket) const;
	void EraseResident(RE::BSMultiStreamInstanceTriShape* shape);
	void UnassignQueue(Source& source);
	void AssignQueue(Source& source);
	void MakeNativeVisible(RE::BSMultiStreamInstanceTriShape* shape);
	/** @brief Update native visibility while the caller holds captureMutex exclusively. */
	void MakeNativeVisibleLocked(RE::BSMultiStreamInstanceTriShape* shape);
	bool MakeResidentRoom(const Source& source);
	void PrepareFrame();
	void RefreshFades();
	void ReuseRecordBuffers(std::vector<Bucket>& previousBuckets);
	template <bool Detailed>
	void ReuseRecordBuffersDetailed(std::vector<Bucket>& previousBuckets);
	bool EnsureResult(Bucket& bucket, uint32_t candidates, uint32_t slots);
	bool EnsureRecords(Bucket& bucket);
	bool MakeRecordRoom(uint64_t replacementBytes);
	/** @brief Retire synchronous draw context without changing retained frame coverage. */
	void ClearDrawContext() noexcept;
	/** @brief Restrict shared instance draws to the geometry and shader of the active grass pass. */
	bool HasActiveDrawContext() const noexcept;
	void PrepareCulling(RE::BSRenderPass*, RE::BSShader*, uint32_t, GrassRuntime::SetupGeometry);
	void CopyGeometryConstants();
	void RestoreCurrentGeometry();
	/** @brief Complete deferred setup before a late fallback using the same grass shader. */
	void EnsureNativeGeometry();
	bool PrepareBucket(Bucket& bucket);
	void UploadCulling();
	void PrepareRecordPool(uint32_t& budget);
	void BeginRecordTransfer(uint32_t bytes);
	void AdvanceRecordTransfer(uint32_t& budget);
	void RetireCulling();
	void PrepareCullBuffers(uint32_t survivors, uint32_t argumentBytes);
	void DispatchCulling(uint32_t firstGroup, uint32_t groups, bool disableAlpha = false);
	void RunCulling(const Bucket* recovery = nullptr);
	void ValidateAlphaCulling(Bucket& bucket);
	ID3D11InputLayout* Layout(uint64_t descriptor);
	void CompileSignature();
	void UpdateLODDemand(const GrassPolicy::Settings& settings);
	void CancelRetiredLODLoads();
	void RequestLODMesh(const LODLookup& key);
	void PollLODLoads();
	std::array<const Mesh*, 2> LODMeshes(const Source& source);
	static bool LoadLODMesh(const LODKey& key, Mesh& mesh);
	bool HasBatchShader() const;
	bool PrepareDrawShaders();
	void CullSlices(Bucket& bucket, float radius, uint32_t eyes, const GrassPolicy::CostCullLimits& limits, uint32_t& instances);
	bool DrawBucket(Bucket& bucket, Outcome& outcome);
	bool DrawMainPass(Bucket& bucket, const PassKey& key, bool eligible);
	bool MainDepthBound() const;
	bool HasBatchDrawState() const;
	float frameHeight = 0;
	void UploadRecords(uint32_t budget);
	template <bool Detailed>
	void UploadRecordsDetailed(uint32_t budget);
	void EmitDraws(const Bucket& bucket);
};

GrassBucketRenderer::GrassBucketRenderer() : impl(std::make_unique<Impl>()) {}
GrassBucketRenderer::~GrassBucketRenderer()
{
	impl->recordWorker.reset();
	impl->recordTransfer.reset();
	for (const auto& load : impl->lodLoads) load->cancelled.store(true, std::memory_order_relaxed);
	impl->lodWorker.reset();
	impl->lodLoads.clear();
	// A worker borrows its snapshot; join before releasing native owners on this thread.
	impl->preparationWorker.reset();
	impl->preparationJob.reset();
	// Releasing the last native owner can call the deleting-destructor hook.
	impl->queuedGroups.clear();
}
bool GrassBucketRenderer::IsHookInstalled() const { return impl->installed; }
bool GrassBucketRenderer::IsRenderingAvailable() const { return impl->installed && !impl->failed.load(std::memory_order_relaxed); }

uint64_t GrassBucketRenderer::AttachmentEpoch() const
{
	return impl->attachmentEpoch.load(std::memory_order_acquire);
}

void GrassBucketRenderer::QueueCapture(RE::BSMultiStreamInstanceTriShape* shape, bool deferred)
{
	auto& feature = globals::features::grassOptimizations;
	if (!shape || !feature.loaded || !feature.IsEnabled() || impl->capturePreparationFailed.load(std::memory_order_relaxed) ||
		(deferred && !impl->attachmentHookInstalled.load(std::memory_order_acquire)) ||
		!(impl->preparationRequest.load(std::memory_order_relaxed) & 1))
		return;
	const auto property = shape->GetGeometryRuntimeData().shaderProperty.get();
	if (!property || property->GetRTTI() != REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSGrassShaderProperty }.get())
		return;
	try {
		std::scoped_lock lock(impl->captureMutex);
		auto& lifetime = impl->identities[shape].first;
		if (!lifetime)
			lifetime = std::make_shared<Lifetime>();
		if (!impl->pendingCaptures.contains(shape) && impl->pendingCaptures.size() >= GrassCapturePreparation::kMaxPendingShapes)
			return;
		const auto epoch = impl->attachmentEpoch.fetch_add(1, std::memory_order_acq_rel) + 1;
		impl->pendingCaptures.insert_or_assign(shape, Impl::PendingCapture{ lifetime, epoch, 0, !deferred });
		impl->capturesPending.store(true, std::memory_order_release);
	} catch (const std::exception& error) {
		if (!impl->capturePreparationFailed.exchange(true, std::memory_order_relaxed))
			logger::warn("Grass early capture unavailable; retaining visibility capture: {}", error.what());
	}
}

void GrassBucketRenderer::CaptureAttached(uint64_t attachedEpoch)
{
	try {
		if (const auto failure = impl->recordCaptures.TakeFailure())
			std::rethrow_exception(failure);
		auto& feature = globals::features::grassOptimizations;
		const bool enabled = feature.loaded && feature.IsEnabled() && !impl->failed.load(std::memory_order_relaxed) &&
		                     !impl->capturePreparationFailed.load(std::memory_order_relaxed) && (impl->preparationRequest.load(std::memory_order_relaxed) & 1);
		const auto now = globals::state->frameCountAtomic.load(std::memory_order_relaxed);
		impl->recordCaptures.Prune(now);
		if (!enabled) {
			impl->recordCaptures.Clear();
			if (impl->capturesPending.load(std::memory_order_acquire)) {
				std::scoped_lock lock(impl->captureMutex);
				impl->pendingCaptures.clear();
				impl->capturesPending.store(false, std::memory_order_release);
			}
			return;
		}
		if (!impl->capturesPending.load(std::memory_order_acquire))
			return;
		const GrassRuntime::GroupReadLock groupsLock;
		std::scoped_lock lock(impl->captureMutex);
		impl->CaptureAttachedLocked(attachedEpoch, globals::state->frameCountAtomic.load(std::memory_order_relaxed));
	} catch (const std::exception& error) {
		if (!impl->capturePreparationFailed.exchange(true, std::memory_order_relaxed))
			logger::warn("Grass early preparation unavailable; retaining visibility capture: {}", error.what());
		impl->recordCaptures.Clear();
	} catch (...) {
		if (!impl->capturePreparationFailed.exchange(true, std::memory_order_relaxed))
			logger::warn("Grass early preparation failed; retaining visibility capture");
		impl->recordCaptures.Clear();
	}
}

void GrassBucketRenderer::Impl::CaptureAttachedLocked(uint64_t attachedEpoch, uint32_t now)
{
	if (captureBudgetFrame != now) {
		captureBudgetFrame = now;
		captureBytes = captureVisits = 0;
	}
	for (auto& [shape, request] : pendingCaptures)
		if (attachedEpoch && request.epoch <= attachedEpoch)
			request.attached = true;
	for (auto it = pendingCaptures.begin(); it != pendingCaptures.end();) {
		auto* shape = it->first;
		auto& request = it->second;
		const auto identity = identities.find(shape);
		if (identity == identities.end() || identity->second.first != request.lifetime || !request.lifetime->alive.load(std::memory_order_acquire)) {
			it = pendingCaptures.erase(it);
			continue;
		}
		if (!request.attached) {
			++it;
			continue;
		}
		const auto property = shape->GetGeometryRuntimeData().shaderProperty.get();
		if (!property || property->GetRTTI() != REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSGrassShaderProperty }.get()) {
			it = pendingCaptures.erase(it);
			continue;
		}
		const auto generation = request.lifetime->generation.load(std::memory_order_acquire);
		const auto& groups = shape->GetMultiStreamTrishapeRuntimeData().instanceGroups;
		while (request.nextGroup < groups.size()) {
			if (captureVisits >= GrassCapturePreparation::kGroupVisitsPerFrame)
				return;
			++captureVisits;
			const auto index = request.nextGroup;
			const auto* native = groups[index];
			const uint64_t bytes = native ? uint64_t(native->instanceCount) * GrassPolicy::kRecordBytes : 0;
			if (!native || !native->vertexBuffer || !bytes || bytes > GrassCapturePreparation::kSnapshotBytesPerFrame ||
				!GrassRuntime::MatchesInstanceBytes(*native->vertexBuffer, bytes) || !GrassRuntime::HasInstanceData(*native->vertexBuffer, bytes)) {
				++request.nextGroup;
				continue;
			}
			Group group{};
			group.identity = native->vertexBuffer;
			group.count = native->instanceCount;
			group.engineIndex = index;
			const auto key = CaptureKey(*request.lifetime, generation, group);
			if (recordCaptures.Find(key, false).status != GrassCapturePreparation::Status::Missing) {
				++request.nextGroup;
				continue;
			}
			const auto resident = residents.find(shape);
			if (resident != residents.end() && resident->second.generation == generation &&
				ReuseGroupRecords(group, resident->second.groups, reinterpret_cast<ID3D11Buffer*>(native->vertexBuffer->buffer)) && group.boundsKnown) {
				++request.nextGroup;
				continue;
			}
			if (bytes > GrassCapturePreparation::kSnapshotBytesPerFrame - captureBytes)
				return;
			if (recordCaptures.Submit(key, { static_cast<const uint8_t*>(native->vertexBuffer->m_data), size_t(bytes) }, now,
					[lifetime = request.lifetime, generation] {
						return lifetime->alive.load(std::memory_order_acquire) && lifetime->generation.load(std::memory_order_acquire) == generation;
					}))
				captureBytes += uint32_t(bytes);
			++request.nextGroup;
		}
		it = pendingCaptures.erase(it);
	}
	capturesPending.store(!pendingCaptures.empty(), std::memory_order_release);
}

void GrassBucketRenderer::RecordModel(RE::BSMultiStreamInstanceTriShape* shape, const char* path)
{
	if (!shape || !path)
		return;
	try {
		std::scoped_lock lock(impl->captureMutex);
		auto& identity = impl->identities[shape];
		if (!identity.first)
			identity.first = std::make_shared<Lifetime>();
		if (identity.second != path) {
			identity.second = path;
			if (auto found = impl->residents.find(shape); found != impl->residents.end()) {
				found->second.model = identity.second;
				++impl->residentRevision;
			}
		}
	} catch (const std::bad_alloc&) {
		logger::warn("Grass model tracking allocation failed; retaining full meshes");
	}
}
void GrassBucketRenderer::MarkGroupsChanged(RE::BSMultiStreamInstanceTriShape* shape, std::optional<uint32_t> changedGroup, bool retireFade)
{
	const auto property = shape ? shape->GetGeometryRuntimeData().shaderProperty.get() : nullptr;
	if (!property || property->GetRTTI() != REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSGrassShaderProperty }.get())
		return;
	const GrassRuntime::GroupReadLock groupsLock;
	std::scoped_lock lock(impl->captureMutex);
	if (auto found = impl->residents.find(shape); found != impl->residents.end()) {
		for (auto& group : found->second.groups)
			if (!changedGroup || group.engineIndex == *changedGroup)
				group.identity = nullptr;
	}
	++impl->residentRevision;
	if (auto found = impl->identities.find(shape); found != impl->identities.end() && found->second.first) {
		++found->second.first->generation;
		if (retireFade && changedGroup) {
			const auto& groups = shape->GetMultiStreamTrishapeRuntimeData().instanceGroups;
			if (*changedGroup < groups.size() && groups[*changedGroup])
				found->second.first->fadeHistory.Removed(groups[*changedGroup]->vertexBuffer);
		}
	}
}
void GrassBucketRenderer::RecordGeneratedGroups(RE::BSMultiStreamInstanceTriShape* shape,
	std::span<const uint32_t> groupIndices, bool replace)
{
	if (!shape || groupIndices.empty())
		return;
	const auto property = shape->GetGeometryRuntimeData().shaderProperty.get();
	if (!property || property->GetRTTI() != REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSGrassShaderProperty }.get())
		return;
	try {
		const GrassRuntime::GroupReadLock groupsLock;
		std::scoped_lock lock(impl->captureMutex);
		auto& lifetime = impl->identities[shape].first;
		if (!lifetime)
			lifetime = std::make_shared<Lifetime>();
		const auto& groups = shape->GetMultiStreamTrishapeRuntimeData().instanceGroups;
		const auto now = globals::state->timer;
		for (auto index : groupIndices) {
			if (index >= groups.size() || !groups[index] || !groups[index]->vertexBuffer || !groups[index]->instanceCount)
				continue;
			lifetime->fadeHistory.Generated(groups[index]->vertexBuffer, now, replace);
		}
	} catch (const std::exception& error) {
		logger::warn("Grass spawn fade history unavailable; retaining visible grass: {}", error.what());
	}
}
void GrassBucketRenderer::RemoveShape(RE::BSMultiStreamInstanceTriShape* shape)
{
	std::scoped_lock lock(impl->captureMutex);
	impl->pendingCaptures.erase(shape);
	impl->capturesPending.store(!impl->pendingCaptures.empty(), std::memory_order_release);
	if (auto found = impl->identities.find(shape); found != impl->identities.end()) {
		if (found->second.first)
			found->second.first->alive.store(false, std::memory_order_release);
		impl->identities.erase(found);
	}
	impl->EraseResident(shape);
	++impl->residentRevision;
}

void GrassBucketRenderer::Impl::EraseResident(RE::BSMultiStreamInstanceTriShape* shape)
{
	if (auto found = residents.find(shape); found != residents.end()) {
		cpuRecordBytes -= found->second.cpuRecordBytes;
		UnassignQueue(found->second);
		residents.erase(found);
	}
}

void GrassBucketRenderer::Impl::UnassignQueue(Source& source)
{
	if (auto queue = std::exchange(source.queue, {}); queue && std::erase(queue->members, source.identity)) {
		for (const auto& group : source.groups) queue->instances -= group.count;
		queue->slices -= uint32_t(source.groups.size());
	}
}

void GrassBucketRenderer::Impl::AssignQueue(Source& source)
{
	auto selected = std::exchange(source.queue, {});
	const bool batching = globals::features::grassOptimizations.IsCrossCellBatchingEnabled();
	uint32_t count = 0;
	for (const auto& group : source.groups) count += group.count;
	const auto hash = CompatibilityHash(source);
	const auto [begin, end] = queues.equal_range(hash);
	if (batching && !selected) {
		for (auto candidate = begin; candidate != end; ++candidate) {
			auto queue = candidate->second.lock();
			if (!queue || !queue->compatible.load(std::memory_order_relaxed) || !queue->batching || queue->members.empty() || queue->instances > GrassPolicy::kMaxBatchInstances - count ||
				queue->slices > GrassPolicy::kMaxBatchSlices - source.groups.size())
				continue;
			const auto representative = residents.find(queue->members.front());
			if (representative != residents.end() && Compatible(representative->second, source)) {
				selected = std::move(queue);
				break;
			}
		}
	}
	if (!selected) {
		selected = std::make_shared<QueueGroup>();
		selected->batching = batching;
		queues.emplace(hash, selected);
	}
	selected->members.push_back(source.identity);
	selected->instances += count;
	selected->slices += uint32_t(source.groups.size());
	source.queue = std::move(selected);
}

void GrassBucketRenderer::Impl::MakeNativeVisible(RE::BSMultiStreamInstanceTriShape* shape)
{
	const GrassRuntime::GroupReadLock groupsLock;
	std::scoped_lock lock(captureMutex);
	MakeNativeVisibleLocked(shape);
}

void GrassBucketRenderer::Impl::MakeNativeVisibleLocked(RE::BSMultiStreamInstanceTriShape* shape)
{
	const auto identity = identities.find(shape);
	if (identity == identities.end() || !identity->second.first)
		return;
	const auto found = residents.find(shape);
	const auto now = globals::state->frameCount;
	if (found != residents.end() && found->second.nativeVisibleFrame == now &&
		found->second.generation == identity->second.first->generation.load(std::memory_order_acquire) && CurrentGroups(found->second))
		return;
	auto& runtime = shape->GetMultiStreamTrishapeRuntimeData();
	auto property = shape->GetGeometryRuntimeData().shaderProperty.get();
	if (!property || property->GetRTTI() != REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSGrassShaderProperty }.get())
		return;
	auto& data = GrassRuntime::GetPropertyData(static_cast<RE::BSGrassShaderProperty*>(property), globals::game::isVR);
	ReadNativeSettings();
	data.fadeAlphas.resize(runtime.instanceGroups.size());
	for (uint32_t group = 0; group < runtime.instanceGroups.size(); ++group) {
		auto live = runtime.instanceGroups[group];
		if (!live || !live->instanceCount)
			continue;
		const auto time = identity->second.first->fadeHistory.Start(live->vertexBuffer);
		live->isVisible = true;
		data.fadeAlphas[group] = fadePolicy.Evaluate(globals::state->timer - time);
	}
	if (found != residents.end())
		found->second.nativeVisibleFrame = now;
}

const QueuedGroup* GrassBucketRenderer::Impl::QueuedFor(const Lifetime& lifetime, uint32_t now) const
{
	if (!lifetime.alive.load(std::memory_order_acquire) || lifetime.queuedEpoch != queuedEpoch || lifetime.queuedIndex >= queuedGroups.size())
		return nullptr;
	const auto* queued = queuedGroups[lifetime.queuedIndex].get();
	return queued && queued->frame == now ? queued : nullptr;
}

const QueuedGroup* GrassBucketRenderer::Impl::QueuedFor(RE::BSMultiStreamInstanceTriShape* shape, uint32_t now) const
{
	const auto identity = identities.find(shape);
	return identity != identities.end() && identity->second.first ? QueuedFor(*identity->second.first, now) : nullptr;
}

bool GrassBucketRenderer::Impl::MatchesQueuedSources(const Bucket& bucket) const
{
	if (bucket.sources.empty())
		return false;
	const auto queued = QueuedFor(*bucket.sources.front().lifetime, frame);
	return queued && queued->queue == bucket.sources.front().queue && queued->members.size() == bucket.sources.size() &&
	       std::all_of(bucket.sources.begin() + 1, bucket.sources.end(), [&](const Source& source) { return QueuedFor(*source.lifetime, frame) == queued; });
}

bool GrassBucketRenderer::QueueRoot(RE::NiNode* root, RE::NiCullingProcess* process, int32_t index)
{
	if (!root || !process || process->camera != RE::Main::WorldRootCamera() ||
		process->doCustomCullPlanes || process->updateAccumulateFlag ||
		root->GetFlags().any(RE::NiAVObject::Flag::kPreProcessedNode) ||
		(std::bit_cast<uint32_t>(root->worldBound.radius) == 0 && !root->GetFlags().any(RE::NiAVObject::Flag::kAlwaysDraw)))
		return false;
	struct Candidate
	{
		std::shared_ptr<QueueGroup> owner;
		RE::BSMultiStreamInstanceTriShape* representative = nullptr;
		uint32_t members = 0;
		bool valid = true;
	};
	std::vector<RE::NiPointer<RE::NiAVObject>> children;
	std::vector<uint8_t> suppressed;
	try {
		ankerl::unordered_dense::map<QueueGroup*, Candidate> candidates;
		ankerl::unordered_dense::set<RE::BSMultiStreamInstanceTriShape*> seen;
		const GrassRuntime::GroupReadLock groupsLock;
		const auto& liveChildren = root->GetChildren();
		if (liveChildren.size() > GrassPolicy::kMaxFrameSources)
			return false;
		children.assign(liveChildren.begin(), liveChildren.end());
		suppressed.resize(children.size());
		for (const auto& child : children)
			if (child && child->GetRTTI() == REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSMultiStreamInstanceTriShape }.get())
				GrassPlacement::ObserveGroups(static_cast<RE::BSMultiStreamInstanceTriShape*>(child.get()));
		const auto now = globals::state->frameCountAtomic.load(std::memory_order_relaxed);
		const bool batching = globals::features::grassOptimizations.IsCrossCellBatchingEnabled();
		{
			std::shared_lock lock(impl->captureMutex);
			for (const auto& child : children) {
				if (!child || child->GetRTTI() != REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSMultiStreamInstanceTriShape }.get())
					continue;
				auto* shape = static_cast<RE::BSMultiStreamInstanceTriShape*>(child.get());
				const auto found = impl->residents.find(shape);
				if (found == impl->residents.end() || !found->second.queue)
					continue;
				const auto& source = found->second;
				auto& candidate = candidates[source.queue.get()];
				candidate.owner = source.queue;
				candidate.representative = shape;
				++candidate.members;
				candidate.valid &= seen.insert(shape).second && !shape->GetAppCulled() &&
				                   !shape->GetFlags().any(RE::NiAVObject::Flag::kPreProcessedNode) &&
				                   (shape->worldBound.radius > 0 || shape->GetFlags().any(RE::NiAVObject::Flag::kAlwaysDraw)) &&
				                   source.queue->compatible.load(std::memory_order_relaxed) && source.queue->batching == batching &&
				                   source.lifetime->alive.load(std::memory_order_acquire) &&
				                   source.generation == source.lifetime->generation.load(std::memory_order_acquire);
			}
			// Resident removal shares this mutex, including members outside this root.
			for (auto& [queue, candidate] : candidates)
				candidate.valid &= candidate.members == queue->members.size();
		}
		bool queuedAny = false;
		for (const auto& [queue, candidate] : candidates) {
			// A partial root or a changed member retains native traversal for the entire queue.
			if (candidate.valid) {
				queuedAny |= QueueVisible(candidate.representative, process, index);
			}
		}
		if (!queuedAny)
			return false;
		std::shared_lock lock(impl->captureMutex);
		for (size_t childIndex = 0; childIndex < children.size(); ++childIndex) {
			const auto* child = children[childIndex].get();
			if (!child || child->GetRTTI() != REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSMultiStreamInstanceTriShape }.get())
				continue;
			auto* shape = static_cast<RE::BSMultiStreamInstanceTriShape*>(children[childIndex].get());
			if (impl->QueuedFor(shape, now)) {
				suppressed[childIndex] = true;
				const auto identity = impl->identities.find(shape);
				if (identity != impl->identities.end())
					identity->second.first->observedFrame.store(now, std::memory_order_relaxed);
			}
		}
	} catch (const std::exception& error) {
		logger::warn("Grass root queue unavailable; retaining native traversal: {}", error.what());
		return false;
	}
	// Native visibility may acquire the engine group lock; retain owners across that boundary.
	for (size_t child = 0; child < children.size(); ++child)
		if (children[child] && !suppressed[child])
			children[child]->Cull(process, index);
	return true;
}

bool GrassBucketRenderer::QueueVisible(RE::BSMultiStreamInstanceTriShape* shape, RE::NiCullingProcess* process, int32_t index)
{
	if (!shape || !process)
		return false;
	const auto now = globals::state->frameCountAtomic.load(std::memory_order_relaxed);
	const bool batching = globals::features::grassOptimizations.IsCrossCellBatchingEnabled();
	const GrassRuntime::GroupReadLock groupsLock;
	std::shared_ptr<QueueGroup> queue;
	{
		std::shared_lock lock(impl->captureMutex);
		const auto identity = impl->identities.find(shape);
		if (identity != impl->identities.end() && identity->second.first && impl->QueuedFor(*identity->second.first, now)) {
			identity->second.first->observedFrame.store(now, std::memory_order_relaxed);
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (impl->diagnostics.load(std::memory_order_relaxed))
				++impl->queueDuplicates;
#endif
			return true;
		}
		const auto found = impl->residents.find(shape);
		if (found != impl->residents.end()) {
			const auto& source = found->second;
			if (source.queue && source.queue->compatible.load(std::memory_order_relaxed) && source.queue->batching == batching && source.lifetime->alive.load(std::memory_order_acquire) &&
				source.generation == source.lifetime->generation.load(std::memory_order_acquire) && CurrentGeometry(source) && CurrentContract(source) && CurrentGroups(source)) {
				queue = source.queue;
				source.lifetime->observedFrame.store(now, std::memory_order_relaxed);
#ifdef DEVBENCH_BRIDGE_ENABLED
				if (impl->diagnostics.load(std::memory_order_relaxed))
					++impl->cachedSources;
#endif
			}
		}
	}
	if (!queue) {
		if (!CaptureVisible(shape, false))
			return false;
		std::scoped_lock lock(impl->captureMutex);
		const auto found = impl->residents.find(shape);
		if (found == impl->residents.end())
			return false;
		auto& source = found->second;
		if (!source.queue || !source.queue->compatible.load(std::memory_order_relaxed) || source.queue->batching != batching) {
			impl->UnassignQueue(source);
			++impl->residentRevision;
			impl->AssignQueue(source);
		}
		source.lifetime->observedFrame.store(now, std::memory_order_relaxed);
		queue = source.queue;
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (impl->diagnostics.load(std::memory_order_relaxed))
		++impl->nativeVisibilityBypassed;
#endif
	// Keep every suppressed native draw reachable until all passes finish this frame.
	auto queued = std::make_shared<QueuedGroup>(now, shape, queue);
	{
		std::scoped_lock lock(impl->captureMutex);
		if (impl->QueuedFor(shape, now))
			return true;
		if (queue->queuedFrame == now)
			return false;
		queued->members.reserve(queue->members.size());
		// Failed claims also retire at frame end, outside native traversal locks.
		impl->queuedGroups.push_back(queued);
		for (auto member : queue->members) {
			const auto found = impl->residents.find(member);
			if (found == impl->residents.end() || !found->second.lifetime->alive.load(std::memory_order_acquire) || impl->QueuedFor(*found->second.lifetime, now)) {
				queue->compatible.store(false, std::memory_order_relaxed);
				return false;
			}
			auto& retained = queued->members.emplace_back();
			retained.shape = GrassRuntime::TryRetainShape(member);
			if (!retained.shape) {
				queue->compatible.store(false, std::memory_order_relaxed);
				return false;
			}
			retained.lifetime = found->second.lifetime;
		}
		for (const auto& member : queued->members) {
			member.lifetime->queuedEpoch = impl->queuedEpoch;
			member.lifetime->queuedIndex = impl->queuedGroups.size() - 1;
		}
		queue->Claim(now, shape);
	}
	process->AppendVirtual(*shape, index);
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (impl->diagnostics.load(std::memory_order_relaxed))
		++impl->queuedRepresentatives;
#endif
	return true;
}

// The caller holds captureMutex; currently visible sources take priority over dormant snapshots.
bool GrassBucketRenderer::Impl::MakeResidentRoom(const Source& source)
{
	if (source.cpuRecordBytes > GrassPolicy::kMaxCpuRecordBytes)
		return false;
	const auto existing = residents.find(source.identity);
	const bool replacing = existing != residents.end();
	const uint64_t previousBytes = replacing ? existing->second.cpuRecordBytes : 0;
	const auto fits = [&]() {
		return (replacing || residents.size() < GrassPolicy::kMaxFrameSources) &&
		       GrassPolicy::SnapshotBudgetValid(cpuRecordBytes, previousBytes, source.cpuRecordBytes);
	};
	while (!fits()) {
		if (!source.residency.VisibleInFrame(source.capturedFrame) && source.lifetime->observedFrame.load(std::memory_order_relaxed) != source.capturedFrame)
			return false;
		auto oldest = residents.end();
		for (auto it = residents.begin(); it != residents.end(); ++it) {
			if (it->first == source.identity || it->second.residency.VisibleInFrame(source.capturedFrame) || it->second.lifetime->observedFrame.load(std::memory_order_relaxed) == source.capturedFrame)
				continue;
			if (oldest == residents.end() ||
				it->second.residency.IdleFrames(source.capturedFrame, it->second.lifetime->observedFrame.load(std::memory_order_relaxed)) >
					oldest->second.residency.IdleFrames(source.capturedFrame, oldest->second.lifetime->observedFrame.load(std::memory_order_relaxed)))
				oldest = it;
		}
		if (oldest == residents.end())
			return false;
		++oldest->second.lifetime->generation;
		EraseResident(oldest->first);
		++residentRevision;
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (diagnostics.load(std::memory_order_relaxed))
			++pressureEvictions;
#endif
	}
	return true;
}

bool GrassBucketRenderer::Impl::RefreshSource(RE::BSMultiStreamInstanceTriShape* shape, bool nativeVisible)
{
	auto& runtime = shape->GetMultiStreamTrishapeRuntimeData();
	auto& geometry = shape->GetGeometryRuntimeData();
	auto property = static_cast<RE::BSGrassShaderProperty*>(geometry.shaderProperty.get());
	auto& grassData = GrassRuntime::GetPropertyData(property, globals::game::isVR);
	std::scoped_lock lock(captureMutex);
	const auto found = residents.find(shape);
	if (found != residents.end()) {
		auto& cached = found->second;
		bool unchanged = cached.lifetime->alive.load(std::memory_order_acquire) &&
		                 cached.generation == cached.lifetime->generation.load(std::memory_order_acquire) &&
		                 CurrentGeometry(cached) && CurrentContract(cached) && CurrentGroups(cached);
		size_t groupIndex = 0;
		for (auto group : runtime.instanceGroups) {
			if (!group || !group->instanceCount)
				continue;
			if (groupIndex >= cached.groups.size()) {
				unchanged = false;
				break;
			}
			const auto& snapshot = cached.groups[groupIndex++];
			unchanged &= group->vertexBuffer == snapshot.identity && group->instanceCount == snapshot.count &&
			             group->vertexBuffer && (!snapshot.buffer || reinterpret_cast<ID3D11Buffer*>(group->vertexBuffer->buffer) == snapshot.buffer.get());
		}
		unchanged &= groupIndex == cached.groups.size();
		if (unchanged) {
			ReadNativeSettings();
			if (nativeVisible)
				cached.nativeVisibleFrame = UINT64_MAX;
			groupIndex = 0;
			for (uint32_t index = 0; index < runtime.instanceGroups.size(); ++index) {
				auto group = runtime.instanceGroups[index];
				if (!group || !group->instanceCount)
					continue;
				auto& snapshot = cached.groups[groupIndex++];
				const float fade = fadePolicy.Evaluate(globals::state->timer - snapshot.birthTime);
				snapshot.visible = nativeVisible && group->isVisible;
				snapshot.fade = snapshot.visible && index < grassData.fadeAlphas.size() ? grassData.fadeAlphas[uint32_t(index)] : fade;
				if (!std::isfinite(snapshot.fade))
					return false;
			}
			cached.capturedFrame = globals::state->frameCountAtomic.load(std::memory_order_relaxed);
			cached.residency.Observe(cached.capturedFrame, nativeVisible);
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (diagnostics.load(std::memory_order_relaxed))
				++cachedSources;
#endif
			return true;
		}
	}
	return false;
}

bool GrassBucketRenderer::CaptureVisible(RE::BSMultiStreamInstanceTriShape* shape, bool nativeVisible)
{
	const GrassRuntime::GroupReadLock groupsLock;
	auto& feature = globals::features::grassOptimizations;
	if (!feature.loaded || !feature.IsEnabled())
		return false;
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (impl->diagnostics.load(std::memory_order_relaxed))
		++impl->captureAttempts;
#	define GRASS_CAPTURE_REJECT(reason) (impl->diagnostics.load(std::memory_order_relaxed) ? impl->RejectCapture(CaptureRejection::reason) : void(), false)
#else
#	define GRASS_CAPTURE_REJECT(reason) false
#endif
	if (!impl->installed || impl->failed || !impl->context || !shape)
		return GRASS_CAPTURE_REJECT(Unavailable);
	bool captured = false, waitingForPreparation = false;
	const SKSE::stl::scope_exit retireRejected([&]() noexcept {
		if (captured)
			return;
		std::scoped_lock lock(impl->captureMutex);
		if (auto found = impl->residents.find(shape); found != impl->residents.end()) {
			// Reject prepared buckets as well as the resident snapshot on capture failure.
			if (!waitingForPreparation)
				++found->second.lifetime->generation;
			impl->EraseResident(shape);
			++impl->residentRevision;
		}
	});
	try {
		auto& geometry = shape->GetGeometryRuntimeData();
		auto& runtime = shape->GetMultiStreamTrishapeRuntimeData();
		if (!geometry.shaderProperty || geometry.shaderProperty->GetRTTI() != REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSGrassShaderProperty }.get() ||
			!geometry.rendererData || !Identity(shape->world))
			return GRASS_CAPTURE_REJECT(Geometry);
		auto property = static_cast<RE::BSGrassShaderProperty*>(geometry.shaderProperty.get());
		auto& grassData = GrassRuntime::GetPropertyData(property, globals::game::isVR);
		if (impl->RefreshSource(shape, nativeVisible)) {
			captured = true;
			return true;
		}
		Source source{};
		std::vector<Group> previousGroups;
		source.groupLayout = GrassRuntime::CaptureGroupLayout(runtime);
		source.capturedFrame = globals::state->frameCountAtomic.load(std::memory_order_relaxed);
		source.residency.createdFrame = source.capturedFrame;
		source.identity = shape;
		{
			std::scoped_lock lock(impl->captureMutex);
			auto& identity = impl->identities[shape];
			if (!identity.first)
				identity.first = std::make_shared<Lifetime>();
			source.lifetime = identity.first;
			source.generation = source.lifetime->generation.load(std::memory_order_acquire);
			source.model = identity.second;
			if (auto found = impl->residents.find(shape); found != impl->residents.end()) {
				source.residency = found->second.residency;
				previousGroups = found->second.groups;
			}
		}
		source.residency.Observe(source.capturedFrame, true);
		source.property = geometry.shaderProperty;
		source.alphaProperty = geometry.alphaProperty;
		source.alphaFlags = source.alphaProperty ? source.alphaProperty->alphaFlags : 0;
		source.alphaThreshold = source.alphaProperty ? source.alphaProperty->alphaThreshold : 0;
		source.texture.reset(source.property->GetBaseTexture());
		source.material = property->material;
		source.mesh = geometry.rendererData;
		source.vertices.copy_from(reinterpret_cast<ID3D11Buffer*>(source.mesh->vertexBuffer));
		source.indices.copy_from(reinterpret_cast<ID3D11Buffer*>(source.mesh->indexBuffer));
		source.descriptor = std::bit_cast<uint64_t>(geometry.vertexDesc);
		source.lights.assign(grassData.lightData.lights.begin(), grassData.lightData.lights.end());
		source.lightMask = grassData.lightData.activeLightMask;
		source.renderDistance = runtime.renderDistance;
		source.flags = property->flags.underlying();
		source.wavePeriod = grassData.wavePeriod;
		source.triangles = shape->GetTrishapeRuntimeData().triangleCount;
		source.vertexCount = shape->GetTrishapeRuntimeData().vertexCount;
		source.origin = shape->world.translate;
		source.bound = shape->GetModelData().modelBound;
		if (!source.material || !source.vertices || !source.indices || !source.triangles || !Finite(source.origin) ||
			!std::isfinite(source.renderDistance) || !std::isfinite(source.wavePeriod) ||
			!Finite(source.bound.center) || !std::isfinite(source.bound.radius) || source.bound.radius <= 0)
			return GRASS_CAPTURE_REJECT(Source);
		D3D11_BUFFER_DESC vertices{}, indices{};
		source.vertices->GetDesc(&vertices);
		source.indices->GetDesc(&indices);
		source.vertexBytes = vertices.ByteWidth;
		source.indexBytes = indices.ByteWidth;
		const auto stride = GrassPolicy::MeshStride(source.descriptor);
		if (!stride || !(vertices.BindFlags & D3D11_BIND_VERTEX_BUFFER) || !(indices.BindFlags & D3D11_BIND_INDEX_BUFFER) ||
			uint64_t(stride) * shape->GetTrishapeRuntimeData().vertexCount > vertices.ByteWidth ||
			uint64_t(source.triangles) * 6 > indices.ByteWidth)
			return GRASS_CAPTURE_REJECT(Mesh);
		uint64_t instances = 0;
		for (uint32_t index = 0; index < runtime.instanceGroups.size(); ++index) {
			auto group = runtime.instanceGroups[index];
			if (!group || !group->instanceCount)
				continue;
			if (!group->vertexBuffer ||
				(nativeVisible && group->isVisible && (index >= grassData.fadeAlphas.size() || !std::isfinite(grassData.fadeAlphas[index]))))
				return GRASS_CAPTURE_REJECT(Fade);
			if (source.groups.size() >= GrassPolicy::kMaxBatchSlices)
				return GRASS_CAPTURE_REJECT(GroupCapacity);
			Group snapshot{ group->vertexBuffer, {}, group->instanceCount,
				nativeVisible && group->isVisible ? grassData.fadeAlphas[index] : 1.0f, nativeVisible && group->isVisible, {} };
			snapshot.engineIndex = index;
			instances += snapshot.count;
			const auto bytes = uint64_t(snapshot.count) * GrassPolicy::kRecordBytes;
			if (instances > GrassPolicy::kMaxBatchInstances)
				return GRASS_CAPTURE_REJECT(GroupCapacity);
			if (!GrassRuntime::MatchesInstanceBytes(*group->vertexBuffer, bytes))
				return GRASS_CAPTURE_REJECT(GroupBuffer);
			ReuseGroupRecords(snapshot, previousGroups, reinterpret_cast<ID3D11Buffer*>(group->vertexBuffer->buffer));
			bool prepared = false;
			if (!snapshot.boundsKnown && (impl->preparationRequest.load(std::memory_order_acquire) & 1)) {
				const auto lookup = impl->recordCaptures.Find(CaptureKey(*source.lifetime, source.generation, snapshot));
				if (lookup.status == GrassCapturePreparation::Status::Pending) {
					waitingForPreparation = true;
					return GRASS_CAPTURE_REJECT(PreparationPending);
				}
				if (lookup.status == GrassCapturePreparation::Status::Ready) {
					ApplyPreparedBounds(snapshot, *lookup.result);
					snapshot.bytes = lookup.bytes;
					prepared = true;
				}
			}
			if (group->vertexBuffer->buffer) {
				snapshot.bytes.reset();
				snapshot.buffer.copy_from(reinterpret_cast<ID3D11Buffer*>(group->vertexBuffer->buffer));
				D3D11_BUFFER_DESC desc{};
				snapshot.buffer->GetDesc(&desc);
				if (bytes > desc.ByteWidth || desc.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED)
					return GRASS_CAPTURE_REJECT(GroupBuffer);
			} else {
				if (!GrassRuntime::HasInstanceData(*group->vertexBuffer, bytes))
					return GRASS_CAPTURE_REJECT(GroupBuffer);
				const auto data = static_cast<const uint8_t*>(group->vertexBuffer->m_data);
				if (!snapshot.bytes || snapshot.bytes->size() != bytes)
					snapshot.bytes = std::make_shared<const std::vector<uint8_t>>(data, data + bytes);
				source.cpuRecordBytes += bytes;
			}
			if (!prepared && !snapshot.boundsKnown && GrassRuntime::HasInstanceData(*group->vertexBuffer, bytes))
				CacheRootBounds(snapshot, group->vertexBuffer->m_data);
			else if (!prepared && !snapshot.boundsKnown && snapshot.bytes)
				CacheRootBounds(snapshot, snapshot.bytes->data());
			if (snapshot.compact)
				source.cpuRecordBytes += uint64_t(snapshot.count) * GrassInstancePacking::kStride;
			source.groups.push_back(std::move(snapshot));
		}
		if (!instances)
			return GRASS_CAPTURE_REJECT(Empty);
		source.compactRecords = std::ranges::all_of(source.groups, [](const Group& group) { return bool(group.compact); });
		if (!source.compactRecords)
			DiscardCompactRecords(source);
		std::scoped_lock lock(impl->captureMutex);
		const auto identity = impl->identities.find(shape);
		if (!source.lifetime->alive.load(std::memory_order_acquire) ||
			identity == impl->identities.end() || identity->second.first != source.lifetime)
			return GRASS_CAPTURE_REJECT(Destroyed);
		if (source.lifetime->generation.load(std::memory_order_acquire) != source.generation || !CurrentGroups(source))
			return GRASS_CAPTURE_REJECT(Stale);
		const auto cached = impl->residents.find(shape);
		const uint64_t cachedBytes = cached != impl->residents.end() ? cached->second.cpuRecordBytes : 0;
		// Optional compression must not evict usable sources or force native rendering.
		if (!GrassPolicy::SnapshotBudgetValid(impl->cpuRecordBytes, cachedBytes, source.cpuRecordBytes))
			DiscardCompactRecords(source);
		if (!impl->MakeResidentRoom(source))
			return GRASS_CAPTURE_REJECT(FrameCapacity);
		const auto existing = impl->residents.find(shape);
		const uint64_t previousBytes = existing != impl->residents.end() ? existing->second.cpuRecordBytes : 0;
		if (existing != impl->residents.end()) {
			source.generation = ++source.lifetime->generation;
			const auto& previous = existing->second;
			uint32_t previousCount = 0;
			for (const auto& group : previous.groups) previousCount += group.count;
			if (previous.queue && previous.queue->compatible.load(std::memory_order_relaxed) &&
				previous.queue->batching == feature.IsCrossCellBatchingEnabled() && Compatible(previous, source) &&
				previous.queue->instances - previousCount <= GrassPolicy::kMaxBatchInstances - instances &&
				previous.queue->slices - previous.groups.size() <= GrassPolicy::kMaxBatchSlices - source.groups.size())
				source.queue = previous.queue;
		}
		const auto now = globals::state->timer;
		impl->ReadNativeSettings();
		for (auto& group : source.groups) {
			const auto born = source.lifetime->fadeHistory.Capture(group.identity);
			group.birthTime = born;
			if (!group.visible)
				group.fade = impl->fadePolicy.Evaluate(now - born);
		}
		const uint64_t nextCpuBytes = impl->cpuRecordBytes - previousBytes + source.cpuRecordBytes;
		impl->EraseResident(shape);
		++impl->residentRevision;
		auto& resident = impl->residents.emplace(shape, std::move(source)).first->second;
		impl->cpuRecordBytes = nextCpuBytes;
		impl->AssignQueue(resident);
		impl->recordCaptures.Forget(reinterpret_cast<uintptr_t>(resident.lifetime.get()));
		captured = true;
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (impl->diagnostics.load(std::memory_order_relaxed))
			++impl->capturedSources;
#endif
		return true;
	} catch (const std::exception& error) {
		logger::warn("Grass snapshot unavailable; retaining native rendering: {}", error.what());
	}
	return GRASS_CAPTURE_REJECT(Allocation);
#undef GRASS_CAPTURE_REJECT
}

void GrassBucketRenderer::Impl::ReadNativeSettings()
{
	const auto now = globals::state->frameCountAtomic.load(std::memory_order_relaxed);
	if (nativeSettingsReady && nativeSettingsFrame == now)
		return;
	if (!nativeSettingsReady) {
		const auto iniFloat = [](const char* key, float fallback) {
			auto setting = RE::GetINISetting(key);
			const auto value = setting ? setting->GetFloat() : fallback;
			return Util::IsFinite(value) && value >= 0 && value <= 100000 ? value : fallback;
		};
		nativeRenderDistance = std::max(1.0f, iniFloat("fGrassStartFadeDistance:Grass", 6000) + iniFloat("fGrassFadeRange:Grass", 2000));
		fadeInSetting = RE::GetINISetting("fGrassFadeInTime:Grass");
		nativeSettingsReady = true;
	}
	fadePolicy.Update(fadeInSetting ? fadeInSetting->GetFloat() : 0);
	nativeSettingsFrame = now;
}

void GrassBucketRenderer::SetupResources()
{
	NativeBufferDrawHook::Reset();
	try {
		// Grass plugins finish applying their INI overrides before the first visibility pass.
		{
			std::scoped_lock lock(impl->captureMutex);
			impl->nativeSettingsReady = false;
		}
		impl->textureCache.Reset();
		DX::ThrowIfFailed(globals::d3d::context->QueryInterface(__uuidof(ID3D11DeviceContext1), impl->context.put_void()));
		D3D11_SUBRESOURCE_DATA data{};
		D3D11_BUFFER_DESC desc = ConstantBufferDesc(64, false);
		std::array<uint8_t, 64> zeros{};
		data.pSysMem = zeros.data();
		impl->disabled = std::make_unique<Buffer>(desc, &data, "GrassOptimizations::NativeParameters");
		std::vector<std::pair<const char*, const char*>> defines{ { "GRASS_SHARED_CULL_VIEW", "1" } };
		if (!impl->cullShader.Get(L"Data\\Shaders\\GrassOptimizations\\GrassCullingBatchCS.hlsl", defines, "cs_5_0", "main", "GrassOptimizations::CullCS"))
			throw std::runtime_error("Grass culling shader unavailable");
		impl->hiZ.SetupResources();
		impl->CompileSignature();
#ifdef DEVBENCH_BRIDGE_ENABLED
		defines.emplace_back("GRASS_DIAGNOSTICS", "1");
		impl->diagnosticShader.Get(L"Data\\Shaders\\GrassOptimizations\\GrassCullingBatchCS.hlsl", defines, "cs_5_0", "main", "GrassOptimizations::DiagnosticCullCS");
		impl->gpuCounters = RawBuffer(kDiagnosticCounterCount * sizeof(uint32_t), D3D11_BIND_UNORDERED_ACCESS, 0, "GrassOptimizations::Counters");
		D3D11_BUFFER_DESC staging{};
		staging.ByteWidth = kDiagnosticCounterCount * sizeof(uint32_t);
		staging.Usage = D3D11_USAGE_STAGING;
		staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		for (size_t i = 0; i < impl->readbacks.size(); ++i) {
			DX::ThrowIfFailed(globals::d3d::device->CreateBuffer(&staging, nullptr, impl->readbacks[i].put()));
			Util::SetResourceName(impl->readbacks[i].get(), "GrassOptimizations::CounterReadback%zu", i);
		}
#endif
		impl->failed = false;
	} catch (const std::exception& error) {
		impl->failed = true;
		logger::error("Grass resources unavailable; retaining native rendering: {}", error.what());
	}
}

void GrassBucketRenderer::ClearShaderCache()
{
	impl->ClearDrawContext();
	impl->cullingPrepared = false;
	impl->drawShadersChecked = impl->drawShadersReady = false;
	impl->drawVertexShaders = {};
	impl->drawPixelShaders = {};
	for (auto& bucket : impl->buckets) {
		bucket.plan.Retire();
		bucket.outcomes.Clear();
	}
	for (auto& bucket : impl->dormantBuckets)
		bucket.plan.Retire();
	impl->cullShader.Reset();
	impl->signature = nullptr;
	impl->layouts.clear();
	impl->hiZ.Reset();
	impl->textureCache.Reset();
#ifdef DEVBENCH_BRIDGE_ENABLED
	impl->diagnosticShader.Reset();
#endif
	impl->failed = false;
}

void GrassBucketRenderer::EndFrame()
{
	RootVisibleHook::UpdateRoot();
	impl->deferredGeometry = {};
	CaptureAttached();
	std::vector<std::shared_ptr<const QueuedGroup>> retired;
	bool preparationChanged;
	{
		std::scoped_lock lock(impl->captureMutex);
		retired.swap(impl->queuedGroups);
		if (++impl->queuedEpoch == 0) {
			// An epoch wrap must not resurrect a handle belonging to an earlier frame.
			for (auto& [shape, identity] : impl->identities)
				if (identity.first)
					identity.first->queuedEpoch = 0;
			impl->queuedEpoch = 1;
		}
		preparationChanged = !impl->HasCurrentPreparation();
	}
	impl->ClearDrawContext();
	for (auto& bucket : impl->buckets)
		bucket.plan.Retire();
	for (auto& bucket : impl->dormantBuckets)
		bucket.plan.Retire();
	const auto settings = globals::features::grassOptimizations.GetSettings();
	impl->EndBackgroundPreparation(settings, preparationChanged);
	impl->UpdateLODDemand(settings);
	impl->PollLODLoads();
	impl->textureCache.EndFrame(globals::state->frameCount);
	impl->RetireCulling();
}

void GrassBucketRenderer::Impl::PrepareFrame()
{
	const auto now = globals::state->frameCount;
	if (frame == now)
		return;
#ifdef DEVBENCH_BRIDGE_ENABLED
	const auto preparationStart = std::chrono::steady_clock::now();
	const SKSE::stl::scope_exit preparationTimer([&] {
		preparationRenderNanoseconds.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - preparationStart).count(), std::memory_order_relaxed);
		++preparationFrames;
	});
	try {
		PublishTelemetry();
	} catch (const std::exception&) {
		// Reporting failures must not disable rendering or allocate while handling low memory.
		telemetryFailed.store(true, std::memory_order_relaxed);
	}
	frameWork = {};
	telemetryViewportCount = 0;
#endif
	frameSettings = globals::features::grassOptimizations.GetSettings();
#ifdef DEVBENCH_BRIDGE_ENABLED
	const auto controls = cullingControls.load(std::memory_order_relaxed);
	frameCombinedCulling = (controls & 1) != 0;
	frameAlphaRejection = (controls & 2) != 0;
#endif
	const auto& collision = globals::features::grassCollision;
	frameCollisionEnabled = collision.NeedsVertexDeformation();
	frameCollisionBasic = collision.GetVertexMode() == GrassCollisionMode::Mode::Basic;
	if (frameCollisionBasic)
		frameSettings.CollisionDistance = std::min(frameSettings.CollisionDistance, GrassCollision::kBasicCollisionDistance);
	frameCollisionStrength = collision.GetCullingStrength();
	frameSettings.Enabled &= globals::features::grassOptimizations.loaded;
	ClearDrawContext();
	frame = now;
	spatialSortBudget = GrassPolicy::kMaxBatchSlices;
	cullingPrepared = false;
	drawShadersChecked = false;
	for (auto& bucket : buckets) {
		bucket.outcomes.Clear();
		bucket.plan.Retire();
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	PollCounters();
#endif
	std::unique_lock lock(captureMutex);
	ReadNativeSettings();
	std::erase_if(queues, [](const auto& entry) { return entry.second.expired(); });
	for (size_t index = 0; index < residents.size();) {
		auto it = residents.begin() + index;
		if (!it->second.lifetime->alive.load(std::memory_order_acquire) || it->second.generation != it->second.lifetime->generation.load(std::memory_order_acquire) ||
			!CurrentGeometry(it->second) || !CurrentContract(it->second)) {
			++it->second.lifetime->generation;
			auto identity = it->first;
			EraseResident(identity);
			++residentRevision;
		} else
			++index;
	}
	lock.unlock();
	UpdateLODDemand(frameSettings);
	lock.lock();
	if (PrepareBackground())
		return;
	if (!frameSettings.Enabled || failed)
		return;
	if (HasCurrentPreparation()) {
		RefreshFades();
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (diagnostics.load(std::memory_order_relaxed))
			++persistentBucketFrames;
#endif
		return;
	}
	preparedRevision = residentRevision;
	preparedBatching = frameSettings.CrossCellBatching;
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (diagnostics.load(std::memory_order_relaxed))
		++bucketRebuilds;
#endif
	auto previousBuckets = std::move(buckets);
	for (auto& dormant : dormantBuckets)
		previousBuckets.push_back(std::move(dormant));
	dormantBuckets.clear();
	buckets.clear();
	residentRecordBytes = 0;
	admitted.clear();
	admitted.reserve(residents.size());
	current = nullptr;
	std::vector<Source> sources;
	sources.reserve(residents.size());
	for (const auto& [identity, source] : residents)
		sources.push_back(source);
	std::sort(sources.begin(), sources.end(), [](const Source& a, const Source& b) {
		return std::less<RE::BSMultiStreamInstanceTriShape*>{}(a.identity, b.identity);
	});
	std::unordered_multimap<GrassPreparation::BucketKey, size_t, GrassPreparation::BucketKey::Hash> compatibleBuckets;
#ifdef DEVBENCH_BRIDGE_ENABLED
	std::unordered_map<std::string, size_t> modelRepresentatives;
#endif
	for (auto& source : sources) {
		auto identity = source.identity;
		if (!source.lifetime->alive.load(std::memory_order_acquire)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (diagnostics.load(std::memory_order_relaxed))
				RejectCapture(CaptureRejection::Destroyed);
#endif
			continue;
		}
		if (source.generation != source.lifetime->generation.load(std::memory_order_acquire)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (diagnostics.load(std::memory_order_relaxed))
				RejectCapture(CaptureRejection::Stale);
#endif
			continue;
		}
		uint32_t count = 0;
		for (const auto& group : source.groups) count += group.count;
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (diagnostics.load(std::memory_order_relaxed)) {
			if (source.model.empty())
				++unidentifiedModels;
			else if (auto found = modelRepresentatives.find(source.model); found != modelRepresentatives.end()) {
				const auto& first = buckets[found->second].sources.front();
				++sameModelPeers;
				if (Compatible(first, source))
					++sameModelCompatible;
				if (first.vertices != source.vertices)
					++sameModelMismatches[0];
				if (first.indices != source.indices)
					++sameModelMismatches[1];
				if (first.material != source.material)
					++sameModelMismatches[2];
				if (first.descriptor != source.descriptor || first.triangles != source.triangles)
					++sameModelMismatches[3];
				if (first.flags != source.flags)
					++sameModelMismatches[4];
				if (first.lights != source.lights || first.lightMask != source.lightMask)
					++sameModelMismatches[5];
				if (first.renderDistance != source.renderDistance || first.wavePeriod != source.wavePeriod ||
					first.bound.radius != source.bound.radius || first.bound.center != source.bound.center)
					++sameModelMismatches[6];
			}
		}
#endif
		size_t index = buckets.size();
		const GrassPreparation::BucketKey key{ source.queue.get(), CompatibilityHash(source) };
		if (source.queue && source.queue->batching) {
			const auto [rangeBegin, rangeEnd] = compatibleBuckets.equal_range(key);
			for (auto candidate = rangeBegin; candidate != rangeEnd; ++candidate) {
				const auto i = candidate->second;
				if (Compatible(buckets[i].sources.front(), source) && buckets[i].instances <= GrassPolicy::kMaxBatchInstances - count) {
					index = i;
					break;
				}
			}
		}
		if (index == buckets.size()) {
			buckets.emplace_back();
			compatibleBuckets.emplace(key, index);
		}
		buckets[index].instances += count;
		buckets[index].sources.push_back(std::move(source));
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (diagnostics.load(std::memory_order_relaxed) && !buckets[index].sources.back().model.empty())
			modelRepresentatives.try_emplace(buckets[index].sources.back().model, index);
#endif
		admitted.emplace(identity, Admission{ index, buckets[index].sources.size() - 1 });
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (diagnostics.load(std::memory_order_relaxed))
			++admittedSources;
#endif
	}
	for (auto& bucket : buckets) {
		CacheRuns(bucket);
		// A split queue must render natively until visibility queues its new representatives.
		if (bucket.sources.size() != bucket.sources.front().queue->members.size())
			bucket.sources.front().queue->compatible.store(false, std::memory_order_relaxed);
	}
	RefreshFades();
	ReuseRecordBuffers(previousBuckets);
	recordLayoutDirty = true;
	for (auto& bucket : dormantBuckets) bucket.result = {};
#ifdef DEVBENCH_BRIDGE_ENABLED
	publishedResultBytes.store(resultBytes, std::memory_order_relaxed);
#endif
}

bool GrassBucketRenderer::Impl::CurrentBucket(std::span<const Source> sources) const
{
	if (sources.empty() || !sources.front().queue || sources.front().queue->members.size() != sources.size() ||
		sources.front().queue->batching != frameSettings.CrossCellBatching)
		return false;
	for (const auto& source : sources) {
		const auto live = residents.find(source.identity);
		if (!source.lifetime->alive.load(std::memory_order_acquire) || live == residents.end() ||
			live->second.lifetime != source.lifetime || live->second.generation != source.generation ||
			source.generation != source.lifetime->generation.load(std::memory_order_acquire) ||
			live->second.queue != source.queue || source.queue != sources.front().queue ||
			live->second.model != source.model || !CurrentContract(source))
			return false;
	}
	return true;
}

void GrassBucketRenderer::Impl::ReindexBuckets()
{
	admitted.clear();
	admitted.reserve(residents.size());
	residentRecordBytes = 0;
	recordLayoutDirty = true;
	for (size_t index = 0; index < buckets.size(); ++index) {
		const auto& bucket = buckets[index];
		for (size_t source = 0; source < bucket.sources.size(); ++source)
			admitted.emplace(bucket.sources[source].identity, Admission{ index, source });
		if (bucket.records)
			residentRecordBytes += uint64_t(bucket.recordsCapacity) * bucket.RecordStride();
	}
	uint64_t dormantBytes = 0;
	std::erase_if(dormantBuckets, [&](auto& bucket) {
		bucket.result = {};
		const auto bytes = uint64_t(bucket.recordsCapacity) * bucket.RecordStride();
		if (!bucket.records || bytes > GrassPolicy::kMaxDormantRecordBytes - dormantBytes ||
			!std::all_of(bucket.sources.begin(), bucket.sources.end(), [](const auto& source) { return source.lifetime->alive.load(std::memory_order_acquire); }))
			return true;
		dormantBytes += bytes;
		return false;
	});
	residentRecordBytes += dormantBytes;
#ifdef DEVBENCH_BRIDGE_ENABLED
	publishedResultBytes.store(resultBytes, std::memory_order_relaxed);
#endif
}

// The render thread owns snapshots and publication; the worker only borrows immutable captures.
bool GrassBucketRenderer::Impl::PrepareBackground()
{
	const auto request = preparationRequest.load(std::memory_order_acquire);
	if (request != preparationAppliedRequest.load(std::memory_order_relaxed)) {
		preparedRevision = preparationValidatedRevision = UINT64_MAX;
		preparationFailed.store(false, std::memory_order_relaxed);
		preparationAppliedRequest.store(request, std::memory_order_relaxed);
	}
	const bool active = (request & 1) && !preparationFailed.load(std::memory_order_relaxed) && frameSettings.Enabled && !failed;
#ifdef DEVBENCH_BRIDGE_ENABLED
	preparationActive.store(active, std::memory_order_relaxed);
#endif
	try {
#ifdef DEVBENCH_BRIDGE_ENABLED
		bool published = false;
#endif
		if (preparationJob && preparationJob->result.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
			const auto retireJob = SKSE::stl::scope_exit([&] {
				preparationJob.reset();
#ifdef DEVBENCH_BRIDGE_ENABLED
				preparationPending.store(false, std::memory_order_relaxed);
#endif
			});
			// An older revision would be rebuilt synchronously even after successful publication.
			const bool applicable = active && preparationJob->request == request && preparationJob->revision == residentRevision &&
			                        preparationJob->batching == frameSettings.CrossCellBatching && !HasCurrentPreparation();
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (!applicable)
				++preparationDiscarded;
#endif
			if (applicable) {
				auto preparedBuckets = preparationJob->result.get();
				std::vector<Bucket> completed;
				completed.reserve(preparedBuckets.size());
				for (auto& layout : preparedBuckets) {
					Bucket bucket;
					bucket.sources.reserve(layout.sources.size());
					for (auto index : layout.sources)
						bucket.sources.push_back(std::move(preparationJob->sources[index]));
					if (!CurrentBucket(bucket.sources)) {
						const auto& queue = bucket.sources.front().queue;
						// A split queue must be requeued for complete batch coverage.
						if (queue && bucket.sources.size() != queue->members.size())
							queue->compatible.store(false, std::memory_order_relaxed);
#ifdef DEVBENCH_BRIDGE_ENABLED
						++preparationRejectedBuckets;
#endif
						continue;
					}
					bucket.instances = layout.instances;
					bucket.runs = std::move(layout.runs);
					completed.push_back(std::move(bucket));
				}
				auto previous = std::move(buckets);
				for (auto& bucket : dormantBuckets) previous.push_back(std::move(bucket));
				dormantBuckets.clear();
				buckets = std::move(completed);
				residentRecordBytes = 0;
				ReuseRecordBuffers(previous);
				ReindexBuckets();
#ifdef DEVBENCH_BRIDGE_ENABLED
				if (diagnostics.load(std::memory_order_relaxed)) {
					++bucketRebuilds;
					admittedSources.fetch_add(admitted.size(), std::memory_order_relaxed);
				}
#endif
				preparedRevision = preparationJob->revision;
				preparedBatching = preparationJob->batching;
				preparationValidatedRevision = residentRevision;
#ifdef DEVBENCH_BRIDGE_ENABLED
				++preparationPublished;
				published = true;
#endif
			}
		}
		// Synchronous recovery will rebuild stale layouts and refresh their fades.
		if (!active || !HasCurrentPreparation())
			return false;
		if (preparationValidatedRevision != residentRevision) {
			// Retain complete unchanged queues; changed queues use the retained native coverage.
			std::erase_if(buckets, [&](auto& bucket) {
				if (CurrentBucket(bucket.sources))
					return false;
				dormantBuckets.push_back(std::move(bucket));
				return true;
			});
			ReindexBuckets();
			preparationValidatedRevision = residentRevision;
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (!published && !preparationJob && diagnostics.load(std::memory_order_relaxed))
			++persistentBucketFrames;
#endif
		RefreshFades();
		// Claimed visibility queues need current preparation before drawing can select a batch.
		return HasCurrentPreparation();
	} catch (const std::exception& error) {
		FailBackgroundPreparation(error);
		return false;
	}
}

void GrassBucketRenderer::Impl::FailBackgroundPreparation(const std::exception& error)
{
	logger::warn("Grass worker preparation unavailable; restoring synchronous preparation: {}", error.what());
	preparationFailed.store(true, std::memory_order_relaxed);
#ifdef DEVBENCH_BRIDGE_ENABLED
	preparationActive.store(false, std::memory_order_relaxed);
#endif
	preparedRevision = UINT64_MAX;
}

void GrassBucketRenderer::Impl::SubmitBackgroundPreparation(uint64_t request)
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	const auto start = std::chrono::steady_clock::now();
	const SKSE::stl::scope_exit preparationTimer([&] {
		preparationRenderNanoseconds.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count(), std::memory_order_relaxed);
	});
#endif
	try {
		std::scoped_lock lock(captureMutex);
		if (HasCurrentPreparation())
			return;
		auto job = std::make_unique<PreparationJob>();
		job->sources.reserve(residents.size());
		for (const auto& [identity, source] : residents) {
			// Invalidated captures will change the revision when the next draw prunes them.
			if (!source.lifetime->alive.load(std::memory_order_acquire) || source.generation != source.lifetime->generation.load(std::memory_order_acquire))
				return;
			job->sources.push_back(source);
		}
		job->revision = residentRevision;
		job->request = request;
		job->batching = frameSettings.CrossCellBatching;
		if (!preparationWorker)
			preparationWorker = std::make_unique<BS::thread_pool<>>(1);
		job->result = preparationWorker->submit_task([this, input = job.get()] {
#ifdef DEVBENCH_BRIDGE_ENABLED
			const auto workerStart = std::chrono::steady_clock::now();
#endif
			auto result = GrassPreparation::Build(std::span<const Source>(input->sources), CompatibilityHash, CompatibleCaptured);
#ifdef DEVBENCH_BRIDGE_ENABLED
			preparationWorkerNanoseconds.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - workerStart).count(), std::memory_order_relaxed);
#endif
			return result;
		});
		preparationJob = std::move(job);
#ifdef DEVBENCH_BRIDGE_ENABLED
		preparationPending.store(true, std::memory_order_relaxed);
		++preparationSubmitted;
#endif
	} catch (const std::exception& error) {
		FailBackgroundPreparation(error);
	}
}

void GrassBucketRenderer::Impl::EndBackgroundPreparation(const GrassPolicy::Settings& settings, bool preparationChanged)
{
	const auto request = preparationRequest.load(std::memory_order_acquire);
	if (frame == globals::state->frameCount && frameSettings.Enabled && settings.Enabled && !failed &&
		(request & 1) && !preparationFailed.load(std::memory_order_relaxed) &&
		request == preparationAppliedRequest.load(std::memory_order_relaxed) && settings.CrossCellBatching == frameSettings.CrossCellBatching &&
		(!preparationJob || (preparationJob->request == request && preparationJob->batching == settings.CrossCellBatching))) {
		// Only post-preparation changes can benefit from a worker before the next draw.
		if (!preparationJob && preparationChanged)
			SubmitBackgroundPreparation(request);
		return;
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	preparationActive.store(false, std::memory_order_relaxed);
#endif
	// Retire unused snapshots outside captureMutex even when no grass draws arrive.
	if (preparationJob && preparationJob->result.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
		preparationJob.reset();
#ifdef DEVBENCH_BRIDGE_ENABLED
		preparationPending.store(false, std::memory_order_relaxed);
		++preparationDiscarded;
#endif
	}
}

// The caller holds captureMutex so native fades and generation snapshots agree.
void GrassBucketRenderer::Impl::RefreshFades()
{
	ReadNativeSettings();
	for (auto& bucket : buckets) {
		if (bucket.sources.front().queue->queuedFrame != frame)
			continue;
		for (const auto& run : bucket.runs) {
			auto& source = bucket.sources[run.source];
			const auto& live = residents.at(source.identity);
			auto& group = source.groups[run.firstGroup];
			group.fade = live.capturedFrame == frame ? live.groups[run.firstGroup].fade :
			                                           fadePolicy.Evaluate(globals::state->timer - group.birthTime);
		}
	}
}

void GrassBucketRenderer::Impl::ReuseRecordBuffers(std::vector<Bucket>& previousBuckets)
{
	if (GrassUploadDetail::Enabled())
		ReuseRecordBuffersDetailed<true>(previousBuckets);
	else
		ReuseRecordBuffersDetailed<false>(previousBuckets);
}

template <bool Detailed>
void GrassBucketRenderer::Impl::ReuseRecordBuffersDetailed(std::vector<Bucket>& previousBuckets)
{
	GrassUploadDetail::RebuildProbe<Detailed> probe(frame, buckets.size());
	std::unordered_multimap<size_t, size_t> previousByRecords;
	for (size_t i = 0; i < previousBuckets.size(); ++i)
		if (previousBuckets[i].records)
			previousByRecords.emplace(RecordLayoutHash(previousBuckets[i]), i);
	bool needsRanges = false;
	for (auto& bucket : buckets) {
		const auto [begin, end] = previousByRecords.equal_range(RecordLayoutHash(bucket));
		for (auto candidate = begin; candidate != end; ++candidate) {
			auto& previous = previousBuckets[candidate->second];
			if (!previous.records || previous.recordsCapacity < bucket.instances || !SameRecords(bucket, previous))
				continue;
			const uint64_t bytes = uint64_t(previous.recordsCapacity) * previous.RecordStride();
			if (bytes > GrassPolicy::kMaxResidentRecordBytes - residentRecordBytes)
				continue;
			bucket.result = std::move(previous.result);
			bucket.records = std::move(previous.records);
			bucket.recordsCapacity = previous.recordsCapacity;
			bucket.dirtyRecords = previous.dirtyRecords;
			probe.Record(GrassUploadDetail::Reuse::Exact, bucket.instances, bucket.instances - bucket.dirtyRecords.Count(), bucket.RecordStride(),
				bucket.dirtyRecords.Prefix(), uint32_t(bucket.dirtyRecords.Ranges().size()));
			residentRecordBytes += bytes;
			break;
		}
		needsRanges |= !bucket.records;
	}
	if (needsRanges) {
		const auto reuse = [&](Bucket& bucket, Bucket& previous, uint32_t stride) {
			if (!previous.records || previous.RecordStride() != stride || previous.recordsCapacity < bucket.instances || bucket.sources.empty() || previous.sources.empty() ||
				!Compatible(bucket.sources.front(), previous.sources.front()))
				return false;
			const uint64_t bytes = uint64_t(previous.recordsCapacity) * previous.RecordStride();
			if (bytes > GrassPolicy::kMaxResidentRecordBytes - residentRecordBytes)
				return false;
			bucket.dirtyRecords = ChangedRecordRanges(bucket, previous);
			bucket.result = std::move(previous.result);
			bucket.records = std::move(previous.records);
			bucket.recordsCapacity = previous.recordsCapacity;
			probe.Record(GrassUploadDetail::Reuse::Ranges, bucket.instances, bucket.instances - bucket.dirtyRecords.Count(), bucket.RecordStride(),
				bucket.dirtyRecords.Prefix(), uint32_t(bucket.dirtyRecords.Ranges().size()));
			residentRecordBytes += bytes;
			return true;
		};
		// Reserve source-matched allocations before unrelated new buckets can recycle them.
		std::unordered_multimap<const Lifetime*, size_t> previousByOwner;
		for (size_t i = 0; i < previousBuckets.size(); ++i) {
			const auto& previous = previousBuckets[i];
			if (previous.records && !previous.sources.empty() && previous.sources.front().lifetime)
				previousByOwner.emplace(previous.sources.front().lifetime.get(), i);
		}
		for (auto& bucket : buckets) {
			if (bucket.records || bucket.sources.empty())
				continue;
			const auto stride = SourceRecordStride(bucket);
			const auto [begin, end] = previousByOwner.equal_range(bucket.sources.front().lifetime.get());
			for (auto candidate = begin; candidate != end; ++candidate)
				if (reuse(bucket, previousBuckets[candidate->second], stride))
					break;
		}
		for (auto& bucket : buckets) {
			if (bucket.records)
				continue;
			const auto stride = SourceRecordStride(bucket);
			for (auto& previous : previousBuckets)
				if (reuse(bucket, previous, stride))
					break;
			if constexpr (Detailed)
				if (!bucket.records)
					probe.Record(GrassUploadDetail::Reuse::Unmatched, bucket.instances, 0, GrassPolicy::kRecordBytes);
		}
	}
	uint64_t dormantBytes = 0;
	for (auto& previous : previousBuckets) {
		if (!previous.records ||
			!std::all_of(previous.sources.begin(), previous.sources.end(), [](const Source& source) {
				return source.lifetime->alive.load(std::memory_order_acquire);
			}))
			continue;
		const uint64_t bytes = uint64_t(previous.recordsCapacity) * previous.RecordStride();
		if (bytes > GrassPolicy::kMaxDormantRecordBytes - dormantBytes ||
			bytes > GrassPolicy::kMaxResidentRecordBytes - residentRecordBytes)
			continue;
		previous.outcomes.Clear();
		previous.culling = {};
		dormantBuckets.push_back(std::move(previous));
		dormantBytes += bytes;
		residentRecordBytes += bytes;
	}
}

void GrassBucketRenderer::Impl::ClearDrawContext() noexcept
{
	Hooks::ResetGrassDrawState();
	current = nullptr;
	currentSetupPass = nullptr;
	currentMainPass = currentDrawObserved = false;
}

bool GrassBucketRenderer::Impl::HasActiveDrawContext() const noexcept
{
	return current && currentSetupPass && currentSetupPass->geometry == current && currentNativeShader &&
	       globals::state->currentShader == currentNativeShader && currentNativeShader->shaderType == RE::BSShader::Type::Grass;
}

bool GrassBucketRenderer::TryPrepareRetainedGeometry(RE::BSRenderPass* pass, RE::BSShader* shader, uint32_t flags,
	GrassRuntime::SetupGeometry setup, void (*prepareDrawState)(RE::BSRenderPass*))
{
	impl->deferredGeometry = {};
	if (!pass || !pass->geometry || !shader || !setup || !prepareDrawState || !impl->context || !impl->disabled ||
		impl->nativeFallbackDepth || impl->frame != globals::state->frameCount || !impl->frameSettings.Enabled ||
		impl->failed || !impl->cullingPrepared || !impl->drawShadersReady || globals::state->currentShader != shader)
		return false;
	const auto found = impl->admitted.find(static_cast<RE::BSMultiStreamInstanceTriShape*>(pass->geometry));
	if (found == impl->admitted.end() || found->second.bucket >= impl->buckets.size())
		return false;
	const auto admission = found->second;
	const auto eligible = [&]() {
		const auto& bucket = impl->buckets[admission.bucket];
		return bucket.plan.prepared && bucket.outcomes.MainOutcome() == Outcome::Batched &&
		       bucket.plan.setupShader == shader && bucket.plan.setupShape == pass->geometry && bucket.plan.setupFlags == flags && admission.source < bucket.sources.size();
	};
	if (!eligible())
		return false;
	impl->ClearDrawContext();
	try {
		{
			const GrassRuntime::GroupReadLock groupsLock;
			std::shared_lock lock(impl->captureMutex);
			const auto& source = impl->buckets[admission.bucket].sources[admission.source];
			if (source.identity != pass->geometry || !source.lifetime->alive.load(std::memory_order_acquire) ||
				source.generation != source.lifetime->generation.load(std::memory_order_acquire) ||
				pass->shaderProperty != source.property.get() || !CurrentGeometry(source) || !CurrentContract(source) || !CurrentGroups(source) ||
				pass->numLights != source.lights.size() ||
				(!source.lights.empty() && (!pass->sceneLights || !std::equal(source.lights.begin(), source.lights.end(), pass->sceneLights))) ||
				!source.texture || !source.texture->rendererTexture || !globals::game::shadowState)
				return false;
			// Material setup still runs normally; geometry setup supplies the diffuse binding.
			auto* shadowState = globals::game::shadowState;
			shadowState->SetPSTexture(0, source.texture->rendererTexture);
			shadowState->SetPSTextureAddressMode(0, RE::BSGraphics::TextureAddressMode::kClampSClampT);
			shadowState->SetPSTextureFilterMode(0, RE::BSGraphics::TextureFilterMode::kAnisotropic);
			prepareDrawState(pass);
		}
		auto* cb = impl->disabled->resource.get();
		impl->context->VSSetConstantBuffers(9, 1, &cb);
		Hooks::CommitGrassDrawState();
		// Feature-state commits may invalidate retained plans or change the active target.
		if (admission.bucket >= impl->buckets.size() || !eligible() || !impl->HasBatchDrawState())
			return false;
		impl->current = static_cast<RE::BSMultiStreamInstanceTriShape*>(pass->geometry);
		impl->currentAdmission = admission;
		impl->currentPass = pass->passEnum;
		impl->currentSetupPass = pass;
		impl->currentNativeShader = shader;
		impl->currentSetup = setup;
		impl->currentSetupFlags = flags;
		impl->currentNativeWindTimer.reset();
		impl->currentOrigin = pass->geometry->world.translate;
		impl->deferredGeometry = { pass, shader, flags, setup, prepareDrawState };
		return true;
	} catch (const std::exception& error) {
		impl->failed = true;
		logger::error("Grass retained setup failed; retaining native setup: {}", error.what());
		return false;
	}
}

void GrassBucketRenderer::PrepareGeometry(RE::BSRenderPass* pass, RE::BSShader* nativeShader, uint32_t flags, GrassRuntime::SetupGeometry setup, std::optional<uint32_t> nativeWindTimer)
{
	impl->deferredGeometry = {};
	impl->ClearDrawContext();
	if (!pass || !pass->geometry || !impl->context || !impl->disabled)
		return;
	auto cb = impl->disabled->resource.get();
	impl->context->VSSetConstantBuffers(9, 1, &cb);
	if (impl->nativeFallbackDepth)
		return;
	try {
		impl->PrepareFrame();
		if (!impl->frameSettings.Enabled)
			return;
		auto found = impl->admitted.find(static_cast<RE::BSMultiStreamInstanceTriShape*>(pass->geometry));
		if (found == impl->admitted.end())
			return;
		impl->current = found->first;
		impl->currentAdmission = found->second;
		impl->currentPass = pass->passEnum;
		// The native pass owns these inputs through the synchronous group draws.
		impl->currentSetupPass = pass;
		impl->currentNativeShader = nativeShader;
		impl->currentSetup = setup;
		impl->currentSetupFlags = flags;
		impl->currentNativeWindTimer = nativeWindTimer;
		// The representative translation is the one used by the native geometry constants.
		impl->currentOrigin = pass->geometry->world.translate;
		if (!impl->cullingPrepared)
			impl->CopyGeometryConstants();
		Hooks::CommitGrassDrawState();
	} catch (const std::exception& error) {
		impl->ClearDrawContext();
		impl->failed = true;
		logger::error("Grass frame preparation failed; retaining native rendering: {}", error.what());
	}
}

void GrassBucketRenderer::FinishGeometry(RE::BSRenderPass* pass)
{
	if (impl->deferredGeometry.pass == pass)
		impl->deferredGeometry = {};
	if (!pass || impl->currentSetupPass != pass)
		return;
	// The wrapper still needs the completed admission to suppress native queue expansion.
	const SKSE::stl::scope_exit finish([&]() noexcept { impl->currentSetupPass = nullptr; });
	if (!impl->HasActiveDrawContext() || impl->currentDrawObserved || impl->nativeFallbackDepth ||
		impl->currentAdmission.bucket >= impl->buckets.size())
		return;
	Hooks::CommitGrassDrawState();
	impl->currentMainPass = impl->MainDepthBound();
	if (!impl->currentMainPass)
		return;
	auto& bucket = impl->buckets[impl->currentAdmission.bucket];
	if (bucket.outcomes.MainOutcome() == Outcome::Batched) {
		const PassKey key{ pass->passEnum, globals::state->modifiedVertexDescriptor,
			globals::state->modifiedPixelDescriptor, globals::state->permutationData.ExtraShaderDescriptor };
		// Removed native groups must not prevent the paired pass from drawing retained coverage.
		impl->DrawMainPass(bucket, key, false);
	} else
		bucket.outcomes.CommitMain(Outcome::Native);
}

bool GrassBucketRenderer::Impl::MakeRecordRoom(uint64_t replacementBytes)
{
	if (replacementBytes > GrassPolicy::kMaxResidentRecordBytes || residentRecordBytes > GrassPolicy::kMaxResidentRecordBytes)
		return false;
	while (!GrassPolicy::ReplacementFitsBudget(residentRecordBytes, replacementBytes, GrassPolicy::kMaxResidentRecordBytes)) {
		if (dormantBuckets.empty())
			return false;
		const auto& dormant = dormantBuckets.back();
		const uint64_t bytes = dormant.records ? uint64_t(dormant.recordsCapacity) * dormant.RecordStride() : 0;
		if (bytes > residentRecordBytes)
			return false;
		// Inactive reuse must not prevent active growth; leave every active buffer intact.
		dormantBuckets.pop_back();
		residentRecordBytes -= bytes;
	}
	return true;
}

bool GrassBucketRenderer::Impl::EnsureRecords(Bucket& bucket)
{
	if (!bucket.instances || bucket.instances > GrassPolicy::kMaxBatchInstances)
		return false;
	const auto stride = SourceRecordStride(bucket);
	if (bucket.records && bucket.recordsCapacity >= bucket.instances && bucket.RecordStride() == stride)
		return true;
	const auto next = std::bit_ceil(bucket.instances);
	const uint64_t bytes = uint64_t(next) * stride;
	const uint64_t previous = bucket.records ? uint64_t(bucket.recordsCapacity) * bucket.RecordStride() : 0;
	if (previous > residentRecordBytes || !MakeRecordRoom(bytes > previous ? bytes - previous : 0))
		return false;
	bucket.records = std::make_shared<RecordAllocation>();
	bucket.records->stride = stride;
	recordLayoutDirty = true;
	bucket.recordsCapacity = next;
	bucket.dirtyRecords = GrassRecordRanges::Dirty::Full(bucket.instances);
	residentRecordBytes = residentRecordBytes - previous + bytes;
	return true;
}

bool GrassBucketRenderer::Impl::EnsureResult(Bucket& bucket, uint32_t candidates, uint32_t slots)
{
	const auto needed = GrassPolicy::PlanCullCapacity({}, std::max(1u, candidates), slots);
	if (candidates > bucket.instances || !needed)
		return false;
	bucket.result = candidates ? CullResult{ needed->instances, slots } : CullResult{};
	return true;
}

void GrassBucketRenderer::Impl::RetireCulling()
{
	const auto trim = cullBuffers.retention.Observe({ cullBuffers.capacity, 1 }, {}, globals::state->frameCount);
	if (trim && !trim->instances) {
		cullBuffers = {};
		resultBytes = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		publishedResultBytes.store(0, std::memory_order_relaxed);
#endif
	}
	cullingBuckets.clear();
}

void GrassBucketRenderer::Impl::BeginRecordTransfer(uint32_t bytes)
{
	auto transfer = std::make_unique<RecordTransfer>();
	uint32_t base = 0;
	for (auto* collection : { &buckets, &dormantBuckets })
		for (auto& bucket : *collection)
			if (bucket.records) {
				transfer->moves.push_back({ bucket.records, base, bucket.records->base == UINT32_MAX ? GrassRecordRanges::Dirty::Full(bucket.instances) : bucket.dirtyRecords });
				base += bucket.RecordUnits();
			}
	winrt::com_ptr<ID3D11Device> device;
	context->GetDevice(device.put());
	if (device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED)
		throw std::runtime_error("Grass record streaming requires a multithreaded device");
	DX::ThrowIfFailed(device->GetDeviceRemovedReason());
	if (!recordWorker)
		recordWorker = std::make_unique<BS::thread_pool<>>(1);
	const bool needsUpload = !recordUpload;
	transfer->result = recordWorker->submit_task([device = std::move(device), bytes, needsUpload] {
		RecordBuffers buffers;
		buffers.pool = RawBuffer(bytes, D3D11_BIND_SHADER_RESOURCE, 0, "GrassOptimizations::RecordPool", device.get());
		if (needsUpload) {
			auto upload = std::make_unique<RecordUpload>();
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = GrassPolicy::kRecordUploadRingBytes;
			desc.Usage = D3D11_USAGE_DYNAMIC;
			desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			// Initial data commits the backing pages on the allocation worker before the render thread maps them.
			const std::vector<uint8_t> initial(desc.ByteWidth, 0);
			D3D11_SUBRESOURCE_DATA data{ initial.data(), 0, 0 };
			upload->buffer = std::make_unique<Buffer>(desc, &data, "GrassOptimizations::RecordUpload", device.get());
			const D3D11_QUERY_DESC query{ D3D11_QUERY_EVENT, 0 };
			for (uint32_t page = 0; page < RecordUpload::kPages; ++page) {
				DX::ThrowIfFailed(device->CreateQuery(&query, upload->completion[page].put()));
				Util::SetResourceName(upload->completion[page].get(), "GrassOptimizations::RecordUploadComplete%u", page);
			}
			buffers.upload = std::move(upload);
		}
		return buffers;
	});
	recordTransfer = std::move(transfer);
}

void GrassBucketRenderer::Impl::AdvanceRecordTransfer(uint32_t& budget)
{
	auto& transfer = *recordTransfer;
	if (!transfer.replacement) {
		if (transfer.result.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
			return;
		auto buffers = transfer.result.get();
		transfer.replacement = std::move(buffers.pool);
		if (buffers.upload)
			recordUpload = std::move(buffers.upload);
	}
	CS_GPU_PASS("GrassOptimizations::MigrateRecords");
	while (transfer.next < transfer.moves.size()) {
		auto& move = transfer.moves[transfer.next];
		while (move.allocation.use_count() > 1 && move.interval <= move.dirty.Ranges().size()) {
			const auto clean = move.dirty.CleanRange(move.interval);
			const auto length = clean.Count() * move.allocation->stride;
			if (move.copied < length) {
				if (!budget)
					return;
				const auto bytes = std::min(budget, length - move.copied);
				const auto offset = clean.first * move.allocation->stride + move.copied;
				const auto first = move.allocation->base * GrassInstancePacking::kStride + offset;
				const D3D11_BOX box{ first, 0, 0, first + bytes, 1, 1 };
				context->CopySubresourceRegion(transfer.replacement->resource.get(), 0,
					move.destination * GrassInstancePacking::kStride + offset, 0, 0, recordPool->resource.get(), 0, &box);
				move.copied += bytes;
				budget -= bytes;
				if (move.copied < length)
					return;
			}
			++move.interval;
			move.copied = 0;
		}
		++transfer.next;
	}
	// Publish addresses only after all retained intervals are ordered before their readers.
	for (const auto& move : transfer.moves) move.allocation->base = move.destination;
	recordPool = std::move(transfer.replacement);
	recordTransfer.reset();
	recordFailureFrame.reset();
	recordFailureReported = false;
	recordUnderusedFrame.reset();
	recordLayoutDirty = true;
}

void GrassBucketRenderer::Impl::PrepareRecordPool(uint32_t& budget)
{
	if (recordTransfer) {
		try {
			AdvanceRecordTransfer(budget);
		} catch (const std::exception& error) {
			recordTransfer.reset();
			recordFailureFrame = frame;
			if (!std::exchange(recordFailureReported, true))
				logger::warn("Grass record allocation deferred; retaining native fallback: {}", error.what());
			winrt::com_ptr<ID3D11Device> device;
			context->GetDevice(device.put());
			DX::ThrowIfFailed(device->GetDeviceRemovedReason());
		}
		return;
	}
	if (!recordLayoutDirty)
		return;
	uint32_t total = 0;
	bool missing = !recordPool;
	const auto inspect = [&](const auto& collection) {
		for (const auto& bucket : collection) {
			if (!bucket.records)
				continue;
			if (bucket.RecordUnits() > GrassPolicy::kMaxResidentRecordBytes / GrassInstancePacking::kStride - total)
				throw std::length_error("Grass record pool exceeds the resident budget");
			total += bucket.RecordUnits();
			missing |= bucket.records->base == UINT32_MAX;
		}
	};
	inspect(buckets);
	inspect(dormantBuckets);
	if (!total) {
		recordPool.reset();
		recordUpload.reset();
		recordUnderusedFrame.reset();
		recordLayoutDirty = false;
		return;
	}
	if (missing && recordPool) {
		std::vector<std::pair<uint32_t, uint32_t>> occupied, gaps;
		for (const auto* collection : { &buckets, &dormantBuckets })
			for (const auto& bucket : *collection)
				if (bucket.records && bucket.records->base != UINT32_MAX)
					occupied.emplace_back(bucket.records->base, bucket.RecordUnits());
		std::sort(occupied.begin(), occupied.end());
		uint32_t end = 0;
		for (const auto& [base, capacity] : occupied) {
			if (base > end)
				gaps.emplace_back(end, base - end);
			end = base + capacity;
		}
		const auto capacity = recordPool->desc.ByteWidth / GrassInstancePacking::kStride;
		if (end < capacity)
			gaps.emplace_back(end, capacity - end);
		std::vector<RecordAllocation*> pending;
		std::vector<uint32_t> sizes;
		for (auto* collection : { &buckets, &dormantBuckets })
			for (auto& bucket : *collection)
				if (bucket.records && bucket.records->base == UINT32_MAX) {
					pending.push_back(bucket.records.get());
					sizes.push_back(bucket.RecordUnits());
				}
		const auto addresses = GrassRecordLayout::Place(gaps, sizes);
		missing = false;
		for (size_t index = 0; index < pending.size(); ++index) {
			pending[index]->base = addresses[index];
			missing |= addresses[index] == UINT32_MAX;
		}
	}
	if (!missing && recordPool->desc.ByteWidth / GrassInstancePacking::kStride <= uint64_t(total) * 4) {
		recordUnderusedFrame.reset();
		recordLayoutDirty = false;
		return;
	}
	if (!missing) {
		if (!recordUnderusedFrame)
			recordUnderusedFrame = frame;
		if (uint32_t(frame - *recordUnderusedFrame) < GrassPolicy::kRecordPoolTrimFrames)
			return;
	}
	if (recordFailureFrame && uint32_t(frame - *recordFailureFrame) < GrassPolicy::kRecordAllocationRetryFrames)
		return;
	const uint32_t bytes = std::bit_ceil(total) * GrassInstancePacking::kStride;
	// All source captures remain owned, so a pressure rebuild can upload them again.
	if (recordPool && !GrassPolicy::ReplacementFitsBudget(recordPool->desc.ByteWidth, bytes, GrassPolicy::kMaxResidentRecordBytes)) {
		recordPool.reset();
		for (auto* collection : { &buckets, &dormantBuckets })
			for (auto& bucket : *collection)
				if (bucket.records) {
					bucket.records->base = UINT32_MAX;
					bucket.dirtyRecords = GrassRecordRanges::Dirty::Full(bucket.instances);
				}
	}
	try {
		BeginRecordTransfer(bytes);
	} catch (const std::exception& error) {
		recordFailureFrame = frame;
		if (!std::exchange(recordFailureReported, true))
			logger::warn("Grass record allocation deferred; retaining native fallback: {}", error.what());
		winrt::com_ptr<ID3D11Device> device;
		context->GetDevice(device.put());
		DX::ThrowIfFailed(device->GetDeviceRemovedReason());
	}
}

void GrassBucketRenderer::Impl::PrepareCullBuffers(uint32_t survivors, uint32_t argumentBytes)
{
	auto& buffers = cullBuffers;
	const uint32_t extraBytes = framePackedSurvivors ? GrassPolicy::kPackedExtraBytes : sizeof(GrassPolicy::SurvivorExtra);
	const uint32_t survivorBytes = GrassPolicy::kSurvivorIndexBytes + extraBytes;
	if (!survivors || survivors > GrassPolicy::kMaxCullResultBytes / survivorBytes ||
		!argumentBytes || argumentBytes > GrassPolicy::kMaxFrameSources * kCullArgumentBytes)
		throw std::length_error("Grass culling allocation dimensions are invalid");
	uint32_t args = std::max(buffers.argumentCapacity, std::bit_ceil(argumentBytes));
	if (uint64_t(survivors) * survivorBytes + args > GrassPolicy::kMaxCullResultBytes)
		args = argumentBytes;
	const uint32_t rounded = std::bit_ceil(survivors);
	const uint32_t needed = uint64_t(rounded) * survivorBytes + args <= GrassPolicy::kMaxCullResultBytes ? rounded : survivors;
	if (uint64_t(needed) * survivorBytes + args > GrassPolicy::kMaxCullResultBytes)
		throw std::length_error("Grass culling output exceeds its budget");
	const auto trim = buffers.retention.Observe({ buffers.capacity, 1 }, { needed, 1 }, frame);
	uint32_t target = std::max(buffers.capacity, needed);
	if (trim)
		target = std::max(needed, trim->instances);
	if (buffers.output && target == buffers.capacity && args == buffers.argumentCapacity && buffers.packed == framePackedSurvivors)
		return;
	if (uint64_t(target) * survivorBytes + args > GrassPolicy::kMaxCullResultBytes)
		target = needed;
	const uint64_t nextBytes = uint64_t(target) * survivorBytes + args;
	if (nextBytes > GrassPolicy::kMaxCullResultBytes)
		throw std::length_error("Grass indirect arguments exceed the output budget");
	// These outputs contain no retained records and are replaced before any draw owns them.
	if (!GrassPolicy::ReplacementFitsBudget(resultBytes, nextBytes, GrassPolicy::kMaxCullResultBytes)) {
		buffers = {};
		resultBytes = 0;
	}
	CullBuffers replacement;
	try {
		replacement.output = RawBuffer(target * GrassPolicy::kSurvivorIndexBytes, D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_UNORDERED_ACCESS, 0, "GrassOptimizations::Compacted");
		replacement.extras = RawBuffer(target * extraBytes, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, "GrassOptimizations::Extras");
		replacement.arguments = RawBuffer(args, D3D11_BIND_UNORDERED_ACCESS, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS, "GrassOptimizations::IndirectArgs");
	} catch (const std::exception& error) {
		if (!buffers.output || buffers.capacity < survivors || buffers.argumentCapacity < argumentBytes || buffers.packed != framePackedSurvivors)
			throw;
		logger::warn("Grass culling buffer shrink deferred: {}", error.what());
		return;
	}
	replacement.packed = framePackedSurvivors;
	replacement.capacity = target;
	replacement.argumentCapacity = args;
	buffers = std::move(replacement);
	resultBytes = nextBytes;
#ifdef DEVBENCH_BRIDGE_ENABLED
	publishedResultBytes.store(resultBytes, std::memory_order_relaxed);
#endif
}

void GrassBucketRenderer::Impl::CompileSignature()
{
	if (signature)
		return;
	const auto result = Util::UseCachedShaderBytecode(L"Data\\Shaders\\GrassOptimizations\\GrassInstanceSignatureVS.hlsl", "vs_5_0",
		D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3, nullptr,
		[&](ID3DBlob* blob) -> HRESULT {
			signature = nullptr;
			winrt::com_ptr<ID3D11ShaderReflection> reflection;
			auto status = D3DReflect(blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(reflection.put()));
			if (FAILED(status))
				return status;
			D3D11_SHADER_DESC desc{};
			status = reflection->GetDesc(&desc);
			if (FAILED(status))
				return status;
			constexpr const char* names[] = { "POSITION", "TEXCOORD", "NORMAL", "COLOR", "TEXCOORD", "TEXCOORD", "TEXCOORD", "TEXCOORD" };
			constexpr UINT indices[] = { 0, 0, 0, 0, 4, 5, 6, 7 };
			if (D3D11_SHVER_GET_TYPE(desc.Version) != D3D11_SHVER_VERTEX_SHADER || desc.InputParameters != std::size(names))
				return E_INVALIDARG;
			uint32_t seen = 0;
			for (UINT i = 0; i < desc.InputParameters; ++i) {
				D3D11_SIGNATURE_PARAMETER_DESC input{};
				status = reflection->GetInputParameterDesc(i, &input);
				if (FAILED(status))
					return status;
				if (!input.SemanticName)
					return E_INVALIDARG;
				UINT slot = 0;
				while (slot < std::size(names) && (_stricmp(input.SemanticName, names[slot]) || input.SemanticIndex != indices[slot]))
					++slot;
				if (slot == std::size(names) || (seen & (1u << slot)) != 0 ||
					input.ComponentType != D3D_REGISTER_COMPONENT_FLOAT32 || input.Mask != (slot == 1 ? 3 : 15) ||
					input.SystemValueType != D3D_NAME_UNDEFINED || input.Stream != 0)
					return E_INVALIDARG;
				seen |= 1u << slot;
			}
			signature.copy_from(blob);
			return S_OK;
		});
	if (FAILED(result)) {
		logger::error("Grass input signature unavailable: 0x{:08X}", static_cast<uint32_t>(result));
		DX::ThrowIfFailed(result);
	}
}

ID3D11InputLayout* GrassBucketRenderer::Impl::Layout(uint64_t descriptor)
{
	if (auto found = layouts.find(descriptor); found != layouts.end())
		return found->second.get();
	if (!ValidMeshDescriptor(descriptor))
		return nullptr;
	auto desc = std::bit_cast<RE::BSGraphics::VertexDesc>(descriptor);
	using Vertex = RE::BSGraphics::Vertex;
	const bool fullPosition = desc.HasFlag(Vertex::VF_FULLPREC) || desc.GetAttributeOffset(Vertex::VA_TEXCOORD0) >= 16;
	CompileSignature();
	std::array<D3D11_INPUT_ELEMENT_DESC, 8> elements{};
	elements[0] = { "POSITION", 0, fullPosition ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
	elements[1] = { "TEXCOORD", 0, DXGI_FORMAT_R16G16_FLOAT, 0, desc.GetAttributeOffset(Vertex::VA_TEXCOORD0), D3D11_INPUT_PER_VERTEX_DATA, 0 };
	elements[2] = { "NORMAL", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, desc.GetAttributeOffset(Vertex::VA_NORMAL), D3D11_INPUT_PER_VERTEX_DATA, 0 };
	elements[3] = { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, desc.GetAttributeOffset(Vertex::VA_COLOR), D3D11_INPUT_PER_VERTEX_DATA, 0 };
	for (UINT i = 0; i < 4; ++i) elements[4 + i] = { "TEXCOORD", 4 + i, DXGI_FORMAT_R32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 };
	winrt::com_ptr<ID3D11InputLayout> result;
	const auto status = globals::d3d::device->CreateInputLayout(elements.data(), UINT(elements.size()), signature->GetBufferPointer(), signature->GetBufferSize(), result.put());
	if (FAILED(status)) {
		layouts.emplace(descriptor, winrt::com_ptr<ID3D11InputLayout>{});
		logger::warn("Grass vertex layout {:X} unavailable; retaining compatible meshes: {:08X}", descriptor, uint32_t(status));
		return nullptr;
	}
	Util::SetResourceName(result.get(), "GrassOptimizations::InputLayout");
	auto raw = result.get();
	layouts.emplace(descriptor, std::move(result));
	return raw;
}

void GrassBucketRenderer::Impl::UpdateLODDemand(const GrassPolicy::Settings& settings)
{
	try {
		const uint32_t mode = settings.Enabled && settings.EnableMeshLOD && !failed && globals::features::grassOptimizations.loaded ?
		                          (settings.EnableMidLOD ? 1u : 0u) | (settings.EnableFarLOD ? 2u : 0u) :
		                          0u;
		std::shared_lock lock(captureMutex);
		const auto revision = residentRevision;
		if (lodRevision == revision && lodMode == mode)
			return;
		std::set<LODKey, std::less<>> demand;
		if (mode)
			for (const auto& [identity, source] : residents) {
				if (source.model.empty() || !source.texture || !source.lifetime->alive.load(std::memory_order_acquire) ||
					source.generation != source.lifetime->generation.load(std::memory_order_acquire))
					continue;
				demand.insert({ source.model, source.descriptor, source.texture, 0 });
				if (mode & 2u)
					demand.insert({ source.model, source.descriptor, source.texture, 1 });
			}
		lock.unlock();
		lodMeshes.SetDemand(std::move(demand));
		CancelRetiredLODLoads();
		lodRevision = revision;
		lodMode = mode;
	} catch (const std::bad_alloc&) {
		// Optional LOD demand must not disable culling when its allocation fails.
		lodMeshes.Clear();
		CancelRetiredLODLoads();
		lodRevision = UINT64_MAX;
		logger::warn("Grass LOD demand allocation failed; released cached meshes");
	}
}

void GrassBucketRenderer::Impl::CancelRetiredLODLoads()
{
	for (const auto& load : lodLoads)
		if (!lodMeshes.Requested(load->key))
			load->cancelled.store(true, std::memory_order_relaxed);
}

void GrassBucketRenderer::Impl::RequestLODMesh(const LODLookup& key)
{
	if (lodRequestFailureFrame && uint32_t(frame - *lodRequestFailureFrame) < kLODRequestRetryFrames)
		return;
	const auto requested = lodMeshes.Requested(key);
	if (!requested || lodMeshes.Find(key) || lodLoads.size() >= kMaxLODLoads)
		return;
	for (const auto& load : lodLoads)
		if (!load->cancelled.load(std::memory_order_relaxed) && load->key.Lookup() == key)
			return;
	try {
		lodLoads.reserve(kMaxLODLoads);
		auto load = std::make_unique<LODLoad>(*requested);
		if (!lodWorker)
			lodWorker = std::make_unique<BS::thread_pool<>>(1);
		load->result = lodWorker->submit_task([job = load.get()] {
			return !job->cancelled.load(std::memory_order_relaxed) && LoadLODMesh(job->key, job->mesh);
		});
		// Reserved storage keeps the worker's owner alive even under allocation pressure.
		lodLoads.push_back(std::move(load));
		lodRequestFailureFrame.reset();
	} catch (const std::exception& error) {
		lodRequestFailureFrame = frame;
		logger::warn("Grass LOD request unavailable; retaining full detail: {}", error.what());
	}
}

void GrassBucketRenderer::Impl::PollLODLoads()
{
	for (auto it = lodLoads.begin(); it != lodLoads.end();) {
		auto& load = **it;
		if (!load.completed) {
			if (load.result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
				++it;
				continue;
			}
			load.completed = true;
			try {
				load.usable = load.result.get();
			} catch (const std::exception& error) {
				logger::warn("Grass LOD load failed for {} tier {}: {}", load.key.model, load.key.tier, error.what());
			} catch (...) {
				logger::warn("Grass LOD load failed for {} tier {} with an unknown exception", load.key.model, load.key.tier);
			}
		}
		if (!load.cancelled.load(std::memory_order_relaxed) && lodMeshes.Requested(load.key)) {
			try {
				if (!load.usable)
					load.mesh = {};
				lodMeshes.Publish(load.key, std::move(load.mesh));
			} catch (const std::bad_alloc&) {
				if (!load.publishFailed)
					logger::warn("Grass LOD publication deferred under memory pressure");
				load.publishFailed = true;
				++it;
				continue;
			}
		}
		it = lodLoads.erase(it);
	}
}

std::array<const Mesh*, 2> GrassBucketRenderer::Impl::LODMeshes(const Source& source)
{
	const auto find = [&](uint32_t tier) -> const Mesh* {
		const LODLookup key{ source.model, source.descriptor, reinterpret_cast<uintptr_t>(source.texture.get()), tier };
		const auto mesh = lodMeshes.Find(key);
		if (!mesh)
			RequestLODMesh(key);
		return mesh;
	};
	const auto compatible = [&](const Mesh* mesh) {
		// LOD geometry uses the source material; its authored texture object need not match.
		return mesh && mesh->vertices && mesh->indices && source.texture &&
		       source.texture.get() == source.property->GetBaseTexture();
	};
	const Mesh* midMesh = frameSettings.EnableMidLOD ? find(0) : nullptr;
	const Mesh* farMesh = frameSettings.EnableFarLOD ? find(1) : nullptr;
	bool farValid = compatible(farMesh);
	if (frameSettings.EnableFarLOD && farMesh && !farValid && !frameSettings.EnableMidLOD) {
		midMesh = find(0);
		farValid = compatible(farMesh);
	}
	if (!compatible(midMesh))
		midMesh = nullptr;
	if (!farValid)
		farMesh = midMesh;
	// Cache entries remain stable throughout render-thread plan preparation.
	return { frameSettings.EnableMidLOD ? midMesh : nullptr, frameSettings.EnableFarLOD ? farMesh : nullptr };
}

bool GrassBucketRenderer::Impl::LoadLODMesh(const LODKey& key, Mesh& mesh)
{
	const auto path = "LOD\\Grass\\" + std::filesystem::path(key.model).stem().string() + (key.tier ? "_LOD1.nif" : "_LOD0.nif");
	RE::BSModelDB::DBTraits::ArgsType args{};
	args.unk8 = false;
	args.unkA = false;
	args.postProcess = false;
	if (RE::BSModelDB::Demand(path.c_str(), mesh.owner, args) != RE::BSResource::ErrorCode::kNone || !mesh.owner)
		return false;
	auto shape = SingleShape(mesh.owner.get());
	if (!shape)
		return false;
	auto& geometry = shape->GetGeometryRuntimeData();
	if (!geometry.rendererData)
		return false;
	mesh.descriptor = std::bit_cast<uint64_t>(geometry.vertexDesc) | 0x8000000000000080ull;
	if (!ValidMeshDescriptor(mesh.descriptor))
		return false;
	mesh.indexCount = shape->GetTrishapeRuntimeData().triangleCount * 3;
	const auto bound = shape->GetModelData().modelBound;
	if (!mesh.indexCount || !Finite(bound.center) || !std::isfinite(bound.radius) || bound.radius <= 0)
		return false;
	mesh.radius = bound.center.Length() + bound.radius;
	mesh.coverageRadius = bound.radius;
	mesh.canopyHeight = GrassLighting::GetCanopyHeight(bound.center.z, bound.radius);
	mesh.farLOD = key.tier == 1;
	if (!std::isfinite(mesh.radius))
		return false;
	mesh.vertices.copy_from(reinterpret_cast<ID3D11Buffer*>(geometry.rendererData->vertexBuffer));
	mesh.indices.copy_from(reinterpret_cast<ID3D11Buffer*>(geometry.rendererData->indexBuffer));
	if (!mesh.vertices || !mesh.indices)
		return false;
	D3D11_BUFFER_DESC vertices{}, indices{};
	mesh.vertices->GetDesc(&vertices);
	mesh.indices->GetDesc(&indices);
	const auto stride = GrassPolicy::MeshStride(mesh.descriptor);
	if (!stride || !(vertices.BindFlags & D3D11_BIND_VERTEX_BUFFER) || !(indices.BindFlags & D3D11_BIND_INDEX_BUFFER) ||
		uint64_t(stride) * shape->GetTrishapeRuntimeData().vertexCount > vertices.ByteWidth ||
		uint64_t(mesh.indexCount) * 2 > indices.ByteWidth)
		return false;
	return true;
}

bool GrassBucketRenderer::Impl::HasBatchShader() const
{
	auto state = globals::state;
	if (!globals::features::grassOptimizations.loaded || !globals::shaderCache->IsEnabled() || !globals::shaderCache->IsEnableRequested() ||
		!state->currentShader || state->currentShader->shaderType.get() != RE::BSShader::Type::Grass || !globals::game::currentVertexShader)
		return false;
	const auto shader = globals::shaderCache->GetVertexShaderIfCached(*state->currentShader, state->modifiedVertexDescriptor);
	if (!shader || shader != *globals::game::currentVertexShader)
		return false;
	winrt::com_ptr<ID3D11VertexShader> bound;
	context->VSGetShader(bound.put(), nullptr, nullptr);
	return bound.get() == reinterpret_cast<ID3D11VertexShader*>(shader->shader);
}

bool GrassBucketRenderer::Impl::PrepareDrawShaders()
{
	if (drawShadersChecked)
		return drawShadersReady;
	drawShadersChecked = true;
	const auto revision = globals::shaderCache->GetGraphicsShaderRevision();
	const auto collisionFlag = !frameCollisionEnabled ? uint32_t(SIE::ShaderCache::GrassShaderFlags::NoCollision) :
	                           frameCollisionBasic    ? uint32_t(SIE::ShaderCache::GrassShaderFlags::BasicCollision) :
	                                                    0u;
	if (drawShadersReady && drawShaderRevision == revision && drawCollisionFlag == collisionFlag)
		return true;
	drawShadersReady = false;
	bool ready = true;
	// Admit a frame only after both output layouts are available; no draw may switch to native later.
	for (size_t index = 0; index < drawVertexShaders.size(); ++index) {
		drawVertexShaders[index] = globals::shaderCache->RetainVertexShader(*currentNativeShader,
			SIE::ShaderCache::GrassDrawVertexDescriptors[index] | collisionFlag);
		ready &= bool(drawVertexShaders[index]);
	}
	for (size_t index = 0; index < drawPixelShaders.size(); ++index) {
		drawPixelShaders[index] = globals::shaderCache->RetainPixelShader(*currentNativeShader,
			SIE::ShaderCache::GetGrassDrawPixelDescriptors()[index]);
		ready &= bool(drawPixelShaders[index]);
	}
	drawShaderRevision = revision;
	drawCollisionFlag = collisionFlag;
	return drawShadersReady = ready && revision == globals::shaderCache->GetGraphicsShaderRevision();
}

void GrassBucketRenderer::Impl::CullSlices(Bucket& bucket, float radius, uint32_t eyes, const GrassPolicy::CostCullLimits& limits, uint32_t& instances)
{
	frustumData = {};
	const float placementPadding = GrassPlacement::BoundsPadding();
	std::array<GrassFrustum::Planes, 2> planeSets{};
	bool planesValid = geometryCPUValid;
	for (uint32_t eye = 0; eye < eyes && planesValid; ++eye) {
		GrassFrustum::Matrix matrix{};
		std::copy_n(geometryCPU.begin() + eye * 16, 16, matrix.begin());
		GrassFrustum::Matrix world{}, camera{}, unjittered{};
		std::copy_n(geometryCPU.begin() + (eyes == 2 ? 64 : 32) + eye * 16, 16, world.begin());
		std::memcpy(camera.data(), &globals::game::frameBufferCached.GetCameraViewProj(eye), sizeof(camera));
		std::memcpy(unjittered.data(), &globals::game::frameBufferCached.GetCameraViewProjUnjittered(eye), sizeof(unjittered));
		matrix = GrassFrustum::SelectProjection(matrix, world, camera, unjittered);
		const auto planes = GrassFrustum::Extract(matrix);
		if (!planes) {
			planesValid = false;
			break;
		}
		planeSets[eye] = *planes;
		std::copy(planes->begin(), planes->end(), frustumData.planes.begin() + eye * 6);
	}
	frustumData.valid = planesValid;

	cullingSlices.clear();
	instances = 0;
	const size_t windOffset = GrassPolicy::WindVectorOffset(eyes == 2), scaleOffset = eyes == 2 ? 148 : 84;
	CacheCullBounds(bucket, radius, { currentOrigin.x, currentOrigin.y, currentOrigin.z },
		{ geometryCPU[scaleOffset], geometryCPU[scaleOffset + 1], geometryCPU[scaleOffset + 2] }, spatialSortBudget);
	GrassCulling::Query query;
	query.eyes = eyes;
	query.planes = planeSets;
	query.frustum = planesValid && frameSettings.FrustumCulling;
	query.pixelSize = planesValid && frameSettings.DensityReduction;
	query.placement = placementPadding;
	query.wind = .4f * std::abs(geometryCPU[windOffset + 2]) * std::hypot(geometryCPU[windOffset], geometryCPU[windOffset + 1]);
	query.collisionDistance = frameCollisionEnabled ? frameSettings.CollisionDistance : 0;
	query.collisionStrength = frameCollisionStrength;
	query.distance = limits.distance;
	query.minimumPixels = limits.minimumPixels;
	query.costMinimumPixels = limits.costMinimumPixels;
	query.costRampEnd = limits.rampEnd;
	for (uint32_t eye = 0; eye < eyes; ++eye) {
		std::copy_n(geometryCPU.begin() + (eyes == 2 ? 64 : 32) + eye * 16, 16, query.world[eye].begin());
		if (query.pixelSize && std::ranges::all_of(query.world[eye], [](float value) { return std::isfinite(value); })) {
			GrassFrustum::Matrix projection;
			std::copy_n(geometryCPU.begin() + eye * 16, 16, projection.begin());
			query.pixels[eye] = GrassFrustum::PreparePixelProjection(projection, frameHeight);
		}
	}
	if (bucket.instances <= 2048 &&
		!frameSettings.EnableMeshLOD && !bucket.smallCullingFailed) {
		try {
			GrassCulling::Hierarchy::Key key{ std::bit_cast<uint32_t>(radius) };
			const std::array<float, 3> origin{ currentOrigin.x, currentOrigin.y, currentOrigin.z };
			const std::array<float, 3> scale{ geometryCPU[scaleOffset], geometryCPU[scaleOffset + 1], geometryCPU[scaleOffset + 2] };
			for (size_t axis = 0; axis < 3; ++axis) {
				key[axis + 1] = std::bit_cast<uint32_t>(origin[axis]);
				key[axis + 4] = std::bit_cast<uint32_t>(scale[axis]);
			}
			bucket.smallCulling.Update(key, (bucket.instances + 63) / 64,
				[&](size_t chunk) { return SmallCullBounds(bucket, chunk, radius, origin, scale); });
			bool visible = false;
			bucket.smallCulling.Cull(query, [&](size_t, size_t, bool keep) { visible |= keep; });
			if (!visible)
				return;
		} catch (const std::bad_alloc&) {
			bucket.smallCulling = {};
			bucket.smallCullingFailed = true;
			logger::warn("Grass small-bucket preflight unavailable; retaining regular culling");
		}
	}

	const auto reject = [&](const SliceRun& run) {
		(void)run;
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (diagnostics.load(std::memory_order_relaxed)) {
			coarseRejectedSlices += run.lastGroup - run.firstGroup + 1;
			coarseRejectedInstances += run.count;
		}
#endif
	};
	const auto appendSlice = [&](uint32_t record, uint32_t count, const std::array<float, 4>& originFade, float delta) {
		if (!cullingSlices.empty() && cullingSlices.back().first + cullingSlices.back().count == record &&
			cullingSlices.back().originFade == originFade && cullingSlices.back().previousPlacementDelta == delta) {
			cullingSlices.back().count += count;
			cullingSlices.back().end += count;
		} else
			cullingSlices.push_back({ record, count, instances + count, delta, originFade });
		instances += count;
	};
	bucket.culling.Cull(query, [&](size_t first, size_t end, bool visible) {
		for (size_t index = first; index < end; ++index) {
			const auto& run = bucket.runs[index];
			if (!visible) {
				reject(run);
				continue;
			}
			const auto& source = bucket.sources[run.source];
			const auto fade = source.groups[run.firstGroup].fade;
			if (placementPadding == 0) {
				appendSlice(run.record, run.count, { source.origin.x, source.origin.y, source.origin.z, fade }, 0);
			} else {
				uint32_t record = run.record;
				for (size_t groupIndex = run.firstGroup; groupIndex <= run.lastGroup; ++groupIndex) {
					const auto& group = source.groups[groupIndex];
					const auto placement = GrassPlacement::GetOffsets(group.identity);
					const std::array<float, 4> originFade{ source.origin.x, source.origin.y, source.origin.z + placement[0], fade };
					const float delta = placement[1] - placement[0];
					appendSlice(record, group.count, originFade, delta);
					record += group.count;
				}
			}
		}
	});
}

bool GrassBucketRenderer::Impl::MainDepthBound() const
{
	winrt::com_ptr<ID3D11DepthStencilView> depth;
	context->OMGetRenderTargets(0, nullptr, depth.put());
	if (!depth)
		return false;
	winrt::com_ptr<ID3D11Resource> target;
	depth->GetResource(target.put());
	const auto main = globals::game::renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].texture;
	return target.get() == reinterpret_cast<ID3D11Resource*>(main);
}

bool GrassBucketRenderer::Impl::HasBatchDrawState() const
{
	return !failed && frameSettings.Enabled && HasBatchShader() && MainDepthBound();
}

void GrassBucketRenderer::Impl::CopyGeometryConstants()
{
	geometryCPUValid = false;
	if (!globals::game::currentVertexShader)
		return;
	if (auto shader = *globals::game::currentVertexShader; shader && shader->constantBuffers[2].data) {
		std::memcpy(geometryCPU.data(), shader->constantBuffers[2].data, globals::game::isVR ? 608 : 352);
		geometryCPUValid = true;
	}
}

void GrassBucketRenderer::Impl::EnsureNativeGeometry()
{
	if (!deferredGeometry.pass || globals::state->currentShader != deferredGeometry.shader)
		return;
	const auto deferred = std::exchange(deferredGeometry, {});
	deferred.setup(deferred.shader, deferred.pass, deferred.flags);
	deferred.prepareDrawState(deferred.pass);
	Hooks::CommitGrassDrawState();
}

void GrassBucketRenderer::Impl::RestoreCurrentGeometry()
{
	if (!currentSetupPass || !currentSetup || !currentNativeWindTimer)
		return;
	GrassRuntime::PrepareGeometryWithoutAdvancingWind(currentNativeShader, currentSetupPass,
		currentSetupFlags, currentSetup, globals::game::isVR, currentNativeWindTimer);
	CopyGeometryConstants();
}

void GrassBucketRenderer::Impl::PrepareCulling(RE::BSRenderPass* pass, RE::BSShader* shader, uint32_t flags, GrassRuntime::SetupGeometry setup)
{
	if (cullingPrepared || !setup || !currentNativeWindTimer || !HasBatchDrawState() || !PrepareDrawShaders())
		return;
	D3D11_VIEWPORT viewport{};
	UINT count = 1;
	context->RSGetViewports(&count, &viewport);
	if (count != 1 || !std::isfinite(viewport.Height) || viewport.Height <= 0)
		return;
	const auto* shadow = globals::game::shadowState;
	const float nativeAlphaReference = !shadow ? 0.0f : globals::game::isVR ? (shadow->GetVRRuntimeData().alphaTestEnabled ? shadow->GetVRRuntimeData().alphaTestRef : 0.0f) :
	                                                                          (shadow->GetRuntimeData().alphaTestEnabled ? shadow->GetRuntimeData().alphaTestRef : 0.0f);
	frameHeight = viewport.Height;
	if (globals::game::isVR) {
		winrt::com_ptr<ID3D11Buffer> stereo;
		UINT first = 0, constants = 0;
		context->VSGetConstantBuffers1(13, 1, stereo.put(), &first, &constants);
		D3D11_BUFFER_DESC desc{};
		if (stereo)
			stereo->GetDesc(&desc);
		if (!stereo || constants * 16 < 48 || uint64_t(first) * 16 + 48 > desc.ByteWidth)
			return;
	}
	frameSlices.clear();
	const auto savedOrigin = currentOrigin;
	const auto savedGeometry = geometryCPU;
	const bool savedGeometryValid = geometryCPUValid;
	bool nativeGeometryChanged = false;
	{
		const SKSE::stl::scope_exit restore([&]() noexcept {
			if (nativeGeometryChanged)
				RestoreCurrentGeometry();
			else {
				geometryCPU = savedGeometry;
				geometryCPUValid = savedGeometryValid;
			}
			currentOrigin = savedOrigin;
		});
		for (auto& bucket : buckets) {
			bucket.plan.Retire();
			if (bucket.sources.empty())
				continue;
			{
				// Removal hooks must wait until native setup finishes reading the representative.
				const GrassRuntime::GroupReadLock groupsLock;
				std::scoped_lock lock(captureMutex);
				auto& source = bucket.sources.front();
				if (!source.queue || source.queue->queuedFrame != frame)
					continue;
				if (!MatchesQueuedSources(bucket)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
					if (diagnostics.load(std::memory_order_relaxed))
						RejectDraw(DrawRejection::QueueMembership);
#endif
					continue;
				}
				RE::BSMultiStreamInstanceTriShape* representative = source.identity;
				if (source.queue && source.queue->queuedFrame == frame)
					representative = source.queue->representative.load(std::memory_order_acquire);
				const auto member = std::find_if(bucket.sources.begin(), bucket.sources.end(), [&](const Source& item) {
					return item.identity == representative && item.lifetime->alive.load(std::memory_order_acquire) &&
					       item.generation == item.lifetime->generation.load(std::memory_order_acquire) && CurrentGeometry(item) && CurrentContract(item) && CurrentGroups(item);
				});
				if (member == bucket.sources.end() || member->lights.size() > UINT8_MAX)
					continue;
				auto prototype = *pass;
				prototype.geometry = representative;
				prototype.shaderProperty = member->property.get();
				prototype.sceneLights = member->lights.empty() ? nullptr : member->lights.data();
				prototype.numLights = uint8_t(member->lights.size());
				MakeNativeVisibleLocked(representative);
				const bool reuseCurrent = savedGeometryValid && pass == currentSetupPass && shader == currentNativeShader && flags == currentSetupFlags &&
				                          pass->geometry == representative && pass->shaderProperty == member->property.get() &&
				                          pass->numLights == member->lights.size() &&
				                          (member->lights.empty() || (pass->sceneLights && std::equal(member->lights.begin(), member->lights.end(), pass->sceneLights)));
				if (reuseCurrent) {
					geometryCPU = savedGeometry;
					geometryCPUValid = true;
				} else {
					nativeGeometryChanged = true;
					GrassRuntime::PrepareGeometryWithoutAdvancingWind(shader, &prototype, flags, setup, globals::game::isVR);
					CopyGeometryConstants();
				}
				bucket.plan.params.alphaThreshold = AlphaCullThreshold(*member, nativeAlphaReference);
#ifdef DEVBENCH_BRIDGE_ENABLED
				if (!frameAlphaRejection)
					bucket.plan.params.alphaThreshold = 0;
#endif
				currentOrigin = member->origin;
			}
			PrepareBucket(bucket);
		}
	}
	UploadCulling();
	cullingPrepared = true;
#ifdef DEVBENCH_BRIDGE_ENABLED
	telemetryViewport = viewport;
	telemetryViewportCount = count;
#endif
}

bool GrassBucketRenderer::Impl::DrawBucket(Bucket& bucket, Outcome& outcome)
{
	const auto ownership = bucket.outcomes.MainOutcome();
	if (ownership == Outcome::Native || !bucket.plan.prepared || !drawShadersReady)
		return false;
	const auto& saved = bucket.plan.geometry;
	if (!ownership) {
		if (!HasBatchDrawState())
			return false;
		const GrassRuntime::GroupReadLock groupsLock;
		std::shared_lock lock(captureMutex);
		for (const auto& source : bucket.sources)
			if (!source.lifetime->alive.load(std::memory_order_acquire) ||
				source.generation != source.lifetime->generation.load(std::memory_order_acquire) || !CurrentGroups(source))
				return false;
	}
	if (!bucket.plan.empty)
		ValidateAlphaCulling(bucket);
	if (!ownership) {
		bucket.plan.setupShader = currentNativeShader;
		bucket.plan.setupShape = current;
		bucket.plan.setupFlags = currentSetupFlags;
	}
	// Once submitted, owned buffers and constants finish the frame without rereading native groups.
	outcome = Outcome::Batched;
	bucket.outcomes.CommitMain(outcome);
	if (!bucket.plan.empty) {
		EmitDraws(bucket);
		bucket.sources.front().queue->windHistory.Commit(frame, saved[GrassPolicy::WindVectorOffset(globals::game::isVR) + 3]);
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (diagnostics.load(std::memory_order_relaxed)) {
		++batches;
		++reusedCullingDraws;
		combinedSources += bucket.sources.size();
		combinedInstances += bucket.instances;
	}
#endif
	return true;
}

bool GrassBucketRenderer::Impl::PrepareBucket(Bucket& bucket)
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (diagnostics.load(std::memory_order_relaxed))
		++drawAttempts;
#	define GRASS_DRAW_REJECT(reason) (diagnostics.load(std::memory_order_relaxed) ? RejectDraw(DrawRejection::reason) : void(), false)
#else
#	define GRASS_DRAW_REJECT(reason) false
#endif
	if (failed || !frameSettings.Enabled || bucket.sources.empty())
		return GRASS_DRAW_REJECT(Shader);
	uint64_t sliceCount = 0;
	for (const auto& source : bucket.sources)
		sliceCount += source.groups.size();
	if (!GrassPolicy::BatchCapacityValid(bucket.instances, sliceCount))
		return GRASS_DRAW_REJECT(Capacity);

	for (const auto& source : bucket.sources) {
		if (!source.lifetime->alive.load(std::memory_order_acquire))
			return GRASS_DRAW_REJECT(Destroyed);
		if (source.generation != source.lifetime->generation.load(std::memory_order_acquire))
			return GRASS_DRAW_REJECT(Regenerated);
	}

	auto& representative = bucket.sources.front();
	std::array<Mesh, 3> meshes;
	meshes[0].vertices = representative.vertices;
	meshes[0].indices = representative.indices;
	meshes[0].descriptor = representative.descriptor;
	meshes[0].indexCount = representative.triangles * 3;
	meshes[0].canopyHeight = GrassLighting::GetCanopyHeight(representative.bound.center.z, representative.bound.radius);
	std::array<winrt::com_ptr<ID3D11InputLayout>, 3> meshLayouts;
	meshLayouts[0].copy_from(Layout(representative.descriptor));
	if (!meshLayouts[0])
		return GRASS_DRAW_REJECT(Layout);
	float radius = representative.bound.radius;
	if (frameSettings.EnableMeshLOD && !representative.model.empty()) {
		const auto lod = LODMeshes(representative);
		for (size_t tier = 1; tier < meshes.size(); ++tier) {
			if (lod[tier - 1]) {
				meshLayouts[tier].copy_from(Layout(lod[tier - 1]->descriptor));
				if (!meshLayouts[tier])
					continue;
				meshes[tier] = *lod[tier - 1];
				radius = std::max(radius, meshes[tier].radius + representative.bound.center.Length());
			}
		}
	}
	const uint32_t eyes = globals::game::isVR ? 2 : 1;
	if (!geometryCPUValid)
		return GRASS_DRAW_REJECT(GeometryConstants);
	const size_t wind = GrassPolicy::WindVectorOffset(eyes == 2);
	if (!std::isfinite(geometryCPU[wind + 3]))
		return GRASS_DRAW_REJECT(GeometryConstants);
	// Every pass reuses the last rendered batch phase, never a representative's native history.
	geometryCPU[wind + 7] = representative.queue->windHistory.Previous(frame, geometryCPU[wind + 3]);
	const std::array<float, 4> meshWeights{ GrassPolicy::MeshWeight(meshes[0].indexCount),
		GrassPolicy::MeshWeight(meshes[1].indexCount), GrassPolicy::MeshWeight(meshes[2].indexCount), 1 };
	const std::array<bool, 3> enabledTiers{ true, meshes[1].vertices && meshes[1].indices, meshes[2].vertices && meshes[2].indices };
	const bool farPolicy = frameSettings.FarLODOptimization && meshes[2].farLOD;
	const float renderDistance = frameSettings.RenderDistanceOverride > 0 ? frameSettings.RenderDistanceOverride : nativeRenderDistance;
	const auto limits = GrassPolicy::MakeCostCullLimits(renderDistance, frameSettings.MinPixelSize, frameSettings.FarLODMinPixelSize,
		meshWeights, enabledTiers, farPolicy, frameSettings.MeshCostBias, frameSettings.CostBiasStartDistance);
	uint32_t prefix = 0;
	CullSlices(bucket, radius, eyes, limits, prefix);
	bucket.plan.geometry = geometryCPU;
	const uint32_t tiers = meshes[2].vertices ? 3u : meshes[1].vertices ? 2u :
	                                                                      1u;
	// Each candidate can occupy at most one slot in each eye/LOD bin.
	if (!EnsureResult(bucket, prefix, eyes * tiers))
		return GRASS_DRAW_REJECT(Capacity);
	if (cullingSlices.empty()) {
		bucket.plan.empty = true;
		bucket.plan.prepared = true;
		return true;
	}

	if (!EnsureRecords(bucket))
		return GRASS_DRAW_REJECT(Capacity);
	Parameters params{ prefix, uint32_t(cullingSlices.size()), bucket.result.capacity, eyes,
		frameSettings.FrustumCulling, frameSettings.DensityReduction,
		enabledTiers[1] ? 1u : 0u, enabledTiers[2] ? 1u : 0u,
		frameSettings.MinPixelSize, frameSettings.FullDetailPixelSize, frameSettings.MinDensity, frameSettings.MeshLODBandPixels,
		frameSettings.MidLODPixelSize, frameSettings.FarLODPixelSize, frameSettings.OcclusionBias, frameHeight,
		{ currentOrigin.x, currentOrigin.y, currentOrigin.z, 0 },
		{ representative.bound.center.x, representative.bound.center.y, representative.bound.center.z, radius },
		0, 0, 0, frameCollisionEnabled ? 1u : 0u, {},
		frameSettings.MeshCostBias, frameSettings.CostBiasStartDistance, frameSettings.InvisibleFadeCull,
		renderDistance,
		frameSettings.EdgeFadeStart, frameSettings.SimpleShadingPixelSize, representative.bound.radius,
		0, frameSettings.RenderDistanceOverride > 0 ? 1u : 0u, frameSettings.CollisionDistance };
	params.indexCounts = { meshes[0].indexCount, meshes[1].indexCount, meshes[2].indexCount, 0 };
	params.meshWeights = meshWeights;
	params.collisionStrength = frameCollisionStrength;
	params.refineHiZ = frameSettings.RefineHiZ;
	params.occlusionTightness = frameSettings.OcclusionTightness;
	params.alphaThreshold = bucket.plan.params.alphaThreshold;
	params.farPolicy = farPolicy;
	params.proportionalFade = frameSettings.ProportionalDensityFade;
	params.farDensity = { frameSettings.FarLODMinPixelSize, frameSettings.FarLODMinDensity, frameSettings.FarLODMaxDensity,
		GrassPolicy::BillboardCoverageScale(representative.bound.radius, meshes[2].coverageRadius, frameSettings.FarLODCoverageBias) };
	if (cullingSlices.size() > GrassPolicy::kMaxFrameSlices - frameSlices.size())
		return GRASS_DRAW_REJECT(Capacity);
	params.sliceOffset = uint32_t(frameSlices.size());
	frameSlices.insert(frameSlices.end(), cullingSlices.begin(), cullingSlices.end());
	bucket.plan.params = params;
	bucket.plan.geometry = geometryCPU;
	bucket.plan.frustum = frustumData;
	bucket.plan.meshes = std::move(meshes);
	bucket.plan.layouts = std::move(meshLayouts);
	bucket.plan.prepared = true;
	return true;
#undef GRASS_DRAW_REJECT
}

void GrassBucketRenderer::Impl::UploadCulling()
{
	cullingBuckets.clear();
	framePackedSurvivors = std::ranges::all_of(frameSlices,
		[](const Slice& slice) { return std::isfinite(slice.originFade[3]) && slice.originFade[3] >= 0 && slice.originFade[3] <= 1; });
	uint32_t recordBudget = GrassPolicy::kRecordMaintenanceBytes;
	PrepareRecordPool(recordBudget);
	if (!recordTransfer)
		UploadRecords(recordBudget);
	uint64_t candidateIndexWork = 0, survivors = 0, groups = 0;
	for (auto& bucket : buckets)
		if (bucket.plan.prepared && !bucket.plan.empty) {
			if (!recordPool || !bucket.records || bucket.records->base == UINT32_MAX || !bucket.dirtyRecords.Empty()) {
				bucket.plan.prepared = false;
				continue;
			}
			auto& plan = bucket.plan;
			plan.slot = uint32_t(cullingBuckets.size());
			plan.outputBase = uint32_t(survivors);
			plan.argsBase = plan.slot * kCullArgumentBytes;
			plan.dispatchStart = uint32_t(groups);
			survivors += uint64_t(bucket.result.capacity) * bucket.result.slots;
			groups += (plan.params.instances + 63) / 64;
			if (survivors * GrassPolicy::kSurvivorBytes > GrassPolicy::kMaxCullResultBytes ||
				groups > uint64_t(D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION) * D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION ||
				cullingBuckets.size() >= GrassPolicy::kMaxFrameSources)
				throw std::length_error("Grass combined dispatch exceeds its bounded capacity");
			cullingBuckets.push_back(&bucket);
			const auto& params = plan.params;
			candidateIndexWork = GrassHiZPolicy::AddCandidateIndexWork(candidateIndexWork,
				params.instances, params.eyes, *std::max_element(params.indexCounts.begin(), params.indexCounts.end()));
		}
	const auto slots = uint32_t(cullingBuckets.size());
	if (!slots)
		return;
	PrepareCullBuffers(uint32_t(survivors), slots * kCullArgumentBytes);
	if (!table || table->desc.ByteWidth < frameSlices.size() * sizeof(Slice))
		table = Structured<Slice>(std::bit_ceil(uint32_t(frameSlices.size())), false, true, "GrassOptimizations::FrameSlices");
	Upload(context.get(), *table, frameSlices.data(), frameSlices.size() * sizeof(Slice));
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (diagnostics.load(std::memory_order_relaxed))
		++cullingUploadMaps;
#endif
	const bool useHiZ = frameSettings.EnableOcclusionCulling && hiZ.Build(context.get(), frame, candidateIndexWork);
	const uint32_t pages = (slots + kSlotsPerPage - 1) / kSlotsPerPage;
	while (frameConstants.size() < pages)
		frameConstants.push_back(std::make_unique<Buffer>(ConstantBufferDesc(kSlotsPerPage * kFrameSlotBytes), nullptr, "GrassOptimizations::FrameConstants"));
	for (uint32_t page = 0; page < pages; ++page) {
		D3D11_MAPPED_SUBRESOURCE mapped{};
		DX::ThrowIfFailed(context->Map(frameConstants[page]->resource.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));

#ifdef DEVBENCH_BRIDGE_ENABLED
		if (diagnostics.load(std::memory_order_relaxed))
			++cullingUploadMaps;
#endif
		const SKSE::stl::scope_exit unmap([&]() noexcept { context->Unmap(frameConstants[page]->resource.get(), 0); });
		const auto end = std::min(slots, (page + 1) * kSlotsPerPage);
		for (uint32_t slot = page * kSlotsPerPage; slot < end; ++slot) {
			auto& plan = cullingBuckets[slot]->plan;
			auto& params = plan.params;
			params.padding = framePackedSurvivors ? 1u : 0u;
			if (useHiZ) {
				params.depthWidth = hiZ.Width();
				params.depthHeight = hiZ.Height();
				params.depthMips = hiZ.Mips();
				params.depthScale = hiZ.Scale();
				params.depthScale[2] = hiZ.DepthViewportSlack();
				params.projectionModes = 0;
				for (uint32_t eye = 0; eye < params.eyes; ++eye) {
					const auto projection = GrassOcclusionPolicy::ClassifyProjection(
						std::span<const float, 16>{ plan.geometry.data() + eye * 16, 16 });
					params.projectionModes |= uint32_t(projection.mode) << (eye * 2);
					params.projectionAsymptote[eye] = projection.asymptote;
				}
			}
			auto bytes = static_cast<uint8_t*>(mapped.pData) + (plan.slot % kSlotsPerPage) * kFrameSlotBytes;
			std::memset(bytes, 0, kFrameSlotBytes);
			std::memcpy(bytes, plan.geometry.data(), globals::game::isVR ? 608 : 352);
			for (uint32_t tier = 0; tier < 3; ++tier)
				for (uint32_t eye = 0; eye < params.eyes; ++eye) {
					const auto index = tier * params.eyes + eye;
					const uint32_t enabled = 1u | (tier == 2 && plan.meshes[tier].farLOD ? 2u : 0u) |
					                         (cullingBuckets[slot]->RecordStride() == GrassInstancePacking::kStride ? 4u : 0u) | (framePackedSurvivors ? 8u : 0u);
					const DrawConstants draw{ enabled, eye, plan.outputBase + index * params.capacity, frameSettings.CollisionDistance, params.origin, plan.meshes[tier].canopyHeight };
					std::memcpy(bytes + kDrawOffset + index * 256, &draw, sizeof(draw));
				}
		}
	}

	sharedCullInputCPU.clear();
	sharedCullViewCPU.clear();
	sharedCullInputCPU.reserve(slots);
	sharedCullViewCPU.reserve(slots);
	for (const auto* bucket : cullingBuckets) {
		const auto& plan = bucket->plan;
		const auto& params = plan.params;
		CullBucketInput input{ plan.dispatchStart, bucket->records->base, plan.outputBase, plan.argsBase,
			{ params.instances, params.slices, params.capacity, params.sliceOffset }, params.origin, params.bound,
			params.indexCounts, params.meshWeights, params.qualityRadius, params.farDensity[3], params.alphaThreshold,
			params.midEnabled | (params.farEnabled << 1) | (params.farPolicy << 2) |
				(bucket->RecordStride() == GrassInstancePacking::kStride ? 8u : 0u),
			{}, plan.frustum };
		const auto eyes = params.eyes;
		std::copy_n(plan.geometry.begin(), eyes * 16, input.geometry.begin());
		std::copy_n(plan.geometry.begin() + eyes * 32, eyes * 16, input.geometry.begin() + 32);
		const auto wind = GrassPolicy::WindVectorOffset(eyes == 2);
		std::copy_n(plan.geometry.begin() + wind, 4, input.geometry.begin() + 64);
		std::copy_n(plan.geometry.begin() + (eyes == 2 ? 148 : 84), 3, input.geometry.begin() + 68);
		input.geometry[71] = plan.geometry[wind + 7];
		input.geometry[72] = plan.geometry[wind + 11];
		input.geometry[73] = plan.geometry[wind + 15];
		input.geometry[74] = params.projectionAsymptote[0];
		input.geometry[75] = params.projectionAsymptote[1];
		input.frustum.padding[0] = params.projectionModes;
		SharedCullBucketInput compact{};
		std::memcpy(compact.metadata.data(), &input, sizeof(compact.metadata));
		GrassCullView::Shared shared{};
		GrassCullView::Split(input.geometry, input.frustum.planes, shared, compact.view);
		compact.view.valid = input.frustum.valid;
		compact.view.projectionModes = input.frustum.padding[0];
		// A different view remains exact and costs no more than an unshared descriptor.
		if (sharedCullViewCPU.empty() || std::memcmp(&shared, &sharedCullViewCPU.front(), sizeof(shared)) != 0) {
			compact.view.viewIndex = uint32_t(sharedCullViewCPU.size());
			sharedCullViewCPU.push_back(shared);
		}
		sharedCullInputCPU.push_back(compact);
	}
	if (!cullInputs || cullInputs->desc.StructureByteStride != sizeof(SharedCullBucketInput) || cullInputs->desc.ByteWidth < slots * sizeof(SharedCullBucketInput))
		cullInputs = Structured<SharedCullBucketInput>(std::bit_ceil(slots), false, true, "GrassOptimizations::CullBuckets");
	if (!sharedCullViews || sharedCullViews->desc.ByteWidth < sharedCullViewCPU.size() * sizeof(GrassCullView::Shared))
		sharedCullViews = Structured<GrassCullView::Shared>(std::bit_ceil(uint32_t(sharedCullViewCPU.size())), false, true, "GrassOptimizations::SharedCullViews");
	Upload(context.get(), *cullInputs, sharedCullInputCPU.data(), sharedCullInputCPU.size() * sizeof(SharedCullBucketInput));
	Upload(context.get(), *sharedCullViews, sharedCullViewCPU.data(), sharedCullViewCPU.size() * sizeof(GrassCullView::Shared));
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (diagnostics.load(std::memory_order_relaxed))
		++cullingUploadMaps;
#endif
	if (!cullFrameParameters)
		cullFrameParameters = std::make_unique<Buffer>(ConstantBufferDesc(sizeof(Parameters)), nullptr, "GrassOptimizations::CullFrameParameters");
	Upload(context.get(), *cullFrameParameters, &cullingBuckets.front()->plan.params, sizeof(Parameters));
	if (!dispatchParameters)
		dispatchParameters = std::make_unique<Buffer>(ConstantBufferDesc(sizeof(DispatchParameters)), nullptr, "GrassOptimizations::DispatchParameters");
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (diagnostics.load(std::memory_order_relaxed))
		cullingUploadMaps += 2;
	for (const auto* bucket : cullingBuckets) {
		frameWork.candidateInstances += bucket->plan.params.instances;
		frameWork.candidateEyeInstances += uint64_t(bucket->plan.params.instances) * bucket->plan.params.eyes;
	}
	if (diagnostics.load(std::memory_order_relaxed) && frameSettings.EnableOcclusionCulling)
		(useHiZ ? hiZBatches : hiZUnavailable).fetch_add(slots, std::memory_order_relaxed);
#endif
	constexpr UINT zeros[4]{};
	context->ClearUnorderedAccessViewUint(cullBuffers.arguments->uav.get(), zeros);
	RunCulling();
}

void GrassBucketRenderer::Impl::RunCulling(const Bucket* recovery)
{
	std::vector<std::pair<const char*, const char*>> defines{ { "GRASS_SHARED_CULL_VIEW", "1" } };
	auto shader = cullShader.Get(L"Data\\Shaders\\GrassOptimizations\\GrassCullingBatchCS.hlsl", defines, "cs_5_0", "main", "GrassOptimizations::CullCS");
	if (!shader)
		throw std::runtime_error("Grass culling shader unavailable");
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (countersActive && diagnostics.load(std::memory_order_relaxed) && gpuCounters) {
		defines.emplace_back("GRASS_DIAGNOSTICS", "1");
		if (auto diagnostic = diagnosticShader.Get(L"Data\\Shaders\\GrassOptimizations\\GrassCullingBatchCS.hlsl", defines, "cs_5_0", "main", "GrassOptimizations::DiagnosticCullCS"))
			shader = diagnostic;
	}
#endif
	GrassD3D::ComputeState restore(context.get(), kCullUAVCount, 5);
	const std::array<ID3D11ShaderResourceView*, 5> srvs{ recordPool->srv.get(), table->srv.get(), hiZ.SRV(), cullInputs->srv.get(), sharedCullViews ? sharedCullViews->srv.get() : nullptr };
	context->CSSetShaderResources(0, UINT(srvs.size()), srvs.data());
	const std::array<ID3D11UnorderedAccessView*, 3> uavs{ cullBuffers.output->uav.get(), cullBuffers.extras->uav.get(), cullBuffers.arguments->uav.get() };
	context->CSSetUnorderedAccessViews(0, UINT(uavs.size()), uavs.data(), nullptr);
#ifdef DEVBENCH_BRIDGE_ENABLED
	auto counters = shader == diagnosticShader.get() ? gpuCounters->uav.get() : nullptr;
	context->CSSetUnorderedAccessViews(3, 1, &counters, nullptr);
#endif
	winrt::com_ptr<ID3D11Buffer> stereo;
	UINT first = 0, count = 0;
	if (globals::game::isVR) {
		context->VSGetConstantBuffers1(13, 1, stereo.put(), &first, &count);
		auto buffer = stereo.get();
		context->CSSetConstantBuffers1(1, 1, &buffer, &first, &count);
	}
	context->CSSetShader(shader, nullptr, 0);
	auto frameParameters = cullFrameParameters->resource.get();
	context->CSSetConstantBuffers(2, 1, &frameParameters);
	if (recovery) {
		DispatchCulling(recovery->plan.dispatchStart, (recovery->plan.params.instances + 63) / 64, true);
		return;
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (!frameCombinedCulling) {
		for (const auto* bucket : cullingBuckets)
			DispatchCulling(bucket->plan.dispatchStart, (bucket->plan.params.instances + 63) / 64);
		return;
	}
#endif
	const auto& lastPlan = cullingBuckets.back()->plan;
	DispatchCulling(0, lastPlan.dispatchStart + (lastPlan.params.instances + 63) / 64);
}

void GrassBucketRenderer::Impl::UploadRecords(uint32_t budget)
{
	if (GrassUploadDetail::Enabled())
		UploadRecordsDetailed<true>(budget);
	else
		UploadRecordsDetailed<false>(budget);
}

template <bool Detailed>
void GrassBucketRenderer::Impl::UploadRecordsDetailed(uint32_t budget)
{
	if (!recordPool || !recordUpload || !budget || buckets.empty())
		return;
	GrassUploadDetail::UploadProbe<Detailed> probe(frame, budget);
	CS_GPU_PASS_CAPTURE("GrassOptimizations::UploadRecords", probe.Timing());
	struct Copy
	{
		ID3D11Buffer* source;
		const uint8_t* data;
		uint32_t first, destination, bytes;
	};
	struct Progress
	{
		Bucket* bucket;
		uint32_t count;
	};
	std::vector<Copy> copies;
	std::vector<Progress> progress;
	uint32_t stagingBytes = 0;
	const auto start = recordUploadCursor % buckets.size();
	for (size_t visited = 0; visited < buckets.size() && budget; ++visited) {
		const auto index = (start + visited) % buckets.size();
		auto& bucket = buckets[index];
		probe.Visit();
		recordUploadCursor = uint32_t((index + 1) % buckets.size());
		if (!bucket.plan.prepared || bucket.plan.empty || !bucket.records || bucket.records->base == UINT32_MAX)
			continue;
		if (bucket.dirtyRecords.Empty()) {
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (diagnostics.load(std::memory_order_relaxed))
				++reusedRecordBuckets;
#endif
			continue;
		}
		const auto stride = bucket.RecordStride();
		if (bucket.dirtyRecords.Total() != bucket.instances ||
			uint64_t(bucket.records->base) * GrassInstancePacking::kStride + uint64_t(bucket.instances) * stride > recordPool->desc.ByteWidth)
			throw std::length_error("Grass upload exceeds its retained range");
		const auto dirtyCount = bucket.dirtyRecords.Count();
		probe.Dirty(uint64_t(dirtyCount) * stride);
		const auto requested = std::min(budget / stride, dirtyCount);
		if (!requested)
			continue;
		const auto ranges = bucket.dirtyRecords.Ranges();
		size_t range = 0;
		uint32_t scheduled = 0;
		for (RecordGroups groups(bucket); !groups.Done() && scheduled < requested; groups.Next()) {
			probe.Group();
			const auto& group = groups.Value();
			const auto groupEnd = groups.End();
			while (range < ranges.size() && scheduled < requested) {
				const auto begin = std::max(groups.offset, ranges[range].first);
				const auto limit = std::min(groupEnd, ranges[range].end);
				if (begin >= limit)
					break;
				const auto count = std::min(limit - begin, requested - scheduled);
				const auto bytes = count * stride;
				const auto first = (begin - groups.offset) * stride;
				const auto destination = bucket.records->base * GrassInstancePacking::kStride + begin * stride;
				if (stride == GrassPolicy::kRecordBytes && group.buffer) {
					copies.push_back({ group.buffer.get(), nullptr, first, destination, bytes });
					probe.Planned(bytes, false);
				} else {
					const uint8_t* data;
					if (stride == GrassInstancePacking::kStride) {
						if (!group.compact || group.compact->size() < group.count)
							throw std::length_error("Missing compact grass upload records");
						data = reinterpret_cast<const uint8_t*>(group.compact->data());
					} else {
						if (!group.bytes || group.bytes->size() < uint64_t(group.count) * stride)
							throw std::length_error("Missing native grass upload records");
						data = group.bytes->data();
					}
					copies.push_back({ recordUpload->buffer->resource.get(), data + first, stagingBytes, destination, bytes });
					stagingBytes += bytes;
					probe.Planned(bytes, true);
				}
				scheduled += count;
				if (begin + count == ranges[range].end)
					++range;
				if (begin + count == groupEnd)
					break;
			}
		}
		if (scheduled != requested)
			throw std::length_error("Grass upload sources do not cover the reserved range");
		progress.push_back({ &bucket, scheduled });
		budget -= scheduled * stride;
	}
	if (stagingBytes) {
		if (stagingBytes > RecordUpload::kPageBytes)
			throw std::length_error("Grass upload exceeds its staging page");
		const auto page = recordUpload->next;
		if (recordUpload->pending[page]) {
			const auto ready = context->GetData(recordUpload->completion[page].get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
			if (ready == S_FALSE) {
				probe.Deferred();
				probe.Finish();
				return;
			}
			DX::ThrowIfFailed(ready);
			recordUpload->pending[page] = false;
		}
		const auto recordUploadOffset = page * RecordUpload::kPageBytes;
		D3D11_MAPPED_SUBRESOURCE mapped{};
		probe.Step(GrassUploadDetail::Phase::Map);
		const auto mapResult = context->Map(recordUpload->buffer->resource.get(), 0, D3D11_MAP_WRITE_NO_OVERWRITE, 0, &mapped);
		probe.Mapped(mapResult, false);
		DX::ThrowIfFailed(mapResult);
		const SKSE::stl::scope_exit unmap([&]() noexcept {
			probe.Step(GrassUploadDetail::Phase::Unmap);
			context->Unmap(recordUpload->buffer->resource.get(), 0);
		});
		probe.Step(GrassUploadDetail::Phase::CpuCopy);
		for (auto& copy : copies)
			if (copy.data) {
				copy.first += recordUploadOffset;
				std::memcpy(static_cast<uint8_t*>(mapped.pData) + copy.first, copy.data, copy.bytes);
				probe.Staged(copy.bytes);
			}
	}
	probe.Step(GrassUploadDetail::Phase::SubmitCopies);
	// Adjacent CPU groups share one copy without bridging gaps owned by other allocations.
	for (size_t index = 0; index < copies.size();) {
		auto copy = copies[index++];
		while (index < copies.size()) {
			const auto& next = copies[index];
			if (next.source != copy.source || next.first != copy.first + copy.bytes || next.destination != copy.destination + copy.bytes)
				break;
			copy.bytes += next.bytes;
			++index;
		}
		const D3D11_BOX box{ copy.first, 0, 0, copy.first + copy.bytes, 1, 1 };
		context->CopySubresourceRegion(recordPool->resource.get(), 0, copy.destination, 0, 0, copy.source, 0, &box);
		probe.Submitted(copy.bytes);
	}
	if (stagingBytes) {
		const auto page = recordUpload->next;
		context->End(recordUpload->completion[page].get());
		recordUpload->pending[page] = true;
		recordUpload->next = (page + 1) % RecordUpload::kPages;
	}
	probe.Step(GrassUploadDetail::Phase::Commit);
	for (const auto& entry : progress) {
		auto& bucket = *entry.bucket;
		bucket.dirtyRecords.Consume(entry.count);
		if (bucket.dirtyRecords.Empty())
			probe.BucketCompleted();
#ifdef DEVBENCH_BRIDGE_ENABLED
		const auto bytes = entry.count * bucket.RecordStride();
		if (diagnostics.load(std::memory_order_relaxed)) {
			++uploadedRecordBuckets;
			uploadedRecordBytes += bytes;
		}
		frameWork.uploadedRecordBytes += bytes;
#endif
	}
	probe.Finish();
}

void GrassBucketRenderer::Impl::DispatchCulling(uint32_t firstGroup, uint32_t groups, bool disableAlpha)
{
	CS_GPU_PASS("GrassOptimizations::PrepareAndCull");
	const uint32_t width = std::min(groups, uint32_t(D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION));
	const DispatchParameters params{ uint32_t(cullingBuckets.size()), firstGroup, groups, width, uint32_t(disableAlpha) };
	Upload(context.get(), *dispatchParameters, &params, sizeof(params));
	auto buffer = dispatchParameters->resource.get();
	context->CSSetConstantBuffers(0, 1, &buffer);
	context->Dispatch(width, (groups + width - 1) / width, 1);
#ifdef DEVBENCH_BRIDGE_ENABLED
	++frameWork.dispatches;
	if (diagnostics.load(std::memory_order_relaxed)) {
		++cullingDispatches;
		++cullingUploadMaps;
	}
#endif
}

void GrassBucketRenderer::Impl::ValidateAlphaCulling(Bucket& bucket)
{
	auto& plan = bucket.plan;
	if (plan.params.alphaThreshold <= 0)
		return;
	const auto validate = [&](const auto& state) {
		using Mode = RE::BSGraphics::DepthStencilDepthMode;
		if (plan.alphaDepthWritten && state.depthStencilDepthMode == Mode::kTestEqual)
			return true;
		const auto descriptor = globals::state->modifiedPixelDescriptor;
		const bool testsAlpha = (descriptor & 0xFu) == uint32_t(SIE::ShaderCache::GrassShaderTechniques::RenderDepth) ||
		                        (descriptor & uint32_t(SIE::ShaderCache::GrassShaderFlags::AlphaTest));
		if (!testsAlpha || !state.alphaTestEnabled || !std::isfinite(state.alphaTestRef) || state.alphaTestRef < plan.params.alphaThreshold)
			return false;
		winrt::com_ptr<ID3D11ShaderResourceView> texture;
		context->PSGetShaderResources(0, 1, texture.put());
		if (!HasNormalizedAlpha(texture.get()))
			return false;
		plan.alphaDepthWritten |= state.depthStencilDepthMode == Mode::kTestWrite;
		return true;
	};
	const auto* shadow = globals::game::shadowState;
	if (shadow && (globals::game::isVR ? validate(shadow->GetVRRuntimeData()) : validate(shadow->GetRuntimeData())))
		return;
	// A different pass or texture must recover rejected instances before using this bucket.
	plan.params.alphaThreshold = 0;
	constexpr std::array<uint32_t, kCullArgumentBytes / sizeof(uint32_t)> zeros{};
	const D3D11_BOX region{ plan.argsBase, 0, 0, plan.argsBase + uint32_t(sizeof(zeros)), 1, 1 };
	context->UpdateSubresource(cullBuffers.arguments->resource.get(), 0, &region, zeros.data(), 0, 0);
	RunCulling(&bucket);
}

void GrassBucketRenderer::Impl::EmitDraws(const Bucket& bucket)
{
	const auto& meshes = bucket.plan.meshes;
	const auto eyes = bucket.plan.params.eyes;
	const auto capacity = bucket.result.capacity;
	GrassD3D::DrawState restore(context.get());
	const auto descriptor = globals::state->modifiedPixelDescriptor;
	const auto depth = (descriptor & 0xFu) == uint32_t(SIE::ShaderCache::GrassShaderTechniques::RenderDepth) ? 1u : 0u;
	const auto alpha = (descriptor & uint32_t(SIE::ShaderCache::GrassShaderFlags::AlphaTest)) ? 1u : 0u;
	const auto category = (descriptor & SIE::ShaderCache::GetCharacterCategoryFlag(RE::BSShader::Type::Grass)) ? 1u : 0u;
	context->VSSetShader(drawVertexShaders[depth].get(), nullptr, 0);
	context->PSSetShader(drawPixelShaders[depth * 4 + alpha * 2 + category].get(), nullptr, 0);
	auto geometry = frameConstants[bucket.plan.slot / kSlotsPerPage]->resource.get();
	const UINT geometryFirst = (bucket.plan.slot % kSlotsPerPage) * (kFrameSlotBytes / 16), geometryCount = eyes == 2 ? 48u : 32u;
	context->VSSetConstantBuffers1(2, 1, &geometry, &geometryFirst, &geometryCount);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D11ShaderResourceView* normalLength = nullptr;
	const bool pbrTexture = globals::features::truePBR.loaded && globals::features::grassLighting.loaded &&
	                        (globals::state->permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(State::ExtraShaderDescriptors::PBRGrass));
	if (!pbrTexture && ((globals::features::grassLighting.loaded && globals::features::grassLighting.settings.Enabled) || meshes[2].farLOD)) {
		// Classify the bound atlas so replacement texture views match pixel sampling.
		winrt::com_ptr<ID3D11ShaderResourceView> texture;
		context->PSGetShaderResources(0, 1, texture.put());
		normalLength = textureCache.Get(context.get(), texture.get(), frame,
			!bucket.sources.empty() ?
				std::weak_ptr<const void>(bucket.sources.front().queue) :
				std::weak_ptr<const void>{});
	}
	const std::array<ID3D11ShaderResourceView*, 4> sources{ cullBuffers.extras->srv.get(), recordPool->srv.get(), normalLength, table->srv.get() };
	context->VSSetShaderResources(2, UINT(sources.size()), sources.data());
	for (UINT tier = 0; tier < 3; ++tier) {
		if (!meshes[tier].vertices || !meshes[tier].indices)
			continue;
		context->IASetInputLayout(bucket.plan.layouts[tier].get());
		const UINT stride = GrassPolicy::MeshStride(meshes[tier].descriptor);
		auto vertices = meshes[tier].vertices.get();
		UINT meshOffset = 0;
		context->IASetVertexBuffers(0, 1, &vertices, &stride, &meshOffset);
		context->IASetIndexBuffer(meshes[tier].indices.get(), DXGI_FORMAT_R16_UINT, 0);
		for (UINT eye = 0; eye < eyes; ++eye) {
			const auto slot = tier * eyes + eye;
			auto compacted = cullBuffers.output->resource.get();
			const UINT instanceStride = GrassPolicy::kSurvivorIndexBytes, instanceOffset = (bucket.plan.outputBase + slot * capacity) * instanceStride;
			context->IASetVertexBuffers(1, 1, &compacted, &instanceStride, &instanceOffset);
			auto drawCB = frameConstants[bucket.plan.slot / kSlotsPerPage]->resource.get();
			const UINT begin = (bucket.plan.slot % kSlotsPerPage) * (kFrameSlotBytes / 16) + kDrawOffset / 16 + slot * 16, size = 16;
			context->VSSetConstantBuffers1(9, 1, &drawCB, &begin, &size);
#if defined(DEVBENCH_BRIDGE_ENABLED) || defined(TRACY_SUPPORT)
			CS_GPU_PASS("GrassOptimizations::DrawIndirect");
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
			globals::features::grassCollision.ObserveDrawBindings(true);
#endif
			context->DrawIndexedInstancedIndirect(cullBuffers.arguments->resource.get(), bucket.plan.argsBase + slot * 32 + 12);
#ifdef DEVBENCH_BRIDGE_ENABLED
			++frameWork.indirectDraws;
#endif
		}
	}
}

void GrassBucketRenderer::DrawRenderPass(RE::BSRenderPass* pass, uint32_t technique, bool alphaTest, uint32_t flags, RenderPass draw)
{
	const auto outerGeometry = std::exchange(impl->deferredGeometry, {});
	impl->ClearDrawContext();
	const SKSE::stl::scope_exit finish([&]() noexcept { impl->ClearDrawContext(); impl->deferredGeometry = outerGeometry; });
	if (!pass || !pass->geometry || !pass->shader || pass->shader->shaderType != RE::BSShader::Type::Grass) {
		draw(pass, technique, alphaTest, flags);
		return;
	}
	// The map can open after Present. Decide at the first grass pass so
	// both eyes and native fallback draws agree for the whole frame.
	if (globals::game::isVR && globals::state) {
		const auto frame = globals::state->frameCount;
		if (impl->mapGrassFrame != frame) {
			impl->skipMapGrass = globals::game::ui && VRMapGrass::IsOpen(globals::state->isMapMenuOpen);
			impl->mapGrassFrame = frame;
		}
		if (impl->skipMapGrass)
			return;
	}
	const GrassPlacement::BindingScope restorePlacement;
	const bool restoreParameters = impl->context && impl->disabled;
	winrt::com_ptr<ID3D11Buffer> previousParameters;
	UINT previousFirst = 0, previousCount = 0;
	if (restoreParameters)
		impl->context->VSGetConstantBuffers1(9, 1, previousParameters.put(), &previousFirst, &previousCount);
	// Native grass setup also borrows b9, which skinned shaders use for previous bones.
	const SKSE::stl::scope_exit restoreParametersState([&]() noexcept {
		if (restoreParameters) {
			auto* buffer = previousParameters.get();
			// Whole/null bindings do not require driver support for constant-buffer offsetting.
			if (buffer && (previousFirst != 0 || previousCount != D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT))
				impl->context->VSSetConstantBuffers1(9, 1, &buffer, &previousFirst, &previousCount);
			else
				impl->context->VSSetConstantBuffers(9, 1, &buffer);
		}
	});
	if (impl->nativeFallbackDepth) {
		draw(pass, technique, alphaTest, flags);
		return;
	}
	std::shared_ptr<const QueuedGroup> queued;
	{
		std::shared_lock lock(impl->captureMutex);
		const auto identity = impl->identities.find(static_cast<RE::BSMultiStreamInstanceTriShape*>(pass->geometry));
		if (identity != impl->identities.end() && identity->second.first &&
			impl->QueuedFor(*identity->second.first, globals::state->frameCountAtomic.load(std::memory_order_relaxed)))
			queued = impl->queuedGroups[identity->second.first->queuedIndex];
	}
	if (queued && queued->representative != pass->geometry)
		queued.reset();
	if (queued) {
		// Retaining the shape does not retain groups read by native setup and drawing.
		const GrassRuntime::GroupReadLock groupsLock;
		impl->MakeNativeVisible(static_cast<RE::BSMultiStreamInstanceTriShape*>(pass->geometry));
		draw(pass, technique, alphaTest, flags);
	} else
		draw(pass, technique, alphaTest, flags);
	if (impl->current == pass->geometry && impl->currentAdmission.bucket < impl->buckets.size() && impl->currentMainPass) {
		auto& bucket = impl->buckets.at(impl->currentAdmission.bucket);
		if (bucket.outcomes.MainOutcome() == Outcome::Batched)
			return;
	}
	if (!queued)
		return;
	++impl->nativeFallbackDepth;
	const SKSE::stl::scope_exit restore([&]() noexcept { --impl->nativeFallbackDepth; });
	std::vector<RE::BSLight*> lights;
	for (const auto& member : queued->members) {
		auto* shape = member.shape.get();
		if (shape == pass->geometry || !member.lifetime->alive.load(std::memory_order_acquire))
			continue;
		const GrassRuntime::GroupReadLock groupsLock;
		RE::NiPointer<RE::BSShaderProperty> property;
		{
			std::scoped_lock lock(impl->captureMutex);
			property = shape->GetGeometryRuntimeData().shaderProperty;
			if (!property || property->GetRTTI() != REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSGrassShaderProperty }.get())
				continue;
			const auto& data = GrassRuntime::GetPropertyData(static_cast<RE::BSGrassShaderProperty*>(property.get()), globals::game::isVR);
			lights.assign(data.lightData.lights.begin(), data.lightData.lights.end());
			impl->MakeNativeVisibleLocked(shape);
		}
		auto nativePass = *pass;
		nativePass.geometry = shape;
		nativePass.shaderProperty = property.get();
		nativePass.sceneLights = lights.empty() ? nullptr : lights.data();
		nativePass.numLights = uint8_t(std::min(lights.size(), size_t(UINT8_MAX)));
		draw(&nativePass, technique, alphaTest, flags);
	}
}

bool GrassBucketRenderer::Impl::DrawMainPass(Bucket& bucket, const PassKey& key, bool eligible)
{
	try {
		auto [outcome, firstPass] = bucket.outcomes.Acquire(key);
		if (!firstPass)
			return *outcome == Outcome::Batched;
		const auto ownership = bucket.outcomes.MainOutcome();
		bool batched = false;
		if (ownership == Outcome::Batched || (!ownership && eligible)) {
			if (!ownership && !cullingPrepared && currentSetupPass && currentSetup) {
				PrepareCulling(currentSetupPass, currentNativeShader, currentSetupFlags, currentSetup);
				Hooks::CommitGrassDrawState();
			}
			// The caller flushed native and feature state; only preparation can change it here.
			batched = DrawBucket(bucket, *outcome);
		}
		bucket.outcomes.CommitMain(*outcome);
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (!batched && diagnostics.load(std::memory_order_relaxed))
			++fallbacks;
#endif
		return batched;
	} catch (const std::exception& error) {
		failed = true;
		Hooks::CommitGrassDrawState();
		logger::error("Grass main-view submission failed: {}", error.what());
		if (bucket.outcomes.MainOutcome() == Outcome::Batched)
			return true;
		bucket.outcomes.CommitMain(Outcome::Native);
		return false;
	}
}

void GrassBucketRenderer::DrawGroup(RE::BSGraphics::Renderer* renderer, RE::BSGraphics::TriShape* mesh,
	uint32_t firstTriangle, uint32_t triangles, uint32_t instances, RE::BSGraphics::VertexDesc descriptor, RE::BSGraphics::VertexBuffer* buffer)
{
	auto& self = *globals::features::grassOptimizations.GetRenderer().impl;
	Bucket* mainBucket = nullptr;
	if (self.currentDrawObserved && self.currentMainPass &&
		self.HasActiveDrawContext() && self.currentAdmission.bucket < self.buckets.size()) {
		const PassKey key{ self.currentPass, globals::state->modifiedVertexDescriptor,
			globals::state->modifiedPixelDescriptor, globals::state->permutationData.ExtraShaderDescriptor };
		if (self.buckets[self.currentAdmission.bucket].outcomes.LastWasBatched(key) && self.MainDepthBound())
			return;
	}
	try {
		bool mainPass = false;
		if (self.HasActiveDrawContext()) {
			self.currentDrawObserved = true;
			Hooks::CommitGrassDrawState();
			mainPass = self.HasActiveDrawContext() && self.currentAdmission.bucket < self.buckets.size() && self.MainDepthBound();
		}
		if (mainPass) {
			self.currentMainPass = true;
			auto& bucket = self.buckets.at(self.currentAdmission.bucket);
			mainBucket = &bucket;
			const PassKey key{ self.currentPass, globals::state->modifiedVertexDescriptor, globals::state->modifiedPixelDescriptor, globals::state->permutationData.ExtraShaderDescriptor };
			if (bucket.outcomes.MainOutcome() == Outcome::Batched) {
				self.DrawMainPass(bucket, key, false);
				return;
			}
			if (!bucket.outcomes.MainOutcome()) {
				const auto& source = bucket.sources.at(self.currentAdmission.source);
				const bool same = source.identity == self.current && mesh == source.mesh && firstTriangle == 0 && triangles == source.triangles &&
				                  std::bit_cast<uint64_t>(descriptor) == source.descriptor &&
				                  std::any_of(source.groups.begin(), source.groups.end(), [&](const Group& group) {
									  return group.identity == buffer && buffer && (group.bytes || reinterpret_cast<ID3D11Buffer*>(buffer->buffer) == group.buffer.get()) &&
					                         GrassPolicy::NativeCountMatches(group.count, instances);
								  });
				if (self.DrawMainPass(bucket, key, same))
					return;
			} else
				self.DrawMainPass(bucket, key, false);
		}
	} catch (const std::exception& error) {
		self.failed = true;
		logger::error("Grass draw bookkeeping failed: {}", error.what());
		if (mainBucket) {
			if (mainBucket->outcomes.MainOutcome() == Outcome::Batched)
				return;
			mainBucket->outcomes.CommitMain(Outcome::Native);
		}
	}
	self.EnsureNativeGeometry();
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (self.diagnostics.load(std::memory_order_relaxed))
		++self.nativeDraws;
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
	globals::features::grassCollision.ObserveDrawBindings(false);
#endif
	if (globals::features::adaptiveBrightness.loaded)
		GrassPlacement::BindNative(buffer);
	Hooks::ResetGrassDrawState();
	originalDraw(renderer, mesh, firstTriangle, triangles, instances, descriptor, buffer);
}

void GrassBucketRenderer::InstallHooks()
{
	if (impl->installed)
		return;
	const auto function = REL::RelocationID(100847, 107637).address();
	auto callsite = function + 0x75B;
#if defined(ENABLE_SKYRIM_SE) || defined(ENABLE_SKYRIM_AE)
	if (!REL::Module::IsVR()) {
		callsite = FindFlatGrassDrawCall(function, REL::RelocationID(75479, 77265).address());
		if (!callsite) {
			logger::warn("Grass optimization hook unavailable: native SE/AE draw loop is unsupported or modified");
			return;
		}
	}
#endif
	if (*reinterpret_cast<const uint8_t*>(callsite) != 0xE8) {
		logger::warn("Grass optimization hook unavailable: native draw instruction differs");
		return;
	}
	int32_t displacement = 0;
	std::memcpy(&displacement, reinterpret_cast<const void*>(callsite + 1), sizeof(displacement));
	if (callsite + 5 + displacement != REL::RelocationID(75479, 77265).address()) {
		logger::warn("Grass optimization hook unavailable: native draw target differs");
		return;
	}
	originalDraw = SKSE::GetTrampoline().write_call<5>(callsite, DrawGroup);
	const auto nativeBufferHook = Util::InstallDetour(REL::RelocationID(75479, 77265).address(),
		reinterpret_cast<void**>(&NativeBufferDrawHook::original), reinterpret_cast<void*>(NativeBufferDrawHook::thunk));
	if (nativeBufferHook.error == NO_ERROR) {
		REL::Relocation<uintptr_t> resources{ RE::VTABLE_BSShaderResourceManager[0] };
		CreateInstanceBufferHook::original = resources.write_vfunc(0x1E, CreateInstanceBufferHook::thunk);
		CPUBufferScope::installed.store(true, std::memory_order_release);
	} else
		logger::warn("Grass lazy native buffers unavailable (error {}); retaining eager allocation", nativeBufferHook.error);
	REL::Relocation<uintptr_t> table{ RE::VTABLE_BSMultiStreamInstanceTriShape[0] };
	REL::Relocation<uintptr_t> nodeTable{ RE::VTABLE_NiNode[0] };
	RootVisibleHook::original = nodeTable.write_vfunc(REL::Relocate(0x34, 0x34, 0x35), RootVisibleHook::thunk);
	VisibleHook::original = table.write_vfunc(REL::Relocate(0x34, 0x34, 0x35), VisibleHook::thunk);
	AddedGroupHook::original = table.write_vfunc(REL::Relocate(0x3C, 0x3C, 0x3D), AddedGroupHook::thunk);
	RemovedGroupHook::original = table.write_vfunc(REL::Relocate(0x3D, 0x3D, 0x3E), RemovedGroupHook::thunk);
	GeneratedHook::original = table.write_vfunc(REL::Relocate(0x3A, 0x3A, 0x3B), GeneratedHook::thunk);
	DestroyHook::original = table.write_vfunc(0, DestroyHook::thunk);
	PlacementBoundHook::original = table.write_vfunc(REL::Relocate(0x2F, 0x2F, 0x30), PlacementBoundHook::thunk);
	impl->attachmentHookInstalled.store(InstallCaptureHooks(), std::memory_order_release);
	// Direct plugin loads bypass the engine's grass task call sites.
	const auto modelHookError = stl::detour_thunk<ModelHook>(REL::RelocationID(15214, 15383));
	if (modelHookError != NO_ERROR)
		logger::warn("Grass model tracking unavailable (error {}); retaining full meshes and disabling grass placement", modelHookError);
	impl->installed = true;
	GrassPlacement::SetHooksReady(modelHookError == NO_ERROR);
	logger::info("Installed native grass bucket hooks");
}

#ifdef DEVBENCH_BRIDGE_ENABLED
void GrassBucketRenderer::Impl::PollCounters()
{
	if (!gpuCounters)
		return;
	for (size_t i = 0; i < readbacks.size(); ++i) {
		if (!pendingReadbacks[i] || !readbacks[i])
			continue;
		D3D11_MAPPED_SUBRESOURCE mapped{};
		const auto result = context->Map(readbacks[i].get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
		if (result == DXGI_ERROR_WAS_STILL_DRAWING)
			continue;
		if (SUCCEEDED(result)) {
			const auto values = static_cast<const uint32_t*>(mapped.pData);
			for (size_t counter = 0; counter < totals.size(); ++counter) totals[counter] += values[counter];
			context->Unmap(readbacks[i].get(), 0);
			++samples;
		} else {
			++droppedSamples;
			logger::warn("Grass counter readback failed: {:08X}", uint32_t(result));
		}
		pendingReadbacks[i] = false;
	}
	if (countersActive && counterFrame != frame) {
		auto free = std::find(pendingReadbacks.begin(), pendingReadbacks.end(), false);
		if (free != pendingReadbacks.end()) {
			const auto slot = size_t(free - pendingReadbacks.begin());
			if (readbacks[slot]) {
				context->CopyResource(readbacks[slot].get(), gpuCounters->resource.get());
				*free = true;
			}
		} else
			++droppedSamples;
	}
	if (diagnostics.load(std::memory_order_relaxed) && !diagnosticShader.get()) {
		std::vector<std::pair<const char*, const char*>> defines{ { "GRASS_SHARED_CULL_VIEW", "1" }, { "GRASS_DIAGNOSTICS", "1" } };
		diagnosticShader.Get(L"Data\\Shaders\\GrassOptimizations\\GrassCullingBatchCS.hlsl", defines, "cs_5_0", "main", "GrassOptimizations::DiagnosticCullCS");
	}
	countersActive = diagnostics.load(std::memory_order_relaxed) && diagnosticShader.get();
	if (countersActive) {
		const UINT zeros[4]{};
		context->ClearUnorderedAccessViewUint(gpuCounters->uav.get(), zeros);
		counterFrame = frame;
	}
}
void GrassBucketRenderer::Impl::PublishTelemetry()
{
	if (!telemetry.Requested() || frame == UINT32_MAX)
		return;
	const auto now = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
	if (!telemetry.BeginSample(now))
		return;
	GrassTelemetry::Snapshot snapshot;
	snapshot.frame = frame;
	snapshot.publishedSteadyMilliseconds = now;
	snapshot.enabled = frameSettings.Enabled;
	snapshot.hiZRequested = frameSettings.EnableOcclusionCulling;
	snapshot.meshLODRequested = frameSettings.EnableMeshLOD;
	snapshot.cullingPrepared = cullingPrepared;
	snapshot.work = frameWork;
	{
		std::scoped_lock lock(captureMutex);
		snapshot.identities = identities.size();
		snapshot.residentSources = residents.size();
		snapshot.cpuSnapshotPayloadBytes = cpuRecordBytes;
		for (const auto& [identity, source] : residents) {
			snapshot.residentGroups += source.groups.size();
			for (const auto& group : source.groups)
				snapshot.residentInstances += group.count;
		}
	}
	const auto bytes = [](const std::unique_ptr<Buffer>& buffer) -> uint64_t { return buffer ? buffer->desc.ByteWidth : 0; };
	snapshot.buckets = buckets.size();
	snapshot.dormantBuckets = dormantBuckets.size();
	for (const auto& bucket : buckets) {
		snapshot.activeRecordBytes += bucket.records ? uint64_t(bucket.recordsCapacity) * bucket.RecordStride() : 0;
	}
	for (const auto& bucket : dormantBuckets)
		snapshot.dormantRecordBytes += bucket.records ? uint64_t(bucket.recordsCapacity) * bucket.RecordStride() : 0;
	snapshot.cullingBufferBytes = bytes(cullBuffers.output) + bytes(cullBuffers.extras) + bytes(cullBuffers.arguments);
	snapshot.recordPoolBytes = bytes(recordPool);
	snapshot.combinedCulling = frameCombinedCulling;
	snapshot.alphaRejection = frameAlphaRejection;
	snapshot.refineHiZ = frameSettings.RefineHiZ;
	snapshot.scratchBufferBytes = bytes(table) + bytes(disabled) + bytes(cullInputs) + bytes(sharedCullViews) + bytes(dispatchParameters) + bytes(cullFrameParameters) + (recordUpload ? bytes(recordUpload->buffer) : 0);
	for (const auto& buffer : frameConstants)
		snapshot.scratchBufferBytes += bytes(buffer);
	snapshot.diagnosticBufferBytes = bytes(gpuCounters);
	for (const auto& buffer : readbacks)
		if (buffer) {
			D3D11_BUFFER_DESC desc{};
			buffer->GetDesc(&desc);
			snapshot.diagnosticBufferBytes += desc.ByteWidth;
		}
	std::unordered_set<ID3D11Buffer*> referenced;
	std::set<std::string> models;
	std::set<std::tuple<std::string, uint64_t, uintptr_t>> variants;
	for (const auto& [key, mesh] : lodMeshes.Entries()) {
		models.insert(key.model);
		variants.emplace(key.model, key.descriptor, reinterpret_cast<uintptr_t>(key.texture.get()));
		for (auto buffer : { mesh.vertices.get(), mesh.indices.get() })
			if (buffer && referenced.insert(buffer).second) {
				D3D11_BUFFER_DESC desc{};
				buffer->GetDesc(&desc);
				snapshot.lodReferencedBufferBytes += desc.ByteWidth;
			}
	}
	snapshot.lodModels = models.size();
	snapshot.lodVariants = variants.size();
	snapshot.viewportCount = telemetryViewportCount;
	if (telemetryViewportCount == 1) {
		snapshot.viewportWidth = telemetryViewport.Width;
		snapshot.viewportHeight = telemetryViewport.Height;
	}
	snapshot.hiZWidth = hiZ.Width();
	snapshot.hiZHeight = hiZ.Height();
	snapshot.hiZMips = hiZ.Mips();
	telemetry.Publish(snapshot);
	telemetryFailed.store(false, std::memory_order_relaxed);
}
void GrassBucketRenderer::RequestTelemetry() { impl->telemetry.Request(); }
void GrassBucketRenderer::SetDiagnosticsEnabled(bool enabled)
{
	impl->diagnostics.store(enabled, std::memory_order_relaxed);
	impl->hiZ.SetDiagnosticsEnabled(enabled);
}

void GrassBucketRenderer::SetCullingControls(bool combined, bool alpha)
{
	impl->cullingControls.store(uint32_t(combined) | (uint32_t(alpha) << 1), std::memory_order_relaxed);
}

void GrassBucketRenderer::SetBackgroundPreparationEnabled(bool enabled)
{
	auto request = impl->preparationRequest.load(std::memory_order_relaxed);
	do {
		if (bool(request & 1) == enabled)
			return;
	} while (!impl->preparationRequest.compare_exchange_weak(request, ((request + 2) & ~uint64_t(1)) | uint64_t(enabled), std::memory_order_release, std::memory_order_relaxed));
}
json GrassBucketRenderer::GetDiagnostics() const
{
	auto& self = *impl;
	const auto value = [](const std::atomic_uint64_t& counter) { return counter.load(std::memory_order_relaxed); };
	static constexpr std::array captureNames{
		"unavailable", "geometry", "source", "mesh", "fade", "groupCapacity",
		"groupBuffer", "empty", "frameCapacity", "allocation", "stale", "destroyed", "preparationPending"
	};
	static constexpr std::array drawNames{
		"shader", "capacity", "depthTarget", "destroyed", "regenerated", "resources", "layout",
		"geometryConstants", "stereoConstants", "viewport", "queueMembership"
	};
	static_assert(captureNames.size() == size_t(CaptureRejection::Count));
	static_assert(drawNames.size() == size_t(DrawRejection::Count));
	json captureReasons = json::object(), drawReasons = json::object();
	for (size_t i = 0; i < captureNames.size(); ++i)
		captureReasons[captureNames[i]] = value(self.captureRejections[i]);
	for (size_t i = 0; i < drawNames.size(); ++i)
		drawReasons[drawNames[i]] = value(self.drawRejections[i]);
	static constexpr std::array hiZNames{ "resources", "missingTarget", "targetView", "targetMismatch",
		"targetFormat", "targetLayout", "targetSRV", "sourceTexture", "depthState", "sourceLayout",
		"viewport", "extent" };
	static constexpr std::array mismatchNames{ "vertexBuffer", "indexBuffer", "material", "geometry",
		"flags", "lighting", "parameters" };
	static_assert(hiZNames.size() == size_t(GrassHiZ::Failure::Count));
	static_assert(mismatchNames.size() == self.sameModelMismatches.size());
	json hiZReasons = json::object(), modelMismatches = json::object();
	const auto hiZCounts = self.hiZ.FailureCounts();
	for (size_t i = 0; i < hiZNames.size(); ++i)
		hiZReasons[hiZNames[i]] = hiZCounts[i];
	for (size_t i = 0; i < mismatchNames.size(); ++i)
		modelMismatches[mismatchNames[i]] = value(self.sameModelMismatches[i]);
	const auto observation = self.hiZ.ObservedFailures();
	const auto lastHiZFailure = self.hiZ.LastFailure();
	json telemetry = nullptr;
	if (const auto snapshot = self.telemetry.Read()) {
		const auto& s = *snapshot;
		telemetry = { { "frame", s.frame }, { "publishedSteadyMilliseconds", s.publishedSteadyMilliseconds },
			{ "ageMilliseconds", uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()) - s.publishedSteadyMilliseconds },
			{ "combinedCulling", s.combinedCulling }, { "alphaRejection", s.alphaRejection }, { "refineHiZ", s.refineHiZ },
			{ "enabled", s.enabled }, { "hiZRequested", s.hiZRequested }, { "meshLODRequested", s.meshLODRequested },
			{ "cullingPrepared", s.cullingPrepared }, { "identities", s.identities }, { "residentSources", s.residentSources },
			{ "residentGroups", s.residentGroups }, { "residentInstances", s.residentInstances },
			{ "buckets", s.buckets }, { "dormantBuckets", s.dormantBuckets }, { "lodModels", s.lodModels }, { "lodVariants", s.lodVariants },
			{ "cpuSnapshotPayloadBytes", s.cpuSnapshotPayloadBytes }, { "activeRecordBytes", s.activeRecordBytes },
			{ "dormantRecordBytes", s.dormantRecordBytes }, { "recordPoolBytes", s.recordPoolBytes }, { "cullingBufferBytes", s.cullingBufferBytes },
			{ "scratchBufferBytes", s.scratchBufferBytes }, { "diagnosticBufferBytes", s.diagnosticBufferBytes },
			{ "lodReferencedBufferBytes", s.lodReferencedBufferBytes },
			{ "hiZWidth", s.hiZWidth }, { "hiZHeight", s.hiZHeight }, { "hiZMips", s.hiZMips },
			{ "viewportCount", s.viewportCount },
			{ "viewportWidth", s.viewportCount == 1 ? json(s.viewportWidth) : json(nullptr) },
			{ "viewportHeight", s.viewportCount == 1 ? json(s.viewportHeight) : json(nullptr) },
			{ "work", { { "dispatches", s.work.dispatches }, { "candidateInstances", s.work.candidateInstances },
						  { "candidateEyeInstances", s.work.candidateEyeInstances }, { "indirectDraws", s.work.indirectDraws },
						  { "uploadedRecordBytes", s.work.uploadedRecordBytes } } } };
	}
	const auto controls = self.cullingControls.load(std::memory_order_relaxed);
	const auto request = value(self.preparationRequest);
	const auto earlyCapture = self.recordCaptures.GetSnapshot();
	const json preparation = {
		{ "enabled", bool(request & 1) }, { "active", self.preparationActive.load(std::memory_order_relaxed) },
		{ "updatePending", request != value(self.preparationAppliedRequest) },
		{ "pending", self.preparationPending.load(std::memory_order_relaxed) },
		{ "failed", self.preparationFailed.load(std::memory_order_relaxed) },
		{ "submitted", value(self.preparationSubmitted) }, { "published", value(self.preparationPublished) },
		{ "discarded", value(self.preparationDiscarded) }, { "rejectedBuckets", value(self.preparationRejectedBuckets) },
		{ "frames", value(self.preparationFrames) },
		{ "renderMilliseconds", double(value(self.preparationRenderNanoseconds)) / 1e6 },
		{ "workerMilliseconds", double(value(self.preparationWorkerNanoseconds)) / 1e6 },
		{ "earlyCapture", { { "pending", earlyCapture.pending }, { "ready", earlyCapture.ready }, { "reservedBytes", earlyCapture.reservedBytes },
							  { "attachmentPending", self.capturesPending.load(std::memory_order_acquire) }, { "attachmentHookInstalled", self.attachmentHookInstalled.load(std::memory_order_acquire) },
							  { "failed", earlyCapture.failed || self.capturePreparationFailed.load(std::memory_order_relaxed) } } }
	};
	return { { "telemetrySchema", 1 }, { "telemetry", std::move(telemetry) }, { "backgroundPreparation", preparation },
		{ "telemetryError", self.telemetryFailed.load(std::memory_order_relaxed) ? json("snapshot_failed") : json(nullptr) },
		{ "telemetryScope", "resources at publication; work and main-depth culling viewport from last completed grass frame; CPU bytes cover resident snapshot payloads; active/dormant record bytes are occupied pool ranges; recordPoolBytes is the published allocation; scratchBufferBytes includes the upload ring; pending replacement is excluded; buffer bytes exclude HiZ textures and native asset ownership; LOD references may be shared with native assets" },
		{ "hookInstalled", self.installed }, { "renderingAvailable", IsRenderingAvailable() }, { "diagnosticsEnabled", self.diagnostics.load(std::memory_order_relaxed) },
		{ "captureAttempts", value(self.captureAttempts) }, { "capturedSources", value(self.capturedSources) },
		{ "admittedSources", value(self.admittedSources) }, { "drawAttempts", value(self.drawAttempts) },
		{ "captureRejections", std::move(captureReasons) }, { "drawRejections", std::move(drawReasons) },
		{ "batchedDraws", value(self.batches) }, { "combinedSources", value(self.combinedSources) }, { "combinedInstances", value(self.combinedInstances) },
		{ "persistentBucketFrames", value(self.persistentBucketFrames) }, { "bucketRebuilds", value(self.bucketRebuilds) },
		{ "coarseRejectedSlices", value(self.coarseRejectedSlices) }, { "coarseRejectedInstances", value(self.coarseRejectedInstances) },
		{ "cachedSources", value(self.cachedSources) }, { "nativeVisibilityBypassed", value(self.nativeVisibilityBypassed) },
		{ "queuedRepresentatives", value(self.queuedRepresentatives) }, { "queueDuplicates", value(self.queueDuplicates) },
		{ "combinedCulling", (controls & 1) != 0 },
		{ "alphaRejection", (controls & 2) != 0 },
		{ "alphaRejected", value(self.totals[19]) }, { "hiZRefinementAttempts", value(self.totals[20]) }, { "hiZRefinementRejected", value(self.totals[21]) },
		{ "cullingDispatches", value(self.cullingDispatches) }, { "cullingUploadMaps", value(self.cullingUploadMaps) },
		{ "drawsUsingFrameCulling", value(self.reusedCullingDraws) }, { "residentCullingBytes", value(self.publishedResultBytes) },
		{ "expiredResidents", 0 }, { "pressureEvictions", value(self.pressureEvictions) },
		{ "reusedRecordBuckets", value(self.reusedRecordBuckets) }, { "uploadedRecordBuckets", value(self.uploadedRecordBuckets) },
		{ "uploadedRecordBytes", value(self.uploadedRecordBytes) }, { "uncachedRecordBuckets", 0 },
		{ "nativeDraws", value(self.nativeDraws) }, { "fallbacks", value(self.fallbacks) },
		{ "hiZBatches", value(self.hiZBatches) }, { "hiZDepthFallbacks", value(self.hiZUnavailable) },
		{ "hiZBuildFailures", std::move(hiZReasons) },
		{ "hiZLastBuildFailure", lastHiZFailure == GrassHiZ::Failure::Count ? json(nullptr) : json(hiZNames[size_t(lastHiZFailure)]) },
		{ "hiZFailureState", { { "depthEnabled", observation.depthEnabled }, { "depthFunction", observation.depthFunction },
								 { "viewportCount", observation.viewportCount }, { "viewportX", observation.viewportX },
								 { "viewportY", observation.viewportY }, { "viewportWidth", observation.viewportWidth },
								 { "viewportHeight", observation.viewportHeight }, { "minDepth", observation.minDepth },
								 { "maxDepth", observation.maxDepth }, { "sourceWidth", observation.sourceWidth },
								 { "sourceHeight", observation.sourceHeight } } },
		{ "unidentifiedModels", value(self.unidentifiedModels) }, { "sameModelPeers", value(self.sameModelPeers) },
		{ "sameModelCompatible", value(self.sameModelCompatible) }, { "sameModelMismatches", std::move(modelMismatches) },
		{ "gpuSamples", value(self.samples) }, { "droppedGpuSamples", value(self.droppedSamples) },
		{ "eyeTests", value(self.totals[0]) }, { "frustumRejected", value(self.totals[1]) }, { "densityRejected", value(self.totals[2]) },
		{ "hiZRejected", value(self.totals[3]) }, { "fullMeshSurvivors", value(self.totals[4]) }, { "middleMeshSurvivors", value(self.totals[5]) },
		{ "farMeshSurvivors", value(self.totals[6]) }, { "invalidBoundsRetained", value(self.totals[7]) },
		{ "distanceRejected", value(self.totals[8]) }, { "fadeRejected", value(self.totals[9]) },
		{ "hiZOutcomes", { { "eligible", value(self.totals[10]) }, { "noPyramid", value(self.totals[11]) },
							 { "projectionFailed", value(self.totals[12]) }, { "footprintOutside", value(self.totals[13]) },
							 { "wideFootprint", value(self.totals[14]) }, { "invalidDepth", value(self.totals[15]) },
							 { "noDepthCoverage", value(self.totals[16]) }, { "depthNotBehind", value(self.totals[17]) },
							 { "sampledCells", value(self.totals[18]) } } },
		{ "counterScope", "cumulative while enabled; same-model compatibility counters cover synchronous rebuilds; GPU counters count eye instances and arrive asynchronously" } };
}
#endif
