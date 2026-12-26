#include "Features/Upscaling/Detail/VRStabilizer.h"
#include "Features/LightLimitFix.h"
#include "Features/ScreenSpaceGI.h"
#include "Features/ScreenSpaceShadows.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/OpenComposite.h"
#include "Features/Upscaling/Detail/RenderDoc.h"
#include "Features/Upscaling/Detail/Settings.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRRelatch.h"
#include "Features/Upscaling/Detail/VRTransition.h"
#include "Features/Upscaling/NeuralRendering/FramebufferTransaction.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Features/VR/StabilizerIntegration.h"
#include "Features/VolumetricLighting.h"
#include "Menu/SettingsPage.h"
#include "Utils/D3D.h"
#include "Utils/FileSystem.h"
#include "Utils/Game.h"
#include "Utils/OpenCompositeInterop.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <limits>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	bool StartsWithAsciiInsensitive(std::string_view value, std::string_view prefix)
	{
		if (value.size() < prefix.size())
			return false;

		for (size_t i = 0; i < prefix.size(); ++i) {
			const auto lhs = static_cast<unsigned char>(value[i]);
			const auto rhs = static_cast<unsigned char>(prefix[i]);
			if (std::tolower(lhs) != std::tolower(rhs))
				return false;
		}
		return true;
	}

	bool EqualsAsciiInsensitive(std::string_view lhs, std::string_view rhs)
	{
		lhs = TrimAsciiWhitespace(lhs);
		rhs = TrimAsciiWhitespace(rhs);
		if (lhs.size() != rhs.size())
			return false;

		for (size_t i = 0; i < lhs.size(); ++i) {
			const auto lhsChar = static_cast<unsigned char>(lhs[i]);
			const auto rhsChar = static_cast<unsigned char>(rhs[i]);
			if (std::tolower(lhsChar) != std::tolower(rhsChar))
				return false;
		}
		return true;
	}

	bool TryParseUnsigned(std::string_view value, uint32_t& outValue)
	{
		value = TrimAsciiWhitespace(value);
		if (value.empty())
			return false;
		if (value.front() == '-')
			return false;

		try {
			const std::string text(value);
			size_t parsedChars = 0;
			const auto parsedValue = std::stoul(text, &parsedChars, 10);
			if (parsedChars != text.size())
				return false;

			outValue = static_cast<uint32_t>(std::min<unsigned long>(parsedValue, std::numeric_limits<uint32_t>::max()));
			return true;
		} catch (...) {
			return false;
		}
	}

	bool TryParseFiniteFloat(std::string_view value, float& outValue)
	{
		value = TrimAsciiWhitespace(value);
		if (value.empty())
			return false;

		try {
			const std::string text(value);
			size_t parsedChars = 0;
			const float parsedValue = std::stof(text, &parsedChars);
			if (parsedChars != text.size() || !std::isfinite(parsedValue))
				return false;

			outValue = parsedValue;
			return true;
		} catch (...) {
			return false;
		}
	}

	using VRFpsStabilizerProfiles = Upscaling::VRFpsStabilizerConfig;
	// Only this explicit marker is reversible; ordinary user comments remain untouched.
	constexpr std::string_view kVRFpsStabilizerDisabledSettingPrefix = "# CS-VR-UI-DISABLED ";

	std::filesystem::path FindVRFpsStabilizerIniPath()
	{
		return VRFpsStabilizer::ConfigPath();
	}

	// Internal quality-mode index -> VRAPI UpscalePreset value.
	constexpr std::array<uint32_t, Upscaling::kQualityModeMaxIndex + 1> kVRFpsStabilizerUpscalePresets{
		0u,  // Native AA / DLAA
		5u,  // Hoshipa
		6u,  // Ultra Quality
		1u,  // Quality
		2u,  // Balanced
		3u,  // Performance
		4u   // Ultra Performance
	};

	bool TryVRFpsStabilizerUpscalePresetToQualityMode(
		uint32_t a_preset,
		uint32_t& outQualityMode)
	{
		const auto preset = std::ranges::find(kVRFpsStabilizerUpscalePresets, a_preset);
		if (preset == kVRFpsStabilizerUpscalePresets.end())
			return false;

		outQualityMode = static_cast<uint32_t>(preset - kVRFpsStabilizerUpscalePresets.begin());
		return true;
	}

	enum class VRFpsStabilizerSetting
	{
		None,
		UpscaleMethod,
		UpscalePreset,
		DLSSProfile,
		RenderScaleMode,
		ScreenSpaceShadows,
		ScreenSpaceGI,
		VolumetricLightingExterior,
		ContactShadows
	};
	constexpr std::array kVRFpsStabilizerProfileSettings{
		VRFpsStabilizerSetting::UpscaleMethod,
		VRFpsStabilizerSetting::UpscalePreset,
		VRFpsStabilizerSetting::DLSSProfile,
		VRFpsStabilizerSetting::RenderScaleMode,
		VRFpsStabilizerSetting::ScreenSpaceShadows,
		VRFpsStabilizerSetting::ScreenSpaceGI,
		VRFpsStabilizerSetting::VolumetricLightingExterior,
		VRFpsStabilizerSetting::ContactShadows
	};
	static_assert(
		kVRFpsStabilizerProfileSettings.size() ==
		static_cast<size_t>(VRFpsStabilizerSetting::ContactShadows));

	using VRFpsStabilizerProfileBoolMember = bool Upscaling::VRFpsStabilizerProfile::*;

	struct VRFpsStabilizerDirectFeature
	{
		VRFpsStabilizerSetting setting = VRFpsStabilizerSetting::None;
		const char* iniName = "";
		VRFpsStabilizerProfileBoolMember enabled = nullptr;
		VRFpsStabilizerProfileBoolMember hasSetting = nullptr;
		bool (*getCurrentValue)() = nullptr;
	};

	bool GetVRFpsStabilizerScreenSpaceShadowsEnabled()
	{
		return globals::features::screenSpaceShadows.IsEnabledRequested();
	}

	bool GetVRFpsStabilizerScreenSpaceGIEnabled()
	{
		return globals::features::screenSpaceGI.IsEnabledRequested();
	}

	bool GetVRFpsStabilizerVolumetricLightingExteriorEnabled()
	{
		return globals::features::volumetricLighting.IsExteriorEnabled();
	}

	bool GetVRFpsStabilizerContactShadowsEnabled()
	{
		return globals::features::lightLimitFix.IsContactShadowsRequested();
	}

	const std::array kVRFpsStabilizerDirectFeatures{
		VRFpsStabilizerDirectFeature{
			VRFpsStabilizerSetting::ScreenSpaceShadows,
			"SSS",
			&Upscaling::VRFpsStabilizerProfile::screenSpaceShadowsEnabled,
			&Upscaling::VRFpsStabilizerProfile::hasScreenSpaceShadows,
			GetVRFpsStabilizerScreenSpaceShadowsEnabled },
		VRFpsStabilizerDirectFeature{
			VRFpsStabilizerSetting::ScreenSpaceGI,
			"SSGI",
			&Upscaling::VRFpsStabilizerProfile::screenSpaceGIEnabled,
			&Upscaling::VRFpsStabilizerProfile::hasScreenSpaceGI,
			GetVRFpsStabilizerScreenSpaceGIEnabled },
		VRFpsStabilizerDirectFeature{
			VRFpsStabilizerSetting::VolumetricLightingExterior,
			"VLExterior",
			&Upscaling::VRFpsStabilizerProfile::volumetricLightingExteriorEnabled,
			&Upscaling::VRFpsStabilizerProfile::hasVolumetricLightingExterior,
			GetVRFpsStabilizerVolumetricLightingExteriorEnabled },
		VRFpsStabilizerDirectFeature{
			VRFpsStabilizerSetting::ContactShadows,
			"ContactShadows",
			&Upscaling::VRFpsStabilizerProfile::contactShadowsEnabled,
			&Upscaling::VRFpsStabilizerProfile::hasContactShadows,
			GetVRFpsStabilizerContactShadowsEnabled }
	};

	const VRFpsStabilizerDirectFeature* FindVRFpsStabilizerDirectFeature(
		VRFpsStabilizerSetting setting)
	{
		for (const auto& feature : kVRFpsStabilizerDirectFeatures) {
			if (feature.setting == setting)
				return &feature;
		}
		return nullptr;
	}

	const VRFpsStabilizerDirectFeature* FindVRFpsStabilizerDirectFeature(
		std::string_view iniName)
	{
		for (const auto& feature : kVRFpsStabilizerDirectFeatures) {
			if (EqualsAsciiInsensitive(iniName, feature.iniName))
				return &feature;
		}
		return nullptr;
	}

	enum class VRFpsStabilizerIniSection
	{
		Other,
		Settings,
		Conditional
	};

	struct VRFpsStabilizerParsedSetting
	{
		bool interior = false;
		VRFpsStabilizerSetting setting = VRFpsStabilizerSetting::None;
		std::string_view value;
		bool legacyMethodSelection = false;
		bool valueUsesQualityMode = false;
	};

	size_t FindVRFpsStabilizerIniComment(std::string_view line)
	{
		size_t commentOffset = line.size();
		for (const char marker : { '#', ';' }) {
			const auto markerOffset = line.find(marker);
			if (markerOffset != std::string_view::npos)
				commentOffset = std::min(commentOffset, markerOffset);
		}
		return commentOffset;
	}

	std::string_view StripVRFpsStabilizerIniComment(std::string_view line)
	{
		return line.substr(0, FindVRFpsStabilizerIniComment(line));
	}

	bool TryGetVRFpsStabilizerDisabledSettingPayload(
		std::string_view line,
		std::string_view& outPayload)
	{
		line = TrimAsciiWhitespace(line);
		if (!StartsWithAsciiInsensitive(line, kVRFpsStabilizerDisabledSettingPrefix))
			return false;

		line.remove_prefix(kVRFpsStabilizerDisabledSettingPrefix.size());
		outPayload = TrimAsciiWhitespace(line);
		return true;
	}

	bool ReadVRFpsStabilizerIni(
		const std::filesystem::path& path,
		std::string& outContents,
		std::string& outError)
	{
		return VRFpsStabilizer::ReadIni(path, outContents, outError);
	}

	bool TryGetVRFpsStabilizerSetting(
		std::string_view settingName,
		VRFpsStabilizerSetting& outSetting,
		bool& outLegacyMethodSelection,
		bool& outValueUsesQualityMode)
	{
		outSetting = VRFpsStabilizerSetting::None;
		outLegacyMethodSelection = false;
		outValueUsesQualityMode = false;
		if (EqualsAsciiInsensitive(settingName, "UpscaleMethod")) {
			outSetting = VRFpsStabilizerSetting::UpscaleMethod;
			return true;
		}
		if (EqualsAsciiInsensitive(settingName, "UpscalePreset") ||
			EqualsAsciiInsensitive(settingName, "DLSSMode")) {
			outSetting = VRFpsStabilizerSetting::UpscalePreset;
			outLegacyMethodSelection = EqualsAsciiInsensitive(settingName, "DLSSMode");
			return true;
		}
		if (EqualsAsciiInsensitive(settingName, "QualityMode")) {
			outSetting = VRFpsStabilizerSetting::UpscalePreset;
			outValueUsesQualityMode = true;
			return true;
		}
		if (EqualsAsciiInsensitive(settingName, "DLSSPreset") || EqualsAsciiInsensitive(settingName, "DLSSProfile")) {
			outSetting = VRFpsStabilizerSetting::DLSSProfile;
			outLegacyMethodSelection = EqualsAsciiInsensitive(settingName, "DLSSProfile");
			return true;
		}
		if (EqualsAsciiInsensitive(settingName, "RenderScaleMode") ||
			EqualsAsciiInsensitive(settingName, "RenderAtUpscaleRes") ||
			EqualsAsciiInsensitive(settingName, "RenderAtUpscaleResEnabled")) {
			outSetting = VRFpsStabilizerSetting::RenderScaleMode;
			outLegacyMethodSelection = !EqualsAsciiInsensitive(settingName, "RenderScaleMode");
			return true;
		}
		if (const auto* feature = FindVRFpsStabilizerDirectFeature(settingName)) {
			outSetting = feature->setting;
			return true;
		}
		return false;
	}

	bool TryParseVRFpsStabilizerConditionalSetting(
		std::string_view line,
		VRFpsStabilizerParsedSetting& outSetting)
	{
		outSetting = {};
		line = TrimAsciiWhitespace(StripVRFpsStabilizerIniComment(line));
		if (line.empty())
			return false;

		const auto pipeOffset = line.find('|');
		if (pipeOffset == std::string_view::npos)
			return false;

		const auto condition = TrimAsciiWhitespace(line.substr(0, pipeOffset));
		if (condition.find(',') != std::string_view::npos)
			return false;
		if (EqualsAsciiInsensitive(condition, "Interior")) {
			outSetting.interior = true;
		} else if (EqualsAsciiInsensitive(condition, "Exterior")) {
			outSetting.interior = false;
		} else {
			return false;
		}

		auto command = TrimAsciiWhitespace(line.substr(pipeOffset + 1));
		if (!StartsWithAsciiInsensitive(command, "CS>"))
			return false;
		command.remove_prefix(3);
		const auto equalsOffset = command.find('=');
		if (equalsOffset == std::string_view::npos)
			return false;

		const auto settingName = TrimAsciiWhitespace(command.substr(0, equalsOffset));
		if (!TryGetVRFpsStabilizerSetting(
				settingName,
				outSetting.setting,
				outSetting.legacyMethodSelection,
				outSetting.valueUsesQualityMode)) {
			return false;
		}
		outSetting.value = TrimAsciiWhitespace(command.substr(equalsOffset + 1));
		return true;
	}

	bool TryParseVRFpsStabilizerSectionHeader(
		std::string_view line,
		VRFpsStabilizerIniSection& outSection)
	{
		line = TrimAsciiWhitespace(StripVRFpsStabilizerIniComment(line));
		if (line.starts_with("\xEF\xBB\xBF"))
			line.remove_prefix(3);
		line = TrimAsciiWhitespace(line);
		if (line.size() < 2 || line.front() != '[' || line.back() != ']')
			return false;

		line.remove_prefix(1);
		line.remove_suffix(1);
		if (EqualsAsciiInsensitive(line, "Settings")) {
			outSection = VRFpsStabilizerIniSection::Settings;
		} else if (EqualsAsciiInsensitive(line, "Conditional")) {
			outSection = VRFpsStabilizerIniSection::Conditional;
		} else {
			outSection = VRFpsStabilizerIniSection::Other;
		}
		return true;
	}

	void ApplyVRFpsStabilizerProfileSetting(
		VRFpsStabilizerProfile& profile,
		const VRFpsStabilizerParsedSetting& setting)
	{
		const auto applyToggle = [&](bool& value, bool& hasValue) {
			uint32_t toggleValue = 0;
			bool parsedToggle = false;
			if (TryParseUnsigned(setting.value, toggleValue)) {
				if (toggleValue > 1)
					++profile.invalidSettingCount;
				parsedToggle = ClampToggleUInt(toggleValue) != 0;
			} else if (!TryParseAsciiBoolSetting(std::string(setting.value), parsedToggle)) {
				++profile.invalidSettingCount;
				return false;
			}

			value = parsedToggle;
			hasValue = true;
			return true;
		};

		switch (setting.setting) {
		case VRFpsStabilizerSetting::RenderScaleMode:
			if (applyToggle(profile.renderScaleMode, profile.hasRenderScaleMode))
				profile.hasLegacyMethodSelection |= setting.legacyMethodSelection;
			return;
		default:
			break;
		}
		if (const auto* feature = FindVRFpsStabilizerDirectFeature(setting.setting)) {
			applyToggle(profile.*(feature->enabled), profile.*(feature->hasSetting));
			return;
		}

		uint32_t parsedValue = 0;
		if (!TryParseUnsigned(setting.value, parsedValue)) {
			++profile.invalidSettingCount;
			return;
		}

		switch (setting.setting) {
		case VRFpsStabilizerSetting::UpscaleMethod:
			if (parsedValue > static_cast<uint32_t>(Upscaling::UpscaleMethod::kDLSS))
				++profile.invalidSettingCount;
			profile.upscaleMethod = ClampUpscaleMethod(parsedValue, Upscaling::UpscaleMethod::kDLSS);
			profile.hasUpscaleMethod = true;
			break;
		case VRFpsStabilizerSetting::UpscalePreset:
			if (setting.valueUsesQualityMode) {
				if (parsedValue > Upscaling::kQualityModeMaxIndex)
					++profile.invalidSettingCount;
				profile.qualityMode = ClampQualityModeUInt(parsedValue);
			} else if (!TryVRFpsStabilizerUpscalePresetToQualityMode(parsedValue, profile.qualityMode)) {
				++profile.invalidSettingCount;
				profile.qualityMode = 0;
			}
			profile.hasQualityMode = true;
			profile.hasLegacyMethodSelection |= setting.legacyMethodSelection;
			break;
		case VRFpsStabilizerSetting::DLSSProfile:
			if (parsedValue > Upscaling::kDLSSPresetF)
				++profile.invalidSettingCount;
			profile.dlssPreset = Upscaling::ClampDLSSPresetUInt(parsedValue);
			profile.hasDLSSPreset = true;
			profile.hasLegacyMethodSelection |= setting.legacyMethodSelection;
			break;
		default:
			break;
		}
	}

	void MergeMissingVRFpsStabilizerProfileSettings(
		VRFpsStabilizerProfile& profile,
		const VRFpsStabilizerProfile& fallback)
	{
		if (!profile.hasUpscaleMethod && fallback.hasUpscaleMethod) {
			profile.upscaleMethod = fallback.upscaleMethod;
			profile.hasUpscaleMethod = true;
		}
		if (!profile.hasQualityMode && fallback.hasQualityMode) {
			profile.qualityMode = fallback.qualityMode;
			profile.hasQualityMode = true;
		}
		if (!profile.hasDLSSPreset && fallback.hasDLSSPreset) {
			profile.dlssPreset = fallback.dlssPreset;
			profile.hasDLSSPreset = true;
		}
		if (!profile.hasRenderScaleMode && fallback.hasRenderScaleMode) {
			profile.renderScaleMode = fallback.renderScaleMode;
			profile.hasRenderScaleMode = true;
		}
		for (const auto& feature : kVRFpsStabilizerDirectFeatures) {
			if (!(profile.*(feature.hasSetting)) && fallback.*(feature.hasSetting)) {
				profile.*(feature.enabled) = fallback.*(feature.enabled);
				profile.*(feature.hasSetting) = true;
			}
		}

		profile.hasLegacyMethodSelection |= fallback.hasLegacyMethodSelection;
		profile.invalidSettingCount += fallback.invalidSettingCount;
	}

	bool IsVRFpsStabilizerFadeSetting(std::string_view line)
	{
		line = StripVRFpsStabilizerIniComment(line);
		const auto equalsOffset = line.find('=');
		return equalsOffset != std::string_view::npos &&
		       EqualsAsciiInsensitive(line.substr(0, equalsOffset), "CSVRFadeToBlackDuration");
	}

	bool TryLoadVRFpsStabilizerProfiles(
		VRFpsStabilizerProfiles& outProfiles,
		std::string* outError = nullptr,
		bool includeManagedDisabledSettings = false)
	{
		if (outError)
			outError->clear();
		outProfiles = {};
		outProfiles.path = FindVRFpsStabilizerIniPath();

		std::error_code ec;
		if (!std::filesystem::exists(outProfiles.path, ec) || ec)
			return false;
		outProfiles.fileExists = true;
		std::string contents;
		std::string readError;
		if (!ReadVRFpsStabilizerIni(outProfiles.path, contents, readError)) {
			if (outError)
				*outError = readError;
			logger::warn("[Upscaling] VR FPS Stabilizer Sync: {}", readError);
			return false;
		}

		outProfiles.fileReadable = true;
		VRFpsStabilizerProfiles disabledProfiles;
		bool sawManagedDisabledSetting = false;
		std::istringstream iniFile(contents);
		VRFpsStabilizerIniSection currentSection = VRFpsStabilizerIniSection::Other;
		std::string line;
		while (std::getline(iniFile, line)) {
			VRFpsStabilizerIniSection parsedSection = VRFpsStabilizerIniSection::Other;
			if (TryParseVRFpsStabilizerSectionHeader(line, parsedSection)) {
				currentSection = parsedSection;
				continue;
			}

			std::string_view managedLine = line;
			std::string_view disabledPayload;
			const bool managedDisabled =
				TryGetVRFpsStabilizerDisabledSettingPayload(managedLine, disabledPayload);
			if (managedDisabled)
				managedLine = disabledPayload;

			if (currentSection == VRFpsStabilizerIniSection::Settings && IsVRFpsStabilizerFadeSetting(managedLine)) {
				if (managedDisabled && !includeManagedDisabledSettings) {
					sawManagedDisabledSetting = true;
					continue;
				}

				auto& destination = managedDisabled ? disabledProfiles : outProfiles;
				const auto lineView = StripVRFpsStabilizerIniComment(managedLine);
				const auto equalsOffset = lineView.find('=');
				float fadeDuration = 0.0f;
				if (TryParseFiniteFloat(lineView.substr(equalsOffset + 1), fadeDuration) && fadeDuration >= 0.0f) {
					destination.fadeDuration = fadeDuration;
					destination.hasFadeDuration = true;
				} else {
					++destination.invalidFadeSettingCount;
				}
				continue;
			}

			if (currentSection != VRFpsStabilizerIniSection::Conditional)
				continue;

			VRFpsStabilizerParsedSetting parsedSetting;
			if (!TryParseVRFpsStabilizerConditionalSetting(managedLine, parsedSetting))
				continue;
			if (managedDisabled && !includeManagedDisabledSettings) {
				sawManagedDisabledSetting = true;
				continue;
			}

			auto& destination = managedDisabled ? disabledProfiles : outProfiles;
			auto& profile = parsedSetting.interior ? destination.interior : destination.exterior;
			ApplyVRFpsStabilizerProfileSetting(profile, parsedSetting);
		}

		const bool hasActiveSettings = outProfiles.HasAnyManagedSetting();
		const bool hasDisabledSettings = disabledProfiles.HasAnyManagedSetting();
		if (!includeManagedDisabledSettings) {
			outProfiles.upscalingSwitchingEnabled = !sawManagedDisabledSetting || hasActiveSettings;
			return outProfiles.HasAnyProfile();
		}

		if (hasDisabledSettings) {
			if (hasActiveSettings) {
				outProfiles.hasMixedUpscalingSwitchingActivation = true;
				MergeMissingVRFpsStabilizerProfileSettings(outProfiles.interior, disabledProfiles.interior);
				MergeMissingVRFpsStabilizerProfileSettings(outProfiles.exterior, disabledProfiles.exterior);
				if (!outProfiles.hasFadeDuration && disabledProfiles.hasFadeDuration) {
					outProfiles.fadeDuration = disabledProfiles.fadeDuration;
					outProfiles.hasFadeDuration = true;
				}
				outProfiles.invalidFadeSettingCount += disabledProfiles.invalidFadeSettingCount;
			} else {
				outProfiles.upscalingSwitchingEnabled = false;
				outProfiles.fadeDuration = disabledProfiles.fadeDuration;
				outProfiles.hasFadeDuration = disabledProfiles.hasFadeDuration;
				outProfiles.invalidFadeSettingCount = disabledProfiles.invalidFadeSettingCount;
				outProfiles.interior = std::move(disabledProfiles.interior);
				outProfiles.exterior = std::move(disabledProfiles.exterior);
			}
		}

		return outProfiles.HasAnyProfile();
	}

	uint32_t VRFpsStabilizerQualityModeToUpscalePreset(uint32_t qualityMode)
	{
		return kVRFpsStabilizerUpscalePresets[ClampQualityModeUInt(qualityMode)];
	}

	const char* GetVRFpsStabilizerSettingName(VRFpsStabilizerSetting setting)
	{
		if (const auto* feature = FindVRFpsStabilizerDirectFeature(setting))
			return feature->iniName;

		switch (setting) {
		case VRFpsStabilizerSetting::UpscaleMethod:
			return "UpscaleMethod";
		case VRFpsStabilizerSetting::UpscalePreset:
			return "UpscalePreset";
		case VRFpsStabilizerSetting::DLSSProfile:
			return "DLSSProfile";
		case VRFpsStabilizerSetting::RenderScaleMode:
			return "RenderScaleMode";
		default:
			return "";
		}
	}

	std::string GetVRFpsStabilizerSettingValue(
		const VRFpsStabilizerProfile& profile,
		VRFpsStabilizerSetting setting)
	{
		if (const auto* feature = FindVRFpsStabilizerDirectFeature(setting))
			return profile.*(feature->enabled) ? "1" : "0";

		switch (setting) {
		case VRFpsStabilizerSetting::UpscaleMethod:
			return std::to_string(static_cast<uint32_t>(profile.upscaleMethod));
		case VRFpsStabilizerSetting::UpscalePreset:
			return std::to_string(VRFpsStabilizerQualityModeToUpscalePreset(profile.qualityMode));
		case VRFpsStabilizerSetting::DLSSProfile:
			return std::to_string(std::min(profile.dlssPreset, Upscaling::kDLSSPresetF));
		case VRFpsStabilizerSetting::RenderScaleMode:
			return profile.renderScaleMode ? "1" : "0";
		default:
			return {};
		}
	}

	std::string GetVRFpsStabilizerInlineComment(std::string_view line)
	{
		const auto commentOffset = FindVRFpsStabilizerIniComment(line);
		if (commentOffset == line.size())
			return {};

		const auto comment = TrimAsciiWhitespace(line.substr(commentOffset));
		return comment.empty() ? std::string{} : std::format(" {}", comment);
	}

	std::string BuildVRFpsStabilizerManagedSettingLine(
		std::string settingLine,
		bool enabled)
	{
		if (enabled)
			return settingLine;

		return std::format("{}{}", kVRFpsStabilizerDisabledSettingPrefix, settingLine);
	}

	std::string BuildVRFpsStabilizerConditionalLine(
		bool interior,
		VRFpsStabilizerSetting setting,
		const VRFpsStabilizerProfile& profile,
		bool enabled,
		std::string_view originalLine = {})
	{
		auto conditionalLine = std::format(
			"{}|CS>{} = {}{}",
			interior ? "Interior" : "Exterior",
			GetVRFpsStabilizerSettingName(setting),
			GetVRFpsStabilizerSettingValue(profile, setting),
			GetVRFpsStabilizerInlineComment(originalLine));
		return BuildVRFpsStabilizerManagedSettingLine(std::move(conditionalLine), enabled);
	}

	std::string BuildVRFpsStabilizerFadeLine(
		float fadeDuration,
		bool enabled,
		std::string_view originalLine = {})
	{
		auto fadeLine = std::format(
			"CSVRFadeToBlackDuration = {}{}",
			fadeDuration,
			GetVRFpsStabilizerInlineComment(originalLine));
		return BuildVRFpsStabilizerManagedSettingLine(std::move(fadeLine), enabled);
	}

	VRFpsStabilizerTransitionTarget ResolveVRFpsStabilizerTransitionTarget(
		const Upscaling& a_upscaling,
		const VRFpsStabilizerProfile& a_profile)
	{
		VRFpsStabilizerTransitionTarget target;
		const auto currentMethod = a_upscaling.GetConfiguredUpscaleMethodForTransition();
		target.method = a_profile.hasUpscaleMethod ?
		                    a_profile.upscaleMethod :
		                    (a_profile.hasLegacyMethodSelection ? a_upscaling.GetLegacyDLSSPreferredUpscaleMethodForAPI() : currentMethod);
		target.qualityMode = a_profile.hasQualityMode ? a_profile.qualityMode : a_upscaling.GetEffectiveUpscalingQualityMode();
		target.dlssPreset = a_profile.hasDLSSPreset ? a_profile.dlssPreset : a_upscaling.GetEffectiveDLSSPreset();

		const bool selectionChanged = target.method != currentMethod ||
		                              target.qualityMode != a_upscaling.GetEffectiveUpscalingQualityMode();
		const bool requestedRenderScaleMode = a_profile.hasRenderScaleMode ?
		                                          a_profile.renderScaleMode :
		                                      selectionChanged ?
		                                          a_upscaling.GetVRRenderScalePreferenceForSelection(target.method) :
		                                          a_upscaling.GetVRRenderScaleModePreference();
		if (a_profile.hasRenderScaleMode && requestedRenderScaleMode &&
			IsRenderScaleMethodEligible(target.method) &&
			!a_profile.hasQualityMode &&
			!IsRenderScaleQualityMode(target.qualityMode)) {
			target.qualityMode = kDefaultRenderScaleQualityMode;
		}

		const auto renderScale = VRRenderScaleModePolicy::Resolve(
			IsRenderScaleMethodEligible(target.method),
			IsRenderScaleQualityMode(target.qualityMode),
			requestedRenderScaleMode);
		target.renderScaleModePreference = renderScale.preference;
		target.renderScaleMode = renderScale.enabled;
		return target;
	}

	bool MatchesVRFpsStabilizerTransitionTarget(
		Upscaling::UpscaleMethod a_method,
		bool a_renderScaleMode,
		uint32_t a_qualityMode,
		uint32_t a_dlssPreset,
		const VRFpsStabilizerTransitionTarget& a_target)
	{
		return a_method == a_target.method &&
		       a_qualityMode == a_target.qualityMode &&
		       a_renderScaleMode == a_target.renderScaleMode &&
		       (a_target.method != Upscaling::UpscaleMethod::kDLSS || a_dlssPreset == a_target.dlssPreset);
	}

	bool HasCurrentVRRenderScaleControllerTarget(
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller,
		Upscaling::UpscaleMethod a_method,
		bool a_renderScaleMode,
		uint32_t a_qualityMode,
		uint32_t a_dlssPreset,
		std::optional<bool> a_fsr4RuntimeEnabled)
	{
		const auto matches = [&](const Upscaling::VRRenderScaleProfileSnapshot& a_profile) {
			const bool profileMatches =
				VRVendorRelatchPolicy::MatchesStabilizerControllerTarget({
					.profileValid = a_profile.valid,
					.targetEpochKnown = a_controller.targetEpoch != 0,
					.profileOwnsTargetEpoch =
						a_profile.transitionEpoch == a_controller.targetEpoch,
					.methodMatches = a_profile.method == a_method,
					.qualityMatches = a_profile.qualityMode == a_qualityMode,
					.renderScaleModeMatches =
						a_profile.renderScaleModeEnabled == a_renderScaleMode,
					.dlssPresetMatchesOrIrrelevant =
						a_method != Upscaling::UpscaleMethod::kDLSS ||
						a_profile.dlssPreset == a_dlssPreset,
				});
			const bool runtimeMatches =
				a_method != Upscaling::UpscaleMethod::kFSR ||
				!a_fsr4RuntimeEnabled.has_value() ||
				a_profile.fsr4RuntimeEnabled == a_fsr4RuntimeEnabled.value();
			return profileMatches && runtimeMatches;
		};

		return matches(a_controller.requested) ||
		       matches(a_controller.applying) ||
		       matches(a_controller.applied) ||
		       matches(a_controller.stable);
	}

	bool HasPendingVRFpsStabilizerRenderScaleIntent(const Upscaling& a_upscaling)
	{
		if (!a_upscaling.IsVRFpsStabilizerSyncActive())
			return false;

		const uint32_t queuedFrame = a_upscaling.pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire);
		if (queuedFrame == 0)
			return false;

		const bool interior = Util::IsInterior();
		const auto currentMethod = a_upscaling.GetConfiguredUpscaleMethodForTransition();
		const uint32_t qualityMode = a_upscaling.GetEffectiveUpscalingQualityMode();
		const uint64_t cacheKey =
			static_cast<uint64_t>(queuedFrame) |
			(static_cast<uint64_t>(interior ? 1u : 0u) << 32) |
			(static_cast<uint64_t>(static_cast<uint32_t>(currentMethod) & 0xFFu) << 33) |
			(static_cast<uint64_t>(qualityMode & 0xFFu) << 41);

		const auto& profiles = a_upscaling.GetVRFpsStabilizerSessionConfig();
		static thread_local uint64_t cachedKey = 0;
		static thread_local uint64_t cachedRevision = 0;
		static thread_local bool cachedRenderScaleIntent = false;
		if (cachedKey == cacheKey && cachedRevision == profiles.revision)
			return cachedRenderScaleIntent;

		const auto& profile = interior ? profiles.interior : profiles.exterior;
		const bool renderScaleIntent =
			profile.hasRenderScaleMode &&
			profile.renderScaleMode &&
			ResolveVRFpsStabilizerTransitionTarget(a_upscaling, profile)
				.renderScaleMode;

		cachedRenderScaleIntent = renderScaleIntent;
		cachedRevision = profiles.revision;
		cachedKey = cacheKey;
		return renderScaleIntent;
	}

	bool HasVRStartupRenderScaleIntent(const Upscaling& a_upscaling)
	{
		if (!globals::game::isVR)
			return false;

		if (a_upscaling.IsVRRenderScaleModeLatched())
			return true;

		return IsVRRenderScaleDesiredProfileActive(
				   a_upscaling,
				   a_upscaling.GetConfiguredUpscaleMethodForTransition()) ||
		       HasPendingVRFpsStabilizerRenderScaleIntent(a_upscaling);
	}
}

bool Upscaling::LoadVRFpsStabilizerConfig(VRFpsStabilizerConfig& a_config, std::string& a_error) const
{
	a_error.clear();
	VRFpsStabilizerConfig loadedConfig;
	std::string readError;
	TryLoadVRFpsStabilizerProfiles(loadedConfig, &readError, true);
	if (!loadedConfig.fileExists) {
		a_config = std::move(loadedConfig);
		a_error = std::format("VRFpsStabilizer.ini was not found at {}.", a_config.path.string());
		return false;
	}
	if (!loadedConfig.fileReadable) {
		a_config = std::move(loadedConfig);
		a_error = readError.empty() ?
		              std::format("VRFpsStabilizer.ini could not be read at {}.", a_config.path.string()) :
		              std::move(readError);
		return false;
	}

	auto resolveProfile = [&](VRFpsStabilizerProfile& profile) {
		const auto target = ResolveVRFpsStabilizerTransitionTarget(*this, profile);
		if (profile.hasRenderScaleMode &&
			profile.renderScaleMode &&
			profile.hasQualityMode &&
			(profile.hasUpscaleMethod || profile.hasLegacyMethodSelection) &&
			!target.renderScaleMode) {
			++profile.invalidSettingCount;
		}
		profile.upscaleMethod = target.method;
		profile.qualityMode = target.qualityMode;
		profile.dlssPreset = std::min(target.dlssPreset, kDLSSPresetF);
		profile.renderScaleMode = target.renderScaleModePreference;
		for (const auto& feature : kVRFpsStabilizerDirectFeatures) {
			if (!(profile.*(feature.hasSetting)))
				profile.*(feature.enabled) = feature.getCurrentValue();
		}
	};
	resolveProfile(loadedConfig.interior);
	resolveProfile(loadedConfig.exterior);
	if (!loadedConfig.hasFadeDuration)
		loadedConfig.fadeDuration = kVRFpsStabilizerDefaultFadeDuration;

	a_config = std::move(loadedConfig);
	return true;
}

void Upscaling::InitializeVRFpsStabilizerSessionConfig() const
{
	std::call_once(vrFpsStabilizerSessionConfigOnce, [this]() {
		TryLoadVRFpsStabilizerProfiles(vrFpsStabilizerSessionConfig);
	});
}

Upscaling::VRFpsStabilizerConfig Upscaling::GetVRFpsStabilizerSessionConfig() const
{
	InitializeVRFpsStabilizerSessionConfig();
	std::scoped_lock lock(vrFpsStabilizerSessionConfigMutex);
	return vrFpsStabilizerSessionConfig;
}

bool Upscaling::RefreshVRFpsStabilizerSessionConfig(std::string& a_error)
{
	InitializeVRFpsStabilizerSessionConfig();
	VRFpsStabilizerConfig refreshed;
	TryLoadVRFpsStabilizerProfiles(refreshed, &a_error);
	if (!refreshed.fileReadable) {
		if (a_error.empty())
			a_error = "VRFpsStabilizer.ini could not be read.";
		return false;
	}
	std::scoped_lock lock(vrFpsStabilizerSessionConfigMutex);
	refreshed.revision = vrFpsStabilizerSessionConfig.revision + 1;
	vrFpsStabilizerSessionConfig = std::move(refreshed);
	return true;
}

bool Upscaling::IsVRFpsStabilizerSyncActive() const
{
	if (!globals::game::isVR ||
		!VRFpsStabilizer::IsLoaded() ||
		IsOpenCompositeUpscalingBlocked() ||
		IsRenderDocUpscalingBlocked())
		return false;

	InitializeVRFpsStabilizerSessionConfig();
	std::scoped_lock lock(vrFpsStabilizerSessionConfigMutex);
	const auto& config = vrFpsStabilizerSessionConfig;
	return config.fileReadable &&
	       config.upscalingSwitchingEnabled &&
	       config.HasAnyUpscalingProfile();
}

bool Upscaling::SaveVRFpsStabilizerConfig(const VRFpsStabilizerConfig& a_config, std::string_view a_originalIni, std::string& a_error) const
{
	a_error.clear();
	if (a_config.path.empty()) {
		a_error = "VR FPS Stabilizer INI path is empty.";
		return false;
	}
	if (!EqualsAsciiInsensitive(a_config.path.filename().string(), "VRFpsStabilizer.ini")) {
		a_error = "Refusing to write a file that is not named VRFpsStabilizer.ini.";
		return false;
	}
	if (!std::isfinite(a_config.fadeDuration) || a_config.fadeDuration < 0.0f) {
		a_error = "Fade duration must be a finite, non-negative number.";
		return false;
	}

	const auto profileIsValid = [](const VRFpsStabilizerProfile& profile) {
		const bool renderScaleCombinationIsValid =
			!profile.renderScaleMode ||
			((profile.upscaleMethod == UpscaleMethod::kFSR || profile.upscaleMethod == UpscaleMethod::kDLSS) &&
				profile.qualityMode > 0);
		return renderScaleCombinationIsValid &&
		       profile.upscaleMethod >= UpscaleMethod::kNONE &&
		       profile.upscaleMethod <= UpscaleMethod::kDLSS &&
		       profile.qualityMode <= kQualityModeMaxIndex &&
		       profile.dlssPreset <= kDLSSPresetF;
	};
	if (!profileIsValid(a_config.interior) || !profileIsValid(a_config.exterior)) {
		a_error = "One or more profile values or Render Scale combinations are not supported by VRAPI.";
		return false;
	}

	if (a_config.upscalingSwitchingEnabled) {
		for (const auto& [name, profile] : { std::pair{ "Interior", &a_config.interior }, std::pair{ "Exterior", &a_config.exterior } }) {
			if (!IsNeuralRenderingUpscalingProfileAllowed(profile->upscaleMethod, profile->qualityMode, profile->renderScaleMode)) {
				a_error = std::format("{} profile is incompatible with NR. Choose compatible upscaling, turn NR off, or change its rendering mode.", name);
				return false;
			}
		}
	}

	std::string contents;
	if (!ReadVRFpsStabilizerIni(a_config.path, contents, a_error))
		return false;

	const bool useWindowsNewlines = contents.find("\r\n") != std::string::npos;
	const bool hadFinalNewline = !contents.empty() && contents.back() == '\n';
	std::vector<std::string> lines;
	std::istringstream stream(contents);
	std::string line;
	while (std::getline(stream, line)) {
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		lines.push_back(std::move(line));
	}

	std::vector<std::string> outputLines;
	outputLines.reserve(lines.size() + 10);
	VRFpsStabilizerIniSection currentSection = VRFpsStabilizerIniSection::Other;
	bool sawSettingsSection = false;
	bool sawConditionalSection = false;
	bool wroteFadeDuration = false;
	std::array<std::array<bool, kVRFpsStabilizerProfileSettings.size()>, 2> wroteProfileSetting{};

	const auto appendProfileSetting = [&](bool interior, VRFpsStabilizerSetting setting) {
		const auto profileIndex = interior ? 0u : 1u;
		const auto settingIndex = static_cast<size_t>(setting) - 1u;
		if (wroteProfileSetting[profileIndex][settingIndex])
			return;
		const auto& profile = interior ? a_config.interior : a_config.exterior;
		outputLines.push_back(BuildVRFpsStabilizerConditionalLine(
			interior,
			setting,
			profile,
			a_config.upscalingSwitchingEnabled));
		wroteProfileSetting[profileIndex][settingIndex] = true;
	};

	const auto finishSection = [&](VRFpsStabilizerIniSection section) {
		if (section == VRFpsStabilizerIniSection::Settings && !wroteFadeDuration) {
			outputLines.push_back(BuildVRFpsStabilizerFadeLine(
				a_config.fadeDuration,
				a_config.upscalingSwitchingEnabled));
			wroteFadeDuration = true;
		}
		if (section != VRFpsStabilizerIniSection::Conditional)
			return;

		for (const bool interior : { true, false }) {
			for (const auto setting : kVRFpsStabilizerProfileSettings)
				appendProfileSetting(interior, setting);
		}
	};

	for (const auto& sourceLine : lines) {
		VRFpsStabilizerIniSection parsedSection = VRFpsStabilizerIniSection::Other;
		if (TryParseVRFpsStabilizerSectionHeader(sourceLine, parsedSection)) {
			finishSection(currentSection);
			currentSection = parsedSection;
			if (currentSection == VRFpsStabilizerIniSection::Settings) {
				sawSettingsSection = true;
			} else if (currentSection == VRFpsStabilizerIniSection::Conditional) {
				sawConditionalSection = true;
			}
			outputLines.push_back(sourceLine);
			continue;
		}

		std::string_view managedLine = sourceLine;
		std::string_view disabledPayload;
		const bool managedDisabled = TryGetVRFpsStabilizerDisabledSettingPayload(managedLine, disabledPayload);
		if (managedDisabled)
			managedLine = disabledPayload;

		if (currentSection == VRFpsStabilizerIniSection::Settings && IsVRFpsStabilizerFadeSetting(managedLine)) {
			outputLines.push_back(BuildVRFpsStabilizerFadeLine(
				a_config.fadeDuration,
				a_config.upscalingSwitchingEnabled,
				managedLine));
			wroteFadeDuration = true;
			continue;
		}

		VRFpsStabilizerParsedSetting parsedSetting;
		if (currentSection == VRFpsStabilizerIniSection::Conditional &&
			TryParseVRFpsStabilizerConditionalSetting(managedLine, parsedSetting)) {
			const auto profileIndex = parsedSetting.interior ? 0u : 1u;
			const auto settingIndex = static_cast<size_t>(parsedSetting.setting) - 1u;
			const auto& profile = parsedSetting.interior ? a_config.interior : a_config.exterior;
			outputLines.push_back(BuildVRFpsStabilizerConditionalLine(
				parsedSetting.interior,
				parsedSetting.setting,
				profile,
				a_config.upscalingSwitchingEnabled,
				managedLine));
			wroteProfileSetting[profileIndex][settingIndex] = true;
			continue;
		}

		outputLines.push_back(sourceLine);
	}
	finishSection(currentSection);

	const auto appendSectionSpacing = [&]() {
		if (!outputLines.empty() && !outputLines.back().empty())
			outputLines.emplace_back();
	};
	if (!sawSettingsSection) {
		appendSectionSpacing();
		outputLines.emplace_back("[Settings]");
		outputLines.push_back(BuildVRFpsStabilizerFadeLine(
			a_config.fadeDuration,
			a_config.upscalingSwitchingEnabled));
		wroteFadeDuration = true;
	}
	if (!sawConditionalSection) {
		appendSectionSpacing();
		outputLines.emplace_back("[Conditional]");
		for (const bool interior : { true, false }) {
			for (const auto setting : kVRFpsStabilizerProfileSettings) {
				appendProfileSetting(interior, setting);
			}
		}
	}

	const std::string_view newline = useWindowsNewlines ? "\r\n" : "\n";
	std::ostringstream output;
	for (size_t index = 0; index < outputLines.size(); ++index) {
		output << outputLines[index];
		if (index + 1 < outputLines.size() || hadFinalNewline)
			output << newline;
	}
	const std::string outputContents = output.str();
	VRFpsStabilizer::IniDocument document{ std::string(a_originalIni), outputContents };
	return VRFpsStabilizer::Save(VRFpsStabilizer::ConfigFile::Main, document, a_error);
}
