#include "Features/Upscaling/VRRenderScaleContractChecks.h"
#include "Features/Upscaling/VRRenderScalePreparationTypes.h"
#include "Features/Upscaling/VRRenderScaleTransitionTypes.h"
#include "Features/Upscaling/VRSubmitPresentationTypes.h"
#include "Features/Upscaling/VRSubmitSourceTypes.h"
#include "Features/Upscaling/VendorDispatchInputs.h"
#ifdef _WIN32
#	include "Features/Upscaling/VRRenderScaleResourceOwners.h"
#endif
#include <iostream>
#include <memory>
#include <stdexcept>
#include <type_traits>

namespace
{
	using namespace UpscalingContracts;

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	static_assert(std::is_same_v<decltype(VendorEye::colorIn), const Texture2D*>);
	static_assert(std::is_same_v<decltype(VendorEye::colorOut), const Texture2D*>);
	static_assert(std::is_same_v<decltype(VendorEye::depth), const Texture2D*>);
	static_assert(std::is_same_v<decltype(VendorEye::linearDepth), const Texture2D*>);
	static_assert(std::is_same_v<decltype(VendorEye::motionVectors), const Texture2D*>);
	static_assert(std::is_same_v<decltype(VendorEye::reactiveMask), const Texture2D*>);
	static_assert(std::is_same_v<decltype(VendorEye::transparencyMask), const Texture2D*>);

	void TestRequestAndProfileIdentity()
	{
		VRRenderScaleDesiredProfile request{};
		auto repeated = request;
		repeated.requestID = 5;
		repeated.transitionEpoch = 8;
		Require(UpscalingDetail::HasSameVRRenderScaleRequestTarget(request, repeated),
			"Request bookkeeping changed target identity");
		repeated.startupNativeFallbackControlAction =
			VRVendorRelatchPolicy::StartupNativeFallbackControlAction::ResolveRetry;
		Require(!UpscalingDetail::HasSameVRRenderScaleRequestTarget(request, repeated),
			"Fallback retry intent was omitted from target identity");

		VRRenderScaleProfileSnapshot profile{};
		auto changed = profile;
		Require(UpscalingDetail::HasSameVRRenderScaleProfileContract(profile, changed),
			"Equal profile contracts did not match");
		changed.contractGeneration = 3;
		Require(!UpscalingDetail::HasSameVRRenderScaleProfileContract(profile, changed),
			"A new profile generation reused an old contract");
		changed = profile;
		changed.resources.foveatedVendorDispatch = true;
		Require(!UpscalingDetail::HasSameVRRenderScaleProfileContract(profile, changed),
			"Foveated resource identity was omitted from profile matching");
	}

	void TestStableResourceAndPresentationIdentity()
	{
		VRRenderScaleProfileSnapshot stable{};
		stable.valid = stable.active = true;
		stable.transitionEpoch = 11;
		stable.contractGeneration = 4;
		stable.method = UpscaleMethod::kFSR;
		stable.qualityMode = kQualityModeMaxIndex + 1;
		stable.dlssPreset = kDLSSPresetMaxIndex + 1;
		stable.renderEyeWidth = 1200;
		stable.renderEyeHeight = 1300;
		stable.displayEyeWidth = 1800;
		stable.displayEyeHeight = 1950;
		auto& resources = stable.resources;
		resources.valid = resources.active = true;
		resources.method = stable.method;
		resources.qualityMode = kQualityModeMaxIndex;
		resources.dlssPreset = kDLSSPresetMaxIndex;
		resources.renderEyeWidth = stable.renderEyeWidth;
		resources.renderEyeHeight = stable.renderEyeHeight;
		resources.displayEyeWidth = stable.displayEyeWidth;
		resources.displayEyeHeight = stable.displayEyeHeight;
		resources.contextCount = 2;
		for (const auto backend : { VRRenderScaleBackendKind::FSRHost,
				 VRRenderScaleBackendKind::FSRRuntime, VRRenderScaleBackendKind::FSR4Runtime }) {
			resources.backend = backend;
			Require(UpscalingDetail::HasMatchingVRStableResourceKey(stable),
				"An admitted FSR resource contract did not match");
		}
		resources.backend = VRRenderScaleBackendKind::DLSS;
		Require(!UpscalingDetail::HasMatchingVRStableResourceKey(stable),
			"The wrong vendor backend matched a stable resource contract");
		resources.backend = VRRenderScaleBackendKind::FSRRuntime;
		resources.contextCount = 1;
		Require(!UpscalingDetail::HasMatchingVRStableResourceKey(stable),
			"A mono resource contract matched the stereo presentation");

		VRRenderScalePresentationSnapshot presentation{};
		auto& proof = presentation.lastVendorStereoProof;
		proof.valid = true;
		proof.transitionEpoch = stable.transitionEpoch;
		proof.contractGeneration = stable.contractGeneration;
		proof.deviceIdentity = 0x1234;
		proof.resourceRevision = 27;
		proof.method = stable.method;
		proof.inputWidth = stable.renderEyeWidth;
		proof.inputHeight = stable.renderEyeHeight;
		proof.outputWidth = stable.displayEyeWidth;
		proof.outputHeight = stable.displayEyeHeight;
		const auto matches = [&] {
			return UpscalingDetail::HasExactVRRenderScaleStableStereoPresentation(
				stable, presentation, 0x1234, 27);
		};
		Require(matches(), "A coherent stereo proof was rejected");
		++proof.resourceRevision;
		Require(!matches(), "A retired resource revision retained presentation authority");
		--proof.resourceRevision;
		++proof.contractGeneration;
		Require(!matches(), "A stale generation retained presentation authority");
		--proof.contractGeneration;
		++proof.outputWidth;
		Require(!matches(), "A mismatched output extent retained presentation authority");
	}

	void TestRetainedSourceContracts()
	{
		struct Camera
		{
			uint32_t marker = 0;
		};
		using Owner = std::shared_ptr<uint32_t>;
		SubmitTemporalInputs<Camera, Owner> inputs{};
		inputs.snapshot.eyes[0].marker = 9;
		inputs.depth = std::make_shared<uint32_t>(17);
		inputs.motion = std::make_shared<uint32_t>(29);
		const auto retained = inputs;
		inputs = {};
		Require(retained.snapshot.eyes[0].marker == 9 && *retained.depth == 17 && *retained.motion == 29,
			"Copying the retained source contract lost its payload or ownership");
		SubmitStageCurrentEyeSourceOwners<Owner> eye{};
		eye.color = std::make_shared<uint32_t>(31);
		const auto retainedEye = eye;
		eye = {};
		Require(*retainedEye.color == 31, "A retained current-eye source lost its owner");

#ifdef DEVBENCH_BRIDGE_ENABLED
		struct CaptureRecord
		{
			uint32_t marker = 37;
		};
		VRRenderScalePresentationObservation<CaptureRecord> observation{};
		observation.neuralCapture = std::make_shared<CaptureRecord>();
		const auto retainedObservation = observation;
		observation = {};
		Require(retainedObservation.neuralCapture->marker == 37,
			"The diagnostic observation did not retain its opaque capture record");
#endif
	}

#ifdef _WIN32
	void TestResourceOwnerContracts()
	{
		VRRenderScaleCommonTargetOffer offer{};
		Require(!offer.Succeeded(), "An empty resource offer reported success");
		VRRenderScaleStereoPresentationPacket packet{};
		Require(!packet.IsValid(), "An empty stereo packet reported valid");
		packet.contract.compositorCycleToken = 7;
		packet.resources = std::make_shared<VRRenderScaleStereoResourceLifetime>();
		const auto retained = packet;
		packet = {};
		Require(retained.IsValid(), "A copied presentation packet lost resource ownership");
	}
#endif
}

int main()
{
	try {
		TestRequestAndProfileIdentity();
		TestStableResourceAndPresentationIdentity();
		TestRetainedSourceContracts();
#ifdef _WIN32
		TestResourceOwnerContracts();
#endif
		std::cout << "Production upscaling contract headers, linkage and lifetime checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
