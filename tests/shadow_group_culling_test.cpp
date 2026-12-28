#include "Features/FoveatedCommon.h"
#include "Features/ScreenSpaceShadows/bend_sss_cpu.h"

#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>

namespace ShadowShaderTest
{
	struct float2;
	struct int2
	{
		int x, y;
		int2(int value = 0) : x(value), y(value) {}
		int2(int a_x, int a_y) : x(a_x), y(a_y) {}
		explicit int2(float2 value);
	};
	struct float2
	{
		float x, y;
		float2(float value = 0) : x(value), y(value) {}
		float2(float a_x, float a_y) : x(a_x), y(a_y) {}
		explicit float2(int2 value) : x(static_cast<float>(value.x)), y(static_cast<float>(value.y)) {}
	};
	int2::int2(float2 value) : x(static_cast<int>(value.x)), y(static_cast<int>(value.y)) {}
	struct bool2 { bool x, y; };
	struct int3 { int x; int2 yz; };
	struct float4 { float2 xy; float z, w; };
	using uint = unsigned;
	using SSS_COORD = float;
	using SSS_COORD2 = float2;
	int2 operator+(int2 a, int2 b) { return { a.x + b.x, a.y + b.y }; }
	int2 operator-(int2 a, int2 b) { return { a.x - b.x, a.y - b.y }; }
	int2 operator*(int2 a, int b) { return { a.x * b, a.y * b }; }
	bool2 operator>(int2 a, int2 b) { return { a.x > b.x, a.y > b.y }; }
	float2 operator+(float2 a, float2 b) { return { a.x + b.x, a.y + b.y }; }
	float2 operator-(float2 a, float2 b) { return { a.x - b.x, a.y - b.y }; }
	float2 operator*(float2 a, float2 b) { return { a.x * b.x, a.y * b.y }; }
	float2 operator/(float2 a, float2 b) { return { a.x / b.x, a.y / b.y }; }
	float dot(float2 a, float2 b) { return a.x * b.x + a.y * b.y; }
	float min(float a, float b) { return std::min(a, b); }
	float max(float a, float b) { return std::max(a, b); }
	int min(int a, int b) { return std::min(a, b); }
	uint min(uint a, uint b) { return std::min(a, b); }
	int max(int a, int b) { return std::max(a, b); }
	int2 min(int2 a, int2 b) { return { min(a.x, b.x), min(a.y, b.y) }; }
	int2 max(int2 a, int2 b) { return { max(a.x, b.x), max(a.y, b.y) }; }
	float2 max(float2 a, float2 b) { return { max(a.x, b.x), max(a.y, b.y) }; }
	float clamp(float value, float low, float high) { return std::clamp(value, low, high); }
	float2 clamp(float2 value, float2 low, float2 high) { return { clamp(value.x, low.x, high.x), clamp(value.y, low.y, high.y) }; }
	float2 saturate(float2 value) { return clamp(value, float2(0), float2(1)); }
	float2 abs(float2 value) { return { std::abs(value.x), std::abs(value.y) }; }
	float2 floor(float2 value) { return { std::floor(value.x), std::floor(value.y) }; }
	float2 round(float2 value) { return { std::round(value.x), std::round(value.y) }; }
	float2 lerp(float2 a, float2 b, float t) { return a + (b - a) * t; }
	int sign(int value) { return (value > 0) - (value < 0); }
	int2 sign(int2 value) { return { sign(value.x), sign(value.y) }; }
	bool any(bool2 value) { return value.x || value.y; }
	float smoothstep(float low, float high, float value)
	{
		const float t = clamp((value - low) / (high - low), 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	}
	using std::abs;
	using std::floor;
	using std::isfinite;
	using std::sqrt;
	struct ShaderScalar
	{
		float value;
		float2 xx;
		operator float() const { return value; }
	};
	const ShaderScalar minimumFeather{ 1e-4f, { 1e-4f, 1e-4f } };
#define FOVEATED_CENTER_FEATHER_MIN minimumFeather
#include "../package/Shaders/Common/FoveatedMask.hlsli"
#include "../package/Shaders/Common/FoveatedReceiverSupport.hlsli"
#undef FOVEATED_CENTER_FEATHER_MIN

	struct DispatchParameters
	{
		float4 LightCoordinate;
		struct { int2 xy; } WaveOffset;
		float2 InvDepthTextureSize;
		float FoveatedCenterScale, FoveatedCenterFeather, FoveatedCenterHorizontalScale;
		float2 FoveatedCenterOffset;
		bool FoveatedEnabled;
	};

#define VR
#include "shadow_group_culling_under_test.h"
#undef VR
}

namespace
{
	using namespace ShadowShaderTest;
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	struct Lane
	{
		float2 delta, pixel;
		float distance;
		bool majorX, owns;
		int2 texel;
	};
	bool Coordinates(DispatchParameters parameters, int3 group, unsigned lane, Lane& output)
	{
		return ComputeWavefrontExtents(parameters, group, lane, output.delta, output.pixel,
			output.distance, output.majorX, output.texel, output.owns);
	}
	struct Mask
	{
		float scale, feather, horizontal;
		float2 offset;
	};
	struct Counts
	{
		uint64_t groups = 0, rejected = 0, receivers = 0;
	};

	void CheckSourceReadCoverage()
	{
		for (const uint compiled : { 1u, 8u, 48u, 63u, 64u, 65u, 127u, 128u, 129u, 256u, 512u }) {
			const uint staticReads = compiled / WAVE_SIZE + 2u;
			for (uint dynamic = 0; dynamic <= compiled + 1; ++dynamic) {
				const uint expectedReads = std::min(dynamic, compiled) / WAVE_SIZE + 2u;
				for (const uint uploaded : { 0u, 1u, expectedReads - 1u, expectedReads, expectedReads + 1u,
						 staticReads, staticReads + 1u, std::numeric_limits<uint>::max() }) {
					const uint reads = GetShadowReadCount(dynamic, uploaded, compiled);
					Require(reads >= 2 && reads <= staticReads, "Source staging exceeds static storage or omits mandatory blocks");
					if (uploaded == expectedReads)
						Require(reads == expectedReads, "Valid dynamic staging retained unused source blocks");
					if (uploaded < expectedReads || uploaded > staticReads)
						Require(reads == staticReads, "Malformed source count did not retain full staging");
					for (uint lane = 0; lane < WAVE_SIZE; ++lane)
						for (uint sample = 0; sample < compiled; ++sample) {
							if (sample == dynamic)
								break;
							Require(lane + 1u + sample < reads * WAVE_SIZE, "Receiver reads an unstaged source lane");
						}
				}
			}
			Require(GetShadowReadCount(std::numeric_limits<uint>::max(), 0, compiled) == staticReads,
				"Out-of-range sample count did not retain full source coverage");
		}
	}

	void CheckOwnershipBounds()
	{
		for (const int major : { 64, 128, 4096, 10000064 })
			for (const int minor : { -major, -major + 1, -major / 2, -1, 0, 1, major / 2, major - 1, major })
				for (const bool majorX : { false, true })
					for (const int direction : { -1, 1 })
						for (const float2 fraction : { float2{ -.5f, -.5f }, float2{ .49f, -.49f }, float2{} }) {
							const int2 ray = majorX ? int2{ major * direction, minor } : int2{ minor, major * direction };
							const float majorFraction = majorX ? fraction.x : fraction.y;
							const float majorDistance = major + (direction > 0 ? -majorFraction : majorFraction);
							int2 minimum, maximum;
							BendShadow::OwnedTexelBounds(ray, fraction, majorX, majorDistance, WAVE_SIZE - 1, minimum, maximum);
							for (int step = 0; step < WAVE_SIZE; ++step) {
								int2 owned;
								if (BendShadow::FindOwnedTexel(ray, fraction, majorX, static_cast<float>(step),
										majorDistance - step, majorDistance, owned))
									Require(owned.x >= minimum.x && owned.x <= maximum.x && owned.y >= minimum.y && owned.y <= maximum.y,
										"Group bounds omit an actual owned receiver");
								}
							}
	}

	void CheckDispatch(int2 size, float2 light, float direction, Mask mask, bool cropped, Counts& counts)
	{
		int viewport[2]{ size.x, size.y };
		float projection[4]{ (light.x * 2.0f / size.x - 1.0f) * direction,
			(1.0f - light.y * 2.0f / size.y) * direction, .5f * direction, direction };
		const auto bounds = FoveatedCommon::BuildCenteredDispatchBounds(0, size.x, size.y,
			mask.scale, mask.offset.x, mask.offset.y, mask.feather, mask.horizontal);
		int minimum[2]{ cropped ? bounds.minX : 0, cropped ? bounds.minY : 0 };
		int maximum[2]{ cropped ? bounds.maxX : size.x, cropped ? bounds.maxY : size.y };
		const auto list = Bend::BuildDispatchList(projection, viewport, minimum, maximum);
		DispatchParameters parameters{
			{ { list.LightCoordinate_Shader[0], list.LightCoordinate_Shader[1] }, list.LightCoordinate_Shader[2], list.LightCoordinate_Shader[3] },
			{}, { 1.0f / size.x, 1.0f / size.y }, mask.scale, mask.feather, mask.horizontal, mask.offset, false
		};
		Require(list.DispatchCount > 0 && list.DispatchCount <= 8, "Invalid production dispatch list");
		for (int dispatchIndex = 0; dispatchIndex < list.DispatchCount; ++dispatchIndex) {
			const auto& dispatch = list.Dispatch[dispatchIndex];
			parameters.WaveOffset.xy = { dispatch.WaveOffset_Shader[0], dispatch.WaveOffset_Shader[1] };
			for (int z = 0; z < dispatch.WaveCount[2]; ++z)
				for (int y = 0; y < dispatch.WaveCount[1]; ++y)
					for (int x = 0; x < dispatch.WaveCount[0]; ++x) {
						const int3 group{ x, { y, z } };
						bool kept = false;
						for (unsigned lane = 0; lane < WAVE_SIZE; ++lane) {
							Lane baseline{}, optimized{};
							parameters.FoveatedEnabled = false;
							Require(Coordinates(parameters, group, lane, baseline), "Unmasked or stereo path rejected a group");
							parameters.FoveatedEnabled = true;
							const bool laneKept = Coordinates(parameters, group, lane, optimized);
							if (lane == 0)
								kept = laneKept;
							Require(laneKept == kept, "Group rejection diverged across lanes");
							if (kept) {
								Require(baseline.delta.x == optimized.delta.x && baseline.delta.y == optimized.delta.y &&
										baseline.pixel.x == optimized.pixel.x && baseline.pixel.y == optimized.pixel.y &&
										baseline.distance == optimized.distance && baseline.majorX == optimized.majorX &&
										baseline.owns == optimized.owns && baseline.texel.x == optimized.texel.x && baseline.texel.y == optimized.texel.y,
									"Retained group changed a lane's sampling or ownership");
							}
							if (!baseline.owns || baseline.texel.x < 0 || baseline.texel.y < 0 || baseline.texel.x >= size.x || baseline.texel.y >= size.y)
								continue;
							const auto uv = saturate((float2(baseline.texel) + .5f) * parameters.InvDepthTextureSize);
							const bool receiver = !(FoveatedComputeCenterBlendWeight(uv, mask.scale, mask.feather, mask.horizontal, mask.offset) <= 0.0f);
							Require(!receiver || kept, "Culled group owns a receiver inside the retained FOV");
							counts.receivers += receiver;
						}
						++counts.groups;
						counts.rejected += !kept;
					}
		}
	}
}

int main()
{
	try {
		CheckSourceReadCoverage();
		CheckOwnershipBounds();
		Counts fullCounts, croppedCounts;
		for (const int2 size : { int2{ 63, 65 }, int2{ 129, 127 }, int2{ 256, 256 }, int2{ 511, 399 } })
			for (const float2 light : { float2{ -.75f, -.25f }, float2{ size.x * .5f, size.y * .5f },
					 float2{ size.x * 1.25f, size.y * -.5f }, float2{ size.x * -.5f, size.y * 1.25f },
					 float2{ size.x * 1.25f, size.y * 1.25f } })
				for (const float direction : { -1.0f, 1.0f })
					for (const Mask mask : { Mask{ .25f, 0, 1, {} }, Mask{ .65f, 0, 1, {} },
							 Mask{ .8f, 0, 1.6f, { -.12f, .03f } }, Mask{ .95f, 0, 2, { .3f, -.3f } },
							 Mask{ .5f, .05f, 1.2f, { .1f, -.1f } } })
						for (const bool cropped : { false, true })
							CheckDispatch(size, light, direction, mask, cropped, cropped ? croppedCounts : fullCounts);
		for (const float direction : { -1.0f, 1.0f })
			CheckDispatch({ 1000, 999 }, { -100000.25f, 200000.25f }, direction,
				{ .8f, 0, 1.4f, { -.12f, .03f } }, true, croppedCounts);
		Require(fullCounts.rejected > 0 && fullCounts.receivers > 0 && croppedCounts.rejected > 0 && croppedCounts.receivers > 0,
			"Coverage cases did not exercise useful rejection");
		DispatchParameters degenerate{};
		Require(FoveatedGroupHasReceivers(degenerate, {}, {}, false, 0.0f) &&
				FoveatedGroupHasReceivers(degenerate, {}, {}, false, std::numeric_limits<float>::quiet_NaN()),
			"Indeterminate group geometry must retain the original work");
		for (const auto& [label, counts] : { std::pair{ "Full rectangle", fullCounts }, std::pair{ "Fitted rectangle", croppedCounts } })
			std::cout << label << ": checked " << counts.groups << " groups and " << counts.receivers
					  << " retained receivers; safely rejected " << counts.rejected << " groups\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
	return 0;
}
