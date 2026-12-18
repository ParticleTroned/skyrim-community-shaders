#ifndef NOMINMAX
#	define NOMINMAX
#endif

#include "reverse_z_test_stub.h"

#include "commonlib_d3d_bridge_fake.h"
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>

#include "Diagnostics/InitialBatchesDetailRuntime.h"
#include "Diagnostics/WorldDetail.h"
#include "Features/Upscaling/NeuralRendering/CharacterSettings.h"
#include "Features/Upscaling/NeuralRendering/PipelinePolicy.h"

// Engine and D3D boundaries are fakes; routing, copy publication and hooks below
// are extracted from production so regressions exercise the implemented policy.
struct ID3D11ShaderResourceView
{};
struct Texture
{
	int content = 0;
};
struct View
{
	ID3D11ShaderResourceView* value = nullptr;
	ID3D11ShaderResourceView* get() const { return value; }
};
struct BlendedTexture
{
	View srv;
};
struct DepthStencil
{
	Texture* texture = nullptr;
	ID3D11ShaderResourceView* depthSRV = nullptr;
};
namespace RE
{
	enum RENDER_TARGETS_DEPTHSTENCIL
	{
		kMAIN,
		kPOST_ZPREPASS_COPY
	};
	struct BSBatchRenderer
	{};
	struct BSShaderAccumulator
	{};
	namespace BSGraphics::ShaderFlags
	{
		constexpr int DIRTY_RENDERTARGET = 1;
	}
}
constexpr uint32_t MASKS2 = 0;
struct Device
{};
struct Renderer
{
	std::array<DepthStencil, 2> depthStencils;
	std::array<DepthStencil, 1> renderTargets{};
	Renderer& GetRuntimeData() { return *this; }
	Renderer& GetDepthStencilData() { return *this; }
};
struct Context
{
	int copies = 0;
	int unbinds = 0;
	std::array<ID3D11ShaderResourceView*, 32> pixelViews{};
	void PSSetShaderResources(uint32_t start, uint32_t count, ID3D11ShaderResourceView* const* views)
	{
		for (uint32_t i = 0; i < count; ++i)
			pixelViews.at(start + i) = views[i];
	}
	void CopyResource(Texture* destination, Texture* source)
	{
		++copies;
		*destination = *source;
	}
	void OMSetRenderTargets(int, void*, void*) { ++unbinds; }
};
struct Upscaling
{
	bool characters = false;
	bool dimensionsAvailable = true;
	using CharacterSettings = NeuralRendering::CharacterSettings;
	CharacterSettings characterSettings;
	NeuralRendering::RenderingMode renderingMode = NeuralRendering::RenderingMode::ReducedResolution;
	NeuralRendering::RenderingMode GetNeuralRenderingMode() const { return renderingMode; }
	CharacterSettings GetCharacterNeuralRenderingSettings() const { return characterSettings; }
	struct
	{
		float x = 0.25f, y = -0.5f;
	} jitter;
	bool IsCharacterNeuralRenderingRouteRequested() const { return characters; }
	uint32_t GetCharacterNeuralRenderingCategoryMask() const { return 7; }
	bool GetRuntimeFoveatedRegionDimensions(uint32_t& iw, uint32_t& ih, uint32_t& ow, uint32_t& oh) const
	{
		iw = 64;
		ih = 48;
		ow = 128;
		oh = 96;
		return dimensionsAvailable;
	}
};
namespace NeuralRendering
{
	struct CharacterRendering
	{
		int captures = 0;
		Texture* categories = nullptr;
		ID3D11ShaderResourceView* depth = nullptr;
		uint32_t width = 0, height = 0, frame = 0, mask = 0;
		float jitterX = 0, jitterY = 0;
		bool gpuMaskSupport = false, tileCrops = false;
		std::function<void()> observe = [] {};
		static CharacterRendering& Instance()
		{
			static CharacterRendering instance;
			return instance;
		}
		unsigned invalidations = 0;
		void Invalidate()
		{
			++invalidations;
			categories = nullptr;
		}
		bool CaptureAuthoredCategories(Device*, Context*, Texture* source, ID3D11ShaderResourceView* depthSource,
			uint32_t w, uint32_t h, uint32_t f, uint32_t m, float x, float y, bool support, bool tiles)
		{
			++captures;
			categories = source;
			depth = depthSource;
			width = w;
			height = h;
			frame = f;
			mask = m;
			jitterX = x;
			jitterY = y;
			gpuMaskSupport = support;
			tileCrops = tiles;
			observe();
			return true;
		}
	};
}
struct State
{
	enum class ExtraShaderDescriptors : uint32_t
	{
		IsReflections = 1 << 1
	};
	struct
	{
		uint32_t ExtraShaderDescriptor = 0;
	} permutationData;
	uint32_t frameCount = 1;
	bool inWorld = true;
	void UpdateSharedData(bool, bool) {}
};
struct ShaderCache
{
	bool enabled = true;
	bool IsEnabled() const { return enabled; }
};
struct TerrainBlending
{
	bool loaded = true;
	struct Settings
	{
		bool Enabled = true;
	} settings;
	BlendedTexture* blendedDepthTexture = nullptr;
	BlendedTexture* blendedDepthTexture16 = nullptr;
	ID3D11ShaderResourceView* depthSRVBackup = nullptr;
	ID3D11ShaderResourceView* prepassSRVBackup = nullptr;
	std::function<void()> render = [] {};
	void RenderTerrainBlendingPasses() { render(); }
};
struct Flags
{
	void set(int) {}
};
class Deferred
{
public:
	bool IsSceneDepthFinal() const;
	bool CopySceneDepth();
	void EarlyPrepasses();
	void CopyShadowLightData() {}
	void StartDeferred()
	{
		++deferredStarts;
		deferredPass = true;
	}
	void EndDeferred() { end(); }
	unsigned deferredStarts = 0;
	bool deferredPass = false;
	bool categoryCaptureReady = true;
	bool categoryEnabled = true;
	bool IsCharacterCategoryEnabled() const { return categoryEnabled; }
	bool IsCharacterCategoryCaptureReady() const { return categoryEnabled && categoryCaptureReady; }
	std::function<void()> end = [] {};
	struct Hooks
	{
		struct Main_RenderWorld_Start
		{
			static void thunk(RE::BSBatchRenderer*, uint32_t, uint32_t, uint32_t, int);
			static inline std::function<void(RE::BSBatchRenderer*, uint32_t, uint32_t, uint32_t, int)> func;
		};
		struct Main_RenderWorld_BlendedDecals
		{
			static void thunk(RE::BSShaderAccumulator*, uint32_t);
			static inline std::function<void(RE::BSShaderAccumulator*, uint32_t)> func;
		};
	};

private:
	std::optional<uint32_t> finalSceneDepthFrame;
};
namespace globals
{
	inline State* state;
	inline ShaderCache* shaderCache;
	inline Deferred* deferred;
	namespace game
	{
		inline Renderer* renderer;
		inline Flags* stateUpdateFlags;
	}
	namespace d3d
	{
		inline Context* context;
		inline Device* device;
	}
	namespace features
	{
		struct
		{
			bool loaded = false;
			struct
			{
				bool Enabled = false;
			} settings;
			void OnBeforeBlendedDecals() {}
		} furShells;
		inline TerrainBlending terrainBlending;
		inline Upscaling upscaling;
		struct
		{
			void PrepareDraw(RE::BSShaderAccumulator*) {}
		} waterHorizon;
	}
}
struct Feature
{
	void EarlyPrepass() {}
	template <class Callback>
	static void ForEachLoadedFeature(const char*, Callback, bool)
	{}
};
namespace logger
{
	template <class... Args>
	void info(const char*, Args...)
	{}
}
namespace REL
{
	struct Module
	{
		static bool IsVR() { return true; }
	};
}
namespace CSX::ProfilerRecording::InitialBatchesDetail
{
	struct ShaderObservers
	{
		explicit ShaderObservers(Capture*) {}
	};
}
#define CS_GPU_PASS(...)
#include "scene_depth_under_test.h"

void Check(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

struct Fixture
{
	Texture main{ 42 }, copy{ 7 }, categories{ 5 };
	Device device;
	ID3D11ShaderResourceView mainSrv, copySrv, blendSrv, blend16Srv, alternateSrv;
	BlendedTexture blend{ { &blendSrv } }, blend16{ { &blend16Srv } };
	Renderer renderer{ { DepthStencil{ &main, &mainSrv }, DepthStencil{ &copy, &copySrv } } };
	Context context;
	State state;
	ShaderCache shaderCache;
	Deferred deferred;
	Flags flags;
	Fixture()
	{
		globals::features::reverseZ = {};
		globals::state = &state;
		globals::shaderCache = &shaderCache;
		globals::deferred = &deferred;
		globals::game::renderer = &renderer;
		globals::game::stateUpdateFlags = &flags;
		globals::d3d::context = &context;
		globals::d3d::device = &device;
		globals::features::upscaling = {};
		NeuralRendering::CharacterRendering::Instance() = {};
		renderer.renderTargets[MASKS2].texture = &categories;
		globals::features::terrainBlending = {};
		auto& terrain = globals::features::terrainBlending;
		terrain.blendedDepthTexture = &blend;
		terrain.blendedDepthTexture16 = &blend16;
		terrain.depthSRVBackup = &mainSrv;
		terrain.prepassSRVBackup = &copySrv;
		Deferred::Hooks::Main_RenderWorld_Start::func = [](auto...) {};
		Deferred::Hooks::Main_RenderWorld_BlendedDecals::func = [](auto...) {};
	}
	void Start() { Deferred::Hooks::Main_RenderWorld_Start::thunk(nullptr, 0, 0, 0, 0); }
	void Decals() { Deferred::Hooks::Main_RenderWorld_BlendedDecals::thunk(nullptr, 0); }
};

void TestSources()
{
	Fixture f;
	Check(!f.deferred.IsSceneDepthFinal(), "A new frame must start with prepass depth");
	Check(Util::GetCurrentSceneDepthSRV(false) == &f.blendSrv, "Compute prepass depth must retain terrain blending");
	Check(Util::GetCurrentSceneDepthSRV(true) == &f.blend16Srv, "Pixel prepass depth must retain 16-bit selection");
	globals::features::reverseZ.active = true;
	Check(Util::GetCurrentSceneDepthSRV(true) == &f.blendSrv, "Reverse scene depth must retain its floating-point blend");
	globals::features::reverseZ.active = false;
	auto& terrain = globals::features::terrainBlending;
	terrain.blendedDepthTexture16 = nullptr;
	Check(Util::GetCurrentSceneDepthSRV(true) == &f.copySrv, "Missing blended depth must fall back");
	terrain.settings.Enabled = false;
	Check(Util::GetCurrentSceneDepthSRV(false) == &f.copySrv, "Disabled terrain must use native depth");
	terrain.settings.Enabled = true;
	terrain.loaded = false;
	Check(Util::GetCurrentSceneDepthSRV(false) == &f.copySrv, "Unloaded terrain must use native depth");
	terrain.loaded = true;
	Check(f.deferred.CopySceneDepth(), "Completed opaque depth must be copied");
	Check(f.copy.content == 42, "The published texture must contain current world geometry");
	Check(Util::GetCurrentSceneDepthSRV(false) == &f.copySrv && Util::GetCurrentSceneDepthSRV(true) == &f.copySrv,
		"Final depth must override both blended formats");
	Check(f.context.unbinds == 0, "Copying must preserve existing output bindings");
}

void TestPixelDepthPublication()
{
	for (bool reversed : { false, true }) {
		for (bool terrainEnabled : { false, true }) {
			for (bool clobbered : { false, true }) {
				Fixture f;
				globals::features::reverseZ.active = reversed;
				globals::features::terrainBlending.settings.Enabled = terrainEnabled;
				f.context.pixelViews.fill(&f.alternateSrv);
				auto* prepass = Util::GetCurrentSceneDepthSRV(true);
				f.context.PSSetShaderResources(17, 1, &prepass);
				if (clobbered)
					f.context.pixelViews[17] = &f.alternateSrv;
				auto expectedViews = f.context.pixelViews;
				expectedViews[17] = &f.copySrv;

				Check(f.deferred.CopySceneDepth(), "Pixel depth publication needs a completed copy");
				Check(f.context.pixelViews[17] == &f.copySrv,
					"Forward hair must sample completed depth without waiting for a water draw");
				Check(f.context.pixelViews == expectedViews,
					"Publishing pixel depth must preserve all other shader resources");
				auto* beforeWater = f.context.pixelViews[17];
				auto* waterDepth = Util::GetCurrentSceneDepthSRV(true);
				f.context.PSSetShaderResources(17, 1, &waterDepth);
				Check(f.context.pixelViews[17] == beforeWater,
					"A water draw must not change the depth source seen by forward hair");
			}
		}
	}
}

void TestInvalidation()
{
	Fixture f;
	Check(f.deferred.CopySceneDepth(), "Initial copy failed");
	++f.state.frameCount;
	Check(!f.deferred.IsSceneDepthFinal() && Util::GetCurrentSceneDepthSRV(false) == &f.blendSrv,
		"A previous frame's final depth must not reach early consumers");
	f.state.frameCount = std::numeric_limits<uint32_t>::max();
	Check(f.deferred.CopySceneDepth(), "Rollover copy failed");
	++f.state.frameCount;
	Check(!f.deferred.IsSceneDepthFinal(), "Frame counter rollover must invalidate final depth");
	Check(f.deferred.CopySceneDepth(), "Same-frame copy failed");
	f.shaderCache.enabled = false;
	f.deferred.EarlyPrepasses();
	Check(!f.deferred.IsSceneDepthFinal(), "Disabled early prepasses must still invalidate depth");
	Check(f.deferred.CopySceneDepth(), "Repeated world copy failed");
	f.Start();
	Check(!f.deferred.IsSceneDepthFinal(), "A disabled repeated world pass must invalidate depth in the same frame");
	Check(f.deferred.CopySceneDepth(), "Outside-world copy failed");
	f.state.inWorld = false;
	f.Start();
	Check(!f.deferred.IsSceneDepthFinal(), "A skipped outside-world pass must invalidate depth");
}

void TestFallbacks()
{
	for (int mode = 0; mode < 5; ++mode) {
		Fixture f;
		if (mode == 1)
			f.shaderCache.enabled = false;
		if (mode == 3)
			f.state.inWorld = false;
		f.Start();
		globals::features::terrainBlending.render = [&] { f.main.content = 60; };
		Deferred::Hooks::Main_RenderWorld_BlendedDecals::func = [&](auto...) { f.main.content += 1; };
		if (mode == 0)
			f.deferred.end = [&] { Check(f.deferred.CopySceneDepth(), "Early depth copy failed"); };
		else if (mode == 2)
			f.deferred.deferredPass = false;
		else if (mode == 4)
			f.deferred.end = [&] {
				f.renderer.depthStencils[1].texture = nullptr;
				Check(!f.deferred.CopySceneDepth(), "An unavailable early copy must fail");
				f.renderer.depthStencils[1].texture = &f.copy;
			};
		f.Decals();
		Check(f.context.copies == 1, "An early copy or fallback must produce exactly one depth copy");
		Check(f.copy.content == (mode == 0 || mode == 2 || mode == 4 ? 61 : 43), "Copy must follow terrain and native decals");
		Check(f.deferred.IsSceneDepthFinal(), "Fallback depth must be published for water");
		Check(f.context.pixelViews[17] == (mode == 1 || mode == 3 ? nullptr : &f.copySrv),
			"Only an active custom world pass may refresh pixel depth");
	}
}

void TestNativePixelBindings()
{
	for (bool inWorld : { false, true }) {
		for (int shaderCacheMode = 0; shaderCacheMode < 3; ++shaderCacheMode) {
			Fixture f;
			f.state.inWorld = inWorld;
			f.shaderCache.enabled = shaderCacheMode == 0;
			if (shaderCacheMode == 2)
				globals::shaderCache = nullptr;
			f.context.pixelViews.fill(&f.alternateSrv);
			auto expectedViews = f.context.pixelViews;
			if (inWorld && f.shaderCache.enabled)
				expectedViews[17] = &f.copySrv;
			Check(f.deferred.CopySceneDepth(), "Native fallback must retain the completed copy");
			Check(f.deferred.IsSceneDepthFinal() && f.copy.content == f.main.content,
				"Native fallback must still publish completed depth for water");
			Check(f.context.pixelViews == expectedViews,
				"Native passes must retain all existing pixel bindings");
		}
	}
}

void TestCubemapPreservesMainDepth()
{
	struct PassState
	{
		bool inWorld;
		bool deferredActive;
	};
	for (const auto [inWorld, deferredActive] : std::array{
			 PassState{ false, false }, PassState{ false, true },
			 PassState{ true, false }, PassState{ true, true } }) {
		for (bool completedDepth : { false, true }) {
			for (bool enabled : { false, true }) {
				Fixture f;
				f.state.inWorld = inWorld;
				f.shaderCache.enabled = enabled;
				f.deferred.deferredPass = deferredActive;
				if (completedDepth)
					Check(f.deferred.CopySceneDepth(), "Cubemap fixture must publish main depth");
				const int copies = f.context.copies;
				const auto views = f.context.pixelViews;
				unsigned batches = 0, decals = 0, deferredEnds = 0;
				RE::BSBatchRenderer renderer;
				RE::BSShaderAccumulator accumulator;
				Deferred::Hooks::Main_RenderWorld_Start::func = [&](auto* target, auto start, auto end, auto flags, auto group) {
					Check(target == &renderer && start == 1 && end == 9 && flags == 8 && group == -1,
						"Cubemap batches must retain their arguments");
					++batches;
				};
				Deferred::Hooks::Main_RenderWorld_BlendedDecals::func = [&](auto* target, auto flags) {
					Check(target == &accumulator && flags == 8, "Cubemap decals must retain their arguments");
					++decals;
				};
				f.deferred.end = [&] { ++deferredEnds; };
				globals::features::terrainBlending.render = [] { throw std::runtime_error("Cubemap must not composite main terrain"); };
				f.state.permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections);
				for (int face = 0; face < 6; ++face) {
					Deferred::Hooks::Main_RenderWorld_Start::thunk(&renderer, 1, 9, 8, -1);
					Check(f.deferred.IsSceneDepthFinal() == completedDepth, "Cubemap must preserve main-depth validity");
					Deferred::Hooks::Main_RenderWorld_BlendedDecals::thunk(&accumulator, 8);
				}
				Check(batches == 6 && decals == 6, "Every cubemap face must keep its native rendering calls");
				Check(f.context.copies == copies && f.context.pixelViews == views,
					"Cubemap must neither copy main depth nor alter its pixel bindings");
				Check(f.deferred.deferredStarts == 0 && deferredEnds == 0 && f.deferred.deferredPass == deferredActive,
					"Cubemap must preserve the enclosing deferred pass");
				f.state.permutationData.ExtraShaderDescriptor = 0;
				f.state.inWorld = true;
				globals::features::terrainBlending.render = [] {};
				Deferred::Hooks::Main_RenderWorld_Start::func = [](auto...) {};
				Deferred::Hooks::Main_RenderWorld_BlendedDecals::func = [](auto...) {};
				f.Start();
				Check(!f.deferred.IsSceneDepthFinal(), "The next main pass must invalidate its old depth");
				f.Decals();
				Check(f.context.copies == copies + 1 && f.deferred.IsSceneDepthFinal(),
					"Main rendering after cubemap capture must still publish completed depth");
			}
		}
	}
}

void TestCubemapExcludesWorldDiagnostics()
{
	for (bool detailed : { false, true }) {
		Fixture f;
		CSX::ProfilerRecording::WorldDetail::Start(detailed);
		CSX::ProfilerRecording::WorldDetail::BindOwner();
		f.state.permutationData.ExtraShaderDescriptor = static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections);
		f.Start();
		f.Decals();
		const auto detail = CSX::ProfilerRecording::InitialBatchesDetail::Take(f.state.frameCount);
		CSX::ProfilerRecording::WorldDetail::enabled.store(false);
		Check(detail.count == 0 && detail.unfinishedCaptures == 0 &&
				  CSX::ProfilerRecording::WorldDetail::budget.used == 0 &&
				  CSX::ProfilerRecording::WorldDetail::skippedScopes.load() == 0,
			"Cubemap must not allocate world-batch captures or consume world diagnostic scopes");
	}
}

void TestRedirection()
{
	Fixture f;
	f.renderer.depthStencils[0].depthSRV = &f.blendSrv;
	f.renderer.depthStencils[1].depthSRV = &f.blendSrv;
	f.shaderCache.enabled = false;
	f.Decals();
	Check(f.renderer.depthStencils[0].depthSRV == &f.mainSrv, "Skipped terrain must restore the main depth SRV");
	Check(Util::GetCurrentSceneDepthSRV(false) == &f.copySrv, "Skipped terrain must restore the physical copy SRV");
	f.renderer.depthStencils[0].depthSRV = &f.alternateSrv;
	f.renderer.depthStencils[1].depthSRV = &f.alternateSrv;
	Check(f.deferred.CopySceneDepth(), "Unredirected copy failed");
	Check(f.renderer.depthStencils[0].depthSRV == &f.alternateSrv && f.renderer.depthStencils[1].depthSRV == &f.alternateSrv,
		"Restoration must only replace terrain-owned redirections");
}

void TestUnavailableResources()
{
	for (int missing = 0; missing < 7; ++missing) {
		Fixture f;
		f.context.pixelViews[17] = &f.blend16Srv;
		switch (missing) {
		case 0:
			globals::game::renderer = nullptr;
			break;
		case 1:
			globals::d3d::context = nullptr;
			break;
		case 2:
			globals::state = nullptr;
			break;
		case 3:
			f.renderer.depthStencils[0].texture = nullptr;
			break;
		case 4:
			f.renderer.depthStencils[1].texture = nullptr;
			break;
		case 5:
			f.renderer.depthStencils[1].depthSRV = nullptr;
			break;
		case 6:
			f.renderer.depthStencils[1].depthSRV = &f.blendSrv;
			globals::features::terrainBlending.prepassSRVBackup = nullptr;
			break;
		}
		Check(!f.deferred.CopySceneDepth(), "Unavailable resources must reject the copy");
		Check(!f.deferred.IsSceneDepthFinal() && f.context.copies == 0, "Rejected copies must not publish final depth");
		Check(f.context.pixelViews[17] == &f.blend16Srv, "Rejected copies must preserve the existing pixel depth");
		if (missing == 0)
			Check(Util::GetCurrentSceneDepthSRV(false) == nullptr, "Missing renderer must return no view");
	}
}

void TestCharacterCaptureOrderingAndAdmission()
{
	for (int blocked = 0; blocked < 9; ++blocked) {
		Fixture f;
		f.Start();
		globals::features::upscaling.characters = blocked != 1;
		if (blocked == 2)
			f.shaderCache.enabled = false;
		if (blocked == 3)
			f.state.inWorld = false;
		if (blocked == 4)
			f.deferred.deferredPass = false;
		if (blocked == 5)
			globals::d3d::device = nullptr;
		if (blocked == 6)
			globals::features::upscaling.dimensionsAvailable = false;
		if (blocked == 7)
			f.deferred.categoryCaptureReady = false;
		if (blocked == 8)
			f.deferred.categoryEnabled = false;
		globals::features::terrainBlending.render = [&] { f.main.content = 60; };
		bool decalsRan = false, deferredEnded = false;
		auto& capture = NeuralRendering::CharacterRendering::Instance();
		capture.observe = [&] {
			Check(f.main.content == 60 && !decalsRan && !deferredEnded,
				"Authored categories must be captured after terrain and before decals/composite");
		};
		Deferred::Hooks::Main_RenderWorld_BlendedDecals::func = [&](auto...) { decalsRan = true; };
		f.deferred.end = [&] { deferredEnded = true; };
		f.Decals();
		Check(capture.captures == (blocked == 0 ? 1 : 0), "Character capture admission ignored a required producer/resource gate");
		Check(capture.invalidations == (blocked == 7 ? 1u : 0u), "Only an incomplete wide-mask pass should invalidate capture at the capture hook");
		Check(f.context.copies == 1 && f.deferred.IsSceneDepthFinal(), "Character capture must preserve final scene depth publication");
		if (blocked == 0) {
			Check(capture.categories == &f.categories && capture.depth == &f.mainSrv,
				"Character capture must consume authored masks and current main depth");
			Check(capture.width == 64 && capture.height == 48 && capture.frame == f.state.frameCount &&
					  capture.mask == 7 && capture.jitterX == 0.25f && capture.jitterY == -0.5f,
				"Character capture lost its frame, extent, category, or jitter identity");
		}
	}
}

void TestCharacterOccupancyAdmission()
{
	for (bool requested : { false, true }) {
		Fixture f;
		globals::features::upscaling.characters = true;
		globals::features::upscaling.characterSettings.packedCrops = true;
#ifdef DEVBENCH_BRIDGE_ENABLED
		globals::features::upscaling.characterSettings.experimentalGpuMaskSupport = requested;
#endif
		f.Start();
		f.Decals();
		const auto& capture = NeuralRendering::CharacterRendering::Instance();
		Check(capture.captures == 1, "GPU support test needs the real capture hook");
#ifdef DEVBENCH_BRIDGE_ENABLED
		Check(capture.gpuMaskSupport == requested, "DevBench support request was not forwarded");
#else
		(void)requested;
		Check(!capture.gpuMaskSupport, "Production must never request experimental GPU mask dispatch");
#endif
		Check(capture.tileCrops, "Actor Multi-Crop must request occupancy in production and DevBench builds");
	}
	for (unsigned blocked = 0; blocked < 5; ++blocked) {
		Fixture f;
		auto& upscaling = globals::features::upscaling;
		upscaling.characters = true;
		auto& settings = upscaling.characterSettings;
		settings.packedCrops = true;
		switch (blocked) {
		case 0:
			settings.packedCrops = false;
			break;
		case 1:
			upscaling.renderingMode = NeuralRendering::RenderingMode::Foveated;
			break;
		case 2:
			settings.sceneStrengthsEnabled = true;
			break;
		case 3:
			settings.cropMode = static_cast<unsigned>(NeuralRendering::CharacterCropMode::Uncropped);
			break;
		case 4:
			settings.maskTestMode = NeuralRendering::CharacterMaskTestMode::ForceOne;
			break;
		}
		f.Start();
		f.Decals();
		const auto& capture = NeuralRendering::CharacterRendering::Instance();
		Check(capture.captures == 1 && !capture.tileCrops,
			"Unsupported occupancy conditions must retain authored capture without an extra tile pass");
	}
}

void TestWorldDetailPreservesRenderCalls()
{
	Fixture f;
	unsigned batches = 0, decals = 0;
	Deferred::Hooks::Main_RenderWorld_Start::func = [&](auto...) { ++batches; };
	Deferred::Hooks::Main_RenderWorld_BlendedDecals::func = [&](auto...) { ++decals; };
	CSX::ProfilerRecording::WorldDetail::Start(true);
	CSX::ProfilerRecording::WorldDetail::BindOwner();
	for (unsigned i = 0; i < CSX::ProfilerRecording::WorldDetail::kMaximumScopesPerFrame; ++i)
		Check(CSX::ProfilerRecording::WorldDetail::Admit(f.state.frameCount), "scope budget fixture failed");
	f.Start();
	f.Decals();
	const auto detail = CSX::ProfilerRecording::InitialBatchesDetail::Take(f.state.frameCount);
	Check(detail.count == 1 && detail.captures[0]->completed && detail.captures[0]->end >= detail.captures[0]->start && detail.captures[0]->thread != 0, "world detail lost root interval identity");
	CSX::ProfilerRecording::WorldDetail::enabled.store(false);
	Check(batches == 1 && decals == 1, "world detail changed engine render-call routing");
	Check(f.context.copies == 1 && f.deferred.IsSceneDepthFinal(), "world detail disrupted scene depth publication");
}

int main()
{
	try {
		TestSources();
		TestPixelDepthPublication();
		TestInvalidation();
		TestFallbacks();
		TestNativePixelBindings();
		TestCubemapPreservesMainDepth();
		TestCubemapExcludesWorldDiagnostics();
		TestRedirection();
		TestUnavailableResources();
		TestCharacterCaptureOrderingAndAdmission();
		TestCharacterOccupancyAdmission();
		TestWorldDetailPreservesRenderCalls();
		std::cout << "Scene depth: source selection, pixel publication, invalidation, fallback ordering, restoration and missing resources passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
