#pragma once

class Texture2D;

namespace UpscalingContracts
{
	/** Borrowed resources allow dispatch without transferring CPU wrapper mutation authority. */
	struct VendorEye
	{
		const Texture2D* colorIn;
		const Texture2D* colorOut;
		const Texture2D* depth;
		const Texture2D* linearDepth;
		const Texture2D* motionVectors;
		const Texture2D* reactiveMask;
		const Texture2D* transparencyMask;
	};
}
