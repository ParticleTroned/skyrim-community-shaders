#include "ThemeCursor.h"
#include "Globals.h"
#include "IconLoader.h"
#include "Menu.h"
#include "Utils/FileSystem.h"
#include "Utils/PathValidation.h"
#include "Utils/StringUtils.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <imgui.h>
#include <string>
#include <winrt/base.h>
namespace MenuUI::ThemeCursor
{
	namespace
	{
		struct Cursor
		{
			winrt::com_ptr<ID3D11ShaderResourceView> texture;
			ImVec2 size{};
			ImVec2 hotspot{};
		};
		struct Definition
		{
			ImGuiMouseCursor type;
			const char* file;
			ImVec2 hotspot;
		};
		const std::array definitions{
			Definition{ ImGuiMouseCursor_Arrow, "cursor.png", { 3, 2.2f } },
			Definition{ ImGuiMouseCursor_TextInput, "cursor_text.png", { 12, 12 } },
			Definition{ ImGuiMouseCursor_ResizeAll, "cursor_resize_all.png", { 12, 12 } },
			Definition{ ImGuiMouseCursor_ResizeNS, "cursor_resize_ns.png", { 12, 12 } },
			Definition{ ImGuiMouseCursor_ResizeEW, "cursor_resize_ew.png", { 12, 12 } },
			Definition{ ImGuiMouseCursor_ResizeNESW, "cursor_resize_nesw.png", { 12, 12 } },
			Definition{ ImGuiMouseCursor_ResizeNWSE, "cursor_resize_nwse.png", { 12, 12 } },
			Definition{ ImGuiMouseCursor_Hand, "cursor_hand.png", { 10.6f, 2.2f } },
			Definition{ ImGuiMouseCursor_NotAllowed, "cursor_not_allowed.png", { 12, 12 } }
		};
		std::array<Cursor, ImGuiMouseCursor_COUNT> cursors;
		std::string loadedTheme;
		ID3D11Device* loadedDevice = nullptr;
		bool prepared = false;
	}
	void Reset()
	{
		cursors = {};
		loadedTheme.clear();
		loadedDevice = nullptr;
		prepared = false;
	}
	void Prepare(const Menu& menu)
	{
		if (!menu.GetTheme().UseCustomCursor) {
			if (prepared)
				Reset();
			return;
		}
		auto* device = globals::d3d::device;
		if (!device)
			return;
		const auto& selected = menu.GetSettings().SelectedThemePreset;
		if (prepared && selected == loadedTheme && device == loadedDevice)
			return;
		std::array<Cursor, ImGuiMouseCursor_COUNT> next;
		try {
			const auto directory = Util::PathHelpers::GetThemesPath();
			const auto theme = Util::IsSinglePathComponent(selected) ? selected : "Default";
			for (const auto& definition : definitions) {
				auto path = directory / theme / definition.file;
				if (!std::filesystem::exists(path))
					path = directory / "Default" / definition.file;
				if (!std::filesystem::exists(path))
					continue;
				if (!Util::IsPathWithinDirectory(directory, path))
					continue;
				auto& slot = next[definition.type];
				const auto assetTheme = path.parent_path().filename();
				const bool angular = assetTheme == "DragonBlood" || assetTheme == "DwemerBronze" || assetTheme == "NordicFrost";
				slot.hotspot = angular ?
				                   (definition.type == ImGuiMouseCursor_Arrow || definition.type == ImGuiMouseCursor_Hand ? ImVec2{ 2, 2 } : ImVec2{ 16, 16 }) :
				                   definition.hotspot;
				ID3D11ShaderResourceView* texture = nullptr;
				if (Util::IconLoader::LoadTextureFromFile(device, path.string().c_str(), &texture, slot.size, 256))
					slot.texture.attach(texture);
				else
					logger::warn("Could not load theme cursor {}", path.filename().string());
			}
		} catch (const std::exception& error) {
			logger::warn("Theme cursors unavailable: {}", error.what());
		}
		cursors = std::move(next);
		loadedTheme = selected;
		loadedDevice = device;
		prepared = true;
	}
	void Draw(const Menu& menu)
	{
		if (!menu.GetTheme().UseCustomCursor || !ImGui::GetIO().MouseDrawCursor || !ImGui::IsMousePosValid())
			return;
		const auto type = ImGui::GetMouseCursor();
		if (type <= ImGuiMouseCursor_None || type >= ImGuiMouseCursor_COUNT || !cursors[type].texture)
			return;
		const auto& cursor = cursors[type];
		const float configured = menu.GetTheme().CursorScale;
		const float styleScale = ImGui::GetStyle().MouseCursorScale;
		const float scale = (std::isfinite(configured) ? std::clamp(configured, .5f, 4.0f) : 1.0f) *
		                    (std::isfinite(styleScale) ? std::clamp(styleScale, .5f, 4.0f) : 1.0f);
		const ImVec2 size{ cursor.size.x * scale, cursor.size.y * scale };
		const ImVec2 position{ std::floor(ImGui::GetIO().MousePos.x - cursor.hotspot.x * scale),
			std::floor(ImGui::GetIO().MousePos.y - cursor.hotspot.y * scale) };
		ImGui::GetForegroundDrawList()->AddImage(cursor.texture.get(), position, { position.x + size.x, position.y + size.y });
		ImGui::SetMouseCursor(ImGuiMouseCursor_None);
	}
}
