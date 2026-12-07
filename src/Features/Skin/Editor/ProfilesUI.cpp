#include "../Profiles.h"

#include "CSEditor/EditorWindow.h"
#include "Globals.h"
#include "Menu.h"

void SkinProfiles::RunUI(Skin& a_skin, const json& a_request)
{
	try {
		const auto operation = a_request.value("operation", std::string());
		if (Dirty() && (operation == "select" || operation == "selectActor" || operation == "reload")) {
			pendingOperation = a_request;
			return;
		}
		Execute(a_skin, a_request);
	} catch (const std::exception& error) {
		message = error.what();
	}
}

void SkinProfiles::DrawParameters()
{
	const auto fields = SkinMaterials::ParameterTable();
	const auto effective = Compose(draft.key, draft.target.key);
	auto changed = draft.value;
	bool edited = false;
	for (const auto parameter : SkinMaterials::ParameterOrder) {
		const auto index = static_cast<size_t>(parameter);
		ImGui::PushID(static_cast<int>(index));
		const SKSE::stl::scope_exit popID([] { ImGui::PopID(); });
		bool overrideValue = changed.parameters[index].has_value();
		if (ImGui::Checkbox("Override", &overrideValue)) {
			changed.parameters[index] = overrideValue ? std::optional(effective.parameters.values[index]) : std::nullopt;
			edited = true;
		}
		ImGui::SameLine();
		float value = changed.parameters[index].value_or(effective.parameters.values[index]);
		ImGui::BeginDisabled(!overrideValue);
		if (fields[index].integer) {
			bool toggle = value != 0;
			if (ImGui::Checkbox(SkinMaterials::ParameterLabel(index), &toggle)) {
				changed.parameters[index] = float(toggle);
				edited = true;
			}
		} else if (ImGui::SliderFloat(SkinMaterials::ParameterLabel(index), &value, fields[index].minimum, fields[index].maximum, "%.3f")) {
			changed.parameters[index] = value;
			edited = true;
		}
		ImGui::EndDisabled();
	}
	if (draft.layer != "character") {
		ImGui::SeparatorText("Texture resources");
		for (size_t i = 0; i < changed.textures.size(); ++i) {
			ImGui::PushID(static_cast<int>(i + 100));
			const SKSE::stl::scope_exit popID([] { ImGui::PopID(); });
			if (ImGui::Combo(SkinMaterials::TextureLabels()[i], &textureModes[i], "Inherit\0Resource\0CSX default\0") && textureModes[i] != 1) {
				changed.textures[i] = { static_cast<SkinMaterials::TextureMode>(textureModes[i]), {} };
				edited = true;
			}
			if (textureModes[i] == 1) {
				ImGui::InputText("textures/...dds", &textureInputs[i]);
				if (ImGui::Button("Apply resource")) {
					const auto path = SkinMaterials::NormalizeTexturePath(textureInputs[i]);
					if (path.empty())
						throw std::invalid_argument("Enter a complete DDS resource path");
					changed.textures[i] = { SkinMaterials::TextureMode::Resource, path };
					edited = true;
				}
			}
		}
	}
	if (edited)
		Edit(std::move(changed));
}

void SkinProfiles::DrawTextureTools()
{
	if (!ImGui::CollapsingHeader("Texture tools"))
		return;
	ImGui::TextWrapped("Image packing runs in an owned background job. Source images: one 2D image up to 2048 x 2048. Output includes mipmaps; BC7 is optional.");
	ImGui::Checkbox("Pack detail normal + mask", &textureTools.detail);
	ImGui::Checkbox("BC7 compression", &textureTools.compress);
	if (textureTools.detail) {
		ImGui::InputText("Normal image", &textureTools.normal);
		ImGui::InputText("Mask image (optional)", &textureTools.mask);
	} else {
		constexpr std::array labels{ "R: roughness", "G: fuzz", "B: AO", "A: specular" };
		for (size_t i = 0; i < textureTools.channels.size(); ++i) {
			ImGui::PushID(static_cast<int>(i));
			const SKSE::stl::scope_exit popID([] { ImGui::PopID(); });
			ImGui::InputText(labels[i], &textureTools.channels[i]);
			ImGui::SliderFloat("Constant if no image", &textureTools.defaults[i], 0, 1);
		}
	}
	ImGui::InputText("Output resource", &outputTexture);
	bool running;
	{
		std::lock_guard lock(jobMutex);
		running = jobRunning;
	}
	ImGui::BeginDisabled(running);
	const bool pack = ImGui::Button("Pack and save DDS");
	ImGui::EndDisabled();
	if (pack)
		StartPacking(textureTools, outputTexture);
	if (running)
		ImGui::TextUnformatted("Packing texture...");
	ImGui::InputText("Preview image", &sourceImage);
	ImGui::SameLine();
	if (ImGui::Button("Browse image"))
		if (const auto file = SkinEditor::ChooseFile(false, SkinEditor::ImageFilter, L"dds"))
			sourceImage = SkinEditor::UTF8(*file);
	ImGui::Combo("Channel", &previewChannel, "RGB\0Red\0Green\0Blue\0Alpha\0");
	if (ImGui::Button("Refresh channel preview"))
		channelPreview = SkinEditor::ChannelPreview(sourceImage, previewChannel);
	if (channelPreview.view)
		ImGui::Image(reinterpret_cast<ImTextureID>(channelPreview.view.get()), ImVec2(256, 256));
}

void SkinProfiles::Draw(Skin& a_skin)
{
	std::lock_guard lock(mutex);
	try {
		Initialize();
		CollectJob();
		defaults = a_skin.ProfileDefaults();
		bool active = Enabled();
		if (ImGui::Checkbox("Apply material and character profiles", &active))
			SetEnabled(active);
		ImGui::TextWrapped("Profiles default off and require Advanced Skin. Saved profiles remain active with the editor closed. Character scalars apply after the material; character texture edits apply last. A normal-map override takes priority over a diffuse-map override.");
		if (ImGui::Button("Open Advanced Skin settings"))
			globals::menu->SelectFeatureMenu("Advanced Skin");
		if (!a_skin.settings.EnableSkin)
			ImGui::TextUnformatted("Advanced Skin is currently disabled; enable it in its existing settings page to preview lighting.");
		ImGui::InputScalar("Actor reference ID (hex)", ImGuiDataType_U32, &actorID, nullptr, nullptr, "%08X", ImGuiInputTextFlags_CharsHexadecimal);
		if (ImGui::Button("Player"))
			RunUI(a_skin, { { "operation", "selectActor" }, { "actorId", 0x14 } });
		ImGui::SameLine();
		if (ImGui::Button("Inspect actor / refresh surfaces"))
			RunUI(a_skin, { { "operation", "selectActor" }, { "actorId", actorID } });
		ImGui::Text("Character: %s (%s)", draft.name.c_str(), draft.target.text.c_str());
		for (size_t i = 0; i < surfaces.size(); ++i) {
			const auto& surface = surfaces[i];
			ImGui::PushID(static_cast<int>(i));
			const SKSE::stl::scope_exit popID([] { ImGui::PopID(); });
			ImGui::TextUnformatted(surface.label.c_str());
			for (const auto& [label, key] : { std::pair{ "Diffuse", surface.keys.diffuse }, std::pair{ "Normal", surface.keys.normal } }) {
				if (key.empty())
					continue;
				if (ImGui::Selectable((std::string(label) + ": " + key).c_str(), draft.key == key))
					RunUI(a_skin, { { "operation", "select" }, { "key", key } });
			}
		}
		const char* layers[] = { "Material", "Whole character", "Character / texture" };
		int layer = draft.layer == "material" ? 0 : draft.layer == "character" ? 1 :
		                                                                         2;
		if (ImGui::Combo("Edit layer", &layer, layers, 3))
			RunUI(a_skin, { { "operation", "select" }, { "layer", layer == 0 ? "material" : layer == 1 ? "character" :
																										 "characterMaterial" } });
		if (ImGui::Checkbox("Live draft preview", &draft.preview))
			Invalidate();
		ImGui::TextUnformatted(Dirty() ? "Unsaved changes" : "Saved layer");
		for (const auto& [label, operation] : { std::pair{ "Undo", "undo" }, { "Redo", "redo" }, { "Clear layer", "clear" }, { "Revert", "revert" }, { "Save layer", "save" }, { "Reload files", "reload" } }) {
			if (ImGui::Button(label))
				RunUI(a_skin, { { "operation", operation } });
			ImGui::SameLine();
		}
		ImGui::NewLine();
		ImGui::InputText("Material output folder", &outputRoot);
		ImGui::SameLine();
		if (ImGui::Button("Choose folder"))
			if (const auto folder = SkinEditor::ChooseFolder())
				outputRoot = SkinEditor::UTF8(*folder);
		for (const bool save : { false, true }) {
			if (ImGui::Button(save ? "Export layer / character" : "Import material / whole character"))
				if (const auto file = SkinEditor::ChooseFile(save, SkinEditor::CharacterFilter, L"json"))
					RunUI(a_skin, { { "operation", save ? "export" : "import" }, { "path", SkinEditor::UTF8(*file) } });
			ImGui::SameLine();
		}
		ImGui::NewLine();
		DrawParameters();
		DrawTextureTools();
		bool failed;
		{
			std::lock_guard jobLock(jobMutex);
			failed = jobPublishFailed;
		}
		if (failed) {
			if (ImGui::Button("Retry texture save to output folder"))
				RunUI(a_skin, { { "operation", "retryJob" } });
			ImGui::SameLine();
			if (ImGui::Button("Discard packed output"))
				RunUI(a_skin, { { "operation", "discardJob" } });
		}
		if (ImGui::CollapsingHeader("Diagnostics and provenance")) {
			const auto text = Inspect().dump(2, ' ', false, json::error_handler_t::replace);
			ImGui::TextUnformatted(text.c_str());
		}
	} catch (const std::exception& error) {
		message = error.what();
	}
	if (!message.empty())
		ImGui::TextWrapped("%s", message.c_str());
}

bool SkinProfiles::RequestClose()
{
	std::lock_guard lock(mutex);
	if (!Dirty()) {
		draft.preview = false;
		Invalidate();
		return true;
	}
	closeRequested = true;
	return false;
}

void SkinProfiles::DrawClosePrompt()
{
	std::unique_lock lock(mutex);
	if (!closeRequested && !pendingOperation)
		return;
	ImGui::OpenPopup("Unsaved skin edits");
	bool proceed = false;
	if (ImGui::BeginPopupModal("Unsaved skin edits", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
		ImGui::TextUnformatted("Save or discard this skin layer before continuing?");
		if (ImGui::Button("Save")) {
			try {
				Save();
				proceed = true;
			} catch (const std::exception& error) {
				message = error.what();
			}
		}
		ImGui::SameLine();
		if (ImGui::Button("Discard")) {
			draft.value = draft.saved;
			draft.importedCharacter.reset();
			SyncTextureInputs();
			Invalidate();
			proceed = true;
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel")) {
			closeRequested = false;
			pendingOperation.reset();
			ImGui::CloseCurrentPopup();
		}
		if (!message.empty())
			ImGui::TextWrapped("%s", message.c_str());
		if (proceed)
			ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
	}
	if (proceed) {
		const bool close = std::exchange(closeRequested, false);
		if (pendingOperation) {
			const auto operation = *pendingOperation;
			pendingOperation.reset();
			RunUI(globals::features::skin, operation);
		}
		lock.unlock();
		if (close)
			EditorWindow::GetSingleton()->RequestClose();
	}
}
