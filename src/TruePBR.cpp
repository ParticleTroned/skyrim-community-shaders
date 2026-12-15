#include "TruePBR.h"
#include "Features/SnowCover.h"
#include "Menu/SettingsPage.h"
#include "Utils/TexturePath.h"

#include "TruePBR/BSLightingShaderMaterialPBR.h"
#include "TruePBR/BSLightingShaderMaterialPBRLandscape.h"

#include "Features/DetailMaps.h"
#include "Features/GrassLighting.h"
#include "Features/InteriorSun.h"
#include "Features/TerrainBlending.h"
#include "Features/TerrainSeams.h"
#include "Features/Upscaling.h"
#include "Hooks.h"
#include "ShaderCache.h"
#include "State.h"
#include "Util.h"
#include "Utils/FileSystem.h"
#include "Utils/Finite.h"
#include "Utils/Game.h"
#include "Utils/StringUtils.h"
#include "Utils/UI.h"

#include <RE/N/NiFloatsExtraData.h>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <system_error>
#include <vector>

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	GlintParameters,
	enabled,
	screenSpaceScale,
	logMicrofacetDensity,
	microfacetRoughness,
	densityRandomization);

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	TruePBR::PBRTextureSetData,
	roughnessScale,
	displacementScale,
	specularLevel,
	subsurfaceColor,
	subsurfaceOpacity,
	subsurfaceBalance,
	thinSurfaceSpecularWeight,
	thinSurfaceBackSpecularWeight,
	thinSurfaceBackRoughnessScale,
	coatColor,
	coatStrength,
	coatRoughness,
	coatSpecularLevel,
	innerLayerDisplacementOffset,
	fuzzColor,
	fuzzWeight,
	fuzzRoughness,
	fuzzRoughnessTexture,
	glintParameters);

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	TruePBR::PBRMaterialObjectData,
	baseColorScale,
	roughness,
	specularLevel,
	glintParameters);

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	TruePBR::Settings,
	Enabled,
	GrassEnabled,
	VertexAOStrength);

// Vanilla SetupMaterial reads field offsets for a different material layout
// than BSLightingShaderMaterialPBR has -- falling through to it for a
// mislinked material crashes (EXCEPTION_ACCESS_VIOLATION).
static bool PBRMaterialHasRequiredTextures(RE::BSLightingShaderMaterialBase const* material)
{
	auto* pbrMaterial = static_cast<const BSLightingShaderMaterialPBR*>(material);
	return pbrMaterial->diffuseTexture && pbrMaterial->normalTexture && pbrMaterial->rmaosTexture;
}

// SetupMaterial runs every draw of every visible instance; without this, a
// persistently-visible mislinked material would log every frame.
static void WarnMissingPBRTexturesOnce(const std::string& inputFilePath)
{
	static std::mutex warningMutex;
	static std::unordered_set<std::string> warned;
	const std::scoped_lock lock(warningMutex);
	if (warned.insert(inputFilePath).second) {
		logger::warn("[TruePBR] {} missing required PBR texture(s); using neutral textures for this draw", inputFilePath);
	}
}

// Decal creation re-probes the same invalid texture set every time a matching
// decal spawns; without this, one bad texture set would log once per decal.
static void WarnInvalidPBRDecalTextureSetOnce(const RE::BGSTextureSet* textureSet)
{
	const std::string_view formEditorID = textureSet->GetFormEditorID();
	const auto warningKey = !formEditorID.empty() ? std::string(formEditorID) : fmt::format("form {:08X}", textureSet->GetFormID());

	static std::mutex warningMutex;
	static std::unordered_set<std::string> warned;
	const std::scoped_lock lock(warningMutex);
	if (warned.insert(warningKey).second) {
		logger::warn("[TruePBR] {} missing required PBR texture(s); keeping the vanilla decal material", warningKey);
	}
}

static void WarnInvalidPBRRenderTargetOnce(const std::string& inputFilePath, std::int32_t renderTargetIndex)
{
	static std::mutex warningMutex;
	static std::unordered_set<std::string> warned;
	const auto warningKey = inputFilePath + '#' + std::to_string(renderTargetIndex);
	const std::scoped_lock lock(warningMutex);
	if (warned.insert(warningKey).second) {
		logger::warn("[TruePBR] {} has invalid diffuse render-target index {}; using its diffuse texture instead", inputFilePath, renderTargetIndex);
	}
}

namespace PNState
{
	/** @brief Loads record configs in filename order, isolating unconvertible names. */
	void ReadPBRRecordConfigs(const std::string& rootPath, std::function<bool(const std::string&, const json&)> recordReader, bool enableVerboseJsonLogging)
	{
		std::error_code ec;
		const bool rootExists = std::filesystem::exists(rootPath, ec);
		if (ec) {
			logger::error("[TruePBR] could not access {}: {}", rootPath, ec.message());
			return;
		}
		if (rootExists) {
			bool anyFailed = false;
			std::vector<std::string> configs;
			for (std::filesystem::directory_iterator it(rootPath, ec), end; !ec && it != end; it.increment(ec)) {
				const auto& path = it->path();
				if (path.extension() != ".json")
					continue;
				try {
					configs.push_back(path.string());
				} catch (const std::system_error&) {
					anyFailed = true;
					// Invalid UTF-16 names can also prevent UTF-8 diagnostic conversion.
					try {
						logger::warn("[TruePBR] skipping {}: its name is outside the system code page", Util::PathToUtf8(path));
					} catch (const std::system_error&) {
						logger::warn("[TruePBR] skipping a config whose name cannot be converted to text");
					}
				}
			}
			if (ec) {
				logger::error("[TruePBR] could not list {}: {}", rootPath, ec.message());
				anyFailed = true;
			}
			std::ranges::sort(configs);

			if (configs.empty()) {
				if (!anyFailed)
					logger::warn("[TruePBR] no .json files were found within the {} folder, aborting...", rootPath);
				return;
			}

			if (enableVerboseJsonLogging) {
				logger::info("[TruePBR] {} matching jsons found", configs.size());
			}

			for (auto& path : configs) {
				if (enableVerboseJsonLogging) {
					logger::info("[TruePBR] loading json : {}", path);
				}

				std::ifstream fileStream(path);
				if (!fileStream.is_open()) {
					logger::error("[TruePBR] failed to read {}", path);
					anyFailed = true;
					continue;
				}

				json config;
				try {
					fileStream >> config;
				} catch (const nlohmann::json::parse_error& e) {
					logger::error("[TruePBR] failed to parse {} : {}", path, e.what());
					anyFailed = true;
					continue;
				}

				const auto editorId = std::filesystem::path(path).stem().string();
				if (!recordReader(editorId, config)) {
					anyFailed = true;
				}
			}

			if (!enableVerboseJsonLogging && !anyFailed) {
				logger::info("[TruePBR] All .jsons loaded successfully.");
			}
		}
	}

	bool SavePBRRecordConfig(const std::string& rootPath, const std::string& editorId, const json& config, std::string& error)
	{
		try {
			const std::filesystem::path name(editorId);
			if (name.empty() || name != name.filename() || name == "." || name == "..")
				throw std::runtime_error("Material name is not a valid filename.");
			std::filesystem::create_directories(rootPath);
			const auto outputPath = std::filesystem::path(rootPath) / (editorId + ".json");
			if (!Util::FileHelpers::WriteTextFileAtomic(outputPath, config.dump(4), error))
				throw std::runtime_error(error);
			error = "Material overrides saved.";
			return true;
		} catch (const std::exception& e) {
			error = std::format("Could not save material overrides: {}", e.what());
			logger::error("[TruePBR] {}", error);
			return false;
		}
	}
}

void SetupPBRLandscapeTextureParameters(BSLightingShaderMaterialPBRLandscape& material, const TruePBR::PBRTextureSetData& textureSetData, uint32_t textureIndex);

namespace
{
	// CommonLibSSE-NG models BSLightingShaderProperty as 0x160 bytes, but the
	// Skyrim VR constructor initializes runtime fields through offset 0x170.
	// Reserve the complete 0x178-byte VR object anywhere CS manually invokes
	// BSLightingShaderProperty::Ctor; otherwise the constructor writes beyond
	// the allocation and corrupts the following heap block.
	constexpr std::size_t kVRBSLightingShaderPropertySize = 0x178;
	static_assert(kVRBSLightingShaderPropertySize >= sizeof(RE::BSLightingShaderProperty));

	std::size_t GetBSLightingShaderPropertyAllocationSize() noexcept
	{
		return REL::Module::IsVR() ?
		           kVRBSLightingShaderPropertySize :
		           sizeof(RE::BSLightingShaderProperty);
	}

	bool DrawEnabledCheckbox(TruePBR::Settings& a_settings)
	{
		bool enabled = a_settings.Enabled != 0;
		if (Util::Widgets::Checkbox("Enabled", &enabled))
			a_settings.Enabled = enabled ? 1u : 0u;
		return enabled;
	}

	void DrawGrassCheckbox(TruePBR::Settings& settings)
	{
		bool enabled = settings.GrassEnabled != 0;
		if (Util::Widgets::Checkbox("PBR Grass", &enabled))
			settings.GrassEnabled = enabled ? 1u : 0u;
		if (auto tooltip = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Use authored PBR grass materials for more natural lighting and highlights. Requires Grass Lighting. Ordinary grass stays unchanged. Applies immediately.");
	}

	void DrawPBRMetalSliders()
	{
		Util::Widgets::SliderFloat("PBR Metal Reflection", &globals::state->pbrMetalReflectionScale, 0.0f, 2.0f, "%.2f");
		if (ImGui::IsItemHovered()) {
			ImGui::SetTooltip("Scale broad TruePBR metal reflections: 1.0 = default; lower reduces reflectivity, higher strengthens it. Non-PBR shading stays unchanged.");
		}
		Util::Widgets::SliderFloat("PBR Metal Highlight", &globals::state->pbrMetalHighlightScale, 0.0f, 2.0f, "%.2f");
		if (ImGui::IsItemHovered()) {
			ImGui::SetTooltip("Scale focused direct-light highlights on TruePBR metals. Reduce bright hotspots while keeping broad reflections.");
		}
	}

	bool DrawGlintSettings(GlintParameters& a_settings, const char* a_enabledLabel)
	{
		if (!ImGui::TreeNodeEx("Glint"))
			return false;
		const SKSE::stl::scope_exit closeTree([] { ImGui::TreePop(); });
		bool edited = Util::Widgets::Checkbox(a_enabledLabel, &a_settings.enabled);
		Util::AddTooltip("Adds tiny sparkling highlights to the selected surface. Off keeps its ordinary shine. Extra sparkles add rendering work.");
		if (a_settings.enabled) {
			edited |= Util::Widgets::SliderFloat("Sparkle smoothing", &a_settings.screenSpaceScale, 1.f, 3.f, "%.3f");
			Util::AddTooltip("Smooths fine sparkle detail. Higher values blend tiny flashes together more strongly.");
			edited |= Util::Widgets::SliderFloat("Sparkle density", &a_settings.logMicrofacetDensity, 1.f, 40.f, "%.3f");
			Util::AddTooltip("Density of tiny reflections. Higher values give finer, denser sparkle; lower values give more isolated flashes.");
			edited |= Util::Widgets::SliderFloat("Sparkle softness", &a_settings.microfacetRoughness, .005f, .3f, "%.3f");
			Util::AddTooltip("Softness of sparkling highlights. Higher values broaden them.");
			edited |= Util::Widgets::SliderFloat("Sparkle variation", &a_settings.densityRandomization, 0.f, 5.f, "%.3f");
			Util::AddTooltip("Variation between sparkling patches. Higher values make the pattern less uniform.");
		}
		return edited;
	}
}

void TruePBR::DrawSettings()
{
	static MenuUI::ActionFeedback feedback;
	MenuUI::SettingsPage page("TruePBR", {
											 { "look", "Look", "Choose the shared material appearance first." },
											 { "textures", "Textures", "Refine individual texture materials." },
											 { "objects", "Objects", "Refine the material appearance of selected objects." },
											 { "diagnostics", "Diagnostics", "Inspect material loading and diagnostic controls." },
										 });

	const bool enabled = settings.Enabled != 0;
	ImGui::BeginDisabled(!enabled);
	if (page.Is("look")) {
		{
			DrawPBRMetalSliders();
			DrawGrassCheckbox(settings);
			Util::Widgets::SliderFloat("Vertex AO Strength", &settings.VertexAOStrength, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			Util::AddTooltip("Strength of shadowing built into compatible models. Lower values lighten these shaded details; 1 keeps the full authored shadowing.");
		}
	}
	if (page.Is("textures")) {
		if (Util::SearchableCombo("Texture Set", selectedPbrTextureSetName, pbrTextureSets)) {
			selectedPbrTextureSet = &pbrTextureSets[selectedPbrTextureSetName];
		}

		if (pbrTextureSets.empty())
			MenuUI::DetailNote("No authored PBR texture sets have been loaded. Load a scene using PBR materials to edit them here.");
		if (selectedPbrTextureSet != nullptr) {
			bool wasEdited = false;
			if (Util::Widgets::SliderFloat("Displacement Scale", &selectedPbrTextureSet->displacementScale, 0.f, 3.f, "%.3f")) {
				wasEdited = true;
			}
			Util::AddTooltip("Depth of raised and recessed texture detail. Higher values make the surface relief stronger.");
			if (Util::Widgets::SliderFloat("Roughness Scale", &selectedPbrTextureSet->roughnessScale, 0.f, 3.f, "%.3f")) {
				wasEdited = true;
			}
			Util::AddTooltip("Scales how dull the selected surface looks. Higher values soften reflections; lower values sharpen them.");
			if (Util::Widgets::SliderFloat("Specular Level", &selectedPbrTextureSet->specularLevel, 0.f, 3.f, "%.3f")) {
				wasEdited = true;
			}
			Util::AddTooltip("Strength of highlights on the selected surface. Higher values make it shinier.");
			if (ImGui::TreeNodeEx("Subsurface")) {
				if (Util::Widgets::ColorEdit3("Subsurface Color", &selectedPbrTextureSet->subsurfaceColor.red)) {
					wasEdited = true;
				}
				Util::AddTooltip("Color of light passing through the selected material, such as leaves or skin.");
				if (Util::Widgets::SliderFloat("Subsurface Opacity", &selectedPbrTextureSet->subsurfaceOpacity, 0.f, 1.f, "%.3f")) {
					wasEdited = true;
				}
				Util::AddTooltip("How strongly the selected material blocks transmitted light. Higher values make it less translucent.");

				ImGui::TreePop();
			}
			if (ImGui::TreeNodeEx("Coat")) {
				if (Util::Widgets::ColorEdit3("Coat Color", &selectedPbrTextureSet->coatColor.red)) {
					wasEdited = true;
				}
				Util::AddTooltip("Tint of the outer coating on the selected material.");
				if (Util::Widgets::SliderFloat("Coat Strength", &selectedPbrTextureSet->coatStrength, 0.f, 1.f, "%.3f")) {
					wasEdited = true;
				}
				Util::AddTooltip("How strongly the outer coating affects the surface. 0 removes the coating contribution.");
				if (Util::Widgets::SliderFloat("Coat Roughness", &selectedPbrTextureSet->coatRoughness, 0.f, 1.f, "%.3f")) {
					wasEdited = true;
				}
				Util::AddTooltip("Softness of reflections from the outer coating. Higher values make it duller.");
				if (Util::Widgets::SliderFloat("Coat Specular Level", &selectedPbrTextureSet->coatSpecularLevel, 0.f, 1.f, "%.3f")) {
					wasEdited = true;
				}
				Util::AddTooltip("Brightness of shine from the outer coating. Higher values make it shinier.");
				if (Util::Widgets::SliderFloat("Inner Layer Displacement Offset", &selectedPbrTextureSet->innerLayerDisplacementOffset, 0.f, 3.f, "%.3f")) {
					wasEdited = true;
				}
				Util::AddTooltip("Shifts the apparent depth of the inner layer relative to its outer coating.");
				ImGui::TreePop();
			}
			wasEdited |= DrawGlintSettings(selectedPbrTextureSet->glintParameters, "Sparkles on selected texture");
			if (wasEdited) {
				BSLightingShaderMaterialPBR::All.ForEach([&](auto* material, const auto& extensions) {
					if (extensions.textureSetData == selectedPbrTextureSet) {
						material->ApplyTextureSetData(*extensions.textureSetData);
					}
				});
				BSLightingShaderMaterialPBRLandscape::All.ForEach([&](auto* material, const auto& textureSets) {
					for (uint32_t textureSetIndex = 0; textureSetIndex < BSLightingShaderMaterialPBRLandscape::NumTiles; ++textureSetIndex) {
						if (textureSets[textureSetIndex] == selectedPbrTextureSet) {
							SetupPBRLandscapeTextureParameters(*material, *textureSets[textureSetIndex], textureSetIndex);
						}
					}
				});
			}
			if (selectedPbrTextureSet != nullptr) {
				if (ImGui::Button("Save texture set")) {
					feedback.error = !PNState::SavePBRRecordConfig("Data\\PBRTextureSets", selectedPbrTextureSetName, *selectedPbrTextureSet, feedback.message);
				}
			}
		}
	}

	if (page.Is("objects")) {
		if (Util::SearchableCombo("Material Object", selectedPbrMaterialObjectName, pbrMaterialObjects)) {
			selectedPbrMaterialObject = &pbrMaterialObjects[selectedPbrMaterialObjectName];
		}

		if (pbrMaterialObjects.empty())
			MenuUI::DetailNote("No authored PBR material objects have been loaded. Load a scene using PBR materials to edit them here.");
		if (selectedPbrMaterialObject != nullptr) {
			bool wasEdited = false;
			if (ImGui::TreeNodeEx("Base Color Scale")) {
				if (ImGui::Button("Reset to 1.0##BaseColorScale")) {
					selectedPbrMaterialObject->baseColorScale = { 1.f, 1.f, 1.f };
					wasEdited = true;
				}

				{
					ImGui::PushID("BaseColorScale");
					const auto restoreId = SKSE::stl::scope_exit([] { ImGui::PopID(); });
					for (int channel = 0; channel < 3; ++channel) {
						constexpr const char* names[] = { "Red", "Green", "Blue" };
						wasEdited |= Util::Widgets::SliderFloat(names[channel], &selectedPbrMaterialObject->baseColorScale[channel], 0.f, 10.f, "%.3f");
					}
				}
				ImGui::TreePop();
			}
			if (Util::Widgets::SliderFloat("Roughness", &selectedPbrMaterialObject->roughness, 0.f, 1.f, "%.3f")) {
				wasEdited = true;
			}
			Util::AddTooltip("Softness of reflections on the selected material. Higher values make it duller; lower values make it shinier.");
			if (Util::Widgets::SliderFloat("Specular Level", &selectedPbrMaterialObject->specularLevel, 0.f, 1.f, "%.3f")) {
				wasEdited = true;
			}
			Util::AddTooltip("Strength of highlights on the selected surface. Higher values make it shinier.");
			wasEdited |= DrawGlintSettings(selectedPbrMaterialObject->glintParameters, "Sparkles on selected material");
			if (wasEdited) {
				BSLightingShaderMaterialPBR::All.ForEach([&](auto* material, const auto& extensions) {
					if (extensions.materialObjectData == selectedPbrMaterialObject) {
						material->ApplyMaterialObjectData(*extensions.materialObjectData);
					}
				});
			}
			if (selectedPbrMaterialObject != nullptr) {
				if (ImGui::Button("Save material object")) {
					feedback.error = !PNState::SavePBRRecordConfig("Data\\PBRMaterialObjects", selectedPbrMaterialObjectName, *selectedPbrMaterialObject, feedback.message);
				}
			}
		}
	}

	ImGui::EndDisabled();
	if (page.Is("textures") || page.Is("objects"))
		feedback.Draw();

	if (page.Is("diagnostics")) {
		Util::Widgets::Checkbox("Enable verbose JSON logging", &enableVerboseJsonLogging);
	}
}

void TruePBR::DrawPerformanceSettings(bool)
{
	DrawEnabledCheckbox(settings);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(
			"Disabling bypasses True PBR material shading. The cost difference depends on visible PBR content.");
	}
	DrawGrassCheckbox(settings);
}

json TruePBR::CapturePerformanceSettingsState() const
{
	return {
		{ "Enabled", settings.Enabled != 0 },
		{ "GrassEnabled", settings.GrassEnabled != 0 }
	};
}

void TruePBR::SaveSettings(json& o_json)
{
	o_json = settings;
}

void TruePBR::LoadSettings(json& o_json)
{
	auto loadedSettings = o_json.get<Settings>();
	loadedSettings.Enabled = loadedSettings.Enabled ? 1u : 0u;
	loadedSettings.GrassEnabled = loadedSettings.GrassEnabled ? 1u : 0u;
	loadedSettings.VertexAOStrength = Util::ClampFinite(loadedSettings.VertexAOStrength, 0.0f, 1.0f, Settings{}.VertexAOStrength);
	settings = loadedSettings;
}

void TruePBR::SetupResources()
{
	SetupTextureSetData();
	SetupMaterialObjectData();
}

void TruePBR::RestoreDefaultSettings()
{
	settings = {};
	enableVerboseJsonLogging = false;

	if (!globals::state) {
		return;
	}

	globals::state->pbrMetalReflectionScale = State::kDefaultPbrMetalReflectionScale;
	globals::state->pbrMetalHighlightScale = State::kDefaultPbrMetalHighlightScale;
}

void TruePBR::Prepass()
{
	SetupDefaultPBRLandTextureSet();
	if (!settings.Enabled)
		return;

	auto context = globals::d3d::context;
	if (!glintsNoiseTexture)
		SetupGlintsTexture();
	ID3D11ShaderResourceView* srv = glintsNoiseTexture->srv.get();
	context->PSSetShaderResources(20, 1, &srv);
}

void TruePBR::SetupGlintsTexture()
{
	constexpr uint noiseTexSize = 128;

	D3D11_TEXTURE2D_DESC tex_desc{
		.Width = noiseTexSize,
		.Height = noiseTexSize,
		.MipLevels = 1,
		.ArraySize = 1,
		.Format = DXGI_FORMAT_R32G32B32A32_FLOAT,
		.SampleDesc = { .Count = 1, .Quality = 0 },
		.Usage = D3D11_USAGE_DEFAULT,
		.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
		.CPUAccessFlags = 0,
		.MiscFlags = 0
	};
	D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {
		.Format = tex_desc.Format,
		.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
		.Texture2D = {
			.MostDetailedMip = 0,
			.MipLevels = 1 }
	};
	D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {
		.Format = tex_desc.Format,
		.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
		.Texture2D = { .MipSlice = 0 }
	};

	glintsNoiseTexture = eastl::make_unique<Texture2D>(tex_desc, "TruePBR::GlintsNoise");
	glintsNoiseTexture->CreateSRV(srv_desc);
	glintsNoiseTexture->CreateUAV(uav_desc);

	// Compile
	auto noiseGenProgram = reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\Common\\Glints\\noisegen.cs.hlsl", {}, "cs_5_0"));
	if (!noiseGenProgram) {
		logger::error("Failed to compile glints noise generation shader!");
		return;
	}

	// Generate the noise
	{
		auto context = globals::d3d::context;

		struct OldState
		{
			ID3D11ComputeShader* shader;
			ID3D11UnorderedAccessView* uav[1];
			ID3D11ClassInstance* instance;
			UINT numInstances;
		};

		OldState newer{}, old{};
		context->CSGetShader(&old.shader, &old.instance, &old.numInstances);
		context->CSGetUnorderedAccessViews(0, ARRAYSIZE(old.uav), old.uav);

		{
			newer.uav[0] = glintsNoiseTexture->uav.get();
			context->CSSetShader(noiseGenProgram, nullptr, 0);
			context->CSSetUnorderedAccessViews(0, ARRAYSIZE(newer.uav), newer.uav, nullptr);
			context->Dispatch((noiseTexSize + 31) >> 5, (noiseTexSize + 31) >> 5, 1);
		}

		context->CSSetShader(old.shader, &old.instance, old.numInstances);
		context->CSSetUnorderedAccessViews(0, ARRAYSIZE(old.uav), old.uav, nullptr);

		// Release COM objects to prevent memory leaks
		if (old.shader)
			old.shader->Release();
		for (auto& uav : old.uav) {
			if (uav)
				uav->Release();
		}
	}

	noiseGenProgram->Release();
}

void TruePBR::SetupTextureSetData()
{
	if (enableVerboseJsonLogging) {
		logger::info("[TruePBR] loading PBR texture set configs");
	}

	pbrTextureSets.clear();

	PNState::ReadPBRRecordConfigs("Data\\PBRTextureSets", [this](const std::string& editorId, const json& config) {
		try {
			pbrTextureSets.insert_or_assign(editorId, config);
			return true;
		} catch (const std::exception& e) {
			logger::error("Failed to deserialize config for {}: {}.", editorId, e.what());
			return false;
		} }, enableVerboseJsonLogging);
}

void TruePBR::ReloadTextureSetData()
{
	if (enableVerboseJsonLogging) {
		logger::info("[TruePBR] reloading PBR texture set configs");
	}

	PNState::ReadPBRRecordConfigs("Data\\PBRTextureSets", [this](const std::string& editorId, const json& config) {
		try {
			if (auto it = pbrTextureSets.find(editorId); it != pbrTextureSets.cend()) {
				it->second = config;
			}
			return true;
		} catch (const std::exception& e) {
			logger::error("Failed to deserialize config for {}: {}.", editorId, e.what());
			return false;
		} }, enableVerboseJsonLogging);

	BSLightingShaderMaterialPBR::All.ForEach([](auto* material, const auto& extensions) {
		if (extensions.textureSetData)
			material->ApplyTextureSetData(*extensions.textureSetData);
	});

	BSLightingShaderMaterialPBRLandscape::All.ForEach([](auto* material, const auto& textureSets) {
		for (uint32_t textureSetIndex = 0; textureSetIndex < BSLightingShaderMaterialPBRLandscape::NumTiles; ++textureSetIndex) {
			if (const auto* textureSetData = textureSets[textureSetIndex]) {
				SetupPBRLandscapeTextureParameters(*material, *textureSetData, textureSetIndex);
			}
		}
	});
}

TruePBR::PBRTextureSetData* TruePBR::GetPBRTextureSetData(const RE::TESForm* textureSet)
{
	if (textureSet == nullptr) {
		return nullptr;
	}

	auto it = pbrTextureSets.find(textureSet->GetFormEditorID());
	if (it == pbrTextureSets.end()) {
		return nullptr;
	}
	return &it->second;
}

bool TruePBR::IsPBRTextureSet(const RE::TESForm* textureSet)
{
	return GetPBRTextureSetData(textureSet) != nullptr;
}

void TruePBR::SetupMaterialObjectData()
{
	if (enableVerboseJsonLogging) {
		logger::info("[TruePBR] loading PBR material object configs");
	}

	pbrMaterialObjects.clear();

	PNState::ReadPBRRecordConfigs("Data\\PBRMaterialObjects", [this](const std::string& editorId, const json& config) {
		try {
			pbrMaterialObjects.insert_or_assign(editorId, config);
			return true;
		} catch (const std::exception& e) {
			logger::error("Failed to deserialize config for {}: {}.", editorId, e.what());
			return false;
		} }, enableVerboseJsonLogging);
}

TruePBR::PBRMaterialObjectData* TruePBR::GetPBRMaterialObjectData(const RE::TESForm* materialObject)
{
	if (materialObject == nullptr) {
		return nullptr;
	}

	auto it = pbrMaterialObjects.find(materialObject->GetFormEditorID());
	if (it == pbrMaterialObjects.end()) {
		return nullptr;
	}
	return &it->second;
}

bool TruePBR::IsPBRMaterialObject(const RE::TESForm* materialObject)
{
	return GetPBRMaterialObjectData(materialObject) != nullptr;
}

namespace Permutations
{
	template <typename RangeType>
	std::unordered_set<uint32_t> GenerateFlagPermutations(const RangeType& flags, uint32_t constantFlags)
	{
		std::vector<uint32_t> flagValues;
		std::ranges::transform(flags, std::back_inserter(flagValues), [](auto flag) { return static_cast<uint32_t>(flag); });
		const uint32_t size = static_cast<uint32_t>(flagValues.size());

		std::unordered_set<uint32_t> result;
		for (uint32_t mask = 0; mask < (1u << size); ++mask) {
			uint32_t flag = constantFlags;
			for (size_t index = 0; index < size; ++index) {
				if (mask & (1 << index)) {
					flag |= flagValues[index];
				}
			}
			result.insert(flag);
		}

		return result;
	}

	uint32_t GetLightingShaderDescriptor(SIE::ShaderCache::LightingShaderTechniques technique, uint32_t flags)
	{
		return ((static_cast<uint32_t>(technique) & 0x3F) << 24) | flags;
	}

	void AddLightingShaderDescriptors(SIE::ShaderCache::LightingShaderTechniques technique, const std::unordered_set<uint32_t>& flags, std::unordered_set<uint32_t>& result)
	{
		for (uint32_t flag : flags) {
			result.insert(GetLightingShaderDescriptor(technique, flag));
		}
	}

	std::unordered_set<uint32_t> GeneratePBRLightingPixelPermutations(bool landscapeSeams)
	{
		using enum SIE::ShaderCache::LightingShaderFlags;

		constexpr std::array defaultFlags{ Deferred, AnisoLighting, Skinned, DoAlphaTest };
		constexpr std::array projectedUvFlags{ Deferred, AnisoLighting, DoAlphaTest, Snow };
		constexpr std::array lodObjectsFlags{ Deferred, WorldMap, DoAlphaTest, ProjectedUV };
		constexpr std::array treeFlags{ Deferred, AnisoLighting, Skinned, DoAlphaTest };
		constexpr std::array landFlags{ Deferred, AnisoLighting };

		constexpr uint32_t defaultConstantFlags = static_cast<uint32_t>(TruePbr) | static_cast<uint32_t>(VC);
		constexpr uint32_t projectedUvConstantFlags = static_cast<uint32_t>(TruePbr) | static_cast<uint32_t>(VC) | static_cast<uint32_t>(ProjectedUV);

		const std::unordered_set<uint32_t> defaultFlagValues = GenerateFlagPermutations(defaultFlags, defaultConstantFlags);
		const std::unordered_set<uint32_t> projectedUvFlagValues = GenerateFlagPermutations(projectedUvFlags, projectedUvConstantFlags);
		const std::unordered_set<uint32_t> lodObjectsFlagValues = GenerateFlagPermutations(lodObjectsFlags, defaultConstantFlags);
		const std::unordered_set<uint32_t> treeFlagValues = GenerateFlagPermutations(treeFlags, defaultConstantFlags);
		std::unordered_set<uint32_t> landFlagValues = GenerateFlagPermutations(landFlags, defaultConstantFlags);
		if (landscapeSeams) {
			const auto seamFlagValues = GenerateFlagPermutations(landFlags, defaultConstantFlags | static_cast<uint32_t>(LandscapeSeams));
			landFlagValues.insert(seamFlagValues.begin(), seamFlagValues.end());
		}

		std::unordered_set<uint32_t> result;
		AddLightingShaderDescriptors(SIE::ShaderCache::LightingShaderTechniques::None, defaultFlagValues, result);
		AddLightingShaderDescriptors(SIE::ShaderCache::LightingShaderTechniques::None, projectedUvFlagValues, result);
		AddLightingShaderDescriptors(SIE::ShaderCache::LightingShaderTechniques::LODObjects, lodObjectsFlagValues, result);
		AddLightingShaderDescriptors(SIE::ShaderCache::LightingShaderTechniques::LODObjectHD, lodObjectsFlagValues, result);
		AddLightingShaderDescriptors(SIE::ShaderCache::LightingShaderTechniques::TreeAnim, treeFlagValues, result);
		AddLightingShaderDescriptors(SIE::ShaderCache::LightingShaderTechniques::MTLand, landFlagValues, result);
		AddLightingShaderDescriptors(SIE::ShaderCache::LightingShaderTechniques::MTLandLODBlend, landFlagValues, result);
		return result;
	}

	std::unordered_set<uint32_t> GeneratePBRUtilityPixelPermutations()
	{
		using enum SIE::ShaderCache::UtilityShaderFlags;
		constexpr std::array flags{ Vc, AlphaTest, TreeAnim };
		constexpr uint32_t constantFlags = static_cast<uint32_t>(Texture) |
		                                   static_cast<uint32_t>(RenderBaseTexture) |
		                                   static_cast<uint32_t>(TruePbr);
		return GenerateFlagPermutations(flags, constantFlags);
	}
}

void TruePBR::GenerateShaderPermutations(RE::BSShader* shader)
{
	auto state = globals::state;
	auto shaderCache = globals::shaderCache;
	if (shader->shaderType == RE::BSShader::Type::Lighting) {
		const bool categories = globals::features::upscaling.NeedsCharacterCategoryShaders();
		const bool detailMaps = globals::features::detailMaps.ShouldPrecompileShaders();
		const auto& terrain = globals::features::terrainBlending;
		// Seam runtime activation happens after startup prewarming, so use the configured state here.
		const bool landscapeSeams = loaded && settings.Enabled && terrain.loaded && terrain.settings.Enabled && terrain.settings.LandscapeSeams;
		auto pixelPermutations = Permutations::GeneratePBRLightingPixelPermutations(landscapeSeams);
		if (landscapeSeams) {
			constexpr auto seamsFlag = static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::LandscapeSeams);
			constexpr auto deferredFlag = static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::Deferred);
			for (const auto& entry : shader->pixelShaders) {
				const auto type = static_cast<SIE::ShaderCache::LightingShaderTechniques>((entry->id >> 24) & 0x3F);
				if (type != SIE::ShaderCache::LightingShaderTechniques::MTLand && type != SIE::ShaderCache::LightingShaderTechniques::MTLandLODBlend)
					continue;

				pixelPermutations.insert(entry->id | seamsFlag);
				pixelPermutations.insert(entry->id | seamsFlag | deferredFlag);
			}
		}
		for (auto descriptor : pixelPermutations) {
			auto vertexShaderDesriptor = descriptor;
			auto pixelShaderDescriptor = descriptor;
			state->ModifyShaderLookup(*shader, vertexShaderDesriptor, pixelShaderDescriptor);
			if (pixelShaderDescriptor & static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::Deferred))
				shaderCache->PrewarmDeferredPixelShaders(*shader, pixelShaderDescriptor, categories, true);
			else
				std::ignore = shaderCache->GetPixelShader(*shader, pixelShaderDescriptor, SIE::ShaderCache::PixelShaderLookup::Precompile);
			// PBR descriptors are generated separately from the engine's shader table.
			if (detailMaps && DetailMapsPolicy::IsEligible(pixelShaderDescriptor, true))
				shaderCache->PrewarmDeferredPixelShaders(*shader, pixelShaderDescriptor | DetailMapsPolicy::ShaderFlag,
					categories && (pixelShaderDescriptor & static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::Deferred)), true);
		}
	} else if (shader->shaderType == RE::BSShader::Type::Utility) {
		for (auto descriptor : Permutations::GeneratePBRUtilityPixelPermutations())
			std::ignore = shaderCache->GetPixelShader(*shader, descriptor, SIE::ShaderCache::PixelShaderLookup::Precompile);
	}
}

struct ExtendedRendererState
{
	static constexpr uint32_t NumPSTextures = 12;
	static constexpr uint32_t FirstPSTexture = 80;

	uint32_t PSResourceModifiedBits = 0;
	std::array<ID3D11ShaderResourceView*, NumPSTextures> PSTexture;

	void SetPSTexture(size_t textureIndex, RE::BSGraphics::Texture* newTexture)
	{
		ID3D11ShaderResourceView* resourceView = newTexture ? REX::W32::AsReal(newTexture->resourceView) : nullptr;
		//if (PSTexture[textureIndex] != resourceView)
		{
			PSTexture[textureIndex] = resourceView;
			PSResourceModifiedBits |= (1 << textureIndex);
		}
	}

	ExtendedRendererState()
	{
		std::fill(PSTexture.begin(), PSTexture.end(), nullptr);
	}
} extendedRendererState;

namespace
{
	const char* GetGeometryName(const RE::BSGeometry* geometry)
	{
		return geometry && geometry->name.c_str() ? geometry->name.c_str() : "<null>";
	}

	BSLightingShaderMaterialPBR* TryGetRegisteredPBRMaterial(RE::BSShaderProperty* property, RE::BSGeometry* geometry)
	{
		if (property == nullptr || !property->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kVertexLighting)) {
			return nullptr;
		}

		auto* material = static_cast<BSLightingShaderMaterialPBR*>(property->material);
		if (!Util::IsLikelyValidPointer(material)) {
			static std::atomic_flag loggedInvalidMaterialAddress{};
			if (!loggedInvalidMaterialAddress.test_and_set(std::memory_order_relaxed)) {
				logger::error("[TruePBR] Invalid material pointer {:X} (geometry: {}) - keeping original render state",
					reinterpret_cast<std::uintptr_t>(material),
					GetGeometryName(geometry));
			}
			return nullptr;
		}

		if (!BSLightingShaderMaterialPBR::All.Contains(material)) {
			static std::atomic_flag loggedUnknownPBRMaterial{};
			if (!loggedUnknownPBRMaterial.test_and_set(std::memory_order_relaxed)) {
				logger::warn("[TruePBR] Ignoring unregistered vertex-lighting material on geometry {} to avoid invalid PBR casts",
					GetGeometryName(geometry));
			}
			return nullptr;
		}

		return material;
	}

	BSLightingShaderMaterialPBRLandscape* TryGetRegisteredPBRLandscapeMaterial(RE::BSShaderProperty* property, RE::BSGeometry* geometry)
	{
		if (property == nullptr ||
			!property->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kVertexLighting) ||
			!property->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kMultiTextureLandscape)) {
			return nullptr;
		}

		auto* sourceMaterial = property->material;
		if (!Util::IsLikelyValidPointer(sourceMaterial)) {
			static std::atomic_flag loggedInvalidLandscapeMaterialAddress{};
			if (!loggedInvalidLandscapeMaterialAddress.test_and_set(std::memory_order_relaxed)) {
				logger::error("[TruePBR] Invalid landscape material pointer {:X} (geometry: {}) - keeping original render state",
					reinterpret_cast<std::uintptr_t>(sourceMaterial),
					GetGeometryName(geometry));
			}
			return nullptr;
		}

		auto* material = const_cast<BSLightingShaderMaterialPBRLandscape*>(BSLightingShaderMaterialPBRLandscape::GetRegistered(sourceMaterial));
		if (!material) {
			static std::atomic_flag loggedUnknownPBRLandscapeMaterial{};
			if (!loggedUnknownPBRLandscapeMaterial.test_and_set(std::memory_order_relaxed)) {
				logger::warn("[TruePBR] Ignoring unregistered landscape PBR material on geometry {} to avoid invalid casts",
					GetGeometryName(geometry));
			}
			return nullptr;
		}

		return material;
	}
}

bool TruePBR::IsPBRGrassMaterial(const RE::BSShaderMaterial* material) const
{
	return loaded && material != nullptr &&
	       BSLightingShaderMaterialPBR::All.Contains(const_cast<BSLightingShaderMaterialPBR*>(static_cast<const BSLightingShaderMaterialPBR*>(material)));
}

bool TruePBR::IsPBRGrassEnabled() const
{
	return loaded && settings.Enabled && settings.GrassEnabled &&
	       globals::features::grassLighting.loaded && globals::features::grassLighting.settings.Enabled;
}

static bool HasPBRDisplacementTexture(const BSLightingShaderMaterialPBR* material, const RE::NiSourceTexture* defaultBlack)
{
	return material->displacementTexture && material->displacementTexture.get() != defaultBlack &&
	       material->displacementTexture->rendererTexture && material->displacementTexture->rendererTexture->resourceView;
}

static std::span<const float> ReadPBRNifFloats(RE::BSLightingShaderProperty* property, const char* name, uint32_t count, const std::string& inputPath)
{
	const auto* extra = property->GetExtraData(name);
	if (!extra)
		return {};
	const auto* values = netimmerse_cast<const RE::NiFloatsExtraData*>(extra);
	if (!values || values->size != count || !values->value ||
		!std::all_of(values->value, values->value + count, [](float value) { return Util::IsFinite(value); })) {
		logger::warn("[TruePBR] {} has invalid {} data; expected {} finite floats", inputPath, name, count);
		return {};
	}
	return { values->value, count };
}

void TruePBR::SetupGrassMaterial(RE::BSLightingShaderProperty* source, RE::BSLightingShaderProperty* grass)
{
	if (source == nullptr || grass == nullptr || grass->material == nullptr ||
		!source->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kVertexLighting) ||
		!IsPBRGrassMaterial(source->material))
		return;

	BSLightingShaderMaterialPBR material;
	material.CopyMembers(source->material);
	if (!material.pbrFlags.any(PBRFlags::TwoLayer, PBRFlags::HairMarschner)) {
		if (const auto values = ReadPBRNifFloats(source, "PBRThinSurface", 4, material.inputFilePath); !values.empty())
			material.grassThinSurfaceOverride = std::array{ std::clamp(values[0], 0.f, 1.f), std::clamp(values[1], 0.f, 1.f), std::clamp(values[2], 0.f, 1.f), std::clamp(values[3], 0.f, 3.f) };
		if (const auto values = ReadPBRNifFloats(source, "PBRFuzz", 2, material.inputFilePath); !values.empty() && !material.ApplyNifFuzzParameters(values))
			logger::warn("[TruePBR] {} has invalid PBRFuzz texture selector; expected 0 or 1", material.inputFilePath);
		material.ApplyNifOverrides();
	}
	const auto* generated = static_cast<const RE::BSLightingShaderMaterialBase*>(grass->material);
	material.diffuseTexture = generated->diffuseTexture;
	material.textureClampMode = generated->textureClampMode;
	const auto& defaults = globals::game::graphicsState->GetRuntimeData();
	if (!material.diffuseTexture)
		material.diffuseTexture = defaults.defaultTextureWhite;
	if (!material.normalTexture)
		material.normalTexture = defaults.defaultTextureNormalMap;
	if (material.rmaosTexture == defaults.defaultTextureWhite)
		material.rmaosTexture.reset();
	// Missing RMAOS is interpreted as a rough, nonmetal surface by the shader.
	grass->SetMaterial(&material, true);
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (grassDiagnosticsEnabled.load(std::memory_order_relaxed)) {
		grassMaterialsCreated.fetch_add(1, std::memory_order_relaxed);
		if (!material.rmaosTexture)
			grassMissingRmaos.fetch_add(1, std::memory_order_relaxed);
	}
#endif
}

void TruePBR::SetupGrassShaderMaterial(RE::BSShader* shader, const RE::BSLightingShaderMaterialBase* material)
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	const bool diagnostics = grassDiagnosticsEnabled.load(std::memory_order_relaxed);
	if (diagnostics)
		grassMaterialSetups.fetch_add(1, std::memory_order_relaxed);
#endif
	if (shader->shaderType != RE::BSShader::Type::Grass || !IsPBRGrassMaterial(material) ||
		!globals::features::grassLighting.loaded)
		return;
	// Material constants must follow the shader actually bound, including a pending category fallback.
	auto* boundShader = *globals::game::currentPixelShader;
	auto* customShader = boundShader ? globals::shaderCache->GetPixelShader(*shader, boundShader->id, SIE::ShaderCache::PixelShaderLookup::Cached) : nullptr;
	const auto& constants = ShaderConstants::GrassPS::Get();
	if (customShader == nullptr || customShader != *globals::game::currentPixelShader ||
		customShader->constantBuffers[1].buffer == nullptr ||
		customShader->constantTable[constants.PBRFlags] != 0 ||
		customShader->constantTable[constants.PBRParams1] != 1 ||
		customShader->constantTable[constants.PBRParams2] != 4 ||
		customShader->constantTable[constants.PBRParams3] != 8 ||
		customShader->constantTable[constants.PBRParams4] != 12 ||
		customShader->constantTable[constants.PBRParams5] != 16) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (diagnostics)
			grassShaderFallbackSetups.fetch_add(1, std::memory_order_relaxed);
#endif
		return;
	}
	const auto* pbr = static_cast<const BSLightingShaderMaterialPBR*>(material);
	const auto& defaults = globals::game::graphicsState->GetRuntimeData();
	auto* state = globals::game::shadowState;
	const auto clampMode = static_cast<RE::BSGraphics::TextureAddressMode>(std::clamp(pbr->textureClampMode, 0, 3));
	const bool newModel = IsPBRGrassEnabled() && globals::features::grassLighting.settings.EnableNewLightingModel != 0;
	const bool subsurfaceMaterial = pbr->pbrFlags.any(PBRFlags::Subsurface) && !pbr->pbrFlags.any(PBRFlags::TwoLayer, PBRFlags::HairMarschner);
	const bool fuzzMaterial = newModel && pbr->pbrFlags.any(PBRFlags::Fuzz) && !pbr->pbrFlags.any(PBRFlags::TwoLayer, PBRFlags::HairMarschner);
	const bool fuzzRoughnessTexture = fuzzMaterial && pbr->fuzzRoughnessTexture && HasPBRDisplacementTexture(pbr, defaults.defaultTextureBlack.get());
	const std::array<RE::NiSourceTexture*, 6> textures{
		pbr->normalTexture ? pbr->normalTexture.get() : defaults.defaultTextureNormalMap.get(),
		pbr->rmaosTexture ? pbr->rmaosTexture.get() : defaults.defaultTextureWhite.get(),
		pbr->featuresTexture0 ? pbr->featuresTexture0.get() : defaults.defaultTextureWhite.get(),
		fuzzMaterial && pbr->featuresTexture1 ? pbr->featuresTexture1.get() : defaults.defaultTextureWhite.get(),
		pbr->emissiveTexture ? pbr->emissiveTexture.get() : defaults.defaultTextureBlack.get(),
		fuzzRoughnessTexture ? pbr->displacementTexture.get() : nullptr
	};
	for (size_t index = 0; index < (newModel ? textures.size() : 3); ++index) {
		state->SetPSTexture(index + 2, textures[index] ? textures[index]->rendererTexture : nullptr);
		state->SetPSTextureAddressMode(index + 2, clampMode);
		state->SetPSTextureFilterMode(index + 2, RE::BSGraphics::TextureFilterMode::kAnisotropic);
	}
	uint32_t flags = subsurfaceMaterial ? static_cast<uint32_t>(PBRShaderFlags::Subsurface) : 0u;
	if (subsurfaceMaterial && pbr->featuresTexture0 && pbr->featuresTexture0 != defaults.defaultTextureWhite)
		flags |= static_cast<uint32_t>(PBRShaderFlags::HasFeaturesTexture0);
	if (fuzzMaterial) {
		flags |= static_cast<uint32_t>(PBRShaderFlags::Fuzz);
		if (pbr->featuresTexture1 && pbr->featuresTexture1 != defaults.defaultTextureWhite)
			flags |= static_cast<uint32_t>(PBRShaderFlags::HasFeaturesTexture1);
	}
	if (fuzzRoughnessTexture)
		flags |= static_cast<uint32_t>(PBRShaderFlags::HasFuzzRoughnessTexture);
	if (newModel && pbr->emissiveTexture && pbr->emissiveTexture != defaults.defaultTextureBlack)
		flags |= static_cast<uint32_t>(PBRShaderFlags::HasEmissive);
	if (pbr->rmaosTexture)
		flags |= static_cast<uint32_t>(PBRShaderFlags::GrassHasRmaos);
	const std::array<float, 3> parameters{
		Util::ClampFinite(pbr->GetRoughnessScale(), 0.f, 3.f, 1.f),
		Util::ClampFinite(pbr->GetSpecularLevel(), 0.f, 3.f, 0.04f), 1.f
	};
	const auto& color = pbr->GetSubsurfaceColor();
	const std::array<float, 4> subsurface{
		Util::ClampFinite(color.red, 0.f, 1.f, 0.f),
		Util::ClampFinite(color.green, 0.f, 1.f, 0.f),
		Util::ClampFinite(color.blue, 0.f, 1.f, 0.f),
		Util::ClampFinite(pbr->GetSubsurfaceOpacity(), 0.f, 1.f, 0.f)
	};
	RE::BSGraphics::Renderer::PreparePSConstantGroup(RE::BSGraphics::ConstantGroupLevel::PerMaterial);
	state->SetPSConstant(flags, RE::BSGraphics::ConstantGroupLevel::PerMaterial, constants.PBRFlags);
	state->SetPSConstant(parameters, RE::BSGraphics::ConstantGroupLevel::PerMaterial, constants.PBRParams1);
	state->SetPSConstant(subsurface, RE::BSGraphics::ConstantGroupLevel::PerMaterial, constants.PBRParams2);
	if (newModel) {
		std::array<float, 4> fuzz{};
		if (fuzzMaterial) {
			const auto& fuzzColor = pbr->GetFuzzColor();
			fuzz = {
				Util::ClampFinite(fuzzColor.red, 0.f, 1.f, 0.f),
				Util::ClampFinite(fuzzColor.green, 0.f, 1.f, 0.f),
				Util::ClampFinite(fuzzColor.blue, 0.f, 1.f, 0.f),
				Util::ClampFinite(pbr->GetFuzzWeight(), 0.f, 1.f, 0.f)
			};
		}
		const std::array<float, 4> thinSurface{ pbr->subsurfaceBalance, pbr->thinSurfaceSpecularWeight, pbr->thinSurfaceBackSpecularWeight, pbr->thinSurfaceBackRoughnessScale };
		const std::array<float, 4> fuzzParameters{ pbr->fuzzRoughness, 0.f, 0.f, 0.f };
		state->SetPSConstant(fuzz, RE::BSGraphics::ConstantGroupLevel::PerMaterial, constants.PBRParams3);
		state->SetPSConstant(thinSurface, RE::BSGraphics::ConstantGroupLevel::PerMaterial, constants.PBRParams4);
		state->SetPSConstant(fuzzParameters, RE::BSGraphics::ConstantGroupLevel::PerMaterial, constants.PBRParams5);
	}
	RE::BSGraphics::Renderer::FlushPSConstantGroup(RE::BSGraphics::ConstantGroupLevel::PerMaterial);
	RE::BSGraphics::Renderer::ApplyPSConstantGroup(RE::BSGraphics::ConstantGroupLevel::PerMaterial);
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (diagnostics && IsPBRGrassEnabled())
		grassPBRMaterialSetups.fetch_add(1, std::memory_order_relaxed);
#endif
}

#ifdef DEVBENCH_BRIDGE_ENABLED
void TruePBR::SetGrassDiagnosticsEnabled(bool enabled)
{
	grassDiagnosticsEnabled.store(enabled, std::memory_order_relaxed);
}

json TruePBR::GetGrassDiagnostics() const
{
	return {
		{ "enabled", grassDiagnosticsEnabled.load(std::memory_order_relaxed) },
		{ "materialsCreated", grassMaterialsCreated.load(std::memory_order_relaxed) },
		{ "missingRmaosMaterials", grassMissingRmaos.load(std::memory_order_relaxed) },
		{ "authoredMaterialSetups", grassMaterialSetups.load(std::memory_order_relaxed) },
		{ "pbrMaterialSetups", grassPBRMaterialSetups.load(std::memory_order_relaxed) },
		{ "shaderUnavailableOrDepthSetups", grassShaderFallbackSetups.load(std::memory_order_relaxed) }
	};
}
#endif

struct BSLightingShaderProperty_PostLinkObject
{
	static void thunk(RE::BSLightingShaderProperty* property, RE::NiStream& stream)
	{
		func(property, stream);
		if (!property->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kVertexLighting) ||
			!globals::features::truePBR.IsPBRGrassMaterial(property->material))
			return;
		auto* material = static_cast<BSLightingShaderMaterialPBR*>(property->material);
		if (material->pbrFlags.any(PBRFlags::TwoLayer, PBRFlags::HairMarschner))
			return;
		const auto values = ReadPBRNifFloats(property, "PBRFuzz", 2, stream.inputFilePath);
		if (values.empty())
			return;
		// Linked materials may be interned; per-NIF overrides need their own canonical copy.
		BSLightingShaderMaterialPBR source;
		source.CopyMembers(material);
		if (source.ApplyNifFuzzParameters(values))
			property->SetMaterial(&source, true);
		else
			logger::warn("[TruePBR] {} has invalid PBRFuzz texture selector; expected 0 or 1", stream.inputFilePath);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct BSLightingShaderProperty_LoadBinary
{
	static void thunk(RE::BSLightingShaderProperty* property, RE::NiStream& stream)
	{
		using enum RE::BSShaderProperty::EShaderPropertyFlag;

		RE::BSShaderMaterial::Feature feature = RE::BSShaderMaterial::Feature::kDefault;
		stream.iStr->read(&feature, 1);

		{
			auto vtable = REL::Relocation<void***>(RE::NiShadeProperty::VTABLE[0]);
			auto baseMethod = reinterpret_cast<void (*)(RE::NiShadeProperty*, RE::NiStream&)>((vtable.get()[0x18]));
			baseMethod(property, stream);
		}

		stream.iStr->read(&property->flags, 1);

		bool isPbr = false;
		{
			RE::BSLightingShaderMaterialBase* material = nullptr;
			if (property->flags.any(kMenuScreen)) {
				auto* pbrMaterial = BSLightingShaderMaterialPBR::Make();
				pbrMaterial->inputFilePath = stream.inputFilePath;
				pbrMaterial->loadedWithFeature = feature;
				material = pbrMaterial;
				isPbr = true;
			} else {
				material = RE::BSLightingShaderMaterialBase::CreateMaterial(feature);
			}
			property->SetMaterial(nullptr, false);
			property->material = material;
		}

		{
			stream.iStr->read(&property->material->texCoordOffset[0].x, 1);
			stream.iStr->read(&property->material->texCoordOffset[0].y, 1);
			stream.iStr->read(&property->material->texCoordScale[0].x, 1);
			stream.iStr->read(&property->material->texCoordScale[0].y, 1);

			property->material->texCoordOffset[1] = property->material->texCoordOffset[0];
			property->material->texCoordScale[1] = property->material->texCoordScale[0];
		}

		stream.LoadLinkID();

		{
			RE::NiColor emissiveColor{};
			stream.iStr->read(&emissiveColor.red, 1);
			stream.iStr->read(&emissiveColor.green, 1);
			stream.iStr->read(&emissiveColor.blue, 1);

			if (property->emissiveColor != nullptr && property->flags.any(kOwnEmit)) {
				*property->emissiveColor = emissiveColor;
			}
		}

		stream.iStr->read(&property->emissiveMult, 1);

		static_cast<RE::BSLightingShaderMaterialBase*>(property->material)->LoadBinary(stream);

		if (isPbr) {
			auto pbrMaterial = static_cast<BSLightingShaderMaterialPBR*>(property->material);
			if (property->flags.any(kMultiLayerParallax)) {
				pbrMaterial->pbrFlags.set(PBRFlags::TwoLayer);
				if (property->flags.any(kSoftLighting)) {
					pbrMaterial->pbrFlags.set(PBRFlags::InterlayerParallax);
				}
				if (property->flags.any(kBackLighting)) {
					pbrMaterial->pbrFlags.set(PBRFlags::CoatNormal);
				}
				if (property->flags.any(kEffectLighting)) {
					pbrMaterial->pbrFlags.set(PBRFlags::ColoredCoat);
				}
			} else if (property->flags.any(kBackLighting)) {
				pbrMaterial->pbrFlags.set(PBRFlags::HairMarschner);
			} else {
				if (property->flags.any(kRimLighting)) {
					pbrMaterial->pbrFlags.set(PBRFlags::Subsurface);
				}
				if (property->flags.any(kSoftLighting)) {
					pbrMaterial->pbrFlags.set(PBRFlags::Fuzz);
				} else if (property->flags.any(kFitSlope)) {
					pbrMaterial->glintParameters.enabled = true;
				}
			}

			// It was a bad idea originally to use kMenuScreen flag to enable PBR since it's actually used for world map
			// meshes. But it was too late to move to use different flag so internally we use kVertexLighting instead
			// as it's not used for Lighting shader.
			property->flags.set(kVertexLighting);

			property->flags.reset(kMenuScreen, kSpecular, kGlowMap, kEnvMap, kMultiLayerParallax, kSoftLighting, kRimLighting, kBackLighting, kAnisotropicLighting, kEffectLighting, kFitSlope);
		} else {
			// There are some modded non-PBR meshes with kVertexLighting enabled.
			property->flags.reset(kVertexLighting);
		}
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

bool TruePBR::IsPBRLandscapeGeometry(RE::BSGeometry* geometry) const
{
	if (!loaded || !settings.Enabled || !geometry)
		return false;
	auto* property = static_cast<RE::BSShaderProperty*>(geometry->GetGeometryRuntimeData().shaderProperty.get());
	return TryGetRegisteredPBRLandscapeMaterial(property, geometry) != nullptr;
}

/** @brief Identify techniques that consume the object PBR material layout. */
static bool IsPBRObjectTechnique(SIE::ShaderCache::LightingShaderTechniques a_technique)
{
	using enum SIE::ShaderCache::LightingShaderTechniques;
	return a_technique == None || a_technique == TreeAnim || a_technique == LODObjects || a_technique == LODObjectHD;
}

/** @brief Match material ownership to the casts used by the lighting technique. */
static bool PBRMaterialMatchesTechnique(SIE::ShaderCache::LightingShaderTechniques a_technique, bool landscapeMaterial)
{
	using enum SIE::ShaderCache::LightingShaderTechniques;
	if (a_technique == MTLand || a_technique == MTLandLODBlend)
		return landscapeMaterial;
	if (IsPBRObjectTechnique(a_technique))
		return !landscapeMaterial;
	return true;
}

struct BSLightingShaderProperty_GetRenderPasses
{
	static RE::BSShaderProperty::RenderPassArray* thunk(RE::BSLightingShaderProperty* property, RE::BSGeometry* geometry, std::uint32_t renderFlags, RE::BSShaderAccumulator* accumulator)
	{
		auto renderPasses = func(property, geometry, renderFlags, accumulator);
		if (renderPasses == nullptr) {
			return renderPasses;
		}
		if (property == nullptr) {
			return renderPasses;
		}
		// Guard against invalid hook-chain returns (e.g. other SKSE mods returning non-pointer values), which can surface as cold-breath CTDs.
		const auto renderPassesAddress = reinterpret_cast<std::uintptr_t>(renderPasses);
		if (!Util::IsLikelyValidPointer(renderPasses, alignof(RE::BSShaderProperty::RenderPassArray))) {
			static std::atomic_flag loggedInvalidRenderPassAddress{};
			if (!loggedInvalidRenderPassAddress.test_and_set(std::memory_order_relaxed)) {
				logger::error("[TruePBR] Invalid GetRenderPasses pointer {:X} (geometry: {}) - returning null for safety (prevents known cold-breath CTD path)",
					renderPassesAddress,
					GetGeometryName(geometry));
			}
			return nullptr;
		}

		const auto issEnabledAndInteriorWithSun = globals::features::interiorSun.IsActiveInteriorSun();

		auto* pbrLandscapeMaterial = TryGetRegisteredPBRLandscapeMaterial(property, geometry);
		auto* pbrMaterial = pbrLandscapeMaterial == nullptr ? TryGetRegisteredPBRMaterial(property, geometry) : nullptr;
		const bool isPbr = globals::features::truePBR.settings.Enabled && (pbrLandscapeMaterial != nullptr || pbrMaterial != nullptr);

		auto currentPass = renderPasses->head;
		while (currentPass != nullptr) {
			if (currentPass->shader == nullptr) {
				currentPass = currentPass->next;
				continue;
			}
			if (currentPass->shader->shaderType == RE::BSShader::Type::Lighting) {
				auto lightingTechnique = currentPass->passEnum - SIE::ShaderCache::LightingTechniqueStart;
				auto lightingFlags = lightingTechnique & ~(~0u << 24);
				auto lightingType = SIE::ShaderCache::GetLightingPassTechnique(currentPass->passEnum);
				lightingFlags &= ~0b111000u;
				if (isPbr && PBRMaterialMatchesTechnique(lightingType, pbrLandscapeMaterial != nullptr)) {
					lightingFlags |= static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::TruePbr);
					lightingFlags &= ~static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::Specular);
					if (pbrLandscapeMaterial != nullptr) {
						if (pbrLandscapeMaterial->HasGlint()) {
							lightingFlags |= static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::AnisoLighting);
						}
					} else if (pbrMaterial != nullptr) {
						if (pbrMaterial->glintParameters.enabled || (property->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kProjectedUV) && pbrMaterial->projectedMaterialGlintParameters.enabled)) {
							lightingFlags |= static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::AnisoLighting);
						}
					}
				}

				if (issEnabledAndInteriorWithSun)
					lightingFlags |= static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::ShadowDir) | static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::DefShadow);

				if ((lightingType == SIE::ShaderCache::LightingShaderTechniques::MTLand ||
						lightingType == SIE::ShaderCache::LightingShaderTechniques::MTLandLODBlend) &&
					TerrainSeams::GetInstance().IsBlended(geometry))
					lightingFlags |= static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::LandscapeSeams);

				lightingTechnique = (static_cast<uint32_t>(lightingType) << 24) | lightingFlags;
				currentPass->passEnum = lightingTechnique + SIE::ShaderCache::LightingTechniqueStart;
			}
			currentPass = currentPass->next;
		}

		return renderPasses;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct BSLightingShaderProperty_GetRenderPasses_LocalMap
{
	static RE::BSShaderProperty::RenderPassArray* thunk(RE::BSLightingShaderProperty* property, RE::BSGeometry* geometry, std::uint32_t renderFlags, RE::BSShaderAccumulator* accumulator)
	{
		auto* renderPasses = func(property, geometry, renderFlags, accumulator);
		if (renderPasses == nullptr || property == nullptr)
			return renderPasses;
		if (!Util::IsLikelyValidPointer(renderPasses, alignof(RE::BSShaderProperty::RenderPassArray))) {
			static std::atomic_flag loggedInvalidRenderPassAddress{};
			if (!loggedInvalidRenderPassAddress.test_and_set(std::memory_order_relaxed))
				logger::error("[TruePBR] Invalid local-map render-pass pointer {:X} (geometry: {})",
					reinterpret_cast<std::uintptr_t>(renderPasses), GetGeometryName(geometry));
			return nullptr;
		}

		const bool isPbr = globals::features::truePBR.settings.Enabled &&
		                   (TryGetRegisteredPBRLandscapeMaterial(property, geometry) != nullptr ||
							   TryGetRegisteredPBRMaterial(property, geometry) != nullptr);
		using enum SIE::ShaderCache::UtilityShaderFlags;
		constexpr uint32_t utilityTechniqueStart = 0x2B;
		for (auto* pass = renderPasses->head; pass != nullptr; pass = pass->next) {
			if (pass->shader == nullptr || pass->shader->shaderType != RE::BSShader::Type::Utility ||
				pass->passEnum < utilityTechniqueStart)
				continue;
			auto technique = pass->passEnum - utilityTechniqueStart;
			// Pass arrays can be reused after material or feature settings change.
			technique &= ~static_cast<uint32_t>(TruePbr);
			if (isPbr && (technique & static_cast<uint32_t>(RenderBaseTexture)))
				technique |= static_cast<uint32_t>(TruePbr);
			pass->passEnum = technique + utilityTechniqueStart;
		}
		return renderPasses;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

bool TruePBR::UsesCustomMaterialSetup(uint32_t rawTechnique) const
{
	using enum SIE::ShaderCache::LightingShaderTechniques;
	const auto lightingType = static_cast<SIE::ShaderCache::LightingShaderTechniques>((rawTechnique >> 24) & 0x3F);
	return (rawTechnique & static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::TruePbr)) != 0 &&
	       lightingType != LODLand && lightingType != LODLandNoise && loaded && settings.Enabled;
}

bool TruePBR::BSLightingShader_SetupMaterial(RE::BSLightingShader* shader, RE::BSLightingShaderMaterialBase const* material)
{
	if (UsesCustomMaterialSetup(shader->currentRawTechnique)) {
		using enum SIE::ShaderCache::LightingShaderTechniques;
		const auto& lightingPSConstants = ShaderConstants::LightingPS::Get();
		auto lightingFlags = shader->currentRawTechnique & ~(~0u << 24);
		auto lightingType = SIE::ShaderCache::GetLightingTechnique(shader->currentRawTechnique);
		const bool isObjectTechnique = IsPBRObjectTechnique(lightingType);

		auto shadowState = globals::game::shadowState;
		auto renderer = globals::game::renderer;
		auto graphicsState = globals::game::graphicsState;
		auto smState = globals::game::smState;

		RE::BSGraphics::Renderer::PrepareVSConstantGroup(RE::BSGraphics::ConstantGroupLevel::PerMaterial);
		RE::BSGraphics::Renderer::PreparePSConstantGroup(RE::BSGraphics::ConstantGroupLevel::PerMaterial);

		if (isObjectTechnique && (lightingFlags & static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::ProjectedUV)) != 0) {
			// Texture fallback still needs this draw's projected material constants.
			auto* pbrMaterial = static_cast<const BSLightingShaderMaterialPBR*>(material);
			std::array<float, 4> PBRProjectedUVParams1{};
			PBRProjectedUVParams1[0] = pbrMaterial->GetProjectedMaterialBaseColorScale()[0];
			PBRProjectedUVParams1[1] = pbrMaterial->GetProjectedMaterialBaseColorScale()[1];
			PBRProjectedUVParams1[2] = pbrMaterial->GetProjectedMaterialBaseColorScale()[2];
			PBRProjectedUVParams1[3] = pbrMaterial->GetFuzzRoughness();
			shadowState->SetPSConstant(PBRProjectedUVParams1, RE::BSGraphics::ConstantGroupLevel::PerMaterial, lightingPSConstants.MaterialObjectRGBScale);

			std::array<float, 4> PBRProjectedUVParams2{};
			PBRProjectedUVParams2[0] = pbrMaterial->GetProjectedMaterialRoughness();
			PBRProjectedUVParams2[1] = pbrMaterial->GetProjectedMaterialSpecularLevel();
			shadowState->SetPSConstant(PBRProjectedUVParams2, RE::BSGraphics::ConstantGroupLevel::PerMaterial, lightingPSConstants.ParallaxOccData);
		}

		if (lightingType == MTLand || lightingType == MTLandLODBlend) {
			auto* pbrMaterial = static_cast<const BSLightingShaderMaterialPBRLandscape*>(material);

			constexpr size_t NormalStartIndex = 7;

			for (uint32_t textureIndex = 0; textureIndex < BSLightingShaderMaterialPBRLandscape::NumTiles; ++textureIndex) {
				if (pbrMaterial->landscapeBaseColorTextures[textureIndex] != nullptr) {
					shadowState->SetPSTexture(textureIndex, pbrMaterial->landscapeBaseColorTextures[textureIndex]->rendererTexture);
					shadowState->SetPSTextureAddressMode(textureIndex, RE::BSGraphics::TextureAddressMode::kWrapSWrapT);
					shadowState->SetPSTextureFilterMode(textureIndex, RE::BSGraphics::TextureFilterMode::kAnisotropic);
				}
				if (pbrMaterial->landscapeNormalTextures[textureIndex] != nullptr) {
					const uint32_t normalTextureIndex = NormalStartIndex + textureIndex;
					shadowState->SetPSTexture(normalTextureIndex, pbrMaterial->landscapeNormalTextures[textureIndex]->rendererTexture);
					shadowState->SetPSTextureAddressMode(normalTextureIndex, RE::BSGraphics::TextureAddressMode::kWrapSWrapT);
					shadowState->SetPSTextureFilterMode(normalTextureIndex, RE::BSGraphics::TextureFilterMode::kAnisotropic);
				}
				if (pbrMaterial->landscapeDisplacementTextures[textureIndex] != nullptr) {
					extendedRendererState.SetPSTexture(textureIndex, pbrMaterial->landscapeDisplacementTextures[textureIndex]->rendererTexture);
				}
				if (pbrMaterial->landscapeRMAOSTextures[textureIndex] != nullptr) {
					extendedRendererState.SetPSTexture(BSLightingShaderMaterialPBRLandscape::NumTiles + textureIndex, pbrMaterial->landscapeRMAOSTextures[textureIndex]->rendererTexture);
				}
			}

			if (pbrMaterial->terrainOverlayTexture != nullptr) {
				shadowState->SetPSTexture(13, pbrMaterial->terrainOverlayTexture->rendererTexture);
				shadowState->SetPSTextureAddressMode(13, RE::BSGraphics::TextureAddressMode::kClampSClampT);
				shadowState->SetPSTextureFilterMode(13, RE::BSGraphics::TextureFilterMode::kAnisotropic);
			}

			if (pbrMaterial->terrainNoiseTexture != nullptr) {
				shadowState->SetPSTexture(15, pbrMaterial->terrainNoiseTexture->rendererTexture);
				shadowState->SetPSTextureAddressMode(15, RE::BSGraphics::TextureAddressMode::kWrapSWrapT);
				shadowState->SetPSTextureFilterMode(15, RE::BSGraphics::TextureFilterMode::kBilinear);
			}

			{
				uint32_t flags = 0;
				const auto& snow = globals::features::snowCover;
				const bool sourceColors = snow.useLandscapeSnowColor && snow.IsActive();
				for (uint32_t textureIndex = 0; textureIndex < BSLightingShaderMaterialPBRLandscape::NumTiles; ++textureIndex) {
					if (sourceColors && !pbrMaterial->isPbr[textureIndex] && snow.MatchesLegacySnowSource(pbrMaterial->snowColorPaths[textureIndex]))
						flags |= 1u << (SnowSourceColor::MaterialFlagShift + textureIndex);
					if (pbrMaterial->isPbr[textureIndex]) {
						flags |= (1 << textureIndex);
						if (pbrMaterial->landscapeDisplacementTextures[textureIndex] != nullptr && pbrMaterial->landscapeDisplacementTextures[textureIndex] != graphicsState->GetRuntimeData().defaultTextureBlack) {
							flags |= (1 << (BSLightingShaderMaterialPBRLandscape::NumTiles + textureIndex));
						}
						if (pbrMaterial->glintParameters[textureIndex].enabled) {
							flags |= (1 << (2 * BSLightingShaderMaterialPBRLandscape::NumTiles + textureIndex));
						}
					}
				}
				shadowState->SetPSConstant(flags, RE::BSGraphics::ConstantGroupLevel::PerMaterial, lightingPSConstants.PBRFlags);
			}

			{
				const size_t PBRParamsStartIndex = lightingPSConstants.PBRParams1;
				const size_t GlintParametersStartIndex = lightingPSConstants.LandscapeTexture1GlintParameters;

				for (uint32_t textureIndex = 0; textureIndex < BSLightingShaderMaterialPBRLandscape::NumTiles; ++textureIndex) {
					std::array<float, 3> PBRParams;
					PBRParams[0] = pbrMaterial->roughnessScales[textureIndex];
					PBRParams[1] = pbrMaterial->displacementScales[textureIndex];
					PBRParams[2] = pbrMaterial->specularLevels[textureIndex];
					shadowState->SetPSConstant(PBRParams, RE::BSGraphics::ConstantGroupLevel::PerMaterial, PBRParamsStartIndex + textureIndex);

					std::array<float, 4> glintParameters;
					glintParameters[0] = pbrMaterial->glintParameters[textureIndex].screenSpaceScale;
					glintParameters[1] = 40.f - pbrMaterial->glintParameters[textureIndex].logMicrofacetDensity;
					glintParameters[2] = pbrMaterial->glintParameters[textureIndex].microfacetRoughness;
					glintParameters[3] = pbrMaterial->glintParameters[textureIndex].densityRandomization;
					shadowState->SetPSConstant(glintParameters, RE::BSGraphics::ConstantGroupLevel::PerMaterial, GlintParametersStartIndex + textureIndex);
				}
			}

			{
				std::array<float, 4> lodTexParams;
				lodTexParams[0] = pbrMaterial->terrainTexOffsetX;
				lodTexParams[1] = pbrMaterial->terrainTexOffsetY;
				lodTexParams[2] = 1.f;
				lodTexParams[3] = pbrMaterial->terrainTexFade;
				shadowState->SetPSConstant(lodTexParams, RE::BSGraphics::ConstantGroupLevel::PerMaterial, lightingPSConstants.LODTexParams);
			}
		} else if (isObjectTechnique && !PBRMaterialHasRequiredTextures(material)) {
			WarnMissingPBRTexturesOnce(static_cast<const BSLightingShaderMaterialPBR*>(material)->inputFilePath);
			// Bind deterministic defaults so PS slots 0/1/5 don't leak the previous draw's textures.
			// Black RMAOS = dielectric, no AO; safe neutral rather than draw-order-dependent garbage.
			shadowState->SetPSTexture(0, graphicsState->GetRuntimeData().defaultTextureBlack->rendererTexture);
			shadowState->SetPSTextureAddressMode(0, RE::BSGraphics::TextureAddressMode::kWrapSWrapT);
			shadowState->SetPSTextureFilterMode(0, RE::BSGraphics::TextureFilterMode::kAnisotropic);

			shadowState->SetPSTexture(1, graphicsState->GetRuntimeData().defaultTextureNormalMap->rendererTexture);
			shadowState->SetPSTextureAddressMode(1, RE::BSGraphics::TextureAddressMode::kWrapSWrapT);
			shadowState->SetPSTextureFilterMode(1, RE::BSGraphics::TextureFilterMode::kAnisotropic);

			shadowState->SetPSTexture(5, graphicsState->GetRuntimeData().defaultTextureBlack->rendererTexture);
			shadowState->SetPSTextureAddressMode(5, RE::BSGraphics::TextureAddressMode::kWrapSWrapT);
			shadowState->SetPSTextureFilterMode(5, RE::BSGraphics::TextureFilterMode::kAnisotropic);

			// Clear PBRFlags too, or a prior draw's flags survive and the shader
			// samples stale/unbound optional texture slots (coat, fuzz, subsurface).
			shadowState->SetPSConstant(stl::enumeration<PBRShaderFlags>{}, RE::BSGraphics::ConstantGroupLevel::PerMaterial, lightingPSConstants.PBRFlags);
			const std::array<float, 3> neutralPBRParams1 = { 1.f, 0.f, 0.f };  // full roughness, no displacement, no specular
			shadowState->SetPSConstant(neutralPBRParams1, RE::BSGraphics::ConstantGroupLevel::PerMaterial, lightingPSConstants.PBRParams1);
		} else if (isObjectTechnique) {
			auto* pbrMaterial = static_cast<const BSLightingShaderMaterialPBR*>(material);
			const auto renderTargetIndex = pbrMaterial->diffuseRenderTargetSourceIndex;
			if (Util::IsValidRenderTargetIndex(renderTargetIndex)) {
				shadowState->SetPSTexture(0, renderer->GetRuntimeData().renderTargets[renderTargetIndex]);
			} else {
				if (renderTargetIndex != -1) {
					WarnInvalidPBRRenderTargetOnce(pbrMaterial->inputFilePath, renderTargetIndex);
				}
				shadowState->SetPSTexture(0, pbrMaterial->diffuseTexture->rendererTexture);
			}
			shadowState->SetPSTextureAddressMode(0, static_cast<RE::BSGraphics::TextureAddressMode>(pbrMaterial->textureClampMode));
			shadowState->SetPSTextureFilterMode(0, RE::BSGraphics::TextureFilterMode::kAnisotropic);

			shadowState->SetPSTexture(1, pbrMaterial->normalTexture->rendererTexture);
			shadowState->SetPSTextureAddressMode(1, static_cast<RE::BSGraphics::TextureAddressMode>(pbrMaterial->textureClampMode));
			shadowState->SetPSTextureFilterMode(1, RE::BSGraphics::TextureFilterMode::kAnisotropic);

			shadowState->SetPSTexture(5, pbrMaterial->rmaosTexture->rendererTexture);
			shadowState->SetPSTextureAddressMode(5, static_cast<RE::BSGraphics::TextureAddressMode>(pbrMaterial->textureClampMode));
			shadowState->SetPSTextureFilterMode(5, RE::BSGraphics::TextureFilterMode::kAnisotropic);

			stl::enumeration<PBRShaderFlags> shaderFlags;
			if (pbrMaterial->pbrFlags.any(PBRFlags::TwoLayer)) {
				shaderFlags.set(PBRShaderFlags::TwoLayer);
				if (pbrMaterial->pbrFlags.any(PBRFlags::InterlayerParallax)) {
					shaderFlags.set(PBRShaderFlags::InterlayerParallax);
				}
				if (pbrMaterial->pbrFlags.any(PBRFlags::CoatNormal)) {
					shaderFlags.set(PBRShaderFlags::CoatNormal);
				}
				if (pbrMaterial->pbrFlags.any(PBRFlags::ColoredCoat)) {
					shaderFlags.set(PBRShaderFlags::ColoredCoat);
				}

				std::array<float, 4> PBRParams2;
				PBRParams2[0] = pbrMaterial->GetCoatColor().red;
				PBRParams2[1] = pbrMaterial->GetCoatColor().green;
				PBRParams2[2] = pbrMaterial->GetCoatColor().blue;
				PBRParams2[3] = pbrMaterial->GetCoatStrength();
				shadowState->SetPSConstant(PBRParams2, RE::BSGraphics::ConstantGroupLevel::PerMaterial, lightingPSConstants.PBRParams2);

				std::array<float, 4> PBRParams3;
				PBRParams3[0] = pbrMaterial->GetCoatRoughness();
				PBRParams3[1] = pbrMaterial->GetCoatSpecularLevel();
				shadowState->SetPSConstant(PBRParams3, RE::BSGraphics::ConstantGroupLevel::PerMaterial, lightingPSConstants.MultiLayerParallaxData);
			} else if (pbrMaterial->pbrFlags.any(PBRFlags::HairMarschner)) {
				shaderFlags.set(PBRShaderFlags::HairMarschner);
			} else {
				if (pbrMaterial->pbrFlags.any(PBRFlags::Subsurface)) {
					shaderFlags.set(PBRShaderFlags::Subsurface);

					std::array<float, 4> PBRParams2;
					PBRParams2[0] = pbrMaterial->GetSubsurfaceColor().red;
					PBRParams2[1] = pbrMaterial->GetSubsurfaceColor().green;
					PBRParams2[2] = pbrMaterial->GetSubsurfaceColor().blue;
					PBRParams2[3] = pbrMaterial->GetSubsurfaceOpacity();
					shadowState->SetPSConstant(PBRParams2, RE::BSGraphics::ConstantGroupLevel::PerMaterial, lightingPSConstants.PBRParams2);
				}
				if (pbrMaterial->pbrFlags.any(PBRFlags::Fuzz)) {
					shaderFlags.set(PBRShaderFlags::Fuzz);

					std::array<float, 4> PBRParams3;
					PBRParams3[0] = pbrMaterial->GetFuzzColor().red;
					PBRParams3[1] = pbrMaterial->GetFuzzColor().green;
					PBRParams3[2] = pbrMaterial->GetFuzzColor().blue;
					PBRParams3[3] = pbrMaterial->GetFuzzWeight();
					shadowState->SetPSConstant(PBRParams3, RE::BSGraphics::ConstantGroupLevel::PerMaterial, lightingPSConstants.MultiLayerParallaxData);
					if ((lightingFlags & static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::ProjectedUV)) == 0) {
						const std::array<float, 4> fuzzMaterialParams{ 1.f, 1.f, 1.f, pbrMaterial->GetFuzzRoughness() };
						shadowState->SetPSConstant(fuzzMaterialParams, RE::BSGraphics::ConstantGroupLevel::PerMaterial, lightingPSConstants.MaterialObjectRGBScale);
					}
				} else {
					if (pbrMaterial->GetGlintParameters().enabled) {
						shaderFlags.set(PBRShaderFlags::Glint);

						std::array<float, 4> GlintParameters;
						GlintParameters[0] = pbrMaterial->GetGlintParameters().screenSpaceScale;
						GlintParameters[1] = 40.f - pbrMaterial->GetGlintParameters().logMicrofacetDensity;
						GlintParameters[2] = pbrMaterial->GetGlintParameters().microfacetRoughness;
						GlintParameters[3] = pbrMaterial->GetGlintParameters().densityRandomization;
						shadowState->SetPSConstant(GlintParameters, RE::BSGraphics::ConstantGroupLevel::PerMaterial, lightingPSConstants.MultiLayerParallaxData);
					}
				}
			}

			if ((lightingFlags & static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::ProjectedUV)) != 0 && pbrMaterial->GetProjectedMaterialGlintParameters().enabled) {
				shaderFlags.set(PBRShaderFlags::ProjectedGlint);

				std::array<float, 4> ProjectedGlintParameters;
				ProjectedGlintParameters[0] = pbrMaterial->GetProjectedMaterialGlintParameters().screenSpaceScale;
				ProjectedGlintParameters[1] = 40.f - pbrMaterial->GetProjectedMaterialGlintParameters().logMicrofacetDensity;
				ProjectedGlintParameters[2] = pbrMaterial->GetProjectedMaterialGlintParameters().microfacetRoughness;
				ProjectedGlintParameters[3] = pbrMaterial->GetProjectedMaterialGlintParameters().densityRandomization;
				shadowState->SetPSConstant(ProjectedGlintParameters, RE::BSGraphics::ConstantGroupLevel::PerMaterial, lightingPSConstants.SparkleParams);
			}

			const bool hasEmissive = pbrMaterial->emissiveTexture != nullptr && pbrMaterial->emissiveTexture != graphicsState->GetRuntimeData().defaultTextureBlack;
			if (hasEmissive) {
				shadowState->SetPSTexture(6, pbrMaterial->emissiveTexture->rendererTexture);
				shadowState->SetPSTextureAddressMode(6, static_cast<RE::BSGraphics::TextureAddressMode>(pbrMaterial->textureClampMode));
				shadowState->SetPSTextureFilterMode(6, RE::BSGraphics::TextureFilterMode::kAnisotropic);

				shaderFlags.set(PBRShaderFlags::HasEmissive);
			}

			const bool hasDisplacement = HasPBRDisplacementTexture(pbrMaterial, graphicsState->GetRuntimeData().defaultTextureBlack.get());
			// Optional displacement still declares a regular sampler in the shared shader.
			shadowState->SetPSTexture(4, hasDisplacement ? pbrMaterial->displacementTexture->rendererTexture : nullptr);
			shadowState->SetPSTextureAddressMode(4, static_cast<RE::BSGraphics::TextureAddressMode>(pbrMaterial->textureClampMode));
			shadowState->SetPSTextureFilterMode(4, RE::BSGraphics::TextureFilterMode::kAnisotropic);
			if (hasDisplacement) {
				shaderFlags.set(PBRShaderFlags::HasDisplacement);
				if (pbrMaterial->pbrFlags.any(PBRFlags::Fuzz) && pbrMaterial->fuzzRoughnessTexture)
					shaderFlags.set(PBRShaderFlags::HasFuzzRoughnessTexture);
			}

			const bool hasFeaturesTexture0 = pbrMaterial->featuresTexture0 != nullptr && pbrMaterial->featuresTexture0 != graphicsState->GetRuntimeData().defaultTextureWhite;
			if (hasFeaturesTexture0) {
				shadowState->SetPSTexture(12, pbrMaterial->featuresTexture0->rendererTexture);
				shadowState->SetPSTextureAddressMode(12, static_cast<RE::BSGraphics::TextureAddressMode>(pbrMaterial->textureClampMode));
				shadowState->SetPSTextureFilterMode(12, RE::BSGraphics::TextureFilterMode::kAnisotropic);

				shaderFlags.set(PBRShaderFlags::HasFeaturesTexture0);
			}

			const bool hasFeaturesTexture1 = pbrMaterial->featuresTexture1 != nullptr && pbrMaterial->featuresTexture1 != graphicsState->GetRuntimeData().defaultTextureWhite;
			if (hasFeaturesTexture1) {
				shadowState->SetPSTexture(9, pbrMaterial->featuresTexture1->rendererTexture);
				shadowState->SetPSTextureAddressMode(9, static_cast<RE::BSGraphics::TextureAddressMode>(pbrMaterial->textureClampMode));
				shadowState->SetPSTextureFilterMode(9, RE::BSGraphics::TextureFilterMode::kAnisotropic);

				shaderFlags.set(PBRShaderFlags::HasFeaturesTexture1);
			}

			{
				shadowState->SetPSConstant(shaderFlags, RE::BSGraphics::ConstantGroupLevel::PerMaterial, lightingPSConstants.PBRFlags);
			}

			{
				std::array<float, 3> PBRParams1;
				PBRParams1[0] = pbrMaterial->GetRoughnessScale();
				PBRParams1[1] = pbrMaterial->GetDisplacementScale();
				PBRParams1[2] = pbrMaterial->GetSpecularLevel();
				shadowState->SetPSConstant(PBRParams1, RE::BSGraphics::ConstantGroupLevel::PerMaterial, lightingPSConstants.PBRParams1);
			}
		}

		{
			const uint32_t bufferIndex = smState->textureTransformCurrentBuffer;

			std::array<float, 4> texCoordOffsetScale;
			texCoordOffsetScale[0] = material->texCoordOffset[bufferIndex].x;
			texCoordOffsetScale[1] = material->texCoordOffset[bufferIndex].y;
			texCoordOffsetScale[2] = material->texCoordScale[bufferIndex].x;
			texCoordOffsetScale[3] = material->texCoordScale[bufferIndex].y;
			shadowState->SetVSConstant(texCoordOffsetScale, RE::BSGraphics::ConstantGroupLevel::PerMaterial, 11);
		}

		if (lightingFlags & static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::CharacterLight)) {
			std::array<float, 4> characterLightParams{};  // in C++, arrays will be zero-initialized
			if (smState->characterLightEnabled) {
				std::copy_n(smState->characterLightParams, 4, characterLightParams.data());
			}
			shadowState->SetPSConstant(characterLightParams, RE::BSGraphics::ConstantGroupLevel::PerMaterial, lightingPSConstants.CharacterLightParams);
		}

		RE::BSGraphics::Renderer::FlushVSConstantGroup(RE::BSGraphics::ConstantGroupLevel::PerMaterial);
		RE::BSGraphics::Renderer::FlushPSConstantGroup(RE::BSGraphics::ConstantGroupLevel::PerMaterial);
		RE::BSGraphics::Renderer::ApplyVSConstantGroup(RE::BSGraphics::ConstantGroupLevel::PerMaterial);
		RE::BSGraphics::Renderer::ApplyPSConstantGroup(RE::BSGraphics::ConstantGroupLevel::PerMaterial);

		return true;
	}

	return false;
}

struct BSLightingShader_SetupGeometry
{
	static void thunk(RE::BSLightingShader* shader, RE::BSRenderPass* pass, uint32_t renderFlags)
	{
		const auto originalTechnique = shader->currentRawTechnique;

		if ((shader->currentRawTechnique & static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::TruePbr)) != 0) {
			shader->currentRawTechnique |= static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::AmbientSpecular);
			shader->currentRawTechnique ^= static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::AnisoLighting);
		}

		shader->currentRawTechnique &= ~0b111000u;
		shader->currentRawTechnique |= (std::min((pass->numLights - 1), 7) << 3);

		func(shader, pass, renderFlags);

		shader->currentRawTechnique = originalTechnique;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct BSLightingShader_GetPixelTechnique
{
	static uint32_t thunk(uint32_t rawTechnique)
	{
		uint32_t pixelTechnique = rawTechnique;

		pixelTechnique &= ~0b111000000u;
		if ((pixelTechnique & static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::ModelSpaceNormals)) == 0) {
			pixelTechnique &= ~static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::Skinned);
		}
		pixelTechnique |= static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::VC);

		return pixelTechnique;
	}
};

void SetupPBRLandscapeTextureParameters(BSLightingShaderMaterialPBRLandscape& material, const TruePBR::PBRTextureSetData& textureSetData, uint32_t textureIndex)
{
	material.displacementScales[textureIndex] = textureSetData.displacementScale;
	material.roughnessScales[textureIndex] = textureSetData.roughnessScale;
	material.specularLevels[textureIndex] = textureSetData.specularLevel;
	material.glintParameters[textureIndex] = textureSetData.glintParameters;
}

void SetupLandscapeTexture(BSLightingShaderMaterialPBRLandscape& material, RE::TESLandTexture& landTexture, uint32_t textureIndex, std::array<TruePBR::PBRTextureSetData*, BSLightingShaderMaterialPBRLandscape::NumTiles>& textureSets)
{
	if (textureIndex >= BSLightingShaderMaterialPBRLandscape::NumTiles) {
		return;
	}
	material.snowColorPaths[textureIndex] = {};

	auto textureSet = Util::GetSeasonalSwap(landTexture.textureSet);
	if (textureSet == nullptr) {
		return;
	}

	auto truePBR = &globals::features::truePBR;
	auto* textureSetData = truePBR->GetPBRTextureSetData(textureSet);
	const bool isPbr = textureSetData != nullptr;

	textureSets[textureIndex] = textureSetData;

	textureSet->SetTexture(BSLightingShaderMaterialPBRLandscape::BaseColorTexture, material.landscapeBaseColorTextures[textureIndex]);
	textureSet->SetTexture(BSLightingShaderMaterialPBRLandscape::NormalTexture, material.landscapeNormalTextures[textureIndex]);

	if (isPbr) {
		textureSet->SetTexture(BSLightingShaderMaterialPBRLandscape::RmaosTexture, material.landscapeRMAOSTextures[textureIndex]);
		textureSet->SetTexture(BSLightingShaderMaterialPBRLandscape::DisplacementTexture, material.landscapeDisplacementTextures[textureIndex]);
		SetupPBRLandscapeTextureParameters(material, *textureSetData, textureIndex);
	}
	material.isPbr[textureIndex] = isPbr;
	if (!isPbr && globals::features::snowCover.loaded && material.landscapeBaseColorTextures[textureIndex] &&
		material.landscapeBaseColorTextures[textureIndex] != globals::game::graphicsState->GetRuntimeData().defaultTextureBlack) {
		const char* path = textureSet->GetTexturePath(RE::BSTextureSet::Texture::kDiffuse);
		material.snowColorPaths[textureIndex] = path && *path ? Util::NormalizeTexturePath(path) : "";
	}

	if (material.landscapeBaseColorTextures[textureIndex] != nullptr) {
		material.numLandscapeTextures = std::max(material.numLandscapeTextures, textureIndex + 1);
	}
}

bool TruePBR::TESObjectLAND_SetupMaterial(RE::TESObjectLAND* land)
{
	if (!settings.Enabled || land == nullptr) {
		return false;
	}

	auto singleton = &globals::features::truePBR;

	bool isPbr = false;
	if (land->loadedData != nullptr) {
		for (uint32_t quadIndex = 0; quadIndex < 4; ++quadIndex) {
			if (land->loadedData->defQuadTextures[quadIndex] != nullptr) {
				if (singleton->IsPBRTextureSet(Util::GetSeasonalSwap(land->loadedData->defQuadTextures[quadIndex]->textureSet))) {
					isPbr = true;
					break;
				}
			} else if (singleton->defaultPbrLandTextureSet != nullptr) {
				isPbr = true;
			}
			for (uint32_t textureIndex = 0; textureIndex < 6; ++textureIndex) {
				if (land->loadedData->quadTextures[quadIndex][textureIndex] != nullptr) {
					if (singleton->IsPBRTextureSet(Util::GetSeasonalSwap(land->loadedData->quadTextures[quadIndex][textureIndex]->textureSet))) {
						isPbr = true;
						break;
					}
				}
			}
		}
	}

	if (!isPbr) {
		return false;
	}

	auto memoryManager = RE::MemoryManager::GetSingleton();

	if (land->loadedData != nullptr && land->loadedData->mesh[0] != nullptr) {
		land->data.flags.set(static_cast<RE::OBJ_LAND::Flag>(8));
		for (uint32_t quadIndex = 0; quadIndex < 4; ++quadIndex) {
			auto* quadMesh = land->loadedData->mesh[quadIndex];
			if (quadMesh == nullptr || quadMesh->GetChildren().empty() || quadMesh->GetChildren()[0] == nullptr)
				continue;

			auto shaderProperty = static_cast<RE::BSLightingShaderProperty*>(memoryManager->Allocate(GetBSLightingShaderPropertyAllocationSize(), 0, false));
			shaderProperty->Ctor();

			{
				BSLightingShaderMaterialPBRLandscape srcMaterial;
				shaderProperty->SetMaterial(&srcMaterial, true);
			}

			auto material = static_cast<BSLightingShaderMaterialPBRLandscape*>(shaderProperty->material);
			const auto& stateData = globals::game::graphicsState->GetRuntimeData();

			for (uint32_t textureIndex = 0; textureIndex < BSLightingShaderMaterialPBRLandscape::NumTiles; ++textureIndex) {
				material->landscapeBaseColorTextures[textureIndex] = stateData.defaultTextureBlack;
				material->landscapeNormalTextures[textureIndex] = stateData.defaultTextureNormalMap;
				material->landscapeDisplacementTextures[textureIndex] = stateData.defaultTextureBlack;
				material->landscapeRMAOSTextures[textureIndex] = stateData.defaultTextureWhite;
			}

			std::array<TruePBR::PBRTextureSetData*, BSLightingShaderMaterialPBRLandscape::NumTiles> textureSets{};

			if (auto defTexture = land->loadedData->defQuadTextures[quadIndex]) {
				SetupLandscapeTexture(*material, *defTexture, 0, textureSets);
			} else {
				SetupLandscapeTexture(*material, *Util::GetDefaultLandTexture(), 0, textureSets);
			}
			for (uint32_t textureIndex = 0; textureIndex < BSLightingShaderMaterialPBRLandscape::NumTiles - 1; ++textureIndex) {
				if (auto landTexture = land->loadedData->quadTextures[quadIndex][textureIndex]) {
					SetupLandscapeTexture(*material, *landTexture, textureIndex + 1, textureSets);
				}
			}

			BSLightingShaderMaterialPBRLandscape::All.Update(material, [&textureSets](auto& registeredTextureSets) {
				registeredTextureSets = textureSets;
			});

			if (globals::game::bEnableLandFade->GetBool()) {
				shaderProperty->unk108 = false;
			}

			bool noLODLandBlend = false;
			auto tes = RE::TES::GetSingleton();
			auto worldSpace = tes->GetRuntimeData2().worldSpace;
			if (worldSpace != nullptr) {
				if (auto terrainManager = worldSpace->GetTerrainManager()) {
					noLODLandBlend = reinterpret_cast<bool*>(terrainManager)[0x36];
				}
			}
			shaderProperty->SetFlags(RE::BSShaderProperty::EShaderPropertyFlag8::kMultiTextureLandscape, true);
			shaderProperty->SetFlags(RE::BSShaderProperty::EShaderPropertyFlag8::kReceiveShadows, true);

			shaderProperty->SetFlags(RE::BSShaderProperty::EShaderPropertyFlag8::kCastShadows, true);
			shaderProperty->SetFlags(RE::BSShaderProperty::EShaderPropertyFlag8::kNoLODLandBlend, noLODLandBlend);

			shaderProperty->SetFlags(RE::BSShaderProperty::EShaderPropertyFlag8::kVertexLighting, true);

			auto geometry = static_cast<RE::BSGeometry*>(quadMesh->GetChildren()[0].get());
			shaderProperty->SetupGeometry(geometry);
			geometry->GetGeometryRuntimeData().shaderProperty = RE::NiPointer(shaderProperty);

			globals::game::smState->shadowSceneNode[0]->AttachObject(geometry);
		}

		return true;
	}

	return false;
}

struct TESForm_GetFormEditorID
{
	static const char* thunk(const RE::TESForm* form)
	{
		auto* singleton = &globals::features::truePBR;
		auto it = singleton->editorIDs.find(form->GetFormID());
		if (it == singleton->editorIDs.cend()) {
			return "";
		}
		return it->second.c_str();
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct TESForm_SetFormEditorID
{
	static bool thunk(RE::TESForm* form, const char* editorId)
	{
		auto* singleton = &globals::features::truePBR;
		singleton->editorIDs[form->GetFormID()] = editorId;
		return func(form, editorId);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

// Probes textureSet on a disposable PBR material; returns true if the required
// diffuse/normal/rmaos slots populated. Caller reuses the probe for SetMaterial.
static bool ProbePBRTextureSet(RE::BGSTextureSet* textureSet, BSLightingShaderMaterialPBR& probeMaterial)
{
	probeMaterial.OnLoadTextureSet(0, textureSet);
	return probeMaterial.diffuseTexture && probeMaterial.normalTexture && probeMaterial.rmaosTexture;
}

struct BSTempEffectSimpleDecal_SetupGeometry
{
	static void thunk(RE::BSTempEffectSimpleDecal* decal, RE::BSGeometry* geometry, RE::BGSTextureSet* textureSet, bool blended)
	{
		func(decal, geometry, textureSet, blended);
		auto* singleton = &globals::features::truePBR;
		auto unknownProperty = geometry->GetGeometryRuntimeData().shaderProperty.get();
		if (auto shaderProperty = unknownProperty->GetRTTI() == globals::rtti::BSLightingShaderPropertyRTTI.get() ? static_cast<RE::BSLightingShaderProperty*>(unknownProperty) : nullptr;
			shaderProperty != nullptr && singleton->IsPBRTextureSet(textureSet)) {
			BSLightingShaderMaterialPBR probeMaterial{};
			if (!ProbePBRTextureSet(textureSet, probeMaterial)) {
				WarnInvalidPBRDecalTextureSetOnce(textureSet);
				return;
			}

			shaderProperty->SetMaterial(&probeMaterial, true);
			auto pbrMaterial = static_cast<BSLightingShaderMaterialPBR*>(shaderProperty->material);

			constexpr static RE::NiColor whiteColor(1.f, 1.f, 1.f);
			*shaderProperty->emissiveColor = whiteColor;
			const bool hasEmissive = pbrMaterial->emissiveTexture != nullptr && pbrMaterial->emissiveTexture != globals::game::graphicsState->GetRuntimeData().defaultTextureBlack;
			shaderProperty->emissiveMult = hasEmissive ? 1.f : 0.f;

			{
				using enum RE::BSShaderProperty::EShaderPropertyFlag8;
				shaderProperty->SetFlags(kParallaxOcclusion, false);
				shaderProperty->SetFlags(kParallax, false);
				shaderProperty->SetFlags(kGlowMap, false);
				shaderProperty->SetFlags(kEnvMap, false);
				shaderProperty->SetFlags(kSpecular, false);

				shaderProperty->SetFlags(kVertexLighting, true);
			}
		}
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct BSTempEffectGeometryDecal_Initialize
{
	static void thunk(RE::BSTempEffectGeometryDecal* decal)
	{
		func(decal);
		auto* singleton = &globals::features::truePBR;

		if (decal->decal != nullptr && singleton->IsPBRTextureSet(decal->texSet)) {
			// Probe before allocating so a mislinked set never allocates a decal property.
			BSLightingShaderMaterialPBR probeMaterial{};
			if (!ProbePBRTextureSet(decal->texSet, probeMaterial)) {
				WarnInvalidPBRDecalTextureSetOnce(decal->texSet);
				return;
			}

			auto shaderProperty = static_cast<RE::BSLightingShaderProperty*>(RE::MemoryManager::GetSingleton()->Allocate(GetBSLightingShaderPropertyAllocationSize(), 0, false));
			shaderProperty->Ctor();

			shaderProperty->SetMaterial(&probeMaterial, true);
			auto pbrMaterial = static_cast<BSLightingShaderMaterialPBR*>(shaderProperty->material);

			constexpr static RE::NiColor whiteColor(1.f, 1.f, 1.f);
			*shaderProperty->emissiveColor = whiteColor;
			const bool hasEmissive = pbrMaterial->emissiveTexture != nullptr && pbrMaterial->emissiveTexture != globals::game::graphicsState->GetRuntimeData().defaultTextureBlack;
			shaderProperty->emissiveMult = hasEmissive ? 1.f : 0.f;

			{
				using enum RE::BSShaderProperty::EShaderPropertyFlag8;

				shaderProperty->SetFlags(kSkinned, true);
				shaderProperty->SetFlags(kDynamicDecal, true);
				shaderProperty->SetFlags(kZBufferTest, true);
				shaderProperty->SetFlags(kZBufferWrite, false);

				shaderProperty->SetFlags(kVertexLighting, true);
			}

			if (auto* alphaProperty = static_cast<RE::NiAlphaProperty*>(decal->decal->GetGeometryRuntimeData().alphaProperty.get())) {
				alphaProperty->alphaFlags = (alphaProperty->alphaFlags & ~0x1FE) | 0xED;
			}

			shaderProperty->SetupGeometry(decal->decal.get());
			decal->decal->GetGeometryRuntimeData().shaderProperty = RE::NiPointer(shaderProperty);
		}
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct TESBoundObject_Clone3D
{
	static RE::NiAVObject* thunk(RE::TESBoundObject* object, RE::TESObjectREFR* ref, bool arg3)
	{
		auto truePBR = &globals::features::truePBR;
		auto* result = func(object, ref, arg3);
		if (result != nullptr && ref != nullptr && ref->data.objectReference != nullptr && ref->data.objectReference->formType == RE::FormType::Static) {
			auto* stat = static_cast<RE::TESObjectSTAT*>(ref->data.objectReference);
			RE::BGSMaterialObject* currentMato = stat->data.materialObj;

			// Resolve PBR MATO data: non-null applies MATO to geometries with
			// fork-before-write protection; null means no PBR config and is a no-op.
			auto* pbrData = (currentMato != nullptr && currentMato->directionalData.singlePass) ? truePBR->GetPBRMaterialObjectData(currentMato) : nullptr;

			if (pbrData != nullptr) {
				RE::BSVisit::TraverseScenegraphGeometries(result, [pbrData, ref](RE::BSGeometry* geometry) {
					if (auto* shaderProperty = static_cast<RE::BSShaderProperty*>(geometry->GetGeometryRuntimeData().shaderProperty.get())) {
						if (shaderProperty->GetMaterialType() == RE::BSShaderMaterial::Type::kLighting &&
							shaderProperty->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kVertexLighting)) {
							if (auto* material = TryGetRegisteredPBRMaterial(shaderProperty, geometry)) {
								const auto ownerFormID = ref->GetFormID();
								const auto applyData = [pbrData, ownerFormID](auto* target, auto& extensions) {
									target->ApplyMaterialObjectData(*pbrData);
									extensions.materialObjectData = pbrData;
									extensions.lastOwnerRefFormID = ownerFormID;
								};
								bool wouldContaminate = false;
								if (!BSLightingShaderMaterialPBR::All.TryUpdate(material, [&](auto& extensions) {
										// Claim and update together so different refs cannot both
										// overwrite an apparently unowned pooled material.
										wouldContaminate = extensions.lastOwnerRefFormID != 0 &&
									                       extensions.lastOwnerRefFormID != ownerFormID &&
									                       extensions.materialObjectData != pbrData;
										if (!wouldContaminate) {
											applyData(material, extensions);
										}
									})) {
									return RE::BSVisit::BSVisitControl::kContinue;
								}

								if (wouldContaminate) {
									// Publish a fully configured unique copy through the engine's
									// ownership path, with engine calls outside the registry lock.
									{
										BSLightingShaderMaterialPBR replacement;
										replacement.CopyMembers(material);
										BSLightingShaderMaterialPBR::All.Update(&replacement, [&](auto& extensions) {
											applyData(&replacement, extensions);
										});
										shaderProperty->SetMaterial(&replacement, true);
									}
									if (!shaderProperty->material) {
										logger::warn("[TruePBR] failed to clone PBR material for ref {:08X}; skipping to avoid contamination", ref->GetFormID());
										return RE::BSVisit::BSVisitControl::kContinue;
									}
								}
							}
						}
					}

					return RE::BSVisit::BSVisitControl::kContinue;
				});
			}
		}
		return result;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct BGSTextureSet_ToShaderTextureSet
{
	static RE::BSShaderTextureSet* thunk(RE::BGSTextureSet* textureSet)
	{
		auto truePBR = &globals::features::truePBR;
		truePBR->currentTextureSet = textureSet;

		return func(textureSet);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

struct BSLightingShaderProperty_OnLoadTextureSet
{
	static void thunk(RE::BSLightingShaderProperty* property, void* a2)
	{
		func(property, a2);

		auto truePBR = &globals::features::truePBR;
		truePBR->currentTextureSet = nullptr;
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

void TruePBR::PostPostLoad()
{
	logger::info("Hooking BGSTextureSet");
	stl::detour_thunk<BGSTextureSet_ToShaderTextureSet>(REL::RelocationID(20905, 21361));

	logger::info("Hooking BSLightingShaderProperty");
	stl::write_vfunc<0x18, BSLightingShaderProperty_LoadBinary>(RE::VTABLE_BSLightingShaderProperty[0]);
	stl::write_vfunc<0x1E, BSLightingShaderProperty_PostLinkObject>(RE::VTABLE_BSLightingShaderProperty[0]);
	stl::write_vfunc<0x2A, BSLightingShaderProperty_GetRenderPasses>(RE::VTABLE_BSLightingShaderProperty[0]);
	stl::write_vfunc<0x2C, BSLightingShaderProperty_GetRenderPasses_LocalMap>(RE::VTABLE_BSLightingShaderProperty[0]);
	stl::detour_thunk<BSLightingShaderProperty_OnLoadTextureSet>(REL::RelocationID(99865, 106510));

	logger::info("Hooking BSLightingShader");
	stl::write_vfunc<0x6, BSLightingShader_SetupGeometry>(RE::VTABLE_BSLightingShader[0]);
	stl::detour_thunk_ignore_func<BSLightingShader_GetPixelTechnique>(REL::RelocationID(101633, 108700));

	logger::info("Hooking TESLandTexture");
	stl::write_vfunc<0x32, TESForm_GetFormEditorID>(RE::VTABLE_TESLandTexture[0]);
	stl::write_vfunc<0x33, TESForm_SetFormEditorID>(RE::VTABLE_TESLandTexture[0]);
	stl::write_vfunc<0x32, TESForm_GetFormEditorID>(RE::VTABLE_BGSTextureSet[0]);
	stl::write_vfunc<0x33, TESForm_SetFormEditorID>(RE::VTABLE_BGSTextureSet[0]);
	stl::write_vfunc<0x32, TESForm_GetFormEditorID>(RE::VTABLE_BGSMaterialObject[0]);
	stl::write_vfunc<0x33, TESForm_SetFormEditorID>(RE::VTABLE_BGSMaterialObject[0]);
	stl::write_vfunc<0x32, TESForm_GetFormEditorID>(RE::VTABLE_BGSLightingTemplate[0]);
	stl::write_vfunc<0x33, TESForm_SetFormEditorID>(RE::VTABLE_BGSLightingTemplate[0]);
	stl::write_vfunc<0x32, TESForm_GetFormEditorID>(RE::VTABLE_TESWeather[0]);
	stl::write_vfunc<0x33, TESForm_SetFormEditorID>(RE::VTABLE_TESWeather[0]);

	logger::info("Hooking BSTempEffectSimpleDecal");
	stl::detour_thunk<BSTempEffectSimpleDecal_SetupGeometry>(REL::RelocationID(29253, 30108));

	logger::info("Hooking BSTempEffectGeometryDecal");
	stl::write_vfunc<0x25, BSTempEffectGeometryDecal_Initialize>(RE::VTABLE_BSTempEffectGeometryDecal[0]);

	logger::info("Hooking TESObjectSTAT");
	stl::write_vfunc<0x4A, TESBoundObject_Clone3D>(RE::VTABLE_TESObjectSTAT[0]);
}

void TruePBR::DataLoaded()
{
	defaultPbrLandTextureSet = RE::TESForm::LookupByEditorID<RE::BGSTextureSet>("DefaultPBRLand");
	SetupDefaultPBRLandTextureSet();
}

void TruePBR::SetupDefaultPBRLandTextureSet()
{
	auto* defaultLandTexture = Util::GetDefaultLandTexture();
	if (!defaultLandTexture)
		return;

	if (!settings.Enabled) {
		if (defaultLandTextureSetReplaced) {
			logger::info("[TruePBR] restoring the default land texture set record");
			defaultLandTexture->textureSet = originalDefaultLandTextureSet;
			defaultLandTextureSetReplaced = false;
		}
		return;
	}

	if (!defaultLandTextureSetReplaced && defaultPbrLandTextureSet != nullptr) {
		logger::info("[TruePBR] replacing default land texture set record with {}", defaultPbrLandTextureSet->GetFormEditorID());
		originalDefaultLandTextureSet = defaultLandTexture->textureSet;
		defaultLandTexture->textureSet = defaultPbrLandTextureSet;
		defaultLandTextureSetReplaced = true;
	}
}

void TruePBR::SetShaderResouces(ID3D11DeviceContext* a_context)
{
	uint32_t mask = extendedRendererState.PSResourceModifiedBits;

	if (mask == 0) [[likely]] {
		// No dirty slots, early exit
		return;
	}

	constexpr uint32_t firstTexture = ExtendedRendererState::FirstPSTexture;
	auto& textures = extendedRendererState.PSTexture;

	while (mask) {
		// Find index of the least significant set bit
		uint32_t batchStart = std::countr_zero(mask);

		// Check for consecutive set bits and batch them
		uint32_t shiftedMask = mask >> batchStart;
		uint32_t batchCount = std::countr_one(shiftedMask);

		// Issue one API call for this batch
		a_context->PSSetShaderResources(
			firstTexture + batchStart,
			batchCount,
			&textures[batchStart]);

		// Clear the bits we just processed
		uint32_t clearMask = ((1u << batchCount) - 1u) << batchStart;
		mask &= ~clearMask;
	}

	// Reset modified bits
	extendedRendererState.PSResourceModifiedBits = 0;
}
