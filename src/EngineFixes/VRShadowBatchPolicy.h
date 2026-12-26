#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace VRShadowBatch
{
	inline constexpr std::uint32_t kUtilityTechniqueStart = 0x2B;
	inline constexpr std::uint32_t kRenderShadowmap = 1U << 14;
	inline constexpr std::uint32_t kTreeAnim = 1U << 26;

	constexpr bool IsLightlessUtility(bool a_utility, std::uint8_t a_lights, std::uint8_t a_shadowLights)
	{
		return a_utility && a_lights == 0 && a_shadowLights == 0;
	}

	/** Utility setup reads the fade node only for tree animation in the active technique. */
	constexpr bool IsAnimatedTreeShadow(std::uint32_t a_technique)
	{
		constexpr auto required = kRenderShadowmap | kTreeAnim;
		return a_technique >= kUtilityTechniqueStart && ((a_technique - kUtilityTechniqueStart) & required) == required;
	}

	/** Only lightless utility shadow-map draws can discard the borrowed light-array pointer. */
	constexpr bool IsIsolatedShadowPass(bool a_utility, std::uint32_t a_technique, std::uint8_t a_lights, std::uint8_t a_shadowLights)
	{
		return IsLightlessUtility(a_utility, a_lights, a_shadowLights) && a_technique >= kUtilityTechniqueStart &&
		       ((a_technique - kUtilityTechniqueStart) & kRenderShadowmap) != 0;
	}

	/** Match native VR bucket selection without touching the renderer's technique map. */
	constexpr std::uint32_t BucketIndex(std::uint64_t a_geometryShaderFlags, std::uint16_t a_alphaFlags)
	{
		return (a_geometryShaderFlags & (1ULL << 54)) != 0 ? 4U :
		                                                     static_cast<std::uint32_t>((a_geometryShaderFlags >> 35) & 2U) | ((a_alphaFlags >> 9) & 1U);
	}

	constexpr std::uint64_t BucketKey(std::uint32_t a_technique, std::uint32_t a_bucket)
	{
		return (static_cast<std::uint64_t>(a_technique) << 32) | a_bucket;
	}

	struct HookSite
	{
		std::uintptr_t rva;
		std::array<std::uint8_t, 16> prefix;
	};

	inline constexpr std::array kHookSites{
		HookSite{ 0x1348200, { 0x40, 0x56, 0x57, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x40, 0x48, 0xC7, 0x44, 0x24, 0x30, 0xFE, 0xFF } },
		HookSite{ 0x13482E0, { 0x40, 0x56, 0x57, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x40, 0x48, 0xC7, 0x44, 0x24, 0x30, 0xFE, 0xFF } },
		HookSite{ 0x1347FE0, { 0x4C, 0x8B, 0xDC, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x50 } },
		HookSite{ 0x1348140, { 0x40, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0xC7, 0x44, 0x24, 0x20, 0xFE } },
		HookSite{ 0x1348B70, { 0x48, 0x83, 0xEC, 0x68, 0x4C, 0x89, 0x64, 0x24, 0x48, 0x8B, 0xC2, 0x4C, 0x89, 0x6C, 0x24, 0x40 } },
		HookSite{ 0x1349270, { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x4C } },
		HookSite{ 0x1347E60, { 0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0xC7, 0x44, 0x24, 0x20, 0xFE } }
	};
	inline constexpr HookSite kContiguousGroups{ 0x134834B, { 0x8B, 0x44, 0x24, 0x60, 0x4C, 0x8D, 0x04, 0x40, 0x49, 0xC1, 0xE0, 0x04, 0x4C, 0x03, 0x47, 0x08 } };

	constexpr bool Matches(std::span<const std::uint8_t> a_code, const HookSite& a_site)
	{
		if (a_code.size() < a_site.prefix.size())
			return false;
		for (std::size_t i = 0; i < a_site.prefix.size(); ++i) {
			if (a_code[i] != a_site.prefix[i])
				return false;
		}
		return true;
	}
}
