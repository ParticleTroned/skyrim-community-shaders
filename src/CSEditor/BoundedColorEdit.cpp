#include "BoundedColorEdit.h"

#include <cstring>

namespace
{
	constexpr float kColorDragSpeed = 1.f / 255.f;

	bool DrawComponents(CSXEditor::BoundedColorState& state, bool hsv, float minimum, float maximum, float width, CSXEditor::ColorEditResult& result)
	{
		auto values = hsv ? state.hsv : state.rgb;
		const std::array ids{ "##X", "##Y", "##Z" };
		const std::array formats = hsv ? std::array{ "H:%.3f", "S:%.3f", "V:%.3f" } : std::array{ "R:%.3f", "G:%.3f", "B:%.3f" };
		const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
		const float componentWidth = std::max((width - gap * 2.f) / 3.f, 1.f);
		bool edited = false;
		for (size_t i = 0; i < values.size(); ++i) {
			if (i != 0)
				ImGui::SameLine(0.f, gap);
			ImGui::SetNextItemWidth(componentWidth);
			edited |= ImGui::DragFloat(ids[i], &values[i], kColorDragSpeed, hsv ? 0.f : minimum,
				hsv && i != 2 ? 1.f : maximum, formats[i], ImGuiSliderFlags_AlwaysClamp);
			result.activated |= ImGui::IsItemActivated();
			ImGui::OpenPopupOnItemClick("options");
		}
		if (edited) {
			if (hsv)
				state.SetHSV(values, minimum, maximum);
			else
				state.SetRGB(values, minimum, maximum);
		}
		return edited;
	}

	void DrawOptions(bool& hsv, CSXEditor::ColorEditResult& result)
	{
		if (ImGui::BeginPopup("options")) {
			const SKSE::stl::scope_exit endPopup([] { ImGui::EndPopup(); });
			if (ImGui::MenuItem("RGB", nullptr, !hsv))
				hsv = false;
			if (ImGui::MenuItem("HSV", nullptr, hsv))
				hsv = true;
			ImGui::Separator();
			result.reset |= ImGui::MenuItem("Reset to Global");
		}
	}
}

CSXEditor::ColorEditResult CSXEditor::DrawBoundedColorEdit3(const char* label, float color[3], float minimum, float maximum)
{
	ColorEditResult result;
	if (!Util::IsFinite(minimum) || !Util::IsFinite(maximum) || minimum < 0.f || maximum <= minimum) {
		ImGui::TextDisabled("%s: invalid colour range", label);
		return result;
	}
	ImGui::PushID(label);
	const SKSE::stl::scope_exit popId([] { ImGui::PopID(); });
	ImGui::BeginGroup();
	const SKSE::stl::scope_exit endGroup([] { ImGui::EndGroup(); });

	auto* storage = ImGui::GetStateStorage();
	const ImGuiID hueId = ImGui::GetID("##Hue");
	const ImGuiID saturationId = ImGui::GetID("##Saturation");
	const ImGuiID modeId = ImGui::GetID("##HSV");
	const ImGuiID cachedId = ImGui::GetID("##Cached");
	const std::array rgbIds{ ImGui::GetID("##Red"), ImGui::GetID("##Green"), ImGui::GetID("##Blue") };
	const std::array referenceIds{ ImGui::GetID("##OriginalH"), ImGui::GetID("##OriginalS"), ImGui::GetID("##OriginalV") };
	const std::array original{ color[0], color[1], color[2] };
	BoundedColorState state;
	bool sameColor = storage->GetBool(cachedId);
	if (sameColor) {
		for (size_t i = 0; i < original.size(); ++i)
			sameColor &= original[i] == storage->GetFloat(rgbIds[i]);
	}
	// An external change or undo must not inherit another colour's achromatic hue.
	if (sameColor) {
		state.hsv[0] = storage->GetFloat(hueId);
		state.hsv[1] = storage->GetFloat(saturationId);
	}
	state.SetRGB(original, minimum, maximum);
	bool hsv = storage->GetBool(modeId);
	const bool originalMode = hsv;
	const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
	const float buttonSize = ImGui::GetFrameHeight();
	bool edited = DrawComponents(state, hsv, minimum, maximum, std::max(ImGui::CalcItemWidth() - buttonSize - gap, 1.f), result);
	ImGui::SameLine(0.f, gap);
	if (ImGui::ColorButton("##Swatch", ImVec4(state.rgb[0], state.rgb[1], state.rgb[2], 1.f), ImGuiColorEditFlags_NoAlpha)) {
		for (size_t i = 0; i < state.hsv.size(); ++i)
			storage->SetFloat(referenceIds[i], state.hsv[i]);
		ImGui::OpenPopup("picker");
	}
	ImGui::OpenPopupOnItemClick("options");
	if (ImGui::BeginDragDropTarget()) {
		const SKSE::stl::scope_exit endTarget([] { ImGui::EndDragDropTarget(); });
		const auto accept = [&](const char* type, int size) {
			if (const auto* payload = ImGui::AcceptDragDropPayload(type); payload && payload->DataSize == size) {
				std::array<float, 3> dropped;
				std::memcpy(dropped.data(), payload->Data, sizeof(float) * dropped.size());
				state.SetRGB(dropped, minimum, maximum);
				edited = result.activated = true;
			}
		};
		accept(IMGUI_PAYLOAD_TYPE_COLOR_3F, static_cast<int>(sizeof(float) * 3));
		accept(IMGUI_PAYLOAD_TYPE_COLOR_4F, static_cast<int>(sizeof(float) * 4));
	}
	ImGui::SameLine(0.f, gap);
	ImGui::TextUnformatted(label);
	ImGui::OpenPopupOnItemClick("options");
	DrawOptions(hsv, result);

	if (ImGui::BeginPopup("picker")) {
		const SKSE::stl::scope_exit endPopup([] { ImGui::EndPopup(); });
		ImGui::TextUnformatted(label);
		// Scale the native picker to the registered multiplier range; fields own numeric entry.
		std::array picker{ state.hsv[0], state.hsv[1], state.hsv[2] / maximum, 1.f };
		const std::array reference{ storage->GetFloat(referenceIds[0]), storage->GetFloat(referenceIds[1]), storage->GetFloat(referenceIds[2]) / maximum, 1.f };
		ImGui::SetNextItemWidth(buttonSize * 12.f);
		if (ImGui::ColorPicker4("##Picker", picker.data(), ImGuiColorEditFlags_InputHSV | ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoOptions, reference.data())) {
			state.SetHSV({ picker[0], picker[1], picker[2] * maximum }, minimum, maximum);
			edited = true;
		}
		result.activated |= ImGui::IsItemActivated();
		if (ImGui::RadioButton("RGB", !hsv))
			hsv = false;
		ImGui::SameLine();
		if (ImGui::RadioButton("HSV", hsv))
			hsv = true;
		edited |= DrawComponents(state, hsv, minimum, maximum, buttonSize * 12.f, result);
		auto hex = state.rgb;
		for (auto& component : hex)
			component = std::min(component, 1.f);
		if (ImGui::ColorEdit3("Hex (0..1)", hex.data(), ImGuiColorEditFlags_DisplayHex | ImGuiColorEditFlags_InputRGB | ImGuiColorEditFlags_NoSmallPreview | ImGuiColorEditFlags_NoPicker | ImGuiColorEditFlags_NoOptions | ImGuiColorEditFlags_NoDragDrop)) {
			state.SetRGB(hex, minimum, maximum);
			edited = true;
		}
		result.activated |= ImGui::IsItemActivated();
		DrawOptions(hsv, result);
	}
	if (hsv != originalMode)
		storage->SetBool(modeId, hsv);
	if (edited) {
		storage->SetBool(cachedId, true);
		storage->SetFloat(hueId, state.hsv[0]);
		storage->SetFloat(saturationId, state.hsv[1]);
		for (size_t i = 0; i < state.rgb.size(); ++i) {
			storage->SetFloat(rgbIds[i], state.rgb[i]);
			color[i] = state.rgb[i];
		}
		result.changed = state.rgb != original;
	}
	return result;
}
