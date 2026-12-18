# Portable shader request compendium

These inventories retain collected compiler inputs for future release-cache
builds. They supplement the normal validation YAML and canonical helper inventory;
they do not replace either inventory or establish compiled cache coverage.

| Inventory          | Runtime   | Engine requests | Standalone requests |
| ------------------ | --------- | --------------: | ------------------: |
| [SE.json](SE.json) | SE and AE |           2,680 |                 192 |
| [VR.json](VR.json) | VR        |           2,733 |                 372 |

## Next cache build

The release shader-cache FOMOD offers no cache, SE/AE, or VR. Build both
Reverse Z conditions from the same frozen shader sources and production
policy. A completed compatible runtime cache can be preserved while building
the other runtime. Saving this compendium does not start compilation or
update an existing package.

The native startup coverage change requests existing permutations earlier.
It changes no HLSL sources, macro definitions, feature versions or shader-cache
ABI, so that change alone does not invalidate already compiled matching records.
The final mod DLL still needs the startup implementation; a cache does not
supply runtime code. Cold-start improvement requires in-game verification.

The startup inventory covers:

-   True PBR material pixel normalization shared by startup and draw lookup;
-   both grass output layouts, depth techniques and available collision modes;
-   supplementary utility and projected-UV/world-map combinations;
-   volumetric generation, raymarch and horizontal/vertical blur compute stages.

Foreground startup preparation depends on disk-cache reuse and the existing
background-compilation policy. Reverse Z draw misses retain the synchronous
compatible-stage requirement. Startup completion covers the queued requests;
unseen materials or changed settings can still compile later.

## Record format and integration

Each JSON contains `version: 1`, `runtime`, `engine` and `standalone`.
Requests retain a repository-relative `source`, shader `profile`, `entry` and
ordered `defines` pairs. Engine entries include their shader family, stage and
hexadecimal descriptor. Standalone entries name the HLSL entry point and
production `flags` value, 34818. Engine compiler flags remain governed by the
canonical family policy, including unoptimized Lighting pixel bytecode.

The inventories combine both collected depth conditions. `REVERSE_Z` is removed
for depth projection, and developer compiler controls are removed for production.
All other recorded macro values and duplicate-name ordering are preserved.
Do not replace pairs with a dictionary or sort conflicting values by value.
Use canonical macro serialization when deduplicating requests.

For the on condition, engine shaders use an empty `REVERSE_Z` value except
Utility, which uses `1`. Standalone helpers use `1`, except terrain Lighting
and terrain Decal Lighting stages, which inherit an empty value. Preserve
vertex, hull and domain entry points for terrain tessellation.

These files are supplementary request records, not validation YAML or terrain
prewarm export JSON. Pass `--capture-manifest config/shader-cache-captures/VR.json`
to the canonical builder for VR. The builder merges these inputs with its normal
inventory, preserving separate macro identities that share a descriptor. Do not
pass this file to `--terrain-prewarm` or manually overwrite descriptor bytecode.

Preserve incomplete timing-only observations as evidence outside the release
input library. A timing key without a descriptor or final compiler environment
cannot become a complete request by inference. These inventories do not promise
every possible material or custom-setting permutation.

## Build on another Windows machine

Fetch the updated `main-VR` checkout and initialize its submodules. Install
Python 3.12 or newer, PowerShell 7, CMake and the Windows SDK containing FXC.
Use the pinned requirements and a fresh local environment from the repository
root:

```powershell
py -3.12 -m venv .local-docs/shader-cache-env
$cachePython = Join-Path (Get-Location) ".local-docs/shader-cache-env/Scripts/python.exe"
& $cachePython -m pip install -r tools/shader-cache-requirements.txt
& $cachePython tools/build-shader-cache.py `
    --runtime VR --both-depth-conventions `
    --capture-manifest config/shader-cache-captures/VR.json `
    --jobs 8 --out dist/shader-cache-vr
& $cachePython tools/build-fomod-package.py `
    --cache-only --vr-cache dist/shader-cache-vr/VR --no-include-se-ae `
    --output dist/fomod-vr-cache --version "VR-release-cache"
```

Stop if any command fails. Use a fresh output directory, keep the checkout
unchanged during compilation, and choose the FOMOD version for the release.
The assembler stages the installer; archive that validated directory for
upload. This builds both VR depth conventions without an AIO Core or DLL.
For sleep or reboot recovery, use the [resumable release worker](../../docs/development/resumable-release-worker.md)
with `captureManifest` pointing to the frozen VR inventory, `runtimes: ["VR"]`
and `depthModes: ["off", "on"]`. Its AIO installer includes the matching
production core and offers no cache or the VR cache. Raw logs, game settings
and local collection folders are unnecessary on the build machine.

For SE/AE, select `runtimes: ["SE"]` and the frozen `SE.json` inventory.
The worker's `package.additionalCaches` option can include an existing
compatible VR cache in the same AIO without compiling VR again.

## Portability

Only relative shader paths, stages, entry points, descriptors, public shader
macro names and numeric macro values are retained. Logs, filesystem locations,
usernames, machine identifiers, build/session metadata and mod lists are excluded.

See the [shader-cache runbook](../../docs/development/prebuilt-shader-cache.md)
and [startup coverage contract](../../docs/development/shader-workflow.md#startup-shader-coverage).
