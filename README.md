> **Unofficial fork notice**
> This is an unofficial fork of [Skyrim Community Shaders](https://github.com/doodlum/skyrim-community-shaders)
> by Doodlum & contributors. It is not affiliated with or endorsed by the Community Shaders team.

NOTE: This repository does not contain any effects 11-related code from upstream !!!

# Community Shaders Expanded (CSX) – Unofficial Fork

SKSE core plugin for community-driven advanced graphics modifications.

Community Shaders Expanded (CSX) restores (and extends) Particle Lights functionality removed after Community Shaders 1.3.6. It also enables Screen Space Shadows (SSS) in VR again while remaining compatible with SE and AE. While SSS is not perfect in VR, especially when using upscaling, the visual benefits outweigh the potential bugs for me. Using SSS version 1.2.1 is recommended.

This fork inherits the original GPL-3.0-or-later license with the Modding Exception and Linking Exception (see below).

## Repeatable performance scans

For a manual walk, open **Dev Tools > Stutters > Stutter recording**.
Set **CPU jump (ms)** and **GPU jump (ms)** independently (0.1–100 ms;
default 3 ms). Each valid CPU and GPU timing is compared with its own
recent baseline for the same source. A jump triggers when the timing exceeds
the median of up to 60 preceding valid eligible observations by more than
the chosen amount. Detection needs at least 10 observations per baseline;
sustained changes gradually become the new baseline. **Advanced jump
thresholds** replaces the two shared controls with independent per-source
limits: OpenVR CPU/GPU and engine-update CPU in VR, Present-based CPU/GPU
in SE/AE, and CSX CPU/GPU passes on all runtimes. All default to 3 ms.

Optionally enable **absolute CPU/GPU caps** to record timings above separate
fixed limits, including during baseline warm-up. Caps default to 11.6 ms
when enabled. In VR, completed OpenVR CPU and GPU timings and CSX instrumented
pass totals have separate baselines. Dropped OpenVR frames trigger immediately.
Mispresentations trigger only when their count increases by more than 0.5
above its recent median after 10 eligible observations. A persistent nonzero
count alone does not repeatedly trigger; raw counts remain in saved frames. The OpenVR CPU value is render/submission CPU plus compositor
render CPU time; its GPU value is total render GPU time. Observations have
independent frame identities and can be missed if history catch-up is
insufficient. OpenVR eligibility uses the frame context when the sample
arrives; observed gaps in OpenVR frame IDs and unavailable history reads are
counted. Pass totals do not necessarily cover the entire CPU or GPU
frame, and CPU pass times include waits. VR engine update records elapsed wall
time of the main update call, including waits; it can overlap rendering and
is not the total CPU time of every game thread. Completed updates are recorded
with start/end timestamps and frame IDs; their arrival frame is not an exact
mapping. Frame-context snapshots classify update intervals, and intervals with
unknown eligibility do not trigger. Completed updates awaiting context when
recording stops are saved separately as unclassified intervals. Update loss,
unknown eligibility and unclassified counts are reported. In SE/AE, Present CPU
covers the measured thread between accepted Present boundaries, excluding the
Present call itself; Present GPU covers the D3D11 timestamp interval. Failed,
unsupported or missing measurements remain unavailable rather than becoming
zero. The DX12 frame-generation Present path is unsupported.

Stop A/B testing before recording. Enable **Record stutters**, adjust the
thresholds, then close the menu to start. Reopening the menu pauses detection.
Changing a threshold finalizes the current recording and starts a new file
with fresh baselines after the menu closes. Previous files are preserved.
Recording temporarily enables profiling if needed and restores it after the
final drain. Recording is available at Info logging, starts off in each game
session, and respects **Hide Overview Tabs**.

The recorder saves `CSX-ProfilerIncidents-*.jsonl` in the SKSE log folder.
Incident windows retain engine-frame CPU/GPU pass self times, nearby frames,
location, loading/compilation context, and pass increases for every trigger
source. Pass comparisons use available values in up to 60 preceding eligible
frames, including detected frames, with at least 10 valid values per pass.
Missing CPU or GPU data does not invalidate the other domain's comparison. Up to 120 preceding and 60
following frames are retained around incidents; adjacent incidents are grouped.
Loading, paused, and open CSX menu frames do not trigger incidents, except
that a previously eligible engine update can be reported when its result
arrives later.
Completed OpenVR observations retain their own frame identities;
they are not assumed to match a particular engine frame. Missing timings and
dropped packets remain explicit. Timing packets that outlive their bounded
frame context are counted as unmatched, separately from queue drops. Jump records contain the prior baseline,
increase, sample count, and trigger domain; unavailable comparisons are `null`.
A pass increase is evidence of correlation, not proof of the underlying cause. Recording uses the production profiler
without requiring DevBench or Tracy, but active profiling has measurement
overhead. Latest NR queue GPU timings are retained separately from pass totals.
**Detailed world rendering** adds optional coarse timings for initial batches,
blended decals, effects, cubemap captures and shadow masks. These are engine
hook boundaries, not exclusive material or feature costs; they can contain
nested CSX passes. Untimed world work remains in `SharedScene::World`.
The recorder admits up to 16 scopes per engine frame on the profiler owner
thread. Skipped scopes, missing effects-hook coverage and incomplete timings
are reported. Detail scopes share the pass query capacity and add recording
overhead. Earlier files cannot acquire a breakdown that was never recorded.

With recording and profiling off, the recorder makes no clock reads, timing
queries, allocations, locks or file writes and starts no worker. Small flag
checks and hook dispatches remain; this is not a claim of literally zero CPU
instructions or measured frame-time equivalence.
Stop allows a short asynchronous drain; check the displayed completion/error
state. Recording stops with an explicit error at the 256 MiB file limit.

In **Performance Tuning > Quick scan all features**, select **3 scans +
automatic CSV**. CSX closes the menu, waits for five seconds of rendering
readiness, then captures three 300-frame scans with at least ten seconds
between them. Readiness settling occurs within each gap and can extend it.
Keep the scene and headset still. The menu shortcut cancels the batch;
completed repeats and the reason for interruption remain in the saved run.
Scans use your current feature settings without changing them.
Completed repeats are checkpointed during the gaps; result-file activity
must finish before the next scan settles and captures.

One CSV and its JSON record are saved automatically under
`<SKSE log folder>/CSX/Performance`. **Saved results** can open that folder.
Exports include the compiled source commit, Build ID, modified-source flag,
repeat number, settings and UTC capture markers. The profiler reports
instrumented feature self-times, not the saving from disabling a feature.

In VR, **Include fpsVR when running** optionally uses `fpsVRcmd.exe` from
the already-running fpsVR installation. It needs neither DevBench nor a
keyboard shortcut and does not launch fpsVR. CSX verifies advancing raw
CSV samples before scanning, keeps an existing recording running, and
stops only a recording it started. If fpsVR is unavailable or its recording
cannot be verified, the profiler scans continue and record the omission.

With this option selected, CSX also saves a combined HTML report. It matches
the raw fpsVR CSV to each scan using SteamVR system time, preserving the
original CSV. The report separates whole-frame CPU/GPU mean, median, p95
and p99 from profiler self-times. The matched window uses the latest
completed compositor timestamps at capture request and resolution. Its
boundaries are approximate and include profiler query completion latency.
Missing coverage or a clock reset produces an explicit omission rather
than a guessed match. Saving and matching run after measurement.

CSX also updates a **session HTML** after each finished measurement. It
combines that game's runs in one report, including runs from different
saves or settings. Each run has expandable feature settings, scene and
hardware details, and build information. Use **Saved results > Open
session HTML** or **Export session HTML...**. Starting a new game process
creates a new session report; previous reports remain on disk.

## Installing a CSX release

Download the single `CSX_AIO-*.7z` asset from the
[CSX releases page](https://github.com/ParticleTroned/skyrim-community-shaders/releases).
All shipped features are bundled, including Adaptive Balance, Performance
Tuning, Wetterness, Unified Water, Hair Specular and the terrain features.
The FOMOD offers VR, SE/AE, or no prebuilt shader cache. Water Horizon is
built into CSX and requires no companion plugin. Optional integrations
still require their companion plugins. GitHub's source archives are for
development, not installation.

CSX bundles AMD FSR SDK 2.4.0 with FSR Upscaling 4.1.2. **FSR Automatic**
lets the SDK select a compatible provider, including automatic driver upgrades.
On supported AMD GPUs it can use FSR 4.1.2; on NVIDIA GPUs it normally uses
FSR 3.1.6. **FSR 3.1.6** explicitly keeps that version selected. Upscaling
and Performance Tuning show the active version, including host fallback and driver
providers. Quality and Render Scale control resolution; frame generation is
separate. Existing FSR4 preferences select Automatic, while saved FSR3
choices remain unchanged. The saved `fsr4RuntimeEnable` key retains its
meaning: `true` selects Automatic and `false` selects FSR 3.1.6. Stabilizer
profiles inherit this selection from Upscaling.
Runtime FSR3 and the independent FidelityFX-SDK-DX11 host implementation use
version 3.1.6. Provider failures retain CSX's host fallback and session
quarantine. Stereo contexts must report the same provider before dispatch.

The public upscaling API exposes `FSRRuntime::kAutomatic`; `kFSR4` retains the
same ABI value as a compatibility alias. DevBench accepts `fsrRuntime: "auto"`
and the legacy `"fsr4"` spelling. Neither guarantees a particular provider
version. Performance results use the menu labels and retain their legacy
`fsrRuntime` values for client compatibility.
`communityshaders.fsr_temporal_tuning` status reports the active provider identity
and runtime support checks independently of temporal tuning overrides.

Depth of field controls are under **Adaptive Balance > Global > Depth of field**.
Scene and underwater overrides are global and default to off. Underwater fog
blur correction has its own toggle; Adaptive Balance's Enabled control gates
both. Existing CS Utility settings migrate with their saved values, and
supported legacy CSUtility/OSUtility settings access redirects to Adaptive
Balance. See [utility compatibility](API.md#legacy-utility-settings)
for the supported settings and remaining Open Shaders differences.

**Adaptive Balance > Global > Godrays** owns exterior and interior godray
intensity, opacity, saturation and custom colour, plus Atmospheric Clarity
for broad volumetric haze. Existing Volumetric Lighting appearance settings
migrate automatically; profile appearance adjustments retain their existing
composition over these context bases. Adaptive Balance's Enabled switch
bypasses all these adjustments while preserving saved values. Volumetric
Lighting retains coverage, resolution and rendering quality controls.
Legacy `godrayFinalBrightness` / `vlIntensity` values remain available for
preset/API compatibility and have no rendering effect.

Aurora brightness and colour curves are under **Adaptive Balance > Global >
Lighting > Appearance controls > Auroras**, with detailed lighting enabled.
The same controls are available in day/night and location profiles.
Both controls default to 1; reducing
Aurora Intensity dims sky objects in the game's aurora slot, including
replacement models. Presets retain these values, and disabling Adaptive Balance
restores neutral adjustments.

If the CSX menu becomes too small, oversized or inaccessible, press
**Ctrl+Shift+End** with the game focused. This fixed shortcut reopens the
menu and resets its position, size, sidebar proportions, zoom and font
sizing, including headset placement in VR. Graphics settings and shader
caches are preserved. The same **Reset Menu** button is available under
**General > Layout** and the VR menu settings. Theme changes remain
unsaved until saved through the theme controls.

Under **Visuals > Profiles**, import or export **Visuals** and optional
**Interface & controls** independently. Expand **Import / Export Instructions**
at the top for supported files, included settings and packaging steps.
Imports accept compatible full settings JSON, existing Visuals packs,
older Visuals/Adaptive Balance exports, and
exported mod folders. Use **Save settings** after inspecting an import.
Interface settings include the active theme, menu preferences, bindings,
VR menu placement and overlay appearance. Performance preset/tuning choices,
hardware selection, shader compilation settings, diagnostic state and
first-time setup are excluded. Visuals retain supported feature switches,
which can affect performance. Keep profile packs and their companion files
together; extract archives before importing.

**Export mod folder** creates `<name>/SKSE/Plugins/CommunityShaders/`
containing `SettingsModlist.json` and, when visuals are included,
`Presets/<name>/`. The default export location is
`Documents/My Games/Skyrim VR/SKSE/CSX/Visuals` in VR, or the corresponding
runtime's SKSE log directory for SE/AE. The folder picker changes this
location; **Open folder** opens that destination in File Explorer. Open
`<name>` and zip its `SKSE` folder so `SKSE` is at the archive root, then
install and enable it as a mod. Exports capture the current selected settings;
they do not create a full `SettingsUser.json` or a ZIP.

Installed defaults load automatically at startup through the winning
`SettingsModlist.json` in the mod manager's virtual filesystem. In MO2,
the enabled mod with higher priority wins this file; defaults are not
merged from every installed package. Personal settings take precedence.
New installations still receive automatic hardware performance selection,
and performance preset changes preserve the selected visual profile and
interface preferences. Distribute the exported folder without a
`SettingsUser.json` to retain this separation.

**General > Layout > Global Scale** adjusts zoom; zero means 100%.
Effective zoom is limited to fit the current display. **General > Fonts**
controls automatic or fixed font sizing.

Native shadow culling under **Light Limit Fix > Performance** defaults to on,
including indoor torches. Separate sun, torch and NPC distance sliders default
to **20 m, 15 m and 50 m**, each adjustable from **5 to 300 m**. Old automatic
distances migrate to these defaults; subsequently saved slider choices remain.
The advanced **Small actor part shadows** option defaults to on. It omits
tiny skinned actor-part shadow draws using actor-position distance with
hysteresis, while retaining stereo and projected-shadow safeguards. Its
radius slider defaults to **11.424 cm** (radius, not diameter) and allows
**0 to 50 cm**. Cutoff and return distance sliders default to
**7.14 m / 6.426 m** before the fixed movement margin; the menu also shows
the effective **14.45 m / 13.74 m** distance gates. Other safeguards may
retain shadows beyond those gates.
Both distances allow **0 to 300 m**. Setting any of the three sliders to
**0 disables tiny-part culling** without changing the checkbox. With a
positive cutoff, return cannot exceed cutoff. Saved explicit off choices
remain off. The policy preserves native collection and leaves the existing
distant-NPC policy independent.
DevBench's `shadow_culling` action exposes `smallActorParts`,
`actorPartRadiusCentimeters`, `actorPartDistanceMeters` and
`actorPartReturnDistanceMeters` inside `shadowCulling`. Partial updates
preserve omitted settings and reject an invalid resulting distance pair
before applying changes.

CSX Texture Streaming defaults to **off**. When Skyrim Performance Solution
(SPS) is active, performance presets skip CSX Texture Streaming. The
**Light Limit Fix** switch still controls lighting and leaves native shadow
culling alone. Individual culling sliders stay local to your installation.

Performance and Visuals presets also skip Terrain Tessellation while
Smooth Terrain is loaded. **Included Features** explains why conflicting
controls are read-only. MyPerformance retains saved choices for a later
session with those features available.

## Requirements

-   Any terminal of your choice (e.g., PowerShell)
-   [Visual Studio Community 2026](https://visualstudio.microsoft.com/)
    -   Desktop development with C++
    -   CMake Tools for Windows
    -   HLSL Tools
-   [Git](https://git-scm.com/downloads)
    -   Edit the `PATH` environment variable and add the Git.exe install path as a new value

## Optional Requirements

```
CMake & Vcpkg comes with Visual Studio in Developer Command Prompts already.
Install them manually only if you want them in everywhere.
```

-   [CMake](https://cmake.org/)
    -   No need to install manually if you have Visual Studio CMake Tools installed
    -   CMake 4.2+ is **required** now
    -   Edit the `PATH` environment variable and add the cmake.exe install path as a new value
    -   Instructions for finding and editing the `PATH` environment variable can be found [here](https://www.java.com/en/download/help/path.html)
-   [Vcpkg](https://github.com/microsoft/vcpkg)
    -   Install vcpkg using the directions in vcpkg's [Quick Start Guide](https://github.com/microsoft/vcpkg#quick-start-windows)
    -   After install, add a new environment variable named `VCPKG_ROOT` with the value as the path to the folder containing vcpkg
    -   Make sure your local vcpkg repo matches the commit id specified in `builtin-baseline` in `vcpkg.json` otherwise you might get another version of a non pinned vcpkg dependency causing undefined behaviour

## User Requirements

-   [Address Library for SKSE](https://www.nexusmods.com/skyrimspecialedition/mods/32444)
    -   Needed for SSE/AE
-   [VR Address Library for SKSEVR](https://www.nexusmods.com/skyrimspecialedition/mods/58101)
    -   Version 0.269.0 or later is required for VR, including forced-weather sky model cleanup.

## Build Instructions

### Clone the Repository with submodules

To clone the repository with all submodules, run the following command in your terminal:

```bash
git clone https://github.com/ParticleTroned/skyrim-community-shaders.git --recursive
cd skyrim-community-shaders
```

### Visual Studio build

To build the project, just open `./skyrim-community-shaders` with Visual Studio's "Open Folder" feature. (Ensure you have `CMake Tools for Windows` selected when installing VS)

Follow the prompts to `Configure` and `Build` the project.
It should generate the AIO package in the `./build/ALL/aio` folder by default.

#### Zip package & Optional targets

If you change the `Solution Explorer` into `CMake Targets View`, you can find optional targets to create zip packages for each feature.
Right click on the target and select `Build` to create the zip package in `./dist/`.

### Advanced build with CMake in command line

Open the "Developer PowerShell for VS 2026" or the "x64 Native Tools Command Prompt" (these set up the Visual Studio toolchain for you).

Then from the repository root run:

```pwsh
# Generate the build files (uses the ALL preset)
cmake --preset ALL

# Build using the preset
cmake --build --preset ALL

# Refresh the isolated AIO staging package in ./build/ALL/aio
cmake --install ./build/ALL --config Release

# Copy the staged package into the mod folder without deleting that folder
cmake -E copy_directory ./build/ALL/aio $MOD_FOLDER
```

# Notes

-   If you prefer to run the VC environment manually, launch Developer PowerShell or the x64 Native Tools prompt instead of calling vcvarsall.bat directly from PowerShell.
-   `BuildRelease.bat ALL` performs the configure and package build. Use an auto-deployment preset when the output should be copied directly to a mod folder.

#### Build a zip package

You can build zip packages for optional cmake targets.
Developer packaging supports `AIO_ZIP_PACKAGE`, `Package-AIO-Manual`,
`Package-Core`, and `Package-<Feature>`. Core-only and individual feature
packages are internal build outputs; public CSX releases use the
[complete AIO with its cache FOMOD](docs/development/csx-release-distribution.md):

```pwsh
# Create a AIO package in ./dist/
# Automated AIO zip (requires AIO_ZIP_TO_DIST=ON)
cmake --build ./build/ALL --config Release --target AIO_ZIP_PACKAGE

# Manual AIO package (install + tar)
cmake --build ./build/ALL --config Release --target Package-AIO-Manual

# Create a CSX core package in ./dist/
cmake --build ./build/ALL --config Release --target Package-Core

# Create a feature package in ./dist/ (example: GrassLighting)
cmake --build ./build/ALL --config Release --target Package-GrassLighting
```

For more details about packaging targets, options, and the difference between automated and manual packaging, see the "Manual packaging targets (detailed)" section in `.claude/CLAUDE.md`.

#### CMAKE Options (optional)

If you want an example CMakeUserPreset to start off with you can copy the `CMakeUserPresets.json.template` -> `CMakeUserPresets.json`

#### AUTO_PLUGIN_DEPLOYMENT

-   This option is default `"OFF"`
-   Make sure `"AUTO_PLUGIN_DEPLOYMENT"` is set to `"ON"` in `CMakeUserPresets.json`
-   Change the `"CommunityShadersOutputDir"` value to match your desired outputs, if you want multiple folders you can separate them by `;` is shown in the template example

#### NVIDIA binding workaround

VR-capable builds always include the NVIDIA binding workaround, independently
of `DEVBENCH_BRIDGE`. In Skyrim VR it activates only for the exact verified
616.92, 621.01, 621.14 and 621.24 driver binaries and retains its allocation
safety checks. None, TAA, FSR and DLSS all receive the same protection; DLSS
support is not required. Flat-only builds omit the workaround, and universal
builds do not activate it in SE or AE. `CSX_NVIDIA_BINDING_WORKAROUND` is a
derived build value, not an opt-in setting.

#### TRACY_SUPPORT

-   This option is default `"OFF"`
-   Enables Tracy instrumentation in the DLL. Reconfigure after changing it.
-   With this option off, the DLL uses only Tracy's disabled macros and does not link the Tracy client. DevBench capture controls are independently gated by `DEVBENCH_BRIDGE`.
-   The client is pinned to Tracy `0.14.2-a8db9bd8`, protocol **83**. Capture and viewer tools must use the same protocol.
-   The `ALL-TRACY` configure preset also selects the `tracy-tools` manifest feature, building the CLI tools and viewer from the same pinned source. Custom presets can select `VCPKG_MANIFEST_FEATURES=tracy-tools` alongside `TRACY_SUPPORT=ON`.

To build the matched profiling configuration:

```powershell
pwsh ./tools/cmake.ps1 --preset ALL-TRACY
pwsh ./tools/cmake.ps1 --build build/ALL-TRACY --config Release --target CommunityShaders
```

With the default install layout, use `tracy-capture.exe`, `tracy-csvexport.exe`
and `tracy-profiler.exe` under
`build/ALL-TRACY/vcpkg_installed/x64-windows-static-md/tools/tracy`.
The tools build in Release; production presets keep them optional and keep
Tracy instrumentation disabled. Existing binaries remain at their original
protocol until rebuilt, so retain their matched tools for older captures.

Detailed `State::Draw` CPU zones are off by default in Tracy builds to
limit trace volume. Enable **Tracy Per-Draw Zones** under Advanced >
Diagnostics > Runtime Debug for short captures. With DevBench enabled, use
`communityshaders.profiler` with
`{"action":"tracy_per_draw_zones","enabled":true}`; omit `enabled` to
inspect availability and the current preference. Save settings to persist
the choice. Builds without Tracy report `available: false` and reject
changes. This control leaves CSX pass profiling and frame annotations
independent. Detailed captures can increase CPU overhead and memory use;
this is a capture-volume control, not a measured gameplay speedup.

When using custom preset you can call BuildRelease.bat with an parameter to specify which preset to configure eg:
`.\BuildRelease.bat ALL-WITH-AUTO-DEPLOYMENT`

When switching between different presets you might need to remove the build folder

### Build with Docker

For those who prefer to not install Visual Studio or other build dependencies on their machine, this encapsulates it. This uses Windows Containers, so no WSL for now.

1. Install [Docker](https://www.docker.com/products/docker-desktop/) first if not already there.
2. In a shell of your choice run to switch to Windows containers and create the build container:

```pwsh
& '<Docker-installation>/DockerCli.exe' -SwitchWindowsEngine; `
docker build -t skyrim-community-shaders .
```

3. Then run the build:

```pwsh
docker run -it --rm -v .:C:/skyrim-community-shaders skyrim-community-shaders:latest
```

4. Retrieve the generated build files from the `build/aio` folder.
5. In subsequent builds only run the build step (3.)

#### Troubleshooting Build with Docker

If you run into `Access violation` build errors during step 3, you can try adding [`--isolation=process`](https://learn.microsoft.com/en-us/virtualization/windowscontainers/manage-containers/hyperv-container):

```pwsh
docker run -it --rm --isolation=process -v .:C:/skyrim-community-shaders skyrim-community-shaders:latest
```

## Debugging

### Launching MO2-SKSE-Skyrim from commandline

1. Open Steam
2. Close ModOrganizer GUI
3. Add `ModOrganizer.exe` (MO2 Folder) to your PATH, or use the path of it
4. Run the commands:

```pwsh
# Change Working Directory
cd "<Skyrim-SE-installation>"
# Launch SKSE with MO2
ModOrganizer.exe --log run "<Skyrim-SE-installation>/skse64_loader.exe"
```

### Capture with RenderDoc

In Launch Application Menu, use the following settings:

-   Executable Path: `PATH/TO/ModOrganizer.exe`
-   Working Directory: `<Skyrim-SE-installation>`
-   Command-line Arguments: `--log run "<Skyrim-SE-installation>/skse64_loader.exe"`
-   [x] **Capture Child Process**

## License

### Default

[GPL-3.0-or-later](COPYING) WITH [Modding Exception AND GPL-3.0 Linking Exception (with Corresponding Source)](EXCEPTIONS.md).  
Specifically, the “Modded Code” includes:

-   The Elder Scrolls V: Skyrim (and its variants)
-   Third-party components used to enable optional upscaling / frame generation features, which are distributed under their own licenses, for example:
    -   NVIDIA DLSS (proprietary SDK/runtime; e.g., nvngx_dlss.dll) — https://developer.nvidia.com/rtx/dlss/get-started
    -   AMD FidelityFX FSR 3 (MIT-licensed, via GPUOpen) — https://gpuopen.com/fidelityfx-super-resolution-3/

The Modding Libraries include:

-   [SKSE](https://skse.silverlock.org/)
-   Commonlib (and variants).

#### NVIDIA DLSS / Streamline

NVIDIA components retain their own licenses; this project's GPL and linking
exceptions do not change NVIDIA's terms or grant additional rights to its SDKs.
Streamline's source license and the separate DLSS/NGX and Reflex SDK terms are
included with the packaged runtime.

The build downloads the production x64 DLLs directly from
[NVIDIA's Streamline 2.14.16 SDK release](https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.14.16)
and verifies the archive's pinned SHA-256 in
[Streamline-Runtime.cmake](cmake/Streamline-Runtime.cmake). These runtime DLLs are
not checked into this repository. The same archive supplies all seven license
and notice files, copied without modification beside the DLLs under
`Shaders/Upscaling/Streamline/` in both Core and AIO packages:

-   `license.txt` — Streamline source license.
-   `nvngx_dlss.license.txt` — NVIDIA RTX SDK terms for DLSS/NGX.
-   `nis.license.txt` — NVIDIA Image Scaling notice.
-   `reflex.license.txt` — NVIDIA Reflex SDK terms.
-   `3rd-party-licenses.md` — Streamline third-party notices.
-   `NVIDIA Nsight Graphics SDK License (Apache 2.0).txt` — Nsight Graphics SDK terms.
-   `NVIDIA Nsight Perf SDK License (28Sept2022).pdf` — Nsight Perf SDK terms.

The `StreamlineRuntime` CMake install component includes these notices with its
DLLs. Source builds obtain the Streamline source license and third-party notices
through the pinned [Streamline submodule](extern/Streamline-DX12).

Neural Rendering uses NVIDIA's separate `ngx_sdk_dlnr` package, also used by
[RTX Remix 1.6.1](https://github.com/NVIDIAGameWorks/rtx-remix/releases/tag/remix-1.6.1).
[NeuralRenderingSDKPin.cmake](cmake/NeuralRenderingSDKPin.cmake) pins its official
download, archive SHA-256, reference runtime SHA-256 and original license.
The SDK pin does not restrict installed runtime hashes. Every build and
package excludes `nvngx_dlssnr.dll`; users supply a compatible runtime
(310.8 or newer) under its license terms and install it separately under
`Shaders/Upscaling/Streamline/`, then restart. Missing runtimes retain the
existing disabled controls and installation notice. Core and AIO packages
retain the unchanged `nvngx_dlssnr.license.txt` beside the Streamline files.
NR requires NVIDIA driver **616.92 or newer**, matching the
[Windows minimum in the pinned RTX Remix source](https://github.com/NVIDIAGameWorks/dxvk-remix/blob/0a6cd5b1ee814ec390c358e0c9c32ece8895ddc0/src/dxvk/dxvk_options.cpp#L42).
CSX checks the rendering adapter before initializing NGX. Outdated drivers
disable NR and show the installed and required versions in its settings.
NGX searches the verified runtime's physical directory, including when the
DLL is installed through MO2's virtual filesystem.
Update through the NVIDIA app or nvidia.com/drivers, then restart the game.
If the version cannot be detected, CSX displays the requirement and retains
NGX's compatibility checks. Ordinary DLSS, FSR and shared FOV keep their
existing requirements.
Source builds obtain the original NR parameter definitions from the
verified SDK cache. The
complete license is also retained in
[`extern/NeuralRenderingSDK/`](extern/NeuralRenderingSDK/).

The NVIDIA runtime remains proprietary and subject to its own terms; the
project's GPL and exceptions do not relicense it. NR uses the documented NGX
D3D12 SDK with CSX's project ID. Unsupported hardware, drivers and SDK
operations retain normal rendering. See the
[NVIDIA SDK distribution guide](docs/development/nvidia-sdk-distribution.md)
for packaging requirements and release obligations.

### Texture streaming reference

Thanks to **dnai92** (**dani92** on Nexus) for
[Skyrim Performance Solution (SPS)](https://www.nexusmods.com/skyrimspecialedition/mods/194164).
SPS's streaming design and documented Skyrim texture-loader hook details
informed CSX's native implementation. Light Limit Fix also adapts SPS's
sun-angle and point-light shadow-culling policy, with CSX stereo and
lifetime safeguards. The
[packaged acknowledgment](package/SKSE/Plugins/CommunityShaders/Licenses/SPS/NOTICE.txt)
identifies the reference scope.
[SPS source](https://github.com/dnai92/skyrimPerformanceSolution)
is licensed under GPL-3.0-or-later with its
[upstream exceptions](package/SKSE/Plugins/CommunityShaders/Licenses/SPS/EXCEPTIONS.md).
These notices accompany future CSX packages.

Point-light shadow culling preserves native object collection and lighting
assignment. It omits only eligible shadow-map draws within a known point-light
render scope. Unknown draws retain their shadows; sun-shadow culling remains
independent.

Pressure-only streaming uses sparse inventory learning when no reductions
are needed. Disabling remembered sizes also skips that learning work.
Pressure detection, pending operations and reduced-texture restoration
remain serviced; discretionary scanning shares a bounded frame budget.

### SKSE Plugin API

[LGPL-3.0-or-later](COPYING.LESSER): `include/VRAPI/CSinterface001.h` and
`src/VRAPI/CSinterface001.cpp` only (see [API.md](API.md)). Everything else
under `VRAPI/` remains [Default](#default).

### Shaders

See LICENSE within each directory; if none, it's [Default](#default)

-   [Features Shaders](features)
-   [Package Shaders](package/Shaders/)

### Icons

This fork does not include or distribute the original Community Shaders logo files. For compatibility, the original Community Shaders logo and combined Discord logo have been replaced with new, custom artwork while keeping the original file names.

For information about the original Community Shaders logo and its license, please refer to the upstream project:
https://github.com/doodlum/skyrim-community-shaders
