# Shader Development Workflow

## Quick Reference

```bash
# Fast shader-only deployment (recommended for dev iteration)
cmake --build build/ALL-WITH-AUTO-DEPLOYMENT --target COPY_SHADERS

# Full deployment (DLL + tests + shaders)
cmake --build build/ALL-WITH-AUTO-DEPLOYMENT --target DEPLOY_ALL

# Prove an HLSL refactor changed no compiled bytecode
pwsh tools/verify-shader-refactor.ps1 package/Shaders/Foo.hlsl

# Runtime A/B for expected bytecode divergence
# See docs/development/shader-runtime-ab.md
exec(open(r"<repo>/tools/taa-renderdoc-ab.py").read())

# Compile only shaders affected by working-tree changes
cmake --build ./build/ALL --target validate_changed

# Build raw SE and VR shader-cache archives for release assembly
python tools/build-shader-cache.py --runtime both --package
```

## Prebuilt shader cache

Use `tools/build-shader-cache.py` for release caches. The authoritative
prerequisites, exact local and CI commands, version/update rules, validation
gates, recovery procedures, scope boundary, and AI-agent instructions are in
the [Prebuilt Shader Cache Runbook](./prebuilt-shader-cache.md).

## Terrain preparation recording exports

Terrain preparation follows the global Shader Cache async setting, which
defaults to enabled. Async preparation uses the existing compiler pool and
publishes complete terrain bundles at frame boundaries. Native draws remain
available while preparation runs. Disabling global async selects synchronous
terrain preparation and stops speculative prewarming. Required native
reverse-depth shaders retain their existing synchronous policy.

Preparation obeys the native-rendering availability gates. Disabling
rendering or entering save/load cancels remaining stages and discards the
old result; a compiler call already running finishes first. Unsupported or
failed decal variants retain footprint protection without failing unrelated
terrain bundles. A temporarily pending decal resumes automatically when
shader preparation finishes. If its ground already moved in the current
frame, the decal is suppressed until that protection can take effect.

Export terrain permutations from a saved profiler/stutter JSONL recording:

```bash
python tools/export-terrain-prewarm.py recording.jsonl TerrainTessellationPrewarm.json
```

Place the exported file under
`Data/SKSE/Plugins/CommunityShaders/TerrainTessellationPrewarm.json` in the
test mod. The exporter reads both frame preparation records and asynchronous
`shader_job` inputs. It preserves exact macro identities, deduplicates
requests, rejects malformed or oversized input, and never overwrites an
existing export. Incomplete metadata is reported and skipped. An absent
manifest leaves on-demand preparation available.

The same exports can supply the release builder's optional
`--terrain-prewarm` input after collection is complete. Its
[terrain inventory contract](prebuilt-shader-cache.md#collected-terrain-tessellation-variants)
covers production flags, hull/domain stages, both Reverse Z conventions
and managed FOMOD packaging. Exporting or validating the inventory does
not compile it.

With global async enabled, preparation automatically warms at most 256
recorded stage permutations from current terrain sources, using the existing
verified disk cache. One speculative stage is scheduled at a time; demanded
terrain bundles take priority, and ready bundles remain usable while
prewarming continues. Runtime and compiler-flag mismatches are skipped.
Recorded objects are never bound to a draw; ordinary preparation validates
the complete current pipeline. Cache reuse must be enabled. Reload the
manifest by toggling the global async setting off and on, allowing a render
frame between changes. Disabling disk-cache reuse pauses prewarming;
enabling reuse resumes unfinished recorded stages. With async off,
demanded shaders still reuse valid cache entries without speculative
compilation.

Preparation itself does not require profiling. Its diagnostic clocks and
permutation recording retain the existing profiler-plus-recording gate.
Background timing shows preparation work and frame overlap; it is not added
to render-thread time. Compare cold and warm cache conditions separately.

## Startup shader coverage

Normal startup compilation uses the native shader tables plus the enabled
features' generated variants. It works without a prebuilt FOMOD cache:
missing compatible bytecode is compiled locally before the startup wait
finishes. Keep disk caching enabled for this path; explicitly selecting
background compilation drops unstarted speculative work.

Lighting prewarming shares True PBR's material pixel normalization with draw
lookup. Grass buckets prewarm both category layouts independently of neural
character rendering demand, plus the collision modes supported by the loaded
features. The supplementary inventory also warms runtime utility/world-map
combinations and volumetric compute stages. Volumetric wrappers remain
stable across render-size changes; dimensions are supplied separately.

Startup completion describes the queued inventory. New settings, changed
shader inputs or previously unseen material combinations can still require
later compilation. Reverse Z draw misses retain their synchronous
compatible-shader requirement; startup precompiles must not relax that
depth-safety contract.

The [portable request compendium](../../config/shader-cache-captures/README.md)
retains the collected SE/AE and VR release inputs. The first release cache
targets VR with Reverse Z off and on; SE/AE follows later. Startup preparation
changes no HLSL, macro definitions or cache ABI; matching existing cache
records remain compatible. The recorded inputs must still be explicitly
integrated and validated during a release-cache build.

## Startup compilation estimates

During initial startup, the compilation overlay shows elapsed time, a central
total-time estimate and a labelled range immediately. Compatible saved costs
are reused; a first run starts with reference costs and refines them as shaders
finish. The range is a heuristic, not a guaranteed completion window; its
upper end is not the predicted total.

`ShaderCompilationPriors.h` supplies relative costs from source-only timing
histories. Duplicate histories are removed and snapshots with the same
compiler, context and processor count contribute once. Robust per-stage
normalization separates configuration speed from category cost; a category
correction requires support from at least three configurations. Categories
with large configuration-dependent shifts retain structural defaults. The
reference stage scales apply only to supported categories and provide an
initial speed assumption, which local calibration replaces. Unobserved and
excluded categories keep their original structural defaults. Their measured
costs remain valid for their own work. Until directly measured, their costs
remain provisional; they neither teach nor borrow stage calibration. Stages
without any reference costs retain the original calibration policy.

Reference costs are not local measurements: they do not increment source
samples, increase learned fraction, establish calibration or enter saved
history. Reference-only estimates retain the broad heuristic range.
Compatible local history and new source measurements take precedence,
including when shaders or enabled features differ from the reference
configurations.

ETA uses separate shader family, stage and major Lighting technique costs,
worker capacity, and remaining work in active jobs. The estimate uses the
configured dispatch limit capped by remaining tasks, so the first dispatched
worker cannot inflate the prediction. Active jobs retain individual tail
estimates. Successful source compiles refine their own category; disk hits
and shared bytecode have separate costs. For eligible categories without
measurements, defaults adapt to the machine using the median
measured-to-default cost ratio from at least three eligible categories in
the same shader stage, each with at least three source samples. Each
category has equal weight, so a common expensive shader cannot dominate.
Direct category measurements take precedence. Compatible history can supply
these measurements on subsequent startups.

Calibration requires direct measurements or a calibrated stage model to
support at least half the remaining cost, rather than a fixed number of
completed shaders. Calibration is diagnostic and never hides the initial
prediction. Inferred stage costs retain the wider range; cache hits,
failures and stale compiler contexts cannot teach source speed. Scheduling
priority and compiler options are unchanged. This is a heuristic adaptation,
not a fixed speedup factor; unusually different category costs can still
affect accuracy.

Startup timing priors are stored in `CSX-CompileTimeHistory.json` beside
`CSX.log`, using the runtime's discovered SKSE log directory. This optional
file survives restarts, shader-cache clears and mod replacement. The file is
read on startup without deleting or truncating it. When absent, timing
history starts with the new compilation measurements.

Changed timings are checkpointed as startup tasks complete, at most once
every five seconds, with a final flush at DataLoaded. Writes use atomic
replacement outside the compilation queue lock. A failed write retains the
previous file and remains pending for retry while startup is active. A
cache-only run leaves existing history unchanged. Compatible categories not
compiled in the current run are retained when other categories are updated.
Invalid or stale completions do not schedule writes. Checkpoint deadlines
are checked under the existing completion lock using its existing timestamp.

The compatibility key covers runtime, compiler identity, shader ABI/global
defines, compiler options, worker count and startup priority mode. Invalid
or incompatible history falls back to
initial estimates without deleting the file. The model and loaded priors
are released at DataLoaded before waiting for an active history writer.
The final flush drains before startup returns; a failed in-flight checkpoint
is retried during this flush. This also applies when background compilation
allows remaining startup tasks to continue.
There is no in-game timing learning, history I/O or ETA calculation;
gameplay keeps basic progress and elapsed-time reporting. Different CPU load
and changed shader sources can still affect startup ETA.

DevBench's `communityshaders.shader_api` snapshot includes
`snapshot.compilation.estimate`: elapsed and remaining milliseconds, heuristic
bounds, enabled/calibration status, learned fraction, source sample count and
worker capacity. The learned fraction counts directly measured costs;
inferred stage costs can enable calibration but do not increase that fraction.
Remaining values are available from the start, including while calibration
is pending. They are null when disabled, and zero when enabled but idle.
Observing an estimate never schedules compilation or writes timing history.

## Verifying refactors

Lighting pixel shaders use FXC's `/Od` policy in production. Conditional
early returns can produce X4000 even when every source path assigns the
return value. Handle this diagnostic in build validation rather than
rewriting shader control flow solely to silence it. The cache compiler
accepts X4000 only for successful `/Od` Lighting pixel compilations, keeps
raw diagnostics, and rejects new warnings except the established X1519
allowance and config baselines. Other shader families retain their existing
optimization policy and warning baselines.

Release shader validation separately checks Lighting pixel shaders with
`/O3`, debug defines stripped, no warning baselines, and zero accepted X4000
warnings. Other workflow callers can opt in with
`optimized-lighting-validation`; normal PR checks retain their compile cost.
This follows the build-validation approach in
[Open Shaders](https://github.com/alandtse/open-shaders/commit/6a769d60f4ebc3c314454a3fe36c354e92217c9a).
The validation outputs do not replace production cache outputs or change
runtime compiler flags. The native-backed compile identity suite checks
both modes across representative material, runtime and depth permutations.

`tools/verify-shader-refactor.ps1` (bash wrapper: `tools/verify-shader-refactor.sh`)
compiles a shader from a base git ref and from the working tree across the `VR`
x `HDR_OUTPUT` permutations, then compares the compiled DXBC bytecode. The base
ref's full include tree is materialized with `git archive`, so shared `.hlsli`
changes are compared against their base-ref versions instead of being masked by
working-tree headers.

-   **IDENTICAL** SHA-256 of the `.cso` means the compiled GPU program is
    byte-for-byte identical.
-   **DIFFERS** dumps `/Fc` assembly differences for review.

Exit codes: `0` all identical, `2` some differ, `1` compile error. By default,
the base is `merge-base(HEAD, <current branch upstream>)`. Pass
`-BaseRef <ref>` to compare against another ref. Requires `fxc.exe` from the
Windows SDK. The default sweep is
useful targeted coverage, not the full `.github/configs/shader-validation*.yaml`
matrix; pass `-Permutations` for feature-specific define combinations.

When a refactor intentionally changes compiled bytecode, validate the behavior
with the RenderDoc runtime A/B harness in `tools/taa-renderdoc-ab.py`. Capture
one frame, swap in baseline and candidate DXBC on that same frame, and judge the
candidate against the baseline noise floor. See
`docs/development/shader-runtime-ab.md` for the operator runbook and the
RenderDoc/upscaling caveats on this branch.

## Incremental Shader Validation

Validating the full shader suite recompiles thousands of variants per config,
which is slow for a small HLSL change. Incremental validation compiles only the
entry-point shaders that transitively `#include` a changed file, derived from an
include dependency graph. A leaf shader used by one entry point validates in
seconds; a shared `Common/*.hlsli` fans out to every shader that includes it.

### Local

```bash
# Compile only shaders affected by working-tree changes vs HEAD
cmake --build ./build/ALL --target validate_changed

# Override the config (defaults to Flatrim / shader-validation.yaml)
cmake -DVALIDATE_CHANGED_CONFIG=.github/configs/shader-validation-vr.yaml -S . -B build/ALL
cmake --build ./build/ALL --target validate_changed
```

The target depends on `prepare_shaders`, so the AIO shader tree is assembled
first. Both targets are available even with `AUTO_PLUGIN_DEPLOYMENT` and
`AIO_ZIP_TO_DIST` disabled. Staging does not build the game DLL; when
`BUILD_SHADER_TESTS` is enabled, it runs the shader unit tests first.
Under the hood it runs `tools/validate_changed_shaders.py`, which maps
changed `package/Shaders/**` and `features/**/Shaders/**` paths into the AIO
layout and passes them to `hlslkit-compile --changed-files`. Local use requires
Python and an `hlslkit-compile` version with `--changed-files` support on PATH.

### CI

The PR shader-validation job feeds the PR changed-file list from
`tj-actions/changed-files` into the same wrapper. Validation is narrowed only
when it is provably safe. These cases force a full run:

-   a validation config (`.github/configs/**`), CMake, or submodule change,
    because these can redefine the entry-point/define set;
-   a changed shader path outside the known shader roots;
-   push/release builds, which do not provide a PR change set.

`hlslkit` applies the same safety net independently: any changed path it cannot
find in the shader tree falls back to full validation. Preprocessor guards are
ignored when scanning `#include`s, so the affected set is always a conservative
superset.

## Overview

Two deployment targets for different workflows:

-   **`COPY_SHADERS`** - Fast shader-only deployment (seconds)
-   **`DEPLOY_ALL`** - Full build + tests + deployment (minutes)

### Requirements

-   Must have `AUTO_PLUGIN_DEPLOYMENT=ON` in your CMake preset
-   Must have `CommunityShadersOutputDir` environment variable set to your Skyrim directory

### Usage

#### Manual

```bash
# Fast iteration: Only copy changed shaders to game directory
cmake --build build/ALL-WITH-AUTO-DEPLOYMENT --target COPY_SHADERS

# Or in Visual Studio: Right-click "COPY_SHADERS" target -> Build

# Full deployment (same as running cmake --build with no target):
cmake --build build/ALL-WITH-AUTO-DEPLOYMENT --target DEPLOY_ALL
```

#### Automatic (VSCode)

You can configure VSCode to automatically deploy shaders when you save `.hlsl` or `.hlsli` files using the [RunOnSave](https://marketplace.visualstudio.com/items?itemName=emeraldwalk.RunOnSave) extension.

**See [VSCode Setup](../development/vscode-setup.md) for complete configuration instructions.**

### Prerequisites

1. Run `cmake --preset ALL-WITH-AUTO-DEPLOYMENT` at least once to create build directory
2. Set `CommunityShadersOutputDir` environment variable to your Skyrim `Data` directory
3. Ensure `AUTO_PLUGIN_DEPLOYMENT=ON` in your CMake preset

### What COPY_SHADERS does now

1. ✅ Transforms shaders from source layout → game layout (via AIO staging)
2. ✅ Copies only changed shader files (incremental robocopy)
3. ✅ Deploys to `$CommunityShadersOutputDir/Shaders`
4. ❌ Does NOT build the DLL
5. ❌ Does NOT run shader tests
6. ❌ Does NOT deploy non-shader files

### Target Comparison

| Target            | Builds DLL | Runs Tests | Copies Shaders | Use Case              |
| ----------------- | ---------- | ---------- | -------------- | --------------------- |
| `COPY_SHADERS`    | ❌         | ❌         | ✅             | Fast shader iteration |
| `DEPLOY_ALL`      | ✅         | ✅         | ✅             | Full deployment       |
| `prepare_shaders` | ❌         | ✅         | ✅ (AIO only)  | CI validation         |
