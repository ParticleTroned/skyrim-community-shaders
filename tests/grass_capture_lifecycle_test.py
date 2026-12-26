"""Exercise the production visibility fast path against native group mutations."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from skylighting_settings_test import block


ROOT = Path(__file__).resolve().parents[1]


class GrassCaptureLifecycleTests(unittest.TestCase):
    def test_direct_loader_tracks_models_and_retains_failure_fallback(self):
        source = (ROOT / "src/Features/GrassOptimizations/GrassBucketRenderer.cpp").read_text(encoding="utf-8")
        pch = (ROOT / "include/PCH.h").read_text(encoding="utf-8")
        detour = "\n".join("template <class T>\n" + block(pch, signature) for signature in (
            "long detour_thunk(std::uintptr_t", "long detour_thunk(REL::RelocationID"))
        hook = block(source, "struct ModelHook") + ";"
        install = block(source, "void GrassBucketRenderer::InstallHooks(")
        model_setup = install[install.index("const auto modelHookError"):install.rindex("}")]
        driver = r'''
#include <cstdint>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
namespace RE {
    struct BGSGrassManager {};
    struct GrassParam {};
    struct BSMultiStreamInstanceTriShape {};
    struct BSFixedString {
        std::string value;
        const char* c_str() const { return value.c_str(); }
    };
}
using Loader = RE::BSMultiStreamInstanceTriShape* (*)(RE::BGSGrassManager*, RE::GrassParam*,
    uint32_t, uint32_t, uint64_t*, RE::BSFixedString*);
namespace REL {
    template<class T> struct Relocation {
        std::add_pointer_t<T> value = nullptr;
        template<class... Args> auto operator()(Args... args) const { return value(args...); }
    };
    struct RelocationID {
        unsigned se, ae;
        std::uintptr_t address() const;
    };
}
using PVOID = void*;
constexpr long NO_ERROR = 0;
long attachError = NO_ERROR;
unsigned errors = 0, warnings = 0, nativeCalls = 0;
RE::BGSGrassManager expectedManager;
RE::GrassParam expectedParam;
RE::BSMultiStreamInstanceTriShape resultShape;
RE::BSMultiStreamInstanceTriShape* nativeResult = &resultShape;
std::string loadedPath;
RE::BSMultiStreamInstanceTriShape* NativeLoader(RE::BGSGrassManager* m, RE::GrassParam* p,
    uint32_t x, uint32_t y, uint64_t* key, RE::BSFixedString* path) {
    Require(m == &expectedManager && p == &expectedParam && x == 0xFFFFFFF4u && y == 12, "Loader arguments changed");
    ++nativeCalls;
    *key = 42;
    if (path) path->value = loadedPath;
    return nativeResult;
}
Loader directLoader = NativeLoader;
std::uintptr_t REL::RelocationID::address() const {
    Require(se == 15214 && ae == 15383, "Hook must intercept the shared grass loader entry");
    return reinterpret_cast<std::uintptr_t>(NativeLoader);
}
namespace Util {
    struct DetourAttachResult { long error; };
    DetourAttachResult InstallDetour(std::uintptr_t target, void** original, void* replacement) {
        Require(target == reinterpret_cast<std::uintptr_t>(NativeLoader), "Wrong loader target");
        Require(original && !*original && replacement, "Invalid original storage or replacement");
        if (attachError == NO_ERROR) {
            *original = reinterpret_cast<void*>(NativeLoader);
            directLoader = reinterpret_cast<Loader>(replacement);
        }
        return {attachError};
    }
}
namespace SKSE::log {
    template<class... Args> void error(const char*, Args&&...) { ++errors; }
}
namespace stl { DETOUR }
namespace logger {
    template<class... Args> void warn(const char*, Args&&...) { ++warnings; }
    void info(const char*) {}
}
using Records = std::vector<std::pair<RE::BSMultiStreamInstanceTriShape*, std::string>>;
namespace GrassPlacement {
    Records records;
    bool hooksReady = false;
    void SetHooksReady(bool ready) { hooksReady = ready; }
    void RecordModel(RE::BSMultiStreamInstanceTriShape* object, const char* path) { records.emplace_back(object, path); }
}
struct Renderer {
    Records records;
    void RecordModel(RE::BSMultiStreamInstanceTriShape* object, const char* path) { records.emplace_back(object, path); }
    void QueueCapture(RE::BSMultiStreamInstanceTriShape*) {}
    void CaptureAttached() {}
};
namespace globals::features {
    struct Feature {
        Renderer renderer;
        Renderer& GetRenderer() { return renderer; }
    } grassOptimizations;
}
HOOK
struct GrassBucketRenderer {
    struct Impl { bool installed = false; } state;
    Impl* impl = &state;
    void InstallHooks() { MODEL_SETUP }
};
int main() {
    auto& rendererRecords = globals::features::grassOptimizations.renderer.records;
    for (long error : {5L, NO_ERROR}) {
        attachError = error;
        errors = warnings = nativeCalls = 0;
        directLoader = NativeLoader;
        ModelHook::func.value = nullptr;
        GrassPlacement::records.clear();
        rendererRecords.clear();
        GrassBucketRenderer renderer;
        renderer.InstallHooks();
        Require(renderer.state.installed, "Model tracking failure must not disable visibility-based rendering");
        Require(GrassPlacement::hooksReady == (error == NO_ERROR), "Placement readiness ignored attach failure");
        Require(errors == (error == NO_ERROR ? 0u : 1u) && warnings == errors, "Attach failure was not reported");
        Require((ModelHook::func.value != nullptr) == (error == NO_ERROR), "Original storage was not retained safely");
        Records expected;
        for (bool hasShape : {true, false}) for (bool hasPath : {true, false}) {
            nativeResult = hasShape ? &resultShape : nullptr;
            for (const char* model : {"grass/a.nif", "grass/a.nif", "grass/b.nif"}) {
                loadedPath = model;
                RE::BSFixedString path;
                uint64_t key = 0;
                const auto before = nativeCalls;
                Require(directLoader(&expectedManager, &expectedParam, 0xFFFFFFF4u, 12, &key, hasPath ? &path : nullptr) == nativeResult,
                    "Direct loader result changed");
                Require(nativeCalls == before + 1 && key == 42, "Original loader was not called exactly once");
                if (hasPath) Require(path.value == model, "Model output changed");
                if (error == NO_ERROR && hasShape && hasPath) expected.emplace_back(&resultShape, model);
                Require(GrassPlacement::records == expected && rendererRecords == expected,
                    "Direct loads must publish the returned model to both consumers, including reused shapes");
            }
        }
    }
}
'''.replace("DETOUR", detour).replace("HOOK", hook).replace("MODEL_SETUP", model_setup)
        result = self.compile_and_run(driver, False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_native_settings_after_plugin_overrides(self):
        source = (ROOT / "src/Features/GrassOptimizations/GrassBucketRenderer.cpp").read_text(encoding="utf-8")
        method = block(source, "void GrassBucketRenderer::Impl::ReadNativeSettings(")
        driver = r'''
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "Features/GrassOptimizations/GrassFadePolicy.h"
namespace RE {
    unsigned reads = 0, lookups = 0;
    struct Setting { float value; float GetFloat() const { ++reads; return value; } };
    std::map<std::string, Setting> ini;
    Setting* GetINISetting(const char* key) {
        ++lookups;
        const auto entry = ini.find(key); return entry == ini.end() ? nullptr : &entry->second;
    }
}
namespace globals {
    struct State { std::atomic_uint32_t frameCountAtomic{UINT32_MAX}; } stateStorage;
    State* state = &stateStorage;
}
struct GrassBucketRenderer { struct Impl {
    float nativeRenderDistance = 8000;
    bool nativeSettingsReady = false;
    uint32_t nativeSettingsFrame = 0;
    RE::Setting* fadeInSetting = nullptr;
    GrassPolicy::FadePolicy fadePolicy;
    void ReadNativeSettings();
}; };
METHOD
int main() {
    GrassBucketRenderer::Impl state;
    RE::ini["fGrassStartFadeDistance:Grass"].value = 40000;
    RE::ini["fGrassFadeRange:Grass"].value = 0;
    RE::ini["fGrassFadeInTime:Grass"].value = .25f;
    state.ReadNativeSettings();
    if (!state.nativeSettingsReady || state.nativeRenderDistance != 40000 || state.fadePolicy.Evaluate(.125f) != .5f) return 1;
    if (RE::lookups != 3 || RE::reads != 3) return 2;
    RE::ini["fGrassFadeInTime:Grass"].value = 2.f;
    state.ReadNativeSettings();
    if (RE::reads != 3 || state.fadePolicy.Evaluate(.125f) != .5f) return 3;
    ++globals::state->frameCountAtomic;
    std::mutex captureMutex;
    {
        std::vector<std::jthread> workers;
        for (int i = 0; i < 16; ++i) workers.emplace_back([&] {
            std::scoped_lock lock(captureMutex);
            state.ReadNativeSettings();
            if (state.fadePolicy.Evaluate(.25f) != .125f) std::terminate();
        });
    }
    if (RE::lookups != 3 || RE::reads != 4) return 4;
    for (float invalid : {-1.f, INFINITY, NAN, 100001.f}) {
        const auto previousDistance = state.nativeRenderDistance;
        ++globals::state->frameCountAtomic;
        RE::ini["fGrassFadeInTime:Grass"].value = invalid;
        state.ReadNativeSettings();
        if (state.fadePolicy.Evaluate(0.f) != 1.f || state.nativeRenderDistance != previousDistance) return 5;
        for (auto& [key, setting] : RE::ini) setting.value = invalid;
        state.nativeSettingsReady = false;
        state.ReadNativeSettings();
        if (state.nativeRenderDistance != 8000 || state.fadePolicy.Evaluate(0.f) != 1.f) return 6;
    }
    state.nativeSettingsReady = false;
    RE::ini.clear(); state.ReadNativeSettings();
    if (state.nativeRenderDistance != 8000 || state.fadePolicy.Evaluate(0.f) != 1.f) return 7;
}
'''.replace("METHOD", method)
        result = self.compile_and_run(driver, False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_queued_shape_retention_excludes_destruction(self):
        runtime = (ROOT / "src/Features/GrassOptimizations/GrassRuntime.h").read_text(encoding="utf-8")
        method = block(runtime, "inline RE::NiPointer<RE::BSMultiStreamInstanceTriShape> TryRetainShape(")
        driver = r'''
#include "Utils/NiRefCount.h"
#include <atomic>
#include <cstdint>
#include <stdexcept>
#include <thread>
#include <utility>
namespace RE {
    namespace stl { template<class T> using atomic_ref = std::atomic_ref<T>; }
    struct BSMultiStreamInstanceTriShape {
        uint32_t _refCount = 1;
        std::atomic_bool deleted{false};
        void IncRefCount() { ++stl::atomic_ref{_refCount}; }
        void DecRefCount() { if (--stl::atomic_ref{_refCount} == 0) deleted = true; }
    };
    template<class T> struct NiPointer {
        T* value = nullptr;
        NiPointer() = default;
        explicit NiPointer(T* pointer) : value(pointer) { if (value) value->IncRefCount(); }
        NiPointer(NiPointer&& other) noexcept : value(std::exchange(other.value, nullptr)) {}
        NiPointer(const NiPointer&) = delete;
        ~NiPointer() { if (value) value->DecRefCount(); }
        explicit operator bool() const { return value != nullptr; }
    };
}
METHOD
int main() {
    RE::BSMultiStreamInstanceTriShape live;
    { auto held = TryRetainShape(&live); if (!held || live._refCount != 2) return 1; }
    if (live._refCount != 1 || live.deleted) return 2;
    for (auto count : {0u, UINT32_MAX - 1, UINT32_MAX}) {
        RE::BSMultiStreamInstanceTriShape expired;
        expired._refCount = count;
        if (TryRetainShape(&expired) || expired._refCount != count) return 3;
    }
    for (unsigned repeat = 0; repeat < 128; ++repeat) {
        RE::BSMultiStreamInstanceTriShape racing;
        {
            std::jthread release([&] { racing.DecRefCount(); });
            auto held = TryRetainShape(&racing);
            release.join();
            if (held && (racing.deleted || racing._refCount != 1)) return 4;
            if (!held && (!racing.deleted || racing._refCount != 0)) return 5;
        }
        if (!racing.deleted || racing._refCount != 0) return 6;
    }
}
'''.replace("METHOD", method)
        result = self.compile_and_run(driver, False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_streamed_group_reuse_and_generation(self):
        source = (ROOT / "src/Features/GrassOptimizations/GrassBucketRenderer.cpp").read_text(encoding="utf-8")
        methods = block(source, "struct Group\n") + ";\n"
        methods += block(source, "bool ReuseGroupRecords(") + "\n"
        methods += block(source, "struct GeneratedHook") + ";\n"
        methods += block(source, "void GrassBucketRenderer::MarkGroupsChanged(") + "\n"
        driver = r'''
#include "Features/GrassOptimizations/GrassFadeHistory.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <vector>
namespace GrassInstancePacking { using Record = std::array<uint32_t, 4>; }
struct ID3D11Buffer {};
namespace winrt { template<class T> struct com_ptr {
    T* value = nullptr;
    T* get() const { return value; }
    explicit operator bool() const { return value != nullptr; }
}; }
namespace RE {
    namespace BSGraphics { struct VertexBuffer {}; }
    struct NiRTTI {};
    inline const NiRTTI grassRTTI;
    inline const NiRTTI* NiRTTI_BSGrassShaderProperty = &grassRTTI;
    struct Property { const NiRTTI* GetRTTI() const { return &grassRTTI; } };
    struct AlphaProperty { uint16_t alphaFlags = 0; uint8_t alphaThreshold = 0; };
    struct BSMultiStreamInstanceTriShape {
        struct NativeGroup { BSGraphics::VertexBuffer* vertexBuffer; };
        struct Runtime { std::vector<NativeGroup*> instanceGroups; } runtime;
        struct Geometry { std::shared_ptr<Property> shaderProperty = std::make_shared<Property>(); } geometry;
        auto& GetGeometryRuntimeData() { return geometry; }
        auto& GetMultiStreamTrishapeRuntimeData() { return runtime; }
    };
    template<class T> using BSTArray = std::vector<T>;
}
namespace REL { template<class T> struct Relocation {
    T* target = nullptr;
    template<class... A> auto operator()(A&&... args) { return target(args...); }
};
template<> struct Relocation<const RE::NiRTTI*> {
    const RE::NiRTTI* value;
    const RE::NiRTTI* get() const { return value; }
}; }
namespace GrassRuntime { struct GroupReadLock { GroupReadLock() {} ~GroupReadLock() {} }; }
struct CPUBufferScope { explicit CPUBufferScope(RE::BSMultiStreamInstanceTriShape*) {} };
namespace GrassPlacement {
    void BeforeGroupMutation(RE::BSMultiStreamInstanceTriShape*, uint32_t = UINT32_MAX) {}
    void ObserveGroups(RE::BSMultiStreamInstanceTriShape*) {}
}
struct GrassBucketRenderer {
    struct Lifetime { uint64_t generation = 0; GrassPolicy::FadeHistory<RE::BSGraphics::VertexBuffer*> fadeHistory; };
    struct CachedGroup { uint32_t engineIndex; RE::BSGraphics::VertexBuffer* identity; };
    struct Source { std::vector<CachedGroup> groups; };
    struct Impl {
        std::mutex captureMutex;
        uint64_t residentRevision = 0;
        std::unordered_map<RE::BSMultiStreamInstanceTriShape*, Source> residents;
        std::unordered_map<RE::BSMultiStreamInstanceTriShape*, std::pair<std::shared_ptr<Lifetime>, std::string>> identities;
    };
    std::unique_ptr<Impl> impl = std::make_unique<Impl>();
    void MarkGroupsChanged(RE::BSMultiStreamInstanceTriShape*, std::optional<uint32_t>, bool);
};
namespace globals::features {
    inline struct Renderer {
        std::vector<uint32_t> recorded;
        std::vector<bool> deferredCaptures;
        unsigned captureCalls = 0;
        void QueueCapture(RE::BSMultiStreamInstanceTriShape*, bool deferred = false) { deferredCaptures.push_back(deferred); }
        void CaptureAttached() { ++captureCalls; }
        void RecordGeneratedGroups(RE::BSMultiStreamInstanceTriShape*, std::span<const uint32_t> indices) {
            recorded.insert(recorded.end(), indices.begin(), indices.end());
        }
    } renderer;
    inline struct Feature { Renderer& GetRenderer() { return renderer; } } grassOptimizations;
}
METHODS
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
int main() {
    try {
        RE::BSGraphics::VertexBuffer identities[3];
        ID3D11Buffer original, replaced;
        Group first{&identities[0], {}, 8, .2f, false, std::make_shared<const std::vector<uint8_t>>(256)};
        first.boundsKnown = true;
        first.lo = {1,2,3}; first.hi = {4,5,6}; first.maxBasisNorm = 7;
        first.birthTime = 5;
        Group second = first; second.identity = &identities[1]; second.engineIndex = 4;
        std::vector<Group> cached{first, second};
        for (auto* buffer : {static_cast<ID3D11Buffer*>(nullptr), &original}) {
            cached[0].buffer.value = buffer;
            auto incoming = first;
            incoming.bytes.reset(); incoming.boundsKnown = false;
            incoming.fade = .8f; incoming.visible = true;
            Require(ReuseGroupRecords(incoming, cached, buffer), "Unchanged group lost cached data");
            Require(incoming.bytes == first.bytes && incoming.lo == first.lo && incoming.hi == first.hi &&
                incoming.boundsKnown && incoming.maxBasisNorm == 7 && incoming.birthTime == 5 &&
                incoming.fade == .8f && incoming.visible, "Cached records lost bounds or replaced current visibility");
            for (unsigned mutation = 0; mutation < 4; ++mutation) {
                auto changed = first;
                if (mutation == 0) changed.identity = &identities[2];
                if (mutation == 1) ++changed.count;
                if (mutation == 2) changed.engineIndex = 1;
                if (mutation == 3) cached[0].identity = nullptr;
                Require(!ReuseGroupRecords(changed, cached, buffer), "Changed group reused stale records");
                cached[0].identity = first.identity;
            }
            if (buffer) Require(!ReuseGroupRecords(incoming, cached, &replaced), "Replaced GPU buffer reused bounds");
        }
        auto append = second;
        Require(ReuseGroupRecords(append, cached, nullptr) && append.bytes == second.bytes,
            "Sparse native group indices must preserve unchanged data when streaming appends groups");
        RE::BSMultiStreamInstanceTriShape shape;
        GrassBucketRenderer renderer;
        RE::BSMultiStreamInstanceTriShape::NativeGroup slot{&identities[0]};
        shape.runtime.instanceGroups = {&slot};
        auto life = std::make_shared<GrassBucketRenderer::Lifetime>();
        renderer.impl->identities[&shape].first = life;
        auto& cachedGroup = renderer.impl->residents[&shape].groups.emplace_back(0, &identities[0]);
        life->fadeHistory.Generated(&identities[0], 10, true);
        renderer.MarkGroupsChanged(&shape, 0, true);
        Require(!cachedGroup.identity && life->fadeHistory.Start(&identities[0]) < 0,
            "Removal must invalidate records and retire the old fade");
        slot.vertexBuffer = &identities[1]; cachedGroup.identity = slot.vertexBuffer;
        life->fadeHistory.Generated(slot.vertexBuffer, 20, true);
        renderer.MarkGroupsChanged(&shape, 0, false);
        Require(!cachedGroup.identity && life->fadeHistory.Start(slot.vertexBuffer) == 20 &&
            life->generation == 2 && renderer.impl->residentRevision == 2,
            "Post-mutation invalidation retired the fade of a reused native slot");
        RE::BSTArray<uint32_t> handles{2, 3};
        GeneratedHook::original.target = [](auto*, auto&) {};
        GeneratedHook::thunk(&shape, handles);
        Require(globals::features::renderer.recorded.empty(), "No-op generation changed existing grass");
        Require(globals::features::renderer.deferredCaptures == std::vector<bool>{true, true} &&
            globals::features::renderer.captureCalls == 0, "Queued generation was captured before native attachment");
        GeneratedHook::original.target = [](auto*, auto& list) { list.push_back(7); list.push_back(9); };
        GeneratedHook::thunk(&shape, handles);
        Require(globals::features::renderer.recorded == std::vector<uint32_t>{7,9},
            "Generation must track only appended groups without rebuilding the existing shape");
        Require(globals::features::renderer.deferredCaptures == std::vector<bool>{true, true, true, false} &&
            globals::features::renderer.captureCalls == 1, "Attached generation did not schedule early preparation");
        std::cout << "Streaming reuses unchanged bytes and bounds; no-op generation preserves residency\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
'''.replace("METHODS", methods)
        for devbench in (False, True):
            result = self.compile_and_run(driver, devbench)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_lazy_native_allocation_ownership_and_fallback(self):
        source = (ROOT / "src/Features/GrassOptimizations/GrassBucketRenderer.cpp").read_text(encoding="utf-8")
        hook = block(source, "struct CreateInstanceBufferHook") + ";"
        driver = r'''
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
namespace GrassPolicy { constexpr uint32_t kRecordBytes = 32, kMaxBatchInstances = 262144; }
namespace RE {
    namespace BSGraphics { struct VertexBuffer { void* buffer; void* m_data; size_t byteWidth; }; }
    int failAt = -1, allocations = 0, live = 0;
    void* malloc(size_t bytes) { if (allocations++ == failAt) return nullptr; ++live; return std::malloc(bytes); }
    void free(void* pointer) { if (pointer) { --live; std::free(pointer); } }
}
namespace REL { template<class T> struct Relocation {
    T* target = nullptr;
    template<class... A> auto operator()(A... args) { return target(args...); }
}; }
struct CPUBufferScope { static inline bool active = false; };
HOOK
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
RE::BSGraphics::VertexBuffer nativeFallback{};
unsigned nativeCalls = 0;
RE::BSGraphics::VertexBuffer* Native(void*, uint32_t, void*, uint64_t) { ++nativeCalls; return &nativeFallback; }
int main() {
    CreateInstanceBufferHook::original.target = Native;
    std::array<unsigned char, 64> bytes{};
    for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<unsigned char>(i);
    Require(CreateInstanceBufferHook::thunk(nullptr, 64, bytes.data(), 0) == &nativeFallback,
        "Inactive allocation scopes must keep native behavior");
    CPUBufferScope::active = true;
    for (uint32_t count : {0u, 31u, 33u, GrassPolicy::kMaxBatchInstances * 32 + 32})
        Require(CreateInstanceBufferHook::thunk(nullptr, count, bytes.data(), 0) == &nativeFallback,
            "Malformed or oversized input must keep native allocation");
    Require(CreateInstanceBufferHook::thunk(nullptr, 64, nullptr, 0) == &nativeFallback,
        "Missing source data must keep native allocation");
    for (int failure : {0, 1, -1}) {
        RE::failAt = failure; RE::allocations = 0;
        const auto calls = nativeCalls;
        auto* buffer = CreateInstanceBufferHook::thunk(nullptr, 64, bytes.data(), 0);
        if (failure >= 0) {
            Require(buffer == &nativeFallback && nativeCalls == calls + 1 && RE::live == 0,
                "Either allocation failure must release partial ownership and call native exactly once");
        } else {
            Require(buffer != &nativeFallback && !buffer->buffer && buffer->byteWidth == 64 &&
                nativeCalls == calls && RE::live == 2 && buffer->m_data != bytes.data() &&
                std::memcmp(buffer->m_data, bytes.data(), 64) == 0,
                "CPU-only headers must own an exact independent copy until first native draw");
            RE::free(buffer->m_data); RE::free(buffer);
        }
    }
    Require(RE::live == 0, "Native ownership must release both allocations");
}
'''.replace("HOOK", hook)
        result = self.compile_and_run(driver, False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


    def test_root_traversal_admission_and_exception_boundary(self):
        source = (ROOT / "src/Features/GrassOptimizations/GrassBucketRenderer.cpp").read_text(encoding="utf-8")
        method = block(source, "bool GrassBucketRenderer::QueueRoot(")
        hook = block(source, "struct RootVisibleHook") + ";"
        driver = r'''
#include "Features/GrassOptimizations/GrassPolicy.h"
#include <ankerl/unordered_dense.h>
#include <atomic>
#include <bit>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <stdexcept>
#include <type_traits>
#include <vector>
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
unsigned groupLocks = 0, warnings = 0, nativeRoots = 0;
bool failPreparation = false;
namespace logger { template<class... T> void warn(T&&...) { ++warnings; } }
namespace RE {
    struct NiRTTI {};
    inline NiRTTI shapeRTTI;
    inline const NiRTTI* NiRTTI_BSMultiStreamInstanceTriShape = &shapeRTTI;
    template<class T> using NiPointer = std::shared_ptr<T>;
    struct NiCullingProcess { void* camera = nullptr; bool doCustomCullPlanes = false, updateAccumulateFlag = false; };
    struct Main { static void* WorldRootCamera() { static int camera; return &camera; } };
    struct NiAVObject {
        enum class Flag { kPreProcessedNode = 1, kAlwaysDraw = 2 };
        struct Flags { unsigned value = 0; bool any(Flag flag) const { return (value & unsigned(flag)) != 0; } } flags;
        struct Bound { float radius = 1; } worldBound;
        unsigned calls = 0;
        bool throwCull = false, appCulled = false;
        virtual ~NiAVObject() = default;
        virtual const NiRTTI* GetRTTI() const { return nullptr; }
        const auto& GetFlags() const { return flags; }
        bool GetAppCulled() const { return appCulled; }
        void Cull(NiCullingProcess*, int32_t index) {
            Require(!groupLocks && index == 7, "Native traversal retained the group lock or changed its index");
            ++calls;
            if (throwCull) throw std::runtime_error("Native child failed");
        }
    };
    struct BSMultiStreamInstanceTriShape : NiAVObject { const NiRTTI* GetRTTI() const override { return &shapeRTTI; } };
    struct NiNode : NiAVObject {
        std::vector<NiPointer<NiAVObject>> children;
        const auto& GetChildren() const { return children; }
    };
    struct BGSGrassManager {
        NiPointer<NiNode> grassNode;
        static BGSGrassManager* GetSingleton() { static BGSGrassManager manager; return &manager; }
    };
}
namespace REL {
    struct Module { static bool IsVR() { return false; } };
    template<class T> struct Relocation {
        using Value = std::conditional_t<std::is_function_v<T>, std::add_pointer_t<T>, T>;
        Value value = nullptr;
        Relocation() = default;
        Relocation(Value v) : value(v) {}
        auto get() const { return value; }
        template<class... A> auto operator()(A... args) const { return value(args...); }
        Relocation& operator=(Value v) { value = v; return *this; }
    };
}
namespace GrassRuntime { struct GroupReadLock { GroupReadLock() { ++groupLocks; } ~GroupReadLock() { --groupLocks; } }; }
namespace GrassPlacement { void ObserveGroups(RE::BSMultiStreamInstanceTriShape*) { if (failPreparation) throw std::bad_alloc(); } }
struct Lifetime { std::atomic_bool alive{true}; std::atomic_uint64_t generation{0}; std::atomic_uint32_t observedFrame{0}; };
unsigned captureReaders = 0;
struct CaptureMutex : std::shared_mutex {
    void lock_shared() { std::shared_mutex::lock_shared(); ++captureReaders; }
    void unlock_shared() { --captureReaders; std::shared_mutex::unlock_shared(); }
};
struct QueueMembers : std::vector<RE::BSMultiStreamInstanceTriShape*> {
    using std::vector<RE::BSMultiStreamInstanceTriShape*>::operator=;
    size_t size() const {
        Require(captureReaders != 0, "Root queue membership was read without the capture lock");
        return std::vector<RE::BSMultiStreamInstanceTriShape*>::size();
    }
};
struct QueueGroup { std::atomic_bool compatible{true}; bool batching = true; QueueMembers members; };
struct Source { std::shared_ptr<QueueGroup> queue; std::shared_ptr<Lifetime> lifetime = std::make_shared<Lifetime>(); uint64_t generation = 0; };
struct GrassBucketRenderer {
    struct Impl {
        CaptureMutex captureMutex;
        std::map<RE::BSMultiStreamInstanceTriShape*, Source> residents;
        std::map<RE::BSMultiStreamInstanceTriShape*, std::pair<std::shared_ptr<Lifetime>, int>> identities;
        std::set<RE::BSMultiStreamInstanceTriShape*> queued;
        bool QueuedFor(RE::BSMultiStreamInstanceTriShape* shape, uint32_t) { return queued.contains(shape); }
    };
    std::unique_ptr<Impl> impl = std::make_unique<Impl>();
    unsigned queueCalls = 0;
    bool IsRenderingAvailable() const { return true; }
    bool QueueRoot(RE::NiNode*, RE::NiCullingProcess*, int32_t);
    bool QueueVisible(RE::BSMultiStreamInstanceTriShape* shape, RE::NiCullingProcess*, int32_t) {
        ++queueCalls;
        for (auto* member : impl->residents.at(shape).queue->members) impl->queued.insert(member);
        return true;
    }
};
namespace globals {
    struct State { std::atomic_uint32_t frameCountAtomic{1}; } storage;
    State* state = &storage;
    namespace features {
        struct Feature {
            bool loaded = true, enabled = true;
            GrassBucketRenderer renderer;
            bool IsEnabled() const { return enabled; }
            bool IsCrossCellBatchingEnabled() const { return true; }
            auto& GetRenderer() { return renderer; }
        } grassOptimizations;
    }
}
METHOD
HOOK
void NativeRoot(RE::NiNode* root, RE::NiCullingProcess* process, int32_t index) {
    ++nativeRoots;
    for (const auto& child : root->children) if (child) child->Cull(process, index);
}
int main() {
    auto root = std::make_shared<RE::NiNode>();
    auto first = std::make_shared<RE::BSMultiStreamInstanceTriShape>();
    auto second = std::make_shared<RE::BSMultiStreamInstanceTriShape>();
    auto native = std::make_shared<RE::NiAVObject>();
    auto failing = std::make_shared<RE::NiAVObject>();
    auto tail = std::make_shared<RE::NiAVObject>();
    root->children = {first, second, native, failing, tail};
    RE::BGSGrassManager::GetSingleton()->grassNode = root;
    RootVisibleHook::UpdateRoot();
    RootVisibleHook::original = NativeRoot;
    RE::NiCullingProcess process;
    process.camera = RE::Main::WorldRootCamera();
    auto& feature = globals::features::grassOptimizations;
    auto& renderer = feature.renderer;
    auto queue = std::make_shared<QueueGroup>();
    queue->members = {first.get(), second.get()};
    for (auto* shape : queue->members) {
        auto& source = renderer.impl->residents[shape]; source.queue = queue;
        renderer.impl->identities[shape] = {source.lifetime, 0};
    }
    const auto reset = [&] {
        renderer.impl->queued.clear(); renderer.queueCalls = nativeRoots = warnings = 0;
        for (const auto& child : root->children) child->calls = 0;
    };
    RootVisibleHook::thunk(root.get(), &process, 7);
    Require(renderer.queueCalls == 1 && nativeRoots == 0 && first->calls == 0 && second->calls == 0 && native->calls == 1,
        "Complete group did not suppress exactly its native members");
    for (unsigned condition = 0; condition < 5; ++condition) {
        reset();
        feature.enabled = condition != 0;
        process.doCustomCullPlanes = condition == 1;
        process.updateAccumulateFlag = condition == 2;
        first->appCulled = condition == 3;
        renderer.impl->residents.at(first.get()).lifetime->alive = condition != 4;
        RootVisibleHook::thunk(root.get(), &process, 7);
        Require(renderer.queueCalls == 0 && nativeRoots == 1 && first->calls == 1 && native->calls == 1,
            "Unsafe or disabled root traversal did not retain native behavior");
    }
    feature.enabled = true; process.doCustomCullPlanes = process.updateAccumulateFlag = first->appCulled = false;
    renderer.impl->residents.at(first.get()).lifetime->alive = true;
    reset(); queue->members.push_back(nullptr);
    RootVisibleHook::thunk(root.get(), &process, 7);
    Require(!renderer.queueCalls && nativeRoots == 1, "Partial group was admitted");
    queue->members.pop_back();
    reset(); failPreparation = true;
    RootVisibleHook::thunk(root.get(), &process, 7);
    Require(nativeRoots == 1 && native->calls == 1 && warnings == 1 && !groupLocks,
        "Preparation failure did not release locks and fall back exactly once");
    reset(); failPreparation = false; failing->throwCull = true;
    bool threw = false;
    try { RootVisibleHook::thunk(root.get(), &process, 7); } catch (const std::runtime_error&) { threw = true; }
    Require(threw && nativeRoots == 0 && native->calls == 1 && failing->calls == 1 && tail->calls == 0 && warnings == 0,
        "Native exception was swallowed or replayed already visited children");
}
'''.replace("METHOD", method).replace("HOOK", hook)
        result = self.compile_and_run(driver, False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_vr_grass_root_keeps_native_child_and_group_protection(self):
        """VR leaves the NiNode root slot to the protected native traversal; flat keeps root admission."""
        renderer = (ROOT / "src/Features/GrassOptimizations/GrassBucketRenderer.cpp").read_text(encoding="utf-8")
        lifetime = (ROOT / "src/EngineFixes/VRGrassLifetimeFix.cpp").read_text(encoding="utf-8")
        install = block(renderer, "void GrassBucketRenderer::InstallHooks(")
        start = install.index("\n", install.index("REL::Relocation<uintptr_t> table{ RE::VTABLE_BSMultiStreamInstanceTriShape[0] };")) + 1
        root_slot = install[start:install.index("\tVisibleHook::original =")]
        self.assertIn("RootVisibleHook::thunk", root_slot)
        # Observe child-lock release order without altering acquisition or ownership.
        native_lock = block(lifetime, "class NativeLock").replace(
            "void unlock() const { InterlockedExchange(word, 0); }",
            "void unlock() const { if (isReaderThread && word == reinterpret_cast<volatile LONG*>(&childLockWord) && groupWord) ++releaseOrderViolations; InterlockedExchange(word, 0); }")
        self.assertIn("releaseOrderViolations", native_lock)
        protected = "\n".join(block(lifetime, signature) for signature in (
            "void CullGrassProtected(", "void CullGrass(", "void ClearGrassChildren("))
        driver = r'''
#define NOMINMAX
#include <Windows.h>
#include "Features/GrassOptimizations/GrassPolicy.h"
#include "Utils/GrassGroupLock.h"
#include <ankerl/unordered_dense.h>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <semaphore>
#include <set>
#include <shared_mutex>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
volatile uint32_t childLockWord = 0, groupWord = 0;
volatile uint32_t* groupLockAddress = &groupWord;
bool lodFixesGroupGuard = false, vrRuntime = true, aeRuntime = false;
thread_local bool isReaderThread = false;
std::atomic_bool clearing{};
std::binary_semaphore clearStarted{0}, finishClear{0};
bool clearTimedOut = false;
unsigned reads = 0, overlaps = 0, releaseOrderViolations = 0, warnings = 0, infos = 0, slotWrites = 0;
unsigned managerReads = 0;
void ObserveChildRead() {
    if (!isReaderThread) return;
    ++reads;
    if (clearing.load()) ++overlaps;
}
namespace logger {
    template<class... T> void warn(T&&...) { ++warnings; }
    template<class... T> void info(T&&...) { ++infos; }
}
namespace RE {
    struct NiRTTI {};
    inline NiRTTI shapeRTTI;
    inline const NiRTTI* NiRTTI_BSMultiStreamInstanceTriShape = &shapeRTTI;
    template<class T> using NiPointer = std::shared_ptr<T>;
    struct NiCullingProcess { void* camera = nullptr; bool doCustomCullPlanes = false, updateAccumulateFlag = false; unsigned appended = 0; };
    struct Main { static void* WorldRootCamera() { static int camera; return &camera; } };
    struct NiAVObject {
        enum class Flag { kPreProcessedNode = 1, kAlwaysDraw = 2 };
        struct Flags { unsigned value = 0; bool any(Flag flag) const { return (value & unsigned(flag)) != 0; } } flags;
        struct Bound { float radius = 1; } worldBound;
        unsigned calls = 0;
        bool appCulled = false;
        virtual ~NiAVObject() = default;
        virtual const NiRTTI* GetRTTI() const { return nullptr; }
        virtual void OnVisible(NiCullingProcess*, int32_t) { ++calls; }
        const auto& GetFlags() const { return flags; }
        bool GetAppCulled() const { return appCulled; }
        void Cull(NiCullingProcess* process, int32_t index) { OnVisible(process, index); }
    };
    struct BSMultiStreamInstanceTriShape : NiAVObject {
        const NiRTTI* GetRTTI() const override { return &shapeRTTI; }
        void OnVisible(NiCullingProcess*, int32_t) override;
    };
    struct NiNode : NiAVObject {
        struct Children : std::vector<NiPointer<NiAVObject>> {
            using std::vector<NiPointer<NiAVObject>>::operator=;
            size_t free_idx() const { return size(); }
        } children;
        const Children& GetChildren() const { ObserveChildRead(); return children; }
    };
    struct BGSGrassManager {
        NiPointer<NiNode> grassNode;
        static BGSGrassManager* GetSingleton() { ++managerReads; static BGSGrassManager manager; return &manager; }
    };
    inline std::array<uintptr_t, 1> VTABLE_NiNode{ 1 };
}
using NodeSlot = void (*)(RE::NiNode*, RE::NiCullingProcess*, int32_t);
NodeSlot nodeSlot = nullptr;
namespace REL {
    struct Module { static bool IsVR() { return vrRuntime; } };
    inline int Relocate(int se, int ae, int vr) { return vrRuntime ? vr : aeRuntime ? ae : se; }
    template<class T> struct Relocation {
        using Value = std::conditional_t<std::is_function_v<T>, std::add_pointer_t<T>, T>;
        Value value{};
        Relocation() = default;
        Relocation(Value v) : value(v) {}
        auto get() const { return value; }
        template<class... A> auto operator()(A... args) const { return value(args...); }
        Relocation& operator=(Value v) { value = v; return *this; }
        template<class F> NodeSlot write_vfunc(int slot, F thunk) {
            Require(slot == (vrRuntime ? 0x35 : 0x34), "Root slot index differs from the runtime layout");
            ++slotWrites;
            return std::exchange(nodeSlot, thunk);
        }
    };
}
namespace GrassRuntime { struct GroupReadLock : Util::GrassGroupLock { GroupReadLock() : Util::GrassGroupLock(groupWord) {} }; }
namespace GrassPlacement { void ObserveGroups(RE::BSMultiStreamInstanceTriShape*) {} }
struct Lifetime { std::atomic_bool alive{ true }; std::atomic_uint64_t generation{ 0 }; std::atomic_uint32_t observedFrame{ 0 }; };
struct QueueGroup { std::atomic_bool compatible{ true }; bool batching = true; std::vector<RE::BSMultiStreamInstanceTriShape*> members; };
struct Source { std::shared_ptr<QueueGroup> queue; std::shared_ptr<Lifetime> lifetime = std::make_shared<Lifetime>(); uint64_t generation = 0; };
struct GrassBucketRenderer {
    struct Impl {
        std::shared_mutex captureMutex;
        std::map<RE::BSMultiStreamInstanceTriShape*, Source> residents;
        std::map<RE::BSMultiStreamInstanceTriShape*, std::pair<std::shared_ptr<Lifetime>, int>> identities;
        std::set<RE::BSMultiStreamInstanceTriShape*> queued;
        bool QueuedFor(RE::BSMultiStreamInstanceTriShape* shape, uint32_t) { return queued.contains(shape); }
    };
    std::unique_ptr<Impl> impl = std::make_unique<Impl>();
    unsigned queueCalls = 0;
    bool throwQueue = false;
    bool IsRenderingAvailable() const { return true; }
    bool QueueRoot(RE::NiNode*, RE::NiCullingProcess*, int32_t);
    // Mirrors the production queue's nested group-lock read and its completeness rule.
    bool QueueVisible(RE::BSMultiStreamInstanceTriShape* shape, RE::NiCullingProcess* process, int32_t) {
        const GrassRuntime::GroupReadLock groupsLock;
        ++queueCalls;
        if (throwQueue) throw std::runtime_error("Queue unavailable");
        if (impl->queued.contains(shape)) return true;
        const auto found = impl->residents.find(shape);
        if (found == impl->residents.end() || !found->second.queue || !found->second.lifetime->alive) return false;
        for (auto* member : found->second.queue->members)
            if (!member || !impl->residents.contains(member) || !impl->residents.at(member).lifetime->alive) return false;
        for (auto* member : found->second.queue->members) impl->queued.insert(member);
        ++process->appended;
        return true;
    }
};
namespace globals {
    struct State { std::atomic_uint32_t frameCountAtomic{ 1 }; } storage;
    State* state = &storage;
    namespace features {
        struct Feature {
            bool loaded = true, enabled = true;
            GrassBucketRenderer renderer;
            bool IsEnabled() const { return enabled; }
            bool IsCrossCellBatchingEnabled() const { return true; }
            auto& GetRenderer() { return renderer; }
        } grassOptimizations;
    }
}
NATIVE_LOCK;
volatile uint32_t* ChildLockFor(RE::NiNode* node) {
    auto* manager = RE::BGSGrassManager::GetSingleton();
    return manager->grassNode && manager->grassNode.get() == node ? &childLockWord : nullptr;
}
unsigned nativeRoots = 0, protectedLeaves = 0, unprotectedLeaves = 0, nativeLeaves = 0;
bool throwNativeLeaf = false;
// Stands in for Skyrim's generic NiNode visibility, reached through the detoured slot target.
void NativeNodeVisible(RE::NiNode* node, RE::NiCullingProcess* process, int32_t index) {
    ++nativeRoots;
    if (vrRuntime && RE::BGSGrassManager::GetSingleton()->grassNode.get() == node) {
        Require(childLockWord != 0, "Native traversal has no child protection");
        Require(groupWord == (lodFixesGroupGuard ? 0u : 1u), "Root group ownership disagrees with LOD Fixes");
    }
    for (const auto& child : node->GetChildren()) if (child) child->Cull(process, index);
}
void (*onVisible)(RE::NiNode*, RE::NiCullingProcess*, int32_t) = NativeNodeVisible;
void ClearStandIn(RE::NiNode*) {
    clearing = true;
    clearStarted.release();
    clearTimedOut = !finishClear.try_acquire_for(std::chrono::seconds(2));
    clearing = false;
}
void (*clearChildren)(RE::NiNode*) = ClearStandIn;
PROTECTED
HOOKS
void NativeLeaf(RE::BSMultiStreamInstanceTriShape* shape, RE::NiCullingProcess*, int32_t) {
    NativeLock groups{groupWord};
    std::optional<std::lock_guard<NativeLock>> leafGuard;
    if (lodFixesGroupGuard) {
        Require(groupWord == 0, "LOD Fixes would recursively acquire the native group lock");
        leafGuard.emplace(groups);
    }
    ++nativeLeaves;
    ++shape->calls;
    ++(childLockWord && groupWord ? protectedLeaves : unprotectedLeaves);
    if (throwNativeLeaf) throw std::runtime_error("Native leaf failed");
}
void RE::BSMultiStreamInstanceTriShape::OnVisible(NiCullingProcess* process, int32_t index) { VisibleHook::thunk(this, process, index); }
METHOD
void InstallRootSlot() {
ROOT_SLOT
}
int main() try {
    isReaderThread = true;
    VisibleHook::original = NativeLeaf;
    auto root = std::make_shared<RE::NiNode>();
    auto first = std::make_shared<RE::BSMultiStreamInstanceTriShape>();
    auto second = std::make_shared<RE::BSMultiStreamInstanceTriShape>();
    auto cold = std::make_shared<RE::BSMultiStreamInstanceTriShape>();
    auto plain = std::make_shared<RE::NiAVObject>();
    root->children = { first, nullptr, second, cold, plain };
    RE::BGSGrassManager::GetSingleton()->grassNode = root;
    auto& renderer = globals::features::grassOptimizations.renderer;
    auto queue = std::make_shared<QueueGroup>();
    queue->members = { first.get(), second.get() };
    for (auto* shape : queue->members) {
        auto& source = renderer.impl->residents[shape];
        source.queue = queue;
        renderer.impl->identities[shape] = { source.lifetime, 0 };
    }
    RE::NiCullingProcess process;
    process.camera = RE::Main::WorldRootCamera();
    const auto reset = [&] {
        renderer.impl->queued.clear();
        renderer.queueCalls = nativeRoots = protectedLeaves = unprotectedLeaves = nativeLeaves = 0;
        reads = overlaps = releaseOrderViolations = warnings = 0;
        process.appended = 0;
        for (const auto& child : root->children) if (child) child->calls = 0;
    };
    const auto requireReleased = [](const char* message) { Require(!childLockWord && !groupWord, message); };
    const auto dispatch = [&](RE::NiNode* node) { nodeSlot(node, &process, 7); };

    // VR: the generic NiNode slot keeps resolving to the protected native traversal.
    vrRuntime = true;
    nodeSlot = CullGrass;
    InstallRootSlot();
    const auto readsBeforeFrameEnd = managerReads;
    RootVisibleHook::UpdateRoot();
    Require(managerReads == readsBeforeFrameEnd && RootVisibleHook::root.load() == nullptr,
        "VR still reads and publishes a grass root for an uninstalled hook");
    Require(slotWrites == 0 && nodeSlot == CullGrass && infos == 1, "VR replaced the protected NiNode root slot");

    for (bool externalGroupGuard : {false, true}) {
        lodFixesGroupGuard = externalGroupGuard;
        reset();
        dispatch(root.get());
        Require(nativeRoots == 1 && renderer.queueCalls == 3 && process.appended == 1 && first->calls == 0 &&
                    second->calls == 0 && cold->calls == 1 && plain->calls == 1 && protectedLeaves == 1 && !unprotectedLeaves,
            "Ready and cold shapes lost per-shape queueing or native protection");
        requireReleased("Ready traversal retained a native lock");

        reset();
        queue->members.push_back(cold.get());
        dispatch(root.get());
        Require(nativeRoots == 1 && process.appended == 0 && nativeLeaves == 3 && protectedLeaves == 3 && first->calls == 1 && second->calls == 1,
            "A partial group did not return every member to protected native culling");
        queue->members.pop_back();
        requireReleased("Partial traversal retained a native lock");

        reset();
        renderer.impl->residents.at(first.get()).lifetime->alive = false;
        dispatch(root.get());
        Require(nativeRoots == 1 && process.appended == 0 && protectedLeaves == 3 && !unprotectedLeaves,
            "An unloaded member was not culled natively under protection");
        renderer.impl->residents.at(first.get()).lifetime->alive = true;

        reset();
        renderer.throwQueue = true;
        dispatch(root.get());
        Require(warnings == 3 && nativeLeaves == 3 && protectedLeaves == 3, "A queue exception skipped the protected native leaf");
        renderer.throwQueue = false;
        requireReleased("Queue failure retained a native lock");

        reset();
        throwNativeLeaf = true;
        bool threw = false;
        try { dispatch(root.get()); } catch (const std::runtime_error&) { threw = true; }
        throwNativeLeaf = false;
        Require(threw && cold->calls == 1 && plain->calls == 0 && !releaseOrderViolations, "Native leaf failure was swallowed or replayed");
        requireReleased("Native leaf failure retained a native lock");
        {
            // After unwinding, another thread must be able to acquire the native group word.
            std::atomic_bool acquired{};
            std::thread probe([&] { const GrassRuntime::GroupReadLock lock; acquired = true; });
            probe.join();
            Require(acquired, "Group lock depth leaked after an exception");
        }

        reset();
        auto other = std::make_shared<RE::NiNode>();
        other->children = { plain };
        dispatch(other.get());
        Require(nativeRoots == 1 && plain->calls == 1 && reads == 1 && !childLockWord && !groupWord,
            "A non-grass node was routed through grass protection");
        RE::BGSGrassManager::GetSingleton()->grassNode = nullptr;
        reset();
        dispatch(root.get());
        Require(nativeRoots == 1 && protectedLeaves == 0 && unprotectedLeaves == 1, "Missing grass manager state changed native traversal");
        RE::BGSGrassManager::GetSingleton()->grassNode = root;

        // Reader and clear exclusion: the clear thread owns the child lock while the root is dispatched.
        reset();
        std::jthread writer([&] { ClearGrassChildren(root.get()); });
        Require(clearStarted.try_acquire_for(std::chrono::seconds(2)), "Clear never acquired the child lock");
        std::promise<void> readerStarted;
        auto started = readerStarted.get_future();
        auto reader = std::async(std::launch::async, [&] {
            isReaderThread = true;
            readerStarted.set_value();
            dispatch(root.get());
        });
        const bool began = started.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
        const bool excluded = reader.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout;
        finishClear.release();
        writer.join();
        reader.get();
        Require(began && excluded && !clearTimedOut && reads > 0 && overlaps == 0 && nativeRoots == 1 && !releaseOrderViolations,
            "The VR root was read while the clear operation owned its child lock");
        requireReleased("Clear exclusion retained a native lock");
        std::printf("vr: rootSlotWrites=%u reads=%u duringClear=%u protectedLeaves=%u\n", slotWrites, reads, overlaps, protectedLeaves);
    }
    lodFixesGroupGuard = false;

    // Flat runtimes keep root admission over an unchanged native slot target.
    vrRuntime = false;
    for (bool anniversary : {false, true}) {
        aeRuntime = anniversary;
        nodeSlot = NativeNodeVisible;
        infos = 0;
        slotWrites = 0;
        InstallRootSlot();
        const auto readsBeforeFlatFrame = managerReads;
        RootVisibleHook::UpdateRoot();
        Require(managerReads == readsBeforeFlatFrame + 1 && RootVisibleHook::root.load() == root.get(),
            "Flat runtimes did not publish the grass root");
        Require(slotWrites == 1 && infos == 1 && RootVisibleHook::original.get() == NativeNodeVisible, "Flat runtimes lost root admission");
        reset();
        dispatch(root.get());
        Require(nativeRoots == 0 && process.appended == 1 && first->calls == 0 && second->calls == 0 && cold->calls == 1 && plain->calls == 1,
            "Flat root admission changed its queueing or fallback");
        reset();
        renderer.impl->residents.at(first.get()).queue = nullptr;
        dispatch(root.get());
        Require(nativeRoots == 1 && first->calls == 1 && plain->calls == 1, "Flat root fallback did not reach native traversal once");
        renderer.impl->residents.at(first.get()).queue = queue;
        std::printf("flat: rootSlotWrites=%u nativeRoots=%u\n", slotWrites, nativeRoots);
    }
    return 0;
} catch (const std::exception& error) {
    std::printf("%s\n", error.what());
    return 1;
}
'''.replace("NATIVE_LOCK", native_lock).replace("PROTECTED", protected).replace(
            "HOOKS", block(renderer, "struct RootVisibleHook") + ";\n" + block(renderer, "struct VisibleHook") + ";").replace(
            "METHOD", block(renderer, "bool GrassBucketRenderer::QueueRoot(")).replace("ROOT_SLOT", root_slot)
        result = self.compile_and_run(driver, False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def compile_and_run(self, driver, devbench):
        compiler = os.environ.get("CXX") or shutil.which("cl")
        self.assertIsNotNone(compiler, "Run in the MSVC developer environment")
        with tempfile.TemporaryDirectory(prefix="grass-capture-lifecycle-") as temporary:
            directory = Path(temporary)
            cpp = directory / "driver.cpp"
            executable = directory / "driver.exe"
            cpp.write_text(driver, encoding="utf-8")
            command = [compiler, "/nologo", "/std:c++latest", "/EHsc", "/W4", "/WX",
                       "/I" + str(ROOT / "src"), str(cpp), "/Fe:" + str(executable)]
            if devbench:
                command.append("/DDEVBENCH_BRIDGE_ENABLED")
            for dependency in os.environ.get("CSX_DENSE_INCLUDE", "").split(";"):
                if dependency:
                    command.append("/I" + dependency)
            result = subprocess.run(command, cwd=directory, capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            return subprocess.run([str(executable)], cwd=directory, capture_output=True, text=True, timeout=10)

    def test_material_identity_partitions_queues(self):
        source = (ROOT / "src/Features/GrassOptimizations/GrassBucketRenderer.cpp").read_text(encoding="utf-8")
        runtime = (ROOT / "src/Features/GrassOptimizations/GrassRuntime.h").read_text(encoding="utf-8")
        methods = "\n".join(block(source, signature) for signature in (
            "bool CurrentContract(", "bool CompatibleCaptured(", "bool Compatible(", "size_t CompatibilityHash(",
            "void GrassBucketRenderer::Impl::AssignQueue(",
            "void GrassBucketRenderer::Impl::UnassignQueue(",
            "void GrassBucketRenderer::Impl::EraseResident("))
        methods = methods.replace("selected->members.push_back(source.identity);",
                                  "if (failQueueAppend) throw std::bad_alloc(); selected->members.push_back(source.identity);")
        retirement = block(block(source, "void GrassBucketRenderer::Impl::PrepareFrame("),
                           "for (size_t index = 0; index < residents.size();")
        persistent = block(runtime, "inline bool MatchesPersistentProperty(")
        driver = r'''
#include "Features/GrassOptimizations/GrassPolicy.h"
#include <functional>
#include <ankerl/unordered_dense.h>
#include <iostream>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
namespace RE {
    using BSMultiStreamInstanceTriShape = int;
    struct BSLight {};
    struct NiSourceTexture {};
    struct BSShaderMaterial {
        int value = 1;
        bool DoIsCopy(const BSShaderMaterial* other) const { return value == other->value; }
    };
}
namespace GrassRuntime {
    struct PropertyData {
        float wavePeriod = 1;
        struct LightData { uint32_t activeLightMask = 0; std::vector<RE::BSLight*> lights; } lightData;
    };
    PERSISTENT_PROPERTY
}
namespace RE {
    struct BSGrassShaderProperty {
        BSShaderMaterial* material = nullptr;
        struct Flags { uint64_t value = 0; auto underlying() const { return value; } } flags;
        std::shared_ptr<NiSourceTexture> texture;
        auto GetBaseTexture() const { return texture.get(); }
        GrassRuntime::PropertyData flat, vr;
    };
}
namespace GrassRuntime {
    auto& GetPropertyData(const RE::BSGrassShaderProperty* property, bool vr) {
        return vr ? property->vr : property->flat;
    }
}
struct QueueGroup {
    std::atomic_bool compatible{true};
    bool batching = true;
    uint32_t instances = 0, slices = 0;
    std::vector<RE::BSMultiStreamInstanceTriShape*> members;
};
struct Source {
    RE::BSMultiStreamInstanceTriShape* identity = nullptr;
    RE::BSShaderMaterial* material = nullptr;
    std::shared_ptr<RE::BSGrassShaderProperty> property = std::make_shared<RE::BSGrassShaderProperty>();
    std::shared_ptr<RE::NiSourceTexture> texture = std::make_shared<RE::NiSourceTexture>();
    std::shared_ptr<int> vertices = std::make_shared<int>(), indices = std::make_shared<int>();
    std::string model;
    uint64_t descriptor = 1, flags = 0;
    uint16_t alphaFlags = 0; uint8_t alphaThreshold = 0;
    uint32_t triangles = 12, vertexCount = 16, vertexBytes = 448, indexBytes = 72, lightMask = 0;
    std::vector<RE::BSLight*> lights;
    float renderDistance = 8000, wavePeriod = 1;
    struct Bound { float radius = 30, center = 0; } bound;
    struct Group { uint32_t count = 1; };
    std::vector<Group> groups{1};
    std::shared_ptr<QueueGroup> queue;
    struct Lifetime { std::atomic_bool alive{true}; std::atomic_uint64_t generation{0}; };
    std::shared_ptr<Lifetime> lifetime = std::make_shared<Lifetime>();
    uint64_t generation = 0, cpuRecordBytes = 0;
};
bool CurrentGeometry(const Source&) { return true; }
namespace globals::game { bool isVR = false; }
namespace globals::features {
    struct Feature {
        bool batching = true;
        bool IsCrossCellBatchingEnabled() const { return batching; }
    } grassOptimizations;
}
struct GrassBucketRenderer {
    struct Impl {
        std::unordered_multimap<size_t, std::weak_ptr<QueueGroup>> queues;
        ankerl::unordered_dense::map<RE::BSMultiStreamInstanceTriShape*, Source> residents;
        uint64_t cpuRecordBytes = 0, residentRevision = 0;
        void AssignQueue(Source&);
        void UnassignQueue(Source&);
        void EraseResident(RE::BSMultiStreamInstanceTriShape*);
        void RetireInvalidSources();
    };
};
bool failQueueAppend = false;
PRODUCTION_METHODS
void GrassBucketRenderer::Impl::RetireInvalidSources() { PRODUCTION_RETIREMENT }
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
int main() {
    try {
        for (bool vr : {false, true}) for (const std::string model : {std::string{}, std::string{"grass.nif"}}) {
            globals::game::isVR = vr;
            GrassBucketRenderer::Impl state;
            RE::BSShaderMaterial original, copy;
            RE::BSMultiStreamInstanceTriShape shapes[4]{};
            Source first;
            first.identity = &shapes[0];
            first.material = &original;
            first.model = model;
            first.property->material = first.material;
            first.property->texture = first.texture;
            state.AssignQueue(first);
            state.residents.emplace(first.identity, first);
            Source equal = first;
            equal.identity = &shapes[1];
            equal.material = &copy;
            equal.property = std::make_shared<RE::BSGrassShaderProperty>(*first.property);
            equal.property->material = equal.material;
            equal.lifetime = std::make_shared<Source::Lifetime>();
            equal.queue.reset();
            Require(original.DoIsCopy(&copy) && copy.DoIsCopy(&original), "Fixture materials must compare equal");
            Require(CurrentContract(first) && CurrentContract(equal), "Fixture contracts must be valid");
            Require(!Compatible(first, equal) && !Compatible(equal, first),
                "Distinct equivalent materials passed the batch comparison");
            state.queues.emplace(CompatibilityHash(equal), first.queue);
            state.AssignQueue(equal);
            state.residents.emplace(equal.identity, equal);
            Require(equal.queue != first.queue, "Distinct equivalent materials shared a grass queue");
            Source shared = first;
            shared.identity = &shapes[2];
            shared.property = std::make_shared<RE::BSGrassShaderProperty>(*first.property);
            shared.lifetime = std::make_shared<Source::Lifetime>();
            if (!model.empty()) {
                shared.vertices = std::make_shared<int>();
                shared.indices = std::make_shared<int>();
            }
            shared.queue.reset();
            state.AssignQueue(shared);
            state.residents.emplace(shared.identity, shared);
            Require(shared.queue == first.queue && first.queue->members.size() == 2 &&
                first.queue->instances == 2 && equal.queue->instances == 1,
                "Same-material grass lost batching or mixed instance ownership");
            globals::features::grassOptimizations.batching = false;
            Source native = first;
            native.identity = &shapes[3];
            native.queue.reset();
            state.AssignQueue(native);
            Require(native.queue != first.queue && !native.queue->batching,
                "Disabling cross-cell batching retained a shared queue");
            globals::features::grassOptimizations.batching = true;
            ++original.value;
            state.RetireInvalidSources();
            Require(state.residents.size() == 3 && state.residentRevision == 0 && Compatible(first, shared),
                "Editing a shared material invalidated identical material owners");
            first.property->material = &copy;
            Require(!CurrentContract(first) && !Compatible(first, shared),
                "Material replacement retained a stale batch contract");
            state.RetireInvalidSources();
            Require(!state.residents.contains(first.identity) && state.residents.size() == 2 &&
                state.residentRevision == 1 && first.lifetime->generation == 1 &&
                first.queue->members.size() == 1 && first.queue->instances == 1,
                "Material replacement did not retire the source and its queue membership");
            Source recaptured = first;
            recaptured.material = &copy;
            recaptured.generation = recaptured.lifetime->generation.load();
            recaptured.queue.reset();
            state.AssignQueue(recaptured);
            Require(CurrentContract(recaptured) && recaptured.queue == equal.queue &&
                recaptured.queue != shared.queue && equal.queue->instances == 2,
                "Recaptured grass did not join the replacement material's queue");
            state.UnassignQueue(recaptured);
            recaptured.queue = equal.queue;
            state.UnassignQueue(recaptured);
            failQueueAppend = true;
            try { state.AssignQueue(recaptured); Require(false, "Allocation failure was not injected"); }
            catch (const std::bad_alloc&) {}
            failQueueAppend = false;
            Require(!recaptured.queue && equal.queue->instances == 1 && equal.queue->slices == 1 &&
                equal.queue->members.size() == 1, "Failed publication corrupted queue accounting");
            auto stale = shared;
            stale.property = std::make_shared<RE::BSGrassShaderProperty>(*shared.property);
            stale.property->texture = std::make_shared<RE::NiSourceTexture>();
            Require(!CurrentContract(stale), "Texture replacement retained a stale contract");
            stale.property = std::make_shared<RE::BSGrassShaderProperty>(*shared.property);
            ++(vr ? stale.property->vr.wavePeriod : stale.property->flat.wavePeriod);
            Require(!CurrentContract(stale), "Changed runtime property retained a stale contract");
            stale.property.reset();
            Require(!CurrentContract(stale), "Missing property retained a stale contract");
        }
        std::cout << "Grass queues partition equivalent materials and retain same-material batching\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
'''.replace("PRODUCTION_METHODS", methods).replace("PRODUCTION_RETIREMENT", retirement)
        driver = driver.replace("PERSISTENT_PROPERTY", persistent)
        mutations = (
            None,
            ("a.material == b.material", "true", "Distinct equivalent materials passed the batch comparison"),
            (" && Compatible(representative->second, source)", "", "Distinct equivalent materials shared a grass queue"),
            ("source.property->material != source.material || ", "", "Material replacement retained a stale batch contract"),
            ("!CurrentContract(it->second)", "false", "Material replacement did not retire the source"),
        )
        for devbench in (False, True):
            for mutation in mutations:
                with self.subTest(devbench=devbench, mutation=mutation):
                    code = driver
                    if mutation:
                        before, after, message = mutation
                        self.assertIn(before, code)
                        code = code.replace(before, after)
                    result = self.compile_and_run(code, devbench)
                    self.assertEqual(result.returncode, int(mutation is not None), result.stdout + result.stderr)
                    if mutation:
                        self.assertIn(message, result.stderr)

    def test_cached_geometry_ignores_generation_metadata(self):
        source = (ROOT / "src/Features/GrassOptimizations/GrassBucketRenderer.cpp").read_text(encoding="utf-8")
        runtime = (ROOT / "src/Features/GrassOptimizations/GrassRuntime.h").read_text(encoding="utf-8")
        capture = block(source, "bool GrassBucketRenderer::CaptureVisible(")
        gate = capture[capture.index("auto& geometry ="):capture.index("auto property =")]
        gate = gate.replace("return GRASS_CAPTURE_REJECT(Geometry);", "return false;")
        buffers = (capture[capture.index("const auto bytes ="):capture.index("ReuseGroupRecords(snapshot,")] +
                   capture[capture.index("if (group->vertexBuffer->buffer) {"):capture.index("const auto data =")])
        buffers = "\n".join(line for line in buffers.splitlines() if "snapshot.bytes.reset()" not in line)
        width_gate = block(buffers, "if (!GrassRuntime::MatchesInstanceBytes(")
        helpers = "\n".join(block(runtime, signature) for signature in (
            "inline bool HasInstanceData(", "inline bool MatchesInstanceBytes("))
        geometry = block(source, "bool CurrentGeometry(")
        driver = r'''
#include <array>
#include <bit>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include "Features/GrassOptimizations/GrassPolicy.h"
constexpr uint32_t D3D11_RESOURCE_MISC_BUFFER_STRUCTURED = 0x40;
struct D3D11_BUFFER_DESC { uint32_t ByteWidth = 64, MiscFlags = 0; };
struct ID3D11Buffer {
    D3D11_BUFFER_DESC desc;
    void GetDesc(D3D11_BUFFER_DESC* destination) const { *destination = desc; }
};
ID3D11Buffer vertices, indices;
struct BufferHandle {
    ID3D11Buffer* pointer;
    auto get() const { return pointer; }
    auto operator->() const { return pointer; }
    void copy_from(ID3D11Buffer* source) { pointer = source; }
};
namespace RE {
    struct NiRTTI {};
    const NiRTTI grassRTTI;
    constexpr uintptr_t NiRTTI_BSGrassShaderProperty = 1;
    namespace BSGraphics {
        struct VertexBuffer { ID3D11Buffer* buffer; const void* m_data; uint64_t byteWidth; };
    }
    struct Property { const NiRTTI* GetRTTI() const { return &grassRTTI; } };
    struct AlphaProperty { uint16_t alphaFlags = 0; uint8_t alphaThreshold = 0; };
    struct BSMultiStreamInstanceTriShape {
        struct Runtime { uint32_t instanceSize = 0, instanceCount = 0; float renderDistance = 8000; } runtime;
        struct RendererData { void* vertexBuffer = &vertices; void* indexBuffer = &indices; } meshData;
        struct Geometry {
            std::shared_ptr<Property> shaderProperty = std::make_shared<Property>();
            std::shared_ptr<AlphaProperty> alphaProperty;
            RendererData* rendererData = nullptr;
            uint64_t vertexDesc = 1;
        } geometry;
        struct Mesh { uint32_t triangleCount = 12, vertexCount = 16; } mesh;
        struct Bound { std::array<float, 3> center{}; float radius = 30; };
        struct Model { Bound modelBound; } model;
        struct Transform { bool valid = true; std::array<float, 3> translate{}; } world;
        BSMultiStreamInstanceTriShape() { geometry.rendererData = &meshData; }
        auto& GetGeometryRuntimeData() { return geometry; }
        auto& GetMultiStreamTrishapeRuntimeData() { return runtime; }
        auto& GetTrishapeRuntimeData() { return mesh; }
        auto& GetModelData() { return model; }
    };
}
namespace GrassRuntime { BUFFER_HELPERS }
namespace REL {
    template<class T> struct Relocation {
        explicit Relocation(uintptr_t) {}
        T get() const { return &RE::grassRTTI; }
    };
}
bool Identity(const RE::BSMultiStreamInstanceTriShape::Transform& transform) { return transform.valid; }
struct Source {
    RE::BSMultiStreamInstanceTriShape* identity;
    std::shared_ptr<RE::Property> property;
    RE::BSMultiStreamInstanceTriShape::RendererData* mesh;
    BufferHandle vertices{&::vertices}, indices{&::indices};
    uint64_t descriptor = 1;
    uint32_t triangles = 12, vertexCount = 16;
    std::array<float, 3> origin{};
    RE::BSMultiStreamInstanceTriShape::Bound bound;
    float renderDistance = 8000;
    std::shared_ptr<RE::AlphaProperty> alphaProperty;
    uint16_t alphaFlags = 0; uint8_t alphaThreshold = 0;
};
bool CaptureGeometry(RE::BSMultiStreamInstanceTriShape* shape) {
    CAPTURE_GATE
    static_cast<void>(runtime);
    return true;
}
CURRENT_GEOMETRY
bool CaptureBuffer(RE::BSGraphics::VertexBuffer& buffer, uint32_t count, uint64_t instances) {
    struct Group { RE::BSGraphics::VertexBuffer* vertexBuffer; } storage{&buffer};
    auto* group = &storage;
    struct Snapshot { uint32_t count; BufferHandle buffer; } snapshot{count, {nullptr}};
#define GRASS_CAPTURE_REJECT(reason) false
    BUFFER_GUARDS
    }
#undef GRASS_CAPTURE_REJECT
    return true;
}
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
int main() {
    try {
        RE::BSMultiStreamInstanceTriShape shape;
        Source source{&shape, shape.geometry.shaderProperty, &shape.meshData};
        for (uint32_t size : {0u, 1u, 8u, 16u, 0xccccccccu}) {
            shape.runtime.instanceSize = size;
            for (uint32_t count : {0u, 12345u}) {
                shape.runtime.instanceCount = count;
                Require(CaptureGeometry(&shape), "Cached geometry depended on generation-only instance size");
                Require(CurrentGeometry(source), "Cached reuse depended on generation-only instance size");
            }
        }
        shape.runtime.renderDistance += 1;
        Require(!CurrentGeometry(source), "Changed native render distance retained stale geometry");
        shape.runtime.renderDistance = source.renderDistance;
        ++shape.mesh.triangleCount;
        Require(!CurrentGeometry(source), "Changed mesh retained stale geometry");
        shape.mesh.triangleCount = source.triangles;
        shape.world.valid = false;
        Require(!CaptureGeometry(&shape) && !CurrentGeometry(source), "Unsupported transform was admitted");
        shape.world.valid = true;
        shape.geometry.rendererData = nullptr;
        Require(!CaptureGeometry(&shape) && !CurrentGeometry(source), "Missing geometry was admitted");
        std::array<uint8_t, 64> records{};
        ID3D11Buffer gpu;
        for (bool gpuBacked : {false, true}) {
            for (uint64_t padding : {0ull, 0xdeadbeef00000000ull}) {
                RE::BSGraphics::VertexBuffer buffer{gpuBacked ? &gpu : nullptr,
                    gpuBacked ? nullptr : records.data(), padding | 64};
                Require(CaptureBuffer(buffer, 2, 2), "Valid cached CPU/GPU group was rejected");
                for (uint32_t bytes : {0u, 32u, 48u, 63u, 65u, 128u}) {
                    buffer.byteWidth = padding | bytes;
                    Require(!CaptureBuffer(buffer, 2, 2), "Malformed cached record layout was admitted");
                }
                buffer.byteWidth = padding | 64;
                Require(!CaptureBuffer(buffer, 0, 0), "Empty cached group was admitted");
                Require(!CaptureBuffer(buffer, 2, uint64_t(GrassPolicy::kMaxBatchInstances) + 1),
                    "Oversized cached batch was admitted");
                if (gpuBacked) {
                    gpu.desc.ByteWidth = 63;
                    Require(!CaptureBuffer(buffer, 2, 2), "Undersized GPU buffer was admitted");
                    gpu.desc.ByteWidth = 64;
                    gpu.desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                    Require(!CaptureBuffer(buffer, 2, 2), "Unsupported structured GPU buffer was admitted");
                    gpu.desc.MiscFlags = 0;
                } else {
                    buffer.m_data = nullptr;
                    Require(!CaptureBuffer(buffer, 2, 2), "Missing CPU instance data was admitted");
                }
            }
        }
        std::cout << "Cached and generated geometry admission, reuse and rejection passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
'''
        for devbench in (False, True):
            for negative in (None, "capture", "reuse", "buffer"):
                capture_gate = gate
                current = geometry
                buffer_guards = buffers
                if negative == "capture":
                    capture_gate += "if (runtime.instanceSize != 16) return false;\n"
                elif negative == "reuse":
                    current = current.replace("source.renderDistance == runtime.renderDistance",
                                              "runtime.instanceSize == 16 && source.renderDistance == runtime.renderDistance")
                elif negative == "buffer":
                    buffer_guards = buffer_guards.replace(width_gate, "")
                code = driver.replace("CAPTURE_GATE", capture_gate).replace("CURRENT_GEOMETRY", current)
                code = code.replace("BUFFER_GUARDS", buffer_guards).replace("BUFFER_HELPERS", helpers)
                with self.subTest(devbench=devbench, negative=negative):
                    result = self.compile_and_run(code, devbench)
                    self.assertEqual(result.returncode, int(negative is not None), result.stdout + result.stderr)
                    if negative:
                        self.assertIn("Malformed cached record layout" if negative == "buffer"
                                      else "generation-only instance size", result.stderr)

    def test_visibility_recapture(self):
        source = (ROOT / "src/Features/GrassOptimizations/GrassBucketRenderer.cpp").read_text(encoding="utf-8")
        runtime = (ROOT / "src/Features/GrassOptimizations/GrassRuntime.h").read_text(encoding="utf-8")
        methods = "\n".join(block(source, signature) for signature in (
            "bool CurrentGroups(", "bool GrassBucketRenderer::QueueVisible(",
            "void GrassBucketRenderer::Impl::UnassignQueue(",
            "const QueuedGroup* GrassBucketRenderer::Impl::QueuedFor(RE::",
            "const QueuedGroup* GrassBucketRenderer::Impl::QueuedFor(const Lifetime&"))
        queued_types = "\n".join(block(source, signature) + ";" for signature in ("struct QueuedShape", "struct QueuedGroup\n"))
        layout = block(runtime, "struct GroupLayout") + ";\n" + block(runtime, "inline GroupLayout CaptureGroupLayout(")
        driver = r'''
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <utility>
#include <vector>
namespace RE {
    template<class T> struct NiPointer {
        T* value = nullptr;
        NiPointer() = default;
        explicit NiPointer(T* pointer) : value(pointer) {}
        T* get() const { return value; }
        explicit operator bool() const { return value != nullptr; }
    };
    struct BSMultiStreamInstanceTriShape {
        struct MULTISTREAM_TRISHAPE_RUNTIME_DATA {
            struct Groups {
                const void* storage = nullptr;
                uint32_t count = 0;
                const void* data() const { return storage; }
                uint32_t size() const { return count; }
            } instanceGroups;
            uint32_t activeGroupCount = 0, instanceCount = 0;
        } runtime;
        const auto& GetMultiStreamTrishapeRuntimeData() const { return runtime; }
    };
    struct NiCullingProcess {
        unsigned appended = 0;
        void AppendVirtual(BSMultiStreamInstanceTriShape&, int32_t) { ++appended; }
    };
}
namespace GrassRuntime {
    struct GroupReadLock { GroupReadLock() {} ~GroupReadLock() {} };
    auto TryRetainShape(RE::BSMultiStreamInstanceTriShape* shape) { return RE::NiPointer{shape}; }
    PRODUCTION_LAYOUT
}
struct QueuedGroup;
struct Lifetime {
    std::atomic_bool alive{true};
    std::atomic_uint64_t generation{0};
    std::atomic_uint32_t observedFrame{0};
    uint64_t queuedEpoch = 0;
    size_t queuedIndex = 0;
};
struct QueueGroup {
    bool batching = true;
    std::atomic_bool compatible{true};
    std::vector<RE::BSMultiStreamInstanceTriShape*> members;
    uint32_t instances = 1, slices = 1;
    uint64_t queuedFrame = UINT64_MAX;
    bool Claim(uint32_t now, RE::BSMultiStreamInstanceTriShape*) { return std::exchange(queuedFrame, now) != now; }
};
QUEUED_TYPES
struct Source {
    RE::BSMultiStreamInstanceTriShape* identity = nullptr;
    std::shared_ptr<QueueGroup> queue = std::make_shared<QueueGroup>();
    std::shared_ptr<Lifetime> lifetime = std::make_shared<Lifetime>();
    uint64_t generation = 0;
    struct Group { uint32_t count = 1; };
    std::vector<Group> groups{1};
    GrassRuntime::GroupLayout groupLayout;
};
bool CurrentGeometry(const Source&) { return true; }
bool CurrentContract(const Source&) { return true; }
namespace globals {
    struct State { std::atomic_uint32_t frameCountAtomic{1}; } stateStorage;
    State* state = &stateStorage;
    namespace features {
        struct Feature { bool IsCrossCellBatchingEnabled() { return true; } } grassOptimizations;
    }
}
struct GrassBucketRenderer {
    struct Impl {
        std::shared_mutex captureMutex;
        std::map<RE::BSMultiStreamInstanceTriShape*, Source> residents;
        std::map<RE::BSMultiStreamInstanceTriShape*, std::pair<std::shared_ptr<Lifetime>, std::string>> identities;
        std::vector<std::shared_ptr<const QueuedGroup>> queuedGroups;
        uint64_t queuedEpoch = 1;
        void UnassignQueue(Source&);
        const QueuedGroup* QueuedFor(RE::BSMultiStreamInstanceTriShape*, uint32_t) const;
        const QueuedGroup* QueuedFor(const Lifetime&, uint32_t) const;
        uint64_t residentRevision = 0;
        std::atomic_bool diagnostics{true};
        unsigned cachedSources = 0, nativeVisibilityBypassed = 0, queuedRepresentatives = 0, queueDuplicates = 0;
        void AssignQueue(Source& source) {
            source.queue = std::make_shared<QueueGroup>();
            source.queue->members.push_back(source.identity);
        }
    };
    std::unique_ptr<Impl> impl = std::make_unique<Impl>();
    unsigned captures = 0;
    bool captureSucceeds = false;
    bool CaptureVisible(RE::BSMultiStreamInstanceTriShape* shape, bool) {
        ++captures;
        if (captureSucceeds) {
            auto& cached = impl->residents.at(shape);
            cached.groupLayout = GrassRuntime::CaptureGroupLayout(shape->runtime);
            cached.generation = cached.lifetime->generation;
        }
        return captureSucceeds;
    }
    bool QueueVisible(RE::BSMultiStreamInstanceTriShape*, RE::NiCullingProcess*, int32_t);
};
PRODUCTION_METHODS
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
int main() {
    try {
        for (unsigned mutation = 0; mutation < 6; ++mutation) {
            GrassBucketRenderer renderer;
            RE::BSMultiStreamInstanceTriShape shape;
            int originalStorage, replacementStorage;
            shape.runtime.instanceGroups = {&originalStorage, 2};
            shape.runtime.activeGroupCount = 1;
            auto& cached = renderer.impl->residents[&shape];
            cached.identity = &shape;
            cached.groupLayout = GrassRuntime::CaptureGroupLayout(shape.runtime);
            cached.queue->members = {&shape};
            renderer.impl->identities[&shape].first = cached.lifetime;
            RE::NiCullingProcess process;
            Require(renderer.QueueVisible(&shape, &process, 0) && renderer.captures == 0 && process.appended == 1,
                "An unchanged snapshot should queue without recapture");
            shape.runtime.instanceCount = 999;
            cached.lifetime->observedFrame = 0;
            Require(renderer.QueueVisible(&shape, &process, 0) && renderer.captures == 0 && process.appended == 1,
                "Generated-only instance totals must not trigger recapture or duplicate representatives");
            Require(cached.lifetime->observedFrame == globals::state->frameCountAtomic,
                "Already queued visibility must refresh residency age");
            switch (mutation) {
            case 0: ++shape.runtime.activeGroupCount; break;
            case 1: --shape.runtime.activeGroupCount; break;
            case 2: ++shape.runtime.instanceGroups.count; break;
            case 3: --shape.runtime.instanceGroups.count; break;
            case 4: shape.runtime.instanceGroups.storage = &replacementStorage; break;
            case 5: ++cached.lifetime->generation; break;
            }
            Require(renderer.QueueVisible(&shape, &process, 0) && renderer.captures == 0 && process.appended == 1,
                "A mid-frame mutation must not duplicate an already suppressed native draw");
            renderer.impl->queuedGroups.clear();
            ++renderer.impl->queuedEpoch;
            ++globals::state->frameCountAtomic;
            Require(!renderer.QueueVisible(&shape, &process, 0) && renderer.captures == 1,
                "Changed native groups must attempt recapture and retain native rendering when unavailable");
            Require(process.appended == 1, "Failed recapture queued an incomplete optimized representative");
            renderer.captureSucceeds = true;
            Require(renderer.QueueVisible(&shape, &process, 0) && renderer.captures == 2 && process.appended == 2,
                "A successfully recaptured snapshot should become eligible again");
            for (unsigned frame = 0; frame < 1000; ++frame)
                Require(renderer.QueueVisible(&shape, &process, 0) && renderer.captures == 2,
                    "Stable visibility repeated capture work");
        }
        std::cout << "Production visibility recapture, native fallback and stable reuse passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
'''.replace("PRODUCTION_LAYOUT", layout).replace("PRODUCTION_METHODS", methods).replace("QUEUED_TYPES", queued_types)
        for devbench in (False, True):
            result = self.compile_and_run(driver, devbench)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
