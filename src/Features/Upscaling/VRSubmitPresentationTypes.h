#pragma once

#include "VRRenderScaleTypes.h"
#include "VRSubmitColorContract.h"
#include "VRSubmitInputFreshnessPolicy.h"
#include "VRSubmitInputReusePolicy.h"
#include <cstdint>
#include <limits>

namespace UpscalingContracts
{
	struct VendorPresentation
	{
		bool usedDLSSSharpening = false;
		bool usedMenuFinalComposite = false;
		uint64_t menuLayerGeneration = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		VRRenderScaleBackendKind vendorBackend = VRRenderScaleBackendKind::None;
		uint32_t vendorDispatchFrame = 0;
		uint64_t vendorDispatchSerial = 0;
		bool vendorRuntimeFallback = false;
#endif
	};

	struct SubmitStageVendorEyeState
	{
		bool ready = false;
		VendorPresentation presentation{};
		VRSubmitInputFreshnessPolicy::ProducerProof inputProof{};
		VRSubmitInputReusePolicy::CurrentEyeIdentity currentEyeIdentity{};
		bool usedFoveatedVendorPath = false;
		float foveatedBlendFalloff = 1.0f;
		bool temporalAdmissionAdmitted = false;
		bool retainedWorldFrame = false;
		uint64_t compositorCycle = 0;
		uint64_t neuralSettingsKey = 0;
		uint32_t frame = std::numeric_limits<uint32_t>::max();
		uint32_t sourceWorldFrame = std::numeric_limits<uint32_t>::max();
		uint32_t method = static_cast<uint32_t>(UpscaleMethod::kNONE);
		uint32_t generation = 0;
		VRSubmitColorContract::Contract colorContract{};
		uint32_t inputWidth = 0;
		uint32_t inputHeight = 0;
		uint32_t outputWidth = 0;
		uint32_t outputHeight = 0;
		uint32_t sourceSubresource = 0;
		uint32_t sourceBoxLeft = 0;
		uint32_t sourceBoxTop = 0;
		uint32_t sourceBoxRight = 0;
		uint32_t sourceBoxBottom = 0;
		uint32_t depthWidth = 0;
		uint32_t depthHeight = 0;
		uint32_t depthOffsetX = 0;
		uint32_t depthOffsetY = 0;
	};
}
