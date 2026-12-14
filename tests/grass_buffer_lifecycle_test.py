"""Exercise production grass allocation, pressure reclamation and failure paths."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from skylighting_settings_test import block


ROOT = Path(__file__).resolve().parents[1]


class GrassBufferLifecycleTests(unittest.TestCase):
    def test_production_allocations(self):
        source = (ROOT / "src/Features/GrassOptimizations/GrassBucketRenderer.cpp").read_text(encoding="utf-8")
        methods = "\n".join(block(source, signature) for signature in (
            "template <bool Detailed>\nvoid GrassBucketRenderer::Impl::ReuseRecordBuffersDetailed(",
            "void GrassBucketRenderer::Impl::ReuseRecordBuffers(",
            "bool GrassBucketRenderer::Impl::EnsureRecords(",
            "bool GrassBucketRenderer::Impl::MakeRecordRoom(",
            "bool GrassBucketRenderer::Impl::EnsureResult(",
            "void GrassBucketRenderer::Impl::PrepareRecordPool(",
            "void GrassBucketRenderer::Impl::BeginRecordTransfer(",
            "void GrassBucketRenderer::Impl::AdvanceRecordTransfer(",
            "template <bool Detailed>\nvoid GrassBucketRenderer::Impl::UploadRecordsDetailed(",
            "void GrassBucketRenderer::Impl::UploadRecords(",
            "void GrassBucketRenderer::Impl::PrepareCullBuffers(",
            "void GrassBucketRenderer::Impl::RetireCulling("))
        helpers = "\n".join(block(source, signature) + (";" if signature.startswith("struct ") else "") for signature in (
            "uint32_t SourceRecordStride(", "struct RecordContent", "RecordContent ContentOf(",
            "struct RecordGroups", "size_t RecordLayoutHash(", "bool SameRecords(",
            "GrassRecordRanges::Dirty ChangedRecordRanges("))

        fields = source[source.index('\tstruct RecordUpload\n'):source.index('\n#ifdef DEVBENCH_BRIDGE_ENABLED', source.index('\tstruct RecordUpload\n'))]
        driver = r'''
#include "Features/GrassOptimizations/GrassPolicy.h"
#include "Diagnostics/GrassUploadDetail.h"
namespace GrassUploadDetail = CSX::ProfilerRecording::GrassUploadDetail;
#include "Features/GrassOptimizations/GrassRecordLayout.h"
#include "Features/GrassOptimizations/GrassRecordRanges.h"
#include <iostream>
#include <cstring>
#include <functional>
#include <future>
#include <utility>
#include <memory>
#include <random>
#include <unordered_map>
#include <stdexcept>
#include <string>
#include <vector>
using UINT = uint32_t;
constexpr uint32_t kCullArgumentBytes = 192;
constexpr uint64_t MiB = 1024 * 1024;
namespace globals { struct State { uint32_t frameCount = 0; }; State storage; State* state = &storage; }
namespace logger { unsigned warnings = 0; void warn(const char*, const char*) { ++warnings; } }
#define CS_GPU_PASS(name)
#define CS_GPU_PASS_CAPTURE(name, handle)
namespace SKSE::stl { template<class F> struct scope_exit { F f; scope_exit(F fn): f(fn) {} ~scope_exit() { f(); } }; }
namespace BS {
std::function<void()> pending;
bool executing = false;
void Complete() { if (pending) { executing = true; std::exchange(pending, {})(); executing = false; } }
template<class... T> struct thread_pool {
    explicit thread_pool(int threads) { if (threads != 1) throw std::runtime_error("Unbounded worker"); }
    ~thread_pool() { Complete(); }
    template<class F> auto submit_task(F fn) {
        if (pending) throw std::runtime_error("Concurrent allocation jobs");
        auto task = std::make_shared<std::packaged_task<decltype(fn())()>>(std::move(fn));
        auto result = task->get_future();
        pending = [task] { (*task)(); };
        return result;
    }
};
}
constexpr int S_FALSE = 1;
constexpr uint32_t D3D11_QUERY_EVENT = 0, D3D11_ASYNC_GETDATA_DONOTFLUSH = 1;
struct D3D11_QUERY_DESC { uint32_t Query, MiscFlags; };
struct ID3D11Query { bool ready = true; };
namespace Util { void SetResourceName(ID3D11Query*, const char*, uint32_t) {} }
struct ID3D11Device {
    uint32_t flags = 0; int removed = 0;
    bool failQueryCreation = false;
    std::vector<std::unique_ptr<ID3D11Query>> queries;
    auto GetCreationFlags() const { return flags; }
    auto GetDeviceRemovedReason() const { return removed; }
    int CreateQuery(const D3D11_QUERY_DESC*, ID3D11Query** result) {
        if (!BS::executing) throw std::runtime_error("Upload query allocated on render thread");
        if (failQueryCreation) return -1;
        queries.push_back(std::make_unique<ID3D11Query>()); *result = queries.back().get(); return 0;
    }
} deviceStorage;
namespace winrt { template<class T> struct com_ptr {
    T* value = nullptr; T* get() const { return value; } T* operator->() const { return value; }
    T** put() { return &value; }
}; }
namespace DX { void ThrowIfFailed(int result) { if (result) throw std::runtime_error("Injected D3D failure"); } }
constexpr uint32_t D3D11_CREATE_DEVICE_SINGLETHREADED = 1, D3D11_USAGE_DYNAMIC = 2, D3D11_CPU_ACCESS_WRITE = 4;
constexpr uint32_t D3D11_MAP_WRITE_DISCARD = 1, D3D11_MAP_WRITE_NO_OVERWRITE = 2;
struct D3D11_BUFFER_DESC { uint32_t ByteWidth = 0, Usage = 0, BindFlags = 0, CPUAccessFlags = 0; };
struct D3D11_MAPPED_SUBRESOURCE { void* pData; };
struct D3D11_SUBRESOURCE_DATA { const void* pSysMem; UINT SysMemPitch, SysMemSlicePitch; };
constexpr uint32_t D3D11_BIND_SHADER_RESOURCE = 1, D3D11_BIND_VERTEX_BUFFER = 2;
constexpr uint32_t D3D11_BIND_UNORDERED_ACCESS = 4, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS = 8;
struct D3D11_BOX { UINT left, top, front, right, bottom, back; };
struct Buffer {
    static inline uint64_t aliveBytes = 0, peakBytes = 0;
    D3D11_BUFFER_DESC desc;
    std::vector<uint8_t> payload;
    struct Resource { Buffer* value; Buffer* get() const { return value; } } resource;
    explicit Buffer(uint32_t size) : desc{size}, payload(size), resource{this} {
        aliveBytes += size; peakBytes = std::max(peakBytes, aliveBytes);
    }
    Buffer(const D3D11_BUFFER_DESC& input, D3D11_SUBRESOURCE_DATA* initial, const char*, ID3D11Device*) : Buffer(input.ByteWidth) {
        if (!BS::executing) throw std::runtime_error("Upload buffer allocated on render thread");
        if (!initial || !initial->pSysMem) throw std::runtime_error("Upload buffer backing pages were not initialized");
        std::memcpy(payload.data(), initial->pSysMem, payload.size());
    }
    ~Buffer() { aliveBytes -= desc.ByteWidth; }
};
unsigned allocations = 0, failAllocation = 0;
std::unique_ptr<Buffer> Allocate(uint32_t bytes) {
    if (++allocations == failAllocation) throw std::runtime_error("injected allocation failure");
    return std::make_unique<Buffer>(bytes);
}
using ID3D11Buffer = Buffer;
auto RawBuffer(uint32_t bytes, uint32_t, uint32_t, const char* name, ID3D11Device* = nullptr) {
    if (std::string(name) == "GrassOptimizations::RecordPool" && !BS::executing)
        throw std::runtime_error("Source pool allocated on render thread");
    return Allocate(bytes);
}
template<class T> auto Structured(uint32_t count, bool, bool, const char*) { return Allocate(count * uint32_t(sizeof(T))); }
namespace GrassInstancePacking { constexpr uint32_t kStride = 16; }
struct Group {
    const void* identity = nullptr;
    struct { Buffer* value = nullptr; Buffer* get() const { return value; } explicit operator bool() const { return value; } } buffer;
    uint32_t count = 0;
    std::shared_ptr<std::vector<std::array<uint8_t, 16>>> compact;
    std::shared_ptr<std::vector<uint8_t>> bytes;
};
struct Lifetime { std::atomic_bool alive{true}; };
struct Source {
    std::shared_ptr<Lifetime> lifetime = std::make_shared<Lifetime>();
    const void* identity = lifetime.get();
    uint64_t generation = 1;
    bool compactRecords = false;
    std::vector<Group> groups;
};
bool Compatible(const Source&, const Source&) { return true; }
struct RecordAllocation { uint32_t base = UINT32_MAX, stride = 32; };
struct CullResult { uint32_t capacity = 0, slots = 0; };
struct CullBuffers {
    std::unique_ptr<Buffer> output, extras, arguments;
    uint32_t capacity = 0, argumentCapacity = 0;
    bool packed = false;
    GrassPolicy::CullCapacityRetention retention;
};
struct Bucket {
    std::vector<Source> sources{{}};
    uint32_t RecordStride() const { return records ? records->stride : 32; }
    uint32_t RecordUnits() const { return recordsCapacity * RecordStride() / 16; }
    std::shared_ptr<RecordAllocation> records;
    uint32_t recordsCapacity = 0, instances = 0;
    GrassRecordRanges::Dirty dirtyRecords;
    CullResult result;
    struct { bool prepared = true, empty = false; } plan;
    struct { void Clear() {} } outcomes;
    int culling = 0;
};
RECORD_HELPERS
struct Copy { UINT source, destination, bytes; };
struct Context {
    std::vector<Copy> copies;
    std::vector<uint32_t> mapModes;
    bool failMap = false;
    bool failQuery = false;
    unsigned queryPolls = 0, queryEnds = 0;
    int GetData(ID3D11Query* query, void*, UINT, UINT flags) {
        if (flags != D3D11_ASYNC_GETDATA_DONOTFLUSH) throw std::runtime_error("Upload query flushed the GPU");
        ++queryPolls; return failQuery ? -2 : query->ready ? 0 : S_FALSE;
    }
    void End(ID3D11Query*) { ++queryEnds; }
    void GetDevice(ID3D11Device** out) { *out = &deviceStorage; }
    int Map(Buffer* target, UINT, uint32_t mode, UINT, D3D11_MAPPED_SUBRESOURCE* mapped) {
        if (failMap) return -1;
        mapModes.push_back(mode);
        if (mode == D3D11_MAP_WRITE_DISCARD) std::fill(target->payload.begin(), target->payload.end(), uint8_t{0});
        mapped->pData = target->payload.data(); return 0;
    }
    void Unmap(Buffer*, UINT) {}
    void CopySubresourceRegion(Buffer* target, UINT, UINT offset, UINT, UINT, Buffer* source, UINT, const D3D11_BOX* box) {
        if (box->right > source->desc.ByteWidth || offset + box->right - box->left > target->desc.ByteWidth)
            throw std::runtime_error("Record relocation exceeds pool bounds");
        copies.push_back({box->left, offset, box->right - box->left});
        std::memcpy(target->payload.data() + offset, source->payload.data() + box->left, box->right - box->left);
    }
};
struct GrassBucketRenderer { struct Impl {
    uint64_t residentRecordBytes = 0, resultBytes = 0;
    uint32_t frame = 0;
    bool recordLayoutDirty = true;
    RECORD_FIELDS
    std::vector<Bucket> buckets, dormantBuckets;
    std::unique_ptr<Buffer> recordPool;
    std::unique_ptr<Context> context = std::make_unique<Context>();
    CullBuffers cullBuffers;
    std::vector<Bucket*> cullingBuckets;
    std::atomic_uint64_t publishedResultBytes{0};
    std::atomic_bool diagnostics{false};
    uint64_t uploadedRecordBuckets = 0, uploadedRecordBytes = 0, reusedRecordBuckets = 0;
    struct { uint64_t uploadedRecordBytes = 0; } frameWork;
    bool EnsureRecords(Bucket&);
    void ReuseRecordBuffers(std::vector<Bucket>&);
    template <bool Detailed> void ReuseRecordBuffersDetailed(std::vector<Bucket>&);
    bool MakeRecordRoom(uint64_t);
    bool EnsureResult(Bucket&, uint32_t, uint32_t);
    GrassPolicy::Settings frameSettings;
    bool framePackedSurvivors = false;
    void PrepareRecordPool(uint32_t&);
    void BeginRecordTransfer(uint32_t);
    void AdvanceRecordTransfer(uint32_t&);
    void UploadRecords(uint32_t);
    template <bool Detailed> void UploadRecordsDetailed(uint32_t);
    void DrainRecords() {
        uint32_t budget = GrassPolicy::kRecordMaintenanceBytes;
        ++frame; PrepareRecordPool(budget);
        BS::Complete();
        for (unsigned attempt = 0; recordTransfer && attempt < 1000; ++attempt) {
            budget = GrassPolicy::kRecordMaintenanceBytes;
            ++frame; PrepareRecordPool(budget);
        }
        if (recordTransfer) throw std::runtime_error("Migration made no progress");
    }
    void PrepareCullBuffers(uint32_t, uint32_t);
    void RetireCulling();
}; };
PRODUCTION_METHODS
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void ResetProbe() { allocations = failAllocation = 0; Buffer::peakBytes = Buffer::aliveBytes; }
Bucket OwnedBucket(uint32_t groups, uint32_t count) {
    Bucket bucket; bucket.instances = groups * count; bucket.sources[0].compactRecords = true;
    for (uint32_t index = 0; index < groups; ++index) {
        Group group; group.count = count;
        group.compact = std::make_shared<std::vector<std::array<uint8_t, 16>>>(count);
        for (auto& record : *group.compact) record.fill(uint8_t(index + 1));
        bucket.sources[0].groups.push_back(std::move(group));
    }
    return bucket;
}
void ChangeOwnedGroup(Bucket& bucket, size_t index, uint8_t value) {
    auto& group = bucket.sources[0].groups[index];
    group.compact = std::make_shared<std::vector<std::array<uint8_t, 16>>>(*group.compact);
    for (auto& record : *group.compact) record.fill(value);
    ++bucket.sources[0].generation;
}
void VerifyOwnedRecords(const GrassBucketRenderer::Impl& state) {
    for (const auto& bucket : state.buckets) {
        Require(bucket.dirtyRecords.Empty(), "Published bucket still has dirty intervals");
        size_t offset = size_t(bucket.records->base) * 16;
        for (const auto& source : bucket.sources) for (const auto& group : source.groups) {
            Require(std::memcmp(state.recordPool->payload.data() + offset, group.compact->data(), size_t(group.count) * 16) == 0,
                "Partial upload or migration lost unchanged records");
            offset += size_t(group.count) * 16;
        }
    }
}
void TestRecordReuseAndMigration() {
    for (uint32_t changed : {0u, 2048u, 4095u}) {
        GrassBucketRenderer::Impl state; state.buckets.push_back(OwnedBucket(4096, 64));
        Require(state.EnsureRecords(state.buckets[0]), "Reuse reservation failed");
        state.DrainRecords(); state.UploadRecords(GrassPolicy::kRecordMaintenanceBytes);
        auto previous = state.buckets[0], next = previous;
        ++next.sources[0].generation;
        Require(SameRecords(next, previous) && RecordLayoutHash(next) == RecordLayoutHash(previous) &&
            ChangedRecordRanges(next, previous).Empty(), "Generation-only replacement lost immutable records");
        next.sources[0].lifetime = std::make_shared<Lifetime>();
        Require(!SameRecords(next, previous) && ChangedRecordRanges(next, previous).Count() == next.instances,
            "Reused source address retained a previous owner's records");
        next = previous; ChangeOwnedGroup(next, changed, 177);
        next.dirtyRecords = ChangedRecordRanges(next, previous);
        Require(!SameRecords(next, previous) && next.dirtyRecords.Count() == 64 &&
            next.dirtyRecords.Prefix() == changed * 64, "One changed group invalidated unrelated records");
        std::vector<Bucket> candidates{previous};
        state.buckets[0] = next; state.buckets[0].records.reset(); state.residentRecordBytes = 0;
        state.ReuseRecordBuffers(candidates);
        Require(state.buckets[0].records && !candidates[0].records && state.buckets[0].dirtyRecords.Count() == 64,
            "Allocation reuse did not apply the group-range plan");
        state.UploadRecords(16);
        Require(state.buckets[0].dirtyRecords.Count() == 63, "Partial upload did not consume exactly one record");
        state.buckets.push_back(OwnedBucket(1, 1));
        Require(state.EnsureRecords(state.buckets[1]), "Reuse migration reservation failed");
        uint32_t budget = GrassPolicy::kRecordMaintenanceBytes; state.PrepareRecordPool(budget);
        Require(bool(state.recordTransfer), "Clean-island migration was not exercised");
        previous = state.buckets[0]; next = previous; ChangeOwnedGroup(next, (changed + 2048) % 4096, 233);
        next.dirtyRecords = ChangedRecordRanges(next, previous); state.buckets[0] = next;
        Require(next.dirtyRecords.Count() == 127, "Rebuild lost prior unfinished upload intervals");
        state.DrainRecords(); state.UploadRecords(4096); VerifyOwnedRecords(state);

        previous = state.buckets[0]; next = previous;
        std::swap(next.sources[0].groups.front(), next.sources[0].groups.back());
        Require(ChangedRecordRanges(next, previous).Count() == 128, "Reordering retained misplaced records");
        next = previous; next.sources[0].groups.erase(next.sources[0].groups.begin() + 2048); next.instances -= 64;
        Require(ChangedRecordRanges(next, previous).Count() == 2047 * 64, "Removal retained a shifted suffix");
        next = previous; next.sources[0].compactRecords = false;
        Require(ChangedRecordRanges(next, previous).Count() == next.instances, "Record format change reused encoded bytes");
    }
    GrassBucketRenderer::Impl state; state.buckets.push_back(OwnedBucket(1, 128));
    Require(state.EnsureRecords(state.buckets[0]), "Multi-interval group reservation failed");
    state.DrainRecords(); state.UploadRecords(4096);
    auto& bucket = state.buckets[0];
    bucket.dirtyRecords.Add(1, 2); bucket.dirtyRecords.Add(100, 101);
    state.UploadRecords(16); Require(bucket.dirtyRecords.Count() == 1 && bucket.dirtyRecords.Prefix() == 100,
        "Upload budget jumped over a pending interval");
    state.UploadRecords(16); VerifyOwnedRecords(state);
}
void TestDirtyRanges() {
    GrassRecordRanges::Dirty dirty(10000);
    for (uint32_t i = 0; i < 130; i += 2) dirty.Add(i, i + 1);
    Require(dirty.Ranges().size() == 1 && dirty.Count() == dirty.Total(), "Fragmentation exceeded its bound");
    dirty.Consume(0); Require(dirty.Count() == 10000, "Empty progress discarded pending records");
    dirty.Consume(10000); Require(dirty.Empty() && dirty.CleanRange(0).Count() == 10000, "Clean range accounting failed");
    dirty.Add(10, 20); dirty.Add(30, 40, 10);
    Require(dirty.Ranges().size() == 1 && dirty.Count() == 30 && dirty.Prefix() == 10,
        "Nearby dirty intervals were not coalesced");
    bool rejected = false;
    try { dirty.Consume(31); } catch (const std::length_error&) { rejected = true; }
    Require(rejected && dirty.Count() == 30, "Invalid upload progress changed retained state");
}
void TestRebuildDuringUploads() {
    GrassBucketRenderer::Impl state; state.buckets.push_back(OwnedBucket(256, 64));
    Require(state.EnsureRecords(state.buckets[0]), "Repeated rebuild reservation failed");
    state.DrainRecords(); state.UploadRecords(GrassPolicy::kRecordMaintenanceBytes);
    std::mt19937 random(0x47524153);
    for (uint32_t revision = 0; revision < 2000; ++revision) {
        const auto previous = state.buckets[0]; auto next = previous;
        auto& groups = next.sources[0].groups;
        ChangeOwnedGroup(next, random() % groups.size(), uint8_t(random()));
        if (revision % 5 == 0) std::swap(groups.front(), groups.back());
        if (revision % 11 == 0 && groups.size() > 128) {
            groups.erase(groups.begin() + random() % groups.size()); next.instances -= 64;
        } else if (revision % 13 == 0 && groups.size() < 256) {
            groups.push_back(OwnedBucket(1, 64).sources[0].groups[0]); next.instances += 64;
        }
        next.dirtyRecords = ChangedRecordRanges(next, previous); state.buckets[0] = std::move(next);
        ++state.frame; state.UploadRecords(revision % 50 ? 16 * (1 + random() % 32) : GrassPolicy::kRecordMaintenanceBytes);
        const auto& current = state.buckets[0]; std::vector<uint8_t> expected(size_t(current.instances) * 16);
        size_t offset = 0;
        for (const auto& group : current.sources[0].groups) {
            std::memcpy(expected.data() + offset, group.compact->data(), size_t(group.count) * 16); offset += size_t(group.count) * 16;
        }
        for (uint32_t index = 0; index <= current.dirtyRecords.Ranges().size(); ++index) {
            const auto clean = current.dirtyRecords.CleanRange(index);
            Require(std::memcmp(state.recordPool->payload.data() + size_t(current.records->base + clean.first) * 16,
                expected.data() + size_t(clean.first) * 16, size_t(clean.Count()) * 16) == 0,
                "Rebuild published stale or shifted records during a partial upload");
        }
    }
    state.UploadRecords(GrassPolicy::kRecordMaintenanceBytes); VerifyOwnedRecords(state);
}
void TestNativeRecordIdentity() {
    GrassBucketRenderer::Impl state; state.buckets.push_back(OwnedBucket(2, 64));
    auto& bucket = state.buckets[0]; bucket.sources[0].compactRecords = false;
    for (auto& group : bucket.sources[0].groups) {
        group.bytes = std::make_shared<std::vector<uint8_t>>(size_t(group.count) * 32, uint8_t{19}); group.compact.reset();
    }
    Require(state.EnsureRecords(bucket), "Native reuse reservation failed");
    state.DrainRecords(); state.UploadRecords(4096);
    auto next = bucket; ++next.sources[0].generation;
    Require(SameRecords(next, bucket) && ChangedRecordRanges(next, bucket).Empty(), "Owned native records lost cross-generation reuse");
    next.sources[0].groups[1].bytes = std::make_shared<std::vector<uint8_t>>(64 * 32, uint8_t{37});
    Require(ChangedRecordRanges(next, bucket).Count() == 64, "Native byte snapshot replacement was missed");
    Buffer native(64 * 32);
    for (auto& group : bucket.sources[0].groups) { group.buffer.value = &native; group.identity = &native; }
    next = bucket; ++next.sources[0].generation;
    Require(!SameRecords(next, bucket) && ChangedRecordRanges(next, bucket).Count() == bucket.instances,
        "Mutable native buffer retained stale cross-generation content");
    next = bucket;
    Require(SameRecords(next, bucket), "Unchanged native buffers unnecessarily lost reuse");
}
void TestReorderedBucketReuse() {
    for (bool insertNew : {false, true}) {
        GrassBucketRenderer::Impl state;
        state.buckets = {OwnedBucket(64, 64), OwnedBucket(64, 64)};
        for (auto& bucket : state.buckets) Require(state.EnsureRecords(bucket), "Reordered bucket reservation failed");
        state.DrainRecords(); state.UploadRecords(GrassPolicy::kRecordMaintenanceBytes);
        auto previous = state.buckets;
        std::swap(state.buckets[0], state.buckets[1]);
        for (auto& bucket : state.buckets) {
            ChangeOwnedGroup(bucket, 32, 73); bucket.records.reset();
        }
        if (insertNew) state.buckets.insert(state.buckets.begin(), OwnedBucket(1, 1));
        state.residentRecordBytes = 0;
        const auto first = previous[1].records, second = previous[0].records;
        state.ReuseRecordBuffers(previous);
        const size_t offset = size_t(insertNew);
        Require(state.buckets[offset].records == first && state.buckets[offset + 1].records == second &&
            state.buckets[offset].dirtyRecords.Count() == 64 && state.buckets[offset + 1].dirtyRecords.Count() == 64,
            "Reordered compatible buckets discarded their own unchanged records");
        if (insertNew) {
            Require(!state.buckets[0].records, "New bucket stole records from a reusable source");
            Require(state.EnsureRecords(state.buckets[0]), "New source reservation failed");
            state.DrainRecords();
        }
        state.context->copies.clear();
        state.UploadRecords(GrassPolicy::kRecordMaintenanceBytes); VerifyOwnedRecords(state);
        uint32_t uploaded = 0; for (const auto& copy : state.context->copies) uploaded += copy.bytes;
        Require(uploaded == 2048 + (insertNew ? 16u : 0u), "Reordered buckets re-uploaded unchanged records");
    }
}
int main() {
    try {
        TestReorderedBucketReuse();
        TestRecordReuseAndMigration(); TestDirtyRanges(); TestRebuildDuringUploads(); TestNativeRecordIdentity(); ResetProbe();
        {
            const std::array<GrassRecordLayout::Range, 2> gaps{{{0, 10}, {20, 6}}};
            const std::array<uint32_t, 2> sizes{6, 10};
            const auto retry = GrassRecordLayout::Place(gaps, sizes);
            Require(retry == std::vector<uint32_t>{20, 0},
                "Alternative placement must use the original gaps before committing addresses");
            const std::array<uint32_t, 2> fits{10, 6};
            Require(GrassRecordLayout::Place(gaps, fits) == std::vector<uint32_t>{0, 20},
                "A successful first placement must never be replaced");
            const std::array<uint32_t, 2> impossible{17, 1};
            Require(GrassRecordLayout::Place(gaps, impossible) == std::vector<uint32_t>{UINT32_MAX, 0},
                "An unsuccessful retry must preserve the existing partial placement");
        }

        {
            GrassBucketRenderer::Impl state;
            state.buckets.resize(2);
            for (auto& bucket : state.buckets) {
                bucket.instances = 65;
                Require(state.EnsureRecords(bucket), "Record reservation failed");
            }
            Require(!allocations, "Record reservation must not allocate GPU storage");
            state.DrainRecords();
            Require(state.buckets[0].records->base == 0 && state.buckets[1].records->base == 256,
                "Pool did not assign disjoint capacity ranges");
            state.buckets[0].dirtyRecords = GrassRecordRanges::Dirty(state.buckets[0].instances);
            state.buckets[1].dirtyRecords.Consume(32);
            auto* retained = state.recordPool.get();
            ResetProbe();
            for (unsigned i = 0; i < 1000; ++i) state.DrainRecords();
            Require(!allocations && state.recordPool.get() == retained && state.context->copies.empty(),
                "Stable frames must neither copy records nor reallocate");
            state.buckets.emplace_back(); state.buckets.back().instances = 1;
            Require(state.EnsureRecords(state.buckets.back()), "Streaming reservation failed");
            failAllocation = 1;
            state.DrainRecords();
            Require(state.recordFailureFrame && !state.recordTransfer, "Failed asynchronous result was not retired");
            Require(state.recordPool.get() == retained && state.buckets.back().records->base == UINT32_MAX,
                "Failed pool growth changed a retained allocation");
            state.frame += GrassPolicy::kRecordAllocationRetryFrames;
            ResetProbe(); state.DrainRecords();
            Require(state.context->copies.size() == 2 && state.context->copies[0].bytes == 65 * 32 &&
                state.context->copies[1].bytes == 32 * 32 && state.buckets.back().records->base == 512,
                "Pool relocation did not preserve exactly the clean prefixes");
            Require(!state.buckets[1].dirtyRecords.Empty() && state.buckets[1].dirtyRecords.Prefix() == 32,
                "Relocation lost the dirty upload suffix");
            const auto copies = state.context->copies.size();
            state.residentRecordBytes -= state.buckets.front().recordsCapacity * GrassPolicy::kRecordBytes;
            state.buckets.erase(state.buckets.begin());
            state.buckets.emplace_back(); state.buckets.back().instances = 128;
            Require(state.EnsureRecords(state.buckets.back()), "Gap reuse reservation failed");
            ResetProbe(); state.DrainRecords();
            Require(!allocations && state.context->copies.size() == copies && state.buckets.back().records->base == 0 &&
                    !state.buckets.back().dirtyRecords.Empty() && state.buckets.back().dirtyRecords.Prefix() == 0,
                "Streaming gap reuse reallocated, copied retained records, or lost the new upload");
        }
        {
            GrassBucketRenderer::Impl state;
            state.buckets.resize(2);
            for (auto& bucket : state.buckets) bucket.instances = 1;
            state.buckets[0].sources[0].compactRecords = true;
            for (auto& bucket : state.buckets) Require(state.EnsureRecords(bucket), "Mixed reservation failed");
            state.DrainRecords();
            Require(state.residentRecordBytes == 48 && state.buckets[1].records->base == 1,
                "Mixed pool lost its 16-byte allocation units");
            for (auto& bucket : state.buckets) bucket.dirtyRecords = GrassRecordRanges::Dirty(bucket.instances);
            state.buckets.emplace_back(); state.buckets.back().instances = 1;
            Require(state.EnsureRecords(state.buckets.back()), "Mixed growth reservation failed");
            state.DrainRecords();
            Require(state.context->copies.size() == 2 && state.context->copies[0].bytes == 16 &&
                state.context->copies[1].bytes == 32 && state.context->copies[1].source == 16,
                "Mixed relocation changed a source stride");
            state.buckets[0].sources[0].compactRecords = false;
            Require(state.EnsureRecords(state.buckets[0]) && state.residentRecordBytes == 96 &&
                !state.buckets[0].dirtyRecords.Empty() && !state.buckets[0].dirtyRecords.Prefix(),
                "Compact-to-raw transition reused encoded records");
            state.DrainRecords();
            state.buckets[0].sources[0].compactRecords = true;
            Require(state.EnsureRecords(state.buckets[0]) && state.residentRecordBytes == 80,
                "Raw-to-compact transition underflowed reservation accounting");
            state.DrainRecords();
        }
        {
            GrassBucketRenderer::Impl state;
            state.buckets.resize(8);
            for (auto& bucket : state.buckets) {
                bucket.instances = GrassPolicy::kMaxBatchInstances;
                Require(state.EnsureRecords(bucket), "Large reservation failed");
            }
            state.DrainRecords(); state.buckets[0].dirtyRecords = GrassRecordRanges::Dirty(state.buckets[0].instances);
            state.buckets.emplace_back(); state.buckets.back().instances = 1;
            Require(state.EnsureRecords(state.buckets.back()), "Pressure reservation failed");
            ResetProbe(); state.DrainRecords();
            Require(Buffer::peakBytes <= GrassPolicy::kMaxResidentRecordBytes + GrassPolicy::kRecordUploadRingBytes && !state.buckets[0].dirtyRecords.Empty() &&
                state.buckets[0].dirtyRecords.Prefix() == 0, "Pressure rebuild exceeded budget or retained discarded data");
            state.dormantBuckets.push_back(std::move(state.buckets[0])); state.buckets.erase(state.buckets.begin());
            Require(state.MakeRecordRoom(70 * MiB) && state.dormantBuckets.empty(),
                "Dormant reservations prevented active growth");
        }
        {
            GrassBucketRenderer::Impl state;
            state.buckets.resize(2);
            for (auto& bucket : state.buckets) {
                bucket.instances = 200000;
                Require(state.EnsureRecords(bucket), "Migration reservation failed");
            }
            state.DrainRecords();
            for (auto& bucket : state.buckets) bucket.dirtyRecords = GrassRecordRanges::Dirty(bucket.instances);
            auto* old = state.recordPool.get();
            std::fill(old->payload.begin(), old->payload.end(), uint8_t{91});
            state.buckets.emplace_back(); state.buckets.back().instances = 1;
            Require(state.EnsureRecords(state.buckets.back()), "Growth reservation failed");
            uint32_t budget = GrassPolicy::kRecordMaintenanceBytes;
            state.PrepareRecordPool(budget);
            Require(state.recordTransfer && state.recordPool.get() == old &&
                state.buckets.back().records->base == UINT32_MAX, "Pending allocation changed visible storage");
            // Rebuilding a retained prefix may invalidate its suffix while migration is pending.
            state.buckets.front().dirtyRecords = GrassRecordRanges::Dirty::Full(state.buckets.front().instances); state.buckets.front().dirtyRecords.Consume(100);
            std::swap(state.buckets[0], state.buckets[1]);
            state.buckets.emplace_back(); state.buckets.back().instances = 1;
            Require(state.EnsureRecords(state.buckets.back()), "Concurrent reservation failed");
            BS::Complete();
            unsigned frames = 0;
            do {
                budget = GrassPolicy::kRecordMaintenanceBytes;
                const auto before = state.context->copies.size();
                state.PrepareRecordPool(budget);
                uint64_t copied = 0;
                for (auto i = before; i < state.context->copies.size(); ++i) copied += state.context->copies[i].bytes;
                Require(copied <= GrassPolicy::kRecordMaintenanceBytes, "Migration exceeded its frame budget");
                if (state.recordTransfer) Require(state.recordPool.get() == old, "Published partial migration");
                ++frames;
            } while (state.recordTransfer && frames < 10);
            Require(frames == 4 && !state.recordTransfer && state.buckets.back().records->base == UINT32_MAX,
                "Migration restarted on rebuild or published an unplanned allocation");
            Require(!state.buckets[1].dirtyRecords.Empty() && state.buckets[1].dirtyRecords.Prefix() == 100,
                "Migration published a stale clean suffix");
            Require(state.recordPool->payload[100] == 91, "Migration changed retained record bytes");
            state.DrainRecords();
            Require(state.buckets.back().records->base != UINT32_MAX, "New reservations did not progress after migration");
        }
        {
            GrassBucketRenderer::Impl state;
            state.buckets.resize(1);
            auto& bucket = state.buckets[0];
            bucket.instances = GrassPolicy::kMaxBatchInstances;
            bucket.sources[0].compactRecords = true;
            for (unsigned i = 0; i < 4; ++i) {
                Group group; group.count = bucket.instances / 4;
                group.compact = std::make_shared<std::vector<std::array<uint8_t, 16>>>(group.count);
                for (auto& record : *group.compact) record.fill(uint8_t(i + 1));
                bucket.sources[0].groups.push_back(group);
            }
            Require(state.EnsureRecords(bucket), "Upload reservation failed");
            state.DrainRecords();
            GrassUploadDetail::SetEnabled(true);
            for (unsigned frame = 0; frame < 5; ++frame) {
                state.frame = frame;
                bucket.dirtyRecords = GrassRecordRanges::Dirty::Full(bucket.instances); bucket.dirtyRecords.Consume(0);
                const auto previous = state.context->copies.size();
                state.UploadRecords(GrassPolicy::kRecordMaintenanceBytes);
                Require(bucket.dirtyRecords.Empty() && state.context->copies.size() == previous + 1,
                    "Adjacent CPU groups did not coalesce into one copy");
                GrassUploadDetail::Publish(frame);
                const auto observation = GrassUploadDetail::Latest();
                Require(observation && observation->uploadCount == 1, "Upload diagnostics lost frame identity");
                const auto& upload = observation->uploads[0];
                Require(upload.completed && upload.stagedBytes == 4 * MiB && upload.submittedBytes == 4 * MiB &&
                    upload.plannedCopies == 4 && upload.copyCommands == 1 && upload.completedBuckets == 1,
                    "Upload diagnostics disagree with production copy commands");
                Require(state.context->mapModes.back() == D3D11_MAP_WRITE_NO_OVERWRITE && !upload.discards,
                    "Upload ring discarded its initialized backing pages");
                for (unsigned group = 0; group < 4; ++group)
                    Require(state.recordPool->payload[group * MiB] == group + 1 &&
                        state.recordPool->payload[(group + 1) * MiB - 1] == group + 1, "Staged payload changed at a group boundary");
            }
            const auto polls = state.context->queryPolls;
            state.UploadRecords(GrassPolicy::kRecordMaintenanceBytes);
            Require(state.context->queryPolls == polls, "Clean records polled upload retirement");
            bucket.dirtyRecords = GrassRecordRanges::Dirty::Full(bucket.instances); bucket.dirtyRecords.Consume(0);
            const auto page = state.recordUpload->next;
            auto* completion = state.recordUpload->completion[page].get(); completion->ready = false;
            const auto maps = state.context->mapModes.size(), copies = state.context->copies.size();
            ++state.frame; state.UploadRecords(GrassPolicy::kRecordMaintenanceBytes);
            GrassUploadDetail::Publish(state.frame);
            const auto& deferred = GrassUploadDetail::Latest()->uploads[0];
            Require(deferred.pageDeferred && deferred.completed && !deferred.maps && !deferred.submittedBytes &&
                state.context->queryPolls == polls + 1 && state.context->mapModes.size() == maps && state.context->copies.size() == copies &&
                state.recordUpload->next == page && !bucket.dirtyRecords.Empty() && !bucket.dirtyRecords.Prefix(),
                "Busy upload page was overwritten or upload progress was committed");
            completion->ready = true; state.context->failQuery = true;
            bool queryFailed = false;
            try { state.UploadRecords(GrassPolicy::kRecordMaintenanceBytes); } catch (const std::runtime_error&) { queryFailed = true; }
            Require(queryFailed && state.recordUpload->pending[page] && !bucket.dirtyRecords.Empty(),
                "Failed retirement query released an in-flight upload page");
            state.context->failQuery = false; state.context->failMap = true;
            bool failed = false;
            ++state.frame;
            try { state.UploadRecords(GrassPolicy::kRecordMaintenanceBytes); } catch (const std::runtime_error&) { failed = true; }
            GrassUploadDetail::Publish(state.frame);
            const auto& failure = GrassUploadDetail::Latest()->uploads[0];
            Require(!failure.completed && failure.submittedBytes == 0 && failure.stagedBytes == 0 &&
                failure.plannedCpuBytes == 4 * MiB && failure.mapAttempts == 1 && failure.maps == 0 && failure.mapResult == -1 &&
                failure.interruptedPhase == GrassUploadDetail::Phase::Map, "Failed map reported completed upload or lost failure evidence");
            GrassUploadDetail::SetEnabled(false);
            Require(failed && !bucket.dirtyRecords.Empty() && bucket.dirtyRecords.Prefix() == 0,
                "Failed staging map published unwritten records");
        }
        {
            GrassBucketRenderer::Impl state;
            state.buckets.resize(1); state.buckets[0].instances = 1;
            Require(state.EnsureRecords(state.buckets[0]), "Query failure reservation failed");
            deviceStorage.failQueryCreation = true; state.DrainRecords(); deviceStorage.failQueryCreation = false;
            Require(!state.recordPool && !state.recordUpload && state.recordFailureFrame,
                "Query allocation failure published incomplete upload ownership");
            state.frame += GrassPolicy::kRecordAllocationRetryFrames; state.DrainRecords();
            Require(state.recordPool && state.recordUpload, "Upload allocation did not recover after retry interval");
        }
        {
            GrassBucketRenderer::Impl state;
            state.buckets.resize(2);
            auto native = std::make_unique<Buffer>(uint32_t(8 * MiB));
            std::fill(native->payload.begin(), native->payload.end(), uint8_t{33});
            auto& raw = state.buckets[0]; raw.instances = GrassPolicy::kMaxBatchInstances;
            Group group; group.count = raw.instances; group.buffer.value = native.get();
            raw.sources[0].groups.push_back(group);
            auto& compact = state.buckets[1]; compact.instances = GrassPolicy::kMaxBatchInstances;
            compact.sources[0].compactRecords = true;
            Group packed; packed.count = compact.instances;
            packed.compact = std::make_shared<std::vector<std::array<uint8_t, 16>>>(packed.count);
            compact.sources[0].groups.push_back(packed);
            for (auto& bucket : state.buckets) Require(state.EnsureRecords(bucket), "Fairness reservation failed");
            state.DrainRecords();
            GrassUploadDetail::SetEnabled(true);
            state.UploadRecords(GrassPolicy::kRecordMaintenanceBytes);
            GrassUploadDetail::Publish(state.frame);
            const auto partial = GrassUploadDetail::Latest();
            Require(partial->uploads[0].completed && partial->uploads[0].completedBuckets == 0 &&
                partial->uploads[0].plannedSourceBufferBytes == 4 * MiB && partial->uploads[0].plannedCpuBytes == 0 &&
                partial->uploads[0].stagedBytes == 0 && partial->uploads[0].mapAttempts == 0 &&
                partial->uploads[0].submittedBytes == 4 * MiB && partial->uploads[0].dirtyBytes == 8 * MiB,
                "GPU-source upload reported CPU staging or confused budget completion with bucket completion");
            GrassUploadDetail::SetEnabled(false);
            Require(!raw.dirtyRecords.Empty() && raw.dirtyRecords.Prefix() == raw.instances / 2 && !compact.dirtyRecords.Empty(),
                "Large GPU source was not split at the budget boundary");
            state.UploadRecords(GrassPolicy::kRecordMaintenanceBytes);
            Require(compact.dirtyRecords.Empty() && !raw.dirtyRecords.Empty(), "Large first bucket starved the next bucket");
            state.UploadRecords(GrassPolicy::kRecordMaintenanceBytes);
            Require(raw.dirtyRecords.Empty() && state.recordPool->payload[8 * MiB - 1] == 33,
                "Partial GPU source did not resume at the correct byte offset");
        }
        for (unsigned failure = 1; failure <= 3; ++failure) {
            GrassBucketRenderer::Impl state;
            ResetProbe(); failAllocation = failure;
            bool threw = false;
            try { state.PrepareCullBuffers(2048, 384); } catch (const std::runtime_error&) { threw = true; }
            Require(threw && !state.cullBuffers.output && !Buffer::aliveBytes,
                "Partial culling allocation leaked or was published");
        }
        {
            GrassBucketRenderer::Impl state;
            ResetProbe(); state.PrepareCullBuffers(65536, 384);
            auto* retained = state.cullBuffers.output.get();
            ResetProbe();
            for (state.frame = 1; state.frame < GrassPolicy::kCullResultTrimFrames; ++state.frame)
                state.PrepareCullBuffers(128, 192);
            Require(!allocations && state.cullBuffers.output.get() == retained, "Outputs shrank during transient low demand");
            failAllocation = 1;
            state.PrepareCullBuffers(128, 192);
            Require(state.cullBuffers.output.get() == retained && logger::warnings, "Optional shrink failure lost usable output");
            ++state.frame; ResetProbe(); state.PrepareCullBuffers(128, 192);
            Require(state.cullBuffers.capacity == 256 && state.resultBytes == Buffer::aliveBytes,
                "Sustained demand did not reclaim shared output storage");
            Bucket bucket; bucket.instances = 100;
            Require(!state.EnsureResult(bucket, 101, 2) && !state.EnsureResult(bucket, 1, 7), "Invalid per-bucket layout was admitted");
            Require(state.EnsureResult(bucket, 0, 2) && !bucket.result.capacity, "Empty bucket retained output slots");
            bool bounded = false;
            try { state.PrepareCullBuffers(UINT32_MAX, 192); } catch (const std::length_error&) { bounded = true; }
            Require(bounded, "Oversized culling output was admitted");
        }
        {
            GrassBucketRenderer::Impl state;
            ResetProbe(); state.PrepareCullBuffers(4096, 192);
            state.frame = globals::state->frameCount = 1;
            state.PrepareCullBuffers(4096, 192);
            state.cullingBuckets.push_back(nullptr);
            state.RetireCulling();
            Require(state.cullBuffers.output && state.cullingBuckets.empty(),
                "End-of-frame retirement released active output or retained bucket pointers");
            ResetProbe();
            for (uint32_t frame = 2; frame <= GrassPolicy::kCullResultTrimFrames; ++frame) {
                globals::state->frameCount = frame;
                state.RetireCulling();
            }
            Require(state.cullBuffers.output && !allocations, "Transient idle frames released shared output");
            ++globals::state->frameCount; state.RetireCulling();
            Require(!state.cullBuffers.output && !state.resultBytes && !Buffer::aliveBytes && !allocations,
                "Sustained idle frames retained shared output storage");
            state.frame = globals::state->frameCount + 1;
            state.PrepareCullBuffers(1, 192);
            Require(state.cullBuffers.output && state.cullBuffers.capacity == 1,
                "Visible grass could not regrow idle output");
        }
        Require(!Buffer::aliveBytes, "Shared pool owners leaked");
        std::cout << "Production shared grass allocation and relocation checks passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
'''.replace("PRODUCTION_METHODS", methods).replace("RECORD_FIELDS", fields).replace("RECORD_HELPERS", helpers)
        self.compile_and_run(driver)

    def compile_and_run(self, driver):
        compiler = os.environ.get("CXX") or shutil.which("cl")
        self.assertIsNotNone(compiler, "Run in the MSVC developer environment")
        with tempfile.TemporaryDirectory(prefix="grass-buffer-lifecycle-") as temporary:
            directory = Path(temporary)
            cpp = directory / "driver.cpp"
            cpp.write_text(driver, encoding="utf-8")
            for devbench in (False, True):
                executable = directory / ("devbench.exe" if devbench else "production.exe")
                command = [compiler, "/nologo", "/std:c++latest", "/EHsc", "/W4", "/WX",
                           "/I" + str(ROOT / "src"), str(cpp), "/Fe:" + str(executable)]
                if devbench:
                    command.append("/DDEVBENCH_BRIDGE_ENABLED")
                result = subprocess.run(command, cwd=directory, capture_output=True, text=True, timeout=300)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                result = subprocess.run([str(executable)], cwd=directory, capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


    def test_retained_texture_pressure(self):
        source = (ROOT / "src/Features/GrassOptimizations/GrassTextureCache.cpp").read_text(encoding="utf-8")
        methods = "\n".join(block(source, signature) for signature in (
            "bool GrassTextureCache::MakeRoom(", "void GrassTextureCache::EndFrame("))
        driver = r'''
#include <algorithm>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <unordered_map>
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
class GrassTextureCache {
public:
    struct Entry { uint32_t lastFrame; std::weak_ptr<const void> residentOwner; };
    static constexpr std::size_t kMaxTextures = 256;
    std::unordered_map<unsigned, Entry> entries;
    bool MakeRoom(uint32_t);
    void EndFrame(uint32_t);
};
METHODS
int main() {
    GrassTextureCache cache;
    auto resident = std::make_shared<int>(0);
    for (unsigned i = 0; i < cache.kMaxTextures; ++i) cache.entries.emplace(i, GrassTextureCache::Entry{100, resident});
    Require(!cache.MakeRoom(100) && !cache.MakeRoom(101), "Active classifications must not churn at capacity");
    cache.EndFrame(102);
    Require(cache.entries.size() == cache.kMaxTextures, "Resident classifications were not retained");
    cache.entries.at(0).lastFrame = 1;
    Require(cache.MakeRoom(102) && !cache.entries.contains(0), "Idle resident blocked a newly visible atlas");
    Require(cache.entries.size() == cache.kMaxTextures - 1, "Admission exceeded its eviction budget");
    cache.entries.emplace(256, GrassTextureCache::Entry{102, resident});
    cache.entries.at(1).lastFrame = 101;
    Require(cache.MakeRoom(102) && cache.entries.contains(256) && cache.entries.contains(1), "Evicted the active working set");
    resident.reset();
    cache.EndFrame(103);
    Require(cache.entries.size() == 1 && cache.entries.contains(256), "Expired owners retained idle entries or evicted an active atlas");
    resident = std::make_shared<int>(1);
    cache.entries.at(256).lastFrame = 0xFFFFFFFEu;
    for (unsigned i = 0; i < cache.kMaxTextures - 1; ++i) cache.entries.emplace(i, GrassTextureCache::Entry{0, resident});
    Require(cache.MakeRoom(1) && !cache.entries.contains(256), "Frame wrap prevented oldest-entry eviction");
    resident.reset();
    cache.EndFrame(2);
    Require(cache.entries.empty(), "Expired owners pinned classifications");
}
'''.replace("METHODS", methods)
        self.compile_and_run(driver)


if __name__ == "__main__":
    unittest.main()
