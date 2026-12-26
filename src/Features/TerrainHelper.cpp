#include "TerrainHelper.h"
#include "Menu/SettingsPage.h"
#include "Utils/UI.h"

#include "ShaderCache.h"
#include "State.h"

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	TerrainHelper::Settings,
	EnableTerrainHelper)

namespace
{
	void ClearTerrainHelperRuntimeState();
}

void TerrainHelper::DataLoaded()
{
	// Get the default landscape texture set for terrain helper
	const auto defaultLandTextureSet = RE::TESForm::LookupByEditorID<RE::BGSTextureSet>("LandscapeDefault");
	if (defaultLandTextureSet != nullptr) {
		logger::info("[Terrain Helper] LandscapeDefault EDID texture set found");
		defaultLandTexture = defaultLandTextureSet;
		// only enable if TerrainHelper.esp is loaded
		featureAvailable = true;
		if (!settings.EnableTerrainHelper) {
			ClearTerrainHelperRuntimeState();
		}
	} else {
		logger::warn("[Terrain Helper] LandscapeDefault EDID texture set from TerrainHelper.esp not found. Terrain helper is disabled.");
		defaultLandTexture = nullptr;
		featureAvailable = false;
		ClearTerrainHelperRuntimeState();
	}
}

void TerrainHelper::DrawSettings()
{
	MenuUI::SettingsPage page("TerrainHelper", {
												   { "appearance", "How it works", "Learn how compatible terrain textures gain surface depth.", "Terrain texture depth and requirements", true, true, "Understand terrain detail", nullptr, nullptr, featureAvailable.value_or(false), true, nullptr, nullptr, MenuUI::SectionContent::Explanation },
											   });
	if (!featureAvailable.value_or(false) && (page.Is("overview") || page.Is("appearance"))) {
		Util::Text::WrappedWarning("TerrainHelper.esp was not detected. Install and enable its plugin, then restart to use Terrain Helper.");
	}
	if (!page.Is("appearance"))
		return;

	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Terrain texture depth");
	MenuUI::DetailText("Lets compatible landscape textures supply height detail, so ground such as stones and soil can appear raised or recessed as you move.");
	MenuUI::SectionHeading("Requirements");
	MenuUI::DetailText("Requires TerrainHelper.esp and landscape textures with height data. The installed texture pack determines which surfaces gain detail.");
	MenuUI::SectionHeading("Controls");
	MenuUI::DetailText("Use Enabled in the header to switch Terrain Helper on or off. Adjust surface depth with Parallax Strength in Extended Materials > Depth.");
}

void TerrainHelper::SetPerformanceCostMeasurementEnabled(bool a_enabled)
{
	settings.EnableTerrainHelper = a_enabled;
	if (!a_enabled)
		ClearTerrainHelperRuntimeState();
}

void TerrainHelper::LoadSettings(json& o_json)
{
	settings = o_json;
	if (!settings.EnableTerrainHelper) {
		ClearTerrainHelperRuntimeState();
	}
}

void TerrainHelper::SaveSettings(json& o_json)
{
	o_json = settings;
}

void TerrainHelper::RestoreDefaultSettings()
{
	settings = {};
}

bool TerrainHelper::IsRuntimeEnabled() const
{
	return featureAvailable.value_or(false) && settings.EnableTerrainHelper;
}

bool TerrainHelper::TESObjectLAND_SetupMaterial(RE::TESObjectLAND* land)
{
	if (!IsRuntimeEnabled()) {
		// terrain helper is not enabled
		return false;
	}

	if (land == nullptr || land->loadedData == nullptr || land->loadedData->mesh[0] == nullptr) {
		// this is not terrain or vanilla material failed
		return false;
	}

	for (uint32_t quadI = 0; quadI < 4; ++quadI) {
		// Get hash key of vanilla material
		uint32_t hashKey = 0;

		if (land->loadedData->mesh[quadI] == nullptr) {
			// continue if cannot find mesh
			continue;
		}

		const auto& children = land->loadedData->mesh[quadI]->GetChildren();
		auto geometry = children.empty() ? nullptr : static_cast<RE::BSGeometry*>(children[0].get());
		if (geometry != nullptr) {
			const auto shaderProp = static_cast<RE::BSLightingShaderProperty*>(geometry->GetGeometryRuntimeData().shaderProperty.get());
			if (shaderProp != nullptr) {
				hashKey = shaderProp->GetBaseMaterial()->hashKey;
			}
		}

		if (hashKey == 0) {
			// continue if cannot find hash key
			continue;
		}

		// Create array of texture sets (6 tiles)
		std::array<RE::BGSTextureSet*, 6> textureSets;
		auto defTexture = land->loadedData->defQuadTextures[quadI];
		if (defTexture != nullptr && defTexture->formID != 0) {
			textureSets[0] = Util::GetSeasonalSwap(defTexture->textureSet);
		} else {
			// this is a default texture
			textureSets[0] = Util::GetSeasonalSwap(defaultLandTexture);
		}
		for (uint32_t textureI = 0; textureI < 5; ++textureI) {
			auto curTexture = land->loadedData->quadTextures[quadI][textureI];
			if (curTexture == nullptr) {
				textureSets[textureI + 1] = nullptr;
				continue;
			}

			if (curTexture->formID == 0) {
				// this is a default texture
				textureSets[textureI + 1] = Util::GetSeasonalSwap(defaultLandTexture);
			} else {
				textureSets[textureI + 1] = Util::GetSeasonalSwap(land->loadedData->quadTextures[quadI][textureI]->textureSet);
			}
		}

		// Assign textures to material
		{
			const std::unique_lock lock(extendedSlotsMutex);
			auto& slot = extendedSlots.try_emplace(hashKey).first->second;

			for (uint32_t textureI = 0; textureI < 6; ++textureI) {
				if (textureSets[textureI] == nullptr) {
					continue;
				}

				auto txSet = textureSets[textureI];
				if (txSet->GetTexturePath(static_cast<RE::BSTextureSet::Texture>(3)) != nullptr) {
					txSet->SetTexture(static_cast<RE::BSTextureSet::Texture>(3), slot.parallax[textureI]);
				}
			}
		}
	}

	return true;
}

struct THExtendedRendererState
{
	static constexpr uint32_t NumPSTextures = 6;
	static constexpr uint32_t FirstPSTexture = 92;

	uint32_t PSResourceModifiedBits = 0;
	std::array<ID3D11ShaderResourceView*, NumPSTextures> PSTexture;

	void SetPSTexture(size_t textureIndex, RE::BSGraphics::Texture* newTexture)
	{
		ID3D11ShaderResourceView* resourceView = newTexture ? REX::W32::AsReal(newTexture->resourceView) : nullptr;

		PSTexture[textureIndex] = resourceView;
		PSResourceModifiedBits |= (1 << textureIndex);
	}

	THExtendedRendererState()
	{
		std::fill(PSTexture.begin(), PSTexture.end(), nullptr);
	}
} thExtendedRendererState;

namespace
{
	void ClearTerrainHelperRuntimeState()
	{
		auto state = globals::state;
		if (state) {
			constexpr uint32_t kTerrainHelperTextureBitsMask = (1u << THExtendedRendererState::NumPSTextures) - 1u;
			state->permutationData.ExtraFeatureDescriptor &= ~kTerrainHelperTextureBitsMask;
			state->permutationData.ExtraFeatureDescriptor &= ~uint(State::ExtraFeatureDescriptors::THLandHasDisplacement);
		}

		for (uint32_t textureI = 0; textureI < THExtendedRendererState::NumPSTextures; ++textureI)
			thExtendedRendererState.SetPSTexture(textureI, nullptr);
	}
}

void TerrainHelper::SetShaderResouces(ID3D11DeviceContext* a_context)
{
	uint32_t mask = thExtendedRendererState.PSResourceModifiedBits;

	if (mask == 0) [[likely]] {
		return;  // Nothing to update
	}

	constexpr uint32_t firstTexture = THExtendedRendererState::FirstPSTexture;
	auto& textures = thExtendedRendererState.PSTexture;

	while (mask) {
		// Find the position of the first set bit
		uint32_t batchStart = std::countr_zero(mask);

		// Count consecutive 1s starting from batchStart
		uint32_t shiftedMask = mask >> batchStart;
		uint32_t batchCount = std::countr_one(shiftedMask);

		a_context->PSSetShaderResources(
			firstTexture + batchStart,
			batchCount,
			&textures[batchStart]);

		// Clear the processed bits
		uint32_t clearMask = ((1u << batchCount) - 1u) << batchStart;
		mask &= ~clearMask;
	}

	thExtendedRendererState.PSResourceModifiedBits = 0;
}

void TerrainHelper::BSLightingShader_SetupMaterial(RE::BSLightingShaderMaterialBase const* material)
{
	if (!IsRuntimeEnabled()) {
		// terrain helper is not enabled at runtime
		ClearTerrainHelperRuntimeState();
		return;
	}

	if (material == nullptr) {
		return;
	}

	// Keep texture references stable without copying the owning slots on every draw.
	const std::shared_lock lock(extendedSlotsMutex);
	const auto it = extendedSlots.find(material->hashKey);
	if (it == extendedSlots.end())
		return;
	const auto& materialBase = it->second;

	const auto state = globals::state;
	const auto& stateData = globals::game::graphicsState->GetRuntimeData();

	state->permutationData.ExtraFeatureDescriptor &= ~uint(State::ExtraFeatureDescriptors::THLandHasDisplacement);

	// Populate extended slots
	// Bits 0-5 track individual texture displacement; THLandHasDisplacement (bit 9) tracks if any texture has displacement
	for (uint32_t textureI = 0; textureI < 6; ++textureI) {
		if (materialBase.parallax[textureI] != nullptr && materialBase.parallax[textureI] != stateData.defaultTextureNormalMap) {
			thExtendedRendererState.SetPSTexture(textureI, materialBase.parallax[textureI]->rendererTexture);
			state->permutationData.ExtraFeatureDescriptor |= 1 << textureI;
			state->permutationData.ExtraFeatureDescriptor |= uint(State::ExtraFeatureDescriptors::THLandHasDisplacement);
		} else {
			thExtendedRendererState.SetPSTexture(textureI, nullptr);
			state->permutationData.ExtraFeatureDescriptor &= ~(1 << textureI);
		}
	}
}
