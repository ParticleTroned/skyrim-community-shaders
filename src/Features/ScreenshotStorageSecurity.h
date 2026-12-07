#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace CSX::ScreenshotStorage
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	struct FileRevision
	{
		std::string identity;
		std::uint64_t bytes = 0;
	};
#endif
#ifdef CSX_SCREENSHOT_STORAGE_TESTING
	using DirectoryCreationTestHook = void (*)(const std::filesystem::path&);
	void SetDirectoryCreationTestHook(DirectoryCreationTestHook a_hook) noexcept;
	void SetDestinationOpeningTestHook(DirectoryCreationTestHook a_hook) noexcept;
	enum class CommittedWritePhase
	{
		BeforeWrite,
		BeforeFlush,
		BeforeRename,
		AfterRename,
		BeforeDescribe,
		BeforeCleanup
	};
	using CommittedWriteTestHook = void (*)(CommittedWritePhase, void*);
	void SetCommittedWriteTestHook(CommittedWriteTestHook a_hook) noexcept;
#endif

	struct CommittedArtifact
	{
		std::uint64_t bytes = 0;
		std::string sha256;
	};

	/** Holds a committed regular file stable while its size and digest are read. */
	class CommittedFile final
	{
	public:
		static CommittedFile Open(const std::filesystem::path& a_path);
		static CommittedArtifact WriteAtomically(
			const std::filesystem::path& a_temporaryPath,
			const std::filesystem::path& a_destination,
			const void* a_data,
			std::size_t a_size,
			bool a_replaceExisting);

		CommittedFile(CommittedFile&& a_other) noexcept;
		CommittedFile& operator=(CommittedFile&& a_other) noexcept;
		~CommittedFile();

		CommittedFile(const CommittedFile&) = delete;
		CommittedFile& operator=(const CommittedFile&) = delete;

		CommittedArtifact Describe() const;
#ifdef DEVBENCH_BRIDGE_ENABLED
		/** @brief Describe file identity, size and timestamps without reading capture contents. */
		FileRevision Revision() const;
#endif

	private:
		explicit CommittedFile(void* a_handle, std::filesystem::path a_path);
		static CommittedArtifact DescribeHandle(void* a_handle);
		void Release() noexcept;

		void* handle = nullptr;
		std::filesystem::path path;
	};

	/**
	 * Holds a capture output directory and prevents its path from
	 * being renamed or replaced until all frame and manifest writes finish.
	 */
	class DirectoryLease final
	{
	public:
		/** Restricted destinations traverse from a retained root without reparse points. */
		static std::shared_ptr<DirectoryLease> CreateExclusive(
			const std::filesystem::path& a_destination,
			std::string_view a_requestId,
			const std::filesystem::path& a_approvedRoot = {});
#ifdef DEVBENCH_BRIDGE_ENABLED
		/** Hold a host-selected directory without following a reparse point at its leaf. */
		static std::shared_ptr<DirectoryLease> OpenOutputDirectory(const std::filesystem::path& a_directory);
		/** @brief Open existing storage and retain every ancestor; reject reparse points without creating directories. */
		static std::shared_ptr<DirectoryLease> OpenManagedDirectory(const std::filesystem::path& a_directory);
		/** @brief Mark one unchanged regular child for deletion through its locked handle; never recurse. */
		void RemoveUnchangedChild(const std::filesystem::path& a_path, std::string_view a_revision) const;
#endif

		~DirectoryLease();

		DirectoryLease(const DirectoryLease&) = delete;
		DirectoryLease& operator=(const DirectoryLease&) = delete;

		const std::filesystem::path& Path() const noexcept { return path; }
		/** Return the parent path obtained from the retained directory handle. */
		const std::filesystem::path& Destination() const noexcept { return destination; }
		void Verify() const;
		void VerifyDirectChild(const std::filesystem::path& a_path) const;

	private:
		DirectoryLease(
			void* a_destinationHandle,
			void* a_directoryHandle,
			std::filesystem::path a_destination,
			std::filesystem::path a_path,
			std::string a_destinationIdentity,
			std::string a_directoryIdentity);

		void* destinationHandle = nullptr;
		void* directoryHandle = nullptr;
		std::filesystem::path destination;
		std::filesystem::path path;
		std::string destinationIdentity;
		std::string directoryIdentity;
		std::vector<void*> protectedAncestors;
	};
}
