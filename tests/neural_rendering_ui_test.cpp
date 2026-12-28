#include "Features/FoveatedCommon.h"
#include "Features/Upscaling/NeuralRendering/CharacterSettings.h"
#include "Features/Upscaling/NeuralRendering/ColorPolicy.h"
#include "Features/Upscaling/NeuralRendering/CombatPausePolicy.h"
#include "Features/Upscaling/NeuralRendering/GuidedReconstructionPolicy.h"
#include "Features/Upscaling/NeuralRendering/MemoryConservationPolicy.h"
#include "Features/Upscaling/NeuralRendering/MemoryRecoveryPolicy.h"
#include "Features/Upscaling/NeuralRendering/ModelResolutionPolicy.h"
#include "Features/Upscaling/NeuralRendering/PrewarmPolicy.h"
#include "Features/Upscaling/NeuralRendering/Runtime.h"
#include "Features/Upscaling/NeuralRendering/StallRecoveryPolicy.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

constexpr int ImGuiHoveredFlags_AllowWhenDisabled = 1;
constexpr int ImGuiHoveredFlags_DelayNormal = 2;
constexpr float kPeripheryTAACenterBlendFeatherMin = 0.0f;
constexpr float kPeripheryTAACenterBlendFeatherMax = 0.25f;

namespace logger
{
	template <class... Args>
	void warn(Args&&...)
	{}
	template <class... Args>
	void debug(Args&&...)
	{}
}
namespace spdlog::level
{
	enum level_enum
	{
		trace,
		debug,
		info,
		warn,
		err,
		critical,
		off
	};
}
struct State
{
	spdlog::level::level_enum level = spdlog::level::info;
	spdlog::level::level_enum GetLogLevel() const { return level; }
	bool IsDeveloperMode();
};
namespace globals
{
	State* state = nullptr;
	namespace game
	{
		bool isVR = true;
	}
	struct MenuStub
	{
		unsigned dirtyChecks = 0;
		void RequestSettingsDirtyCheck() { ++dirtyChecks; }
	} menuInstance;
	MenuStub* menu = &menuInstance;
	namespace features
	{
		struct Upscaling
		{
			static constexpr unsigned kQualityModeMaxIndex = 6, kDLSSPresetF = 4;
			enum class UpscaleMethod
			{
				kNONE,
				kTAA,
				kFSR,
				kDLSS
			};
			unsigned draws = 0;
			unsigned historyResets = 0;
			bool loaded = true;
			struct Settings
			{
				bool neuralRenderingFovOnly = false, neuralRenderingEnabled = false, neuralCharacterRenderingEnabled = false;
				bool neuralRenderingRenderscaleFov = false;
				bool neuralCharacterSceneStrengthsEnabled = false;
				bool neuralCharacterProviderBlending = false;
				bool neuralCharacterPackedCrops = false;
				bool neuralCharacterFacesEnabled = true, neuralCharacterSkinEnabled = true, neuralCharacterHairEnabled = true;
				bool neuralCharacterArmorEnabled = false, neuralCharacterWeaponsEnabled = false;
				float neuralCharacterFaceStrength = 1.0f, neuralCharacterSkinStrength = 1.0f, neuralCharacterHairStrength = 0.65f;
				float neuralCharacterArmorStrength = 1.0f, neuralCharacterWeaponsStrength = 1.0f;
				bool neuralCharacterHumansEnabled = true, neuralCharacterOtherHumanoidsEnabled = true;
				bool neuralCharacterCreaturesEnabled = NeuralRendering::CharacterPolicy::kDefaultCreatures;
				bool neuralCharacterAnimalsEnabled = NeuralRendering::CharacterPolicy::kDefaultAnimals;
				bool neuralCharacterOtherActorsEnabled = NeuralRendering::CharacterPolicy::kDefaultOtherActors;
				unsigned neuralRenderingMode = 0;
				unsigned neuralRenderingModelResolutionPercent = 100;
				bool neuralRenderingGuidedReconstruction = true;
				unsigned neuralRenderingConfidenceRejectionPercent = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
				NeuralRendering::ReconstructionTuning neuralReconstructionTuning{};
#endif
				unsigned neuralRenderingPeripheralCompressionPercent = 100;
				unsigned neuralRenderingFaceDetailProtectionPercent = 0;
				bool neuralRenderingPauseInCombat = true;
				bool neuralRenderingPressureResolutionEnabled = true;
				bool neuralRenderingPrewarmEnabled = true;
				float neuralRenderingSingleSubrectScale = 1.0f;
				bool neuralRenderingAutoMask = true, neuralRenderingUICorrection = false;
				bool neuralRenderingParallelEyes = true;
				unsigned neuralRenderingCentralAreaPercent = 100, neuralRenderingCentralFeatherPixels = 64;
				unsigned neuralRenderingPreset = 1, neuralRenderingStyle = NeuralRendering::kDefaultStyle, neuralRenderingNetwork = 0;
				float neuralRenderingIntensity = 1.0f, neuralRenderingLocalTone = 1.0f;
				float neuralRenderingLocalStructure = 1.0f, neuralRenderingSkinStructure = 1.0f;
				unsigned neuralCharacterCropMode = 1;
				bool foveatedVendorDispatch = true, periphery_taa_enable = false;
				bool foveatedPeripheryMaskVisualization = false;
				float neuralRenderingBlendFeather = 0.05f;
				float periphery_taa_center_area = 0.3f, foveatedCenterArea = 0.3f;
				float foveatedCenterHorizontalScale = 1.0f;
				float foveatedLeftEyeMaskOffsetX = 0.0f, foveatedLeftEyeMaskOffsetY = 0.0f;
				float foveatedRightEyeMaskOffsetX = 0.0f, foveatedRightEyeMaskOffsetY = 0.0f;
			} settings;
			struct AdapterFixture
			{
				bool nvidia = true;
				bool IsNvidiaAdapterDetected() const { return nvidia; }
			} fidelityFX;
			bool IsNeuralRenderingHardwareSupported() const noexcept;
			bool IsNeuralRenderingEnabled() const noexcept;
			bool IsNeuralRenderingUpscalingProfileAllowed(UpscaleMethod, uint32_t, bool) const noexcept;

			bool neuralRenderingFeatureAvailable = true;
			UpscaleMethod method = UpscaleMethod::kDLSS;
			std::optional<UpscaleMethod> runtimeMethod;
			std::optional<UpscaleMethod> pendingMethod;
			UpscaleMethod lastDrawMethod = UpscaleMethod::kNONE;
			NeuralRendering::RenderingMode GetNeuralRenderingMode() const { return NeuralRendering::ConfiguredRenderingMode(settings.neuralRenderingMode); }
			NeuralRendering::InsertionPoint GetNeuralRenderingInsertionPoint() const { return NeuralRendering::ResolveInsertionPoint(GetNeuralRenderingMode(), 1); }
			bool IsNeuralRenderingFovConfigurationAvailable() const;
			bool IsNeuralRenderingFovConfigurationAvailable(UpscaleMethod a_upscaleMethod) const;
			bool renderScaleRequested = true, renderScaleLatched = true, renderScaleActive = true;
			bool GetVRRenderScaleModeRequested() const { return renderScaleRequested; }
			bool GetVRRenderScaleModePreference() const { return renderScaleRequested; }
			bool GetVRRenderScalePreferenceForSelection(UpscaleMethod) const { return renderScaleRequested; }
			bool IsVRRenderScaleModeLatched() const { return renderScaleLatched; }
			bool IsVRRenderScaleModeActive() const { return renderScaleActive; }
			bool IsNeuralRenderingRenderScaleRequired() const noexcept;
			const char* GetNeuralRenderingUpscalingProfileBlocker(NeuralRendering::RenderingMode, UpscaleMethod, uint32_t, bool) const noexcept;
			struct VRFpsStabilizerProfile
			{
				UpscaleMethod upscaleMethod = UpscaleMethod::kDLSS;
				unsigned qualityMode = 3;
				bool renderScaleMode = true;
				bool configured = true;
				bool hasUpscaleMethod = true, hasLegacyMethodSelection = false, hasQualityMode = true;
				bool hasRenderScaleMode = true, hasDLSSPreset = true;
				unsigned dlssPreset = 1;
				bool HasAnyUpscalingSetting() const { return configured; }
			};
			struct VRFpsStabilizerConfig
			{
				VRFpsStabilizerProfile interior, exterior;
				bool upscalingSwitchingEnabled = true;
			} stabilizerConfig;
			bool stabilizerSyncActive = false;
			bool IsVRFpsStabilizerSyncActive() const { return stabilizerSyncActive; }
			VRFpsStabilizerConfig GetVRFpsStabilizerSessionConfig() const { return stabilizerConfig; }
			bool IsNeuralRenderingUpscalingAvailable() const noexcept;
			bool IsNeuralRenderingUpscalingAvailable(NeuralRendering::RenderingMode) const noexcept;
			bool IsNeuralRenderingRequested() const noexcept;
			bool IsFoveatedVendorDispatchEnabled(UpscaleMethod) const;
			bool IsActiveUpscalingFoveatedProfileAvailable() const;
			bool IsActiveUpscalingFoveatedProfileAvailable(UpscaleMethod) const;
			void DrawSelectionControls();
			void DrawNeuralRenderingEnableControl();
			void DrawNeuralRenderingMasterControl(bool a_showDiagnostics);
			std::string GetNeuralRenderingUpscalingWaitMessage() const;
			NeuralRendering::CombatPauseSnapshot combatPauseSnapshot;
			auto GetNeuralCombatPauseSnapshot() const { return combatPauseSnapshot; }
			bool ToggleNeuralRendering(std::string* a_error = nullptr);
			void DrawNeuralRenderingCropControl(bool);
			bool acceptConfiguration = true;
			nlohmann::json GetNeuralRenderingConfiguration() const
			{
				return { { "neuralRenderingEnabled", settings.neuralRenderingEnabled }, { "neuralRenderingMode", settings.neuralRenderingMode } };
			}
			bool ApplyNeuralRenderingConfiguration(const nlohmann::json& config, std::string& error)
			{
				if (!acceptConfiguration) {
					error = "blocked";
					return false;
				}
				settings.neuralRenderingEnabled = config.at("neuralRenderingEnabled");
				return true;
			}
			static constexpr const char* kOpenCompositeRenderScaleBlockWarning = "OpenComposite unavailable";
			bool IsOpenCompositeUpscalingBlocked() const { return false; }
			bool IsRenderDocUpscalingBlocked() const { return false; }
			const char* GetRenderDocUpscalingBlockReason() const { return ""; }
			bool IsVRStartupNativeFallbackRestartRequired() const { return false; }
			bool IsVRStartupMainMenuRenderStateActive() const { return false; }
			void RequestHistoryReset() { ++historyResets; }
			void DrawNeuralRenderingFovWarning(bool) const {}
			static bool IsNeuralRenderingEnabled(const Settings&) noexcept;
			static bool ApplyNeuralRenderingFovConstraint(Settings&) noexcept;
			static bool ApplyNeuralRenderingPreset(Settings&, uint32_t) noexcept;
			UpscaleMethod GetUpscaleMethod() const { return method; }
			UpscaleMethod GetRuntimeUpscaleMethod() const { return runtimeMethod.value_or(method); }
			unsigned runtimeQualityMode = 3;
			unsigned GetRuntimeQualityMode() const { return runtimeQualityMode; }
			std::optional<unsigned> configuredQualityMode;
			unsigned GetEffectiveUpscalingQualityMode() const { return configuredQualityMode.value_or(runtimeQualityMode); }
			struct DesiredProfile
			{
				UpscaleMethod method;
				unsigned qualityMode;
				bool renderScaleModeEnabled, renderScaleModePreference;
			};
			DesiredProfile GetPendingVRRenderScaleDesiredProfile() const
			{
				return { pendingMethod.value_or(method), GetEffectiveUpscalingQualityMode(), renderScaleRequested, renderScaleRequested };
			}
			void DrawNeuralRenderingSettings(UpscaleMethod value, const std::function<void(bool)>& drawColourSettings = {})
			{
				++draws;
				lastDrawMethod = value;
				if (drawColourSettings)
					drawColourSettings(false);
			}
		} upscaling;
	}
}
using Upscaling = globals::features::Upscaling;
using uint = unsigned;
bool IsRenderScaleQualityMode(unsigned quality) { return quality > 0; }
struct StabilizerTarget
{
	Upscaling::UpscaleMethod method;
	unsigned qualityMode;
	bool renderScaleModePreference;
};
StabilizerTarget ResolveVRFpsStabilizerTransitionTarget(const Upscaling&, const Upscaling::VRFpsStabilizerProfile& profile)
{
	return { profile.upscaleMethod, profile.qualityMode, profile.renderScaleMode };
}
float ClampFoveatedCenterScale(float value) { return FoveatedCommon::ClampCenterScale(value); }
float ClampFoveatedCenterHorizontalScale(float value) { return FoveatedCommon::ClampCenterHorizontalScale(value); }
float ClampFoveatedMaskOffsetAdjustment(float value) { return value; }
constexpr int ImGuiSliderFlags_AlwaysClamp = 1;
namespace ImGui
{
	struct StateStorage
	{
		std::map<std::string, int> values;
		int GetInt(const std::string& key, int fallback = 0) const
		{
			const auto value = values.find(key);
			return value == values.end() ? fallback : value->second;
		}
		bool GetBool(const std::string& key, bool fallback = false) const { return GetInt(key, fallback) != 0; }
		void SetInt(const std::string& key, int value) { values[key] = value; }
		void SetBool(const std::string& key, bool value) { SetInt(key, value); }
	} stateStorage;
	int frameCount = 0, modelSliderPresentedValue = 0;
	bool itemActive = false, itemDeactivatedAfterEdit = false;
	StateStorage* GetStateStorage() { return &stateStorage; }
	std::string GetID(const char* name) { return name; }
	int GetFrameCount() { return frameCount; }
	bool IsItemActive() { return itemActive; }
	bool IsItemDeactivatedAfterEdit() { return itemDeactivatedAfterEdit; }

	std::vector<std::string> items;
	std::vector<bool> disabledItems;
	std::vector<unsigned> rows;
	std::vector<std::pair<std::string, std::string>> tooltips;
	std::vector<std::pair<std::string, bool>> checkboxValues;
	bool drawingTooltip = false;
	unsigned row = 0;
	bool nextOnSameLine = false;
	std::string clicked;
	int treeDepth = 0, comboDepth = 0;
	std::string colourPreview;
	std::string lastItem;
	std::vector<std::string> comboOwners;
	unsigned disableDepth = 0;
	bool openTrees = true;
	float sliderEditValue = 50.0f;
	int comboEditValue = 0;
	int lightingSliderFlags = 0;
	void Record(const char* label)
	{
		if (drawingTooltip) {
			tooltips.back().second += label;
			return;
		}
		lastItem = label;
		items.emplace_back(label);
		disabledItems.push_back(disableDepth != 0);
		if (!nextOnSameLine)
			++row;
		rows.push_back(row);
		nextOnSameLine = false;
	}
	bool Seen(std::string_view label)
	{
		return std::find(items.begin(), items.end(), label) != items.end();
	}
	bool Disabled(std::string_view label)
	{
		const auto item = std::find(items.begin(), items.end(), label);
		return item != items.end() && disabledItems[static_cast<std::size_t>(item - items.begin())];
	}
	void Clear(std::string_view click = {})
	{
		++frameCount;
		itemActive = itemDeactivatedAfterEdit = false;
		items.clear();
		disabledItems.clear();
		rows.clear();
		tooltips.clear();
		checkboxValues.clear();
		row = 0;
		nextOnSameLine = false;
		clicked = click;
		treeDepth = comboDepth = 0;
		colourPreview.clear();
		comboOwners.clear();
		lastItem.clear();
	}
	template <class... Args>
	void TextWrapped(const char* label, Args&&...)
	{
		Record(label);
	}
	void TextWrapped(const char* label, const char* value)
	{
		char text[1024]{};
		std::snprintf(text, sizeof(text), label, value);
		Record(text);
	}
	template <class... Args>
	void TextDisabled(const char* label, Args&&...)
	{
		Record(label);
	}
	void TextUnformatted(const char* label) { Record(label); }
	void SeparatorText(const char* label) { Record(label); }
	void Separator() {}
	void Spacing() {}
	void SetNextItemWidth(float) {}
	void SameLine() { nextOnSameLine = true; }
	struct ControlLayout
	{
		explicit ControlLayout(bool) {}
	};
	void PushID(int) {}
	void PushID(const char*) {}
	void PopID() {}
	bool Button(const char* label)
	{
		Record(label);
		return disableDepth == 0 && clicked == label;
	}
	bool Checkbox(const char* label, bool* value)
	{
		checkboxValues.emplace_back(label, *value);
		if (!Button(label))
			return false;
		*value = !*value;
		return true;
	}
	template <class... Args>
	bool Combo(const char* label, int* value, Args&&...)
	{
		if (!Button(label))
			return false;
		*value = comboEditValue;
		return true;
	}
	bool IsItemHovered(int = 0) { return false; }
	void SetTooltip(const char*) {}
	bool BeginCombo(const char* label, const char* preview)
	{
		Record(label);
		colourPreview = preview;
		if (disableDepth != 0)
			return false;
		++comboDepth;
		comboOwners.emplace_back(label);
		return true;
	}
	bool Selectable(const char* label, bool) { return Button(label); }
	void SetItemDefaultFocus() {}
	void EndCombo()
	{
		--comboDepth;
		lastItem = comboOwners.back();
		comboOwners.pop_back();
	}
	struct ComboBox
	{
		bool open;
		ComboBox(const char* label, const char* preview) : open(BeginCombo(label, preview)) {}
		~ComboBox()
		{
			if (open)
				EndCombo();
		}
		explicit operator bool() const { return open; }
	};

	bool SliderFloat(const char* label, float* value, float minimum, float maximum, const char* = "%.3f", int flags = 0)
	{
		if (std::string_view(label) == "Lighting preservation")
			lightingSliderFlags = flags;
		if (!Button(label))
			return false;
		*value = (flags & ImGuiSliderFlags_AlwaysClamp) ? std::clamp(sliderEditValue, minimum, maximum) : sliderEditValue;
		return true;
	}
	bool SliderInt(const char* label, int* value, int minimum, int maximum, const char*, int flags)
	{
		if (std::string_view(label) == "NR Model Resolution")
			modelSliderPresentedValue = *value;
		if (!Button(label))
			return false;
		*value = (flags & ImGuiSliderFlags_AlwaysClamp) ? std::clamp(int(sliderEditValue), minimum, maximum) : int(sliderEditValue);
		return true;
	}
	bool TreeNode(const char* label)
	{
		Record(label);
		if (openTrees)
			++treeDepth;
		return openTrees;
	}
	void TreePop() { --treeDepth; }
}
namespace Util
{
	struct HoverTooltipWrapper
	{
		HoverTooltipWrapper()
		{
			ImGui::tooltips.emplace_back(ImGui::lastItem, "");
			ImGui::drawingTooltip = true;
		}
		explicit operator bool() const { return true; }
		~HoverTooltipWrapper() { ImGui::drawingTooltip = false; }
	};
	namespace Text
	{
		void WrappedError(const char* label) { ImGui::Record(label); }
		template <class... Args>
		void WrappedWarning(const char* label, Args... args)
		{
			char text[1024]{};
			std::snprintf(text, sizeof(text), label, args...);
			ImGui::Record(text);
		}
	}
	void AddTooltip(const char* text, int = 0) { ImGui::tooltips.emplace_back(ImGui::lastItem, text); }
	bool interior = true;
	bool IsInterior() { return interior; }
	class DisableGuard
	{
		bool disabled_;

	public:
		explicit DisableGuard(bool disabled) : disabled_(disabled)
		{
			if (disabled_)
				++ImGui::disableDepth;
		}
		~DisableGuard()
		{
			if (disabled_)
				--ImGui::disableDepth;
		}
	};
}
// Rendering is covered by SettingsUI; this harness records choices and executes their policy.
namespace MenuUI
{
	struct SectionPanelScope
	{
		~SectionPanelScope() {}
		static void CloseCurrent() {}
	};
	struct Choice
	{
		const char* id;
		const char* title;
		const char* description;
		const char* tooltip;
		bool enabled = true;
	};
	int ChoiceCards(const char*, int, std::span<const Choice> choices, int* = nullptr)
	{
		int selected = -1;
		for (size_t index = 0; index < choices.size(); ++index) {
			const auto& choice = choices[index];
			auto guard = Util::DisableGuard(!choice.enabled);
			if (ImGui::Button(choice.title))
				selected = static_cast<int>(index);
			if (auto tooltip = Util::HoverTooltipWrapper())
				ImGui::TextUnformatted(choice.tooltip);
		}
		return selected;
	}
	void SectionHeading(const char* text, const char* = nullptr) { ImGui::TextUnformatted(text); }
	bool AvailabilityNotice(const char* text, const char* link = nullptr)
	{
		ImGui::TextUnformatted(text);
		return link && ImGui::Button(link);
	}
	void DetailText(const char* text) { ImGui::TextUnformatted(text); }
	bool DetailNote(const char* text, const char* link = nullptr)
	{
		ImGui::TextUnformatted(text);
		return link && ImGui::Button(link);
	}
	struct DetailGrid
	{
		explicit DetailGrid(const char*) {}
		void Next() {}
	};
	struct ToggleChoice
	{
		const char* label;
		bool* value;
		const char* tooltip;
	};
	float ToggleColumnWidth(std::span<const ToggleChoice>) { return 1; }
	void ToggleGrid(const char*, std::span<const ToggleChoice> choices, float)
	{
		bool first = true;
		for (const auto& choice : choices) {
			if (!first)
				ImGui::SameLine();
			first = false;
			ImGui::Checkbox(choice.label, choice.value);
			Util::AddTooltip(choice.tooltip);
		}
	}
}
#define IM_ARRAYSIZE(value) (sizeof(value) / sizeof((value)[0]))

namespace NeuralRendering
{
	bool runtimeInstalled = true;
	DriverSupport installedDriver{ kMinimumNvidiaDriverRelease };
	bool networkSelectionSupported = true;
	TuningLimits runtimeTuningLimits;
	Runtime& Runtime::Instance()
	{
		static Runtime instance;
		return instance;
	}
	struct Runtime::Backend
	{};
	Runtime::Runtime() = default;
	Runtime::~Runtime() = default;
	TuningLimits Runtime::GetTuningLimits(std::uint32_t selection) const { return GetTuningLimitsForNetwork(runtimeTuningLimits, ResolveNetworkPreset(selection, networkSelectionSupported)); }
	bool Runtime::SupportsNetworkSelection() const { return networkSelectionSupported; }
	bool Runtime::IsInstalled() noexcept { return runtimeInstalled; }
	const DriverSupport& Runtime::GetDriverSupport() noexcept { return installedDriver; }
	struct Renderer
	{
		struct Snapshot
		{
			RuntimeStatus runtimeStatus = RuntimeStatus::NotProbed;
			std::optional<bool> runtimeNeedsUpdatedDriver;
			bool quarantined = false, failureLatched = false, parallelEyesDisabled = false;
			bool outputCommitted = false;
			bool pressureResolutionEnabled = false;
			unsigned effectiveModelResolutionPercent = 100;
			std::string detail;
			StallRecoveryPolicy stallRecovery{};
			MemoryRecoveryPolicy memoryRecovery{};
			MemoryConservationPolicy memoryConservation{};
		} snapshot;
		bool resetSucceeded = true;
		unsigned resetCalls = 0, snapshotReads = 0;
		static Renderer& Instance()
		{
			static Renderer instance;
			return instance;
		}
		Snapshot GetSnapshot()
		{
			++snapshotReads;
			return snapshot;
		}
		bool Reset()
		{
			++resetCalls;
			if (!resetSucceeded || snapshot.quarantined)
				return false;
			snapshot = {};
			return true;
		}
	};
	struct CharacterRendering
	{
		unsigned resetCalls = 0;
		static CharacterRendering& Instance()
		{
			static CharacterRendering instance;
			return instance;
		}
		void Reset() { ++resetCalls; }
	};
}

namespace NeuralRendering::Color
{
	struct Registry
	{
		Configuration configuration{};
		bool accept = true;
		static Registry& Instance()
		{
			static Registry instance;
			return instance;
		}
		Configuration Snapshot() const { return configuration; }
		bool Configure(const Settings& settings, const Experiments& experiments, std::uint64_t revision)
		{
			if (!accept || revision != configuration.revision || !Valid(settings) || !Valid(experiments))
				return false;
			if (settings == configuration.settings && experiments == configuration.experiments)
				return true;
			configuration.settings = settings;
			configuration.experiments = experiments;
			++configuration.revision;
			return true;
		}
	};
}
using namespace NeuralRendering::Color;
unsigned statusReads = 0, assetReads = 0;
nlohmann::json StatusJson()
{
	++statusReads;
	return nlohmann::json::object();
}
nlohmann::json AssetsJson()
{
	++assetReads;
	return nlohmann::json::object();
}
struct Feature
{
	struct SettingsHeaderStatus
	{
		std::string_view label;
		bool needsAttention;
		std::string message;
		bool pendingChange = false;
	};
};
struct NeuralRenderingFeature
{
	Feature::SettingsHeaderStatus GetSettingsHeaderStatus() const;
	void DrawSettingsEnabledControl();
	std::string_view GetSettingsFooterText() const;
	void DrawSettings();
	void DrawColourSettings(bool a_diagnosticsOnly = false);
};
#include "neural_rendering_ui_under_test.h"

template <class Require>
void TestStartupAndRuntimeReset(const Require& require)
{
	auto& upscaling = globals::features::upscaling;
	auto& renderer = NeuralRendering::Renderer::Instance();
	auto& characters = NeuralRendering::CharacterRendering::Instance();
	const auto savedUpscaling = upscaling;
	const auto savedRenderer = renderer;
	const auto savedCharacters = characters;
	const auto savedState = globals::state;
	const bool savedVR = globals::game::isVR;
	const bool installed = NeuralRendering::runtimeInstalled;
	const auto driver = NeuralRendering::installedDriver;
	State state;
	globals::state = &state;
	NeuralRendering::runtimeInstalled = true;
	NeuralRendering::installedDriver = { NeuralRendering::kMinimumNvidiaDriverRelease };
	upscaling.fidelityFX.nvidia = true;
	upscaling.settings.neuralRenderingMode = static_cast<unsigned>(NeuralRendering::RenderingMode::FullResolution);
	upscaling.settings.neuralRenderingEnabled = true;
	const auto draw = [&](std::string_view click = {}) {
		ImGui::Clear(click);
		upscaling.DrawNeuralRenderingEnableControl();
		upscaling.DrawNeuralRenderingMasterControl(false);
		require(ImGui::disableDepth == 0, "Normal NR controls must restore disabled scopes");
	};
	for (const bool vr : { false, true }) {
		globals::game::isVR = vr;
		for (const auto level : { spdlog::level::info, spdlog::level::debug, spdlog::level::trace }) {
			state.level = level;
			renderer.snapshot = {};
			renderer.resetSucceeded = true;
			const auto resetCalls = renderer.resetCalls;
			const auto characterResets = characters.resetCalls;
			const auto historyResets = upscaling.historyResets;
			const auto header = NeuralRenderingFeature{}.GetSettingsHeaderStatus();
			require(header.label == "Not started" && header.needsAttention && header.pendingChange &&
						header.message == "Resume gameplay with game menus closed.",
				"Unprobed NR must show the gameplay step as an orange header notice without claiming a confirmed blocker");
			draw();
			require(ImGui::checkboxValues.front() == std::pair<std::string, bool>{ "Enabled", true } &&
						ImGui::tooltips.front().second.find("saved choice") != std::string::npos &&
						ImGui::tooltips.front().second.find("Load a save") != std::string::npos &&
						ImGui::tooltips.front().second.find("If it remains inactive") != std::string::npos,
				"Enabled must describe the saved preference rather than claim runtime activation");
			require(ImGui::Seen("Reset Neural Rendering Runtime") && !ImGui::Disabled("Reset Neural Rendering Runtime") &&
						renderer.resetCalls == resetCalls,
				"Normal UI must expose reset without resetting on redraw");
			draw("Reset Neural Rendering Runtime");
			require(renderer.resetCalls == resetCalls + 1 && characters.resetCalls == characterResets + 1 &&
						upscaling.historyResets == historyResets + 1 && upscaling.settings.neuralRenderingEnabled,
				"Normal reset must preserve Enabled and clear character/history state only after success");
			renderer.snapshot = { .failureLatched = true, .detail = "Retirement pending" };
			renderer.resetSucceeded = false;
			draw("Reset Neural Rendering Runtime");
			require(renderer.resetCalls == resetCalls + 2 && characters.resetCalls == characterResets + 1 &&
						upscaling.historyResets == historyResets + 1 && renderer.snapshot.failureLatched &&
						ImGui::Seen("Neural Rendering could not reset safely. Its resources have been retained."),
				"Failed normal reset must retain resources and visibly report failure");
			renderer.snapshot = { .quarantined = true, .failureLatched = true, .detail = "Unsafe GPU ownership" };
			draw("Reset Neural Rendering Runtime");
			require(!ImGui::Seen("Reset Neural Rendering Runtime") && renderer.resetCalls == resetCalls + 2 &&
						NeuralRenderingFeature{}.GetSettingsHeaderStatus().message.find("Restart the game") != std::string::npos,
				"Quarantine must block reset and retain restart instructions at every log level");
		}
	}
	renderer.snapshot = {};
	NeuralRendering::runtimeInstalled = false;
	draw("Reset Neural Rendering Runtime");
	require(!ImGui::Seen("Reset Neural Rendering Runtime"), "Missing runtime must not offer reset");
	NeuralRendering::runtimeInstalled = true;
	upscaling.fidelityFX.nvidia = false;
	draw("Reset Neural Rendering Runtime");
	require(ImGui::Disabled("Reset Neural Rendering Runtime"), "Unsupported hardware must not permit reset");
	upscaling = savedUpscaling;
	renderer = savedRenderer;
	characters = savedCharacters;
	globals::state = savedState;
	globals::game::isVR = savedVR;
	NeuralRendering::runtimeInstalled = installed;
	NeuralRendering::installedDriver = driver;
}

template <class Require>
void TestCentralAreaControls(const Require& require)
{
	auto& upscaling = globals::features::upscaling;
	const auto savedUpscaling = upscaling;
	const auto savedState = globals::state;
	const auto savedStorage = ImGui::stateStorage;
	const bool savedVR = globals::game::isVR;
	upscaling = Upscaling{};
	State state;
	globals::state = &state;
	for (const bool isVR : { false, true }) {
		globals::game::isVR = isVR;
		for (const auto level : { spdlog::level::info, spdlog::level::warn, spdlog::level::err,
				 spdlog::level::critical, spdlog::level::off, spdlog::level::debug, spdlog::level::trace }) {
			state.level = level;
			for (unsigned mode = 0; mode < 3; ++mode) {
				upscaling.settings = {};
				upscaling.settings.neuralRenderingMode = mode;
				upscaling.settings.neuralRenderingEnabled = true;
				upscaling.settings.neuralRenderingCentralAreaPercent = 55;
				upscaling.settings.neuralRenderingCentralFeatherPixels = 32;
				upscaling.settings.neuralCharacterPackedCrops = true;
				ImGui::Clear();
				upscaling.DrawSelectionControls();
				require(!ImGui::Seen("Enable FOV"), "Shared FOV is configured only in VR");
				require(ImGui::Seen("Multi-Crop") == state.IsDeveloperMode(), "Multi-Crop still requires Debug or Trace");
				for (const auto* label : { "Limit NR to central area", "NR central area", "NR central feather" })
					require(std::count(ImGui::items.begin(), ImGui::items.end(), label) == 1,
						"Central-area controls appear once at every log level on flat and VR runtimes");
				require(upscaling.settings.neuralCharacterPackedCrops && upscaling.settings.neuralRenderingCentralAreaPercent == 55 &&
							upscaling.settings.neuralRenderingCentralFeatherPixels == 32,
					"Passively viewing coverage controls preserves saved preferences");
				const auto resolution = std::find(ImGui::items.begin(), ImGui::items.end(), "Face detail protection");
				const auto control = std::find(ImGui::items.begin(), ImGui::items.end(), "Limit NR to central area");
				const auto area = std::find(ImGui::items.begin(), ImGui::items.end(), "NR central area");
				const auto feather = std::find(ImGui::items.begin(), ImGui::items.end(), "NR central feather");
				const auto runtime = std::find(ImGui::items.begin(), ImGui::items.end(), "Lower NR resolution under memory pressure");
				require(resolution < control && control < area && area < feather && feather < runtime,
					"Central coverage follows resolution controls and precedes runtime options");
				const auto fovEnabled = upscaling.settings.foveatedVendorDispatch;
				for (const auto expected : { 100u, 55u }) {
					ImGui::Clear("Limit NR to central area");
					upscaling.DrawSelectionControls();
					require(upscaling.settings.neuralRenderingCentralAreaPercent == expected &&
								upscaling.settings.neuralRenderingCentralFeatherPixels == 32 &&
								upscaling.settings.foveatedVendorDispatch == fovEnabled &&
								ImGui::Disabled("NR central area") == (expected == 100) && ImGui::Disabled("NR central feather") == (expected == 100),
						"Coverage toggles restore the saved size and preserve feather and shared FOV");
				}
				upscaling.settings.neuralRenderingEnabled = false;
				ImGui::Clear("Limit NR to central area");
				upscaling.DrawSelectionControls();
				require(ImGui::Disabled("Limit NR to central area") && ImGui::Disabled("NR central area") &&
							ImGui::Disabled("NR central feather") && upscaling.settings.neuralRenderingCentralAreaPercent == 55,
					"Coverage controls retain their values while the NR master is off");
			}
		}
	}
	globals::state = nullptr;
	ImGui::Clear();
	upscaling.DrawSelectionControls();
	require(ImGui::Seen("Limit NR to central area") && ImGui::Seen("NR central area") && ImGui::Seen("NR central feather"),
		"Coverage controls do not require developer state");
	upscaling = savedUpscaling;
	globals::state = savedState;
	ImGui::stateStorage = savedStorage;
	globals::game::isVR = savedVR;
}

int main()
{
	const auto require = [](bool condition, const char* message) {
		if (!condition) {
			std::fprintf(stderr, "NeuralRenderingUI: %s\n", message);
			throw std::runtime_error(message);
		}
	};
	TestStartupAndRuntimeReset(require);
	TestCentralAreaControls(require);
#ifdef NR_UI_RECOVERY_ONLY
	static_assert(!NeuralRendering::kDevelopmentDiagnostics);
	std::puts("Production NR startup, runtime-reset and coverage UI checks passed");
#else
	const auto statusContains = [](std::string_view text) {
		return NeuralRenderingFeature{}.GetSettingsHeaderStatus().message.find(text) != std::string::npos;
	};
	{
		auto& upscaling = globals::features::upscaling;
		auto& renderer = NeuralRendering::Renderer::Instance();
		const auto savedSettings = upscaling.settings;
		NeuralRenderingFeature feature;
		const auto expectHeader = [&](std::string_view label, bool attention = false) {
			const auto status = feature.GetSettingsHeaderStatus();
			require(status.label == label && status.needsAttention == attention, "NR header misrepresented observed runtime readiness");
		};
		const auto expectWithoutSnapshot = [&](std::string_view label, bool attention = false) {
			const auto reads = renderer.snapshotReads;
			expectHeader(label, attention);
			require(renderer.snapshotReads == reads, "Inactive NR header unnecessarily acquired renderer state");
		};
		for (const bool vr : { false, true }) {
			globals::game::isVR = vr;
			upscaling.settings.neuralRenderingMode = static_cast<unsigned>(NeuralRendering::RenderingMode::FullResolution);
			upscaling.settings.neuralRenderingEnabled = false;
			expectHeader("Off", true);
			upscaling.settings.neuralRenderingEnabled = true;
			expectHeader("Not started", true);
			renderer.snapshot.runtimeStatus = NeuralRendering::RuntimeStatus::Ready;
			expectHeader("DLL checked");
			renderer.snapshot.runtimeStatus = NeuralRendering::RuntimeStatus::Initialized;
			expectHeader("Initialized");
			renderer.snapshot.outputCommitted = true;
			expectHeader("Evaluated");
			renderer.snapshot.pressureResolutionEnabled = true;
			renderer.snapshot.effectiveModelResolutionPercent = 60;
			expectHeader("Memory limited", true);
			require(feature.GetSettingsHeaderStatus().message.find("60%") != std::string::npos,
				"Memory-limited header concealed the effective NR resolution");
			renderer.snapshot.effectiveModelResolutionPercent = 100;
			expectHeader("Evaluated");
			renderer.snapshot.memoryRecovery.phase = NeuralRendering::MemoryRecoveryPhase::Probation;
			expectHeader("Evaluated");
			for (const auto phase : { NeuralRendering::MemoryRecoveryPhase::Retiring, NeuralRendering::MemoryRecoveryPhase::Waiting,
					 NeuralRendering::MemoryRecoveryPhase::Rebuilding }) {
				renderer.snapshot.memoryRecovery.phase = phase;
				expectHeader("Recovering", true);
			}
			renderer.snapshot.memoryRecovery = {};
			upscaling.settings.neuralRenderingMode = static_cast<unsigned>(NeuralRendering::RenderingMode::ReducedResolution);
			upscaling.method = Upscaling::UpscaleMethod::kTAA;
			expectHeader("Waiting", true);
			upscaling.method = Upscaling::UpscaleMethod::kDLSS;
			upscaling.settings.neuralRenderingMode = static_cast<unsigned>(NeuralRendering::RenderingMode::FullResolution);
			renderer.snapshot.quarantined = true;
			expectHeader("Paused", true);
			upscaling.settings.neuralRenderingEnabled = false;
			expectHeader("Paused", true);
			upscaling.settings.neuralRenderingEnabled = true;
			renderer.snapshot.quarantined = false;
			renderer.snapshot.outputCommitted = false;
			expectHeader("Initialized");
			renderer.snapshot = {};
			expectHeader("Not started", true);
			for (auto failure : { NeuralRendering::RuntimeStatus::InitializationFailed, NeuralRendering::RuntimeStatus::FeatureCreateFailed,
					 NeuralRendering::RuntimeStatus::FeatureEvaluateFailed }) {
				renderer.snapshot.runtimeStatus = failure;
				expectHeader("Unavailable", true);
				renderer.snapshot.failureLatched = true;
				expectHeader("Paused", true);
				renderer.snapshot.failureLatched = false;
			}
			renderer.snapshot.runtimeStatus = NeuralRendering::RuntimeStatus::VersionRejected;
			expectHeader("Unsupported DLL", true);
			renderer.snapshot.failureLatched = true;
			renderer.snapshot.runtimeStatus = NeuralRendering::RuntimeStatus::InitializationFailed;
			renderer.snapshot.runtimeNeedsUpdatedDriver = true;
			expectHeader("Update driver", true);
			renderer.snapshot.runtimeNeedsUpdatedDriver.reset();
			expectHeader("Paused", true);
			renderer.snapshot = {};
			NeuralRendering::installedDriver = { 61656u };
			expectWithoutSnapshot("Update driver", true);
			NeuralRendering::installedDriver = { NeuralRendering::kMinimumNvidiaDriverRelease };
			NeuralRendering::runtimeInstalled = false;
			expectWithoutSnapshot("Missing DLL", true);
			NeuralRendering::runtimeInstalled = true;
			upscaling.fidelityFX.nvidia = false;
			expectWithoutSnapshot("Unavailable", true);
			upscaling.fidelityFX.nvidia = true;
			renderer.snapshot.runtimeStatus = NeuralRendering::RuntimeStatus::NotProbed;
		}
		upscaling.settings = savedSettings;
		globals::game::isVR = true;
	}
	{
		Upscaling::Settings settings;
		for (const auto [selection, divisions] : { std::pair{ 0, 1u }, std::pair{ 1, 2u }, std::pair{ 2, 4u } }) {
			ImGui::Clear("Preparation footprint");
			ImGui::comboEditValue = selection;
			DrawNeuralReconstructionExperiments(settings);
			require(settings.neuralReconstructionTuning.footprintSubdivisions == divisions && ImGui::treeDepth == 0,
				"Footprint control selected the wrong variant or left its tree open");
		}
		ImGui::Clear("Shadow transfer protection");
		ImGui::sliderEditValue = 0;
		ImGui::itemDeactivatedAfterEdit = true;
		DrawNeuralReconstructionExperiments(settings);
		require(settings.neuralReconstructionTuning.shadowTransferPercent == 0, "Shadow transfer slider did not apply on release");
		ImGui::Clear("Per-channel output clamping");
		DrawNeuralReconstructionExperiments(settings);
		ImGui::Clear("Anchor motion at depth sample");
		DrawNeuralReconstructionExperiments(settings);
		require(!settings.neuralReconstructionTuning.perChannelClamping && !settings.neuralReconstructionTuning.depthSampleMotion,
			"Reconstruction comparison checkboxes did not apply");
		ImGui::Clear("Restore production reconstruction");
		DrawNeuralReconstructionExperiments(settings);
		require(settings.neuralReconstructionTuning == NeuralRendering::ReconstructionTuning{}, "Production reconstruction did not restore");
		ImGui::Clear();
	}
	{
		Upscaling::Settings settings;
		require(settings.neuralRenderingPressureResolutionEnabled, "Automatic pressure resolution defaults on");
		require(settings.neuralRenderingGuidedReconstruction, "Guided reconstruction must default on");
		ImGui::Clear("Improve low-resolution NR");
		DrawNeuralRuntimeSettings(settings, true);
		require(!settings.neuralRenderingGuidedReconstruction && settings.neuralRenderingModelResolutionPercent == 100,
			"Guided toggle changed independent model scale");
		ImGui::Clear("Improve low-resolution NR");
		DrawNeuralRuntimeSettings(settings, true);
		require(settings.neuralRenderingGuidedReconstruction, "Guided reconstruction could not be re-enabled");
		require(settings.neuralRenderingPauseInCombat, "Combat pausing must default on");
		ImGui::Clear("Pause NR during combat");
		DrawNeuralRuntimeSettings(settings, true);
		require(!settings.neuralRenderingPauseInCombat && settings.neuralRenderingModelResolutionPercent == 100, "Combat control must retain NR resolution");
		require(settings.neuralRenderingPeripheralCompressionPercent == 100, "Peripheral compression must default to 100 percent");
		require(settings.neuralRenderingFaceDetailProtectionPercent == 0, "Face detail protection must default off");
		require(settings.neuralRenderingConfidenceRejectionPercent == 0, "Confidence rejection must default off");
		settings.neuralRenderingMode = static_cast<unsigned>(NeuralRendering::RenderingMode::ReducedResolution);
		for (bool released : { false, true }) {
			ImGui::Clear("Face detail protection");
			ImGui::sliderEditValue = 75;
			ImGui::itemDeactivatedAfterEdit = released;
			DrawNeuralModelResolutionSettings(settings);
			require(settings.neuralRenderingFaceDetailProtectionPercent == (released ? 75u : 0u), "Face protection must apply on release");
			require(settings.neuralRenderingPeripheralCompressionPercent == 100 && settings.neuralRenderingModelResolutionPercent == 100,
				"Face protection must retain compression and NR resolution");
		}
		for (unsigned unavailable = 0; unavailable < 3; ++unavailable) {
			settings.neuralRenderingMode = static_cast<unsigned>(unavailable == 0 ? NeuralRendering::RenderingMode::FullResolution : NeuralRendering::RenderingMode::ReducedResolution);
			settings.neuralRenderingPeripheralCompressionPercent = unavailable == 1 ? 0u : 100u;
			settings.neuralCharacterRenderingEnabled = unavailable == 2;
			ImGui::Clear("Face detail protection");
			ImGui::sliderEditValue = 100;
			ImGui::itemDeactivatedAfterEdit = true;
			DrawNeuralModelResolutionSettings(settings);
			require(settings.neuralRenderingFaceDetailProtectionPercent == 75, "Unavailable face protection must retain its saved value");
		}
		settings.neuralCharacterRenderingEnabled = false;

		for (int percent : { 20, 100, 0 }) {
			ImGui::Clear("Peripheral compression");
			ImGui::sliderEditValue = static_cast<float>(percent);
			ImGui::itemDeactivatedAfterEdit = true;
			DrawNeuralModelResolutionSettings(settings);
			require(settings.neuralRenderingPeripheralCompressionPercent == unsigned(percent) && settings.neuralRenderingGuidedReconstruction && settings.neuralRenderingModelResolutionPercent == 100,
				"Compression slider changed guided or NR scale settings");
		}

		ImGui::Clear("Lower NR resolution under memory pressure");
		DrawNeuralRuntimeSettings(settings, true);
		require(!settings.neuralRenderingPressureResolutionEnabled && settings.neuralRenderingModelResolutionPercent == 100,
			"Opting out of pressure reduction must retain the requested resolution");
		ImGui::Clear("Lower NR resolution under memory pressure");
		DrawNeuralRuntimeSettings(settings, true);
		require(settings.neuralRenderingPressureResolutionEnabled && settings.neuralRenderingModelResolutionPercent == 100, "Pressure toggle changed requested model resolution");
		ImGui::Clear("NR Model Resolution");
		ImGui::sliderEditValue = 75;
		ImGui::itemActive = true;
		DrawNeuralModelResolutionSettings(settings);
		require(settings.neuralRenderingModelResolutionPercent == 100, "Dragging must not resize model resources before release");
		ImGui::Clear("NR Model Resolution");
		ImGui::sliderEditValue = 67;
		ImGui::itemActive = true;
		DrawNeuralModelResolutionSettings(settings);
		require(ImGui::modelSliderPresentedValue == 75 && settings.neuralRenderingModelResolutionPercent == 100,
			"Consecutive drag frames must retain pending scale independently of live settings");
		ImGui::Clear();
		ImGui::itemDeactivatedAfterEdit = true;
		DrawNeuralModelResolutionSettings(settings);
		require(settings.neuralRenderingModelResolutionPercent == 67, "Releasing the slider must commit the pending model scale");
		ImGui::Clear("NR Model Resolution");
		ImGui::sliderEditValue = 33;
		ImGui::itemActive = true;
		DrawNeuralModelResolutionSettings(settings);
		ImGui::Clear();
		ImGui::Clear();
		settings.neuralRenderingModelResolutionPercent = 90;
		DrawNeuralModelResolutionSettings(settings);
		require(ImGui::modelSliderPresentedValue == 90 && settings.neuralRenderingModelResolutionPercent == 90,
			"A hidden slider must discard stale pending input before showing updated settings");
		for (const auto [requested, expected] : { std::pair{ -1.0f, 30u }, std::pair{ 101.0f, 100u } }) {
			ImGui::Clear("NR Model Resolution");
			ImGui::sliderEditValue = requested;
			ImGui::itemDeactivatedAfterEdit = true;
			DrawNeuralModelResolutionSettings(settings);
			require(settings.neuralRenderingModelResolutionPercent == expected, "Typed scale must remain inside safe model limits");
		}
	}
	{
		Upscaling::Settings settings;
		require(settings.neuralRenderingCentralAreaPercent == 100 && settings.neuralRenderingCentralFeatherPixels == 64,
			"Central coverage and feather defaults changed");
		for (const auto& [label, minimum, maximum, member] : {
				 std::tuple{ "NR central area", 25, 100, &Upscaling::Settings::neuralRenderingCentralAreaPercent },
				 std::tuple{ "NR central feather", 0, 256, &Upscaling::Settings::neuralRenderingCentralFeatherPixels } }) {
			for (int requested : { -1, (minimum + maximum) / 2, maximum + 1 }) {
				settings.neuralRenderingCentralAreaPercent = 75;
				ImGui::Clear(label);
				ImGui::sliderEditValue = float(requested);
				ImGui::itemDeactivatedAfterEdit = true;
				DrawNeuralCentralAreaSettings(settings);
				require(settings.*member == unsigned(std::clamp(requested, minimum, maximum)), "Central slider accepted an unsafe typed value");
			}
		}
	}
	for (const bool vr : { false, true }) {
		globals::game::isVR = vr;
		Upscaling::Settings settings{};
		ImGui::Clear();
		DrawNeuralModelResolutionSettings(settings);
		require(!ImGui::Seen("Multi-Crop") && !settings.neuralCharacterPackedCrops,
			"Multi-Crop must default off and stay out of ordinary resolution controls on both runtimes");
		require(!ImGui::Seen("Parallel Eyes") && !ImGui::Seen("Prewarm NR while loading"),
			"Ordinary resolution controls must not expose execution debug controls");
		ImGui::Clear("Multi-Crop");
		DrawNeuralExecutionSettings(settings);
		require(ImGui::Seen("Multi-Crop") && settings.neuralCharacterPackedCrops && settings.neuralRenderingParallelEyes,
			"Debug Multi-Crop must remain independently testable from default-on parallel scheduling");
		ImGui::Clear();
		DrawNeuralExecutionSettings(settings);
		require(ImGui::Seen("Parallel Eyes") == vr && settings.neuralRenderingParallelEyes,
			"Parallel Eyes is VR-only and defaults on");
		require(ImGui::Seen("Prewarm NR while loading") == vr && settings.neuralRenderingPrewarmEnabled,
			"The saved prewarm preference defaults on and the control is VR-only");
	}
	{
		globals::game::isVR = true;
		Upscaling::Settings supported{};
		supported.neuralRenderingMode = 2;
		supported.neuralRenderingModelResolutionPercent = 90;
		require(!NeuralRendering::PrewarmConfigurationBlocker(supported, true),
			"The default model resolution, compression and pressure settings support prewarm");
		for (const auto percent : { 30u, 90u, 100u })
			for (const auto compression : { 0u, 20u, 100u })
				for (const bool pressure : { false, true }) {
					auto settings = supported;
					settings.neuralRenderingModelResolutionPercent = percent;
					settings.neuralRenderingPeripheralCompressionPercent = compression;
					settings.neuralRenderingPressureResolutionEnabled = pressure;
					require(!NeuralRendering::PrewarmConfigurationBlocker(settings, true),
						"Valid model policies must reach authoritative geometry projection");
				}
		require(NeuralRendering::PrewarmConfigurationBlocker(supported, false), "Flat NR must not prewarm");
		const auto verifyBlocked = [&](const Upscaling::Settings& unsupported) {
			require(NeuralRendering::PrewarmConfigurationBlocker(unsupported, true), "Unsupported configurations must defer prewarm");
			auto settings = unsupported;
			ImGui::Clear("Prewarm NR while loading");
			DrawNeuralExecutionSettings(settings);
			require(ImGui::Disabled("Prewarm NR while loading") &&
						std::find(ImGui::checkboxValues.begin(), ImGui::checkboxValues.end(), std::pair<std::string, bool>{ "Prewarm NR while loading", false }) != ImGui::checkboxValues.end(),
				"Unsupported prewarm must display off and ignore clicks");
			require(settings.neuralRenderingPrewarmEnabled, "Unsupported modes retain the saved prewarm preference");
		};
		for (const auto [member, value] : {
				 std::pair{ &Upscaling::Settings::neuralRenderingMode, 0u },
				 std::pair{ &Upscaling::Settings::neuralRenderingMode, 1u },
				 std::pair{ &Upscaling::Settings::neuralRenderingModelResolutionPercent, 29u },
				 std::pair{ &Upscaling::Settings::neuralRenderingModelResolutionPercent, 101u },
				 std::pair{ &Upscaling::Settings::neuralRenderingPeripheralCompressionPercent, 101u },
				 std::pair{ &Upscaling::Settings::neuralRenderingCentralAreaPercent, 75u } }) {
			auto settings = supported;
			settings.*member = value;
			verifyBlocked(settings);
		}
		for (const auto member : { &Upscaling::Settings::neuralRenderingRenderscaleFov, &Upscaling::Settings::neuralCharacterRenderingEnabled,
				 &Upscaling::Settings::neuralCharacterSceneStrengthsEnabled, &Upscaling::Settings::neuralRenderingAutoMask,
				 &Upscaling::Settings::neuralRenderingUICorrection }) {
			auto settings = supported;
			settings.*member = !(settings.*member);
			verifyBlocked(settings);
		}
		auto cropped = supported;
		cropped.neuralRenderingSingleSubrectScale = 0.75f;
		verifyBlocked(cropped);
		ImGui::Clear();
		DrawNeuralExecutionSettings(supported);
		require(!ImGui::Disabled("Prewarm NR while loading") &&
					std::find(ImGui::checkboxValues.begin(), ImGui::checkboxValues.end(), std::pair<std::string, bool>{ "Prewarm NR while loading", true }) != ImGui::checkboxValues.end(),
			"Supported prewarm must display enabled by default");
		ImGui::Clear("Prewarm NR while loading");
		DrawNeuralExecutionSettings(supported);
		require(!supported.neuralRenderingPrewarmEnabled, "Supported prewarm must allow an explicit opt-out");
	}
	{
		State visibilityState;
		globals::state = &visibilityState;
		for (const bool vr : { false, true }) {
			globals::game::isVR = vr;
			for (const bool enabled : { false, true }) {
				auto& upscaling = globals::features::upscaling;
				upscaling.settings = {};
				upscaling.settings.neuralRenderingEnabled = true;
				upscaling.settings.neuralRenderingMode = 2;
				upscaling.settings.foveatedVendorDispatch = false;
				upscaling.settings.neuralRenderingPressureResolutionEnabled = false;
				upscaling.settings.neuralRenderingParallelEyes = enabled;
				upscaling.settings.neuralRenderingPrewarmEnabled = enabled;
				upscaling.settings.neuralRenderingGuidedReconstruction = enabled;
				upscaling.settings.neuralRenderingConfidenceRejectionPercent = 37;
				for (const auto level : { spdlog::level::debug, spdlog::level::info, spdlog::level::warn, spdlog::level::err,
						 spdlog::level::critical, spdlog::level::off, spdlog::level::trace, spdlog::level::debug }) {
					visibilityState.level = level;
					ImGui::Clear();
					upscaling.DrawSelectionControls();
					const bool debugControls = level == spdlog::level::debug || level == spdlog::level::trace;
					const bool visible = vr && debugControls;
					require(ImGui::Seen("Parallel Eyes") == visible && ImGui::Seen("Prewarm NR while loading") == visible,
						"Execution settings are visible only in VR Debug controls");
					require(upscaling.settings.neuralRenderingParallelEyes == enabled && upscaling.settings.neuralRenderingPrewarmEnabled == enabled,
						"Returning to Info or changing runtime must preserve both saved execution preferences");
					require(ImGui::Seen("Improve low-resolution NR") == debugControls && !ImGui::Seen("NR reconstruction filter"),
						"Only the guided reconstruction toggle belongs in Debug/Trace");
					require(upscaling.settings.neuralRenderingGuidedReconstruction == enabled,
						"Info and logging-off redraws must preserve the guided reconstruction preference");
					require(ImGui::Seen("NR confidence rejection") == debugControls &&
								upscaling.settings.neuralRenderingConfidenceRejectionPercent == 37,
						"Confidence rejection must be visible only in Debug/Trace without resetting its saved value");
					if (debugControls)
						require(ImGui::Disabled("NR confidence rejection") == !enabled,
							"Confidence rejection availability must follow guided reconstruction");
					const auto position = [](const char* label) { return std::find(ImGui::items.begin(), ImGui::items.end(), label); };
					require(position("Face detail protection") == position("Peripheral compression") + 1 &&
								position("Face detail protection") < position("Lower NR resolution under memory pressure") &&
								position("Lower NR resolution under memory pressure") < position("Pause NR during combat"),
						"Resolution and compression must precede the ordered bottom toggles");
					if (debugControls)
						require(position("Lower NR resolution under memory pressure") < position("Improve low-resolution NR") &&
									position("Improve low-resolution NR") < position("Pause NR during combat"),
							"Debug controls must retain pressure, guided and combat ordering");
				}
			}
		}
		globals::state = nullptr;
		Upscaling::Settings hiddenSettings;
		hiddenSettings.neuralRenderingConfidenceRejectionPercent = 37;
		ImGui::Clear();
		DrawNeuralModelResolutionSettings(hiddenSettings);
		require(!ImGui::Seen("NR confidence rejection") && hiddenSettings.neuralRenderingConfidenceRejectionPercent == 37,
			"Missing UI state must hide confidence rejection without changing its saved value");
	}
	globals::game::isVR = true;
	ImGui::Clear();
	DrawNeuralRenderingActorCategories(globals::features::upscaling.settings);
	const auto rowFor = [&](const char* label) {
		const auto item = std::find(ImGui::items.begin(), ImGui::items.end(), label);
		require(item != ImGui::items.end(), "Every actor and material selection must remain available");
		return ImGui::rows[static_cast<std::size_t>(item - ImGui::items.begin())];
	};

	for (const auto* label : { "Humans", "Other humanoids", "Beasts / creatures", "Animals", "Other / unknown" })
		require(rowFor(label) == rowFor("Humans"), "Actor toggles must share one row");
	for (const auto* label : { "Faces", "Skin", "Hair", "Armour / clothing", "Weapons" })
		require(rowFor(label) == rowFor("Faces"), "Material toggles must share one row");
	DrawNeuralRenderingMaterialStrengths(globals::features::upscaling.settings);
	for (const auto* label : { "Humans", "Other humanoids", "Beasts / creatures", "Animals", "Other / unknown",
			 "Faces", "Skin", "Hair", "Armour / clothing", "Weapons", "Face Strength", "Skin Strength", "Hair Strength",
			 "Armour / Clothing Strength", "Weapon Strength" }) {
		const auto tip = std::find_if(ImGui::tooltips.begin(), ImGui::tooltips.end(), [label](const auto& entry) { return entry.first == label; });
		require(tip != ImGui::tooltips.end() && !tip->second.empty(), "Each toggle and strength slider must have its own tooltip");
	}
	for (unsigned mode = 0; mode < 3; ++mode) {
		auto& settings = globals::features::upscaling.settings;
		settings = {};
		settings.neuralRenderingMode = mode;
		ImGui::Clear("Scene + categories");
		DrawNeuralRenderingCategoryControls(settings, false);
		require(settings.neuralCharacterSceneStrengthsEnabled && !settings.neuralCharacterRenderingEnabled &&
					!ImGui::Disabled("Humans") && !ImGui::Disabled("Face Strength"),
			"All pipelines must allow ordinary scene category strengths without Actors only");
		require(ImGui::Seen("Entire scene"), "Scene and actor coverage use one mutually exclusive selection");
		ImGui::Clear("Actors only");
		DrawNeuralRenderingCategoryControls(settings, false);
		require(settings.neuralCharacterRenderingEnabled && settings.neuralCharacterSceneStrengthsEnabled,
			"Actor-only selection must retain the ordinary scene preference");
	}
	for (const auto* selection : { "Scene + categories", "Actors only" }) {
		auto& settings = globals::features::upscaling.settings;
		settings = {};
		ImGui::Clear(selection);
		DrawNeuralRenderingCategoryControls(settings, true);
		require(!settings.neuralCharacterRenderingEnabled && !settings.neuralCharacterSceneStrengthsEnabled,
			"Missing FOV cannot newly enable category coverage");
		settings.neuralCharacterRenderingEnabled = true;
		settings.neuralCharacterSceneStrengthsEnabled = true;
		ImGui::Clear("Entire scene");
		DrawNeuralRenderingCategoryControls(settings, true);
		require(!settings.neuralCharacterRenderingEnabled && !settings.neuralCharacterSceneStrengthsEnabled,
			"Missing FOV must still allow disabling existing category coverage");
	}
	globals::features::upscaling.settings = {};
	for (unsigned mode = 0; mode < 3; ++mode) {
		{
			auto& upscaling = globals::features::upscaling;
			upscaling.settings = {};
			upscaling.settings.neuralRenderingMode = mode;
			upscaling.settings.neuralRenderingEnabled = true;
			upscaling.settings.neuralCharacterHumansEnabled = false;
			upscaling.settings.neuralCharacterArmorEnabled = true;
			ImGui::Clear();
			upscaling.DrawSelectionControls();
			for (const char* label : { "NR network", "After upscaling", "Before DLSS", "Preset",
					 "Preset", "Intensity", "Local Tone", "Local Structure", "Skin Structure", "Style" })
				require(ImGui::Seen(label), "The full interface exposes modes, shared image settings and actor selection");
			require(ImGui::Seen("NR Model Resolution") && ImGui::Seen("Limit NR to central area") &&
						ImGui::Seen("NR central area") && ImGui::Seen("NR central feather"),
				"Ordinary NR resolution and coverage controls remain available without developer state");
			require(!ImGui::Seen("FOV edge feather"), "The old route-specific NR feather must not duplicate the central feather");
			require(!ImGui::Seen("Clip to headset mask") && !ImGui::Seen("Enable FOV") && !ImGui::Seen("Foveated"),
				"Only placement choices remain; coverage belongs to VR FOV");
			for (const char* label : { "Entire scene", "Humans", "Armour / clothing", "Face Strength", "Weapon Strength" })
				require(ImGui::Seen(label), "Category and compositor tuning must remain accessible");
			const auto image = std::find(ImGui::items.begin(), ImGui::items.end(), "Preset");
			const auto actors = std::find(ImGui::items.begin(), ImGui::items.end(), "Entire scene");
			require(image < actors, "Shared image settings must precede actor-only selection");
			for (const char* label : { "Preset", "Intensity", "Local Tone", "Local Structure", "Skin Structure", "Style", "Entire scene" })
				require(std::any_of(ImGui::tooltips.begin(), ImGui::tooltips.end(),
							[label](const auto& tip) { return tip.first == label && !tip.second.empty(); }),
					"Each image control and actor toggle must have its own tooltip");
			require(!upscaling.settings.neuralCharacterHumansEnabled && upscaling.settings.neuralCharacterArmorEnabled,
				"Viewing settings must preserve actor and material selections");
			ImGui::comboEditValue = 3;
			ImGui::Clear("Preset");
			upscaling.DrawSelectionControls();
			require(upscaling.settings.neuralRenderingPreset == 3 && upscaling.settings.neuralRenderingIntensity == 0.8f,
				"Shared presets must apply");
			ImGui::sliderEditValue = 0.375f;
			ImGui::Clear("Intensity");
			upscaling.DrawSelectionControls();
			require(upscaling.settings.neuralRenderingPreset == 0 && upscaling.settings.neuralRenderingIntensity == 0.375f,
				"Shared slider edits must select Custom");
		}
	}
	for (bool supported : { false, true }) {
		NeuralRendering::networkSelectionSupported = supported;
		for (unsigned network = 0; network <= 1; ++network) {
			auto& upscaling = globals::features::upscaling;
			upscaling.settings = {};
			upscaling.settings.neuralRenderingEnabled = true;
			upscaling.settings.neuralRenderingPreset = 3;
			ImGui::comboEditValue = static_cast<int>(network);
			ImGui::Clear("NR network");
			upscaling.DrawSelectionControls();
			require(ImGui::Disabled("NR network") == !supported &&
						upscaling.settings.neuralRenderingNetwork == (supported ? network : 0u),
				"Only supported DLLs may change the network through the UI");
			require(upscaling.settings.neuralRenderingPreset == 3, "Network selection must not change the appearance preset");
			require(std::find(ImGui::items.begin(), ImGui::items.end(), "NR network") <
						std::find(ImGui::items.begin(), ImGui::items.end(), "After upscaling"),
				"Network selection must precede the NR rendering-mode choices");
			NeuralRendering::runtimeTuningLimits = NeuralRendering::GetTuningLimitsForVersion(310, supported ? 9 : 8);
			upscaling.settings.neuralRenderingLocalStructure = 3.0f;
			ImGui::Clear();
			DrawNeuralRenderingSharedImageSettings(upscaling.settings);
			require(upscaling.settings.neuralRenderingLocalStructure == (supported && network != NeuralRendering::kNetworkLegacy ? 1.0f : 2.0f),
				"Legacy must recover the 310.8 structure range while default and newer retain the DLL range");
		}
	}
	NeuralRendering::networkSelectionSupported = true;
	NeuralRendering::runtimeTuningLimits = {};
	for (bool vr : { false, true }) {
		globals::game::isVR = vr;
		for (unsigned minor : { 8u, 9u, 10u }) {
			NeuralRendering::runtimeTuningLimits = NeuralRendering::GetTuningLimitsForVersion(310, minor);
			const auto limits = NeuralRendering::runtimeTuningLimits;
			for (const auto& [label, member, maximum] : {
					 std::tuple{ "Intensity", &Upscaling::Settings::neuralRenderingIntensity, limits.intensity },
					 std::tuple{ "Local Tone", &Upscaling::Settings::neuralRenderingLocalTone, limits.localToneStrength },
					 std::tuple{ "Local Structure", &Upscaling::Settings::neuralRenderingLocalStructure, limits.localStructureStrength },
					 std::tuple{ "Skin Structure", &Upscaling::Settings::neuralRenderingSkinStructure, limits.skinStructureStrength } }) {
				auto& settings = globals::features::upscaling.settings;
				settings = {};
				settings.*member = 3.0f;
				ImGui::Clear();
				DrawNeuralRenderingSharedImageSettings(settings);
				require(settings.*member == maximum, "Saved out-of-range values must be normalized for the installed DLL");
				for (float input : { -1.0f, 0.0f, 0.5f, 1.0f, 1.5f, 2.0f, 3.0f }) {
					ImGui::sliderEditValue = input;
					ImGui::Clear(label);
					DrawNeuralRenderingSharedImageSettings(settings);
					require(settings.*member == std::clamp(input, 0.0f, maximum), "Manual slider input must obey the DLL-specific range");
				}
			}
			for (unsigned preset = 1; preset <= 4; ++preset) {
				Upscaling::Settings settings;
				require(Upscaling::ApplyNeuralRenderingPreset(settings, preset), "Known image preset must apply");
				require(settings.neuralRenderingPreset == preset && settings.neuralRenderingIntensity <= limits.intensity &&
							settings.neuralRenderingLocalTone <= limits.localToneStrength &&
							settings.neuralRenderingLocalStructure <= limits.localStructureStrength &&
							settings.neuralRenderingSkinStructure <= limits.skinStructureStrength,
					"Presets must respect each DLL's ranges while keeping their identity");
				if (preset == 2)
					require(settings.neuralRenderingLocalStructure == (minor == 9 ? 1.0f : 1.6f) &&
								settings.neuralRenderingSkinStructure == (minor == 9 ? 1.0f : 1.15f),
						"310.8 structure presets must retain their original values");
			}
			for (float invalid : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity() }) {
				auto& settings = globals::features::upscaling.settings;
				settings.neuralRenderingIntensity = settings.neuralRenderingLocalTone =
					settings.neuralRenderingLocalStructure = settings.neuralRenderingSkinStructure = invalid;
				ImGui::Clear();
				DrawNeuralRenderingSharedImageSettings(settings);
				require(settings.neuralRenderingIntensity == 0.8f && settings.neuralRenderingLocalTone == 0.75f &&
							settings.neuralRenderingLocalStructure == 0.9f && settings.neuralRenderingSkinStructure == 0.9f,
					"Non-finite tuning must restore valid defaults within both DLL families' ranges");
			}
		}
	}
	NeuralRendering::runtimeTuningLimits = {};
	globals::game::isVR = true;
	globals::features::upscaling.settings = {};
	ImGui::comboEditValue = 0;
	ImGui::sliderEditValue = 0.375f;
	for (const auto& [label, selection, strength] : {
			 std::tuple{ "Face Strength", &Upscaling::Settings::neuralCharacterFacesEnabled, &Upscaling::Settings::neuralCharacterFaceStrength },
			 std::tuple{ "Skin Strength", &Upscaling::Settings::neuralCharacterSkinEnabled, &Upscaling::Settings::neuralCharacterSkinStrength },
			 std::tuple{ "Hair Strength", &Upscaling::Settings::neuralCharacterHairEnabled, &Upscaling::Settings::neuralCharacterHairStrength },
			 std::tuple{ "Armour / Clothing Strength", &Upscaling::Settings::neuralCharacterArmorEnabled, &Upscaling::Settings::neuralCharacterArmorStrength },
			 std::tuple{ "Weapon Strength", &Upscaling::Settings::neuralCharacterWeaponsEnabled, &Upscaling::Settings::neuralCharacterWeaponsStrength } }) {
		auto& settings = globals::features::upscaling.settings;
		settings.*strength = 1.0f;
		settings.*selection = false;
		ImGui::Clear(label);
		DrawNeuralRenderingMaterialStrengths(settings);
		require(ImGui::Disabled(label) && settings.*strength == 1.0f,
			"Deselected equipment must retain its strength without allowing edits");
		settings.*selection = true;
		ImGui::Clear(label);
		DrawNeuralRenderingMaterialStrengths(settings);
		require(!ImGui::Disabled(label) && settings.*strength == 0.375f,
			"Selected equipment must expose an independent editable strength");
		require(ImGui::disableDepth == 0, "Material strength disable scopes must be balanced");
		for (const auto value : { -1.0f, 2.0f }) {
			ImGui::sliderEditValue = value;
			ImGui::Clear(label);
			DrawNeuralRenderingMaterialStrengths(settings);
			require(settings.*strength == std::clamp(value, 0.0f, 1.0f),
				"Typed category strengths must remain inside the slider limits");
		}
		ImGui::sliderEditValue = 0.375f;
	}
	globals::features::upscaling.settings = {};
	globals::features::upscaling.settings.neuralRenderingEnabled = true;
	ImGui::sliderEditValue = 50.0f;
	State state;
	globals::state = &state;
	NeuralRenderingFeature feature;
	auto& registry = Registry::Instance();
	registry.configuration.settings.mode = Mode::PreserveSource;
	registry.configuration.settings.detailStrength = 1.25f;
	registry.configuration.settings.lightingPreservation = 0.37f;
	const auto draw = [&](std::string_view click = {}) {
		ImGui::Clear(click);
		feature.DrawSettings();
		feature.DrawColourSettings(true);
		require(ImGui::treeDepth == 0 && ImGui::comboDepth == 0, "UI tree and combo scopes must be balanced");
		require(ImGui::disableDepth == 0, "UI disable scopes must be balanced");
	};
	for (auto level : { spdlog::level::info, spdlog::level::warn, spdlog::level::err,
			 spdlog::level::critical, spdlog::level::off }) {
		state.level = level;
		draw();
		require(ImGui::Seen("Enable colour processing") && ImGui::Seen("Preserve source") &&
					ImGui::Seen("Detail contribution"),
			"Production colour controls remain available");
		require(!ImGui::Seen("Colour experiments and diagnostics") && statusReads == 0 && assetReads == 0,
			"Info and quieter levels cannot expose or generate diagnostics");
		require(ImGui::Seen("Original") && ImGui::Seen("Preserve source") && !ImGui::Seen("Managed (experimental)"),
			"Normal mode choices must exclude experimental Managed");
	}
	for (auto level : { spdlog::level::debug, spdlog::level::trace }) {
		state.level = level;
		draw();
		for (const auto* control : { "Apply neural edit (A/B; inference stays running)", "Capture engine HDR exposure",
				 "Capture HMD frame provenance", "Source-domain candidate", "Transport bypass (skip neural evaluation)",
				 "Bounded asynchronous colour samples", "Colour diagnostics", "Check installed colour shaders" })
			require(ImGui::Seen(control), "Debug and Trace expose the complete assessment controls");
		require(ImGui::Seen("Managed (experimental)"), "Developer mode must explicitly label the Managed choice experimental");
	}
	require(statusReads == 2 && assetReads == 0, "Asset checks run only on explicit request");
	draw("Check installed colour shaders");
	require(assetReads == 1, "Explicit shader check must run");
	state.level = spdlog::level::info;
	registry.configuration.experiments.transportBypass = true;
	registry.configuration.experiments.applyModelEdit = false;
	const auto before = registry.Snapshot();
	draw();
	require(registry.configuration.experiments == before.experiments && registry.configuration.revision == before.revision,
		"Hiding controls must not silently cancel active experiments");
	require(!ImGui::Seen("Restore normal colour processing") && !ImGui::Seen("Colour experiments and diagnostics"),
		"Assessment controls stay together in Debug");
	state.level = spdlog::level::debug;
	registry.accept = false;
	draw("Reset assessment overrides");
	require(registry.configuration.experiments == before.experiments, "Rejected reset must retain active settings");
	require(ImGui::Seen("Settings changed concurrently; retry after the next UI refresh."), "Rejected reset must be visible");
	registry.accept = true;
	draw("Reset assessment overrides");
	require(registry.configuration.experiments == Experiments{} && registry.configuration.settings == before.settings,
		"Recovery clears only experiments, preserving colour mode and tuning");
	registry.configuration.experiments.captureFrameEvidence = true;
	registry.configuration.experiments.diagnostics = true;
	state.level = spdlog::level::info;
	draw();
	require(!ImGui::Seen("Restore normal colour processing"), "Capture-only diagnostics do not claim an image override");
	require(!ImGui::Seen("Stop diagnostic captures"), "Capture controls stay in Debug");
	state.level = spdlog::level::debug;
	draw();
	require(ImGui::Seen("Stop diagnostic captures"), "Debug can stop active captures");
	const auto beforeStop = registry.Snapshot();
	draw("Stop diagnostic captures");
	require(!registry.configuration.experiments.captureFrameEvidence && !registry.configuration.experiments.diagnostics &&
				registry.configuration.settings == beforeStop.settings &&
				registry.configuration.experiments.applyModelEdit == beforeStop.experiments.applyModelEdit,
		"Stopping diagnostics preserves image settings and model edits");
	state.level = spdlog::level::info;
	registry.configuration.experiments.profiles[0].domain = Domain::Linear;
	registry.configuration.experiments.profiles[0].transform = Transform::LinearToSRGB;
	draw();
	require(!ImGui::Seen("Restore normal colour processing"), "Calibration recovery stays in Debug");
	registry.configuration.settings.enabled = false;
	draw();
	require(!ImGui::Seen("Restore normal colour processing"), "Disabled processing cannot claim active profile overrides");
	globals::state = nullptr;
	draw();
	require(!ImGui::Seen("Colour experiments and diagnostics"), "Missing state fails closed for diagnostics");
	require(!ImGui::Seen("Managed (experimental)"), "Missing state must not offer experimental colour selection");
	require(globals::features::upscaling.draws > 0, "Feature must retain the main NR controls");

	auto& upscaling = globals::features::upscaling;
	for (const unsigned crop : { 0u, 1u, 2u }) {
		upscaling.settings.neuralCharacterCropMode = crop;
		ImGui::Clear();
		upscaling.DrawNeuralRenderingCropControl(false);
		require(ImGui::Seen("Cropped") && ImGui::Seen("Uncropped"),
			"Main crop choices must be directly visible");
		require(!ImGui::Seen("Calibrated (session)") && upscaling.settings.neuralCharacterCropMode == crop,
			"Info must not offer the Debug-only calibration choice");
		ImGui::Clear("Cropped");
		upscaling.DrawNeuralRenderingCropControl(false);
		require(upscaling.settings.neuralCharacterCropMode == 1, "Info must allow leaving calibration");
	}
	ImGui::Clear("Calibrated (session)");
	upscaling.DrawNeuralRenderingCropControl(true);
	require(upscaling.settings.neuralCharacterCropMode == 0, "Debug must retain calibration selection");
	auto& renderer = NeuralRendering::Renderer::Instance();
	auto& characterRenderer = NeuralRendering::CharacterRendering::Instance();
	const auto drawMaster = [&](std::string_view click = {}, bool diagnostics = false) {
		const auto reads = renderer.snapshotReads;
		ImGui::Clear(click);
		upscaling.DrawNeuralRenderingEnableControl();
		const auto enableReads = renderer.snapshotReads;
		upscaling.DrawNeuralRenderingMasterControl(diagnostics);
		require(enableReads >= reads + 1 && renderer.snapshotReads == enableReads + 1,
			"The enable widget and warning panel must each read current renderer state");
		require(ImGui::disableDepth == 0 && ImGui::treeDepth == 0 && ImGui::comboDepth == 0,
			"Master control must restore every UI scope");
	};
	NeuralRendering::runtimeInstalled = false;
	require(std::string_view(NeuralRendering::Runtime::kMissingRuntimeNotice) ==
				"Missing DLL: Shaders/Upscaling/Streamline/nvngx_dlssnr.dll",
		"Missing-provider notice must identify the exact game and mod-relative paths");
	upscaling.settings.neuralRenderingEnabled = false;
	drawMaster("Enabled");
	require(ImGui::Disabled("Enabled") && !upscaling.settings.neuralRenderingEnabled &&
				statusContains("nvngx_dlssnr.dll") && statusContains("Install the bundled NR component"),
		"Missing runtime must disable NR and name the DLL and installation path");
	upscaling.settings.neuralRenderingEnabled = true;
	upscaling.settings.periphery_taa_enable = true;
	require(!Upscaling::ApplyNeuralRenderingFovConstraint(upscaling.settings) && upscaling.settings.periphery_taa_enable,
		"Missing provider must preserve a saved FOV + TAA preference");
	require(!upscaling.IsNeuralRenderingRequested() && !upscaling.IsNeuralRenderingRenderScaleRequired(),
		"Saved enabled NR cannot render or require render scale without its DLL");
	draw("Enable colour processing");
	require(ImGui::Disabled("Enable colour processing"), "Missing runtime must grey out colour settings");
	NeuralRendering::runtimeInstalled = true;
	upscaling.settings.periphery_taa_enable = false;
	upscaling.settings.neuralRenderingEnabled = false;
	drawMaster();
	require(!ImGui::Disabled("Enabled") && !statusContains("nvngx_dlssnr.dll") &&
				!statusContains("Install the bundled NR component"),
		"Installed runtime must unlock the feature controls without installation notices");
	const auto requirePreferences = [&](const Upscaling::Settings& expected) {
		require(upscaling.settings.neuralRenderingFovOnly == expected.neuralRenderingFovOnly &&
					upscaling.settings.neuralRenderingRenderscaleFov == expected.neuralRenderingRenderscaleFov &&
					upscaling.settings.neuralCharacterRenderingEnabled == expected.neuralCharacterRenderingEnabled &&
					upscaling.settings.neuralCharacterFacesEnabled == expected.neuralCharacterFacesEnabled &&
					upscaling.settings.neuralCharacterSkinEnabled == expected.neuralCharacterSkinEnabled &&
					upscaling.settings.neuralCharacterHairEnabled == expected.neuralCharacterHairEnabled &&
					upscaling.settings.neuralCharacterHumansEnabled == expected.neuralCharacterHumansEnabled &&
					upscaling.settings.neuralCharacterOtherHumanoidsEnabled == expected.neuralCharacterOtherHumanoidsEnabled &&
					upscaling.settings.neuralCharacterCreaturesEnabled == expected.neuralCharacterCreaturesEnabled &&
					upscaling.settings.neuralCharacterAnimalsEnabled == expected.neuralCharacterAnimalsEnabled &&
					upscaling.settings.neuralCharacterOtherActorsEnabled == expected.neuralCharacterOtherActorsEnabled &&
					upscaling.settings.neuralCharacterArmorEnabled == expected.neuralCharacterArmorEnabled &&
					upscaling.settings.neuralCharacterWeaponsEnabled == expected.neuralCharacterWeaponsEnabled,
			"Master and runtime recovery controls must retain all character and FOV preferences");
	};
	upscaling.settings = {};
	upscaling.settings.neuralCharacterRenderingEnabled = true;
	upscaling.settings.neuralCharacterFacesEnabled = false;
	upscaling.settings.neuralCharacterHairEnabled = false;
	upscaling.settings.neuralCharacterArmorEnabled = true;
	upscaling.settings.neuralCharacterWeaponsEnabled = true;
	upscaling.settings.neuralRenderingFovOnly = true;
	const auto rememberedPreferences = upscaling.settings;
	for (const bool enabled : { true, false, true, false }) {
		drawMaster("Enabled");
		require(upscaling.settings.neuralRenderingEnabled == enabled && !ImGui::Disabled("Enabled"),
			"Healthy master must remain editable through repeated off/on cycles");
		requirePreferences(rememberedPreferences);
		drawMaster();
		require(upscaling.settings.neuralRenderingEnabled == enabled,
			"Passive redraw must preserve the master selection");
		requirePreferences(rememberedPreferences);
		require(statusContains("turned off") == !enabled,
			"Disabled master must explain the retained child settings");
	}
	for (const auto& [label, member] : {
			 std::pair{ "Humans", &Upscaling::Settings::neuralCharacterHumansEnabled },
			 std::pair{ "Other humanoids", &Upscaling::Settings::neuralCharacterOtherHumanoidsEnabled },
			 std::pair{ "Beasts / creatures", &Upscaling::Settings::neuralCharacterCreaturesEnabled },
			 std::pair{ "Animals", &Upscaling::Settings::neuralCharacterAnimalsEnabled },
			 std::pair{ "Other / unknown", &Upscaling::Settings::neuralCharacterOtherActorsEnabled },
			 std::pair{ "Faces", &Upscaling::Settings::neuralCharacterFacesEnabled },
			 std::pair{ "Skin", &Upscaling::Settings::neuralCharacterSkinEnabled },
			 std::pair{ "Hair", &Upscaling::Settings::neuralCharacterHairEnabled },
			 std::pair{ "Armour / clothing", &Upscaling::Settings::neuralCharacterArmorEnabled },
			 std::pair{ "Weapons", &Upscaling::Settings::neuralCharacterWeaponsEnabled } }) {
		for (const bool masterEnabled : { false, true }) {
			upscaling.settings.neuralRenderingEnabled = masterEnabled;
			const bool previous = upscaling.settings.*member;
			ImGui::Clear(label);
			upscaling.DrawSelectionControls();
			require(ImGui::Disabled(label) == !masterEnabled && upscaling.settings.*member == (masterEnabled ? !previous : previous) &&
						upscaling.settings.neuralRenderingEnabled == masterEnabled,
				"Actor category controls follow the master and retain their saved choices while off");
			const auto editedPreferences = upscaling.settings;
			drawMaster("Enabled");
			requirePreferences(editedPreferences);
			drawMaster("Enabled");
			requirePreferences(editedPreferences);
			drawMaster();
			require(upscaling.settings.neuralRenderingEnabled == masterEnabled,
				"Editing character categories must not leave a stale master value on redraw");
			requirePreferences(editedPreferences);
			require(ImGui::disableDepth == 0 && ImGui::comboDepth == 0,
				"Category edits and subsequent master cycles must restore UI scopes");
		}
	}
	const auto savedSettings = upscaling.settings;
	const auto savedColour = registry.configuration;
	const auto savedState = globals::state;
	const auto savedLevel = state.level;
	for (const bool isVR : { false, true }) {
		globals::game::isVR = isVR;
		globals::state = &state;
		state.level = spdlog::level::debug;
		for (unsigned blocker = 0; blocker < 3; ++blocker) {
			upscaling.settings = savedSettings;
			upscaling.settings.neuralRenderingMode = 0;
			upscaling.settings.neuralRenderingEnabled = blocker != 0;
			upscaling.settings.neuralRenderingCentralAreaPercent = 55;
			upscaling.settings.neuralCharacterRenderingEnabled = true;
			NeuralRendering::runtimeInstalled = blocker != 1;
			upscaling.neuralRenderingFeatureAvailable = blocker != 2;
			const auto previous = upscaling.settings;
			ImGui::Clear("Intensity");
			upscaling.DrawSelectionControls();
			for (const char* label : { "After upscaling", "Before DLSS", "Preset", "Intensity", "Style",
					 "NR Model Resolution", "Multi-Crop", "Lower NR resolution under memory pressure", "Limit NR to central area",
					 "NR central area", "NR central feather", "Entire scene", "Humans", "Faces" })
				require(ImGui::Seen(label) && ImGui::Disabled(label),
					"Off, missing DLL and unavailable NR must grey out every child control, including mask sliders");
			require(upscaling.settings.neuralRenderingIntensity == previous.neuralRenderingIntensity &&
						upscaling.settings.neuralRenderingCentralAreaPercent == previous.neuralRenderingCentralAreaPercent &&
						upscaling.settings.neuralRenderingPressureResolutionEnabled == previous.neuralRenderingPressureResolutionEnabled,
				"Blocked NR input must retain saved appearance, mask and memory preferences");
			if (blocker == 0)
				require(!ImGui::Disabled("Enabled"), "NR's master remains usable while child controls are off");
			if (isVR)
				require(ImGui::Seen("Prewarm NR while loading") && ImGui::Disabled("Prewarm NR while loading"),
					"The VR prewarm control follows the same inactive NR guard");
			if (blocker == 1)
				require(statusContains("nvngx_dlssnr.dll"), "Missing DLL still shows its installation warning");
			ImGui::Clear("Enable colour processing");
			feature.DrawColourSettings();
			for (const char* label : { "Enable colour processing", "Original", "Preserve source", "Lighting preservation", "Detail contribution" })
				require(ImGui::Seen(label) && ImGui::Disabled(label), "Colour child controls follow NR availability");
			require(registry.configuration.settings == savedColour.settings && registry.configuration.experiments == savedColour.experiments,
				"Inactive colour controls must not modify saved choices");
			require(ImGui::disableDepth == 0 && ImGui::comboDepth == 0, "Inactive panels must balance their UI scopes");
		}
	}
	globals::game::isVR = true;
	globals::state = savedState;
	state.level = savedLevel;
	NeuralRendering::runtimeInstalled = true;
	upscaling.neuralRenderingFeatureAvailable = true;
	upscaling.settings = savedSettings;
	upscaling.settings.neuralRenderingEnabled = false;
	const auto recoveryPreferences = upscaling.settings;
	renderer.snapshot = { .failureLatched = true, .detail = "Recoverable NR failure" };
	renderer.resetSucceeded = false;
	const auto resetCalls = renderer.resetCalls;
	const auto characterResets = characterRenderer.resetCalls;
	const auto historyResets = upscaling.historyResets;
	for (unsigned redraw = 0; redraw < 2; ++redraw) {
		drawMaster();
		require(statusContains("Reset Neural Rendering Runtime") &&
					statusContains("Recoverable NR failure") && ImGui::Seen("Reset Neural Rendering Runtime"),
			"Recoverable failures must retain their reason and reset action while NR is off");
		require(!upscaling.settings.neuralRenderingEnabled && ImGui::Disabled("Enabled"),
			"Recoverable failures must not silently change the stored master preference");
		requirePreferences(recoveryPreferences);
	}
	drawMaster("Enabled");
	require(!upscaling.settings.neuralRenderingEnabled && ImGui::Disabled("Enabled"),
		"A failed runtime must reject enabling until explicit recovery succeeds");
	require(renderer.resetCalls == resetCalls && characterRenderer.resetCalls == characterResets && upscaling.historyResets == historyResets,
		"Passive failure redraw must not reset runtime, character resources or history");
	drawMaster("Reset Neural Rendering Runtime");
	require(renderer.resetCalls == resetCalls + 1 && characterRenderer.resetCalls == characterResets && upscaling.historyResets == historyResets,
		"Failed runtime reset must retain character resources and history");
	require(ImGui::Seen("Neural Rendering could not reset safely. Its resources have been retained.") && renderer.snapshot.failureLatched,
		"Rejected reset must visibly preserve the original latched failure");
	requirePreferences(recoveryPreferences);
	renderer.resetSucceeded = true;
	drawMaster("Reset Neural Rendering Runtime");
	require(renderer.resetCalls == resetCalls + 2 && characterRenderer.resetCalls == characterResets + 1 && upscaling.historyResets == historyResets + 1 &&
				!renderer.snapshot.failureLatched && !upscaling.settings.neuralRenderingEnabled,
		"Successful recovery must clear runtime failure and reset character history without enabling NR");
	requirePreferences(recoveryPreferences);
	drawMaster();
	require(ImGui::Seen("Reset Neural Rendering Runtime") && !statusContains("Recoverable NR failure"),
		"Recovered renderer must clear stale failure feedback while keeping normal runtime reset available");
	drawMaster("Enabled");
	require(upscaling.settings.neuralRenderingEnabled && !ImGui::Disabled("Enabled"),
		"Recovered renderer must allow enabling NR again");
	drawMaster("Reset Neural Rendering Runtime");
	require(upscaling.settings.neuralRenderingEnabled && characterRenderer.resetCalls == characterResets + 2 && upscaling.historyResets == historyResets + 2,
		"Normal runtime reset must preserve an enabled master and reset its history");
	requirePreferences(recoveryPreferences);
	upscaling.settings.neuralRenderingEnabled = false;
	renderer.snapshot = { .quarantined = true, .failureLatched = true, .detail = "Pending GPU resources" };
	const auto quarantinedResetCalls = renderer.resetCalls;
	for (const bool diagnostics : { false, true, false }) {
		drawMaster("Enabled", diagnostics);
		require(ImGui::Disabled("Enabled") && !upscaling.settings.neuralRenderingEnabled,
			"Quarantine must refuse unsafe re-enabling while NR is off");
		require(statusContains("cannot recover safely") &&
					statusContains("Pending GPU resources") && !ImGui::Seen("Reset Neural Rendering Runtime"),
			"Quarantine must retain its reason without offering an unsafe reset at any UI level");
		requirePreferences(recoveryPreferences);
	}
	require(renderer.resetCalls == quarantinedResetCalls,
		"Quarantined redraw and blocked enabling must not call runtime reset");
	upscaling.settings.neuralRenderingEnabled = true;
	drawMaster("Enabled");
	require(!ImGui::Disabled("Enabled") && !upscaling.settings.neuralRenderingEnabled &&
				statusContains("Pending GPU resources"),
		"Master OFF must remain available even when the renderer is quarantined");
	requirePreferences(recoveryPreferences);
	drawMaster();
	require(ImGui::Disabled("Enabled") && !upscaling.settings.neuralRenderingEnabled,
		"After quarantined OFF, passive redraw must preserve OFF and refuse re-enabling");
	renderer.snapshot = {};
	upscaling.settings = {};
	// Exercise the actual routing controls independently of world-frame availability.
	for (const bool haveWorldState : { false, true }) {
		globals::state = haveWorldState ? &state : nullptr;
		for (const bool isVR : { false, true }) {
			globals::game::isVR = isVR;
			for (unsigned mode = 0; mode < 3; ++mode) {
				for (const bool fovAvailable : { false, true }) {
					for (const bool fovOnly : { false, true }) {
						for (const bool characters : { false, true }) {
							upscaling.settings = {};
							upscaling.settings.neuralRenderingMode = mode;
							upscaling.settings.foveatedVendorDispatch = fovAvailable;
							upscaling.settings.neuralRenderingFovOnly = fovOnly;
							upscaling.settings.neuralCharacterRenderingEnabled = characters;
							for (const bool enabled : { true, false, true, false }) {
								ImGui::Clear("Enabled");
								upscaling.DrawSelectionControls();
								require(!ImGui::Disabled("Enabled") && upscaling.settings.neuralRenderingEnabled == enabled,
									"Master must remain editable across repeated toggles, saved child settings and the main menu");
								require(upscaling.settings.neuralRenderingFovOnly == (isVR && fovAvailable) && upscaling.settings.neuralCharacterRenderingEnabled == characters,
									"Master must preserve child preferences");
								const auto route = upscaling.GetNeuralRenderingMode();
								const bool executable = enabled && NeuralRendering::IsRenderingConfigurationSupported(isVR, route) &&
								                        (!NeuralRendering::RequiresFoveatedMask(route, upscaling.settings.neuralRenderingFovOnly, isVR, upscaling.settings.neuralRenderingRenderscaleFov) || upscaling.IsNeuralRenderingFovConfigurationAvailable());
								require(upscaling.IsNeuralRenderingRequested() == executable, "Editable master must not bypass execution prerequisites");
								upscaling.neuralRenderingFeatureAvailable = false;
								require(!upscaling.IsNeuralRenderingRequested(), "Unloaded NR must not execute even with valid preferences");
								upscaling.neuralRenderingFeatureAvailable = true;
								require(ImGui::disableDepth == 0 && ImGui::comboDepth == 0, "Routing controls must restore UI state");
							}
							ImGui::Clear("Enabled");
							upscaling.DrawSelectionControls();
							require(upscaling.settings.neuralRenderingEnabled, "Enable NR before editing child controls");
							if (!isVR && mode != 1 && !fovOnly && !characters) {
								ImGui::Clear("Actors only");
								upscaling.DrawSelectionControls();
								require(!ImGui::Disabled("Actors only") && upscaling.settings.neuralCharacterRenderingEnabled,
									"Both flat modes must allow character selection without VR FOV");
								ImGui::Clear();
								upscaling.DrawSelectionControls();
								require(upscaling.IsNeuralRenderingRequested(), "Enabled flat character selection must reach the shared mono route");
							}
							if (characters) {
								ImGui::Clear("Entire scene");
								upscaling.DrawSelectionControls();
								require(!upscaling.settings.neuralCharacterRenderingEnabled, "Selected character restriction must always be removable");
							}
							if (mode == 1 || (isVR && mode == 2)) {
								ImGui::Clear("After upscaling");
								upscaling.DrawSelectionControls();
								require(upscaling.settings.neuralRenderingMode == 0, "Unavailable Foveated mode must allow return to Full resolution");
							}
						}
					}
				}
			}
		}
	}
	globals::game::isVR = true;
	upscaling.settings = {};
	globals::state = &state;
	registry.configuration = {};
	state.level = spdlog::level::info;
	upscaling.settings = {};
	upscaling.settings.neuralRenderingMode = 2;
	upscaling.settings.neuralRenderingEnabled = true;
	upscaling.settings.neuralRenderingRenderscaleFov = true;
	upscaling.settings.neuralRenderingCentralAreaPercent = 55;
	for (const auto expected : { 100u, 55u, 100u, 55u }) {
		ImGui::Clear("Limit NR to central area");
		upscaling.DrawSelectionControls();
		require(upscaling.settings.neuralRenderingCentralAreaPercent == expected && upscaling.settings.neuralRenderingRenderscaleFov &&
					upscaling.settings.foveatedVendorDispatch,
			"NR-only clipping restores the last size without changing either shared FOV setting");
		require(ImGui::Disabled("NR central area") == (expected == 100) && ImGui::Disabled("NR central feather") == (expected == 100),
			"The central sliders follow their independent clipping toggle");
	}
	state.level = spdlog::level::info;
	upscaling.settings.foveatedVendorDispatch = false;
	ImGui::Clear();
	upscaling.DrawSelectionControls();
	require(!upscaling.settings.neuralRenderingRenderscaleFov && !upscaling.settings.neuralRenderingFovOnly &&
				upscaling.settings.neuralRenderingCentralAreaPercent == 55,
		"Shared FOV off restores full-eye coverage without altering NR-only clipping");
	upscaling.settings = {};
	state.level = spdlog::level::debug;
	using ModeChoice = NeuralRendering::RenderingMode;
	for (const auto mode : NeuralRendering::kSelectableRenderingModes) {
		for (const bool sharedFov : { false, true, false, true }) {
			upscaling.settings.neuralRenderingEnabled = true;
			upscaling.settings.neuralRenderingMode = static_cast<unsigned>(mode);
			upscaling.settings.foveatedVendorDispatch = sharedFov;
			upscaling.settings.neuralRenderingFovOnly = !sharedFov;
			upscaling.settings.neuralRenderingRenderscaleFov = !sharedFov;
			ImGui::Clear();
			upscaling.DrawSelectionControls();
			require(upscaling.GetNeuralRenderingMode() == mode && upscaling.IsNeuralRenderingRequested() &&
						upscaling.settings.neuralRenderingFovOnly == sharedFov && upscaling.settings.neuralRenderingRenderscaleFov == sharedFov,
				"Both placements inherit shared FOV changes without switching pipelines");
			require(!ImGui::Seen("Foveated") && !ImGui::Seen("Enable FOV") && !ImGui::Seen("Clip to headset mask"),
				"There is no third mode or independent coverage switch");
		}
		upscaling.settings.foveatedCenterArea = 1.0f;
		ImGui::Clear();
		upscaling.DrawSelectionControls();
		require(!upscaling.settings.neuralRenderingFovOnly && !upscaling.settings.neuralRenderingRenderscaleFov && upscaling.IsNeuralRenderingRequested(),
			"A full-size shared mask uses the full eye without a missing-mask wait");
		upscaling.settings.foveatedCenterArea = 0.8f;
	}
	upscaling.settings.foveatedVendorDispatch = false;
	ImGui::Clear("After upscaling");
	upscaling.DrawSelectionControls();
	require(upscaling.GetNeuralRenderingMode() == ModeChoice::FullResolution && upscaling.IsNeuralRenderingRequested(),
		"A remains selectable and executable with scaled DLSS and Render Scale enabled");

	globals::game::isVR = false;
	for (const auto mode : { ModeChoice::FullResolution, ModeChoice::ReducedResolution }) {
		upscaling.settings = {};
		upscaling.settings.neuralRenderingMode = static_cast<unsigned>(mode);
		upscaling.settings.neuralRenderingEnabled = true;
		upscaling.settings.foveatedVendorDispatch = false;
		upscaling.settings.neuralCharacterRenderingEnabled = true;
		for (const auto* category : { "Faces", "Skin", "Hair" }) {
			ImGui::Clear(category);
			upscaling.DrawSelectionControls();
			require(ImGui::Seen(category) && !ImGui::Disabled(category), "Both flat modes must expose editable Advanced character categories");
		}
		require(!upscaling.settings.neuralCharacterFacesEnabled && !upscaling.settings.neuralCharacterSkinEnabled &&
					!upscaling.settings.neuralCharacterHairEnabled,
			"Flat category edits must update their independent selections");
		ImGui::Clear();
		upscaling.DrawSelectionControls();
		require(!ImGui::Seen("Foveated") && !ImGui::Seen("Clip to headset mask") && !ImGui::Seen("Enable FOV") &&
					upscaling.GetNeuralRenderingMode() == mode && !upscaling.settings.neuralRenderingFovOnly,
			"Both flat placements ignore VR mask preferences and expose two choices");
	}
	for (const auto method : { Upscaling::UpscaleMethod::kNONE, Upscaling::UpscaleMethod::kTAA,
			 Upscaling::UpscaleMethod::kFSR, Upscaling::UpscaleMethod::kDLSS }) {
		upscaling.settings = {};
		upscaling.method = method;
		upscaling.settings.neuralRenderingEnabled = true;
		upscaling.settings.neuralCharacterRenderingEnabled = true;
		ImGui::Clear("Before DLSS");
		upscaling.DrawSelectionControls();
		const bool dlss = method == Upscaling::UpscaleMethod::kDLSS;
		require(ImGui::Disabled("Before DLSS") == !dlss &&
					upscaling.GetNeuralRenderingMode() == (dlss ? ModeChoice::ReducedResolution : ModeChoice::FullResolution),
			"Flat reduced mode requires DLSS; unavailable choices preserve Full resolution");
		for (const bool enabled : { false, true }) {
			ImGui::Clear("Enabled");
			upscaling.DrawSelectionControls();
			require(!ImGui::Disabled("Enabled") && upscaling.settings.neuralRenderingEnabled == enabled,
				"Full resolution remains editable without DLSS; scaled DLSS permits reduced NR");
		}
		ImGui::Clear("After upscaling");
		upscaling.DrawSelectionControls();
		require(upscaling.GetNeuralRenderingMode() == ModeChoice::FullResolution && upscaling.settings.neuralCharacterRenderingEnabled,
			"Full resolution remains a selectable fallback without losing character selection");
	}
	upscaling.method = Upscaling::UpscaleMethod::kDLSS;
	globals::game::isVR = true;
	for (auto mode : { NeuralRendering::RenderingMode::FullResolution, NeuralRendering::RenderingMode::Foveated,
			 NeuralRendering::RenderingMode::ReducedResolution }) {
		for (const bool fovOnly : { false, true }) {
			for (const bool available : { false, true }) {
				upscaling.settings.neuralRenderingMode = static_cast<unsigned>(mode);
				upscaling.settings.foveatedVendorDispatch = fovOnly;
				upscaling.method = available ? Upscaling::UpscaleMethod::kDLSS : Upscaling::UpscaleMethod::kTAA;
				NeuralRendering::NormalizeRenderingCoverage(upscaling.settings, true);
				const bool blocked = fovOnly && !available;
				const auto beforeFovEdit = registry.Snapshot();
				draw("Enable colour processing");
				require(ImGui::Disabled("Preserve source") == (blocked || !registry.configuration.settings.enabled) &&
							ImGui::Disabled("Enable colour processing") == blocked,
					"Colour choices follow their master toggle and shared FOV availability");
				require((registry.configuration.settings.enabled == beforeFovEdit.settings.enabled) == blocked,
					"Unavailable FOV must prevent mutations, without blocking ordinary full-image NR");
				registry.configuration.settings = { .mode = Mode::PreserveSource, .lightingPreservation = 0.37f };
				const auto beforeRedraw = registry.Snapshot();
				draw();
				require(registry.configuration.settings == beforeRedraw.settings &&
							registry.configuration.revision == beforeRedraw.revision,
					"Route availability and passive redraw must retain nondefault colour preferences");
				for (const float percent : { 0.0f, 50.0f, 100.0f, -10.0f, 110.0f }) {
					ImGui::sliderEditValue = percent;
					const auto priorSlider = registry.Snapshot();
					draw("Lighting preservation");
					require(ImGui::Seen("Lighting preservation") && ImGui::Disabled("Lighting preservation") == blocked,
						"The production slider must follow the same FOV prerequisites in every NR route");
					require(ImGui::lightingSliderFlags == ImGuiSliderFlags_AlwaysClamp,
						"Typed slider input must stay within the percentage range");
					require(registry.configuration.settings.lightingPreservation ==
								(blocked ? priorSlider.settings.lightingPreservation : std::clamp(percent, 0.0f, 100.0f) / 100.0f),
						"Every NR route must write the shared lighting-preservation setting");
					require(registry.configuration.revision == priorSlider.revision + (blocked ? 0 : 1),
						"Blocked slider edits must not mutate the colour registry");
				}
			}
		}
	}
	upscaling.method = Upscaling::UpscaleMethod::kDLSS;
	upscaling.settings.foveatedVendorDispatch = true;
	upscaling.settings.neuralRenderingFovOnly = true;
	upscaling.settings.neuralRenderingMode = static_cast<unsigned>(ModeChoice::FullResolution);
	const auto checkInactivePreservation = [&]() {
		const auto prior = registry.Snapshot();
		for (const auto level : { spdlog::level::info, spdlog::level::debug }) {
			state.level = level;
			draw("Lighting preservation");
			require(ImGui::Disabled("Lighting preservation") && registry.configuration.settings == prior.settings &&
						registry.configuration.experiments == prior.experiments && registry.configuration.revision == prior.revision,
				"Inactive slider draws and edits must retain the complete nondefault configuration at every UI level");
		}
	};
	for (const auto inactiveMode : { Mode::LegacyRaw, Mode::Managed }) {
		registry.configuration.settings = { .mode = inactiveMode, .lightingPreservation = 0.37f };
		checkInactivePreservation();
		require(ImGui::Seen("Choose Preserve source to adjust lighting preservation."),
			"Inactive colour modes must explain the disabled slider and retain its value");
	}
	for (const auto zeroControl : { &Settings::detailStrength, &Settings::maximumDetailStops }) {
		registry.configuration.settings = { .mode = Mode::PreserveSource, .lightingPreservation = 0.37f };
		registry.configuration.settings.*zeroControl = 0.0f;
		checkInactivePreservation();
		require(ImGui::Seen("Raise Detail contribution and Maximum detail gain above zero to use lighting preservation."),
			"Zero-strength reconstruction must explain the ineffective slider");
	}
	registry.configuration.settings = { .mode = Mode::PreserveSource, .appearanceMix = 1.0f, .lightingPreservation = 0.37f };
	checkInactivePreservation();
	require(ImGui::Seen("Lower Neural appearance mix below 1 to use lighting preservation."),
		"Full appearance mixing must explain why preservation is bypassed");
	registry.configuration.settings = { .mode = Mode::PreserveSource, .enabled = false, .lightingPreservation = 0.37f };
	checkInactivePreservation();
	require(ImGui::Seen("Enable colour processing to apply lighting preservation. Your settings are retained."),
		"Disabled colour processing must retain and explain the slider");
	state.level = spdlog::level::info;
	for (const bool enabled : { true, false, true }) {
		const auto prior = registry.Snapshot();
		draw("Enable colour processing");
		auto expected = prior.settings;
		expected.enabled = enabled;
		require(registry.configuration.settings == expected && registry.configuration.revision == prior.revision + 1,
			"Switching colour processing off and on must retain all remembered tuning");
		require(ImGui::Disabled("Lighting preservation") == !enabled,
			"The preservation control must follow the effective colour mode immediately");
	}
	registry.configuration.settings.mode = Mode::Managed;
	const auto savedManaged = registry.Snapshot();
	draw();
	require(ImGui::Seen("Managed calibration active") && !ImGui::Seen("Managed (experimental)") &&
				std::ranges::any_of(ImGui::tooltips, [](const auto& tooltip) {
					return tooltip.first == "Managed calibration active" && tooltip.second.find("Preservation sliders do not apply.") != std::string::npos;
				}) &&
				registry.configuration.settings == savedManaged.settings && registry.configuration.revision == savedManaged.revision,
		"A saved Managed mode must remain visible without passive migration or a normal-menu selection");
	for (const auto* choice : { "Preserve source", "Neural lighting", "Original" }) {
		draw(choice);
		const auto expectedMode = std::string_view(choice) == "Original"        ? Mode::LegacyRaw :
		                          std::string_view(choice) == "Neural lighting" ? Mode::NeuralLighting :
		                                                                          Mode::PreserveSource;
		require(registry.configuration.settings.mode == expectedMode,
			"Users must be able to leave a saved Managed mode without enabling developer mode");
	}
	const auto normalMode = registry.Snapshot();
	draw("Managed (experimental)");
	require(registry.configuration.settings == normalMode.settings && registry.configuration.revision == normalMode.revision,
		"Normal UI must not accept an experimental Managed selection");
	state.level = spdlog::level::debug;
	for (const auto* choice : { "Preserve source", "Neural lighting", "Managed (experimental)", "Original", "Preserve source" }) {
		const auto mode = std::string_view(choice) == "Original"        ? Mode::LegacyRaw :
		                  std::string_view(choice) == "Preserve source" ? Mode::PreserveSource :
		                  std::string_view(choice) == "Neural lighting" ? Mode::NeuralLighting :
		                                                                  Mode::Managed;
		const auto prior = registry.Snapshot();
		draw(choice);
		auto expected = prior.settings;
		expected.mode = mode;
		require(registry.configuration.settings == expected && registry.configuration.revision == prior.revision + 1,
			"Actual colour-mode selections must preserve nondefault lighting preferences");
		require(ImGui::Disabled("Lighting preservation") == (mode != Mode::PreserveSource),
			"Changing colour mode must update slider availability in the same draw");
		if (mode == Mode::NeuralLighting) {
			require(ImGui::Seen("Neural lighting allows lighting changes. Lighting preservation and Neural appearance mix do not apply."),
				"Neural lighting must explain which controls apply in plain language");
			require(ImGui::Seen("Detail contribution") && ImGui::Seen("Maximum detail gain (stops)"),
				"Neural Lighting must expose its shared bounded detail controls");
			require(!ImGui::Seen("Neural appearance mix"),
				"Neural Lighting must not expose an inapplicable appearance control");
		}
	}
	state.level = spdlog::level::info;
	registry.configuration.settings.lightingPreservation = 0.3737f;
	for (const auto& [label, field, maximum] : {
			 std::tuple{ "Detail contribution", &Settings::detailStrength, 2.0f },
			 std::tuple{ "Neural appearance mix", &Settings::appearanceMix, 1.0f },
			 std::tuple{ "Maximum detail gain (stops)", &Settings::maximumDetailStops, 2.0f } }) {
		for (const float value : { -1.0f, 3.0f }) {
			ImGui::sliderEditValue = value;
			draw(label);
			require(registry.configuration.settings.*field == std::clamp(value, 0.0f, maximum),
				"Typed colour controls must stay valid and accept the bounded edit");
		}
	}
	registry.configuration.settings = { .mode = Mode::PreserveSource, .lightingPreservation = 0.3737f };
	const auto beforePassiveDraw = registry.Snapshot();
	draw();
	require(registry.configuration.settings == beforePassiveDraw.settings &&
				registry.configuration.revision == beforePassiveDraw.revision,
		"Whole-percent display must not round a stored fractional percentage during redraw");
	registry.accept = false;
	ImGui::sliderEditValue = 83.0f;
	draw("Lighting preservation");
	require(registry.configuration.settings == beforePassiveDraw.settings &&
				registry.configuration.experiments == beforePassiveDraw.experiments &&
				registry.configuration.revision == beforePassiveDraw.revision,
		"Rejected slider updates must not mutate any live configuration");
	require(ImGui::Seen("Settings changed concurrently; retry after the next UI refresh."),
		"Rejected slider updates must expose their retry path");
	registry.accept = true;
	registry.configuration.settings.detailStrength = 1.6f;
	++registry.configuration.revision;
	const auto beforeRetry = registry.Snapshot();
	draw("Lighting preservation");
	auto expectedRetry = beforeRetry.settings;
	expectedRetry.lightingPreservation = 0.83f;
	require(registry.configuration.settings == expectedRetry && registry.configuration.experiments == beforeRetry.experiments &&
				registry.configuration.revision == beforeRetry.revision + 1,
		"Retry must apply the slider to the refreshed configuration without losing intervening changes");
	upscaling.loaded = false;
	require(!upscaling.IsNeuralRenderingFovConfigurationAvailable(), "Unloaded upscaler cannot supply a shared FOV mask");
	upscaling.loaded = true;
	for (auto method : { Upscaling::UpscaleMethod::kNONE, Upscaling::UpscaleMethod::kTAA }) {
		upscaling.method = method;
		require(!upscaling.IsNeuralRenderingFovConfigurationAvailable(), "Unsupported methods cannot supply an active FOV mask");
	}
	for (auto method : { Upscaling::UpscaleMethod::kFSR, Upscaling::UpscaleMethod::kDLSS }) {
		upscaling.method = method;
		require(upscaling.IsNeuralRenderingFovConfigurationAvailable(), "A configured DLSS or FSR mask must remain available");
	}
	upscaling.settings.foveatedCenterArea = 1.0f;
	require(!upscaling.IsNeuralRenderingFovConfigurationAvailable(), "Full coverage is not an active FOV mask");
	upscaling.settings.periphery_taa_enable = true;
	require(!upscaling.IsNeuralRenderingFovConfigurationAvailable(), "NR readiness requires the centre-only profile even before enabling NR");
	upscaling.settings.foveatedCenterArea = 0.6f;
	require(upscaling.IsNeuralRenderingFovConfigurationAvailable(), "NR readiness must use the saved centre-only mask");
	upscaling.settings.periphery_taa_center_area = 1.0f;
	require(upscaling.IsNeuralRenderingFovConfigurationAvailable(), "The incompatible TAA profile must not block a valid NR centre-only mask");
	globals::game::isVR = false;
	upscaling.settings.periphery_taa_center_area = 0.3f;
	require(!upscaling.IsNeuralRenderingFovConfigurationAvailable(), "Flat runtimes cannot supply the VR shared FOV mask");

	globals::game::isVR = true;
	upscaling.settings = {};
	upscaling.method = Upscaling::UpscaleMethod::kDLSS;
	upscaling.settings.foveatedCenterArea = 1.0f;
	upscaling.settings.periphery_taa_center_area = 0.3f;
	require(!IsFoveatedMaskConfigured(upscaling.settings, upscaling.method, false) &&
				IsFoveatedMaskConfigured(upscaling.settings, upscaling.method, true) &&
				!upscaling.IsNeuralRenderingFovConfigurationAvailable(upscaling.method),
		"FOV status may use the TAA profile, while NR requires its saved centre-only mask");
	upscaling.settings.foveatedCenterArea = 0.6f;
	upscaling.settings.periphery_taa_center_area = 1.0f;
	require(IsFoveatedMaskConfigured(upscaling.settings, upscaling.method, false) &&
				!IsFoveatedMaskConfigured(upscaling.settings, upscaling.method, true) &&
				upscaling.IsNeuralRenderingFovConfigurationAvailable(upscaling.method),
		"The NR prerequisite must not borrow full coverage from the independent TAA profile");
	upscaling.settings.periphery_taa_center_area = 0.3f;
	for (const bool taaProfile : { false, true }) {
		for (const auto unsupported : { Upscaling::UpscaleMethod::kNONE, Upscaling::UpscaleMethod::kTAA })
			require(!IsFoveatedMaskConfigured(upscaling.settings, unsupported, taaProfile), "Neither mask profile admits a nonvendor upscaler");
		upscaling.settings.foveatedVendorDispatch = false;
		require(!IsFoveatedMaskConfigured(upscaling.settings, upscaling.method, taaProfile), "Unchecked FOV cannot be reported as configured");
		upscaling.settings.foveatedVendorDispatch = true;
		globals::game::isVR = false;
		require(!IsFoveatedMaskConfigured(upscaling.settings, upscaling.method, taaProfile), "Both configured mask profiles remain VR-only");
		globals::game::isVR = true;
	}
	upscaling.loaded = false;
	require(IsFoveatedMaskConfigured(upscaling.settings, upscaling.method, false) &&
				!upscaling.IsNeuralRenderingFovConfigurationAvailable(upscaling.method) && !upscaling.IsNeuralRenderingFovConfigurationAvailable(),
		"Saved mask geometry remains configured while an unloaded upscaler blocks both NR prerequisite overloads");
	upscaling.loaded = true;

	// Main/loading menus can temporarily mask the selected vendor with NONE or TAA.
	for (const auto configured : { Upscaling::UpscaleMethod::kDLSS, Upscaling::UpscaleMethod::kFSR }) {
		for (const auto effective : { Upscaling::UpscaleMethod::kNONE, Upscaling::UpscaleMethod::kTAA }) {
			for (const auto mode : { ModeChoice::FullResolution, ModeChoice::Foveated, ModeChoice::ReducedResolution }) {
				globals::game::isVR = true;
				upscaling.settings = {};
				upscaling.method = configured;
				upscaling.runtimeMethod = effective;
				upscaling.settings.foveatedCenterArea = 0.6f;
				upscaling.settings.neuralRenderingMode = static_cast<unsigned>(mode);
				upscaling.settings.neuralRenderingFovOnly = true;
				upscaling.settings.neuralRenderingRenderscaleFov = true;
				upscaling.settings.neuralRenderingEnabled = true;
				require(upscaling.IsNeuralRenderingFovConfigurationAvailable(configured) &&
							!upscaling.IsNeuralRenderingFovConfigurationAvailable() && !upscaling.IsNeuralRenderingRequested(),
					"Configured FOV remains editable while effective runtime admission waits for the vendor");
				ImGui::Clear("Actors only");
				upscaling.DrawSelectionControls();
				require(ImGui::Seen("FOV is configured; this NR route waits until runtime upscaling is available."),
					"Pending runtime admission must not be reported as missing FOV configuration");
				require(!ImGui::Disabled("After upscaling") && !ImGui::Disabled("Actors only") &&
							upscaling.settings.neuralCharacterRenderingEnabled,
					"A temporarily masked vendor must not disable configured FOV or character selection");
				ImGui::Clear();
				upscaling.DrawSelectionControls();
				for (const auto* category : { "Faces", "Skin", "Hair" })
					require(ImGui::Seen(category) && !ImGui::Disabled(category), "Pending FOV must retain editable character categories");
				require(!ImGui::Seen("Clip to headset mask"), "Configured FOV belongs to the VR page");
				registry.configuration = {};
				registry.configuration.settings.mode = Mode::PreserveSource;
				registry.configuration.settings.lightingPreservation = 0.25f;
				ImGui::sliderEditValue = 61.0f;
				draw("Lighting preservation");
				require(upscaling.lastDrawMethod == configured && !ImGui::Disabled("Enable colour processing") &&
							!ImGui::Disabled("Preserve source") && !ImGui::Disabled("Lighting preservation") &&
							registry.configuration.settings.lightingPreservation == 0.61f,
					"Actual NR feature UI must use configured readiness for pending FOV colour edits");
				for (const bool enabled : { false, true }) {
					ImGui::Clear("Enabled");
					upscaling.DrawSelectionControls();
					const bool unavailable = mode == ModeChoice::ReducedResolution;
					require(ImGui::Disabled("Enabled") == unavailable && upscaling.settings.neuralRenderingEnabled == (unavailable || enabled) &&
								!upscaling.IsNeuralRenderingRequested(),
						"Full/Foveated remain editable; reduced NR waits for actual scaled DLSS without admitting work");
				}
				upscaling.runtimeMethod = configured;
				require(upscaling.IsNeuralRenderingRequested() == (configured == Upscaling::UpscaleMethod::kDLSS || mode != ModeChoice::ReducedResolution),
					"Full resolution and Foveated resume with either vendor; Reduced requires DLSS");
				upscaling.runtimeMethod = effective;
				globals::game::isVR = false;
				require(!upscaling.IsNeuralRenderingFovConfigurationAvailable(configured) &&
							upscaling.IsNeuralRenderingRequested() == (mode == ModeChoice::ReducedResolution && configured == Upscaling::UpscaleMethod::kDLSS && effective == Upscaling::UpscaleMethod::kDLSS),
					"Configured vendor readiness cannot expose VR FOV on flat runtimes");
			}
		}
	}
	upscaling.runtimeMethod.reset();
	upscaling.method = Upscaling::UpscaleMethod::kDLSS;
	for (const bool isVR : { false, true }) {
		globals::game::isVR = isVR;
		upscaling.runtimeQualityMode = 3;
		upscaling.renderScaleRequested = upscaling.renderScaleLatched = upscaling.renderScaleActive = true;
		for (const auto pending : { Upscaling::UpscaleMethod::kNONE, Upscaling::UpscaleMethod::kTAA, Upscaling::UpscaleMethod::kFSR }) {
			upscaling.pendingMethod = pending;
			for (const auto mode : NeuralRendering::kSelectableRenderingModes) {
				upscaling.settings = {};
				upscaling.settings.neuralRenderingMode = static_cast<unsigned>(mode);
				if (mode == ModeChoice::FullResolution) {
					require(upscaling.IsNeuralRenderingUpscalingAvailable() && upscaling.ToggleNeuralRendering(),
						"A pending FSR profile must preserve compatible Foveated NR activation");
					require(upscaling.IsNeuralRenderingRequested(),
						"A remains available on flat and VR with every pending upscaling profile");
					continue;
				}
				require(!upscaling.IsNeuralRenderingUpscalingAvailable() && !upscaling.ToggleNeuralRendering() &&
							!upscaling.settings.neuralRenderingEnabled,
					"Pending incompatible methods must block activation even while the old DLSS profile still renders");
				upscaling.settings.neuralRenderingEnabled = true;
				require(!upscaling.IsNeuralRenderingRequested(), "A saved NR request cannot race a queued incompatible profile");
				ImGui::Clear();
				upscaling.DrawSelectionControls();
				require(ImGui::Disabled("Enabled") && !ImGui::Disabled("After upscaling"),
					"Pending incompatibility greys activation without preventing Full resolution selection");
				if (pending == Upscaling::UpscaleMethod::kFSR)
					require(statusContains("NR Before DLSS is waiting: incompatible upscaling setting (FSR)."),
						"The warning must name the pending incompatible setting, not the previous DLSS profile");
			}
		}
		upscaling.pendingMethod.reset();
		upscaling.settings = {};
		upscaling.settings.neuralRenderingMode = 2;
		upscaling.configuredQualityMode = 0;
		require(!upscaling.ToggleNeuralRendering(), "Pending DLAA must block NR Before DLSS while scaled DLSS still renders");
		upscaling.configuredQualityMode.reset();
		require(upscaling.ToggleNeuralRendering(), "Cancelling the incompatible profile restores NR activation");
	}
	// Saved off/native settings and an in-flight relatch must never admit pre-DLSS VR NR.
	for (const bool isVR : { false, true }) {
		globals::game::isVR = isVR;
		for (const auto mode : { ModeChoice::FullResolution, ModeChoice::Foveated, ModeChoice::ReducedResolution }) {
			for (const bool requested : { false, true }) {
				for (const bool latched : { false, true }) {
					for (const bool active : { false, true }) {
						upscaling.settings = {};
						upscaling.settings.neuralRenderingEnabled = true;
						upscaling.settings.neuralRenderingMode = static_cast<unsigned>(mode);
						upscaling.renderScaleRequested = requested;
						upscaling.renderScaleLatched = latched;
						upscaling.renderScaleActive = active;
						const bool required = mode == ModeChoice::ReducedResolution;
						const bool physicalRequired = isVR && required;
						const bool supported = true;
						require(upscaling.IsNeuralRenderingRenderScaleRequired() == required, "Enabled NR Before DLSS requires compatible scaled DLSS profiles");
						require(upscaling.IsNeuralRenderingRequested() == (supported && (!physicalRequired || (requested && latched && active))),
							"VR renderscale NR requires requested and physical scaling; Full/Foveated and flat remain independent");
						ImGui::Clear("Enabled");
						upscaling.DrawSelectionControls();
						const bool unavailable = physicalRequired && !(requested && latched && active);
						require(ImGui::Disabled("Enabled") == unavailable &&
									upscaling.settings.neuralRenderingEnabled == unavailable,
							"Unavailable reduced NR cannot be enabled; redraw preserves the saved preference");
						upscaling.settings.neuralRenderingEnabled = true;
						upscaling.neuralRenderingFeatureAvailable = false;
						require(!upscaling.IsNeuralRenderingRenderScaleRequired() && !upscaling.IsNeuralRenderingRequested(),
							"Unloaded NR cannot require Render Scale or run the model");
						upscaling.neuralRenderingFeatureAvailable = true;
					}
				}
			}
		}
	}
	upscaling.settings.neuralRenderingEnabled = false;
	upscaling.settings.neuralRenderingMode = 2;
	upscaling.renderScaleRequested = upscaling.renderScaleLatched = upscaling.renderScaleActive = true;
	for (const bool isVR : { false, true }) {
		globals::game::isVR = isVR;
		for (const auto method : { Upscaling::UpscaleMethod::kNONE, Upscaling::UpscaleMethod::kTAA,
				 Upscaling::UpscaleMethod::kFSR, Upscaling::UpscaleMethod::kDLSS }) {
			upscaling.method = method;
			for (const unsigned quality : { 0u, 1u, 3u, 6u }) {
				upscaling.runtimeQualityMode = quality;
				const bool available = method == Upscaling::UpscaleMethod::kDLSS && quality != 0;
				for (const bool fov : { false, true }) {
					upscaling.settings = {};
					upscaling.settings.neuralRenderingMode = 2;
					upscaling.settings.neuralRenderingRenderscaleFov = fov;
					upscaling.settings.foveatedVendorDispatch = false;
					ImGui::Clear("Enabled");
					upscaling.DrawSelectionControls();
					require(ImGui::Disabled("Enabled") == !available && upscaling.settings.neuralRenderingEnabled == available,
						"Reduced NR requires scaled DLSS with either FOV preference");
					upscaling.settings.neuralRenderingEnabled = false;
					require(upscaling.ToggleNeuralRendering() == available && upscaling.settings.neuralRenderingEnabled == available,
						"Controller toggles obey the reduced NR prerequisite");
					upscaling.settings.neuralRenderingEnabled = true;
					ImGui::Clear();
					upscaling.DrawSelectionControls();
					const auto master = std::find_if(ImGui::checkboxValues.begin(), ImGui::checkboxValues.end(),
						[](const auto& value) { return value.first == "Enabled"; });
					require(master != ImGui::checkboxValues.end() && master->second && ImGui::Disabled("Enabled") == !available,
						"An incompatible request must keep the saved Enabled preference and explain unavailable rendering separately");
					if (!available) {
						ImGui::Clear("Turn off NR");
						upscaling.DrawSelectionControls();
						require(!upscaling.settings.neuralRenderingEnabled && !ImGui::Disabled("Turn off NR"),
							"A saved inactive NR request must remain removable without changing upscaling");
						upscaling.settings.neuralRenderingEnabled = true;
					}
					require(upscaling.ToggleNeuralRendering() && !upscaling.settings.neuralRenderingEnabled,
						"Controller toggles can always remove a saved incompatible request");
					for (const auto mode : { ModeChoice::FullResolution, ModeChoice::Foveated }) {
						require(upscaling.IsNeuralRenderingUpscalingAvailable(mode) ==
									(mode == ModeChoice::FullResolution || method == Upscaling::UpscaleMethod::kDLSS || method == Upscaling::UpscaleMethod::kFSR),
							"Full resolution supports ordinary upscaling; Foveated NR supports DLSS and FSR");
					}
					upscaling.settings.neuralRenderingEnabled = true;
					ImGui::Clear("After upscaling");
					upscaling.DrawSelectionControls();
					require(!ImGui::Disabled("After upscaling") && upscaling.GetNeuralRenderingMode() == ModeChoice::FullResolution,
						"A saved incompatible reduced mode always permits Full resolution");
					ImGui::Clear("Before DLSS");
					upscaling.DrawSelectionControls();
					require(ImGui::Disabled("Before DLSS") == !available &&
								upscaling.GetNeuralRenderingMode() == (available ? ModeChoice::ReducedResolution : ModeChoice::FullResolution),
						"The mode list must reject reduced NR with native AA, TAA, FSR or None");
				}
			}
		}
	}
	globals::game::isVR = true;
	upscaling.method = Upscaling::UpscaleMethod::kDLSS;
	upscaling.runtimeQualityMode = 0;
	upscaling.renderScaleRequested = upscaling.renderScaleLatched = upscaling.renderScaleActive = false;
	for (const auto mode : { ModeChoice::FullResolution, ModeChoice::Foveated }) {
		upscaling.settings = {};
		upscaling.settings.neuralRenderingMode = static_cast<unsigned>(mode);
		upscaling.settings.neuralRenderingEnabled = true;
		require(upscaling.IsNeuralRenderingRequested(), "Full resolution and Foveated must still run with DLAA and Render Scale off");
		ImGui::Clear();
		upscaling.DrawSelectionControls();
		require(!ImGui::Disabled("Enabled") && !ImGui::Disabled("After upscaling") && !ImGui::Seen("Turn off NR"),
			"Full resolution and Foveated keep their normal master and mode controls");
	}
	upscaling.renderScaleRequested = upscaling.renderScaleLatched = upscaling.renderScaleActive = true;
	upscaling.runtimeQualityMode = 3;
	upscaling.settings = {};
	upscaling.settings.neuralRenderingMode = 2;
	for (const bool fov : { false, true }) {
		upscaling.settings.neuralRenderingEnabled = true;
		upscaling.settings.foveatedVendorDispatch = fov;
		NeuralRendering::NormalizeRenderingCoverage(upscaling.settings, true);
		upscaling.settings.neuralCharacterFaceStrength = 0.42f;
		for (const auto& [method, quality, scaled] : {
				 std::tuple{ Upscaling::UpscaleMethod::kDLSS, 3u, true },
				 std::tuple{ Upscaling::UpscaleMethod::kDLSS, 0u, false },
				 std::tuple{ Upscaling::UpscaleMethod::kTAA, 0u, false },
				 std::tuple{ Upscaling::UpscaleMethod::kNONE, 0u, false },
				 std::tuple{ Upscaling::UpscaleMethod::kDLSS, 3u, false },
				 std::tuple{ Upscaling::UpscaleMethod::kDLSS, 3u, true } }) {
			upscaling.method = method;
			upscaling.runtimeQualityMode = quality;
			upscaling.renderScaleRequested = upscaling.renderScaleLatched = upscaling.renderScaleActive = scaled;
			require(upscaling.IsNeuralRenderingRequested() == scaled,
				"Externally loaded incompatible settings keep NR inactive until compatible scaled DLSS returns");
			ImGui::Clear();
			upscaling.DrawSelectionControls();
			require(upscaling.settings.neuralRenderingEnabled && upscaling.settings.neuralRenderingMode == 2 &&
						upscaling.settings.neuralRenderingRenderscaleFov == fov && upscaling.settings.neuralCharacterFaceStrength == 0.42f,
				"Profile changes must preserve NR preferences and never switch to Full resolution");
		}
	}
	upscaling.settings.neuralRenderingRenderscaleFov = false;
	for (const auto& [method, quality, reason] : {
			 std::tuple{ Upscaling::UpscaleMethod::kDLSS, 0u, "DLAA" },
			 std::tuple{ Upscaling::UpscaleMethod::kFSR, 0u, "Native AA" },
			 std::tuple{ Upscaling::UpscaleMethod::kFSR, 3u, "FSR" },
			 std::tuple{ Upscaling::UpscaleMethod::kTAA, 0u, "TAA" },
			 std::tuple{ Upscaling::UpscaleMethod::kNONE, 0u, "None" },
			 std::tuple{ Upscaling::UpscaleMethod::kDLSS, 3u, "Render Scale off" } }) {
		upscaling.method = method;
		upscaling.runtimeQualityMode = quality;
		upscaling.renderScaleRequested = upscaling.renderScaleLatched = upscaling.renderScaleActive = false;
		ImGui::Clear();
		upscaling.DrawSelectionControls();
		require(statusContains(std::string("NR Before DLSS is waiting: incompatible upscaling setting (") + reason + ")."),
			"The NR panel must name the setting that pauses NR");
		upscaling.stabilizerSyncActive = true;
		for (const bool interior : { false, true }) {
			Util::interior = interior;
			auto& profile = interior ? upscaling.stabilizerConfig.interior : upscaling.stabilizerConfig.exterior;
			profile = { method, quality, false };
			ImGui::Clear();
			upscaling.DrawSelectionControls();
			require(statusContains(std::string("NR Before DLSS is waiting: incompatible upscaling setting (") + reason + ")."),
				"A matching active Stabilizer profile must report its incompatible setting");
			profile.qualityMode = quality + 1;
			ImGui::Clear();
			upscaling.DrawSelectionControls();
			require(statusContains(std::string("NR Before DLSS is waiting: incompatible upscaling setting (") + reason + ")."),
				"Manual settings must not be blamed on a different Stabilizer profile");
		}
		upscaling.stabilizerSyncActive = false;
	}
	upscaling.method = Upscaling::UpscaleMethod::kDLSS;
	upscaling.runtimeQualityMode = 3;
	upscaling.renderScaleRequested = upscaling.renderScaleLatched = true;
	upscaling.renderScaleActive = false;
	upscaling.runtimeMethod = Upscaling::UpscaleMethod::kNONE;
	ImGui::Clear();
	upscaling.DrawSelectionControls();
	require(!ImGui::Seen("Renderscale NR is waiting for scaling to become active.") &&
				!statusContains("NR Before DLSS is waiting: incompatible upscaling setting (Render Scale off)."),
		"Generic target wait stays out of the UI without blaming a compatible configured profile");
	upscaling.runtimeMethod.reset();
	upscaling.renderScaleActive = true;
	upscaling.stabilizerConfig.interior = { Upscaling::UpscaleMethod::kDLSS, 0u, false };
	upscaling.stabilizerConfig.exterior = { Upscaling::UpscaleMethod::kDLSS, 3u, false };
	ImGui::Clear();
	DrawStabilizerNRWarnings(upscaling.stabilizerConfig, false);
	require(ImGui::Seen("Interior profile is incompatible with NR Before DLSS: DLAA.") &&
				ImGui::Seen("Exterior profile is incompatible with NR Before DLSS: Render Scale off.") &&
				upscaling.stabilizerConfig.interior.qualityMode == 0 && !upscaling.stabilizerConfig.exterior.renderScaleMode,
		"Stabilizer warnings must name both incompatible profiles without changing the user's selection");
	for (const bool enabled : { false, true }) {
		upscaling.settings.neuralRenderingEnabled = enabled;
		for (const unsigned mode : { 0u, 1u, 2u }) {
			upscaling.settings.neuralRenderingMode = mode;
			for (const bool switching : { false, true }) {
				upscaling.stabilizerConfig.upscalingSwitchingEnabled = switching;
				for (const bool unconfigured : { false, true }) {
					ImGui::Clear();
					DrawStabilizerNRWarnings(upscaling.stabilizerConfig, unconfigured);
					require(ImGui::Seen("Interior profile is incompatible with NR Before DLSS: DLAA.") ==
								(enabled && mode == 2 && switching && !unconfigured),
						"Stabilizer warnings apply only to enabled NR Before DLSS and active profile switching");
				}
			}
		}
	}
	upscaling.stabilizerConfig = {};
	upscaling.settings.foveatedVendorDispatch = false;
	ImGui::Clear();
	DrawStabilizerNRWarnings(upscaling.stabilizerConfig, false);
	require(ImGui::items.empty(), "Compatible Stabilizer profiles must not show an incompatibility warning");
	for (const bool enabled : { false, true }) {
		upscaling.settings.neuralRenderingEnabled = enabled;
		for (const unsigned mode : { 0u, 1u, 2u }) {
			upscaling.settings.neuralRenderingMode = mode;
			for (const auto method : { Upscaling::UpscaleMethod::kNONE, Upscaling::UpscaleMethod::kTAA,
					 Upscaling::UpscaleMethod::kFSR, Upscaling::UpscaleMethod::kDLSS }) {
				for (const unsigned quality : { 0u, 1u, 3u, 6u }) {
					for (const bool renderScale : { false, true }) {
						const bool compatible = mode != 2 || (method == Upscaling::UpscaleMethod::kDLSS && quality != 0 && renderScale);
						require(upscaling.IsNeuralRenderingUpscalingProfileAllowed(method, quality, renderScale) == (!enabled || compatible),
							"Enabled NR blocks incompatible profiles; disabled NR preserves all normal upscaling choices");
					}
				}
			}
			upscaling.method = Upscaling::UpscaleMethod::kDLSS;
			upscaling.runtimeQualityMode = 3;
			upscaling.renderScaleRequested = true;
			Upscaling::VRFpsStabilizerProfile profile{ Upscaling::UpscaleMethod::kDLSS, 3, true };
			for (const char* method : { "None", "TAA", "FSR", "NVIDIA DLSS" }) {
				ImGui::Clear(method);
				DrawVRFpsStabilizerUpscaleMethod(profile);
				const bool blocked = enabled && mode == 2 && std::string_view(method) != "NVIDIA DLSS";
				require(ImGui::Disabled(method) == blocked, "Stabilizer disables each incompatible method choice");
				if (blocked)
					require(profile.upscaleMethod == Upscaling::UpscaleMethod::kDLSS, "A disabled profile method cannot mutate the saved selection");
				profile.upscaleMethod = Upscaling::UpscaleMethod::kDLSS;
			}
			ImGui::Clear("DLAA");
			DrawVRFpsStabilizerUpscalePreset(profile);
			require(ImGui::Disabled("DLAA") == (enabled && mode == 2) && profile.qualityMode == (enabled && mode == 2 ? 3u : 0u),
				"Stabilizer forbids DLAA only while NR Before DLSS is enabled");
			profile.qualityMode = 3;
			ImGui::Clear("Enabled##RenderScale");
			DrawVRFpsStabilizerRenderScale(profile);
			require(ImGui::Disabled("Enabled##RenderScale") == (enabled && mode == 2) && profile.renderScaleMode == (enabled && mode == 2),
				"Stabilizer cannot turn Render Scale off while NR Before DLSS is enabled");
			ImGui::Clear("##DLSSProfile");
			DrawVRFpsStabilizerDLSSProfile(profile);
			require(!ImGui::Disabled("##DLSSProfile"), "Compatible DLSS appearance profiles remain editable");
			struct MethodChoice
			{
				Upscaling::UpscaleMethod method;
				const char* label;
			};
			const std::array choices{ MethodChoice{ Upscaling::UpscaleMethod::kNONE, "None" },
				MethodChoice{ Upscaling::UpscaleMethod::kTAA, "TAA" }, MethodChoice{ Upscaling::UpscaleMethod::kFSR, "FSR" },
				MethodChoice{ Upscaling::UpscaleMethod::kDLSS, "DLSS" } };
			for (const auto& choice : choices) {
				int selected = 3;
				ImGui::Clear(choice.label);
				DrawUpscalingMethodSelection("Method", selected, choices, upscaling);
				const bool allowed = upscaling.IsNeuralRenderingUpscalingProfileAllowed(choice.method, 3, true);
				require(ImGui::Disabled(choice.label) == !allowed && (allowed || selected == 3),
					"Both upscaling views use the same disabled-choice policy without mutating rejected selections");
			}
		}
	}
	upscaling.method = Upscaling::UpscaleMethod::kFSR;
	upscaling.runtimeQualityMode = 3;
	for (const bool enabled : { false, true }) {
		for (const bool upscalingFov : { false, true }) {
			upscaling.settings = {};
			upscaling.settings.neuralRenderingEnabled = enabled;
			upscaling.settings.foveatedVendorDispatch = upscalingFov;
			ImGui::Clear();
			upscaling.DrawSelectionControls();
			require(upscaling.GetNeuralRenderingMode() == ModeChoice::FullResolution && upscaling.IsNeuralRenderingRequested() == enabled &&
						upscaling.settings.neuralRenderingFovOnly == upscalingFov,
				"FSR output-resolution NR inherits shared FOV without a third placement");
			require(!ImGui::Seen("Foveated") && !ImGui::Seen("FOV edge feather"), "No retired mode or duplicate edge control remains");
			ImGui::Clear("Before DLSS");
			upscaling.DrawSelectionControls();
			require(ImGui::Disabled("Before DLSS") && upscaling.GetNeuralRenderingMode() == ModeChoice::FullResolution,
				"FSR cannot select before-DLSS NR");
		}
	}
	upscaling.method = Upscaling::UpscaleMethod::kDLSS;
	upscaling.settings = {};
	upscaling.settings.neuralRenderingMode = static_cast<unsigned>(ModeChoice::Foveated);
	upscaling.settings.neuralRenderingEnabled = true;
	upscaling.settings.neuralRenderingCentralAreaPercent = 75;
	state.level = spdlog::level::debug;
	ImGui::Clear();
	upscaling.DrawSelectionControls();
	require(ImGui::Seen("NR central feather") && !ImGui::Disabled("NR central feather") && !ImGui::Seen("FOV edge feather"),
		"DLSS Foveated NR exposes one independent pixel feather");
	upscaling.settings.neuralRenderingMode = static_cast<unsigned>(ModeChoice::ReducedResolution);
	require(NeuralRenderingFeature{}.GetSettingsFooterText().find("scaled DLSS") != std::string_view::npos,
		"Render scale NR continues to describe its DLSS requirement");
	upscaling.fidelityFX.nvidia = false;
	for (const unsigned mode : { 0u, 1u, 2u }) {
		upscaling.settings = {};
		upscaling.settings.neuralRenderingMode = mode;
		upscaling.settings.neuralRenderingEnabled = true;
		upscaling.settings.periphery_taa_enable = true;
		{
			ImGui::Clear("Intensity");
			upscaling.DrawSelectionControls();
			for (const char* label : { "Enabled", "After upscaling", "Before DLSS", "Preset", "Intensity", "Entire scene" })
				require(ImGui::Disabled(label), "Unsupported rendering GPUs grey out all NR controls in the full interface");
			require(!upscaling.IsNeuralRenderingRequested() && !upscaling.IsNeuralRenderingRenderScaleRequired() &&
						upscaling.settings.neuralRenderingEnabled && upscaling.settings.periphery_taa_enable,
				"Unsupported hardware preserves saved NR and ordinary FOV preferences without dispatching or locking upscaling");
			require(std::ranges::any_of(ImGui::tooltips, [](const auto& tooltip) {
				return tooltip.first == "Enabled" && tooltip.second.find(NeuralRendering::Runtime::kUnsupportedHardwareNotice) != std::string::npos;
			}) && statusContains("not supported") &&
						ImGui::disableDepth == 0,
				"The hardware requirement is explained and UI scopes remain balanced");
		}
		upscaling.settings.neuralRenderingEnabled = false;
		std::string error;
		require(!upscaling.ToggleNeuralRendering(&error) && error == NeuralRendering::Runtime::kUnsupportedHardwareNotice,
			"Bindings reject activation on unsupported rendering GPUs");
	}
	upscaling.fidelityFX.nvidia = true;
	upscaling.settings = {};
	upscaling.settings.neuralRenderingMode = 2;
	renderer.snapshot = {};
	NeuralRendering::runtimeInstalled = false;
	require(!upscaling.ToggleNeuralRendering() && !upscaling.settings.neuralRenderingEnabled,
		"Bindings cannot enable a missing provider");
	NeuralRendering::runtimeInstalled = true;
	NeuralRendering::installedDriver = { 61656u };
	drawMaster("Enabled");
	require(ImGui::Disabled("Enabled") && !upscaling.settings.neuralRenderingEnabled &&
				std::ranges::any_of(ImGui::tooltips, [](const auto& tooltip) {
					return tooltip.first == "Enabled" && tooltip.second.find(NeuralRendering::installedDriver.Message()) != std::string::npos;
				}) &&
				statusContains("Update the driver") && ImGui::disableDepth == 0,
		"Outdated driver disables activation and shows installed/required versions with update instructions");
	std::string driverError;
	require(!upscaling.ToggleNeuralRendering(&driverError) && driverError == NeuralRendering::installedDriver.Message(),
		"Controller activation uses the same driver warning as the UI");
	upscaling.settings.neuralRenderingEnabled = true;
	upscaling.settings.periphery_taa_enable = true;
	require(!upscaling.IsNeuralRenderingRequested() && !upscaling.IsNeuralRenderingRenderScaleRequired() &&
				!Upscaling::ApplyNeuralRenderingFovConstraint(upscaling.settings) && upscaling.settings.periphery_taa_enable,
		"Outdated NR preserves ordinary FOV/TAA preferences and does not request rendering or render scale");
	drawMaster();
	require(!ImGui::Disabled("Enabled") && upscaling.settings.neuralRenderingEnabled,
		"Outdated driver retains the saved enabled preference and permits turning NR off");
	require(upscaling.ToggleNeuralRendering() && !upscaling.settings.neuralRenderingEnabled,
		"Controller can disable saved NR on an outdated driver");
	NeuralRendering::installedDriver = {};
	drawMaster();
	require(!ImGui::Disabled("Enabled") && ImGui::Seen(NeuralRendering::installedDriver.Message()),
		"Unknown detection shows the requirement and retains NGX compatibility checks");
	NeuralRendering::installedDriver = { NeuralRendering::kMinimumNvidiaDriverRelease };
	renderer.snapshot.quarantined = true;
	require(!upscaling.ToggleNeuralRendering(), "Bindings cannot enable quarantined NR");
	renderer.snapshot = {};
	upscaling.acceptConfiguration = false;
	require(!upscaling.ToggleNeuralRendering() && !upscaling.settings.neuralRenderingEnabled,
		"Rejected binding transitions preserve the switch");
	upscaling.acceptConfiguration = true;
	const auto dirtyChecks = globals::menuInstance.dirtyChecks;
	require(upscaling.ToggleNeuralRendering() && upscaling.settings.neuralRenderingEnabled,
		"Bindings enable NR through the configuration transition");
	renderer.snapshot.quarantined = true;
	require(upscaling.ToggleNeuralRendering() && !upscaling.settings.neuralRenderingEnabled,
		"Bindings can disable quarantined NR");
	require(upscaling.settings.neuralRenderingMode == 2 && globals::menuInstance.dirtyChecks == dirtyChecks + 2,
		"Bindings retain the chosen route and mark successful edits dirty");
	upscaling.settings.neuralRenderingEnabled = true;
	upscaling.settings.neuralRenderingPauseInCombat = true;
	upscaling.combatPauseSnapshot.phase = NeuralRendering::CombatPausePhase::Cooldown;
	upscaling.combatPauseSnapshot.remainingMs = 1500;
	renderer.snapshot = {};
	renderer.snapshot.failureLatched = true;
	drawMaster();
	require(statusContains("Reset Neural Rendering Runtime") && !statusContains("NR resumes"),
		"Combat cooldown must not promise recovery while a runtime error still blocks NR");
#endif
}
