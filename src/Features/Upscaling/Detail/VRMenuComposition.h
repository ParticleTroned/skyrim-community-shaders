#pragma once

#include "RE/Skyrim.h"
#include <array>
#include <cstdint>
#include <d3d11.h>
#include <string_view>

namespace UpscalingDetail
{
	struct VRMenuCompositionTargetMatch
	{
		bool matched = false;
		RE::RENDER_TARGETS::RENDER_TARGET target = RE::RENDER_TARGETS::kMENUBG;
		std::string_view name = "unknown";
		uint32_t width = 0;
		uint32_t height = 0;
		uint32_t mipLevels = 0;
		uint32_t arraySize = 0;
		uint32_t samples = 0;
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
		std::uintptr_t viewIdentity = 0;
		std::uintptr_t resourceIdentity = 0;
		bool usesTextureCopy = false;
	};
	inline constexpr auto kVRMenuPresentationTraceTargets = std::to_array<RE::RENDER_TARGETS::RENDER_TARGET>({
		RE::RENDER_TARGETS::kVR_FRAMEBUFFER,
		RE::RENDER_TARGETS::kMENUBG,
		RE::RENDER_TARGETS::kLOCAL_MAP,
		RE::RENDER_TARGETS::kLOCAL_MAP_SWAP,
		RE::RENDER_TARGETS::kTEMPORAL_AA_UI_ACCUMULATION_1,
		RE::RENDER_TARGETS::kTEMPORAL_AA_UI_ACCUMULATION_2,
		RE::RENDER_TARGETS::kBOOK_TEXT_0,
		RE::RENDER_TARGETS::kBOOK_TEXT_1,
		RE::RENDER_TARGETS::kBOOK_TEXT_2,
		RE::RENDER_TARGETS::kBOOK_TEXT_3,
		RE::RENDER_TARGETS::kPROJECTEDMENU,
		RE::RENDER_TARGETS::kHUDMENU,
		RE::RENDER_TARGETS::kFADERUI,
		RE::RENDER_TARGETS::kWORLDUI0,
		RE::RENDER_TARGETS::kWORLDUI1,
		RE::RENDER_TARGETS::kWORLDUI2,
		RE::RENDER_TARGETS::kWORLDUI3,
		RE::RENDER_TARGETS::kWORLDUI4,
		RE::RENDER_TARGETS::kWORLDUI5,
		RE::RENDER_TARGETS::kWORLDUI6,
	});


	bool TryResolveVRMenuCompositionResource(ID3D11Resource* a_resource, VRMenuCompositionTargetMatch& a_outMatch);
	bool TryResolveVRMenuCompositionView(ID3D11View* a_view, VRMenuCompositionTargetMatch& a_outMatch);
}
