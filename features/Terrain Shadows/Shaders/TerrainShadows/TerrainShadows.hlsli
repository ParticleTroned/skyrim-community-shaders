#ifndef __TERRAIN_SHADOWS_HLSLI__
#define __TERRAIN_SHADOWS_HLSLI__

namespace TerrainShadows
{
	Texture2D<float2> ShadowHeightTexture : register(t60);

	// Lowers shadow heights to hide self-shadowing from the coarse heightmap.
	static const float SelfShadowBias = 1024.0;

	float2 GetTerrainShadowUV(float2 xy)
	{
		return xy * SharedData::terraOccSettings.Scale.xy + SharedData::terraOccSettings.Offset.xy;
	}

	float GetTerrainZ(float norm_z)
	{
		return lerp(SharedData::terraOccSettings.ZRange.x, SharedData::terraOccSettings.ZRange.y, norm_z) - SelfShadowBias;
	}

	float2 GetTerrainZ(float2 norm_z)
	{
		return float2(GetTerrainZ(norm_z.x), GetTerrainZ(norm_z.y));
	}

#if defined(WATER) && defined(VOLUMETRIC_SHADOWS)
	/** @brief Retain one sampled terrain column for several receiver heights. */
	struct ShadowColumn
	{
		bool lit;
		float2 shadowHeight;
		float lowerHeight;
		float transitionHeight;
	};
	/** @brief Sample the column once, preserving the existing height transition. */
	ShadowColumn GetShadowColumn(float2 worldXY, SamplerState samp)
	{
		ShadowColumn column = (ShadowColumn)0;
		column.lit = true;
		if (!SharedData::terraOccSettings.EnableTerrainShadow)
			return column;
		float2 uv = GetTerrainShadowUV(worldXY);
		column.lit = any(uv < 0.0) || any(uv > 1.0);
		if (column.lit)
			return column;
		column.shadowHeight = GetTerrainZ(ShadowHeightTexture.SampleLevel(samp, uv, 0));
		float zBlur = min(SharedData::terraOccSettings.ZBlur, SelfShadowBias);
		column.lowerHeight = column.shadowHeight.y - zBlur;
		column.transitionHeight = column.shadowHeight.x + zBlur - column.lowerHeight;
		return column;
	}
	/** @brief Evaluate visibility at a receiver height within a sampled column. */
	float GetColumnShadow(ShadowColumn column, float worldZ)
	{
		if (column.lit)
			return 1.0;
		if (column.transitionHeight <= 0.0)
			return worldZ >= column.shadowHeight.x ? 1.0 : 0.0;
		return saturate((worldZ - column.lowerHeight) / column.transitionHeight);
	}
#endif

	// Single-point callers keep the direct path to avoid struct overhead without FXC optimization.
	float GetTerrainShadow(const float3 worldPos, SamplerState samp)
	{
		if (!SharedData::terraOccSettings.EnableTerrainShadow)
			return 1.0;
		float2 uv = GetTerrainShadowUV(worldPos.xy);
		if (any(uv < 0.0) || any(uv > 1.0))
			return 1.0;
		float2 shadowHeight = GetTerrainZ(ShadowHeightTexture.SampleLevel(samp, uv, 0));
		// Cap the z blur by the bias so lit flat terrain stays lit.
		float zBlur = min(SharedData::terraOccSettings.ZBlur, SelfShadowBias);
		float lowerHeight = shadowHeight.y - zBlur;
		float transitionHeight = shadowHeight.x + zBlur - lowerHeight;
		if (transitionHeight <= 0.0)
			return worldPos.z >= shadowHeight.x ? 1.0 : 0.0;
		return saturate((worldPos.z - lowerHeight) / transitionHeight);
	}
}

#endif  // __TERRAIN_SHADOWS_HLSLI__
