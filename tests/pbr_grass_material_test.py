"""Exercise the production grass conversion before the engine interns it."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from skylighting_settings_test import block


ROOT = Path(__file__).resolve().parents[1]


class PBRGrassMaterialTests(unittest.TestCase):
    def test_complete_material_and_safe_defaults(self):
        compiler = os.environ.get("CXX") or shutil.which("cl")
        self.assertIsNotNone(compiler, "Run in the MSVC developer environment")
        source = (ROOT / "src/TruePBR.cpp").read_text(encoding="utf-8")
        methods = "\n".join(block(source, signature) for signature in (
            "bool TruePBR::IsPBRGrassMaterial(", "static std::span<const float> ReadPBRNifFloats(", "void TruePBR::SetupGrassMaterial("))
        material_source = (ROOT / "src/TruePBR/BSLightingShaderMaterialPBR.cpp").read_text(encoding="utf-8")
        methods += "\n" + block(material_source, "void BSLightingShaderMaterialPBR::ApplyNifOverrides(")
        methods += "\n" + block(material_source, "bool BSLightingShaderMaterialPBR::ApplyNifFuzzParameters(")
        hook = block(source, "struct BSLightingShaderProperty_PostLinkObject") + ";"
        hook = hook.replace("static inline REL::Relocation<decltype(thunk)> func;",
                            "static inline auto func = NativePostLink;")
        methods += "\n" + hook
        driver = r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <set>
#include <string>
#include <unordered_map>
#include <limits>
namespace Util { bool IsFinite(float value) { return std::isfinite(value); } }
namespace logger { unsigned warnings = 0; template<class... T> void warn(T&&...) { ++warnings; } }
template<class T, class U> T netimmerse_cast(U* value) { return dynamic_cast<T>(value); }
enum class PBRFlags { TwoLayer = 1, HairMarschner = 2 };
namespace RE {
struct NiStream { char inputFilePath[260]{}; };
struct NiExtraData { virtual ~NiExtraData() = default; };
struct NiFloatsExtraData : NiExtraData { uint32_t size = 0; float* value = nullptr; };
struct NiSourceTexture {};
struct BSShaderMaterial { virtual ~BSShaderMaterial() = default; };
struct BSLightingShaderMaterialBase : BSShaderMaterial {
    std::shared_ptr<NiSourceTexture> diffuseTexture;
    unsigned textureClampMode = 0;
};
struct BSShaderProperty {
    enum class EShaderPropertyFlag { kVertexLighting };
    struct Flags { bool authored = false; bool any(EShaderPropertyFlag) const { return authored; } } flags;
    BSShaderMaterial* material = nullptr;
};
struct BSLightingShaderProperty : BSShaderProperty {
    std::unique_ptr<BSShaderMaterial> owned;
    unsigned internCalls = 0;
    std::unordered_map<std::string, NiExtraData*> extra;
    NiExtraData* GetExtraData(const char* name) const { auto it = extra.find(name); return it == extra.end() ? nullptr : it->second; }
    void SetMaterial(BSShaderMaterial*, bool);
};
}
struct BSLightingShaderMaterialPBR : RE::BSLightingShaderMaterialBase {
    struct Flags { unsigned bits = 0; bool any(PBRFlags a, PBRFlags b) const { return (bits & (unsigned(a) | unsigned(b))) != 0; } } pbrFlags;
    std::string inputFilePath;
    std::optional<std::array<float, 4>> grassThinSurfaceOverride;
    std::optional<std::array<float, 2>> nifFuzzOverride;
    bool fuzzRoughnessTexture = false;
    float subsurfaceBalance = .75f, thinSurfaceSpecularWeight = .5f, thinSurfaceBackSpecularWeight = .5f, thinSurfaceBackRoughnessScale = 1, fuzzRoughness = -1;
    void ApplyNifOverrides();
    bool ApplyNifFuzzParameters(std::span<const float>);
    std::shared_ptr<RE::NiSourceTexture> normalTexture, rmaosTexture, featuresTexture0;
    float roughness = 1, specular = .04f, subsurface = 0;
    struct Registry { std::set<BSLightingShaderMaterialPBR*> members;
        bool Contains(BSLightingShaderMaterialPBR* value) const { return members.contains(value); }
    };
    inline static Registry All;
    void CopyMembers(RE::BSShaderMaterial* source) {
        *this = *static_cast<BSLightingShaderMaterialPBR*>(source);
    }
};
void RE::BSLightingShaderProperty::SetMaterial(RE::BSShaderMaterial* source, bool intern) {
    assert(intern);
    ++internCalls;
    auto clone = std::make_unique<BSLightingShaderMaterialPBR>();
    clone->CopyMembers(source);
    BSLightingShaderMaterialPBR::All.members.insert(clone.get());
    material = clone.get(); owned = std::move(clone);
}
struct GraphicsState {
    std::shared_ptr<RE::NiSourceTexture> defaultTextureWhite = std::make_shared<RE::NiSourceTexture>();
    std::shared_ptr<RE::NiSourceTexture> defaultTextureNormalMap = std::make_shared<RE::NiSourceTexture>();
    const GraphicsState& GetRuntimeData() const { return *this; }
};
namespace globals::game { GraphicsState state; GraphicsState* graphicsState = &state; }
struct TruePBR {
    bool loaded = true;
    bool IsPBRGrassMaterial(const RE::BSShaderMaterial*) const;
    void SetupGrassMaterial(RE::BSLightingShaderProperty*, RE::BSLightingShaderProperty*);
};
namespace globals::features { TruePBR truePBR; }
unsigned postLinks = 0;
void NativePostLink(RE::BSLightingShaderProperty*, RE::NiStream&) { ++postLinks; }
METHODS
int main() {
    TruePBR pbr;
    BSLightingShaderMaterialPBR first, second;
    first.normalTexture = std::make_shared<RE::NiSourceTexture>();
    first.rmaosTexture = std::make_shared<RE::NiSourceTexture>();
    first.featuresTexture0 = std::make_shared<RE::NiSourceTexture>();
    first.roughness = .2f; first.subsurface = .3f;
    second.CopyMembers(&first);
    second.rmaosTexture = std::make_shared<RE::NiSourceTexture>();
    second.normalTexture = std::make_shared<RE::NiSourceTexture>();
    second.subsurface = .7f;
    BSLightingShaderMaterialPBR::All.members = { &first, &second };
    RE::BSLightingShaderProperty source;
    source.flags.authored = true;
    auto diffuse = std::make_shared<RE::NiSourceTexture>();
    RE::BSLightingShaderMaterialBase native;
    native.diffuseTexture = diffuse; native.textureClampMode = 3;
    RE::BSLightingShaderProperty grassA, grassB;
    grassA.material = grassB.material = &native;
    // Alternate creation order must retain the complete authored map sets.
    source.material = &second; pbr.SetupGrassMaterial(&source, &grassB);
    source.material = &first; pbr.SetupGrassMaterial(&source, &grassA);
    auto* a = static_cast<BSLightingShaderMaterialPBR*>(grassA.material);
    auto* b = static_cast<BSLightingShaderMaterialPBR*>(grassB.material);
    assert(a->diffuseTexture == diffuse && b->diffuseTexture == diffuse);
    assert(a->textureClampMode == 3 && b->textureClampMode == 3);
    assert(a->normalTexture == first.normalTexture && b->normalTexture == second.normalTexture);
    assert(a->rmaosTexture == first.rmaosTexture && b->rmaosTexture == second.rmaosTexture);
    assert(a->roughness == .2f && a->subsurface == .3f && b->subsurface == .7f);
    assert(a->featuresTexture0 == first.featuresTexture0);
    assert(grassA.internCalls == 1 && grassB.internCalls == 1);
    std::array thin{ -.25f, .8f, 4.f, 2.f };
    std::array fuzz{ .35f, 0.f };
    RE::NiFloatsExtraData thinData, fuzzData;
    thinData.size = 4; thinData.value = thin.data(); fuzzData.size = 2; fuzzData.value = fuzz.data();
    source.extra = { { "PBRThinSurface", &thinData }, { "PBRFuzz", &fuzzData } };
    RE::BSLightingShaderProperty authored; authored.material = &native;
    pbr.SetupGrassMaterial(&source, &authored);
    auto* adjusted = static_cast<BSLightingShaderMaterialPBR*>(authored.material);
    assert(adjusted->subsurfaceBalance == 0 && adjusted->thinSurfaceSpecularWeight == .8f);
    assert(adjusted->thinSurfaceBackSpecularWeight == 1 && adjusted->thinSurfaceBackRoughnessScale == 2);
    assert(adjusted->fuzzRoughness == .35f && first.fuzzRoughness == -1 && first.subsurfaceBalance == .75f);
    thin[0] = std::numeric_limits<float>::quiet_NaN(); fuzz[1] = 2;
    RE::BSLightingShaderProperty malformed; malformed.material = &native;
    pbr.SetupGrassMaterial(&source, &malformed);
    auto* rejected = static_cast<BSLightingShaderMaterialPBR*>(malformed.material);
    assert(!rejected->grassThinSurfaceOverride && !rejected->nifFuzzOverride && logger::warnings == 2);
    // Authored texture selection survives copies and subsequent config assignment.
    std::array selected{ 3.f, 1.f };
    assert(adjusted->ApplyNifFuzzParameters(selected));
    assert(adjusted->fuzzRoughness == 1 && adjusted->fuzzRoughnessTexture);
    BSLightingShaderMaterialPBR copied; copied.CopyMembers(adjusted);
    copied.fuzzRoughness = .1f; copied.fuzzRoughnessTexture = false;
    copied.ApplyNifOverrides();
    assert(copied.fuzzRoughness == 1 && copied.fuzzRoughnessTexture);
    for (float bad : {std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        selected[0] = bad;
        assert(!copied.ApplyNifFuzzParameters(selected));
        assert(copied.fuzzRoughness == 1 && copied.fuzzRoughnessTexture);
    }
    assert(!copied.ApplyNifFuzzParameters({}));
    assert(!copied.ApplyNifFuzzParameters(std::span(selected).first(1)));
    selected = {-2.f, 0.f};
    assert(copied.ApplyNifFuzzParameters(selected));
    assert(copied.fuzzRoughness == -1 && !copied.fuzzRoughnessTexture);
    // Post-link metadata must fork an interned material, leaving other owners untouched.
    RE::BSLightingShaderProperty object;
    object.flags.authored = true; object.material = &first;
    fuzz = {.2f, 1.f}; object.extra = {{"PBRFuzz", &fuzzData}};
    RE::NiStream stream;
    BSLightingShaderProperty_PostLinkObject::thunk(&object, stream);
    assert(postLinks == 1 && object.internCalls == 1 && object.material != &first);
    const auto* objectMaterial = static_cast<BSLightingShaderMaterialPBR*>(object.material);
    assert(objectMaterial->fuzzRoughness == .2f && objectMaterial->fuzzRoughnessTexture);
    assert(first.fuzzRoughness == -1 && !first.fuzzRoughnessTexture);
    fuzz[1] = 2;
    BSLightingShaderProperty_PostLinkObject::thunk(&object, stream);
    assert(postLinks == 2 && object.internCalls == 1 && object.material == objectMaterial);
    fuzzData.size = 1;
    BSLightingShaderProperty_PostLinkObject::thunk(&object, stream);
    assert(object.internCalls == 1);
    fuzzData.size = 2; fuzz[1] = 1;
    first.pbrFlags.bits = unsigned(PBRFlags::TwoLayer); object.material = &first;
    BSLightingShaderProperty_PostLinkObject::thunk(&object, stream);
    assert(object.internCalls == 1);
    first.pbrFlags.bits = 0; object.material = &native;
    BSLightingShaderProperty_PostLinkObject::thunk(&object, stream);
    assert(object.internCalls == 1);
    source.extra.clear();
    RE::BSLightingShaderMaterialBase emptyNative;
    RE::BSLightingShaderProperty defaults; defaults.material = &emptyNative;
    first.normalTexture.reset(); first.rmaosTexture = globals::game::state.defaultTextureWhite;
    pbr.SetupGrassMaterial(&source, &defaults);
    auto* fallback = static_cast<BSLightingShaderMaterialPBR*>(defaults.material);
    assert(fallback->diffuseTexture == globals::game::state.defaultTextureWhite);
    assert(fallback->normalTexture == globals::game::state.defaultTextureNormalMap);
    assert(!fallback->rmaosTexture);
    RE::BSLightingShaderProperty ordinary; ordinary.material = &native;
    source.material = &native; pbr.SetupGrassMaterial(&source, &ordinary);
    assert(ordinary.material == &native && ordinary.internCalls == 0);
    source.material = &first; pbr.loaded = false; pbr.SetupGrassMaterial(&source, &ordinary);
    assert(ordinary.internCalls == 0);
    pbr.SetupGrassMaterial(nullptr, &ordinary);
    pbr.SetupGrassMaterial(&source, nullptr);
}
'''.replace("METHODS", methods)
        self.compile_and_run(driver, compiler)

    def test_shader_pair_readiness(self):
        compiler = os.environ.get("CXX") or shutil.which("cl")
        self.assertIsNotNone(compiler, "MSVC compiler required")
        source = (ROOT / "src/Hooks.cpp").read_text(encoding="utf-8")
        method = block(source, "struct BSGrassShader_SetupTechnique") + ";"
        method = method.replace("static inline REL::Relocation<decltype(thunk)> func;",
                                "static inline auto func = NativeSetup;")
        driver = r'''
#include <cassert>
#include <cstdint>
struct ID3D11VertexShader {};
struct ID3D11PixelShader {};
namespace RE {
struct BSShader { enum class Type { None, Grass }; };
namespace BSGraphics {
enum { DIRTY_VERTEX_DESC };
struct VertexShader { ID3D11VertexShader* shader; };
struct PixelShader { ID3D11PixelShader* shader; };
}
}
struct State {
    uint32_t modifiedVertexDescriptor = 1, modifiedPixelDescriptor = 2;
    bool enabled = true, deferredPixelShaderMissing = false;
    RE::BSShader::Type selectedCustomPixelShaderType = RE::BSShader::Type::None;
    bool ShaderEnabled(RE::BSShader::Type) const { return enabled; }
};
struct Cache {
    enum class PixelShaderLookup { Draw };
    bool enabled = true;
    RE::BSGraphics::VertexShader* vertex = nullptr;
    RE::BSGraphics::PixelShader* pixel = nullptr;
    bool IsEnabled() const { return enabled; }
    auto GetVertexShader(RE::BSShader&, uint32_t) { return vertex; }
    auto GetPixelShader(RE::BSShader&, uint32_t, PixelShaderLookup) { return pixel; }
};
namespace SIE { using ShaderCache = Cache; }
struct Deferred {
    bool deferredPass = false, captureReady = true;
    void InvalidateCharacterCategoryCapture() { captureReady = false; }
};
struct Context {
    ID3D11VertexShader* vertex = nullptr;
    ID3D11PixelShader* pixel = nullptr;
    void VSSetShader(ID3D11VertexShader* value, void*, unsigned) { vertex = value; }
    void PSSetShader(ID3D11PixelShader* value, void*, unsigned) { pixel = value; }
};
struct Flags { bool dirty = false; void set(int) { dirty = true; } };
namespace globals {
State stateValue; State* state = &stateValue;
Cache cacheValue; Cache* shaderCache = &cacheValue;
Deferred deferredValue; Deferred* deferred = &deferredValue;
namespace features {
struct Feature { bool loaded = true; } truePBR, grassLighting, grassOptimizations;
Feature adaptiveBrightness{false};
}
namespace d3d { Context contextValue; Context* context = &contextValue; }
namespace game {
RE::BSGraphics::VertexShader* vertex;
RE::BSGraphics::PixelShader* pixel;
auto currentVertexShader = &vertex;
auto currentPixelShader = &pixel;
Flags flags; Flags* stateUpdateFlags = &flags;
}
}
ID3D11VertexShader nativeVS, customVS;
ID3D11PixelShader nativePS, customPS;
RE::BSGraphics::VertexShader fixtureNativeVertex{&nativeVS}, customVertex{&customVS};
RE::BSGraphics::PixelShader fixtureNativePixel{&nativePS}, customPixel{&customPS};
bool nativeReady = true;
bool publishDuringSetup = false;
bool NativeSetup(RE::BSShader*, uint32_t) {
    globals::game::vertex = &fixtureNativeVertex;
    globals::game::pixel = &fixtureNativePixel;
    globals::d3d::contextValue.vertex = globals::cacheValue.vertex ? &customVS : &nativeVS;
    globals::d3d::contextValue.pixel = globals::cacheValue.pixel ? &customPS : &nativePS;
    if (publishDuringSetup) {
        globals::cacheValue.vertex = &customVertex;
        globals::cacheValue.pixel = &customPixel;
    }
    return nativeReady;
}
METHOD
int main() {
    RE::BSShader shader;
    // A partial asynchronous pair must restore both native stages.
    globals::cacheValue.vertex = &customVertex;
    assert(BSGrassShader_SetupTechnique::thunk(&shader, 0));
    assert(globals::d3d::contextValue.vertex == &nativeVS);
    assert(globals::d3d::contextValue.pixel == &nativePS);
    assert(globals::game::vertex == &fixtureNativeVertex);
    assert(globals::state->selectedCustomPixelShaderType == RE::BSShader::Type::None);
    // A ready pixel stage cannot restore native outputs into deferred targets.
    globals::cacheValue.vertex = nullptr;
    globals::cacheValue.pixel = &customPixel;
    globals::deferred->deferredPass = true;
    assert(!BSGrassShader_SetupTechnique::thunk(&shader, 0));
    assert(!globals::deferred->captureReady);
    assert(globals::d3d::contextValue.pixel == &customPS);
    // The next draw succeeds as soon as the matching vertex stage arrives.
    globals::cacheValue.vertex = &customVertex;
    assert(BSGrassShader_SetupTechnique::thunk(&shader, 0));
    assert(globals::game::vertex == &customVertex && globals::game::pixel == &customPixel);
    assert(globals::state->selectedCustomPixelShaderType == RE::BSShader::Type::Grass);
    globals::deferred->deferredPass = false;
    globals::cacheValue.vertex = nullptr;
    assert(BSGrassShader_SetupTechnique::thunk(&shader, 0));
    assert(globals::d3d::contextValue.pixel == &nativePS);
    assert(globals::state->selectedCustomPixelShaderType == RE::BSShader::Type::None);
    // Compilation can finish after the original stage-binding hooks run.
    globals::cacheValue.pixel = nullptr;
    publishDuringSetup = true;
    assert(BSGrassShader_SetupTechnique::thunk(&shader, 0));
    assert(globals::d3d::contextValue.vertex == &customVS);
    assert(globals::d3d::contextValue.pixel == &customPS);
    assert(globals::game::vertex == &customVertex && globals::game::pixel == &customPixel);
    assert(globals::game::flags.dirty);
    publishDuringSetup = false;
    nativeReady = false;
    assert(!BSGrassShader_SetupTechnique::thunk(&shader, 0));
    assert(globals::game::vertex == &fixtureNativeVertex && globals::game::pixel == &fixtureNativePixel);
    nativeReady = true;
    globals::state->deferredPixelShaderMissing = true;
    assert(!BSGrassShader_SetupTechnique::thunk(&shader, 0));
    globals::state->deferredPixelShaderMissing = false;
    globals::features::grassOptimizations.loaded = false;
    globals::features::truePBR.loaded = false;
    assert(BSGrassShader_SetupTechnique::thunk(&shader, 0));
    assert(globals::game::vertex == &fixtureNativeVertex && globals::game::pixel == &fixtureNativePixel);
    // Optimized grass needs reflected native setup even without PBR or Grass Lighting.
    constexpr struct { bool pbr, lighting, optimized, custom; } featureCases[] = {
        {false, false, false, false},
        {true,  false, false, false},
        {false, true,  false, false},
        {true,  true,  false, true},
        {false, false, true,  true},
        {true,  false, true,  true},
        {false, true,  true,  true},
        {true,  true,  true,  true},
    };
    for (const auto& feature : featureCases) {
        globals::features::truePBR.loaded = feature.pbr;
        globals::features::grassLighting.loaded = feature.lighting;
        globals::features::grassOptimizations.loaded = feature.optimized;
        globals::game::flags.dirty = false;
        assert(BSGrassShader_SetupTechnique::thunk(&shader, 0));
        assert(globals::game::vertex == (feature.custom ? &customVertex : &fixtureNativeVertex));
        assert(globals::game::pixel == (feature.custom ? &customPixel : &fixtureNativePixel));
        assert(globals::game::flags.dirty == feature.custom);
        if (feature.custom) {
            assert(globals::d3d::contextValue.vertex == &customVS);
            assert(globals::d3d::contextValue.pixel == &customPS);
        }
    }
    globals::features::truePBR.loaded = globals::features::grassLighting.loaded = false;
    globals::features::grassOptimizations.loaded = false;
    globals::features::adaptiveBrightness.loaded = true;
    assert(BSGrassShader_SetupTechnique::thunk(&shader, 0));
    assert(globals::game::vertex == &customVertex && globals::game::pixel == &customPixel);
    globals::features::adaptiveBrightness.loaded = false;
    // Optimization alone retains native fallback while a complete pair is unavailable.
    globals::features::truePBR.loaded = globals::features::grassLighting.loaded = false;
    globals::features::grassOptimizations.loaded = true;
    constexpr struct { bool vertex, pixel; } incompletePairs[] = {
        {true, false}, {false, false}, {false, true},
    };
    for (const auto& pair : incompletePairs) {
        globals::cacheValue.vertex = pair.vertex ? &customVertex : nullptr;
        globals::cacheValue.pixel = pair.pixel ? &customPixel : nullptr;
        assert(BSGrassShader_SetupTechnique::thunk(&shader, 0));
        assert(globals::game::vertex == &fixtureNativeVertex && globals::game::pixel == &fixtureNativePixel);
        assert(globals::d3d::contextValue.vertex == &nativeVS && globals::d3d::contextValue.pixel == &nativePS);
    }
    globals::deferred->deferredPass = true;
    globals::deferred->captureReady = true;
    assert(!BSGrassShader_SetupTechnique::thunk(&shader, 0));
    assert(!globals::deferred->captureReady);
    assert(globals::d3d::contextValue.pixel == &customPS);
    globals::cacheValue.vertex = &customVertex;
    assert(BSGrassShader_SetupTechnique::thunk(&shader, 0));
    assert(globals::game::vertex == &customVertex && globals::game::pixel == &customPixel);
    globals::deferred->deferredPass = false;
    constexpr struct { bool ready, cache, stage; } disabledCases[] = {
        {false, true, true}, {true, false, true}, {true, true, false},
    };
    for (const auto& disabled : disabledCases) {
        nativeReady = disabled.ready;
        globals::cacheValue.enabled = disabled.cache;
        globals::state->enabled = disabled.stage;
        assert(BSGrassShader_SetupTechnique::thunk(&shader, 0) == nativeReady);
        assert(globals::game::vertex == &fixtureNativeVertex && globals::game::pixel == &fixtureNativePixel);
    }
}
'''.replace("METHOD", method)
        self.compile_and_run(driver, compiler)

    def compile_and_run(self, driver, compiler):
        with tempfile.TemporaryDirectory(prefix="csx-pbr-grass-") as temporary:
            directory = Path(temporary)
            cpp = directory / "grass.cpp"
            exe = directory / "grass.exe"
            cpp.write_text(driver, encoding="utf-8")
            compiled = subprocess.run(
                [compiler, "/nologo", "/std:c++20", "/EHsc", "/O2", "/W4", "/WX",
                 str(cpp), f"/Fe:{exe}"], cwd=directory, capture_output=True, text=True, timeout=60)
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
