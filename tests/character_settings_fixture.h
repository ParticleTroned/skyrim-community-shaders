#pragma once

#include "Features/Upscaling/NeuralRendering/CharacterSettings.h"

namespace TestFixtures
{
	using namespace NeuralRendering;

	// Match the production flat settings interface without a game/D3D dependency.
	struct FlatCharacterSettings
	{
		bool neuralRenderingEnabled = false;
		bool neuralRenderingBatchedStereo = true;
		float foveatedRightEyeMaskOffsetX = 0.25f;
		bool neuralCharacterSceneStrengthsEnabled = false;
		bool neuralCharacterRenderingEnabled = CharacterPolicy::kDefaultEnabled;
		bool neuralCharacterVisualIsolationEnabled = CharacterPolicy::kDefaultVisualIsolation;
		bool neuralCharacterFacesEnabled = CharacterPolicy::kDefaultFaces;
		bool neuralCharacterSkinEnabled = CharacterPolicy::kDefaultSkin;
		bool neuralCharacterHairEnabled = CharacterPolicy::kDefaultHair;
		bool neuralCharacterHumansEnabled = true;
		bool neuralCharacterOtherHumanoidsEnabled = true;
		bool neuralCharacterCreaturesEnabled = CharacterPolicy::kDefaultCreatures;
		bool neuralCharacterAnimalsEnabled = CharacterPolicy::kDefaultAnimals;
		bool neuralCharacterOtherActorsEnabled = CharacterPolicy::kDefaultOtherActors;
		bool neuralCharacterProviderBlending = false;
		bool neuralCharacterPackedCrops = false;
		bool neuralCharacterArmorEnabled = false;
		bool neuralCharacterWeaponsEnabled = false;
		float neuralCharacterFaceStrength = CharacterPolicy::kDefaultFaceStrength;
		float neuralCharacterSkinStrength = CharacterPolicy::kDefaultSkinStrength;
		float neuralCharacterHairStrength = CharacterPolicy::kDefaultHairStrength;
		float neuralCharacterArmorStrength = CharacterPolicy::kDefaultArmorStrength;
		float neuralCharacterWeaponsStrength = CharacterPolicy::kDefaultWeaponsStrength;
		float neuralCharacterMaximumDistanceMeters = CharacterPolicy::kDefaultMaximumDistanceMeters;
		float neuralCharacterFocusScale = NeuralRendering::CharacterPolicy::kDefaultFocusScale;
		bool neuralCharacterAdaptiveRoiSelectionEnabled = CharacterPolicy::kDefaultAdaptiveRoiSelection;
		std::uint32_t neuralCharacterMinimumFacePixelSize = CharacterPolicy::kDefaultMinimumFacePixelSize;

		std::uint32_t neuralCharacterCropMode = CharacterPolicy::kDefaultCropMode;
		float neuralCharacterRoiMargin = CharacterPolicy::kDefaultRoiMargin;
		std::uint32_t neuralCharacterRoiHoldFrames = CharacterPolicy::kDefaultRoiHoldFrames;
		bool neuralCharacterDepthAwareFeatherEnabled = CharacterPolicy::kDefaultDepthAwareFeather;
		bool neuralCharacterVisibilityDepthTestEnabled = CharacterPolicy::kDefaultVisibilityDepthTest;
		std::uint32_t neuralCharacterFeatherRadius = CharacterPolicy::kDefaultFeatherRadius;
		float neuralCharacterDepthThreshold = CharacterPolicy::kDefaultFeatherDepthThreshold;
		std::uint32_t neuralCharacterDebugView = static_cast<std::uint32_t>(CharacterDebugView::Off);
		std::uint32_t neuralCharacterMaskTestMode = static_cast<std::uint32_t>(CharacterMaskTestMode::Authored);

		bool operator==(const FlatCharacterSettings&) const = default;
	};

}
