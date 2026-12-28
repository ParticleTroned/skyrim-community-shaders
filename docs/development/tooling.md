# Developer tooling

The repository owns its Git-hook, pre-commit, and Windows build launchers. This keeps development independent of a particular Python installation, user `PATH`, global temporary directory, or Git Credential Manager state.

## One-time setup

Run this from any worktree:

```powershell
pwsh ./tools/setup-dev.ps1
```

From a normal (non-Codex-sandbox) PowerShell terminal, also run this once for
the current Windows user:

```powershell
pwsh ./tools/setup-git-user.ps1
```

That migration keeps fetches and public dependencies on HTTPS while routing
GitHub pushes through SSH for every repository.

The setup is idempotent. It:

-   creates a pinned developer-tool virtual environment under the common Git directory;
-   shares pre-commit hook environments across worktrees for each Windows account;
-   enables the tracked `.githooks` directory;
-   validates the pre-commit configuration and pre-installs hook environments;
-   configures this repository to use OpenSSL for HTTPS and explicit SSH URLs for GitHub remotes.

Set `CSX_GITHUB_SSH_COMMAND` before setup when an isolated environment needs
an explicit repository-local SSH command. Keep credentials and authentication
locations local.

The initial hook-environment installation can take several minutes. Let it finish; later commits reuse the same environments.

On Windows, hook caches are separated by account SID because Python creates
private environment directories. This lets desktop and sandbox accounts use
the same checkout without reusing inaccessible environments. Existing caches
are preserved. `CSX_PRE_COMMIT_HOME` still overrides the hook cache location.
Virtualenv's default metadata cache lives under the common Git tool directory;
an explicit `VIRTUALENV_OVERRIDE_APP_DATA` is preserved.
The Prettier hook pins its Node runtime so a new cache does not select an
unsupported prerelease from Node's download index.

For capture builds and the VR stereo integration contract, see
[Building CSX with RenderDoc](renderdoc.md).

## Settings search metadata

The DLL build runs `tools/generate-control-catalog.py` to produce immutable
control metadata from feature settings methods and built-in menu pages.
It follows literal labels through UI helpers, lambdas and typed field
tables. It never runs a page to discover its controls. Dynamic asset names
and arbitrary C++ expressions are not inferred; their containing feature
remains searchable.

The menu creates its index lazily and caches query results. Closed menus
perform no search processing. Navigation selects existing pages and tabs;
it never invokes a button or edits a feature setting. Use
`MenuUI::NavigationChoice` only for UI subpage selectors, never for rendering
values. Common widgets report their rectangles for scrolling and highlighting.
Controls behind additional conditions can require manual navigation after
opening the page. Add parser coverage when introducing another UI declaration
pattern, rather than hard-coding a second list of labels.

Run `python tests/control_catalog_test.py` to check extraction without a
build. `SettingsSearch` and `SettingsUI` are controller tests for query policy
and the shared widgets. The DevBench menu tool exposes `search_settings`,
`reveal_setting` and `search_status`; revealing requires an already open menu
and respects measurement, dialog and section guards. A queued result does
not establish that its control is visible.

## UI preferences through DevBench

The menu tool's `ui_preferences` action reads the current UI preferences.
An optional `uiPreferences` object applies a partial boolean patch, for
example `{"Menu":{"SkipClearCacheConfirmation":true}}`. These flags follow
the existing deferred UI preference save path without saving graphics edits.

The menu tool's `startup_memory_status` action reports the startup-only
128 GiB commit-capacity check without querying Windows again. A pending
warning captures game input and uses the desktop/VR menu canvas. Use
`startup_memory_acknowledge` with an explicit `acknowledged` boolean, then
`startup_memory_continue` to exercise the two separate user actions.
`startup_memory_exit` requests normal game-window shutdown while pending.
Acceptance is process-local; none of these actions can rearm a completed
check or change paging-file settings. Query failures allow startup. The
existing footer remains the only ongoing memory feedback. `StartupMemory`
and `StartupMemoryUI` cover decision boundaries, allocation advice, modal
interaction and small-window layout without changing the host's pagefiles.

Feature pages registered for profiling or performance tuning show inline FPS,
Frame, GPU and CPU values while their header is visible. The row uses the
existing body font, fixed numeric slots and neutral labels/units, wrapping
at narrow widths. There are no counter boxes or visibility toggle; the old
`ShowFeaturePerformanceCounters` setting is ignored when loading settings.

The strip reads the shared live timing source only while visible and never
enables pass profiling or requests a profiler capture. SteamVR uses its
completed compositor history with profiling off. Frame/FPS use timestamp
differences between consecutive completed frames, including reprojection
pacing. The first frame after a reset or missing history has no cadence
sample; CPU/GPU remain independently available. OpenComposite (including
Unleashed) instead retains observed stereo pose cycles: Frame/FPS use
pose-ready cadence, CPU measures poses ready to the final eye submission,
and GPU uses asynchronous D3D11 timestamps over that application interval.
These GPU values exclude the OpenXR compositor; OpenComposite's reported
GPU estimates are never used. Invalid/disjoint queries remain unavailable,
and pending queries have a 250 ms publication deadline. Each overlay update
must contain a timing reader to keep sampling active. Without one, the next
renderer observation only closes any outstanding query interval, then idle
hooks perform an atomic gate check without clocks, locks or query polling.
Reopening starts fresh history. The performance
status `metricDefinitions.source` and trace `timingSource` distinguish
`opencomposite_application`, `steamvr` and flat timings; OpenComposite's
completion lag is asynchronous, and its timestamps use the steady clock.
SE/AE readers activate CSX's QPC render-to-present CPU counter and
asynchronous D3D11 whole-frame GPU timestamps without enabling pass profiling.
They share the existing query ring with explicit profiler captures and stop
when no reader or capture remains. These values are unavailable with D3D12
frame generation; missing values display `--`.
Closing the menu or leaving the header out of view stops its polling. Measurements
started separately retain their existing lifetime.

Feature edits also provide passive colour feedback: green for lower frame
times or higher FPS, magenta for the reverse. The visible header compares
four quarter-second blocks before and after a one-second settling period,
using the tuning statistics' `p <= 0.05` rule and a minimum change of both
2% and 0.1 ms. Colours last five seconds. Missing samples, timing-source
changes (including during settling), hidden pages and menu closure
invalidate the comparison. Rejected transactions discard feedback;
unchanged transactions do not restart it. This is
a live change cue, not a controlled feature-cost measurement; scene changes
can affect the result.

Feature timing pages, tuning summaries and quick scans share the ownership
registry in `src/Utils/FeatureProfiling.h`. Register aliases when a feature's
passes use another namespace; a more specific alias takes precedence over
an enclosing owner. Subtotals sum self times to avoid counting nested work
twice. Shared world, deferred, grass and water stages remain context rows
without an isolated feature subtotal. A feature needs a safe runtime
on/off path before it can offer a cost comparison.

CPU views use immediate CPU publications, independently of pending GPU
queries. Feature views request only the selected CPU or GPU capture mode.
Tuning summaries and feature tables retain intermittent passes throughout
their rolling window. Clearing history resets both tables and graphs; retirement of
an idle pass preserves the graph. Repeated draws can grow an active
profiler query pool to 4096 slots per frame, reusing those queries in later
captures. Startup allocation remains unchanged. Allocation failure keeps
CPU timing and marks GPU coverage incomplete.

Feature-specific DevBench settings and reload controls reuse menu mutation
locks. Inspection remains available during measurements. Changed settings
and resource reloads invalidate previous comparisons; unchanged patches
retain them. These automation adapters are compiled only in DevBench builds.

## Daily commands

CSX compiles its pinned CommonLib fork from source. Its build sets
`COMMONLIB_BUILD_FROM_SOURCE=ON` before adding the dependency, so a cached or
explicit upstream prebuilt bundle cannot bypass the fork's runtime fixes.

CommonLib fork pins use the full upstream semantic version followed by
`-csx`, for example `19.0.0-csx`, without a `commonlib-` or `v` prefix.
Further fork revisions of the same upstream release append a revision,
such as `19.0.0-csx.1`, then `.2`. Published tags are immutable.

Keep `ng` as the fork's single permanent development branch, with `origin`
pointing to the CSX fork and `upstream` to `alandtse/CommonLibSSE-NG`.
Start each update from `origin/ng`, preserve upstream merge ancestry, and
retain the fork's fixes unless upstream provides a verified equivalent.
Review and validate the changes before publishing `ng` and its release tag;
then commit the exact tagged submodule revision here on `main-VR`, preserving
this repository's linear history. Remove temporary review branches only
after integration and after checking that no open PR still uses them.

The fork's semantic-release workflow is restricted to the upstream
repository. Its CMake and vcpkg versions retain the upstream base version;
the CSX revision is recorded in the tag. CommonLib 19 also requires the
`wchar` feature of spdlog; keep it in CSX's dependency manifest when updating
the fork.

```powershell
# Run Git with this worktree as a command-scoped safe directory
pwsh ./tools/git.ps1 status --short

# Run hooks on staged files, as Git does before a commit
pwsh ./tools/pre-commit.ps1 run

# Validate a branch diff
pwsh ./tools/pre-commit.ps1 run --from-ref origin/main-VR --to-ref HEAD

# Configure or build with a sandbox-safe temporary directory
pwsh ./tools/cmake.ps1 --preset ALL
pwsh ./tools/cmake.ps1 --build build/ALL --config Release --target controller_tests

# Record the complete DLL, controller, shader and preset validation
pwsh ./tools/validate-local.ps1

# Diagnose the complete local toolchain and remote connectivity
pwsh ./tools/dev-doctor.ps1 -Network
```

Do not set Windows user-level `TEMP` or `TMP` to a repository path. Do not inject those variables through Codex `shell_environment_policy`. The Windows sandbox helper initializes before spawned commands and can fail when its own temporary directory is inside a managed writable root. The CMake and pre-commit launchers set temporary paths only after the command process has started.

Codex read-only and mutating commands can run under different isolated Windows
identities. The Git launcher adds only the current worktree as a command-scoped
`safe.directory`; it never adds `safe.directory=*` or changes the user's global
safe-directory list.

### FidelityFX on Windows

The DX11 shader compiler can exceed the Windows path limit when it adds
permutation names and hashes. CMake measures the SDK's shader paths and
uses PowerShell to create short directory junctions only when needed.
Later configurations verify and reuse them. Generated files stay in the
selected build tree. Reconfigure an existing build in place to pick up
the fix, then rerun the same build command.

Junctions live under `build/.ffx` or, for deeper checkouts,
`%LOCALAPPDATA%/CSX/ffx`. To choose another writable local directory, pass
`-DCSX_FFX_SHORT_ROOT=<short-absolute-directory>` when configuring. CMake
rejects an existing junction that points at a different directory.

## GitHub transport

Repository remotes use SSH for authenticated Git operations. Public pre-commit and dependency sources remain HTTPS. Avoid a global `url.git@github.com:.insteadof=https://github.com/` rewrite because it silently converts public tool downloads into authenticated SSH operations.

The user setup replaces that rule with `pushInsteadOf`, which applies only to
pushes. Repository launchers also isolate public tool downloads from a legacy
broad rewrite, so pre-commit remains usable before the user migration is run.

GitHub CLI authentication is separate from Git SSH authentication. `git fetch` or `git push` can work while `gh auth status` reports an invalid API token. Reauthenticate `gh` only when CLI/API features are needed; Git commits and pushes do not depend on it.

On Windows, this repository selects Git's OpenSSL backend to avoid Schannel-specific failures. The setup is repository-local and does not replace credential settings for unrelated hosts.

The launchers propagate the repository's OpenSSL and explicit SSH settings to
recursive child Git processes. This keeps public and nested submodule fetches
on HTTPS while allowing authenticated child operations to use the same strict
SSH identity as the superproject.

`tools/cmake.ps1` honors an explicit `VCPKG_ROOT`, then checks `vcpkg.exe` on
`PATH` and installed Visual Studio instances. The discovered root is scoped to
the launcher process. On Windows, the launcher also imports the x64 MSVC
environment from the installed Visual Studio instance when it is not already
active. This keeps Ninja builds independent of the shell used to launch them.
Set `CSX_VSDEVCMD` to select a specific `VsDevCmd.bat`. Without that override,
a valid `VSINSTALLDIR` takes precedence over installation discovery so that
repairing an incomplete MSVC environment retains the active toolchain and
SDK state. Active installations with an unavailable path, missing
`VsDevCmd.bat`, or missing MSVC tools fall back to discovery.
`tools/dev-doctor.ps1` validates both `vcpkg.exe` and the toolchain file
instead of treating CMake alone as a complete build toolchain.

The launchers keep vcpkg downloads, registries, and binary archives in the
shared `csx-tools/vcpkg` directory under Git's common directory. This avoids
depending on a writable user-profile cache in isolated environments and lets
worktrees share immutable package artifacts. Explicit `VCPKG_DOWNLOADS`,
`X_VCPKG_REGISTRIES_CACHE`, and `VCPKG_DEFAULT_BINARY_CACHE` values are
preserved. The doctor verifies that every active cache path is writable.

In a Codex sandbox, the launcher also routes vcpkg assets and the pinned
FidelityFX runtime downloads through the managed Python TLS stack because the
native Windows downloaders cannot access the interactive user's Schannel
credentials. This fallback is not enabled for normal developer sessions and
never replaces an explicit `X_VCPKG_ASSET_SOURCES` setting. Every FidelityFX
download remains SHA-256 verified, and matching cached files are reused.

## Skyrim VR control routing

Use the installed `skyrim-vr-automation` skills and read the selected protocol
before operating the game. Paths below are relative to that automation bundle
or its maintained source checkout. They identify existing controls, not new
protocols to combine into a replacement runner.

| Request                                                   | Existing entry point                                                                                      |
| --------------------------------------------------------- | --------------------------------------------------------------------------------------------------------- |
| DevBench discovery and calls                              | `skills/devbench-control/SKILL.md`                                                                        |
| CSX pass profiling                                        | `tools/profiler-control/Measure-CSXProfiler.ps1` and `Compare-CSXProfiler.ps1`                            |
| Save-load frame times with CPU stacks/waits (`gameft-sw`) | `tools/gameft-sw/Invoke-GameFtStackWait.ps1`                                                              |
| Reload-paired frustum OFF/ON (`frustrum`)                 | `tools/frustrum/Invoke-Frustrum.ps1`                                                                      |
| Settled depth-control matrix (`depthc`)                   | `tools/depthc/Invoke-DepthC.ps1`                                                                          |
| User-guided hotspot walk                                  | `tools/hotspot-sw/Invoke-HotspotSw.ps1`                                                                   |
| COC, menu-transition, static COC, and fidelity assays     | The exact `simple-coc`, `simple-coc-5`, `simple-csm`, `simple-csm-rs`, `static-coc`, or `fidelstab` skill |
| Recorded routes with Tracy and fpsVR                      | `tools/devbench-control/tracy-replay.md`                                                                  |
| Render-scale qualification or tuning                      | The explicitly requested qualification or vendor tuning skill                                             |

For a custom scene comparison, reuse the applicable existing collectors and
logger helpers without invoking an unrelated save-load or transition assay.
Preserve the requested order and scene. Before separate matched windows,
reset noon, verify `gameHour` in `[12, 12.05]`, and settle at least five seconds
unless the selected protocol specifies another rule. Check the required live
capabilities before starting any recorder. A production DLL can expose core
DevBench controls without registering the CSX profiling bridge; a process or
generic scenario dispatcher does not prove profiler availability.

### Standard comparison replays

DevBench's shared recording library can drive the same route with CSX or
Open Shaders. Confirm the installed files with `recordings action=list` and
their metadata with `recordings action=describe` through the selected
DevBench transport before choosing a route.

| Recording                           | Recorded duration | Declared runtimes |
| ----------------------------------- | ----------------- | ----------------- |
| `DragonsreachTorchThirdPerson.json` | 61.5 seconds      | SE, AE, VR        |
| `GuardianStonesToWhiterun.json`     | 90.6 seconds      | SE, AE            |

Start with Dragonsreach for a short VR comparison. Its recording declares
VR compatibility but contains no recorded headset tracking, so use the same
fixed headset pose in both runs. Do not bypass the outdoor route's runtime
restriction to claim a comparable VR result. Durations above describe the
recorded path, excluding scene restoration and warm-up; check the installed
recording rather than relying on its filename for the actual endpoint.

For a simple comparison using the existing controls and collectors:

1. Use the same recording, modlist, scene, equivalent feature settings,
   actual render resolution and VR presentation settings for both renderers.
   Match weather and time using the comparison rules above.
2. Finish shader compilation and warm the route before measuring. Restore
   the same initial scene, camera, equipment and toggle states for each run;
   a replay can contain commands as well as movement.
3. Replay through `record action=replay` at normal speed, with scene
   restoration enabled and asynchronous completion tracking. Use the
   existing fpsVR logger helpers below for whole-frame CPU/GPU timings.
   Compare the active route window, excluding loading and warm-up, and
   verify the final scene and replay result rather than scheduler completion
   alone.
4. Report mean and tail frame times in milliseconds, with equal repetition
   counts and any unmatched settings. CSX pass timings alone do not measure
   the whole-frame difference between renderers.

When Tracy capture is requested, follow the maintained
`tools/devbench-control/tracy-replay.md` protocol in full. This route guide
does not replace a named protocol's timing, ownership or validation rules.

### fpsVR and CSX measurements

fpsVR records whole-frame CPU/GPU timings. VR FPS Stabilizer owns adaptive
settings; it is a different tool. CSX's internal profiler measures its
instrumented passes and does not replace fpsVR whole-frame timings.

The maintained fpsVR logging helpers are in
`tools/gameft-sw/protocol/Invoke-SaveLoadTimingV2.ps1`. They use the installed
`fpsVRcmd.exe logging_startstop` command, inspect raw CSV growth, and preserve
recording ownership. Reuse them with the selected protocol's rules. Do not
restart fpsVR or SteamVR to repair a measured run. An exit code of zero with
`Can't connect to fpsVR` is a failure. The command and recording hotkey both
toggle state: never issue both to repair an uncertain acknowledgement.

When the user requests the configured recording shortcut, read its actual
fpsVR binding and observe the resulting logger state. Skyrim's DevBench
`input` tool injects game input, not a Windows shortcut for another process.
Use the established desktop control when available; do not substitute mouse
automation or invent a key injector. Verify advancing samples in the pinned
raw CSV before measurement, and stop only a recording owned by this run.

### MCP configuration, readiness, and visibility

Check these separately: the configured server name and endpoint, a successful
live handshake/health result, and tool definitions visible to the current
client. Search the complete callable catalog, including deferred tools.
Missing definitions alone do not establish that a server is unconfigured.
An unsupported `resources/list` method is not a failed MCP connection.

DevBench's endpoint runs inside Skyrim and is unavailable while the game is
closed. Follow `devbench-control` when choosing a transport: callable direct
tools are mandatory; the existing controller is permitted only when the skill
and selected protocol allow it before the first live call. Never improvise
HTTP requests or mix live transports. Runtime metadata's `exe` expectation
matches the health executable name; retain the full physical executable path
in the process identity rather than substituting it for that name.

For managed Ghidra, use this repository's
`tools/ghidra-mcp-control.ps1 status -Compact`. An enabled HTTP configuration
connects to a service; it does not launch Ghidra. When starting Ghidra is in
scope, the existing controller's `start` action can reuse its saved project.
Require endpoint readiness, binary-list readiness, and the expected program.

`setup-ghidra-mcp.ps1` installs a pinned revision of
`ParticleTroned/GhidrAssistMCP`, including its headless observe backend.
Stop the managed Ghidra session before reinstalling the extension, then
start it with `-LauncherMode pyghidra-headless` for Python 3 support.
On 64-bit Windows, `dbg.attach(pid, mode='observe')` opens a persistent
read-only process handle. `dbg.status()` reports `backend: windows-readonly`;
`dbg.detach()` closes that handle without stopping the target. GUI sessions
retain the upstream TraceRMI implementation.

The headless backend supports live reads, module and region enumeration,
and bounded searches of up to 16 MiB per call. Reads fail on inaccessible
memory instead of returning cached zeros. It does not provide a trace,
historical snapshots, registers, stacks, debugger commands, breakpoints,
writes, or suspension. Default/invasive attach is rejected. For differently
named programs, use `dbg.use_image(module_name)` explicitly before static
address translation; this mapping does not establish binary identity.
No live read falls back to the program database. The backend tests live in
the GhidrAssistMCP fork. The controller discovers `list_open_programs` on
current servers and retains `list_binaries` compatibility for older ones.

A client can retain a failed startup after the server becomes healthy. Prove
server readiness before requesting a client refresh. Refresh that client's
MCP connection after its required services are ready; do not reinstall or
repeatedly restart a healthy server. The supported client configuration and
restart controls are described in the
[official MCP guide](https://learn.chatgpt.com/docs/extend/mcp?surface=cli).

## Recovery

Run the doctor before changing global configuration or deleting caches:

```powershell
pwsh ./tools/dev-doctor.ps1 -Network
```

The doctor reports stale worktree registrations and temporary Git objects but does not delete them. `git worktree prune --verbose` removes registrations whose worktree paths no longer exist; it does not delete branches. Preserve shader caches and build outputs unless a task explicitly requires rebuilding them.

After confirming that no Git operation is running, remove only abandoned Git
`tmp_obj_*` files with:

```powershell
pwsh ./tools/clean-git-temporary-objects.ps1 -Apply
```

The cleanup refuses to run while Git-related processes exist and validates that
every target remains inside the common Git object directory. It does not run
`git gc`, remove branches, or touch build and shader caches.

## Optional NVIDIA hardware counters

Developer builds can enable Nsight Perf with `DEVBENCH_BRIDGE=ON`,
`NVPERF_SUPPORT=ON`, and `NVPERF_SDK_ROOT` pointing to an installed SDK.
The build requires the SDK explicitly and never downloads it. These
counters cover the D3D11 immediate context, including VR; they do not
measure separate D3D12 neural-rendering queues.

Capture ranges do not change the saved Frame Annotations preference.
Detailed engine hooks still require that preference at startup; enabling
hardware capture does not install additional hooks. D3D tool detection is
refreshed at renderer setup and player-view entry. Named CPU/GPU pass
timing remains available independently of external annotation consumers.

## Production performance API

The developer bridge's `communityshaders.performance` profile controls
include `edit_profile_feature`, `apply_profile_feature`,
`restore_profile_feature`, and `close_profile_feature`. Editing uses the
native feature UI and changes the running game. Apply stores that feature's
reviewed performance values in MyPerformance and saves normal CSX settings;
Back retains live changes. Restore returns to the settings captured when the editor opened
without writing files. `included_features.editingFeature` identifies the
open editor.

`capture_current_profile_settings` saves reviewed performance settings and
feature choices to MyPerformance and saves normal CSX settings. Visual and
unreviewed settings do not enter new performance snapshots. Version 1 and 2
profiles remain readable; legacy non-performance data stays in stored
profiles but is excluded when applying or exporting them. A saved feature
section supersedes its named quality preset. Visual profiles export reviewed
appearance fields and supported feature switches. Their switches and later
manual changes take priority over Automatic and other performance presets;
performance quality settings remain independent. Imported legacy Visuals
profiles without switches leave feature switches unchanged. `visuals_status`
reports `visualFeatureOverrides` when a current switch differs from the
authored value. Performance profile application suspends scene settings and
restores them afterward; runtime capability guards remain active. Failed
transactions report restoration errors. Choice status covers
switches, upscaling and named presets; it does not assert equality of every
custom setting.

For session conflicts, `import_profile` reports explicit choices and
settings in `unavailableFeatures`. `apply_profile` reports skipped targets
once in `skippedUnavailableFeatures`. Automatic startup and profile matching
respect the same availability checks. Included Features shows conflicting
controls as read-only. Recapturing MyPerformance retains saved preferences
for those controls. Examples include Texture Streaming with SPS and Terrain
Tessellation with Smooth Terrain. SPS leaves the other Light Limit Fix
controls available. Its native shadow-culling settings remain local.

Visuals profiles validate conflicting features against their factory
schemas so a known plugin conflict can suspend a feature without blocking
the rest of the profile. Missing required features and invalid settings
still undergo the usual compatibility checks.

A visual pack may contain only `csx.featureSwitches`; omitted features keep
their current switches. Particle-light appearance and placed-light scope,
and the LOD water-reflection switch, travel with visual settings. Explicit
edits to active scene fields update the cached base as well as personal
ownership, so later scene changes and restoration retain the edited value.

If Neural Rendering is enabled and a performance preset requests an
incompatible upscaling profile, the current upscaler remains selected and the
result reports the skipped choice. A Visuals profile that requests indirect
lighting may require a restart for Screen Space GI resources; `visuals_status`
reports `indirectLightingRestartPending` until the resource change takes effect.

The read-only `hardware_status` action (performance API 1.1, schema 2) returns
`result.hardware`: cached CPU/GPU identity, desktop/laptop classification,
RAM/VRAM capacity, policy version and separate rendering/texture-memory
recommendations. It needs no active measurement or initialized menu and
never queries drivers or applies presets. The developer performance tool
exposes the same action and hardware schema. Unknown models and power limits
remain explicit; recommendations are hardware estimates, not measured FPS.
Known discrete VRAM is classified independently of desktop/laptop detection;
unknown or integrated memory is never treated as a dedicated VRAM budget.
The developer action accepts only `action` and optional `expectedBuildId`.

Production builds expose `csx.performance` 1.1 through the public registry
in `include/VRAPI/CSserviceapi.h`. `CSperformanceapi.h` defines its bounded
JSON transport. Requests require `contractMajor: 1`, `clientId`, `commandId`
and `action`; `expectedBuildId` can pin the loaded producer. Reuse a command
ID only for an identical mutation retry. Receipts have bounded retention.
Status requests are fresh and do not enter the command journal.

The service forwards quick scans, three-scan batches, feature comparisons,
upscaling sweeps and saved-result exports to the existing UI controllers.
Accepted measurements wait for game-thread confirmation of idle-camera
suppression before collecting samples. Pending requests remain cancellable;
missing camera or INI dependencies fail the run without blocking restoration.
Three-scan results report the equal-weight mean and standard error across
the three scan means within that run, with three seconds of stable rendering
between scans. The first scan also requires three seconds of stable rendering.
Scene settling overlaps fpsVR preparation; recorder readiness gates capture
without restarting the settling period.
Quick scans and batches reject an open game menu before starting a run,
with `accepted: false`, `errorCode: game_menu_open` and a readable `message`.
Input-owning windows also block scans when a menu mod disables pausing;
ordinary HUDs and passive cursor/fade layers remain eligible.
The UI shows the same reason and leaves CSX open so the player can close
the game menu and retry. Opening a game menu during settling or capture
stops the scan with an explicit reason and preserves completed repeats.
Repeated runs remain separate experiments; session reports compare them in
adjacent columns. HTML comparisons are limited to the current game session;
earlier sessions remain available as individual saved runs. Rows without a
numeric value in any compared run are omitted; missing values in retained
rows are shown as Unavailable. Incomplete triplicates retain their individual
values without an aggregate. Optional
fpsVR recording is verified through CSV growth. Starting a measurement stops
any confirmed active recording before starting a fresh CSV for that run.
The fresh recording stops after the batch; fpsVR stays open. An unconfirmed
interruption omits fpsVR rather than sending another start toggle.
An unproven stop is reported explicitly without sending a second toggle;
valid timing data survives a recording cleanup failure. Active logging is
read from its selected CSV rather than rediscovering the directory per poll.
Each quick scan also saves CSX's native whole-frame interval, FPS, CPU and
GPU measurements independently of fpsVR. They use the live Performance
Tuning panel's sample definitions and retain per-metric sample counts.
FPS is 1000 divided by the scan's mean frame interval. Timing epoch changes
invalidate the native whole-frame aggregate instead of mixing clocks.
Missing or invalid native samples invalidate the affected metric. Desktop
samples wait for GPU resolution before entering their matched window.

HTML exports begin with offline CPU/GPU bar charts and links to the existing
measurement details. Filter to one run or compare visible runs, and sort
features by GPU/CPU mean, absolute change from the first compatible run,
standard error, or name. Sorting uses visible values within each compatible
measurement group. Missing references and mismatched coverage do not yield a
change. Scales remain fixed while filtering.
Self-times, whole-frame timings and measured On/Off costs remain separate;
different runtimes, definitions, sources or coverage are not subtracted.

Bars show the recorded mean and whiskers show one standard error. Median
markers use the retained sampling basis: quick-scan means across repeats,
current-minus-comparison block medians for cost scans, or the stored fpsVR
sample median for a single capture. Missing or incomplete samples do not
produce a median. CSV exports append `median` and `median_basis`. Values and
settings remain available without JavaScript; only sorting and run filtering
require it. Large chart sets have a disclosed rendering limit, with complete
values retained in the detailed tables and metadata.

Measurements capture the active CSX UI theme as presentation metadata.
Reports use the last included theme, flattening translucent surfaces to
opaque colors for offline readability. Older records fall back to the
default palette shared with the CSX menu. Exporting performs no live ImGui
access and adds no idle render work.

The full feature-cost scan measures current and Off states for three seconds
each, retaining six 500 ms blocks per state for uncertainty. Generic initial,
Off and restoration settling take 0.5 seconds each. Feature-specific temporal
requirements override these generic waits in both directions: Upscaling uses
2/10/2 seconds, Skylighting 5/1/5 seconds, and Terrain Blending 2/3/2 seconds.
Readiness is checked before sampling and after restoration. No extra gap is
added between features. Standalone comparisons and upscaling sweeps retain
their established timing protocols.

Full scans have a five-minute budget. The controller reserves restoration
time, rejects plans that cannot fit, and retains completed results if delays
prevent completion. A deadline never turns an unfinished comparison or
unconfirmed restoration into a successful result. The saved run includes its
`timingPlan`; `availableFeatureCosts.batchTiming` and `featureBatch` expose
the planned per-feature waits, expected duration and maximum duration.

An export requires an explicit destination directory. Only the initiating
client can cancel its measurement, and ownership is tied to its saved run
identity. Starts and feature changes reject an active bounded profiler capture. Poll `status` for progress and
`results_status` for asynchronous export completion; acceptance is not
completion. Calls before menu initialization fail without changing state.

For external profiling, `csx.profiler` 1.3 preserves the earlier ABI prefixes
and adds access to existing invalid CPU/GPU frame counts and the current
bounded-session state. Continuous profiling is separate from a bounded
capture; use `GetCurrentCapture` to test capture admission. Consumers must
check these alongside capture completion. Enabling/disabling the profiler
or clearing history is refused while a bounded capture is running.
Disabling cancels unresolved GPU samples without further query polling;
already published pass histories remain available. Open scopes finish
unwinding and close their GPU interval at the next frame boundary. Stopping
a stutter recording also stops new detection and shader observations;
its writer still drains captured data and generates the final reports.

Build production comparisons with `DEVBENCH_BRIDGE=OFF` and
`TRACY_SUPPORT=OFF`. The performance interface reports instrumentation flags
so an external adapter can reject instrumented producers. Registry discovery
and the new API add no update hook, timer slots, trace buffers or periodic
work. Requested scans and screenshots retain their normal measurement cost.
The optional DevBench performance profile is built in the DevBench repository;
CSX does not embed its transport, orchestration or polling.

For stutter-journal CPU phases and offline WPR stack joins, see
[profiler stack correlation](profiler-stack-correlation.md).

The menu DevBench action `set_shallow_water_strength` accepts a finite
`shallowWaterStrength` from 0 to 1 and stages the Unified Water shallow-stream blend.
Read it through the feature API `settings` action with
`featureShortName: "UnifiedWater"`; persist it through `feature_settings`
with `feature: "UnifiedWater"` and `settingsOperation: "save"`. The control
uses refraction depth, rounded shore/depth fades and no neighbouring depth
search. Vertex-alpha-depth materials retain their native blend. Legacy
shallow strength and explicit off settings migrate when loaded.
