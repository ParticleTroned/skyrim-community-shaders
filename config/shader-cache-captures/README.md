# Portable shader request compendium

These inventories retain collected compiler inputs for future release-cache
builds. They supplement the normal validation YAML and canonical helper inventory;
they do not replace either inventory or establish compiled cache coverage.

| Inventory          | Runtime   | Engine requests | Standalone requests |
| ------------------ | --------- | --------------: | ------------------: |
| [SE.json](SE.json) | SE and AE |           2,667 |                 191 |
| [VR.json](VR.json) | VR        |           2,733 |                 372 |

## Next cache build

The first release shader-cache FOMOD targets VR with Reverse Z off and on.
Build both depth conditions from the same frozen shader sources and production
policy. Retain the SE/AE inventory for a later release-cache build. Saving this
compendium does not start compilation or update an existing package.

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
prewarm export JSON. The default build command does not import them automatically;
release preparation must explicitly merge them through the canonical compiler
and manifest validation. In particular, do not pass them to `--terrain-prewarm`.
Distinct macro identities sharing a descriptor must remain separate compile
inputs and managed records. Never overwrite one descriptor's bytecode with a
different macro variant to make the inventory fit.

Preserve incomplete timing-only observations as evidence outside the release
input library. A timing key without a descriptor or final compiler environment
cannot become a complete request by inference. These inventories do not promise
every possible material or custom-setting permutation.

## Portability

Only relative shader paths, stages, entry points, descriptors, public shader
macro names and numeric macro values are retained. Logs, filesystem locations,
usernames, machine identifiers, build/session metadata and mod lists are excluded.

See the [shader-cache runbook](../../docs/development/prebuilt-shader-cache.md)
and [startup coverage contract](../../docs/development/shader-workflow.md#startup-shader-coverage).
