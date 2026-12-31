#include "HomePageRenderer.h"
#include "PCH.h"
#include "SettingsPage.h"
#include "Utils/WinApi.h"

#include <cmath>
#include <cstring>
#include <imgui.h>
#include <imgui_internal.h>

#include "Globals.h"
#include "Menu.h"
#include "Menu/RenderDocShortcut.h"
#include "Plugin.h"
#include "State.h"
#include "Util.h"
#include "Utils/UI.h"

#include <algorithm>
#include <array>
#include <format>
#include <initializer_list>
#include <string>

namespace
{
	float CenteredTextX(float windowWidth, float textWidth)
	{
		return std::max(0.0f, (windowWidth - textWidth) * 0.5f);
	}

	void DrawCenteredText(const char* text, float left, float width, const ImVec4& color, bool italic = false)
	{
		const float slant = italic ? ImGui::GetTextLineHeight() * .18f : 0;
		const float wrapWidth = std::max(1.0f, width - slant);
		ImGui::PushTextWrapPos(-1);
		const SKSE::stl::scope_exit restoreWrap([] { ImGui::PopTextWrapPos(); });
		auto* draw = ImGui::GetWindowDrawList();
		const int start = draw->VtxBuffer.Size;
		const float top = ImGui::GetCursorScreenPos().y;
		const float localTop = ImGui::GetCursorPosY();
		const char* end = text + std::strlen(text);
		int row = 0;
		for (const char* line = text; line < end; ++row) {
			const char* paragraphEnd = std::find(line, end, '\n');
			const char* lineEnd = ImGui::GetFont()->CalcWordWrapPosition(ImGui::GetFontSize(), line, paragraphEnd, wrapWidth);
			if (lineEnd == line && line < paragraphEnd) {
				unsigned int character;
				lineEnd += std::max(1, ImTextCharFromUtf8(&character, line, paragraphEnd));
			}
			const auto size = ImGui::CalcTextSize(line, lineEnd, false);
			ImGui::SetCursorPos({ left + CenteredTextX(width, size.x + slant), localTop + row * ImGui::GetTextLineHeight() });
			ImGui::TextColored(color, "%.*s", static_cast<int>(lineEnd - line), line);
			line = lineEnd;
			while (line < paragraphEnd && (*line == ' ' || *line == '\t'))
				++line;
			if (line == paragraphEnd && line < end)
				++line;
		}
		if (italic) {
			const float height = ImGui::GetTextLineHeight();
			for (int i = start; i < draw->VtxBuffer.Size; ++i) {
				auto& vertex = draw->VtxBuffer[i];
				vertex.pos.x += (height - std::fmod(std::max(0.0f, vertex.pos.y - top), height)) * .18f;
			}
		}
	}

	void DrawCenteredTextColored(const char* text, float windowWidth, const ImVec4& color)
	{
		DrawCenteredText(text, ImGui::GetStyle().WindowPadding.x, windowWidth - ImGui::GetStyle().WindowPadding.x * 2, color);
	}

	void DrawCenteredItalicTextLine(const char* text, float windowWidth, const ImVec4& color)
	{
		DrawCenteredText(text, ImGui::GetStyle().WindowPadding.x, windowWidth - ImGui::GetStyle().WindowPadding.x * 2, color, true);
	}

	void DrawCenteredItalicTextBlock(std::initializer_list<const char*> lines, float windowWidth, const ImVec4& color)
	{
		for (const char* line : lines) {
			DrawCenteredItalicTextLine(line, windowWidth, color);
		}
	}

}

void HomePageRenderer::RenderHomePage()
{
	MenuUI::SettingsPage page("Home", {});
	if (page.Is("overview"))
		RenderWelcomeSection();
}

void HomePageRenderer::RenderWelcomeSection()
{
	static MenuUI::ActionFeedback feedback;
	const float scale = Util::GetUIScale();
	auto menu = Menu::GetSingleton();
	const auto& theme = menu->GetTheme();
	const ImVec4 titleColor = theme.StatusPalette.InfoColor;
	const ImVec4 forkNoticeColor = theme.Palette.Text;

	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * scale, 8.0f * scale));

	// Main title - centered with safe font handling
	ImGuiIO& io = ImGui::GetIO();
	ImFont* titleFont = nullptr;

	// Safely check if we have multiple fonts and the second one is valid
	if (io.Fonts && io.Fonts->Fonts.Size > 1 && io.Fonts->Fonts[1] != nullptr) {
		titleFont = io.Fonts->Fonts[1];
	}

	// Only push font if we have a valid one, otherwise use default scaled
	if (titleFont) {
		ImGui::PushFont(titleFont, titleFont->LegacySize);
	}

	ImVec2 windowSize = ImGui::GetWindowSize();
	const char* forkTitle = Plugin::DISPLAY_NAME.data();
	const char* forkVersion = Plugin::FORK_VERSION.data();
	const float titleLineGap = 2.0f * scale;

	ImGui::SetWindowFontScale(TITLE_PRIMARY_LINE_FONT_SCALE);
	DrawCenteredTextColored(forkTitle, windowSize.x, titleColor);

	ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y + titleLineGap);
	ImGui::SetWindowFontScale(TITLE_SECONDARY_LINE_FONT_SCALE);
	DrawCenteredTextColored(forkVersion, windowSize.x, titleColor);

	// Only pop font if we pushed one
	if (titleFont) {
		ImGui::PopFont();
	}

	// Reset text scale back to normal
	ImGui::SetWindowFontScale(1.0f);

	// Intro text - centered line-by-line so the fork notice remains visually aligned.
	DrawCenteredItalicTextBlock({
									"This is an unofficial fork of Community Shaders focussed on VR, performance and customisability.",
									"Not affiliated with or endorsed by the Community Shaders team",
									"\xE2\x80\x93 Visit their Discord to get the Original and support their efforts \xE2\x80\x93",
								},
		windowSize.x, forkNoticeColor);

	ImGui::Spacing();

	// Faultier artwork - centered with proper error checking.
	bool faultierAvailable = false;
	if (menu && menu->uiIcons.faultier.texture != nullptr &&
		menu->uiIcons.faultier.size.x > 0 && menu->uiIcons.faultier.size.y > 0) {
		faultierAvailable = true;
	}

	const auto& style = ImGui::GetStyle();
	const float linkButtonHeight = HOME_LINK_BUTTON_HEIGHT * scale;
	// Keep the links and third-party heading visible below the artwork.
	const float footerHeight = linkButtonHeight + ImGui::GetFrameHeight() + style.ItemSpacing.y * 4;
	const ImVec2 originalSize = faultierAvailable ? menu->uiIcons.faultier.size : ImVec2(FAULTIER_MAX_WIDTH, FAULTIER_MAX_HEIGHT);
	const float aspectRatio = originalSize.y / originalSize.x;
	const float maxAllowedWidth = std::max(1.0f, windowSize.x - HOME_LINK_ROW_PADDING_MARGIN * scale);
	const float upperWidth = std::min(FAULTIER_MAX_WIDTH * scale, maxAllowedWidth);
	const float lowerWidth = std::min(FAULTIER_MIN_WIDTH * scale, upperWidth);
	float targetWidth = std::clamp(windowSize.x * FAULTIER_TARGET_WIDTH_RATIO, lowerWidth, upperWidth);
	float targetHeight = targetWidth * aspectRatio;
	const float maxHeight = std::max(1.0f, std::min(FAULTIER_MAX_HEIGHT * scale, ImGui::GetContentRegionAvail().y - footerHeight));
	if (targetHeight > maxHeight) {
		targetHeight = maxHeight;
		targetWidth = targetHeight / aspectRatio;
	}
	const ImVec2 imageSize(targetWidth, targetHeight);
	ImGui::SetCursorPosX(CenteredTextX(windowSize.x, imageSize.x));
	if (faultierAvailable)
		ImGui::Image(menu->uiIcons.faultier.texture, imageSize);
	else
		ImGui::Dummy(imageSize);

	ImGui::Spacing();

	struct HomeLink
	{
		const char* label;
		const char* url;
		const char* tooltip;
	};
	constexpr std::array<HomeLink, 3> links{ {
		{ "GitHub##HomeGitHubButton", GITHUB_URL, "Open the CSX GitHub repository." },
		{ "Nexus Mods##HomeNexusModsButton", NEXUS_MODS_URL, "Open the CSX Nexus Mods page." },
		{ "Discord##HomeDiscordButton", DISCORD_URL, "Open the MGO Discord invite." },
	} };
	const float linkButtonSpacing = HOME_LINK_BUTTON_SPACING * scale;
	float minimumButtonWidth = 0;
	for (const auto& link : links)
		minimumButtonWidth = std::max(minimumButtonWidth, ImGui::CalcTextSize(link.label, nullptr, true).x + style.FramePadding.x * 2);
	const float linkCount = static_cast<float>(links.size());
	const float availableButtonWidth = (windowSize.x - style.WindowPadding.x * 2 - linkButtonSpacing * (linkCount - 1)) / linkCount;
	const float linkButtonWidth = std::max(minimumButtonWidth, std::min(HOME_LINK_BUTTON_WIDTH * scale, availableButtonWidth));
	const float linkRowWidth = linkButtonWidth * linkCount + linkButtonSpacing * (linkCount - 1);
	ImGui::SetCursorPosX(CenteredTextX(windowSize.x, linkRowWidth));
	for (size_t i = 0; i < links.size(); ++i) {
		if (i > 0)
			ImGui::SameLine(0.0f, linkButtonSpacing);
		const auto& link = links[i];
		if (Util::ButtonWithFlash(link.label, ImVec2(linkButtonWidth, linkButtonHeight)))
			feedback.error = !Util::OpenInShell(link.url, feedback.message);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted(link.tooltip);
	}
	feedback.Draw();

	ImGui::Spacing();
	const char* technologiesLabel = "Third-party technologies##HomeThirdPartyTechnologies";
	const float technologiesWidth = ImGui::CalcTextSize(technologiesLabel, nullptr, true).x + ImGui::GetTreeNodeToLabelSpacing();
	ImGui::SetCursorPosX(CenteredTextX(windowSize.x, technologiesWidth));
	if (ImGui::TreeNodeEx(technologiesLabel, ImGuiTreeNodeFlags_NoTreePushOnOpen)) {
		DrawCenteredTextColored("Includes NVIDIA DLSS / NGX and NVIDIA Reflex technology. NVIDIA GeForce RTX is a trademark of NVIDIA Corporation.", windowSize.x, forkNoticeColor);
		DrawCenteredTextColored("Includes AMD FidelityFX Super Resolution (FSR) technology. AMD, FidelityFX and Radeon are trademarks of Advanced Micro Devices, Inc.", windowSize.x, forkNoticeColor);
		DrawCenteredTextColored("NVIDIA and AMD components retain their own licences. Licence files and third-party notices are included with their components.", windowSize.x, Util::Color::SecondaryText());
	}

	// Pop the style var we pushed at the start
	ImGui::PopStyleVar();
	// Close RenderWelcomeSection()
}
