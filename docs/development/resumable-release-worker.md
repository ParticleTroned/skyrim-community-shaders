# Resumable release cache worker

`tools/release_worker.py` checkpoints the canonical shader compiler and
uses `build-shader-cache.py` and `build-fomod-package.py` for validation,
managed packs and installer assembly. Its configuration selects runtimes,
depth modes and a canonical cache profile. It never
creates a tag, updates a GitHub release, publishes assets or changes power
settings.

Use Windows with Python 3.12 or newer, the pinned environment from
`tools/shader-cache-requirements.txt`, FXC, PowerShell 7 and optionally
7-Zip. The production core must already have its original universal
Release DLL and valid `CSX.BuildManifest.json`, with DevBench, Tracy,
NVPerf and GPU crash logging disabled. This worker does not build the DLL.

## Prepare and run

Keep each release under an ignored task directory. Extract a Git archive
of the exact release commit into a `source` subdirectory, and extract the
production AIO into a separate `core` subdirectory. Use the repository
Git and CMake wrappers to create and extract the archive. Preserve the
tag and producer manifest. Do not use a mutable checkout as the source.

Copy these files from `tools/` into a `worker` subdirectory of the task:

-   `release_worker.py`, `release_worker_support.py`,
    `release_worker_package.py`, `shader_compile_checkpoints.py`;
-   `build_provenance.py`, `shader_bytecode.py`;
-   `ReleaseWorker.Common.ps1`, `Register-ReleaseWorker.ps1`,
    `Start-ReleaseWorker.ps1`.

Keep that worker bundle and its Python environment unchanged. The shared
provenance and bytecode helpers must match the frozen source. This
prevents later checkout changes from altering an interrupted release.
Store the environment alongside the task, outside temporary directories;
the worker checks its installed hlslkit revision against the source pin.

Create a local JSON configuration with absolute paths. The following
values describe the required fields; replace every path and identity:

```json
{
    "repository": "<task>/source",
    "taskRoot": "<task>",
    "core": "<task>/core",
    "workspace": "<task>/workspace",
    "state": "<task>/state",
    "output": "<task>/cache",
    "sourceCommit": "<full release commit ID>",
    "pluginVersion": "CSX <version>-VR",
    "fxc": "<SDK>/fxc.exe",
    "jobs": 8,
    "runtimes": ["SE", "VR"],
    "depthModes": ["off", "on"],
    "cacheProfile": "shipped",
    "python": "<pinned environment>/Scripts/python.exe",
    "pwsh": "<PowerShell>/pwsh.exe",
    "taskName": "CSX-Release-<unique name>"
}
```

Writable directories must be distinct, strictly inside the task directory
and separate from source/core inputs. Junctions and symbolic links are
rejected. `jobs` accepts integers from 1 through 64. Tune concurrency for
the machine's memory and battery budget.

The example selects every shipped runtime and both Reverse Z modes.
For a VR-only build, set `runtimes` to `["VR"]`.
`["SE"]` selects SE/AE alone. `depthModes` accepts `["off"]`, `["on"]`,
or both; both modes share one managed cache per runtime, with automatic
selection of matching records in the game.

Runtime and profile names are validated against the frozen canonical
builder. `cacheProfile` can select another supported profile, such as
`patka` with VR. Unsupported combinations fail
before compilation. No worker edits are needed to change these selections.
An SE/AE-only AIO also requires a frozen FOMOD assembler with
`--no-include-vr` support; older assemblers still support VR-only and
combined installers. Unsupported installer selections fail before compiling.
For compatibility, configurations omitting the new fields retain the
original defaults: both runtimes, Reverse Z off, and the shipped profile.

To extend an installer without recompiling an existing runtime cache, add
`additionalCaches` to its `package` settings, for example
`"additionalCaches": {"VR": "<preserved-cache>/VR"}` when compiling
`runtimes: ["SE"]`. Each additional runtime must be absent from the compile
selection, and its input directory must remain outside writable worker
directories. The worker validates its ABI and depth modes before compiling,
fingerprints its exact bytes across restart and publication, and includes it
in the final installer. Preserve these inputs unchanged until completion.

For portable collected requests, add `captureManifest` with the absolute
path to the frozen `config/shader-cache-captures/VR.json` inventory. Select
`runtimes: ["VR"]` and `depthModes: ["off", "on"]` for the VR release.
The worker passes the validated inventory to the canonical builder alongside
its normal shader inventory. The manifest must remain outside writable
worker directories; its hash joins the immutable inputs and is checked
before and after parsing. A different inventory requires a new task root.
Unsupported frozen builders, invalid records and an unselected captured
runtime fail before compilation. Compiler checkpoints cover captured
requests as well as the normal inventory.

For a combined SE/AE and VR build, select both runtimes and use
`"captureManifests": {"SE": "<source>/config/shader-cache-captures/SE.json",
"VR": "<source>/config/shader-cache-captures/VR.json"}` instead of
`captureManifest`. Each key must match its inventory's runtime. Both
inventories are validated and fingerprinted before compilation starts;
each runtime receives only its own collected requests. The two forms are
mutually exclusive. The worker completes both caches before assembling
the three-choice AIO installer.

For collected terrain tessellation stages, optionally add `terrainPrewarm`
as a list of absolute paths to exported `TerrainTessellationPrewarm.json`
manifests. Freeze these files after collection, outside `workspace`,
`state` and `output`. Their hashes join the immutable build identity;
changing an export requires a new task directory. Parsing verifies the hash
of the same bounded bytes it consumes, so a change between fingerprinting
and parsing cannot acquire the earlier identity. Invalid manifests do not
freeze a new task's input receipt. The frozen builder must
include `tools/terrain_shader_cache.py` and hull/domain stage support.
The worker retains exact input checkpoints for these standalone stages.
See the [terrain inventory contract](prebuilt-shader-cache.md#collected-terrain-tessellation-variants)
for accepted flags, bounds and depth projection.

For the three-choice release FOMOD (no cache, SE/AE, VR), select
`runtimes: ["SE", "VR"]` and `depthModes: ["off", "on"]`.
Both runtime cache choices then contain Reverse Z off and on variants;
no extra installer page or cache choice is needed. Preparing configuration
or validating manifests does not start the worker. Wait until collection
is complete before running or registering it.

The effective selection is part of the build and package identities.
Use a new task directory when changing the matrix or source inputs;
existing checkpoints and completed archives are never relabeled for a
different configuration. Completed-cache reuse validates the exact
requested depth modes and their record coverage.

For a complete AIO, add `package` with `version` (`csx<version>`),
`sevenZip`, `pwsh` and `archiveName`
(`CSX_AIO-<version>-Production-ShaderCache-FOMOD.7z`). A descriptive archive
suffix can identify the selected variants; names must start with the
matching `CSX_AIO-<version>-` prefix, end in `.7z`, and contain no paths.
Executable fields are absolute paths. Omit `package` to stop after the
selected runtime caches. The installer includes only those runtimes.

Run the copied Python worker with `--config <config.json>`, or run its
copied `Register-ReleaseWorker.ps1 -Config <config.json>` to register and
start a task for the current interactive user. Registration never takes
over a task with a different action, principal or ownership description.
It repairs the settings of its own task when invoked again.

## Recovery and limits

The scheduled task starts at logon and retries every five minutes. It
allows battery operation, has no execution time limit, does not wake the
laptop and does not prevent sleep. Windows suspends compilation during
sleep. After shutdown, interruption or process failure, the next run
reuses verified completed compiler checkpoints. Logon is required after
a reboot. No work executes while the computer is asleep or powered off.

The task root and individual writable destinations have OS ownership
locks, including workers with separate workspaces targeting one archive.
Archive names cannot overlap configured inputs or directories. A Windows
job object terminates compiler descendants when their Python owner dies.
Stopping the scheduled launcher can leave Python running; match the PID in
`state/status.json` to the live process command before stopping an owned
process. The status is a phase receipt, not a liveness heartbeat. Duplicate workers
exit with code 75; the scheduled launcher treats that as a benign skip.

Checkpoints verify compiler inputs, byte count, SHA-256 and shader stage.
Missing, corrupt or previously adopted raw outputs are recompiled.
Engine checkpoints retain the producer command for the canonical warning
policy. Legacy checkpoints containing warnings without that command are
recompiled; warning-free legacy records remain reusable. The worker keeps
the canonical warning handler for fresh compilation and checkpoint replay.
Helper checkpoints use the canonical compiler's bounded pool and replay
saved diagnostics. Older frozen compilers retain their existing invocation
path and warnings in the append-only worker log.
Rejected and interrupted output is retained; do not delete
checkpoints to recover from a quiet compiler. Compilation can be slow.

Input changes fail closed. Use a new task directory for different source,
core, compiler or worker implementations. Logs and atomic phase receipts
remain under `state`. After completion the launcher disables only its
verified owned task. Cleanup failure does not invalidate completed work.

For a worker-only diagnostic repair, preserve its old worker and state,
then freeze a new worker bundle and create a distinct state directory.
Retain the exact source, core, compiler, environment and workspace paths.
Copy checkpoint objects unchanged into the new state; the worker validates
their complete compiler inputs before reuse and writes a new input receipt.
Disable the old owned scheduled task before starting its replacement.
Do not edit historical receipts, compiler inputs or checkpoint identities.

Partial shader-tree copies are retained under `state/displaced` and
rebuilt from the verified source snapshot. Interrupted publication
directories and runtime output without a completion receipt are retained
there before the canonical publisher retries. Compiler, worker, source
and core fingerprints are checked again before publishing caches and
starting installer assembly.

Packaging fingerprints all core/cache bytes and installer inputs. Each
new archive is tested, fully extracted with CMake, structurally validated
and compared byte for byte with its stage before publication locally.
Stale archives are retained separately. Review CI results, release notes
and required attestations before any separate draft update or publishing
step; successful local packaging does not imply successful hosted CI.

## Focused checks

Run `python -B tests/release_worker_test.py` and
`pwsh -File tests/release_worker_task_test.ps1`. Set `CSX_TEST_FXC` to the
FXC executable and run `python -B tests/release_worker_compiler_test.py`
in the pinned environment for real interruption/restart coverage.
