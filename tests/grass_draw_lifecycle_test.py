"""Exercise production grass setup, culling recovery and native wind restoration."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from skylighting_settings_test import block


ROOT = Path(__file__).resolve().parents[1]


def publication_generation_methods(header: str) -> str:
    signatures = (
        ("uint64_t LiveGeneration(", "uint64_t ShaderCache::Queue::LiveGeneration("),
        ("bool IsCurrentGeneration(RE::BSShader::Type", "bool ShaderCache::Queue::IsCurrentGeneration(RE::BSShader::Type"),
        ("bool IsTaskStale(std::optional<uint64_t> a_taskGeneration)", "bool ShaderCache::IsTaskStale(std::optional<uint64_t> a_taskGeneration)"),
        ("bool IsTaskStale(std::optional<uint64_t> a_taskGeneration,", "bool ShaderCache::IsTaskStale(std::optional<uint64_t> a_taskGeneration,"),
    )
    return "\n".join(block(header, signature).replace(signature, qualified, 1)
                     for signature, qualified in signatures)


def run_fixture(source: str, devbench: bool) -> subprocess.CompletedProcess:
    runtime = (ROOT / "src/Features/GrassOptimizations/GrassRuntime.h").read_text(encoding="utf-8")
    hooks = (ROOT / "src/Hooks.cpp").read_text(encoding="utf-8")
    methods = "namespace GrassRuntime {\n" + block(runtime, "inline void PrepareGeometryWithoutAdvancingWind(") + "\n}\n"
    methods += block(hooks, "struct BSGrassShader_SetupGeometry") + ";\n"
    methods += block(hooks, "struct BSGrassShader_RestoreGeometry") + ";\n"
    for signature in ("void GrassBucketRenderer::Impl::ClearDrawContext(",
                      "bool GrassBucketRenderer::Impl::HasActiveDrawContext("):
        if signature in source:
            methods += block(source, signature) + "\n"
    methods += "\n".join(block(source, signature) for signature in (
        "void GrassBucketRenderer::PrepareGeometry(", "void GrassBucketRenderer::DrawGroup(",
        "void GrassBucketRenderer::Impl::MakeNativeVisible(", "void GrassBucketRenderer::RemoveShape(",
        "void GrassBucketRenderer::Impl::EraseResident(",
        "void GrassBucketRenderer::Impl::UnassignQueue(",
        "const QueuedGroup* GrassBucketRenderer::Impl::QueuedFor(RE::",
        "const QueuedGroup* GrassBucketRenderer::Impl::QueuedFor(const Lifetime&",
        "bool GrassBucketRenderer::Impl::MatchesQueuedSources(",
        "void GrassBucketRenderer::Impl::PrepareCulling(", "bool GrassBucketRenderer::Impl::DrawBucket(",
        "bool GrassBucketRenderer::Impl::DrawMainPass(",
        "void GrassBucketRenderer::DrawRenderPass(",
        "void GrassBucketRenderer::FinishGeometry(",
        "bool GrassBucketRenderer::TryPrepareRetainedGeometry(",
        "void GrassBucketRenderer::Impl::EnsureNativeGeometry(",
        "void GrassBucketRenderer::EndFrame(",
        "void GrassBucketRenderer::Impl::CopyGeometryConstants(", "void GrassBucketRenderer::Impl::RestoreCurrentGeometry(",
        "bool GrassBucketRenderer::Impl::HasBatchDrawState("))
    driver = r'''
#include "grass_draw_lifecycle_fixture.h"
#include <chrono>
#include <future>
#include <thread>
PRODUCTION_METHODS
void Fixture::NativeSetup(RE::BSShader*, RE::BSRenderPass* pass, uint32_t flags) {
    auto& f = *active;
    if (!f.inOriginalSetup && f.duringNativeSetup) f.duringNativeSetup(pass);
    if (f.inOriginalSetup && f.replacePropertyOnSetup) {
        pass->shaderProperty = f.replacementProperty.get();
        f.shape.geometry.shaderProperty = f.replacementProperty;
    }
    auto& data = GrassRuntime::GetPropertyData(static_cast<RE::BSGrassShaderProperty*>(pass->shaderProperty), globals::game::isVR);
    const float previous = flags & 0x10 ? 10.f : std::bit_cast<float>(data.windTimer);
    if (!(flags & 0x10)) data.windTimer = std::bit_cast<uint32_t>(10.f);
    const auto wind = GrassPolicy::WindVectorOffset(globals::game::isVR);
    f.constants[wind + 3] = 10.f;
    f.constants[wind + 7] = previous;
    ++f.nativeSetupCalls;
    const bool available = f.inOriginalSetup ? f.initialSnapshotAvailable : f.recoveredSnapshotAvailable;
    f.vertex.constantBuffers[2].data = available ? f.constants.data() : nullptr;
}
void Fixture::Setup(uint32_t flags, RE::BSRenderPass* native) {
    globals::state->currentShader = &shader;
    BSGrassShader_SetupGeometry::func.target = NativeSetup;
    inOriginalSetup = true;
    BSGrassShader_SetupGeometry::thunk(&shader, native ? native : &pass, flags);
    inOriginalSetup = false;
}
void Fixture::Restore(RE::BSRenderPass* native) {
    BSGrassShader_RestoreGeometry::func.target = nullptr;
    BSGrassShader_RestoreGeometry::thunk(&shader, native ? native : &pass, 0);
}
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void CheckConstantBufferBindings() {
    FakeContext context;
    ID3D11Buffer bones, currentBones;
    std::array<ID3D11Buffer*, 3> buffers{&bones, nullptr, &currentBones};
    const std::array<UINT, 3> first{16, 0, 32}, count{240, 4096, 16};
    context.VSSetConstantBuffers1(8, 3, buffers.data(), first.data(), count.data());
    std::array<ID3D11Buffer*, 3> actual{};
    std::array<UINT, 3> actualFirst{}, actualCount{};
    context.VSGetConstantBuffers1(8, 3, actual.data(), actualFirst.data(), actualCount.data());
    Require(actual == buffers && actualFirst == first && actualCount == count,
        "Vertex constant-buffer bindings must retain resources, null slots and subranges");
    context.VSSetConstantBuffers(9, 1, buffers.data());
    Require(context.vertexConstants[9] == FakeContext::ConstantBinding{&bones, 0, 4096} &&
            context.vertexConstants[8] == FakeContext::ConstantBinding{&bones, 16, 240} &&
            context.vertexConstants[10] == FakeContext::ConstantBinding{&currentBones, 32, 16},
        "Full-buffer binding must replace the slot window without changing adjacent slots");
    context.VSSetConstantBuffers1(9, 1, &buffers[1], first.data(), count.data());
    Require(context.vertexConstants[9] == FakeContext::ConstantBinding{},
        "Unbinding must discard the requested window, matching D3D11 WARP");
    context.VSSetConstantBuffers(9, 1, nullptr);
    Require(context.vertexConstants[9] == FakeContext::ConstantBinding{},
        "A null buffer array must unbind the requested slots");
}
enum class ParameterRoute : uint32_t {
    Batched, ShaderUnavailable, Disabled, Unadmitted, ExpandedFallback,
    PreparationFailure, AllCulled, SetupFailure, PassFailure, EmptyGroups, FinishFailure
};
void CheckGrassParameterRestoration() {
    using Route = ParameterRoute;
    for (const auto route : {Route::Batched, Route::ShaderUnavailable, Route::Disabled, Route::Unadmitted,
            Route::ExpandedFallback, Route::PreparationFailure, Route::AllCulled, Route::SetupFailure,
            Route::PassFailure, Route::EmptyGroups, Route::FinishFailure})
    for (bool offsetting : {false, true}) for (unsigned binding = 0; binding < (offsetting ? 3u : 2u); ++binding) {
        Fixture f;
        ID3D11Buffer bones, currentBones;
        f.context.constantBufferOffsetting = offsetting;
        ID3D11Buffer* previous = binding == 0 ? nullptr : &bones;
        const UINT first = 16, count = 240;
        if (binding == 2) f.context.VSSetConstantBuffers1(9, 1, &previous, &first, &count);
        else f.context.VSSetConstantBuffers(9, 1, &previous);
        auto* current = &currentBones;
        f.context.VSSetConstantBuffers(10, 1, &current);
        const auto before = f.context.vertexConstants;
        const auto reads = f.context.vertexConstantReads[9], writes = f.context.vertexConstantWrites[9];
        f.renderer.impl->ready = route != Route::ShaderUnavailable;
        if (route == Route::Disabled) f.renderer.impl->frameSettings.Enabled = false;
        if (route == Route::Unadmitted) f.renderer.impl->admitted.clear();
        if (route == Route::ExpandedFallback) f.renderer.impl->nativeFallbackDepth = 1;
        if (route == Route::PreparationFailure) f.renderer.impl->throwOnPrepare = true;
        if (route == Route::AllCulled) f.renderer.impl->allCulled = true;
        if (route == Route::FinishFailure) f.renderer.impl->throwOnDepth = true;
        bool threw = false;
        try {
            f.renderer.DrawRenderPass(&f.pass, 0, false, static_cast<uint32_t>(route),
                [](RE::BSRenderPass*, uint32_t, bool, uint32_t flags) {
                    const auto scenario = static_cast<Route>(flags);
                    auto& active = *Fixture::active;
                    ++active.nativeRenderPassCalls;
                    if (scenario == Route::SetupFailure) REL::Relocation<void (*)(uint32_t)>::throwNext = true;
                    active.Setup();
                    Require(active.context.vertexConstants[9].buffer == &active.buffer,
                        "Native grass setup must bind its own zeroed parameters");
                    if (scenario == Route::PassFailure) throw InjectedDrawFailure("Injected pass failure after setup");
                    if (scenario != Route::EmptyGroups && scenario != Route::FinishFailure) active.Draw();
                    active.Restore();
                });
        } catch (const InjectedDrawFailure&) {
            if (route != Route::PassFailure && route != Route::FinishFailure) throw;
            threw = true;
        }
        const bool nativeDraw = route == Route::ShaderUnavailable || route == Route::Disabled ||
            route == Route::Unadmitted || route == Route::ExpandedFallback ||
            route == Route::PreparationFailure || route == Route::SetupFailure;
        Require(f.nativeRenderPassCalls == 1 && GrassBucketRenderer::nativeCalls == (nativeDraw ? 1u : 0u) &&
                f.renderer.impl->submissions == (route == Route::Batched ? 1u : 0u),
            "The binding regression must exercise the requested native, batched or empty route");
        Require(threw == (route == Route::PassFailure || route == Route::FinishFailure),
            "Expected render-pass failure was not exercised");
        Require(f.context.vertexConstants == before,
            "Grass render pass leaked vertex constants into the following skinned draw");
        Require(f.context.vertexConstantReads[9] == reads + 1 && f.context.vertexConstantWrites[9] == writes + 2,
            "Grass must save b9 once per pass and restore it after native setup");
        RE::BSShader skinnedShader;
        skinnedShader.shaderType = RE::BSShader::Type::Lighting;
        auto skinnedPass = f.pass;
        skinnedPass.shader = &skinnedShader;
        globals::state->currentShader = &skinnedShader;
        f.renderer.DrawRenderPass(&skinnedPass, 0, false, 0,
            [](RE::BSRenderPass*, uint32_t, bool, uint32_t) {
                auto& active = *Fixture::active;
                active.Draw(false);
                auto* nextBones = &active.buffer;
                active.context.VSSetConstantBuffers(9, 1, &nextBones);
            });
        auto afterSkinned = before;
        afterSkinned[9] = {&f.buffer, 0, 4096};
        Require(f.context.vertexConstants == afterSkinned && f.context.vertexConstantReads[9] == reads + 1 &&
                f.context.vertexConstantWrites[9] == writes + 3,
            "A non-grass pass must retain its own binding changes without extra b9 queries or writes");
    }
}
void CheckParameterPassthrough() {
    for (unsigned unavailable = 0; unavailable < 6; ++unavailable) {
        Fixture f;
        auto* pass = &f.pass;
        if (unavailable == 0) pass = nullptr;
        if (unavailable == 1) pass->geometry = nullptr;
        if (unavailable == 2) pass->shader = nullptr;
        if (unavailable == 3) f.shader.shaderType = RE::BSShader::Type::Lighting;
        if (unavailable == 4) f.renderer.impl->context = nullptr;
        if (unavailable == 5) f.renderer.impl->disabled = nullptr;
        f.renderer.DrawRenderPass(pass, 0, false, 0,
            [](RE::BSRenderPass*, uint32_t, bool, uint32_t) {
                auto& active = *Fixture::active;
                ++active.nativeRenderPassCalls;
                auto* buffer = &active.buffer;
                active.context.VSSetConstantBuffers(9, 1, &buffer);
            });
        Require(f.nativeRenderPassCalls == 1 && f.context.vertexConstantReads[9] == 0 &&
                f.context.vertexConstantWrites[9] == 1 && f.context.vertexConstants[9].buffer == &f.buffer,
            "Unavailable grass passes/resources must not query or restore native buffer changes");
    }
}
void CheckNativeGroupOwnership(Fixture& fixture, bool guarded) {
    const auto [writerAcquired, captureAcquired] = std::async(std::launch::async, [&] {
        auto* word = reinterpret_cast<volatile LONG*>(&GrassRuntime::groupWord);
        const bool writer = InterlockedCompareExchange(word, 1, 0) == 0;
        if (writer) InterlockedExchange(word, 0);
        const bool capture = fixture.renderer.impl->captureMutex.try_lock();
        if (capture) fixture.renderer.impl->captureMutex.unlock();
        return std::pair{writer, capture};
    }).get();
    Require(writerAcquired == !guarded,
        "Native group ownership must cover queued draws and release afterward");
    Require(captureAcquired, "Native drawing must not retain the capture mutex");
}
void CheckQueuedStreamingFallback() {
    for (unsigned failAtDraw : {0u, 1u, 2u}) for (unsigned mutation = 0; mutation < 4; ++mutation) {
        Fixture f;
        ID3D11Buffer bones;
        auto* previous = &bones;
        const UINT first = 16, count = 240;
        f.context.VSSetConstantBuffers1(9, 1, &previous, &first, &count);
        const auto before = f.context.vertexConstants;
        auto otherShape = f.shape;
        auto otherSource = f.renderer.impl->buckets.front().sources.front();
        otherSource.identity = &otherShape;
        otherSource.lifetime = std::make_shared<Lifetime>();
        auto queue = otherSource.queue;
        queue->members.push_back(&otherShape);
        queue->instances += 4;
        ++queue->slices;
        f.renderer.impl->buckets.front().sources.push_back(otherSource);
        f.renderer.impl->buckets.front().instances += 4;
        f.renderer.impl->residents.emplace(&otherShape, otherSource);
        f.QueueSources();
        const auto retire = [&] {
            f.renderer.impl->EraseResident(&otherShape);
            ++otherSource.lifetime->generation;
        };
        if (mutation == 1) retire();
        if (mutation == 2) {
            retire();
            f.renderer.impl->EraseResident(&f.shape);
        }
        std::vector<RE::BSMultiStreamInstanceTriShape*> drawn;
        static std::function<void(RE::BSRenderPass*)> visit;
        visit = [&](RE::BSRenderPass* pass) {
            drawn.push_back(pass->geometry);
            CheckNativeGroupOwnership(f, true);
            if (mutation == 3 && pass->geometry == &f.shape) retire();
            f.Setup(0, pass);
            CheckNativeGroupOwnership(f, true);
            Require(f.context.vertexConstants[9].buffer == &f.buffer,
                "Each expanded native member must receive grass parameters");
            if (failAtDraw && drawn.size() == failAtDraw)
                throw InjectedDrawFailure("Injected queued-draw failure");
            f.Draw(pass->geometry == &f.shape);
            CheckNativeGroupOwnership(f, true);
            f.Restore(pass);
            CheckNativeGroupOwnership(f, true);
        };
        for (unsigned pass = 0; pass < 2; ++pass) {
            drawn.clear();
            bool threw = false;
            try {
                f.renderer.DrawRenderPass(&f.pass, 0, false, 0,
                    [](RE::BSRenderPass* native, uint32_t, bool, uint32_t) { visit(native); });
            } catch (const InjectedDrawFailure&) { threw = true; }
            auto expected = std::vector{&f.shape};
            if (failAtDraw != 1) expected.push_back(&otherShape);
            Require(drawn == expected,
                "Streaming invalidation lost or duplicated a suppressed native draw");
            Require(threw == (failAtDraw != 0) && f.renderer.impl->nativeFallbackDepth == 0 &&
                    f.context.vertexConstants == before,
                "Expanded fallback must restore the incoming binding and nesting depth, including exceptions");
            CheckNativeGroupOwnership(f, false);
            ++f.pass.passEnum;
        }
        Require(f.renderer.impl->submissions == 0, "Native fallback unexpectedly submitted a batch");
        const auto pinned = f.renderer.impl->queuedGroups.at(otherSource.lifetime->queuedIndex);
        Require(pinned && pinned->members.size() == 2, "Queued sources were not retained for paired passes");
        f.renderer.EndFrame();
        Require(f.renderer.impl->queuedGroups.empty(), "Frame-end retained stale native draw owners");
    }
    Fixture unqueued;
    unqueued.renderer.impl->queuedGroups.clear();
    unqueued.renderer.DrawRenderPass(&unqueued.pass, 0, false, 0,
        [](RE::BSRenderPass*, uint32_t, bool, uint32_t) {
            CheckNativeGroupOwnership(*Fixture::active, false);
        });
}
void CheckRetainedSetup() {
    for (unsigned incompatible = 0; incompatible < 10; ++incompatible) {
        Fixture f;
        auto& state = *f.renderer.impl;
        auto& bucket = state.buckets.front();
        auto& source = bucket.sources.front();
        source.texture = std::make_shared<RE::NiSourceTexture>();
        source.texture->rendererTexture = &f.buffer;
        state.ready = true;
        f.Setup();
        Require(f.nativeSetupCalls == 1 && !state.deferredGeometry.pass,
            "An unowned batch bypassed its first native setup");
        f.Draw(); f.Restore();
        Require(bucket.outcomes.MainOutcome() == Outcome::Batched, "Initial native setup did not establish ownership");
        const auto calls = f.nativeSetupCalls;
        ++f.pass.passEnum;
        if (incompatible == 1) ++source.lifetime->generation;
        if (incompatible == 2) source.groupsCurrent = false;
        if (incompatible == 3) f.pass.shaderProperty = f.replacementProperty.get();
        if (incompatible == 4) state.depthAllowed = false;
        if (incompatible == 5) state.shaderAllowed = false;
        if (incompatible == 6) bucket.plan.Retire();
        if (incompatible == 7) ++globals::state->frameCount;
        if (incompatible == 8) state.nativeFallbackDepth = 1;
        state.geometryCPU.fill(77);
        f.Setup(incompatible == 9 ? 0x10 : 0);
        if (incompatible) {
            Require(f.nativeSetupCalls == calls + 1 && !state.deferredGeometry.pass,
                "An incompatible pass bypassed native setup");
            continue;
        }
        Require(state.deferredGeometry.pass && f.nativeSetupCalls == calls &&
                state.geometryCPU.front() == 77 && globals::game::shadowState->texture == &f.buffer,
            "Retained setup repeated native work, copied constants, or lost its texture");
        f.Draw(); f.Draw();
        Require(state.submissions == 2 && GrassBucketRenderer::nativeCalls == 0,
            "Paired retained pass was omitted or duplicated");
        f.Restore();
        Require(!state.deferredGeometry.pass, "Finished geometry retained a deferred native pass");
    }
    for (unsigned invalidate = 0; invalidate < 3; ++invalidate) {
        Fixture f;
        auto& state = *f.renderer.impl;
        auto& source = state.buckets.front().sources.front();
        source.texture = std::make_shared<RE::NiSourceTexture>();
        source.texture->rendererTexture = &f.buffer;
        state.ready = true;
        f.Setup(); f.Draw(); f.Restore(); ++f.pass.passEnum;
        const auto calls = f.nativeSetupCalls;
        f.Setup();
        Require(state.deferredGeometry.pass, "Late-fallback test did not enter retained setup");
        RE::BSShader other{RE::BSShader::Type::Lighting};
        if (invalidate == 0) globals::state->currentShader = &other;
        if (invalidate == 1) state.depthAllowed = false;
        if (invalidate == 2) { state.ClearDrawContext(); state.buckets.front().plan.Retire(); state.buckets.front().outcomes.Clear(); }
        f.Draw();
        Require(f.nativeSetupCalls == calls + (invalidate == 0 ? 0u : 1u) &&
                bool(state.deferredGeometry.pass) == (invalidate == 0) && GrassBucketRenderer::nativeCalls == 1,
            "Late fallback lost native setup or applied grass constants to a foreign shader");
        f.Restore();
    }
    {
        Fixture f;
        auto& state = *f.renderer.impl;
        auto& source = state.buckets.front().sources.front();
        source.texture = std::make_shared<RE::NiSourceTexture>();
        source.texture->rendererTexture = &f.buffer;
        state.ready = true;
        f.Setup(); f.Draw(); f.Restore(); ++f.pass.passEnum;
        f.Setup();
        Require(state.deferredGeometry.pass != nullptr, "Empty-loop fixture did not bypass setup");
        f.Restore();
        Require(!state.deferredGeometry.pass && state.submissions == 2,
            "An empty native loop lost retained paired-pass coverage");
    }
}
void CheckNestedDeferredSetup() {
    Fixture f;
    auto& state = *f.renderer.impl;
    auto& source = state.buckets.front().sources.front();
    source.texture = std::make_shared<RE::NiSourceTexture>();
    source.texture->rendererTexture = &f.buffer;
    state.ready = true;
    f.Setup(); f.Draw(); f.Restore(); ++f.pass.passEnum;
    f.Setup();
    const auto calls = f.nativeSetupCalls;
    Require(state.deferredGeometry.pass == &f.pass, "Outer pass did not defer native setup");
    f.renderer.DrawRenderPass(nullptr, 0, false, 0,
        [](RE::BSRenderPass*, uint32_t, bool, uint32_t) {
            auto& current = *Fixture::active;
            current.Setup(0x10);
            current.Restore();
        });
    Require(state.deferredGeometry.pass == &f.pass && state.deferredGeometry.flags == 0,
        "Nested geometry replaced the outer deferred native setup");
    f.Draw();
    Require(f.nativeSetupCalls == calls + 2 && GrassBucketRenderer::nativeCalls == 1,
        "Resuming an invalidated outer context failed to recover its native setup");
    f.Restore();
}
void CheckQueueBorrowRetirement() {
    Fixture f;
    auto& state = *f.renderer.impl;
    const auto lifetime = state.buckets.front().sources.front().lifetime;
    std::shared_ptr<const QueuedGroup> retained;
    {
        std::shared_lock lock(state.captureMutex);
        const auto owners = state.queuedGroups.front().use_count();
        const auto* borrowed = state.QueuedFor(*lifetime, 1);
        Require(borrowed && state.queuedGroups.front().use_count() == owners,
            "A membership-only query changed strong ownership");
        retained = state.queuedGroups[lifetime->queuedIndex];
    }
    f.renderer.EndFrame();
    {
        std::shared_lock lock(state.captureMutex);
        Require(!state.QueuedFor(*lifetime, 1) && retained->members.size() == 1,
            "Frame retirement invalidated a retained draw or kept a stale borrowed handle");
    }
    state.queuedEpoch = UINT64_MAX;
    f.QueueSources();
    f.renderer.EndFrame();
    Require(state.queuedEpoch == 1 && lifetime->queuedEpoch == 0, "Epoch wrap resurrected a stale handle");
    f.QueueSources();
    lifetime->queuedIndex = state.queuedGroups.size();
    Require(!state.QueuedFor(*lifetime, 1), "Out-of-range queue index was accepted");
}
void CheckTextureCacheFrameBoundary() {
    Fixture f;
    f.renderer.impl->frame = 3;
    for (const uint32_t frame : {27u, 28u}) {
        globals::state->frameCount = frame;
        f.renderer.EndFrame();
        Require(f.renderer.impl->textureCache.frameCalls == frame - 26 &&
                f.renderer.impl->textureCache.lastFrame == frame,
            "Frame end must retire texture-cache owners using the current engine frame, even without draws");
    }
    globals::features::grassOptimizations.loaded = false;
    globals::features::grassOptimizations.enabled = false;
    f.renderer.EndFrame();
    Require(f.renderer.impl->textureCache.frameCalls == 3,
        "Disabled grass must still retire texture-cache owners");
}
void CheckNestedParameterRestoration() {
    for (bool unwind : {false, true}) {
        Fixture f;
        ID3D11Buffer bones;
        auto* previous = &bones;
        const UINT first = 16, count = 240;
        f.context.VSSetConstantBuffers1(9, 1, &previous, &first, &count);
        const auto before = f.context.vertexConstants;
        bool threw = false;
        try {
            f.renderer.DrawRenderPass(&f.pass, 0, false, unwind ? 1u : 0u,
                [](RE::BSRenderPass* pass, uint32_t, bool, uint32_t flags) {
                    auto& active = *Fixture::active;
                    active.Setup();
                    const auto outer = active.context.vertexConstants;
                    active.renderer.DrawRenderPass(pass, 0, false, flags,
                        [](RE::BSRenderPass*, uint32_t, bool, uint32_t fail) {
                            auto& nested = *Fixture::active;
                            nested.Setup();
                            nested.Draw();
                            if (fail) throw InjectedDrawFailure("Injected nested-pass failure");
                            nested.Restore();
                        });
                    Require(active.context.vertexConstants == outer,
                        "An inner grass pass must restore its outer pass's parameters");
                    active.Draw();
                    active.Restore();
                });
        } catch (const InjectedDrawFailure&) { threw = true; }
        Require(threw == unwind && f.context.vertexConstants == before,
            "Nested grass passes must restore previous bones, including exception unwinding");
    }
}
void CheckRenderFamilyIsolation() {
    {
        Fixture f;
        auto otherShape = f.shape;
        auto& bucket = f.renderer.impl->buckets.front();
        auto otherSource = bucket.sources.front();
        otherSource.identity = &otherShape;
        otherSource.lifetime = std::make_shared<Lifetime>();
        bucket.sources.front().queue->members.push_back(&otherShape);
        bucket.sources.push_back(otherSource);
        bucket.instances += otherSource.queue->instances;
        otherSource.queue->instances = bucket.instances;
        ++otherSource.queue->slices;
        f.renderer.impl->residents.emplace(&otherShape, otherSource);
        f.renderer.impl->admitted.emplace(&otherShape, Admission{0, 1});
        f.QueueSources();
        f.renderer.impl->ready = true;
        const auto draw = [](RE::BSRenderPass* pass, uint32_t, bool, uint32_t) {
            auto& current = *Fixture::active;
            ++current.nativeRenderPassCalls;
            if (pass->geometry != &current.shape) {
                current.Draw(false);
                return;
            }
            current.Setup();
            current.Draw();
            current.Restore();
        };
        f.renderer.DrawRenderPass(&f.pass, 0, false, 0, draw);
        Require(f.nativeRenderPassCalls == 1 && f.renderer.impl->submissions == 1 &&
                GrassBucketRenderer::nativeCalls == 0,
            "Restoring committed grass must preserve the wrapper result and prevent duplicate native queue expansion");
        ++f.pass.passEnum;
        f.renderer.DrawRenderPass(&f.pass, 0, false, 0, draw);
        Require(f.nativeRenderPassCalls == 2 && f.renderer.impl->submissions == 2 &&
                GrassBucketRenderer::nativeCalls == 0,
            "Paired grass coverage must also suppress native expansion of the second queue member");
    }
    for (bool changedDescriptors : {false, true}) for (unsigned boundary = 0; boundary < 6; ++boundary) {
        Fixture f;
        f.renderer.impl->ready = true;
        if (boundary == 1 || boundary == 2) {
            bool threw = false;
            try {
                f.renderer.DrawRenderPass(&f.pass, 0, false, 0,
                    [](RE::BSRenderPass*, uint32_t, bool, uint32_t flags) {
                        auto& current = *Fixture::active;
                        current.Setup();
                        current.Draw();
                        if (flags) throw std::runtime_error("Injected render-pass failure");
                        current.Restore();
                    });
            } catch (const std::runtime_error&) { threw = true; }
            Require(!threw, "Completed grass render-pass setup unexpectedly failed");
            if (boundary == 2) {
                f.pass.passEnum = 2;
                try {
                    f.renderer.DrawRenderPass(&f.pass, 0, false, 1,
                        [](RE::BSRenderPass*, uint32_t, bool, uint32_t) {
                            auto& current = *Fixture::active;
                            current.Setup();
                            current.Draw();
                            throw std::runtime_error("Injected render-pass failure");
                        });
                } catch (const std::runtime_error&) { threw = true; }
                Require(threw, "The exceptional wrapper route must reach its native draw");
            }
        } else {
            f.Setup();
            f.Draw();
            if (boundary == 0) f.Restore();
            if (boundary == 3) {
                f.renderer.EndFrame();
                ++globals::state->frameCount;
                ++globals::state->frameCountAtomic;
            }
        }
        const auto submissions = f.renderer.impl->submissions;
        const auto culls = f.renderer.impl->cullingAttempts;
        Require(submissions == (boundary == 2 ? 2u : 1u) && GrassBucketRenderer::nativeCalls == 0,
            "The valid grass route must own coverage before testing unrelated draws");
        RE::BSShader treeShader;
        treeShader.shaderType = RE::BSShader::Type::DistantTree;
        RE::BSMultiStreamInstanceTriShape treeShape;
        RE::BSRenderPass treePass{&treeShape};
        treePass.shader = &treeShader;
        treePass.shaderProperty = f.property.get();
        if (changedDescriptors) {
            globals::state->modifiedVertexDescriptor = 0x10000;
            globals::state->modifiedPixelDescriptor = 0x10000;
        }
        if (boundary == 4) globals::state->currentShader = &treeShader;
        if (boundary == 5) {
            f.renderer.DrawRenderPass(&treePass, 0x10000, true, 0,
                [](RE::BSRenderPass*, uint32_t, bool, uint32_t) { Fixture::active->Draw(false); });
        } else f.Draw(false);
        Require(GrassBucketRenderer::nativeCalls == 1 && f.renderer.impl->submissions == submissions &&
                f.renderer.impl->cullingAttempts == culls,
            "A shared draw after restore, wrapper completion, exception, frame end or shader change must stay native");
        globals::state->currentShader = &treeShader;
        f.renderer.DrawRenderPass(&treePass, 0x10000, true, 0,
            [](RE::BSRenderPass*, uint32_t, bool, uint32_t) { Fixture::active->Draw(false); });
        Require(GrassBucketRenderer::nativeCalls == 2 && f.renderer.impl->submissions == submissions,
            "Distant-tree passes must preserve native draws with unchanged and changed descriptors");
        if (boundary == 3) continue;
        globals::state->modifiedVertexDescriptor = 2;
        globals::state->modifiedPixelDescriptor = 3;
        ++f.pass.passEnum;
        f.renderer.impl->buckets.front().sources.front().groupsCurrent = false;
        f.Setup();
        f.Draw(false);
        Require(f.renderer.impl->submissions == submissions + 1 && GrassBucketRenderer::nativeCalls == 2 &&
                f.renderer.impl->cullingAttempts == culls,
            "Fresh grass setup must retain paired coverage after unrelated draws without repeating culling");
        f.Restore();
    }
    for (unsigned foreignShader = 0; foreignShader < 4; ++foreignShader) {
        Fixture f;
        f.renderer.impl->ready = true;
        f.Setup();
        f.Draw();
        RE::BSShader otherShader;
        if (foreignShader == 1) otherShader.shaderType = RE::BSShader::Type::DistantTree;
        if (foreignShader == 2) f.shader.shaderType = RE::BSShader::Type::DistantTree;
        globals::state->currentShader = foreignShader == 0 ? nullptr :
            (foreignShader == 2 ? &f.shader : &otherShader);
        f.Draw(false);
        Require(GrassBucketRenderer::nativeCalls == 1 && f.renderer.impl->submissions == 1,
            "An inactive, foreign or non-grass shader must not consume retained grass coverage");
    }
    {
        Fixture f;
        f.renderer.impl->ready = true;
        f.Setup();
        f.Draw();
        ++f.pass.passEnum;
        f.Setup();
        RE::BSShader treeShader;
        treeShader.shaderType = RE::BSShader::Type::DistantTree;
        globals::state->currentShader = &treeShader;
        f.Draw(false);
        f.Restore();
        f.Draw(false);
        Require(GrassBucketRenderer::nativeCalls == 2 && f.renderer.impl->submissions == 1,
            "Finishing a pending grass pass under a foreign shader must not replay retained coverage");
    }
    {
        Fixture f;
        f.renderer.impl->ready = true;
        f.Setup();
        f.Draw();
        RE::BSMultiStreamInstanceTriShape otherShape;
        f.pass.geometry = &otherShape;
        f.Draw(false);
        f.Restore();
        f.pass.geometry = &f.shape;
        f.Draw();
        Require(GrassBucketRenderer::nativeCalls == 2 && f.renderer.impl->submissions == 1,
            "A pass whose geometry changed must stay native and retire its prior admission");
    }
    {
        Fixture f;
        f.renderer.impl->ready = true;
        f.Setup();
        f.Draw();
        ++f.pass.passEnum;
        REL::Relocation<void (*)(uint32_t)>::throwNext = true;
        f.Setup();
        f.Draw();
        Require(f.renderer.impl->failed && GrassBucketRenderer::nativeCalls == 1 && f.renderer.impl->submissions == 1,
            "A failure after admitting a fresh pass must discard its draw context before native fallback");
    }
    {
        Fixture f;
        f.renderer.impl->ready = true;
        f.Setup();
        auto otherPass = f.pass;
        f.renderer.FinishGeometry(&otherPass);
        f.Draw();
        BSGrassShader_RestoreGeometry::func.target = [](RE::BSShader*, RE::BSRenderPass*, uint32_t) {
            throw std::runtime_error("Injected native restore failure");
        };
        bool threw = false;
        try { BSGrassShader_RestoreGeometry::thunk(&f.shader, &f.pass, 0); }
        catch (const std::runtime_error&) { threw = true; }
        Require(threw && f.renderer.impl->submissions == 1,
            "A different pass must not retire the active grass geometry");
        f.Draw(false);
        Require(GrassBucketRenderer::nativeCalls == 1 && f.renderer.impl->submissions == 1,
            "A native restoration exception must leave subsequent shared draws native");
    }
    {
        Fixture f;
        f.renderer.impl->ready = true;
        f.Setup();
        f.renderer.impl->throwOnDepth = true;
        bool threw = false;
        try { f.Restore(); } catch (const std::runtime_error&) { threw = true; }
        Require(threw, "Injected geometry-finish failure must reach restoration");
        f.renderer.impl->throwOnDepth = false;
        f.Draw();
        Require(GrassBucketRenderer::nativeCalls == 1 && f.renderer.impl->submissions == 0,
            "Exceptional geometry finish must retire the active pass before another shared draw");
    }
}
void CheckPreparedStateFlush() {
    Fixture f;
    f.renderer.impl->ready = true;
    f.Setup();
    const auto beforePreparation = REL::Relocation<void (*)(uint32_t)>::calls;
    f.Draw();
    Require(f.renderer.impl->cullingPrepared && f.renderer.impl->submissions == 1 &&
            REL::Relocation<void (*)(uint32_t)>::calls >= beforePreparation + 2,
        "Initial culling must retain the state flush after preparation");
    ++f.pass.passEnum;
    f.Setup();
    const auto beforeDraw = REL::Relocation<void (*)(uint32_t)>::calls;
    f.Draw();
    Require(f.renderer.impl->submissions == 2 &&
            REL::Relocation<void (*)(uint32_t)>::calls == beforeDraw + 1,
        "A prepared paired pass must flush feature state exactly once");
}
int main() {
    try {
        CheckConstantBufferBindings();
        for (bool vr : {false, true}) {
            globals::game::isVR = vr;
            CheckParameterPassthrough();
            CheckGrassParameterRestoration();
            CheckNestedParameterRestoration();
            CheckRenderFamilyIsolation();
            CheckQueuedStreamingFallback();
            CheckTextureCacheFrameBoundary();
            CheckPreparedStateFlush();
            CheckRetainedSetup();
            CheckQueueBorrowRetirement();
            CheckNestedDeferredSetup();
            for (bool loaded : {false, true}) for (bool enabled : {false, true}) {
                Fixture f;
                globals::features::grassOptimizations.loaded = loaded;
                globals::features::grassOptimizations.enabled = enabled;
                f.Setup();
                const auto expected = loaded && enabled ? 1u : 0u;
                Require(globals::game::shadowState->addressUpdates == expected &&
                        globals::game::shadowState->filterUpdates == expected,
                    "Sampler overrides must follow both the loaded and enabled grass gates");
            }
            {
                Fixture f;
                f.Setup();
                f.renderer.impl->ready = true;
                f.Draw();
                Require(f.renderer.impl->submissions == 1 && GrassBucketRenderer::nativeCalls == 0,
                    "Late graphics readiness must batch at the actual draw; setup must not cache native fallback");
                Require(f.nativeSetupCalls == 1,
                    "An already captured current pass must not repeat native setup or restoration");
                f.Draw();
                Require(f.renderer.impl->submissions == 1 && GrassBucketRenderer::nativeCalls == 0,
                    "A completed batch must suppress repeated native groups without resubmission");
            }
            {
                Fixture f;
                f.renderer.impl->ready = true;
                f.Setup();
                f.Draw(false);
                Require(f.renderer.impl->submissions == 0 && GrassBucketRenderer::nativeCalls == 1,
                    "A mismatching native draw must never submit an early batch");
                f.Draw();
                Require(f.renderer.impl->submissions == 0 && GrassBucketRenderer::nativeCalls == 2,
                    "Native rendering already submitted must prevent later whole-bucket duplication");
            }
            for (unsigned invalid = 0; invalid < 7; ++invalid) {
                Fixture f;
                f.renderer.impl->ready = true;
                f.initialSnapshotAvailable = false;
                f.Setup();
                auto& source = f.renderer.impl->buckets.front().sources.front();
                if (invalid == 0) source.lifetime->alive = false;
                if (invalid == 1) ++source.lifetime->generation;
                if (invalid == 2) source.groupsCurrent = false;
                if (invalid == 3) source.lifetime->queuedEpoch = 0;
                if (invalid == 4) source.queue->representative = nullptr;
                if (invalid == 5) source.queue.reset();
                if (invalid == 6) ++source.queue->queuedFrame;
                source.forbidNativeGeometry = invalid < 2;
                f.renderer.impl->PrepareCulling(&f.pass, &f.shader, 0, Fixture::NativeSetup);
                Require(f.nativeSetupCalls == 1 && f.renderer.impl->cullingAttempts == 0,
                    "Invalidated representatives must be rejected before native visibility or geometry preparation");
            }
            for (bool failNativeSetup : {false, true}) {
                Fixture f;
                auto otherShape = f.shape;
                auto& state = *f.renderer.impl;
                auto& source = state.buckets.front().sources.front();
                source.identity = &otherShape;
                source.queue->members = {&otherShape};
                source.queue->representative = &otherShape;
                state.residents.emplace(&otherShape, source);
                state.identities.emplace(&otherShape, std::make_pair(source.lifetime, std::string{}));
                f.QueueSources();
                state.ready = true;
                f.Setup();
                std::promise<bool> attempted;
                auto attemptedResult = attempted.get_future();
                std::promise<void> removed;
                auto removedResult = removed.get_future();
                std::jthread remover;
                bool started = false;
                f.duringNativeSetup = [&](RE::BSRenderPass* pass) {
                    if (pass->geometry != &otherShape || started) return;
                    started = true;
                    remover = std::jthread([&] {
                        const bool unprotected = state.captureMutex.try_lock();
                        if (unprotected) state.captureMutex.unlock();
                        attempted.set_value(!unprotected);
                        f.renderer.RemoveShape(&otherShape);
                        otherShape.geometry.shaderProperty.reset();
                        removed.set_value();
                    });
                    Require(attemptedResult.get() && source.lifetime->alive,
                        "Native representative setup must exclude concurrent removal");
                    if (failNativeSetup) throw std::runtime_error("Injected native setup failure");
                };
                state.beforeBucketWork = [&] {
                    Require(removedResult.wait_for(std::chrono::seconds(2)) == std::future_status::ready,
                        "Capture protection must end before buffer and culling preparation");
                };
                bool failed = false;
                try { state.PrepareCulling(&f.pass, &f.shader, 0, Fixture::NativeSetup); }
                catch (const std::runtime_error& error) {
                    failed = true;
                    Require(std::string(error.what()) == "Injected native setup failure",
                        "Unexpected failure in concurrent preparation");
                }
                Require(failed == failNativeSetup && started,
                    "Native setup failure injection did not reach the representative");
                Require(removedResult.wait_for(std::chrono::seconds(2)) == std::future_status::ready,
                    "Removal must finish after normal or exceptional native setup");
                remover.join();
                Outcome outcome = Outcome::Native;
                Require(!source.lifetime->alive && !state.DrawBucket(state.buckets.front(), outcome),
                    "Removal before first submission must retain native fallback");
                Require(f.property->windTimer == std::bit_cast<uint32_t>(10.f) &&
                        f.constants[GrassPolicy::WindVectorOffset(vr) + 7] == 9.f,
                    "Concurrent removal must not disturb restoration of the real draw's wind");
            }
            for (bool sameLights : {false, true}) {
                Fixture f;
                RE::BSLight light;
                RE::BSLight* lights[]{&light};
                f.pass.sceneLights = lights;
                f.pass.numLights = 1;
                if (sameLights) f.renderer.impl->buckets.front().sources.front().lights = {&light};
                f.renderer.impl->ready = true;
                f.Setup();
                f.Draw();
                Require(f.nativeSetupCalls == (sameLights ? 1u : 3u) && f.renderer.impl->submissions == 1,
                    "Current-pass reuse must require matching lights and retain native setup otherwise");
            }
            for (bool failPreparation : {false, true}) {
                Fixture f;
                auto otherShape = f.shape;
                auto& source = f.renderer.impl->buckets.front().sources.front();
                source.identity = &otherShape;
                source.queue->members = {&otherShape};
                source.queue->representative = &otherShape;
                f.QueueSources();
                f.renderer.impl->ready = true;
                f.renderer.impl->throwOnPrepare = failPreparation;
                f.Setup();
                bool failed = false;
                try { f.renderer.impl->PrepareCulling(&f.pass, &f.shader, 0, Fixture::NativeSetup); }
                catch (const std::runtime_error&) { failed = true; }
                Require(failed == failPreparation && f.nativeSetupCalls == 3,
                    "Preparing another representative must run native setup and restore the current pass, including exceptions");
                Require(f.property->windTimer == std::bit_cast<uint32_t>(10.f),
                    "Preparing another representative advanced the current property's wind");
            }
            {
                Fixture f;
                f.Setup();
                f.Draw();
                f.renderer.impl->ready = true;
                f.Draw();
                Require(f.renderer.impl->submissions == 0 && GrassBucketRenderer::nativeCalls == 2,
                    "A failed actual draw must retain native rendering for the remainder of the pass");
            }
            {
                Fixture f;
                f.renderer.impl->frameSettings.Enabled = false;
                f.renderer.impl->ready = true;
                f.Setup();
                f.Draw();
                Require(f.renderer.impl->submissions == 0 && GrassBucketRenderer::nativeCalls == 1,
                    "Disabled optimization must retain native rendering");
            }
            {
                Fixture f;
                f.renderer.impl->nativeFallbackDepth = 1;
                f.renderer.impl->ready = true;
                f.Setup();
                f.Draw();
                Require(f.renderer.impl->submissions == 0 && GrassBucketRenderer::nativeCalls == 1,
                    "Expanded native fallback must not recursively attempt batching");
            }
            {
                Fixture f;
                f.renderer.impl->ready = true;
                f.renderer.impl->throwOnPrepare = true;
                f.Setup();
                f.Draw();
                f.Draw();
                Require(f.renderer.impl->failed && f.renderer.impl->submissions == 0 && GrassBucketRenderer::nativeCalls == 2,
                    "A preparation exception must retain native draws without submitting or retrying");
            }
            {
                Fixture f;
                f.initialSnapshotAvailable = false;
                f.Setup();
                f.renderer.impl->ready = true;
                f.Draw();
                Require(f.renderer.impl->submissions == 1 && GrassBucketRenderer::nativeCalls == 0,
                    "A missing initial CPU snapshot must recover through native preparation");
                Require(f.nativeSetupCalls > 1 &&
                        globals::game::shadowState->addressUpdates == f.nativeSetupCalls &&
                        globals::game::shadowState->filterUpdates == f.nativeSetupCalls,
                    "Batch preparation and restoration must retain native sampler overrides");
            }
            {
                Fixture f;
                f.initialSnapshotAvailable = f.recoveredSnapshotAvailable = false;
                f.Setup();
                f.renderer.impl->ready = true;
                f.Draw();
                Require(f.renderer.impl->submissions == 0 && GrassBucketRenderer::nativeCalls == 1,
                    "Unrecoverable geometry constants must retain native rendering");
                Require(f.property->windTimer == std::bit_cast<uint32_t>(10.f),
                    "Unrecoverable constants must preserve the real native wind update");
            }
            {
                Fixture f;
                f.initialSnapshotAvailable = false;
                f.renderer.impl->ready = true;
                f.Setup();
                f.Draw();
                const auto culls = f.renderer.impl->cullingAttempts;
                f.pass.passEnum = 2;
                f.Setup();
                Require(f.renderer.impl->geometryCPUValid && f.renderer.impl->cullingPrepared,
                    "The later pass must retain recovered geometry and cached culling");
                const auto calls = f.nativeSetupCalls;
                f.Draw();
                Require(f.renderer.impl->submissions == 2 && GrassBucketRenderer::nativeCalls == 0 &&
                    f.renderer.impl->cullingAttempts == culls && f.nativeSetupCalls == calls,
                    "A later pass must reuse owned constants without native recovery or repeated culling");
                const auto wind = GrassPolicy::WindVectorOffset(vr);
                Require(f.property->windTimer == std::bit_cast<uint32_t>(10.f) && f.constants[wind + 7] == 10.f,
                    "Later-pass recovery must restore that pass's original native wind");
            }

            {
                Fixture f;
                f.renderer.impl->ready = true;
                f.renderer.impl->allCulled = true;
                f.Setup();
                f.Draw();
                f.Draw();
                Require(f.renderer.impl->submissions == 0 && GrassBucketRenderer::nativeCalls == 0,
                    "An entirely culled bucket must suppress all native groups without emitting draws");
            }
            {
                Fixture f;
                f.renderer.impl->ready = true;
                f.renderer.impl->geometryCPUValid = true;
                f.renderer.impl->drawShadersReady = true;
                auto& bucket = f.renderer.impl->buckets.front();
                bucket.plan.prepared = true;
                bucket.plan.geometry.front() = 1;
                Outcome outcome = Outcome::Native;
                Require(f.renderer.impl->DrawBucket(bucket, outcome) && outcome == Outcome::Batched &&
                        bucket.plan.geometry.front() == 1,
                    "Prepared geometry must remain authoritative instead of changing with native constants");
            }
            for (bool replacedSnapshot : {false, true}) {
                Fixture f;
                f.renderer.impl->ready = true;
                f.Setup();
                f.renderer.impl->PrepareCulling(&f.pass, &f.shader, 0, Fixture::NativeSetup);
                auto& source = f.renderer.impl->buckets.front().sources.front();
                if (replacedSnapshot) ++source.lifetime->generation;
                else source.groupsCurrent = false;
                f.Draw();
                f.Draw();
                Require(f.renderer.impl->submissions == 0 && GrassBucketRenderer::nativeCalls == 2,
                    "Changed group layout or replaced snapshot must reject an already prepared batch");
            }
            for (uint32_t flags : {0u, 0x10u}) {
                for (float previous : {0.f, 9.f}) {
                    for (bool failPreparation : {false, true}) {
                        Fixture f;
                        f.initialSnapshotAvailable = false;
                        f.property->windTimer = std::bit_cast<uint32_t>(previous);
                        f.renderer.impl->ready = true;
                        f.renderer.impl->throwOnPrepare = failPreparation;
                        f.Setup(flags);
                        Require(f.renderer.impl->currentNativeWindTimer == std::bit_cast<uint32_t>(previous),
                            "The real hook must capture native property history before original setup");
                        Require(!f.renderer.impl->geometryCPUValid,
                            "The recovery case must begin without a CPU snapshot");
                        f.Draw();
                        const auto expectedHistory = std::bit_cast<uint32_t>(flags & 0x10 ? previous : 10.f);
                        const auto wind = GrassPolicy::WindVectorOffset(vr);
                        Require(f.property->windTimer == expectedHistory,
                            "Preparation must preserve the real native property's wind history");
                        Require(f.constants[wind + 7] == (flags & 0x10 ? 10.f : previous),
                            "Restoring native constants must retain the original previous wind on success and failure");
                        Require(f.renderer.impl->submissions == (failPreparation ? 0u : 1u),
                            "Recovered constants must batch unless preparation fails");
                        if (!failPreparation) {
                            const auto calls = f.nativeSetupCalls;
                            f.Draw();
                            Require(f.nativeSetupCalls == calls && f.renderer.impl->submissions == 1,
                                "Repeated groups must not advance wind or resubmit the batch");
                        }
                    }
                }
            }
            {
                Fixture f;
                f.renderer.impl->ready = true;
                f.Setup();
                f.renderer.impl->currentNativeWindTimer.reset();
                f.Draw();
                Require(f.renderer.impl->submissions == 0 && GrassBucketRenderer::nativeCalls == 1,
                    "Absent native history must fail closed without unsafe restoration");
            }
            {
                Fixture f;
                f.initialSnapshotAvailable = false;
                f.renderer.impl->ready = true;
                f.renderer.impl->throwOnUpload = true;
                f.Setup();
                f.Draw();
                const auto wind = GrassPolicy::WindVectorOffset(vr);
                Require(f.renderer.impl->failed && GrassBucketRenderer::nativeCalls == 1 &&
                    f.property->windTimer == std::bit_cast<uint32_t>(10.f) && f.constants[wind + 7] == 9.f,
                    "An upload failure must preserve native wind and original constants before fallback");
            }
            {
                Fixture f;
                f.renderer.impl->ready = true;
                f.renderer.impl->throwOnAlphaRecovery = true;
                f.Setup();
                f.Draw();
                Require(f.renderer.impl->submissions == 0 && GrassBucketRenderer::nativeCalls == 1 &&
                        f.renderer.impl->buckets.front().outcomes.MainOutcome() == Outcome::Native,
                    "First-pass alpha recovery failure must retain native rendering");
            }
            for (unsigned unavailable : {0u, 1u, 2u}) {
                Fixture f;
                f.initialSnapshotAvailable = false;
                f.renderer.impl->ready = true;
                f.Setup();
                f.Draw();
                f.pass.passEnum = 2;
                f.Setup();
                const auto calls = f.nativeSetupCalls;
                if (unavailable == 0) f.renderer.impl->failed = true;
                if (unavailable == 1) f.renderer.impl->shaderAllowed = false;
                if (unavailable == 2) f.renderer.impl->depthAllowed = false;
                f.Draw();
                Require(f.nativeSetupCalls == calls && f.renderer.impl->submissions == (unavailable == 2 ? 1u : 2u) &&
                        GrassBucketRenderer::nativeCalls == (unavailable == 2 ? 1u : 0u),
                    "Committed main passes must finish with owned inputs; other depth targets remain native");
            }
            for (unsigned mutation : {0u, 1u, 2u, 3u, 4u}) for (bool empty : {false, true}) {
                Fixture f;
                f.renderer.impl->ready = true;
                f.renderer.impl->allCulled = empty;
                f.Setup();
                f.Draw();
                auto& bucket = f.renderer.impl->buckets.front();
                auto& source = bucket.sources.front();
                const auto geometry = bucket.plan.geometry;
                const auto culls = f.renderer.impl->cullingAttempts;
                if (mutation == 0) source.lifetime->alive = false;
                if (mutation == 1) ++source.lifetime->generation;
                if (mutation == 2) source.groupsCurrent = false;
                if (mutation == 3) source.groups.clear();
                f.pass.passEnum = 2;
                f.Setup();
                f.renderer.impl->geometryCPU.fill(123.f);
                f.Draw(mutation != 4);
                f.Draw(mutation != 4);
                Require(f.renderer.impl->submissions == (empty ? 0u : 2u) && GrassBucketRenderer::nativeCalls == 0 &&
                        f.renderer.impl->cullingAttempts == culls && bucket.plan.geometry == geometry,
                    "Native changes after depth must neither alter owned coverage, repeat culling nor admit native colour");
            }
            {
                Fixture f;
                f.renderer.impl->ready = true;
                BSGrassShader_RestoreGeometry::func.target = [](RE::BSShader*, RE::BSRenderPass* pass, uint32_t) {
                    Require(Fixture::active->renderer.impl->submissions == (pass->passEnum == 2 ? 2u : 1u),
                        "Owned coverage must be submitted before native geometry restoration");
                };
                const auto draw = [](RE::BSRenderPass*, uint32_t, bool, uint32_t) {
                    auto& current = *Fixture::active;
                    current.Setup();
                    if (!current.renderer.impl->buckets.front().sources.front().groups.empty()) current.Draw();
                    BSGrassShader_RestoreGeometry::thunk(&current.shader, &current.pass, 0);
                };
                f.renderer.DrawRenderPass(&f.pass, 0, false, 0, draw);
                auto& source = f.renderer.impl->buckets.front().sources.front();
                source.groups.clear();
                source.queue->members.clear();
                f.renderer.impl->residents.clear();
				f.renderer.impl->queues.clear();
                f.pass.passEnum = 2;
                f.renderer.DrawRenderPass(&f.pass, 0, false, 0, draw);
                f.renderer.DrawRenderPass(&f.pass, 0, false, 0, draw);
                Require(f.renderer.impl->submissions == 2 && GrassBucketRenderer::nativeCalls == 0,
                    "A retained batch must finish colour once even when removal eliminates every native group callback");
            }
            {
                Fixture f;
                f.renderer.impl->ready = true;
                f.Setup();
                f.Draw(false);
                f.renderer.impl->buckets.front().sources.clear();
                f.pass.passEnum = 2;
                f.Setup();
                f.Draw();
                Require(!f.renderer.impl->failed && GrassBucketRenderer::nativeCalls == 2,
                    "Native ownership must not revisit removed source metadata");
            }
            for (bool missingShaders : {false, true}) {
                Fixture f;
                f.renderer.impl->ready = !missingShaders;
                f.renderer.impl->pairedShadersAvailable = !missingShaders;
                f.Setup();
                f.Draw(false);
                f.pass.passEnum = 2;
                f.renderer.impl->ready = f.renderer.impl->pairedShadersAvailable = true;
                f.Setup();
                f.Draw();
                Require(f.renderer.impl->submissions == 0 && GrassBucketRenderer::nativeCalls == 2,
                    "Native coverage must stay native across main passes even if readiness improves");
                f.renderer.impl->buckets.front().outcomes.Clear();
                f.Draw();
                Require(f.renderer.impl->submissions == 1,
                    "A new frame must allow recovery from native coverage");
            }
            {
                Fixture f;
                f.renderer.impl->ready = true;
                f.renderer.impl->pairedShadersAvailable = false;
                f.Setup();
                f.Draw();
                Require(f.renderer.impl->submissions == 0 && f.renderer.impl->cullingAttempts == 0 &&
                        GrassBucketRenderer::nativeCalls == 1,
                    "A missing paired shader must choose native before any depth or culling submission");
            }
            {
                Fixture f;
                f.renderer.impl->ready = true;
                f.renderer.impl->depthAllowed = false;
                f.Setup();
                f.Draw();
                f.renderer.impl->depthAllowed = true;
                f.Draw();
                Require(f.renderer.impl->submissions == 1 && GrassBucketRenderer::nativeCalls == 1,
                    "A native shadow or offscreen pass must not lock main-view coverage");
            }
            {
                Fixture f;
                f.renderer.impl->ready = true;
                f.replacePropertyOnSetup = true;
                f.Setup();
                const auto calls = f.nativeSetupCalls;
                f.Draw();
                const auto wind = GrassPolicy::WindVectorOffset(vr);
                Require(!f.renderer.impl->currentNativeWindTimer && f.nativeSetupCalls == calls &&
                    f.renderer.impl->submissions == 0 && GrassBucketRenderer::nativeCalls == 1 &&
                    f.replacementProperty->windTimer == std::bit_cast<uint32_t>(10.f) && f.constants[wind + 7] == 3.f,
                    "Replacing the native property must invalidate its captured wind without changing the replacement's constants");
            }
            {
                Fixture f;
                f.renderer.impl->geometryCPUValid = true;
                const auto saved = globals::game::currentVertexShader;
                globals::game::currentVertexShader = nullptr;
                f.renderer.impl->CopyGeometryConstants();
                globals::game::currentVertexShader = saved;
                Require(!f.renderer.impl->geometryCPUValid,
                    "An unavailable shader handle must invalidate stale CPU constants");
            }
        }
        std::cout << "Production grass snapshot recovery, wind restoration, draw ordering and fallback passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
'''.replace("PRODUCTION_METHODS", methods)
    return compile_fixture(driver, devbench)


def compile_fixture(driver: str, devbench: bool = False, include: str | None = None) -> subprocess.CompletedProcess:
    compiler = os.environ.get("CXX") or shutil.which("cl")
    if not compiler:
        raise RuntimeError("Run in the MSVC developer environment")
    with tempfile.TemporaryDirectory(prefix="grass-draw-lifecycle-") as temporary:
        directory = Path(temporary)
        cpp = directory / "driver.cpp"
        executable = directory / "driver.exe"
        cpp.write_text(driver, encoding="utf-8")
        command = [compiler, "/nologo", "/std:c++latest", "/EHsc", "/W4", "/WX",
                   "/I" + str(ROOT / "src"), "/I" + str(ROOT / "tests"),
                   str(cpp), "/Fe:" + str(executable)]
        if devbench:
            command.append("/DDEVBENCH_BRIDGE_ENABLED")
        for dependency in os.environ.get("CSX_DENSE_INCLUDE", "").split(";"):
            if dependency:
                command.append("/I" + dependency)
        if include:
            command.append("/I" + include)
        result = subprocess.run(command, cwd=directory, capture_output=True, text=True, timeout=60)
        if result.returncode:
            raise RuntimeError(result.stdout + result.stderr)
        return subprocess.run([str(executable)], cwd=directory, capture_output=True, text=True, timeout=10)


class GrassDrawLifecycleTests(unittest.TestCase):
    def test_input_layout_commit_routing(self):
        hooks = (ROOT / "src/Hooks.cpp").read_text(encoding="utf-8")
        driver = r'''
#include "Features/GrassOptimizations/GrassDrawState.h"
#include <array>
#include <stdexcept>
#include <utility>
void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
namespace RE {
struct BSShader { enum class Type { Grass, Effect }; Type shaderType = Type::Grass; };
namespace BSGraphics {
enum ShaderFlags : uint32_t { DIRTY_ALPHA_TEST_REF = 0x100, DIRTY_VERTEX_DESC = 0x400 };
}
}
struct Flags {
    uint32_t bits = 0;
    uint32_t underlying() const { return bits; }
    void reset(RE::BSGraphics::ShaderFlags mask) { bits &= ~uint32_t(mask); }
    void set(RE::BSGraphics::ShaderFlags mask) { bits |= uint32_t(mask); }
};
struct Runtime {
    Flags stateUpdateFlags;
    uint32_t PSResourceModifiedBits = 0, PSSamplerModifiedBits = 0;
    uint32_t CSResourceModifiedBits = 0, CSSamplerModifiedBits = 0, CSUAVModifiedBits = 0;
    void* currentVertexShader = nullptr;
    void* currentPixelShader = nullptr;
    float alphaTestRef = .5f;
    std::array<void*, 16> PSTexture{};
};
struct VRRuntime : Runtime { uint32_t OMUAVModifiedBits = 0, SRVModifiedBits = 0; };
struct Shadow {
    Runtime flat;
    VRRuntime vr;
    auto& GetRuntimeData() { return flat; }
    auto& GetVRRuntimeData() { return vr; }
};
struct ID3D11ShaderResourceView {};
struct Context {
    unsigned binds = 0;
    void PSSetShaderResources(uint32_t, uint32_t, ID3D11ShaderResourceView* const*) { ++binds; }
};
struct State { RE::BSShader* currentShader = nullptr; uint32_t frameCount = 1; };
namespace globals {
namespace game { Shadow* shadowState = nullptr; Flags* stateUpdateFlags = nullptr; bool isVR = false; }
namespace d3d { Context* context = nullptr; }
State* state = nullptr;
}
unsigned nativeCalls = 0, layoutCommits = 0;
uint32_t seenFlags = 0, newlyDirty = 0;
bool fail = false;
void NativeCommit(bool compute) {
    ++nativeCalls;
    auto& flags = *globals::game::stateUpdateFlags;
    seenFlags = flags.bits;
    if (!compute && (flags.bits & 0x400)) ++layoutCommits;
    flags.bits = (compute ? flags.bits & 0x400 : 0u) | newlyDirty;
    if (fail) throw std::runtime_error("Injected native failure");
}
namespace Hooks { struct BSGraphics_SetDirtyStates { static inline auto func = &NativeCommit; }; }
bool grassCommitRequested = false;
GrassDrawState::Cache grassCommitCache;
PRODUCTION_METHOD
int main() {
    for (bool vr : {false, true}) {
        for (unsigned route = 0; route < 5; ++route) {
            for (bool failure : {false, true}) {
                Shadow shadow;
                Context context;
                RE::BSShader shader;
                State state{ &shader, 1 };
                globals::state = &state;
                globals::game::isVR = vr;
                globals::game::shadowState = route == 1 ? nullptr : &shadow;
                globals::d3d::context = route == 2 ? nullptr : &context;
                if (route == 3) state.currentShader = nullptr;
                if (route == 4) shader.shaderType = RE::BSShader::Type::Effect;
                auto& runtime = vr ? static_cast<Runtime&>(shadow.vr) : shadow.flat;
                globals::game::stateUpdateFlags = &runtime.stateUpdateFlags;
                runtime.stateUpdateFlags.bits = 0x400 | 1;
                grassCommitCache = {};
                nativeCalls = layoutCommits = seenFlags = newlyDirty = 0;
                fail = failure;
                grassCommitRequested = true;
                bool caught = false;
                try { CommitNativeGraphicsState(false); } catch (const std::runtime_error&) { caught = true; }
                Require(caught == failure && nativeCalls == 1 && layoutCommits == 0 &&
                    seenFlags == 1 && (runtime.stateUpdateFlags.bits & 0x400) && !grassCommitRequested,
                    "Preparation fallback consumed the stale mesh layout or lost the pending update");
                fail = false;
                if (route == 0 && !failure) {
                    grassCommitRequested = true;
                    CommitNativeGraphicsState(false);
                    Require(nativeCalls == 1 && runtime.stateUpdateFlags.bits == 0x400,
                        "Warm grass preparation added a native commit or lost layout state");
                    runtime.PSResourceModifiedBits = 3;
                    grassCommitRequested = true;
                    CommitNativeGraphicsState(false);
                    Require(nativeCalls == 1 && context.binds == 1 && runtime.PSResourceModifiedBits == 0,
                        "Layout deferral disabled grass texture batching");
                }
                const auto before = nativeCalls;
                grassCommitRequested = false;
                CommitNativeGraphicsState(false);
                Require(nativeCalls == before + 1 && layoutCommits == 1 && runtime.stateUpdateFlags.bits == 0,
                    "Actual native draw failed to commit its input layout");
                runtime.stateUpdateFlags.bits = 0x400 | 1;
                grassCommitRequested = true;
                CommitNativeGraphicsState(true);
                Require(layoutCommits == 1 && seenFlags == (0x400 | 1) && runtime.stateUpdateFlags.bits == 0x400,
                    "Compute flush changed its native input-layout contract");
                runtime.stateUpdateFlags.bits = 1;
                newlyDirty = 0x400 | 0x800;
                grassCommitRequested = true;
                CommitNativeGraphicsState(false);
                Require(runtime.stateUpdateFlags.bits == newlyDirty,
                    "Scope restoration discarded newly dirtied layout or topology state");
            }
        }
    }
}
'''.replace("PRODUCTION_METHOD", block(hooks, "void CommitNativeGraphicsState("))
        result = compile_fixture(driver)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_placement_binding_ownership(self):
        source = (ROOT / "src/Features/GrassPlacement.cpp").read_text(encoding="utf-8")
        header = (ROOT / "src/Features/GrassPlacement.h").read_text(encoding="utf-8")
        methods = "\n".join(block(source, signature) for signature in (
            "BindingScope::BindingScope(", "BindingScope::~BindingScope(",
            "void PrepareNativeGeometry(", "void ApplyNativeBinding(", "void BindNative("))
        ownership = block(source, "bool OwnsBinding(") if "bool OwnsBinding(" in source else ""
        driver = r'''
#define BindingScope FixtureBindingScope
#define PrepareNativeGeometry FixturePrepareNativeGeometry
#define BindNative FixtureBindNative
#include "grass_draw_lifecycle_fixture.h"
#undef BindingScope
#undef PrepareNativeGeometry
#undef BindNative
#define __uuidof(...) 0
using ID3D11DeviceContext = FakeContext;
using ID3D11DeviceContext1 = FakeContext;
namespace globals::d3d { inline FakeContext* context = nullptr; }
struct ConstantBuffer {
    ID3D11Buffer buffer;
    inline static unsigned allocations = 0, updates = 0;
    inline static bool failUpload = false, failCreation = false;
    inline static std::unordered_map<ID3D11Buffer*, std::array<float, 4>> contents;
    ConstantBuffer(int, const char*) {
        if (failCreation) throw std::runtime_error("Injected buffer creation failure");
        ++allocations;
    }
    void Update(const std::array<float, 4>& data) {
        if (failUpload) throw std::runtime_error("Injected upload failure");
        contents[&buffer] = data;
        ++updates;
    }
    ID3D11Buffer* CB() { return &buffer; }
};
int ConstantBufferDesc(int size) { return size; }
unsigned failures = 0;
void Require(bool condition, const char* message) {
    if (!condition) { std::cerr << message << std::endl; ++failures; }
}
namespace GrassPlacement {
CLASS;
using VertexBuffer = RE::BSGraphics::VertexBuffer;
constexpr UINT kVertexSlot = 10;
NATIVE_CONSTANTS;
struct Runtime {
    winrt::com_ptr<ID3D11DeviceContext> nativeContext;
    winrt::com_ptr<ID3D11DeviceContext1> nativeContext1;
    std::vector<std::unique_ptr<NativeConstants>> nativeConstants;
    size_t bindingDepth = 0;
    bool bindingKnown = false;
    ID3D11Buffer* boundNative = nullptr;
    ID3D11DeviceContext* bindingContext = nullptr;
    OWNERSHIP
};
Runtime& Get() { static Runtime value; return value; }
void BindNative(VertexBuffer*);
std::array<float, 2> configuredOffsets{};
unsigned uploadFailures = 0;
std::array<float, 2> GetOffsets(VertexBuffer*) { return configuredOffsets; }
void Fail(const char*, const std::exception&) { ++uploadFailures; }
METHODS
}
int main() {
    using namespace GrassPlacement;
    FakeContext context, other;
    ID3D11Buffer bones, grassConstants;
    RE::BSShader grass;
    globals::state->currentShader = &grass;
    globals::d3d::context = &context;
    const FakeContext::ConstantBinding native{ &bones, 16, 240 };
    context.vertexConstants[10] = native;
    auto writes = context.vertexConstantWrites[10];
    ApplyNativeBinding(false);
    PrepareNativeGeometry();
    BindNative(nullptr);
    Require(context.vertexConstants[10] == native && context.vertexConstantWrites[10] == writes,
        "Stale grass shader tracking outside an owned draw overwrote the native bones");
    {
        BindingScope outer;
        PrepareNativeGeometry();
        Require(!context.vertexConstants[10].buffer, "Owned grass must bind neutral offsets");
        Get().boundNative = &grassConstants;
        ApplyNativeBinding(false);
        Require(context.vertexConstants[10].buffer == &grassConstants, "Owned grass constants were not reasserted");
        {
            BindingScope inner;
            PrepareNativeGeometry();
            Require(!context.vertexConstants[10].buffer, "Nested grass offsets were not applied");
        }
        ApplyNativeBinding(false);
        Require(context.vertexConstants[10].buffer == &grassConstants, "Nested scope lost outer binding ownership");
        context.vertexConstants[10] = native;
        ApplyNativeBinding(true);
        Require(context.vertexConstants[10] == native, "Compute flush borrowed vertex constants");
        grass.shaderType = RE::BSShader::Type::DistantTree;
        ApplyNativeBinding(false);
        Require(context.vertexConstants[10] == native, "Non-grass shader borrowed vertex constants");
        grass.shaderType = RE::BSShader::Type::Grass;
        globals::state->selectedCustomPixelShaderType = RE::BSShader::Type::Lighting;
        ApplyNativeBinding(false);
        Require(context.vertexConstants[10] == native, "Native shader fallback borrowed vertex constants");
        globals::state->selectedCustomPixelShaderType = RE::BSShader::Type::Grass;
        other.vertexConstants[10] = native;
        globals::d3d::context = &other;
        {
            BindingScope foreign;
            PrepareNativeGeometry();
            ApplyNativeBinding(false);
            BindNative(nullptr);
        }
        Require(other.vertexConstantReads[10] == 0 && other.vertexConstantWrites[10] == 0,
            "A different context inherited the active grass ownership");
        globals::d3d::context = &context;
        ApplyNativeBinding(false);
        Require(context.vertexConstants[10].buffer == &grassConstants, "Inactive scope retired the outer owner");
    }
    Require(context.vertexConstants[10] == native, "Native bone buffer or range was not restored");
    const auto reads = context.vertexConstantReads[10];
    writes = context.vertexConstantWrites[10];
    ApplyNativeBinding(false);
    PrepareNativeGeometry();
    BindNative(nullptr);
    Require(context.vertexConstantWrites[10] == writes && context.vertexConstantReads[10] == reads,
        "Retired grass scope added D3D work or overwrote native bones");
    Require(ConstantBuffer::allocations == 0, "Neutral placement allocated a GPU constant buffer");
    RE::BSGraphics::VertexBuffer instances{ &bones };
    const std::array<float, 4> outerData{ -2, 3, 0, 0 }, innerData{ 5, -1, 0, 0 };
    {
        BindingScope outer;
        configuredOffsets = { outerData[0], outerData[1] };
        BindNative(&instances);
        auto* outerBuffer = context.vertexConstants[10].buffer;
        auto updates = ConstantBuffer::updates;
        writes = context.vertexConstantWrites[10];
        BindNative(&instances);
        Require(ConstantBuffer::updates == updates && context.vertexConstantWrites[10] == writes,
            "Repeated placement reuploaded or rebound identical offsets");
        {
            BindingScope inner;
            configuredOffsets = { innerData[0], innerData[1] };
            BindNative(&instances);
            Require(context.vertexConstants[10].buffer != outerBuffer,
                "Nested placement aliases the enclosing draw's GPU data");
        }
        Require(context.vertexConstants[10].buffer == outerBuffer && ConstantBuffer::contents[outerBuffer] == outerData,
            "Nested placement overwrote the enclosing draw's offset data");
        configuredOffsets = { outerData[0], outerData[1] };
        context.vertexConstants[10] = native;
        {
            BindingScope inner;
            PrepareNativeGeometry();
        }
        BindNative(&instances);
        Require(context.vertexConstants[10].buffer == outerBuffer,
            "Restored cache validity suppressed the required native-to-grass rebind");
        try {
            BindingScope inner;
            configuredOffsets = { innerData[0], innerData[1] };
            BindNative(&instances);
            throw InjectedDrawFailure("nested draw failed");
        } catch (const InjectedDrawFailure&) {}
        Require(context.vertexConstants[10].buffer == outerBuffer && ConstantBuffer::contents[outerBuffer] == outerData,
            "Nested unwind lost the enclosing placement data");
        {
            BindingScope inner;
            ConstantBuffer::failUpload = true;
            configuredOffsets = { 7, 8 };
            BindNative(&instances);
            ConstantBuffer::failUpload = false;
            Require(!context.vertexConstants[10].buffer && uploadFailures == 1,
                "Failed placement upload did not retain neutral native rendering");
        }
        Require(context.vertexConstants[10].buffer == outerBuffer && ConstantBuffer::contents[outerBuffer] == outerData,
            "Failed nested upload corrupted the enclosing placement data");
        {
            BindingScope inner;
            configuredOffsets = { innerData[0], innerData[1] };
            BindNative(&instances);
            auto* innerBuffer = context.vertexConstants[10].buffer;
            {
                BindingScope deepest;
                ConstantBuffer::failCreation = true;
                BindNative(&instances);
                ConstantBuffer::failCreation = false;
                Require(!context.vertexConstants[10].buffer && uploadFailures == 2,
                    "Failed nested buffer creation did not retain neutral rendering");
            }
            Require(context.vertexConstants[10].buffer == innerBuffer && ConstantBuffer::contents[innerBuffer] == innerData,
                "Failed buffer creation corrupted the enclosing placement cache");
        }
    }
    Require(context.vertexConstants[10] == native, "Nonzero placement leaked into native skinning");
    const auto allocations = ConstantBuffer::allocations, updates = ConstantBuffer::updates;
    {
        BindingScope outer;
        configuredOffsets = { outerData[0], outerData[1] };
        BindNative(&instances);
        {
            BindingScope inner;
            configuredOffsets = { innerData[0], innerData[1] };
            BindNative(&instances);
        }
    }
    Require(ConstantBuffer::allocations == allocations && ConstantBuffer::updates == updates,
        "Reused nesting depths allocated buffers or reuploaded identical placement data");
    try {
        BindingScope unwind;
        PrepareNativeGeometry();
        throw InjectedDrawFailure("draw failed");
    } catch (const InjectedDrawFailure&) {}
    Require(context.vertexConstants[10] == native, "Exception lost the native bone range");
    context.interface1Available = false;
    Get().nativeContext = nullptr;
    const FakeContext::ConstantBinding whole{ &bones, 0, D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT };
    context.vertexConstants[10] = whole;
    {
        BindingScope legacy;
        PrepareNativeGeometry();
    }
    Require(context.vertexConstants[10] == whole, "D3D11.0 fallback lost the native bones");
    globals::features::adaptiveBrightness.loaded = false;
    writes = context.vertexConstantWrites[10];
    {
        BindingScope disabled;
        PrepareNativeGeometry();
        ApplyNativeBinding(false);
        BindNative(nullptr);
    }
    Require(context.vertexConstantWrites[10] == writes, "Unloaded feature changed native bindings");
    return failures ? 1 : 0;
}
'''.replace("CLASS", block(header, "class BindingScope")).replace(
            "NATIVE_CONSTANTS", block(source, "struct NativeConstants")).replace("OWNERSHIP", ownership).replace("METHODS", methods)
        for devbench in (False, True):
            with self.subTest(devbench=devbench):
                result = compile_fixture(driver, devbench)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_hiz_retained_allocation_failure(self):
        source = (ROOT / "src/Features/GrassOptimizations/GrassHiZ.cpp").read_text(encoding="utf-8")
        method = block(source, "bool GrassHiZ::Build(")
        marker = "\tif (pyramid.SRV()" if "\tif (pyramid.SRV()" in method else "\tif (builtFrame =="
        tail = method[method.index(marker):]
        driver = r'''
#include "Features/GrassOptimizations/GrassHiZPolicy.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <stdexcept>
using UINT = uint32_t;
constexpr UINT D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION = 16384;
namespace GrassPolicy { constexpr UINT kCullResultTrimFrames = 3; }
namespace globals {
namespace game { constexpr bool isVR = true; }
namespace features { struct { bool IsActive() const { return true; } } reverseZ; }
}
namespace logger { void warn(const char*, const char*) {} }
struct OutputState { explicit OutputState(void*) {} };
struct Pyramid {
    bool allocated = true, valid = true, failBuild = false;
    int builds = 0;
    bool Allocated() const { return allocated; }
    const void* SRV() const { return valid ? this : nullptr; }
    bool Build(void*, void*, UINT, UINT, UINT, UINT, UINT, UINT, bool) {
        ++builds; valid = !failBuild; return valid;
    }
};
struct GrassHiZ {
    Pyramid pyramid;
    DepthPyramidPolicy::AllocationRetention allocationRetention;
    UINT width = 1024, height = 1024, builtFrame = 3, activeWidth = 4032, activeHeight = 2240;
    int sourceIdentity = 1;
    int allocations = 0;
    float depthViewportSlack = 0;
    std::array<float, 4> scale{};
    void Allocate(UINT, UINT, UINT) { ++allocations; pyramid.valid = false; throw std::runtime_error("resize"); }
    bool Build(UINT currentWidth, UINT currentHeight, uint64_t candidateIndexWork, int sourceResource = 1, UINT frame = 3) {
        constexpr UINT eyes = 2;
        void* context = nullptr;
        void* source = nullptr;
        struct { UINT Width = 4032, Height = 2240; } desc;
        struct { float MaxDepth = 1; } viewport;
#define GRASS_HIZ_FAIL(reason) return false
TAIL
#undef GRASS_HIZ_FAIL
};
int main() {
    GrassHiZ hiz;
    constexpr DepthPyramidPolicy::Extent full{1024, 1024}, half{512, 512};
    hiz.allocationRetention.Observe(full, half, 1, 3);
    hiz.allocationRetention.Observe(full, half, 2, 3);
    const auto moderate = GrassHiZPolicy::AddCandidateIndexWork(0, 10000, 2, 24);
    assert(!hiz.Build(2016, 1120, moderate));
    assert(hiz.pyramid.builds == 0 && !hiz.pyramid.SRV());
    assert(!hiz.Build(4032, 2240, moderate));
    assert(hiz.pyramid.builds == 0);
    assert(hiz.Build(4032, 2240, UINT64_MAX));
    assert(hiz.pyramid.builds == 1 && hiz.pyramid.SRV());
    assert(hiz.Build(4032, 2240, 0));
    assert(hiz.pyramid.builds == 1);
    hiz.pyramid.valid = false;
    hiz.pyramid.failBuild = true;
    assert(!hiz.Build(4032, 2240, UINT64_MAX));
    assert(hiz.pyramid.builds == 2 && !hiz.pyramid.SRV());
    assert(!hiz.Build(4032, 2240, 0));
    GrassHiZ replaced;
    assert(!replaced.Build(2016, 1120, moderate, 2));
    assert(replaced.allocations == 1 && replaced.sourceIdentity == 2 && replaced.builtFrame == UINT32_MAX);
    assert(!replaced.Build(2016, 1120, moderate, 2));
    assert(!replaced.Build(2016, 1120, moderate, 2, 4));
    assert(replaced.allocations == 1 && replaced.pyramid.builds == 0);
    assert(!replaced.Build(2016, 1120, moderate, 2, 5));
    assert(replaced.allocations == 2 && !replaced.pyramid.SRV());
}
'''.replace("TAIL", tail)
        result = compile_fixture(driver)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_retained_cache_resources(self):
        source = (ROOT / "src/ShaderCache.cpp").read_text(encoding="utf-8")
        methods = "template <typename Interface, typename Cache>\n" + block(source, "winrt::com_ptr<Interface> RetainShaderResource(")
        methods += "\ntemplate <typename ShaderType, typename MutexType>\n" + block(source, "void ShaderCache::ReleaseShader(")
        for signature in ("winrt::com_ptr<ID3D11VertexShader> ShaderCache::RetainVertexShader(",
                          "winrt::com_ptr<ID3D11PixelShader> ShaderCache::RetainPixelShader(",
                          "void ShaderCache::EvictShaderResources("):
            methods += "\n" + block(source, signature)
        driver = r"""
#include "Utils/RetiredShader.h"
#include <vector>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
struct Resource {
    int references = 1;
    std::mutex* owner;
    void AddRef() {
        bool locked = false;
        std::thread probe([&] { locked = owner->try_lock(); if (locked) owner->unlock(); });
        probe.join();
        assert(!locked);
        ++references;
    }
    void Release() { assert(references > 0); --references; }
};
using ID3D11VertexShader = Resource;
using ID3D11PixelShader = Resource;
namespace winrt {
template<class T> struct com_ptr {
    T* value = nullptr;
    com_ptr() = default;
    com_ptr(const com_ptr&) = delete;
    com_ptr(com_ptr&& other) noexcept : value(other.value) { other.value = nullptr; }
    ~com_ptr() { if (value) value->Release(); }
    void copy_from(T* pointer) { assert(!value); value = pointer; if (value) value->AddRef(); }
    explicit operator bool() const { return value != nullptr; }
};
}
namespace RE { struct BSShader {
    enum class Type { Grass, Invalid };
    struct TypeValue { Type get() const { return Type::Grass; } } shaderType;
}; }
namespace logger { template<class... T> void warn(const char*, T&&...) {} }
enum class ShaderClass { Vertex, Pixel, Compute };
struct ShaderCache {
    enum class PixelShaderLookup { Draw };
    struct Entry { Resource* shader; };
    using Cache = std::array<std::unordered_map<uint32_t, std::unique_ptr<Entry>>, 1>;
    Cache vertexShaders, pixelShaders, computeShaders;
    std::vector<Util::RetiredShader<std::unique_ptr<Entry>>> retired;
    void RetireShader(std::unique_ptr<Entry>& entry) { retired.emplace_back(std::move(entry)); }
    template <typename ShaderType, typename MutexType>
    void ReleaseShader(ShaderType&, MutexType&, RE::BSShader::Type, uint32_t, std::atomic_uint64_t* = nullptr);
    std::mutex vertexShadersMutex, pixelShadersMutex, computeShadersMutex;
    std::atomic_uint64_t graphicsShaderRevision{0};
    bool enabled = true, evictDuringLookup = false;
    const void* GetVertexShader(const RE::BSShader&, uint32_t descriptor) {
        if (evictDuringLookup) EvictShaderResources(RE::BSShader::Type::Grass, descriptor, ShaderClass::Vertex);
        return enabled ? this : nullptr;
    }
    const void* GetPixelShader(const RE::BSShader&, uint32_t descriptor, PixelShaderLookup) {
        if (evictDuringLookup) EvictShaderResources(RE::BSShader::Type::Grass, descriptor, ShaderClass::Pixel);
        return enabled ? this : nullptr;
    }
    winrt::com_ptr<ID3D11VertexShader> RetainVertexShader(const RE::BSShader&, uint32_t);
    winrt::com_ptr<ID3D11PixelShader> RetainPixelShader(const RE::BSShader&, uint32_t);
    void EvictShaderResources(RE::BSShader::Type, uint32_t, ShaderClass);
};
METHODS
int main() {
    for (bool vertex : {false, true}) {
        ShaderCache cache;
        auto& map = vertex ? cache.vertexShaders : cache.pixelShaders;
        auto& mutex = vertex ? cache.vertexShadersMutex : cache.pixelShadersMutex;
        const auto stage = vertex ? ShaderClass::Vertex : ShaderClass::Pixel;
        Resource resource{1, &mutex};
        map[0][8] = std::make_unique<ShaderCache::Entry>(&resource);
        RE::BSShader shader;
        const auto retain = [&] { return vertex ? cache.RetainVertexShader(shader, 8) : cache.RetainPixelShader(shader, 8); };
        cache.enabled = false;
        assert(!retain() && resource.references == 1);
        cache.enabled = true;
        {
            auto held = retain();
            assert(held && resource.references == 2);
            cache.EvictShaderResources(RE::BSShader::Type::Grass, 8, stage);
            assert(cache.graphicsShaderRevision == 1 && resource.references == 2);
            cache.retired.clear();
            assert(resource.references == 1);
            assert(!retain());
            cache.EvictShaderResources(RE::BSShader::Type::Grass, 8, stage);
            assert(cache.graphicsShaderRevision == 1);
        }
        assert(resource.references == 0);
        resource.references = 1;
        map[0][8] = std::make_unique<ShaderCache::Entry>(&resource);
        cache.evictDuringLookup = true;
        assert(!retain() && resource.references == 1 && cache.graphicsShaderRevision == 2);
        cache.retired.clear();
        assert(resource.references == 0);
    }
}
""".replace("METHODS", methods)
        result = compile_fixture(driver)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_concurrent_graphics_shader_publication(self):
        source = (ROOT / "src/ShaderCache.cpp").read_text(encoding="utf-8")
        methods = "\n".join(block(source, signature) for signature in (
            "RE::BSGraphics::VertexShader* ShaderCache::MakeAndAddVertexShader(",
            "RE::BSGraphics::PixelShader* ShaderCache::MakeAndAddPixelShader("))
        header = (ROOT / "src/ShaderCache.h").read_text(encoding="utf-8")
        methods += publication_generation_methods(header)
        driver = r'''
#include "shader_publication_fixture.h"
METHODS
int main() {
    for (bool vertex : {false, true}) {
        testDevice.Reset();
        {
        ShaderCache cache;
        RE::BSShader shader;
        const auto publish = [&](uint32_t descriptor, std::optional<uint64_t> generation = {}) -> const void* {
            if (vertex) return cache.MakeAndAddVertexShader(shader, descriptor, generation);
            return cache.MakeAndAddPixelShader(shader, descriptor, generation);
        };
        // Both candidates must own a driver shader before either can win publication.
        std::barrier<> created{2};
        testDevice.afterCreate = [&] { created.arrive_and_wait(); };
        const void* workerResult = nullptr;
        std::thread worker([&] { workerResult = publish(7); });
        const void* drawResult = publish(7);
        worker.join();
        testDevice.afterCreate = {};
        assert(drawResult && drawResult == workerResult);
        assert(testDevice.creates == 2 && resource.named == 2 && resource.releases == 1 && resource.live == 1);
        assert(cache.graphicsShaderRevision == 0);
        const auto* winner = vertex ? cache.vertexShaders[0].at(7)->shader : cache.pixelShaders[0].at(7)->shader;
        assert(winner->references == 1 && winner->releases == 0);
        assert(testDevice.resources[0].get() != testDevice.resources[1].get());
        const auto expectedName = vertex ? "ShaderCache::Vertex 0:7" : "ShaderCache::Pixel 0:7";
        for (const auto& candidate : testDevice.resources) {
            assert(candidate->name == expectedName);
            assert(candidate->references == (candidate.get() == winner ? 1u : 0u));
            assert(candidate->releases == (candidate.get() == winner ? 0u : 1u));
        }
        assert(publish(7) == drawResult && testDevice.creates == 3 && resource.releases == 2);
        assert(winner->references == 1 && winner->releases == 0);
        assert(!publish(7, 0) && !publish(8, 0) && testDevice.creates == 3);
        failCompile = true;
        assert(!publish(8) && testDevice.creates == 3);
        failCompile = false;
        if (!vertex) {
            failPixelReflection = true;
            assert(!publish(8) && testDevice.creates == 3 && !cache.pixelShaders[0].contains(8));
            failPixelReflection = false;
        }
        testDevice.fail = true;
        assert(!publish(8) && testDevice.creates == 4 && resource.named == 3);
        assert(resource.releases == 2 && resource.live == 1 && testDevice.resources.size() == 3);
        testDevice.fail = false;
        assert(publish(8) && testDevice.creates == 5 && resource.named == 4 && resource.releases == 2 && resource.live == 2);
        const auto previousGeneration = cache.compilationSet.LiveGeneration(RE::BSShader::Type::Water);
        testDevice.afterCreate = [&] {
            // Driver work must not hold either publication mutex.
            std::thread lockProbe([&] {
                assert(cache.vertexShadersMutex.try_lock());
                cache.vertexShadersMutex.unlock();
                assert(cache.pixelShadersMutex.try_lock());
                cache.pixelShadersMutex.unlock();
            });
            lockProbe.join();
            cache.compilationSet.typeEpochs[0].fetch_add(1);
        };
        assert(!publish(9, previousGeneration));
        testDevice.afterCreate = {};
        assert(testDevice.creates == 6 && resource.releases == 3 && resource.live == 2 && resource.named == 5);
        assert(!publish(7, previousGeneration) && !publish(8, previousGeneration));
        assert(testDevice.creates == 6 && winner->references == 1 && winner->releases == 0);
        }
        assert(resource.releases == 5 && resource.live == 0);
        testDevice.Reset();

        for (bool scoped : {false, true}) {
            for (bool afterCreation : {false, true}) {
                ShaderCache cache;
                RE::BSShader shader;
                const auto publish = [&]() -> const void* {
                    if (vertex) return cache.MakeAndAddVertexShader(shader, 9);
                    return cache.MakeAndAddPixelShader(shader, 9);
                };
                std::latch reached{1}, resume{1};
                auto& hook = afterCreation ? testDevice.afterCreate : afterCompile;
                hook = [&] { reached.count_down(); resume.wait(); };
                const void* result = nullptr;
                std::thread delayed([&] { result = publish(); });
                reached.wait();
                if (scoped)
                    cache.compilationSet.typeEpochs[0].fetch_add(1);
                else
                    cache.compilationSet.generation.fetch_add(1);
                resume.count_down();
                delayed.join();
                hook = {};
                assert(!result && cache.vertexShaders[0].empty() && cache.pixelShaders[0].empty());
                const unsigned staleCreates = afterCreation ? 1u : 0u;
                assert(testDevice.creates == staleCreates && resource.named == staleCreates);
                assert(resource.releases == staleCreates && resource.live == 0);
                if (afterCreation) {
                    assert(testDevice.resources.front()->references == 0);
                    assert(testDevice.resources.front()->releases == 1);
                }
                assert(publish() && testDevice.creates == staleCreates + 1);
                auto* current = vertex ? cache.vertexShaders[0].at(9)->shader : cache.pixelShaders[0].at(9)->shader;
                assert(current->references == 1 && current->releases == 0);
                assert(resource.live == 1);
                cache.ReleaseResources();
                assert(resource.live == 0 && resource.releases == staleCreates + 1);
                testDevice.Reset();
            }
        }
    }
}
'''.replace("METHODS", methods)
        result = compile_fixture(driver)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_graphics_revision_invalidation_coverage(self):
        source = (ROOT / "src/ShaderCache.cpp").read_text(encoding="utf-8")
        for signature in ("void ShaderCache::Clear(ClearReason", "void ShaderCache::Clear(RE::BSShader::Type"):
            with self.subTest(signature=signature):
                self.assertIn("graphicsShaderRevision.fetch_add(1, std::memory_order_release)", block(source, signature))

    def test_paired_shader_readiness(self):
        source = (ROOT / "src/Features/GrassOptimizations/GrassBucketRenderer.cpp").read_text(encoding="utf-8")
        method = block(source, "bool GrassBucketRenderer::Impl::PrepareDrawShaders(")
        header = (ROOT / "src/ShaderCache.h").read_text(encoding="utf-8")
        descriptors = header[header.index("enum class GrassShaderTechniques"):header.index("enum class ParticleShaderTechniques")]
        driver = r'''
#include <array>
#include <cassert>
#include <cstdint>
#include <stdexcept>
struct ID3D11VertexShader {};
struct ID3D11PixelShader {};
namespace RE { struct BSShader { enum class Type { Grass }; }; }
template<class T> struct Retained { T* value = nullptr; explicit operator bool() const { return value != nullptr; } };
namespace SIE {
struct ShaderCache {
    static constexpr uint32_t GetCharacterCategoryFlag(RE::BSShader::Type) { return 0x200; }
    DESCRIPTORS
    struct Vertex { ID3D11VertexShader* shader; };
    struct Pixel { ID3D11PixelShader* shader; };
    std::array<ID3D11VertexShader, 2> vertexObjects;
    std::array<ID3D11PixelShader, 8> pixelObjects;
    std::array<Vertex, 2> vertices;
    std::array<Pixel, 8> pixels;
    uint64_t revision = 0;
    uint64_t GetGraphicsShaderRevision() const { return revision; }
    unsigned mutateAt = 0;
    unsigned calls = 0;
    uint32_t lastCollisionFlag = 0;
    int missing = -1;
    unsigned throwAt = 0;
    ShaderCache() {
        for (unsigned i = 0; i < vertices.size(); ++i) vertices[i].shader = &vertexObjects[i];
        for (unsigned i = 0; i < pixels.size(); ++i) pixels[i].shader = &pixelObjects[i];
    }
    Retained<ID3D11VertexShader> RetainVertexShader(RE::BSShader&, uint32_t descriptor) {
        assert((descriptor & ~(8u | 0x400u | 0x800u)) == 0);
        lastCollisionFlag = descriptor & 0xC00u;
        const auto index = (descriptor & 8u) ? 1 : 0;
        ++calls;
        if (calls == mutateAt) ++revision;
        if (calls == throwAt) throw std::runtime_error("Injected shader-cache failure");
        return {missing == index ? nullptr : vertices[index].shader};
    }
    Retained<ID3D11PixelShader> RetainPixelShader(RE::BSShader&, uint32_t descriptor) {
        assert((descriptor & ~(8u | 0x10000u | 0x200u)) == 0);
        const auto index = ((descriptor & 8) ? 4 : 0) + ((descriptor & 0x10000) ? 2 : 0) + ((descriptor & 0x200) ? 1 : 0);
        ++calls;
        if (calls == mutateAt) ++revision;
        if (calls == throwAt) throw std::runtime_error("Injected shader-cache failure");
        return {missing == index + 2 ? nullptr : pixels[index].shader};
    }
};
}
namespace globals { SIE::ShaderCache* shaderCache; }
class GrassBucketRenderer {
public:
    struct Impl {
        RE::BSShader native;
        RE::BSShader* currentNativeShader = &native;
        bool drawShadersChecked = false, drawShadersReady = false;
        uint64_t drawShaderRevision = 0;
        uint32_t drawCollisionFlag = 0;
        bool frameCollisionEnabled = true, frameCollisionBasic = false;
        std::array<Retained<ID3D11VertexShader>, 2> drawVertexShaders;
        std::array<Retained<ID3D11PixelShader>, 8> drawPixelShaders;
        bool PrepareDrawShaders();
    };
};
METHOD
int main() {
    {
        SIE::ShaderCache cache;
        globals::shaderCache = &cache;
        GrassBucketRenderer::Impl renderer;
        assert(renderer.PrepareDrawShaders() && cache.calls == 10);
        renderer.frameCollisionEnabled = false;
        renderer.drawShadersChecked = false;
        assert(renderer.PrepareDrawShaders() && cache.calls == 20 && cache.lastCollisionFlag == 0x400);
        renderer.drawShadersChecked = false;
        assert(renderer.PrepareDrawShaders() && cache.calls == 20);
        renderer.frameCollisionEnabled = true;
        renderer.drawShadersChecked = false;
        assert(renderer.PrepareDrawShaders() && cache.calls == 30 && cache.lastCollisionFlag == 0);
        renderer.frameCollisionBasic = true;
        renderer.drawShadersChecked = false;
        assert(renderer.PrepareDrawShaders() && cache.calls == 40 && cache.lastCollisionFlag == 0x800);
        renderer.drawShadersChecked = false;
        assert(renderer.PrepareDrawShaders() && cache.calls == 40);
        renderer.frameCollisionEnabled = false;
        renderer.drawShadersChecked = false;
        assert(renderer.PrepareDrawShaders() && cache.calls == 50 && cache.lastCollisionFlag == 0x400);
    }
    for (unsigned failure = 1; failure <= 10; ++failure) {
        SIE::ShaderCache cache;
        globals::shaderCache = &cache;
        cache.throwAt = failure;
        GrassBucketRenderer::Impl renderer;
        bool threw = false;
        try { renderer.PrepareDrawShaders(); } catch (const std::runtime_error&) { threw = true; }
        assert(threw && !renderer.drawShadersReady);
        cache.throwAt = 0;
        renderer.drawShadersChecked = false;
        assert(renderer.PrepareDrawShaders());
        ++cache.revision;
        renderer.drawShadersChecked = false;
        cache.throwAt = cache.calls + failure;
        threw = false;
        try { renderer.PrepareDrawShaders(); } catch (const std::runtime_error&) { threw = true; }
        assert(threw && !renderer.drawShadersReady);
    }
    for (int missing = -1; missing < 10; ++missing) {
        SIE::ShaderCache cache;
        globals::shaderCache = &cache;
        cache.missing = missing;
        GrassBucketRenderer::Impl renderer;
        assert(renderer.PrepareDrawShaders() == (missing == -1));
        assert(cache.calls == 10);
        cache.missing = -1;
        assert(renderer.PrepareDrawShaders() == (missing == -1));
        assert(cache.calls == 10);
        renderer.drawShadersChecked = false;
        assert(renderer.PrepareDrawShaders());
        const auto calls = cache.calls;
        assert(calls == (missing == -1 ? 10u : 20u));
        for (unsigned i = 0; i < cache.vertices.size(); ++i) assert(renderer.drawVertexShaders[i].value == &cache.vertexObjects[i]);
        for (unsigned i = 0; i < cache.pixels.size(); ++i) assert(renderer.drawPixelShaders[i].value == &cache.pixelObjects[i]);
        cache.missing = 0;
        renderer.drawShadersChecked = false;
        assert(renderer.PrepareDrawShaders() && cache.calls == calls);
        ++cache.revision;
        assert(renderer.PrepareDrawShaders() && cache.calls == calls);
        renderer.drawShadersChecked = false;
        assert(!renderer.PrepareDrawShaders() && cache.calls == calls + 10);
        cache.missing = -1;
        renderer.drawShadersChecked = false;
        assert(renderer.PrepareDrawShaders() && cache.calls == calls + 20);
    }
    for (unsigned mutation = 1; mutation <= 10; ++mutation) {
        SIE::ShaderCache cache;
        globals::shaderCache = &cache;
        cache.mutateAt = mutation;
        GrassBucketRenderer::Impl renderer;
        assert(!renderer.PrepareDrawShaders());
        renderer.drawShadersChecked = false;
        assert(renderer.PrepareDrawShaders());
    }
}
'''.replace("METHOD", method).replace("DESCRIPTORS", descriptors)
        result = compile_fixture(driver)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_collision_diagnostic_failure_without_heap(self):
        source = (ROOT / "src/Features/GrassCollision.cpp").read_text(encoding="utf-8")
        method = block(source, "void GrassCollision::RecordDiagnosticsFailure(")
        driver = r'''
#include <array>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>
#include <new>
bool failAllocation = false;
void* operator new(std::size_t size) {
    if (failAllocation) throw std::bad_alloc{};
    if (void* value = std::malloc(size ? size : 1)) return value;
    throw std::bad_alloc{};
}
void operator delete(void* value) noexcept { std::free(value); }
void operator delete(void* value, std::size_t) noexcept { std::free(value); }
struct GrassCollision {
    std::atomic_bool diagnosticsFailed{false};
    std::mutex diagnosticsMutex;
    std::array<char, 512> diagnosticsError{};
    void RecordDiagnosticsFailure(const char*, const std::exception&) noexcept;
};
METHOD
struct Failure : std::exception {
    const char* text;
    explicit Failure(const char* value) : text(value) {}
    const char* what() const noexcept override { return text; }
};
int main() {
    GrassCollision collision;
    const Failure shortError("readback failed");
    std::array<char, 1024> longMessage;
    longMessage.fill('x');
    longMessage.back() = 0;
    const Failure longError(longMessage.data());
    failAllocation = true;
    collision.RecordDiagnosticsFailure("field observations", shortError);
    assert(collision.diagnosticsFailed.load());
    assert(std::strcmp(collision.diagnosticsError.data(), "field observations: readback failed") == 0);
    collision.RecordDiagnosticsFailure("draw bindings", longError);
    assert(std::strncmp(collision.diagnosticsError.data(), "draw bindings: ", 15) == 0);
    assert(std::strlen(collision.diagnosticsError.data()) == collision.diagnosticsError.size() - 1);
    failAllocation = false;
}
'''.replace("METHOD", method)
        result = compile_fixture(driver, devbench=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_production_setup_and_draw(self):
        source = (ROOT / "src/Features/GrassOptimizations/GrassBucketRenderer.cpp").read_text(encoding="utf-8")
        for devbench in (False, True):
            with self.subTest(devbench=devbench):
                result = run_fixture(source, devbench)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
