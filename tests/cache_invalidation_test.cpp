#ifdef NDEBUG
#	undef NDEBUG
#endif

#include "Utils/CacheInvalidation.h"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace
{
	class TempDirectory
	{
	public:
		TempDirectory()
		{
			const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
			path = std::filesystem::temp_directory_path() /
			       ("csx-cache-invalidation-" + std::to_string(nonce));
			[[maybe_unused]] const bool created = std::filesystem::create_directories(path);
			assert(created);
		}

		~TempDirectory()
		{
			std::error_code error;
			std::filesystem::remove_all(path, error);
		}

		std::filesystem::path path;
	};

	void Write(const std::filesystem::path& a_path, std::string_view a_contents)
	{
		std::filesystem::create_directories(a_path.parent_path());
		std::ofstream stream(a_path);
		assert(stream.is_open());
		stream << a_contents;
		assert(stream.good());
	}

	void TestCacheInfoLoadFailure()
	{
		using namespace Util::CacheInvalidation;
		TempDirectory temp;
		const auto cache = temp.path / "ShaderCache";
		assert(ClassifyCacheInfoFailure(cache) == CacheInfoFailure::ColdStart);
		assert(!std::filesystem::exists(cache));

		std::filesystem::create_directory(cache);
		assert(ClassifyCacheInfoFailure(cache) == CacheInfoFailure::ColdStart);
		Write(cache / "Lighting/1.pso", "blob");
		assert(ClassifyCacheInfoFailure(cache) == CacheInfoFailure::MissingMetadata);

		// A failed open of an existing file must not authorize deletion.
		Write(cache / "Info.ini", "[Cache]\nShaderCacheABI=valid\n");
		assert(ClassifyCacheInfoFailure(cache) == CacheInfoFailure::Unreadable);
		assert(ClassifyCacheInfoFailure(cache / "Info.ini") == CacheInfoFailure::Unreadable);
		assert(std::filesystem::exists(cache / "Lighting/1.pso"));

		const auto invalid = temp.path / "Invalid";
		std::filesystem::create_directories(invalid / "Info.ini");
		assert(ClassifyCacheInfoFailure(invalid) == CacheInfoFailure::Unreadable);
	}

	void TestMissingContract()
	{
		using namespace Util::CacheInvalidation;
		const std::vector<FeatureState> features{
			{ "VR", "VR", true, "1", "VR", "" },
			{ "Water", "Water", true, "1", "WATER", "" }
		};
		for (const auto& abi : { std::optional<std::string>{}, std::optional<std::string>{ "" } }) {
			const auto missing = ClassifyMismatches("current", std::nullopt, "abi", abi, "compiler", std::nullopt, features, {});
			assert(missing.size() == 1 && missing.front().kind == CacheMismatch::Kind::ShaderAbi);
		}
		const auto changes = ClassifyMismatches("current", std::nullopt, "abi", "abi", "compiler", std::nullopt, features, {});
		assert(changes.size() == features.size());
		for (const auto& change : changes)
			assert(change.kind == CacheMismatch::Kind::EnabledFlip && change.nowPresent);
	}

	void TestResolvedImageSpaceTechnique()
	{
		TempDirectory temp;
		const auto shaders = temp.path / "Shaders";
		const auto cache = temp.path / "ShaderCache";
		Write(shaders / "ISHDR.hlsl", "#if defined(POSTPROCESS)\n#endif\n");
		Write(shaders / "ISBasicCopy.hlsl", "float4 main() { return 0; }\n");
		Write(shaders / "Utility.hlsl", "float4 main() { return 0; }\n");
		Write(cache / "ISHDRTonemapBlendCinematic/37.pso", "blob");
		Write(cache / "ISBasicCopy/68.pso", "blob");

		size_t deleted = 0;
		size_t kept = 0;
		[[maybe_unused]] const bool success = Util::CacheInvalidation::TryPartialInvalidation(
			cache, shaders, { "POSTPROCESS" }, &deleted, &kept);
		assert(success);
		assert(deleted == 1);
		assert(kept == 1);
		assert(!std::filesystem::exists(cache / "ISHDRTonemapBlendCinematic"));
		assert(std::filesystem::exists(cache / "ISBasicCopy/68.pso"));
	}

	void TestUnresolvedImageSpaceTechnique()
	{
		TempDirectory temp;
		const auto shaders = temp.path / "Shaders";
		const auto cache = temp.path / "ShaderCache";
		Write(shaders / "ISCompositeLensFlareVolumetricLighting.hlsl", "float4 main() { return 0; }\n");
		Write(shaders / "Utility.hlsl", "float4 main() { return 0; }\n");
		Write(cache / "ISCompositeLensFlare/72.pso", "blob");

		[[maybe_unused]] const bool success =
			Util::CacheInvalidation::TryPartialInvalidation(cache, shaders, { "POSTPROCESS" });
		assert(success);
		assert(!std::filesystem::exists(cache / "ISCompositeLensFlare"));
	}
}

int main()
{
	TestCacheInfoLoadFailure();
	TestMissingContract();
	TestResolvedImageSpaceTechnique();
	TestUnresolvedImageSpaceTechnique();
	return 0;
}
