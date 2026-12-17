#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <string_view>

namespace Util::FeatureProfiling
{
	/** Feature-owned scopes and shared engine stages have separate attribution. */
	struct View
	{
		std::string_view feature;
		std::string_view ownedRoot;
		std::span<const std::string_view> sharedPrefixes{};
		bool ownedGpu = true;
		const char* coverage = "Timings cover the instrumented passes on this page.";
		std::span<const std::string_view> ownedPrefixes{};  // Additional owned passes outside ownedRoot.
		const char* ownedCoverage = nullptr;

		/** CPU-only update scopes never become feature-owned GPU timings. */
		bool HasOwnedTimings(bool cpuMode) const { return (!ownedRoot.empty() || !ownedPrefixes.empty()) && (cpuMode || ownedGpu); }

		/** Coverage of owned scopes when shared engine stages are excluded. */
		const char* OwnedCoverage() const
		{
			if (!HasOwnedTimings(true))
				return "No separately instrumented scopes. Use an on/off comparison to isolate this feature.";
			if (!ownedGpu)
				return "CPU update scopes only. Shared GPU stages are excluded.";
			return ownedCoverage ? ownedCoverage : coverage;
		}
	};

	inline constexpr auto materialPasses = std::to_array<std::string_view>({ "SharedScene::World", "Deferred::DeferredComposite", "DeferredComposite" });
	inline constexpr auto grassPasses = std::to_array<std::string_view>({ "Grass::Legacy", "Grass::PBRRequested" });
	inline constexpr auto waterPasses = std::to_array<std::string_view>({ "SharedScene::World", "Water::RenderWaterEffects" });
	inline constexpr auto waterHorizonPasses = std::to_array<std::string_view>({ "Water::Horizon", "Water::HorizonHaze" });
	inline constexpr auto shadowPasses = std::to_array<std::string_view>({ "SharedScene::DirectionalShadows" });
	inline constexpr auto vrPasses = std::to_array<std::string_view>({ "ScreenSpaceShadows", "SSS", "ScreenSpaceGI", "DynamicCubemaps",
		"Deferred::DeferredComposite", "DeferredComposite", "Upscaling::FoveatedMaskVisualization" });
	inline constexpr auto stereoPasses = std::to_array<std::string_view>({ "StereoBlend" });
	inline constexpr auto screenSpaceShadowPasses = std::to_array<std::string_view>({ "SSS" });
	inline constexpr auto foveatedUpscalingPasses = std::to_array<std::string_view>({ "FoveatedRender::EncodeUpscalingTextures" });
	inline constexpr auto neuralRenderingPasses = std::to_array<std::string_view>({ "Upscaling::DLSSNeuralRendering", "Upscaling::DLSSNeuralRenderingStereo", "Upscaling::DLSSNeuralRenderingSequentialStereo",
		"Upscaling::DLSSNRDepthGuide", "Upscaling::NRColorPrepare", "Upscaling::NRColorReconstruct", "Upscaling::NRColorExposureCapture",
		"Upscaling::DLSS5EarlyCharacterMaskBounds", "Upscaling::DLSS5CharacterMask", "Upscaling::DLSS5CharacterCategoryCapture",
		"Upscaling::DLSS5CharacterRoiSetup", "Upscaling::DLSS5CharacterComposite", "Upscaling::NeuralFinalLdrPreUi" });
	inline constexpr const char* sharedCoverage =
		"Shared pass self times include vanilla rendering and other effects. They are not a feature-cost subtotal. Use on/off comparison for this feature's added cost.";
	inline constexpr const char* materialCoverage =
		"Runs in shared shaders. World/deferred timings show rendering context, not this feature's isolated cost.";

	inline constexpr auto views = std::to_array<View>({ { "DynamicCubemaps", "DynamicCubemaps" },
		{ "FurShells", "FurShells", {}, true, "Fur shell draws, deferred replays and depth copies. The base object's shared shading is excluded." },
		{ "GrassCollision", "GrassCollision" },
		{ "GrassOptimizations", "GrassOptimizations" },
		{ "ImageBasedLighting", "IBL" },
		{ "LightLimitFix", "LightLimitFix" },
		{ "NeuralRendering", "NeuralRendering", {}, true, "Instrumented NR evaluation, colour processing and actor preparation. Subtotal excludes ordinary upscaling.", neuralRenderingPasses, "Instrumented D3D11 neural-rendering passes and CPU preparation only. Evaluation on other GPU queues is excluded." },
		{ "ScreenSpaceGI", "ScreenSpaceGI" },
		{ "ScreenSpaceShadows", "ScreenSpaceShadows", {}, true, "Screen-space shadow passes, including per-eye ray marching.", screenSpaceShadowPasses },
		{ "Skylighting", "Skylighting" },
		{ "SubsurfaceScattering", "SubsurfaceScattering" },
		{ "TerrainBlending", "TerrainBlending" },
		{ "TerrainShadows", "TerrainShadows" },
		{ "TerrainTessellation", "TerrainTessellation", {}, true, "Terrain draw submission and CPU frame preparation. Excludes shader compilation, draw validation/uploads/restoration and background capture. GPU draw times include terrain shading; use an on/off comparison for added cost." },
		{ "AdaptiveBrightness", "UnderwaterDepthOfField", {}, true, "Underwater DOF correction and global Water Horizon passes. Other Visuals adjustments have no separate timers. Water Horizon is independent of the Visuals master switch.", waterHorizonPasses },
		{ "Upscaling", "Upscaling", {}, true, "Upscaling and foveated input preparation. Neural Rendering has its own timings; other GPU queues are excluded.", foveatedUpscalingPasses },
		{ "VolumetricLighting", "VolumetricLighting" },
		{ "VolumetricShadows", "VolumetricShadows" },
		{ "VR", "VR", vrPasses, true, "Partial VR timings: stereo processing and shared passes affected by stereo/foveation. Not total VR cost or isolated foveation cost.", stereoPasses, "Instrumented stereo, pointer and depth-culling work only. Shared stages and the isolated cost of foveation are excluded." },
		{ "CloudShadows", "CloudShadows", {}, true, "Times cubemap clears/copies only. Shared cloud rendering and shadow application are excluded from the subtotal." },
		{ "InteriorSun", "InteriorSun", shadowPasses, false, "CPU: shadow-caster selection/job preparation. GPU: shared directional-shadow rendering." },
		{ "Wetterness", "Wetterness", materialPasses, false, "CPU: weather, wetness and puddle updates. GPU: shared rendering stages that include wetness shaders." },
		{ "SnowCover", "SnowCover", materialPasses, false, "CPU: snow updates, fire-source scanning and texture binding. GPU: shared snow shading, not an isolated snow cost." },
		{ "TruePBR", "", materialPasses, false, materialCoverage },
		{ "ExtendedMaterials", "", materialPasses, false, materialCoverage },
		{ "DetailMaps", "", materialPasses, false, materialCoverage },
		{ "TerrainVariation", "", materialPasses, false, materialCoverage },
		{ "ExtendedTranslucency", "", materialPasses, false, materialCoverage },
		{ "FoliageLighting", "", materialPasses, false, materialCoverage },
		{ "GrassLighting", "", grassPasses, false, "Shared grass draws include native rendering and other grass effects. Use an on/off comparison for added lighting cost." },
		{ "HairSpecular", "", materialPasses, false, materialCoverage },
		{ "Skin", "", materialPasses, false, materialCoverage },
		{ "InverseSquareLighting", "", materialPasses, false, materialCoverage },
		{ "LinearLighting", "", materialPasses, false, materialCoverage },
		{ "LODBlending", "", materialPasses, false, materialCoverage },
		{ "TerrainHelper", "", materialPasses, false, materialCoverage },
		{ "UnifiedWater", "", waterPasses, false, "Shared water rendering includes native water and other effects. This startup feature cannot be isolated with an in-game on/off comparison." },
		{ "WaterEffects", "", waterPasses, false, "Water effects run inside shared shaders. The world and water-effects stages include vanilla rendering and other effects." } });

	/** These utility features do not expose profiling controls, even with retained samples. */
	inline bool IsExcluded(std::string_view feature)
	{
		return feature == "Screenshot" || feature == "TextureStreaming";
	}

	/** Returns stable coverage even before a scene has produced timing samples. */
	inline const View* Find(std::string_view feature)
	{
		for (const auto& view : views)
			if (view.feature == feature)
				return &view;
		return nullptr;
	}

	/** Matches a timer or namespace without accepting a similarly named feature. */
	inline bool Matches(std::string_view timer, std::string_view prefix)
	{
		return !prefix.empty() && (timer == prefix ||
									  (timer.starts_with(prefix) && timer.substr(prefix.size()).starts_with("::")));
	}
	/** Specific aliases take precedence over a broader enclosing namespace. */
	inline std::size_t OwnedPrefixLength(const View& view, std::string_view timer)
	{
		std::size_t length = Matches(timer, view.ownedRoot) ? view.ownedRoot.size() : 0;
		for (const auto prefix : view.ownedPrefixes) {
			if (Matches(timer, prefix))
				length = std::max(length, prefix.size());
		}
		return length;
	}

	/** Match owned passes without attributing unrelated work from their enclosing feature. */
	inline bool MatchesOwned(const View& view, std::string_view timer)
	{
		return OwnedPrefixLength(view, timer) != 0;
	}

	/** Attribute each pass once; ambiguous equal ownership remains unattributed. */
	inline bool MatchesExclusiveOwned(const View& view, std::string_view timer)
	{
		const auto length = OwnedPrefixLength(view, timer);
		return length && std::ranges::none_of(views, [&](const auto& other) {
			return other.feature != view.feature && OwnedPrefixLength(other, timer) >= length;
		});
	}

	/** Map feature names and legacy timer roots through the same exclusive ownership rules. */
	inline bool MatchesFeature(std::string_view feature, std::string_view timer, bool cpuMode)
	{
		if (const auto* view = Find(feature))
			return view->HasOwnedTimings(cpuMode) && MatchesExclusiveOwned(*view, timer);
		return Matches(timer, feature);
	}

}
