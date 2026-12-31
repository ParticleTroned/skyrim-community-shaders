#pragma once

class HomePageRenderer
{
public:
	// Social links
	static constexpr const char* DISCORD_URL = "https://discord.com/invite/WjSUaSPaQZ";
	static constexpr const char* GITHUB_URL = "https://github.com/ParticleTroned/skyrim-community-shaders/tree/main-VR";
	static constexpr const char* NEXUS_MODS_URL = "https://www.nexusmods.com/skyrimspecialedition/mods/166950";

	// Font scales
	static constexpr float TITLE_PRIMARY_LINE_FONT_SCALE = 1.85f;
	static constexpr float TITLE_SECONDARY_LINE_FONT_SCALE = 0.85f;

	// Home-page artwork and link widget layout.
	static constexpr float FAULTIER_TARGET_WIDTH_RATIO = 0.24f;
	static constexpr float FAULTIER_MIN_WIDTH = 96.0f;
	static constexpr float FAULTIER_MAX_WIDTH = 180.0f;
	static constexpr float FAULTIER_MAX_HEIGHT = 320.0f;
	static constexpr float HOME_LINK_BUTTON_HEIGHT = 42.0f;
	static constexpr float HOME_LINK_BUTTON_SPACING = 16.0f;
	static constexpr float HOME_LINK_BUTTON_WIDTH = 140.0f;
	static constexpr float HOME_LINK_ROW_PADDING_MARGIN = 40.0f;

	static void RenderHomePage();

private:
	static void RenderWelcomeSection();
};
