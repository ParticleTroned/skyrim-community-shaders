#include <d3d11.h>
#include <winrt/base.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <unordered_set>
#include <vector>

namespace RE::BSGraphics
{
	struct VertexShader;
}

using std::uint32_t;
using std::uint64_t;

namespace
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	struct RefCounted
	{
		inline static unsigned live = 0;
		ULONG references = 1;
		RefCounted() { ++live; }
		virtual ~RefCounted() { --live; }
		ULONG AddRef() { return ++references; }
		ULONG Release()
		{
			const auto remaining = --references;
			if (!remaining)
				delete this;
			return remaining;
		}
	};

	struct FakeDepthState : RefCounted
	{
		D3D11_DEPTH_STENCIL_DESC desc{};
		unsigned reads = 0;
		void GetDesc(D3D11_DEPTH_STENCIL_DESC* value)
		{
			++reads;
			*value = desc;
		}
	};
	struct FakeView : RefCounted
	{};
	struct FakeDevice : RefCounted
	{
		unsigned creates = 0;
		bool fail = false;
		HRESULT CreateDepthStencilState(const D3D11_DEPTH_STENCIL_DESC* desc, FakeDepthState** value)
		{
			++creates;
			*value = nullptr;
			if (fail)
				return E_FAIL;
			*value = new FakeDepthState;
			(*value)->desc = *desc;
			return S_OK;
		}
	};
	struct FakeContext
	{
		winrt::com_ptr<FakeDepthState> depth;
		std::array<winrt::com_ptr<FakeView>, 18> slots;
		UINT stencil = 0;
		unsigned depthBinds = 0;
		void OMGetDepthStencilState(FakeDepthState** state, UINT* ref)
		{
			depth.copy_to(state);
			*ref = stencil;
		}
		void OMSetDepthStencilState(FakeDepthState* state, UINT ref)
		{
			depth.copy_from(state);
			stencil = ref;
			++depthBinds;
		}
		void PSGetShaderResources(UINT slot, UINT count, FakeView** views)
		{
			Require(count == 1, "unexpected SRV query count");
			slots.at(slot).copy_to(views);
		}
		void PSSetShaderResources(UINT slot, UINT count, FakeView** views)
		{
			Require(count == 1, "unexpected SRV bind count");
			slots.at(slot).copy_from(*views);
		}
	};
	struct ConstantBuffer
	{
		std::array<std::byte, 16> bytes{};
		unsigned uploads = 0;
		bool fail = false;
		template <class T>
		void Update(const T& data)
		{
			static_assert(sizeof(T) == 16);
			if (fail)
				throw std::runtime_error("injected upload failure");
			std::memcpy(bytes.data(), &data, sizeof(data));
			++uploads;
		}
	};
}

namespace RE
{
	struct BSShader
	{
		enum class Type
		{
			Utility,
			Lighting
		};
		struct ShaderType
		{
			Type value = Type::Utility;
			Type get() const { return value; }
		} shaderType;
	};
	struct BSRenderPass;
	struct BSShaderProperty;
	struct BSGeometry;
}
namespace REL
{
	uint32_t Relocate(uint32_t, uint32_t, uint32_t vr) { return vr; }
	struct Module
	{
		static Module get() { return {}; }
		std::uintptr_t base() const { return 0; }
	};
}
namespace FrameAnnotations
{
	bool shadowmasks = true;
	bool IsInRenderShadowmasksPhase() { return shadowmasks; }
}
namespace globals
{
	namespace d3d
	{
		FakeDevice* device = nullptr;
		FakeContext* context = nullptr;
	}
	namespace game
	{
		bool isVR = true;
	}
	namespace features
	{
		struct VR
		{
			bool culling = true;
			bool* gDepthBufferCulling = &culling;
		} vr;
	}
	struct State
	{
		bool developer = false;
		RE::BSShader* currentShader = nullptr;
		uint32_t currentPixelDescriptor = 0;
		bool IsDeveloperMode() const { return developer; }
	} testState;
	auto* state = &testState;
}
namespace Util
{
	unsigned names = 0;
	FakeView* sceneDepth = nullptr;
	void SetResourceName(FakeDepthState*, const char*) { ++names; }
	FakeView* GetCurrentSceneDepthSRV(bool prefer16)
	{
		Require(!prefer16, "shadowmasks must retain R32 selection");
		return sceneDepth;
	}
}
namespace logger
{
	unsigned calls = 0;
	template <class... Args>
	void debug(const char*, Args&&...)
	{
		++calls;
	}
}

#define STATIC_ASSERT_ALIGNAS_16(T) static_assert(sizeof(T) % 16 == 0)
struct TerrainBlending
{
	bool loaded = true;
	struct Settings
	{
		bool Enabled = true;
	} settings;
#include "terrain_blending_payload.h"
#include "terrain_blending_storage.h"
public:
	ConstantBuffer* depthBlendCB = nullptr;
	void SetupResources();
	void OnBeginTechnique(RE::BSShader*, uint32_t, uint32_t);
	void OnShadowmaskPhaseEnd();
	void OnUtilitySetupGeometry(RE::BSShader*, RE::BSRenderPass*, uint32_t, uint32_t);
	void OnShaderPropertySetupGeometry(RE::BSShaderProperty*, RE::BSGeometry*, bool, uint32_t);
	void OnSetDirtyStates(bool, uint32_t);
	void Upload(uint32_t blendWidth, uint32_t blendHeight)
	{
#include "terrain_blending_upload.h"
	}
};

// Exercise the production control flow with counted COM boundaries and real com_ptr ownership.
#define ID3D11DepthStencilState FakeDepthState
#define ID3D11ShaderResourceView FakeView
#define ID3D11Device FakeDevice
#define ID3D11DeviceContext FakeContext
namespace
{
#include "terrain_blending_helpers.h"
}
#include "terrain_blending_hooks.h"
#include "terrain_blending_reset.h"
#undef ID3D11DepthStencilState
#undef ID3D11ShaderResourceView
#undef ID3D11Device
#undef ID3D11DeviceContext

namespace
{
	template <class T>
	winrt::com_ptr<T> Owned()
	{
		winrt::com_ptr<T> result;
		result.attach(new T);
		return result;
	}

	winrt::com_ptr<FakeDepthState> SourceState()
	{
		auto state = Owned<FakeDepthState>();
		state->desc.DepthEnable = TRUE;
		state->desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		state->desc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
		state->desc.StencilEnable = TRUE;
		state->desc.StencilReadMask = 0x7F;
		state->desc.StencilWriteMask = 0xA5;
		state->desc.FrontFace = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_REPLACE, D3D11_STENCIL_OP_INCR, D3D11_COMPARISON_EQUAL };
		state->desc.BackFace = { D3D11_STENCIL_OP_DECR, D3D11_STENCIL_OP_ZERO, D3D11_STENCIL_OP_INVERT, D3D11_COMPARISON_NOT_EQUAL };
		return state;
	}

	struct Fixture
	{
		winrt::com_ptr<FakeDevice> device = Owned<FakeDevice>();
		winrt::com_ptr<FakeDepthState> source = SourceState();
		winrt::com_ptr<FakeView> originalDepth = Owned<FakeView>();
		winrt::com_ptr<FakeView> sceneDepth = Owned<FakeView>();
		FakeContext context;
		RE::BSShader shader;
		TerrainBlending terrain;
		Fixture()
		{
			globals::d3d::device = device.get();
			globals::d3d::context = &context;
			globals::state = &globals::testState;
			globals::testState = {};
			globals::state->currentShader = &shader;
			globals::state->currentPixelDescriptor = kShadowmaskDepthDescriptor1;
			globals::game::isVR = true;
			globals::features::vr.culling = true;
			globals::features::vr.gDepthBufferCulling = &globals::features::vr.culling;
			FrameAnnotations::shadowmasks = true;
			Util::sceneDepth = sceneDepth.get();
			slot2FallbackState = {};
			depthOverrideFallbackState = {};
			Clobber(37);
		}
		~Fixture()
		{
			ReleaseEngineHookTechniqueOverride();
			ResetEngineHookDepthStateCache();
			globals::d3d::context = nullptr;
			globals::d3d::device = nullptr;
			Util::sceneDepth = nullptr;
		}
		void Clobber(UINT stencil)
		{
			context.OMSetDepthStencilState(source.get(), stencil);
			context.slots[2] = originalDepth;
			context.slots[17] = originalDepth;
		}
		void Begin(uint32_t descriptor = kShadowmaskDepthDescriptor1)
		{
			globals::state->currentPixelDescriptor = descriptor;
			terrain.OnBeginTechnique(&shader, descriptor, kCallerRvaSlot2AndDepthOverrideA);
		}
		void CheckForced(UINT stencil, bool slot17 = true)
		{
			Require(context.depth && context.depth.get() != source.get(), "depth override missing");
			auto expected = source->desc;
			expected.DepthFunc = D3D11_COMPARISON_ALWAYS;
			Require(std::memcmp(&context.depth->desc, &expected, sizeof(expected)) == 0, "depth override changed other descriptor fields");
			Require(context.stencil == stencil, "late hook changed the native stencil reference");
			Require(context.slots[2] == sceneDepth, "slot 2 correction missing");
			if (slot17)
				Require(context.slots[17] == sceneDepth, "slot 17 correction missing");
		}
		void CheckRestored()
		{
			Require(context.depth == source && context.stencil == 37, "original depth state/reference not restored");
			Require(context.slots[2] == originalDepth && context.slots[17] == originalDepth, "original SRVs not restored");
		}
	};

	void CacheAndLateHooks()
	{
		Fixture f;
		const auto names = Util::names;
		for (unsigned i = 0; i < 100; ++i) {
			f.Begin();
			f.CheckForced(37);
			f.Clobber(41);
			f.terrain.OnUtilitySetupGeometry(&f.shader, nullptr, 0, kCallerRvaSlot2AndDepthOverrideB);
			f.CheckForced(41);
			f.Clobber(43);
			f.terrain.OnShaderPropertySetupGeometry(nullptr, nullptr, true, kCallerRvaSlot2AndDepthOverrideB);
			f.CheckForced(43, false);
			f.Clobber(47);
			f.terrain.OnSetDirtyStates(false, kCallerRvaSlot2AndDepthOverrideA);
			f.CheckForced(47);
			f.terrain.OnShadowmaskPhaseEnd();
			f.CheckRestored();
		}
		Require(f.device->creates == 1 && f.source->reads == 1 && Util::names == names + 1, "warm activations still create or describe states");
		Require(f.source->references == 3, "cache must retain source identity without leaking activations");
		f.terrain.SetupResources();
		Require(f.source->references == 2 && f.device->references == 1, "resource recreation retained cache ownership");
		f.Begin();
		Require(f.device->creates == 2, "resource recreation did not invalidate cache");
		f.terrain.SetupResources();
		f.CheckForced(37);
		f.terrain.OnShadowmaskPhaseEnd();
		f.CheckRestored();
	}

	void EvictionAndDevices()
	{
		Fixture f;
		f.Begin();
		auto active = f.context.depth;
		std::vector<winrt::com_ptr<FakeDepthState>> sources;
		for (size_t i = 0; i < kDepthOverrideCacheCapacity + 1; ++i) {
			sources.push_back(SourceState());
			Require(!!GetEngineHookDepthState(f.device.get(), sources.back().get()), "bounded cache stopped producing states");
		}
		Require(depthOverrideCache.size() == kDepthOverrideCacheCapacity, "cache capacity changed");
		Require(f.source->references == 2, "evicted source still retained by cache");
		Require(active.get() == engineHookTechniqueState.forcedDepthStencilState, "cache eviction invalidated active override");
		f.Clobber(49);
		f.terrain.OnSetDirtyStates(false, kCallerRvaSlot2AndDepthOverrideA);
		Require(f.context.depth == active && f.context.stencil == 49, "late bind lost evicted active override");
		f.terrain.OnShadowmaskPhaseEnd();
		f.CheckRestored();

		auto otherDevice = Owned<FakeDevice>();
		auto otherSource = SourceState();
		Require(!!GetEngineHookDepthState(otherDevice.get(), otherSource.get()), "new device cache failed");
		Require(otherDevice->creates == 1 && f.device->references == 1, "device change did not retire old cache");
		for (const auto& source : sources)
			Require(source->references == 1, "device change retained old source");
	}

	void FailureAndGates()
	{
		Fixture f;
		f.device->fail = true;
		f.Begin();
		Require(f.context.depth == f.source && !engineHookTechniqueState.depthStateForced, "failed creation changed depth state");
		f.terrain.OnShadowmaskPhaseEnd();
		f.CheckRestored();
		f.device->fail = false;
		f.Begin();
		f.CheckForced(37);
		Require(f.device->creates == 2, "failed creation poisoned future cache use");
		f.Begin(kShadowmaskDepthDescriptor0);
		Require(f.context.depth == f.source && !engineHookTechniqueState.depthStateForced, "descriptor 0 must not force depth");
		f.terrain.OnShadowmaskPhaseEnd();
		f.CheckRestored();

		for (unsigned gate = 0; gate < 6; ++gate) {
			f.Begin();
			f.CheckForced(37);
			switch (gate) {
			case 0:
				globals::game::isVR = false;
				break;
			case 1:
				f.terrain.loaded = false;
				break;
			case 2:
				f.terrain.settings.Enabled = false;
				break;
			case 3:
				globals::features::vr.culling = false;
				break;
			case 4:
				FrameAnnotations::shadowmasks = false;
				break;
			case 5:
				f.shader.shaderType.value = RE::BSShader::Type::Lighting;
				break;
			}
			f.Begin();
			f.CheckRestored();
			const auto binds = f.context.depthBinds;
			f.terrain.OnUtilitySetupGeometry(&f.shader, nullptr, 0, kCallerRvaSlot2AndDepthOverrideA);
			f.terrain.OnShaderPropertySetupGeometry(nullptr, nullptr, true, kCallerRvaSlot2AndDepthOverrideA);
			f.terrain.OnSetDirtyStates(false, kCallerRvaSlot2AndDepthOverrideA);
			Require(f.context.depthBinds == binds, "inactive gate still applied an override");
			globals::game::isVR = f.terrain.loaded = f.terrain.settings.Enabled = globals::features::vr.culling = FrameAnnotations::shadowmasks = true;
			f.shader.shaderType.value = RE::BSShader::Type::Utility;
		}
		f.Begin();
		f.Clobber(51);
		const auto binds = f.context.depthBinds;
		f.terrain.OnSetDirtyStates(true, kCallerRvaSlot2AndDepthOverrideA);
		Require(f.context.depthBinds == binds, "compute state received graphics override");
		globals::d3d::context = nullptr;
		f.Begin();
		Require(!engineHookTechniqueState.active && !engineHookTechniqueState.depthStateForced, "null context leaked active ownership");
		globals::d3d::context = &f.context;
		f.Clobber(37);
		f.terrain.SetupResources();
		f.source->desc.DepthEnable = FALSE;
		const auto creates = f.device->creates;
		f.Begin();
		Require(f.context.depth == f.source && f.device->creates == creates, "disabled depth must not create an override");
		f.terrain.OnShadowmaskPhaseEnd();
		f.source->desc.DepthEnable = TRUE;
		f.source->desc.DepthFunc = D3D11_COMPARISON_ALWAYS;
		f.Begin();
		Require(f.context.depth == f.source && f.device->creates == creates, "ALWAYS state must not create an override");
	}

	template <class T>
	constexpr bool HasDiagnosticStorage = requires(T value) { value.blockedCallerRvas; };

	void CallerFallbacks()
	{
		Fixture f;
		for (bool developer : { false, true }) {
			globals::state->developer = developer;
			for (bool depth : { false, true }) {
				auto& state = depth ? depthOverrideFallbackState : slot2FallbackState;
				state = {};
				auto allow = depth ? ShouldApplyDepthOverrideForCaller : ShouldApplySlot2Rewrite;
				for (unsigned i = 0; i < 4; ++i)
					Require(!allow(0x1234), "fallback activated before five rejections");
				Require(allow(0x1234) && state.broadFallbackActive && state.rejectTotal == 5, "fallback threshold changed");
				Require(allow(kCallerRvaSlot2AndDepthOverrideA) && !state.broadFallbackActive && state.sawAllowlistedHit, "allowlisted caller did not collapse fallback");
				for (unsigned i = 0; i < 100; ++i)
					Require(!allow(0x5678), "known caller must prevent re-expansion");
#ifdef DEVBENCH_BRIDGE_ENABLED
				static_assert(HasDiagnosticStorage<CallerFallbackState>);
				Require(state.blockedCallerRvas.size() == (developer ? 2u : 0u), "inactive diagnostics still collected rejected callers");
#else
				static_assert(!HasDiagnosticStorage<CallerFallbackState>);
				Require(logger::calls == 0, "production emitted developer logs");
#endif
				MaybeResetCallerFallbackOnGateTransition(state, false, "off");
				MaybeResetCallerFallbackOnGateTransition(state, true, "on");
				Require(!state.broadFallbackActive && !state.sawAllowlistedHit && state.rejectTotal == 0, "gate reset lost functional policy");
			}
		}
	}

	void ConstantUploads()
	{
		Fixture f;
		ConstantBuffer buffer;
		f.terrain.depthBlendCB = &buffer;
		f.terrain.Upload(2048, 1024);
		for (unsigned i = 0; i < 100; ++i)
			f.terrain.Upload(2048, 1024);
		Require(buffer.uploads == 1, "unchanged bounds still upload");
		f.terrain.Upload(2049, 1024);
		f.terrain.Upload(2049, 1025);
		Require(buffer.uploads == 3, "changed width or height missed upload");
		TerrainBlending::DepthBlendCB expected{ 2049, 1025, {} };
		Require(std::memcmp(buffer.bytes.data(), &expected, sizeof(expected)) == 0, "constant payload or padding changed");
		buffer.fail = true;
		bool threw = false;
		try {
			f.terrain.Upload(1024, 512);
		} catch (const std::runtime_error&) {
			threw = true;
		}
		Require(threw, "upload failure was swallowed");
		buffer.fail = false;
		f.terrain.Upload(2049, 1025);
		Require(buffer.uploads == 4, "failed upload retained valid cache for old dimensions");
		f.terrain.Upload(2049, 1025);
		Require(buffer.uploads == 4, "successful retry failed to cache");
		f.terrain.SetupResources();
		ConstantBuffer replacement;
		f.terrain.depthBlendCB = &replacement;
		f.terrain.Upload(2049, 1025);
		Require(replacement.uploads == 1, "recreated buffer skipped its first upload");
	}
}

int main()
{
	try {
		CacheAndLateHooks();
		EvictionAndDevices();
		FailureAndGates();
		CallerFallbacks();
		ConstantUploads();
		Require(RefCounted::live == 0, "COM references leaked");
		std::cout << "Terrain blending cache, hook, fallback and upload checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
