#include "ShadowCasterFlagFix.h"

#include "Utils/VirtualFunctionHook.h"

#include <atomic>
#include <cstdint>
#include <exception>
#include <string>

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <nlohmann/json.hpp>
#	include <stdexcept>
#endif

namespace
{
	bool installationAttempted = false;
	bool installed = false;
	// A published hook must preserve native behavior until installation fully succeeds.
	std::atomic_bool active{ false };
#ifdef DEVBENCH_BRIDGE_ENABLED
	std::atomic_uint64_t suppressedReturns{ 0 };
	std::string installationError = "Not initialized";
#endif

	bool IsShadowMapPass(std::uint32_t a_mode)
	{
		using enum RE::BSShaderAccumulator::RENDER_MODE;
		switch (static_cast<RE::BSShaderAccumulator::RENDER_MODE>(a_mode)) {
		case kShadowMapPlain:
		case kShadowMapClamped:
		case kShadowMapPb:
			return true;
		default:
			return false;
		}
	}

	struct GetShadowPasses
	{
		static RE::BSShaderProperty::RenderPassArray* thunk(RE::BSLightingShaderProperty* a_property, RE::BSGeometry* a_geometry,
			std::uint32_t a_mode, RE::BSShaderAccumulator* a_accumulator)
		{
			// Native pass-pool and per-frame bookkeeping must also run for non-casters.
			auto* passes = func(a_property, a_geometry, a_mode, a_accumulator);
			if (!passes || !IsShadowMapPass(a_mode) || !a_property || !active.load(std::memory_order_relaxed) ||
				a_property->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kCastShadows))
				return passes;
#ifdef DEVBENCH_BRIDGE_ENABLED
			suppressedReturns.fetch_add(1, std::memory_order_relaxed);
#endif
			return nullptr;
		}
		static inline decltype(&thunk) func = nullptr;
	};

	bool Decline(const std::string& a_reason)
	{
		logger::warn("[Shadow Caster Flag] {}; retaining native rendering", a_reason);
#ifdef DEVBENCH_BRIDGE_ENABLED
		installationError = a_reason;
#endif
		return false;
	}
}

bool ShadowCasterFlagFix::TryInstall()
{
	if (installationAttempted)
		return installed;
	installationAttempted = true;
	try {
		const REL::Relocation<std::uintptr_t> table{ RE::VTABLE_BSLightingShaderProperty[0] };
		const auto result = Util::InstallNativeVirtualFunctionHook(table.address(), 0x2B,
			reinterpret_cast<void**>(&GetShadowPasses::func), reinterpret_cast<void*>(&GetShadowPasses::thunk));
		if (result.error != NO_ERROR)
			return Decline("Shadow-pass hook installation failed (" + std::to_string(result.error) + ")");
#ifdef DEVBENCH_BRIDGE_ENABLED
		installationError.clear();
#endif
		installed = true;
		active.store(true, std::memory_order_relaxed);
		return true;
	} catch (const std::exception& error) {
		return Decline(error.what());
	}
}

#ifdef DEVBENCH_BRIDGE_ENABLED
nlohmann::json ShadowCasterFlag::Control(const nlohmann::json& a_args)
{
	for (const auto& [name, value] : a_args.items()) {
		(void)value;
		if (name != "action" && name != "contractMajor" && name != "clientId" && name != "commandId" &&
			name != "expectedBuildId" && name != "shadowCasterFlag")
			throw std::invalid_argument("Unknown shadow_caster_flag argument");
	}
	if (const auto settings = a_args.find("shadowCasterFlag"); settings != a_args.end()) {
		if (!settings->is_object() || settings->size() != 1 || !settings->contains("enabled") || !settings->at("enabled").is_boolean())
			throw std::invalid_argument("shadowCasterFlag requires exactly one boolean enabled field");
		if (!installed)
			throw std::invalid_argument("Shadow caster flag hook is unavailable");
		active.store(settings->at("enabled").get<bool>(), std::memory_order_relaxed);
	}
	return { { "available", installed }, { "enabled", installed && active.load(std::memory_order_relaxed) },
		{ "installationError", installationError }, { "suppressedReturns", suppressedReturns.load(std::memory_order_relaxed) },
		{ "sessionOnly", true } };
}
#endif
