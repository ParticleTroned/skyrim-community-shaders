#pragma once

#ifdef DEVBENCH_BRIDGE_ENABLED

#	include <chrono>
#	include <cstddef>
#	include <cstdint>
#	include <filesystem>
#	include <string>
#	include <string_view>
#	include <vector>

namespace CSX::Diagnostics::RenderDocFiles
{
	inline constexpr std::size_t MaxDirectoryEntries = 4096;
	inline constexpr std::size_t MaxCaptures = 1024;
	inline constexpr std::size_t MaxPageSize = 128;

	struct Capture
	{
		std::filesystem::path path;
		std::string name;
		std::string revision;
		std::uint64_t bytes = 0;
		std::string error;
		bool deletionAccepted = false;
	};

	struct Listing
	{
		std::string id;
		std::filesystem::path directory;
		std::vector<Capture> captures;
		std::size_t scanned = 0;
	};

	/** @brief One bounded, five-minute listing; callers serialize access on the runtime main thread. */
	class Store
	{
	public:
		/** @brief Inspect existing captures without reading their contents or creating storage. */
		const Listing& Refresh(const std::filesystem::path& directory, std::string id);
		/** @brief Access a matching unexpired listing, including its deletion receipts. */
		const Listing& Get(std::string_view id) const;
		/** @brief Delete only the confirmed listed revision; repeated accepted deletion returns false. */
		bool Delete(const std::filesystem::path& directory, std::string_view id, std::size_t index, bool confirm, bool captureBusy);

	private:
		Listing listing;
		std::chrono::steady_clock::time_point created{};
	};

	/** @brief Register the developer-only list/page/delete interface when its host is ready. */
	void InstallDevBench();
}

#endif
