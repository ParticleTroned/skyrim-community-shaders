#include "Features/DetailMapsPolicy.h"
#include "Utils/ShaderDescriptor.h"
#include "reverse_z_test_stub.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "RenderMap/Runtime.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <intrin.h>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <set>
#include <source_location>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

struct ID3D11PixelShader
{};
struct ID3D11VertexShader
{};
namespace RE
{
	namespace BSGraphics
	{
		struct Renderer
		{};
		enum
		{
			DIRTY_VERTEX_DESC
		};
		struct VertexShader
		{
			ID3D11VertexShader* shader = nullptr;
		};
		struct ComputeShader
		{
			uint32_t id = 0;
		};
		struct PixelShader
		{
			ID3D11PixelShader* shader = nullptr;
			uint32_t id = 0;
			struct ConstantBuffer
			{
				void* buffer = nullptr;
			};
			std::array<ConstantBuffer, 3> constantBuffers{};
			std::array<int, 6> constantTable{ 0, 1, 4, 8, 12, 16 };
		};
	}
	struct BSShader
	{
		enum class Type
		{
			None = -1,
			Lighting,
			Grass,
			DistantTree,
			Sky,
			Effect,
			ImageSpace,
			Utility,
			Water,
			Total
		};
		struct TypeValue
		{
			Type value = Type::Lighting;
			Type get() const { return value; }
			bool operator==(Type other) const { return value == other; }
			unsigned underlying() const { return static_cast<unsigned>(value); }
		} shaderType;
		const char* fxpFilename = "Lighting";
		bool imageSpaceMapped = true;
		std::vector<BSGraphics::PixelShader*> pixelShaders;
	};
#ifdef DEVBENCH_BRIDGE_ENABLED
	struct BSImagespaceShader : BSShader
	{
		const char* name = "";
	};
#endif
}
namespace REL
{
	struct Module
	{
		static Module get() { return {}; }
		uintptr_t base() const { return 0; }
	};
	template <class T>
	struct Relocation
	{};
}
namespace logger
{
	unsigned warnings = 0;
	unsigned errors = 0;
	template <class... T>
	void error(const char*, T&&...)
	{
		++errors;
	}
	template <class... T>
	void debug(const char*, T&&...)
	{}
	template <class... T>
	void warn(const char*, T&&...)
	{
		++warnings;
	}
}
struct TestState
{
	bool developer = false, enablePShaders = true, enableCShaders = true, settingCustomShader = false;
	bool deferredPixelShaderMissing = false;
	RE::BSShader* currentShader = nullptr;
	RE::BSShader::Type selectedCustomPixelShaderType = RE::BSShader::Type::None;
	uint32_t modifiedPixelDescriptor = 0;
	uint32_t currentVertexDescriptor = 0, currentPixelDescriptor = 0, modifiedVertexDescriptor = 0;
	uint32_t lastModifiedVertexDescriptor = 0, lastModifiedPixelDescriptor = 0, frameCount = 0;
	bool updateShader = false;
	struct
	{
		RE::BSGraphics::VertexShader* vertex = nullptr;
		RE::BSGraphics::PixelShader* pixel = nullptr;
		uint32_t vertexDescriptor = 0, pixelDescriptor = 0;
		bool pixelCleared = false;
	} techniqueShaderSelection;
	struct
	{
		uint32_t VertexShaderDescriptor = 0, PixelShaderDescriptor = 0;
	} permutationData;
	void ModifyShaderLookup(const RE::BSShader&, uint32_t&, uint32_t& pixel, bool forceDeferred = false)
	{
		if (forceDeferred)
			pixel |= 1u << 4;
	}
	bool IsDeveloperMode() const { return developer; }
	bool IsShaderEnabled(const RE::BSShader&) const { return true; }
	bool ShaderEnabled(RE::BSShader::Type) const { return true; }
};
struct TestDeferred
{
	bool deferredPass = true, categories = true, captureReady = true;
	unsigned invalidations = 0;
	bool IsCharacterCategoryEnabled() const { return categories; }
	void InvalidateCharacterCategoryCapture()
	{
		captureReady = false;
		++invalidations;
	}
};
struct TestContext
{
	ID3D11PixelShader* bound = nullptr;
	unsigned binds = 0, vertexBinds = 0;
	ID3D11VertexShader* vertex = nullptr;
	void VSSetShader(ID3D11VertexShader* shader, void*, unsigned)
	{
		vertex = shader;
		++vertexBinds;
	}
	void PSSetShader(ID3D11PixelShader* shader, void*, unsigned)
	{
		bound = shader;
		++binds;
	}
};
namespace SIE
{
	struct ShaderCache;
}
namespace globals
{
	TestState* state;
	TestDeferred* deferred;
	SIE::ShaderCache* shaderCache;
	namespace game
	{
		bool isVR = true;
		RE::BSGraphics::PixelShader** currentPixelShader;
		RE::BSGraphics::VertexShader* vertex = nullptr;
		RE::BSGraphics::VertexShader** currentVertexShader = &vertex;
		struct Flags
		{
			void set(int) {}
		} flags;
		auto* stateUpdateFlags = &flags;
	}
	namespace d3d
	{
		TestContext* context;
	}
	namespace features
	{
		struct TruePBRState
		{
			bool loaded = true;
		} truePBR;
		struct DetailMaps
		{
			bool precompile = false;
			bool ShouldPrecompileShaders() const { return precompile; }
		} detailMaps;
		struct VolumetricLighting
		{
			bool IsDepthDispatchRejected() const { return false; }
		} volumetricLighting;
		struct UnifiedWater
		{
			bool loaded = true;
			bool RequiresVanillaWaterShaders() const { return false; }
		} unifiedWater;
		struct Upscaling
		{
			bool IsNeuralRenderingEnabled() const { return false; }
			bool NeedsCharacterCategoryShaders() const { return globals::deferred->categories; }
		} upscaling;
		struct TerrainBlending
		{
			bool loaded = true;
			struct
			{
				bool Enabled = true, LandscapeSeams = false;
			} settings;
			void OnBeginTechnique(RE::BSShader*, uint32_t, uint32_t) {}
		} terrainBlending;
	}
}
namespace NeuralRendering::Color
{
	struct ExposureCapture
	{
		static ExposureCapture& Instance()
		{
			static ExposureCapture value;
			return value;
		}
		template <class... T>
		void ObservePixelShaderSelection(T&&...)
		{}
	};
}
bool UseNativeWaterShaders(const RE::BSShader&) { return false; }
namespace SIE
{
	enum class ShaderClass
	{
		Pixel,
		Compute
	};
	namespace SShaderCache
	{
		bool ResolveImageSpaceDescriptor(const RE::BSShader& shader, uint32_t&)
		{
			return shader.shaderType.get() != RE::BSShader::Type::ImageSpace || shader.imageSpaceMapped;
		}
		std::string GetShaderString(ShaderClass, const RE::BSShader&, uint32_t descriptor, bool)
		{
			return std::to_string(descriptor);
		}
	}
	struct ShaderCache
	{
#include "category_flag.h"
#include "compute_lookup_enum.h"
#include "effect_flags.h"
#include "lighting_flags.h"
#include "utility_flags.h"
		std::array<std::unordered_map<uint32_t, std::unique_ptr<RE::BSGraphics::ComputeShader>>,
			static_cast<unsigned>(RE::BSShader::Type::Total)>
			computeShaders;
		std::mutex computeShadersMutex;
		RE::BSGraphics::ComputeShader* MakeAndAddComputeShader(const RE::BSShader& shader, uint32_t descriptor)
		{
			++compiles;
			if (!compilationSucceeds)
				return nullptr;
			auto& entry = computeShaders[shader.shaderType.underlying()][descriptor];
			entry = std::make_unique<RE::BSGraphics::ComputeShader>();
			entry->id = descriptor;
			return entry.get();
		}
		RE::BSGraphics::ComputeShader* GetComputeShader(const RE::BSShader&, uint32_t, ComputeShaderLookup = ComputeShaderLookup::Draw);
		std::array<std::unordered_map<uint32_t, std::unique_ptr<RE::BSGraphics::PixelShader>>,
			static_cast<unsigned>(RE::BSShader::Type::Total)>
			pixelShaders;
		struct
		{
			std::mutex mutex;
			unsigned locks = 0;
			void lock()
			{
				mutex.lock();
				++locks;
			}
			void unlock() { mutex.unlock(); }
		} pixelShadersMutex;
		std::atomic<unsigned> activeShaderCaptureFramesRemaining{ 0 };
		int blockedKeyIndex = -1;
		std::string blockedKey;
		std::vector<uint32_t> blockedIDs;
		bool enabled = true, safeLoad = false, async = true, compilationSucceeds = true;
		std::atomic_bool backgroundCompilation{ false };
		unsigned compiles = 0, vertexLookups = 0;
		RE::BSGraphics::VertexShader* vertex = nullptr;
		auto* GetVertexShader(const RE::BSShader&, uint32_t)
		{
			++vertexLookups;
			return vertex;
		}
		struct Task
		{
			ShaderClass stage;
			const RE::BSShader& shader;
			uint32_t descriptor;
			bool precompile = false;
		};
		struct Queue
		{
			std::set<uint32_t> requests;
			std::unordered_map<uint32_t, bool> precompiles;
			void Add(Task task)
			{
				requests.insert(task.descriptor);
				precompiles[task.descriptor] = task.precompile;
			}
		} compilationSet;
		static bool IsSupportedShader(RE::BSShader::Type) { return true; }
		static bool IsSupportedShader(const RE::BSShader&);
		bool IsEnabled() const { return enabled; }
		std::string GetDefinesString(const RE::BSShader&, uint32_t) const { return {}; }
		bool IsSaveLoadSafeModeActive() const { return safeLoad; }
		bool ShouldUseAsyncCompilation() const { return async; }
		void TrackActiveShader(ShaderClass, const RE::BSShader&, uint32_t) {}
		RE::BSGraphics::PixelShader* Add(const RE::BSShader& shader, uint32_t descriptor)
		{
			auto& entry = pixelShaders[shader.shaderType.underlying()][descriptor];
			entry = std::make_unique<RE::BSGraphics::PixelShader>();
			entry->id = descriptor;
			entry->constantBuffers[1].buffer = entry.get();
			entry->shader = reinterpret_cast<ID3D11PixelShader*>(entry.get());
			return entry.get();
		}
		RE::BSGraphics::PixelShader* MakeAndAddPixelShader(const RE::BSShader& shader, uint32_t descriptor)
		{
			++compiles;
			return compilationSucceeds ? Add(shader, descriptor) : nullptr;
		}
		void PrewarmDeferredPixelShaders(const RE::BSShader&, uint32_t, bool, bool a_precompile = false);
		RE::BSGraphics::PixelShader* GetPixelShader(const RE::BSShader&, uint32_t, PixelShaderLookup = PixelShaderLookup::Compile);
	};
#include "compute_lookup.h"
#include "pixel_lookup.h"
#include "pixel_prewarm.h"
#include "shader_support.h"
}
namespace Permutations
{
	std::set<uint32_t> pixelPermutations;
	bool lastLandscapeSeams = false;
	const auto& GeneratePBRLightingPixelPermutations(bool seams)
	{
		lastLandscapeSeams = seams;
		return pixelPermutations;
	}
	std::set<uint32_t> GeneratePBRUtilityPixelPermutations() { return {}; }
}
struct TruePBR
{
	bool loaded = true;
	struct
	{
		bool Enabled = true;
	} settings;
	void GenerateShaderPermutations(RE::BSShader*);
};
#include "pbr_prewarm.h"
enum class CSFrameHookPhase
{
	BeginTechniqueTerrainOnBegin,
	BeginTechniqueModifyShaderLookup,
	BeginTechniqueOriginal,
	BeginTechniqueShaderCacheLookup,
	BeginTechniqueBindCustomShader,
	BeginTechniqueTotal
};
bool ShouldRecordCSFramePhaseDiag() { return false; }
uint64_t ReadFrameDiagCounterTicks() { return 0; }
void RecordCSFrameHookPhase(CSFrameHookPhase, uint32_t, uint64_t) {}
#ifdef DEVBENCH_BRIDGE_ENABLED
// The real Render Map collector stays idle while this fixture exercises shader selection.
struct BoundStageSelection
{
	std::uintptr_t wrapper = 0;
	std::uintptr_t d3dObject = 0;
	std::uint32_t wrapperDescriptor = 0;
	CSX::RenderMap::ShaderSelectionRoute route = CSX::RenderMap::ShaderSelectionRoute::kUnknown;
};
struct TechniqueSelectionContext
{
	BoundStageSelection vertex;
	BoundStageSelection pixel;
};
struct TechniqueSelectionGuard
{
	explicit TechniqueSelectionGuard(TechniqueSelectionContext*) noexcept {}
};
template <class Shader>
void CaptureStageSelection(Shader*, CSX::RenderMap::ShaderStage, CSX::RenderMap::ShaderSelectionRoute) noexcept
{}
std::string_view BoundedShaderString(const char* a_name) noexcept { return a_name ? a_name : ""; }
std::string_view EffectiveShaderCompileSourceName(const RE::BSShader* a_shader) noexcept { return a_shader->fxpFilename; }
bool GetShaderBytecodeIdentity(void*, std::uint64_t&, std::array<char, CSX::RenderMap::kSha256HexLength + 1>&) noexcept
{
	return false;
}
#endif
namespace Hooks
{
#include "pixel_binding.h"
	struct BSShader_BeginTechnique
	{
		static bool thunk(RE::BSShader*, uint32_t, uint32_t, bool);
		static inline bool (*func)(RE::BSShader*, uint32_t, uint32_t, bool) = nullptr;
	};
}
struct TerrainSeams
{
	bool enabled = false;
	bool IsEnabled() const { return enabled; }
	static TerrainSeams& GetInstance()
	{
		static TerrainSeams instance;
		return instance;
	}
};
#include "begin_technique.h"
namespace NeuralRendering
{
#if defined(DEVBENCH_BRIDGE_ENABLED)
	constexpr bool kDevelopmentDiagnostics = true;
#else
	constexpr bool kDevelopmentDiagnostics = false;
#endif
#include "diagnostic_increment.h"
#include "preparation_failure_type.h"
	struct CharacterMaskPrepareArgs
	{
		uint64_t generation = 1;
		uint32_t frameId = 1, sourceWorldFrame = 1, featureSlot = 0, eyeIndex = 0;
		uint32_t settings = 14;
	};
	uint32_t GetEnabledCharacterCategoryMask(uint32_t settings) { return settings; }
	struct PreparationState
	{
		uint32_t capturedFrame_ = UINT32_MAX, capturedEnabledCategoryMask_ = 0;
		struct Snapshot
		{
			uint64_t preparationFailures = 0;
			CharacterPreparationFailure lastPreparationFailure;
		} snapshot_;
#include "preparation_failure.h"
	};
}
unsigned assertions = 0;
RE::BSGraphics::VertexShader* nativeTechniqueVertex = nullptr;
bool nativeTechniqueChangeDescriptors = false;
void Require(bool condition, const std::source_location& location = std::source_location::current())
{
	++assertions;
	if (!condition)
		throw std::runtime_error("Category fallback check failed at line " + std::to_string(location.line()));
}
struct Fixture
{
	TestState state;
	TestDeferred deferred;
	TestContext context;
	SIE::ShaderCache cache;
	RE::BSShader shader;
	RE::BSGraphics::PixelShader native;
	RE::BSGraphics::PixelShader* current = nullptr;
	Fixture()
	{
		globals::state = &state;
		globals::deferred = &deferred;
		globals::shaderCache = &cache;
		globals::d3d::context = &context;
		globals::game::currentPixelShader = &current;
		state.currentShader = &shader;
		native.shader = reinterpret_cast<ID3D11PixelShader*>(&native);
		globals::features::terrainBlending = {};
		globals::features::detailMaps = {};
		TerrainSeams::GetInstance().enabled = false;
		globals::features::reverseZ.active = false;
		nativeTechniqueVertex = nullptr;
		nativeTechniqueChangeDescriptors = false;
	}
	void Bind(uint32_t descriptor)
	{
		state.deferredPixelShaderMissing = false;
		state.modifiedPixelDescriptor = descriptor;
		Hooks::BSShader__BeginTechnique_SetPixelShader::thunk(nullptr, &native);
	}
};
void TestLayoutTransitions(RE::BSShader::Type type, bool categories)
{
	Fixture f;
	f.shader.shaderType.value = type;
	f.deferred.categories = categories;
	const uint32_t flag = SIE::ShaderCache::GetCharacterCategoryFlag(type);
	const uint32_t requested = 0x10001u | (categories ? flag : 0u);
	const uint32_t previous = requested ^ flag;
	auto* fallback = f.cache.Add(f.shader, previous);
	f.Bind(requested);
	Require(f.context.bound == fallback->shader && f.current == &f.native);
	Require(!f.state.deferredPixelShaderMissing && !f.deferred.captureReady);
	Require(f.cache.compilationSet.requests == std::set<uint32_t>{ requested });
	Require(f.cache.compiles == 0);
	auto* ready = f.cache.Add(f.shader, requested);
	f.deferred.captureReady = true;
	const auto invalidations = f.deferred.invalidations;
	for (int frame = 0; frame < 100; ++frame) f.Bind(requested);
	Require(f.context.bound == ready->shader && f.deferred.captureReady);
	Require(f.deferred.invalidations == invalidations && f.cache.compiles == 0);
}
void TestColdAndFailedVariants()
{
	Fixture f;
	const uint32_t requested = 0x10021u, plain = 0x10001u;
	f.Bind(requested);
	Require(f.state.deferredPixelShaderMissing && f.context.binds == 0 && f.current == &f.native);
	Require(f.cache.compilationSet.requests == std::set<uint32_t>{ requested });
	auto* fallback = f.cache.Add(f.shader, plain);
	Require(f.cache.GetPixelShader(f.shader, requested, SIE::ShaderCache::PixelShaderLookup::Draw) == fallback);
	Require(!f.state.deferredPixelShaderMissing);
	f.Bind(requested);
	Require(!f.state.deferredPixelShaderMissing && f.context.bound == fallback->shader);
	f.cache.async = false;
	f.cache.compilationSucceeds = false;
	f.Bind(requested);
	Require(!f.state.deferredPixelShaderMissing && f.context.bound == fallback->shader);
	Require(f.cache.compiles == 1);
	f.cache.pixelShaders[0].clear();
	f.context.binds = 0;
	f.Bind(requested);
	Require(f.state.deferredPixelShaderMissing && f.context.binds == 0);
}
void TestExactAndProtectedLookups()
{
	Fixture f;
	constexpr uint32_t requested = 0x10021u, plain = 0x10001u;
	auto* fallback = f.cache.Add(f.shader, plain);
	Require(!f.cache.GetPixelShader(f.shader, requested));
	Require(f.deferred.captureReady && !f.state.deferredPixelShaderMissing);
	f.cache.safeLoad = true;
	f.cache.compilationSet.requests.clear();
	f.Bind(requested);
	Require(f.context.bound == fallback->shader && f.cache.compilationSet.requests.empty());
	f.deferred.deferredPass = false;
	f.Bind(requested);
	Require(f.context.bound == f.native.shader);
	f.deferred.deferredPass = true;
	f.state.enablePShaders = false;
	f.Bind(requested);
	Require(f.context.bound == f.native.shader);
	f.state.enablePShaders = true;
	f.state.developer = true;
	f.cache.blockedKeyIndex = 0;
	f.cache.blockedKey = std::to_string(requested);
	f.Bind(requested);
	Require(f.context.bound == f.native.shader);
	f.cache.blockedKeyIndex = -1;
	f.state.developer = false;
	f.shader.shaderType.value = RE::BSShader::Type::ImageSpace;
	f.Bind(requested);
	Require(f.context.bound == f.native.shader && !f.state.deferredPixelShaderMissing);
}
void TestReverseWarmupAndWaterFailure()
{
	Fixture f;
	globals::features::reverseZ.active = true;
	f.deferred.deferredPass = false;
	f.shader.shaderType.value = RE::BSShader::Type::Water;
	constexpr uint32_t descriptor = 0x10u;
	Require(!f.cache.GetPixelShader(f.shader, descriptor, SIE::ShaderCache::PixelShaderLookup::Compile));
	Require(f.cache.compiles == 0 && f.cache.compilationSet.requests.contains(descriptor));
	Require(f.cache.GetPixelShader(f.shader, descriptor, SIE::ShaderCache::PixelShaderLookup::Draw));
	Require(f.cache.compiles == 1);
	f.cache.pixelShaders[f.shader.shaderType.underlying()].clear();
	f.cache.compilationSucceeds = false;
	Hooks::BSShader_BeginTechnique::func = [](RE::BSShader*, uint32_t, uint32_t, bool) { return false; };
	const auto errors = logger::errors;
	for (unsigned repeat = 0; repeat < 3; ++repeat)
		Require(!Hooks::BSShader_BeginTechnique::thunk(&f.shader, descriptor, descriptor, false));
	Require(logger::errors == errors + (errors == 0 ? 1 : 0));
	Require(f.context.vertexBinds == 0 && f.context.binds == 0);
}
void TestUnusedCategoriesStayCold()
{
	Fixture f;
	f.deferred.categories = false;
	f.Bind(0x10001u);
	Require(f.state.deferredPixelShaderMissing && f.context.binds == 0);
	Require(f.cache.compilationSet.requests == std::set<uint32_t>{ 0x10001u });
	f.cache.compilationSet.requests.clear();
	Require(!f.cache.GetPixelShader(f.shader, 0x10021u, SIE::ShaderCache::PixelShaderLookup::Cached));
	Require(f.cache.compilationSet.requests.empty());
}
namespace ShaderConstants::GrassPS
{
	struct Constants
	{
		unsigned PBRFlags = 0, PBRParams1 = 1, PBRParams2 = 2, PBRParams3 = 3, PBRParams4 = 4, PBRParams5 = 5;
	};
	Constants Get() { return {}; }
}
std::atomic<unsigned> grassShaderFallbackSetups{ 0 };
unsigned materialSetups = 0;
void SetupGrassMaterialConstants(RE::BSShader* shader)
{
	[[maybe_unused]] const bool diagnostics = false;
#include "grass_material_admission.h"
	++materialSetups;
}
void TestBoundGrassVariant()
{
	Fixture f;
	f.shader.shaderType.value = RE::BSShader::Type::Grass;
	const uint32_t plain = 0x10001u;
	const auto requested = plain | SIE::ShaderCache::GetCharacterCategoryFlag(RE::BSShader::Type::Grass);
	auto* fallback = f.cache.Add(f.shader, plain);
	f.current = fallback;
	f.state.modifiedPixelDescriptor = requested;
	materialSetups = 0;
	SetupGrassMaterialConstants(&f.shader);
	Require(materialSetups == 1 && f.cache.compilationSet.requests.empty());
	f.cache.Add(f.shader, requested);
	SetupGrassMaterialConstants(&f.shader);
	Require(materialSetups == 2);
	f.native.id = plain;
	f.current = &f.native;
	SetupGrassMaterialConstants(&f.shader);
	Require(materialSetups == 2);
	f.current = nullptr;
	SetupGrassMaterialConstants(&f.shader);
	Require(materialSetups == 2);
	f.current = fallback;
	fallback->constantTable[0] = 99;
	SetupGrassMaterialConstants(&f.shader);
	Require(materialSetups == 2);
}
bool nativeTechniqueReady = true;
RE::BSGraphics::PixelShader* nativeTechniquePixel = nullptr;
bool NativeTechnique(RE::BSShader*, uint32_t, uint32_t, bool skipPixel)
{
	if (nativeTechniqueReady && nativeTechniqueVertex)
		Hooks::BSShader__BeginTechnique_SetVertexShader::thunk(nullptr, nativeTechniqueVertex);
	if (nativeTechniqueReady && !skipPixel)
		Hooks::BSShader__BeginTechnique_SetPixelShader::thunk(nullptr, nativeTechniquePixel);
	else if (nativeTechniqueReady) {
		// Native depth-only setup clears the stage at a separate, unhooked call site.
		*globals::game::currentPixelShader = nullptr;
		globals::d3d::context->PSSetShader(nullptr, nullptr, 0);
	}
	if (nativeTechniqueChangeDescriptors) {
		++globals::state->modifiedVertexDescriptor;
		++globals::state->modifiedPixelDescriptor;
	}
	return nativeTechniqueReady;
}
void TestNativeTechniqueSelection(RE::BSShader::Type type)
{
	constexpr uint32_t descriptor = 0x10001u;
	for (bool skipPixel : { false, true }) {
		for (bool reverse : { false, true }) {
			Fixture f;
			f.shader.shaderType.value = type;
			globals::features::reverseZ.active = reverse;
			ID3D11VertexShader nativeVS, customVS;
			RE::BSGraphics::VertexShader nativeVertex{ &nativeVS }, customVertex{ &customVS };
			f.cache.vertex = &customVertex;
			auto* customPixel = f.cache.Add(f.shader, descriptor);
			nativeTechniqueVertex = &nativeVertex;
			nativeTechniquePixel = &f.native;
			nativeTechniqueReady = true;
			f.context.bound = f.native.shader;
			Hooks::BSShader_BeginTechnique::func = NativeTechnique;
			for (unsigned repeat = 1; repeat <= 3; ++repeat) {
				Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, descriptor, descriptor, skipPixel));
				Require(f.cache.vertexLookups == repeat && f.context.vertexBinds == repeat);
				Require(f.cache.pixelShadersMutex.locks == (skipPixel ? 0u : repeat));
				Require(f.context.binds == repeat && f.context.vertex == &customVS);
				Require(*globals::game::currentVertexShader == (reverse ? &customVertex : &nativeVertex));
				Require(f.current == (skipPixel ? nullptr : (reverse ? customPixel : &f.native)));
				Require(f.context.bound == (skipPixel ? nullptr : customPixel->shader));
				Require(f.state.techniqueShaderSelection.vertex == &customVertex);
				Require(f.state.techniqueShaderSelection.vertexDescriptor == descriptor);
				Require(f.state.techniqueShaderSelection.pixel == (skipPixel ? nullptr : customPixel));
				Require(f.state.techniqueShaderSelection.pixelDescriptor == descriptor);
				Require(f.state.techniqueShaderSelection.pixelCleared == skipPixel);
			}
			Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, descriptor, descriptor, !skipPixel));
			Require(f.context.bound == (skipPixel ? customPixel->shader : nullptr));
			Require(f.state.techniqueShaderSelection.pixel == (skipPixel ? customPixel : nullptr));
			Require(f.state.techniqueShaderSelection.pixelCleared == !skipPixel);
		}
	}
	Fixture f;
	f.shader.shaderType.value = type;
	globals::features::reverseZ.active = true;
	ID3D11VertexShader nativeVS, customVS;
	RE::BSGraphics::VertexShader nativeVertex{ &nativeVS }, customVertex{ &customVS };
	nativeTechniqueVertex = &nativeVertex;
	nativeTechniquePixel = &f.native;
	nativeTechniqueReady = true;
	Hooks::BSShader_BeginTechnique::func = NativeTechnique;
	f.cache.Add(f.shader, descriptor);
	Require(!Hooks::BSShader_BeginTechnique::thunk(&f.shader, descriptor, descriptor, false));
	f.cache.vertex = &customVertex;
	Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, descriptor, descriptor, false));
	// A new technique without shader setup must not inherit the prior successful pair.
	nativeTechniqueReady = false;
	f.cache.vertex = nullptr;
	Require(!Hooks::BSShader_BeginTechnique::thunk(&f.shader, descriptor, descriptor, false));
	nativeTechniqueReady = true;
	f.cache.vertex = &customVertex;
	f.cache.pixelShaders[f.shader.shaderType.underlying()].clear();
	f.cache.compilationSucceeds = false;
	Require(!Hooks::BSShader_BeginTechnique::thunk(&f.shader, descriptor, descriptor, false));
	f.cache.Add(f.shader, descriptor);
	auto* changedPixel = f.cache.Add(f.shader, descriptor + 1);
	nativeTechniqueChangeDescriptors = true;
	const auto previousLookups = f.cache.vertexLookups;
	Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, descriptor, descriptor, false));
	Require(f.cache.vertexLookups == previousLookups + 2 && f.current == changedPixel);
	Require(f.context.bound == changedPixel->shader);
	Require(f.state.techniqueShaderSelection.vertexDescriptor == descriptor + 1);
	Require(f.state.techniqueShaderSelection.pixel == changedPixel);
	Require(f.state.techniqueShaderSelection.pixelDescriptor == descriptor + 1);
}
void TestFallbackTechniqueSelection(RE::BSShader::Type type)
{
	constexpr uint32_t descriptor = 0x10001u;
	for (bool reverse : { false, true }) {
		for (bool skipPixel : { false, true }) {
			Fixture f;
			f.shader.shaderType.value = type;
			globals::features::reverseZ.active = reverse;
			f.cache.async = false;
			ID3D11VertexShader customVS;
			RE::BSGraphics::VertexShader customVertex{ &customVS };
			f.cache.vertex = &customVertex;
			Hooks::BSShader_BeginTechnique::func = NativeTechnique;
			nativeTechniqueReady = false;
			f.context.bound = f.native.shader;
			Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, descriptor, descriptor, skipPixel));
			auto* customPixel = skipPixel ? nullptr : f.cache.pixelShaders[f.shader.shaderType.underlying()].at(descriptor).get();
			Require(f.cache.compiles == (skipPixel ? 0u : 1u) && f.cache.compilationSet.requests.empty());
			Require(f.context.vertex == &customVS && f.context.bound == (skipPixel ? nullptr : customPixel->shader));
			Require(f.state.techniqueShaderSelection.vertex == &customVertex);
			Require(f.state.techniqueShaderSelection.vertexDescriptor == descriptor);
			Require(f.state.techniqueShaderSelection.pixel == (skipPixel ? nullptr : customPixel));
			Require(f.state.techniqueShaderSelection.pixelDescriptor == descriptor);
			Require(f.state.techniqueShaderSelection.pixelCleared == skipPixel);
			Require(f.context.vertexBinds == 1 && f.context.binds == 1);
			if (!skipPixel) {
				f.cache.compilationSucceeds = false;
				Require(!Hooks::BSShader_BeginTechnique::thunk(&f.shader, descriptor, descriptor + 4, false));
				Require(f.state.techniqueShaderSelection.pixel == nullptr && !f.state.techniqueShaderSelection.pixelCleared);
				Require(f.context.vertexBinds == 1 && f.context.binds == 1);
			}
			f.cache.vertex = nullptr;
			Require(!Hooks::BSShader_BeginTechnique::thunk(&f.shader, descriptor, descriptor, skipPixel));
			Require(f.state.techniqueShaderSelection.vertex == nullptr && f.state.techniqueShaderSelection.pixel == nullptr);
			Require(!f.state.techniqueShaderSelection.pixelCleared);
			Require(f.context.vertexBinds == 1 && f.context.binds == 1);
		}
	}
}
void TestTechniqueAdmission()
{
	Fixture f;
	constexpr uint32_t requested = 0x10021u, plain = 0x10001u;
	Hooks::BSShader_BeginTechnique::func = NativeTechnique;
	nativeTechniquePixel = &f.native;
	nativeTechniqueReady = true;
	// Native shader availability must not admit a draw with incompatible outputs.
	Require(!Hooks::BSShader_BeginTechnique::thunk(&f.shader, plain, requested, false));
	Require(f.context.binds == 0 && f.state.deferredPixelShaderMissing);
	Require(f.state.selectedCustomPixelShaderType == RE::BSShader::Type::None);
	// A new depth-only technique must not inherit the rejected draw-admission state.
	Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, plain, requested, true));
	Require(!f.state.deferredPixelShaderMissing && f.context.binds == 1 && f.context.bound == nullptr);
	Require(f.state.techniqueShaderSelection.pixelCleared);
	Require(f.state.selectedCustomPixelShaderType == RE::BSShader::Type::None);
	auto* fallback = f.cache.Add(f.shader, plain);
	Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, plain, requested, false));
	Require(f.context.bound == fallback->shader);
	Require(f.state.selectedCustomPixelShaderType == RE::BSShader::Type::Lighting);
	nativeTechniqueReady = false;
	Require(!Hooks::BSShader_BeginTechnique::thunk(&f.shader, plain, requested, false));
	Require(f.state.selectedCustomPixelShaderType == RE::BSShader::Type::None);
	ID3D11VertexShader nativeVS;
	RE::BSGraphics::VertexShader vertex{ &nativeVS };
	f.cache.vertex = &vertex;
	Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, plain, requested, false));
	Require(f.current == fallback && f.context.vertex == &nativeVS && !f.state.settingCustomShader);
	Require(f.state.selectedCustomPixelShaderType == RE::BSShader::Type::Lighting);
	// Depth-only fallback requires a vertex stage but never a pixel variant.
	f.cache.pixelShaders[0].clear();
	f.cache.compilationSet.requests.clear();
	Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, plain, requested, true));
	Require(f.current == nullptr && !f.state.deferredPixelShaderMissing);
	Require(f.context.bound == nullptr && f.cache.compilationSet.requests.empty());
	Require(f.state.selectedCustomPixelShaderType == RE::BSShader::Type::None);
	// Effect techniques retain their native admission rules.
	f.shader.shaderType.value = RE::BSShader::Type::Effect;
	Require(!Hooks::BSShader_BeginTechnique::thunk(&f.shader, plain, requested, false));
}
void TestWarningDeduplication()
{
	NeuralRendering::PreparationState state;
	NeuralRendering::CharacterMaskPrepareArgs args;
	logger::warnings = 0;
	for (unsigned frame = 0; frame < 2000; ++frame) {
		args.frameId = frame;
		args.eyeIndex = frame & 1;
		state.RecordPreparationFailure(args, "category capture pending");
	}
	Require(logger::warnings == 1);
	Require(state.snapshot_.lastPreparationFailure.frame == 1999);
	Require(state.snapshot_.lastPreparationFailure.sequence ==
			(NeuralRendering::kDevelopmentDiagnostics ? 2000u : 0u));
	state.RecordPreparationFailure(args, "device changed");
	state.RecordPreparationFailure(args, "device changed");
	Require(logger::warnings == 2);
	state.RecordPreparationFailure(args, "category capture pending");
	Require(logger::warnings == 3);
}
void TestNativeImageSpaceAdmission()
{
	for (bool reverse : { false, true }) {
		for (bool skipPixel : { false, true }) {
			Fixture f;
			f.shader.shaderType.value = RE::BSShader::Type::ImageSpace;
			f.shader.fxpFilename = "ISCopy";
			f.shader.imageSpaceMapped = false;
			globals::features::reverseZ.active = reverse;
			Hooks::BSShader_BeginTechnique::func = NativeTechnique;
			nativeTechniqueReady = true;
			nativeTechniquePixel = &f.native;
			Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, 0, 0, skipPixel));
			Require(f.context.bound == (skipPixel ? nullptr : f.native.shader));
			Require(f.state.selectedCustomPixelShaderType == RE::BSShader::Type::None);
			Require(!f.state.deferredPixelShaderMissing && !f.state.settingCustomShader);
			Require(f.cache.compiles == 0 && f.cache.compilationSet.requests.empty());
			nativeTechniqueReady = false;
			Require(!Hooks::BSShader_BeginTechnique::thunk(&f.shader, 0, 0, skipPixel));
		}
	}
	Fixture f;
	f.shader.shaderType.value = RE::BSShader::Type::ImageSpace;
	globals::features::reverseZ.active = true;
	f.cache.async = false;
	f.cache.compilationSucceeds = false;
	Hooks::BSShader_BeginTechnique::func = NativeTechnique;
	nativeTechniqueReady = true;
	nativeTechniquePixel = &f.native;
	Require(!Hooks::BSShader_BeginTechnique::thunk(&f.shader, 0, 0, false));
	ID3D11VertexShader replacementVertex;
	RE::BSGraphics::VertexShader vertex{ &replacementVertex };
	f.cache.vertex = &vertex;
	auto* pixel = f.cache.Add(f.shader, 0);
	Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, 0, 0, false));
	Require(f.context.vertex == &replacementVertex && f.context.bound == pixel->shader);
	Require(f.state.selectedCustomPixelShaderType == RE::BSShader::Type::ImageSpace);
}
void TestPixelFamilyProof()
{
	Fixture f;
	constexpr uint32_t descriptor = 0x10001u;
	Hooks::BSShader_BeginTechnique::func = NativeTechnique;
	nativeTechniqueReady = true;
	nativeTechniquePixel = &f.native;
	auto* lighting = f.cache.Add(f.shader, descriptor);
	Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, descriptor, descriptor, false));
	Require(f.context.bound == lighting->shader && f.state.selectedCustomPixelShaderType == RE::BSShader::Type::Lighting);
	// Native depth-only setup must retire the previous family's pixel selection.
	f.shader.shaderType.value = RE::BSShader::Type::Utility;
	Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, descriptor, descriptor, true));
	Require(f.context.bound == nullptr && f.state.selectedCustomPixelShaderType == RE::BSShader::Type::None);
	Require(f.state.techniqueShaderSelection.pixel == nullptr && f.state.techniqueShaderSelection.pixelCleared);
	auto* utility = f.cache.Add(f.shader, descriptor);
	Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, descriptor, descriptor, false));
	Require(f.context.bound == utility->shader && f.state.selectedCustomPixelShaderType == RE::BSShader::Type::Utility);
	// Native selection must not reuse the custom shader's resource-consumer proof.
	f.cache.enabled = false;
	Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, descriptor, descriptor, false));
	Require(f.context.bound == f.native.shader && f.state.selectedCustomPixelShaderType == RE::BSShader::Type::None);
}
void TestParaboloidStageCompatibility()
{
	using Flags = SIE::ShaderCache::UtilityShaderFlags;
	constexpr auto paraboloid = static_cast<uint32_t>(Flags::RenderShadowmap) | static_cast<uint32_t>(Flags::RenderShadowmapPb);
	Fixture f;
	f.shader.shaderType.value = RE::BSShader::Type::Utility;
	f.state.modifiedVertexDescriptor = paraboloid;
	ID3D11VertexShader nativeVS, customVS;
	RE::BSGraphics::VertexShader nativeVertex{ &nativeVS }, customVertex{ &customVS };
	Hooks::BSShader__BeginTechnique_SetVertexShader::thunk(nullptr, &nativeVertex);
	f.Bind(paraboloid);
	Require(f.context.vertex == &nativeVS && f.context.bound == f.native.shader);
	Require(f.cache.compilationSet.requests.contains(paraboloid));
	Require(!f.state.deferredPixelShaderMissing && f.state.techniqueShaderSelection.pixel == nullptr);
	auto* pixel = f.cache.Add(f.shader, paraboloid);
	f.Bind(paraboloid);
	Require(f.context.bound == f.native.shader && f.state.selectedCustomPixelShaderType == RE::BSShader::Type::None);
	// A vertex arriving in the cache cannot supply an interpolant until actually selected.
	f.cache.vertex = &customVertex;
	f.Bind(paraboloid);
	Require(f.context.bound == f.native.shader && f.cache.vertexLookups == 1);
	Hooks::BSShader__BeginTechnique_SetVertexShader::thunk(nullptr, &nativeVertex);
	f.Bind(paraboloid);
	Require(f.context.vertex == &customVS && f.context.bound == pixel->shader);
	Require(f.state.techniqueShaderSelection.pixel == pixel && f.current == &f.native);
	Require(f.state.selectedCustomPixelShaderType == RE::BSShader::Type::Utility);
	++f.state.modifiedVertexDescriptor;
	f.Bind(paraboloid);
	Require(f.context.bound == f.native.shader && f.state.techniqueShaderSelection.pixel == nullptr);
	--f.state.modifiedVertexDescriptor;
	f.cache.vertex = nullptr;
	Hooks::BSShader__BeginTechnique_SetVertexShader::thunk(nullptr, &nativeVertex);
	f.Bind(paraboloid);
	Require(f.context.vertex == &nativeVS && f.context.bound == f.native.shader);
	Require(f.state.techniqueShaderSelection.vertex == nullptr && f.cache.compiles == 0);
	// The shared bit is an alpha-mask flag outside the paraboloid caster technique.
	for (auto descriptor : { static_cast<uint32_t>(Flags::AdditionalAlphaMask),
			 paraboloid | static_cast<uint32_t>(Flags::OpaqueEffect),
			 static_cast<uint32_t>(Flags::RenderShadowmap) }) {
		auto* other = f.cache.Add(f.shader, descriptor);
		f.Bind(descriptor);
		Require(f.context.bound == other->shader);
	}
	for (auto type : { RE::BSShader::Type::Lighting, RE::BSShader::Type::Effect }) {
		f.shader.shaderType.value = type;
		auto* other = f.cache.Add(f.shader, paraboloid);
		f.Bind(paraboloid);
		Require(f.context.bound == other->shader);
	}
}
void TestSeamTechniqueFallback()
{
	constexpr auto seams = static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::LandscapeSeams);
	constexpr uint32_t plain = 0x10001u;
	for (bool enabled : { false, true }) {
		for (bool ready : { false, true }) {
			for (bool skipPixel : { false, true }) {
				Fixture f;
				TerrainSeams::GetInstance().enabled = enabled;
				Hooks::BSShader_BeginTechnique::func = NativeTechnique;
				nativeTechniqueReady = true;
				nativeTechniquePixel = &f.native;
				f.cache.Add(f.shader, plain);
				ID3D11VertexShader nativeVS;
				RE::BSGraphics::VertexShader vertex{ &nativeVS };
				if (ready) {
					f.cache.vertex = &vertex;
					f.cache.Add(f.shader, plain | seams);
				}
				Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, plain | seams, plain | seams, skipPixel));
				const auto expected = plain | (enabled && ready && !skipPixel ? seams : 0u);
				Require(f.state.currentVertexDescriptor == expected && f.state.currentPixelDescriptor == expected);
			}
		}
	}
}
void TestNullPixelBinding()
{
	for (bool cached : { false, true }) {
		Fixture f;
		f.context.bound = f.native.shader;
		f.state.selectedCustomPixelShaderType = RE::BSShader::Type::Lighting;
		f.current = &f.native;
		f.state.modifiedPixelDescriptor = 0x10021u;
		if (cached)
			f.cache.Add(f.shader, f.state.modifiedPixelDescriptor);
		Hooks::BSShader__BeginTechnique_SetPixelShader::thunk(nullptr, nullptr);
		Require(f.context.bound == nullptr && f.current == nullptr);
		Require(f.state.selectedCustomPixelShaderType == RE::BSShader::Type::None);
		Require(!f.state.deferredPixelShaderMissing && f.deferred.captureReady);
		Require(f.cache.compilationSet.requests.empty());
	}
}
void TestPBRPrewarming()
{
	constexpr uint32_t forward = 0x10009u;
	constexpr uint32_t deferred = forward | static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::Deferred);
	const auto flag = SIE::ShaderCache::GetCharacterCategoryFlag(RE::BSShader::Type::Lighting);
	Permutations::pixelPermutations = { forward, deferred };
	for (unsigned configuration = 0; configuration < 8; ++configuration) {
		Fixture f;
		const bool categories = (configuration & 1) != 0;
		const bool detail = (configuration & 2) != 0;
		f.deferred.categories = categories;
		globals::features::detailMaps.precompile = detail;
		globals::features::reverseZ.active = (configuration & 4) != 0;
		TruePBR feature;
		feature.GenerateShaderPermutations(&f.shader);
		std::set<uint32_t> expected{ forward, deferred };
		if (categories)
			expected.insert(deferred | flag);
		if (detail) {
			expected.insert(forward | DetailMapsPolicy::ShaderFlag);
			expected.insert(deferred | DetailMapsPolicy::ShaderFlag);
			if (categories)
				expected.insert(deferred | DetailMapsPolicy::ShaderFlag | flag);
		}
		Require(f.cache.compilationSet.requests == expected);
		Require(f.cache.compiles == 0);
		for (const auto descriptor : expected)
			Require(f.cache.compilationSet.precompiles.at(descriptor));
		Require(f.deferred.captureReady && !f.state.deferredPixelShaderMissing);
		f.cache.compilationSet.requests.clear();
		f.shader.shaderType.value = RE::BSShader::Type::Effect;
		feature.GenerateShaderPermutations(&f.shader);
		Require(f.cache.compilationSet.requests.empty());
	}
}
void TestSeamPrewarming()
{
	constexpr auto seams = static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::LandscapeSeams);
	constexpr auto deferred = static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::Deferred);
	constexpr auto land = static_cast<uint32_t>(SIE::ShaderCache::LightingShaderTechniques::MTLand) << 24;
	constexpr auto lod = static_cast<uint32_t>(SIE::ShaderCache::LightingShaderTechniques::MTLandLODBlend) << 24;
	const auto category = SIE::ShaderCache::GetCharacterCategoryFlag(RE::BSShader::Type::Lighting);
	Permutations::pixelPermutations = {};
	for (unsigned configuration = 0; configuration < 32; ++configuration) {
		for (bool categories : { false, true }) {
			Fixture f;
			TruePBR feature;
			feature.loaded = (configuration & 1u) != 0;
			feature.settings.Enabled = (configuration & 2u) != 0;
			auto& terrain = globals::features::terrainBlending;
			terrain.loaded = (configuration & 4u) != 0;
			terrain.settings.Enabled = (configuration & 8u) != 0;
			terrain.settings.LandscapeSeams = (configuration & 16u) != 0;
			f.deferred.categories = categories;
			RE::BSGraphics::PixelShader nativeLand, nativeLod, unrelated;
			nativeLand.id = land;
			nativeLod.id = lod;
			f.shader.pixelShaders = { &nativeLand, &nativeLod, &unrelated };
			feature.GenerateShaderPermutations(&f.shader);
			const bool enabled = configuration == 31;
			Require(Permutations::lastLandscapeSeams == enabled);
			std::set<uint32_t> expected;
			if (enabled) {
				for (const auto descriptor : { land | seams, lod | seams }) {
					expected.insert(descriptor);
					expected.insert(descriptor | deferred);
					if (categories)
						expected.insert(descriptor | deferred | category);
				}
			}
			Require(f.cache.compilationSet.requests == expected);
		}
	}
}
void TestComputePrecompileLookupContract()
{
	using Lookup = SIE::ShaderCache::ComputeShaderLookup;
	for (bool reverse : { false, true })
		for (bool async : { false, true })
			for (bool background : { false, true })
				for (auto lookup : { Lookup::Draw, Lookup::Precompile }) {
					Fixture f;
					f.shader.shaderType.value = RE::BSShader::Type::ImageSpace;
					globals::features::reverseZ.active = reverse;
					f.cache.async = async;
					f.cache.backgroundCompilation = background;
					const bool precompile = lookup == Lookup::Precompile;
					const bool skipped = precompile && background;
					const bool queued = !skipped && async && (precompile || !reverse);
					const auto result = f.cache.GetComputeShader(f.shader, 0x101, lookup);
					Require(bool(result) == (!skipped && !queued));
					Require(f.cache.compiles == (!skipped && !queued ? 1u : 0u));
					Require(f.cache.compilationSet.requests.size() == (queued ? 1u : 0u));
					if (queued)
						Require(f.cache.compilationSet.precompiles.at(0x101) == precompile);
				}
	Fixture f;
	f.shader.shaderType.value = RE::BSShader::Type::ImageSpace;
	globals::features::reverseZ.active = true;
	f.cache.compilationSucceeds = false;
	Require(!f.cache.GetComputeShader(f.shader, 0x101) && f.cache.compiles == 1);
	f.cache.safeLoad = true;
	Require(!f.cache.GetComputeShader(f.shader, 0x101, Lookup::Precompile) && f.cache.compiles == 1);
}

void TestPrecompileLookupContract()
{
	constexpr uint32_t descriptor = 0x10011u;
	const auto category = SIE::ShaderCache::GetCharacterCategoryFlag(RE::BSShader::Type::Lighting);
	for (bool background : { false, true }) {
		for (bool precompile : { false, true }) {
			for (bool categories : { false, true }) {
				Fixture f;
				f.cache.backgroundCompilation = background;
				f.cache.PrewarmDeferredPixelShaders(f.shader, descriptor, categories, precompile);
				std::set<uint32_t> expected;
				if (!(background && precompile)) {
					expected.insert(descriptor);
					if (categories)
						expected.insert(descriptor | category);
				}
				Require(f.cache.compilationSet.requests == expected && f.cache.compiles == 0);
				for (const auto requested : expected)
					Require(f.cache.compilationSet.precompiles.at(requested) == precompile);
				Require(!f.state.deferredPixelShaderMissing && f.deferred.captureReady);
			}
		}
	}
}
void TestStartupLightingDescriptors()
{
	using Cache = SIE::ShaderCache;
	using Flags = Cache::LightingShaderFlags;
	const auto category = Cache::GetCharacterCategoryFlag(RE::BSShader::Type::Lighting);
	constexpr auto deferredFlag = static_cast<uint32_t>(Flags::Deferred);
	for (const auto materialFlags : { 0u, static_cast<uint32_t>(Flags::SoftLighting),
			 static_cast<uint32_t>(Flags::RimLighting), static_cast<uint32_t>(Flags::BackLighting) }) {
		for (bool categories : { false, true }) {
			Fixture f;
			f.deferred.deferredPass = false;
			RE::BSGraphics::PixelShader material;
			material.id = 1u | materialFlags;
			const auto* entry = &material;
			auto* shader = &f.shader;
			auto* shaderCache = &f.cache;
			const auto prepareLookup = [](uint32_t& a_vertexDescriptor, uint32_t& a_pixelDescriptor, bool a_forceDeferred = false) {
				auto* deferred = globals::deferred;
				switch (RE::BSShader::Type::Lighting) {
#include "lighting_lookup.h"
				}
			};
#include "startup_pixel_lookup.h"
			Require(material.id == (1u | materialFlags));
			std::set<uint32_t> expected{ 1u, 1u | deferredFlag };
			if (categories)
				expected.insert(1u | deferredFlag | category);
			Require(f.cache.compilationSet.requests == expected);
			for (const auto descriptor : expected)
				Require(f.cache.compilationSet.precompiles.at(descriptor));
			Require(f.cache.compiles == 0);
		}
	}
}

namespace DetailPrewarmFixture
{
	const char* SetsPath = ".";
	const char* RulesPath = ".";
	constexpr auto DetailFlag = DetailMapsPolicy::ShaderFlag;
	bool IsDetailDescriptor(uint32_t descriptor, bool allowForward)
	{
		return DetailMapsPolicy::IsEligible(descriptor, allowForward);
	}
	struct DetailMaps
	{
		bool loaded = true;
		struct
		{
			bool Enabled = true;
		} settings;
		bool IsEnabled() const { return loaded && settings.Enabled; }
		bool ShouldPrecompileShaders() const;
		void GenerateShaderPermutations(RE::BSShader* shader);
	};
#include "detail_prewarm.h"

	void Test()
	{
		DetailMaps gate;
		Require(gate.ShouldPrecompileShaders());
		gate.loaded = false;
		Require(!gate.ShouldPrecompileShaders());
		gate.loaded = true;
		SetsPath = "";
		Require(!gate.ShouldPrecompileShaders());
		SetsPath = ".";
		RulesPath = "";
		Require(!gate.ShouldPrecompileShaders());
		RulesPath = ".";
		for (bool enabled : { false, true }) {
			for (bool categories : { false, true }) {
				Fixture f;
				f.deferred.deferredPass = false;
				f.deferred.categories = categories;
				DetailMaps feature;
				feature.settings.Enabled = enabled;
				RE::BSGraphics::PixelShader material, excluded;
				material.id = 1u;
				excluded.id = 1u << 2;
				f.shader.pixelShaders = { &material, &material, &excluded };
				feature.GenerateShaderPermutations(&f.shader);
				std::set<uint32_t> expected;
				if (enabled) {
					expected = { 1u | DetailFlag, 1u | DetailFlag | (1u << 4) };
					if (categories)
						expected.insert(1u | DetailFlag | (1u << 4) | (1u << 5));
				}
				Require(f.cache.compilationSet.requests == expected);
				for (const auto descriptor : expected)
					Require(f.cache.compilationSet.precompiles.at(descriptor));
				Require(f.cache.compiles == 0);
			}
		}
	}
}

void TestEffectResourceDescriptors()
{
	using Cache = SIE::ShaderCache;
	using Flags = Cache::EffectShaderFlags;
	constexpr auto color = static_cast<uint32_t>(Flags::GrayscaleToColor);
	constexpr auto alpha = static_cast<uint32_t>(Flags::GrayscaleToAlpha);
	constexpr auto ignore = static_cast<uint32_t>(Flags::IgnoreTexAlpha);
	constexpr auto texture = static_cast<uint32_t>(Flags::Texture);
	constexpr auto deferredFlag = static_cast<uint32_t>(Flags::Deferred);
	for (auto grayscale : { 0u, color, alpha, color | alpha }) {
		for (bool deferredPass : { false, true }) {
			for (bool a_forceDeferred : { false, true }) {
				Fixture f;
				f.deferred.deferredPass = deferredPass;
				auto* deferred = globals::deferred;
				const auto requested = texture | grayscale | ignore;
				uint32_t a_vertexDescriptor = requested, a_pixelDescriptor = requested;
				switch (RE::BSShader::Type::Effect) {
#include "effect_lookup.h"
				}
				const auto expected = texture | ((deferredPass || a_forceDeferred) ? deferredFlag : 0u);
				Require(a_vertexDescriptor == texture && a_pixelDescriptor == expected);
				Require(Util::ShaderDescriptor::UploadedPixelDescriptor(requested, a_pixelDescriptor, 0u) == (ignore | grayscale));
			}
		}
	}
}

void TestEffectStageDescriptors()
{
	using Cache = SIE::ShaderCache;
	using Flags = Cache::EffectShaderFlags;
	constexpr uint32_t vertexOnly = static_cast<uint32_t>(Flags::StripParticles) |
	                                static_cast<uint32_t>(Flags::BinormalTangent) |
	                                static_cast<uint32_t>(Flags::SkyObject);
	constexpr uint32_t pixelOnly = static_cast<uint32_t>(Flags::IndexedTexture) |
	                               static_cast<uint32_t>(Flags::AddBlend) |
	                               static_cast<uint32_t>(Flags::MultBlend) |
	                               static_cast<uint32_t>(Flags::Particles) |
	                               static_cast<uint32_t>(Flags::Blood) |
	                               static_cast<uint32_t>(Flags::MultBlendDecal);
	constexpr uint32_t unused = static_cast<uint32_t>(Flags::MsnSpuSkinned);
	constexpr uint32_t shared = static_cast<uint32_t>(Flags::TexCoord) |
	                            static_cast<uint32_t>(Flags::Texture) |
	                            static_cast<uint32_t>(Flags::Normals) |
	                            static_cast<uint32_t>(Flags::Skinned) |
	                            static_cast<uint32_t>(Flags::Membrane) |
	                            static_cast<uint32_t>(Flags::MotionVectorsNormals);
	for (uint32_t bit = 1; bit != 0; bit <<= 1) {
		if (!(bit & (vertexOnly | pixelOnly | unused)))
			continue;
		for (bool deferredPass : { false, true }) {
			for (bool a_forceDeferred : { false, true }) {
				Fixture f;
				f.deferred.deferredPass = deferredPass;
				auto* deferred = globals::deferred;
				const auto requested = shared | bit;
				uint32_t a_vertexDescriptor = requested, a_pixelDescriptor = requested;
				switch (RE::BSShader::Type::Effect) {
#include "effect_lookup.h"
				}
				const auto output = (deferredPass || a_forceDeferred) ? static_cast<uint32_t>(Flags::Deferred) : 0u;
				Require(a_vertexDescriptor == (shared | (bit & vertexOnly)));
				Require(a_pixelDescriptor == (shared | (bit & pixelOnly) | output));
				Require(Util::ShaderDescriptor::UploadedPixelDescriptor(requested, a_pixelDescriptor, 0u) == (bit & (vertexOnly | unused)));
			}
		}
	}
}

void TestWaterRuntimeDescriptor()
{
	constexpr auto wading = static_cast<uint32_t>(SIE::ShaderCache::WaterShaderFlags::Wading);
	constexpr auto depth = static_cast<uint32_t>(SIE::ShaderCache::WaterShaderFlags::Depth);
	for (const auto type : { RE::BSShader::Type::Water, RE::BSShader::Type::Effect }) {
		Fixture f;
		f.shader.shaderType.value = type;
		f.cache.Add(f.shader, depth | wading);
		Hooks::BSShader_BeginTechnique::func = NativeTechnique;
		nativeTechniqueReady = true;
		nativeTechniquePixel = &f.native;
		Require(Hooks::BSShader_BeginTechnique::thunk(&f.shader, depth | wading, depth | wading, false));
		Require(f.state.permutationData.PixelShaderDescriptor == (type == RE::BSShader::Type::Water ? wading : 0u));
	}
}
int main()
{
	try {
		for (bool vr : { false, true }) {
			globals::game::isVR = vr;
			for (auto type : { RE::BSShader::Type::Lighting, RE::BSShader::Type::Grass,
					 RE::BSShader::Type::DistantTree, RE::BSShader::Type::Sky, RE::BSShader::Type::Effect })
				for (bool categories : { false, true }) TestLayoutTransitions(type, categories);
			TestColdAndFailedVariants();
			TestExactAndProtectedLookups();
			TestReverseWarmupAndWaterFailure();
			TestUnusedCategoriesStayCold();
			TestBoundGrassVariant();
			TestNullPixelBinding();
			TestTechniqueAdmission();
			for (auto type : { RE::BSShader::Type::Lighting, RE::BSShader::Type::Utility }) {
				TestNativeTechniqueSelection(type);
				TestFallbackTechniqueSelection(type);
			}
			TestPixelFamilyProof();
			TestParaboloidStageCompatibility();
			TestSeamTechniqueFallback();
			TestPrecompileLookupContract();
			TestComputePrecompileLookupContract();
			TestWaterRuntimeDescriptor();
			TestStartupLightingDescriptors();
			TestEffectResourceDescriptors();
			TestEffectStageDescriptors();
			DetailPrewarmFixture::Test();
			TestPBRPrewarming();
			TestSeamPrewarming();
			TestNativeImageSpaceAdmission();
		}
		TestWarningDeduplication();
		std::cout << "Category fallback and warning checks: " << assertions << " passed (flat and VR)\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
