#define NOMINMAX
#include "Features/Upscaling/VRPresentationTypes.h"
#include "Features/VR/InSceneOverlaySubmitPolicy.h"
#include "d3d11_shader_test.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <iostream>
#include <memory>
#include <mutex>
#include <openvr.h>
#include <string_view>
#include <winrt/base.h>

namespace globals
{
	struct State
	{
		uint32_t frameCount = 100;
		bool pendingPostLoadRuntimeReset = false, isMainMenuOpen = false;
	} stateValue;
	State* state = &stateValue;
	struct Menu
	{
		bool open = true;
		bool IsMenuSessionOpen() const { return open; }
	} menuValue;
	Menu* menu = &menuValue;
	namespace game
	{
		bool isVR = true;
	}
}
namespace logger
{
	void warn(const char*) {}
}

struct Upscaling
{
	using UpscaleMethod = UpscalingContracts::UpscaleMethod;
	using VRRenderScaleBackendKind = UpscalingContracts::VRRenderScaleBackendKind;
	using VRRenderScalePresentationPath = UpscalingContracts::VRRenderScalePresentationPath;
	using VRRenderScalePresentationEyeSnapshot = UpscalingContracts::VRRenderScalePresentationEyeSnapshot;
	using VRRenderScaleStereoPresentationProof = UpscalingContracts::VRRenderScaleStereoPresentationProof;
	using VRRenderScalePresentationSnapshot = UpscalingContracts::VRRenderScalePresentationSnapshot;

	enum class VRRenderScaleTransitionState
	{
		Idle,
		Requested,
		WaitingForSafePoint,
		Preparing,
		Applying,
		Stabilizing,
		Active
	};
	static constexpr uint32_t kQualityModeMaxIndex = 4, kDLSSPresetK = 11;
	static uint32_t ClampDLSSPresetUInt(uint32_t value) { return std::min(value, kDLSSPresetK); }
#include "vr_menu_resource_key_type_under_test.h"
	struct VRRenderScaleProfileSnapshot
	{
		bool valid = true, active = true;
		uint64_t transitionEpoch = 1;
		uint32_t contractGeneration = 7, qualityMode = 0, dlssPreset = kDLSSPresetK;
		UpscaleMethod method = UpscaleMethod::kFSR;
		uint32_t renderEyeWidth = 12, renderEyeHeight = 13, displayEyeWidth = 18, displayEyeHeight = 19;
		VRRenderScaleResourceKey resources{};
	};
	struct Contract
	{
		uint64_t compositorCycleToken = 50;
		VRRenderScaleTransitionState state = VRRenderScaleTransitionState::Active;
		VRRenderScaleProfileSnapshot stable;
		VRRenderScalePresentationSnapshot presentation;
	} contractValue;
	struct Resources
	{
		winrt::com_ptr<ID3D11Device> device;
		uint64_t revision = 9;
		uint32_t intermediateGeneration = 7;
		struct Eye
		{
			uint32_t contractGeneration = 7;
			winrt::com_ptr<ID3D11Texture2D> colorInput, colorOutput;
			D3D11_TEXTURE2D_DESC colorInputDesc{}, colorOutputDesc{};
		};
		std::array<Eye, 2> eyes;
	};
	struct VRRenderScaleStereoPresentationPacket
	{
		Contract contract;
		std::shared_ptr<Resources> resources;
		bool IsValid() const { return resources != nullptr; }
	};
	std::atomic_bool perfModeRenderTargetRecreateInProgress{}, postLoadRuntimeResetPending{},
		vrRenderScalePreMutationNativeFallbackAdmissionActive{}, vrRenderScaleStableRuntimeProfileAuthoritative{ true };
	std::atomic_uint64_t vrNativeRestorePresentationGuardEpoch{}, vrRenderScaleUnresolvedPhysicalMutationEpoch{},
		vrRenderScalePostMutationSerializationEpoch{};
	mutable std::mutex perfModeRenderTargetRecreateQueueMutex, vrRenderScaleStereoPresentationPacketMutex,
		vrRenderScaleTransitionControllerMutex;
	ID3D11Texture2D* native = nullptr;
	bool deviceLost = false, packetCurrent = true, protectedTexture = false;
	VRInSceneOverlaySubmitPolicy::SuppressionReason reasons = VRInSceneOverlaySubmitPolicy::SuppressionReason::None;
	bool IsSubmitStageDeviceLost() const { return deviceLost; }
	bool IsVRNativeEngineOutputSubmitTexture(ID3D11Texture2D* texture) const { return texture == native; }
	Contract CaptureVRRenderScaleHotPresentationContractLocked(uint64_t, uint32_t) const { return contractValue; }
	bool IsVRRenderScaleStereoPresentationPacketCurrentLocked(const VRRenderScaleStereoPresentationPacket&, const Contract&) const { return packetCurrent; }
	bool IsVRRenderScaleStablePresentationPacketCurrent(const VRRenderScaleStereoPresentationPacket&, vr::EVREye, const vr::Texture_t*, const vr::VRTextureBounds_t*) const;
	auto GetVRInSceneOverlaySubmitSuppressionReasons() const { return reasons; }
	bool IsSubmitStageUpscalingActive() const { return true; }
	bool IsPerfModeRenderTargetRecreateInProgress() const { return perfModeRenderTargetRecreateInProgress.load(); }
	bool IsVRProtectedFullSizeSubmitTexture(const vr::Texture_t*) const { return protectedTexture; }
	void RecordVRNativeRestorePresentationRejection(uint64_t, uint64_t, const char*) {}
};

bool IsSupportedVRSubmitPresentationContract(DXGI_FORMAT format, vr::EColorSpace color)
{
	return format == DXGI_FORMAT_R8G8B8A8_UNORM && color == vr::ColorSpace_Gamma;
}
bool InputBoundsMatchCombinedStereoEye(const vr::VRTextureBounds_t* bounds, uint32_t eye)
{
	return bounds && bounds->uMin == eye * .5f && bounds->uMax == (eye + 1) * .5f && bounds->vMin == 0 && bounds->vMax == 1;
}
#include "vr_menu_resource_key_under_test.h"
#include "vr_stable_menu_proof_under_test.h"

#include "vr_menu_packet_under_test.h"

struct Fixture
{
	Upscaling upscaling;
	Upscaling::VRRenderScaleStereoPresentationPacket packet;
	winrt::com_ptr<ID3D11Texture2D> source;
	vr::Texture_t texture{};
	vr::VRTextureBounds_t bounds{ 0, 0, .5f, 1 };
	vr::EVREye eEye = vr::Eye_Left;
	struct MenuRenderer
	{
		bool succeeds = true;
		unsigned attempts = 0, presented = 0;
		bool PrepareInSceneOverlaySubmitTexture(vr::EVREye, const vr::Texture_t* input, const vr::VRTextureBounds_t*, vr::Texture_t& output)
		{
			++attempts;
			output = *input;
			return succeeds;
		}
		void RecordInSceneMenuPresentation(vr::EVREye) { ++presented; }
		void MarkAutoHideOverlayPresented() {}
	} vr;
	struct Decision
	{
		bool suppress = true, guarded = false;
		bool ShouldSuppress() const { return suppress; }
		bool IsNativeRestoreGuarded() const { return guarded; }
	} originalSubmitDecision;
	uint64_t postLoadReleaseToken = 0, compositorCycleToken = 50, nativeRestoreGuardEpoch = 0;
	bool nativeRestoreGuardActive = false, submitSucceeds = true;
	struct
	{
		bool valid = true;
	} presentationObservation;

	explicit Fixture(ID3D11Device* device)
	{
		packet.resources = std::make_shared<Upscaling::Resources>();
		packet.resources->device.copy_from(device);
		auto& profile = upscaling.contractValue.stable;
		auto& key = profile.resources;
		key.valid = key.active = true;
		key.method = profile.method;
		key.backend = Upscaling::VRRenderScaleBackendKind::FSR4Runtime;
		key.renderEyeWidth = profile.renderEyeWidth;
		key.renderEyeHeight = profile.renderEyeHeight;
		key.displayEyeWidth = profile.displayEyeWidth;
		key.displayEyeHeight = profile.displayEyeHeight;
		key.contextCount = 2;
		auto& proof = upscaling.contractValue.presentation.lastVendorStereoProof;
		proof.valid = true;
		proof.transitionEpoch = profile.transitionEpoch;
		proof.contractGeneration = profile.contractGeneration;
		proof.deviceIdentity = reinterpret_cast<uintptr_t>(device);
		proof.resourceRevision = packet.resources->revision;
		proof.method = profile.method;
		proof.inputWidth = profile.renderEyeWidth;
		proof.inputHeight = profile.renderEyeHeight;
		proof.outputWidth = profile.displayEyeWidth;
		proof.outputHeight = profile.displayEyeHeight;
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = profile.renderEyeWidth * 2;
		desc.Height = profile.renderEyeHeight;
		desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		D3D11ShaderTest::Check(device->CreateTexture2D(&desc, nullptr, source.put()));
		Util::SetResourceName(source.get(), "MenuFallbackTest::Source");
		upscaling.native = source.get();
		texture = { source.get(), vr::TextureType_DirectX, vr::ColorSpace_Gamma };
		for (auto& eye : packet.resources->eyes) {
			eye.colorInput = eye.colorOutput = source;
			eye.colorInputDesc = desc;
			eye.colorInputDesc.Width = profile.renderEyeWidth;
			eye.colorOutputDesc = desc;
			eye.colorOutputDesc.Width = profile.displayEyeWidth;
			eye.colorOutputDesc.Height = profile.displayEyeHeight;
		}
		packet.contract = upscaling.contractValue;
	}

	std::string_view Run()
	{
		const auto* pTexture = &texture;
		const auto* pBounds = &bounds;
		const auto nSubmitFlags = vr::Submit_Default;
		const auto* renderScalePresentationPacketPtr = &packet;
		const auto submit = [](std::string_view route, auto&&...) { return route; };
		const auto isCurrentSubmitSuccess = [&](std::string_view) { return submitSucceeds; };
		const auto submitNativeRestoreKeepalive = []() -> std::string_view { return "keepalive"; };
#include "vr_menu_fallback_under_test.h"
		return "original";
	}
};

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

int main()
{
	try {
		winrt::com_ptr<ID3D11Device> device;
		D3D11ShaderTest::Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
			D3D11_SDK_VERSION, device.put(), nullptr, nullptr));
		using State = Upscaling::VRRenderScaleTransitionState;
		using Reason = VRInSceneOverlaySubmitPolicy::SuppressionReason;
		for (auto state : { State::Active, State::Requested, State::WaitingForSafePoint }) {
			for (auto backend : { Upscaling::VRRenderScaleBackendKind::FSRHost, Upscaling::VRRenderScaleBackendKind::FSRRuntime,
					 Upscaling::VRRenderScaleBackendKind::FSR4Runtime, Upscaling::VRRenderScaleBackendKind::DLSS }) {
				Fixture f(device.get());
				f.upscaling.contractValue.state = state;
				f.upscaling.vrRenderScaleStableRuntimeProfileAuthoritative = state != State::Active;
				f.upscaling.contractValue.stable.resources.backend = backend;
				if (backend == Upscaling::VRRenderScaleBackendKind::DLSS)
					f.upscaling.contractValue.stable.method = f.upscaling.contractValue.stable.resources.method =
						f.upscaling.contractValue.presentation.lastVendorStereoProof.method = Upscaling::UpscaleMethod::kDLSS;
				if (state != State::Active)
					f.upscaling.reasons = Reason::RenderScaleTransitionPending | Reason::RenderTargetRecreatePending;
				Require(f.Run() == "in-scene-overlay" && f.vr.presented == 1, "proven reduced fallback omitted menu");
			}
		}
		for (unsigned fault = 0; fault < 23; ++fault) {
			Fixture f(device.get());
			switch (fault) {
			case 0:
				f.packet.resources.reset();
				break;
			case 1:
				f.upscaling.packetCurrent = false;
				break;
			case 2:
				f.upscaling.contractValue.state = State::Applying;
				break;
			case 3:
				f.upscaling.contractValue.presentation.lastVendorStereoProof.valid = false;
				break;
			case 4:
				++f.upscaling.contractValue.stable.resources.qualityMode;
				break;
			case 5:
				f.upscaling.contractValue.stable.resources.backend = Upscaling::VRRenderScaleBackendKind::DLSS;
				break;
			case 6:
				++f.packet.resources->intermediateGeneration;
				break;
			case 7:
				++f.packet.resources->eyes[1].contractGeneration;
				break;
			case 8:
				++f.packet.resources->eyes[1].colorOutputDesc.Width;
				break;
			case 9:
				f.packet.resources->eyes[0].colorInput = nullptr;
				break;
			case 10:
				f.upscaling.native = nullptr;
				break;
			case 11:
				f.upscaling.deviceLost = true;
				break;
			case 12:
				f.upscaling.perfModeRenderTargetRecreateInProgress = true;
				break;
			case 13:
				f.upscaling.postLoadRuntimeResetPending = true;
				break;
			case 14:
				f.upscaling.vrNativeRestorePresentationGuardEpoch = 1;
				break;
			case 15:
				f.upscaling.vrRenderScalePreMutationNativeFallbackAdmissionActive = true;
				break;
			case 16:
				f.upscaling.vrRenderScaleUnresolvedPhysicalMutationEpoch = 1;
				break;
			case 17:
				f.upscaling.vrRenderScalePostMutationSerializationEpoch = 1;
				break;
			case 18:
				f.upscaling.contractValue.state = State::Requested;
				f.upscaling.vrRenderScaleStableRuntimeProfileAuthoritative = false;
				break;
			case 19:
				f.upscaling.reasons = Reason::VendorRuntimeResetPending;
				break;
			case 20:
				f.upscaling.protectedTexture = true;
				break;
			case 21:
				f.bounds.uMax = 1;
				break;
			case 22:
				f.texture.eColorSpace = vr::ColorSpace_Linear;
				break;
			}
			Require(f.Run() == "reduced-candidate-fail-open" && f.vr.attempts == 0 && f.vr.presented == 0,
				"unsafe fallback reached menu composition");
		}
		Fixture failed(device.get());
		failed.vr.succeeds = false;
		Require(failed.Run() == "reduced-candidate-fail-open" && failed.vr.attempts == 1 && failed.vr.presented == 0, "composition failure lost truthful fallback");
		Fixture rejected(device.get());
		rejected.submitSucceeds = false;
		Require(rejected.Run() == "in-scene-overlay" && rejected.vr.presented == 0, "failed compositor submit admitted custom pointer");
		Fixture guarded(device.get());
		guarded.nativeRestoreGuardActive = true;
		Require(guarded.Run() == "keepalive" && guarded.vr.attempts == 0, "native restore guard bypassed");
		Fixture ordinary(device.get());
		ordinary.originalSubmitDecision.suppress = false;
		ordinary.packet.resources.reset();
		Require(ordinary.Run() == "in-scene-overlay", "ordinary original texture acquired a vendor-proof requirement");
		std::cout << "Reduced-menu fallback, stable packet validation and submission failures passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
