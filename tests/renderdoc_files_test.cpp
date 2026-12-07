#include "Diagnostics/RenderDocFiles.h"
#include "Features/ScreenshotStorageSecurity.h"

#include <Windows.h>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <stdexcept>

namespace
{
	namespace Files = CSX::Diagnostics::RenderDocFiles;
	void Check(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	template <class Action>
	void Rejected(Action action)
	{
		bool rejected = false;
		try {
			action();
		} catch (const std::exception&) {
			rejected = true;
		}
		Check(rejected, "Unsafe file operation was accepted");
	}
	void Write(const std::filesystem::path& path, const char* text)
	{
		std::ofstream file(path, std::ios::binary);
		file << text;
		file.close();
		Check(!file.fail(), "Could not write fixture");
	}
}

int main()
{
	const auto temporary = std::filesystem::absolute(std::filesystem::temp_directory_path());
	const auto root = temporary / ("csx-renderdoc-files-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
	Check(root.parent_path() == temporary && std::filesystem::create_directory(root), "Fixture must own a fresh temporary directory");
	try {
		const auto captures = root / "Captures";
		Files::Store store;
		Check(store.Refresh(captures, "missing").captures.empty() && !std::filesystem::exists(captures), "Listing must not create storage");
		std::filesystem::create_directory(captures);
		const auto file = captures / "one.rdc";
		Write(file, "first");
		Write(captures / "unrelated.txt", "keep");
		Check(store.Refresh(captures, "first").captures.size() == 1, "Only capture names should be listed");
		Rejected([&] { store.Delete(captures, "first", 0, false, false); });
		Rejected([&] { store.Delete(captures, "first", 0, true, true); });
		Rejected([&] { store.Delete(captures, "wrong", 0, true, false); });
		Rejected([&] { store.Delete(captures, "first", 1, true, false); });
		Rejected([&] { store.Delete(root, "first", 0, true, false); });
		Write(file, "changed capture bytes");
		Rejected([&] { store.Delete(captures, "first", 0, true, false); });
		Check(std::filesystem::exists(file), "Changed captures must be retained");
		store.Refresh(captures, "replacement-test");
		const auto timestamp = std::filesystem::last_write_time(file);
		std::filesystem::rename(file, captures / "one.saved");
		Write(file, "changed capture bytes");
		std::filesystem::last_write_time(file, timestamp);
		Rejected([&] { store.Delete(captures, "replacement-test", 0, true, false); });
		store.Refresh(captures, "second");
		Rejected([&] { store.Delete(captures, "first", 0, true, false); });
		Check(store.Delete(captures, "second", 0, true, false) && !std::filesystem::exists(file), "Confirmed unchanged capture must be removed");
		Write(file, "replacement");
		Check(!store.Delete(captures, "second", 0, true, false) && std::filesystem::exists(file), "Replay must never delete a replacement");
		Check(std::filesystem::exists(captures / "unrelated.txt"), "Unrelated files must survive");
		std::filesystem::create_directory(captures / "directory.rdc");
		std::filesystem::create_hard_link(file, captures / "linked.rdc");
		const auto& invalid = store.Refresh(captures, "invalid");
		for (std::size_t i = 0; i < invalid.captures.size(); ++i) {
			Check(invalid.captures[i].revision.empty() && !invalid.captures[i].error.empty(), "Directories and hard links must be reported as unavailable");
			Rejected([&] { store.Delete(captures, "invalid", i, true, false); });
		}
		const auto lease = CSX::ScreenshotStorage::DirectoryLease::OpenManagedDirectory(captures);
		Rejected([&] { lease->RemoveUnchangedChild(root / "outside.rdc", "invalid"); });
		const auto symlink = root / "redirected";
		if (CreateSymbolicLinkW(symlink.c_str(), captures.c_str(), SYMBOLIC_LINK_FLAG_DIRECTORY | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
			Rejected([&] { CSX::ScreenshotStorage::DirectoryLease::OpenManagedDirectory(symlink); });
		} else {
			const auto error = GetLastError();
			if (error != ERROR_PRIVILEGE_NOT_HELD)
				throw std::runtime_error("Could not create reparse fixture");
			std::puts("SKIPPED: symlink rejection fixture requires Windows symlink permission");
		}
	} catch (...) {
		std::filesystem::remove_all(root);
		throw;
	}
	std::filesystem::remove_all(root);
	return 0;
}
