#pragma once

#include "RE/D/DialogueMenu.h"
#include "RE/R/RaceSexMenu.h"
#include <string_view>

namespace UpscalingDetail
{
	inline constexpr std::string_view kSkyrimPresentationMenuNames[] = {
		"Journal Menu",
		"StatsMenu",
		"InventoryMenu",
		"MagicMenu",
		"FavoritesMenu",
		"TweenMenu",
		"Book Menu",
		"ContainerMenu",
		"BarterMenu",
		"GiftMenu",
		"Sleep/Wait Menu",
		"Crafting Menu",
		"Lockpicking Menu",
		"Training Menu",
		"LevelUp Menu",
		RE::DialogueMenu::MENU_NAME,
		"MessageBoxMenu",
		RE::RaceSexMenu::MENU_NAME,
		"Tutorial Menu",
		"Credits Menu",
		"CalibrationOptionMenu",
		"Console",
		// SKSE hosts mod-provided Scaleform menus, including Alternate Perspective, here.
		"CustomMenu",
	};
	inline constexpr std::string_view kVRActivationPromptMenuName = "WSActivateRollover";

}
