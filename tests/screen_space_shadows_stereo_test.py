"""Exercise production SSS stereo publication, padding and resource recreation."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from skylighting_settings_test import block


ROOT = Path(__file__).resolve().parents[1]


class ScreenSpaceShadowsStereoTests(unittest.TestCase):
    def test_production_stereo_lifecycle(self):
        compiler = os.environ.get("CXX") or next(
            (path for name in ("cl", "c++", "clang++", "g++") if (path := shutil.which(name))), None)
        if not compiler:
            self.skipTest("A C++20 compiler is required")
        source = (ROOT / "src/Features/ScreenSpaceShadows.cpp").read_text(encoding="utf-8")
        header = (ROOT / "src/Features/ScreenSpaceShadows.h").read_text(encoding="utf-8")
        methods = "\n".join(block(source, signature) for signature in (
            "bool ScreenSpaceShadows::IsRuntimeEnabled()",
            "bool ScreenSpaceShadows::IsPerformanceCostMeasurementReady()",
            "ScreenSpaceShadows::StereoPass ScreenSpaceShadows::DrawShadows()",
            "bool ScreenSpaceShadows::HasStereoSyncResources(",
            "void ScreenSpaceShadows::DrawStereoSync(",
            "void ScreenSpaceShadows::Prepass()",
            "void ScreenSpaceShadows::SetupResources()"))
        fields = header[header.index("\tTexture2D* screenSpaceShadowsTexture"):
                        header.index("\tID3D11ComputeShader* GetStereoShader(")]
        driver = r'''
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>
#include "Utils/RuntimeToggle.h"
using uint = unsigned;
struct float2 { float x, y; };
struct float3 { float x, y, z; void Normalize() {} };
struct float4 { float x, y, z, w; };
struct Matrix { Matrix Transpose() const { return {}; } };
namespace DirectX::SimpleMath {
    struct Vector4 { static float4 Transform(float4 value, Matrix) { return value; } };
}
namespace SKSE::stl {
    template<class F> struct scope_exit {
        F action;
        explicit scope_exit(F function) : action(std::move(function)) {}
        ~scope_exit() { action(); }
    };
}
void Require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
float ReferenceShadowSample(uint x, uint y) { return float(x + y * 17 + 1) / 256.0f; }
#define ZoneScoped
#define ZoneScopedS(...)
#define CS_GPU_PASS(...)
#define CS_GPU_PASS_INDEXED(...)
#define CS_GPU_PASS_SELECT(condition, a, b) (void)(condition)
struct D3D11_TEXTURE2D_DESC { uint Width = 16, Height = 10, Format = 0, BindFlags = 0; };
struct D3D11_SHADER_RESOURCE_VIEW_DESC { uint Format = 0; };
struct D3D11_UNORDERED_ACCESS_VIEW_DESC { uint Format, ViewDimension; struct { uint MipSlice; } Texture2D; };
struct D3D11_SAMPLER_DESC {
    uint Filter, AddressU, AddressV, AddressW, MaxAnisotropy;
    float MinLOD, MaxLOD, BorderColor[4];
};
constexpr uint DXGI_FORMAT_R8_UNORM = 1, D3D11_BIND_SHADER_RESOURCE = 2, D3D11_BIND_UNORDERED_ACCESS = 4;
constexpr uint D3D11_UAV_DIMENSION_TEXTURE2D = 1, D3D11_FILTER_MIN_MAG_MIP_POINT = 1, D3D11_TEXTURE_ADDRESS_BORDER = 1;
constexpr float D3D11_FLOAT32_MAX = std::numeric_limits<float>::max();
struct Image {
    D3D11_TEXTURE2D_DESC desc;
    std::vector<float> pixels;
    explicit Image(D3D11_TEXTURE2D_DESC d = {}) : desc(d), pixels(d.Width * d.Height, -1.0f) {}
    void GetDesc(D3D11_TEXTURE2D_DESC* result) const { *result = desc; }
};
struct ID3D11ShaderResourceView {
    Image* image;
    void GetDesc(D3D11_SHADER_RESOURCE_VIEW_DESC* result) const { result->Format = image->desc.Format; }
};
struct ID3D11UnorderedAccessView { Image* image; };
struct ID3D11Buffer { std::array<float, 4> values{}; };
struct ID3D11SamplerState { void Release() { delete this; } };
struct ID3D11ComputeShader { bool reproject; int eye = -1; } syncShader{false}, reprojectShader{true}, leftShader{false, 0}, rightShader{false, 1};
template<class T> struct View {
    T* value = nullptr;
    T* get() const { return value; }
    T* operator->() const { return value; }
    explicit operator bool() const { return value != nullptr; }
};
struct Texture2D {
    static inline int allocationsBeforeFailure = -1;
    static inline uint allocations = 0;
    D3D11_TEXTURE2D_DESC desc;
    Image image;
    ID3D11ShaderResourceView source;
    ID3D11UnorderedAccessView target;
    View<Image> resource;
    View<ID3D11ShaderResourceView> srv;
    View<ID3D11UnorderedAccessView> uav;
    explicit Texture2D(D3D11_TEXTURE2D_DESC d, const char*) : desc(d), image(d), source{&image}, target{&image}, resource{&image} {
        if (allocationsBeforeFailure == 0) throw std::runtime_error("Injected allocation failure");
        if (allocationsBeforeFailure > 0) --allocationsBeforeFailure;
        ++allocations;
    }
    void CreateSRV(D3D11_SHADER_RESOURCE_VIEW_DESC) { srv.value = &source; }
    void CreateUAV(D3D11_UNORDERED_ACCESS_VIEW_DESC) { uav.value = &target; }
};
template<class T> int ConstantBufferDesc() { return sizeof(T); }
struct ConstantBuffer {
    static inline bool failStereoUpdate = false;
    static inline int raymarchUpdatesBeforeFailure = -1;
    static inline uint updates = 0;
    ID3D11Buffer buffer;
    explicit ConstantBuffer(int, const char*) {}
    ID3D11Buffer* CB() { return &buffer; }
    template<class T> void Update(const T& value) {
        ++updates;
        if constexpr (requires { value.FrameDim; }) {
            if (failStereoUpdate) throw std::runtime_error("Injected stereo map failure");
            std::copy_n(value.FrameDim, 2, buffer.values.begin());
            std::copy_n(value.RcpFrameDim, 2, buffer.values.begin() + 2);
        } else {
            if (raymarchUpdatesBeforeFailure == 0) throw std::runtime_error("Injected raymarch map failure");
            if (raymarchUpdatesBeforeFailure > 0) --raymarchUpdatesBeforeFailure;
            buffer.values[0] = std::round(1.0f / value.InvDepthTextureSize[0]);
            buffer.values[1] = std::round(1.0f / value.InvDepthTextureSize[1]);
        }
    }
};
struct Context {
    ID3D11ShaderResourceView* published = nullptr;
    std::array<ID3D11ShaderResourceView*, 2> sources{};
    ID3D11UnorderedAccessView* target = nullptr;
    ID3D11ComputeShader* shader = nullptr;
    ID3D11Buffer* constants = nullptr;
    ID3D11SamplerState* sampler = nullptr;
    uint clears = 0, dispatches = 0;
    std::array<uint, 2> raymarchDispatches{};
    void PSSetShaderResources(uint slot, uint count, ID3D11ShaderResourceView* const* views) {
        Require(slot == 45 && count == 1, "Unexpected pixel shader slots");
        Require(!target || !views[0] || target->image != views[0]->image, "Published a bound UAV");
        published = views[0];
    }
    void CSSetShaderResources(uint slot, uint count, ID3D11ShaderResourceView* const* views) {
        for (uint i = 0; i < count; ++i) {
            Require(!target || !views[i] || target->image != views[i]->image, "Read/write SRV hazard");
            sources.at(slot + i) = views[i];
        }
    }
    void CSSetUnorderedAccessViews(uint slot, uint count, ID3D11UnorderedAccessView* const* views, const uint*) {
        Require(slot == 0 && count == 1, "Unexpected UAV slots");
        if (views[0]) {
            Require(!published || published->image != views[0]->image, "Pixel/compute UAV hazard");
            for (const auto* source : sources)
                Require(!source || source->image != views[0]->image, "Compute read/write UAV hazard");
        }
        target = views[0];
    }
    void CSSetConstantBuffers(uint slot, uint count, ID3D11Buffer* const* buffers) {
        Require(slot == 1 && count == 1, "Unexpected constant slots"); constants = buffers[0];
    }
    void CSSetSamplers(uint slot, uint count, ID3D11SamplerState* const* values) {
        Require(slot == 0 && count == 1, "Unexpected sampler slots"); sampler = values[0];
    }
    void CSSetShader(ID3D11ComputeShader* value, void*, uint) { shader = value; }
    void ClearUnorderedAccessViewFloat(ID3D11UnorderedAccessView* view, const float* color) {
        Require(view && (!published || published->image != view->image), "Cleared a published texture");
        for (const auto* source : sources)
            Require(!source || source->image != view->image, "Cleared a compute source");
        Require(color[0] == 1.0f, "SSS neutral must be white");
        std::fill(view->image->pixels.begin(), view->image->pixels.end(), color[0]); ++clears;
    }
    void CopyResource(Image*, Image*) { throw std::runtime_error("Stereo copied the whole source"); }
    void Dispatch(uint gx, uint gy, uint gz) {
        Require(sources[0] && target && shader && constants, "Incomplete shadow inputs");
        const uint width = uint(constants->values[0]), height = uint(constants->values[1]);
        if (shader->eye >= 0) {
            Require(sampler && !sources[1], "Raymarch source/sampler state changed");
            auto& output = *target->image;
            const uint origin = uint(shader->eye) * width;
            for (uint y = 0; y < height; ++y)
                for (uint x = 0; x < width; ++x)
                    output.pixels.at(y * output.desc.Width + origin + x) = ReferenceShadowSample(origin + x, y);
            ++raymarchDispatches.at(shader->eye);
            return;
        }
        Require(sources[1] && !sampler, "Incomplete stereo source or stale raymarch sampler");
        Require(sources[1]->image != target->image, "Stereo source aliases its output");
        Require(gx == (width + 7) / 8 && gy == (height + 7) / 8 && gz == 1, "Incomplete stereo coverage");
        Require(constants->values[2] == 1.0f / width && constants->values[3] == 1.0f / height, "Wrong stereo constants");
        const auto& input = *sources[1]->image;
        auto& output = *target->image;
        for (uint y = 0; y < height; ++y)
            for (uint x = 0; x < width; ++x) {
                // Distinct neighbor/cross-eye donors expose accidental in-place execution.
                const uint donor = shader->reproject ? x % (width / 2) : (x + width / 2 + 1) % width;
                const float source = input.pixels[y * input.desc.Width + x];
                const float other = input.pixels[y * input.desc.Width + donor];
                output.pixels[y * output.desc.Width + x] = shader->reproject ? other : (source + other) * .5f;
            }
        ++dispatches;
    }
} contextStorage;
using ID3D11DeviceContext = Context;
struct ID3D11Device {
    int CreateSamplerState(const D3D11_SAMPLER_DESC*, ID3D11SamplerState** sampler) { *sampler = new ID3D11SamplerState; return 0; }
} deviceStorage;
namespace RE {
    struct Sky { enum class Mode { kFull, kNone }; struct { Mode value = Mode::kFull; Mode get() const { return value; } } mode; };
    struct NiDirectionalLight {
        float3 direction{0, 0, -1};
        auto& GetWorldDirection() { return direction; }
    } directionalLight;
    namespace RENDER_TARGET { constexpr uint kSHADOW_MASK = 0; }
}
template<class T> T skyrim_cast(RE::NiDirectionalLight* light) { return static_cast<T>(light); }
struct SunLight { View<RE::NiDirectionalLight> light{&RE::directionalLight}; } sunLight;
struct Scene {
    struct { SunLight* sunLight = &::sunLight; } data;
    auto& GetRuntimeData() const { return data; }
} sceneStorage;
struct Accumulator {
    struct { Scene* activeShadowSceneNode = &sceneStorage; } data;
    auto& GetRuntimeData() { return data; }
} accumulatorStorage;
auto* accumulatorPointer = &accumulatorStorage;
struct GraphicsState {
    struct { float dynamicResolutionWidthRatio = 1, dynamicResolutionHeightRatio = 1; } data;
    auto& GetRuntimeData() { return data; }
} graphicsStateStorage;
struct FrameBuffer {
    Matrix projection;
    auto& GetCameraViewProjUnjittered(uint) { return projection; }
};
Image nativeTarget;
ID3D11ShaderResourceView nativeView{&nativeTarget};
struct Renderer {
    struct { struct { Image* texture = &nativeTarget; ID3D11ShaderResourceView* SRV = &nativeView; } renderTargets[1]; } data;
    auto& GetRuntimeData() { return data; }
} rendererStorage;
RE::Sky skyStorage;
namespace globals {
    struct State {
        float2 screenSize{8, 6};
        uint32_t frameCount = 0;
        bool pendingPostLoadRuntimeReset = false;
        bool IsSaveLoadSafeModeActive() const { return false; }
        bool IsEngineSaveLoadActivityActive() const { return false; }
        bool IsMainOrLoadingMenuOpen() const { return false; }
    } stateStorage;
    State* state = &stateStorage;
    namespace d3d { auto* context = &contextStorage; auto* device = &deviceStorage; }
    namespace game {
        bool isVR = true;
        auto* sky = &skyStorage;
        auto* renderer = &rendererStorage;
        auto* graphicsState = &graphicsStateStorage;
        struct { Scene* shadowSceneNode[1]{&sceneStorage}; } shadowState;
        auto* smState = &shadowState;
        View<Accumulator*> currentAccumulator{&accumulatorPointer};
        FrameBuffer frameBufferCached;
    }
    namespace features {
        struct { float GetFarDepth() const { return 1.0f; } float GetNearDepth() const { return 0.0f; } } reverseZ;
    }
}
namespace REL { struct Module { static bool IsVR() { return globals::game::isVR; } }; }
bool syncAvailable = true, reprojectAvailable = true, raymarchLeftAvailable = true, raymarchRightAvailable = true;
bool UseTerrainBlendingDepth() { return false; }
namespace Util {
    template<class T> struct LazyShader {
        void Reset() {}
        template<class... Args> T* Get(Args&&...) { return syncAvailable ? &syncShader : nullptr; }
    };
    float2 ConvertToDynamic(float2 value) { return value; }
    bool depthReady = true;
    auto* GetCurrentSceneDepthSRV(bool) { return depthReady ? &nativeView : nullptr; }
    void SetResourceName(ID3D11SamplerState*, const char*) {}
    void BindGlobalConstantBuffersForCS(Context*) {}
    bool TryGetDepthSrvDimensions(ID3D11ShaderResourceView* view, uint& width, uint& height) {
        width = view->image->desc.Width; height = view->image->desc.Height; return true;
    }
    enum class VRDepthLayout { CombinedStereo, PerEye, Unknown };
    VRDepthLayout DetectVRDepthLayout(uint, int) { return VRDepthLayout::CombinedStereo; }
}
namespace Bend {
    struct DispatchList {
        float LightCoordinate_Shader[4]{};
        int DispatchCount = 1;
        struct { int WaveOffset_Shader[2]{}; uint WaveCount[3]{1, 1, 1}; } Dispatch[1];
    };
    DispatchList BuildDispatchList(float*, int*, int*, int*) { return {}; }
}
struct FoveatedShadowState {
    bool active = false;
    float centerScale = 1, centerFeather = 0, centerHorizontalScale = 1;
    std::array<float2, 2> centerOffsets{};
};
template<class T> FoveatedShadowState ResolveFoveatedShadowState(const T&, bool) { return {}; }
struct DispatchBounds { uint minX, minY, maxX, maxY; };
DispatchBounds BuildFoveatedBounds(const FoveatedShadowState&, uint, uint minX, uint maxX, uint height) {
    return {minX, 0, maxX, height};
}
namespace REX::W32 { template<class T> T* AsReal(T* value) { return value; } }
namespace DX { void ThrowIfFailed(int result) { Require(result == 0, "Creation failed"); } }
namespace logger { uint warnings = 0; template<class... Args> void warn(Args&&...) { ++warnings; } }
PRODUCTION_CLEANUP
struct ScreenSpaceShadows {
    Util::RuntimeToggle runtimeToggle{true};
    BEND_SETTINGS;
    BendSettings bendSettings;
    bool loaded = true;
    bool IsEnabledRequested() const { return runtimeToggle.Get(); }
    void SetEnabled(bool enabled) { runtimeToggle.Set(enabled); }
    bool IsRuntimeEnabled() const;
    bool IsPerformanceCostMeasurementReady() const;
    MEASUREMENT_ENABLED
    bool enableStereoSync = true, useStereoReproject = false;
    RAYMARCH_CONSTANTS;
    STEREO_CONSTANTS;
    ConstantBuffer* raymarchCB = nullptr;
    ID3D11SamplerState* pointBorderSampler = nullptr;
    RESOURCE_FIELDS
    ID3D11ComputeShader* GetStereoShader(bool reproject) {
        if (!reproject) return syncAvailable ? &syncShader : nullptr;
        ++reprojectLookups;
        return reprojectAvailable ? &reprojectShader : nullptr;
    }
    uint reprojectLookups = 0;
    bool HasStereoSyncResources(float2) const;
    void DrawStereoSync(const StereoPass&); void Prepass(); void SetupResources();
    void ClearShaderCache() {}
    StereoPass DrawShadows();
    uint compiledSampleCount = 64;
    uint GetScaledSampleCount(bool) { return 64; }
    ID3D11ComputeShader* GetComputeRaymarch() { return raymarchLeftAvailable ? &leftShader : nullptr; }
    ID3D11ComputeShader* GetComputeRaymarchRight() { return raymarchRightAvailable ? &rightShader : nullptr; }
    ~ScreenSpaceShadows() {
        delete screenSpaceShadowsTexture; delete stereoSyncScratchTexture;
        delete raymarchCB; delete stereoSyncCB;
        if (pointBorderSampler) pointBorderSampler->Release();
    }
};
PRODUCTION_METHODS
void RunFrame(ScreenSpaceShadows& feature) { ++globals::state->frameCount; feature.Prepass(); }
void CheckOutput(const ScreenSpaceShadows& feature, bool stereo, bool reproject = false, bool white = false) {
    const auto& image = feature.screenSpaceShadowsTexture->image;
    const uint width = uint(globals::state->screenSize.x), height = uint(globals::state->screenSize.y);
    Require(contextStorage.published == feature.screenSpaceShadowsTexture->srv.get(), "Published the stale producer");
    Require(!contextStorage.target && !contextStorage.sources[0] && !contextStorage.sources[1] &&
        !contextStorage.constants && !contextStorage.shader && !contextStorage.sampler, "Shadows retained compute bindings");
    for (uint y = 0; y < image.desc.Height; ++y)
        for (uint x = 0; x < image.desc.Width; ++x) {
            float expected = 1.0f;
            if (!white && x < width && y < height) {
                expected = ReferenceShadowSample(x, y);
                if (reproject) expected = ReferenceShadowSample(x % (width / 2), y);
                else if (stereo) expected = (expected + ReferenceShadowSample((x + width / 2 + 1) % width, y)) * .5f;
            }
            Require(image.pixels[y * image.desc.Width + x] == expected, "Active output or inactive neutral padding changed");
        }
}
void CheckFailureFallback(ScreenSpaceShadows& feature, bool stereoFailure) {
    feature.useStereoReproject = stereoFailure;
    ConstantBuffer::failStereoUpdate = stereoFailure;
    ConstantBuffer::raymarchUpdatesBeforeFailure = stereoFailure ? -1 : 1;
    auto* original = feature.screenSpaceShadowsTexture;
    const auto warnings = logger::warnings;
    const auto raymarches = contextStorage.raymarchDispatches;
    const auto selectedFov = feature.bendSettings.EnableFoveated;
    RunFrame(feature);
    CheckOutput(feature, false, false, true);
    Require(feature.screenSpaceShadowsTexture == original && feature.shadowDispatchFailed.load(), "Failed pass published partial output or lost its failure latch");
    Require(contextStorage.raymarchDispatches[0] == raymarches[0] + 1 && contextStorage.raymarchDispatches[1] == raymarches[1], "Failure did not follow one completed donor-eye raymarch");
    Require(logger::warnings == warnings + 1, "Dispatch failure was not logged once");
    Require(feature.IsEnabledRequested() && feature.bendSettings.Enable == 1 && feature.bendSettings.EnableFoveated == selectedFov &&
        feature.useStereoReproject == stereoFailure, "Failure changed saved or requested shadow settings");
    Require(!feature.IsRuntimeEnabled() && !feature.IsPerformanceCostMeasurementReady() && !feature.IsPerformanceCostMeasurementEnabled(), "Failure remained active or measurable");
    ConstantBuffer::failStereoUpdate = false;
    ConstantBuffer::raymarchUpdatesBeforeFailure = -1;
    const auto updates = ConstantBuffer::updates, clears = contextStorage.clears, dispatches = contextStorage.dispatches;
    feature.SetEnabled(false); RunFrame(feature); CheckOutput(feature, false, false, true);
    feature.SetEnabled(true); RunFrame(feature); CheckOutput(feature, false, false, true);
    for (uint frame = 0; frame < 5; ++frame) { RunFrame(feature); CheckOutput(feature, false, false, true); }
    Require(feature.shadowDispatchFailed.load() && ConstantBuffer::updates == updates && contextStorage.clears == clears &&
        contextStorage.dispatches == dispatches && logger::warnings == warnings + 1, "Latched failure retried work, cleared/logged per frame, or recovered on a toggle");
    contextStorage.published = nullptr;
    if (stereoFailure) {
        Texture2D::allocationsBeforeFailure = 1;
        feature.SetupResources(); RunFrame(feature);
        Require(feature.shadowDispatchFailed.load() && !contextStorage.published, "Failed resource recreation cleared the failure latch");
        Texture2D::allocationsBeforeFailure = -1;
    }
    feature.SetupResources(); RunFrame(feature); CheckOutput(feature, true, stereoFailure);
    Require(feature.IsRuntimeEnabled() && feature.IsPerformanceCostMeasurementReady() && feature.IsPerformanceCostMeasurementEnabled(), "Successful resource recreation did not recover shadows");
}
int main() {
    try {
        ScreenSpaceShadows feature;
        feature.SetupResources();
        auto* first = feature.screenSpaceShadowsTexture;
        RunFrame(feature); CheckOutput(feature, true);
        Require(first != feature.screenSpaceShadowsTexture && contextStorage.clears == 2, "Initial scratch was not initialized/swapped");
        const auto allocations = Texture2D::allocations;
        Util::depthReady = false;
        first = feature.screenSpaceShadowsTexture;
        const auto beforeMissingDepth = contextStorage.raymarchDispatches;
        RunFrame(feature); CheckOutput(feature, false, false, true);
        Require(contextStorage.raymarchDispatches == beforeMissingDepth && first == feature.screenSpaceShadowsTexture &&
            !feature.shadowDispatchFailed.load(), "Missing depth ran a pass or latched a device failure");
        Util::depthReady = true;
        for (uint frame = 0; frame < 20; ++frame) {
            const auto before = contextStorage.clears;
            first = feature.screenSpaceShadowsTexture;
            RunFrame(feature); CheckOutput(feature, true);
            Require(first != feature.screenSpaceShadowsTexture && contextStorage.clears == before + 1, "Stable stereo added a full clear");
        }
        Require(Texture2D::allocations == allocations, "Stereo allocated per frame");
        for (auto extent : {float2{4, 3}, float2{6, 2}, float2{8, 6}}) {
            const auto before = contextStorage.clears;
            const bool shrink = extent.x < globals::state->screenSize.x || extent.y < globals::state->screenSize.y;
            globals::state->screenSize = extent;
            RunFrame(feature); CheckOutput(feature, true);
            Require(contextStorage.clears == before + (shrink ? 2 : 1), "Padding clear policy lost resize history");
        }
        feature.enableStereoSync = false;
        first = feature.screenSpaceShadowsTexture;
        globals::state->screenSize = {4, 4};
        RunFrame(feature); CheckOutput(feature, false);
        Require(first == feature.screenSpaceShadowsTexture, "Disabled stereo swapped output");
        feature.enableStereoSync = true;
        RunFrame(feature); CheckOutput(feature, true);
        feature.SetEnabled(false);
        RunFrame(feature); CheckOutput(feature, false, false, true);
        const auto cleared = contextStorage.clears;
        RunFrame(feature); CheckOutput(feature, false, false, true);
        Require(contextStorage.clears == cleared, "Disabled SSS cleared an already neutral output");
        feature.SetEnabled(true);
        RunFrame(feature); CheckOutput(feature, true);
        syncAvailable = false;
        first = feature.screenSpaceShadowsTexture;
        RunFrame(feature); CheckOutput(feature, false);
        Require(first == feature.screenSpaceShadowsTexture, "Unavailable stereo shader swapped output");
        syncAvailable = true;
        for (auto* unavailable : {&raymarchLeftAvailable, &raymarchRightAvailable}) {
            *unavailable = false;
            const auto raymarches = contextStorage.raymarchDispatches;
            first = feature.screenSpaceShadowsTexture;
            RunFrame(feature); CheckOutput(feature, false, false, true);
            Require(first == feature.screenSpaceShadowsTexture, "Missing raymarch published a stereo result");
            Require(contextStorage.raymarchDispatches == raymarches && !feature.shadowDispatchFailed.load(), "Missing required raymarch shader left partial eyes or latched a device failure");
            *unavailable = true;
        }
        feature.useStereoReproject = true;
        raymarchRightAvailable = false;
        const auto lookups = feature.reprojectLookups;
        RunFrame(feature); CheckOutput(feature, true, true);
        Require(feature.reprojectLookups == lookups + 1, "Reprojection shader selection was repeated");
        raymarchRightAvailable = true;
        auto* savedUav = feature.stereoSyncScratchTexture->uav.get();
        feature.stereoSyncScratchTexture->uav.value = nullptr;
        first = feature.screenSpaceShadowsTexture;
        RunFrame(feature); CheckOutput(feature, false);
        Require(first == feature.screenSpaceShadowsTexture, "Missing alternate UAV swapped output or skipped right eye");
        feature.stereoSyncScratchTexture->uav.value = savedUav;
        reprojectAvailable = false;
        RunFrame(feature); CheckOutput(feature, true);
        syncAvailable = false;
        RunFrame(feature); CheckOutput(feature, false);
        syncAvailable = true;
        reprojectAvailable = true;
        feature.useStereoReproject = false;
        for (float invalid : {0.0f, -1.0f, 17.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()})
            Require(!feature.HasStereoSyncResources({invalid, 4}), "Invalid stereo dimensions admitted");
        auto* scratchResource = feature.stereoSyncScratchTexture->resource.value;
        feature.stereoSyncScratchTexture->resource.value = feature.screenSpaceShadowsTexture->resource.value;
        Require(!feature.HasStereoSyncResources({4, 4}), "Aliased roles admitted");
        feature.stereoSyncScratchTexture->resource.value = scratchResource;
        CheckFailureFallback(feature, true);
        CheckFailureFallback(feature, false);
        nativeTarget.desc.Width = 20; nativeTarget.desc.Height = 12;
        globals::state->screenSize = {10, 8};
        feature.SetupResources();
        // The engine replaces its own old bindings during render-target recreation.
        contextStorage.published = nullptr;
        const auto beforeRecreate = contextStorage.clears;
        RunFrame(feature); CheckOutput(feature, true);
        Require(contextStorage.clears == beforeRecreate + 2, "Recreated scratch reused old padding validity");
        Texture2D::allocationsBeforeFailure = 1;
        contextStorage.published = nullptr;
        feature.SetupResources(); RunFrame(feature);
        Require(!feature.screenSpaceShadowsTexture && !feature.stereoSyncScratchTexture && !contextStorage.published, "Partial creation published stale output");
        Texture2D::allocationsBeforeFailure = -1;
        feature.SetupResources(); RunFrame(feature); CheckOutput(feature, true);
        globals::game::isVR = false;
        contextStorage.published = nullptr;
        feature.SetupResources(); RunFrame(feature); CheckOutput(feature, false);
        Require(!feature.stereoSyncScratchTexture, "Flat path allocated stereo scratch");
        std::cout << "PASS: production SSS stereo publication, donor coverage, padding, failures and recreation\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
'''
        driver = driver.replace("BEND_SETTINGS", block(header, "struct BendSettings"))
        driver = driver.replace("RAYMARCH_CONSTANTS", block(header, "struct alignas(16) RaymarchCB"))
        driver = driver.replace("STEREO_CONSTANTS", block(header, "struct alignas(16) StereoSyncCB"))
        measurement = block(header, "virtual bool IsPerformanceCostMeasurementEnabled()")
        driver = driver.replace("MEASUREMENT_ENABLED", measurement.replace("virtual ", "").replace(" override", ""))
        driver = driver.replace("RESOURCE_FIELDS", fields)
        driver = driver.replace("PRODUCTION_CLEANUP", block(source, "void ClearShadowComputeState("))
        driver = driver.replace("PRODUCTION_METHODS", methods)
        with tempfile.TemporaryDirectory() as directory:
            cpp = Path(directory) / "stereo.cpp"
            binary = Path(directory) / ("stereo.exe" if os.name == "nt" else "stereo")
            cpp.write_text(driver, encoding="utf-8")
            if Path(compiler).name.lower() in ("cl", "cl.exe"):
                command = [compiler, "/nologo", "/std:c++20", "/EHsc", f"/I{ROOT / 'src'}", str(cpp), f"/Fe:{binary}"]
            else:
                command = [compiler, "-std=c++20", "-Wall", "-Wextra", "-I", str(ROOT / "src"), str(cpp), "-o", str(binary)]
            result = subprocess.run(command, cwd=directory, text=True, capture_output=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(binary)], text=True, capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            print(result.stdout.strip())


if __name__ == "__main__":
    unittest.main()
