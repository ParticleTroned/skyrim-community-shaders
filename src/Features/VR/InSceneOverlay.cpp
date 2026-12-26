#include "Features/RenderDoc.h"
#include "Features/ScreenshotFeature.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/VRPresentationTypes.h"
#include "Features/Upscaling/VRRenderScaleDevBenchBridge.h"
#include "Features/Upscaling/VRSubmitInputFreshnessBoundary.h"
#include "Features/VR.h"
#include "Features/VR/InSceneOverlaySubmitPolicy.h"
#include "Features/VR/MenuOverlayGeometry.h"
#include "Features/VR/MenuOverlayShader.h"
#include "Features/VR/MenuTracking.h"
#include "Features/VR/OpenVRSubmitLeasePolicy.h"
#include "Features/VR/SubmitViewport.h"
#include "Features/VR/VRRenderScaleFrameBoundaryPolicy.h"
#include "Features/VR/WandBeamRenderer.h"
#include "Features/VR/WandSurfaceGeometry.h"
#include "Globals.h"
#include "GpuPass.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Diagnostics/EngineStutterMonitor.h"
#endif
#include "Hooks.h"
#include "Menu.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "RenderMap/RetainedEyeSubmission.h"
#endif
#include "State.h"
#include "Util.h"
#include "Utils/ComIdentity.h"
#include "Utils/ComputeState.h"
#include "Utils/DeviceContextState.h"
#include "Utils/Finite.h"
#include "Utils/OpenCompositeTiming.h"
#include "Utils/ShaderCompiler.h"
#include "Utils/VRUtils.h"
#include <DirectXMath.h>
#include <SimpleMath.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <imgui_impl_dx11.h>
#include <limits>
#include <mutex>
#include <utility>

using namespace DirectX;
using namespace DirectX::SimpleMath;

using AttachMode = VR::Settings::OverlayAttachMode;

//=============================================================================
// IN-SCENE OVERLAY RENDERING VIA SUBMIT HOOK
//=============================================================================

namespace
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	CSX::RenderMap::ResourceObservationInput DescribeSubmittedTexture(
		ID3D11Texture2D* a_texture)
	{
		CSX::RenderMap::ResourceObservationInput result;
		if (!a_texture)
			return result;
		D3D11_TEXTURE2D_DESC desc{};
		a_texture->GetDesc(&desc);
		result.d3dObject = reinterpret_cast<std::uintptr_t>(a_texture);
		result.dimension = CSX::RenderMap::ResourceDimension::kTexture2D;
		result.widthOrBytes = desc.Width;
		result.height = desc.Height;
		result.depthOrArraySize = desc.ArraySize;
		result.mipLevels = desc.MipLevels;
		result.format = desc.Format;
		result.sampleCount = desc.SampleDesc.Count;
		result.sampleQuality = desc.SampleDesc.Quality;
		result.usage = desc.Usage;
		result.bindFlags = desc.BindFlags;
		result.cpuAccessFlags = desc.CPUAccessFlags;
		result.miscFlags = desc.MiscFlags;
		return result;
	}

	CSX::RenderMap::Eye RenderMapEye(vr::EVREye a_eye) noexcept
	{
		return a_eye == vr::Eye_Left ? CSX::RenderMap::Eye::kLeft : CSX::RenderMap::Eye::kRight;
	}

#endif

	// Publish the cycle token and its promotion-sensitive cooldown policy as one
	// atomic snapshot. Bit zero is the cycle-start cooldown; the remaining bits
	// are the OpenVR Submit-cycle token.
	constexpr uint64_t kOpenVRCycleCooldownBit = 1u;
	constexpr uint64_t kOpenVRCycleTokenMax =
		std::numeric_limits<uint64_t>::max() >> 1u;
	std::atomic<uint64_t> g_openVRSubmitCycleState{ 0 };
	std::mutex g_openVRSubmitCyclePublishMutex;
	std::mutex g_vrPostLoadCompositorSubmitMutex;
	thread_local uint64_t g_neuralSubmitPairBoundaryToken = 0;
	std::recursive_mutex g_vrRenderScalePresentationWorkMutex;
	std::mutex g_presentedMenuSurfaceMutex;
	std::atomic<uint64_t> g_vrSubmitPairBoundarySequence{ 0 };
	thread_local VRSubmitInputFreshnessPolicy::OuterPairBoundaryState
		g_vrSubmitPairBoundaryState{};
	thread_local VRRenderScaleFrameBoundaryPolicy::PairCompletion
		g_vrRelatchPairCompletion{};

	enum class VRNativeRestoreCyclePresentationPath : uint8_t
	{
		Unset,
		Native,
		BlackKeepalive,
		Rejected
	};

	struct VRNativeRestoreCyclePresentationState
	{
		uint64_t guardEpoch = 0;
		uint64_t compositorCycleToken = 0;
		uint32_t contractGeneration = 0;
		uint64_t postLoadKeepaliveToken = 0;
		VRNativeRestoreCyclePresentationPath path =
			VRNativeRestoreCyclePresentationPath::Unset;
		vr::EVRCompositorError rejectionResult =
			vr::VRCompositorError_RequestFailed;
		vr::Texture_t texture{};
		bool textureHasPose = false;
		vr::VRTextureWithPose_t textureWithPose{};
		vr::VRTextureBounds_t nativeBounds{};
		vr::EVREye nativeSourceEye = vr::Eye_Left;
		vr::EVRSubmitFlags nativeSubmitFlags = vr::Submit_Default;
		winrt::com_ptr<ID3D11Texture2D> lifetime;

		void Reset()
		{
			guardEpoch = 0;
			compositorCycleToken = 0;
			contractGeneration = 0;
			postLoadKeepaliveToken = 0;
			path = VRNativeRestoreCyclePresentationPath::Unset;
			rejectionResult = vr::VRCompositorError_RequestFailed;
			texture = {};
			textureHasPose = false;
			textureWithPose = {};
			nativeBounds = {};
			nativeSourceEye = vr::Eye_Left;
			nativeSubmitFlags = vr::Submit_Default;
			lifetime = nullptr;
		}
	};

	// Submit work is serialized independently of relatch queue publication. Once
	// one eye establishes ownership, its peer must use the same presentation class.
	VRNativeRestoreCyclePresentationState
		g_vrNativeRestoreCyclePresentationState{};

	vr::VRTextureBounds_t GetCombinedStereoEyeBounds(
		vr::EVREye a_eye,
		vr::EVREye a_sourceEye,
		const vr::VRTextureBounds_t& a_sourceBounds)
	{
		if (a_eye == a_sourceEye)
			return a_sourceBounds;

		const bool reverseU =
			a_sourceBounds.uMin > a_sourceBounds.uMax;
		float uMin = a_eye == vr::Eye_Right ? 0.5f : 0.0f;
		float uMax = a_eye == vr::Eye_Right ? 1.0f : 0.5f;
		if (reverseU)
			std::swap(uMin, uMax);
		return {
			uMin,
			a_sourceBounds.vMin,
			uMax,
			a_sourceBounds.vMax
		};
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	std::atomic_bool g_openVRSubmitProcessingEnabled{ false };
#endif

	bool ShouldRenderInSceneMenu(const VR& vr)
	{
		return vr.ShouldUseInSceneOverlay() &&
		       vr.ShouldPresentOverlayInHeadset() &&
		       vr.menuTexture &&
		       vr.GetEffectiveMenuAttachMode() != AttachMode::None;
	}

	bool ShouldRenderStandaloneWandBeam(const VR& vr)
	{
		return vr.CanUseWandPointing() && !vr.ocuPointerAvailable &&
		       (vr.ShouldShowWandBeam(ControllerDevice::Primary) || vr.ShouldShowWandBeam(ControllerDevice::Secondary)) &&
		       vr.ShouldPresentOverlayInHeadset() &&
		       !globals::features::renderDoc.ShouldBlockUpscaling();
	}

	bool ShouldRenderInSceneContent(const VR& vr)
	{
		return ShouldRenderInSceneMenu(vr) || ShouldRenderStandaloneWandBeam(vr) || vr.ShouldRenderCaptureIndicatorInScene();
	}

	bool MatchesSubmitCopyDesc(const D3D11_TEXTURE2D_DESC& lhs, const D3D11_TEXTURE2D_DESC& rhs)
	{
		// Usage and binding flags belong to the source; private copies normalize them.
		return lhs.Width == rhs.Width &&
		       lhs.Height == rhs.Height &&
		       lhs.MipLevels == rhs.MipLevels &&
		       lhs.ArraySize == rhs.ArraySize &&
		       lhs.Format == rhs.Format &&
		       lhs.SampleDesc.Count == rhs.SampleDesc.Count &&
		       lhs.SampleDesc.Quality == rhs.SampleDesc.Quality;
	}

	template <class Copy>
	Copy& SelectSubmitCopy(std::array<Copy, 2>& copies, const D3D11_TEXTURE2D_DESC& sourceDesc, std::size_t& mostRecent)
	{
		for (std::size_t i = 0; i < copies.size(); ++i) {
			if (MatchesSubmitCopyDesc(copies[i].sourceDesc, sourceDesc)) {
				mostRecent = i;
				if (!copies[i].texture || !copies[i].uav)
					copies[i].pendingCreate = true;
				return copies[i];
			}
		}
		// Reduced engine output and final vendor output alternate during recovery.
		// Retain both descriptions, with bounded eviction on a third size.
		const auto slot = copies[0].sourceDesc.Width == 0 ? 0u : 1u - mostRecent;
		mostRecent = slot;
		auto& copy = copies[slot];
		copy = {};
		copy.sourceDesc = copy.pendingSourceDesc = sourceDesc;
		copy.pendingCreate = true;
		return copy;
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
		if (!device || format == DXGI_FORMAT_UNKNOWN) {
			return false;
		}

		UINT support = 0;
		if (FAILED(device->CheckFormatSupport(format, &support))) {
			return false;
		}
		return (support & D3D11_FORMAT_SUPPORT_RENDER_TARGET) != 0;
	}

	bool EnsureMenuTextureSRV(
		ID3D11Texture2D* texture,
		winrt::com_ptr<ID3D11ShaderResourceView>& srv,
		ID3D11Texture2D*& cachedTexture,
		const char* label)
	{
		if (!texture || !globals::d3d::device) {
			return false;
		}

		if (texture != cachedTexture || !srv) {
			srv = nullptr;
			if (FAILED(globals::d3d::device->CreateShaderResourceView(texture, nullptr, srv.put()))) {
				logger::error("VR: Failed to create {} menu texture SRV", label);
				cachedTexture = nullptr;
				return false;
			}
			cachedTexture = texture;
		}

		return true;
	}

	winrt::com_ptr<ID3D11Texture2D> ResolveSubmitTexture2D(void* handle)
	{
		winrt::com_ptr<ID3D11Texture2D> texture;
		if (!handle) {
			return texture;
		}

		auto* unknown = static_cast<IUnknown*>(handle);
		if (SUCCEEDED(unknown->QueryInterface(__uuidof(ID3D11Texture2D), texture.put_void()))) {
			return texture;
		}

		winrt::com_ptr<ID3D11Resource> resource;
		if (SUCCEEDED(unknown->QueryInterface(__uuidof(ID3D11Resource), resource.put_void()))) {
			resource->QueryInterface(__uuidof(ID3D11Texture2D), texture.put_void());
			if (texture) {
				return texture;
			}
		}

		winrt::com_ptr<ID3D11ShaderResourceView> srv;
		if (SUCCEEDED(unknown->QueryInterface(__uuidof(ID3D11ShaderResourceView), srv.put_void()))) {
			resource = nullptr;
			srv->GetResource(resource.put());
			if (resource) {
				resource->QueryInterface(__uuidof(ID3D11Texture2D), texture.put_void());
				if (texture) {
					return texture;
				}
			}
		}

		winrt::com_ptr<ID3D11RenderTargetView> rtv;
		if (SUCCEEDED(unknown->QueryInterface(__uuidof(ID3D11RenderTargetView), rtv.put_void()))) {
			resource = nullptr;
			rtv->GetResource(resource.put());
			if (resource) {
				resource->QueryInterface(__uuidof(ID3D11Texture2D), texture.put_void());
			}
		}

		return texture;
	}

	[[nodiscard]] winrt::com_ptr<ID3D11Texture2D> RetainExactOpenVRSubmitTexture(
		void* a_handle)
	{
		winrt::com_ptr<ID3D11Texture2D> texture;
		if (!a_handle)
			return texture;

		// OpenVR requires the handle itself to be the retained texture interface.
		auto* unknown = static_cast<IUnknown*>(a_handle);
		if (FAILED(unknown->QueryInterface(
				__uuidof(ID3D11Texture2D),
				texture.put_void())) ||
			texture.get() != a_handle) {
			texture = nullptr;
		}
		return texture;
	}

	// Own every pointer-backed Submit field until OpenVR returns, then validate
	// the render-target generation before any accepted result advances CS state.
	struct RetainedOpenVRSubmitPacket
	{
		OpenVRSubmitLeasePolicy::PayloadKind payloadKind =
			OpenVRSubmitLeasePolicy::PayloadKind::Texture;
		OpenVRSubmitLeasePolicy::PublicationLease publicationLease{};
		vr::Texture_t texture{};
		vr::VRTextureWithPose_t textureWithPose{};
		vr::VRTextureWithDepth_t textureWithDepth{};
		vr::VRTextureWithPoseAndDepth_t textureWithPoseAndDepth{};
		vr::VRTextureBounds_t bounds{};
		vr::EVREye eye = vr::Eye_Left;
		vr::EVRSubmitFlags flags = vr::Submit_Default;
		winrt::com_ptr<ID3D11Texture2D> colorLifetime;
		winrt::com_ptr<ID3D11Texture2D> depthLifetime;
		winrt::com_ptr<ID3D11Device> deviceLifetime;
		vr::EVRCompositorError captureError =
			vr::VRCompositorError_InvalidTexture;
		bool hasTexture = false;
		bool hasBounds = false;
		bool directX = false;
		bool valid = false;

		[[nodiscard]] const vr::Texture_t* GetTexture() const noexcept
		{
			if (!hasTexture)
				return nullptr;
			switch (payloadKind) {
			case OpenVRSubmitLeasePolicy::PayloadKind::TextureWithPose:
				return static_cast<const vr::Texture_t*>(&textureWithPose);
			case OpenVRSubmitLeasePolicy::PayloadKind::TextureWithDepth:
				return static_cast<const vr::Texture_t*>(&textureWithDepth);
			case OpenVRSubmitLeasePolicy::PayloadKind::TextureWithPoseAndDepth:
				return static_cast<const vr::Texture_t*>(
					&textureWithPoseAndDepth);
			default:
				return &texture;
			}
		}

		[[nodiscard]] const vr::VRTextureBounds_t* GetBounds() const noexcept
		{
			return hasBounds ? &bounds : nullptr;
		}

		[[nodiscard]] ID3D11Texture2D* GetColorTexture() const noexcept
		{
			return colorLifetime.get();
		}

		[[nodiscard]] bool IsCurrent() const noexcept
		{
			if (!valid || !directX)
				return false;

			const uint64_t currentGeneration = globals::state ?
			                                       globals::state->GetRenderTargetResourcePublicationGeneration() :
			                                       0u;
			return OpenVRSubmitLeasePolicy::CanPublish(
				publicationLease,
				currentGeneration,
				reinterpret_cast<std::uintptr_t>(globals::d3d::device));
		}
	};

	// The caller owns the render-target recreation lock while pointer-backed
	// fields are copied and retained.
	[[nodiscard]] RetainedOpenVRSubmitPacket CaptureRetainedOpenVRSubmitPacketLocked(
		vr::EVREye a_eye,
		const vr::Texture_t* a_texture,
		const vr::VRTextureBounds_t* a_bounds,
		vr::EVRSubmitFlags a_flags)
	{
		RetainedOpenVRSubmitPacket packet{};
		packet.eye = a_eye;
		packet.flags = a_flags;
		const bool eyeValid =
			a_eye == vr::Eye_Left || a_eye == vr::Eye_Right;
		if (!eyeValid) {
			packet.captureError = vr::VRCompositorError_IndexOutOfRange;
		}
		if (a_bounds) {
			packet.bounds = *a_bounds;
			packet.hasBounds = true;
		}
		if (!a_texture) {
			packet.valid = eyeValid;
			return packet;
		}

		packet.hasTexture = true;
		const auto flagBits = static_cast<uint32_t>(a_flags);
		const bool hasPose =
			(flagBits & static_cast<uint32_t>(vr::Submit_TextureWithPose)) != 0;
		const bool hasDepth =
			(flagBits & static_cast<uint32_t>(vr::Submit_TextureWithDepth)) != 0;
		packet.payloadKind =
			OpenVRSubmitLeasePolicy::SelectPayloadKind(hasPose, hasDepth);
		switch (packet.payloadKind) {
		case OpenVRSubmitLeasePolicy::PayloadKind::TextureWithPose:
			packet.textureWithPose =
				*static_cast<const vr::VRTextureWithPose_t*>(a_texture);
			break;
		case OpenVRSubmitLeasePolicy::PayloadKind::TextureWithDepth:
			packet.textureWithDepth =
				*static_cast<const vr::VRTextureWithDepth_t*>(a_texture);
			break;
		case OpenVRSubmitLeasePolicy::PayloadKind::TextureWithPoseAndDepth:
			packet.textureWithPoseAndDepth =
				*static_cast<const vr::VRTextureWithPoseAndDepth_t*>(a_texture);
			break;
		default:
			packet.texture = *a_texture;
			break;
		}

		packet.directX = a_texture->eType == vr::TextureType_DirectX;
		if (!packet.directX) {
			packet.valid = eyeValid;
			return packet;
		}

		packet.colorLifetime =
			RetainExactOpenVRSubmitTexture(a_texture->handle);
		if (!packet.colorLifetime)
			return packet;
		packet.colorLifetime->GetDevice(packet.deviceLifetime.put());
		if (!packet.deviceLifetime ||
			packet.deviceLifetime.get() != globals::d3d::device) {
			if (eyeValid) {
				packet.captureError =
					vr::VRCompositorError_TextureIsOnWrongDevice;
			}
			return packet;
		}

		if (hasDepth) {
			vr::VRTextureDepthInfo_t* depthInfo = nullptr;
			if (packet.payloadKind ==
				OpenVRSubmitLeasePolicy::PayloadKind::TextureWithDepth) {
				depthInfo = &packet.textureWithDepth.depth;
			} else {
				depthInfo = &packet.textureWithPoseAndDepth.depth;
			}
			const auto depthHandle = depthInfo->handle;
			packet.depthLifetime =
				RetainExactOpenVRSubmitTexture(depthHandle);
			if (!packet.depthLifetime)
				return packet;
			winrt::com_ptr<ID3D11Device> depthDevice;
			packet.depthLifetime->GetDevice(depthDevice.put());
			if (!depthDevice ||
				depthDevice.get() != packet.deviceLifetime.get()) {
				if (eyeValid) {
					packet.captureError =
						vr::VRCompositorError_TextureIsOnWrongDevice;
				}
				return packet;
			}
		}

		const uint64_t publicationGeneration = globals::state ?
		                                           globals::state->GetCompletedRenderTargetResourcePublicationGeneration() :
		                                           0u;
		packet.publicationLease = {
			.generation = publicationGeneration,
			.deviceIdentity = reinterpret_cast<std::uintptr_t>(
				packet.deviceLifetime.get()),
			.colorTextureRetained = static_cast<bool>(packet.colorLifetime),
			.depthTextureRequired = hasDepth,
			.depthTextureRetained =
				!hasDepth || static_cast<bool>(packet.depthLifetime),
		};
		if (eyeValid && !packet.publicationLease.IsValid())
			packet.captureError = vr::VRCompositorError_RequestFailed;
		packet.valid = eyeValid && packet.publicationLease.IsValid();
		return packet;
	}

	bool TryCreateMenuProjection(float left, float right, float bottom, float top, Matrix& projection)
	{
		constexpr float nearZ = 0.1f, farZ = 1000.0f;
		if (!Util::IsFinite(left) || !Util::IsFinite(right) || !Util::IsFinite(bottom) || !Util::IsFinite(top))
			return false;
		left *= nearZ;
		right *= nearZ;
		bottom *= nearZ;
		top *= nearZ;
		// Match DirectX's nondegenerate frustum requirement before constructing the matrix.
		if (right <= left || top <= bottom || DirectX::XMScalarNearEqual(left, right, 1e-5f) || DirectX::XMScalarNearEqual(bottom, top, 1e-5f))
			return false;
		const Matrix candidate = DirectX::XMMatrixPerspectiveOffCenterRH(left, right, bottom, top, nearZ, farZ);
		if (DirectX::XMMatrixIsNaN(candidate) || DirectX::XMMatrixIsInfinite(candidate))
			return false;
		projection = candidate;
		return true;
	}

	VR::OverlayType GetWandBeamOverlayType(const VR& a_vr, ControllerDevice a_controller)
	{
		const auto& hand = a_vr.wandHandStates[a_controller == ControllerDevice::Primary ? 0 : 1];
		if (hand.isIntersecting)
			return hand.overlayType;
		return a_vr.GetEffectiveMenuAttachMode() == VR::Settings::OverlayAttachMode::ControllerOnly ?
		           VR::OverlayType::Controller :
		           VR::OverlayType::HMD;
	}

	bool TryProjectWandBeam(VR& a_vr, ControllerDevice a_controller, VR::OverlayType a_type, const Matrix& a_menuWorld,
		const Matrix& a_worldViewProjection, const WandBeamGeometry::Viewport& a_viewport,
		UINT a_targetWidth, UINT a_targetHeight, WandBeamGeometry::ScreenBeam& a_beam, bool flipX = false, bool flipY = false)
	{
		if (a_vr.ocuPointerAvailable || !a_vr.ShouldShowWandBeam(a_controller))
			return false;
		const auto& hand = a_vr.wandHandStates[a_controller == ControllerDevice::Primary ? 0 : 1];
		if (GetWandBeamOverlayType(a_vr, a_controller) != a_type)
			return false;
		const Vector3& origin = hand.rayOrigin;
		Vector3 endpoint = hand.beamEndpoint;
		if (hand.isIntersecting && hand.hasScreenPosition) {
			std::uint32_t canvasWidth = 0, canvasHeight = 0;
			if (!a_vr.GetMenuCanvasSize(canvasWidth, canvasHeight) || canvasWidth == 0 || canvasHeight == 0)
				return false;
			const auto cursor = a_vr.activeWandController == a_controller && a_vr.customVRCursorVisible && a_vr.IsMenuPointerInHeadset() && a_vr.customVRCursorOverlayType == hand.overlayType ?
			                        a_vr.customVRCursorPos :
			                        hand.screenPosition;
			const float u = cursor.x / float(canvasWidth), v = cursor.y / float(canvasHeight);
			if (!std::isfinite(u) || !std::isfinite(v) || u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f)
				return false;
			endpoint = Vector3::Transform(Vector3(u - 0.5f, 0.5f - v, 0.0f), a_menuWorld);
			if (!a_vr.ShouldUseInSceneOverlay()) {
				VR::PresentedMenuSurface surface;
				if (a_vr.TryGetPresentedMenuSurface(a_type, surface))
					endpoint = surface.topLeft + (surface.topRight - surface.topLeft) * u + (surface.bottomLeft - surface.topLeft) * v;
				else if (a_vr.openVRInfo.runtimeType != VRDetection::RuntimeType::SteamVR)
					endpoint = origin + hand.rayDirection * hand.hitDistance;
				else
					return false;
			}
		}
		const auto project = [&](const Vector3& a_point) {
			const XMVECTOR clip = XMVector4Transform(XMVectorSet(a_point.x, a_point.y, a_point.z, 1.0f), a_worldViewProjection);
			return WandBeamGeometry::ClipPoint{ XMVectorGetX(clip) * (flipX ? -1.0f : 1.0f), XMVectorGetY(clip) * (flipY ? -1.0f : 1.0f), XMVectorGetZ(clip), XMVectorGetW(clip) };
		};
		return WandBeamGeometry::Project(project(origin), project(endpoint), a_viewport,
			a_targetWidth, a_targetHeight, WandBeamRenderer::RadiusPixels, a_beam);
	}

	constexpr char kCaptureIndicatorCompositeCS[] = R"(
cbuffer CaptureIndicatorCB : register(b0)
{
	uint2 TargetSize;
	uint2 DispatchOrigin;
	uint2 DispatchSize;
	float2 CentrePixels;
	float RadiusPixels;
	float3 Padding;
};

#ifdef OUTPUT_UNORM
RWTexture2D<unorm float4> Target : register(u0);
#else
RWTexture2D<float4> Target : register(u0);
#endif

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
	if (dispatchThreadID.x >= DispatchSize.x || dispatchThreadID.y >= DispatchSize.y) {
		return;
	}

	uint2 targetPixel = DispatchOrigin + dispatchThreadID.xy;
	if (targetPixel.x >= TargetSize.x || targetPixel.y >= TargetSize.y) {
		return;
	}

	float distanceFromCentre = length((float2(targetPixel) + 0.5f) - CentrePixels);
	float alpha = saturate(RadiusPixels + 0.75f - distanceFromCentre);
	if (alpha <= 0.0f) {
		return;
	}

	float4 sceneColor = Target[targetPixel];
	const float3 indicatorColor = float3(0.92f, 0.15f, 0.15f);
	Target[targetPixel] = float4(lerp(sceneColor.rgb, indicatorColor, alpha), sceneColor.a);
}
)";

	struct IVRCompositor_WaitGetPoses
	{
		static vr::EVRCompositorError thunk(
			vr::IVRCompositor* _this,
			vr::TrackedDevicePose_t* pRenderPoseArray,
			uint32_t unRenderPoseArrayCount,
			vr::TrackedDevicePose_t* pGamePoseArray,
			uint32_t unGamePoseArrayCount)
		{
#ifdef DEVBENCH_BRIDGE_ENABLED
			CSX::Diagnostics::Stutters::Scope stutterCycle("OpenVR::PoseCycle", CSX::Diagnostics::Stutters::Boundary::Compositor);
#endif
			vr::EVRCompositorError result;
			{
#ifdef DEVBENCH_BRIDGE_ENABLED
				CSX::Diagnostics::Stutters::Scope stutterWait("OpenVR::WaitGetPoses");
#endif
				result = func(
					_this,
					pRenderPoseArray,
					unRenderPoseArrayCount,
					pGamePoseArray,
					unGamePoseArrayCount);
			}
			{
				const std::scoped_lock presentationWorkLock(
					g_vrRenderScalePresentationWorkMutex);
				const std::scoped_lock cyclePublishLock(
					g_openVRSubmitCyclePublishMutex);
				const uint64_t previousCycleState =
					g_openVRSubmitCycleState.load(std::memory_order_acquire);
				const uint64_t previousCompositorCycleToken =
					previousCycleState >> 1u;
				const uint64_t compositorCycleToken =
					previousCompositorCycleToken == kOpenVRCycleTokenMax ?
						1u :
						previousCompositorCycleToken + 1u;
				VRMenuTracking::poses.CaptureRequested(*_this, pRenderPoseArray, unRenderPoseArrayCount,
					compositorCycleToken, result == vr::VRCompositorError_None, [] {
						return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
					});
				auto& upscaling = globals::features::upscaling;
				// Finish prior presentation work before atomically publishing the
				// next cycle token and its complete promoted policy.
				upscaling.NotifyVRPostLoadCompositorCycleStarted(
					compositorCycleToken,
					result == vr::VRCompositorError_None);
				const bool cycleCooldownActive =
					upscaling.submitStageVendorResumeFrame.load(
						std::memory_order_acquire) != 0;
				g_openVRSubmitCycleState.store(
					(compositorCycleToken << 1u) |
						static_cast<uint64_t>(cycleCooldownActive),
					std::memory_order_release);
				globals::features::renderDoc.BeginVRFrameCapture(compositorCycleToken, result == vr::VRCompositorError_None);
				if (Util::OpenCompositeTiming::NeedsObservation())
					Util::OpenCompositeTiming::BeginFrame(compositorCycleToken, result == vr::VRCompositorError_None);
			}
			return result;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSOpenVR_Submit
	{
		static void thunk(RE::BSOpenVR* _this, ID3D11Texture2D* a_texture)
		{
#ifdef DEVBENCH_BRIDGE_ENABLED
			CSX::Diagnostics::Stutters::Scope stutterSubmit("OpenVR::StereoSubmitHook");
#endif
			// Keep the full native stereo call and its relatch boundary serialized
			// with nested eye work and compositor-cycle publication.
			const std::scoped_lock presentationWorkLock(
				g_vrRenderScalePresentationWorkMutex);
			// A suppressed nested call has no boundary, but still owns its scope.
			static thread_local bool nativeSubmitActive = false;
			const bool nestedSubmit = std::exchange(nativeSubmitActive, true);
			const auto previousBoundary = g_vrSubmitPairBoundaryState;
			const auto previousCompletion = g_vrRelatchPairCompletion;
			const SKSE::stl::scope_exit restoreBoundary([&]() noexcept {
				g_vrSubmitPairBoundaryState = previousBoundary;
				g_vrRelatchPairCompletion = previousCompletion;
				nativeSubmitActive = nestedSubmit;
			});
			g_vrSubmitPairBoundaryState = {};
			g_vrRelatchPairCompletion = {};
			// The engine wraps its raw texture in a DirectX/Gamma descriptor and
			// submits both halves with default flags; bounds/flags are not arguments.
			const vr::Texture_t expectedTexture{
				a_texture, vr::TextureType_DirectX, vr::ColorSpace_Gamma
			};
			if (!nestedSubmit && a_texture) {
				uint64_t token =
					g_vrSubmitPairBoundarySequence.fetch_add(
						1, std::memory_order_acq_rel) +
					1;
				if (token == 0) {
					token = g_vrSubmitPairBoundarySequence.fetch_add(
								1, std::memory_order_acq_rel) +
					        1;
				}
				g_vrSubmitPairBoundaryState = {
					.token = token,
					.compositorCycle =
						g_openVRSubmitCycleState.load(
							std::memory_order_acquire) >>
						1u,
					.frame = globals::state ? globals::state->frameCount : 0u,
					.thread = GetCurrentThreadId(),
					.flags = vr::Submit_Default,
					.source =
						VRSubmitInputFreshnessPolicy::CaptureSubmitTextureIdentity(
							&expectedTexture),
					.active = true,
				};
				g_vrRelatchPairCompletion.identity = {
					.token = token,
					.compositorCycle = g_vrSubmitPairBoundaryState.compositorCycle,
					.frame = g_vrSubmitPairBoundaryState.frame,
					.thread = g_vrSubmitPairBoundaryState.thread,
				};
			}
			{
				auto& upscaling = globals::features::upscaling;
				const uint64_t previousNeuralBoundary = g_neuralSubmitPairBoundaryToken;
				const uint64_t neuralBoundary = !nestedSubmit && a_texture &&
				                                        upscaling.IsNeuralRenderingRequested() ?
				                                    upscaling.BeginNeuralSubmitPairBoundary(
														g_vrSubmitPairBoundaryState.compositorCycle,
														reinterpret_cast<uintptr_t>(a_texture),
														vr::Submit_Default) :
				                                    0u;
				g_neuralSubmitPairBoundaryToken = neuralBoundary;
				const SKSE::stl::scope_exit endNeuralBoundary([&]() noexcept {
					upscaling.EndNeuralSubmitPairBoundary(neuralBoundary);
					g_neuralSubmitPairBoundaryToken = previousNeuralBoundary;
				});
				func(_this, a_texture);
			}
			const VRRenderScaleFrameBoundaryPolicy::PairIdentity completedIdentity{
				.token = g_vrSubmitPairBoundaryState.token,
				.compositorCycle =
					g_openVRSubmitCycleState.load(std::memory_order_acquire) >> 1u,
				.frame = globals::state ? globals::state->frameCount : 0u,
				.thread = GetCurrentThreadId(),
			};
			if (!nestedSubmit &&
				VRRenderScaleFrameBoundaryPolicy::CanServiceCompletedPair(
					g_vrRelatchPairCompletion, completedIdentity)) {
				globals::features::renderDoc.CompleteVRFrameCapture(completedIdentity.compositorCycle);
				g_vrSubmitPairBoundaryState = {};
				g_vrRelatchPairCompletion = {};
				globals::features::upscaling.ServiceVRRenderScaleRelatchAtFrameBoundary();
			}
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct IVRCompositor_Submit
	{
		static vr::EVRCompositorError thunk(vr::IVRCompositor* _this, vr::EVREye eEye, const vr::Texture_t* pTexture, const vr::VRTextureBounds_t* pBounds, vr::EVRSubmitFlags nSubmitFlags)
		{
			auto& vr = globals::features::vr;
			auto& upscaling = globals::features::upscaling;
			const std::scoped_lock presentationWorkLock(
				g_vrRenderScalePresentationWorkMutex);
			vr.menuPresentation.BeginEye(static_cast<unsigned>(eEye));
			const auto completedPairToken = g_vrSubmitPairBoundaryState.token;
			const SKSE::stl::scope_exit recordEyeCompletion([=]() noexcept {
				VRRenderScaleFrameBoundaryPolicy::RecordEyeCompletion(
					g_vrRelatchPairCompletion,
					completedPairToken,
					static_cast<uint32_t>(eEye));
			});
			uint64_t compositorCycleState =
				g_openVRSubmitCycleState.load(std::memory_order_acquire);
			uint64_t compositorCycleToken = compositorCycleState >> 1u;
			bool submitStageVendorResumeCooldownAtCycleStart =
				(compositorCycleState & kOpenVRCycleCooldownBit) != 0;
			const uint64_t postLoadSubmitScopeEpoch =
				upscaling.BeginVRPostLoadCompositorSubmitScope(
					compositorCycleToken);
			const SKSE::stl::scope_exit endPostLoadSubmitScope([&]() noexcept {
				upscaling.EndVRPostLoadCompositorSubmitScope(
					postLoadSubmitScopeEpoch);
			});
			const bool postLoadHoldActiveAtHookEntry =
				upscaling.IsVRPostLoadCompositorHoldActive();
			const bool quarantinedAtHookEntry =
				upscaling.ShouldQuarantineVRPostLoadCompositorCycle(
					compositorCycleToken);
			std::unique_lock postLoadSubmitLock(
				g_vrPostLoadCompositorSubmitMutex,
				std::defer_lock);
			if (postLoadSubmitScopeEpoch != 0 ||
				postLoadHoldActiveAtHookEntry ||
				quarantinedAtHookEntry) {
				// Keep startup hold/quarantine eye decisions serialized without
				// holding the post-load arbitration mutex across ordinary calls.
				postLoadSubmitLock.lock();
				compositorCycleState =
					g_openVRSubmitCycleState.load(std::memory_order_acquire);
				compositorCycleToken = compositorCycleState >> 1u;
				submitStageVendorResumeCooldownAtCycleStart =
					(compositorCycleState & kOpenVRCycleCooldownBit) != 0;
			}
			const auto& activePairBoundary =
				g_vrSubmitPairBoundaryState;
			const auto submitBoundaryObservation =
				VRSubmitInputFreshnessPolicy::ObserveNestedSubmit(
					activePairBoundary,
					pTexture,
					compositorCycleToken,
					globals::state ? globals::state->frameCount : 0u,
					GetCurrentThreadId(),
					nSubmitFlags);
			const auto submitBoundaryIdentity =
				VRSubmitInputFreshnessPolicy::ResolveSubmitBoundaryIdentity(
					submitBoundaryObservation);
			(void)upscaling.ObserveNeuralSubmitPairBoundaryEye(
				g_neuralSubmitPairBoundaryToken,
				compositorCycleToken,
				eEye,
				pTexture,
				nSubmitFlags);
#ifdef DEVBENCH_BRIDGE_ENABLED
			VRRenderScaleDevBenchBridge::RecordSubmitBoundaryRejection(
				VRSubmitInputFreshnessPolicy::ResolveOuterBoundaryRejection(
					submitBoundaryObservation));
#endif
			// Retain the complete stereo generation while vendor, overlay, and
			// OpenVR work runs. Observation commit revalidates this exact packet.
			const auto renderScalePresentationPacket =
				upscaling.CaptureVRRenderScaleStereoPresentationPacket(
					compositorCycleToken);
			const auto* renderScalePresentationPacketPtr =
				renderScalePresentationPacket.IsValid() ?
					&renderScalePresentationPacket :
					nullptr;
			const bool acceptedNativeRestoreCycleAtHookEntry =
				g_vrNativeRestoreCyclePresentationState
						.compositorCycleToken ==
					compositorCycleToken &&
				(g_vrNativeRestoreCyclePresentationState.path ==
						VRNativeRestoreCyclePresentationPath::Native ||
					g_vrNativeRestoreCyclePresentationState.path ==
						VRNativeRestoreCyclePresentationPath::
							BlackKeepalive);
			const auto rejectQuarantinedSubmit = [&](
													 [[maybe_unused]] const vr::Texture_t* a_texture,
													 [[maybe_unused]] const vr::VRTextureBounds_t* a_bounds) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				VRRenderScaleDevBenchBridge::RecordPresentationAuditObservation({
					.valid = true,
					.eyeIndex = static_cast<uint32_t>(eEye),
					.frame = globals::state ? globals::state->frameCount : 0,
					.compositorCycleToken = compositorCycleToken,
					.submitted = false,
					.selection = VRRenderScaleDevBenchBridge::
						PresentationAuditSelection::Quarantine,
				});
				const uint64_t probeSequence =
					upscaling.BeginVRLoadPresentationProbeSubmit(
						"compositor-quarantine",
						eEye,
						a_texture,
						a_bounds,
						nSubmitFlags,
						compositorCycleToken,
						false,
						nullptr);
				upscaling.CompleteVRLoadPresentationProbeSubmit(
					probeSequence,
					vr::VRCompositorError_RequestFailed);
				Upscaling::TraceVRMenuPresentationOpenVRSubmit(
					"post-load-cycle-quarantine",
					eEye,
					a_texture,
					a_bounds,
					nSubmitFlags,
					vr::VRCompositorError_RequestFailed);
#endif
				return vr::VRCompositorError_RequestFailed;
			};
			if (upscaling.ShouldQuarantineVRPostLoadCompositorCycle(
					compositorCycleToken) &&
				!acceptedNativeRestoreCycleAtHookEntry)
				return rejectQuarantinedSubmit(pTexture, pBounds);
			const Upscaling::VRRenderScalePresentationObservation* probePresentationObservation = nullptr;
			RetainedOpenVRSubmitPacket lastSubmitPacket{};
			auto submit = [&](const char* a_path,
							  const vr::Texture_t* a_texture,
							  const vr::VRTextureBounds_t* a_bounds,
							  vr::EVRSubmitFlags a_submitFlags,
							  uint64_t a_postLoadReleaseToken = 0,
							  uint64_t a_postLoadKeepaliveToken = 0,
							  const Upscaling::VRRenderScalePresentationObservation* a_probeObservation = nullptr,
							  Upscaling::VRPostLoadCompositorKeepaliveDisposition* a_keepaliveDisposition = nullptr,
							  bool a_allowPostLoadScopeRebase = false,
							  bool a_allowScreenshotCapture = true,
							  bool a_auditBlackKeepalive = false,
							  const vr::Texture_t* a_screenshotTexture = nullptr,
							  const vr::VRTextureBounds_t* a_screenshotBounds = nullptr) {
				(void)a_probeObservation;
				(void)a_auditBlackKeepalive;
				const bool observeScreenshot =
					a_allowScreenshotCapture &&
					globals::features::screenshotFeature.HasPendingCapture();
				winrt::com_ptr<ID3D11Texture2D> screenshotTextureLifetime;
				OpenVRSubmitLeasePolicy::PublicationLease screenshotLease{};
				vr::VRTextureBounds_t retainedScreenshotBounds{};
				bool hasScreenshotBounds = false;
				vr::EColorSpace screenshotColorSpace = vr::ColorSpace_Auto;
				const RetainedOpenVRSubmitPacket submitPacket = [&]() {
					const std::shared_lock renderTargetReadLock(
						Hooks::GetRenderTargetRecreationMutex());
					auto packet = CaptureRetainedOpenVRSubmitPacketLocked(
						eEye,
						a_texture,
						a_bounds,
						a_submitFlags);
					if (!observeScreenshot)
						return packet;

					const vr::Texture_t* screenshotTexture =
						a_screenshotTexture ? a_screenshotTexture : packet.GetTexture();
					const vr::VRTextureBounds_t* screenshotBounds =
						a_screenshotTexture ? a_screenshotBounds : packet.GetBounds();
					if (!screenshotTexture ||
						!screenshotTexture->handle ||
						screenshotTexture->eType != vr::TextureType_DirectX)
						return packet;

					screenshotTextureLifetime = a_screenshotTexture ?
					                                RetainExactOpenVRSubmitTexture(screenshotTexture->handle) :
					                                packet.colorLifetime;
					if (!screenshotTextureLifetime)
						return packet;

					winrt::com_ptr<ID3D11Device> screenshotDevice;
					screenshotTextureLifetime->GetDevice(screenshotDevice.put());
					if (!screenshotDevice || screenshotDevice.get() != globals::d3d::device) {
						screenshotTextureLifetime = nullptr;
						return packet;
					}
					if (screenshotBounds) {
						retainedScreenshotBounds = *screenshotBounds;
						hasScreenshotBounds = true;
					}
					screenshotColorSpace = screenshotTexture->eColorSpace;
					screenshotLease = {
						.generation = globals::state ?
						                  globals::state->GetCompletedRenderTargetResourcePublicationGeneration() :
						                  0u,
						.deviceIdentity = reinterpret_cast<std::uintptr_t>(screenshotDevice.get()),
						.colorTextureRetained = true,
						.depthTextureRequired = false,
						.depthTextureRetained = true,
					};
					return packet;
				}();
				const auto isSubmitPacketCurrent = [&]() {
					const std::shared_lock renderTargetReadLock(
						Hooks::GetRenderTargetRecreationMutex());
					return submitPacket.valid && submitPacket.IsCurrent();
				};
				const auto* retainedTexture =
					submitPacket.directX && !submitPacket.GetColorTexture() ?
						nullptr :
						submitPacket.GetTexture();
				const auto* retainedBounds = submitPacket.GetBounds();
#ifdef DEVBENCH_BRIDGE_ENABLED
				const uint64_t probeSequence = upscaling.BeginVRLoadPresentationProbeSubmit(
					a_path,
					submitPacket.eye,
					retainedTexture,
					retainedBounds,
					submitPacket.flags,
					compositorCycleToken,
					submitPacket.valid,
					a_probeObservation);
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
				nlohmann::json screenshotNeuralEvidence;
				if (observeScreenshot && screenshotTextureLifetime &&
					a_postLoadKeepaliveToken == 0 &&
					std::string_view(a_path) != "compositor-keepalive") {
					try {
						screenshotNeuralEvidence = upscaling.CaptureNeuralSubmission(
							submitPacket.eye, compositorCycleToken,
							screenshotTextureLifetime.get(), a_path, a_probeObservation);
					} catch (const std::exception& error) {
						screenshotNeuralEvidence = {
							{ "schemaVersion", 1 }, { "available", false }, { "reason", error.what() }
						};
					}
				}
#endif
#ifdef DEVBENCH_BRIDGE_ENABLED
				const auto renderMapCaptureGeneration = CSX::RenderMap::GetRuntime().ActiveCaptureGeneration();
#endif
				vr::EVRCompositorError result = submitPacket.captureError;
				if (submitPacket.valid) {
					if (Util::OpenCompositeTiming::NeedsObservation())
						Util::OpenCompositeTiming::BeforeSubmit(compositorCycleToken, static_cast<unsigned>(submitPacket.eye));
					result = func(
						_this,
						submitPacket.eye,
						retainedTexture,
						retainedBounds,
						submitPacket.flags);
				}
				const bool submitPacketCurrentAfterSubmit =
					isSubmitPacketCurrent();
				if (Util::OpenCompositeTiming::NeedsObservation())
					Util::OpenCompositeTiming::AfterSubmit(compositorCycleToken, static_cast<unsigned>(submitPacket.eye),
						result == vr::VRCompositorError_None && submitPacketCurrentAfterSubmit && submitPacket.directX);
				if (result == vr::VRCompositorError_None &&
					submitPacket.directX &&
					submitPacket.valid &&
					!submitPacketCurrentAfterSubmit) {
					logger::debug(
						"[VRSubmitLease] Discarding stale OpenVR Submit observation path={} eye={} capturedGeneration={} currentGeneration={}",
						a_path,
						static_cast<uint32_t>(submitPacket.eye),
						submitPacket.publicationLease.generation,
						globals::state ?
							globals::state->GetRenderTargetResourcePublicationGeneration() :
							0u);
				}
				if (result == vr::VRCompositorError_None &&
					submitPacketCurrentAfterSubmit &&
					observeScreenshot &&
					globals::features::screenshotFeature.HasPendingCapture()) {
					// Publication validity and the D3D staging copy form one claim/use
					// interval. Once staged, slower CPU work owns independent resources.
					const std::shared_lock renderTargetReadLock(
						Hooks::GetRenderTargetRecreationMutex());
					const bool screenshotCurrent =
						submitPacket.IsCurrent() &&
						screenshotTextureLifetime &&
						screenshotLease.IsValid() &&
						OpenVRSubmitLeasePolicy::CanPublish(
							screenshotLease,
							globals::state ?
								globals::state->GetRenderTargetResourcePublicationGeneration() :
								0u,
							reinterpret_cast<std::uintptr_t>(globals::d3d::device));
					if (screenshotCurrent &&
						globals::features::screenshotFeature.HasPendingCapture()) {
						globals::features::screenshotFeature.ObserveAcceptedVRSubmit(
							compositorCycleToken,
							screenshotLease.generation,
							screenshotLease.deviceIdentity,
							submitPacket.eye,
							screenshotTextureLifetime.get(),
							hasScreenshotBounds ? &retainedScreenshotBounds : nullptr,
							screenshotColorSpace
#ifdef DEVBENCH_BRIDGE_ENABLED
							,
							screenshotNeuralEvidence
#endif
						);
					}
				}
#ifdef DEVBENCH_BRIDGE_ENABLED
				if (result == vr::VRCompositorError_None &&
					submitPacketCurrentAfterSubmit &&
					submitPacket.directX &&
					submitPacket.GetColorTexture()) {
					const vr::VRTextureBounds_t fullBounds{ 0.0f, 0.0f, 1.0f, 1.0f };
					const auto& bounds = retainedBounds ? *retainedBounds : fullBounds;
					CSX::RenderMap::RecordRetainedEyeSubmission(
						CSX::RenderMap::GetRuntime(),
						Hooks::GetRenderTargetRecreationMutex(),
						submitPacket.publicationLease,
						renderMapCaptureGeneration,
						[&]() -> std::optional<CSX::RenderMap::RetainedEyePublication> {
							const auto generation = globals::state ? globals::state->GetRenderTargetResourcePublicationGeneration() : 0;
							const auto device = reinterpret_cast<std::uintptr_t>(globals::d3d::device);
							if (!OpenVRSubmitLeasePolicy::CanPublish(submitPacket.publicationLease, generation, device))
								return std::nullopt;
							return CSX::RenderMap::RetainedEyePublication{
								.generation = generation,
								.device = device,
								.cpuFrame = globals::state ? globals::state->frameCount : 0,
								.resource = DescribeSubmittedTexture(submitPacket.GetColorTexture())
							};
						},
						RenderMapEye(submitPacket.eye),
						submitPacket.eye == vr::Eye_Left ? 1u : 2u,
						bounds.uMin,
						bounds.vMin,
						bounds.uMax,
						bounds.vMax,
						static_cast<std::uint32_t>(submitPacket.flags),
						compositorCycleToken);
				}
#endif
				uint64_t completionScopeEpoch =
					postLoadSubmitScopeEpoch;
				if (a_allowPostLoadScopeRebase &&
					completionScopeEpoch != 0 &&
					!upscaling.IsVRInitialLoadPresentationProtectionActive() &&
					!upscaling.IsVRPostLoadCompositorHoldActive()) {
					// ShouldSuppress may deliberately retire the entry scope
					// before this exact native-restore Submit. Do not let that
					// stale, now-inactive epoch quarantine the accepted eye.
					// A newly armed/active hold remains non-rebasable and is
					// conservatively quarantined by Complete.
					completionScopeEpoch = 0;
				}
				const bool canPublishSubmitResult =
					submitPacketCurrentAfterSubmit && isSubmitPacketCurrent();
				const auto completionResult =
					result == vr::VRCompositorError_None && !canPublishSubmitResult ?
						vr::VRCompositorError_RequestFailed :
						result;
				const auto keepaliveDisposition =
					upscaling.CompleteVRPostLoadCompositorSubmit(
						submitPacket.eye,
						completionResult,
						a_postLoadReleaseToken,
						a_postLoadKeepaliveToken,
						compositorCycleToken,
						completionScopeEpoch);
				if (a_keepaliveDisposition)
					*a_keepaliveDisposition = keepaliveDisposition;
#ifdef DEVBENCH_BRIDGE_ENABLED
				upscaling.CompleteVRLoadPresentationProbeSubmit(probeSequence, result);
				if (a_auditBlackKeepalive) {
					VRRenderScaleDevBenchBridge::RecordPresentationAuditObservation({
						.valid = true,
						.eyeIndex = static_cast<uint32_t>(submitPacket.eye),
						.frame = globals::state ? globals::state->frameCount : 0,
						.compositorCycleToken = compositorCycleToken,
						.submitted = result == vr::VRCompositorError_None,
						.selection = VRRenderScaleDevBenchBridge::
							PresentationAuditSelection::BlackKeepalive,
					});
				}
				Upscaling::TraceVRMenuPresentationOpenVRSubmit(
					a_path,
					submitPacket.eye,
					retainedTexture,
					retainedBounds,
					submitPacket.flags,
					result);
#endif
				lastSubmitPacket = submitPacket;
				return result;
			};
			const auto isCurrentSubmitSuccess = [&](vr::EVRCompositorError a_result) {
				if (a_result != vr::VRCompositorError_None) {
					return false;
				}
				const std::shared_lock renderTargetReadLock(
					Hooks::GetRenderTargetRecreationMutex());
				return lastSubmitPacket.IsCurrent();
			};
			auto suppressPostLoadSubmit = [&](
											  const char* a_candidatePath,
											  const vr::Texture_t* a_texture,
											  const vr::VRTextureBounds_t* a_bounds,
											  const Upscaling::VRPostLoadCompositorKeepaliveSubmission& a_keepalive,
											  bool a_recordCandidateObservationOnFallback,
											  bool a_allowCandidateFallback = true) {
				if (a_keepalive.quarantine)
					return rejectQuarantinedSubmit(a_texture, a_bounds);
#ifdef DEVBENCH_BRIDGE_ENABLED
				// Queue the candidate for inspection, but deliberately leave its
				// compositor result unknown because OpenVR is not called.
				(void)upscaling.BeginVRLoadPresentationProbeSubmit(
					"compositor-hold",
					eEye,
					a_texture,
					a_bounds,
					nSubmitFlags,
					compositorCycleToken,
					false,
					probePresentationObservation);
#endif
				const auto submitCandidateFallback = [&]() {
					const auto fallbackResult = submit(
						a_candidatePath,
						a_texture,
						a_bounds,
						nSubmitFlags,
						0,
						0,
						probePresentationObservation);
					if (isCurrentSubmitSuccess(fallbackResult) &&
						a_recordCandidateObservationOnFallback &&
						probePresentationObservation &&
						probePresentationObservation->valid) {
						upscaling.RecordVRRenderScalePresentationObservation(
							*probePresentationObservation,
							false,
							renderScalePresentationPacketPtr);
					}
					return fallbackResult;
				};

				// ShouldSuppress supplies either an explicit one-cycle
				// quarantine or a real black submission. Preserve continuity if
				// neither invariant is satisfied instead of manufacturing a
				// successful no-submit result.
				if (!a_keepalive.IsValid()) {
					return a_allowCandidateFallback ?
					           submitCandidateFallback() :
					           vr::VRCompositorError_RequestFailed;
				}

				Upscaling::VRPostLoadCompositorKeepaliveDisposition
					keepaliveDisposition =
						Upscaling::VRPostLoadCompositorKeepaliveDisposition::
							NotApplicable;
				vr.RenderLoadingStatusKeepalive(
					eEye, a_keepalive.lifetime.get(), a_keepalive.clearedUAV.get(),
					a_keepalive.bounds, a_keepalive.token);
				const auto keepaliveResult = submit(
					"compositor-keepalive",
					&a_keepalive.texture,
					&a_keepalive.bounds,
					vr::Submit_Default,
					0,
					a_keepalive.token,
					nullptr,
					&keepaliveDisposition,
					false,
					false,
					true);
				switch (keepaliveDisposition) {
				case Upscaling::VRPostLoadCompositorKeepaliveDisposition::
					Accepted:
					return keepaliveResult;
				case Upscaling::VRPostLoadCompositorKeepaliveDisposition::
					AlreadySatisfied:
					return vr::VRCompositorError_None;
				case Upscaling::VRPostLoadCompositorKeepaliveDisposition::
					RejectedCanFallback:
					// OpenVR rejected the keepalive before either eye was
					// accepted. Fail open once to the exact candidate.
					return a_allowCandidateFallback ?
					           submitCandidateFallback() :
					           keepaliveResult;
				default:
					// Transient, peer-satisfied, and interface-level failures
					// must not issue a second, visually different Submit.
					return keepaliveResult;
				}
			};

			// DevBench may install the interception before the production render
			// path needs it so startup/loading submissions can be observed. Until
			// the ordinary call site enables processing, preserve those submits
			// unchanged and use the hook only as a probe boundary.
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (!g_openVRSubmitProcessingEnabled.load(
					std::memory_order_acquire) &&
				!acceptedNativeRestoreCycleAtHookEntry)
				return submit("original", pTexture, pBounds, nSubmitFlags);
#endif

			Upscaling::VRRenderScalePresentationObservation
				presentationObservation{};
			bool nativeRestoreCandidate =
				upscaling.PrepareVRNativeRestorePresentationObservation(
					eEye,
					compositorCycleToken,
					pTexture,
					pBounds,
					presentationObservation);
			auto originalSubmitDecision =
				upscaling.ClassifyVRRenderScaleOriginalSubmitFallback(
					eEye,
					pTexture,
					pBounds);
			bool nativeRestoreGuardActive =
				originalSubmitDecision.IsNativeRestoreGuarded();
			bool nativeRestoreContinuityCandidate =
				originalSubmitDecision.IsNativeRestoreContinuity();
			uint64_t nativeRestoreGuardEpoch =
				originalSubmitDecision.nativeRestoreGuardEpoch;
			const auto refreshOriginalSubmitDecision = [&]() {
				originalSubmitDecision =
					upscaling.ClassifyVRRenderScaleOriginalSubmitFallback(
						eEye,
						pTexture,
						pBounds);
				nativeRestoreGuardActive =
					originalSubmitDecision.IsNativeRestoreGuarded();
				nativeRestoreContinuityCandidate =
					originalSubmitDecision.IsNativeRestoreContinuity();
				nativeRestoreGuardEpoch =
					originalSubmitDecision.nativeRestoreGuardEpoch;
				if (nativeRestoreGuardActive) {
					Upscaling::VRRenderScalePresentationObservation
						freshNativeObservation{};
					nativeRestoreCandidate =
						upscaling.PrepareVRNativeRestorePresentationObservation(
							eEye,
							compositorCycleToken,
							pTexture,
							pBounds,
							freshNativeObservation);
					// Replace the prior evidence even when the fresh candidate is
					// invalid. A guard may have armed after vendor evaluation, and
					// stale vendor/native evidence must not cross that epoch
					// boundary into post-load arbitration or stabilization.
					presentationObservation = freshNativeObservation;
				} else {
					nativeRestoreCandidate = false;
				}
			};
			auto& nativeRestoreCycle =
				g_vrNativeRestoreCyclePresentationState;
			const auto nativeRestoreTransition =
				upscaling.GetVRRenderScaleTransitionSnapshot();
			const uint32_t nativeRestoreContractGeneration =
				nativeRestoreGuardActive &&
						nativeRestoreTransition.applied.valid &&
						nativeRestoreTransition.applied.transitionEpoch ==
							nativeRestoreGuardEpoch ?
					nativeRestoreTransition.applied.contractGeneration :
					0u;
			const bool currentCycleAlreadyOwned =
				nativeRestoreCycle.path !=
					VRNativeRestoreCyclePresentationPath::Unset &&
				nativeRestoreCycle.compositorCycleToken ==
					compositorCycleToken;
			if (!currentCycleAlreadyOwned) {
				nativeRestoreCycle.Reset();
				if (nativeRestoreGuardActive) {
					nativeRestoreCycle.guardEpoch =
						nativeRestoreGuardEpoch;
					nativeRestoreCycle.compositorCycleToken =
						compositorCycleToken;
					nativeRestoreCycle.contractGeneration =
						nativeRestoreContractGeneration;
				}
			}
			const auto rejectNativeRestoreCycle = [&](
													  vr::EVRCompositorError a_result,
													  uint64_t a_postLoadKeepaliveToken = 0) {
				nativeRestoreCycle.path =
					VRNativeRestoreCyclePresentationPath::Rejected;
				nativeRestoreCycle.rejectionResult =
					a_result == vr::VRCompositorError_None ?
						vr::VRCompositorError_RequestFailed :
						a_result;
				nativeRestoreCycle.postLoadKeepaliveToken =
					a_postLoadKeepaliveToken;
				nativeRestoreCycle.texture = {};
				nativeRestoreCycle.textureHasPose = false;
				nativeRestoreCycle.textureWithPose = {};
				nativeRestoreCycle.nativeBounds = {};
				nativeRestoreCycle.nativeSourceEye = vr::Eye_Left;
				nativeRestoreCycle.nativeSubmitFlags =
					vr::Submit_Default;
				nativeRestoreCycle.lifetime = nullptr;
				return nativeRestoreCycle.rejectionResult;
			};
			const auto commitAcceptedNativeRestoreCycle =
				[&](
					VRNativeRestoreCyclePresentationPath a_path,
					const winrt::com_ptr<ID3D11Texture2D>& a_lifetime,
					const vr::Texture_t& a_texture,
					const vr::VRTextureBounds_t& a_bounds,
					vr::EVREye a_sourceEye,
					vr::EVRSubmitFlags a_submitFlags,
					uint64_t a_postLoadKeepaliveToken = 0,
					const vr::VRTextureWithPose_t* a_textureWithPose =
						nullptr) {
					const bool textureHasPose =
						(static_cast<uint32_t>(a_submitFlags) &
							static_cast<uint32_t>(
								vr::Submit_TextureWithPose)) != 0;
					if ((a_path !=
								VRNativeRestoreCyclePresentationPath::
									Native &&
							a_path !=
								VRNativeRestoreCyclePresentationPath::
									BlackKeepalive) ||
						!a_lifetime ||
						!a_texture.handle ||
						(textureHasPose && !a_textureWithPose)) {
						return false;
					}

					nativeRestoreCycle.path = a_path;
					nativeRestoreCycle.rejectionResult =
						vr::VRCompositorError_RequestFailed;
					nativeRestoreCycle.postLoadKeepaliveToken =
						a_postLoadKeepaliveToken;
					nativeRestoreCycle.lifetime = a_lifetime;
					nativeRestoreCycle.texture = a_texture;
					nativeRestoreCycle.texture.handle =
						nativeRestoreCycle.lifetime.get();
					nativeRestoreCycle.textureHasPose =
						textureHasPose;
					nativeRestoreCycle.textureWithPose =
						textureHasPose ?
							*a_textureWithPose :
							vr::VRTextureWithPose_t{};
					if (textureHasPose) {
						nativeRestoreCycle.textureWithPose.handle =
							nativeRestoreCycle.lifetime.get();
					}
					nativeRestoreCycle.nativeBounds = a_bounds;
					nativeRestoreCycle.nativeSourceEye = a_sourceEye;
					nativeRestoreCycle.nativeSubmitFlags =
						a_submitFlags;
					return true;
				};
			const auto recordStrictNativeRestoreObservationIfCurrent =
				[&](
					uint64_t a_expectedGuardEpoch,
					uint32_t a_expectedContractGeneration,
					ID3D11Texture2D* a_expectedTexture) {
#ifdef DEVBENCH_BRIDGE_ENABLED
					const uint32_t diagnosticFrame =
						globals::state ? globals::state->frameCount : 0u;
#endif
					if (a_expectedGuardEpoch == 0 ||
						!a_expectedTexture ||
						upscaling.GetVRNativeRestorePresentationGuardActiveEpoch() !=
							a_expectedGuardEpoch ||
						upscaling.IsVRInitialLoadPresentationProtectionActive() ||
						upscaling.IsVRPostLoadCompositorHoldActive() ||
						upscaling.ShouldQuarantineVRPostLoadCompositorCycle(
							compositorCycleToken)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
						upscaling.RecordVRNativeRestoreCommitDiagnostic(
							Upscaling::VRNativeRestoreCommitDiagnosticOutcome::
								PreSubmitProtectionRejected,
							diagnosticFrame,
							compositorCycleToken);
#endif
						return;
					}

					if (!isCurrentSubmitSuccess(vr::VRCompositorError_None) ||
						!lastSubmitPacket.GetColorTexture() ||
						lastSubmitPacket.GetColorTexture() !=
							a_expectedTexture) {
#ifdef DEVBENCH_BRIDGE_ENABLED
						upscaling.RecordVRNativeRestoreCommitDiagnostic(
							Upscaling::VRNativeRestoreCommitDiagnosticOutcome::
								SubmitLeaseRejected,
							diagnosticFrame,
							compositorCycleToken);
#endif
						return;
					}

					Upscaling::VRRenderScalePresentationObservation
						freshObservation{};
					if (!upscaling.PrepareVRNativeRestorePresentationObservation(
							lastSubmitPacket.eye,
							compositorCycleToken,
							lastSubmitPacket.GetTexture(),
							lastSubmitPacket.GetBounds(),
							freshObservation) ||
						!freshObservation.valid ||
						freshObservation.transitionEpoch !=
							a_expectedGuardEpoch ||
						freshObservation.contractGeneration !=
							a_expectedContractGeneration) {
#ifdef DEVBENCH_BRIDGE_ENABLED
						upscaling.RecordVRNativeRestoreCommitDiagnostic(
							Upscaling::VRNativeRestoreCommitDiagnosticOutcome::
								PostSubmitPreparationRejected,
							diagnosticFrame,
							compositorCycleToken);
#endif
						return;
					}
					if (
						upscaling.GetVRNativeRestorePresentationGuardActiveEpoch() !=
							a_expectedGuardEpoch ||
						upscaling.IsVRInitialLoadPresentationProtectionActive() ||
						upscaling.IsVRPostLoadCompositorHoldActive() ||
						upscaling.ShouldQuarantineVRPostLoadCompositorCycle(
							compositorCycleToken)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
						upscaling.RecordVRNativeRestoreCommitDiagnostic(
							Upscaling::VRNativeRestoreCommitDiagnosticOutcome::
								PostSubmitProtectionRejected,
							diagnosticFrame,
							compositorCycleToken);
#endif
						return;
					}
					[[maybe_unused]] const bool recorded = upscaling
				                                               .RecordVRNativeRestorePresentationObservationIfUnprotected(
																   freshObservation,
																   renderScalePresentationPacketPtr);
#ifdef DEVBENCH_BRIDGE_ENABLED
					upscaling.RecordVRNativeRestoreCommitDiagnostic(
						recorded ?
							Upscaling::VRNativeRestoreCommitDiagnosticOutcome::Recorded :
							Upscaling::VRNativeRestoreCommitDiagnosticOutcome::
								ControllerCommitRejected,
						diagnosticFrame,
						compositorCycleToken);
#endif
				};
			const auto submitLatchedNativeRestoreCycle = [&](
															 const char* a_path,
															 bool a_recordStrictObservation = false) {
				if (nativeRestoreCycle.path ==
					VRNativeRestoreCyclePresentationPath::Rejected) {
#ifdef DEVBENCH_BRIDGE_ENABLED
					Upscaling::TraceVRMenuPresentationOpenVRSubmit(
						"native-restore-cycle-rejected",
						eEye,
						pTexture,
						pBounds,
						nSubmitFlags,
						nativeRestoreCycle.rejectionResult);
#endif
					return nativeRestoreCycle.rejectionResult;
				}
				if (!nativeRestoreCycle.lifetime ||
					!nativeRestoreCycle.texture.handle ||
					(nativeRestoreCycle.path !=
							VRNativeRestoreCyclePresentationPath::
								Native &&
						nativeRestoreCycle.path !=
							VRNativeRestoreCyclePresentationPath::
								BlackKeepalive)) {
					return vr::VRCompositorError_RequestFailed;
				}
				const vr::VRTextureBounds_t bounds =
					nativeRestoreCycle.path ==
							VRNativeRestoreCyclePresentationPath::Native ?
						GetCombinedStereoEyeBounds(
							eEye,
							nativeRestoreCycle.nativeSourceEye,
							nativeRestoreCycle.nativeBounds) :
						nativeRestoreCycle.nativeBounds;
				const auto submitFlags =
					nativeRestoreCycle.path ==
							VRNativeRestoreCyclePresentationPath::Native ?
						nativeRestoreCycle.nativeSubmitFlags :
						vr::Submit_Default;
				const vr::Texture_t* retainedSubmitTexture =
					nativeRestoreCycle.textureHasPose ?
						static_cast<const vr::Texture_t*>(
							&nativeRestoreCycle.textureWithPose) :
						&nativeRestoreCycle.texture;
				const auto result = submit(
					a_path,
					retainedSubmitTexture,
					&bounds,
					submitFlags,
					0,
					nativeRestoreCycle.postLoadKeepaliveToken,
					a_recordStrictObservation ?
						&presentationObservation :
						nullptr,
					nullptr,
					nativeRestoreCycle.postLoadKeepaliveToken == 0,
					nativeRestoreCycle.path == VRNativeRestoreCyclePresentationPath::Native);
				const bool currentSubmitSuccess =
					isCurrentSubmitSuccess(result);
				if (currentSubmitSuccess &&
					a_recordStrictObservation &&
					presentationObservation.valid) {
					recordStrictNativeRestoreObservationIfCurrent(
						nativeRestoreCycle.guardEpoch,
						nativeRestoreCycle.contractGeneration,
						nativeRestoreCycle.lifetime.get());
				} else if (
					!currentSubmitSuccess &&
					nativeRestoreCycle.path ==
						VRNativeRestoreCyclePresentationPath::Native &&
					nativeRestoreCycle.guardEpoch != 0) {
					upscaling.RecordVRNativeRestorePresentationRejection(
						compositorCycleToken,
						nativeRestoreCycle.guardEpoch,
						result == vr::VRCompositorError_None ?
							"render-target relatch invalidated the retained native peer eye" :
							"OpenVR rejected the retained native peer eye");
				}
				return result;
			};
			const auto submitNativeRestoreKeepalive = [&]() {
				if (nativeRestoreCycle.path ==
						VRNativeRestoreCyclePresentationPath::Native ||
					nativeRestoreCycle.path ==
						VRNativeRestoreCyclePresentationPath::
							BlackKeepalive ||
					nativeRestoreCycle.path ==
						VRNativeRestoreCyclePresentationPath::Rejected) {
					return submitLatchedNativeRestoreCycle(
						nativeRestoreCycle.path ==
								VRNativeRestoreCyclePresentationPath::
									Native ?
							"native-restore-cycle-native" :
							"native-restore-cycle-black");
				}
				Upscaling::VRNativeRestoreCompositorKeepaliveSubmission
					keepalive{};
				if (!upscaling.PrepareVRNativeRestoreCompositorKeepalive(
						nativeRestoreGuardEpoch,
						compositorCycleToken,
						pTexture,
						pBounds,
						keepalive)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
					Upscaling::TraceVRMenuPresentationOpenVRSubmit(
						"native-restore-keepalive-unavailable",
						eEye,
						pTexture,
						pBounds,
						nSubmitFlags,
						vr::VRCompositorError_RequestFailed);
#endif
					return rejectNativeRestoreCycle(
						vr::VRCompositorError_RequestFailed);
				}
				const auto result = submit(
					"native-restore-keepalive",
					&keepalive.texture,
					&keepalive.bounds,
					vr::Submit_Default,
					0,
					0,
					nullptr,
					nullptr,
					true,
					false);
				if (!isCurrentSubmitSuccess(result)) {
					rejectNativeRestoreCycle(result);
					upscaling.RecordVRNativeRestorePresentationRejection(
						compositorCycleToken,
						nativeRestoreGuardEpoch,
						result == vr::VRCompositorError_None ?
							"render-target relatch invalidated the first native-restore black keepalive eye" :
							"OpenVR rejected the first native-restore black keepalive eye");
					return result;
				}
				if (!commitAcceptedNativeRestoreCycle(
						VRNativeRestoreCyclePresentationPath::
							BlackKeepalive,
						keepalive.lifetime,
						keepalive.texture,
						keepalive.bounds,
						eEye,
						vr::Submit_Default)) {
					rejectNativeRestoreCycle(
						vr::VRCompositorError_RequestFailed);
					upscaling.RecordVRNativeRestorePresentationRejection(
						compositorCycleToken,
						nativeRestoreGuardEpoch,
						"accepted black keepalive eye could not establish retained cycle ownership");
				}
				return result;
			};
			const auto submitNewNativeRestoreCycle = [&](
														 bool a_recordStrictObservation) {
				if (!pTexture ||
					!pTexture->handle ||
					pTexture->eType != vr::TextureType_DirectX ||
					!pBounds) {
					upscaling.RecordVRNativeRestorePresentationRejection(
						compositorCycleToken,
						nativeRestoreGuardEpoch,
						"native candidate could not be retained for cycle ownership");
					return submitNativeRestoreKeepalive();
				}
				auto lifetime =
					ResolveSubmitTexture2D(
						pTexture->handle);
				if (!lifetime) {
					upscaling.RecordVRNativeRestorePresentationRejection(
						compositorCycleToken,
						nativeRestoreGuardEpoch,
						"native candidate texture identity could not be retained");
					return submitNativeRestoreKeepalive();
				}

				vr::Texture_t retainedTexture = *pTexture;
				retainedTexture.handle = lifetime.get();
				const bool textureHasPose =
					(static_cast<uint32_t>(nSubmitFlags) &
						static_cast<uint32_t>(
							vr::Submit_TextureWithPose)) != 0;
				vr::VRTextureWithPose_t retainedTextureWithPose{};
				const vr::Texture_t* retainedSubmitTexture =
					&retainedTexture;
				if (textureHasPose) {
					retainedTextureWithPose =
						*static_cast<const vr::VRTextureWithPose_t*>(
							pTexture);
					retainedTextureWithPose.handle =
						lifetime.get();
					retainedSubmitTexture =
						static_cast<const vr::Texture_t*>(
							&retainedTextureWithPose);
				}
				const auto result = submit(
					"native-restore-cycle-native",
					retainedSubmitTexture,
					pBounds,
					nSubmitFlags,
					0,
					0,
					a_recordStrictObservation ?
						&presentationObservation :
						nullptr,
					nullptr,
					true);
				if (!isCurrentSubmitSuccess(result)) {
					rejectNativeRestoreCycle(result);
					upscaling.RecordVRNativeRestorePresentationRejection(
						compositorCycleToken,
						nativeRestoreGuardEpoch,
						result == vr::VRCompositorError_None ?
							"render-target relatch invalidated the first guarded native eye" :
							"OpenVR rejected the first guarded native eye");
					return result;
				}
				if (!commitAcceptedNativeRestoreCycle(
						VRNativeRestoreCyclePresentationPath::Native,
						lifetime,
						retainedTexture,
						*pBounds,
						eEye,
						nSubmitFlags,
						0,
						textureHasPose ?
							&retainedTextureWithPose :
							nullptr)) {
					rejectNativeRestoreCycle(
						vr::VRCompositorError_RequestFailed);
					upscaling.RecordVRNativeRestorePresentationRejection(
						compositorCycleToken,
						nativeRestoreGuardEpoch,
						"accepted native eye could not establish retained cycle ownership");
					return result;
				}
				if (a_recordStrictObservation &&
					presentationObservation.valid) {
					recordStrictNativeRestoreObservationIfCurrent(
						nativeRestoreCycle.guardEpoch,
						nativeRestoreCycle.contractGeneration,
						nativeRestoreCycle.lifetime.get());
				}
				return result;
			};
			if (nativeRestoreCycle.path ==
				VRNativeRestoreCyclePresentationPath::Rejected) {
				if (nativeRestoreGuardActive &&
					nativeRestoreCycle.postLoadKeepaliveToken == 0 &&
					!upscaling.IsVRInitialLoadPresentationProtectionActive() &&
					!upscaling.IsVRPostLoadCompositorHoldActive() &&
					!upscaling.ShouldQuarantineVRPostLoadCompositorCycle(
						compositorCycleToken)) {
					upscaling.RecordVRNativeRestorePresentationRejection(
						compositorCycleToken,
						nativeRestoreGuardEpoch,
						"native restore cycle has an unproven first-eye submission");
				}
				return submitLatchedNativeRestoreCycle(
					"native-restore-cycle-rejected");
			}
			if (nativeRestoreCycle.path ==
				VRNativeRestoreCyclePresentationPath::
					BlackKeepalive) {
				if (nativeRestoreGuardActive &&
					nativeRestoreCycle.postLoadKeepaliveToken == 0 &&
					!upscaling.IsVRInitialLoadPresentationProtectionActive() &&
					!upscaling.IsVRPostLoadCompositorHoldActive() &&
					!upscaling.ShouldQuarantineVRPostLoadCompositorCycle(
						compositorCycleToken)) {
					upscaling.RecordVRNativeRestorePresentationRejection(
						compositorCycleToken,
						nativeRestoreGuardEpoch,
						"native restore cycle is already owned by black keepalive");
				}
				return submitLatchedNativeRestoreCycle(
					"native-restore-cycle-black");
			}
			if (nativeRestoreCycle.path ==
				VRNativeRestoreCyclePresentationPath::Native) {
				winrt::com_ptr<ID3D11Texture2D> currentTexture;
				if (nativeRestoreContinuityCandidate &&
					pTexture &&
					pTexture->handle &&
					pTexture->eType ==
						vr::TextureType_DirectX) {
					currentTexture =
						ResolveSubmitTexture2D(
							pTexture->handle);
				}
				const bool sameNativeCycleSource =
					nativeRestoreContinuityCandidate &&
					currentTexture &&
					currentTexture.get() ==
						nativeRestoreCycle.lifetime.get();
				if (!sameNativeCycleSource) {
					if (nativeRestoreGuardActive) {
						upscaling.RecordVRNativeRestorePresentationRejection(
							compositorCycleToken,
							nativeRestoreGuardEpoch,
							"native restore peer did not match the cycle-owned native source");
					}
				}
				const bool recordStrictObservation =
					sameNativeCycleSource &&
					nativeRestoreGuardActive &&
					nativeRestoreCandidate &&
					presentationObservation.valid &&
					presentationObservation.transitionEpoch ==
						nativeRestoreCycle.guardEpoch &&
					presentationObservation.contractGeneration ==
						nativeRestoreCycle.contractGeneration;
				return submitLatchedNativeRestoreCycle(
					"native-restore-cycle-native",
					recordStrictObservation);
			}
			if (!upscaling.IsVRPostLoadCompositorHoldActive() &&
				!upscaling.IsVRRenderScaleModeLatched() &&
				!upscaling.IsPresentationUpscalingActive() &&
				!ShouldRenderInSceneContent(vr) &&
				!nativeRestoreGuardActive) {
				return submit("original", pTexture, pBounds, nSubmitFlags);
			}

			uint64_t postLoadReleaseToken = 0;
			Upscaling::VRPostLoadCompositorKeepaliveSubmission postLoadKeepalive{};

			// Only process DirectX textures - skip OpenGL/Vulkan to avoid undefined behavior
			if (pTexture && pTexture->handle && pTexture->eType == vr::TextureType_DirectX) {
				vr::Texture_t upscaledTexture{};
				vr::VRTextureBounds_t upscaledBounds{};
				if (!presentationObservation.valid &&
					upscaling.SubmitVRUpscaledFrame(eEye, compositorCycleToken, submitBoundaryIdentity, submitStageVendorResumeCooldownAtCycleStart, pTexture, pBounds, upscaledTexture, upscaledBounds, presentationObservation)) {
					refreshOriginalSubmitDecision();
					if (!nativeRestoreGuardActive) {
						probePresentationObservation = &presentationObservation;
						if (upscaling.ShouldSuppressVRPostLoadCompositorSubmit(
								eEye,
								&upscaledTexture,
								&upscaledBounds,
								&presentationObservation,
								compositorCycleToken,
								postLoadReleaseToken,
								postLoadKeepalive)) {
							return suppressPostLoadSubmit(
								"upscaled",
								&upscaledTexture,
								&upscaledBounds,
								postLoadKeepalive,
								true);
						}
						refreshOriginalSubmitDecision();
						if (!nativeRestoreGuardActive) {
							bool inSceneOverlayComposited = false;
							vr::Texture_t inSceneTexture{};
							const vr::Texture_t* presentedTexture = &upscaledTexture;
							if (postLoadReleaseToken == 0 &&
								ShouldRenderInSceneContent(vr) &&
								upscaledTexture.handle &&
								upscaledTexture.eType == vr::TextureType_DirectX) {
								if (vr.PrepareInSceneOverlaySubmitTexture(
										eEye,
										&upscaledTexture,
										&upscaledBounds,
										inSceneTexture)) {
									presentedTexture = &inSceneTexture;
									inSceneOverlayComposited = true;
								}
							}
							const auto result = submit(
								"upscaled",
								presentedTexture,
								&upscaledBounds,
								nSubmitFlags,
								postLoadReleaseToken,
								0,
								&presentationObservation,
								nullptr,
								false,
								true,
								false,
								&upscaledTexture,
								&upscaledBounds);
							if (isCurrentSubmitSuccess(result)) {
								upscaling.RecordVRRenderScalePresentationObservation(
									presentationObservation,
									false,
									renderScalePresentationPacketPtr);
								if (inSceneOverlayComposited) {
									vr.RecordInSceneMenuPresentation(eEye);
									vr.MarkAutoHideOverlayPresented();
								}
							}
							return result;
						}
					}

					// A native-restore guard armed while the vendor work was in
					// flight. Discard that output and validate the exact original
					// candidate under the guarded fallback policy below.
					if (!nativeRestoreCandidate)
						presentationObservation = {};
				}

				// Submit-stage work can span a relatch boundary. Classify the
				// exact original candidate again at the fallback commit point
				// and use this one epoch-tagged decision for every downstream
				// suppression, overlay, and watchdog action.
				refreshOriginalSubmitDecision();

				probePresentationObservation =
					presentationObservation.valid ? &presentationObservation : nullptr;
				if (upscaling.ShouldSuppressVRPostLoadCompositorSubmit(
						eEye,
						pTexture,
						pBounds,
						presentationObservation.valid ? &presentationObservation : nullptr,
						compositorCycleToken,
						postLoadReleaseToken,
						postLoadKeepalive)) {
					const auto suppressionResult =
						suppressPostLoadSubmit(
							"original",
							pTexture,
							pBounds,
							postLoadKeepalive,
							presentationObservation.path ==
									UpscalingContracts::VRRenderScalePresentationPath::BoundsMismatchOriginalFallback ||
								presentationObservation.path ==
									UpscalingContracts::VRRenderScalePresentationPath::NativeOriginal,
							!nativeRestoreGuardActive);
					if (!nativeRestoreGuardActive)
						return suppressionResult;

					// During native restore, post-load arbitration may only
					// establish the black class. Candidate fallback is disabled
					// above so an accepted result is unambiguously the retained
					// keepalive (including AlreadySatisfied, whose black
					// occupancy was proven by the post-load controller).
					if (isCurrentSubmitSuccess(suppressionResult) &&
						postLoadKeepalive.IsValid() &&
						commitAcceptedNativeRestoreCycle(
							VRNativeRestoreCyclePresentationPath::
								BlackKeepalive,
							postLoadKeepalive.lifetime,
							postLoadKeepalive.texture,
							postLoadKeepalive.bounds,
							eEye,
							vr::Submit_Default,
							postLoadKeepalive.token)) {
						return suppressionResult;
					}

					rejectNativeRestoreCycle(
						suppressionResult,
						postLoadKeepalive.token);
					upscaling.RecordVRNativeRestorePresentationRejection(
						compositorCycleToken,
						nativeRestoreGuardEpoch,
						"post-load arbitration did not prove first-eye black ownership");
					return suppressionResult;
				}

				if (postLoadReleaseToken == 0 &&
					!nativeRestoreGuardActive &&
					upscaling.IsSubmitStageDeviceLost() &&
					upscaling.IsVRRenderScaleModeActive()) {
					// A removed device cannot supply a valid compositor texture.
					return vr::VRCompositorError_RequestFailed;
				}

				// Post-load arbitration may itself span a controller change.
				// Refresh at the final original/overlay commit point.
				refreshOriginalSubmitDecision();
				if (postLoadReleaseToken == 0 &&
					nativeRestoreGuardActive &&
					upscaling.ShouldQuarantineVRPostLoadCompositorCycle(
						compositorCycleToken)) {
					rejectNativeRestoreCycle(
						vr::VRCompositorError_RequestFailed);
					return rejectQuarantinedSubmit(
						pTexture,
						pBounds);
				}
				const bool suppressOriginalFallback =
					postLoadReleaseToken == 0 &&
					originalSubmitDecision.ShouldSuppress();

				const auto overlaySuppressionReasons =
					upscaling.GetVRInSceneOverlaySubmitSuppressionReasons();
				const bool menuSessionOpen =
					globals::menu && globals::menu->IsMenuSessionOpen();
				const bool stablePresentationProven =
					menuSessionOpen &&
					renderScalePresentationPacketPtr &&
					(suppressOriginalFallback || VRInSceneOverlaySubmitPolicy::IsQueuedReplacementOnly(
													 overlaySuppressionReasons)) &&
					upscaling.IsVRRenderScaleStablePresentationPacketCurrent(
						*renderScalePresentationPacketPtr,
						eEye,
						pTexture,
						pBounds);
				const bool admitInSceneOverlaySubmit =
					VRInSceneOverlaySubmitPolicy::ShouldAdmit({
						.suppressionReasons = overlaySuppressionReasons,
						.mainMenuOpen = globals::state && globals::state->isMainMenuOpen,
						.menuSessionOpen = menuSessionOpen,
						.submitStageUpscalingActive =
							upscaling.IsSubmitStageUpscalingActive(),
						.renderTargetRecreateInProgress =
							upscaling.IsPerfModeRenderTargetRecreateInProgress(),
						.originalSubmitCandidateSafe =
							!originalSubmitDecision.IsNativeRestoreGuarded() &&
							(!suppressOriginalFallback || stablePresentationProven),
						.stablePresentationProven = stablePresentationProven,
						.deviceLost = upscaling.IsSubmitStageDeviceLost(),
						.nativeRestoreGuardActive = nativeRestoreGuardActive,
					});
				if (postLoadReleaseToken == 0 &&
					!nativeRestoreGuardActive &&
					!upscaling.IsVRProtectedFullSizeSubmitTexture(pTexture) &&
					admitInSceneOverlaySubmit) {
					vr::Texture_t overlayTexture{};
					if (vr.PrepareInSceneOverlaySubmitTexture(eEye, pTexture, pBounds, overlayTexture)) {
						const auto result = submit(
							"in-scene-overlay",
							&overlayTexture,
							pBounds,
							nSubmitFlags,
							0,
							0,
							nullptr,
							nullptr,
							false,
							true,
							false,
							pTexture,
							pBounds);
						if (isCurrentSubmitSuccess(result)) {
							vr.RecordInSceneMenuPresentation(eEye);
							vr.MarkAutoHideOverlayPresented();
						}
						return result;
					}
				}
				if (suppressOriginalFallback) {
					if (nativeRestoreGuardActive) {
						upscaling.RecordVRNativeRestorePresentationRejection(
							compositorCycleToken,
							nativeRestoreGuardEpoch,
							"native output identity, dimensions, bounds, or content proof rejected");
						return submitNativeRestoreKeepalive();
					}
					static std::atomic_bool loggedRenderScaleCurrentFallback{ false };
					if (!loggedRenderScaleCurrentFallback.exchange(true, std::memory_order_relaxed)) {
						logger::warn(
							"[VRRenderScale] Final-size presentation is unavailable during a transition or menu transaction; truthfully submitting the current reduced candidate as a lower-fidelity fail-open.");
					}
					// OpenVR accepts normalized bounds independently of the texture's pixel
					// dimensions. A real submission of the current DirectX candidate is a
					// truthful, lower-fidelity fail-open; omitting Submit instead asks the
					// compositor/ASW to reuse an unrelated stale frame.
					return submit(
						"reduced-candidate-fail-open",
						pTexture,
						pBounds,
						nSubmitFlags,
						0,
						0,
						presentationObservation.valid ?
							&presentationObservation :
							nullptr);
				}
			}
			if (postLoadReleaseToken == 0 &&
				nativeRestoreGuardActive &&
				upscaling.ShouldQuarantineVRPostLoadCompositorCycle(
					compositorCycleToken)) {
				rejectNativeRestoreCycle(
					vr::VRCompositorError_RequestFailed);
				return rejectQuarantinedSubmit(
					pTexture,
					pBounds);
			}
			if (nativeRestoreGuardActive && !nativeRestoreCandidate) {
				upscaling.RecordVRNativeRestorePresentationRejection(
					compositorCycleToken,
					nativeRestoreGuardEpoch,
					nativeRestoreContinuityCandidate ?
						"native continuity candidate is not yet strict stabilization evidence" :
						"native restore candidate is not a validated DirectX output");
				if (postLoadReleaseToken == 0 &&
					!nativeRestoreContinuityCandidate) {
					return submitNativeRestoreKeepalive();
				}
			}
			if (nativeRestoreGuardActive &&
				postLoadReleaseToken == 0) {
				if (!nativeRestoreContinuityCandidate) {
					upscaling.RecordVRNativeRestorePresentationRejection(
						compositorCycleToken,
						nativeRestoreGuardEpoch,
						"native restore candidate could not establish exact continuity");
					return submitNativeRestoreKeepalive();
				}
				return submitNewNativeRestoreCycle(
					nativeRestoreCandidate);
			}
			probePresentationObservation =
				presentationObservation.valid ? &presentationObservation : nullptr;
			const auto result = submit(
				"original",
				pTexture,
				pBounds,
				nSubmitFlags,
				postLoadReleaseToken,
				0,
				presentationObservation.valid ? &presentationObservation : nullptr);
			const bool currentSubmitSuccess =
				isCurrentSubmitSuccess(result);
			if (currentSubmitSuccess &&
				presentationObservation.path ==
					UpscalingContracts::VRRenderScalePresentationPath::
						NativeOriginal) {
				recordStrictNativeRestoreObservationIfCurrent(
					presentationObservation.transitionEpoch,
					presentationObservation.contractGeneration,
					lastSubmitPacket.GetColorTexture());
			} else if (
				currentSubmitSuccess &&
				presentationObservation.path ==
					UpscalingContracts::VRRenderScalePresentationPath::
						BoundsMismatchOriginalFallback) {
				upscaling.RecordVRRenderScalePresentationObservation(
					presentationObservation,
					false,
					renderScalePresentationPacketPtr);
			} else if (nativeRestoreGuardActive && !currentSubmitSuccess) {
				upscaling.RecordVRNativeRestorePresentationRejection(
					compositorCycleToken,
					nativeRestoreGuardEpoch,
					result == vr::VRCompositorError_None ?
						"render-target relatch invalidated guarded native presentation" :
						"OpenVR rejected guarded native presentation");
			}
			return result;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

void VR::InitInSceneResources()
{
	if (inSceneResources.initialized)
		return;

	InSceneResources temp = {};

	auto device = globals::d3d::device;
	auto context = globals::d3d::context;
	if (!device || !context) {
		return;
	}

	Util::CreateIsolatedDeviceContextState(device, context, temp.immediateContext,
		temp.overlayContextState, "VR::InSceneOverlayContext");
	if (!temp.immediateContext || !temp.overlayContextState) {
		logger::warn("VR: Exact D3D11 state isolation is unavailable; raster overlay rendering will remain disabled");
	}

	// Submit-time compute restores its bindings independently of raster state isolation.
	if (!temp.immediateContext) {
		const auto result = context->QueryInterface(__uuidof(ID3D11DeviceContext1), temp.immediateContext.put_void());
		if (FAILED(result)) {
			logger::error("VR: Failed to acquire the in-scene menu compute context (HRESULT: 0x{:08X})", static_cast<uint32_t>(result));
			return;
		}
	}

	// 2. Input Layout
	D3D11_INPUT_ELEMENT_DESC polygonLayout[2];
	polygonLayout[0].SemanticName = "POSITION";
	polygonLayout[0].SemanticIndex = 0;
	polygonLayout[0].Format = DXGI_FORMAT_R32G32B32_FLOAT;
	polygonLayout[0].InputSlot = 0;
	polygonLayout[0].AlignedByteOffset = 0;
	polygonLayout[0].InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
	polygonLayout[0].InstanceDataStepRate = 0;

	polygonLayout[1].SemanticName = "TEXCOORD";
	polygonLayout[1].SemanticIndex = 0;
	polygonLayout[1].Format = DXGI_FORMAT_R32G32_FLOAT;
	polygonLayout[1].InputSlot = 0;
	polygonLayout[1].AlignedByteOffset = D3D11_APPEND_ALIGNED_ELEMENT;
	polygonLayout[1].InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
	polygonLayout[1].InstanceDataStepRate = 0;

	const auto vertexResult = Util::UseCachedShaderBytecode(L"Data\\Shaders\\VR\\InSceneOverlay.vs.hlsl", "vs_5_0",
		D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, D3D_COMPILE_STANDARD_FILE_INCLUDE,
		[&](ID3DBlob* blob) {
			temp.vs = nullptr;
			temp.inputLayout = nullptr;
			const auto result = device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, temp.vs.put());
			if (FAILED(result))
				return result;
			Util::SetResourceName(temp.vs.get(), "VR::InSceneOverlayVS");
			const auto layoutResult = device->CreateInputLayout(polygonLayout, 2, blob->GetBufferPointer(), blob->GetBufferSize(), temp.inputLayout.put());
			if (SUCCEEDED(layoutResult))
				Util::SetResourceName(temp.inputLayout.get(), "VR::InSceneOverlayLayout");
			return layoutResult;
		});
	if (FAILED(vertexResult)) {
		logger::error("VR: Overlay vertex shader/input layout unavailable: 0x{:08X}", static_cast<uint32_t>(vertexResult));
		return;
	}
	const auto pixelResult = Util::UseCachedShaderBytecode(L"Data\\Shaders\\VR\\InSceneOverlay.ps.hlsl", "ps_5_0",
		D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, D3D_COMPILE_STANDARD_FILE_INCLUDE,
		[&](ID3DBlob* blob) {
			temp.ps = nullptr;
			const auto result = device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, temp.ps.put());
			if (SUCCEEDED(result))
				Util::SetResourceName(temp.ps.get(), "VR::InSceneOverlayPS");
			return result;
		});
	if (FAILED(pixelResult)) {
		logger::error("VR: Overlay pixel shader unavailable: 0x{:08X}", static_cast<uint32_t>(pixelResult));
		return;
	}

	// 3. Buffers
	// Quad Vertices (XY plane, z=0, size=1)
	struct VertexType
	{
		XMFLOAT3 position;
		XMFLOAT2 texture;
	};
	VertexType vertices[4] = {
		{ XMFLOAT3(-0.5f, -0.5f, 0.0f), XMFLOAT2(0.0f, 1.0f) },  // Bottom Left
		{ XMFLOAT3(-0.5f, 0.5f, 0.0f), XMFLOAT2(0.0f, 0.0f) },   // Top Left
		{ XMFLOAT3(0.5f, 0.5f, 0.0f), XMFLOAT2(1.0f, 0.0f) },    // Top Right
		{ XMFLOAT3(0.5f, -0.5f, 0.0f), XMFLOAT2(1.0f, 1.0f) }    // Bottom Right
	};

	D3D11_BUFFER_DESC vertexBufferDesc = {};
	vertexBufferDesc.Usage = D3D11_USAGE_DEFAULT;
	vertexBufferDesc.ByteWidth = sizeof(VertexType) * 4;
	vertexBufferDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	D3D11_SUBRESOURCE_DATA vertexData = {};
	vertexData.pSysMem = vertices;
	if (FAILED(device->CreateBuffer(&vertexBufferDesc, &vertexData, temp.vb.put()))) {
		logger::error("VR: Failed to create vertex buffer");
		return;
	}

	unsigned long indices[6] = { 0, 1, 2, 0, 2, 3 };
	D3D11_BUFFER_DESC indexBufferDesc = {};
	indexBufferDesc.Usage = D3D11_USAGE_DEFAULT;
	indexBufferDesc.ByteWidth = sizeof(unsigned long) * 6;
	indexBufferDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
	D3D11_SUBRESOURCE_DATA indexData = {};
	indexData.pSysMem = indices;
	if (FAILED(device->CreateBuffer(&indexBufferDesc, &indexData, temp.ib.put()))) {
		logger::error("VR: Failed to create index buffer");
		return;
	}

	D3D11_BUFFER_DESC matrixBufferDesc = {};
	matrixBufferDesc.Usage = D3D11_USAGE_DYNAMIC;
	matrixBufferDesc.ByteWidth = sizeof(InSceneCB);
	matrixBufferDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	matrixBufferDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(device->CreateBuffer(&matrixBufferDesc, nullptr, temp.cb.put()))) {
		logger::error("VR: Failed to create constant buffer");
		return;
	}

	// 4. States
	D3D11_BLEND_DESC blendDesc = {};
	blendDesc.RenderTarget[0].BlendEnable = TRUE;
	blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
	blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
	blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
	blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
	blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	blendDesc.RenderTarget[0].RenderTargetWriteMask = 0x0F;
	if (FAILED(device->CreateBlendState(&blendDesc, temp.blendState.put()))) {
		logger::error("VR: Failed to create blend state");
		return;
	}

	D3D11_DEPTH_STENCIL_DESC depthDesc = {};
	depthDesc.DepthEnable = FALSE;  // Always on top
	depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
	depthDesc.DepthFunc = D3D11_COMPARISON_ALWAYS;
	if (FAILED(device->CreateDepthStencilState(&depthDesc, temp.depthState.put()))) {
		logger::error("VR: Failed to create depth stencil state");
		return;
	}

	D3D11_RASTERIZER_DESC rasterDesc = {};
	rasterDesc.FillMode = D3D11_FILL_SOLID;
	rasterDesc.CullMode = D3D11_CULL_NONE;
	rasterDesc.FrontCounterClockwise = FALSE;
	rasterDesc.DepthClipEnable = TRUE;
	if (FAILED(device->CreateRasterizerState(&rasterDesc, temp.rasterizerState.put()))) {
		logger::error("VR: Failed to create rasterizer state");
		return;
	}

	D3D11_SAMPLER_DESC samplerDesc = {};
	samplerDesc.Filter = D3D11_FILTER_ANISOTROPIC;
	samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
	samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
	samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	samplerDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
	samplerDesc.MaxAnisotropy = 8;
	samplerDesc.MinLOD = 0;
	samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
	if (FAILED(device->CreateSamplerState(&samplerDesc, temp.sampler.put()))) {
		logger::error("VR: Failed to create sampler state");
		return;
	}
	Util::SetResourceName(temp.sampler.get(), "VR::InSceneOverlaySampler");

	winrt::com_ptr<ID3DBlob> computeErrors;
	auto computeResult = temp.submitCompositeCS.Create(device, MenuOverlayGeometry::ShaderSource, "main", "VR::SubmitMenuCompositeCS", computeErrors);
	if (FAILED(computeResult)) {
		logger::error("VR: Submit menu compute shader creation failed (HRESULT: 0x{:08X}): {}", static_cast<uint32_t>(computeResult),
			computeErrors ? static_cast<const char*>(computeErrors->GetBufferPointer()) : "No compiler diagnostic");
		return;
	}

	D3D11_BUFFER_DESC submitCompositeCBDesc = {};
	submitCompositeCBDesc.Usage = D3D11_USAGE_DYNAMIC;
	submitCompositeCBDesc.ByteWidth = sizeof(MenuOverlayGeometry::Constants);
	submitCompositeCBDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	submitCompositeCBDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(device->CreateBuffer(&submitCompositeCBDesc, nullptr, temp.submitCompositeCB.put()))) {
		logger::error("VR: Failed to create submit menu composite constant buffer");
		return;
	}
	Util::SetResourceName(temp.submitCompositeCB.get(), "VR::SubmitMenuCompositeCB");

	computeResult = temp.submitIndicatorCS.Create(device, kCaptureIndicatorCompositeCS, "main", "VR::CaptureIndicatorCompositeCS", computeErrors);
	if (FAILED(computeResult)) {
		logger::error("VR: Capture indicator compute shader creation failed (HRESULT: 0x{:08X}): {}", static_cast<uint32_t>(computeResult),
			computeErrors ? static_cast<const char*>(computeErrors->GetBufferPointer()) : "No compiler diagnostic");
		return;
	}

	D3D11_BUFFER_DESC submitIndicatorCBDesc{};
	submitIndicatorCBDesc.Usage = D3D11_USAGE_DYNAMIC;
	submitIndicatorCBDesc.ByteWidth = sizeof(SubmitIndicatorCB);
	submitIndicatorCBDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	submitIndicatorCBDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(device->CreateBuffer(&submitIndicatorCBDesc, nullptr, temp.submitIndicatorCB.put()))) {
		logger::error("VR: Failed to create capture indicator composite constant buffer");
		return;
	}
	Util::SetResourceName(temp.submitIndicatorCB.get(), "VR::CaptureIndicatorCompositeCB");

	inSceneResources = std::move(temp);
	inSceneResources.initialized = true;
	logger::debug("VR: In-Scene Overlay resources initialized.");
}

void VR::PublishPresentedMenuSurface(OverlayType a_type, const Matrix& a_worldMatrix)
{
	PresentedMenuSurface surface;
	surface.topLeft = Vector3::Transform(Vector3(-0.5f, 0.5f, 0.0f), a_worldMatrix);
	surface.topRight = Vector3::Transform(Vector3(0.5f, 0.5f, 0.0f), a_worldMatrix);
	surface.bottomLeft = Vector3::Transform(Vector3(-0.5f, -0.5f, 0.0f), a_worldMatrix);
	surface.valid = true;

	std::lock_guard lock(g_presentedMenuSurfaceMutex);
	presentedMenuSurfaces[static_cast<std::size_t>(a_type)] = surface;
}

bool VR::TryGetPresentedMenuSurface(OverlayType a_type, PresentedMenuSurface& a_outSurface) const
{
	if (a_type == OverlayType::HMD && !IsHMDMenuPlacementReady())
		return false;

	const bool useInSceneOverlay = ShouldUseInSceneOverlay();
	// Other runtimes reconstruct native placement without querying unsupported overlay APIs.
	// A cached in-scene surface cannot describe their current native overlay.
	if (!useInSceneOverlay && openVRInfo.runtimeType != VRDetection::RuntimeType::SteamVR)
		return false;

	if (!useInSceneOverlay) {
		auto* openvr = RE::BSOpenVR::GetSingleton();
		auto* overlay = openvr ? RE::BSOpenVR::GetIVROverlayFromContext(&openvr->vrContext) : nullptr;
		auto* compositor = RE::BSOpenVR::GetIVRCompositor();
		const auto handle = a_type == OverlayType::HMD ? menuOverlayHandle : menuControllerOverlayHandle;
		if (!overlay || !compositor || handle == vr::k_ulOverlayHandleInvalid || !overlay->IsOverlayVisible(handle))
			return false;
		auto* texture = a_type == OverlayType::HMD ? menuTexture.get() : menuControllerTexture.get();
		if (!texture)
			return false;
		D3D11_TEXTURE2D_DESC textureDesc{};
		texture->GetDesc(&textureDesc);
		vr::HmdVector2_t mouseScale{};
		if (overlay->GetOverlayMouseScale(handle, &mouseScale) != vr::VROverlayError_None ||
			mouseScale.v[0] != float(textureDesc.Width) || mouseScale.v[1] != float(textureDesc.Height))
			return false;
		std::array<WandSurfaceGeometry::Coordinate, 3> coordinates;
		if (!WandSurfaceGeometry::TryGetOverlayCornerCoordinates({ mouseScale.v[0], mouseScale.v[1] }, coordinates))
			return false;
		PresentedMenuSurface surface;
		const std::array points{ &surface.topLeft, &surface.topRight, &surface.bottomLeft };
		for (std::size_t corner = 0; corner < coordinates.size(); ++corner) {
			vr::HmdMatrix34_t transform{};
			const vr::HmdVector2_t nativeCoordinates{ { coordinates[corner].u, coordinates[corner].v } };
			if (overlay->GetTransformForOverlayCoordinates(handle, compositor->GetTrackingSpace(),
					nativeCoordinates, &transform) != vr::VROverlayError_None)
				return false;
			*points[corner] = Util::HmdMatrix34ToMatrix(transform).Translation();
			if (!std::isfinite(points[corner]->x) || !std::isfinite(points[corner]->y) || !std::isfinite(points[corner]->z))
				return false;
		}
		surface.valid = true;
		a_outSurface = surface;
		return true;
	}
	std::lock_guard lock(g_presentedMenuSurfaceMutex);
	a_outSurface = presentedMenuSurfaces[static_cast<std::size_t>(a_type)];
	return a_outSurface.valid;
}

void VR::InvalidatePresentedMenuSurfaces()
{
	std::lock_guard lock(g_presentedMenuSurfaceMutex);
	presentedMenuSurfaces = {};
	menuPresentation.Invalidate();
}

void VR::RecordInSceneMenuPresentation(vr::EVREye eye)
{
	const auto index = static_cast<unsigned>(eye);
	if (index < 2 && globals::state && inSceneResources.preparedMenuValid[index])
		menuPresentation.Record(static_cast<unsigned>(inSceneResources.preparedMenuType[index]), index, globals::state->frameCount, true);
}

bool VR::HasRecentMenuPresentation(OverlayType type) const
{
	return globals::state && menuPresentation.IsRecent(static_cast<unsigned>(type), globals::state->frameCount, ShouldUseInSceneOverlay());
}

void VR::RenderLoadingStatusKeepalive(vr::EVREye eye, ID3D11Texture2D* targetTexture,
	ID3D11UnorderedAccessView* clearedUAV, const vr::VRTextureBounds_t& bounds, uint64_t coverEpoch)
{
	if ((eye != vr::Eye_Left && eye != vr::Eye_Right) ||
		!targetTexture || !inSceneResources.initialized || coverEpoch == 0)
		return;

	const auto status = globals::features::upscaling.GetVRLoadingStatus();
	if (!status.IsVisible() || status.coverEpoch != coverEpoch ||
		loadingStatusTextureEpoch.load(std::memory_order_acquire) != status.coverEpoch ||
		!ShouldUseInSceneOverlay())
		return;

	D3D11_TEXTURE2D_DESC desc{};
	targetTexture->GetDesc(&desc);
	VRSubmitViewport::Viewport viewport;
	if (desc.ArraySize != 1 || (!clearedUAV && (desc.BindFlags & D3D11_BIND_RENDER_TARGET) == 0) ||
		!VRSubmitViewport::Resolve(desc.Width, desc.Height,
			bounds.uMin, bounds.vMin, bounds.uMax, bounds.vMax, viewport))
		return;

	winrt::com_ptr<ID3D11Device> targetDevice;
	targetTexture->GetDevice(targetDevice.put());
	if (!Util::SameIdentity(targetDevice.get(), globals::d3d::device))
		return;

	CS_GPU_PASS("VR::LoadingStatus");
	const auto renderStatus = [&](vr::EVREye targetEye, const vr::VRTextureBounds_t& targetBounds) {
		bool composited = false;
		if (clearedUAV) {
			Util::ScopedDeviceContextState isolatedGraphicsState(
				inSceneResources.immediateContext.get(), inSceneResources.overlayContextState.get());
			if (isolatedGraphicsState)
				CompositeInSceneOverlaySubmitTexture(targetEye, targetTexture, clearedUAV, desc, &targetBounds, &composited);
		}
		if (!composited && (desc.BindFlags & D3D11_BIND_RENDER_TARGET) != 0)
			RenderInSceneOverlay(targetEye, targetTexture, &targetBounds);
	};
	renderStatus(eye, bounds);
	if (viewport.width * 2.0f == desc.Width && viewport.height == desc.Height &&
		(viewport.x == 0.0f || viewport.x == viewport.width) && viewport.y == 0.0f) {
		// A later eye clear can touch the whole shared texture. Repaint both halves
		// after each clear so either compositor eye retains the same status layer.
		const auto peer = eye == vr::Eye_Left ? vr::Eye_Right : vr::Eye_Left;
		auto peerBounds = bounds;
		const float offset = viewport.x == 0.0f ? 0.5f : -0.5f;
		peerBounds.uMin += offset;
		peerBounds.uMax += offset;
		renderStatus(peer, peerBounds);
	}
}

void VR::RenderInSceneOverlay(vr::EVREye eye, ID3D11Texture2D* targetTexture, const vr::VRTextureBounds_t* bounds, ID3D11RenderTargetView* targetRTV, bool* overlayComposited)
{
	if (overlayComposited) {
		*overlayComposited = false;
	}
	auto context = globals::d3d::context;
	if (!context || !targetTexture) {
		return;
	}

	if (!inSceneResources.initialized)
		InitInSceneResources();
	if (!inSceneResources.initialized) {
		return;
	}
	if (!inSceneResources.immediateContext || !inSceneResources.overlayContextState) {
		return;
	}
	context = inSceneResources.immediateContext.get();

	// Only render if overlay should be visible
	if (!ShouldRenderInSceneMenu(*this)) {
		return;
	}

	// We can't render if we don't have HMD pose
	RE::BSOpenVR* openvr = RE::BSOpenVR::GetSingleton();
	if (!openvr || !openvr->vrSystem) {
		return;
	}

	// Get HMD Pose and Eye matrices
	VRMenuTracking::Frame trackingFrame;
	if (!VRMenuTracking::poses.Read(trackingFrame))
		return;

	const vr::TrackedDevicePose_t& hmdPose = trackingFrame.poses[vr::k_unTrackedDeviceIndex_Hmd];
	if (!hmdPose.bPoseIsValid) {
		return;
	}

	Matrix hmdWorld = Matrix::Identity;
	Matrix eyeToHead = Matrix::Identity;
	Matrix proj = Matrix::Identity;
	Matrix vpHeadSpace = Matrix::Identity;   // For HMD-relative rendering (head space)
	Matrix vpWorldSpace = Matrix::Identity;  // For world/controller rendering (world space)

	// Always get Eye and Projection matrices
	eyeToHead = Util::HmdMatrix34ToMatrix(openvr->vrSystem->GetEyeToHeadTransform(eye));

	// OpenVR's third and fourth outputs are the negative and positive Y tangents.
	// Initialize them because a runtime can return before publishing valid views.
	float left = 0, right = 0, bottom = 0, top = 0;
	openvr->vrSystem->GetProjectionRaw(eye, &left, &right, &bottom, &top);
	if (!TryCreateMenuProjection(left, right, bottom, top, proj))
		return;

	// Log projection values once per eye
	static bool projLogged[2] = { false, false };
	if (!projLogged[(int)eye]) {
		logger::debug("VR Projection Eye {}: L={:.4f} R={:.4f} B={:.4f} T={:.4f}, EyeX={:.4f}",
			(int)eye, left, right, bottom, top, eyeToHead._41);
		projLogged[(int)eye] = true;
	}

	// Head-space VP (for HMD-relative mode)
	vpHeadSpace = eyeToHead.Invert() * proj;

	// World-space VP (for controller attach and fixed world position modes)
	if (hmdPose.bPoseIsValid) {
		hmdWorld = Util::HmdMatrix34ToMatrix(hmdPose.mDeviceToAbsoluteTracking);
		UpdateFixedWorldPositioning(hmdWorld);
		// SimpleMath uses row-vector transforms, so compose local-to-world as
		// eye -> head -> tracking world. Reversing this leaves the eye offset in
		// tracking axes and breaks stereo when the HMD is rotated.
		Matrix eyeToWorld = eyeToHead * hmdWorld;
		vpWorldSpace = eyeToWorld.Invert() * proj;
	}

	// Get or create cached RTV for the target texture
	D3D11_TEXTURE2D_DESC texDesc;
	targetTexture->GetDesc(&texDesc);

	int eyeIdx = (int)eye;
	if (eyeIdx < 0 || eyeIdx >= 2) {
		return;
	}

	ID3D11RenderTargetView* rtvPtr = targetRTV;
	if (!rtvPtr) {
		auto& cachedRTV = inSceneResources.cachedEyeRTVs[eyeIdx];
		if (cachedRTV.texture != targetTexture) {
			cachedRTV.rtv = nullptr;
			cachedRTV.texture = nullptr;

			winrt::com_ptr<ID3D11Device> targetDevice;
			targetTexture->GetDevice(targetDevice.put());
			auto* rtvDevice = targetDevice.get() ? targetDevice.get() : globals::d3d::device;
			if (!rtvDevice) {
				return;
			}

			const DXGI_FORMAT rtvFormat = GetRenderTargetViewFormat(texDesc.Format);
			if (!SupportsRenderTargetView(rtvDevice, rtvFormat)) {
				logger::error("VR: Eye texture format cannot be used as an RTV ({}x{}, Format: {}, RTVFormat: {}, ArraySize: {}, Samples: {}, BindFlags: 0x{:X})",
					texDesc.Width,
					texDesc.Height,
					(uint32_t)texDesc.Format,
					(uint32_t)rtvFormat,
					texDesc.ArraySize,
					texDesc.SampleDesc.Count,
					texDesc.BindFlags);
				return;
			}

			D3D11_RENDER_TARGET_VIEW_DESC rtvDesc = {};
			rtvDesc.Format = rtvFormat;

			if (texDesc.ArraySize > 1) {
				if (texDesc.SampleDesc.Count > 1) {
					rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMSARRAY;
					rtvDesc.Texture2DMSArray.FirstArraySlice = (UINT)eye;
					rtvDesc.Texture2DMSArray.ArraySize = 1;
				} else {
					rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
					rtvDesc.Texture2DArray.FirstArraySlice = (UINT)eye;
					rtvDesc.Texture2DArray.ArraySize = 1;
					rtvDesc.Texture2DArray.MipSlice = 0;
				}
			} else if (texDesc.SampleDesc.Count > 1) {
				rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
			} else {
				rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
				rtvDesc.Texture2D.MipSlice = 0;
			}

			HRESULT hr = rtvDevice->CreateRenderTargetView(targetTexture, &rtvDesc, cachedRTV.rtv.put());
			if (FAILED(hr)) {
				logger::error("VR: Failed to create RTV for eye texture ({}x{}, Format: {}, RTVFormat: {}, ArraySize: {}, Samples: {}, BindFlags: 0x{:X}). HRESULT: 0x{:08X}",
					texDesc.Width,
					texDesc.Height,
					(uint32_t)texDesc.Format,
					(uint32_t)rtvFormat,
					texDesc.ArraySize,
					texDesc.SampleDesc.Count,
					texDesc.BindFlags,
					(uint32_t)hr);
				return;
			}
			Util::SetResourceName(cachedRTV.rtv.get(), "VR::InSceneOverlayEye%d RTV", eyeIdx);
			cachedRTV.texture = targetTexture;
		}
		rtvPtr = cachedRTV.rtv.get();
	}
	if (!rtvPtr) {
		return;
	}

	Util::ScopedDeviceContextState isolatedGraphicsState(
		inSceneResources.immediateContext.get(),
		inSceneResources.overlayContextState.get());
	if (!isolatedGraphicsState) {
		return;
	}

	// Setup Render
	context->OMSetRenderTargets(1, &rtvPtr, nullptr);  // No DSV

	VRSubmitViewport::Viewport submitViewport;
	const vr::VRTextureBounds_t fullBounds{ 0, 0, 1, 1 };
	const auto& region = bounds ? *bounds : fullBounds;
	if (!VRSubmitViewport::Resolve(texDesc.Width, texDesc.Height,
			region.uMin, region.vMin, region.uMax, region.vMax, submitViewport))
		return;
	if (submitViewport.flipX || submitViewport.flipY) {
		const auto orientation = Matrix::CreateScale(submitViewport.flipX ? -1.0f : 1.0f, submitViewport.flipY ? -1.0f : 1.0f, 1.0f);
		vpHeadSpace *= orientation;
		vpWorldSpace *= orientation;
	}
	const D3D11_VIEWPORT vpDesc{ submitViewport.x, submitViewport.y, submitViewport.width, submitViewport.height, 0.0f, 1.0f };
	context->RSSetViewports(1, &vpDesc);

	// Log texture and viewport details once per eye per session
	static bool textureInfoLogged[2] = { false, false };
	if (!textureInfoLogged[eyeIdx]) {
		logger::debug("VR Submit Texture Info (Eye {}):", eyeIdx);
		logger::debug("  Texture Size: {}x{}, Format: {}, ArraySize: {}, SampleCount: {}",
			texDesc.Width, texDesc.Height, (uint32_t)texDesc.Format, texDesc.ArraySize, texDesc.SampleDesc.Count);
		if (bounds) {
			logger::debug("  Bounds: uMin={:.3f}, vMin={:.3f}, uMax={:.3f}, vMax={:.3f}",
				bounds->uMin, bounds->vMin, bounds->uMax, bounds->vMax);
			logger::debug("  Viewport: X={:.0f}, Y={:.0f}, W={:.0f}, H={:.0f}",
				vpDesc.TopLeftX, vpDesc.TopLeftY, vpDesc.Width, vpDesc.Height);
		} else {
			logger::debug("  No bounds provided (full texture per eye, or texture array)");
			logger::debug("  Viewport: X={:.0f}, Y={:.0f}, W={:.0f}, H={:.0f}",
				vpDesc.TopLeftX, vpDesc.TopLeftY, vpDesc.Width, vpDesc.Height);
		}
		logger::debug("  RTV Dimension: {}",
			(texDesc.ArraySize > 1 && texDesc.SampleDesc.Count > 1) ? "Texture2DMSArray" :
			(texDesc.ArraySize > 1)                                 ? "Texture2DArray (per-eye slice)" :
			(texDesc.SampleDesc.Count > 1)                          ? "Texture2DMS" :
																	  "Texture2D (single)");
		textureInfoLogged[eyeIdx] = true;
	}

	bool overlayDrawn = false;
	const auto attachMode = GetEffectiveMenuAttachMode();
	const auto attachController = GetEffectiveMenuAttachController();
	const float menuScale = GetEffectiveMenuScale();
	const Vector3 hmdOffset = GetEffectiveHMDMenuOffset();
	const Vector3 controllerOffset = GetEffectiveControllerMenuOffset();

	// Helper to draw the overlay quad with a given WVP matrix
	auto drawOverlayQuad = [&](ID3D11DeviceContext* ctx,
							   const InSceneCB& cbData,
							   ID3D11Texture2D* texture,
							   winrt::com_ptr<ID3D11ShaderResourceView>& srv,
							   ID3D11Texture2D*& cachedTexture,
							   const char* label) -> bool {
		D3D11_MAPPED_SUBRESOURCE mappedResource;
		if (SUCCEEDED(ctx->Map(inSceneResources.cb.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mappedResource))) {
			memcpy(mappedResource.pData, &cbData, sizeof(InSceneCB));
			ctx->Unmap(inSceneResources.cb.get(), 0);
		}

		ctx->VSSetShader(inSceneResources.vs.get(), nullptr, 0);
		ctx->PSSetShader(inSceneResources.ps.get(), nullptr, 0);
		ID3D11Buffer* cb = inSceneResources.cb.get();
		ctx->VSSetConstantBuffers(0, 1, &cb);

		struct VT
		{
			XMFLOAT3 p;
			XMFLOAT2 t;
		};
		UINT stride = sizeof(VT);
		UINT offset = 0;
		ID3D11Buffer* vb = inSceneResources.vb.get();
		ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
		ctx->IASetIndexBuffer(inSceneResources.ib.get(), DXGI_FORMAT_R32_UINT, 0);
		ctx->IASetInputLayout(inSceneResources.inputLayout.get());
		ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

		ctx->OMSetBlendState(inSceneResources.blendState.get(), nullptr, 0xFFFFFFFF);
		ctx->OMSetDepthStencilState(inSceneResources.depthState.get(), 0);
		ctx->RSSetState(inSceneResources.rasterizerState.get());

		if (!EnsureMenuTextureSRV(texture, srv, cachedTexture, label)) {
			return false;
		}
		ID3D11ShaderResourceView* srvPtr = srv.get();
		ctx->PSSetShaderResources(0, 1, &srvPtr);

		ID3D11SamplerState* sampler = inSceneResources.sampler.get();
		ctx->PSSetSamplers(0, 1, &sampler);

		ctx->DrawIndexed(6, 0, 0);
		return true;
	};

	// --- Render HMD Overlay ---
	if ((attachMode == AttachMode::HMDOnly || attachMode == AttachMode::Both) && menuTexture && IsHMDMenuPlacementReady()) {
		InSceneCB cbData;

		Matrix modelMatrix;
		Matrix worldModelMatrix;
		Matrix vp;
		if (UseFixedWorldMenuPositioning()) {  // Fixed World Position
			modelMatrix = VR::Config::CreateHMDOverlayScaleMatrix(GetEffectiveHMDMenuScale()) * fixedWorldOverlayPosition.m;
			worldModelMatrix = modelMatrix;
			vp = vpWorldSpace;
		} else {  // HMD Relative
			Matrix offset = Matrix::CreateTranslation(hmdOffset);
			modelMatrix = VR::Config::CreateHMDOverlayScaleMatrix(GetEffectiveHMDMenuScale()) * offset;
			worldModelMatrix = modelMatrix * hmdWorld;
			vp = vpHeadSpace;
		}
		cbData.wvp = (modelMatrix * vp).Transpose();

		const bool hmdOverlayDrawn = drawOverlayQuad(
			context,
			cbData,
			menuTexture.get(),
			inSceneResources.menuSRV,
			inSceneResources.cachedMenuTexture,
			"HMD");
		if (hmdOverlayDrawn) {
			PublishPresentedMenuSurface(OverlayType::HMD, worldModelMatrix);
			WandBeamGeometry::ScreenBeam beam;
			const WandBeamGeometry::Viewport viewport{ vpDesc.TopLeftX, vpDesc.TopLeftY, vpDesc.Width, vpDesc.Height };
			for (const auto controller : { ControllerDevice::Primary, ControllerDevice::Secondary }) {
				if (TryProjectWandBeam(*this, controller, OverlayType::HMD, worldModelMatrix, vpWorldSpace,
						viewport, texDesc.Width, texDesc.Height, beam)) {
					const auto colour = GetWandPointerColor(controller);
					WandBeamRenderer::Draw(globals::d3d::device, inSceneResources.immediateContext.get(), beam, viewport,
						{ colour.x, colour.y, colour.z, colour.w });
				}
			}
		}
		overlayDrawn = hmdOverlayDrawn || overlayDrawn;
	}

	// --- Render Controller Overlay ---
	if ((attachMode == AttachMode::ControllerOnly || attachMode == AttachMode::Both) && (menuControllerTexture || menuTexture)) {
		vr::TrackedDeviceIndex_t attachIndex = Util::GetControllerIndexForDevice(attachController, lastKnownLeftHandedMode);
		if (attachIndex != vr::k_unTrackedDeviceIndexInvalid && attachIndex < vr::k_unMaxTrackedDeviceCount) {
			const vr::TrackedDevicePose_t& controllerPose = trackingFrame.poses[attachIndex];
			if (controllerPose.bPoseIsValid) {
				Matrix controllerWorld = Util::HmdMatrix34ToMatrix(controllerPose.mDeviceToAbsoluteTracking);
				Matrix offset = Matrix::CreateTranslation(controllerOffset);
				Matrix modelMatrix = VR::Config::CreateOverlayScaleMatrix(menuScale) * offset * controllerWorld;

				// Backface culling: hide overlay when viewed from behind
				// Use the unscaled controller+offset transform for correct normal direction
				Matrix overlayTransform = offset * controllerWorld;
				Vector3 overlayNormal(overlayTransform._31, overlayTransform._32, overlayTransform._33);
				overlayNormal.Normalize();
				Matrix eyeWorld = eyeToHead * hmdWorld;
				Vector3 eyePos = eyeWorld.Translation();
				Vector3 overlayPos = overlayTransform.Translation();
				Vector3 toEye = eyePos - overlayPos;
				toEye.Normalize();
				// Quad front face is +Z in local space (D3D default CW winding).
				// Render when eye is on the +Z side of the overlay (dot > 0).
				float dot = overlayNormal.Dot(toEye);
				if (dot > 0.0f) {
					InSceneCB cbData;
					cbData.wvp = (modelMatrix * vpWorldSpace).Transpose();
					bool controllerOverlayDrawn = false;
					if (menuControllerTexture) {
						controllerOverlayDrawn = drawOverlayQuad(
							context,
							cbData,
							menuControllerTexture.get(),
							inSceneResources.menuControllerSRV,
							inSceneResources.cachedMenuControllerTexture,
							"controller");
					} else {
						controllerOverlayDrawn = drawOverlayQuad(
							context,
							cbData,
							menuTexture.get(),
							inSceneResources.menuSRV,
							inSceneResources.cachedMenuTexture,
							"HMD");
					}
					if (controllerOverlayDrawn) {
						PublishPresentedMenuSurface(OverlayType::Controller, modelMatrix);
						WandBeamGeometry::ScreenBeam beam;
						const WandBeamGeometry::Viewport viewport{ vpDesc.TopLeftX, vpDesc.TopLeftY, vpDesc.Width, vpDesc.Height };
						for (const auto controller : { ControllerDevice::Primary, ControllerDevice::Secondary }) {
							if (TryProjectWandBeam(*this, controller, OverlayType::Controller, modelMatrix, vpWorldSpace,
									viewport, texDesc.Width, texDesc.Height, beam)) {
								const auto colour = GetWandPointerColor(controller);
								WandBeamRenderer::Draw(globals::d3d::device, inSceneResources.immediateContext.get(), beam, viewport,
									{ colour.x, colour.y, colour.z, colour.w });
							}
						}
					}
					overlayDrawn = controllerOverlayDrawn || overlayDrawn;
				}
			}
		}
	}

	isolatedGraphicsState.Restore();
	if (overlayComposited) {
		*overlayComposited = overlayDrawn;
	}
}

void VR::CompositeInSceneOverlaySubmitTexture(vr::EVREye eye, ID3D11Texture2D* targetTexture, ID3D11UnorderedAccessView* targetUAV, const D3D11_TEXTURE2D_DESC& targetDesc, const vr::VRTextureBounds_t* bounds, bool* overlayComposited)
{
	if (overlayComposited) {
		*overlayComposited = false;
	}
	auto* context = globals::d3d::context;
	auto* device = globals::d3d::device;
	if (!context || !device || !targetTexture || !targetUAV || !menuTexture || !inSceneResources.initialized || !inSceneResources.immediateContext || !inSceneResources.submitCompositeCB || !inSceneResources.sampler) {
		return;
	}

	auto* compositeShader = inSceneResources.submitCompositeCS.Get(targetUAV);
	if (!compositeShader)
		return;

	VRSubmitViewport::Viewport submitViewport;
	const vr::VRTextureBounds_t fullBounds{ 0, 0, 1, 1 };
	const auto& region = bounds ? *bounds : fullBounds;
	if (!VRSubmitViewport::Resolve(targetDesc.Width, targetDesc.Height, region.uMin, region.vMin, region.uMax, region.vMax, submitViewport))
		return;
	const auto [viewX, viewY, viewW, viewH, flipX, flipY] = submitViewport;

	RE::BSOpenVR* openvr = RE::BSOpenVR::GetSingleton();
	if (!openvr || !openvr->vrSystem) {
		return;
	}

	VRMenuTracking::Frame trackingFrame;
	if (!VRMenuTracking::poses.Read(trackingFrame))
		return;

	const vr::TrackedDevicePose_t& hmdPose = trackingFrame.poses[vr::k_unTrackedDeviceIndex_Hmd];
	if (!hmdPose.bPoseIsValid) {
		return;
	}

	Matrix hmdWorld = Util::HmdMatrix34ToMatrix(hmdPose.mDeviceToAbsoluteTracking);
	UpdateFixedWorldPositioning(hmdWorld);
	Matrix eyeToHead = Util::HmdMatrix34ToMatrix(openvr->vrSystem->GetEyeToHeadTransform(eye));

	float left = 0, right = 0, bottom = 0, top = 0;
	openvr->vrSystem->GetProjectionRaw(eye, &left, &right, &bottom, &top);
	Matrix proj;
	if (!TryCreateMenuProjection(left, right, bottom, top, proj))
		return;
	Matrix vpHeadSpace = eyeToHead.Invert() * proj;
	Matrix eyeToWorld = eyeToHead * hmdWorld;
	Matrix vpWorldSpace = eyeToWorld.Invert() * proj;

	Matrix modelMatrix = Matrix::Identity;
	Matrix worldModelMatrix = Matrix::Identity;
	Matrix viewProjection = vpHeadSpace;
	OverlayType presentedType = OverlayType::HMD;
	const auto attachMode = GetEffectiveMenuAttachMode();
	const auto attachController = GetEffectiveMenuAttachController();
	const float menuScale = GetEffectiveMenuScale();
	const Vector3 hmdOffset = GetEffectiveHMDMenuOffset();
	const Vector3 controllerOffset = GetEffectiveControllerMenuOffset();
	const bool beamOnly = !ShouldRenderInSceneMenu(*this);
	if (beamOnly) {
		if (!ShouldRenderStandaloneWandBeam(*this))
			return;
		WandBeamGeometry::ScreenBeam beam;
		const WandBeamGeometry::Viewport viewport{ viewX, viewY, viewW, viewH };
		for (const auto controller : { ControllerDevice::Primary, ControllerDevice::Secondary }) {
			if (TryProjectWandBeam(*this, controller, GetWandBeamOverlayType(*this, controller),
					Matrix::Identity, vpWorldSpace, viewport, targetDesc.Width, targetDesc.Height, beam, flipX, flipY)) {
				const auto colour = GetWandPointerColor(controller);
				const bool drawn = WandBeamRenderer::Composite(device, inSceneResources.immediateContext.get(),
					targetUAV, beam, viewport, { colour.x, colour.y, colour.z, colour.w });
				if (overlayComposited)
					*overlayComposited = *overlayComposited || drawn;
			}
		}
		return;
	}

	const bool showOnHMD = (attachMode == AttachMode::HMDOnly || attachMode == AttachMode::Both) && IsHMDMenuPlacementReady();
	const bool showOnController = attachMode == AttachMode::ControllerOnly || (attachMode == AttachMode::Both && !showOnHMD);
	if (showOnHMD) {
		if (UseFixedWorldMenuPositioning()) {
			modelMatrix = VR::Config::CreateHMDOverlayScaleMatrix(GetEffectiveHMDMenuScale()) * fixedWorldOverlayPosition.m;
			worldModelMatrix = modelMatrix;
			viewProjection = vpWorldSpace;
		} else {
			Matrix offset = Matrix::CreateTranslation(hmdOffset);
			modelMatrix = VR::Config::CreateHMDOverlayScaleMatrix(GetEffectiveHMDMenuScale()) * offset;
			worldModelMatrix = modelMatrix * hmdWorld;
			viewProjection = vpHeadSpace;
		}
	} else if (showOnController) {
		presentedType = OverlayType::Controller;
		vr::TrackedDeviceIndex_t attachIndex = Util::GetControllerIndexForDevice(attachController, lastKnownLeftHandedMode);
		if (attachIndex == vr::k_unTrackedDeviceIndexInvalid || attachIndex >= vr::k_unMaxTrackedDeviceCount) {
			return;
		}
		const vr::TrackedDevicePose_t& controllerPose = trackingFrame.poses[attachIndex];
		if (!controllerPose.bPoseIsValid) {
			return;
		}

		Matrix controllerWorld = Util::HmdMatrix34ToMatrix(controllerPose.mDeviceToAbsoluteTracking);
		Matrix offset = Matrix::CreateTranslation(controllerOffset);
		modelMatrix = VR::Config::CreateOverlayScaleMatrix(menuScale) * offset * controllerWorld;
		worldModelMatrix = modelMatrix;
		viewProjection = vpWorldSpace;
	} else {
		return;
	}

	ID3D11ShaderResourceView* overlaySRV = nullptr;
	if (showOnHMD) {
		if (!EnsureMenuTextureSRV(menuTexture.get(), inSceneResources.menuSRV, inSceneResources.cachedMenuTexture, "HMD")) {
			return;
		}
		overlaySRV = inSceneResources.menuSRV.get();
	} else if (showOnController) {
		if (menuControllerTexture) {
			if (!EnsureMenuTextureSRV(
					menuControllerTexture.get(),
					inSceneResources.menuControllerSRV,
					inSceneResources.cachedMenuControllerTexture,
					"controller")) {
				return;
			}
			overlaySRV = inSceneResources.menuControllerSRV.get();
		} else {
			if (!EnsureMenuTextureSRV(menuTexture.get(), inSceneResources.menuSRV, inSceneResources.cachedMenuTexture, "HMD")) {
				return;
			}
			overlaySRV = inSceneResources.menuSRV.get();
		}
	}

	const Matrix worldViewProjection = modelMatrix * viewProjection;
	const XMFLOAT3 vertices[4] = {
		XMFLOAT3(-0.5f, -0.5f, 0.0f),
		XMFLOAT3(-0.5f, 0.5f, 0.0f),
		XMFLOAT3(0.5f, 0.5f, 0.0f),
		XMFLOAT3(0.5f, -0.5f, 0.0f)
	};

	std::array<MenuOverlayGeometry::Vertex, 4> quad{};
	constexpr std::array<std::array<double, 2>, 4> uvs{ { { 0, 1 }, { 0, 0 }, { 1, 0 }, { 1, 1 } } };
	for (size_t i = 0; i < quad.size(); ++i) {
		const XMVECTOR local = XMVectorSet(vertices[i].x, vertices[i].y, vertices[i].z, 1.0f);
		const XMVECTOR clip = XMVector4Transform(local, worldViewProjection);
		quad[i] = { XMVectorGetX(clip) * (flipX ? -1.0f : 1.0f), XMVectorGetY(clip) * (flipY ? -1.0f : 1.0f), XMVectorGetZ(clip), XMVectorGetW(clip), uvs[i][0], uvs[i][1] };
	}
	MenuOverlayGeometry::Constants cbData{};
	float pixelsPerUVArea = 0.0f;
	if (!MenuOverlayGeometry::Project(quad, { viewX, viewY, viewW, viewH }, targetDesc.Width, targetDesc.Height,
			cbData, pixelsPerUVArea)) {
		return;
	}

	// Compute sampling has no implicit derivatives. Use the retained UV area
	// so clipping at the edge of an eye does not artificially blur the menu.
	ID3D11Texture2D* sampledTexture = showOnController && menuControllerTexture ? menuControllerTexture.get() : menuTexture.get();
	D3D11_TEXTURE2D_DESC sampledDesc{};
	sampledTexture->GetDesc(&sampledDesc);
	const float sourceArea = static_cast<float>(sampledDesc.Width) * static_cast<float>(sampledDesc.Height);
	const float maxMip = sampledDesc.MipLevels > 0 ? static_cast<float>(sampledDesc.MipLevels - 1) : 0.0f;
	cbData.menuMipLevel = std::clamp(0.5f * std::log2(sourceArea / std::max(1.0f, pixelsPerUVArea)), 0.0f, maxMip);

	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (FAILED(context->Map(inSceneResources.submitCompositeCB.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
		return;
	}
	std::memcpy(mapped.pData, &cbData, sizeof(cbData));
	context->Unmap(inSceneResources.submitCompositeCB.get(), 0);

	D3DState::ComputeState restoreCompute(inSceneResources.immediateContext.get(), 1, 1);
	winrt::com_ptr<ID3D11SamplerState> oldSampler;
	context->CSGetSamplers(0, 1, oldSampler.put());
	const SKSE::stl::scope_exit restoreSampler([&]() {
		auto* sampler = oldSampler.get();
		context->CSSetSamplers(0, 1, &sampler);
	});

	ID3D11ShaderResourceView* srv = overlaySRV;
	ID3D11UnorderedAccessView* uav = targetUAV;
	ID3D11SamplerState* sampler = inSceneResources.sampler.get();
	ID3D11Buffer* cb = inSceneResources.submitCompositeCB.get();
	context->CSSetShader(compositeShader, nullptr, 0);
	context->CSSetConstantBuffers(0, 1, &cb);
	context->CSSetShaderResources(0, 1, &srv);
	context->CSSetSamplers(0, 1, &sampler);
	context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
	context->Dispatch((cbData.dispatchSize[0] + 7) / 8, (cbData.dispatchSize[1] + 7) / 8, 1);
	PublishPresentedMenuSurface(presentedType, worldModelMatrix);
	inSceneResources.preparedMenuValid[static_cast<unsigned>(eye)] = true;
	inSceneResources.preparedMenuType[static_cast<unsigned>(eye)] = presentedType;
	WandBeamGeometry::ScreenBeam beam;
	const WandBeamGeometry::Viewport viewport{ viewX, viewY, viewW, viewH };
	for (const auto controller : { ControllerDevice::Primary, ControllerDevice::Secondary }) {
		if (TryProjectWandBeam(*this, controller, presentedType, worldModelMatrix, vpWorldSpace,
				viewport, targetDesc.Width, targetDesc.Height, beam, flipX, flipY)) {
			const auto colour = GetWandPointerColor(controller);
			WandBeamRenderer::Composite(device, inSceneResources.immediateContext.get(), targetUAV, beam, viewport,
				{ colour.x, colour.y, colour.z, colour.w });
		}
	}
	if (overlayComposited) {
		*overlayComposited = true;
	}
}

void VR::CompositeCaptureIndicatorSubmitTexture(
	ID3D11UnorderedAccessView* targetUAV,
	const D3D11_TEXTURE2D_DESC& targetDesc,
	const vr::VRTextureBounds_t* bounds,
	bool* indicatorComposited)
{
	if (indicatorComposited) {
		*indicatorComposited = false;
	}
	if (!ShouldRenderCaptureIndicatorInScene() ||
		!targetUAV ||
		!inSceneResources.initialized || !inSceneResources.immediateContext ||
		!inSceneResources.submitIndicatorCB) {
		return;
	}

	auto* context = globals::d3d::context;
	if (!context) {
		return;
	}

	auto* compositeShader = inSceneResources.submitIndicatorCS.Get(targetUAV);
	if (!compositeShader)
		return;

	VRSubmitViewport::Viewport submitViewport;
	const vr::VRTextureBounds_t fullBounds{ 0, 0, 1, 1 };
	const auto& region = bounds ? *bounds : fullBounds;
	if (!VRSubmitViewport::Resolve(targetDesc.Width, targetDesc.Height, region.uMin, region.vMin, region.uMax, region.vMax, submitViewport))
		return;
	const auto [viewX, viewY, viewW, viewH, flipX, flipY] = submitViewport;
	(void)flipY;

	SubmitIndicatorCB cbData{};
	cbData.targetSize[0] = targetDesc.Width;
	cbData.targetSize[1] = targetDesc.Height;
	// A headset HUD must not require a head turn to inspect. Place the dot at
	// eye height and one eighth of the submitted eye width left of centre.
	cbData.centrePixels[0] = viewX + viewW * (flipX ? 0.625f : 0.375f);
	cbData.centrePixels[1] = viewY + viewH * 0.5f;
	cbData.radiusPixels = std::max(5.0f, std::min(viewW, viewH) * 0.006f);

	const int dispatchLeft = std::clamp(
		static_cast<int>(std::floor(cbData.centrePixels[0] - cbData.radiusPixels - 1.0f)),
		0,
		static_cast<int>(targetDesc.Width));
	const int dispatchTop = std::clamp(
		static_cast<int>(std::floor(cbData.centrePixels[1] - cbData.radiusPixels - 1.0f)),
		0,
		static_cast<int>(targetDesc.Height));
	const int dispatchRight = std::clamp(
		static_cast<int>(std::ceil(cbData.centrePixels[0] + cbData.radiusPixels + 1.0f)),
		0,
		static_cast<int>(targetDesc.Width));
	const int dispatchBottom = std::clamp(
		static_cast<int>(std::ceil(cbData.centrePixels[1] + cbData.radiusPixels + 1.0f)),
		0,
		static_cast<int>(targetDesc.Height));
	if (dispatchRight <= dispatchLeft || dispatchBottom <= dispatchTop) {
		return;
	}

	cbData.dispatchOrigin[0] = static_cast<uint32_t>(dispatchLeft);
	cbData.dispatchOrigin[1] = static_cast<uint32_t>(dispatchTop);
	cbData.dispatchSize[0] = static_cast<uint32_t>(dispatchRight - dispatchLeft);
	cbData.dispatchSize[1] = static_cast<uint32_t>(dispatchBottom - dispatchTop);

	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (FAILED(context->Map(inSceneResources.submitIndicatorCB.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
		return;
	}
	std::memcpy(mapped.pData, &cbData, sizeof(cbData));
	context->Unmap(inSceneResources.submitIndicatorCB.get(), 0);

	D3DState::ComputeState restoreCompute(inSceneResources.immediateContext.get(), 1, 0);

	ID3D11UnorderedAccessView* uav = targetUAV;
	ID3D11Buffer* cb = inSceneResources.submitIndicatorCB.get();
	context->CSSetShader(compositeShader, nullptr, 0);
	context->CSSetConstantBuffers(0, 1, &cb);
	context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
	context->Dispatch((cbData.dispatchSize[0] + 7) / 8, (cbData.dispatchSize[1] + 7) / 8, 1);

	if (indicatorComposited) {
		*indicatorComposited = true;
	}
}

void VR::EnsureInSceneOverlaySubmitCopyResources()
{
	auto* device = globals::d3d::device;
	if (!device) {
		return;
	}

	for (int eyeIdx = 0; eyeIdx < 2; ++eyeIdx) {
		for (std::size_t slot = 0; slot < inSceneResources.submitCopies[eyeIdx].size(); ++slot) {
			auto& submitCopy = inSceneResources.submitCopies[eyeIdx][slot];
			if (!submitCopy.pendingCreate) {
				continue;
			}

			const auto now = GetTickCount64();
			if (now < submitCopy.retryAfterTick)
				continue;
			submitCopy.retryAfterTick = now + 1000;

			const auto sourceDesc = submitCopy.pendingSourceDesc;
			if (!sourceDesc.Width || !sourceDesc.Height || sourceDesc.Width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || sourceDesc.Height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
				sourceDesc.MipLevels != 1 || sourceDesc.ArraySize != 1 || sourceDesc.SampleDesc.Count != 1) {
				if (!std::exchange(submitCopy.failureLogged, true))
					logger::error("VR: Cannot composite in-scene menu into submit texture with array={} samples={}", sourceDesc.ArraySize, sourceDesc.SampleDesc.Count);
				submitCopy.pendingCreate = false;
				continue;
			}

			const DXGI_FORMAT viewFormat = GetRenderTargetViewFormat(sourceDesc.Format);
			if (!VROverlayCompute::SupportsTypedAccess(device, viewFormat)) {
				if (!std::exchange(submitCopy.failureLogged, true))
					logger::error("VR: Cannot create in-scene menu submit copy: unsupported typed UAV load/store format (eye={}, {}x{}, Format: {}, ViewFormat: {}, ArraySize: {}, Samples: {}, BindFlags: 0x{:X})",
						eyeIdx,
						sourceDesc.Width,
						sourceDesc.Height,
						(uint32_t)sourceDesc.Format,
						(uint32_t)viewFormat,
						sourceDesc.ArraySize,
						sourceDesc.SampleDesc.Count,
						sourceDesc.BindFlags);
				submitCopy.pendingCreate = false;
				continue;
			}

			D3D11_TEXTURE2D_DESC copyDesc = sourceDesc;
			copyDesc.Usage = D3D11_USAGE_DEFAULT;
			copyDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
			copyDesc.CPUAccessFlags = 0;
			copyDesc.MiscFlags = 0;

			winrt::com_ptr<ID3D11Texture2D> texture;
			HRESULT hr = device->CreateTexture2D(&copyDesc, nullptr, texture.put());
			if (FAILED(hr)) {
				if (!std::exchange(submitCopy.failureLogged, true))
					logger::error("VR: Failed to create in-scene menu submit copy texture (eye={}, {}x{}, Format: {}, ArraySize: {}, Samples: {}, HRESULT: 0x{:08X})",
						eyeIdx,
						copyDesc.Width,
						copyDesc.Height,
						(uint32_t)copyDesc.Format,
						copyDesc.ArraySize,
						copyDesc.SampleDesc.Count,
						(uint32_t)hr);
				submitCopy.pendingCreate = false;
				continue;
			}

			Util::SetResourceName(texture.get(), "VR::InSceneOverlaySubmitCopy%d:%zu", eyeIdx, slot);

			D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};
			uavDesc.Format = viewFormat;
			uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
			uavDesc.Texture2D.MipSlice = 0;

			winrt::com_ptr<ID3D11UnorderedAccessView> uav;
			hr = device->CreateUnorderedAccessView(texture.get(), &uavDesc, uav.put());
			if (FAILED(hr)) {
				if (!std::exchange(submitCopy.failureLogged, true))
					logger::error("VR: Failed to create in-scene menu submit copy UAV (eye={}, {}x{}, Format: {}, ViewFormat: {}, ArraySize: {}, Samples: {}, HRESULT: 0x{:08X})",
						eyeIdx,
						copyDesc.Width,
						copyDesc.Height,
						(uint32_t)copyDesc.Format,
						(uint32_t)viewFormat,
						copyDesc.ArraySize,
						copyDesc.SampleDesc.Count,
						(uint32_t)hr);
				submitCopy.pendingCreate = false;
				continue;
			}

			submitCopy.texture = std::move(texture);
			submitCopy.uav = std::move(uav);
			submitCopy.sourceDesc = sourceDesc;
			submitCopy.pendingCreate = false;
			inSceneResources.cachedEyeRTVs[eyeIdx].texture = nullptr;
			inSceneResources.cachedEyeRTVs[eyeIdx].rtv = nullptr;
			submitCopy.retryAfterTick = 0;
			submitCopy.failureLogged = false;
			Util::SetResourceName(submitCopy.uav.get(), "VR::InSceneOverlaySubmitCopy%d:%zu UAV", eyeIdx, slot);
			logger::debug("VR: Created in-scene menu submit copy for eye {} ({}x{}, format={}, array={}, samples={})",
				eyeIdx,
				copyDesc.Width,
				copyDesc.Height,
				(uint32_t)copyDesc.Format,
				copyDesc.ArraySize,
				copyDesc.SampleDesc.Count);
		}
	}
}

bool VR::PrepareInSceneOverlaySubmitTexture(vr::EVREye eye, const vr::Texture_t* inputTexture, const vr::VRTextureBounds_t* bounds, vr::Texture_t& outputTexture)
{
	if (eye == vr::Eye_Left || eye == vr::Eye_Right)
		inSceneResources.preparedMenuValid[static_cast<unsigned>(eye)] = false;
	if (!inputTexture || !inputTexture->handle || inputTexture->eType != vr::TextureType_DirectX || !ShouldRenderInSceneContent(*this)) {
		return false;
	}

	auto sourceTexture = ResolveSubmitTexture2D(inputTexture->handle);
	auto* context = inSceneResources.immediateContext.get();
	if (!sourceTexture || !context) {
		logger::error("VR: OpenVR submit handle is not a D3D11 texture; skipping in-scene menu compositing");
		return false;
	}

	const int eyeIdx = static_cast<int>(eye);
	if (eyeIdx < 0 || eyeIdx >= 2) {
		return false;
	}

	D3D11_TEXTURE2D_DESC sourceDesc{};
	sourceTexture->GetDesc(&sourceDesc);

	winrt::com_ptr<ID3D11Device> sourceDevice;
	sourceTexture->GetDevice(sourceDevice.put());
	if (!Util::SameIdentity(sourceDevice.get(), globals::d3d::device))
		return false;
	auto& submitCopy = SelectSubmitCopy(inSceneResources.submitCopies[eyeIdx], sourceDesc, inSceneResources.recentSubmitCopy[eyeIdx]);
	if (!submitCopy.texture || !submitCopy.uav)
		return false;

	// The menu is independent of scene output aliases and occlusion predicates.
	// Preserve binding hooks while isolating the copy, menu and beam together.
	Util::ScopedManualDeviceContextState submitState(context);
	context->CopyResource(submitCopy.texture.get(), sourceTexture.get());
	bool menuComposited = false;
	if (ShouldRenderInSceneMenu(*this) || ShouldRenderStandaloneWandBeam(*this)) {
		CompositeInSceneOverlaySubmitTexture(
			eye,
			submitCopy.texture.get(),
			submitCopy.uav.get(),
			sourceDesc,
			bounds,
			&menuComposited);
	}
	bool indicatorComposited = false;
	CompositeCaptureIndicatorSubmitTexture(
		submitCopy.uav.get(),
		sourceDesc,
		bounds,
		&indicatorComposited);
	if (!menuComposited && !indicatorComposited) {
		return false;
	}

	outputTexture = *inputTexture;
	outputTexture.handle = submitCopy.texture.get();
	return true;
}

bool VR::InstallSubmitHook(bool a_enableProcessing)
{
	static bool installed = false;
	static bool warnedUnavailable = false;
	if (installed) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (a_enableProcessing)
			g_openVRSubmitProcessingEnabled.store(true, std::memory_order_release);
#else
		(void)a_enableProcessing;
#endif
		inSceneResources.submitHookInstalled = true;
		return true;
	}

	RE::BSOpenVR* openvr = RE::BSOpenVR::GetSingleton();
	auto* compositor = openvr ? RE::BSOpenVR::GetIVRCompositor() : nullptr;
	if (!compositor && openvr) {
		compositor = openvr->vrContext.vrCompositor;
	}

	if (openvr && compositor) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (a_enableProcessing)
			logger::info("VR: Installing IVRCompositor::Submit hook for in-scene overlay rendering");
		else
			logger::debug("[VRLoadPresentationProbe] Installing observer-only IVRCompositor::Submit interception");
#else
		logger::info("VR: Installing IVRCompositor::Submit hook for in-scene overlay rendering");
#endif

		// Log comprehensive VR system parameters (debug only)
		logger::debug("=== VR System Configuration ===");

		// Get and log IPD
		float ipd = Util::GetIPDFromHMD();
		logger::debug("IPD: {:.4f} meters ({:.2f} mm)", ipd, ipd * 1000.0f);

		// Get and log eye transforms
		if (openvr->vrSystem) {
			vr::HmdMatrix34_t leftEye = openvr->vrSystem->GetEyeToHeadTransform(vr::Eye_Left);
			vr::HmdMatrix34_t rightEye = openvr->vrSystem->GetEyeToHeadTransform(vr::Eye_Right);

			logger::debug("Left Eye Transform:");
			logger::debug("  Translation: X={:.4f}, Y={:.4f}, Z={:.4f}",
				leftEye.m[0][3], leftEye.m[1][3], leftEye.m[2][3]);
			logger::debug("Right Eye Transform:");
			logger::debug("  Translation: X={:.4f}, Y={:.4f}, Z={:.4f}",
				rightEye.m[0][3], rightEye.m[1][3], rightEye.m[2][3]);
			logger::debug("Calculated Eye Separation: {:.4f} meters ({:.2f} mm)",
				std::abs(leftEye.m[0][3] - rightEye.m[0][3]),
				std::abs(leftEye.m[0][3] - rightEye.m[0][3]) * 1000.0f);

			// Get projection matrices
			vr::HmdMatrix44_t leftProj = openvr->vrSystem->GetProjectionMatrix(vr::Eye_Left, 0.1f, 1000.0f);
			vr::HmdMatrix44_t rightProj = openvr->vrSystem->GetProjectionMatrix(vr::Eye_Right, 0.1f, 1000.0f);

			logger::debug("Projection Matrices (near=0.1, far=1000.0):");
			logger::debug("  Left [0][0]={:.4f}, [1][1]={:.4f}, [0][2]={:.4f}",
				leftProj.m[0][0], leftProj.m[1][1], leftProj.m[0][2]);
			logger::debug("  Right [0][0]={:.4f}, [1][1]={:.4f}, [0][2]={:.4f}",
				rightProj.m[0][0], rightProj.m[1][1], rightProj.m[0][2]);
		}

		logger::debug("Convergence Formula Info:");
		logger::debug("  Formula: stereoShift = (IPD/2) / (depth * tan(hFOV/2))");
		logger::debug("  - Shift is independent of scale (scale only controls size)");
		logger::debug("  - Depth is controlled by OffsetZ (negative = in front)");
		float halfIPD = ipd / 2.0f;
		if (openvr->vrSystem) {
			vr::HmdMatrix44_t proj = openvr->vrSystem->GetProjectionMatrix(vr::Eye_Left, 0.1f, 1000.0f);
			float tanHFOV = 1.0f / proj.m[0][0];
			logger::debug("  tan(hFOV/2) = {:.4f}", tanHFOV);
			logger::debug("  Example: At depth 1.0m, shift={:.6f}", halfIPD / (1.0f * tanHFOV));
			logger::debug("  Example: At depth 2.0m, shift={:.6f}", halfIPD / (2.0f * tanHFOV));
			logger::debug("  Example: At depth 5.0m, shift={:.6f}", halfIPD / (5.0f * tanHFOV));
		}
		logger::debug("================================");

		// WaitGetPoses (index 2) provides the exact OpenVR Submit-cycle
		// boundary; Submit itself is index 5. Install both hooks in one checked
		// transaction: Submit suppression must never run without its cycle
		// boundary, or a quarantine could become permanent.
		auto* compositorVtable =
			*reinterpret_cast<std::uintptr_t**>(compositor);
		if (!compositorVtable ||
			compositorVtable[2] == 0 ||
			compositorVtable[5] == 0) {
			logger::error(
				"VR: Failed to install OpenVR compositor hooks: required vtable entries are unavailable");
			return false;
		}
		IVRCompositor_WaitGetPoses::func = compositorVtable[2];
		IVRCompositor_Submit::func = compositorVtable[5];
		LONG hookResult = DetourTransactionBegin();
		const bool transactionStarted = hookResult == NO_ERROR;
		if (hookResult == NO_ERROR)
			hookResult = DetourUpdateThread(GetCurrentThread());
		if (hookResult == NO_ERROR) {
			hookResult = DetourAttach(
				reinterpret_cast<PVOID*>(&IVRCompositor_WaitGetPoses::func),
				reinterpret_cast<PVOID>(IVRCompositor_WaitGetPoses::thunk));
		}
		if (hookResult == NO_ERROR) {
			hookResult = DetourAttach(
				reinterpret_cast<PVOID*>(&IVRCompositor_Submit::func),
				reinterpret_cast<PVOID>(IVRCompositor_Submit::thunk));
		}
		if (hookResult != NO_ERROR) {
			if (transactionStarted)
				DetourTransactionAbort();
			logger::error(
				"VR: Failed to queue the atomic OpenVR compositor hooks (error {})",
				hookResult);
			return false;
		}
		hookResult = DetourTransactionCommit();
		if (hookResult != NO_ERROR) {
			logger::error(
				"VR: Failed to commit the atomic OpenVR compositor hooks (error {})",
				hookResult);
			return false;
		}
		stl::write_vfunc<0x03, BSOpenVR_Submit>(RE::VTABLE_BSOpenVR[0]);
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (a_enableProcessing)
			g_openVRSubmitProcessingEnabled.store(true, std::memory_order_release);
#endif
		installed = true;
		inSceneResources.submitHookInstalled = true;

#ifdef DEVBENCH_BRIDGE_ENABLED
		if (a_enableProcessing)
			logger::info("VR: In-scene overlay initialized");
		else
			logger::debug("[VRLoadPresentationProbe] Observer-only OpenVR submit interception initialized");
#else
		logger::info("VR: In-scene overlay initialized");
#endif
		return true;
	} else if (!warnedUnavailable) {
		logger::warn("VR: Failed to install IVRCompositor::Submit hook - Interface not available");
		warnedUnavailable = true;
	}
	return false;
}
