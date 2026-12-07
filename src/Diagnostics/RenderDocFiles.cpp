#include "Diagnostics/RenderDocFiles.h"

#ifdef DEVBENCH_BRIDGE_ENABLED

#	include "Features/ScreenshotStorageSecurity.h"

#	include <algorithm>
#	include <cwchar>
#	include <stdexcept>
#	include <utility>

namespace CSX::Diagnostics::RenderDocFiles
{
	const Listing& Store::Refresh(const std::filesystem::path& directory, std::string id)
	{
		if (id.empty() || id == listing.id)
			throw std::invalid_argument("listing identity must be fresh");
		Listing next{ .id = std::move(id), .directory = std::filesystem::absolute(directory).lexically_normal() };
		std::error_code error;
		const bool exists = std::filesystem::exists(next.directory, error);
		if (error)
			throw std::filesystem::filesystem_error("cannot inspect capture directory", next.directory, error);
		if (exists) {
			const auto lease = ScreenshotStorage::DirectoryLease::OpenManagedDirectory(next.directory);
			for (const auto& entry : std::filesystem::directory_iterator(lease->Path())) {
				if (++next.scanned > MaxDirectoryEntries)
					throw std::length_error("capture directory exceeds the 4096-entry scan limit");
				if (_wcsicmp(entry.path().extension().c_str(), L".rdc") != 0)
					continue;
				if (next.captures.size() == MaxCaptures)
					throw std::length_error("capture directory exceeds the 1024-capture listing limit");
				const auto name = entry.path().filename().u8string();
				Capture capture{ .path = entry.path(), .name = std::string(name.begin(), name.end()) };
				try {
					lease->VerifyDirectChild(capture.path);
					const auto revision = ScreenshotStorage::CommittedFile::Open(capture.path).Revision();
					capture.revision = revision.identity;
					capture.bytes = revision.bytes;
				} catch (const std::runtime_error& failure) {
					capture.error = failure.what();
				}
				next.captures.push_back(std::move(capture));
			}
			lease->Verify();
		}
		std::ranges::sort(next.captures, {}, &Capture::name);
		listing = std::move(next);
		created = std::chrono::steady_clock::now();
		return listing;
	}

	const Listing& Store::Get(std::string_view id) const
	{
		if (listing.id.empty() || listing.id != id || std::chrono::steady_clock::now() - created > std::chrono::minutes(5))
			throw std::invalid_argument("listing is missing, replaced or expired; list captures again");
		return listing;
	}

	bool Store::Delete(const std::filesystem::path& directory, std::string_view id, std::size_t index, bool confirm, bool captureBusy)
	{
		Get(id);
		if (!confirm)
			throw std::invalid_argument("delete requires confirm=true");
		if (index >= listing.captures.size())
			throw std::invalid_argument("capture index is outside the listing");
		if (std::filesystem::absolute(directory).lexically_normal() != listing.directory)
			throw std::invalid_argument("managed capture directory changed; list captures again");
		auto& capture = listing.captures[index];
		if (capture.deletionAccepted)
			return false;
		if (captureBusy)
			throw std::runtime_error("capture is active or stereo captures are queued; retry after capture completes");
		if (capture.revision.empty())
			throw std::runtime_error("listed file could not be verified: " + capture.error);
		const auto lease = ScreenshotStorage::DirectoryLease::OpenManagedDirectory(listing.directory);
		lease->RemoveUnchangedChild(capture.path, capture.revision);
		capture.deletionAccepted = true;
		return true;
	}
}

#endif
