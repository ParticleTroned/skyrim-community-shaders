#pragma once

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <memory>
#	include <string_view>
#	include <nlohmann/json_fwd.hpp>

/// A copied scope keeps one diagnostic operation alive across asynchronous handoffs.
class WaterLoadWatchdog
{
public:
	WaterLoadWatchdog(std::string_view stage, std::string_view detail) noexcept;
	/// Publish a copied stage description; diagnostics never retain engine pointers.
	void SetStep(std::string_view stage, std::string_view detail) const noexcept;
	/// Read copied operation status without waiting for the game or renderer thread.
	static nlohmann::json GetStatus();
	static nlohmann::json Schema();

private:
	struct Lease;
	std::shared_ptr<Lease> lease;
};

#	define CS_WATER_LOAD_SCOPE(name, stage, detail) const WaterLoadWatchdog name(stage, detail)
#	define CS_WATER_LOAD_STEP(name, stage, detail) name.SetStep(stage, detail)
#	define CS_WATER_LOAD_CAPTURE(name) , name
#else
#	define CS_WATER_LOAD_SCOPE(name, stage, detail)
#	define CS_WATER_LOAD_STEP(name, stage, detail)
#	define CS_WATER_LOAD_CAPTURE(name)
#endif
