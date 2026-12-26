#include "Features/FoveatedCommon.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Foveation.h"
#include "Features/Upscaling/Detail/Neural.h"
#include "Features/Upscaling/Detail/RenderDoc.h"
#include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "Features/Upscaling/NeuralRendering/ModelResolution.h"
#include "Features/Upscaling/NeuralRendering/Renderer.h"
#include "Features/Upscaling/NeuralRendering/Runtime.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Menu.h"
#include "Menu/SettingsPage.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/OpenCompositeInterop.h"
#include "Utils/UI.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <span>
#include <string>

using namespace UpscalingDetail;

void Upscaling::DrawNeuralRenderingEnableControl()
{
	const bool hardwareSupported = IsNeuralRenderingHardwareSupported();
	auto hardwareGuard = Util::DisableGuard(!hardwareSupported);
	const auto& driver = NeuralRendering::Runtime::GetDriverSupport();
	const bool runtimeInstalled = NeuralRendering::Runtime::IsInstalled();
	const auto status = NeuralRendering::Renderer::Instance().GetSnapshot();
	const bool renderScaleAvailable = IsNeuralRenderingUpscalingAvailable();
	{
		auto guard = Util::DisableGuard(!runtimeInstalled || !renderScaleAvailable || ((driver.RequiresUpdate() || status.failureLatched || status.quarantined) && !settings.neuralRenderingEnabled));
		bool enabled = settings.neuralRenderingEnabled;
		if (Util::Widgets::Checkbox("Enabled", &enabled)) {
			std::string error;
			if (!ToggleNeuralRendering(&error))
				logger::warn("[NeuralRendering] UI toggle rejected: {}", error);
		}
		if (auto tooltip = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Enabled is your saved choice, not confirmation that NR is running. The header shows runtime readiness.");
			if (!runtimeInstalled)
				ImGui::TextUnformatted(NeuralRendering::Runtime::kMissingRuntimeNotice);
			else if (!hardwareSupported)
				ImGui::TextUnformatted(NeuralRendering::Runtime::kUnsupportedHardwareNotice);
			else if (driver.RequiresUpdate())
				ImGui::TextUnformatted(driver.Message().c_str());
			else if (status.quarantined)
				ImGui::TextUnformatted("Restart the game before enabling NR; its resources cannot recover safely in this session.");
			else if (status.failureLatched)
				ImGui::TextUnformatted("Reset Neural Rendering Runtime below, or wait for automatic recovery, before enabling NR.");
			else if (!renderScaleAvailable)
				ImGui::TextUnformatted(GetNeuralRenderingUpscalingWaitMessage().c_str());
			else {
				ImGui::TextUnformatted("Enhance scene detail with NR. Off removes its rendering cost and keeps settings. Enabling NR turns FOV + TAA off.");
				if (settings.neuralRenderingEnabled && status.runtimeStatus == NeuralRendering::RuntimeStatus::NotProbed)
					ImGui::TextUnformatted("NR has not checked its runtime yet. Load a save and resume gameplay with game menus closed. If it remains inactive, use Mode > Reset Neural Rendering Runtime.");
			}
		}
	}
}

std::string Upscaling::GetNeuralRenderingUpscalingWaitMessage() const
{
	if (GetNeuralRenderingMode() != NeuralRendering::RenderingMode::ReducedResolution)
		return "This NR mode cannot run with the current upscaler. Review Mode and Display > Upscaling.";
	if (IsOpenCompositeUpscalingBlocked())
		return "NR Before DLSS needs CSX Render Scale. Use SteamVR, or select After upscaling in Mode.";
	if (IsRenderDocUpscalingBlocked())
		return std::format("NR Before DLSS is unavailable: {}. Disable RenderDoc and restart, or select After upscaling in Mode.", GetRenderDocUpscalingBlockReason());
	const auto profile = GetPendingVRRenderScaleDesiredProfile();
	if (const auto* blocker = GetNeuralRenderingUpscalingProfileBlocker(GetNeuralRenderingMode(), profile.method, profile.qualityMode, profile.renderScaleModeEnabled))
		return std::format("NR Before DLSS is waiting: incompatible upscaling setting ({}). {}", blocker,
			globals::game::isVR ? "Choose below-native DLSS and enable Render Scale in Display > Upscaling." : "Choose below-native DLSS in Display > Upscaling.");
	if (globals::game::isVR && IsVRStartupNativeFallbackRestartRequired())
		return "Render Scale could not start. Open Display > Upscaling for recovery options, or restart.";
	if (globals::game::isVR && IsVRStartupMainMenuRenderStateActive())
		return "Load a save to activate DLSS, Render Scale and NR Before DLSS.";
	if (const auto* blocker = GetNeuralRenderingUpscalingProfileBlocker(GetNeuralRenderingMode(), GetRuntimeUpscaleMethod(), GetRuntimeQualityMode(), GetVRRenderScaleModeRequested()))
		return std::format("NR is waiting for compatible rendering ({}). Check active settings in Display > Upscaling.", blocker);
	return "NR is waiting for Render Scale to become active. Check Display > Upscaling, or select After upscaling in Mode.";
}

void Upscaling::DrawNeuralRenderingMasterControl([[maybe_unused]] bool a_showDiagnostics)
{
	const bool hardwareSupported = IsNeuralRenderingHardwareSupported();
	const auto& driver = NeuralRendering::Runtime::GetDriverSupport();
	if (hardwareSupported && !driver.installedRelease && !driver.RequiresUpdate())
		MenuUI::AvailabilityNotice(driver.Message().c_str());
	auto hardwareGuard = Util::DisableGuard(!hardwareSupported);
	const bool runtimeInstalled = NeuralRendering::Runtime::IsInstalled();
	const auto status = NeuralRendering::Renderer::Instance().GetSnapshot();
	const bool renderScaleAvailable = IsNeuralRenderingUpscalingAvailable();
	if (!renderScaleAvailable && runtimeInstalled && settings.neuralRenderingEnabled) {
		if (ImGui::Button("Turn off NR"))
			settings.neuralRenderingEnabled = false;
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Turns off your saved NR choice so it stays off when compatible upscaling is available.");
	}
	if (runtimeInstalled && !status.quarantined) {
		const bool resetRuntime = ImGui::Button("Reset Neural Rendering Runtime");
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Retry NR without changing your settings. Resume gameplay with game menus closed to check activation. Quarantined resources require a game restart.");
		if (resetRuntime) {
			if (NeuralRendering::Renderer::Instance().Reset()) {
				NeuralRendering::CharacterRendering::Instance().Reset();
				RequestHistoryReset();
			} else {
				Util::Text::WrappedError("Neural Rendering could not reset safely. Its resources have been retained.");
			}
		}
	}
}

void Upscaling::DrawNeuralRenderingCropControl(bool a_showDiagnostics)
{
	const std::array<MenuUI::Choice, 3> modes{ { { "calibrated", "Calibrated (session)", "Session calibration", "Uses the current session calibration for actor processing." },
		{ "cropped", "Cropped", "Process the actor region", "Processes a smaller area around selected actors and can improve performance." },
		{ "uncropped", "Uncropped", "Process the full view", "Processes the full view while keeping the same actor and material selections." } } };
	const int first = a_showDiagnostics ? 0 : 1;
	const int choice = MenuUI::ChoiceCards("Actor processing area", static_cast<int>(std::min(settings.neuralCharacterCropMode, 2u)) - first, std::span(modes).subspan(first));
	if (choice >= 0)
		settings.neuralCharacterCropMode = static_cast<uint>(choice + first);
	if (!a_showDiagnostics && settings.neuralCharacterCropMode == 0) {
		ImGui::TextUnformatted("Session calibration active");
		Util::AddTooltip("Choose Cropped or Uncropped to change the processing area.");
	}
}

namespace
{
	void DrawNeuralRenderingActorCategories(Upscaling::Settings& settings)
	{
		const std::array<MenuUI::ToggleChoice, 5> actors{ {
			{ "Humans", &settings.neuralCharacterHumansEnabled, "Applies the material choices below to humans, including children and vampires." },
			{ "Other humanoids", &settings.neuralCharacterOtherHumanoidsEnabled, "Applies the material choices below to elves, Orcs, Khajiit, Argonians and other humanoid races." },
			{ "Beasts / creatures", &settings.neuralCharacterCreaturesEnabled, "Applies the material choices below to creatures such as werewolves, trolls, dragons and undead." },
			{ "Animals", &settings.neuralCharacterAnimalsEnabled, "Applies the material choices below to wildlife, including horses, wolves, spiders and chaurus." },
			{ "Other / unknown", &settings.neuralCharacterOtherActorsEnabled, "Applies the material choices below to actors whose race has no recognised type." },
		} };
		const std::array<MenuUI::ToggleChoice, 5> materials{ {
			{ "Faces", &settings.neuralCharacterFacesEnabled, "Uses Face Strength on the faces of selected actors." },
			{ "Skin", &settings.neuralCharacterSkinEnabled, "Uses Skin Strength on selected bodies, including fur and scales." },
			{ "Hair", &settings.neuralCharacterHairEnabled, "Uses Hair Strength on the hair of selected actors." },
			{ "Armour / clothing", &settings.neuralCharacterArmorEnabled, "Uses Armour / Clothing Strength on clothing, armour and shields worn by selected actors." },
			{ "Weapons", &settings.neuralCharacterWeaponsEnabled, "Apply Weapon Strength to selected actors' weapons and ammunition. Excludes loose items and your own equipment." },
		} };
		const float width = std::max(MenuUI::ToggleColumnWidth(actors), MenuUI::ToggleColumnWidth(materials));
		MenuUI::DetailText("Actor types");
		MenuUI::ToggleGrid("Actor types", actors, width);
		ImGui::Spacing();
		MenuUI::DetailText("Materials");
		MenuUI::ToggleGrid("Materials", materials, width);
	}

	void DrawNeuralRenderingMaterialStrengths(Upscaling::Settings& settings)
	{
		MenuUI::DetailGrid grid("Material strengths");
		const Util::Widgets::ControlLayout layout(true);
		const auto drawStrength = [&grid](const char* label, bool selected, float& strength, const char* help) {
			grid.Next();
			auto guard = Util::DisableGuard(!selected);
			Util::Widgets::SliderFloat(label, &strength,
				NeuralRendering::CharacterPolicy::kMinimumStrength,
				NeuralRendering::CharacterPolicy::kMaximumStrength, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			if (auto tooltip = Util::HoverTooltipWrapper())
				ImGui::TextUnformatted(help);
		};
		drawStrength("Face Strength", settings.neuralCharacterFacesEnabled, settings.neuralCharacterFaceStrength,
			"0 keeps original faces; 1 shows full NR. Applies to every selected actor type.");
		drawStrength("Skin Strength", settings.neuralCharacterSkinEnabled, settings.neuralCharacterSkinStrength,
			"0 keeps original skin, fur and scales; 1 shows full NR. Applies to every selected actor type.");
		drawStrength("Hair Strength", settings.neuralCharacterHairEnabled, settings.neuralCharacterHairStrength,
			"0 keeps original hair; 1 shows full NR. Applies to every selected actor type.");
		drawStrength("Armour / Clothing Strength", settings.neuralCharacterArmorEnabled, settings.neuralCharacterArmorStrength,
			"0 keeps original armour and clothing; 1 shows full NR. Applies to every selected actor type.");
		drawStrength("Weapon Strength", settings.neuralCharacterWeaponsEnabled, settings.neuralCharacterWeaponsStrength,
			"0 keeps original weapons; 1 shows full NR. Applies to every selected actor type.");
	}

	void DrawNeuralRenderingStrengthApplication(Upscaling::Settings& settings)
	{
		const std::array<MenuUI::Choice, 2> choices{ { { "csx", "CSX compositor", "Blend the finished NR result · default", "CSX blends the final image using category strengths. Works in every mode with category adjustments or Actors only." },
			{ "ngx", "NGX UIAlpha", "Apply strengths during NR", "NGX applies category strengths during NR. Works in every mode with category adjustments or Actors only." } } };
		const int choice = MenuUI::ChoiceCards("Strength application", settings.neuralCharacterProviderBlending ? 1 : 0, choices);
		if (choice >= 0)
			settings.neuralCharacterProviderBlending = choice == 1;
	}

	void DrawNeuralExecutionSettings(Upscaling::Settings& settings)
	{
		Util::Widgets::Checkbox("Multi-Crop", &settings.neuralCharacterPackedCrops);
		Util::AddTooltip("Processes smaller areas around selected actors to try to save work. Off uses one enclosing area. Requires Actors only and cropped evaluation. Experimental: movement may cause brightness flicker; speed gains are not guaranteed.");
		if (settings.neuralCharacterPackedCrops && (!settings.neuralCharacterRenderingEnabled ||
													   settings.neuralCharacterCropMode != static_cast<std::uint32_t>(NeuralRendering::CharacterCropMode::Cropped)))
			MenuUI::AvailabilityNotice("Crop packing requires Actors only and cropped actor evaluation.");
		if (globals::game::isVR) {
			Util::Widgets::Checkbox("Parallel Eyes", &settings.neuralRenderingParallelEyes);
			Util::AddTooltip("Processes both eyes at the same time to try to finish NR sooner. Off processes them one after the other. Keeps the same appearance settings; errors disable this option until restart.");
			const auto parallel = NeuralRendering::Renderer::Instance().GetSnapshot();
			if (settings.neuralRenderingParallelEyes && parallel.parallelEyesDisabled)
				MenuUI::AvailabilityNotice("Parallel evaluation unavailable this session; NR uses serial evaluation.");
			const bool prewarmSupported = NeuralRendering::PrewarmConfigurationBlocker(settings, true) == nullptr;
			bool prewarmEnabled = settings.neuralRenderingPrewarmEnabled && prewarmSupported;
			{
				auto guard = Util::DisableGuard(!prewarmSupported);
				if (Util::Widgets::Checkbox("Prewarm NR while loading", &prewarmEnabled))
					settings.neuralRenderingPrewarmEnabled = prewarmEnabled;
			}
			Util::AddTooltip("Prepares NR during loading to reduce interruptions when gameplay begins. Off prepares it when first needed. Available only for compatible Before DLSS scene settings and when graphics memory permits.");
		}
	}

	void DrawNeuralIntegerSetting(const char* label, std::uint32_t& value, int minimum, int maximum, const char* format)
	{
		auto* storage = ImGui::GetStateStorage();
		const auto valueId = ImGui::GetID(label);
		const auto editingId = ImGui::GetID(std::format("{} Editing", label).c_str());
		const auto frameId = ImGui::GetID(std::format("{} Frame", label).c_str());
		const auto frame = ImGui::GetFrameCount();
		const bool editing = storage->GetBool(editingId, false) && storage->GetInt(frameId, -1) == frame - 1;
		int pending = editing ? storage->GetInt(valueId) : static_cast<int>(value);
		Util::Widgets::SliderInt(label, &pending, minimum, maximum, format, ImGuiSliderFlags_AlwaysClamp);
		if (ImGui::IsItemDeactivatedAfterEdit())
			value = static_cast<std::uint32_t>(pending);
		storage->SetInt(valueId, pending);
		storage->SetBool(editingId, ImGui::IsItemActive());
		storage->SetInt(frameId, frame);
	}

	void DrawNeuralModelResolutionSettings(Upscaling::Settings& settings)
	{
		DrawNeuralIntegerSetting("NR Model Resolution", settings.neuralRenderingModelResolutionPercent,
			NeuralRendering::kMinimumModelResolutionPercent, NeuralRendering::kMaximumModelResolutionPercent, "%d%%");
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Set NR resolution in any mode, independently of scene resolution, upscaling and strength. Lower may soften detail; 100% keeps original NR resolution. Applies on release.");
		if (settings.neuralRenderingEnabled && settings.neuralRenderingPressureResolutionEnabled) {
			const auto status = NeuralRendering::Renderer::Instance().GetSnapshot();
			if (status.outputCommitted && status.effectiveModelResolutionPercent < settings.neuralRenderingModelResolutionPercent)
				ImGui::TextDisabled("Memory limited: NR at %u%% (requested %u%%)", status.effectiveModelResolutionPercent, settings.neuralRenderingModelResolutionPercent);
		}
		DrawNeuralIntegerSetting("Peripheral compression", settings.neuralRenderingPeripheralCompressionPercent,
			0, NeuralRendering::kMaximumPeripheralCompressionPercent, "%d%%");
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("100% compresses the whole view for maximum performance savings; 0% turns it off. Increasing the percentage extends the compressed band inward, following the FOV mask shape or the rectangular view without FOV.");
		{
			const bool available = settings.neuralRenderingMode == static_cast<unsigned>(NeuralRendering::RenderingMode::ReducedResolution) &&
			                       settings.neuralRenderingPeripheralCompressionPercent != 0 && !settings.neuralCharacterRenderingEnabled;
			auto guard = Util::DisableGuard(!available);
			DrawNeuralIntegerSetting("Face detail protection", settings.neuralRenderingFaceDetailProtectionPercent,
				0, NeuralRendering::kMaximumFaceDetailProtectionPercent, "%d%%");
			Util::AddTooltip("Helps retain nearby NPC face detail by reducing background detail. Active only within 1 metre of the camera/headset; fades to full strength within 0.75 metres. Distant heads skip projection and face mapping. Basic detection still adds CPU work. 0 is off; higher values strengthen protection. Requires Before DLSS, peripheral compression and scene coverage. Applies when released.",
				ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled);
		}
		if (globals::state && globals::state->IsDeveloperMode()) {
			auto guard = Util::DisableGuard(!settings.neuralRenderingGuidedReconstruction);
			DrawNeuralIntegerSetting("NR confidence rejection", settings.neuralRenderingConfidenceRejectionPercent,
				0, NeuralRendering::kMaximumGuidedConfidenceRejectionPercent, "%d%%");
			Util::AddTooltip("Keeps more of the original picture where low-resolution NR is uncertain. 0 is off; higher values protect detail but reduce enhancement. Requires Improve low-resolution NR. Shown in Debug/Trace; saved values still apply at other log levels. Applies when released.",
				ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled);
		}
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	void DrawNeuralReconstructionExperiments(Upscaling::Settings& settings)
	{
		const bool expanded = ImGui::TreeNode("Reconstruction comparisons (DevBench)");
		Util::AddTooltip("Session only. Defaults use production shaders. First use warms each experimental variant; measure after the condition settles.");
		if (!expanded)
			return;
		auto& tuning = settings.neuralReconstructionTuning;
		DrawNeuralIntegerSetting("Shadow transfer protection", tuning.shadowTransferPercent, 0, NeuralRendering::kMaximumShadowTransferPercent, "%d%%");
		Util::AddTooltip("Compressed NR only. 100% bounds brightness transfer into shadows; 0% applies the unbounded residual. Applies on release. Values below 100% share a cached shader; subsequent strength changes do not compile.");
		int footprint = static_cast<int>(std::ranges::find(NeuralRendering::kReconstructionFootprintSubdivisions, tuning.footprintSubdivisions) - NeuralRendering::kReconstructionFootprintSubdivisions.begin());
		static constexpr const char* footprints[]{ "1 rectangle", "4 rectangles (production)", "16 rectangles" };
		if (Util::Widgets::Combo("Preparation footprint", &footprint, footprints, IM_ARRAYSIZE(footprints)))
			tuning.footprintSubdivisions = NeuralRendering::kReconstructionFootprintSubdivisions[footprint];
		Util::AddTooltip("Compressed colour and guides share this footprint. First use compiles and caches that preparation variant; subsequent switches reuse it. More rectangles cost arithmetic but do not fetch a source texel twice. Changing preparation resets temporal history without recreating the model.");
		Util::Widgets::Checkbox("Per-channel output clamping", &tuning.perChannelClamping);
		Util::AddTooltip("On matches production. Off restores whole-pixel rejection when a finite correction exceeds the output format range. First use warms a cached shader. Corrupt samples always retain the source pixel.");
		Util::Widgets::Checkbox("Anchor motion at depth sample", &tuning.depthSampleMotion);
		Util::AddTooltip("Compressed NR only. On matches production. Off anchors motion at the inverse-warped model-cell centre. Changing this resets temporal history without recreating the model.");
		if (ImGui::Button("Restore production reconstruction"))
			tuning = {};
		ImGui::TreePop();
	}
#endif

	void DrawNeuralRuntimeSettings(Upscaling::Settings& settings, bool showDebugControls)
	{
		Util::Widgets::Checkbox("Lower NR resolution under memory pressure", &settings.neuralRenderingPressureResolutionEnabled);
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Temporarily reduces NR detail when graphics memory is tight, then restores it when space is available. Off keeps the requested detail, which can increase memory pressure. Scene resolution and textures stay unchanged.");
		if (showDebugControls) {
			Util::Widgets::Checkbox("Improve low-resolution NR", &settings.neuralRenderingGuidedReconstruction);
			if (auto tooltip = Util::HoverTooltipWrapper())
				ImGui::TextUnformatted("Preserves more detail when NR works at reduced resolution or compressed edges. Off uses simpler smoothing, which can look softer. Adds processing work where supported.");
		}
		Util::Widgets::Checkbox("Pause NR during combat", &settings.neuralRenderingPauseInCombat);
		Util::AddTooltip("Pauses NR during combat to save rendering work. Normal upscaling continues. NR returns after three continuous seconds of peaceful, unpaused gameplay; opening the map also restarts recovery. Off keeps NR active during combat.");
	}

	void DrawNeuralCentralAreaSettings(Upscaling::Settings& settings)
	{
		auto* storage = ImGui::GetStateStorage();
		const auto restoreId = ImGui::GetID("NR central area restore");
		bool limited = settings.neuralRenderingCentralAreaPercent < NeuralRendering::kMaximumCentralAreaPercent;
		if (limited)
			storage->SetInt(restoreId, static_cast<int>(settings.neuralRenderingCentralAreaPercent));
		if (Util::Widgets::Checkbox("Limit NR to central area", &limited)) {
			settings.neuralRenderingCentralAreaPercent = limited ?
			                                                 static_cast<uint32_t>(std::clamp(storage->GetInt(restoreId, NeuralRendering::kDefaultLimitedCentralAreaPercent),
																 static_cast<int>(NeuralRendering::kMinimumCentralAreaPercent), static_cast<int>(NeuralRendering::kMaximumCentralAreaPercent) - 1)) :
			                                                 NeuralRendering::kMaximumCentralAreaPercent;
		}
		Util::AddTooltip("Limits enhancement to the centre of the view, reducing NR work. The edges keep normal upscaling. Off removes this extra limit; headset and actor selections still apply.");
		MenuUI::DetailText("Enhance the centre; keep normal upscaling at the edges.");
		auto guard = Util::DisableGuard(!limited);
		DrawNeuralIntegerSetting("NR central area", settings.neuralRenderingCentralAreaPercent,
			NeuralRendering::kMinimumCentralAreaPercent, NeuralRendering::kMaximumCentralAreaPercent, "%d%%");
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Run NR only in the central part of each headset view. Smaller values reduce its width and height; the rest keeps normal upscaling. Uses the saved FOV shape and eye centres, or view midpoints if unset. 100% adds no central restriction; headset and actor limits still apply. Applies on release.");
		DrawNeuralIntegerSetting("NR central feather", settings.neuralRenderingCentralFeatherPixels,
			0, NeuralRendering::kMaximumCentralFeatherPixels, "%d px");
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Soften the central-area edge in final output pixels, independently of NR resolution. Follows FOV shape with roughly even width on stretched masks. Used when NR central area is below 100%; default 64 px, 0 = hard edge. Applies on release.");
	}

	void DrawNeuralRenderingSharedImageSettings(Upscaling::Settings& settings)
	{
		static constexpr const char* presets[]{
			"Custom", "Balanced", "Fabric Detail", "Natural", "Strong"
		};
		int preset = static_cast<int>(settings.neuralRenderingPreset);
		if (Util::Widgets::Combo(
				"Preset", &preset, presets, IM_ARRAYSIZE(presets))) {
			(void)Upscaling::ApplyNeuralRenderingPreset(
				settings, static_cast<uint32_t>(preset));
		}
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Set Intensity, Local Tone, Local Structure and Skin Structure together. Natural is gentle; Fabric Detail boosts texture; Strong boosts the effect. Custom keeps your values.");

		const auto limits = NeuralRendering::Runtime::Instance().GetTuningLimits(settings.neuralRenderingNetwork);
		limits.Sanitize(settings);
		bool customTuningChanged = false;
		customTuningChanged |= Util::Widgets::SliderFloat(
			"Intensity", &settings.neuralRenderingIntensity, 0.0f, limits.intensity, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Sets overall enhancement for the whole NR image. Higher values make the effect stronger.");
		customTuningChanged |= Util::Widgets::SliderFloat(
			"Local Tone", &settings.neuralRenderingLocalTone, 0.0f, limits.localToneStrength, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Adjusts local brightness and contrast. Higher values allow stronger changes; colour preservation can soften them.");
		customTuningChanged |= Util::Widgets::SliderFloat(
			"Local Structure", &settings.neuralRenderingLocalStructure, 0.0f, limits.localStructureStrength, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Adjusts texture and shape detail throughout the NR image. Higher values add stronger detail.");
		customTuningChanged |= Util::Widgets::SliderFloat(
			"Skin Structure", &settings.neuralRenderingSkinStructure, 0.0f, limits.skinStructureStrength, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Adjust skin detail in the shared NR result. Selection > Skin Strength sets how much appears on selected bodies.");
		int style = static_cast<int>(settings.neuralRenderingStyle);
		if (Util::Widgets::Combo(
				"Style", &style, NeuralRendering::kStyleNames.data(), static_cast<int>(NeuralRendering::kStyleNames.size()))) {
			settings.neuralRenderingStyle = static_cast<uint>(style);
			customTuningChanged = true;
		}
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Choose Standard, Natural or Cinematic. Compare in the same scene; styles are appearances, not quality levels.");
		if (customTuningChanged)
			settings.neuralRenderingPreset = 0;
	}

	void DrawNeuralRenderingCategoryControls(Upscaling::Settings& settings, bool missingFov)
	{
		int coverage = settings.neuralCharacterRenderingEnabled ? 2 : settings.neuralCharacterSceneStrengthsEnabled ? 1 :
		                                                                                                              0;
		std::array<MenuUI::Choice, 3> choices{ { { "scene", "Entire scene", "Shared appearance throughout", "Enhances the entire scene with the shared appearance settings." },
			{ "categories", "Scene + categories", "Tune actors within scene NR", "Adjusts selected actor materials while keeping scene NR everywhere else." },
			{ "actors", "Actors only", "Leave everything else original", "Enhances selected actor materials and leaves the rest of the scene unchanged." } } };
		choices[1].enabled = !missingFov || settings.neuralCharacterSceneStrengthsEnabled;
		choices[2].enabled = !missingFov || settings.neuralCharacterRenderingEnabled;
		const int choice = MenuUI::ChoiceCards("Coverage", coverage, choices);
		if (choice >= 0) {
			coverage = choice;
			settings.neuralCharacterRenderingEnabled = coverage == 2;
			if (coverage != 2)
				settings.neuralCharacterSceneStrengthsEnabled = coverage == 1;
		}
		{
			auto guard = Util::DisableGuard(missingFov || coverage == 0);
			DrawNeuralRenderingActorCategories(settings);
			DrawNeuralRenderingMaterialStrengths(settings);
		}
	}

}

void Upscaling::DrawNeuralRenderingSettings(UpscaleMethod a_upscaleMethod, const std::function<void(bool)>& a_drawColourSettings)
{
	const Settings previousSettings = settings;
	const bool showDiagnostics = NeuralRendering::kDevelopmentDiagnostics && globals::state && globals::state->IsDeveloperMode();
	{
		NeuralRendering::NormalizeRenderingCoverage(settings, globals::game::isVR);
		const bool dlssSelected = a_upscaleMethod == UpscaleMethod::kDLSS;
		const bool foveatedRouteEnabled =
			IsFoveatedVendorDispatchRequested(settings, a_upscaleMethod);
		const bool fovAvailable = IsNeuralRenderingFovConfigurationAvailable(a_upscaleMethod);
		const bool usesFov = NeuralRendering::RequiresFoveatedMask(GetNeuralRenderingMode(), settings.neuralRenderingFovOnly, globals::game::isVR, settings.neuralRenderingRenderscaleFov);
		const char* modeName = GetNeuralRenderingMode() == NeuralRendering::RenderingMode::ReducedResolution ? "Before DLSS" : "After upscaling";
		const auto coverageName = settings.neuralRenderingCentralAreaPercent < NeuralRendering::kMaximumCentralAreaPercent ?
		                              std::format("{}% central{}", settings.neuralRenderingCentralAreaPercent, usesFov ? " + headset mask" : "") :
		                              std::string(usesFov ? "Headset mask" : "Whole view");
		const bool nativeMaskComparison = NeuralRendering::Color::Registry::Instance().Snapshot().experiments.NativeControlMaskEnabled();
		const char* blendingName = settings.neuralCharacterProviderBlending ? (nativeMaskComparison ? "NGX RGB mask (comparison)" : "NGX UIAlpha") : "CSX compositor";
		const char* selectionName = settings.neuralCharacterRenderingEnabled ? "Actors only" : settings.neuralCharacterSceneStrengthsEnabled ? "Scene + category adjustments" :
		                                                                                                                                       "Entire scene";
		MenuUI::SettingsPage page("NeuralRendering", {
														 { "mode", "Mode", "Where NR runs", std::format("{} / {}", modeName, coverageName), true, true, "Set the foundation", "Mode & coverage", "Choose where NR runs before tuning its appearance.", true, true, nullptr, "blending" },
														 { "blending", "Blending", "How selected edits are applied", blendingName, true, true, nullptr, nullptr, "Choose how your strength adjustments are applied." },
														 { "look", "Look", "Preset, detail and overall intensity", std::format("{} / Intensity {:.2f}", NeuralRendering::kStyleNames[NeuralRendering::ClampStyle(settings.neuralRenderingStyle)], settings.neuralRenderingIntensity), true, true, "Shape the shared picture", nullptr, "One appearance for the scene and all selected actors.", true, true, nullptr, "colour" },
														 { "colour", "Colour", "Colour and lighting preservation", "Refine the shared appearance", true, true, nullptr, nullptr, "Refine colour while preserving the lighting you prefer." },
														 { "selection", "Selection", "Actor types, materials and strengths", selectionName, true, true, "Refine where it is applied", nullptr, "Choose where the enhancement appears and adjust its strength.", true, true, nullptr, "actors" },
														 { "actors", "Actors", "Optional: distance, focus and edges", settings.neuralCharacterRenderingEnabled ? "Actor coverage and edges" : "Not used in scene mode", true, true, nullptr, nullptr, "With Actors only selected, refine distance, coverage and edges.", settings.neuralCharacterRenderingEnabled && (!usesFov || fovAvailable) },
														 { "diagnostics", "Diagnostics", "Inspect diagnostic controls and experiments.", {}, showDiagnostics, false },
													 },
			"", "");
		if (!page.Is("overview"))
			DrawNeuralRenderingMasterControl(showDiagnostics);
		auto settingsAvailabilityGuard = Util::DisableGuard(!IsNeuralRenderingEnabled());
		ApplyNeuralRenderingFovConstraint(settings);
		if (!page.Is("overview"))
			DrawNeuralRenderingFovWarning(true);
		if (page.Is("mode")) {
			auto& runtime = NeuralRendering::Runtime::Instance();
			{
				const bool supported = runtime.SupportsNetworkSelection();
				auto networkGuard = Util::DisableGuard(!supported);
				static constexpr const char* networks[]{ "Lightweight (Preset B)", "Legacy (Preset A)" };
				static constexpr const char* installedDefault[]{ "Installed DLL default" };
				int network = supported && settings.neuralRenderingNetwork == NeuralRendering::kNetworkLegacy ? 1 : 0;
				if (Util::Widgets::Combo("NR network", &network, supported ? networks : installedDefault, supported ? IM_ARRAYSIZE(networks) : IM_ARRAYSIZE(installedDefault))) {
					settings.neuralRenderingNetwork = network == 1 ? NeuralRendering::kNetworkLegacy : NeuralRendering::kNetworkDefault;
					runtime.GetTuningLimits(settings.neuralRenderingNetwork).Sanitize(settings);
				}
				Util::AddTooltip("Lightweight uses the newer, lighter model; Legacy keeps the older model. This changes NR processing separately from appearance style. Switching can briefly interrupt enhancement and adjusts settings to supported ranges.");
			}
			if (!runtime.SupportsNetworkSelection())
				ImGui::TextDisabled("This runtime uses its default network; explicit choices require 310.9.");
			ImGui::Spacing();
			std::array<MenuUI::Choice, 2> renderingModes{ { { "full", "After upscaling", "Output resolution", "Enhance the finished scene after upscaling. Available with or without Render Scale. In VR, coverage follows VR > FOV." },
				{ "scaled", "Before DLSS", "Render resolution", "Enhance the smaller image before DLSS. Requires scaled DLSS and, in VR, Render Scale. In VR, coverage follows VR > FOV." } } };
			for (uint index = 0; index < renderingModes.size(); ++index) {
				const auto mode = NeuralRendering::kSelectableRenderingModes[index];
				renderingModes[index].enabled = IsNeuralRenderingUpscalingAvailable(mode);
			}
			const int selected = GetNeuralRenderingMode() == NeuralRendering::RenderingMode::ReducedResolution ? 1 : 0;
			const int choice = MenuUI::ChoiceCards("Rendering mode", selected, renderingModes);
			if (choice >= 0 && static_cast<std::size_t>(choice) < renderingModes.size())
				settings.neuralRenderingMode = static_cast<uint>(NeuralRendering::kSelectableRenderingModes[choice]);
			if (globals::game::isVR) {
				ImGui::TextDisabled(settings.neuralRenderingFovOnly ? "Coverage: shared VR FOV mask" : "Coverage: whole headset view");
				Util::AddTooltip("Both NR modes follow VR > FOV. FOV off processes the full view; FOV on uses the shared mask. The central-area controls restrict NR alone.");
			}
			const bool debugMode = globals::state && globals::state->IsDeveloperMode();
			if (debugMode) {
				const char* description = settings.neuralRenderingCentralAreaPercent < NeuralRendering::kMaximumCentralAreaPercent ?
				                              "NR enhances the central area and blends into the original scene at its edge. Existing headset and actor selections also apply." :
				                          GetNeuralRenderingMode() == NeuralRendering::RenderingMode::ReducedResolution ?
				                              "NR enhances the smaller image before DLSS builds the final picture." :
				                          settings.neuralRenderingFovOnly ?
				                              "NR enhances the finished scene inside your FOV masks, preserving the scene outside." :
				                              "NR enhances the whole finished scene. This usually costs more performance.";
				static const char* lastDescription = nullptr;
				if (lastDescription != description) {
					logger::debug("[NeuralRendering] {}", description);
					if (globals::game::isVR)
						logger::debug("[NeuralRendering] Set up the shared FOV shape in VR > FOV.");
					lastDescription = description;
				}
			}
			ImGui::Spacing();
			DrawNeuralModelResolutionSettings(settings);
#ifdef DEVBENCH_BRIDGE_ENABLED
			DrawNeuralReconstructionExperiments(settings);
#endif
			if (debugMode)
				DrawNeuralExecutionSettings(settings);
			ImGui::Spacing();
			ImGui::Separator();
			DrawNeuralCentralAreaSettings(settings);
			ImGui::Separator();
			ImGui::Spacing();
			DrawNeuralRuntimeSettings(settings, debugMode);
		}
		const bool reducedResolution = GetNeuralRenderingMode() == NeuralRendering::RenderingMode::ReducedResolution;
		const bool missingFov = NeuralRendering::RequiresFoveatedMask(GetNeuralRenderingMode(), settings.neuralRenderingFovOnly, globals::game::isVR, settings.neuralRenderingRenderscaleFov) &&
		                        !fovAvailable;
		if (missingFov)
			ImGui::TextWrapped(settings.neuralRenderingEnabled ?
								   "NR is waiting for the shared FOV mask. Check VR > FOV and select DLSS or FSR, or turn FOV off." :
								   "The shared FOV mask requires DLSS or FSR. Check VR > FOV, or turn FOV off.");
		else if (NeuralRendering::RequiresFoveatedMask(GetNeuralRenderingMode(), settings.neuralRenderingFovOnly, globals::game::isVR, settings.neuralRenderingRenderscaleFov) &&
				 !IsNeuralRenderingFovConfigurationAvailable())
			ImGui::TextDisabled("FOV is configured; this NR route waits until runtime upscaling is available.");
		if (page.Is("blending"))
			DrawNeuralRenderingStrengthApplication(settings);
		const bool missingRenderScale = !IsNeuralRenderingUpscalingAvailable();
		const bool routeAvailable = !missingRenderScale && !missingFov && (NeuralRendering::UsesIndependentFinalLdrInputs(GetNeuralRenderingMode(), a_upscaleMethod == UpscaleMethod::kFSR) || (dlssSelected && (GetNeuralRenderingMode() == NeuralRendering::RenderingMode::ReducedResolution || foveatedRouteEnabled)));
		if (!routeAvailable && !missingFov && !missingRenderScale)
			MenuUI::AvailabilityNotice("This mode requires NVIDIA DLSS.");

		{
			if (page.Is("diagnostics") && showDiagnostics && ImGui::TreeNode("Execution diagnostics")) {
				ImGui::TextDisabled("Pipeline arrangement: %s", NeuralRendering::GetPipelineArrangementName(GetNeuralRenderingArrangement()));
				if (globals::game::isVR) {
					static constexpr const char* stereoSubmissionModes[]{
						"Per-eye",
						"Batched (default)"
					};
					int stereoSubmission = settings.neuralRenderingBatchedStereo ? 1 : 0;
					if (Util::Widgets::Combo(
							"Stereo Submission",
							&stereoSubmission,
							stereoSubmissionModes,
							IM_ARRAYSIZE(stereoSubmissionModes))) {
						settings.neuralRenderingBatchedStereo = stereoSubmission != 0;
					}
					if (auto tooltip = Util::HoverTooltipWrapper())
						ImGui::TextUnformatted("Batched submits both independent eye evaluations together. Regions and eye histories stay separate. Per-eye is for diagnostic comparison.");
				} else {
					ImGui::TextDisabled("Submission: Mono");
				}

				static constexpr const char* outputCommitModes[]{
					"Staged",
					"Direct"
				};
				const bool requiresStagedOutput = !NeuralRendering::EffectiveDirectCommit(GetNeuralRenderingMode(), true);
				int outputCommit = settings.neuralRenderingDirectCommit && !requiresStagedOutput ? 1 : 0;
				{
					auto guard = Util::DisableGuard(requiresStagedOutput);
					if (Util::Widgets::Combo(
							requiresStagedOutput ? "Output Commit (effective)" : "Output Commit",
							&outputCommit,
							outputCommitModes,
							IM_ARRAYSIZE(outputCommitModes))) {
						settings.neuralRenderingDirectCommit = outputCommit != 0;
					}
					if (auto tooltip = Util::HoverTooltipWrapper())
						ImGui::TextUnformatted("Direct avoids an output copy and is preferred. Before DLSS requires Staged output. After upscaling supports either and keeps a separate actor baseline.");
				}
				if (requiresStagedOutput) {
					ImGui::TextDisabled(reducedResolution ?
											"Reduced resolution uses Staged output before DLSS." :
											"Actor selection uses Staged output to preserve unselected pixels.");
					if (settings.neuralRenderingDirectCommit)
						ImGui::TextDisabled("Saved preference: Direct, used when the selected route supports it.");
				}

				const bool batchedStereo = settings.neuralRenderingBatchedStereo;
				const bool directCommit = settings.neuralRenderingDirectCommit && !requiresStagedOutput;
				ImGui::TextColored(
					routeAvailable ?
						ImVec4(0.40f, 0.85f, 0.50f, 1.0f) :
						ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),
					"Effective execution: %s",
					globals::game::isVR ? NeuralRendering::GetImplementationDisplayName(
											  batchedStereo, directCommit) :
										  (directCommit ? "Mono + direct" : "Mono + staged"));
				Util::AddTooltip("Execution comparisons do not change the selected model or actor materials.");
				ImGui::TreePop();
			}
		}

		if (page.Is("look"))
			DrawNeuralRenderingSharedImageSettings(settings);
		{
			if ((page.Is("colour") || page.Is("diagnostics")) && a_drawColourSettings)
				a_drawColourSettings(page.Is("diagnostics"));
			if (page.Is("selection"))
				DrawNeuralRenderingCategoryControls(settings, missingFov);
			if (page.Is("actors")) {
				if (!settings.neuralCharacterRenderingEnabled &&
					MenuUI::AvailabilityNotice("These controls are inactive in scene mode. Choose Actors only in Selection to use them.", "Open Selection"))
					MenuUI::SettingsPage::Select("NeuralRendering", "selection");
				auto actorGuard = Util::DisableGuard(!settings.neuralCharacterRenderingEnabled || missingFov);
				DrawNeuralRenderingCropControl(showDiagnostics);

				Util::Widgets::SliderFloat(
					"Maximum actor distance", &settings.neuralCharacterMaximumDistanceMeters,
					NeuralRendering::CharacterPolicy::kMinimumDistanceMeters,
					NeuralRendering::CharacterPolicy::kMaximumDistanceMeters,
					"%.1f m", ImGuiSliderFlags_AlwaysClamp);
				if (auto tooltip = Util::HoverTooltipWrapper())
					ImGui::TextUnformatted("Fades NR off distant actors. Lower distances can improve performance. 0 m removes the distance limit.");
				Util::Widgets::SliderFloat("Actor Focus Scale", &settings.neuralCharacterFocusScale,
					FoveatedCommon::kCenterScaleMin, FoveatedCommon::kCenterScaleMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
				if (auto tooltip = Util::HoverTooltipWrapper())
					ImGui::TextUnformatted("Focus NR on actors near view centre. Smaller covers less; 1 covers the full view. Actors fade at the edge.");
				if (ImGui::TreeNodeEx("Actor coverage and edges", ImGuiTreeNodeFlags_SpanAvailWidth)) {
					int minimumFacePixels = static_cast<int>(settings.neuralCharacterMinimumFacePixelSize);
					if (Util::Widgets::SliderInt("Minimum Face Size", &minimumFacePixels,
							static_cast<int>(NeuralRendering::CharacterPolicy::kMinimumFacePixelSize),
							static_cast<int>(NeuralRendering::CharacterPolicy::kMaximumFacePixelSize), "%d px", ImGuiSliderFlags_AlwaysClamp))
						settings.neuralCharacterMinimumFacePixelSize = static_cast<uint>(minimumFacePixels);
					if (auto tooltip = Util::HoverTooltipWrapper())
						ImGui::TextUnformatted("Skips actors whose faces look smaller than this size on screen. Larger values can improve performance.");
					Util::Widgets::Checkbox(
						"Skip small distant actors",
						&settings.neuralCharacterAdaptiveRoiSelectionEnabled);
					if (auto tooltip = Util::HoverTooltipWrapper())
						ImGui::TextUnformatted("Skips distant actors with very small faces to save processing time.");
					Util::Widgets::SliderFloat(
						"Space around actors", &settings.neuralCharacterRoiMargin,
						NeuralRendering::CharacterPolicy::kMinimumRoiMargin,
						NeuralRendering::CharacterPolicy::kMaximumRoiMargin,
						"%.2f", ImGuiSliderFlags_AlwaysClamp);
					if (auto tooltip = Util::HoverTooltipWrapper())
						ImGui::TextUnformatted("Adds space around selected actors to help preserve nearby detail. Larger margins can cost more performance.");
					int holdFrames = static_cast<int>(
						settings.neuralCharacterRoiHoldFrames);
					if (Util::Widgets::SliderInt(
							"Selection hold", &holdFrames, 0,
							static_cast<int>(
								NeuralRendering::CharacterPolicy::kMaximumRoiHoldFrames),
							"%d frames", ImGuiSliderFlags_AlwaysClamp)) {
						settings.neuralCharacterRoiHoldFrames =
							static_cast<uint>(holdFrames);
					}
					if (auto tooltip = Util::HoverTooltipWrapper())
						ImGui::TextUnformatted("Keep small faces selected briefly to reduce motion flicker. Higher keeps them longer.");

					Util::Widgets::Checkbox(
						"Depth-aware Edge Feather",
						&settings.neuralCharacterDepthAwareFeatherEnabled);
					if (auto tooltip = Util::HoverTooltipWrapper())
						ImGui::TextUnformatted("Softens actor edges while keeping objects in front or behind them separate.");
					{
						auto guard = Util::DisableGuard(
							!settings.neuralCharacterDepthAwareFeatherEnabled);
						int featherRadius = static_cast<int>(
							settings.neuralCharacterFeatherRadius);
						if (Util::Widgets::SliderInt(
								"Edge Radius", &featherRadius, 0,
								static_cast<int>(
									NeuralRendering::CharacterPolicy::kMaximumFeatherRadius),
								"%d input px", ImGuiSliderFlags_AlwaysClamp)) {
							settings.neuralCharacterFeatherRadius =
								static_cast<uint>(featherRadius);
						}
						if (auto tooltip = Util::HoverTooltipWrapper())
							ImGui::TextUnformatted("Sets the width of softened actor edges. Larger values soften more; 0 keeps sharp edges.");
						Util::Widgets::SliderFloat(
							"Surface separation", &settings.neuralCharacterDepthThreshold,
							0.0f,
							NeuralRendering::CharacterPolicy::kMaximumFeatherDepthThreshold,
							"%.4f", ImGuiSliderFlags_AlwaysClamp);
						if (auto tooltip = Util::HoverTooltipWrapper())
							ImGui::TextUnformatted("Controls how strongly edge smoothing keeps nearby surfaces separate. Lower values keep them more distinct.");
					}

					ImGui::TreePop();
				}
			}

			if (page.Is("diagnostics") && showDiagnostics) {
				auto actorGuard = Util::DisableGuard(!settings.neuralCharacterRenderingEnabled || missingFov);
				if (showDiagnostics && ImGui::TreeNodeEx(
										   "Actor diagnostics and experiments",
										   ImGuiTreeNodeFlags_SpanAvailWidth)) {
					const auto cropSnapshot = NeuralRendering::CharacterRendering::Instance().GetSnapshot();
					for (std::size_t eye = 0; eye < (globals::game::isVR ? 2u : 1u); ++eye)
						ImGui::TextDisabled("%s: %s", eye ? "Right" : "Left", cropSnapshot.eyes[eye].cropDecision.c_str());
					Util::Widgets::Checkbox(
						"Deterministic Mask Composite",
						&settings.neuralCharacterVisualIsolationEnabled);
					if (auto tooltip = Util::HoverTooltipWrapper())
						ImGui::TextUnformatted("Keeps neural edits on selected actor material pixels using their strengths. Disable only to diagnose NR across the full region.");
					Util::Widgets::Checkbox(
						"Visibility Depth Test",
						&settings.neuralCharacterVisibilityDepthTestEnabled);
					if (auto tooltip = Util::HoverTooltipWrapper())
						ImGui::TextUnformatted("Prevents Actor NR from showing through later opaque objects. Disable only to diagnose missing actor edits; transparent overlays remain approximate.");

					static constexpr const char* debugViews[]{
						"Off", "Actor Mask", "Eligibility Rectangles", "DLSS 5 Output"
					};
					int debugView = static_cast<int>(
						NeuralRendering::ClampCharacterDebugView(
							settings.neuralCharacterDebugView));
					if (Util::Widgets::Combo(
							"Debug View", &debugView, debugViews,
							IM_ARRAYSIZE(debugViews))) {
						settings.neuralCharacterDebugView = static_cast<uint>(
							NeuralRendering::ClampCharacterDebugView(
								static_cast<uint32_t>(debugView)));
					}
					if (auto tooltip = Util::HoverTooltipWrapper())
						ImGui::TextUnformatted("Preview the mask under Runtime diagnostics without changing the HMD image. Measurements add work; leave Off for play and performance tests.");

					static constexpr const char* maskTestModes[]{
						"Authored", "Force Zero", "Force One", "Force Half", "Invert Authored",
						"Authored (Ignore Visibility Depth)"
					};
					int maskTestMode = static_cast<int>(
						NeuralRendering::ClampCharacterMaskTestMode(
							settings.neuralCharacterMaskTestMode));
					if (Util::Widgets::Combo(
							"Mask Contract Test", &maskTestMode, maskTestModes,
							IM_ARRAYSIZE(maskTestModes))) {
						settings.neuralCharacterMaskTestMode = static_cast<uint>(
							NeuralRendering::ClampCharacterMaskTestMode(
								static_cast<uint32_t>(maskTestMode)));
					}
					if (auto tooltip = Util::HoverTooltipWrapper())
						ImGui::TextUnformatted("Diagnostic actor mask: zero, full, half, inverted or no visibility rejection. Authored restores selected types/materials; use it for normal play.");
					if (maskTestMode != 0) {
						Util::Text::WrappedWarning("Calibration override active; normal actor selection is not being tested.");
					}
					ImGui::TreePop();
				}
			}

			if (page.Is("diagnostics") && showDiagnostics && ImGui::TreeNode("Runtime diagnostics")) {
				const auto neuralStatus = NeuralRendering::Renderer::Instance().GetSnapshot();
				ImGui::TextDisabled(
					"Status: %s | Identity: %s",
					neuralStatus.status.c_str(),
					neuralStatus.trust.c_str());
				Util::AddTooltip("Any compatible user-supplied NR 310.8 or newer runtime is accepted; SHA-256 is diagnostic only. User-supplied NR DLLs execute in-process. NVIDIA license terms and NGX compatibility checks apply.");
				ImGui::TextDisabled(
					"Successful eyes: %llu | Renderer failures: %llu",
					static_cast<unsigned long long>(neuralStatus.successes),
					static_cast<unsigned long long>(neuralStatus.failures));

				if (settings.neuralCharacterRenderingEnabled || settings.neuralCharacterSceneStrengthsEnabled) {
					const auto characterStatus =
						NeuralRendering::CharacterRendering::Instance().GetSnapshot();
					ImGui::TextDisabled(settings.neuralCharacterProviderBlending ?
											"Selection: NR provider strength mask with CSX output ownership." :
											"Selection: CSX output compositor and strength mask.");
					Util::AddTooltip("Feature 18 evaluates inside each active region; the exact mask controls compositing.");
					const auto categoryCaptureFrame =
						characterStatus.categoryCaptureReady ?
							std::to_string(characterStatus.categoryCaptureFrame) :
							std::string("n/a");
					ImGui::TextDisabled(
						"Character mask: %s | prepared %llu | failed %llu",
						characterStatus.status.c_str(),
						static_cast<unsigned long long>(
							characterStatus.preparationSuccesses),
						static_cast<unsigned long long>(
							characterStatus.preparationFailures));
					ImGui::TextDisabled(
						"Category capture: %s | frame %s | success %llu | failed %llu | empty-copy bypass %llu",
						characterStatus.categoryCaptureReady ?
							(characterStatus.categoryCaptureEmpty ? "empty" : "ready") :
							"unavailable",
						categoryCaptureFrame.c_str(),
						static_cast<unsigned long long>(
							characterStatus.categoryCaptureSuccesses),
						static_cast<unsigned long long>(
							characterStatus.categoryCaptureFailures),
						static_cast<unsigned long long>(
							characterStatus.categoryCaptureEmptyBypasses));
					for (uint32_t eye = 0; eye < (globals::game::isVR ? 2u : 1u); ++eye) {
						const auto& eyeStatus = characterStatus.eyes[eye];
						const auto* disposition =
							NeuralRendering::GetCharacterFeature18DispositionName(
								eyeStatus.feature18Disposition);
						ImGui::TextDisabled(
							"%s: %ux%u, face actors %u, selected actors %u, culled %u, mask %s%.2f%%, eligibility %.2f%%, request %s, outcome %s",
							globals::game::isVR ? (eye == 0 ? "Left" : "Right") : "Mono",
							eyeStatus.evaluationWidth,
							eyeStatus.evaluationHeight,
							eyeStatus.visibleFaces,
							eyeStatus.selectedCharacterRegions,
							eyeStatus.adaptivelyCulledCharacterRegions,
							eyeStatus.maskCoverageReady ? "" : "pending ",
							eyeStatus.maskCoveragePercent,
							eyeStatus.roiCoveragePercent,
							eyeStatus.evaluationRequired ? "evaluate" : "empty bypass",
							disposition);
						if (eyeStatus.maskCoverageReady) {
							ImGui::TextDisabled(
								"  coverage sample: frame %u, slot %u, %ux%u",
								eyeStatus.maskCoverageFrame,
								eyeStatus.maskCoverageFeatureSlot,
								eyeStatus.maskCoverageWidth,
								eyeStatus.maskCoverageHeight);
							ImGui::TextDisabled(
								"  authored F/S/H/A/W: %llu/%llu/%llu/%llu/%llu | selected: %llu/%llu/%llu/%llu/%llu | depth-rejected: %llu | distance-rejected: %llu",
								static_cast<unsigned long long>(eyeStatus.authoredCategoryPixels[0]),
								static_cast<unsigned long long>(eyeStatus.authoredCategoryPixels[1]),
								static_cast<unsigned long long>(eyeStatus.authoredCategoryPixels[2]),
								static_cast<unsigned long long>(eyeStatus.authoredCategoryPixels[3]),
								static_cast<unsigned long long>(eyeStatus.authoredCategoryPixels[4]),
								static_cast<unsigned long long>(eyeStatus.visibleCategoryPixels[0]),
								static_cast<unsigned long long>(eyeStatus.visibleCategoryPixels[1]),
								static_cast<unsigned long long>(eyeStatus.visibleCategoryPixels[2]),
								static_cast<unsigned long long>(eyeStatus.visibleCategoryPixels[3]),
								static_cast<unsigned long long>(eyeStatus.visibleCategoryPixels[4]),
								static_cast<unsigned long long>(eyeStatus.visibilityRejectedPixels),
								static_cast<unsigned long long>(eyeStatus.distanceRejectedPixels));
							if (eyeStatus.zeroCoverageBypassed) {
								ImGui::TextDisabled(
									"  Feature 18 bypassed: current prepared-content evidence proves the selection is empty.");
							}
						}
						ImGui::TextDisabled(
							"  compute enclosure: (%u,%u) %ux%u, %.2f%% of eye",
							eyeStatus.computeSubrect.baseX,
							eyeStatus.computeSubrect.baseY,
							eyeStatus.computeSubrect.width,
							eyeStatus.computeSubrect.height,
							eyeStatus.computeSubrectCoveragePercent);
						ImGui::TextDisabled(
							"  CPU crop: %s | decision: %s | current %s",
							eyeStatus.maskRoiStatus.c_str(),
							eyeStatus.cropDecision.c_str(),
							eyeStatus.maskRoiCurrentFrame ? "yes" : "no");
						if (eyeStatus.depthCoordinatesValid) {
							ImGui::TextDisabled(
								"  depth map: frozen base (%u,%u), crop %ux%u; current local 0,0 %ux%u; jitter %.3f,%.3f",
								eyeStatus.authoredEyeBaseX + eyeStatus.inputCropLeft,
								eyeStatus.inputCropTop,
								eyeStatus.inputCropWidth,
								eyeStatus.inputCropHeight,
								eyeStatus.currentDepthWidth,
								eyeStatus.currentDepthHeight,
								eyeStatus.capturedJitterX,
								eyeStatus.capturedJitterY);
						}
					}
					const auto debugView =
						NeuralRendering::ClampCharacterDebugView(
							settings.neuralCharacterDebugView);
					if (debugView != NeuralRendering::CharacterDebugView::Off) {
						MenuUI::SectionPanelScope sectionPanels;
						MenuUI::SectionHeading("Last Character Debug Preview",
							"Hard menu/loading contexts suppress Neural Rendering; safe late-menu continuity may update these images.");
						for (uint32_t eye = 0; eye < (globals::game::isVR ? 2u : 1u); ++eye) {
							ID3D11ShaderResourceView* preview = nullptr;
							Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>
								previewOwner;
							if (debugView == NeuralRendering::CharacterDebugView::Dlss5Output) {
								const bool finalLdr = GetNeuralRenderingInsertionPoint() ==
								                      NeuralRendering::InsertionPoint::FinalLdrPreUi;
								const bool stagedIsolatedCenter =
									!finalLdr &&
									UsesCharacterVisualIsolation(settings);
								const auto& output = finalLdr ?
								                         submitNeuralFloatColorOut[eye] :
								                         (stagedIsolatedCenter ?
																 foveatedCenterNeuralOut[eye] :
																 foveatedCenterColorOut[eye]);
								preview = output && output->srv ? output->srv.get() : nullptr;
							} else {
								previewOwner =
									NeuralRendering::CharacterRendering::Instance()
										.GetDebugMaskSrv(eye);
								preview = previewOwner.Get();
							}
							if (!preview) {
								ImGui::TextDisabled(
									"%s preview unavailable until the route completes.",
									globals::game::isVR ? (eye == 0 ? "Left" : "Right") : "Mono");
								continue;
							}

							winrt::com_ptr<ID3D11Resource> previewResource;
							winrt::com_ptr<ID3D11Texture2D> previewTexture;
							preview->GetResource(previewResource.put());
							if (!previewResource ||
								FAILED(previewResource->QueryInterface(
									__uuidof(ID3D11Texture2D), previewTexture.put_void()))) {
								continue;
							}
							D3D11_TEXTURE2D_DESC previewDesc{};
							previewTexture->GetDesc(&previewDesc);
							const float width = std::min(
								320.0f, static_cast<float>(previewDesc.Width));
							const float height = previewDesc.Width ?
							                         width * static_cast<float>(previewDesc.Height) /
							                             static_cast<float>(previewDesc.Width) :
							                         0.0f;
							const auto& eyeStatus = characterStatus.eyes[eye];
							const auto frameLabel = eyeStatus.frame ==
							                                std::numeric_limits<std::uint32_t>::max() ?
							                            std::string("n/a") :
							                            std::to_string(eyeStatus.frame);
							ImGui::TextDisabled(
								"%s eye | frame %s | slot %u (%s) | %ux%u",
								globals::game::isVR ? (eye == 0 ? "Left" : "Right") : "Mono",
								frameLabel.c_str(),
								eyeStatus.featureSlot,
								eyeStatus.featureSlot < 2 ? "main" : "submit",
								eyeStatus.evaluationWidth,
								eyeStatus.evaluationHeight);
							const ImVec2 origin = ImGui::GetCursorScreenPos();
							ImGui::Image(preview, { width, height });
							if (debugView ==
									NeuralRendering::CharacterDebugView::RoiRectangles &&
								eye < characterStatus.eyes.size()) {
								if (eyeStatus.evaluationWidth && eyeStatus.evaluationHeight) {
									const float scaleX = width /
									                     static_cast<float>(eyeStatus.evaluationWidth);
									const float scaleY = height /
									                     static_cast<float>(eyeStatus.evaluationHeight);
									for (const auto& rect : eyeStatus.regions) {
										ImGui::GetWindowDrawList()->AddRect(
											{ origin.x + rect.minX * scaleX,
												origin.y + rect.minY * scaleY },
											{ origin.x + rect.maxX * scaleX,
												origin.y + rect.maxY * scaleY },
											IM_COL32(255, 180, 32, 255), 0.0f, 0, 2.0f);
									}
								}
							}
						}
					}
				}
				ImGui::TreePop();
			}
		}
	}

	SanitizeFoveatedSettings(settings);
	if (!HandleNeuralRenderingSettingsTransition(previousSettings, "Neural Rendering UI")) {
		settings = previousSettings;
		ImGui::TextWrapped("Neural Rendering could not apply these settings. The previous settings have been restored.");
	}
}
