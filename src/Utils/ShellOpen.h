#pragma once

#include <filesystem>
#include <future>
#include <optional>
#include <string>
#include <thread>

namespace Util
{
	/** One owned file/folder launch at a time. Call Start/Poll/Pending from one owner thread. */
	class ShellOpenRequest
	{
	public:
		/** Queues an absolute file/folder path without waiting for the shell; optionally creates the folder. */
		bool Start(std::filesystem::path path, std::string& error, bool createDirectory = false);
		/** Consumes a completed result; an empty string means Windows accepted the handoff. */
		std::optional<std::string> Poll();
		bool Pending() const noexcept { return completion.valid(); }

	private:
		std::future<std::string> completion;
		std::jthread worker;
	};
}
