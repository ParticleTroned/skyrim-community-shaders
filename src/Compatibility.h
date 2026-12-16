#pragma once

#include <Windows.h>
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <system_error>

/**
 * @file Compatibility.h
 * @brief Plugin detection for startup and feature-local compatibility.
 */
namespace Compatibility
{
	/** @brief A plugin checked for compatibility and an optional conflict reason. */
	struct IncompatiblePlugin
	{
		const wchar_t* dll;         ///< DLL path relative to Data/SKSE/Plugins.
		std::string_view reason{};  ///< Shown to the user; empty when the rationale is not recorded.
	};

	/** @brief A loaded Shadow Fixes DLL owns receiver repair; only CSX's repair yields. */
	inline constexpr IncompatiblePlugin shadowFixes{ L"ShadowFixes.dll" };

	/** @brief External depth reversal cannot share CSX's depth-convention ownership. */
	inline constexpr IncompatiblePlugin externalReverseZ{
		L"skyrim-runtime-extender/reversed_z.dll", "external Reverse Z conflicts with CSX's depth handling; use CSX's built-in Reverse Z instead"
	};

	/** @brief Installed or loaded matches stop CSX startup before hooks and features initialize.
	 * Feature-local conflicts such as SPS remain with their owning features.
	 */
	inline constexpr IncompatiblePlugin incompatiblePlugins[] = {
		{ L"ShaderTools.dll" },
		{ L"SSEShaderTools.dll" },
		{ L"SkyrimUpscaler.dll" },
		{ L"EVLaS.dll", "superseded by Sky Sync" },
		{ L"AELAS.dll", "superseded by Sky Sync" },
		{ L"SSEReShadeHelper.dll" },
		{ L"TAASharpen.dll" },
		{ L"NVIDIA_Reflex.dll" },
		{ L"MARA.dll" },
		{ L"NativeMeshLightFlickerFix.dll",
			"superseded by Light Limit Fix; both replace the same lighting hooks" },
		{ L"CSSpotlightFix.dll",
			"Disable CS Spotlight Fade Fix in your mod manager, then restart Skyrim. "
			"This mod is superseded by CSX Visuals: open Visuals > Global > Lighting, "
			"enable Show Detailed Lighting Controls, and adjust Spotlights and Linear Spotlights" },
		{ L"NMN_DeformableTerrain.dll",
			"Dynamic Terrain Deformation is not supported alongside CSX Terrain Blending" },
		{ L"HorizonFix.dll",
			"HorizonFix is superseded by CSX's built-in Water Horizon implementation. "
			"Disable HorizonFix in your mod manager, then restart Skyrim. "
			"Find the replacement controls under Visuals > Global > Water > Water Horizon" },
		externalReverseZ
	};

	/** @brief Checks loaded modules without loading or retaining the other plugin. */
	inline bool IsLoaded(const IncompatiblePlugin& plugin)
	{
		return GetModuleHandleW(std::filesystem::path(plugin.dll).filename().c_str()) != nullptr;
	}

	/** @brief A nonzero error means presence could not be established safely. */
	struct PluginProbe
	{
		bool present{};
		std::error_code error;
	};

	/** @brief Detects loaded or installed plugins without running their DLL entry points. */
	inline PluginProbe ProbePlugin(const IncompatiblePlugin& plugin, const std::filesystem::path& pluginsPath)
	{
		if (IsLoaded(plugin))
			return { true, {} };
		const auto attributes = GetFileAttributesW((pluginsPath / plugin.dll).c_str());
		if (attributes != INVALID_FILE_ATTRIBUTES)
			return { (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0, {} };
		const auto error = GetLastError();
		if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
			return {};
		return { false, std::error_code(static_cast<int>(error), std::system_category()) };
	}

	/** @brief Identifies the standalone Detail Maps v2 pack by its original credits. */
	inline PluginProbe ProbeStandaloneDetailMaps(const std::filesystem::path& dataPath)
	{
		const auto path = dataPath / L"Shaders" / L"DetailMaps" / L"Sets" / L"CREDITS.md";
		const auto attributes = GetFileAttributesW(path.c_str());
		if (attributes == INVALID_FILE_ATTRIBUTES) {
			const auto error = GetLastError();
			if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
				return {};
			return { false, std::error_code(static_cast<int>(error), std::system_category()) };
		}
		if (attributes & FILE_ATTRIBUTE_DIRECTORY)
			return {};
		std::ifstream file(path, std::ios::binary);
		if (!file)
			return { false, std::make_error_code(std::errc::io_error) };
		std::array<char, 4096> buffer{};
		file.read(buffer.data(), buffer.size());
		if (file.bad())
			return { false, std::make_error_code(std::errc::io_error) };
		const std::string_view contents(buffer.data(), static_cast<size_t>(file.gcount()));
		constexpr std::array sources{ "ambientCG.com", "Rock050", "Wood058", "Leather030", "Metal050C",
			"Fabric030", "Plaster001", "Bark012", "Concrete040" };
		return { contents.starts_with("# Detail map sources") && std::ranges::all_of(sources, [&](auto source) {
					return contents.find(source) != std::string_view::npos;
				}),
			{} };
	}
}
