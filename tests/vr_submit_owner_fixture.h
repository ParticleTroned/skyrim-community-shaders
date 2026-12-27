#pragma once

// Generated declarations and method bodies retain the production owners;
// inspectable platform resources expose retention and release at their boundaries.

#include "Features/Upscaling/FoveatedBlendPolicy.h"
#include "Features/Upscaling/NeuralRendering/PipelinePolicy.h"
#include "Features/Upscaling/VRRenderScaleTypes.h"
#include "Features/Upscaling/VRSubmitCamera.h"
#include "Features/Upscaling/VRSubmitColorContract.h"
#include "Features/Upscaling/VRSubmitInputReusePolicy.h"
#include "Features/Upscaling/VRSubmitPresentationTypes.h"
#include "Features/Upscaling/VRSubmitSourceTypes.h"
#include "Features/Upscaling/VRSubmitTemporalSnapshot.h"
#include "Features/Upscaling/VRVendorRelatchPolicy.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "vr_submit_resource_fixture.h"

struct float2
{
	float x = 0, y = 0;
};
struct float4
{
	float x = 0, y = 0, z = 0, w = 0;
};
struct Matrix
{
	float m[4][4]{};
	static Matrix Identity(float x = 0)
	{
		Matrix result;
		for (unsigned axis = 0; axis != 4; ++axis)
			result.m[axis][axis] = 1;
		result.m[3][0] = x;
		return result;
	}
	float Determinant() const { return m[0][0] * m[1][1] * m[2][2] * m[3][3]; }
};

struct FixtureState
{
	uint32_t frameCount = 100;
};
namespace globals
{
	inline FixtureState fixtureState;
	inline FixtureState* state = &fixtureState;
	namespace game
	{
		inline float nearDistance = 1, farDistance = 1000, delta = 0.01f;
		inline float* cameraNear = &nearDistance;
		inline float* cameraFar = &farDistance;
		inline float* deltaTime = &delta;
		struct Cameras
		{
			std::array<Matrix, 2> current{ Matrix::Identity(1), Matrix::Identity(2) };
			std::array<Matrix, 2> previous{ Matrix::Identity(3), Matrix::Identity(4) };
			std::array<float4, 2> position{ float4{ 1, 2, 3, 0 }, float4{ 4, 5, 6, 0 } };
			Matrix GetCameraViewInverse(uint32_t eye) const { return current[eye]; }
			Matrix GetCameraProjUnjittered(uint32_t eye) const { return current[eye]; }
			Matrix GetCameraViewProjUnjittered(uint32_t eye) const { return current[eye]; }
			Matrix GetCameraPreviousViewProjUnjittered(uint32_t eye) const { return previous[eye]; }
			float4 GetCameraPosAdjust(uint32_t eye) const { return position[eye]; }
			float4 GetCameraPreviousPosAdjust(uint32_t eye) const { return position[eye]; }
		};
		inline Cameras frameBufferCached;
	}
	namespace features
	{
		struct ReverseZ
		{
			Depth::Convention convention = Depth::Convention::Standard;
			Depth::Convention GetConvention() const { return convention; }
		};
		inline ReverseZ reverseZ;
	}
}
namespace Util
{
	inline float GetVerticalFOVRad() { return 1.0f; }
}

#include "vr_submit_source_region.h"
struct Upscaling
{
	using UpscaleMethod = UpscalingContracts::UpscaleMethod;
	using VRRenderScaleBackendKind = UpscalingContracts::VRRenderScaleBackendKind;
	using SubmitEyeCamera = UpscalingContracts::SubmitEyeCamera<Matrix, float4>;
	using SubmitTemporalSnapshot = VRSubmitTemporalSnapshot::Snapshot<SubmitEyeCamera>;
	using SubmitTemporalInputs = UpscalingContracts::SubmitTemporalInputs<SubmitEyeCamera, winrt::com_ptr<ID3D11Texture2D>>;
	using SubmitStageCurrentEyeSourceOwners = UpscalingContracts::SubmitStageCurrentEyeSourceOwners<winrt::com_ptr<ID3D11Texture2D>>;
	using VendorPresentation = UpscalingContracts::VendorPresentation;
	using SubmitStageVendorEyeState = UpscalingContracts::SubmitStageVendorEyeState;
#include "vr_submit_source_owner.h"
#include "vr_paired_submit_owner.h"
};

#include "vr_submit_source_lifetime.h"
#include "vr_submit_source_capture.h"
#include "vr_paired_submit_publication.h"
#include "vr_paired_submit_lifetime.h"
