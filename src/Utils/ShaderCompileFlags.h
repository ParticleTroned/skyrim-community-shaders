#pragma once

#include <cstdint>
#include <string_view>

namespace Util::ShaderCompileFlags
{
	// Independent of engine headers; callers verify these bits against D3DCompile.
	namespace Flags
	{
		constexpr std::uint32_t kDebug = 1u << 0;
		constexpr std::uint32_t kSkipValidation = 1u << 1;
		constexpr std::uint32_t kSkipOptimization = 1u << 2;
		constexpr std::uint32_t kPartialPrecision = 1u << 5;
		constexpr std::uint32_t kAvoidFlowControl = 1u << 9;
		constexpr std::uint32_t kEnableStrictness = 1u << 11;
		constexpr std::uint32_t kOptimizationLevel3 = 1u << 15;
	}

	/** Select the Lighting policy without overriding developer or precision controls. */
	[[nodiscard]] constexpr bool SkipsOptimization(bool a_lightingPixel, bool a_debugCompile,
		bool a_partialPrecision, bool a_avoidFlowControl)
	{
		return a_lightingPixel && !a_debugCompile && !a_partialPrecision && !a_avoidFlowControl;
	}

	/** Resolve engine shader flags from one captured configuration. */
	[[nodiscard]] constexpr std::uint32_t Resolve(bool a_lightingPixel, bool a_developerMode,
		bool a_debugInfo, bool a_partialPrecision, bool a_avoidFlowControl, bool a_useDiskCache)
	{
		auto flags = a_developerMode ? Flags::kDebug : Flags::kEnableStrictness | Flags::kOptimizationLevel3;
		if (a_debugInfo)
			flags |= Flags::kDebug;
		if (a_partialPrecision)
			flags |= Flags::kPartialPrecision;
		if (a_avoidFlowControl)
			flags |= Flags::kAvoidFlowControl;
		if (SkipsOptimization(a_lightingPixel, a_developerMode || a_debugInfo, a_partialPrecision, a_avoidFlowControl))
			flags = (flags & ~Flags::kOptimizationLevel3) | Flags::kSkipOptimization;
		if (a_useDiskCache)
			flags |= Flags::kSkipValidation;
		return flags;
	}

	/** Invalidate changed optimization policies while retaining unaffected cache identities. */
	[[nodiscard]] constexpr std::string_view DigestTag(std::uint32_t a_flags)
	{
		return (a_flags & Flags::kSkipOptimization) ? "opt=skip;" : "";
	}
}
