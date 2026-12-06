#ifndef SCREEN_SPACE_AO
#define SCREEN_SPACE_AO

namespace ScreenSpaceAO
{

	float CullFade(float depth, float cullDistance)
	{
#ifdef VR
		if (cullDistance <= 0.0)
			return 1.0;
		float fadeBand = clamp(cullDistance * 0.2, 200.0, 1200.0);
		return 1.0 - smoothstep(cullDistance - fadeBand, cullDistance, depth);
#else
		return 1.0;
#endif
	}

	// History stays linear and unfaded; distance and contrast apply once at consumption.
	float Visibility(float occlusion, float depth, float power, float fadeStart, float fadeScale, float cullDistance)
	{
		if (power <= 0.0 || occlusion <= 0.0)
			return 1.0;
		float depthFade = saturate((depth - fadeStart) * fadeScale);
		float linearAo = saturate(occlusion) * (1.0 - depthFade);
		float visibility = linearAo >= 1.0 ? 0.0 : (power == 1.0 ? 1.0 - linearAo : pow(max(1.0 - linearAo, 1e-6), power));
		return 1.0 - (1.0 - visibility) * CullFade(depth, cullDistance);
	}

}

#endif
