# Build Configuration Files

This directory contains configuration files used by the CI/CD pipeline for build validation and testing.

## Files

-   `shader-validation-vr.yaml`: VR Configuration for shader compilation validation using hlslkit (Skyrim VR)
-   `runtime-foveated-compute-shaders-vr.yaml`: Manually maintained VR
    foveated-pipeline compute entry points that are not present in the engine
    shader compilation log

## Generating Configuration Files

The VR log inventory can be regenerated using the `generate-shader-configs.ps1` script in this directory. This script requires:

1. A Skyrim VR installation
2. The repository-pinned hlslkit requirements installed from
   `tools/shader-cache-requirements.txt`
3. CSX to be run once with specific settings to generate the required log data

### Prerequisites

Before generating the inventory, run Skyrim VR **once** with the following CSX settings:

1. **Set Debug Log Level**: In the CSX menu, set the log level to "Debug" or "Trace"
2. **Clear Disk Cache**: Clear the shader disk cache before running
3. **Enable Disk Cache**: Ensure disk cache is enabled and will be saved
4. **Run the Game**: Launch and wait for compilation to complete to generate shader compilation logs

The required log files will be created at:

-   **Skyrim VR**: `%USERPROFILE%\Documents\My Games\Skyrim VR\SKSE\CSX.log`

Automatic detection prefers `CSX.log` and falls back to
`CommunityShaders.log` when the current filename is absent. Use `-LogFile`
to select an archived log explicitly.
Every engine compilation must carry the VR marker. A mixed capture is
rejected before the existing inventory is replaced, even with `-Force`.

### Running the Script

```powershell
# From the repository root
.\.github\configs\generate-shader-configs.ps1 -OutputDir .github/configs

# Or from the configs directory
cd .github\configs
.\generate-shader-configs.ps1
```

The script will:

1. Locate the Skyrim VR log
2. Check the log for shader compilation activity
3. Normalize current or legacy logger prefixes in a temporary copy for pinned hlslkit
4. Verify that every captured engine-managed source compilation is represented
5. Record `captured_shader_variants` for build-time inventory validation
6. Write `shader-validation-vr.yaml` to the output directory

### Direct Log Generation

Use the repository wrapper for a saved clean log. Do not invoke
`hlslkit-generate` directly: pinned versions do not recognize current logger
prefixes or padded thread IDs and can silently produce an incomplete inventory.
The wrapper requires shader queue-state evidence with a final zero count
after the last compilation record; missing, active or stale queue evidence
cannot replace an inventory. Compare
the completed capture with the existing inventory before updating it; retain
previously observed valid permutations absent from the new modlist.

```powershell
.\.github\configs\generate-shader-configs.ps1 `
    -LogFile "<log-directory>/CSX.log" `
    -OutputDir ".\.github\configs" `
    -OutputName "shader-validation-vr.yaml" `
    -Force
```

## Usage in CI/CD

These files are automatically used by the GitHub Actions workflows during shader validation. They define:

-   Common shader compilation defines
-   Expected warnings (with suppression)
-   Shader file configurations
-   Compilation parameters

Maintain `runtime-foveated-compute-shaders-vr.yaml` separately from the
engine log. Keep its default encoder, depth-output DLSS and FSR, sharpening
and foveation entries aligned with the runtime compute shaders.
The validation job stages each configured entry file by basename from
`Shaders/Upscaling`, including nested RCAS and LumaSharpen files. It
rejects missing or ambiguous names and resolves includes from the original
merged `Shaders` directory.

The files should be regenerated when:

-   New shaders are added to the project
-   Shader compilation behavior changes
-   New warnings need to be suppressed
-   Build configurations are modified
