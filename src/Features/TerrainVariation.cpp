#include "TerrainVariation.h"
#include "../Util.h"
#include "Globals.h"
#include "Menu/SettingsPage.h"
#include "State.h"
#include "TerrainVariationPolicy.h"
#include "Utils/UI.h"

#include <mutex>

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	TerrainVariation::Settings,
	enableLODTerrainTilingFix,
	enableMeshSupport)

void TerrainVariation::DrawSettings()
{
	MenuUI::SettingsPage page("TerrainVariation", {
													  { "appearance", "Variation", "Choose variation first, then refine the terrain appearance.", "Large-scale terrain variation", true, true, "Shape the landscape" },
												  });
	if (!page.Is("appearance"))
		return;

	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Terrain variation",
		"Terrain Variation is enabled when installed. To disable it, clear its checkbox in Settings > Startup, save settings and restart.");

	bool lodTilingFix = settings.enableLODTerrainTilingFix != 0;
	if (Util::Widgets::Checkbox("Apply to LOD Terrain", &lodTilingFix)) {
		settings.enableLODTerrainTilingFix = lodTilingFix ? 1u : 0u;
		logger::info("TerrainVariation LOD setting changed to: {}", settings.enableLODTerrainTilingFix != 0);
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text(
			"Applies the tiling fix to LOD terrain objects.\n"
			"This helps reduce the visible tiling effect on distant terrain.");
	}
	bool meshSupport = settings.enableMeshSupport != 0;
	if (Util::Widgets::Checkbox("Apply to Landscape-Textured Meshes", &meshSupport))
		SetMeshSupportEnabled(meshSupport);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(
			"Reduces repetition on meshes using terrain textures or their copies.\n"
			"Copies must share a filename and be in a landscape folder.\n"
			"Keeps foliage, trees, decals and clamped textures unchanged.\n"
			"Requires loaded landscape records.\n"
			"Additional texture sampling may increase GPU cost.");
	}
}

void TerrainVariation::PostPostLoad()
{
	logger::info("TerrainVariation: Feature initialized");
}

void TerrainVariation::LoadSettings(json& o_json)
{
	settings = o_json;
	SetMeshSupportEnabled(settings.enableMeshSupport != 0);
}

void TerrainVariation::SaveSettings(json& o_json)
{
	o_json = settings;
}

void TerrainVariation::RestoreDefaultSettings()
{
	settings = {};
}

bool TerrainVariation::DrawFailLoadMessage() const
{
	return false;
}

void TerrainVariation::SetMeshSupportEnabled(bool a_enabled)
{
	settings.enableMeshSupport = a_enabled ? 1u : 0u;
	if (!a_enabled && globals::state)
		globals::state->permutationData.ExtraFeatureDescriptor &= ~uint32_t(State::ExtraFeatureDescriptors::TVMeshVariation);
}

void TerrainVariation::DataLoaded()
{
	TerrainVariationPolicy::TexturePathSet paths;
	TerrainVariationPolicy::TexturePathSet fileNames;
	if (auto* dataHandler = RE::TESDataHandler::GetSingleton()) {
		auto addTextureSet = [&paths, &fileNames](RE::BGSTextureSet* textureSet) {
			if (!textureSet)
				return;
			const auto* path = textureSet->GetTexturePath(RE::BSTextureSet::Texture::kDiffuse);
			if (!path || !*path)
				return;
			auto canonical = TerrainVariationPolicy::CanonicaliseTexturePath(path);
			if (!TerrainVariationPolicy::IsMeshDiffusePathAllowed(canonical))
				return;
			const auto [it, inserted] = paths.insert(std::move(canonical));
			if (inserted)
				fileNames.emplace(TerrainVariationPolicy::GetTextureFileName(*it));
		};
		for (auto* landTexture : dataHandler->GetFormArray<RE::TESLandTexture>()) {
			if (!landTexture)
				continue;
			addTextureSet(landTexture->textureSet);
			addTextureSet(Util::GetSeasonalSwap(landTexture->textureSet));
		}
	} else {
		logger::warn("TerrainVariation: landscape records unavailable; mesh support will not match meshes");
	}
	const std::unique_lock lock(meshTextureMutex);
	landscapeDiffusePaths.swap(paths);
	landscapeDiffuseFileNames.swap(fileNames);
	meshTextureCache.clear();
	meshTextureGeneration.fetch_add(1, std::memory_order_release);
	logger::info("TerrainVariation: collected {} landscape diffuse paths ({} filenames)", landscapeDiffusePaths.size(), landscapeDiffuseFileNames.size());
}

bool TerrainVariation::IsLandscapeDiffuseTexture(const RE::BSFixedString& a_name)
{
	const auto* key = a_name.c_str();
	if (!key || !*key)
		return false;
	{
		const std::shared_lock lock(meshTextureMutex);
		if (const auto it = meshTextureCache.find(key); it != meshTextureCache.end())
			return it->second.landscape;
		if (landscapeDiffusePaths.empty())
			return false;
	}
	const std::unique_lock lock(meshTextureMutex);
	if (const auto it = meshTextureCache.find(key); it != meshTextureCache.end())
		return it->second.landscape;
	if (landscapeDiffusePaths.empty())
		return false;
	const auto canonical = TerrainVariationPolicy::CanonicaliseTexturePath(key);
	const bool landscape = TerrainVariationPolicy::IsLandscapeDiffusePath(canonical, landscapeDiffusePaths, landscapeDiffuseFileNames);
	meshTextureCache.emplace(key, CachedTexture{ a_name, landscape });
	return landscape;
}

void TerrainVariation::UpdateMeshPermutation(RE::BSRenderPass* a_pass)
{
	auto* state = globals::state;
	if (!state)
		return;
	auto& descriptor = state->permutationData.ExtraFeatureDescriptor;
	descriptor &= ~uint32_t(State::ExtraFeatureDescriptors::TVMeshVariation);
	if (!IsMeshSupportEnabled() || !a_pass || !a_pass->geometry)
		return;

	const auto& data = a_pass->geometry->GetGeometryRuntimeData();
	if (data.alphaProperty && (data.alphaProperty->GetAlphaTesting() || data.alphaProperty->GetAlphaBlending()))
		return;
	auto* property = a_pass->shaderProperty;
	if (!property || property->GetRTTI() != globals::rtti::BSLightingShaderPropertyRTTI.get())
		return;

	using enum RE::BSShaderProperty::EShaderPropertyFlag;
	if (property->flags.any(kMultiTextureLandscape, kLODLandscape, kDecal, kDynamicDecal,
			kTreeAnim, kSkinned, kFace, kFaceGenRGBTint, kHairTint, kEyeReflect, kLODObjects,
			kHDLODObjects, kProjectedUV, kMultiLayerParallax))
		return;
	auto* baseMaterial = property->GetBaseMaterial();
	if (!baseMaterial || baseMaterial->GetType() != RE::BSShaderMaterial::Type::kLighting)
		return;
	const auto* material = static_cast<const RE::BSLightingShaderMaterialBase*>(baseMaterial);
	if (material->textureClampMode != static_cast<int32_t>(RE::BSGraphics::TextureAddressMode::kWrapSWrapT))
		return;
	const auto* texture = property->GetBaseTexture();
	if (!texture)
		return;
	struct TextureMemo
	{
		const TerrainVariation* owner = nullptr;
		RE::BSFixedString name;
		uint64_t generation = 0;
		bool landscape = false;
	};
	static thread_local TextureMemo memo;
	const auto generation = meshTextureGeneration.load(std::memory_order_acquire);
	if (memo.owner != this || memo.name.c_str() != texture->name.c_str() || memo.generation != generation)
		memo = { this, texture->name, generation, IsLandscapeDiffuseTexture(texture->name) };
	if (!memo.landscape)
		return;
	if (auto* reference = a_pass->geometry->GetUserData(); reference && reference->GetBaseObject() && reference->GetBaseObject()->As<RE::TESObjectTREE>())
		return;
	descriptor |= uint32_t(State::ExtraFeatureDescriptors::TVMeshVariation);
}
