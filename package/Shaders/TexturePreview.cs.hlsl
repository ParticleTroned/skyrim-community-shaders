cbuffer Parameters : register(b1)
{
	uint mip;
	uint slice;
	uint channel;
	uint volume;
	float2 displayRange;
	uint2 padding;
};

Texture2D<float4> Image2D : register(t0);
Texture3D<float4> Image3D : register(t1);
RWTexture2D<float4> Output : register(u0);

[numthreads(8, 8, 1)] void main(uint2 tid : SV_DispatchThreadID) {
	uint2 size;
	Output.GetDimensions(size.x, size.y);
	if (any(tid >= size))
		return;
	uint width, height, depth, levels;
	if (volume != 0u)
		Image3D.GetDimensions(mip, width, height, depth, levels);
	else
		Image2D.GetDimensions(mip, width, height, levels);
	uint2 source = min(uint2((float2(tid) + 0.5) * float2(width, height) / float2(size)), uint2(width, height) - 1u);
	float4 value;
	if (volume != 0u)
		value = Image3D.Load(int4(source, slice, mip));
	else
		value = Image2D.Load(int3(source, mip));
	float3 color = channel == 0u ? value.rgb : value[min(channel - 1u, 3u)].xxx;
	color = all(isfinite(color)) ? color : float3(1, 0, 1);
	Output[tid] = float4(saturate((color - displayRange.x) / (displayRange.y - displayRange.x)), 1.0);
}
