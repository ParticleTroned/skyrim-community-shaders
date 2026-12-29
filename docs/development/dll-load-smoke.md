# VR DLL query and unload diagnostic

The `PluginQuery` controller test loads the built Community Shaders DLL
in a fresh x64 host. The host advertises product version `1.4.15.0`
and passes the tagged SKSEVR 2.0.12 runtime value `0x010400F1`.
These values describe the same supported game.

The test checks that `SKSEPlugin_Query` rejects the editor without
writing metadata, then accepts the VR query with valid plugin metadata.
It calls `FreeLibrary` and exits normally so failures in initialization
and destruction can surface. The host has no engine or Address Library.
It never calls `SKSEPlugin_Load`. Hook installation, game startup and
rendering need separate in-game validation.

## Repeat the check on a built or packaged DLL

Use PowerShell 7.4 or newer on Windows with Python, Visual Studio C++ x64
tools and the Windows SDK resource compiler. Keep runtime dependencies
beside the DLL or in their normal installed locations.

```powershell
pwsh ./tools/dll-load-smoke/run.ps1 -Dll path/to/CommunityShaders.dll -Runs 30
```

The runner locks the DLL for reading and verifies its Build ID, hash
and size against the adjacent `CSX.BuildManifest.json`. Use `-Manifest`
for a manifest stored elsewhere. The host defaults to `-Runtime VR`
and `-RuntimeVersion 1.4.15.0`. If you supply `-GameRoot` and it contains
`SkyrimVR.exe`, the runner also checks the executable's product version.

The default is 30 attempts. `-Runs` accepts 1 through 1000 and
`-TimeoutSeconds` sets a per-process limit of 1 through 60 seconds
(default 60). Each attempt requires a timely zero exit, complete logs
and exactly one success marker after unload. The runner terminates
timed-out process trees and fails if any stage or attempt fails.

Each run retains a version 2 `summary.json` with counts, build identity
and tool hashes, plus per-stage logs and exit status under the ignored
`.local-docs/dll-load-smoke/` directory.
