#pragma once

#include "VRPresentationTypes.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <memory>
#include <winrt/base.h>

namespace UpscalingContracts
{
	inline constexpr std::size_t kVRRenderScaleCommonTargetOfferCapacity = 64u;

	enum class VRRenderScaleCommonTargetOfferAPI : uint8_t
	{
		None,
		Device4,
		Device2
	};

	struct VRRenderScaleCommonTargetOffer
	{
		HRESULT result = E_NOINTERFACE;
		VRRenderScaleCommonTargetOfferAPI api =
			VRRenderScaleCommonTargetOfferAPI::None;
		uint32_t resourceCount = 0;
		bool usedDecommit = false;
		std::array<winrt::com_ptr<IDXGIResource>,
			kVRRenderScaleCommonTargetOfferCapacity>
			resources{};
		std::array<std::uintptr_t,
			kVRRenderScaleCommonTargetOfferCapacity>
			identities{};
		winrt::com_ptr<IDXGIDevice4> device4;
		winrt::com_ptr<IDXGIDevice2> device2;

		[[nodiscard]] bool Succeeded() const noexcept
		{
			return SUCCEEDED(result) && resourceCount != 0 &&
			       api != VRRenderScaleCommonTargetOfferAPI::None;
		}
	};

	struct VRRenderScaleStereoEyeResourceContract
	{
		uint32_t contractGeneration = 0;
		D3D11_TEXTURE2D_DESC colorInputDesc{};
		D3D11_TEXTURE2D_DESC colorOutputDesc{};
		winrt::com_ptr<ID3D11Texture2D> colorInput;
		winrt::com_ptr<ID3D11Texture2D> colorOutput;
		winrt::com_ptr<ID3D11Texture2D> depth;
		winrt::com_ptr<ID3D11Texture2D> linearDepth;
		winrt::com_ptr<ID3D11Texture2D> motionVectors;
		winrt::com_ptr<ID3D11Texture2D> reactiveMask;
		winrt::com_ptr<ID3D11Texture2D> transparencyMask;
		winrt::com_ptr<ID3D11Texture2D> dlssSharpener;
	};

	struct VRRenderScaleStereoResourceLifetime
	{
		static constexpr uint32_t kAuxiliaryLifetimeCapacity = 36;

		winrt::com_ptr<ID3D11Device> device;
		uint64_t revision = 0;
		uint32_t intermediateGeneration = 0;
		std::array<VRRenderScaleStereoEyeResourceContract, 2> eyes{};
		std::array<winrt::com_ptr<ID3D11Texture2D>,
			kAuxiliaryLifetimeCapacity>
			auxiliaryLifetimes{};
		uint32_t auxiliaryLifetimeCount = 0;
	};

	struct VRRenderScaleStereoPresentationPacket
	{
		VRRenderScaleHotPresentationContract contract{};
		std::shared_ptr<const VRRenderScaleStereoResourceLifetime> resources;

		[[nodiscard]] bool IsValid() const noexcept
		{
			return contract.compositorCycleToken != 0 && resources;
		}
	};
}
