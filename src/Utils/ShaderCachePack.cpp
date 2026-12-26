#include "Utils/ShaderCachePack.h"

#include "Utils/CryptoHash.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <fstream>
#include <limits>
#include <mutex>
#include <nlohmann/json.hpp>
#include <ranges>
#include <stdexcept>
#include <unordered_set>

#ifdef _WIN32
#	include <Windows.h>
#endif

namespace
{
	constexpr std::array<char, 8> kFileMagic{ 'C', 'S', 'X', 'S', 'P', 'K', '1', '\0' };
	constexpr std::array<char, 8> kRecordMagic{ 'C', 'S', 'X', 'R', 'E', 'C', '1', '\0' };
	constexpr std::array<char, 8> kCommitMagic{ 'C', 'S', 'X', 'C', 'M', 'T', '1', '\0' };
	constexpr std::uint32_t kFormatVersion = 1;
	constexpr std::uint64_t kMaximumRecordSize = 512ull * 1024ull * 1024ull;

#pragma pack(push, 1)
	struct FileHeader
	{
		char magic[8];
		std::uint32_t version;
		std::uint32_t lane;
		std::uint64_t generation;
		std::byte packSetId[16];
		std::uint64_t reserved;
		std::byte hash[32];
	};

	struct RecordHeader
	{
		char magic[8];
		std::uint32_t version;
		std::uint32_t reserved;
		std::uint64_t sequence;
		std::uint32_t logicalSize;
		std::uint32_t exactSize;
		std::uint32_t metadataSize;
		std::uint32_t reserved2;
		std::uint64_t bytecodeSize;
		std::byte payloadHash[32];
	};

	struct CommitTrailer
	{
		char magic[8];
		std::uint64_t totalSize;
		std::byte payloadHash[32];
	};
#pragma pack(pop)

	static_assert(sizeof(FileHeader) == 80);
	static_assert(sizeof(RecordHeader) == 80);
	static_assert(sizeof(CommitTrailer) == 48);

	struct RecordLayout
	{
		std::uint64_t payloadSize = 0;
		std::uint64_t totalSize = 0;
		std::uint64_t logicalOffset = 0;
		std::uint64_t exactOffset = 0;
		std::uint64_t metadataOffset = 0;
		std::uint64_t bytecodeOffset = 0;
	};

	void SetError(std::string* a_error, std::string a_value);

	std::mutex g_writerLeaseRegistryMutex;
	std::unordered_set<std::string> g_writerLeaseRegistry;

#ifdef CSX_SHADER_CACHE_PACK_TESTING
	std::atomic<std::uint32_t> g_testFailurePoints{ 0 };

	bool ConsumeTestFailurePoint(Util::ShaderCachePack::TestFailurePoint a_failurePoint)
	{
		const auto mask = static_cast<std::uint32_t>(a_failurePoint);
		return (g_testFailurePoints.fetch_and(~mask) & mask) != 0;
	}
#endif

#ifdef _WIN32
	bool AcquireStablePathGuards(
		std::filesystem::path& a_path,
		std::vector<void*>& a_handles,
		std::string* a_error)
	{
		std::error_code absoluteError;
		const auto absolutePath = std::filesystem::absolute(a_path, absoluteError).lexically_normal();
		if (absoluteError || !absolutePath.has_root_path() || !absolutePath.has_parent_path()) {
			SetError(a_error, std::format(
								  "failed to resolve absolute managed shader pack path '{}' ({})",
								  a_path.string(),
								  absoluteError ? absoluteError.message() : "path has no stable parent"));
			return false;
		}

		auto current = absolutePath.root_path();
		for (const auto& component : absolutePath.parent_path().relative_path()) {
			current /= component;
			const HANDLE directory = CreateFileW(
				current.c_str(), FILE_READ_ATTRIBUTES,
				FILE_SHARE_READ | FILE_SHARE_WRITE,
				nullptr, OPEN_EXISTING,
				FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
			if (directory == INVALID_HANDLE_VALUE) {
				SetError(a_error, std::format(
									  "failed to guard managed shader pack parent '{}' (Windows error {})",
									  current.string(), GetLastError()));
				return false;
			}
			BY_HANDLE_FILE_INFORMATION information{};
			if (!GetFileInformationByHandle(directory, &information) ||
				(information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
				(information.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
				const auto identityError = GetLastError();
				CloseHandle(directory);
				SetError(a_error, std::format(
									  "managed shader pack parent '{}' is not a stable non-reparse directory (Windows error {})",
									  current.string(), identityError));
				return false;
			}
			try {
				a_handles.push_back(directory);
			} catch (...) {
				CloseHandle(directory);
				throw;
			}
		}
		a_path = absolutePath;
		return true;
	}

	bool AcquireFileIdentityGuard(
		const std::filesystem::path& a_path,
		void*& a_handle,
		std::string& a_identity,
		std::string* a_error)
	{
		const HANDLE file = CreateFileW(
			a_path.c_str(), GENERIC_READ | GENERIC_WRITE,
			FILE_SHARE_READ | FILE_SHARE_WRITE,
			nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		if (file == INVALID_HANDLE_VALUE) {
			SetError(a_error, std::format(
								  "failed to acquire physical identity for managed shader pack '{}' (Windows error {})",
								  a_path.string(),
								  GetLastError()));
			return false;
		}

		BY_HANDLE_FILE_INFORMATION information{};
		if (!GetFileInformationByHandle(file, &information) ||
			(information.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
			const auto identityError = GetLastError();
			CloseHandle(file);
			SetError(a_error, std::format(
								  "managed shader pack '{}' is not a stable regular file identity (Windows error {})",
								  a_path.string(),
								  identityError));
			return false;
		}

		a_handle = file;
		a_identity = std::format(
			"file-id:{:08x}:{:08x}{:08x}",
			information.dwVolumeSerialNumber,
			information.nFileIndexHigh,
			information.nFileIndexLow);
		return true;
	}
#else
	std::string CanonicalLeasePath(const std::filesystem::path& a_path)
	{
		std::error_code error;
		auto canonical = std::filesystem::weakly_canonical(a_path, error);
		if (error) {
			error.clear();
			canonical = std::filesystem::absolute(a_path, error);
			if (error)
				canonical = a_path.lexically_normal();
		}
		return canonical.lexically_normal().generic_string();
	}
#endif

	std::optional<std::uint64_t> ReadUnsigned(const nlohmann::json& a_value)
	{
		if (a_value.is_number_unsigned())
			return a_value.get<std::uint64_t>();
		if (a_value.is_number_integer()) {
			const auto signedValue = a_value.get<std::int64_t>();
			if (signedValue >= 0)
				return static_cast<std::uint64_t>(signedValue);
		}
		return std::nullopt;
	}

	std::optional<Util::ShaderCachePack::PackSetId> ParsePackSetIdText(std::string_view a_value)
	{
		if (a_value.size() != 32)
			return std::nullopt;
		Util::ShaderCachePack::PackSetId result{};
		for (std::size_t index = 0; index < result.size(); ++index) {
			auto nibble = [](char a_character) -> std::optional<std::uint8_t> {
				if (a_character >= '0' && a_character <= '9')
					return static_cast<std::uint8_t>(a_character - '0');
				if (a_character >= 'a' && a_character <= 'f')
					return static_cast<std::uint8_t>(a_character - 'a' + 10);
				return std::nullopt;
			};
			const auto high = nibble(a_value[index * 2]);
			const auto low = nibble(a_value[index * 2 + 1]);
			if (!high || !low)
				return std::nullopt;
			result[index] = static_cast<std::byte>((*high << 4) | *low);
		}
		if (!Util::ShaderCachePack::IsValidPackSetId(result))
			return std::nullopt;
		return result;
	}

	bool ReadDepthVariants(
		const nlohmann::json& a_depths,
		const std::unordered_set<std::string>& a_variants,
		std::uint64_t a_optimizedCount,
		Util::ShaderCachePack::ExactKeyHashes& a_hashes)
	{
		if (!a_depths.is_object() || a_depths.empty())
			return false;
		for (const auto& [mode, coverage] : a_depths.items()) {
			if ((mode != "off" && mode != "on") || !coverage.is_object() || coverage.size() != a_variants.size())
				return false;
			for (const auto& [name, keys] : coverage.items()) {
				if (!a_variants.contains(name) || !keys.is_array() || keys.empty() || keys.size() > a_optimizedCount)
					return false;
				std::string_view previous;
				for (const auto& value : keys) {
					if (!value.is_string())
						return false;
					const auto& hash = value.get_ref<const std::string&>();
					if (hash.size() != 64 || hash <= previous || hash.find_first_not_of("0123456789abcdef") != std::string::npos)
						return false;
					// A depth-independent record can occur in more than one coverage list.
					a_hashes.insert(hash);
					if (a_hashes.size() > a_optimizedCount)
						return false;
					previous = hash;
				}
			}
		}
		return a_hashes.size() == a_optimizedCount;
	}

	bool CheckedAdd(std::uint64_t& a_value, std::uint64_t a_addend)
	{
		if (a_addend > (std::numeric_limits<std::uint64_t>::max)() - a_value)
			return false;
		a_value += a_addend;
		return true;
	}

	bool BuildRecordLayout(
		const RecordHeader& a_header,
		std::uint64_t a_recordOffset,
		std::uint64_t a_remainingBytes,
		RecordLayout& a_layout,
		std::string* a_error)
	{
		if (a_header.reserved != 0 || a_header.reserved2 != 0 || a_header.sequence == 0 ||
			a_header.sequence == (std::numeric_limits<std::uint64_t>::max)() ||
			a_header.logicalSize == 0 || a_header.exactSize == 0 || a_header.bytecodeSize == 0) {
			SetError(a_error, "shader pack record contains invalid reserved, sequence, or required-size fields");
			return false;
		}

		std::uint64_t payloadSize = 0;
		if (!CheckedAdd(payloadSize, a_header.logicalSize) ||
			!CheckedAdd(payloadSize, a_header.exactSize) ||
			!CheckedAdd(payloadSize, a_header.metadataSize) ||
			!CheckedAdd(payloadSize, a_header.bytecodeSize) ||
			payloadSize > kMaximumRecordSize ||
			payloadSize > (std::numeric_limits<std::size_t>::max)()) {
			SetError(a_error, "shader pack record payload exceeds checked format limits");
			return false;
		}

		std::uint64_t totalSize = sizeof(RecordHeader);
		if (!CheckedAdd(totalSize, payloadSize) ||
			!CheckedAdd(totalSize, sizeof(CommitTrailer)) ||
			totalSize > a_remainingBytes) {
			SetError(a_error, "shader pack record extends beyond the committed file boundary");
			return false;
		}

		std::uint64_t logicalOffset = a_recordOffset;
		if (!CheckedAdd(logicalOffset, sizeof(RecordHeader))) {
			SetError(a_error, "shader pack record offset exceeds checked format limits");
			return false;
		}
		a_layout.payloadSize = payloadSize;
		a_layout.totalSize = totalSize;
		a_layout.logicalOffset = logicalOffset;
		a_layout.exactOffset = logicalOffset;
		a_layout.metadataOffset = logicalOffset;
		a_layout.bytecodeOffset = logicalOffset;
		if (!CheckedAdd(a_layout.exactOffset, a_header.logicalSize) ||
			!CheckedAdd(a_layout.metadataOffset, a_header.logicalSize) ||
			!CheckedAdd(a_layout.metadataOffset, a_header.exactSize) ||
			!CheckedAdd(a_layout.bytecodeOffset, a_header.logicalSize) ||
			!CheckedAdd(a_layout.bytecodeOffset, a_header.exactSize) ||
			!CheckedAdd(a_layout.bytecodeOffset, a_header.metadataSize)) {
			SetError(a_error, "shader pack payload offsets exceed checked format limits");
			return false;
		}
		return true;
	}

	template <class T>
	bool ReadAt(std::ifstream& a_stream, std::uint64_t a_offset, T& a_output)
	{
		if (a_offset > static_cast<std::uint64_t>((std::numeric_limits<std::streamoff>::max)()) - sizeof(T))
			return false;
		a_stream.seekg(static_cast<std::streamoff>(a_offset));
		a_stream.read(reinterpret_cast<char*>(&a_output), sizeof(T));
		return a_stream.good();
	}

	bool ReadBytes(std::ifstream& a_stream, std::uint64_t a_offset, void* a_output, std::size_t a_size)
	{
		if (a_size > static_cast<std::size_t>((std::numeric_limits<std::streamsize>::max)()) ||
			a_offset > static_cast<std::uint64_t>((std::numeric_limits<std::streamoff>::max)()) - a_size)
			return false;
		a_stream.seekg(static_cast<std::streamoff>(a_offset));
		a_stream.read(static_cast<char*>(a_output), static_cast<std::streamsize>(a_size));
		return a_stream.good();
	}

	bool MatchesHeader(const FileHeader& a_header, Util::ShaderCachePack::Lane a_lane, const Util::ShaderCachePack::PackSetId& a_id)
	{
		const auto hash = Util::CryptoHash::Sha256Bytes(std::span<const std::byte>{
			reinterpret_cast<const std::byte*>(&a_header), offsetof(FileHeader, hash) });
		return std::memcmp(a_header.magic, kFileMagic.data(), kFileMagic.size()) == 0 &&
		       a_header.version == kFormatVersion && a_header.lane == static_cast<std::uint32_t>(a_lane) &&
		       a_header.reserved == 0 && std::memcmp(a_header.packSetId, a_id.data(), a_id.size()) == 0 &&
		       std::memcmp(a_header.hash, hash.data(), hash.size()) == 0;
	}

	bool MatchesPayload(const RecordHeader& a_header, std::span<const std::byte> a_payload, const CommitTrailer& a_trailer)
	{
		const auto hash = Util::CryptoHash::Sha256Bytes(a_payload);
		return std::memcmp(a_trailer.magic, kCommitMagic.data(), kCommitMagic.size()) == 0 &&
		       a_trailer.totalSize == sizeof(a_header) + a_payload.size() + sizeof(a_trailer) &&
		       std::memcmp(a_header.payloadHash, hash.data(), hash.size()) == 0 &&
		       std::memcmp(a_trailer.payloadHash, hash.data(), hash.size()) == 0;
	}

	bool CopyRecord(std::ofstream& a_output, std::vector<std::byte>& a_record, std::uint64_t a_sequence, std::string* a_error)
	{
		// Sequence is outside the hashed payload. Preserve the verified record and trailer verbatim.
		std::memcpy(a_record.data() + offsetof(RecordHeader, sequence), &a_sequence, sizeof(a_sequence));
		a_output.write(reinterpret_cast<const char*>(a_record.data()), static_cast<std::streamsize>(a_record.size()));
		if (!a_output) {
			SetError(a_error, "failed to copy a committed shader pack record");
			return false;
		}
		return true;
	}

	Util::CryptoHash::Sha256 HashPayload(
		std::string_view a_logical,
		std::string_view a_exact,
		std::string_view a_metadata,
		std::span<const std::byte> a_bytecode)
	{
		std::string payload;
		payload.reserve(a_logical.size() + a_exact.size() + a_metadata.size() + a_bytecode.size());
		payload.append(a_logical);
		payload.append(a_exact);
		payload.append(a_metadata);
		payload.append(reinterpret_cast<const char*>(a_bytecode.data()), a_bytecode.size());
		return Util::CryptoHash::Sha256Bytes(payload);
	}

	void SetError(std::string* a_error, std::string a_value)
	{
		if (a_error)
			*a_error = std::move(a_value);
	}

	bool DurableFlush(const std::filesystem::path& a_path)
	{
#ifdef _WIN32
		const HANDLE file = CreateFileW(
			a_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file == INVALID_HANDLE_VALUE)
			return false;
		const bool flushed = FlushFileBuffers(file) != FALSE;
		CloseHandle(file);
		return flushed;
#else
		(void)a_path;
		return true;
#endif
	}
}

namespace Util::ShaderCachePack
{
#ifdef CSX_SHADER_CACHE_PACK_TESTING
	void SetTestFailurePoints(std::uint32_t a_failurePoints)
	{
		g_testFailurePoints.store(a_failurePoints);
	}
#endif

	bool IsValidPackSetId(const PackSetId& a_packSetId)
	{
		return std::ranges::any_of(a_packSetId, [](std::byte a_value) { return a_value != std::byte{}; });
	}

	std::optional<ManifestContract> ParseManifestContract(
		const nlohmann::json& a_manifest,
		std::string_view a_expectedRuntime,
		std::string* a_error,
		InstallationIssue* a_issue)
	{
		if (a_issue)
			*a_issue = InstallationIssue::InvalidPack;
		auto reject = [&](std::string a_reason) -> std::optional<ManifestContract> {
			SetError(a_error, std::move(a_reason));
			return std::nullopt;
		};
		try {
			const auto schemaVersionValue = a_manifest.find("schemaVersion");
			const auto formatVersionValue = a_manifest.find("formatVersion");
			const auto seedShaderCacheABI = a_manifest.find("shaderCacheABI");
			const auto schemaVersion = schemaVersionValue == a_manifest.end() ? std::nullopt : ReadUnsigned(*schemaVersionValue);
			const auto formatVersion = formatVersionValue == a_manifest.end() ? std::nullopt : ReadUnsigned(*formatVersionValue);
			if (!a_manifest.is_object() ||
				a_manifest.value("schema", std::string{}) != "csx.shader-cache.pack-manifest" ||
				!schemaVersion || *schemaVersion != 2 ||
				!formatVersion || *formatVersion != kFormatVersion ||
				a_manifest.value("fileStateSemantics", std::string{}) != "installation-baseline-v1" ||
				a_manifest.value("hashAlgorithm", std::string{}) != "sha256" ||
				seedShaderCacheABI == a_manifest.end() || !seedShaderCacheABI->is_string() ||
				seedShaderCacheABI->get_ref<const std::string&>().empty()) {
				return reject("managed shader pack manifest metadata does not match the required format");
			}
			const auto runtime = a_manifest.value("runtime", std::string{});
			if ((runtime != "SE" && runtime != "VR") || (a_expectedRuntime != "SE" && a_expectedRuntime != "VR"))
				return reject("managed shader pack manifest has an unknown or missing runtime");

			const auto packSetValue = a_manifest.find("packSetId");
			if (packSetValue == a_manifest.end() || !packSetValue->is_string())
				return reject("managed shader pack manifest has no valid nonzero pack-set identity");
			const auto packSetId = ParsePackSetIdText(packSetValue->get_ref<const std::string&>());
			if (!packSetId)
				return reject("managed shader pack manifest has no valid nonzero pack-set identity");

			const auto optimizedValue = a_manifest.find("optimizedRecordCount");
			const auto developerValue = a_manifest.find("developerRecordCount");
			if (optimizedValue == a_manifest.end() || developerValue == a_manifest.end())
				return reject("managed shader pack manifest is missing aggregate record counts");
			const auto optimizedRecordCount = ReadUnsigned(*optimizedValue);
			const auto developerRecordCount = ReadUnsigned(*developerValue);
			if (!optimizedRecordCount || !developerRecordCount)
				return reject("managed shader pack manifest record counts must be unsigned integers");

			const auto variants = a_manifest.find("compatibilityVariants");
			if (variants == a_manifest.end() || !variants->is_array() || variants->empty())
				return reject("managed shader pack manifest has no compatibility variants");
			std::unordered_set<std::string> uniqueVariants;
			bool hasDefault = false;
			for (const auto& value : *variants) {
				if (!value.is_string())
					return reject("managed shader pack compatibility variants must be nonempty strings");
				const auto& variant = value.get_ref<const std::string&>();
				if (variant.empty() || !uniqueVariants.insert(variant).second)
					return reject("managed shader pack compatibility variants must be nonempty and unique");
				hasDefault = hasDefault || variant == "default";
			}
			if (!hasDefault)
				return reject("managed shader pack compatibility variants must include default");

			const auto files = a_manifest.find("files");
			if (files == a_manifest.end() || !files->is_object() || files->size() != 4)
				return reject("managed shader pack manifest must describe exactly four fixed pack files");

			struct ExpectedFile
			{
				std::string_view name;
				Lane lane;
				std::uint64_t* laneTotal;
				std::size_t contractIndex;
			};
			std::uint64_t optimizedFileTotal = 0;
			std::uint64_t developerFileTotal = 0;
			std::array<ExpectedFile, 4> expected{ {
				{ "Optimized.A.csxpack", Lane::Optimized, &optimizedFileTotal, 0 },
				{ "Optimized.B.csxpack", Lane::Optimized, &optimizedFileTotal, 1 },
				{ "Developer.A.csxpack", Lane::Developer, &developerFileTotal, 2 },
				{ "Developer.B.csxpack", Lane::Developer, &developerFileTotal, 3 },
			} };
			std::array<ManifestContract::FileBaseline, 4> fileBaselines{};
			for (auto& expectedFile : expected) {
				const auto file = files->find(expectedFile.name);
				if (file == files->end() || !file->is_object() || file->size() != 3)
					return reject("managed shader pack manifest has an invalid fixed-file entry");
				const auto laneValue = file->find("lane");
				const auto generationValue = file->find("generation");
				const auto recordCountValue = file->find("recordCount");
				if (laneValue == file->end() || generationValue == file->end() || recordCountValue == file->end())
					return reject("managed shader pack manifest file entry is incomplete");
				const auto lane = ReadUnsigned(*laneValue);
				const auto generation = ReadUnsigned(*generationValue);
				const auto recordCount = ReadUnsigned(*recordCountValue);
				if (!lane || !generation || !recordCount ||
					*lane != static_cast<std::uint32_t>(expectedFile.lane) ||
					*recordCount > (std::numeric_limits<std::uint64_t>::max)() - *expectedFile.laneTotal) {
					return reject("managed shader pack manifest file entry has invalid lane, generation, or record count");
				}
				fileBaselines[expectedFile.contractIndex] = {
					.lane = expectedFile.lane,
					.generation = *generation,
					.recordCount = *recordCount,
				};
				*expectedFile.laneTotal += *recordCount;
			}
			auto adjacentGenerations = [](std::uint64_t a_first, std::uint64_t a_second) {
				return a_first > a_second ? a_first - a_second == 1 : a_second - a_first == 1;
			};
			if (!adjacentGenerations(fileBaselines[0].generation, fileBaselines[1].generation) ||
				!adjacentGenerations(fileBaselines[2].generation, fileBaselines[3].generation)) {
				return reject("managed shader pack manifest has ambiguous A/B generations");
			}
			if (optimizedFileTotal != *optimizedRecordCount || developerFileTotal != *developerRecordCount)
				return reject("managed shader pack manifest aggregate record counts disagree with its file entries");

			ExactKeyHashes optimizedHashes;
			if (const auto depths = a_manifest.find("depthVariants"); depths != a_manifest.end() &&
																	  !ReadDepthVariants(*depths, uniqueVariants, *optimizedRecordCount, optimizedHashes))
				return reject("managed shader pack depth coverage is invalid or disagrees with the optimized baseline");

			if (runtime != a_expectedRuntime) {
				if (a_issue)
					*a_issue = runtime == "VR" ? InstallationIssue::VRCacheInFlat : InstallationIssue::FlatCacheInVR;
				return reject(std::format("managed shader pack was built for {} but this install requires {}", runtime, a_expectedRuntime));
			}
			if (a_issue)
				*a_issue = InstallationIssue::None;
			if (a_error)
				a_error->clear();
			return ManifestContract{
				.packSetId = *packSetId,
				.optimizedRecordCount = *optimizedRecordCount,
				.developerRecordCount = *developerRecordCount,
				.files = fileBaselines,
				.optimizedExactKeyHashes = std::move(optimizedHashes),
			};
		} catch (const std::exception& e) {
			return reject(std::string("managed shader pack manifest validation failed: ") + e.what());
		} catch (...) {
			return reject("managed shader pack manifest validation failed");
		}
	}

	bool ValidateManifestFileStates(
		const ManifestContract& a_contract,
		const std::array<PackFileState, 4>& a_files,
		std::string* a_error)
	{
		for (std::size_t index = 0; index < a_files.size(); ++index) {
			const auto& baseline = a_contract.files[index];
			const auto& actual = a_files[index];
			if (!actual.valid || actual.lane != baseline.lane || actual.packSetId != a_contract.packSetId) {
				SetError(a_error, std::format("managed shader pack file {} has invalid identity, lane, or contents", index));
				return false;
			}
			if (actual.generation < baseline.generation ||
				(actual.generation == baseline.generation && actual.recordCount < baseline.recordCount)) {
				SetError(a_error, std::format("managed shader pack file {} regresses below its manifest installation baseline", index));
				return false;
			}
		}
		if (a_files[0].generation == a_files[1].generation ||
			a_files[2].generation == a_files[3].generation) {
			SetError(a_error, "managed shader pack A/B generations are equal and therefore ambiguous");
			return false;
		}
		// Only the installation generations must contain the complete seed.
		// Later generations may reflect a reset or a partially recovered pack.
		if (a_files[0].generation == a_contract.files[0].generation && a_files[1].generation == a_contract.files[1].generation &&
			a_files[0].indexedShippedRecords && a_files[1].indexedShippedRecords &&
			*a_files[0].indexedShippedRecords + *a_files[1].indexedShippedRecords != a_contract.optimizedRecordCount) {
			SetError(a_error, "managed shader pack depth inventory does not match the installed records");
			return false;
		}
		if (a_error)
			a_error->clear();
		return true;
	}

	bool ValidateDistinctFileIdentities(
		const std::array<std::string, 4>& a_identities,
		std::string* a_error)
	{
		std::unordered_set<std::string> unique;
		for (const auto& identity : a_identities) {
			if (identity.empty() || !unique.insert(identity).second) {
				SetError(a_error, "managed shader pack fixed members must resolve to four distinct stable file identities");
				return false;
			}
		}
		if (a_error)
			a_error->clear();
		return true;
	}

	Store::Store(
		std::filesystem::path a_pathA,
		std::filesystem::path a_pathB,
		Lane a_lane,
		PackSetId a_packSetId,
		ExactKeyHashes a_shippedExactKeyHashes) :
		pathA(std::move(a_pathA)), pathB(std::move(a_pathB)), lane(a_lane), packSetId(a_packSetId),
		shippedExactKeyHashes(std::move(a_shippedExactKeyHashes))
	{}

	Store::~Store()
	{
		ReleaseWriterLease();
	}

	bool Store::AcquireWriterLease(std::string* a_error)
	{
		if (leaseOwned)
			return true;
		if (!IsValidPackSetId(packSetId)) {
			SetError(a_error, "managed shader pack requires a nonzero pack-set identity");
			return false;
		}

#ifdef _WIN32
		if (!AcquireStablePathGuards(pathA, pathGuardHandles, a_error) ||
			!AcquireStablePathGuards(pathB, pathGuardHandles, a_error) ||
			!AcquireFileIdentityGuard(pathA, fileIdentityHandles[0], fileIdentityKeys[0], a_error) ||
			!AcquireFileIdentityGuard(pathB, fileIdentityHandles[1], fileIdentityKeys[1], a_error)) {
			ReleaseWriterLease();
			return false;
		}
#else
		fileIdentityKeys = { CanonicalLeasePath(pathA), CanonicalLeasePath(pathB) };
#endif
		if (fileIdentityKeys[0].empty() || fileIdentityKeys[1].empty() ||
			fileIdentityKeys[0] == fileIdentityKeys[1]) {
			SetError(a_error, "managed shader pack A/B members must be distinct stable file identities");
			ReleaseWriterLease();
			return false;
		}
		bool registryConflict = false;
		{
			std::lock_guard registryLock(g_writerLeaseRegistryMutex);
			registryConflict = std::ranges::any_of(fileIdentityKeys, [](const auto& a_identity) {
				return g_writerLeaseRegistry.contains(a_identity);
			});
			if (!registryConflict) {
				for (std::size_t index = 0; index < fileIdentityKeys.size(); ++index) {
					g_writerLeaseRegistry.insert(fileIdentityKeys[index]);
					processRegistryOwned[index] = true;
				}
			}
		}
		if (registryConflict) {
			SetError(a_error, "managed shader pack member writer lease is already held in this process");
			ReleaseWriterLease();
			return false;
		}
#ifdef CSX_SHADER_CACHE_PACK_TESTING
		if (ConsumeTestFailurePoint(TestFailurePoint::AfterRegistryInsert))
			throw std::runtime_error("injected shader pack failure after writer-registry insertion");
#endif

#ifdef _WIN32
		auto sortedIdentities = fileIdentityKeys;
		std::ranges::sort(sortedIdentities);
		// Each physical member needs its own lease because different A/B pairs
		// can share a file. Kernel handles release ownership on process exit.
		for (std::size_t index = 0; index < sortedIdentities.size(); ++index) {
			const auto digest = CryptoHash::Sha256Hex(sortedIdentities[index]);
			const auto leaseName = std::wstring(L"\\\\.\\pipe\\CSX.ShaderCachePack.") +
			                       std::wstring(digest.begin(), digest.end());
			SetLastError(ERROR_SUCCESS);
			leaseHandles[index] = CreateNamedPipeW(
				leaseName.c_str(),
				PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
				PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
				1, 1, 1, 0, nullptr);
			const auto leaseError = GetLastError();
			if (leaseHandles[index] == INVALID_HANDLE_VALUE) {
				leaseHandles[index] = nullptr;
				SetError(a_error, std::format(
									  "managed shader pack member writer lease is held or unavailable (Windows error {})",
									  leaseError));
				ReleaseWriterLease();
				return false;
			}
		}
#endif
		leaseOwned = true;
		return true;
	}

	std::array<PackFileState, 2> Store::GetFileStates() const
	{
		std::shared_lock lock(mutex);
		auto state = [&](const ScannedFile& a_file) {
			return PackFileState{
				.packSetId = packSetId,
				.lane = lane,
				.valid = a_file.valid,
				.generation = a_file.generation,
				.recordCount = a_file.records.size(),
			};
		};
		const auto& fileA = active.path == pathA ? active : fallback;
		const auto& fileB = active.path == pathB ? active : fallback;
		std::array result{ state(fileA), state(fileB) };
		if (!shippedExactKeyHashes.empty()) {
			result[0].indexedShippedRecords = result[1].indexedShippedRecords = 0;
			for (const auto& [_, record] : exactIndex) {
				if (record.shipped)
					++*result[record.generation == fileA.generation ? 0 : 1].indexedShippedRecords;
			}
		}
		return result;
	}

	std::array<std::string, 2> Store::GetFileIdentityKeys() const
	{
		std::shared_lock lock(mutex);
		return fileIdentityKeys;
	}

	void Store::ReleaseWriterLease() noexcept
	{
#ifdef _WIN32
		for (auto& handle : leaseHandles) {
			if (handle)
				CloseHandle(static_cast<HANDLE>(handle));
			handle = nullptr;
		}
		for (auto& handle : fileIdentityHandles) {
			if (handle)
				CloseHandle(static_cast<HANDLE>(handle));
			handle = nullptr;
		}
		for (auto& handle : pathGuardHandles) {
			if (handle)
				CloseHandle(static_cast<HANDLE>(handle));
		}
		pathGuardHandles.clear();
#endif
		if (std::ranges::any_of(processRegistryOwned, [](bool a_owned) { return a_owned; })) {
			std::lock_guard registryLock(g_writerLeaseRegistryMutex);
			for (std::size_t index = 0; index < processRegistryOwned.size(); ++index) {
				if (processRegistryOwned[index])
					g_writerLeaseRegistry.erase(fileIdentityKeys[index]);
			}
		}
		leaseOwned = false;
		processRegistryOwned = {};
		fileIdentityKeys = {};
	}

	void Store::InvalidateStateLocked() noexcept
	{
		opened = false;
		active = {};
		fallback = {};
		ClearIndexes();
		stats = {};
	}

	void Store::ClearIndexes() noexcept
	{
		exactIndex.clear();
		recordsByLogical.clear();
		runtimeByLogical.clear();
	}

	bool Store::Scan(const std::filesystem::path& a_path, ScannedFile& a_output, std::string* a_error) const
	{
		// a_path may refer to a_output.path (InitializeEmpty does exactly that).
		// Preserve the value before clearing the output object.
		const auto stablePath = a_path;
		a_output = {};
		a_output.path = stablePath;
		std::error_code error;
		a_output.exists = std::filesystem::exists(stablePath, error);
		if (error) {
			a_output.diagnostic = "failed to inspect pack path: " + error.message();
			SetError(a_error, a_output.diagnostic);
			return false;
		}
		if (!a_output.exists) {
			a_output.diagnostic = "pack file is absent";
			return true;
		}
		a_output.fileSize = std::filesystem::file_size(stablePath, error);
		if (error) {
			a_output.diagnostic = "failed to read pack size: " + error.message();
			SetError(a_error, a_output.diagnostic);
			return false;
		}
		if (a_output.fileSize == 0) {
			a_output.diagnostic = "pack file is empty and requires initialization";
			return true;
		}
		if (a_output.fileSize < sizeof(FileHeader)) {
			a_output.diagnostic = "pack file is shorter than its header";
			return true;
		}

		std::ifstream stream(stablePath, std::ios::binary);
		FileHeader file{};
		if (!ReadAt(stream, 0, file)) {
			a_output.diagnostic = "failed to read pack file header";
			SetError(a_error, a_output.diagnostic);
			return false;
		}
		if (!MatchesHeader(file, lane, packSetId)) {
			a_output.diagnostic = "pack file header, lane, set identity, or header hash is invalid";
			return true;
		}

		a_output.valid = true;
		a_output.generation = file.generation;
		a_output.validSize = sizeof(FileHeader);
		std::uint64_t offset = sizeof(FileHeader);
		std::vector<std::byte> payload;
		while (offset <= a_output.fileSize &&
			   a_output.fileSize - offset >= sizeof(RecordHeader) + sizeof(CommitTrailer)) {
			RecordHeader header{};
			if (!stream.read(reinterpret_cast<char*>(&header), sizeof(header))) {
				a_output.diagnostic = "failed to read shader pack record header";
				break;
			}
			if (std::memcmp(header.magic, kRecordMagic.data(), kRecordMagic.size()) != 0 || header.version != kFormatVersion) {
				a_output.diagnostic = "shader pack record magic or version is invalid";
				break;
			}
			RecordLayout layout;
			std::string layoutError;
			if (!BuildRecordLayout(header, offset, a_output.fileSize - offset, layout, &layoutError)) {
				a_output.diagnostic = std::move(layoutError);
				break;
			}
			if (header.sequence < a_output.nextSequence) {
				a_output.diagnostic = "shader pack record sequence does not increase within its generation";
				break;
			}
			payload.resize(static_cast<std::size_t>(layout.payloadSize));
			CommitTrailer trailer{};
			if (!stream.read(reinterpret_cast<char*>(payload.data()), static_cast<std::streamsize>(payload.size())) ||
				!stream.read(reinterpret_cast<char*>(&trailer), sizeof(trailer)) || !MatchesPayload(header, payload, trailer))
				break;

			const auto* chars = reinterpret_cast<const char*>(payload.data());
			RecordLocation location{
				.path = stablePath,
				.offset = offset,
				.totalSize = layout.totalSize,
				.sequence = header.sequence,
				.generation = file.generation,
				.logicalKey = std::string(chars, header.logicalSize),
				.exactKey = std::string(chars + header.logicalSize, header.exactSize),
				.metadata = std::string(chars + header.logicalSize + header.exactSize, header.metadataSize),
				.bytecodeOffset = layout.bytecodeOffset,
				.bytecodeSize = header.bytecodeSize,
			};
			a_output.records.push_back(std::move(location));
			a_output.nextSequence = header.sequence + 1;
			offset += layout.totalSize;
			a_output.validSize = offset;
		}
		if (a_output.validSize != a_output.fileSize && a_output.diagnostic.empty())
			a_output.diagnostic = "pack contains an incomplete or corrupt tail after its committed prefix";
		return true;
	}

	bool Store::InitializeEmpty(
		ScannedFile& a_file,
		std::uint64_t a_generation,
		std::string* a_error,
		InitializeProgress* a_progress,
		[[maybe_unused]] InitializePurpose a_purpose) const
	{
		if (a_progress)
			*a_progress = InitializeProgress::Unchanged;
		std::error_code existenceError;
		if (!a_file.exists || !std::filesystem::is_regular_file(a_file.path, existenceError) || existenceError) {
			SetError(a_error, "pack file is absent; runtime will not create files outside the shipped managed cache mod");
			return false;
		}
#ifdef CSX_SHADER_CACHE_PACK_TESTING
		const auto beforeMutationFailure = a_purpose == InitializePurpose::ResetCleanup ?
		                                       TestFailurePoint::BeforeResetCleanupMutation :
		                                       TestFailurePoint::BeforeInitializeMutation;
		if (ConsumeTestFailurePoint(beforeMutationFailure)) {
			SetError(a_error, "injected failure before shader pack initialization mutation");
			return false;
		}
#endif
		FileHeader header{};
		std::memcpy(header.magic, kFileMagic.data(), kFileMagic.size());
		header.version = kFormatVersion;
		header.lane = static_cast<std::uint32_t>(lane);
		header.generation = a_generation;
		std::memcpy(header.packSetId, packSetId.data(), packSetId.size());
		const auto hash = CryptoHash::Sha256Bytes(std::span<const std::byte>{
			reinterpret_cast<const std::byte*>(&header), offsetof(FileHeader, hash) });
		std::memcpy(header.hash, hash.data(), hash.size());
		if (a_progress)
			*a_progress = InitializeProgress::MutationStarted;
		{
			std::ofstream stream(a_file.path, std::ios::binary | std::ios::trunc);
#ifdef CSX_SHADER_CACHE_PACK_TESTING
			const auto afterTruncateFailure = a_purpose == InitializePurpose::ResetCleanup ?
			                                      TestFailurePoint::AfterResetCleanupTruncate :
			                                      TestFailurePoint::AfterInitializeTruncate;
			const auto throwAfterTruncate = a_purpose == InitializePurpose::ResetCleanup ?
			                                    TestFailurePoint::ThrowAfterResetCleanupTruncate :
			                                    TestFailurePoint::ThrowAfterInitializeTruncate;
			if (ConsumeTestFailurePoint(afterTruncateFailure)) {
				SetError(a_error, "injected failure after shader pack initialization truncate");
				return false;
			}
			if (ConsumeTestFailurePoint(throwAfterTruncate))
				throw std::runtime_error("injected exception after shader pack initialization truncate");
#endif
			stream.write(reinterpret_cast<const char*>(&header), sizeof(header));
			stream.flush();
			if (!stream.good()) {
				SetError(a_error, "failed to initialize existing shader pack file");
				return false;
			}
#ifdef CSX_SHADER_CACHE_PACK_TESTING
			const auto afterWriteFailure = a_purpose == InitializePurpose::ResetCleanup ?
			                                   TestFailurePoint::AfterResetCleanupWrite :
			                                   TestFailurePoint::AfterInitializeWrite;
			const auto throwAfterWrite = a_purpose == InitializePurpose::ResetCleanup ?
			                                 TestFailurePoint::ThrowAfterResetCleanupWrite :
			                                 TestFailurePoint::ThrowAfterInitializeWrite;
			if (ConsumeTestFailurePoint(afterWriteFailure)) {
				SetError(a_error, "injected failure after shader pack initialization write");
				return false;
			}
			if (ConsumeTestFailurePoint(throwAfterWrite))
				throw std::runtime_error("injected exception after shader pack initialization write");
#endif
		}
		if (!DurableFlush(a_file.path)) {
			SetError(a_error, "failed to durably flush initialized shader pack file");
			return false;
		}
		if (a_progress)
			*a_progress = InitializeProgress::Durable;
#ifdef CSX_SHADER_CACHE_PACK_TESTING
		const auto afterDurableFlushFailure = a_purpose == InitializePurpose::ResetCleanup ?
		                                          TestFailurePoint::AfterResetCleanupDurableFlush :
		                                          TestFailurePoint::AfterInitializeDurableFlush;
		const auto throwAfterDurableFlush = a_purpose == InitializePurpose::ResetCleanup ?
		                                        TestFailurePoint::ThrowAfterResetCleanupDurableFlush :
		                                        TestFailurePoint::ThrowAfterInitializeDurableFlush;
		if (ConsumeTestFailurePoint(afterDurableFlushFailure)) {
			SetError(a_error, "injected failure after durable shader pack initialization flush");
			return false;
		}
		if (ConsumeTestFailurePoint(throwAfterDurableFlush))
			throw std::runtime_error("injected exception after durable shader pack initialization flush");
		if (a_purpose == InitializePurpose::ResetCleanup &&
			ConsumeTestFailurePoint(TestFailurePoint::ThrowBeforeResetCleanupVerification))
			throw std::runtime_error("injected exception before shader pack reset cleanup verification");
#endif
		if (!Scan(a_file.path, a_file, a_error))
			return false;
		if (a_progress)
			*a_progress = InitializeProgress::Verified;
		return true;
	}

	bool Store::Open(std::string* a_error)
	{
		return OpenWithInitialization(false, a_error);
	}

	bool Store::InitializeEmptyFilesAndOpen(std::string* a_error)
	{
		return OpenWithInitialization(true, a_error);
	}

	bool Store::OpenWithInitialization(bool a_allowEmptyInitialization, std::string* a_error)
	{
		std::unique_lock lock(mutex, std::defer_lock);
		try {
			lock.lock();
			const bool result = OpenLocked(a_allowEmptyInitialization, a_error);
			if (!result)
				ReleaseWriterLease();
			return result;
		} catch (const std::exception& e) {
			if (lock.owns_lock()) {
				InvalidateStateLocked();
				ReleaseWriterLease();
			}
			try {
				SetError(a_error, e.what());
			} catch (...) {
			}
			return false;
		} catch (...) {
			if (lock.owns_lock()) {
				InvalidateStateLocked();
				ReleaseWriterLease();
			}
			try {
				SetError(a_error, "unknown shader pack admission failure");
			} catch (...) {
			}
			return false;
		}
	}

	void Store::Close()
	{
		std::unique_lock lock(mutex);
		InvalidateStateLocked();
		ReleaseWriterLease();
	}

	bool Store::OpenLocked(bool a_allowEmptyInitialization, std::string* a_error)
	{
		if (a_error)
			a_error->clear();
		// Admission publishes one coherent snapshot or no readable state.
		InvalidateStateLocked();
		if (!IsValidPackSetId(packSetId)) {
			SetError(a_error, "managed shader pack requires a nonzero pack-set identity");
			return false;
		}
		if (!AcquireWriterLease(a_error)) {
			return false;
		}
		ScannedFile a;
		ScannedFile b;
		std::string aError;
		std::string bError;
		const bool scannedA = Scan(pathA, a, &aError);
		const bool scannedB = Scan(pathB, b, &bError);
		if (!scannedA || !scannedB) {
			SetError(a_error, std::format("failed to scan managed pack files (A='{}', B='{}')", aError, bError));
			return false;
		}
		if (!a.exists || !b.exists) {
			SetError(a_error, std::format(
								  "both fixed A/B files are required (A='{}', B='{}')",
								  a.diagnostic,
								  b.diagnostic));
			return false;
		}
		struct BootstrapRollbackResult
		{
			std::array<bool, 2> restored{};
			bool recoveryException = false;

			[[nodiscard]] bool AllRestored() const noexcept { return restored[0] && restored[1]; }
		};
		auto restoreEmptyPair = [&]() noexcept {
			BootstrapRollbackResult result;
			const std::array<const std::filesystem::path*, 2> paths{ &pathA, &pathB };
			for (std::size_t index = 0; index < paths.size(); ++index) {
				const auto& path = *paths[index];
				try {
#ifdef CSX_SHADER_CACHE_PACK_TESTING
					try {
						if (index == 0 && ConsumeTestFailurePoint(TestFailurePoint::ThrowBeforeFirstBootstrapRollback))
							throw std::runtime_error("injected exception before first shader pack bootstrap rollback member");
						if (index == 1 && ConsumeTestFailurePoint(TestFailurePoint::ThrowBetweenBootstrapRollbackMembers))
							throw std::runtime_error("injected exception between shader pack bootstrap rollback members");
					} catch (...) {
						// Recovery bookkeeping and diagnostics must not prevent either
						// physical member from being restored and verified.
						result.recoveryException = true;
					}
					if (ConsumeTestFailurePoint(TestFailurePoint::DuringBootstrapRollback))
						continue;
#endif
					std::ofstream stream(path, std::ios::binary | std::ios::trunc);
					if (!stream)
						continue;
					stream.close();
					std::error_code sizeError;
					const auto restoredSize = std::filesystem::file_size(path, sizeError);
					if (!stream.good() || sizeError || restoredSize != 0 || !DurableFlush(path))
						continue;
					result.restored[index] = true;
				} catch (...) {
					result.recoveryException = true;
				}
			}
			return result;
		};
		auto reportBootstrapFailure = [&](std::string_view a_initializationError, const BootstrapRollbackResult& a_rollback) noexcept {
			try {
#ifdef CSX_SHADER_CACHE_PACK_TESTING
				if (ConsumeTestFailurePoint(TestFailurePoint::ThrowDuringBootstrapRollbackDiagnostic))
					throw std::runtime_error("injected exception during shader pack bootstrap rollback diagnostic");
#endif
				std::string rollbackDetail;
				if (!a_rollback.restored[0])
					rollbackDetail = "member A was not restored";
				if (!a_rollback.restored[1]) {
					if (!rollbackDetail.empty())
						rollbackDetail += "; ";
					rollbackDetail += "member B was not restored";
				}
				if (a_rollback.recoveryException) {
					if (!rollbackDetail.empty())
						rollbackDetail += "; ";
					rollbackDetail += "a rollback operation raised an exception";
				}
				const auto separator = a_initializationError.empty() ? "" : "; ";
				SetError(a_error, a_rollback.AllRestored() ?
									  std::format("{}{}bootstrap rollback restored both members to zero bytes{}",
										  a_initializationError,
										  separator,
										  a_rollback.recoveryException ? " despite a recovered rollback exception" : "") :
									  std::format("{}{}bootstrap rollback failed or is indeterminate: {}",
										  a_initializationError,
										  separator,
										  rollbackDetail));
			} catch (...) {
				try {
					SetError(a_error, a_rollback.AllRestored() ?
										  "shader pack bootstrap failed; rollback restored both members to zero bytes; detailed diagnostic unavailable" :
										  "shader pack bootstrap failed; rollback failed or is indeterminate; detailed diagnostic unavailable");
				} catch (...) {
					// Physical recovery has already attempted and verified both
					// members. An allocation failure may prevent textual reporting.
				}
			}
		};
		bool bootstrapRollbackArmed = false;
		auto failBootstrap = [&](std::string_view a_failure) noexcept {
			InvalidateStateLocked();
			const auto rollback = restoreEmptyPair();
			bootstrapRollbackArmed = false;
			reportBootstrapFailure(a_failure, rollback);
			return false;
		};
		if (!a.valid || !b.valid) {
			const bool emptyPair = a.fileSize == 0 && b.fileSize == 0;
			if (!a_allowEmptyInitialization || !emptyPair) {
				SetError(a_error, std::format(
									  "managed pack admission is read-only and requires two valid prebuilt files (A='{}', B='{}')",
									  a.diagnostic,
									  b.diagnostic));
				return false;
			}

			bootstrapRollbackArmed = true;
			try {
				bool initialized = false;
				std::string initializationError;
				try {
					const bool initializedA = InitializeEmpty(a, 1, a_error);
#ifdef CSX_SHADER_CACHE_PACK_TESTING
					if (initializedA && ConsumeTestFailurePoint(TestFailurePoint::AfterFirstBootstrapInitialization))
						throw std::runtime_error("injected failure after first shader pack bootstrap initialization");
					const bool initializeB = !ConsumeTestFailurePoint(TestFailurePoint::BeforeSecondBootstrapInitialization);
					if (!initializeB)
						SetError(a_error, "injected failure before second shader pack bootstrap initialization");
#else
					constexpr bool initializeB = true;
#endif
					initialized = initializedA && initializeB && InitializeEmpty(b, 0, a_error);
					if (!initialized)
						initializationError = a_error ? *a_error : std::string{};
				} catch (const std::exception& e) {
					initializationError = std::format("shader pack bootstrap initialization raised an exception: {}", e.what());
				} catch (...) {
					initializationError = "shader pack bootstrap initialization raised an unknown exception";
				}
				if (!initialized) {
					return failBootstrap(initializationError);
				}
			} catch (const std::exception& e) {
				return failBootstrap(e.what());
			} catch (...) {
				return failBootstrap("shader pack bootstrap transaction raised an unknown exception");
			}
		}
		std::string degraded;
		if (!a.diagnostic.empty())
			degraded = "A: " + a.diagnostic;
		if (!b.diagnostic.empty()) {
			if (!degraded.empty())
				degraded += "; ";
			degraded += "B: " + b.diagnostic;
		}
		if (a.valid && b.valid && a.generation == b.generation) {
			SetError(a_error, "managed shader pack A/B generations are equal and therefore ambiguous");
			return false;
		}
		try {
#ifdef CSX_SHADER_CACHE_PACK_TESTING
			if (ConsumeTestFailurePoint(TestFailurePoint::BeforeStoreAdmissionCommit)) {
				if (bootstrapRollbackArmed)
					return failBootstrap("injected failure before shader pack admission commit");
				SetError(a_error, "injected failure before shader pack admission commit");
				return false;
			}
#endif
			if (b.valid && (!a.valid || b.generation > a.generation)) {
				active = std::move(b);
				fallback = std::move(a);
			} else {
				active = std::move(a);
				fallback = std::move(b);
			}
			if (fallback.valid && active.generation - fallback.generation > 1) {
				if (!degraded.empty())
					degraded += "; ";
				degraded += std::format(
					"A/B generation gap is {} (authoritative generation {}, superseded generation {}); prior reset cleanup may be incomplete",
					active.generation - fallback.generation,
					active.generation,
					fallback.generation);
			}
			opened = active.valid && fallback.valid;
#ifdef CSX_SHADER_CACHE_PACK_TESTING
			if (ConsumeTestFailurePoint(TestFailurePoint::DuringStoreAdmissionCommit))
				throw std::runtime_error("injected failure during shader pack admission commit");
			if (ConsumeTestFailurePoint(TestFailurePoint::DuringStoreIndexPublication))
				throw std::runtime_error("injected failure during shader pack index publication");
#endif
			RebuildIndexes();
			bootstrapRollbackArmed = false;
		} catch (const std::exception& e) {
			InvalidateStateLocked();
			if (bootstrapRollbackArmed)
				return failBootstrap(e.what());
			throw;
		} catch (...) {
			InvalidateStateLocked();
			if (bootstrapRollbackArmed)
				return failBootstrap("shader pack admission raised an unknown exception");
			throw;
		}
		if (!degraded.empty())
			SetError(a_error, std::move(degraded));
		return opened;
	}

	void Store::IndexRecord(const RecordLocation& a_record)
	{
		// Scans and appends publish in increasing generation and sequence order.
		// Shipped variants coexist, while runtime revisions replace one another.
		const auto [position, inserted] = exactIndex.try_emplace(a_record.exactKey);
		auto& exact = position->second;
		const bool shipped = inserted ?
		                         !shippedExactKeyHashes.empty() && shippedExactKeyHashes.contains(CryptoHash::Sha256Hex(a_record.exactKey)) :
		                         exact.shipped;
		auto& retained = shipped ? exact : runtimeByLogical[a_record.logicalKey];
		if (a_record.generation == active.generation) {
			++stats.recordCount;
			stats.committedBytes += a_record.totalSize;
			if (retained.totalSize && retained.generation == active.generation) {
				stats.liveBytes -= retained.totalSize;
				stats.supersededBytes += retained.totalSize;
			} else {
				++stats.liveRecordCount;
			}
			stats.liveBytes += a_record.totalSize;
		}
		if (!shipped)
			retained = a_record;
		exact = a_record;
		exact.shipped = shipped;
	}

	void Store::RebuildIndexes()
	{
		ClearIndexes();
		stats = { .available = opened, .activeGeneration = active.generation };
		const bool fallbackContinuesActive = fallback.valid && fallback.generation != 0 &&
		                                     fallback.generation < (std::numeric_limits<std::uint64_t>::max)() &&
		                                     fallback.generation + 1 == active.generation;
		for (const auto* file : { &fallback, &active }) {
			stats.totalBytes += file->fileSize;
			stats.corruptTailBytes += file->fileSize - file->validSize;
			if (file == &fallback && !fallbackContinuesActive)
				continue;
			for (const auto& record : file->records)
				IndexRecord(record);
		}
		for (const auto& [_, record] : exactIndex)
			recordsByLogical[record.logicalKey].push_back(record);
		for (auto& [_, records] : recordsByLogical)
			std::ranges::sort(records, std::ranges::greater{}, &RecordLocation::Order);
	}

	bool Store::CheckGeneration(std::ifstream& a_input, std::uint64_t a_generation, std::string* a_error) const
	{
		FileHeader header{};
		if (!ReadAt(a_input, 0, header) || header.generation != a_generation || !MatchesHeader(header, lane, packSetId)) {
			SetError(a_error, "committed shader pack generation changed after indexing");
			return false;
		}
		return true;
	}

	bool Store::ReadRecord(
		std::ifstream& a_input,
		const RecordLocation& a_location,
		std::vector<std::byte>& a_record,
		std::string* a_error)
	{
		// The committed extent was bounded during indexing. Never resize from a reread header.
		a_record.resize(static_cast<std::size_t>(a_location.totalSize));
		if (!ReadBytes(a_input, a_location.offset, a_record.data(), a_record.size())) {
			SetError(a_error, "failed to reread committed shader pack record");
			return false;
		}
		RecordHeader header{};
		std::memcpy(&header, a_record.data(), sizeof(header));
		RecordLayout layout;
		if (std::memcmp(header.magic, kRecordMagic.data(), kRecordMagic.size()) != 0 ||
			header.version != kFormatVersion || header.sequence != a_location.sequence ||
			!BuildRecordLayout(header, a_location.offset, a_location.totalSize, layout, a_error) ||
			layout.totalSize != a_location.totalSize || header.bytecodeSize != a_location.bytecodeSize ||
			header.logicalSize != a_location.logicalKey.size() || header.exactSize != a_location.exactKey.size() ||
			header.metadataSize != a_location.metadata.size()) {
			SetError(a_error, "committed shader pack record header or layout changed after indexing");
			return false;
		}

		const auto payload = std::span<const std::byte>{ a_record }.subspan(sizeof(header), layout.payloadSize);
		CommitTrailer trailer{};
		std::memcpy(&trailer, payload.data() + payload.size(), sizeof(trailer));
		if (!MatchesPayload(header, payload, trailer)) {
			SetError(a_error, "committed shader pack payload failed read-time integrity validation");
			return false;
		}

		const auto* chars = reinterpret_cast<const char*>(payload.data());
		if (std::string_view(chars, header.logicalSize) != a_location.logicalKey ||
			std::string_view(chars + header.logicalSize, header.exactSize) != a_location.exactKey ||
			std::string_view(chars + header.logicalSize + header.exactSize, header.metadataSize) != a_location.metadata) {
			SetError(a_error, "committed shader pack identity changed after indexing");
			return false;
		}
		return true;
	}

	std::optional<Entry> Store::Read(const RecordLocation& a_location, std::string* a_error) const
	{
		std::ifstream stream(a_location.path, std::ios::binary);
		std::vector<std::byte> record;
		if (!CheckGeneration(stream, a_location.generation, a_error) || !ReadRecord(stream, a_location, record, a_error))
			return std::nullopt;
		const auto* bytecode = record.data() + (a_location.bytecodeOffset - a_location.offset);
		return Entry{
			a_location.logicalKey, a_location.exactKey, a_location.metadata,
			{ bytecode, bytecode + a_location.bytecodeSize }
		};
	}

	std::optional<Entry> Store::Find(std::string_view a_exactKey, std::string* a_error) const
	{
		try {
			std::shared_lock lock(mutex);
			if (!opened)
				return std::nullopt;
			const auto found = exactIndex.find(std::string(a_exactKey));
			return found == exactIndex.end() ? std::nullopt : Read(found->second, a_error);
		} catch (const std::exception& e) {
			SetError(a_error, e.what());
			return std::nullopt;
		} catch (...) {
			SetError(a_error, "unknown shader pack read failure");
			return std::nullopt;
		}
	}

	std::optional<Entry> Store::FindCompatible(
		std::string_view a_logicalKey,
		const std::function<bool(std::string_view)>& a_acceptMetadata,
		std::string* a_error) const
	{
		try {
			std::shared_lock lock(mutex);
			if (!opened)
				return std::nullopt;
			const auto found = recordsByLogical.find(std::string(a_logicalKey));
			if (found == recordsByLogical.end())
				return std::nullopt;
			for (const auto& record : found->second) {
				if (a_acceptMetadata(record.metadata))
					return Read(record, a_error);
			}
			return std::nullopt;
		} catch (const std::exception& e) {
			SetError(a_error, e.what());
			return std::nullopt;
		} catch (...) {
			SetError(a_error, "unknown compatible shader pack read failure");
			return std::nullopt;
		}
	}

	bool Store::AppendLocked(
		ScannedFile& a_file,
		const Entry& a_entry,
		std::uint64_t a_sequence,
		std::string* a_error,
		bool& a_mutationStarted) const
	{
		std::ifstream identityStream(a_file.path, std::ios::binary);
		if (!CheckGeneration(identityStream, a_file.generation, a_error))
			return false;
		if (a_entry.logicalKey.empty() || a_entry.exactKey.empty() || a_entry.bytecode.empty()) {
			SetError(a_error, "shader pack records require logical key, exact key, and bytecode");
			return false;
		}
		if (a_entry.logicalKey.size() > (std::numeric_limits<std::uint32_t>::max)() ||
			a_entry.exactKey.size() > (std::numeric_limits<std::uint32_t>::max)() ||
			a_entry.metadata.size() > (std::numeric_limits<std::uint32_t>::max)()) {
			SetError(a_error, "shader pack record metadata exceeds format limits");
			return false;
		}
		RecordHeader header{};
		std::memcpy(header.magic, kRecordMagic.data(), kRecordMagic.size());
		header.version = kFormatVersion;
		header.sequence = a_sequence;
		header.logicalSize = static_cast<std::uint32_t>(a_entry.logicalKey.size());
		header.exactSize = static_cast<std::uint32_t>(a_entry.exactKey.size());
		header.metadataSize = static_cast<std::uint32_t>(a_entry.metadata.size());
		header.bytecodeSize = a_entry.bytecode.size();
		RecordLayout layout;
		if (!BuildRecordLayout(
				header,
				a_file.validSize,
				(std::numeric_limits<std::uint64_t>::max)() - a_file.validSize,
				layout,
				a_error)) {
			return false;
		}
		const auto hash = HashPayload(a_entry.logicalKey, a_entry.exactKey, a_entry.metadata, a_entry.bytecode);
		std::memcpy(header.payloadHash, hash.data(), hash.size());
		CommitTrailer trailer{};
		std::memcpy(trailer.magic, kCommitMagic.data(), kCommitMagic.size());
		trailer.totalSize = layout.totalSize;
		std::memcpy(trailer.payloadHash, hash.data(), hash.size());

		a_mutationStarted = true;
		std::filesystem::resize_file(a_file.path, a_file.validSize);
		{
			std::ofstream stream(a_file.path, std::ios::binary | std::ios::app);
			stream.write(reinterpret_cast<const char*>(&header), sizeof(header));
			stream.write(a_entry.logicalKey.data(), a_entry.logicalKey.size());
			stream.write(a_entry.exactKey.data(), a_entry.exactKey.size());
			stream.write(a_entry.metadata.data(), a_entry.metadata.size());
			stream.write(reinterpret_cast<const char*>(a_entry.bytecode.data()), static_cast<std::streamsize>(a_entry.bytecode.size()));
			stream.write(reinterpret_cast<const char*>(&trailer), sizeof(trailer));
			stream.flush();
			if (!stream.good()) {
				SetError(a_error, "failed to append committed shader pack record");
				return false;
			}
		}
#ifdef CSX_SHADER_CACHE_PACK_TESTING
		if (ConsumeTestFailurePoint(TestFailurePoint::AfterAppendWrite)) {
			SetError(a_error, "injected failure after shader pack append write");
			return false;
		}
#endif
		return true;
	}

	bool Store::Append(const Entry& a_entry, std::string* a_error)
	{
		bool admissionPending = false;
		bool mutationStarted = false;
		std::unique_lock lock(mutex, std::defer_lock);
		try {
			lock.lock();
			admissionPending = !opened;
			if (admissionPending) {
				if (!OpenLocked(false, a_error)) {
					ReleaseWriterLease();
					return false;
				}
				admissionPending = false;
			}
			const auto offset = active.validSize;
			const auto sequence = active.nextSequence;
			const auto removedTailBytes = active.fileSize - active.validSize;
			if (!AppendLocked(active, a_entry, sequence, a_error, mutationStarted)) {
				if (mutationStarted) {
					InvalidateStateLocked();
					ReleaseWriterLease();
				}
				return false;
			}
			RecordHeader layoutHeader{};
			layoutHeader.sequence = sequence;
			layoutHeader.logicalSize = static_cast<std::uint32_t>(a_entry.logicalKey.size());
			layoutHeader.exactSize = static_cast<std::uint32_t>(a_entry.exactKey.size());
			layoutHeader.metadataSize = static_cast<std::uint32_t>(a_entry.metadata.size());
			layoutHeader.bytecodeSize = a_entry.bytecode.size();
			RecordLayout layout;
			if (!BuildRecordLayout(
					layoutHeader,
					offset,
					(std::numeric_limits<std::uint64_t>::max)() - offset,
					layout,
					a_error)) {
				InvalidateStateLocked();
				ReleaseWriterLease();
				return false;
			}
			RecordLocation location{
				.path = active.path,
				.offset = offset,
				.totalSize = layout.totalSize,
				.sequence = sequence,
				.generation = active.generation,
				.logicalKey = a_entry.logicalKey,
				.exactKey = a_entry.exactKey,
				.metadata = a_entry.metadata,
				.bytecodeOffset = layout.bytecodeOffset,
				.bytecodeSize = a_entry.bytecode.size(),
			};
			active.records.push_back(location);
			active.validSize += layout.totalSize;
			active.fileSize = active.validSize;
			++active.nextSequence;

			stats.totalBytes = stats.totalBytes >= removedTailBytes ? stats.totalBytes - removedTailBytes + layout.totalSize : layout.totalSize;
			stats.corruptTailBytes = stats.corruptTailBytes >= removedTailBytes ? stats.corruptTailBytes - removedTailBytes : 0;
			IndexRecord(location);
#ifdef CSX_SHADER_CACHE_PACK_TESTING
			if (ConsumeTestFailurePoint(TestFailurePoint::DuringAppendIndexPublication))
				throw std::runtime_error("injected exception during shader pack append index publication");
#endif
			auto& compatibleRecords = recordsByLogical[location.logicalKey];
			std::erase_if(compatibleRecords, [&](const RecordLocation& a_record) {
				return a_record.exactKey == location.exactKey;
			});
			compatibleRecords.insert(compatibleRecords.begin(), location);
			return true;
		} catch (const std::exception& e) {
			if (admissionPending || mutationStarted) {
				InvalidateStateLocked();
				ReleaseWriterLease();
			}
			try {
				SetError(a_error, e.what());
			} catch (...) {
			}
			return false;
		} catch (...) {
			if (admissionPending || mutationStarted) {
				InvalidateStateLocked();
				ReleaseWriterLease();
			}
			try {
				SetError(a_error, "unknown shader pack append failure");
			} catch (...) {
			}
			return false;
		}
	}

	bool Store::Checkpoint(std::string* a_error)
	{
		try {
			std::shared_lock lock(mutex);
			if (!opened) {
				SetError(a_error, "shader pack is not open");
				return false;
			}
			if (!DurableFlush(active.path)) {
				SetError(a_error, "failed to durably checkpoint shader pack records");
				return false;
			}
			return true;
		} catch (const std::exception& e) {
			SetError(a_error, e.what());
			return false;
		} catch (...) {
			SetError(a_error, "unknown shader pack checkpoint failure");
			return false;
		}
	}

	Stats Store::GetStats() const
	{
		std::shared_lock lock(mutex);
		return stats;
	}

	bool Store::ShouldCompact(double a_minimumFragmentation, std::uint64_t a_minimumSupersededBytes) const
	{
		std::shared_lock lock(mutex);
		return opened && fallback.exists && stats.supersededBytes >= a_minimumSupersededBytes && stats.Fragmentation() >= a_minimumFragmentation;
	}

	bool Store::ProtectFallbackRecords(
		std::span<RecordLocation*> a_records,
		std::vector<std::byte>& a_buffer,
		bool& a_mutated,
		std::string* a_error)
	{
		if (a_records.empty())
			return true;
		if (a_records.size() > (std::numeric_limits<std::uint64_t>::max)() - active.nextSequence) {
			SetError(a_error, "shader pack recovery record sequence is exhausted");
			return false;
		}
		std::ifstream source(fallback.path, std::ios::binary);
		if (!CheckGeneration(source, fallback.generation, a_error))
			return false;

		// An interrupted rotation must leave every live variant on disk. Keep the
		// original copy order even though recovery appends to the active file.
		auto offset = active.validSize;
		auto sequence = active.nextSequence;
		auto end = offset;
		for (const auto* record : a_records) {
			if (!CheckedAdd(end, record->totalSize) || !std::in_range<std::streamoff>(end)) {
				SetError(a_error, "shader pack recovery exceeds file offset limits");
				return false;
			}
		}
		a_mutated = true;
		if (active.fileSize != active.validSize)
			std::filesystem::resize_file(active.path, active.validSize);
		std::ofstream output(active.path, std::ios::binary | std::ios::app);
		for (auto* location : a_records) {
			if (!ReadRecord(source, *location, a_buffer, a_error) || !CopyRecord(output, a_buffer, sequence, a_error))
				return false;
			location->bytecodeOffset = offset + (location->bytecodeOffset - location->offset);
			location->offset = offset;
			location->sequence = sequence++;
			location->generation = active.generation;
			offset += location->totalSize;
		}
		output.close();
		if (!output || !DurableFlush(active.path) || std::filesystem::file_size(active.path) != end) {
			SetError(a_error, "failed to checkpoint shader variants before reusing the fallback");
			return false;
		}
		return true;
	}

	bool Store::Compact(std::string* a_error)
	{
		InitializeProgress compactionProgress = InitializeProgress::Unchanged;
		bool recoveryStarted = false;
		std::unique_lock lock(mutex, std::defer_lock);
		try {
			lock.lock();
			auto failAfterMutation = [&](std::string_view a_fallbackError = {}) noexcept {
				InvalidateStateLocked();
				ReleaseWriterLease();
				if (!a_fallbackError.empty()) {
					try {
						SetError(a_error, std::string(a_fallbackError));
					} catch (...) {
					}
				}
				return false;
			};
			if (!opened || !fallback.exists) {
				SetError(a_error, "both fixed A/B files are required for compaction");
				return false;
			}
			if (active.generation == (std::numeric_limits<std::uint64_t>::max)()) {
				SetError(a_error, "shader pack generation is exhausted");
				return false;
			}
			if (std::filesystem::file_size(active.path) != active.fileSize ||
				(fallback.valid && std::filesystem::file_size(fallback.path) != fallback.fileSize)) {
				SetError(a_error, "shader pack size changed after indexing");
				return false;
			}

			// Oldest first keeps newest-compatible lookup stable after renumbering.
			std::vector<RecordLocation*> ordered;
			ordered.reserve(exactIndex.size());
			for (auto& [_, record] : exactIndex) {
				if (record.shipped)
					ordered.push_back(&record);
			}
			for (auto& [_, record] : runtimeByLogical)
				ordered.push_back(&record);
			std::ranges::sort(ordered, {}, &RecordLocation::Order);

			const auto current = std::ranges::find(ordered, active.generation, &RecordLocation::generation);
			std::vector<std::byte> buffer;
			std::ifstream source(active.path, std::ios::binary);
			if (!CheckGeneration(source, active.generation, a_error))
				return false;
			// Reject source damage before destroying a populated fallback.
			if (!fallback.records.empty()) {
				for (auto it = current; it != ordered.end(); ++it) {
					if (!ReadRecord(source, **it, buffer, a_error))
						return false;
				}
			}
			if (!ProtectFallbackRecords({ ordered.begin(), current }, buffer, recoveryStarted, a_error))
				return recoveryStarted ? failAfterMutation() : false;
			ScannedFile target{ .path = fallback.path, .exists = fallback.exists };
			if (!InitializeEmpty(target, active.generation + 1, a_error, &compactionProgress))
				return recoveryStarted || compactionProgress != InitializeProgress::Unchanged ? failAfterMutation() : false;
			// Close the stream before any failure path releases the writer lease.
			auto writeTarget = [&] {
				std::ofstream output(target.path, std::ios::binary | std::ios::app);
				std::uint64_t sequence = 1;
				for (const auto* record : ordered) {
					if (!ReadRecord(source, *record, buffer, a_error) || !CopyRecord(output, buffer, sequence++, a_error))
						return false;
#ifdef CSX_SHADER_CACHE_PACK_TESTING
					if (ConsumeTestFailurePoint(TestFailurePoint::DuringCompactionCopy)) {
						SetError(a_error, "injected failure during shader pack compaction copy");
						return false;
					}
#endif
				}
				output.close();
				if (!output || !DurableFlush(target.path)) {
					SetError(a_error, "failed to durably checkpoint compacted shader pack");
					return false;
				}
				return true;
			};
			if (!writeTarget())
				return failAfterMutation();
			if (!OpenLocked(false, a_error)) {
				ReleaseWriterLease();
				return false;
			}
			if (active.generation != target.generation || stats.liveRecordCount != ordered.size() ||
				stats.recordCount != ordered.size() || active.fileSize != active.validSize)
				return failAfterMutation("compacted shader pack did not reopen with all retained records");
			return true;
		} catch (const std::exception& e) {
			if (recoveryStarted || compactionProgress != InitializeProgress::Unchanged) {
				InvalidateStateLocked();
				ReleaseWriterLease();
			}
			try {
				SetError(a_error, e.what());
			} catch (...) {
			}
			return false;
		} catch (...) {
			if (recoveryStarted || compactionProgress != InitializeProgress::Unchanged) {
				InvalidateStateLocked();
				ReleaseWriterLease();
			}
			try {
				SetError(a_error, "unknown shader pack compaction failure");
			} catch (...) {
			}
			return false;
		}
	}

	ResetDisposition Store::Reset(std::string* a_error)
	{
		bool barrierCommitted = false;
		bool admissionPending = false;
		InitializeProgress resetProgress = InitializeProgress::Unchanged;
		std::unique_lock lock(mutex, std::defer_lock);
		try {
			lock.lock();
			admissionPending = !opened;
			if (admissionPending) {
				if (!OpenLocked(false, a_error)) {
					ReleaseWriterLease();
					return ResetDisposition::FailedBeforeCommit;
				}
				admissionPending = false;
			}
			if (!active.exists || !fallback.exists) {
				SetError(a_error, "both fixed A/B files are required to reset a managed shader pack");
				return ResetDisposition::FailedBeforeCommit;
			}
			if (active.generation > (std::numeric_limits<std::uint64_t>::max)() - 2) {
				SetError(a_error, "shader pack generation is exhausted");
				return ResetDisposition::FailedBeforeCommit;
			}

			// Write and verify a reset barrier into the inactive generation first.
			// The +2 gap makes RebuildIndexes ignore the previous generation even if
			// cleanup of that old file is interrupted.
			ScannedFile resetTarget = fallback;
			if (!InitializeEmpty(resetTarget, active.generation + 2, a_error, &resetProgress)) {
				if (resetProgress == InitializeProgress::Unchanged)
					return ResetDisposition::FailedBeforeCommit;

				const bool durableBarrier = resetProgress == InitializeProgress::Durable;
				std::string initializationError;
				if (a_error)
					initializationError.swap(*a_error);
				InvalidateStateLocked();
				ReleaseWriterLease();
				try {
					SetError(a_error, std::format(
										  "managed pack reset {} but could not establish a verified authoritative generation{}{}",
										  durableBarrier ? "barrier committed" : "mutation is commit-uncertain",
										  initializationError.empty() ? "" : ": ",
										  initializationError));
				} catch (...) {
					try {
						SetError(a_error, durableBarrier ?
											  "managed pack reset barrier committed but verification failed; detailed diagnostic unavailable" :
											  "managed pack reset mutation is commit-uncertain; detailed diagnostic unavailable");
					} catch (...) {
					}
				}
				return ResetDisposition::CommittedDegraded;
			}
			barrierCommitted = true;
			if (!OpenLocked(false, a_error)) {
				ReleaseWriterLease();
				if (a_error && a_error->empty())
					*a_error = "managed pack reset committed but the authoritative empty generation could not be reopened";
				else if (a_error)
					*a_error = "managed pack reset committed but reopen failed: " + *a_error;
				return ResetDisposition::CommittedDegraded;
			}

			// The reset is already durable and authoritative. Clearing the superseded
			// file is cleanup only; a failure must not invalidate the new empty store.
			ScannedFile oldGeneration = fallback;
			std::string cleanupError;
			auto retainAuthoritativeReset = [&]() noexcept {
				opened = active.valid;
				fallback.valid = false;
				fallback.generation = 0;
				fallback.fileSize = 0;
				fallback.validSize = 0;
				fallback.nextSequence = 1;
				fallback.diagnostic.clear();
				fallback.records.clear();
				ClearIndexes();
				stats = {
					.available = opened,
					.activeGeneration = active.generation,
					.totalBytes = active.fileSize,
					.corruptTailBytes = active.fileSize - active.validSize,
				};
			};
			auto reportCleanupFailure = [&](std::string_view a_detail) noexcept {
				retainAuthoritativeReset();
				try {
#ifdef CSX_SHADER_CACHE_PACK_TESTING
					if (ConsumeTestFailurePoint(TestFailurePoint::ThrowDuringResetCleanupDiagnostic))
						throw std::runtime_error("injected exception during shader pack reset cleanup diagnostic");
#endif
					SetError(a_error, std::format(
										  "managed pack reset committed; superseded generation cleanup failed{}{}",
										  a_detail.empty() ? "" : ": ",
										  a_detail));
				} catch (...) {
					try {
						SetError(a_error, "managed pack reset committed; superseded generation cleanup failed; detailed diagnostic unavailable");
					} catch (...) {
					}
				}
				return ResetDisposition::CommittedDegraded;
			};
			InitializeProgress cleanupProgress = InitializeProgress::Unchanged;
			try {
				if (!InitializeEmpty(
						oldGeneration,
						active.generation - 1,
						&cleanupError,
						&cleanupProgress,
						InitializePurpose::ResetCleanup))
					return reportCleanupFailure(cleanupError);
			} catch (const std::exception& e) {
				return reportCleanupFailure(e.what());
			} catch (...) {
				return reportCleanupFailure("unknown cleanup exception");
			}
			bool finalReopened = false;
#ifdef CSX_SHADER_CACHE_PACK_TESTING
			if (ConsumeTestFailurePoint(TestFailurePoint::BeforeFinalResetReopen)) {
				InvalidateStateLocked();
				SetError(a_error, "injected failure before final shader pack reset reopen");
			} else
#endif
			{
				finalReopened = OpenLocked(false, a_error);
			}
			if (!finalReopened) {
				ReleaseWriterLease();
				if (a_error && a_error->empty())
					*a_error = "managed pack reset committed but final reopen failed";
				else if (a_error)
					*a_error = "managed pack reset committed but final reopen failed: " + *a_error;
				return ResetDisposition::CommittedDegraded;
			}
			return ResetDisposition::Complete;
		} catch (const std::exception& e) {
			const bool changedOrCommitted = barrierCommitted || resetProgress != InitializeProgress::Unchanged;
			if (lock.owns_lock()) {
				InvalidateStateLocked();
				ReleaseWriterLease();
			}
			try {
				SetError(a_error, std::format(
									  "managed pack reset {} after an exception: {}",
									  barrierCommitted || resetProgress == InitializeProgress::Durable ?
										  "barrier committed" :
									  changedOrCommitted ? "mutation is commit-uncertain" :
														   "failed before mutation",
									  e.what()));
			} catch (...) {
			}
			return changedOrCommitted ? ResetDisposition::CommittedDegraded : ResetDisposition::FailedBeforeCommit;
		} catch (...) {
			const bool changedOrCommitted = barrierCommitted || resetProgress != InitializeProgress::Unchanged;
			if (lock.owns_lock()) {
				InvalidateStateLocked();
				ReleaseWriterLease();
			}
			try {
				SetError(a_error,
					barrierCommitted || resetProgress == InitializeProgress::Durable ?
						"managed pack reset barrier committed before an unknown exception" :
					changedOrCommitted ?
						"managed pack reset mutation is commit-uncertain after an unknown exception" :
						"unknown shader pack reset failure before mutation");
			} catch (...) {
			}
			return changedOrCommitted ? ResetDisposition::CommittedDegraded : ResetDisposition::FailedBeforeCommit;
		}
	}
}
