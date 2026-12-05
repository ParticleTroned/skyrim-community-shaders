#pragma once

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <cstdint>
#	include <filesystem>
#	include <nlohmann/json_fwd.hpp>
#	include <string_view>

struct ID3D11Device;
struct ID3D11DeviceContext;

/** @brief Plugin integration for NvPerf; graphics access runs on the render thread. */
namespace NvPerf::Host
{
	/// Borrowed current device; captures retain their own owning reference.
	ID3D11Device* Device();
	/// Borrowed current immediate context, not a replacement for a capture's pinned context.
	ID3D11DeviceContext* Context();
	/// Returns the supplied fallback when renderer state is unavailable.
	std::uint64_t FrameCount(std::uint64_t fallback = 0);
	/// Directory for capture exports; empty when logging is unavailable.
	std::filesystem::path CsvPath();
	/// Unique capture export path, or empty when logging is unavailable.
	std::filesystem::path NewCapturePath();
	/// Plugin data directory containing the NvPerf runtime subdirectory.
	std::filesystem::path DataDirectory();
	/// Whether an incompatible graphics capture tool is active.
	bool CaptureToolActive();
	/// Build identity attached to an immutable capture result.
	std::string_view BuildId();
	/// Producer metadata attached to the capture sidecar.
	nlohmann::json Producer();
	/// Host-specific build options reported when the SDK is disabled.
	const char* BuildHint();
}
#endif
