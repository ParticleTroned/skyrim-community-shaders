#ifndef LIGHT_LIMIT_FIX_CONTACT_SHADOW_FOVEATION_HLSLI
#define LIGHT_LIMIT_FIX_CONTACT_SHADOW_FOVEATION_HLSLI

bool ContactShadowClusterHasReceivers(uint x, uint y, uint columns, uint rows, uint4 left, uint4 right)
{
	// First-person lighting maps every receiver to the center cluster.
	return (x == columns / 2 && y == rows / 2) ||
	       (x >= left.x && x < left.z && y >= left.y && y < left.w) ||
	       (x >= right.x && x < right.z && y >= right.y && y < right.w);
}

#endif
