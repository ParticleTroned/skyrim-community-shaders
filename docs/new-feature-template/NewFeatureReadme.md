# New Feature Development Reference

Quick reference for creating new graphics features in CSX.

## File Structure

Template files to copy and customize:

-   `docs/new-feature-template/NewFeature.h` → Copy to `src/Features/YourFeature.h`
-   `docs/new-feature-template/NewFeature.cpp` → Copy to `src/Features/YourFeature.cpp`
-   `docs/new-feature-template/New Feature/` → Copy to `features/YourFeature/`

## Core System Registration

These are the **required** files that must be modified for your feature to appear in settings:

### 1. `src/Globals.h`

**Forward Declaration** - Add at top with other feature declarations:

struct YourFeature;

**Feature Instance Declaration** - Add in `globals::features` namespace:

extern YourFeature yourFeature;

### 2. `src/Globals.cpp`

**Feature Instance Definition** - Add in `globals::features` namespace:

YourFeature yourFeature{};

### 3. `src/Feature.cpp`

**Feature Registration** - Add to features vector in `GetFeatureList()`:

&globals::features::yourFeature,

## Template Customization

### Class Names

-   Replace all `NewFeature` → `YourFeature`
-   Replace all `"New Feature"` → `"Your Feature Name"`
-   Replace all `"NewFeature"` → `"YourFeature"`

### Metadata

-   `GetCategory()` → Choose: "Lighting", "Effects", "Rendering", "Performance", "Terrain", "Water", "Atmosphere"
-   `GetFeatureModLink()` → Update Nexus mod ID
-   `GetFeatureSummary()` → Update description and features list
-   `GetShaderDefineName()` → Your preprocessor define name
-   `HasShaderDefine()` → Which shader types use your define

### Settings

-   Update `Settings` struct with your parameters
-   Update `CbData` struct for shader constant buffer (must be 16-byte aligned)
-   Update NLOHMANN serialization macro
-   Customize `DrawSettings()` UI controls
-   Update shader compilation paths in `CompileShaders()`

### Stereo rendering

Use the per-eye camera data for stereo passes. Preserve single-view
passes such as shadow maps and verify the desktop mirror separately.

## Naming Conventions

| Component          | Convention | Example                 |
| ------------------ | ---------- | ----------------------- |
| C++ Class          | PascalCase | `YourFeature`           |
| Instance Variable  | camelCase  | `yourFeature`           |
| Display Name       | Spaces     | `"Your Feature Name"`   |
| Short Name         | PascalCase | `"YourFeature"`         |
| Features Directory | PascalCase | `features/YourFeature/` |
| Shader Directory   | PascalCase | `YourFeature/`          |

## Automatic Build Integration

The build system automatically handles:

-   Shader compilation and validation
-   Settings persistence (JSON serialization)
-   UI menu integration
-   Feature lifecycle management
-   Skyrim VR builds

Build with: `./BuildRelease.bat VR`

## Testing Checklist

-   [ ] Feature appears in settings menu
-   [ ] Settings save/load correctly
-   [ ] Shaders compile without errors
-   [ ] Feature works in-game
-   [ ] Both eyes and the desktop mirror render correctly
-   [ ] No build errors
