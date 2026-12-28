#include "ShaderPackageIncludes.h"
#include "d3d11_shader_test.h"

#include "Features/TerrainTessellation/TerrainTessellationPrewarm.h"
#include <algorithm>
#include <condition_variable>
#include <d3dcompiler.h>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string_view>
#include <tuple>

namespace RE
{
	struct BSShader
	{
		enum class Type
		{
			Lighting,
			Utility
		};
		struct ShaderType
		{
			Type value = Type::Utility;
			Type get() const { return value; }
		} shaderType;
	};
}
#include "Features/TerrainTessellation/TerrainTessellationPipelines.h"

namespace logger
{
	template <class... Args>
	void info(const char*, Args&&...)
	{}
	template <class... Args>
	void warn(const char*, Args&&...)
	{}
}
namespace SIE
{
	struct ShaderCache
	{
		enum class UtilityShaderFlags : uint32_t
		{
			RenderDepth = 1 << 13,
			RenderShadowmap = 1 << 14,
			RenderShadowmapClamped = 1 << 15,
			RenderShadowmapPb = 1 << 16,
			RenderShadowmask = 1 << 21,
			RenderShadowmaskSpot = 1 << 22,
			RenderShadowmaskPb = 1 << 23,
			RenderShadowmaskDpb = 1 << 24,
			OpaqueEffect = 1 << 29
		};
		inline static unsigned lookups = 0;
		std::jthread managementJthread;
		std::atomic_bool enabled{ true };
		std::atomic_bool diskCache{ true }, reuseCache{ true };
		bool IsEnabled() const { return enabled.load(); }
		bool IsDiskCacheActive() const { return diskCache.load(); }
		bool IsSkipUnchangedShaders() const { return reuseCache.load(); }
		struct Pool
		{
			template <class F>
			auto submit_task(F task)
			{
				return std::async(std::launch::async, std::move(task));
			}
		} compilationPool;
		static std::vector<std::pair<std::string, std::string>> GetDescriptorDefines(const RE::BSShader& shader, uint32_t descriptor)
		{
			++lookups;
			std::vector<std::pair<std::string, std::string>> definitions;
			if (shader.shaderType.get() == RE::BSShader::Type::Lighting)
				definitions.emplace_back("TERRAIN_TESSELLATION", "1");
			if (!(descriptor & 16))
				definitions.emplace_back(shader.shaderType.get() == RE::BSShader::Type::Lighting ? "LANDSCAPE" :
																								   (descriptor & 8 ? "RENDER_SHADOWMASK" : descriptor & 4 ? "RENDER_SHADOWMAP" :
																																							"RENDER_DEPTH"),
					"");
			if (descriptor & 1)
				definitions.emplace_back("VR", "1");
			if (descriptor & 2)
				definitions.emplace_back("REVERSE_Z", "1");
			if (descriptor & 32)
				definitions.emplace_back("RENDER_SHADOWMAP_PB", "1");
			return definitions;
		}
	};
}
namespace globals
{
	inline SIE::ShaderCache cache;
	inline auto* shaderCache = &cache;
	struct State
	{
		std::atomic_bool safeMode{ false };
		bool IsSaveLoadSafeModeActive() const { return safeMode.load(); }
	};
	inline State stateValue;
	inline auto* state = &stateValue;
}
namespace
{
	std::mutex compileMutex;
	std::condition_variable compileWake;
	bool blockCompile = false, enteredCompile = false;
	std::atomic_bool failNextCompile{ false };
	std::atomic_uint prewarmCalls{ 0 }, compilesBeforeSecondPrewarm{ 0 };
	bool blockSecondPrewarm = false;
	struct ReleaseCompileBlock
	{
		bool& blocked;
		~ReleaseCompileBlock() { Release(); }
		void Release() const
		{
			std::lock_guard lock(compileMutex);
			blocked = false;
			compileWake.notify_all();
		}
	};
	std::filesystem::path shaderRoot;
	struct IsolatedPrewarmFiles
	{
		std::filesystem::path original = std::filesystem::current_path();
		std::filesystem::path root = std::filesystem::temp_directory_path() / ("csx-terrain-prewarm-" + std::to_string(GetCurrentProcessId()));
		IsolatedPrewarmFiles()
		{
			RequireNewDirectory();
			std::filesystem::create_directories(root / "Data/SKSE/Plugins/CommunityShaders");
			std::filesystem::current_path(root);
		}
		void RequireNewDirectory()
		{
			if (!std::filesystem::create_directory(root))
				throw std::runtime_error("Prewarm test directory already exists");
		}
		~IsolatedPrewarmFiles()
		{
			std::filesystem::current_path(original);
			for (const auto* relative : { "Data/SKSE/Plugins/CommunityShaders/TerrainTessellationPrewarm.json", "Data/SKSE/Plugins/CommunityShaders", "Data/SKSE/Plugins", "Data/SKSE", "Data", "" }) {
				std::error_code error;
				std::filesystem::remove(root / relative, error);
				if (error)
					std::cerr << "Prewarm test cleanup: " << error.message() << '\n';
			}
		}
	};
	using D3D11ShaderTest::Check;
	using Defines = std::vector<std::pair<const char*, const char*>>;
	winrt::com_ptr<ID3D11Device> device;
	std::atomic_uint compiles = 0;
	std::map<std::string, std::vector<std::byte>> stageCode;
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	Microsoft::WRL::ComPtr<ID3DBlob> Compile(const wchar_t* path, const Defines& definitions, const char* target, const char* entry)
	{
		using Key = std::tuple<std::wstring, std::vector<std::pair<std::string, std::string>>, std::string, std::string>;
		static std::map<Key, Microsoft::WRL::ComPtr<ID3DBlob>> cache;
		const Key key{ path, { definitions.begin(), definitions.end() }, target, entry };
		if (const auto found = cache.find(key); found != cache.end())
			return found->second;
		const auto& root = shaderRoot;
		auto includes = PackageIncludes::AllFeatures(root);
		const auto source = root / "features/Terrain Tessellation/Shaders/TerrainTessellation" / std::filesystem::path(path).filename();
		std::vector<D3D_SHADER_MACRO> macros;
		for (const auto& [name, value] : definitions)
			macros.push_back({ name, value });
		macros.push_back({ nullptr, nullptr });
		Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
		const auto result = D3DCompileFromFile(source.c_str(), macros.data(), &includes, entry, target,
			D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		cache.emplace(key, code);
		return code;
	}
}
namespace Util
{
	ID3D11DeviceChild* CompileShader(const wchar_t* path, const Defines& definitions, const char* target, const char* entry, ShaderCompileTiming*)
	{
		{
			std::unique_lock lock(compileMutex);
			enteredCompile = true;
			compileWake.notify_all();
			compileWake.wait(lock, [] { return !blockCompile; });
		}
		++compiles;
		if (failNextCompile.exchange(false))
			return nullptr;
		Require(std::string_view(target) == "hs_5_0" || std::ranges::none_of(definitions, [](const auto& define) {
			return std::string_view(define.first) == "TERRAIN_CULLING_MODE";
		}),
			"Culling split the standalone bytecode cache for shared vertex/domain stages");
		const auto code = Compile(path, definitions, target, entry);
		const auto* begin = static_cast<const std::byte*>(code->GetBufferPointer());
		stageCode[target] = { begin, begin + code->GetBufferSize() };
		if (std::string_view(target) == "vs_5_0") {
			winrt::com_ptr<ID3D11VertexShader> shader;
			Check(device->CreateVertexShader(begin, code->GetBufferSize(), nullptr, shader.put()));
			SetResourceName(shader.get(), "TerrainPipelineTest::VS");
			return shader.detach();
		}
		if (std::string_view(target) == "hs_5_0") {
			winrt::com_ptr<ID3D11HullShader> shader;
			Check(device->CreateHullShader(begin, code->GetBufferSize(), nullptr, shader.put()));
			SetResourceName(shader.get(), "TerrainPipelineTest::HS");
			return shader.detach();
		}
		winrt::com_ptr<ID3D11DomainShader> shader;
		Check(device->CreateDomainShader(begin, code->GetBufferSize(), nullptr, shader.put()));
		SetResourceName(shader.get(), "TerrainPipelineTest::DS");
		return shader.detach();
	}
	ShaderCompileContext CaptureShaderCompileContext() { return { device }; }
	ID3D11DeviceChild* CompileShader(const ShaderCompileContext& context, const wchar_t* path, const Defines& definitions, const char* target, const char* entry)
	{
		Require(context.device == device, "Async request lost its owned device");
		return CompileShader(path, definitions, target, entry, nullptr);
	}
	bool PrecacheShader(const ShaderCompileContext&, const wchar_t*, const Defines&, const char*, const char*)
	{
		const auto previousCalls = prewarmCalls.load();
		if (previousCalls == 1)
			compilesBeforeSecondPrewarm.store(compiles.load());
		++prewarmCalls;
		if (previousCalls == 1) {
			std::unique_lock lock(compileMutex);
			compileWake.wait(lock, [] { return !blockSecondPrewarm; });
		}
		return globals::shaderCache->IsDiskCacheActive() && globals::shaderCache->IsSkipUnchangedShaders();
	}

}
#include "terrain_pipeline_under_test.h"

int main(int argc, char** argv)
{
	try {
		shaderRoot = std::filesystem::current_path();
		winrt::com_ptr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
		RE::BSShader utility;
		{
			using enum SIE::ShaderCache::UtilityShaderFlags;
			RE::BSShader lighting{ { RE::BSShader::Type::Lighting } };
			const auto lookups = SIE::ShaderCache::lookups;
			for (auto projection : { 0u, uint32_t(RenderShadowmapClamped), uint32_t(RenderShadowmapPb) }) {
				const auto descriptor = uint32_t(RenderShadowmap) | projection;
				Require(TerrainTessellationPipelines::IsShadowMap(utility, descriptor) &&
							!TerrainTessellationPipelines::IsShadowMap(lighting, descriptor),
					"Shadow classification confused shader families");
				for (auto camera : { RenderDepth, OpaqueEffect, RenderShadowmask, RenderShadowmaskSpot, RenderShadowmaskPb, RenderShadowmaskDpb })
					Require(!TerrainTessellationPipelines::IsShadowMap(utility, descriptor | uint32_t(camera)),
						"Camera depth, masks and opaque effects must retain camera detail");
			}
			Require(!TerrainTessellationPipelines::IsShadowMap(utility, 0) && !TerrainTessellationPipelines::IsShadowMap(utility, uint32_t(RenderShadowmapPb)),
				"Shared utility flags alone must not select shadow detail");
			Require(lookups == SIE::ShaderCache::lookups && compiles == 0, "Pass classification must not look up or compile shader variants");
		}
		{
			TerrainTessellationPipelines pipelines;
			const auto* original = pipelines.Get(utility, 1);
			const auto baseline = *original;
			const auto before = compiles.load();
			pipelines.SetReusePatchSurface(true);
			const auto cached = *pipelines.Get(utility, 1);
			Require(cached.vertex == baseline.vertex && cached.hull != baseline.hull && cached.domain != baseline.domain && compiles == before + 2,
				"Patch reuse must compile matching hull/domain stages while sharing its vertex stage");
			for (uint32_t mode : { 0u, 1u, 2u }) {
				const auto* culling = pipelines.Get(utility, 1, false, false, false, mode);
				const auto* offset = pipelines.Get(utility, 1, true, false, false, mode);
				Require(culling->vertex == cached.vertex && culling->domain == cached.domain && offset->hull == culling->hull,
					"Patch reuse lost stage sharing across culling and offset-depth variants");
			}
			// The cancellation deadline measures worker handoff, excluding cold FXC compilation.
			Require(pipelines.Get(utility, 3), "VR Reverse Z patch-reuse shaders failed to compile");
			const auto warmed = compiles.load();
			for (bool enabled : { false, true, true, false }) {
				pipelines.SetReusePatchSurface(enabled);
				const auto* selected = pipelines.Get(utility, 1);
				Require(selected->domain == (enabled ? cached.domain : baseline.domain) && compiles == warmed,
					"Patch reuse toggle lost its cached variant or repeated compilation");
			}
		}
		if (argc < 2 || std::string_view(argv[1]) != "--async-only") {
			for (uint32_t firstMode : { 1u, 2u }) {
				TerrainTessellationPipelines pipelines;
				const auto before = compiles.load();
				const auto* first = pipelines.Get(utility, 1, false, false, false, firstMode);
				Require(first && first->patchCulling && pipelines.Size() == 1 && compiles == before + 3,
					"A cold enabled pipeline eagerly compiled the disabled hull shader");
				for (const auto& [target, entry] : { std::pair{ "vs_5_0", "TerrainVS" }, std::pair{ "ds_5_0", "TerrainDS" } }) {
					const auto code = Compile(L"TerrainUtility.hlsl", { { "RENDER_DEPTH", "" }, { "VR", "1" } }, target, entry);
					const auto& selected = stageCode.at(target);
					Require(code->GetBufferSize() == selected.size() && std::memcmp(code->GetBufferPointer(), selected.data(), selected.size()) == 0,
						"Enabled-first vertex/domain stages differ from the disabled reference");
				}
				for (uint32_t mode : { 0u, 1u, 2u }) {
					const auto* next = pipelines.Get(utility, 1, false, false, false, mode);
					Require(next && next->vertex == first->vertex && next->domain == first->domain && next->patchCulling == (mode != 0),
						"Cold culling order changed stage sharing or active-culling state");
				}
				Require(compiles == before + 5, "Toggle order compiled more than three hull shaders and shared VS/DS");
				pipelines.Clear();
				const auto beforeOffset = compiles.load();
				const auto* offsetFirst = pipelines.Get(utility, 1, true, false, false, firstMode);
				Require(offsetFirst && compiles == beforeOffset + 4, "Enabled-first offset depth eagerly compiled unused stages");
				for (uint32_t mode : { 0u, 1u, 2u }) {
					const auto* offset = pipelines.Get(utility, 1, true, false, false, mode);
					const auto* normal = pipelines.Get(utility, 1, false, false, false, mode);
					Require(offset->vertex == offsetFirst->vertex && offset->domain == offsetFirst->domain && offset->hull == normal->hull,
						"Enabled-first offset depth lost stage sharing");
				}
				Require(compiles == beforeOffset + 6, "Offset toggle order compiled unused stages");
			}
			{
				TerrainTessellationPipelines pipelines;
				const auto before = compiles.load();
				const auto* first = pipelines.Get(utility, 4 | 32 | 1, false, false, false, 1);
				for (uint32_t mode : { 0u, 1u, 2u }) {
					const auto* next = pipelines.Get(utility, 4 | 32 | 1, false, false, false, mode);
					Require(next && !next->patchCulling && next->vertex == first->vertex && next->hull == first->hull && next->domain == first->domain,
						"Paraboloid fallback compiled or bound unused culling stages");
				}
				const auto lookups = SIE::ShaderCache::lookups;
				for (uint32_t i = 0; i < 100; ++i)
					pipelines.Get(utility, 4 | 32 | 1, false, false, false, i % 3);
				Require(compiles == before + 3 && SIE::ShaderCache::lookups == lookups, "Paraboloid toggles repeated compilation or definition lookup");
			}
			{
				TerrainTessellationPipelines pipelines;
				for (uint32_t descriptor = 0; descriptor < 256; ++descriptor)
					for (uint32_t mode : { 1u, 2u, 0u })
						Require(pipelines.Get(utility, descriptor << 8, false, false, false, mode) != nullptr,
							"Culling choices reduced the native variant capacity");
				bool rejected = false;
				try {
					pipelines.Get(utility, 256 << 8, false, false, false, 1);
				} catch (const std::runtime_error&) {
					rejected = true;
				}
				Require(rejected && pipelines.Size() == 256 * 3, "Native variant capacity is not bounded across culling choices");
				pipelines.Clear();
				Require(pipelines.Size() == 0 && pipelines.Get(utility, 0), "Cache clear did not reset native variant capacity");
			}
			for (uint32_t descriptor = 0; descriptor < 4; ++descriptor) {
				TerrainTessellationPipelines pipelines;
				const auto before = compiles.load();
				const auto* offset = pipelines.Get(utility, descriptor, true);
				const auto* normal = pipelines.Get(utility, descriptor);
				Require(normal && offset && normal != offset && pipelines.Size() == 2, "Depth variants did not retain distinct pipeline identities");
				Require(normal->pass == TerrainTessellationPipelines::Pass::Depth && offset->pass == TerrainTessellationPipelines::Pass::OffsetDepth,
					"Depth pair did not retain distinct profiling categories");
				Require(normal->vertex == offset->vertex && normal->hull == offset->hull && normal->domain != offset->domain,
					"Offset depth did not share vertex/hull stages and retain its own domain stage");
				Require(compiles - before == 4, "Depth pair compiled more than three base stages and one offset domain stage");
				const auto lookups = SIE::ShaderCache::lookups;
				for (unsigned draw = 0; draw < 10000; ++draw)
					Require(pipelines.Get(utility, descriptor, bool(draw % 2)) == (draw % 2 ? offset : normal), "Warm draw replaced its cached pipeline");
				Require(compiles - before == 4 && SIE::ShaderCache::lookups == lookups, "Warm draws compiled or reconstructed shader definitions");
				Defines definitions{ { "RENDER_DEPTH", "" }, { "OFFSET_DEPTH", "" } };
				if (descriptor & 1)
					definitions.emplace_back("VR", "1");
				if (descriptor & 2)
					definitions.emplace_back("REVERSE_Z", "1");
				for (const auto& [target, entry] : { std::pair{ "vs_5_0", "TerrainVS" }, std::pair{ "hs_5_0", "TerrainHS" }, std::pair{ "ds_5_0", "TerrainDS" } }) {
					const auto code = Compile(L"TerrainUtility.hlsl", definitions, target, entry);
					const auto& original = stageCode.at(target);
					Require(code->GetBufferSize() == original.size() && std::memcmp(code->GetBufferPointer(), original.data(), original.size()) == 0,
						"Offset pipeline differs from its compiled reference stage");
				}
				const auto beforeCulling = compiles.load();
				for (uint32_t mode : { 1u, 2u }) {
					const auto* culled = pipelines.Get(utility, descriptor, false, false, false, mode);
					const auto* culledOffset = pipelines.Get(utility, descriptor, true, false, false, mode);
					Require(culled->vertex == normal->vertex && culled->domain == normal->domain && culled->hull != normal->hull &&
								culledOffset->hull == culled->hull && culledOffset->domain == offset->domain,
						"Culling must specialize only the hull stage and preserve offset-domain sharing");
					Require(pipelines.Get(utility, descriptor, false, false, false, mode) == culled, "Culling toggle lost its cached pipeline");
				}
				Require(compiles == beforeCulling + 2, "Culling modes recompiled shared native stages");
			}
			RE::BSShader decalShader{ { RE::BSShader::Type::Lighting } };
			for (uint32_t permutation = 0; permutation < 4; ++permutation) {
				TerrainTessellationPipelines pipelines;
				for (bool mask : { false, true }) {
					Require(pipelines.Get(decalShader, 16 | permutation, false, mask, true)->pass == TerrainTessellationPipelines::Pass::Decal,
						"Decal material pipeline is unavailable");
					Require(pipelines.Get(utility, permutation, false, mask, true)->pass == TerrainTessellationPipelines::Pass::Decal,
						"Decal depth pipeline is unavailable");
					Require(pipelines.Get(utility, permutation, true, mask, true)->pass == TerrainTessellationPipelines::Pass::Decal,
						"Decal offset-depth pipeline is unavailable");
					Require(pipelines.Get(decalShader, permutation, false, mask)->pass == TerrainTessellationPipelines::Pass::Material,
						"Footprint material pipeline is unavailable");
				}
			}
			for (bool vr : { false, true }) {
				TerrainTessellationPipelines materialPipelines;
				for (auto* shader : { &utility, &decalShader })
					for (bool decal : { false, true })
						for (uint32_t cull : { 0u, 1u, 2u }) {
							const uint32_t descriptor = uint32_t(vr) | (decal && shader == &decalShader ? 16u : 0u);
							const auto* original = materialPipelines.Get(*shader, descriptor, false, true, decal, cull);
							const auto* material = materialPipelines.Get(*shader, descriptor, false, true, decal, cull, true);
							Require(original && material && original->vertex == material->vertex && original->domain != material->domain && original->hull != material->hull,
								"Material variants must share VS, specialize HS/DS, and retain decal support");
						}
			}

			for (uint32_t descriptor : { 4u, 5u, 8u, 9u, 36u, 37u }) {
				TerrainTessellationPipelines shadows;
				const auto* material = shadows.Get(utility, descriptor, false, false, false, 2, true);
				Require(material && bool(material->patchCulling) == ((descriptor & 32) == 0),
					"Material shadows must retain the nonlinear paraboloid culling fallback");
				const auto* decal = shadows.Get(utility, descriptor, false, false, true, 0, true);
				Require(decal && decal->pass == TerrainTessellationPipelines::Pass::Decal,
					"Following decals must retain all supported shadow passes");
			}
			TerrainTessellationPipelines rejected;
			RE::BSShader lighting{ { RE::BSShader::Type::Lighting } };
			const auto before = compiles.load();
			Require(!rejected.Get(lighting, 0, true) && !rejected.Get(utility, 4, true) && compiles == before,
				"Offset pipeline accepted a material or shadow-map pass");
			using Pass = TerrainTessellationPipelines::Pass;
			Require(rejected.Get(lighting, 0)->pass == Pass::Material && rejected.Get(utility, 4)->pass == Pass::ShadowMap &&
						rejected.Get(utility, 8)->pass == Pass::ShadowMask && rejected.Get(utility, 16)->pass == Pass::Utility,
				"Material, shadow and utility profiling categories were conflated");
		}
		{
			TerrainTessellationPipelines async;
			const auto* ready = async.Get(utility, 3);
			Require(ready, "Initial terrain bundle was not prepared");
			ReleaseCompileBlock release{ blockCompile };
			async.SetAsynchronous(true);
			bool preparing = true;
			Require(async.Get(utility, 3, false, false, false, 0, false, &preparing) == ready && !preparing,
				"Changing async policy hid a complete bundle");
			const auto warmed = compiles.load();
			Require(!async.Get(utility, 1, false, false, false, 0, false, &preparing) && preparing,
				"A missing bundle must queue preparation and retain native rendering");
			{
				std::lock_guard lock(compileMutex);
				blockCompile = true;
				enteredCompile = false;
			}
			async.AdvanceFrame();
			{
				std::unique_lock lock(compileMutex);
				Require(compileWake.wait_for(lock, std::chrono::seconds(5), [] { return enteredCompile; }), "Background compiler did not start");
			}
			for (int frame = 0; frame < 3; ++frame) {
				async.AdvanceFrame();
				Require(async.Get(utility, 3, false, false, false, 0, false, &preparing) == ready && !preparing,
					"Unrelated compilation restored native geometry on already-ready terrain");
				Require(!async.Get(utility, 1, false, false, false, 0, false, &preparing) && preparing && async.Size() == 1,
					"An incomplete bundle escaped its own fallback");
			}
			Require(compiles == warmed, "A cached draw compiled or waited for unrelated work");
			release.Release();
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (compiles < warmed + 3 && std::chrono::steady_clock::now() < deadline)
				std::this_thread::yield();
			Require(!async.Get(utility, 1), "Worker output became visible before frame-boundary publication");
			while (async.Waiting() && std::chrono::steady_clock::now() < deadline) {
				async.AdvanceFrame();
				std::this_thread::yield();
			}
			Require(!async.Waiting() && async.Get(utility, 1) && async.Get(utility, 3) == ready,
				"Publishing a new bundle replaced or lost the existing terrain pipeline");
		}
		for (uint32_t cancellation : { 0u, 1u, 2u }) {
			TerrainTessellationPipelines async;
			ReleaseCompileBlock release{ blockCompile };
			async.SetAsynchronous(true);
			const auto beforeAsync = compiles.load();
			Require(!async.Get(utility, 1) && async.Waiting() && compiles == beforeAsync, "Async draw compiled inline");
			const auto lookups = SIE::ShaderCache::lookups;
			for (int i = 0; i < 10000; ++i)
				Require(!async.Get(utility, 1), "Pending draw exposed partial stages");
			Require(SIE::ShaderCache::lookups == lookups, "Pending draws repeatedly captured defines");
			{
				std::lock_guard lock(compileMutex);
				blockCompile = true;
				enteredCompile = false;
			}
			async.AdvanceFrame();
			{
				std::unique_lock lock(compileMutex);
				Require(compileWake.wait_for(lock, std::chrono::seconds(5), [] { return enteredCompile; }), "Async worker did not enter compiler");
			}
			async.AdvanceFrame();
			Require(!async.Get(utility, 1) && async.Size() == 0, "Blocked compile published partial stages");
			if (cancellation == 2) {
				async.SetReusePatchSurface(true);
			} else if (cancellation == 1) {
				async.Clear();
			} else {
				async.SetAsynchronous(false);
				Require(!async.IsAsynchronous() && async.Size() == 0, "Disabling async published cancelled work");
				async.SetAsynchronous(true);
			}
			Require(!async.Get(utility, 3), "Cancelled generation reused stale stages");
			release.Release();
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (async.Waiting() && std::chrono::steady_clock::now() < deadline) {
				async.AdvanceFrame();
				std::this_thread::yield();
			}
			Require(!async.Waiting() && async.Size() == 1 && async.Get(utility, 3), "Replacement generation failed to publish");
			Require(compiles == beforeAsync + 4, "Cancelled bundle continued compiling later stages");
			const auto warmed = compiles.load();
			for (int i = 0; i < 10000; ++i)
				Require(async.Get(utility, 3), "Warm async lookup lost its pipeline");
			Require(compiles == warmed, "Warm async draws repeated preparation");
			async.CancelPreparation();
			async.AdvanceFrame();
			Require(async.Get(utility, 3) && compiles == warmed, "Settings cancellation discarded valid stages");
			Require(!async.Get(utility, 1), "Unprepared variant escaped native fallback");
			failNextCompile.store(true);
			async.AdvanceFrame();
			const auto failureDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			while (async.Waiting() && std::chrono::steady_clock::now() < failureDeadline) {
				async.AdvanceFrame();
				std::this_thread::yield();
			}
			bool failed = false;
			try {
				async.Get(utility, 1);
			} catch (const std::exception&) {
				failed = true;
			}
			Require(failed && !async.Waiting() && async.Get(utility, 3) && async.Size() == 1 && compiles == warmed + 1,
				"A failed request poisoned an unrelated complete pipeline or published partial stages");
			async.Clear();
			async.SetAsynchronous(false);
			Require(async.Get(utility, 1) && !async.Waiting(), "Disabling async did not restore synchronous preparation");
		}
		{
			TerrainTessellationPipelines async;
			async.SetAsynchronous(true);
			RE::BSShader lighting{ { RE::BSShader::Type::Lighting } };
			bool preparing = false;
			Require(!async.Get(lighting, 0, false, false, true, 0, false, &preparing) && preparing,
				"A missing decal was reported as rejected before preparation");
			async.Get(lighting, 16, false, false, true);
			async.Get(utility, 1);
			failNextCompile.store(true);
			const auto before = compiles.load();
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (async.Waiting() && std::chrono::steady_clock::now() < deadline) {
				async.AdvanceFrame();
				std::this_thread::yield();
			}
			Require(!async.Waiting() && async.Get(utility, 1) && compiles == before + 4,
				"Unsupported or failed decals aborted the terrain batch");
			const auto lookups = SIE::ShaderCache::lookups;
			for (int i = 0; i < 10000; ++i)
				Require(!async.Get(lighting, 0, false, false, true, 0, false, &preparing) && !preparing,
					"Unsupported decals were retried or reported as pending");
			Require(SIE::ShaderCache::lookups == lookups && !async.Waiting(), "Rejected draws repeated preparation");
			bool failed = false;
			try {
				async.Get(lighting, 16, false, false, true);
			} catch (const std::exception&) {
				failed = true;
			}
			Require(failed, "A decal compile failure lost its draw-local diagnostic");
		}
		for (const bool safeMode : { false, true }) {
			TerrainTessellationPipelines async;
			ReleaseCompileBlock release{ blockCompile };
			async.SetAsynchronous(true);
			async.Get(utility, 1);
			{
				std::lock_guard lock(compileMutex);
				blockCompile = true;
				enteredCompile = false;
			}
			const auto before = compiles.load();
			async.AdvanceFrame();
			{
				std::unique_lock lock(compileMutex);
				Require(compileWake.wait_for(lock, std::chrono::seconds(5), [] { return enteredCompile; }), "Cancellation test never reached compilation");
				globals::state->safeMode.store(safeMode);
				globals::shaderCache->enabled.store(safeMode);
				blockCompile = false;
			}
			compileWake.notify_all();
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (async.Waiting() && std::chrono::steady_clock::now() < deadline) {
				async.AdvanceFrame();
				std::this_thread::yield();
			}
			Require(!async.Waiting() && async.Size() == 0 && compiles == before + 1,
				"Disabled rendering or save/load continued preparing or published a partial bundle");
			async.Get(utility, 1);
			async.AdvanceFrame();
			Require(compiles == before + 1, "Unavailable rendering dispatched a new worker");
			globals::state->safeMode.store(false);
			globals::shaderCache->enabled.store(true);
			const auto recoveryDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (async.Waiting() && std::chrono::steady_clock::now() < recoveryDeadline) {
				async.AdvanceFrame();
				std::this_thread::yield();
			}
			Require(!async.Waiting() && async.Get(utility, 1) && compiles == before + 4,
				"Preparation did not recover with a fresh generation");
		}

		{
			using namespace TerrainTessellationPrewarm;
			auto manifest = nlohmann::json::parse(R"({"version":1,"permutations":[{"shader":"TerrainUtility.hlsl","profile":"hs_5_0","entryPoint":"TerrainHS","flags":0,"defines":[["VR",""],["HULLSHADER",""]]}]})");
			const auto records = Parse(manifest);
			auto captured = Util::CaptureShaderCompileContext();
			Require(!Compatible(records.front(), captured), "Prewarm accepted the wrong runtime");
			captured.defines.emplace_back("VR", "");
			Require(Compatible(records.front(), captured), "Prewarm rejected matching inputs");
			captured.flags = 1;
			Require(!Compatible(records.front(), captured), "Prewarm accepted different compiler flags");
			for (const auto field : { "shader", "profile", "entryPoint", "flags", "defines" }) {
				auto bad = manifest;
				bad["permutations"][0][field] = "../../unexpected";
				bool failed = false;
				try {
					Parse(bad);
				} catch (const std::exception&) {
					failed = true;
				}
				Require(failed, "Prewarm accepted malformed or unconfined inputs");
			}
			manifest["permutations"][0]["defines"][0][1] = std::string(4097, 'x');
			bool failed = false;
			try {
				Parse(manifest);
			} catch (const std::exception&) {
				failed = true;
			}
			Require(failed, "Prewarm accepted oversized metadata");
		}
		{
			IsolatedPrewarmFiles files;
			const auto record = nlohmann::json::parse(R"({"shader":"TerrainUtility.hlsl","profile":"hs_5_0","entryPoint":"TerrainHS","flags":0,"defines":[["HULLSHADER",""]]})");
			std::ofstream("Data/SKSE/Plugins/CommunityShaders/TerrainTessellationPrewarm.json") << nlohmann::json{ { "version", 1 }, { "permutations", { record, record, record } } }.dump();
			TerrainTessellationPipelines warming;
			warming.AdvanceFrame();
			Require(!warming.Waiting() && prewarmCalls == 0, "Synchronous preparation started speculative prewarming");
			ReleaseCompileBlock release{ blockSecondPrewarm };
			blockSecondPrewarm = true;
			const auto demandStart = compiles.load();
			warming.SetAsynchronous(true);
			for (auto* gate : { &globals::shaderCache->diskCache, &globals::shaderCache->reuseCache }) {
				gate->store(false);
				warming.AdvanceFrame();
				Require(!warming.Waiting() && prewarmCalls == 0, "Disabled cache reuse scheduled speculative work");
				gate->store(true);
			}
			warming.AdvanceFrame();
			Require(!warming.Get(utility, 3), "Demanded stages unexpectedly existed before preparation");
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (prewarmCalls < 2 && std::chrono::steady_clock::now() < deadline) {
				warming.AdvanceFrame();
				std::this_thread::yield();
			}
			Require(prewarmCalls == 2 && compilesBeforeSecondPrewarm == demandStart + 3,
				"Speculative prewarm did not yield to demanded terrain stages");
			Require(warming.Get(utility, 3), "Ready terrain stages were held behind speculative prewarm");
			globals::shaderCache->reuseCache.store(false);
			release.Release();
			while (warming.Waiting() && std::chrono::steady_clock::now() < deadline) {
				warming.AdvanceFrame();
				std::this_thread::yield();
			}
			Require(!warming.Waiting() && prewarmCalls == 2 && warming.Get(utility, 3),
				"Disabled cache reuse continued prewarming or hid ready terrain");
			globals::shaderCache->reuseCache.store(true);
			warming.AdvanceFrame();
			const auto resumeDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (warming.Waiting() && std::chrono::steady_clock::now() < resumeDeadline) {
				warming.AdvanceFrame();
				std::this_thread::yield();
			}
			Require(!warming.Waiting() && prewarmCalls == 4, "Paused prewarm lost a recorded stage or did not resume");
		}
		std::cout << (argc > 1 ? "Passed async fallback, cancellation, publication, stage failure, warm reuse and prewarm validation\n" :
								 "Passed flat/VR standard/reverse depth stage sharing and DXBC checks, plus async lifecycle and prewarm validation\n");
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
