#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Diagnostics.h"
#include "Features/Upscaling/Detail/ScopeExit.h"
#include "Features/Upscaling/Detail/Sharpening.h"
#include "Features/Upscaling/Detail/Texture.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRSubmit.h"
#include "Features/Upscaling/Detail/VendorResources.h"
#include "Features/Upscaling/MotionSharpeningSettings.h"
#include "GpuPass.h"
#include "State.h"
#include "Utils/ComIdentity.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Features/Upscaling/ColourPipelineProbe.h"
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <dxgi1_5.h>
#include <exception>
#include <format>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	bool TryGetTexture2DDesc(ID3D11Resource* resource, D3D11_TEXTURE2D_DESC& outDesc,
		winrt::com_ptr<ID3D11Texture2D>* owner)
	{
		if (!resource)
			return false;

		winrt::com_ptr<ID3D11Texture2D> texture;
		if (FAILED(resource->QueryInterface(IID_PPV_ARGS(texture.put()))))
			return false;

		texture->GetDesc(&outDesc);
		if (owner)
			*owner = std::move(texture);
		return true;
	}

	bool SameTexture2DDesc(
		const D3D11_TEXTURE2D_DESC& a_left,
		const D3D11_TEXTURE2D_DESC& a_right)
	{
		return a_left.Width == a_right.Width &&
		       a_left.Height == a_right.Height &&
		       a_left.MipLevels == a_right.MipLevels &&
		       a_left.ArraySize == a_right.ArraySize &&
		       a_left.Format == a_right.Format &&
		       a_left.SampleDesc.Count == a_right.SampleDesc.Count &&
		       a_left.SampleDesc.Quality == a_right.SampleDesc.Quality &&
		       a_left.Usage == a_right.Usage &&
		       a_left.BindFlags == a_right.BindFlags &&
		       a_left.CPUAccessFlags == a_right.CPUAccessFlags &&
		       a_left.MiscFlags == a_right.MiscFlags;
	}

	bool ViewReferencesResource(
		ID3D11View* a_view,
		ID3D11Resource* a_expectedResource)
	{
		if (!a_view || !a_expectedResource)
			return false;

		winrt::com_ptr<ID3D11Resource> viewResource;
		a_view->GetResource(viewResource.put());
		return GetCOMIdentityAddress(viewResource.get()) ==
		       GetCOMIdentityAddress(a_expectedResource);
	}

	bool IsVRDepthEncodeSourceValid(ID3D11ShaderResourceView* a_view, ID3D11Resource* a_source,
		uint32_t a_width, uint32_t a_height)
	{
		if (!a_width || !a_height || !ViewReferencesResource(a_view, a_source))
			return false;
		D3D11_TEXTURE2D_DESC textureDesc{};
		if (!TryGetTexture2DDesc(a_source, textureDesc) ||
			textureDesc.ArraySize != 1 || textureDesc.MipLevels != 1 || textureDesc.SampleDesc.Count != 1 ||
			a_width > textureDesc.Width || a_height > textureDesc.Height) {
			return false;
		}
		D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
		a_view->GetDesc(&viewDesc);
		return viewDesc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D &&
		       viewDesc.Texture2D.MostDetailedMip == 0 &&
		       (viewDesc.Texture2D.MipLevels == 1 || viewDesc.Texture2D.MipLevels == std::numeric_limits<UINT>::max()) &&
		       (viewDesc.Format == DXGI_FORMAT_R24_UNORM_X8_TYPELESS ||
				   viewDesc.Format == DXGI_FORMAT_R32_FLOAT ||
				   viewDesc.Format == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS ||
				   viewDesc.Format == DXGI_FORMAT_R16_UNORM);
	}

	bool IsVRDepthEncodeTargetValid(const Texture2D* a_texture, uint32_t a_width, uint32_t a_height)
	{
		return a_width && a_height && a_texture && a_texture->resource && a_texture->srv && a_texture->uav &&
		       a_texture->desc.Format == DXGI_FORMAT_R32_FLOAT &&
		       a_texture->desc.Width >= a_width && a_texture->desc.Height >= a_height &&
		       a_texture->desc.MipLevels == 1 && a_texture->desc.ArraySize == 1 && a_texture->desc.SampleDesc.Count == 1;
	}

	bool HasCompatibleCommonVendorViews(
		const Texture2D& a_texture,
		const D3D11_TEXTURE2D_DESC& a_resourceDesc)
	{
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
		a_texture.srv->GetDesc(&srvDesc);
		a_texture.uav->GetDesc(&uavDesc);
		return srvDesc.Format == a_resourceDesc.Format &&
		       srvDesc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D &&
		       srvDesc.Texture2D.MostDetailedMip == 0 &&
		       (srvDesc.Texture2D.MipLevels == a_resourceDesc.MipLevels ||
				   srvDesc.Texture2D.MipLevels == std::numeric_limits<UINT>::max()) &&
		       uavDesc.Format == a_resourceDesc.Format &&
		       uavDesc.ViewDimension == D3D11_UAV_DIMENSION_TEXTURE2D &&
		       uavDesc.Texture2D.MipSlice == 0;
	}

	std::string DescribeCommonVendorTextureDesc(const D3D11_TEXTURE2D_DESC& a_desc)
	{
		return std::format(
			"{}x{} format={} mips={} array={} samples={}/{} usage={} bind={:#x} cpu={:#x} misc={:#x}",
			a_desc.Width, a_desc.Height, static_cast<uint32_t>(a_desc.Format),
			a_desc.MipLevels, a_desc.ArraySize, a_desc.SampleDesc.Count,
			a_desc.SampleDesc.Quality, static_cast<uint32_t>(a_desc.Usage),
			a_desc.BindFlags, a_desc.CPUAccessFlags, a_desc.MiscFlags);
	}

	bool IsCommonVendorTextureCompatible(
		const Texture2D* a_texture,
		const D3D11_TEXTURE2D_DESC& a_expected,
		std::string* a_failureReason = nullptr)
	{
		if (a_failureReason)
			a_failureReason->clear();
		const auto fail = [&](const char* a_reason) {
			if (a_failureReason)
				*a_failureReason = a_reason;
			return false;
		};
		if (!a_texture)
			return fail("missing texture wrapper");
		if (!a_texture->resource)
			return fail("missing texture resource");
		if (!a_texture->srv)
			return fail("missing SRV");
		if (!a_texture->uav)
			return fail("missing UAV");
		if (!globals::d3d::device)
			return fail("missing current D3D11 device");

		winrt::com_ptr<ID3D11Device> textureDevice;
		a_texture->resource->GetDevice(textureDevice.put());
		if (GetCOMIdentityAddress(textureDevice.get()) !=
			GetCOMIdentityAddress(globals::d3d::device)) {
			return fail("texture belongs to a different D3D11 device");
		}
		if (!ViewReferencesResource(a_texture->srv.get(), a_texture->resource.get()))
			return fail("SRV references a different resource");
		if (!ViewReferencesResource(a_texture->uav.get(), a_texture->resource.get()))
			return fail("UAV references a different resource");

		D3D11_TEXTURE2D_DESC actual{};
		a_texture->resource->GetDesc(&actual);
		const auto matchesDesc = [&](const D3D11_TEXTURE2D_DESC& a_actual, const char* a_label) {
			if (SameTexture2DDesc(a_actual, a_expected))
				return true;
			if (a_failureReason) {
				*a_failureReason = std::format("{} descriptor mismatch: expected [{}], actual [{}]",
					a_label, DescribeCommonVendorTextureDesc(a_expected),
					DescribeCommonVendorTextureDesc(a_actual));
			}
			return false;
		};
		if (!matchesDesc(actual, "resource") || !matchesDesc(a_texture->desc, "wrapper"))
			return false;
		if (!HasCompatibleCommonVendorViews(*a_texture, actual)) {
			if (a_failureReason) {
				D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
				D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
				a_texture->srv->GetDesc(&srvDesc);
				a_texture->uav->GetDesc(&uavDesc);
				if (srvDesc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D) {
					*a_failureReason = std::format(
						"incompatible SRV dimension={} (Texture2D required); resource [{}]",
						static_cast<uint32_t>(srvDesc.ViewDimension), DescribeCommonVendorTextureDesc(actual));
				} else if (uavDesc.ViewDimension != D3D11_UAV_DIMENSION_TEXTURE2D) {
					*a_failureReason = std::format(
						"incompatible UAV dimension={} (Texture2D required); resource [{}]",
						static_cast<uint32_t>(uavDesc.ViewDimension), DescribeCommonVendorTextureDesc(actual));
				} else {
					*a_failureReason = std::format(
						"incompatible views for [{}]: SRV format={} dimension={} firstMip={} mips={}; UAV format={} dimension={} mip={}",
						DescribeCommonVendorTextureDesc(actual),
						static_cast<uint32_t>(srvDesc.Format), static_cast<uint32_t>(srvDesc.ViewDimension),
						srvDesc.Texture2D.MostDetailedMip, srvDesc.Texture2D.MipLevels,
						static_cast<uint32_t>(uavDesc.Format), static_cast<uint32_t>(uavDesc.ViewDimension),
						uavDesc.Texture2D.MipSlice);
				}
			}
			return false;
		}
		return true;
	}

	D3D11_TEXTURE2D_DESC BuildFlatRuntimeFsrDepthDesc(
		const D3D11_TEXTURE2D_DESC& a_mainDesc)
	{
		D3D11_TEXTURE2D_DESC depthDesc{};
		depthDesc.Width = a_mainDesc.Width;
		depthDesc.Height = a_mainDesc.Height;
		depthDesc.MipLevels = 1;
		depthDesc.ArraySize = 1;
		depthDesc.Format = DXGI_FORMAT_R32_FLOAT;
		depthDesc.SampleDesc.Count = 1;
		depthDesc.Usage = D3D11_USAGE_DEFAULT;
		depthDesc.BindFlags =
			D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		return depthDesc;
	}

	std::optional<bool> GetDLSSColorResourceHDR(ID3D11Resource* a_resource)
	{
		D3D11_TEXTURE2D_DESC desc{};
		if (!TryGetTexture2DDesc(a_resource, desc))
			return std::nullopt;

		// Keep route telemetry aligned with Streamline's DLSS color-buffer contract.
		switch (desc.Format) {
		case DXGI_FORMAT_R8G8B8A8_UNORM:
		case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
		case DXGI_FORMAT_B8G8R8A8_UNORM:
		case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
		case DXGI_FORMAT_B8G8R8X8_UNORM:
		case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
			return false;
		default:
			return true;
		}
	}

	DXGI_FORMAT GetRenderTargetViewFormat(DXGI_FORMAT format)
	{
		switch (format) {
		case DXGI_FORMAT_R8G8B8A8_TYPELESS:
			return DXGI_FORMAT_R8G8B8A8_UNORM;
		case DXGI_FORMAT_B8G8R8A8_TYPELESS:
			return DXGI_FORMAT_B8G8R8A8_UNORM;
		case DXGI_FORMAT_B8G8R8X8_TYPELESS:
			return DXGI_FORMAT_B8G8R8X8_UNORM;
		case DXGI_FORMAT_R10G10B10A2_TYPELESS:
			return DXGI_FORMAT_R10G10B10A2_UNORM;
		case DXGI_FORMAT_R16G16B16A16_TYPELESS:
			return DXGI_FORMAT_R16G16B16A16_FLOAT;
		case DXGI_FORMAT_R32G32B32A32_TYPELESS:
			return DXGI_FORMAT_R32G32B32A32_FLOAT;
		default:
			return format;
		}
	}

	bool SupportsRenderTargetView(ID3D11Device* device, DXGI_FORMAT format)
	{
		if (!device || format == DXGI_FORMAT_UNKNOWN)
			return false;

		UINT support = 0;
		if (FAILED(device->CheckFormatSupport(format, &support)))
			return false;

		return (support & D3D11_FORMAT_SUPPORT_RENDER_TARGET) != 0;
	}

	bool SupportsTypedUnorderedAccessView(ID3D11Device* device, DXGI_FORMAT format)
	{
		if (!device || format == DXGI_FORMAT_UNKNOWN)
			return false;

		UINT support = 0;
		if (FAILED(device->CheckFormatSupport(format, &support)))
			return false;

		return (support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) != 0;
	}

	constexpr DXGI_FORMAT kVRSubmitPresentationFormat = DXGI_FORMAT_R8G8B8A8_UNORM;

	bool IsSupportedVRSubmitPresentationFormat(DXGI_FORMAT a_format) noexcept
	{
		return a_format == kVRSubmitPresentationFormat;
	}

	VRSubmitColorContract::Contract ResolveVRSubmitColorContract(
		DXGI_FORMAT a_format,
		vr::EColorSpace a_colorSpace) noexcept
	{
		using SourceColorSpace = VRSubmitColorContract::SourceColorSpace;
		auto sourceColorSpace = SourceColorSpace::Unsupported;
		switch (a_colorSpace) {
		case vr::ColorSpace_Auto:
			sourceColorSpace = SourceColorSpace::Automatic;
			break;
		case vr::ColorSpace_Gamma:
			sourceColorSpace = SourceColorSpace::Gamma;
			break;
		case vr::ColorSpace_Linear:
			sourceColorSpace = SourceColorSpace::Linear;
			break;
		default:
			break;
		}
		return VRSubmitColorContract::Resolve(IsSupportedVRSubmitPresentationFormat(a_format), sourceColorSpace);
	}

	bool IsSupportedVRSubmitPresentationContract(DXGI_FORMAT a_format, vr::EColorSpace a_colorSpace) noexcept
	{
		return VRSubmitColorContract::IsPresentationSupported(ResolveVRSubmitColorContract(a_format, a_colorSpace));
	}

	bool SupportsFloatUnorderedAccessClear(DXGI_FORMAT a_format) noexcept
	{
		// ClearUnorderedAccessViewFloat is defined only for FLOAT, UNORM, and
		// SNORM typed UAVs. Typeless, integer, sRGB, raw, and structured views
		// must use a different clear contract.
		switch (a_format) {
		case DXGI_FORMAT_R32G32B32A32_FLOAT:
		case DXGI_FORMAT_R32G32B32_FLOAT:
		case DXGI_FORMAT_R16G16B16A16_FLOAT:
		case DXGI_FORMAT_R16G16B16A16_UNORM:
		case DXGI_FORMAT_R16G16B16A16_SNORM:
		case DXGI_FORMAT_R32G32_FLOAT:
		case DXGI_FORMAT_R10G10B10A2_UNORM:
		case DXGI_FORMAT_R11G11B10_FLOAT:
		case DXGI_FORMAT_R8G8B8A8_UNORM:
		case DXGI_FORMAT_R8G8B8A8_SNORM:
		case DXGI_FORMAT_R16G16_FLOAT:
		case DXGI_FORMAT_R16G16_UNORM:
		case DXGI_FORMAT_R16G16_SNORM:
		case DXGI_FORMAT_R32_FLOAT:
		case DXGI_FORMAT_R8G8_UNORM:
		case DXGI_FORMAT_R8G8_SNORM:
		case DXGI_FORMAT_R16_FLOAT:
		case DXGI_FORMAT_R16_UNORM:
		case DXGI_FORMAT_R16_SNORM:
		case DXGI_FORMAT_R8_UNORM:
		case DXGI_FORMAT_R8_SNORM:
			return true;
		default:
			return false;
		}
	}

	eastl::unique_ptr<Texture2D> CreateUpscalingTexture(D3D11_TEXTURE2D_DESC a_desc, const char* a_name, bool a_shareWithRuntime)
	{
		if (a_shareWithRuntime) {
			a_desc.MiscFlags |= D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
			try {
				return eastl::make_unique<Texture2D>(a_desc, a_name);
			} catch (const std::exception& e) {
				if (FAILED(globals::d3d::device->GetDeviceRemovedReason()))
					throw;
				logger::warn("[Upscaling] Shared guide '{}' creation failed; retaining the copy path: {}", a_name, e.what());
				a_desc.MiscFlags &= ~(D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE);
			}
		}
		return eastl::make_unique<Texture2D>(a_desc, a_name);
	}

	eastl::unique_ptr<Texture2D> CreateNamedTexture2D(uint32_t width, uint32_t height, DXGI_FORMAT format, bool createSRV, bool createUAV, bool createRTV, const char* name)
	{
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = width;
		desc.Height = height;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = format;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = (createSRV ? D3D11_BIND_SHADER_RESOURCE : 0u) | (createUAV ? D3D11_BIND_UNORDERED_ACCESS : 0u) | (createRTV ? D3D11_BIND_RENDER_TARGET : 0u);

		auto texture = eastl::make_unique<Texture2D>(desc);
		if (name) {
			Util::SetResourceName(texture->resource.get(), name);
		}

		if (createSRV) {
			D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
			srvDesc.Format = format;
			srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			srvDesc.Texture2D.MostDetailedMip = 0;
			srvDesc.Texture2D.MipLevels = 1;
			texture->CreateSRV(srvDesc);
		}

		if (createUAV) {
			D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
			uavDesc.Format = format;
			uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
			uavDesc.Texture2D.MipSlice = 0;
			texture->CreateUAV(uavDesc);
		}

		if (createRTV) {
			D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
			rtvDesc.Format = format;
			rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
			rtvDesc.Texture2D.MipSlice = 0;
			texture->CreateRTV(rtvDesc);
		}

		return texture;
	}
}

void Upscaling::CreateUpscalingTextureResources(UpscaleMethod a_upscalemethod)
{
	InvalidateCommonVendorResourceContract();
	InvalidateFrameScopedUpscalingState();
	logger::debug("[Upscaling] Creating texture resources for method {} ({})", static_cast<int>(a_upscalemethod), magic_enum::enum_name(a_upscalemethod));

	auto renderer = globals::game::renderer;
	auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];

	D3D11_TEXTURE2D_DESC texDesc{};
	D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
	D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
	REX::W32::AsReal(main.texture)->GetDesc(&texDesc);
	REX::W32::AsReal(main.SRV)->GetDesc(&srvDesc);
	REX::W32::AsReal(main.UAV)->GetDesc(&uavDesc);

	texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	bool unboundForReplacement = false;
	const auto unbindOnceForReplacement = [&]() {
		if (unboundForReplacement)
			return;
		UnbindUpscalingResources();
		unboundForReplacement = true;
	};

	if (a_upscalemethod == UpscaleMethod::kDLSS || a_upscalemethod == UpscaleMethod::kFSR) {
		texDesc.Format = DXGI_FORMAT_R8_UNORM;
		srvDesc.Format = texDesc.Format;
		uavDesc.Format = texDesc.Format;
		if (reactiveMaskTexture &&
			!IsCommonVendorTextureCompatible(reactiveMaskTexture, texDesc)) {
			unbindOnceForReplacement();
			DestroyTexture(reactiveMaskTexture);
		}
		if (transparencyCompositionMaskTexture &&
			!IsCommonVendorTextureCompatible(
				transparencyCompositionMaskTexture,
				texDesc)) {
			unbindOnceForReplacement();
			DestroyTexture(transparencyCompositionMaskTexture);
		}

		if (!reactiveMaskTexture) {
			reactiveMaskTexture = new Texture2D(texDesc, "Upscaling::ReactiveMask");
			reactiveMaskTexture->CreateSRV(srvDesc);
			reactiveMaskTexture->CreateUAV(uavDesc);
		}

		if (!transparencyCompositionMaskTexture) {
			transparencyCompositionMaskTexture = new Texture2D(texDesc, "Upscaling::TransparencyCompositionMask");
			transparencyCompositionMaskTexture->CreateSRV(srvDesc);
			transparencyCompositionMaskTexture->CreateUAV(uavDesc);
		}
	}

	// The D3D11/D3D12 runtime bridge cannot portably share the game's
	// R24G8_TYPELESS depth allocation. Encode flat runtime FSR depth into the
	// same typed R32_FLOAT format already used by the VR path.
	if (!globals::game::isVR &&
		a_upscalemethod == UpscaleMethod::kFSR &&
		fidelityFX.ShouldUseRuntimeUpscalerForFSR()) {
		D3D11_TEXTURE2D_DESC mainDesc{};
		REX::W32::AsReal(main.texture)->GetDesc(&mainDesc);
		const auto depthDesc = BuildFlatRuntimeFsrDepthDesc(mainDesc);
		if (runtimeFsrDepthTexture &&
			!IsCommonVendorTextureCompatible(runtimeFsrDepthTexture, depthDesc)) {
			unbindOnceForReplacement();
			DestroyTexture(runtimeFsrDepthTexture);
		}

		if (!runtimeFsrDepthTexture) {
			D3D11_SHADER_RESOURCE_VIEW_DESC depthSrvDesc{};
			depthSrvDesc.Format = depthDesc.Format;
			depthSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			depthSrvDesc.Texture2D.MipLevels = 1;

			D3D11_UNORDERED_ACCESS_VIEW_DESC depthUavDesc{};
			depthUavDesc.Format = depthDesc.Format;
			depthUavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;

			runtimeFsrDepthTexture =
				new Texture2D(depthDesc, "Upscaling::RuntimeFsrDepth");
			runtimeFsrDepthTexture->CreateSRV(depthSrvDesc);
			runtimeFsrDepthTexture->CreateUAV(depthUavDesc);
		}
	}

	// Motion vector copy texture is used by DLSS and FSR encode pass.
	if (!globals::game::isVR &&
		(a_upscalemethod == UpscaleMethod::kDLSS ||
			a_upscalemethod == UpscaleMethod::kFSR)) {
		auto& motionVector = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR];
		D3D11_TEXTURE2D_DESC motionTexDesc{};
		REX::W32::AsReal(motionVector.texture)->GetDesc(&motionTexDesc);
		if (motionVectorCopyTexture &&
			!IsCommonVendorTextureCompatible(motionVectorCopyTexture, motionTexDesc)) {
			unbindOnceForReplacement();
			DestroyTexture(motionVectorCopyTexture);
		}
		if (!motionVectorCopyTexture) {
			texDesc.Format = motionTexDesc.Format;
			srvDesc.Format = texDesc.Format;
			uavDesc.Format = texDesc.Format;

			motionVectorCopyTexture = new Texture2D(motionTexDesc, "Upscaling::MotionVectorCopy");
			motionVectorCopyTexture->CreateSRV(srvDesc);
			motionVectorCopyTexture->CreateUAV(uavDesc);
		}
	}

	// Shared DLSS sharpener texture - matches kMAIN format for HDR sharpening
	if (a_upscalemethod == UpscaleMethod::kDLSS) {
		REX::W32::AsReal(main.texture)->GetDesc(&texDesc);
		REX::W32::AsReal(main.SRV)->GetDesc(&srvDesc);
		texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		if (sharpenerTexture &&
			!IsCommonVendorTextureCompatible(sharpenerTexture, texDesc)) {
			unbindOnceForReplacement();
			DestroyTexture(sharpenerTexture);
		}
		if (!sharpenerTexture) {
			srvDesc.Format = texDesc.Format;
			srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			srvDesc.Texture2D.MostDetailedMip = 0;
			srvDesc.Texture2D.MipLevels = 1;

			uavDesc.Format = texDesc.Format;
			uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
			uavDesc.Texture2D.MipSlice = 0;

			sharpenerTexture = new Texture2D(texDesc, "Upscaling::Sharpener");
			sharpenerTexture->CreateSRV(srvDesc);
			sharpenerTexture->CreateUAV(uavDesc);
		}
	}
}

void Upscaling::DestroyUpscalingTextureResources(UpscaleMethod a_upscalemethod)
{
	InvalidateCommonVendorResourceContract();
	InvalidateFrameScopedUpscalingState();
	logger::debug("[Upscaling] Destroying texture resources for method {} ({})", static_cast<int>(a_upscalemethod), magic_enum::enum_name(a_upscalemethod));

	// Clean up D3D11 textures that are no longer needed
	// Only destroy textures when switching away from methods that use them
	if (a_upscalemethod != UpscaleMethod::kDLSS && a_upscalemethod != UpscaleMethod::kFSR) {
		DestroyTexture(reactiveMaskTexture);
		DestroyTexture(transparencyCompositionMaskTexture);
	}

	// Motion vector copy texture is used by DLSS/FSR - destroy when switching away from both.
	if (a_upscalemethod != UpscaleMethod::kDLSS && a_upscalemethod != UpscaleMethod::kFSR) {
		DestroyTexture(motionVectorCopyTexture);
	}
	if (a_upscalemethod != UpscaleMethod::kFSR) {
		DestroyTexture(runtimeFsrDepthTexture);
	}

	// Shared DLSS sharpener texture is only needed for DLSS.
	if (a_upscalemethod != UpscaleMethod::kDLSS) {
		DestroyTexture(sharpenerTexture);
		DestroySubmitStageDLSSSharpenerTextures();
	}
}

void Upscaling::DestroySubmitStageDLSSSharpenerTextures()
{
	InvalidateFrameScopedUpscalingState();
	const bool hadTextures = std::any_of(
		std::begin(submitStageDLSSSharpenerTexture),
		std::end(submitStageDLSSSharpenerTexture),
		[](const auto& a_texture) { return a_texture != nullptr; });
	for (auto& texture : submitStageDLSSSharpenerTexture)
		texture.reset();
	if (hadTextures)
		InvalidateVRRenderScaleStereoPresentationPacket(true);
}

void Upscaling::DestroyCommonUpscalingTextures()
{
	InvalidateCommonVendorResourceContract();
	InvalidateFrameScopedUpscalingState();
	DestroyTexture(reactiveMaskTexture);
	DestroyTexture(transparencyCompositionMaskTexture);
	DestroyTexture(motionVectorCopyTexture);
	DestroyTexture(runtimeFsrDepthTexture);
	DestroyTexture(sharpenerTexture);
	DestroySubmitStageDLSSSharpenerTextures();
}

void Upscaling::InvalidateCommonVendorResourceContract()
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleCPUPerformanceCounter(
		VRRenderScaleCPUPerformanceCounter::ResourceContractInvalidations);
#endif
	commonVendorResourceContract = {};
	++commonVendorResourceGeneration;
	if (commonVendorResourceGeneration == 0)
		commonVendorResourceGeneration = 1;
}

void Upscaling::PublishCommonVendorResourceContract(
	UpscaleMethod a_upscaleMethod)
{
	CommonVendorResourceContract contract{};
	commonVendorResourceContract = contract;
	if (!IsVendorUpscalingMethod(a_upscaleMethod)) {
		return;
	}

	auto* renderer = globals::game::renderer;
	if (!renderer || !globals::d3d::device)
		return;

	const auto& targets = renderer->GetRuntimeData().renderTargets;
	const auto& main = targets[RE::RENDER_TARGETS::kMAIN];
	if (!main.texture || !main.SRV || !main.UAV)
		return;

	const auto captureTexture = [](
									const Texture2D* a_texture) {
		CommonVendorTextureContract captured{};
		if (!a_texture)
			return captured;

		captured.wrapper = a_texture;
		captured.resource = a_texture->resource.get();
		captured.srv = a_texture->srv.get();
		captured.uav = a_texture->uav.get();
		captured.desc = a_texture->desc;
		return captured;
	};

	contract.valid = true;
	contract.generation = commonVendorResourceGeneration;
	contract.method = a_upscaleMethod;
	contract.device = globals::d3d::device;
	contract.mainTexture = REX::W32::AsReal(main.texture);
	contract.mainSRV = REX::W32::AsReal(main.SRV);
	contract.mainUAV = REX::W32::AsReal(main.UAV);
	contract.reactiveMask = captureTexture(reactiveMaskTexture);
	contract.transparencyMask = captureTexture(transparencyCompositionMaskTexture);
	if (!globals::game::isVR) {
		contract.motionVectors = captureTexture(motionVectorCopyTexture);
		if (a_upscaleMethod == UpscaleMethod::kFSR &&
			fidelityFX.ShouldUseRuntimeUpscalerForFSR()) {
			contract.runtimeFsrDepth = captureTexture(runtimeFsrDepthTexture);
		}
	}
	if (a_upscaleMethod == UpscaleMethod::kDLSS)
		contract.sharpener = captureTexture(sharpenerTexture);

	commonVendorResourceContract = contract;
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleCPUPerformanceCounter(
		VRRenderScaleCPUPerformanceCounter::ResourceContractPublishes);
#endif
}

bool Upscaling::IsCommonVendorResourceContractCurrent(
	UpscaleMethod a_upscaleMethod) const
{
	if (!IsVendorUpscalingMethod(a_upscaleMethod))
		return true;

#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleCPUPerformanceCounter(
		VRRenderScaleCPUPerformanceCounter::ResourceContractStableChecks);
	bool contractCurrent = false;
	const auto recordContractResult = ScopeExit([&]() {
		RecordVRRenderScaleCPUPerformanceCounter(
			contractCurrent ?
				VRRenderScaleCPUPerformanceCounter::ResourceContractStableHits :
				VRRenderScaleCPUPerformanceCounter::ResourceContractStableMisses);
	});
#endif

	const auto& contract = commonVendorResourceContract;
	if (!contract.valid ||
		contract.generation != commonVendorResourceGeneration ||
		contract.method != a_upscaleMethod ||
		contract.device != globals::d3d::device) {
		return false;
	}

	auto* renderer = globals::game::renderer;
	if (!renderer)
		return false;
	const auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
	if (contract.mainTexture != REX::W32::AsReal(main.texture) ||
		contract.mainSRV != REX::W32::AsReal(main.SRV) ||
		contract.mainUAV != REX::W32::AsReal(main.UAV)) {
		return false;
	}

	const auto matchesTexture = [](
									const CommonVendorTextureContract& a_contract,
									const Texture2D* a_texture) {
		return a_texture &&
		       a_contract.wrapper == a_texture &&
		       a_contract.resource == a_texture->resource.get() &&
		       a_contract.srv == a_texture->srv.get() &&
		       a_contract.uav == a_texture->uav.get() &&
		       SameTexture2DDesc(a_contract.desc, a_texture->desc);
	};

	if (!matchesTexture(contract.reactiveMask, reactiveMaskTexture) ||
		!matchesTexture(
			contract.transparencyMask,
			transparencyCompositionMaskTexture)) {
		return false;
	}

	if (!globals::game::isVR) {
		if (!matchesTexture(contract.motionVectors, motionVectorCopyTexture))
			return false;
		if (a_upscaleMethod == UpscaleMethod::kFSR &&
			fidelityFX.ShouldUseRuntimeUpscalerForFSR() &&
			!matchesTexture(contract.runtimeFsrDepth, runtimeFsrDepthTexture)) {
			return false;
		}
	}

	const bool current =
		a_upscaleMethod != UpscaleMethod::kDLSS ||
		matchesTexture(contract.sharpener, sharpenerTexture);
#ifdef DEVBENCH_BRIDGE_ENABLED
	contractCurrent = current;
#endif
	return current;
}

bool Upscaling::AreCommonVendorTexturesReady(UpscaleMethod a_upscaleMethod, std::string* a_failureReason) const
{
	if (a_failureReason)
		a_failureReason->clear();
	if (!IsVendorUpscalingMethod(a_upscaleMethod))
		return true;

#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleCPUPerformanceCounter(
		VRRenderScaleCPUPerformanceCounter::ResourceFullValidations);
#endif

	const auto fail = [&](const char* a_reason) {
		if (a_failureReason)
			*a_failureReason = a_reason;
		return false;
	};
	const auto checkTexture = [&](const char* a_name, const Texture2D* a_texture, const D3D11_TEXTURE2D_DESC& a_expected) {
		if (IsCommonVendorTextureCompatible(a_texture, a_expected, a_failureReason))
			return true;
		if (a_failureReason)
			*a_failureReason = std::format("{}: {}", a_name, *a_failureReason);
		return false;
	};
	auto* renderer = globals::game::renderer;
	if (!renderer)
		return fail("missing renderer");
	const auto& targets = renderer->GetRuntimeData().renderTargets;
	const auto& main = targets[RE::RENDER_TARGETS::kMAIN];
	if (!REX::W32::AsReal(main.texture))
		return fail("main: missing texture");
	if (!REX::W32::AsReal(main.SRV))
		return fail("main: missing SRV");
	if (!REX::W32::AsReal(main.UAV))
		return fail("main: missing UAV");
	if (!globals::d3d::device)
		return fail("missing current D3D11 device");

	winrt::com_ptr<ID3D11Device> mainDevice;
	REX::W32::AsReal(main.texture)->GetDevice(mainDevice.put());
	if (GetCOMIdentityAddress(mainDevice.get()) != GetCOMIdentityAddress(globals::d3d::device))
		return fail("main: texture belongs to a different D3D11 device");
	if (!ViewReferencesResource(REX::W32::AsReal(main.SRV), REX::W32::AsReal(main.texture)))
		return fail("main: SRV references a different resource");
	if (!ViewReferencesResource(REX::W32::AsReal(main.UAV), REX::W32::AsReal(main.texture)))
		return fail("main: UAV references a different resource");

	D3D11_TEXTURE2D_DESC mainDesc{};
	REX::W32::AsReal(main.texture)->GetDesc(&mainDesc);
	auto maskDesc = mainDesc;
	maskDesc.Format = DXGI_FORMAT_R8_UNORM;
	maskDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	if (!checkTexture("reactive mask", reactiveMaskTexture, maskDesc) ||
		!checkTexture("transparency composition mask", transparencyCompositionMaskTexture, maskDesc)) {
		return false;
	}

	if (!globals::game::isVR) {
		const auto& motionVector = targets[RE::RENDER_TARGETS::kMOTION_VECTOR];
		if (!REX::W32::AsReal(motionVector.texture))
			return fail("motion vector: missing engine texture");
		D3D11_TEXTURE2D_DESC motionDesc{};
		REX::W32::AsReal(motionVector.texture)->GetDesc(&motionDesc);
		if (!checkTexture("motion vector copy", motionVectorCopyTexture, motionDesc))
			return false;

		if (a_upscaleMethod == UpscaleMethod::kFSR &&
			fidelityFX.ShouldUseRuntimeUpscalerForFSR()) {
			const auto depthDesc = BuildFlatRuntimeFsrDepthDesc(mainDesc);
			if (!checkTexture("FSR depth", runtimeFsrDepthTexture, depthDesc))
				return false;
		}
	}

	mainDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	return a_upscaleMethod != UpscaleMethod::kDLSS ||
	       checkTexture("DLSS sharpener", sharpenerTexture, mainDesc);
}

bool Upscaling::CreateVRIntermediateTextures(uint32_t inWidth, uint32_t inHeight, uint32_t outWidth, uint32_t outHeight,
	ID3D11Resource* colorSrc, ID3D11Resource* mvecSrc, ID3D11Resource* reactiveSrc, ID3D11Resource* transparencySrc, uint32_t contractGeneration,
	const UpscalingTextures::VRInputSourceDescriptions* sourceDescriptions)
{
	if (!colorSrc || !mvecSrc || !reactiveSrc || !transparencySrc ||
		!inWidth || !inHeight || !outWidth || !outHeight) {
		return false;
	}

	// All buffers are per-eye: Streamline validates all extents against the input color texture
	// dimensions, so every tagged resource must be isolated per-eye at {0,0}.
	UpscalingTextures::VRInputSourceDescriptions localDescriptions;
	if (!sourceDescriptions || !sourceDescriptions->Matches(colorSrc, mvecSrc, reactiveSrc, transparencySrc)) {
		if (!localDescriptions.Capture(colorSrc, mvecSrc, reactiveSrc, transparencySrc))
			return false;
		sourceDescriptions = &localDescriptions;
	}
	const auto& colorSrcDesc = sourceDescriptions->color.Desc();
	const bool presentationOutputActive = IsPresentationUpscalingActive();
	// Keep submit-stage output copy-compatible with the stereo source. The desktop
	// mirror writeback uses CopySubresourceRegion into that source texture.
	const DXGI_FORMAT colorOutFormat = colorSrcDesc.Format;
	const bool requiresColorOutRTV = presentationOutputActive;
	const bool useStableFSRInputBounds =
		globals::game::isVR &&
		GetRuntimeUpscaleMethod() == UpscaleMethod::kFSR;
	const uint32_t allocationInWidth = useStableFSRInputBounds ? std::max(inWidth, outWidth) : inWidth;
	const uint32_t allocationInHeight = useStableFSRInputBounds ? std::max(inHeight, outHeight) : inHeight;
	const bool shareGuidesWithRuntime = useStableFSRInputBounds &&
	                                    (fidelityFX.ShouldUseRuntimeUpscalerForFSR() || fidelityFX.ShouldRequestRuntimeFsr4());
	RetiredVRIntermediateTextures replacement{};

	for (int i = 0; i < 2; i++) {
		std::string suffix = (i == 0) ? "Left" : "Right";

		replacement.colorIn[i] = CreateTextureFromSource(colorSrc, allocationInWidth, allocationInHeight, false, true, true, ("Upscale_ColorIn_" + suffix).c_str(),
			false, false, DXGI_FORMAT_UNKNOWN, &sourceDescriptions->color);
		replacement.colorOut[i] =
			colorOutFormat == colorSrcDesc.Format ?
				CreateTextureFromSource(colorSrc, outWidth, outHeight, false, true, true, ("Upscale_ColorOut_" + suffix).c_str(), requiresColorOutRTV,
					false, DXGI_FORMAT_UNKNOWN, &sourceDescriptions->color) :
				CreateNamedTexture2D(outWidth, outHeight, colorOutFormat, true, true, requiresColorOutRTV, ("Upscale_ColorOut_" + suffix).c_str());

		// Typed depth can be cropped per eye without depth-stencil copy restrictions.
		// The encoder preserves the native depth values sampled through the engine SRV.
		{
			D3D11_TEXTURE2D_DESC depthDesc = {};
			depthDesc.Width = allocationInWidth;
			depthDesc.Height = allocationInHeight;
			depthDesc.MipLevels = 1;
			depthDesc.ArraySize = 1;
			depthDesc.Format = DXGI_FORMAT_R32_FLOAT;
			depthDesc.SampleDesc.Count = 1;
			depthDesc.Usage = D3D11_USAGE_DEFAULT;
			depthDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
			replacement.depth[i] = eastl::make_unique<Texture2D>(depthDesc, ("Upscaling::Depth_" + suffix).c_str());

			D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
			srvDesc.Format = DXGI_FORMAT_R32_FLOAT;
			srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			srvDesc.Texture2D.MipLevels = 1;
			replacement.depth[i]->CreateSRV(srvDesc);

			D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
			uavDesc.Format = DXGI_FORMAT_R32_FLOAT;
			uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
			replacement.depth[i]->CreateUAV(uavDesc);
		}

		// FSR input depth: typed R32_FLOAT so FidelityFX receives a known surface format.
		{
			D3D11_TEXTURE2D_DESC linearDepthDesc = {};
			linearDepthDesc.Width = allocationInWidth;
			linearDepthDesc.Height = allocationInHeight;
			linearDepthDesc.MipLevels = 1;
			linearDepthDesc.ArraySize = 1;
			linearDepthDesc.Format = DXGI_FORMAT_R32_FLOAT;
			linearDepthDesc.SampleDesc.Count = 1;
			linearDepthDesc.Usage = D3D11_USAGE_DEFAULT;
			linearDepthDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
			replacement.linearDepth[i] = CreateUpscalingTexture(linearDepthDesc,
				("Upscaling::LinearDepth_" + suffix).c_str(), shareGuidesWithRuntime);

			D3D11_SHADER_RESOURCE_VIEW_DESC linearSRVDesc = {};
			linearSRVDesc.Format = DXGI_FORMAT_R32_FLOAT;
			linearSRVDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			linearSRVDesc.Texture2D.MipLevels = 1;
			replacement.linearDepth[i]->CreateSRV(linearSRVDesc);

			D3D11_UNORDERED_ACCESS_VIEW_DESC linearUAVDesc = {};
			linearUAVDesc.Format = DXGI_FORMAT_R32_FLOAT;
			linearUAVDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
			linearUAVDesc.Texture2D.MipSlice = 0;
			replacement.linearDepth[i]->CreateUAV(linearUAVDesc);
		}

		replacement.motionVectors[i] = CreateTextureFromSource(mvecSrc, allocationInWidth, allocationInHeight, false, true, true, ("Upscaling::MotionVectors_" + suffix).c_str(), false, shareGuidesWithRuntime,
			DXGI_FORMAT_UNKNOWN, &sourceDescriptions->motion);
		replacement.reactiveMask[i] = CreateTextureFromSource(reactiveSrc, allocationInWidth, allocationInHeight, false, true, true, ("Upscaling::Reactive_" + suffix).c_str(), false, shareGuidesWithRuntime,
			DXGI_FORMAT_UNKNOWN, &sourceDescriptions->reactive);
		replacement.transparencyMask[i] = CreateTextureFromSource(transparencySrc, allocationInWidth, allocationInHeight, false, true, true, ("Upscaling::Transparency_" + suffix).c_str(), false, shareGuidesWithRuntime,
			DXGI_FORMAT_UNKNOWN, &sourceDescriptions->transparency);
	}
	for (uint32_t eye = 0; eye < 2; ++eye) {
		if (!replacement.colorIn[eye] ||
			!replacement.colorIn[eye]->resource ||
			!replacement.colorIn[eye]->srv ||
			!replacement.colorIn[eye]->uav ||
			!replacement.colorOut[eye] ||
			!replacement.colorOut[eye]->resource ||
			!replacement.colorOut[eye]->srv ||
			!replacement.colorOut[eye]->uav ||
			(requiresColorOutRTV && !replacement.colorOut[eye]->rtv) ||
			!replacement.depth[eye] ||
			!replacement.depth[eye]->resource ||
			!replacement.depth[eye]->srv || !replacement.depth[eye]->uav ||
			!replacement.linearDepth[eye] ||
			!replacement.linearDepth[eye]->resource ||
			!replacement.linearDepth[eye]->srv ||
			!replacement.linearDepth[eye]->uav ||
			!replacement.motionVectors[eye] ||
			!replacement.motionVectors[eye]->resource ||
			!replacement.motionVectors[eye]->srv ||
			!replacement.motionVectors[eye]->uav ||
			!replacement.reactiveMask[eye] ||
			!replacement.reactiveMask[eye]->resource ||
			!replacement.reactiveMask[eye]->srv ||
			!replacement.reactiveMask[eye]->uav ||
			!replacement.transparencyMask[eye] ||
			!replacement.transparencyMask[eye]->resource ||
			!replacement.transparencyMask[eye]->srv ||
			!replacement.transparencyMask[eye]->uav) {
			return false;
		}
	}

	// Publish only a complete set. The old set is first moved to the fenced
	// retirement queue; if capacity is unavailable Destroy leaves it untouched
	// and this replacement is discarded locally.
	DestroyVRIntermediateTextures(false);
	for (uint32_t eye = 0; eye < 2; ++eye) {
		if (vrIntermediateColorIn[eye] || vrIntermediateColorOut[eye] ||
			vrIntermediateDepth[eye] || vrIntermediateLinearDepth[eye] ||
			vrIntermediateMotionVectors[eye] || vrIntermediateReactiveMask[eye] ||
			vrIntermediateTransparencyMask[eye]) {
			return false;
		}
	}
	for (uint32_t eye = 0; eye < 2; ++eye) {
		vrIntermediateColorIn[eye] = std::move(replacement.colorIn[eye]);
		vrIntermediateColorOut[eye] = std::move(replacement.colorOut[eye]);
		vrIntermediateDepth[eye] = std::move(replacement.depth[eye]);
		vrIntermediateLinearDepth[eye] = std::move(replacement.linearDepth[eye]);
		vrIntermediateMotionVectors[eye] = std::move(replacement.motionVectors[eye]);
		vrIntermediateReactiveMask[eye] = std::move(replacement.reactiveMask[eye]);
		vrIntermediateTransparencyMask[eye] = std::move(replacement.transparencyMask[eye]);
	}

	vrIntermediateTextureGeneration = contractGeneration;

	logger::debug("[Upscaling] Created VR intermediate textures: active per-eye in {}x{}, allocated in {}x{}, out {}x{} generation {} stableFSRBounds={}",
		inWidth, inHeight, allocationInWidth, allocationInHeight, outWidth, outHeight, contractGeneration, BoolText(useStableFSRInputBounds));
	return true;
}

void Upscaling::EnsureVRIntermediateTextures(uint32_t inWidth, uint32_t inHeight, uint32_t outWidth, uint32_t outHeight,
	ID3D11Resource* colorSrc, ID3D11Resource* mvecSrc, ID3D11Resource* reactiveSrc, ID3D11Resource* transparencySrc, uint32_t contractGeneration,
	const UpscalingTextures::VRInputSourceDescriptions* sourceDescriptions)
{
	if (!inWidth || !inHeight || !outWidth || !outHeight)
		return;
	UpscalingTextures::VRInputSourceDescriptions localDescriptions;
	if (!sourceDescriptions || !sourceDescriptions->Matches(colorSrc, mvecSrc, reactiveSrc, transparencySrc)) {
		if (!localDescriptions.Capture(colorSrc, mvecSrc, reactiveSrc, transparencySrc))
			return;
		sourceDescriptions = &localDescriptions;
	}
	const auto& colorSrcDesc = sourceDescriptions->color.Desc();
	const auto& mvecSrcDesc = sourceDescriptions->motion.Desc();
	const auto& reactiveSrcDesc = sourceDescriptions->reactive.Desc();
	const auto& transparencySrcDesc = sourceDescriptions->transparency.Desc();
	const bool presentationOutputActive = IsPresentationUpscalingActive();
	// Must match CreateVRIntermediateTextures(), otherwise the active output can
	// make the desktop mirror writeback fail its format compatibility check.
	const DXGI_FORMAT expectedColorOutFormat = colorSrcDesc.Format;
	const bool requiresColorOutRTV = presentationOutputActive;
	const bool useStableFSRInputBounds =
		globals::game::isVR &&
		GetRuntimeUpscaleMethod() == UpscaleMethod::kFSR;
	const uint32_t allocationInWidth = useStableFSRInputBounds ? std::max(inWidth, outWidth) : inWidth;
	const uint32_t allocationInHeight = useStableFSRInputBounds ? std::max(inHeight, outHeight) : inHeight;
	const auto coversInput = [allocationInWidth, allocationInHeight](const eastl::unique_ptr<Texture2D>& texture, DXGI_FORMAT format, bool requireUAV) {
		return texture &&
		       texture->resource &&
		       texture->srv &&
		       (!requireUAV || texture->uav) &&
		       texture->desc.Width >= allocationInWidth &&
		       texture->desc.Height >= allocationInHeight &&
		       texture->desc.Format == format;
	};
	const auto matchesOutput = [outWidth, outHeight, expectedColorOutFormat, requiresColorOutRTV](const eastl::unique_ptr<Texture2D>& texture) {
		return texture &&
		       texture->resource &&
		       texture->srv &&
		       texture->uav &&
		       (!requiresColorOutRTV || texture->rtv) &&
		       texture->desc.Width == outWidth &&
		       texture->desc.Height == outHeight &&
		       texture->desc.Format == expectedColorOutFormat;
	};
	const auto hasRequiredIntermediateViews =
		[&](const eastl::unique_ptr<Texture2D>& colorIn,
			const eastl::unique_ptr<Texture2D>& colorOut,
			const eastl::unique_ptr<Texture2D>& depth,
			const eastl::unique_ptr<Texture2D>& linearDepth,
			const eastl::unique_ptr<Texture2D>& motionVectors,
			const eastl::unique_ptr<Texture2D>& reactiveMask,
			const eastl::unique_ptr<Texture2D>& transparencyMask) {
			return coversInput(colorIn, colorSrcDesc.Format, true) &&
		           matchesOutput(colorOut) &&
		           coversInput(depth, DXGI_FORMAT_R32_FLOAT, true) &&
		           coversInput(linearDepth, DXGI_FORMAT_R32_FLOAT, true) &&
		           coversInput(motionVectors, mvecSrcDesc.Format, true) &&
		           coversInput(reactiveMask, reactiveSrcDesc.Format, true) &&
		           coversInput(transparencyMask, transparencySrcDesc.Format, true);
		};

	bool hasAllIntermediates =
		vrIntermediateColorIn[0] && vrIntermediateColorIn[1] &&
		vrIntermediateColorOut[0] && vrIntermediateColorOut[1] &&
		vrIntermediateDepth[0] && vrIntermediateDepth[1] &&
		vrIntermediateLinearDepth[0] && vrIntermediateLinearDepth[1] &&
		vrIntermediateMotionVectors[0] && vrIntermediateMotionVectors[1] &&
		vrIntermediateReactiveMask[0] && vrIntermediateReactiveMask[1] &&
		vrIntermediateTransparencyMask[0] && vrIntermediateTransparencyMask[1];

	const bool generationChanged = vrIntermediateTextureGeneration != contractGeneration;
	bool needsRecreate = !hasAllIntermediates || HasQuarantinedVRGuideInputs() || (!useStableFSRInputBounds && generationChanged);
	bool currentHasRequiredViews = false;
	if (hasAllIntermediates) {
		currentHasRequiredViews = true;
		for (uint32_t eye = 0; eye < 2; ++eye) {
			const bool eyeHasRequiredViews = hasRequiredIntermediateViews(
				vrIntermediateColorIn[eye],
				vrIntermediateColorOut[eye],
				vrIntermediateDepth[eye],
				vrIntermediateLinearDepth[eye],
				vrIntermediateMotionVectors[eye],
				vrIntermediateReactiveMask[eye],
				vrIntermediateTransparencyMask[eye]);
			currentHasRequiredViews = currentHasRequiredViews && eyeHasRequiredViews;
		}
		needsRecreate = needsRecreate || !currentHasRequiredViews;
	}

	if (needsRecreate) {
		logger::debug("[Upscaling] (Re)creating VR intermediates: active per-eye in {}x{}, allocated in {}x{}, out {}x{} generation {} stableFSRBounds={}",
			inWidth, inHeight, allocationInWidth, allocationInHeight, outWidth, outHeight, contractGeneration, BoolText(useStableFSRInputBounds));
		(void)CreateVRIntermediateTextures(inWidth, inHeight, outWidth, outHeight, colorSrc, mvecSrc, reactiveSrc, transparencySrc, contractGeneration, sourceDescriptions);
	} else if (generationChanged) {
		// Compatible FSR resources are allocated to the maximum per-eye display
		// bounds. Advancing contract ownership must not change their D3D identity.
		vrIntermediateTextureGeneration = contractGeneration;
	}
}

bool Upscaling::EnsureVRPresentationTextures(uint32_t inWidth, uint32_t inHeight, uint32_t outWidth, uint32_t outHeight,
	ID3D11Resource* colorSrc, bool allowResourceCreation, DXGI_FORMAT colorFormat)
{
	if (!colorSrc || !inWidth || !inHeight || !outWidth || !outHeight)
		return false;

	D3D11_TEXTURE2D_DESC colorSrcDesc{};
	if (!TryGetTexture2DDesc(colorSrc, colorSrcDesc))
		return false;
	if (colorSrcDesc.Format != colorFormat)
		return false;

	const DXGI_FORMAT outputFormat = colorSrcDesc.Format;
	const uint32_t allocationInWidth = std::max<uint32_t>(1u, inWidth);
	const uint32_t allocationInHeight = std::max<uint32_t>(1u, inHeight);
	const auto matchesInput = [allocationInWidth, allocationInHeight, sourceFormat = colorSrcDesc.Format](const eastl::unique_ptr<Texture2D>& texture) {
		return texture &&
		       texture->resource &&
		       texture->srv &&
		       texture->desc.Width >= allocationInWidth &&
		       texture->desc.Height >= allocationInHeight &&
		       texture->desc.Format == sourceFormat;
	};
	const auto matchesOutput = [outWidth, outHeight, outputFormat](const eastl::unique_ptr<Texture2D>& texture) {
		return texture &&
		       texture->resource &&
		       texture->srv &&
		       texture->uav &&
		       texture->desc.Width == outWidth &&
		       texture->desc.Height == outHeight &&
		       texture->desc.Format == outputFormat;
	};

	bool needsRecreate = false;
	for (uint32_t eye = 0; eye < 2; ++eye) {
		needsRecreate = needsRecreate ||
		                !matchesInput(vrIntermediateColorIn[eye]) ||
		                !matchesOutput(vrIntermediateColorOut[eye]);
	}

	if (!needsRecreate)
		return true;
	if (!allowResourceCreation || ShouldReuseOrdinarySaveResources())
		return false;

	logger::debug("[VRRenderScale] (Re)creating presentation textures: per-eye in {}x{}, out {}x{}",
		inWidth, inHeight, outWidth, outHeight);

	// Construct the complete replacement pair before publishing any of it. If
	// allocation throws (notably under commit pressure), the current pair stays
	// alive and usable by the retained runtime contract.
	std::array<eastl::unique_ptr<Texture2D>, 2> replacementColorIn{};
	std::array<eastl::unique_ptr<Texture2D>, 2> replacementColorOut{};
	for (uint32_t eye = 0; eye < 2; ++eye) {
		const std::string suffix = eye == 0 ? "Left" : "Right";
		replacementColorIn[eye] = CreateTextureFromSource(
			colorSrc,
			allocationInWidth,
			allocationInHeight,
			false,
			true,
			false,
			("PerfMode_ColorIn_" + suffix).c_str());
		replacementColorOut[eye] = CreateNamedTexture2D(
			outWidth,
			outHeight,
			outputFormat,
			true,
			true,
			true,
			("PerfMode_ColorOut_" + suffix).c_str());
	}
	for (uint32_t eye = 0; eye < 2; ++eye) {
		if (!matchesInput(replacementColorIn[eye]) ||
			!matchesOutput(replacementColorOut[eye])) {
			return false;
		}
	}

	RetiredVRIntermediateTextures retired{};
	retired.retireFrame = globals::state ? globals::state->frameCount : 0u;
	const auto transitionSnapshot = GetVRRenderScaleTransitionSnapshot();
	if (transitionSnapshot.relatchPlan.valid) {
		retired.transitionEpoch = transitionSnapshot.relatchPlan.transitionEpoch;
		retired.contractGeneration = transitionSnapshot.relatchPlan.contractGeneration;
	} else {
		retired.transitionEpoch = transitionSnapshot.applied.transitionEpoch;
		retired.contractGeneration = transitionSnapshot.applied.contractGeneration;
	}
	const bool hasPublishedColorPair =
		vrIntermediateColorIn[0] || vrIntermediateColorIn[1] ||
		vrIntermediateColorOut[0] || vrIntermediateColorOut[1];
	if (hasPublishedColorPair) {
		if (!CanAdmitVRIntermediateRetirement(retired.transitionEpoch))
			return false;
		retiredVRIntermediateTextures.reserve(
			kVRRetiredIntermediateTextureMaxSets);
		for (uint32_t eye = 0; eye < 2; ++eye) {
			retired.colorIn[eye] = std::move(vrIntermediateColorIn[eye]);
			retired.colorOut[eye] = std::move(vrIntermediateColorOut[eye]);
		}
		retired.retirementSerial =
			vrIntermediateRetirementNextSerial.fetch_add(
				1,
				std::memory_order_acq_rel);
		vrIntermediateRetirementLastIssuedSerial.store(
			retired.retirementSerial,
			std::memory_order_release);
		retiredVRIntermediateTextures.push_back(std::move(retired));
		ScheduleVRIntermediateTextureCleanup();
		ServiceVRIntermediateTextureCleanup();
		UpdateVRIntermediateRetirementSnapshot(
			retiredVRIntermediateTextures.size() >=
			kVRRetiredIntermediateTextureMaxSets);
	}
	InvalidateVRRenderScaleStereoPresentationPacket(true);
	for (uint32_t eye = 0; eye < 2; ++eye) {
		vrIntermediateColorIn[eye] = std::move(replacementColorIn[eye]);
		vrIntermediateColorOut[eye] = std::move(replacementColorOut[eye]);
	}
	InvalidatePreparedEyeInputs();
	foveatedBorrowedInputs = {};

	return true;
}

bool Upscaling::EnsureSubmitStageDLSSSharpenerTexture(uint32_t eyeIndex, const Texture2D& colorOutput)
{
	if (eyeIndex >= 2 || !colorOutput.resource || !colorOutput.srv || !colorOutput.uav ||
		!colorOutput.desc.Width || !colorOutput.desc.Height) {
		return false;
	}

	auto& texture = submitStageDLSSSharpenerTexture[eyeIndex];
	const auto matchesOutput = [&]() {
		return texture &&
		       texture->resource &&
		       texture->srv &&
		       texture->uav &&
		       texture->desc.Width == colorOutput.desc.Width &&
		       texture->desc.Height == colorOutput.desc.Height &&
		       texture->desc.Format == colorOutput.desc.Format;
	};
	if (matchesOutput())
		return true;
	if (ShouldReuseOrdinarySaveResources())
		return false;

	InvalidateVRRenderScaleStereoPresentationPacket(true);
	const std::string suffix = eyeIndex == 0 ? "Left" : "Right";
	texture = CreateNamedTexture2D(
		colorOutput.desc.Width,
		colorOutput.desc.Height,
		colorOutput.desc.Format,
		true,
		true,
		false,
		("SubmitStageDLSSSharpener_" + suffix).c_str());

	return matchesOutput();
}

bool Upscaling::ApplySubmitStageDLSSSharpening(uint32_t eyeIndex, const Texture2D& sharpenInput,
	ID3D11ShaderResourceView* motionVectors, const MotionSharpening::Region& motionRegion)
{
	if (!ShouldApplyDLSSSharpening())
		return true;
	if (eyeIndex >= 2)
		return false;

	auto context = globals::d3d::context;
	if (!context)
		return false;

	auto& colorOutput = vrIntermediateColorOut[eyeIndex];
	if (!colorOutput || !colorOutput->resource || !colorOutput->uav ||
		!colorOutput->desc.Width || !colorOutput->desc.Height ||
		!sharpenInput.resource || !sharpenInput.srv ||
		sharpenInput.desc.Width != colorOutput->desc.Width ||
		sharpenInput.desc.Height != colorOutput->desc.Height ||
		sharpenInput.desc.Format != colorOutput->desc.Format) {
		return false;
	}

	static bool loggedSharpenerFailure[2] = {};
	try {
		UnbindUpscalingResources();
		bool sharpened = false;
		{
			CS_GPU_PASS("Upscaling::SubmitStageSharpen");
			sharpened = DispatchDLSSSharpener(*this, sharpenInput.srv.get(), colorOutput->uav.get(), motionVectors,
				std::span<const MotionSharpening::Region>(&motionRegion, 1));
		}
		if (!sharpened) {
			LogWarnOnceFmt(
				loggedSharpenerFailure[eyeIndex],
				"[Upscaling] Submit-stage DLSS sharpening skipped for eye {} because {} dispatch failed.",
				eyeIndex,
				GetDLSSSharpenerModeName(GetDLSSSharpenerMode()));
			return false;
		}
		if (MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage DLSS sharpening"))
			return false;
		return true;
	} catch (const std::exception& e) {
		if (!MarkSubmitStageDeviceLostIfNeeded(e, "submit-stage DLSS sharpening")) {
			LogWarnOnceFmt(
				loggedSharpenerFailure[eyeIndex],
				"[Upscaling] Submit-stage DLSS sharpening threw for eye {}; submitting unsharpened output: {}",
				eyeIndex,
				e.what());
		}
		return false;
	} catch (...) {
		if (!MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage DLSS sharpening")) {
			LogWarnOnceFmt(
				loggedSharpenerFailure[eyeIndex],
				"[Upscaling] Submit-stage DLSS sharpening threw for eye {}; submitting unsharpened output",
				eyeIndex);
		}
		return false;
	}
}

bool Upscaling::PreparePerEyeInputs(ID3D11Resource* colorSrc, ID3D11Resource* depthSrc, ID3D11Resource* mvecSrc,
	ID3D11Resource* reactiveSrc, ID3D11Resource* transparencySrc, bool copyAuxiliaryInputs, bool copyDepthInput,
	const UpscalingTextures::VRInputSourceDescriptions* sourceDescriptions)
{
	InvalidatePreparedEyeInputs();
	if (!globals::game::isVR)
		return false;

	auto state = globals::state;
	auto context = globals::d3d::context;
	auto device = globals::d3d::device;
	auto renderer = globals::game::renderer;
	if (!state || !context || !device || !renderer || !colorSrc || !mvecSrc || !reactiveSrc || !transparencySrc ||
		(copyDepthInput && !depthSrc)) {
		return false;
	}

	CS_GPU_PASS("Upscaling::PreparePerEyeInputs");

	auto screenSize = runtimeResolutionPlan.finalOutputSize;
	auto renderSize = runtimeResolutionPlan.engineRenderSize;
	if (screenSize.x <= 0.0f || screenSize.y <= 0.0f)
		screenSize = state->screenSize;
	if (renderSize.x <= 0.0f || renderSize.y <= 0.0f)
		renderSize = Util::ConvertToDynamic(screenSize);

	uint32_t eyeWidthOut = (uint32_t)(screenSize.x / 2);
	uint32_t eyeHeightOut = (uint32_t)screenSize.y;
	uint32_t eyeWidthIn = (uint32_t)(renderSize.x / 2);
	uint32_t eyeHeightIn = (uint32_t)renderSize.y;
	const auto runtimeMethod = GetRuntimeUpscaleMethod();
	const uint32_t contractGeneration =
		GetVRVendorEvaluationContractGeneration(runtimeMethod);
	// Encoded guides belong to this resource set; replacing it would discard their contents.
	if (!AreActiveVRIntermediateTexturesCompatible(
			runtimeMethod,
			eyeWidthIn,
			eyeHeightIn,
			eyeWidthOut,
			eyeHeightOut,
			colorSrc,
			mvecSrc,
			reactiveSrc,
			transparencySrc,
			contractGeneration, sourceDescriptions)) {
		return false;
	}

	if (HasQuarantinedVRGuideInputs())
		return false;

	const bool copyEncodedFSRDepth = copyDepthInput && runtimeMethod == UpscaleMethod::kFSR;
	if (!vrIntermediateColorIn[0] || !vrIntermediateColorIn[0]->resource || !vrIntermediateColorIn[0]->uav ||
		!vrIntermediateColorIn[1] || !vrIntermediateColorIn[1]->resource || !vrIntermediateColorIn[1]->uav ||
		(copyDepthInput && (!IsVRDepthEncodeTargetValid(vrIntermediateDepth[0].get(), eyeWidthIn, eyeHeightIn) ||
							   !IsVRDepthEncodeTargetValid(vrIntermediateDepth[1].get(), eyeWidthIn, eyeHeightIn))) ||
		(copyEncodedFSRDepth && (!IsVRDepthEncodeTargetValid(vrIntermediateLinearDepth[0].get(), eyeWidthIn, eyeHeightIn) ||
									!IsVRDepthEncodeTargetValid(vrIntermediateLinearDepth[1].get(), eyeWidthIn, eyeHeightIn))) ||
		(copyAuxiliaryInputs &&
			(!vrIntermediateMotionVectors[0] || !vrIntermediateMotionVectors[0]->resource ||
				!vrIntermediateMotionVectors[1] || !vrIntermediateMotionVectors[1]->resource ||
				!vrIntermediateReactiveMask[0] || !vrIntermediateReactiveMask[0]->resource ||
				!vrIntermediateReactiveMask[1] || !vrIntermediateReactiveMask[1]->resource ||
				!vrIntermediateTransparencyMask[0] || !vrIntermediateTransparencyMask[0]->resource ||
				!vrIntermediateTransparencyMask[1] || !vrIntermediateTransparencyMask[1]->resource))) {
		return false;
	}

	// Extract both eyes' required inputs from combined stereo buffers.
	// Reactive / transparency / encoded motion vectors can be pre-generated directly per-eye by the encode pass.
	for (uint32_t i = 0; i < 2; ++i) {
		uint32_t offsetXIn = (i == 1) ? eyeWidthIn : 0;
		D3D11_BOX srcBox = { offsetXIn, 0, 0, offsetXIn + eyeWidthIn, eyeHeightIn, 1 };

		context->CopySubresourceRegion(vrIntermediateColorIn[i]->resource.get(), 0, 0, 0, 0, colorSrc, 0, &srcBox);
		// DLSS depth is already encoded; FSR periphery shares the encoded native values.
		if (copyEncodedFSRDepth) {
			D3D11_BOX depthBox{ 0, 0, 0, eyeWidthIn, eyeHeightIn, 1 };
			context->CopySubresourceRegion(vrIntermediateDepth[i]->resource.get(), 0, 0, 0, 0,
				vrIntermediateLinearDepth[i]->resource.get(), 0, &depthBox);
		}
		if (copyAuxiliaryInputs) {
			context->CopySubresourceRegion(vrIntermediateMotionVectors[i]->resource.get(), 0, 0, 0, 0, mvecSrc, 0, &srcBox);
			context->CopySubresourceRegion(vrIntermediateTransparencyMask[i]->resource.get(), 0, 0, 0, 0, transparencySrc, 0, &srcBox);
			context->CopySubresourceRegion(vrIntermediateReactiveMask[i]->resource.get(), 0, 0, 0, 0, reactiveSrc, 0, &srcBox);
		}
	}

	// Zero color in the HMD hidden area, including a tiny mask-edge expansion,
	// in each per-eye buffer before temporal reuse.
	const bool clearPerEyeInputHMDMask = ShouldClearHMDMaskInPhase(HMDMaskClearPhase::PerEyeInput);
	auto& depthTexture = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	if (clearPerEyeInputHMDMask)
		(void)EnsureHMDMaskClearResources();

	bool sanitized = !clearPerEyeInputHMDMask;
	if (clearPerEyeInputHMDMask && depthTexture.depthSRV && vrClearHMDMaskCS && vrClearHMDMaskCB) {
		sanitized = true;
		for (uint32_t i = 0; i < 2; ++i) {
			const uint32_t depthOffset = i == 1 ? eyeWidthIn : 0u;
			sanitized &= DispatchHMDMaskClear(
				vrIntermediateColorIn[i]->uav.get(),
				REX::W32::AsReal(depthTexture.depthSRV),
				eyeWidthIn,
				eyeHeightIn,
				eyeWidthIn,
				eyeHeightIn,
				depthOffset,
				0u,
				0u,
				0u,
				false,
				false);
		}
	}

	if (sanitized)
		perEyeInputPreparedFrame = state->frameCount;
	return true;
}

bool Upscaling::AreVRPerEyeUpscalingResourcesReady(bool requireDepth, bool requireLinearDepth) const
{
	if (HasQuarantinedVRGuideInputs())
		return false;
	for (uint32_t eye = 0; eye < 2; ++eye) {
		if (!vrIntermediateColorIn[eye] || !vrIntermediateColorIn[eye]->resource ||
			!vrIntermediateColorIn[eye]->uav ||
			!vrIntermediateColorOut[eye] || !vrIntermediateColorOut[eye]->resource ||
			!vrIntermediateColorOut[eye]->uav ||
			!vrIntermediateMotionVectors[eye] || !vrIntermediateMotionVectors[eye]->resource ||
			!vrIntermediateReactiveMask[eye] || !vrIntermediateReactiveMask[eye]->resource ||
			!vrIntermediateTransparencyMask[eye] || !vrIntermediateTransparencyMask[eye]->resource) {
			return false;
		}
		if (requireDepth && (!vrIntermediateDepth[eye] || !vrIntermediateDepth[eye]->resource ||
								!vrIntermediateDepth[eye]->srv || !vrIntermediateDepth[eye]->uav ||
								vrIntermediateDepth[eye]->desc.Format != DXGI_FORMAT_R32_FLOAT)) {
			return false;
		}
		if (requireLinearDepth && (!vrIntermediateLinearDepth[eye] || !vrIntermediateLinearDepth[eye]->resource)) {
			return false;
		}
	}

	return true;
}

bool Upscaling::AreVRIntermediateTexturesCompatibleForFSR(uint32_t a_displayEyeWidth, uint32_t a_displayEyeHeight) const
{
	if (!a_displayEyeWidth || !a_displayEyeHeight || HasQuarantinedVRGuideInputs())
		return false;

	const auto coversDisplay = [a_displayEyeWidth, a_displayEyeHeight](
								   const eastl::unique_ptr<Texture2D>& a_texture,
								   bool a_requireSRV,
								   bool a_requireUAV) {
		return a_texture &&
		       a_texture->resource &&
		       (!a_requireSRV || a_texture->srv) &&
		       (!a_requireUAV || a_texture->uav) &&
		       a_texture->desc.Width >= a_displayEyeWidth &&
		       a_texture->desc.Height >= a_displayEyeHeight;
	};

	for (uint32_t eye = 0; eye < 2; ++eye) {
		if (!coversDisplay(vrIntermediateColorIn[eye], true, true) ||
			!coversDisplay(vrIntermediateColorOut[eye], true, true) ||
			!coversDisplay(vrIntermediateDepth[eye], true, true) ||
			vrIntermediateDepth[eye]->desc.Format != DXGI_FORMAT_R32_FLOAT ||
			!coversDisplay(vrIntermediateLinearDepth[eye], true, true) ||
			!coversDisplay(vrIntermediateMotionVectors[eye], true, true) ||
			!coversDisplay(vrIntermediateReactiveMask[eye], true, true) ||
			!coversDisplay(vrIntermediateTransparencyMask[eye], true, true)) {
			return false;
		}
	}

	return true;
}

bool Upscaling::HasQuarantinedVRGuideInputs() const
{
	for (uint32_t eye = 0; eye < 2; ++eye) {
		const std::array<const Texture2D*, 4> guides{
			vrIntermediateLinearDepth[eye].get(), vrIntermediateMotionVectors[eye].get(),
			vrIntermediateReactiveMask[eye].get(), vrIntermediateTransparencyMask[eye].get()
		};
		for (const auto* guide : guides) {
			if (guide && fidelityFX.IsRuntimeSharedGuideQuarantined(guide->resource.get()))
				return true;
		}
	}
	return false;
}

bool Upscaling::AreActiveVRIntermediateTexturesCompatible(
	UpscaleMethod a_upscaleMethod,
	uint32_t a_inputWidth,
	uint32_t a_inputHeight,
	uint32_t a_outputWidth,
	uint32_t a_outputHeight,
	ID3D11Resource* a_colorSource,
	ID3D11Resource* a_motionVectorSource,
	ID3D11Resource* a_reactiveSource,
	ID3D11Resource* a_transparencySource,
	uint32_t a_contractGeneration,
	const UpscalingTextures::VRInputSourceDescriptions* a_sourceDescriptions) const
{
	if (HasQuarantinedVRGuideInputs() || !globals::game::isVR ||
		!IsVendorUpscalingMethod(a_upscaleMethod) ||
		!a_inputWidth || !a_inputHeight || !a_outputWidth || !a_outputHeight ||
		!a_colorSource || !a_motionVectorSource || !a_reactiveSource || !a_transparencySource) {
		return false;
	}

	UpscalingTextures::VRInputSourceDescriptions localDescriptions;
	if (!a_sourceDescriptions || !a_sourceDescriptions->Matches(a_colorSource, a_motionVectorSource, a_reactiveSource, a_transparencySource)) {
		if (!localDescriptions.Capture(a_colorSource, a_motionVectorSource, a_reactiveSource, a_transparencySource))
			return false;
		a_sourceDescriptions = &localDescriptions;
	}
	const auto& colorDesc = a_sourceDescriptions->color.Desc();
	const auto& motionDesc = a_sourceDescriptions->motion.Desc();
	const auto& reactiveDesc = a_sourceDescriptions->reactive.Desc();
	const auto& transparencyDesc = a_sourceDescriptions->transparency.Desc();

	const bool stableFSRInputBounds = a_upscaleMethod == UpscaleMethod::kFSR;
	if (!stableFSRInputBounds &&
		vrIntermediateTextureGeneration != a_contractGeneration) {
		return false;
	}
	const uint32_t allocationWidth = stableFSRInputBounds ?
	                                     std::max(a_inputWidth, a_outputWidth) :
	                                     a_inputWidth;
	const uint32_t allocationHeight = stableFSRInputBounds ?
	                                      std::max(a_inputHeight, a_outputHeight) :
	                                      a_inputHeight;
	const bool requireOutputRTV = IsPresentationUpscalingActive();
	const auto coversInput = [allocationWidth, allocationHeight](
								 const eastl::unique_ptr<Texture2D>& a_texture,
								 DXGI_FORMAT a_format,
								 bool a_requireUAV) {
		return a_texture && a_texture->resource && a_texture->srv &&
		       (!a_requireUAV || a_texture->uav) &&
		       a_texture->desc.Width >= allocationWidth &&
		       a_texture->desc.Height >= allocationHeight &&
		       a_texture->desc.Format == a_format;
	};
	const auto matchesOutput = [=](const eastl::unique_ptr<Texture2D>& a_texture) {
		return a_texture && a_texture->resource && a_texture->srv && a_texture->uav &&
		       (!requireOutputRTV || a_texture->rtv) &&
		       a_texture->desc.Width == a_outputWidth &&
		       a_texture->desc.Height == a_outputHeight &&
		       a_texture->desc.Format == colorDesc.Format;
	};

	for (uint32_t eye = 0; eye < 2; ++eye) {
		if (!coversInput(vrIntermediateColorIn[eye], colorDesc.Format, true) ||
			!matchesOutput(vrIntermediateColorOut[eye]) ||
			!coversInput(vrIntermediateDepth[eye], DXGI_FORMAT_R32_FLOAT, true) ||
			!coversInput(vrIntermediateLinearDepth[eye], DXGI_FORMAT_R32_FLOAT, true) ||
			!coversInput(vrIntermediateMotionVectors[eye], motionDesc.Format, true) ||
			!coversInput(vrIntermediateReactiveMask[eye], reactiveDesc.Format, true) ||
			!coversInput(vrIntermediateTransparencyMask[eye], transparencyDesc.Format, true)) {
			return false;
		}
	}

	return true;
}

bool Upscaling::AreExistingVRSubmitVendorResourcesCompatible(
	UpscaleMethod a_upscaleMethod,
	const VRExistingVendorProviderSnapshot& a_provider,
	uint32_t a_inputWidth,
	uint32_t a_inputHeight,
	uint32_t a_outputWidth,
	uint32_t a_outputHeight,
	ID3D11Resource* a_colorSource,
	ID3D11Resource* a_motionVectorSource,
	ID3D11Resource* a_reactiveSource,
	ID3D11Resource* a_transparencySource,
	uint32_t a_contractGeneration) const
{
	if (!a_provider.valid || a_provider.method != a_upscaleMethod)
		return false;
	auto* currentDevice = globals::d3d::device;
	const auto currentDeviceIdentity = GetCOMIdentityAddress(currentDevice);
	const auto belongsToCurrentDevice =
		[currentDeviceIdentity](ID3D11Resource* a_resource) {
			if (!currentDeviceIdentity || !a_resource)
				return false;
			winrt::com_ptr<ID3D11Device> resourceDevice;
			a_resource->GetDevice(resourceDevice.put());
			return resourceDevice &&
		           GetCOMIdentityAddress(resourceDevice.get()) ==
		               currentDeviceIdentity;
		};
	if (!belongsToCurrentDevice(a_colorSource) ||
		!belongsToCurrentDevice(a_motionVectorSource) ||
		!belongsToCurrentDevice(a_reactiveSource) ||
		!belongsToCurrentDevice(a_transparencySource)) {
		return false;
	}

	if (a_provider.renderEyeWidth != a_inputWidth ||
		a_provider.renderEyeHeight != a_inputHeight ||
		a_provider.displayEyeWidth != a_outputWidth ||
		a_provider.displayEyeHeight != a_outputHeight ||
		a_provider.contractGeneration != a_contractGeneration) {
		return false;
	}

	if (!AreActiveVRIntermediateTexturesCompatible(
			a_upscaleMethod,
			a_inputWidth,
			a_inputHeight,
			a_outputWidth,
			a_outputHeight,
			a_colorSource,
			a_motionVectorSource,
			a_reactiveSource,
			a_transparencySource,
			a_contractGeneration)) {
		return false;
	}
	if (a_upscaleMethod == UpscaleMethod::kDLSS) {
		for (uint32_t eye = 0; eye < 2; ++eye) {
			sl::ViewportHandle viewport{};
			if (!streamline.TryResolveExistingVRDLSSViewport(
					Streamline::DLSSViewportRole::FullEye,
					eye,
					a_provider.qualityMode,
					a_provider.dlssPreset,
					a_outputWidth,
					a_outputHeight,
					vrIntermediateColorIn[eye]->resource.get(),
					viewport)) {
				return false;
			}
		}
	}

	return a_upscaleMethod != UpscaleMethod::kFSR ||
	       fidelityFX.AreFSRProviderContextsCompatible(
			   a_inputWidth,
			   a_inputHeight,
			   a_outputWidth,
			   a_outputHeight,
			   2u,
			   GetRuntimeFSR4Enabled());
}

void Upscaling::FinalizePerEyeOutputs(ID3D11Resource* colorDst)
{
	if (!globals::game::isVR)
		return;

	auto state = globals::state;
	auto context = globals::d3d::context;
	if (!state || !context || !colorDst)
		return;

	CS_GPU_PASS("Upscaling::FinalizePerEyeOutputs");

	auto screenSize = runtimeResolutionPlan.finalOutputSize;
	auto renderSize = runtimeResolutionPlan.engineRenderSize;
	if (screenSize.x <= 0.0f || screenSize.y <= 0.0f)
		screenSize = state->screenSize;
	if (renderSize.x <= 0.0f || renderSize.y <= 0.0f)
		renderSize = Util::ConvertToDynamic(screenSize);

	uint32_t eyeWidthOut = (uint32_t)(screenSize.x / 2);
	uint32_t eyeHeightOut = (uint32_t)screenSize.y;
	uint32_t eyeWidthIn = (uint32_t)(renderSize.x / 2);
	uint32_t eyeHeightIn = (uint32_t)renderSize.y;
	const auto inputStereoLayout = ResolveVRSideBySideStereoLayout(eyeWidthIn, eyeHeightIn);
	const auto outputStereoLayout = ResolveVRSideBySideStereoLayout(eyeWidthOut, eyeHeightOut);
	if (!inputStereoLayout.IsValid() || !outputStereoLayout.IsValid())
		return;

	D3D11_TEXTURE2D_DESC dstDesc{};
	if (TryGetTexture2DDesc(colorDst, dstDesc) &&
		(dstDesc.Width < outputStereoLayout.width || dstDesc.Height < outputStereoLayout.height)) {
		static bool loggedPerfModeDstTooSmall = false;
		if (!loggedPerfModeDstTooSmall) {
			logger::warn(
				"[Upscaling] Skipping VR per-eye finalize because destination {}x{} is smaller than runtime output {}x{}.",
				dstDesc.Width,
				dstDesc.Height,
				outputStereoLayout.width,
				outputStereoLayout.height);
			loggedPerfModeDstTooSmall = true;
		}
		return;
	}

	// Final display-color scrub only. Periphery TAA history, velocity, and lock
	// resources are left untouched so the temporal path remains active.
	auto renderer = globals::game::renderer;
	if (renderer) {
		auto& depthTexture = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
		if (depthTexture.depthSRV) {
			for (uint32_t i = 0; i < 2; ++i) {
				if (!vrIntermediateColorOut[i] || !vrIntermediateColorOut[i]->uav)
					continue;

				ClearHMDMaskForEye(
					HMDMaskClearPhase::PerEyeOutput,
					i,
					vrIntermediateColorOut[i]->uav.get(),
					REX::W32::AsReal(depthTexture.depthSRV),
					eyeWidthIn,
					eyeHeightIn,
					eyeWidthOut,
					eyeHeightOut,
					inputStereoLayout.eyes[i].minX,
					0u);
			}
		}
	}

	// Write upscaled outputs back
	if (!vrIntermediateColorOut[0] || !vrIntermediateColorOut[0]->resource ||
		!vrIntermediateColorOut[1] || !vrIntermediateColorOut[1]->resource) {
		return;
	}
	for (uint32_t i = 0; i < 2; ++i) {
		const auto& outputEyeRegion = outputStereoLayout.eyes[i];
		D3D11_BOX outBox = { 0, 0, 0, outputEyeRegion.width, outputEyeRegion.height, 1 };
		context->CopySubresourceRegion(colorDst, 0, outputEyeRegion.minX, 0, 0, vrIntermediateColorOut[i]->resource.get(), 0, &outBox);
#ifdef DEVBENCH_BRIDGE_ENABLED
		CSX::Diagnostics::ColourPipelineProbe::RecordFsrOutputCopyBack(
			colorDst, vrIntermediateColorOut[i]->resource.get(), i,
			outputEyeRegion.minX, outputEyeRegion.width, outputEyeRegion.height,
			"Upscaling::FinalizePerEyeOutputs", "after queuing the per-eye copy");
#endif
	}
}

bool Upscaling::PresentVendorFallback(ID3D11Resource* output, uint32_t inputWidth, uint32_t inputHeight, uint32_t outputWidth, uint32_t outputHeight)
{
	RequestHistoryReset();
	bool stretched = true;
	for (uint32_t eye = 0; eye < 2; ++eye)
		stretched = StretchSubmitStageEyeOutput(eye, inputWidth, inputHeight, outputWidth, outputHeight) && stretched;
	if (stretched)
		FinalizePerEyeOutputs(output);
	return stretched;
}

void Upscaling::CommitDirectVendorPair(ID3D11DeviceContext* context, ID3D11Resource* output, ID3D11UnorderedAccessView* outputUAV,
	ID3D11ShaderResourceView* depth, bool sharpener, uint32_t inputWidth, uint32_t inputHeight, uint32_t outputWidth, uint32_t outputHeight)
{
	if (depth) {
		ClearVRDirectUpscaledEyeOutput(0, sharpener ? outputUAV : vrIntermediateColorOut[0]->uav.get(), depth, inputWidth, inputHeight, outputWidth, outputHeight);
		ClearVRDirectUpscaledEyeOutput(1, vrIntermediateColorOut[1]->uav.get(), depth, inputWidth, inputHeight, outputWidth, outputHeight);
	}
	const D3D11_BOX region{ 0, 0, 0, outputWidth, outputHeight, 1 };
	if (!sharpener)
		context->CopySubresourceRegion(output, 0, 0, 0, 0, vrIntermediateColorOut[0]->resource.get(), 0, &region);
	context->CopySubresourceRegion(output, 0, outputWidth, 0, 0, vrIntermediateColorOut[1]->resource.get(), 0, &region);
}
