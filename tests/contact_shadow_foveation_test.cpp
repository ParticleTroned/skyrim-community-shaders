#include "Features/LightLimitFix/ContactShadowFoveation.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>

using uint = std::uint32_t;
struct uint4
{
	uint x, y, z, w;
};
#include "../features/Light Limit Fix/Shaders/LightLimitFix/ContactShadowFoveation.hlsli"

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	uint4 ShaderRect(const LightLimitFixDetail::ContactShadowRect& rect)
	{
		return { rect.left, rect.top, rect.right, rect.bottom };
	}

	void CheckCoverage()
	{
		using LightLimitFixDetail::BuildContactShadowFoveationBounds;
		std::uint64_t retained = 0, rejected = 0;
		for (const auto size : { std::array{ 2u, 1u }, std::array{ 63u, 35u }, std::array{ 2001u, 997u }, std::array{ 4096u, 2048u } }) {
			const uint columns = (size[0] / 2 + 63) / 64, rows = (size[1] + 63) / 64;
			for (float scale : { .25f, .5f, .8f, .999f, 1.0f })
				for (float feather : { 0.0f, 1e-8f, 5e-5f, .05f, .1f })
					for (float horizontal : { 1.0f, 2.0f })
						for (float offset : { -.3f, 0.0f, .3f }) {
							const std::array<std::array<float, 2>, 2> offsets{ std::array{ offset, -.1f }, std::array{ -offset, .15f } };
							const auto bounds = BuildContactShadowFoveationBounds(size[0], size[1], columns, rows, scale, feather, horizontal, offsets);
							const auto needs = [&](uint x, uint y) {
								return !bounds.enabled || ContactShadowClusterHasReceivers(x, y, columns, rows, ShaderRect(bounds.eyes[0]), ShaderRect(bounds.eyes[1]));
							};
							Require(needs(columns / 2, rows / 2), "First-person remapping lost its shared center cluster");
							for (uint y = 0; y < rows; ++y)
								for (uint x = 0; x < columns; ++x) {
									if (needs(x, y)) {
										++retained;
										continue;
									}
									++rejected;
									// The closest point bounds all receiver positions in this normalized cluster tile.
									for (const auto& eye : offsets) {
										const float nearestX = std::clamp(.5f + eye[0], float(x) / columns, float(x + 1) / columns);
										const float nearestY = std::clamp(.5f + eye[1], float(y) / rows, float(y + 1) / rows);
										const float shaderFeather = feather > 0.0f ? std::max(feather, FoveatedCommon::kMinimumFeather) : 0.0f;
										const float support = 1.0f + shaderFeather / (scale * .5f);
										Require(FoveatedCommon::MaskDistanceUV(nearestX, nearestY, scale, horizontal, eye[0], eye[1]) > support,
											"A cluster with a possible receiver in either eye was rejected");
									}
								}
						}
		}
		Require(retained && rejected, "Coverage fixtures did not exercise retained and rejected candidates");
		std::cout << "Contact candidate coverage: " << retained << " retained, " << rejected << " safely rejected synthetic clusters\n";
	}

	void CheckTinyFeather()
	{
		constexpr uint columns = 116, rows = 250, x = 39, y = 225;
		constexpr float scale = .2786054313f, horizontal = 1.408917308f, feather = 3.552110911e-6f;
		const std::array<std::array<float, 2>, 2> offsets{
			std::array{ -.1589854658f, .2606236935f }, std::array{ -.1803703606f, .02642679214f }
		};
		const float uvX = 2527.5f / 7411.0f, uvY = 14345.5f / 15939.0f;
		Require(uint(uvX * columns) == x && uint(uvY * rows) == y, "Small-feather receiver must belong to the tested cluster");
		const float distance = FoveatedCommon::MaskDistanceUV(uvX, uvY, scale, horizontal, offsets[0][0], offsets[0][1]);
		const float edge = 1.0f + FoveatedCommon::kMinimumFeather / (scale * .5f);
		const float t = std::clamp((distance - 1.0f) / (edge - 1.0f), 0.0f, 1.0f);
		Require(1.0f - t * t * (3.0f - 2.0f * t) > 1e-4f, "Small-feather receiver must pass the shader's detail threshold");
		const auto bounds = LightLimitFixDetail::BuildContactShadowFoveationBounds(
			14822, 15939, columns, rows, scale, feather, horizontal, offsets);
		Require(!bounds.enabled || ContactShadowClusterHasReceivers(x, y, columns, rows, ShaderRect(bounds.eyes[0]), ShaderRect(bounds.eyes[1])),
			"Minimum shader feather support was excluded from contact candidates");
	}

	void CheckFallbacks()
	{
		using LightLimitFixDetail::BuildContactShadowFoveationBounds;
		const auto build = [](float scale, float feather, float horizontal, float offset) {
			return BuildContactShadowFoveationBounds(2000, 1000, 16, 16, scale, feather, horizontal,
				{ std::array{ offset, 0.0f }, std::array{ 0.0f, 0.0f } });
		};
		for (float invalid : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity() }) {
			Require(!build(invalid, 0, 1, 0).enabled && !build(.5f, invalid, 1, 0).enabled &&
						!build(.5f, 0, invalid, 0).enabled && !build(.5f, 0, 1, invalid).enabled,
				"Invalid mask geometry must retain the complete candidate grid");
		}
		Require(!build(1, 0, 1, 0).enabled && !build(.5f, 100, 1, 0).enabled,
			"Full or invalid feather coverage must bypass pruning");
		for (const auto size : { std::array{ 0u, 100u }, std::array{ 1u, 100u }, std::array{ 2000u, 0u }, std::array{ ~0u, ~0u } })
			Require(!BuildContactShadowFoveationBounds(size[0], size[1], 16, 16, .5f, 0, 1, {}).enabled,
				"Invalid viewport dimensions must retain full coverage");
	}
}

int main()
{
	try {
		CheckCoverage();
		CheckTinyFeather();
		CheckFallbacks();
		std::cout << "PASS: both-eye contact candidate support, normalized cluster mapping and conservative fallback\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
