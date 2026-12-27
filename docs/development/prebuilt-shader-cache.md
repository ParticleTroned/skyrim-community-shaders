# Prebuilt Shader Cache Runbook

This is the authoritative maintainer and AI-agent procedure for building,
updating, validating, and shipping CSX' prebuilt shader cache.
Use `tools/build-shader-cache.py` for cache generation and
`tools/build-fomod-package.py` for release AIO assembly. Do not assemble cache
blobs, metadata, or installer mappings by hand.

For compilation that must resume after laptop sleep, application closure
or reboot, use the [resumable release worker](resumable-release-worker.md).

The runtime log is `CSX.log` in the game's standard SKSE log directory.
`Plugin::LOG_NAME`, generated from `PLUGIN_LOG_NAME`, controls its basename;
the DLL, SKSE identity and settings directory remain `CommunityShaders`.
The shader-config generator can also discover `CommunityShaders.log` from
older builds when `CSX.log` is absent, or read an explicit `-LogFile` path.

## Purpose and scope

The cache distributes compiled DXBC for CSX' engine-managed
pixel, vertex, and compute shader permutations and standalone helper shaders.
It is not a GPU-driver cache,
so it is not tied to a particular GPU vendor. It is tied to all of the
following:

-   the SE/AE or VR shader runtime;
-   the explicit global and feature shader ABI contracts;
-   enabled feature states that affect compilation;
-   the shipped shader source and recursive includes;
-   compiler flags and the resolved stage, feature, descriptor, and custom defines;
-   the permutation inventory in the matching validation YAML.

`tools/standalone_shader_cache.py` adds helper requests using the existing
runtime keys, compiler flags and macro serialization. Its inventory covers
Dynamic Cubemaps, lighting, Basic/Advanced grass collision, grass culling, skylighting, terrain,
subsurface scattering, volumetric shadows, sharpening, deferred composition and shared
depth/menu helpers. SSGI includes all three resolutions and AO/GI resource
modes with temporal denoising and adaptive sampling both on and off in SE/AE
and VR. The cache holds both families regardless of the runtime's active GPU
resource profile; it does not allocate GI textures. VR defaults to AO-only
resources and SE/AE to full AO+GI resources. Resource changes take effect after
saving settings and restarting, including across render-target rebuilds. AO
effect presets retain the resource choice; Automatic respects an explicit
AO-only choice. Explicit GI presets request full resources. Matching cached
variants avoid HLSL compilation, but still require shader object creation.
The initial in-game resource setup also prepares this bounded AO/GI inventory
and both interior/exterior compositors in the disk cache, without creating
inactive GPU shader objects or GI textures. This can lengthen the first startup
without a compatible prebuilt cache. It runs once per session, not on resource
rebuilds or ordinary settings edits. Disabled cache reuse and experimental variants retain on-demand compilation.
Startup preparation skips disabled reuse, validates bytecode stage/model without
creating device shader objects, and retains the existing asynchronous persistence
policy. A write failure still leaves the normal compile-on-miss fallback. Screen-space
shadow coverage includes VR per-eye sample counts 1–128 and desktop counts
8–256 in steps of eight. Custom settings outside this inventory, experimental
SSGI variants, custom defines and developer shaders compile on demand.

Utility point-light shadow clipping geometry shaders are derived from the
filtered engine inventory, using the same admission rules as the native
paraboloid path. The helper inventory also covers grass batch culling and
the fullscreen, encoding, underwater-mask and VR periphery/submit shaders
used by upscaling. It excludes DevBench-only variants.
Both underwater depth-of-field fog-input stages are included for SE/AE and VR.

The builder derives active features from each cache's `Info.ini`, verifies
source/include content, and puts the additional records in the existing
managed pack. `standaloneInputs` in `PackManifest.json` records their source
and shader profile for offline compatibility and bytecode-stage validation.
All helper filenames retain the runtime's `.cso` suffix, including pixel,
vertex, geometry, hull and domain helpers; validators use the recorded
profile to check their DXBC stage and shader model 5.0.
Do not relabel these files or substitute the engine descriptor-key scheme.

### Portable collected requests

The [portable request compendium](../../config/shader-cache-captures/README.md)
retains production compiler inputs for SE/AE and VR without private capture
metadata. It includes both collected depth conditions in one depth-neutral
inventory per runtime. The first release shader-cache FOMOD covers VR with
Reverse Z off and on, built from the same frozen source and production policy.
The retained SE/AE inventory is available for a later release-cache build.

These files supplement the normal validation YAML and helper inventory. Pass
`--capture-manifest config/shader-cache-captures/VR.json` for a VR release build
and `--both-depth-conventions` to include both depth modes. They are not terrain
prewarm exports. The builder merges their exact compiler identities through
canonical compilation and manifest validation. Collection alone does not
establish a compiled or packaged permutation. See the compendium
[build commands](../../config/shader-cache-captures/README.md#build-on-another-windows-machine)
for a VR-only cache and standalone FOMOD.

Native startup preparation changes when existing inputs are requested. It
leaves HLSL, compiler macros and cache compatibility unchanged, so matching
existing cache records remain usable. Keep startup/runtime verification
separate from release-cache completeness.

### Collected terrain tessellation variants

The release builder accepts the version-one JSON manifests produced by
`tools/export-terrain-prewarm.py`. Add `--terrain-prewarm <manifest.json>`
once per export; overlapping requests are deduplicated by the runtime macro
identity without modifying the exports or reordering duplicate macro names.
Terrain vertex, hull and domain stages retain their recorded
entry points, production compiler flags and ordered macro definitions.
Debug and unsupported compiler policies fail before compilation. Inputs
are bounded to 64 manifests, 1 MiB and 256 records per manifest, and 4096
unique records across exports. The complete standalone pack inventory has a
4096-task limit across both depth conventions, including existing helpers.
The builder checks that combined limit, source availability, compiler flags
and the Windows command-length limit before launching FXC. Duplicate JSON
fields are rejected rather than silently selecting one compiler input.

The builder selects SE/AE or VR records from their `VR` macro and includes
them only when Terrain Tessellation is loaded in that cache profile.
It projects the selected depth convention by removing recorded
`REVERSE_Z` definitions and adding the runtime value for the on condition:
empty for terrain Lighting stages and `1` for terrain Utility stages.
All other recorded macros are preserved. `--both-depth-conventions`
therefore includes both depth variants of each collected stage, even when
collection used only one depth convention. This does not invent missing
material, culling or runtime permutations; uncollected inputs retain the
runtime compile-on-miss path. Each build reports its selected terrain
stage count before compilation.

After collection is complete, the combined installer build uses:

```powershell
& $cachePython tools/build-shader-cache.py --runtime both --both-depth-conventions `
    --terrain-prewarm <first-export.json> --terrain-prewarm <second-export.json> --package
```

Do not run this command while still preparing the inventory. To check
exports without invoking FXC or packaging, load them with the same parser:

```powershell
& $cachePython -B -c "import sys; sys.path.insert(0, 'tools'); from terrain_shader_cache import load_manifests; print(len(load_manifests(sys.argv[1:])))" <first-export.json> <second-export.json>
```

Hull/domain records use the existing managed packs, manifests and resume
checkpoints. The FOMOD choices are No prebuilt shader cache, Skyrim SE/AE
and Skyrim VR, in that order. Each runtime choice installs one managed
cache containing both depth conventions when built with the command above;
there is no separate Reverse Z installer choice. No runtime prewarm JSON
is needed to consume the compiled records. Use the normal FOMOD assembler
after cache validation; do not copy loose stage blobs into the installer.
The hosted release cache workflow also selects both depth conventions.

### Additional captured compiler inputs

`--capture-manifest <file.json>` accepts a version-one production inventory
with `runtime`, `engine` and `standalone` arrays. Requests retain source,
profile, entry and ordered macro pairs; standalone requests also declare
production compiler flags. Developer compiler macros are rejected. Preserve
the source logs and convert their recorded inputs before building.

The builder projects both selected depth modes, reuses existing helper tasks
and separates colliding engine descriptors into additional compile batches.
Distinct macro identities remain records in the existing managed packs,
allowing startup and later draw variants in one installable cache. Inputs
are bounded and runtime-specific; SE captures are not imported into VR.

### Engine stage normalization

Effect stage normalization uses `ShaderCache::EffectVertexIgnoredFlags` and
`EffectPixelIgnoredFlags` for both startup and draw lookups. The cache builder
reads those masks and their macro mapping from the runtime source, removing
irrelevant flags before deduplicating captured entries. It rejects aliases
whose remaining compiler inputs disagree. Keep native material setup and
uploaded runtime descriptors intact when changing compile-key masks, and
verify identical stage bytecode, including signatures and bindings.

Both bundled profiles default to Reverse Z off. When explicitly enabled,
engine shaders use the feature factory's empty `REVERSE_Z` value, except Utility shaders,
which use `REVERSE_Z=1`. Standalone helpers also use `REVERSE_Z=1`; the VR
inventory includes the native occluder and hidden-area-mask adapters. These values must match
the runtime exactly. A different boot depth convention uses separate cache
identities and compiles missing entries on demand.

These entries increase offline compilation, package size and cache indexing.
They avoid matching runtime compilations; they do not change shader rendering
work or guarantee a frame-rate improvement. Existing archives without a
standalone inventory remain supported. Measure archive size, cache load cost
and first-use behavior before release.

Exact-input helpers that do not consume Reverse Z macros share one compiled
record across both depth modes. The depth validator permits this only for
helpers declared with an exact input contract in the canonical inventory;
engine and other standalone identities must remain depth-specific.

The default `shipped` release profile:

-   merges `package/Shaders` and feature `Shaders` trees;
-   excludes every `Tests` directory;
-   mirrors the AIO hidden-feature contract for SE and retains the mandatory
    exclusion of legacy `Wetness Effects` sources, metadata and
    `WETNESS_EFFECTS` in both runtimes;
-   enables `UNIFIED_WATER` globally;
-   defaults Reverse Z compiler inputs to off for every cache profile,
    independently of the loaded feature's metadata and shader ABI;
-   removes captured global occurrences of file-scoped defines before enabling
    `WETTERNESS` only for `Lighting.hlsl`, `Water.hlsl` and `RunGrass.hlsl`;
-   removes obsolete captured `VANILLA_FRESNEL` and `HDR_OUTPUT` defines;
-   omits the VR feature metadata from an SE cache;
-   compiles release bytecode using the runtime's family policy, without
    developer/debug defines.

Engine shaders use FXC `/Ges` and `/Vd` under the default production
configuration in SE/AE and VR. Lighting pixel shaders use `/Od`; other engine
stages use `/O3`. The driver still optimizes the resulting bytecode.
Standalone helpers retain their own runtime flags. Developer/RenderDoc,
partial-precision and avoid-flow-control overrides retain their existing
runtime policies.

The compiler adapter selects this policy on the first invocation. The
manifest includes its `opt=skip;` tag before the macro digest, so old `/O3`
Lighting records miss without invalidating unaffected runtime cache entries.
The resumable worker also binds checkpoints to the policy implementation.
Do not regenerate manifests over older bytecode to adopt a new policy;
recompile through the canonical builder or resume worker first. Faster FXC
compilation does not establish a GPU performance gain: qualify resulting
bytecode and recurring frame cost on the target runtimes before shipping.

The builder applies profile-wide feature defines to compiler-consumed stage
lists, including captures without shared YAML aliases. Utility retains its
runtime exception because it does not consume the feature-macro list.
Nested captured defines are retained without adding duplicate profile
entries. Profile-owned macros replace captured values and source scopes;
top-level define metadata alone does not supply compiler inputs.

Lighting vertex and pixel stages include `CS_SKIN` when Skin is loaded,
with an empty macro value in packaged compiler tasks. The validation YAML
must list it in both compiler-consumed stage lists. Profiles that disable
Skin remove it; other shader families do not receive it.

`SE` names the shared desktop shader cache for both Special Edition and
Anniversary Edition. AE uses the SE permutation inventory and cache slot; VR
uses its own inventory and `VR` compile state. Shared HLSL/include changes
require rebuilding both caches; desktop-only shader changes require rebuilding
the SE/AE cache. The compatibility and recovery rules below apply to all three
game runtimes.

Every shipped SE/AE and VR build compiles one input per selected depth
convention into a managed `ShaderCache`. Built-in Water Horizon support is
part of the core shader sources and requires no compatibility variant.

Named tester profiles are opt-in. Omitting `--profile` always selects
`shipped`; release workflows and existing maintainer commands therefore keep
their current behavior.

Both `shipped` and `patka` default to Reverse Z off, matching the runtime and
bundled presets. Use `--reverse-z` only to build a cache for an enabled
Reverse Z boot setting; `--no-reverse-z` selects off explicitly. The feature
remains loaded in `Info.ini` in either case because its shader ABI still
participates in cache identity. Enabled permutations retain the runtime's
distinct Utility macro value. A cache compiled for the opposite boot setting
misses across most shader families and causes a large first-use compilation.

Use `--both-depth-conventions` to bundle Reverse Z off and on in one managed
cache. With the default shipped profile this includes the True PBR + Detail
Maps permutations and standalone shaders for each depth setting. For example:

```powershell
& $cachePython tools/build-shader-cache.py --runtime VR --both-depth-conventions --package
```

This option is mutually exclusive with `--reverse-z` and `--no-reverse-z`.
It retains the selected profile's feature exclusions and runs the full
compiler workload for each depth setting, increasing generation time and cache size. Runtime
selection continues to use the existing exact compile identities. Other
feature inputs must match the installed configuration for a cache hit.

The builder removes the five debug-profile defines itself. Do not replace that
filter with hlslkit's `--strip-debug-defines`: the pinned implementation also
injects `D3DCOMPILE_AVOID_FLOW_CONTROL`, which does not match the default
runtime compile state.

Generated inventories may include `captured_shader_variants`, written by
`.github/configs/generate-shader-configs.ps1`. The builder verifies that exact
number of entries before compiling so a truncated capture cannot be packaged.
When shader lookup keys are consolidated after capture, retain that source
count and set `normalized_shader_variants` to the resulting unique entry
count. The builder validates this normalized count and requires it to be
positive and no greater than the captured count. Normalization must preserve
all source requests through equivalent keys and defines; it is not a new
runtime capture. Regenerating from a fresh capture replaces this metadata.
Lighting pixel inventories omit the specular, soft, rim and back lighting bits
outside LOD techniques, matching `State::ModifyShaderLookup`; these flags
remain available to shaders through the per-draw descriptor. Rebuild both
runtime caches when changing this mapping.
The builder also pairs every captured deferred pixel permutation with its
Neural Rendering category-output variant for Lighting, Grass, DistantTree,
Sky and Effect. It reads the reserved descriptor bits from
`ShaderCache::GetCharacterCategoryFlag` and scopes `CHARACTER_CATEGORY` to
those additional pixel entries. Both layouts remain available when Neural
Rendering is disabled or enabled. The overlay applies to SE/AE and VR,
preserves captured-count metadata, and rejects conflicting descriptor or
macro inputs. Rebuild the cache after changing the supported category layout;
a new trace is unnecessary when its base permutations are already captured.

When Detail Maps is loaded, eligible Lighting pixels also receive matching
`DETAIL_MAPS` variants. The builder reads the runtime's eligibility mask and
techniques from `DetailMapsPolicy.h`, including its forward-enabled startup
prewarm path, and rejects unsupported policy changes. These entries combine
with forward/deferred rendering and category layouts. The shared inventory
also includes unskinned eye, hair and decal pixel variants for both SE/AE and VR.
Captured provenance and vertex entries remain unchanged.
When startup precompilation is enabled, it applies the Detail Maps eligibility policy
to generated True PBR permutations when the feature and content directories
are available. These combinations use the boot-selected depth convention,
including Reverse Z. Background-only compilation retains its on-demand behavior.

Both bundled profiles apply `PBR_GRASS=1` and the empty
`GRASS_OPTIMIZATIONS` macro to RunGrass vertex and pixel stages only. Macro
values must match the native factory: empty `PBR_GRASS` is a different cache
identity from `PBR_GRASS=1`, even when both enable the same conditional code.
The SE release build then adds the small, reviewed
`CROSS_MODLIST_SHADER_VARIANTS` overlay. It contains RunGrass permutations
observed on SE which a single clean modlist may not exercise; the overlay
itself is not applied to VR or named profiles.
The VR inventory separately includes observed grass, utility, lighting and
volumetric-compute requests that were absent from the earlier capture.

The compiler-identity tests also compare generated SE macro tasks with
preserved runtime requests and verify that non-shipped conditional includes
cannot enter the source hash. Pack integrity and matching top-level metadata
alone do not prove that the runtime can reuse individual records.
Trace/debug logging selects
the separate developer cache, so release-cache reuse must be tested at Info
level or above.

The shipped cache covers the declared `Util::CompileShader` helper inventory
above, the grass instance signature, and the VR in-scene overlay shaders.
The latter use their native compiler flags and exact-input contracts. Other
feature-specific requests and direct `D3DCompile*` paths remain outside that
inventory.
`Util::CompileShader` persists successful runtime compilations for later
reuse, using the existing optimized/developer managed lanes or the loose
cache when no managed layout is installed. Its identity includes the source
and includes, actual macros, target, entry point, compiler flags and ABI.
A partial managed installation never falls back to loose persistence.

Standalone reuse respects disk-cache holds and the skip-unchanged setting.
Source changes or rejected cached bytecode fall back to compilation; cache
transitions prevent stale writes. Loose cache reads reject invalid DXBC
headers and size mismatches. Writes use atomic replacement; a failed
replacement retains the previous file and does not publish a new manifest
entry. Compilation and D3D object creation keep separate timing counters. Direct `D3DCompile*` callers remain uncached.
Adding standalone shaders to the shipped inventory still requires a complete,
declared permutation inventory.

For grass, this separate path covers `GrassCullingCS`, its DevBench
`GRASS_DIAGNOSTICS=1` variant, `GrassDepthCS`, and
`GrassInstanceSignatureVS`. Scene Hi-Z uses `BuildDepthCS`, `ReduceDepthCS`,
and `TestBoundsCS`; DevBench additionally compiles its clipping/refinement
A/B, polygon-baseline and diagnostic variants. Production excludes these
DevBench variants. Setup warms these shaders in memory; `Util::CompileShader` callers can
reuse their runtime-generated records on later launches. The offline builder
packages the default `GrassCullingCS` request; the remaining grass and Hi-Z
helpers stay on demand. Keep their HLSL and includes in the
AIO and validate them through `GrassBatchShader` and the Hi-Z shader suite.
The existing standalone upscaling and foveated validation inventories likewise
prove compilation, not inclusion in the managed cache pack.

Do not promise users that every possible HLSL compilation is eliminated.
The supported claim is that matching engine-managed permutations can load from
the supplied cache.

## Files that define the contract

| Concern                                         | Source of truth                                     |
| ----------------------------------------------- | --------------------------------------------------- |
| Local build, staging, validation, and packaging | `tools/build-shader-cache.py`                       |
| Named cache profiles                            | `CACHE_PROFILES` in `tools/build-shader-cache.py`   |
| Python dependencies and pinned hlslkit revision | `tools/shader-cache-requirements.txt`               |
| SE permutation inventory                        | `.github/configs/shader-validation.yaml`            |
| VR permutation inventory                        | `.github/configs/shader-validation-vr.yaml`         |
| Runtime content digest                          | `src/Utils/ContentHash.h` and `src/ShaderCache.cpp` |
| Runtime macro serialization                     | `src/Utils/ShaderDefines.h`                         |
| Offline compiler adapter                        | `tools/shader_cache_compile.py`                     |
| Offline compile-input manifest                  | `tools/shader_cache_manifest.py`                    |
| DXBC container and shader-stage validation      | `tools/shader_bytecode.py`                          |
| Runtime manifest schema and atomic persistence  | `src/Utils/ShaderCacheManifest.h`                   |
| Managed A/B pack format and runtime store       | `src/Utils/ShaderCachePack.*`                       |
| External compatibility ABI                      | `include/VRAPI/CSshadercompatibilityapi.h`          |
| Offline compatibility variants                  | `config/shader-compatibility-variants.json`         |
| Plugin versions written to `Info.ini`           | `CMakePresets.json` and `version/local-build.json`  |
| Feature versions written to `Info.ini`          | `features/*/Shaders/Features/*.ini`                 |
| Standalone/reusable cache CI                    | `.github/workflows/shader-cache.yaml`               |
| Managed-cache FOMOD assembly                    | `tools/build-fomod-package.py`                      |
| Release integration                             | `.github/workflows/release-build.yaml`              |

The source-closure algorithm exists in C++ and in pinned hlslkit. The
repository's `shader_cache_manifest.py` adds the resolved compiler macros and
writes schema 2 manifests; hlslkit's schema 1 writer is not used for shipping.
Treat source hashing, macro serialization, and digest composition as one
cross-language contract.

The runtime captures the exact macro array before cache lookup and passes that
same array to `D3DCompileFromFile`. Canonical macro encoding sorts by name,
preserves the order of conflicting values, and removes identical neighbors.
Each name and value is prefixed by its UTF-8 byte length and a colon; empty
and null values both encode as `0:`. Lengths preserve boundaries even when a
value contains spaces, colons, or equals signs. Diagnostic macro text keeps
its readable `NAME[=VALUE] ` format. In-memory keys use the encoded form, and
completion publishes under the key captured before compilation. The pack
compile-state hash combines the global hash with the hash of the encoded macros; its
content contract combines the source closure with that compile-state hash.
Loose-cache compile state additionally includes the external compatibility
requirement hash, as before. Deferred writes preserve these captured digests.

The builder reuses `hlslkit.compile_shaders.parse_shader_configs` on the exact
filtered YAML given to the compiler. Every blob must map to a unique compiler
task after ImageSpace remapping, and every task must have exactly one blob.
Missing outputs, duplicate mappings, or unavailable source digests abort
publication. The manifest replaces its predecessor atomically only after all
entries validate. Updating a descriptor's C++ macro mapping now invalidates
its cached bytecode even when its HLSL and explicit ABI versions are unchanged.

The builder spells captured bare defines explicitly empty in the filtered
YAML. `shader_cache_compile.py` adapts the pinned compiler only within its
own process: it validates those definitions as macro names and passes FXC a
whitespace replacement. FXC otherwise treats `/DNAME` as `NAME=1`, and a
trailing `/DNAME=` can consume the next argument. The whitespace replacement
matches the runtime's empty D3D macro; explicit nonempty values retain the
upstream validation and command path. The adapter retains hlslkit's task
scheduler, diagnostics, failure handling, and subprocess ownership.

Runtime stage and descriptor macros are collected separately from custom
macros, then combined in dynamic storage. Custom definitions cannot overrun
the descriptor buffer. The cache-read toggle uses atomic access across UI
and compiler threads.

Schema 1, missing, damaged, and unverified loose manifests require source
compilation; timestamps cannot establish macro compatibility. Managed packs
retain their storage format and older records, but records with the previous
content fingerprint miss and recompile on demand. Rebuild distributed SE/AE
and VR caches with the matching builder to avoid that first-use compilation.
With `Skip Unchanged Shaders` disabled, disk reads are skipped while successful
compiles still update the cache. In-memory reuse remains available.

## Prerequisites

Build on Windows. The manifest's include-path ordering intentionally depends on
Windows path semantics so it matches the runtime exactly.

Use a normal, non-elevated PowerShell. An Administrator shell is unnecessary
and makes manually created output owned by the Administrators group. The
builder copies validated candidates into publication staging paths beneath the
selected output root so release files inherit that root's normal ACL even if an
operator accidentally launches an elevated build.

Install:

-   Git;
-   64-bit Python 3.12;
-   the Windows 10 or 11 SDK containing `fxc.exe`;
-   CMake on `PATH` when creating `.7z` archives.

The builder finds `fxc.exe` on `PATH` or under the normal Windows SDK
directories. A separate 7-Zip installation is not required; packaging uses
`cmake -E tar --format=7zip`.

Check the tools from PowerShell:

```powershell
git --version
py -3.12 --version
cmake --version
Get-Command fxc.exe -ErrorAction SilentlyContinue
```

The final command can return nothing when `fxc.exe` is installed in a Windows
SDK directory but is not on `PATH`; the builder searches those directories too.

## One-time Python setup

Keep the virtual environment outside the repository so it cannot pollute the
working tree:

```powershell
Set-Location <repo>

$cacheVenv = Join-Path $env:LOCALAPPDATA "CommunityShaders\shader-cache-venv"
py -3.12 -m venv $cacheVenv
$cachePython = Join-Path $cacheVenv "Scripts\python.exe"

& $cachePython -m pip install --upgrade pip
& $cachePython -m pip install -r tools/shader-cache-requirements.txt
```

Always install from `tools/shader-cache-requirements.txt`. Do not install an
arbitrary latest hlslkit: its `shader_digest` implementation is part of the
runtime compatibility contract.

Refresh the environment after the requirements file changes:

```powershell
& $cachePython -m pip install --upgrade --force-reinstall -r tools/shader-cache-requirements.txt
```

## Release preflight

Build release caches from the exact clean commit or tag that supplies the DLL
and shader source. The builder reads the working tree, not only committed
files.

```powershell
Set-Location <repo>

$status = git status --porcelain
if ($status) {
    $status
    throw "Release shader caches must be built from a clean working tree."
}

git rev-parse HEAD
Select-String -Path CMakePresets.json -Pattern "CSX_VERSION"
Get-Content version/local-build.json
```

Run the feature-version audit before compiling. Shader or include changes
normally require the owning feature's canonical version to change so existing
user caches invalidate correctly:

```powershell
$auditReport = Join-Path $env:TEMP "community-shaders-feature-version-audit.md"
& $cachePython tools/feature_version_audit.py `
    --output $auditReport `
    --fail-on-actionable
$auditExit = $LASTEXITCODE
Get-Content $auditReport
if ($auditExit -ne 0) {
    throw "Resolve the actionable feature-version audit items before building."
}
```

Review suggested bumps before using `--apply-bumps`; that option edits feature
INI files. After any bump, inspect the diff and rerun the audit.

## Build both release caches

Choose a release label for archive filenames. This is separate from the plugin
versions written to `Info.ini`.

```powershell
$releaseLabel = "v1.7.0"

& $cachePython tools/build-shader-cache.py `
    --runtime both `
    --package `
    --package-label $releaseLabel

if ($LASTEXITCODE -ne 0) {
    throw "Shader-cache build failed."
}
```

This compiles HLSL but does not build the C++ plugin. The builder:

1. assembles the release shader tree in an isolated temporary directory;
2. applies the selected cache profile (`shipped` by default);
3. compiles one input for each selected runtime and profile with pinned
   hlslkit; repeats the input for both
   depth settings when `--both-depth-conventions` is selected;
4. remaps runtime ImageSpace directories;
5. writes a temporary `Manifest.json` from source, recursive includes, global
   ABI, and enabled feature ABI contracts;
6. writes `Info.ini` with provenance and explicit feature shader ABI values;
7. validates metadata, every manifest entry, every blob, the `DXBC` signature,
   and the selected depth conventions' record coverage;
8. writes optimized and developer A/B packs, verifies every SHA-256 committed
   record and generation, and removes the loose blobs and temporary manifest;
9. packages each runtime's managed cache into a raw archive with no installer
   metadata or automatic runtime detection;
10. publishes output only after every requested runtime has passed the earlier
    stages.

An existing runtime output is replaced only when it has the expected,
non-link cache layout and a readable `[Cache] PluginVersion` ownership field.
The tool refuses to replace arbitrary directories. When both runtimes are
requested, it validates every runtime and archive destination before replacing
any of them. It also preserves the old runtime directory if publishing its
replacement fails. If both publication and restoration fail, the validated
candidate remains in `.<runtime>.publishing` and the old cache remains in
`.<runtime>.previous/<runtime>`, both beneath the durable output root. Resolve
or recover those paths before rerunning; the builder will not overwrite them.
Staging directories and archive files are acquired exclusively before copying;
a competing invocation cannot overwrite or clean up another invocation's work.
The output root may live under the repository (the default is
`dist/shader-cache`), but it must not be inside any shader source tree that the
staging pass copies.

Expected output:

```text
dist/shader-cache/
|-- SE/
|   |-- ShaderCache/
|   |   |-- Info.ini
|   |   |-- PackManifest.json
|   |   |-- Optimized.A.csxpack
|   |   |-- Optimized.B.csxpack
|   |   |-- Developer.A.csxpack
|   |   `-- Developer.B.csxpack
|-- VR/
|   |-- ShaderCache/
|   |   |-- Info.ini
|   |   |-- PackManifest.json
|   |   |-- Optimized.A.csxpack
|   |   |-- Optimized.B.csxpack
|   |   |-- Developer.A.csxpack
|   |   `-- Developer.B.csxpack
|-- ShaderCache-SE-v1.7.0.7z
`-- ShaderCache-VR-v1.7.0.7z
```

Use a unique release label if old archives must remain alongside new ones.
Reusing a label intentionally replaces an ordinary archive file of that name;
the tool refuses linked paths and non-file destinations.

## Refreshing a permutation inventory

Capture from the exact runtime/profile being shipped. Disable any installed
prebuilt shader cache, clear the runtime disk cache, select Debug or Trace log
level, start the game, and wait until the shader compilation counter reaches
zero before exiting. Preserve the completed `CSX.log`, then run:

```powershell
.\.github\configs\generate-shader-configs.ps1 `
    -LogFile ".tmp\CommunityShaders-clean-trace.log" `
    -OutputDir ".\.github\configs" `
    -OutputName "shader-validation-vr.yaml" `
    -Force
```

Use `shader-validation.yaml` for an SE capture. Always use the wrapper rather
than calling `hlslkit-generate` directly. It normalizes current and legacy
logger prefixes in a temporary copy and requires a zero-remaining queue
record after the last compilation. Missing queue evidence, an active queue
or new compile records after an earlier zero-remaining record are rejected.
It refuses to replace the inventory unless the YAML
entry count equals the clean runtime capture count. The runtime UI can show a
slightly larger total because completed tasks include in-session cache hits;
only source compilation records produce distinct distributable variants.

The completed VR hook-fix capture from 2026-10-05 used source `0d0c8855e`
with local hook fixes and Build ID `866a1d02976c`. It completed 3,635 tasks
with zero failures and contained 3,580 distinct managed source compilations,
including all eight
grass vertex/pixel, depth and alpha-test combinations with `PBR_GRASS=1`
and `GRASS_OPTIMIZATIONS`. Those 3,580 exact release macro identities match
the updated 3,605-entry VR inventory. Retain the 25 additional lighting
entries from earlier captures rather than narrowing coverage to this modlist.
The compact grass regression fixture preserves the producer and log hash;
the full log and comparison remain local. The log confirms native grass
hooks installed, with no draw- or model-hook availability warning. Grass
and scene Hi-Z compute shaders and DevBench variants also compiled through
their separate startup paths. Existing warnings from Effect, Light Limit
Fix, terrain shadows and skylighting remain; none are grass/Hi-Z compile
failures. Hook installation and compilation do not establish visual quality,
batching performance or live LOD coverage.

The captured SE inventory describes one clean runtime profile. Release builds
supplement it with the known SE-only permutations in
`CROSS_MODLIST_SHADER_VARIANTS`, currently RunGrass Pixel descriptors `1` and
`10006` and Vertex descriptors `5` and `7`. Keep this overlay separately
reviewed so regenerating a capture cannot make the release cache specific to
one modlist or import VR-only descriptors.

### Build one runtime

```powershell
& $cachePython tools/build-shader-cache.py `
    --runtime SE `
    --package `
    --package-label "v1.7.0"
```

Use `VR` instead of `SE` for a VR-only cache. Do not distribute an SE cache as
VR or combine the two archives.

### Build the Patka tester profile

`patka` is a persistent, VR-only projection of Patka's provided
`SettingsUser.json` cache contract. When asked to build a shader cache for
Patka, use:

```powershell
& $cachePython tools/build-shader-cache.py `
    --runtime VR `
    --profile patka `
    --package
```

Without `--profile patka`, build the normal `shipped` cache exactly as before.
The default Patka archive label includes both the derived core identity and
`Patka`; `--package-label` can still provide a release-specific label.

The profile is derived from the cache-relevant fields in the tester snapshot
with SHA-256
`7FB038E6F237E1A397282CF7BE3624729E361CE3E1D1D07D2A088B4C06D9063A`.
It records the following features as disabled:

-   Cloud Shadows, CS Editor, Extended Translucency, Grass Collision, Hair
    Specular, Linear Lighting, Performance Overlay, RenderDoc, Screenshot,
    Terrain Blending, Volumetric Shadows, Weather Picker, and Wetterness;

It keeps the optimized VR compile state, an empty custom Shader Defines value,
Partial Precision off, the absent/default-off Avoid Flow Control setting, and
Unified Water enabled. The tester may use either Info or Off logging because
neither enables Developer Mode; use Info for validation evidence. Debug or
Trace changes the compile state and invalidates these optimized blobs.

The stale `ExponentialHeightFog` and `Skin` entries in the supplied Disable at
Boot object are intentionally ignored because neither is a current cache
feature with canonical metadata.

This is not a copy of every numeric rendering preference. Numeric settings that
do not affect feature enablement, shader defines, or compiler flags remain in
the user's settings and do not belong in cache metadata. If the tester changes
any cache-contract field, update the named profile and rebuild it; never edit
`Info.ini` without recompiling the matching bytecode.

### Override `fxc.exe` or worker count

```powershell
& $cachePython tools/build-shader-cache.py `
    --runtime both `
    --package `
    --package-label "v1.7.0" `
    --fxc "<Windows-SDK>/bin/<sdk-version>\x64\fxc.exe" `
    --jobs 4
```

`--jobs` must be at least 1.

### Override plugin versions

Normally, do not override these values. Official releases ship one
multi-runtime core from the `ALL`/`ALL-VS2022` preset, so the builder derives
both cache version labels from that same preset. A cache's SE/VR permutation
inventory remains runtime-specific, while its `Info.ini` plugin version
identifies the compatible core. Use an override only when deliberately pairing
a cache with an independently built runtime-specific core. In particular, an
SE/AE cache can legitimately carry the shared core's `-VR` version label.
`PackManifest.json.runtime` identifies its cache slot; the display-version
suffix does not.

For one runtime:

```powershell
& $cachePython tools/build-shader-cache.py `
    --runtime SE `
    --plugin-version "CSX 3.15.0-SE" `
    --package `
    --package-label "v1.7.0"
```

For both runtimes:

```powershell
& $cachePython tools/build-shader-cache.py `
    --runtime both `
    --plugin-version-se "CSX 3.15.0-SE" `
    --plugin-version-vr "CSX 3.22.0-VR" `
    --package `
    --package-label "v1.7.0"
```

`--plugin-version` cannot be used with `--runtime both`. Use the DLL's
`Plugin::VERSION_LABEL` for `Info.ini` and the release tag for `--package-label`.
The runtime checks packed records against the shader ABI, source, compile
state, and applicable external compatibility requirements. Changing only
the plugin version does not invalidate compatible shader bytecode.

## Validation and artifact checks

Successful builder completion already proves:

-   every shipped runtime has a nonempty permutation inventory;
-   every requested single-cache named profile contains at least one compiled
    blob;
-   every `.pso`, `.vso`, and `.cso` has a bounded DXBC container with a
    matching declared size, non-overlapping chunks, one shader program,
    consistent program length, and the corresponding pixel, vertex or
    compute stage;
-   the temporary loose-cache manifest uses the supported schema and is removed
    after its content contracts are embedded in pack records;
-   every blob has exactly one valid 32-character lowercase digest;
-   the manifest contains no entry without a blob;
-   `Info.ini` contains the requested plugin version;
-   the archive was created and is nonempty;
-   every archive contains exactly six cache-root files:
    `ShaderCache/Info.ini`, `PackManifest.json`, and all four managed pack files;
-   raw runtime archives contain no `fomod` installer tree;
-   every pack header, SHA-256 record, commit trailer, record count, lane, and
    A/B generation validates using the same binary layout consumed by C++.

Raw archive and FOMOD validation also reconstruct each record's canonical
identity and check the actual permutation coverage of every declared
compatibility variant. Empty packs, unknown compatibility variants, and
inconsistent record metadata are rejected. Matching
installation-baseline metadata alone does not prove a usable release cache.
Coverage uses records visible under the runtime's active/fallback generation
rules. Every path must retain a shared content contract across variants unless
that source has a declared compatibility define change. Additional contents may
coexist; each visible optimized record must still match a declared variant's
canonical identity. Record metadata is compared byte for byte, as on an exact
runtime hit.

New builds also record `depthVariants` membership in `PackManifest.json`.
Archive and FOMOD validation check that every declared condition has its
records, that both depth settings cover the same engine and standalone shader
inventory, and that compile identities differ between depth settings.
Coverage must account for every original optimized record;
later runtime appends may add records outside that immutable baseline.
The builder also requires matching loaded feature ABI state across conditions.
The merger rejects conflicting bytecode for an identical exact key and checks
the complete matrix before writing packs. It only publishes after all requested
conditions validate. Older single-depth packs without this optional coverage
metadata remain supported.

`tools/shader_bytecode.py` supplies the same structural and stage checks for
loose compiler output and visible optimized archive/FOMOD records. Replaced
records and obsolete generations retain the managed store's existing
visibility rules. Chunk bounds and stage tokens follow Microsoft's
[container declarations](https://github.com/microsoft/DirectXShaderCompiler/blob/main/include/dxc/DxilContainer/DxilContainer.h)
and [tokenized program format](https://github.com/microsoft/DirectXShaderCompiler/blob/main/include/dxc/Support/d3d12TokenizedProgramFormat.hpp).
These checks do not validate individual instructions, the DXBC checksum or
GPU execution. Pack SHA-256 validation remains separate. Python tests use
synthetic structural fixtures and do not compile or execute shaders.

Optional operator checks:

```powershell
cmake -E tar tf "dist/shader-cache/ShaderCache-SE-v1.7.0.7z"
cmake -E tar tf "dist/shader-cache/ShaderCache-VR-v1.7.0.7z"

Get-FileHash "dist/shader-cache/ShaderCache-*-v1.7.0.7z" -Algorithm SHA256
```

Inspect the pack metadata and confirm the optimized/developer record counts:

```powershell
foreach ($runtime in @("SE", "VR")) {
    $cacheRoot = Join-Path "dist/shader-cache" "$runtime\ShaderCache"
    Get-Content (Join-Path $cacheRoot "Info.ini")

    $manifest = Get-Content (Join-Path $cacheRoot "PackManifest.json") -Raw |
        ConvertFrom-Json
    $packs = Get-ChildItem $cacheRoot -File -Filter "*.csxpack"
    if ($manifest.schemaVersion -ne 2 -or $packs.Count -ne 4 -or
        $manifest.optimizedRecordCount -le 0) {
        throw "$runtime manifest validation failed."
    }
}
```

Do not “repair” a failed artifact by deleting manifest entries, copying blobs
between runtimes, renaming descriptors, or changing timestamps. Fix the source
contract and rerun the supported builder.

## Install and ship

The standalone SE and VR archives are validated internal workflow artifacts,
available to maintainers for manual installation. Public CSX releases attach
only the complete AIO. Each internal cache archive contains a managed `ShaderCache`
directory. Its optimized pack contains the selected depth conventions;
runtime compile identity selects the exact record.

For manual installation, copy the matching runtime's `ShaderCache` directory
to `<Skyrim>\Data\ShaderCache`. Never merge the SE/AE and VR caches.

The normal release path bundles the AIO and both runtime caches into one FOMOD.
Its only selection page offers **Skyrim VR**, **Skyrim SE/AE**, or
**No prebuilt shader cache**. It performs no automatic game, DLL, marker,
settings, load-order, or mod-manager detection. The selected runtime maps
exactly one staged source to `Data/ShaderCache`:

```text
ShaderCache-VR/ShaderCache
ShaderCache-SE-AE/ShaderCache
```

Assembly requires each cache pack to identify the runtime slot it is assigned
to and to declare the same shader-cache ABI as the core AIO's
`SKSE/Plugins/CSX.BuildManifest.json`. A disagreement fails the release before
the FOMOD archive can replace the plain AIO.

The plugin validates the managed container's runtime and storage format, then
selects records by shader ABI, feature ABI, source content, resolved macros, compile settings,
and registered compatibility requirements. The pack manifest's seed ABI is
provenance; it does not discard the container merely because the DLL changed.
An exact or overlapping-range-compatible record is reused. Only a missing or
incompatible record is compiled locally and appended, while older versions
remain available until compaction.
A partial or corrupt installed layout fails closed to source-only compilation
without producing a legacy loose-cache tree beside the managed files.

Ship the caches, DLL, shaders, compatibility manifest, and feature metadata from
the same ref. Do not package a cache from one commit with the AIO from another.

For a smoke test, use a clean mod-manager profile, move any existing
`ShaderCache` aside so it can be restored, and test the VR, SE/AE, and
no-cache installer paths. Cover SE and AE separately even though they share the
desktop cache. For each runtime, test with the companion DLL absent, present
with the CSX feature enabled, and present with the CSX feature disabled; inspect
`CSX.log` for pack validation,
compatibility selection, fallback compilation, and unexpected invalidation.

### Generate a cache-only FOMOD

Use `--cache-only` to stage the compiled cache separately from an installed
matching CSX build. This mode does not compile or include an AIO or DLL:

```powershell
& $cachePython tools/build-fomod-package.py `
    --cache-only --vr-cache dist/shader-cache/VR --no-include-se-ae `
    --output dist/fomod-vr-cache --version "VR-cache-test"
```

The assembler checks the cache against the checkout's shader ABI, includes
unchanged project and bundled shader notices, and rejects unexpected payloads.
A single-runtime package installs that cache directly; a two-runtime package
asks which runtime to install. Reverse Z selection remains automatic when the
compiled cache contains both depth conventions. Supply a fresh output directory.
`--core` and `--no-shader-cache` cannot be combined with `--cache-only`.

### Generate a VR-only development FOMOD

The assembler includes SE/AE by default. For a VR development or test package,
pass `--no-include-se-ae` and omit `--se-cache`:

```powershell
& $cachePython tools/build-fomod-package.py `
    --core build/ALL/aio `
    --vr-cache dist/shader-cache/VR `
    --no-include-se-ae `
    --output dist/fomod-vr-test `
    --version "VR-test"
```

Use an existing matching AIO Core and managed VR cache, and choose a new output
directory. The command stages `Core`, `ShaderCache-VR`, and `fomod`; the
installer offers **Skyrim VR** and **No prebuilt shader cache**. It does not
build or require an SE/AE cache and does not change the universal Core DLL.

To generate that cache alone, use `tools/build-shader-cache.py --runtime VR`.
For the normal two-runtime FOMOD, omit the exclusion flag (or pass
`--include-se-ae`) and supply both `--se-cache` and `--vr-cache`.
`--no-include-se-ae` together with `--se-cache` is an argument error.

For an SE/AE-only cache installer, pass `--no-include-vr`, omit
`--vr-cache`, and supply `--se-cache`. This stages `Core`,
`ShaderCache-SE-AE`, and `fomod`. At least one runtime must be included;
supplying a cache for an excluded runtime is an argument error.

In a manual **Release: Build Artifacts** workflow run, clear `include-se-ae`
to build and package only the VR cache. This skips the SE/AE compilation job,
archive download, and FOMOD payload. The workflow's existing tag and release
publication rules still apply. Automatic tag/release runs always include
both runtimes; manual runs include both by default.

## CI and release workflow

### Stable main-VR releases

Dispatch `Release: Semantic Version` on `main-VR` with `release_type=stable`
and `expected_version` set to the next patch or the first release of the
next minor line, for example `3.22.0` after `csx3.21.2`. The pipeline checks
the requested version against the universal core's major/minor line and
the latest reachable stable CSX baseline. It requires a clean checkout,
the exact current remote head, and an unused release tag. It never rewrites
tags or force-pushes a branch. The dev/hotfix release path remains separate.

The pipeline audits feature versions against the preceding CSX tag, applies
required feature INI bumps unless disabled, and rejects unresolved audit
items. Any metadata commit uses the release bot identity with Rationale and
Implementation sections. It creates the immutable `csx<version>` tag, then
a draft release, and explicitly dispatches the existing artifact workflow.
If artifact dispatch fails after allocation, resume `release-build.yaml`
on that existing tag; do not allocate or replace the tag again.

The shared build passes the validated tag version as `CSX_RELEASE_VERSION`.
For `csx3.22.0`, the project version is `3.22.0`, the Windows file version
is `3.22.0.0`, and the AIO is `CSX_AIO-3.22.0-VR.7z`. The universal core
and both shader caches use `CSX 3.22.0-VR` as the plugin version.
The compatibility line is `3.22-VR`. A release version cannot be combined
with a test-build identity.

Production explicitly disables DevBench and Tracy. The release build runs
controller tests, shader validation and shader tests, builds both runtime
caches for the selected depth conventions, validates the FOMOD and
attaches the archives to the draft. Publishing the draft remains a separate
release action. Local allocation/version validation is
`python tests/csx_release_test.py`; packaging coverage remains in
`tests/release_fomod_workflow_test.py`.

`Release: Prebuilt Shader Cache` runs on `windows-2025`, executes the builder
and pinned requirements from the selected target ref, and creates fixed GitHub
artifact names:

-   `ShaderCache-SE`
-   `ShaderCache-VR`

The files inside those artifacts retain the ref/tag label in their filenames.

Run it manually in GitHub Actions, or with GitHub CLI:

```powershell
gh workflow run shader-cache.yaml `
    --ref <branch-containing-the-workflow> `
    -f target_ref=<commit-or-tag> `
    -f runtime=both

$runId = gh run list `
    --workflow shader-cache.yaml `
    --limit 1 `
    --json databaseId `
    --jq ".[0].databaseId"
gh run watch $runId
gh run download $runId -n ShaderCache-SE -D dist/downloaded-cache
gh run download $runId -n ShaderCache-VR -D dist/downloaded-cache
```

For normal releases, `.github/workflows/release-build.yaml` calls the reusable
cache workflow for both runtimes. The release job is gated on cache success,
downloads both artifacts into `dist`, and extracts them beside the plain AIO.
`tools/build-fomod-package.py` validates and stages both managed runtime caches,
writes the one-page manual FOMOD, and replaces the plain AIO archive only after
the replacement is nonempty and contains every required payload. Artifact
attestation and draft-release publication happen after that replacement. The
standalone runtime archives remain internal workflow artifacts. Only the final
`CSX_AIO-*.7z` is attested and attached to the public release; core-only and
individual feature packages also stay internal. See the
[CSX distribution contract](csx-release-distribution.md).
No separate manual cache run is required for that path.

The final AIO archive contains:

```text
Core/
fomod/ModuleConfig.xml
fomod/info.xml
ShaderCache-VR/ShaderCache/
ShaderCache-SE-AE/ShaderCache/
```

## When a cache rebuild is required

| Change                                                                                       | Required action                                                                                   |
| -------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------- |
| Shipped `.hlsl` or `.hlsli` content                                                          | Audit/bump the owning feature version as required; rebuild affected SE and VR caches              |
| Feature `[Info] Version` or shipped enabled profile                                          | Rebuild and verify generated `Info.ini`                                                           |
| SE/VR validation YAML or permutation inventory                                               | Rebuild that runtime; rebuild both if shared assumptions changed                                  |
| Selected profile constants, excluded packages, or ImageSpace mapping in the builder          | Rebuild every affected profile/runtime                                                            |
| Plugin version label                                                                         | [Update the version inputs](#updating-the-plugin-version) and verify release cache metadata       |
| Compiler flags, macro ordering, cache filename/key, descriptor mapping, or source resolution | Coordinate runtime and builder changes, then rebuild                                              |
| Digest algorithm or manifest shape                                                           | Update both languages and schema; update the pin if source hashing changes, then rebuild          |
| Pinned hlslkit revision                                                                      | Perform the compatibility procedure below; never bump blindly                                     |
| Unrelated C++ or documentation only                                                          | A cache rebuild is not intrinsically required, although release CI still produces fresh artifacts |

## Updating shaders or a feature

1. Change the source.
2. Run `tools/feature_version_audit.py`.
3. Review and make any required version change in the canonical
   `features/<Feature>/Shaders/Features/<ShortName>.ini`.
4. Ensure the SE and VR validation YAMLs still enumerate every intended
   permutation.
5. If a cache profile changed, update its profile constants in
   `tools/build-shader-cache.py`.
6. Build and validate both runtime caches.
7. Smoke-test the exact packaged source, plugin, and cache together.

When adding a feature, explicitly decide:

-   whether it is included in the shipped cache profile;
-   whether it applies to SE, VR, or both;
-   which global/file-specific defines it needs;
-   which canonical feature INI supplies its version;
-   which validation-config entries enumerate its permutations;
-   which cache directories partial invalidation must remove when it changes.

A missing or malformed feature version is a build error. Do not weaken that
check to a warning.

## Updating the plugin version

1. Update the appropriate `CSX_VERSION` values in
   `CMakePresets.json` and the matching default in `CMakeLists.txt`.
   Record the full local version in `version/local-build.json`. Release
   automation supplies the stable version through `CSX_RELEASE_VERSION`.
2. Reconfigure with the intended preset and confirm `Plugin::VERSION_LABEL`
   matches the release DLL's build manifest.
3. Generate release caches from the release sources. Use the release tag
   only as `--package-label`.
4. Verify `PluginVersion` in both generated `Info.ini` files against the
   DLL's plugin version before publishing.

## Updating hlslkit or the manifest contract

The hlslkit revision is pinned once in
`tools/shader-cache-requirements.txt`; local setup and CI both consume that
file.

Before changing the pin:

1. Inspect the candidate `hlslkit.shader_digest` implementation.
2. Compare CRLF normalization, XXH3-128 byte layout, ordered hash combine,
   include parsing, root-first include resolution, Windows path sorting,
   cycle handling, global compile-state text, manifest keys, and ImageSpace
   source mapping with `src/Utils/ContentHash.h` and `src/ShaderCache.cpp`.
   Check resolved-task parsing and macro serialization against
   `src/Utils/ShaderDefines.h` and `tools/shader_cache_manifest.py`.
3. Keep `tools/build-shader-cache.py` validation aligned.
4. If compatibility changes, increment the repository manifest schema in
   `tools/shader_cache_manifest.py`, the builder, and
   `src/Utils/ShaderCacheManifest.h`. Update the expected hlslkit source
   schema only when the pinned source-closure contract changes.
5. Update this runbook if prerequisites or commands changed.
6. Perform static checks, then an authorized SE+VR build and runtime smoke
   test.

For a focused compile-input regression check, build the
`shader_compile_identity_test` target in Release, then run with an interpreter
that has `tools/shader-cache-requirements.txt` installed:

```powershell
python -B tests/shader_compile_identity_test.py build/ALL/Release/shader_compile_identity_test.exe
python -B tests/shader_cache_packaging_test.py
python -B tests/shader_cache_depth_variants_test.py
python -B tests/shader_cache_pack_builder_test.py build/ALL/Release/shader_cache_pack_test.exe
```

The first command checks macro-only invalidation, the shipped SE/VR inventories,
ImageSpace remapping, stage/value distinctions, legacy-manifest rejection,
C++/Python digest parity, ambiguous-value separation, large macro lists,
atomic manifest failure behavior, complete task coverage, and identical DXBC
from the offline adapter and runtime compiler for empty macros.
These checks do not replace the in-game smoke test.

A digest mismatch is safe because the runtime recompiles, but it makes the
prebuilt cache ineffective. “Safe fallback” is not a successful release
validation.

## Runtime behavior and user expectations

When all six managed members are present, runtime lookup considers every record
with the same logical shader and compatibility domain, newest first. It accepts
the newest record whose source/compile-state contract and external compatibility
requirements overlap the request. Only a lookup miss compiles and appends that
shader. Standard optimized and developer/debug records use separate lanes, so
diagnostic compilation neither evicts nor masks release bytecode.

Each lane has fixed A and B files supplied by the cache mod. Runtime never
creates, renames, copies, or deletes them. Records become visible only after a
validated commit trailer and payload SHA-256; an incomplete tail is ignored and
truncated before the next append. Before the main menu, compaction runs only
when active-generation superseded bytes and fragmentation cross their bounded
thresholds. For optimized packs with `depthVariants`, each exact identity in
the manifest stays live independently, even when several share a logical
shader name. Compaction retains the latest copy of each such identity and
the newest runtime revision per logical key. Developer packs and packs
without a depth inventory retain the newest revision per logical key.
Records are written oldest first so compatible lookups keep their priority.
If an earlier rotation left a live variant only in the fallback, the store
checkpoints it in the active file before reusing the fallback. This recovery
requires room for the missing records and runs only during compaction.
The previous generation remains searchable as fallback.

Initial runtime admission is non-mutating. Every shipped A/B member must already
contain a valid header; zero-byte placeholders, directories, reparse points in
any path component,
unreadable files, and same-object aliases are rejected without modifying any
peer. On Windows, a writer lease excludes other stores for each physical member,
including overlapping A/B pairs and hard-link aliases. Admission
resolves relative names once, and retains non-delete-sharing parent and final
file handles so admitted paths cannot be rebound or replaced while the lease is
active. The four optimized/developer members must
resolve to four distinct file identities, and any whole-layout rejection
releases all provisional lane ownership. The same release applies when direct
append or reset performs lazy admission and that admission rejects or throws.
Explicit zero-byte bootstrap verifies both truncation and durable flush during
ordinary or exceptional rollback and reports whether the original empty state
was restored or could not be established. Rollback remains armed until the
initialized pair has completed Store admission and index publication.

Schema-2 installation baselines require adjacent A/B generations. Later runtime
compaction or reset may produce a larger actual generation gap. Record sequences
are strictly increasing within each file and valid only from 1 through
`UINT64_MAX-1`; zero and `UINT64_MAX` are reserved.
The Python archive/FOMOD validator and C++ runtime enforce the same rules.

If `PackManifest.json` or any pack file identifies a managed installation but
the six-member layout is incomplete or invalid, CSX compiles from source
without reading, writing, or deleting legacy cache files. `Info.ini` alone does
not identify managed presence because legacy caches use the same filename.
Loose caching, including `Manifest.json`, applies only when no pack-specific
managed member is installed. An explicit clear resets admitted pack files in
place; it preserves partial or invalid managed layouts for installation repair.
Normal source, feature, and external-contract changes never rotate or blanket
delete the managed cache.

The Home page's Shader cache section distinguishes a cache built for the other
runtime from an installation that could not be validated or opened. Runtime
mismatches require the matching cache from the CSX installer; other failures
require resolving the installation or access problem reported in `CSX.log`.
Restart after repair. The feature-cache rebuild action is not offered because
it cannot repair installed pack files.
Rejected packs remain untouched, and compilation remains memory-only until
repair. A missing managed installation does not produce either warning.

DevBench's `communityshaders.shader_api` snapshot exposes the same boot
diagnosis in `diskCache.installation` without initiating pack admission:
`issue` is `not_checked` until admission finishes, then remains `none`,
`wrong_runtime`, or `invalid_pack` for the process lifetime.
`cachedRuntime` is `SE` or `VR` for a known runtime mismatch
and otherwise null; `requiredRuntime` is `SE` (including AE) or `VR`; and
`repairRequired` identifies installations that cannot be rebuilt in place.
The installation object is null when the shader cache service is unavailable.
Rebuild preflight and execution reject these installations with
`cache_installation_repair_required`; held feature caches still permit rebuilds.

A reset barrier becomes authoritative before superseded-file cleanup. If the
empty generation reopens successfully but cleanup fails, the Store remains
available with a degraded-cleanup diagnostic. If the first or final reopen
fails, the Store clears all pre-reset indexes and statistics, releases its
writer ownership, and the runtime quarantines that lane while compiling from
source. Initialization also reports its mutation phase to reset: failure before
opening the target for truncation is non-mutating, while any failure or exception
after that boundary is commit-uncertain (or known durable), invalidates the
pre-reset Store, and releases its path and writer ownership.

Explicit zero-byte bootstrap arms rollback before initializing the first member.
Rollback attempts and verifies both members independently under a nonthrowing
recovery boundary; optional diagnostic construction happens only afterward and
cannot pre-empt physical restoration.

Once reset has reopened its higher empty generation, a cleanup-only failure or
exception retains that generation as available authority and excludes the
uncertain superseded member. Conversely, any compaction failure after inactive-
member mutation withdraws Store authority and releases ownership before return;
the lane then falls back to source compilation rather than exposing stale
fallback locations or statistics.

An exception during append also withdraws Store authority. A clean admission
rescans durable records before any subsequent lookup can use the lane.

Bytecode keeps the source and compile-state digests and optimized/developer
lane captured for that compilation, including across a deferred disk write.
The compiler checks its source closure again with fresh file reads before
admitting the blob for persistence. A detected change or failed verification
skips disk persistence; a later write never retags an earlier blob with newer
sources.

Users can still compile local variants when:

-   a required exact source, feature, or external compatibility identity is absent;
-   features are enabled/disabled differently from the shipped profile;
-   shader source/includes differ;
-   Developer Mode is active;
-   custom Shader Defines are present;
-   Partial Precision or Avoid Flow Control is enabled;
-   a shader uses an independent feature-specific compilation path;
-   a required prebuilt permutation is absent.

That behavior is intentional. Never force-load a blob whose inputs do not
match.

## Failure recovery

| Failure                                    | Response                                                                                                               |
| ------------------------------------------ | ---------------------------------------------------------------------------------------------------------------------- |
| `fxc.exe was not found`                    | Install the Windows SDK or pass the exact x64 `--fxc` path                                                             |
| Python import error                        | Reinstall `tools/shader-cache-requirements.txt` with the same Python executable used to run the builder                |
| Manifest schema mismatch                   | Restore the pinned requirements or coordinate a schema update across Python and C++                                    |
| Missing feature version                    | Add/fix the canonical `[Info] Version`; do not skip it                                                                 |
| Missing manifest entry or unexpected entry | Fix source-name/ImageSpace mapping or permutation output, then rebuild                                                 |
| Non-DXBC blob                              | Treat compilation/output as failed; never distribute it                                                                |
| Refusal to replace output                  | Choose an empty `--out` path or manually inspect the existing directory; do not add a force-delete option              |
| Archive packaging failure                  | Fix CMake/permissions/disk space and rerun; prior published output is not replaced during compilation/validation       |
| Runtime invalidates every entry            | Check runtime, plugin label, feature versions/state, source files, custom defines, flags, and digest-contract parity   |
| Only some shaders compile                  | Check profile differences, a missing permutation, partial invalidation, and independent feature-specific compile paths |

Keep the prior release artifact until the new one has passed both automatic
validation and runtime smoke testing. If a shipped cache causes regressions,
withdraw that cache artifact; users can safely fall back to local compilation.

## AI-agent operating contract

An AI agent maintaining this system must:

1. Read this runbook and inspect the contract files listed above.
2. Check `git status --short` first and preserve unrelated user changes.
3. Treat “no builds” as prohibiting CMake builds, HLSL compilation, plugin
   compilation, and runtime execution. Do only read-only analysis, source/doc
   edits, and static checks in that case.
4. Run the supported builder only when shader compilation is explicitly
   authorized.
5. Never hand-create, rename, merge, or delete cache blobs to make validation
   pass.
6. Never add a “skip compile” or “force replace/delete” path.
7. Keep the runtime digest, pinned hlslkit digest, builder validation, schema,
   ImageSpace mapping, compile-state string, and workflow in sync.
8. Keep dependency pins in `tools/shader-cache-requirements.txt` rather than
   duplicating them in docs or workflows.
9. Distinguish the plugin version in `Info.ini` from the archive/package label.
10. Use `--profile patka` only when explicitly asked for Patka's cache; omit
    `--profile` for normal release caches.
11. Report the exact scope boundary and any validation not performed.

When builds are forbidden, the minimum static validation is:

```powershell
& $cachePython -c "import ast, pathlib; [ast.parse(pathlib.Path(p).read_text(encoding='utf-8')) for p in ('tools/build-shader-cache.py', 'tools/build-fomod-package.py')]; print('Python AST OK')"
& $cachePython tools/build-shader-cache.py --help
& $cachePython tools/build-fomod-package.py --help

& $cachePython -c "import pathlib, yaml; [yaml.safe_load(pathlib.Path(p).read_text(encoding='utf-8')) for p in ('.github/workflows/shader-cache.yaml', '.github/workflows/release-build.yaml')]; print('Workflow YAML OK')"

git diff --check HEAD
git status --short
```

Also inspect all `D3DWriteBlobToFile` call sites:

```powershell
rg -n "D3DWriteBlobToFile" src
```

There should be one runtime disk-cache save helper. If C++ was changed while
builds were forbidden, state clearly that compile/link validation remains for
an authorized build environment.
