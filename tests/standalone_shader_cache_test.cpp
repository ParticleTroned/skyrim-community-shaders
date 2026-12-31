#include "Diagnostics/AsyncShaderDetail.h"
#include "Diagnostics/RuntimeDetailJson.h"
#include "reverse_z_test_stub.h"

#include "Utils/CacheRollbackState.h"
#include "Utils/CompileDedupe.h"
#include "Utils/CryptoHash.h"
#include "Utils/ShaderCacheManifest.h"
#include "Utils/ShaderCachePack.h"
#include "Utils/ShaderCompileContext.h"
#include "Utils/ShaderDebugInfo.h"
#include "Utils/ShaderDefines.h"
#include "Utils/ShaderInclude.h"
#include "Utils/ShaderSourceProvenance.h"
#include "Utils/SharedShaderBlob.h"
#include "Utils/StringUtils.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/spdlog.h>
#include <sstream>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <winrt/base.h>

#include <ClibUtil/detail/SimpleIni.h>

namespace Plugin
{
	inline constexpr std::string_view VERSION_LABEL = "test-version";
}
namespace BuildProvenance
{
	std::string_view GetBuildId() { return "test-build"; }
	std::string GetArtifactSha256() { return "test-artifact"; }
	std::string_view GetShaderCacheAbiId() { return "test-abi"; }
	std::string compilerIdentity = "content-test-fxc";
	std::string GetShaderCompilerIdentity() { return compilerIdentity; }
}
namespace logger = spdlog;
namespace SIE
{
	namespace AsyncDetail = CSX::ProfilerRecording::AsyncShaderDetail;
	using ShaderPhase = CSX::ProfilerRecording::RuntimeDetail::ShaderPreparationPhase;
	class ShaderCache;
}
struct TestState
{
	struct Defines
	{
		std::vector<std::pair<std::string, std::string>> defines;
	};
	bool developer = false;
	std::atomic_uint32_t frameCountAtomic{};
	std::atomic_bool enablePartialPrecision = false, enableAvoidFlowControl = false;
	std::shared_ptr<Defines> snapshot = std::make_shared<Defines>();
	bool IsDeveloperMode() const { return developer; }
	bool blockInfoWrite = false;
	void WriteDiskCacheInfo(CSimpleIniA& ini) const
	{
		ini.SetBoolValue("VR", "Enabled", true);
		if (blockInfoWrite)
			std::filesystem::create_directories("Data/ShaderCache/Info.ini");
	}
	auto GetShaderDefinesSnapshot() const { return snapshot; }
};
namespace globals
{
	TestState* state;
	SIE::ShaderCache* shaderCache;
	namespace d3d
	{
		ID3D11Device* device;
	}
}
namespace Util
{
	std::string WStringToString(const std::wstring& value) { return std::filesystem::path(value).string(); }
	std::string DefinesToString(std::span<const D3D_SHADER_MACRO> macros) { return ShaderDefines::Serialize(macros); }
}
namespace Util::FileHelpers
{
	bool WriteTextFileAtomic(const std::filesystem::path&, std::string_view, std::string&, bool = true, bool = true);
	// clang-format off
#include "standalone_file_direct.h"
#include "standalone_file_atomic.h"
	// clang-format on
}
namespace CSX::Api
{
	struct Compatibility
	{
		std::string canonical;
		std::string digest;
	};
	std::string externalCompatibility = "test-contract";
	Compatibility GetShaderCompatibilityRequirementSet(const std::string&, const std::string&) { return { externalCompatibility, Util::CryptoHash::Sha256Hex(externalCompatibility) }; }
}
namespace SIE
{
#include "standalone_source_digest.h"

	std::shared_mutex g_diskCacheMutationMutex;
	static bool WriteDiskCacheInfoLocked();
	std::mutex g_standaloneCacheIOMutex;
	uint64_t testDiskGeneration = 0;
	bool managed = false, managedAvailable = false, failRead = false, failWrite = false;
	int writes = 0, manifestFlushes = 0;
	std::string globalIdentity = "test-abi";
	std::string reuseIdentity = "content-test-abi";
	struct Snapshot
	{
		Util::ContentHash::Hash128 digest;
		Util::ContentHash::Hash128 reuseAbiDigest;
	};
	Snapshot CaptureGlobalCompileState() { return { Util::ContentHash::HashString(globalIdentity), Util::ContentHash::HashString(reuseIdentity) }; }
	uint64_t GetDiskCacheGeneration() { return testDiskGeneration; }
	void AdvanceDiskCacheGeneration() { ++testDiskGeneration; }
	void DiscardShaderCacheManifestLocked() { GetShaderCacheManifest().Clear(); }
	auto resetResult = Util::ShaderCachePack::ResetDisposition::Complete;
	auto ResetManagedShaderPacks() { return resetResult; }
	bool ManagedShaderPackLayoutPresent() { return managed; }
	std::string GetShaderPackFamily(const std::wstring&) { return "Standalone"; }
	struct Pack
	{
		std::unordered_map<std::string, winrt::com_ptr<ID3DBlob>> blobs;
	};
	Pack packs[2];
	Pack* GetShaderPackStore(bool developer) { return managedAvailable ? &packs[developer ? 1 : 0] : nullptr; }
	ID3DBlob* LoadShaderBlobFromPack(Pack& pack, bool, const std::wstring& path,
		const std::filesystem::path&, const Util::ContentHash::Hash128& compileDigest,
		std::optional<Util::ContentHash::Hash128> sourceDigest)
	{
		if (failRead)
			throw std::runtime_error("injected pack read failure");
		const auto key = GetManifestKey(path) + Util::ContentHash::CombineHashes(*sourceDigest, compileDigest).ToHex();
		const auto it = pack.blobs.find(key);
		if (it == pack.blobs.end())
			return nullptr;
		it->second->AddRef();
		return it->second.get();
	}
	enum class ContentReuseSource
	{
		None,
		ActiveCache
	};
	unsigned contentLookups = 0;
	winrt::com_ptr<ID3DBlob> FindReusableShaderBlob(const Util::ShaderContentReuse::Identity& identity,
		bool, const std::wstring& path, const std::filesystem::path&, const Util::ContentHash::Hash128&,
		uint64_t generation, ContentReuseSource& source, bool standalone)
	{
		assert(standalone);
		++contentLookups;
		if (generation != testDiskGeneration || managed)
			return nullptr;
		const auto record = GetShaderCacheManifest().GetContentKey(GetManifestKey(path));
		if (!record || !Util::ShaderContentReuse::Matches(*record, identity))
			return nullptr;
		auto blob = ReadVerifiedCachedShaderBlob(path);
		if (!blob || !Util::ShaderContentReuse::Verify(*record,
						 std::string_view(static_cast<const char*>(blob->GetBufferPointer()), blob->GetBufferSize())))
			return nullptr;
		source = ContentReuseSource::ActiveCache;
		return blob;
	}
	class ShaderCache
	{
	public:
		using RollbackState = Util::CacheRollbackState::Snapshot;
		Util::CacheRollbackState rollbackState;
		std::mutex cacheLifecycleMutex;
		std::vector<std::string> heldMismatchDefines;
		Util::ShaderCachePack::ResetDisposition DeleteDiskCache();
		std::atomic_bool enabled{ true }, held{ false }, skipUnchanged{ true }, menuLoaded{ false };
		std::atomic_bool& isDiskCache = enabled;
		auto GetRollbackFlags() const { return rollbackState.GetFlags(); }
		auto GetRollbackState() const { return rollbackState.GetSnapshot(); }
		bool UpdateDiskCacheInfo(RollbackState& state, bool requireActive = false);
		void WriteDiskCacheInfo();
		void SetDiskCache(bool value);
		struct Compilation
		{
			std::mutex compilationMutex;
			std::atomic_uint64_t generation = 0;
		} compilationSet;
		bool IsDiskCache() const { return enabled; }
		bool IsDiskCacheActive() const { return enabled && !held && GetRollbackFlags().AllowsDiskCache(); }
		bool IsSkipUnchangedShaders() const { return skipUnchanged; }
		bool IsTaskStale(std::optional<uint64_t> value) const { return value && *value != compilationSet.generation; }
		bool CompileStandaloneShaderCached(const Util::StandaloneShaderRequest&,
			const std::function<winrt::com_ptr<ID3DBlob>()>&, const std::function<bool(ID3DBlob*)>&,
			const std::function<winrt::com_ptr<ID3DBlob>(const std::string&)>& = {});
		void PersistCompiledShaderBlob(ID3DBlob* blob, bool developer, const std::wstring& path,
			const std::filesystem::path&, const Util::ContentHash::Hash128& looseDigest,
			const Util::ContentHash::Hash128& packDigest, const Util::ContentHash::Hash128& sourceDigest,
			uint64_t generation, bool flush, std::optional<Util::ShaderContentReuse::Identity> content = std::nullopt)
		{
			if (!IsDiskCacheActive() || generation != testDiskGeneration)
				return;
			if (failWrite)
				throw std::runtime_error("injected cache write failure");
			if (auto* pack = GetShaderPackStore(developer)) {
				pack->blobs[GetManifestKey(path) + Util::ContentHash::CombineHashes(sourceDigest, packDigest).ToHex()].copy_from(blob);
			} else if (!managed) {
				std::filesystem::create_directories(std::filesystem::path(path).parent_path());
				if (!WriteCachedShaderBlob(path, blob))
					return;
				auto& manifest = GetShaderCacheManifest();
				manifest.Set(GetManifestKey(path), Util::ContentHash::CombineHashes(sourceDigest, looseDigest).ToHex(),
					content ? std::optional{ Util::ShaderContentReuse::Bind(*content,
								  std::string_view(static_cast<const char*>(blob->GetBufferPointer()), blob->GetBufferSize())) } :
							  std::nullopt);
				assert(flush);
				assert(manifest.Save());
				++manifestFlushes;
			} else
				return;
			++writes;
		}
	};
	// clang-format off
#include "standalone_compile_key.h"
#include "standalone_cache_under_test.h"
#include "standalone_cache_paths.h"
#include "standalone_cache_info.h"
#include "standalone_cache_toggle.h"
#include "standalone_cache_cleanup.h"
#include "standalone_cache_clear.h"
	// clang-format on
}
#include "d3d_resource_naming.h"
namespace
{
	bool injectSizedError = false;
	bool injectAllocationFailure = false, injectInvalidBytecode = false, injectWrongStage = false;
	unsigned compilerCalls = 0;
	const D3D_SHADER_MACRO* lastCompilerMacros = nullptr;
	ID3DInclude* lastCompilerIncludes = nullptr;
	UINT lastCompilerFlags = 0;
	HRESULT CompileForTest(LPCWSTR path, const D3D_SHADER_MACRO* macros, ID3DInclude* include,
		LPCSTR entry, LPCSTR target, UINT flags, UINT flags2, ID3DBlob** blob, ID3DBlob** errors)
	{
		++compilerCalls;
		lastCompilerMacros = macros;
		lastCompilerIncludes = include;
		lastCompilerFlags = flags;
		if (injectAllocationFailure)
			return E_OUTOFMEMORY;
		if (injectInvalidBytecode) {
			assert(SUCCEEDED(D3DCreateBlob(4, blob)));
			std::memset((*blob)->GetBufferPointer(), 0, 4);
			return S_OK;
		}
		if (injectWrongStage) {
			constexpr auto compute = "[numthreads(1,1,1)] void main() {}";
			return D3DCompile(compute, std::strlen(compute), "wrong-stage", nullptr, nullptr, "main", "cs_5_0", flags, 0, blob, errors);
		}
		if (!injectSizedError)
			return D3DCompileFromFile(path, macros, include, entry, target, flags, flags2, blob, errors);
		constexpr std::string_view message = "unterminated-error";
		assert(SUCCEEDED(D3DCreateBlob(message.size(), errors)));
		std::memcpy((*errors)->GetBufferPointer(), message.data(), message.size());
		return E_FAIL;
	}
	HRESULT CompileSnapshotForTest(LPCVOID source, SIZE_T size, LPCSTR name,
		const D3D_SHADER_MACRO* macros, ID3DInclude* include, LPCSTR entry,
		LPCSTR target, UINT flags, UINT flags2, ID3DBlob** blob, ID3DBlob** errors)
	{
		++compilerCalls;
		lastCompilerMacros = macros;
		lastCompilerIncludes = include;
		lastCompilerFlags = flags;
		return D3DCompile(source, size, name, macros, include, entry, target,
			flags, flags2, blob, errors);
	}
}
namespace Util
{
#include "standalone_failures_under_test.h"
#define D3DCompileFromFile CompileForTest
#define D3DCompile CompileSnapshotForTest
#include "standalone_consumer_under_test.h"
#include "standalone_d3d_under_test.h"
#undef D3DCompile
#undef D3DCompileFromFile
}
struct GrassBucketRenderer
{
	struct Impl
	{
		winrt::com_ptr<ID3DBlob> signature;
		void CompileSignature();
	};
};
namespace DX
{
	void ThrowIfFailed(HRESULT result) { winrt::check_hresult(result); }
}
#include "standalone_grass_signature.h"
namespace
{
	void Write(const std::filesystem::path& path, std::string_view text)
	{
		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		file << text;
		assert(file.good());
	}
	void VerifyLooseBlobIO(ID3DBlob* a_blob)
	{
		const std::wstring path = L"Data/ShaderCache/AtomicTests/test.cso";
		assert(!SIE::ReadCachedShaderBlob(path));
		assert(SIE::WriteCachedShaderBlob(path, a_blob));
		const std::string original(static_cast<const char*>(a_blob->GetBufferPointer()), a_blob->GetBufferSize());
		auto verifyOriginal = [&] {
			const auto read = SIE::ReadCachedShaderBlob(path);
			assert(read && read->GetBufferSize() == original.size());
			assert(std::memcmp(read->GetBufferPointer(), original.data(), original.size()) == 0);
		};
		verifyOriginal();

		std::vector<std::string> malformed{ "", original.substr(0, 31), original.substr(0, original.size() - 1), original + "x" };
		auto badMagic = original;
		badMagic[0] = 'X';
		malformed.push_back(badMagic);
		auto badLength = original;
		const uint32_t impossibleSize = 0xffffffff;
		std::memcpy(badLength.data() + 24, &impossibleSize, sizeof(impossibleSize));
		malformed.push_back(badLength);
		for (const auto& bytes : malformed) {
			Write(path, bytes);
			assert(!SIE::ReadCachedShaderBlob(path));
			assert(std::filesystem::exists(path));
			assert(SIE::WriteCachedShaderBlob(path, a_blob));
			verifyOriginal();
		}

		winrt::com_ptr<ID3DBlob> replacement;
		constexpr std::string_view replacementSource = "float4 main() : SV_Target { return 0; }";
		assert(SUCCEEDED(D3DCompile(replacementSource.data(), replacementSource.size(), nullptr, nullptr, nullptr,
			"main", "ps_5_0", 0, 0, replacement.put(), nullptr)));
		{
			winrt::file_handle held(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
			assert(held);
			assert(!SIE::WriteCachedShaderBlob(path, replacement.get()));
		}
		verifyOriginal();
		for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(path).parent_path()))
			assert(entry.path().extension() != ".tmp");
		assert(SIE::WriteCachedShaderBlob(path, replacement.get()));
		const auto replaced = SIE::ReadCachedShaderBlob(path);
		assert(replaced && replaced->GetBufferSize() == replacement->GetBufferSize());
		assert(std::memcmp(replaced->GetBufferPointer(), replacement->GetBufferPointer(), replaced->GetBufferSize()) == 0);
	}

	void VerifyDiskClear(SIE::ShaderCache& cache)
	{
		using enum Util::ShaderCachePack::ResetDisposition;
		const auto& root = SIE::DiskCachePath();
		const auto& previous = SIE::PreviousDiskCachePath();
		std::filesystem::create_directories(root);
		std::filesystem::create_directories(previous);
		Write(root / "old.pso", "old");
		Write(previous / "Info.ini", "previous");
		{
			winrt::file_handle locked(CreateFileW((root / "old.pso").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
			assert(locked && cache.DeleteDiskCache() == FailedBeforeCommit);
			assert(SIE::HasDiskCacheInfo(previous) && !SIE::HasDiskCacheInfo(root));
		}
		assert(cache.DeleteDiskCache() == Complete);
		assert(!std::filesystem::exists(root / "old.pso") && !std::filesystem::exists(previous));
		CSimpleIniA info;
		info.SetUnicode();
		assert(info.LoadFile((root / "Info.ini").c_str()) >= 0);
		assert(info.GetValue("Cache", "ShaderCacheABI", "") == BuildProvenance::GetShaderCacheAbiId());
		assert(info.GetBoolValue("VR", "Enabled", false));

		SIE::managed = true;
		Write(root / "Optimized.A.CSXPACK", "protected");
		Write(root / "PACKMANIFEST.JSON", "protected");
		Write(root / "legacy.pso", "old");
		SIE::resetResult = PartiallyCommitted;
		assert(cache.DeleteDiskCache() == PartiallyCommitted);
		assert(std::filesystem::exists(root / "legacy.pso"));
		SIE::resetResult = Complete;
		assert(cache.DeleteDiskCache() == Complete);
		assert(!std::filesystem::exists(root / "legacy.pso") && SIE::HasDiskCacheInfo(root));
		assert(std::filesystem::exists(root / "Optimized.A.CSXPACK") && std::filesystem::exists(root / "PACKMANIFEST.JSON"));
		SIE::managed = false;
		cache.SetDiskCache(false);
		assert(cache.DeleteDiskCache() == Complete && !std::filesystem::exists(root));
		cache.WriteDiskCacheInfo();
		assert(!std::filesystem::exists(root));
		cache.menuLoaded = true;
		cache.SetDiskCache(true);
		assert(cache.IsDiskCacheActive() && SIE::HasDiskCacheInfo(root));

		globals::state->blockInfoWrite = true;
		assert(cache.DeleteDiskCache() == CommittedDegraded);
		assert(cache.GetRollbackFlags().diskCacheHeld && !cache.IsDiskCacheActive());
		cache.SetDiskCache(false);
		assert(cache.DeleteDiskCache() == Complete);
		cache.SetDiskCache(true);
		assert(!cache.IsDiskCache());
		globals::state->blockInfoWrite = false;
		assert(cache.DeleteDiskCache() == Complete);
		cache.menuLoaded = false;
		cache.SetDiskCache(true);
		assert(cache.IsDiskCacheActive() && !SIE::HasDiskCacheInfo(root));

		auto restored = cache.GetRollbackState();
		restored.flags.featureSetRevertPending = true;
		cache.rollbackState.Publish(restored);
		cache.WriteDiskCacheInfo();
		assert(!SIE::HasDiskCacheInfo(root));
		cache.rollbackState.Publish({});
		globals::state->blockInfoWrite = true;
		cache.WriteDiskCacheInfo();
		assert(!cache.IsDiskCacheActive() && cache.GetRollbackFlags().diskCacheHeld);
		globals::state->blockInfoWrite = false;
		assert(cache.DeleteDiskCache() == Complete && cache.IsDiskCacheActive());
		assert(SIE::HasDiskCacheInfo(root));
	}

	struct IsolatedFiles
	{
		std::filesystem::path previous = std::filesystem::current_path();
		std::filesystem::path root = previous / ("standalone-cache-test-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
		IsolatedFiles()
		{
			assert(std::filesystem::create_directory(root));
			std::filesystem::current_path(root);
			std::filesystem::create_directories("Data/Shaders/Common");
		}
		~IsolatedFiles()
		{
			std::filesystem::current_path(previous);
			std::filesystem::remove_all(root);
		}
	};
}
void VerifyExactBytecodeConsumer(SIE::ShaderCache& cache, ID3D11Device* device)
{
	constexpr auto path = L"Data/Shaders/exact-inputs.hlsl";
	Write(path, "#if defined(VR) || defined(PSHADER) || defined(EXTRA) || defined(D3DCOMPILE_DEBUG)\n#error Unexpected injected macro\n#endif\nfloat4 main() : SV_Target { return 1; }\n");
	const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
	globals::state->developer = true;
	cache.enabled = cache.skipUnchanged = true;
	cache.held = false;
	unsigned accepted = 0;
	bool rejectOnce = false;
	winrt::com_ptr<ID3DBlob> retained;
	auto consume = [&](ID3DBlob* blob) -> HRESULT {
		retained = nullptr;
		++accepted;
		if (std::exchange(rejectOnce, false))
			return E_INVALIDARG;
		winrt::com_ptr<ID3D11PixelShader> shader;
		const auto result = device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, shader.put());
		if (SUCCEEDED(result))
			retained.copy_from(blob);
		return result;
	};
	auto run = [&](ID3DInclude* includes = nullptr) {
		return Util::UseCachedShaderBytecode(path, "ps_5_0", flags, includes, consume);
	};
	auto before = compilerCalls;
	assert(SUCCEEDED(run()) && retained && compilerCalls == before + 1);
	assert(!lastCompilerMacros && !lastCompilerIncludes && lastCompilerFlags == flags);
	winrt::com_ptr<ID3DBlob> baseline;
	assert(SUCCEEDED(D3DCompileFromFile(path, nullptr, nullptr, "main", "ps_5_0", flags, 0, baseline.put(), nullptr)));
	assert(retained->GetBufferSize() == baseline->GetBufferSize());
	assert(std::memcmp(retained->GetBufferPointer(), baseline->GetBufferPointer(), baseline->GetBufferSize()) == 0);
	before = compilerCalls;
	assert(SUCCEEDED(run()) && compilerCalls == before);
	rejectOnce = true;
	const auto acceptsBefore = accepted;
	assert(SUCCEEDED(run()) && compilerCalls == before + 1 && accepted == acceptsBefore + 2);
	before = compilerCalls;
	assert(SUCCEEDED(run(D3D_COMPILE_STANDARD_FILE_INCLUDE)) && compilerCalls == before + 1);
	assert(!lastCompilerIncludes && !lastCompilerMacros && lastCompilerFlags == flags);
	before = compilerCalls;
	cache.enabled = false;
	assert(SUCCEEDED(run()) && compilerCalls == before + 1);
	globals::shaderCache = nullptr;
	assert(SUCCEEDED(run()) && compilerCalls == before + 2);
	globals::shaderCache = &cache;
	injectAllocationFailure = true;
	assert(run() == E_OUTOFMEMORY);
	injectAllocationFailure = false;
	assert(Util::UseCachedShaderBytecode(path, "ps_5_0", flags, nullptr, [](ID3DBlob*) { return E_OUTOFMEMORY; }) == E_OUTOFMEMORY);
	assert(Util::UseCachedShaderBytecode(path, "ps_5_0", flags, nullptr, [](ID3DBlob*) -> HRESULT { throw std::bad_alloc(); }) == E_OUTOFMEMORY);
	assert(Util::UseCachedShaderBytecode(nullptr, "ps_5_0", flags, nullptr, consume) == E_INVALIDARG);
	assert(Util::UseCachedShaderBytecode(path, nullptr, flags, nullptr, consume) == E_INVALIDARG);
	assert(Util::UseCachedShaderBytecode(path, "ps_5_0", flags, nullptr, {}) == E_INVALIDARG);
	assert(Util::UseCachedShaderBytecode(path, "ps_5_0", flags, reinterpret_cast<ID3DInclude*>(2), consume) == E_INVALIDARG);
	cache.enabled = true;
	Write(path, "float4 main() : SV_Target { return 2; }\n");
	before = compilerCalls;
	assert(SUCCEEDED(run()) && compilerCalls == before + 1);
}

void VerifyGrassSignature()
{
	constexpr std::string_view source =
#include "standalone_grass_source.h"
		;
	const auto path = "Data/Shaders/GrassOptimizations/GrassInstanceSignatureVS.hlsl";
	std::filesystem::create_directories(std::filesystem::path(path).parent_path());
	Write(path, source);
	GrassBucketRenderer::Impl grass;
	auto before = compilerCalls;
	grass.CompileSignature();
	assert(grass.signature && compilerCalls == before + 1);
	grass.signature = nullptr;
	before = compilerCalls;
	grass.CompileSignature();
	assert(grass.signature && compilerCalls == before);
	std::string changed(source);
	const auto semantic = changed.find("TEXCOORD7");
	assert(semantic != std::string::npos);
	changed.replace(semantic, std::string_view("TEXCOORD7").size(), "COLOR1");
	Write(path, changed);
	grass.signature = nullptr;
	bool rejected = false;
	try {
		grass.CompileSignature();
	} catch (const winrt::hresult_error&) {
		rejected = true;
	}
	assert(rejected && !grass.signature);
}

struct ShaderDetailClock
{
	using time_point = std::chrono::steady_clock::time_point;
	static inline std::uint64_t reads{};
	static time_point now() noexcept { return time_point(std::chrono::microseconds(++reads)); }
};

void VerifyShaderPreparationLifecycle()
{
	namespace Detail = CSX::ProfilerRecording::RuntimeDetail;
	using Probe = Detail::BasicShaderPreparationProbe<ShaderDetailClock>;
	using Phase = Detail::ShaderPreparationPhase;
	const std::string longEntry = std::string(127, 'a') + "\xc3\xa9";
	const std::string longDefine(4096, 'x');
	const std::array<D3D_SHADER_MACRO, 2> macros{ { { "LONG", longDefine.c_str() }, { nullptr, nullptr } } };
	const Util::StandaloneShaderRequest request{ L"Data/Shaders/test.hlsl", macros, "hs_5_0", longEntry.c_str() };
	Detail::Stop();
	int calls = 0;
	assert(Probe::Measure(nullptr, Phase::Compiler, [&] { return ++calls; }) == 1);
	assert(!Detail::Current(5000) && !Detail::Latest());
	assert(ShaderDetailClock::reads == 0);
	Detail::Start();
	Detail::SetEnabled(true);
	auto* pending = Detail::Current(5000);
	{
		Probe probe(*pending, request);
		probe.BytecodeSource("source");
		assert(Probe::Measure(&probe, Phase::Compiler, [&] { return ++calls; }) == 2);
		assert(Probe::Measure(&probe, Phase::Compiler, [&] { return ++calls; }) == 3);
		assert(!probe.Finish(false));
	}
	assert(pending->shaderCompilerCalls == 2 && pending->shaderPreparationFailures == 1);
	const auto& first = pending->shaderPreparations[0];
	assert(!first.metadataFailed && first.entryPoint == longEntry && first.defines == Util::ShaderDefines::Serialize(request.macros));
	try {
		Probe probe(*pending, request);
		Probe::Measure(&probe, Phase::BytecodeConsumer, [] { throw std::runtime_error("consumer failure"); });
		assert(false);
	} catch (const std::runtime_error&) {}
	assert(pending->shaderPreparationCount == 2 && pending->shaderPreparationFailures == 2);
	assert(!pending->shaderPreparations[1].completed && pending->shaderPreparations[1].cpuMs[1]);
	for (unsigned i = 0; i < 10; ++i) {
		auto variant = request;
		const auto entry = "variant" + std::to_string(i);
		variant.entryPoint = entry.c_str();
		Probe probe(*pending, variant);
		probe.Finish(true);
	}
	Detail::Publish(5000);
	const auto fullInventory = Detail::ToJson(Detail::Latest())["shaderPreparation"];
	assert(fullInventory["requestsDetail"].size() == 12 && fullInventory["permutationDetailsComplete"] == true);
	assert(fullInventory["requestsDetail"][11]["entryPoint"] == "variant9");
	pending->shaderPreparations.resize(Detail::kMaximumShaderPreparations);
	pending->shaderPreparationCount = Detail::kMaximumShaderPreparations;
	for (auto& saved : pending->shaderPreparations)
		saved.elapsedMs = 100000;
	{
		Probe probe(*pending, request);
		probe.Finish(true);
	}
	assert(pending->shaderPreparationCount == Detail::kMaximumShaderPreparations + 1 && pending->shaderPreparations[0].elapsedMs == 100000);
	pending->shaderPreparations[3].elapsedMs = 0;
	{
		Probe probe(*pending, request);
		probe.Finish(true);
	}
	assert(pending->shaderPreparations[3].ordinal == Detail::kMaximumShaderPreparations + 2 && pending->shaderPreparations.size() == Detail::kMaximumShaderPreparations);
	Detail::Publish(5000);
	const auto retained = Detail::Latest();
	const auto json = Detail::ToJson(retained);
	assert(json["shaderPreparation"]["omittedRequests"] == 2 && !json.dump().empty());
	std::uint64_t stoppedClock{};
	{
		Probe stale(*pending, request);
		Detail::Stop();
		stoppedClock = ShaderDetailClock::reads;
		Detail::Start();
		Detail::SetEnabled(true);
		pending = Detail::Current(5000);
		Probe::Measure(&stale, Phase::Compiler, [&] { ++calls; });
		stale.Finish(true);
	}
	assert(pending->shaderPreparationCount == 0 && ShaderDetailClock::reads == stoppedClock);
	{
		Probe stopped(*pending, request);
		Probe::Measure(&stopped, Phase::Compiler, [&] {
			Detail::Stop();
			stoppedClock = ShaderDetailClock::reads;
		});
		Probe::Measure(&stopped, Phase::BytecodeConsumer, [&] { ++calls; });
		stopped.Finish(true);
	}
	assert(pending->shaderPreparationCount == 0 && !Detail::Latest() && ShaderDetailClock::reads == stoppedClock);
	assert(Detail::ToJson(retained)["shaderPreparation"]["requests"] == Detail::kMaximumShaderPreparations + 2);
	Detail::Start();
	Detail::SetEnabled(true);
	std::thread worker([] { assert(!Detail::Current(5000)); });
	worker.join();
	assert(Detail::Current(5000)->shaderPreparationCount == 0 && Detail::Buffer::otherThreads == 1);
	const std::string oversizedDefine(Detail::kMaximumShaderMetadataBytes + 1, 'x');
	const std::array<D3D_SHADER_MACRO, 1> oversizedMacros{ { { "OVERSIZED", oversizedDefine.c_str() } } };
	auto oversized = request;
	oversized.macros = oversizedMacros;
	{
		Probe probe(*Detail::Current(6000), oversized);
		probe.Finish(true);
	}
	Detail::Publish(6000);
	const auto limited = Detail::ToJson(Detail::Latest())["shaderPreparation"];
	assert(limited["requests"] == 1 && limited["omittedRequests"] == 1 && limited["permutationDetailsComplete"] == false);
	const std::string budgetFillingDefine(Detail::kMaximumShaderMetadataBytes - 128, 'x');
	const std::array<D3D_SHADER_MACRO, 1> budgetMacros{ { { "FILL", budgetFillingDefine.c_str() } } };
	auto fillsBudget = request;
	fillsBudget.entryPoint = "main";
	fillsBudget.macros = budgetMacros;
	pending = Detail::Current(7000);
	{
		Probe probe(*pending, fillsBudget);
		probe.Finish(true);
	}
	assert(pending->shaderPreparations.size() == 1 && pending->shaderMetadataBytes <= Detail::kMaximumShaderMetadataBytes);
	{
		Probe slower(*pending, request);
		Probe::Measure(&slower, Phase::Compiler, [] {});
		slower.Finish(true);
	}
	assert(pending->shaderPreparations.size() == 1 && pending->shaderPreparations[0].ordinal == 2 &&
		   pending->shaderMetadataBytes <= Detail::kMaximumShaderMetadataBytes);
	Detail::Stop();
}

void VerifyBoundedShaderDefines()
{
	const std::array<D3D_SHADER_MACRO, 3> macros{ { { "EXTRA", "1" }, { "UTF8", "\xc3\xa9" }, { nullptr, nullptr } } };
	const auto encoded = Util::ShaderDefines::Serialize(macros);
	assert(Util::ShaderDefines::SerializeBounded(macros, encoded.size()) == encoded);
	assert(!Util::ShaderDefines::SerializeBounded(macros, encoded.size() - 1));
	assert(Util::ShaderDefines::SerializeBounded({}, 0) == "");
	const std::string large(256 * 1024 + 1, 'x');
	const std::array<D3D_SHADER_MACRO, 1> oversized{ { { "LARGE", large.c_str() } } };
	assert(!Util::ShaderDefines::SerializeBounded(oversized, 256 * 1024));
	const std::array<D3D_SHADER_MACRO, 3> terminated{ { { "EXTRA", "1" }, { nullptr, nullptr }, { "IGNORED", large.c_str() } } };
	assert(Util::ShaderDefines::SerializeBounded(terminated, 16) == Util::ShaderDefines::Serialize(terminated));
}

void VerifyAsyncStandalone(SIE::ShaderCache& cache)
{
	namespace Async = CSX::ProfilerRecording::AsyncShaderDetail;
	namespace Detail = CSX::ProfilerRecording::RuntimeDetail;
	auto session = std::make_shared<Async::Session>(std::make_shared<Async::Signal>());
	Async::current.store(session);
	Detail::Start();
	Detail::SetEnabled(true);
	Write("Data/Shaders/async-test.hlsl", "float4 main() : SV_Target { return VALUE; }");
	const std::vector<std::pair<const char*, const char*>> defines{ { "VALUE", "3" } };
	cache.enabled = true;
	const auto compileAndCreate = [&] {
		winrt::com_ptr<ID3D11DeviceChild> shader;
		shader.attach(Util::CompileShader(L"Data/Shaders/async-test.hlsl", defines, "ps_5_0"));
		assert(shader);
	};
	for (bool cold : { true, false }) {
		std::jthread worker(compileAndCreate);
		worker.join();
		const auto events = session->Drain();
		assert(events.size() == 4);
		assert(std::string_view(events[0].state) == "observed" && std::string_view(events[1].state) == "started");
		assert(std::string_view(events[2].state) == "inputs" && events[2].preparation.profile == "ps_5_0");
		const auto& completion = events.back();
		assert(std::string_view(completion.state) == "completed" && completion.preparation.succeeded);
		assert(completion.preparation.compilerCalls == (cold ? 1 : 0) && completion.preparation.consumerCalls == 1);
		assert(std::string_view(completion.preparation.bytecodeSource) == (cold ? "source" : "diskCache"));
		assert(events[0].id == completion.id && completion.thread != GetCurrentThreadId());
	}
	Detail::Publish(globals::state->frameCountAtomic);
	assert(Detail::Latest()->shaderPreparationCount == 0 && Detail::Latest()->otherThreadObservations == 0);
	Async::Stop(session);
	Detail::Stop();
	std::jthread disabled(compileAndCreate);
	disabled.join();
	assert(session->Drain().empty() && session->Counters().jobs == 2);
}

int main()
{
	IsolatedFiles files;
	TestState state;
	SIE::ShaderCache cache;
	globals::state = &state;
	globals::shaderCache = &cache;
	VerifyDiskClear(cache);
	{
		std::array<D3D_SHADER_MACRO, 5> macros{ { { "EXTRA", "1" }, { "PSHADER", "" }, { "WINPC", "" }, { "DX11", "" }, { nullptr, nullptr } } };
		const Util::StandaloneShaderRequest request{ L"Data/Shaders/test.hlsl", macros, "ps_5_0", "main", 34818, false };
		assert(SIE::BuildStandaloneCompileKey(request).packDigest.ToHex() == "86afdff32904f1c54f253703a78b0748");
	}
	winrt::com_ptr<ID3D11Device> device;
	winrt::com_ptr<ID3D11DeviceContext> context;
	assert(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
		D3D11_SDK_VERSION, device.put(), nullptr, context.put())));
	globals::d3d::device = device.get();
	Write("Data/Shaders/Common/value.hlsli", "#define VALUE 1\n");
	constexpr auto source = "#include \"Common/value.hlsli\"\nfloat4 main() : SV_Target { return VALUE + EXTRA; }\nfloat4 alternate() : SV_Target { return VALUE; }\n";
	Write("Data/Shaders/test.hlsl", source);
	const std::vector<std::pair<const char*, const char*>> defines{ { "EXTRA", "1" } };
	namespace Detail = CSX::ProfilerRecording::RuntimeDetail;
	auto run = [&](bool shouldCompile, const auto& macros, const char* entry = "main") {
		const auto frameNumber = ++state.frameCountAtomic;
		Util::ShaderCompileTiming timing;
		winrt::com_ptr<ID3D11DeviceChild> shader;
		shader.attach(Util::CompileShader(L"Data/Shaders/test.hlsl", macros, "ps_5_0", entry, &timing));
		assert(shader);
		assert((timing.bytecodeCompilationQpcTicks > 0) == shouldCompile);
		assert(timing.d3dObjectCreationQpcTicks > 0);
		UINT length = 0;
		assert(SUCCEEDED(shader->GetPrivateData(Util::WKPDID_D3DDebugObjectNameT, &length, nullptr)) && length > 0);
		if (Detail::Enabled()) {
			Detail::Publish(frameNumber);
			const auto json = Detail::ToJson(Detail::Latest());
			const auto& work = json["shaderPreparation"];
			assert(work["requests"] == 1 && work["failures"] == 0);
			const auto& saved = work["requestsDetail"][0];
			assert(saved["source"] == "Data/Shaders/test.hlsl" && saved["profile"] == "ps_5_0" && saved["entryPoint"] == entry);
			assert(saved["compilerCalls"] == (shouldCompile ? 1 : 0) && saved["consumerCalls"] == 1);
			assert(saved["cpuPhasesMs"]["compiler"].is_number() == shouldCompile);
			assert(saved["cpuPhasesMs"]["bytecodeConsumer"].is_number() && saved["succeeded"] == true);
			assert(saved["elapsedMs"].get<double>() >= saved["cpuPhasesMs"]["bytecodeConsumer"].get<double>());
		}
	};
	run(true, defines);
	assert(!Detail::Latest() && Detail::Buffer::generation == 0 && Detail::Buffer::otherThreads == 0);
	assert(SIE::writes == 1 && SIE::manifestFlushes == 1);
	SIE::GetShaderCacheManifest().Load("Data/ShaderCache/Manifest.json");
	Detail::Start();
	Detail::SetEnabled(true);
	run(false, defines);
	const auto includeTime = std::filesystem::last_write_time("Data/Shaders/Common/value.hlsli");
	Write("Data/Shaders/Common/value.hlsli", "#define VALUE 2\n");
	std::filesystem::last_write_time("Data/Shaders/Common/value.hlsli", includeTime);
	run(true, defines);
	run(false, defines);
	const auto sourceTime = std::filesystem::last_write_time("Data/Shaders/test.hlsl");
	Write("Data/Shaders/test.hlsl", std::string(source) + "// changed source\n");
	std::filesystem::last_write_time("Data/Shaders/test.hlsl", sourceTime);
	run(false, defines);
	run(true, defines, "alternate");
	run(false, defines, "alternate");
	const std::vector<std::pair<const char*, const char*>> changed{ { "EXTRA", "2" } };
	run(true, changed);
	run(false, changed);
	state.developer = true;
	run(true, defines);
	run(false, defines);
	state.enablePartialPrecision = true;
	run(true, defines);
	state.enablePartialPrecision = false;
	state.enableAvoidFlowControl = true;
	run(true, defines);
	state.enableAvoidFlowControl = false;
	run(false, defines);
	state.developer = false;
	Detail::Stop();
	run(false, defines);
	assert(!Detail::Latest());
	state.snapshot->defines.emplace_back("GLOBAL_TEST", "1");
	run(true, defines);
	run(false, defines);
	state.snapshot = std::make_shared<TestState::Defines>();
	cache.skipUnchanged = false;
	run(true, defines);
	run(true, defines);
	cache.skipUnchanged = true;
	run(false, defines);
	int before = SIE::writes;
	cache.enabled = false;
	run(true, defines);
	run(true, defines);
	assert(SIE::writes == before);
	cache.enabled = true;
	cache.held = true;
	run(true, defines);
	assert(SIE::writes == before);
	cache.held = false;
	for (const auto& entry : std::filesystem::directory_iterator("Data/ShaderCache/Standalone"))
		Write(entry.path(), "invalid bytecode");
	run(true, defines);
	run(false, defines);
	SIE::GetShaderCacheManifest().Clear();
	run(true, defines);
	run(false, defines);
	SIE::managed = true;
	before = SIE::writes;
	run(true, defines);
	assert(SIE::writes == before);
	SIE::managedAvailable = true;
	run(true, defines);
	run(false, defines);
	state.developer = true;
	run(true, defines);
	run(false, defines);
	state.developer = false;
	SIE::failRead = true;
	run(true, defines);
	SIE::failRead = false;
	SIE::globalIdentity = "changed-abi";
	SIE::failWrite = true;
	run(true, defines);
	SIE::failWrite = false;
	run(true, defines);
	run(false, defines);
	SIE::managed = SIE::managedAvailable = false;

	std::array<D3D_SHADER_MACRO, 2> macros{ { { "EXTRA", "1" }, { nullptr, nullptr } } };
	Util::StandaloneShaderRequest request{ L"Data/Shaders/test.hlsl", macros, "ps_5_0", "main", D3DCOMPILE_OPTIMIZATION_LEVEL3, false };
	int compiles = 0, creations = 0;
	auto compile = [&] {
		++compiles;
		winrt::com_ptr<ID3DBlob> blob, errors;
		Util::CustomInclude include;
		assert(SUCCEEDED(D3DCompileFromFile(request.source.c_str(), macros.data(), &include, request.entryPoint,
			request.profile, request.flags, 0, blob.put(), errors.put())));
		return blob;
	};
	auto create = [&](ID3DBlob* blob) {
		++creations;
		winrt::com_ptr<ID3D11PixelShader> shader;
		return SUCCEEDED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, shader.put()));
	};
	VerifyLooseBlobIO(compile().get());
	Detail::Start();
	Detail::SetEnabled(true);
	before = SIE::writes;
	assert(cache.CompileStandaloneShaderCached(request, [&] { auto blob = compile(); ++SIE::testDiskGeneration; return blob; }, create));
	assert(SIE::writes == before);
	assert(cache.CompileStandaloneShaderCached(request, [&] { auto blob = compile(); ++cache.compilationSet.generation; return blob; }, create));
	assert(SIE::writes == before);
	assert(cache.CompileStandaloneShaderCached(request, [&] {
		auto blob = compile(); Write("Data/Shaders/Common/value.hlsli", "#define VALUE 3\n"); return blob; }, create));
	assert(SIE::writes == before);
	assert(!cache.CompileStandaloneShaderCached(request, compile, [](ID3DBlob*) { return false; }));
	assert(SIE::writes == before);
	assert(!cache.CompileStandaloneShaderCached(request, [] { return winrt::com_ptr<ID3DBlob>{}; }, create));
	assert(SIE::writes == before);
	assert(cache.CompileStandaloneShaderCached(request, compile, create));
	const auto warmCompiles = compiles;
	assert(cache.CompileStandaloneShaderCached(request, compile, create));
	assert(compiles == warmCompiles);
	const auto warmCreates = creations;
	++state.frameCountAtomic;
	bool rejectOnce = true;
	assert(cache.CompileStandaloneShaderCached(request, compile, [&](ID3DBlob* blob) {
		if (std::exchange(rejectOnce, false)) {
			++creations;
			return false;
		}
		return create(blob);
	}));
	assert(compiles == warmCompiles + 1 && creations == warmCreates + 2);
	Detail::Publish(state.frameCountAtomic);
	const auto rejectedJson = Detail::ToJson(Detail::Latest())["shaderPreparation"]["requestsDetail"][0];
	assert(rejectedJson["compilerCalls"] == 1 && rejectedJson["consumerCalls"] == 2 && rejectedJson["consumerRejections"] == 1);
	assert(rejectedJson["bytecodeSource"] == "source" && rejectedJson["succeeded"] == true);
	Detail::Stop();
	const auto identity = SIE::BuildStandaloneCompileKey(request).packDigest;
	auto variant = request;
	variant.entryPoint = "alternate";
	assert(identity != SIE::BuildStandaloneCompileKey(variant).packDigest);
	variant = request;
	variant.profile = "vs_5_0";
	assert(identity != SIE::BuildStandaloneCompileKey(variant).packDigest);
	variant = request;
	variant.flags ^= D3DCOMPILE_DEBUG;
	assert(identity != SIE::BuildStandaloneCompileKey(variant).packDigest);
	variant = request;
	variant.source = L"Data/Shaders/another.hlsl";
	assert(identity != SIE::BuildStandaloneCompileKey(variant).packDigest);
	for (const bool managed : { false, true }) {
		SIE::managed = SIE::managedAvailable = managed;
		for (const bool debugInfo : { false, true }) {
			request.flags = D3DCOMPILE_OPTIMIZATION_LEVEL3 | (debugInfo ? D3DCOMPILE_DEBUG : 0);
			const auto key = SIE::BuildStandaloneCompileKey(request);
			request.flags ^= D3DCOMPILE_DEBUG;
			const auto wrongSymbols = compile();
			request.flags ^= D3DCOMPILE_DEBUG;
			const auto digest = SIE::GetShaderContentDigest(request.source, SIE::ShaderSourceRoot(), true);
			assert(digest);
			cache.PersistCompiledShaderBlob(wrongSymbols.get(), request.developerMode, key.diskPath,
				request.source, key.looseDigest, key.packDigest, *digest, SIE::testDiskGeneration, true);
			const auto beforeAdmission = compiles;
			assert(cache.CompileStandaloneShaderCached(request, compile, create));
			assert(compiles == beforeAdmission + 1);
			assert(cache.CompileStandaloneShaderCached(request, compile, create));
			assert(compiles == beforeAdmission + 1);
			cache.skipUnchanged = false;
			const auto beforeMismatch = SIE::writes;
			assert(cache.CompileStandaloneShaderCached(request, [&] { return wrongSymbols; }, create));
			assert(SIE::writes == beforeMismatch);
			cache.skipUnchanged = true;
		}
	}
	SIE::managed = SIE::managedAvailable = false;
	{
		// Comment edits miss the exact cache but keep the same expanded program.
		Util::CustomInclude include;
		request.includes = &include;

		const std::string shaderSource = "float4 main() : SV_Target { return float4(1,0,0,1); }\n";
		const auto commented = [&](std::string_view comment) { return "// " + std::string(comment) + "\n" + shaderSource; };
		unsigned snapshots = 0;
		auto snapshot = [&](const std::string& expanded) {
			++snapshots;
			winrt::com_ptr<ID3DBlob> blob, errors;
			assert(SUCCEEDED(D3DCompile(expanded.data(), expanded.size(), request.source.string().c_str(),
				nullptr, nullptr, request.entryPoint, request.profile, request.flags, 0, blob.put(), errors.put())));
			return blob;
		};
		Write(request.source, commented("initial"));
		assert(cache.CompileStandaloneShaderCached(request, compile, create, snapshot));
		assert(snapshots == 1);
		const auto lookups = SIE::contentLookups;
		assert(cache.CompileStandaloneShaderCached(request, compile, create, snapshot));
		assert(snapshots == 1 && SIE::contentLookups == lookups);
		Write(request.source, commented("first change"));
		assert(cache.CompileStandaloneShaderCached(request, compile, create, snapshot));
		assert(snapshots == 1 && SIE::contentLookups == lookups + 1);
		Write(request.source, commented("second change"));
		bool reject = true;
		const auto beforeReject = compiles;
		assert(cache.CompileStandaloneShaderCached(request, compile, [&](ID3DBlob* blob) { return std::exchange(reject, false) ? false : create(blob); }, snapshot));
		assert(compiles == beforeReject + 1);
		Write(request.source, commented("third change"));
		BuildProvenance::compilerIdentity = "different-fxc";
		assert(cache.CompileStandaloneShaderCached(request, compile, create, snapshot));
		assert(snapshots == 2);
		Write(request.source, commented("fourth change"));
		SIE::reuseIdentity = "different-runtime-abi";
		assert(cache.CompileStandaloneShaderCached(request, compile, create, snapshot));
		assert(snapshots == 3);
		Write(request.source, commented("fifth change"));
		const auto beforeDisabled = SIE::contentLookups;
		cache.skipUnchanged = false;
		assert(cache.CompileStandaloneShaderCached(request, compile, create, snapshot));
		assert(snapshots == 3 && SIE::contentLookups == beforeDisabled);
		cache.skipUnchanged = true;
		Write(request.source, commented("sixth change"));
		const auto beforeUnstable = SIE::writes;
		assert(cache.CompileStandaloneShaderCached(request, compile, create, [&](const std::string& expanded) {
			Write(request.source, shaderSource + "// edited during compile\n");
			return snapshot(expanded);
		}));
		assert(snapshots == 4 && SIE::writes == beforeUnstable);
	}
	std::ostringstream capturedLog;
	auto previousLogger = spdlog::default_logger();
	auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(capturedLog);
	auto sizedLogger = std::make_shared<spdlog::logger>("sized-error", sink);
	sizedLogger->set_pattern("%v");
	spdlog::set_default_logger(sizedLogger);
	cache.enabled = false;
	HRESULT reported = S_OK;
	injectAllocationFailure = true;
	assert(!Util::CompileShader(L"Data/Shaders/test.hlsl", defines, "ps_5_0", "main", reported) && reported == E_OUTOFMEMORY);
	injectAllocationFailure = false;
	winrt::com_ptr<ID3D11DeviceChild> allocationRecovered;
	allocationRecovered.attach(Util::CompileShader(L"Data/Shaders/test.hlsl", defines, "ps_5_0", "main", reported));
	assert(allocationRecovered && reported == S_OK);
	injectInvalidBytecode = true;
	assert(!Util::CompileShader(L"Data/Shaders/test.hlsl", defines, "ps_5_0", "main", reported) && reported == E_INVALIDARG);
	injectInvalidBytecode = false;
	capturedLog.str("");
	injectSizedError = true;
	assert(!Util::CompileShader(L"Data/Shaders/test.hlsl", defines, "ps_5_0", "main", reported) && reported == E_FAIL);
	constexpr std::string_view expectedError = "Shader compilation failed:\n\nunterminated-error";
	assert(capturedLog.str().starts_with(expectedError));
	const auto ending = capturedLog.str().substr(expectedError.size());
	assert(ending == "\n" || ending == "\r\n");
	injectSizedError = false;
	const auto failedCompileCalls = compilerCalls;
	winrt::com_ptr<ID3D11DeviceChild> recovered;
	recovered.attach(Util::CompileShader(L"Data/Shaders/test.hlsl", defines, "ps_5_0"));
	assert(recovered && compilerCalls == failedCompileCalls + 1);
	spdlog::set_default_logger(previousLogger);
	cache.enabled = true;
	assert(!Util::CompileShader(nullptr, defines, "ps_5_0"));
	assert(!Util::CompileShader(L"Data/Shaders/test.hlsl", defines, "unsupported"));
	Write("Data/Shaders/test.hlsl", "not a valid shader");
	assert(!Util::CompileShader(L"Data/Shaders/test.hlsl", defines, "ps_5_0"));
	std::filesystem::remove("Data/Shaders/test.hlsl");
	assert(!Util::CompileShader(L"Data/Shaders/test.hlsl", defines, "ps_5_0"));
	Write("Data/Shaders/precache.hlsl", "float4 main() : SV_Target { return 1; }");
	const auto beforePrecache = compilerCalls;
	assert(Util::PrecacheShader(L"Data/Shaders/precache.hlsl", defines, "ps_5_0"));
	assert(compilerCalls == beforePrecache + 1);
	assert(Util::PrecacheShader(L"Data/Shaders/precache.hlsl", defines, "ps_5_0"));
	assert(compilerCalls == beforePrecache + 1);
	winrt::com_ptr<ID3D11DeviceChild> fromPrecache;
	fromPrecache.attach(Util::CompileShader(L"Data/Shaders/precache.hlsl", defines, "ps_5_0"));
	assert(fromPrecache && compilerCalls == beforePrecache + 1);
	assert(!Util::PrecacheShader(nullptr, defines, "ps_5_0"));
	assert(!Util::PrecacheShader(L"Data/Shaders/missing.hlsl", defines, "ps_5_0"));
	for (auto* policy : { &cache.enabled, &cache.held, &cache.skipUnchanged }) {
		const bool previous = *policy;
		*policy = !previous;
		const auto callsBeforePolicy = compilerCalls;
		assert(!Util::PrecacheShader(L"Data/Shaders/precache.hlsl", defines, "ps_5_0"));
		assert(compilerCalls == callsBeforePolicy);
		*policy = previous;
	}
	{
		Write("Data/Shaders/captured.hlsl", "float4 main() : SV_Target { return CAPTURED_VALUE; }");
		const auto original = state.snapshot;
		state.snapshot = std::make_shared<TestState::Defines>();
		state.snapshot->defines.emplace_back("CAPTURED_VALUE", "1");
		const auto captured = Util::CaptureShaderCompileContext();
		assert(!captured.defines.empty() && captured.defines.front().first == "VR");
		state.snapshot = std::make_shared<TestState::Defines>();
		state.snapshot->defines.emplace_back("CAPTURED_VALUE", "invalid_value");
		std::vector<std::pair<const char*, const char*>> exact;
		for (const auto& [name, value] : captured.defines)
			exact.emplace_back(name.c_str(), value.c_str());
		if (captured.reverseZ)
			exact.emplace_back("REVERSE_Z", "1");
		exact.emplace_back("PSHADER", "");
		exact.emplace_back("WINPC", "");
		exact.emplace_back("DX11", "");
		const auto callsBeforeRecorded = compilerCalls;
		assert(Util::PrecacheShader(captured, L"Data/Shaders/captured.hlsl", exact, "ps_5_0", "main"));
		assert(compilerCalls == callsBeforeRecorded + 1);
		assert(!Util::PrecacheShader(captured, L"Data/Shaders/captured.hlsl", exact, "x", "main"));
		assert(compilerCalls == callsBeforeRecorded + 1);
		winrt::com_ptr<ID3D11DeviceChild> capturedShader;
		capturedShader.attach(Util::CompileShader(captured, L"Data/Shaders/captured.hlsl", {}, "ps_5_0", "main"));
		assert(capturedShader && compilerCalls == callsBeforeRecorded + 1);
		state.snapshot = original;
	}
	// Force the direct-compile boundary, then reject corrupt or wrong-stage bytes without persisting them.
	const auto previousCompilerIdentity = BuildProvenance::compilerIdentity;
	BuildProvenance::compilerIdentity.clear();
	Write("Data/Shaders/precache-invalid.hlsl", "float4 main() : SV_Target { return 2; }");
	const auto writesBeforeInvalid = SIE::writes;
	injectInvalidBytecode = true;
	assert(!Util::PrecacheShader(L"Data/Shaders/precache-invalid.hlsl", defines, "ps_5_0"));
	injectInvalidBytecode = false;
	injectWrongStage = true;
	assert(!Util::PrecacheShader(L"Data/Shaders/precache-invalid.hlsl", defines, "ps_5_0"));
	injectWrongStage = false;
	assert(SIE::writes == writesBeforeInvalid);
	assert(Util::PrecacheShader(L"Data/Shaders/precache-invalid.hlsl", defines, "ps_5_0"));
	BuildProvenance::compilerIdentity = previousCompilerIdentity;
	VerifyExactBytecodeConsumer(cache, device.get());
	VerifyGrassSignature();
	VerifyShaderPreparationLifecycle();
	VerifyBoundedShaderDefines();
	VerifyAsyncStandalone(cache);
	std::cout << "Standalone shader cache: real compiler/WARP, warm reuse, identities, source/include edits, policies, corruption, atomic replacement and invalidation passed\n";
}
