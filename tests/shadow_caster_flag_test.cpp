#include <atomic>
#include <cstdint>
#include <iostream>
#include <stdexcept>

namespace RE
{
	struct BSShaderProperty
	{
		enum class EShaderPropertyFlag : std::uint64_t
		{
			kCastShadows = 1ull << 9
		};
		struct RenderPassArray
		{
			unsigned bookkeeping = 0;
		};
		struct Flags
		{
			std::uint64_t value = 0;
			unsigned reads = 0;
			bool any(EShaderPropertyFlag flag)
			{
				++reads;
				return (value & static_cast<std::uint64_t>(flag)) != 0;
			}
		} flags;
	};
	struct BSLightingShaderProperty : BSShaderProperty
	{};
	struct BSGeometry
	{};
	struct BSShaderAccumulator
	{
		enum class RENDER_MODE : std::uint32_t
		{
			kShadowMapPlain = 0x0D,
			kShadowMapClamped = 0x0E,
			kShadowMapPb = 0x0F
		};
	};
}

namespace
{
	std::atomic_bool active{ false };
#ifdef DEVBENCH_BRIDGE_ENABLED
	std::atomic_uint64_t suppressedReturns{ 0 };
#endif
#include "shadow_caster_flag_under_test.h"

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	RE::BSLightingShaderProperty* expectedProperty = nullptr;
	RE::BSGeometry geometry;
	RE::BSShaderAccumulator accumulator;
	RE::BSShaderProperty::RenderPassArray passes;
	RE::BSShaderProperty::RenderPassArray* nativeResult = nullptr;
	std::uint32_t expectedMode = 0;
	unsigned calls = 0;
	bool nativeSetsCastFlag = false;

	RE::BSShaderProperty::RenderPassArray* Native(RE::BSLightingShaderProperty* property, RE::BSGeometry* inputGeometry,
		std::uint32_t mode, RE::BSShaderAccumulator* inputAccumulator)
	{
		Require(property == expectedProperty && inputGeometry == &geometry && mode == expectedMode && inputAccumulator == &accumulator,
			"Native arguments changed");
		++calls;
		++passes.bookkeeping;
		if (nativeSetsCastFlag && property)
			property->flags.value |= 1ull << 9;
		return nativeResult;
	}
}

int main()
{
	try {
		GetShadowPasses::func = Native;
		unsigned cases = 0;
		unsigned suppressed = 0;
		for (expectedMode = 0; expectedMode < 64; ++expectedMode) {
			for (unsigned conditions = 0; conditions < 64; ++conditions) {
				RE::BSLightingShaderProperty property;
				property.flags.value = ((conditions & 1) ? 1ull << 9 : 0) | ((conditions & 2) ? 1ull << 8 : 0);
				expectedProperty = (conditions & 4) ? &property : nullptr;
				nativeResult = (conditions & 8) ? &passes : nullptr;
				active = (conditions & 16) != 0;
				nativeSetsCastFlag = (conditions & 32) != 0;
				calls = passes.bookkeeping = 0;
				const auto result = GetShadowPasses::thunk(expectedProperty, &geometry, expectedMode, &accumulator);
				const bool map = expectedMode >= 13 && expectedMode <= 15;
				const bool flagRead = nativeResult && map && expectedProperty && active.load();
				const bool reject = flagRead && !(property.flags.value & (1ull << 9));
				Require(result == (reject ? nullptr : nativeResult), "Unexpected pass-list filtering");
				Require(calls == 1 && passes.bookkeeping == 1, "Native bookkeeping skipped, repeated or cleared");
				Require(property.flags.reads == (flagRead ? 1u : 0u), "Redundant flag access on an ineligible call");
				suppressed += reject ? 1u : 0u;
#ifdef DEVBENCH_BRIDGE_ENABLED
				Require(suppressedReturns.load() == suppressed, "Suppressed-return counter differs from filtering");
#endif
				++cases;
			}
		}
		std::cout << cases << " shadow-caster cases passed; " << suppressed << " returns suppressed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
