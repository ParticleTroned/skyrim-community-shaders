#pragma once

#include "VRSubmitTemporalSnapshot.h"

namespace UpscalingContracts
{
	/** Camera values and retained textures share one producer snapshot lifetime. */
	template <class Camera, class TextureOwner>
	struct SubmitTemporalInputs
	{
		VRSubmitTemporalSnapshot::Snapshot<Camera> snapshot;
		TextureOwner depth;
		TextureOwner motion;
	};

	/** Retains the current eye's inputs until its submit consumers have completed. */
	template <class TextureOwner>
	struct SubmitStageCurrentEyeSourceOwners
	{
		TextureOwner color;
		TextureOwner depth;
		TextureOwner motionVectors;
	};
}
