#include "Diagnostics/SkylightingSchedule.h"
#include "Features/Skylighting/ReceiverCulling.h"
#include "Utils/RuntimeToggle.h"
#include "skylighting_camera_projection_cases.h"
#include <cstring>

#include "commonlib_d3d_bridge_fake.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using UINT = unsigned int;
using uint = unsigned int;
namespace RE
{
	struct NiCamera;
}
namespace logger
{
	inline void warn(const char*) {}
}
#define CS_GPU_PASS(name)
constexpr uint kOcclusionCornerCount = 4;
constexpr uint kAllOcclusionCornersMask = 15;
struct float3
{
	float x = 0, y = 0, z = 0;
	float3 operator-(const float3& b) const { return { x - b.x, y - b.y, z - b.z }; }
	float3 operator*(const float3& b) const { return { x * b.x, y * b.y, z * b.z }; }
	float3 operator/(const float3& b) const { return { x / b.x, y / b.y, z / b.z }; }
};
struct float4
{
	float x = 0, y = 0, z = 0, w = 0;
};
namespace REX::W32
{
	struct XMFLOAT4X4
	{
		float data[16]{};
	};
}
namespace DirectX
{
	struct XMINT3
	{
		int x = 0, y = 0, z = 0;
	};
}
namespace RE
{
	struct NiCamera
	{
		struct
		{
			float3 translate;
		} world;
		struct Projection
		{
			float worldToCam[4][4]{};
		} flat, vr;
		struct
		{
			struct
			{
				float fLeft = -1, fRight = 1, fTop = 1, fBottom = -1;
				bool bOrtho = true;
			} viewFrustum;
		} data;
		Projection& GetRuntimeData() { return flat; }
		Projection& GetVRRuntimeData() { return vr; }
		auto& GetRuntimeData2() { return data; }
	};
	struct BSSceneGraph
	{
		struct
		{
			struct
			{
				NiCamera* value = nullptr;
				NiCamera* get() const { return value; }
			} camera;
		} data;
		auto& GetRuntimeData() { return data; }
	};
	struct SceneGraph : BSSceneGraph
	{};
	struct Main
	{
		static inline SceneGraph* scene = nullptr;
		static inline unsigned reads = 0;
		static SceneGraph* WorldRootNode()
		{
			++reads;
			return scene;
		}
	};
	struct Sky
	{
		enum class Mode
		{
			kNone,
			kFull
		};
		struct
		{
			Mode value = Mode::kFull;
			Mode get() const { return value; }
		} mode;
	};
	namespace RENDER_TARGETS_DEPTHSTENCIL
	{
		constexpr uint kSHADOWMAPS_ESRAM = 0;
		constexpr uint kPRECIPITATION_OCCLUSION_MAP = 1;
	}
}
struct ID3D11ComputeShader
{};
struct ID3D11SamplerState
{};
struct ID3D11ShaderResourceView
{
	template <class Desc>
	void GetDesc(Desc*) const
	{}
};
struct ID3D11DepthStencilView : ID3D11ShaderResourceView
{};
struct ID3D11UnorderedAccessView
{
	std::array<float, 4> floats{};
	std::array<UINT, 4> uints{};
};
template <class T>
struct View
{
	T* value = nullptr;
	T* get() const { return value; }
	T* operator->() const { return value; }
	T** put() { return &value; }
	View& operator=(std::nullptr_t)
	{
		value = nullptr;
		return *this;
	}
	explicit operator bool() const { return value != nullptr; }
};
namespace winrt
{
	template <class T>
	using com_ptr = View<T>;
}
namespace SKSE::stl
{
	template <class F>
	struct scope_exit
	{
		F run;
		explicit scope_exit(F f) : run(std::move(f)) {}
		~scope_exit() { run(); }
	};
}
struct D3D11_TEXTURE2D_DESC
{
	UINT Width = 1024, Height = 1024;
	struct
	{
		UINT Count = 1;
	} SampleDesc;
};
struct D3D11_DEPTH_STENCIL_VIEW_DESC
{};
struct D3D11_TEXTURE3D_DESC
{
	uint Width, Height, Depth, MipLevels, Format, Usage, BindFlags, CPUAccessFlags, MiscFlags;
};
struct D3D11_SHADER_RESOURCE_VIEW_DESC
{
	uint Format, ViewDimension;
	struct
	{
		uint MostDetailedMip, MipLevels;
	} Texture3D;
};
struct D3D11_UNORDERED_ACCESS_VIEW_DESC
{
	uint Format, ViewDimension;
	struct
	{
		uint MipSlice, FirstWSlice, WSize;
	} Texture3D;
};
struct D3D11_SAMPLER_DESC
{
	uint Filter, AddressU, AddressV, AddressW, ComparisonFunc;
	float MinLOD, MaxLOD;
};
constexpr uint DXGI_FORMAT_R16G16B16A16_FLOAT = 1, DXGI_FORMAT_R16_UINT = 2, DXGI_FORMAT_R32_UINT = 3, DXGI_FORMAT_R8_UNORM = 4;
constexpr uint D3D11_USAGE_DEFAULT = 0, D3D11_BIND_SHADER_RESOURCE = 1, D3D11_BIND_UNORDERED_ACCESS = 2;
constexpr uint D3D11_SRV_DIMENSION_TEXTURE3D = 0, D3D11_UAV_DIMENSION_TEXTURE3D = 0;
constexpr uint D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR = 0, D3D11_TEXTURE_ADDRESS_CLAMP = 0, D3D11_COMPARISON_LESS_EQUAL = 0;
constexpr float D3D11_FLOAT32_MAX = 1e38f;
namespace Allocation
{
	inline unsigned calls = 0, failAt = 0, liveTextures = 0;
	inline std::function<void()> duringCreate;
	void Step()
	{
		if (++calls == failAt)
			throw std::runtime_error("injected resource creation failure");
		if (duringCreate) {
			auto callback = std::move(duringCreate);
			duringCreate = {};
			callback();
		}
	}
}
struct ID3D11Device
{
	ID3D11SamplerState sampler;
	int CreateSamplerState(const D3D11_SAMPLER_DESC*, ID3D11SamplerState** output)
	{
		Allocation::Step();
		*output = &sampler;
		return 0;
	}
};
namespace DX
{
	void ThrowIfFailed(int result)
	{
		if (result)
			throw std::runtime_error("resource creation failed");
	}
}
struct Texture3D
{
	Texture3D() { ++Allocation::liveTextures; }
	template <class Desc>
	Texture3D(const Desc&, const char*)
	{
		Allocation::Step();
		++Allocation::liveTextures;
	}
	~Texture3D() { --Allocation::liveTextures; }
	template <class Desc>
	void CreateSRV(const Desc&)
	{
		Allocation::Step();
	}
	void CreateUAV(const D3D11_UNORDERED_ACCESS_VIEW_DESC&) { Allocation::Step(); }
	void CreateDSV(const D3D11_DEPTH_STENCIL_VIEW_DESC&) { Allocation::Step(); }
	template <class Desc>
	void GetDesc(Desc*) const
	{}
	ID3D11ShaderResourceView srvObject;
	ID3D11UnorderedAccessView uavObject;
	ID3D11DepthStencilView dsvObject;
	View<ID3D11ShaderResourceView> srv{ &srvObject };
	View<ID3D11UnorderedAccessView> uav{ &uavObject };
	View<ID3D11DepthStencilView> dsv{ &dsvObject };
	View<Texture3D> resource{ this };
};
using Texture2D = Texture3D;
struct RecordingContext
{
	unsigned dispatchCount = 0;
	unsigned dispatchedSlices = 0;
	unsigned computeStateCalls = 0;
	std::array<ID3D11ShaderResourceView*, 64> pixelResources{};
	void CSSetSamplers(uint, uint, ID3D11SamplerState* const*) { ++computeStateCalls; }
	void CSSetShaderResources(uint, uint, ID3D11ShaderResourceView* const*) { ++computeStateCalls; }
	void CSSetUnorderedAccessViews(uint, uint, ID3D11UnorderedAccessView* const*, const UINT*) { ++computeStateCalls; }
	void CSSetShader(ID3D11ComputeShader*, void*, uint) { ++computeStateCalls; }
	void Dispatch(uint, uint, uint slices)
	{
		++dispatchCount;
		dispatchedSlices = slices;
	}
	unsigned clearCount = 0;
	std::vector<UINT> unboundSlots;
	std::function<void()> duringClear;
	void PSGetShaderResources(UINT slot, UINT, ID3D11ShaderResourceView** views) { *views = pixelResources[slot]; }
	void PSSetShaderResources(UINT slot, UINT count, ID3D11ShaderResourceView* const* views)
	{
		for (uint i = 0; i < count; ++i) {
			pixelResources[slot + i] = views[i];
			if (!views[i])
				unboundSlots.push_back(slot + i);
		}
	}
	void Cleared()
	{
		++clearCount;
		if (duringClear) {
			auto callback = std::move(duringClear);
			duringClear = {};
			callback();
		}
	}
	void ClearUnorderedAccessViewFloat(ID3D11UnorderedAccessView* view, const float* values)
	{
		for (unsigned i = 0; i < 4; ++i)
			view->floats[i] = values[i];
		Cleared();
	}
	void ClearUnorderedAccessViewUint(ID3D11UnorderedAccessView* view, const UINT* values)
	{
		for (unsigned i = 0; i < 4; ++i)
			view->uints[i] = values[i];
		Cleared();
	}
};
struct RecordingState
{
	uint32_t frameCount = 1;
	bool blocked = false;
	bool pendingPostLoadRuntimeReset = false;
	bool IsSaveLoadSafeModeActive() const { return blocked; }
	bool IsEngineSaveLoadActivityActive() const { return false; }
	bool IsMainOrLoadingMenuOpen() const { return false; }
	bool isMapMenuOpen = false;
	unsigned updates = 0;
	std::function<void()> update;
	void UpdateFeatureData(bool inWorld)
	{
		if (!inWorld)
			throw std::runtime_error("expected world publication");
		++updates;
		update();
	}
};
struct Renderer
{
	struct Data
	{
		struct
		{
			Texture2D* texture = nullptr;
			ID3D11ShaderResourceView* depthSRV = nullptr;
			ID3D11DepthStencilView* views[1]{};
		} depthStencils[2];
	} data;
	Data& GetDepthStencilData() { return data; }
};
struct Deferred
{
	Texture3D* directionalShadowLights = nullptr;
};
namespace globals
{
	inline RecordingState* state = nullptr;
	inline Deferred* deferred = nullptr;
	namespace game
	{
		inline bool isVR = false;
		inline Renderer* renderer = nullptr;
		inline void* shadowState = nullptr;
		inline RE::Sky* sky = nullptr;
	}
	namespace d3d
	{
		inline RecordingContext* context = nullptr;
		inline ID3D11Device* device = nullptr;
	}
}
namespace Util
{
	void SetResourceName(ID3D11SamplerState*, const char*) {}
	inline bool rendererAvailable = true;
	bool GetRendererContextLock(Renderer* renderer, RecordingContext* context) { return renderer && context && rendererAvailable; }
	struct RendererOwnership
	{
		bool owned;
		explicit RendererOwnership(bool available) : owned(available) {}
		explicit operator bool() const { return owned; }
	};
	inline bool interior = false;
	inline float3 eye;
	float3 GetEyePosition(uint) { return eye; }
	bool IsInterior() { return interior; }
}
struct Skylighting
{
#include "skylighting_buffer_under_test.h"
	bool probeUpdateBufferEnabled = false;
	bool probeUpdateShadowDataAvailable = false;
	void ClearShadowHistory();
	bool loaded = true;
	void* resourceDevice = nullptr;
	Texture2D* texOcclusion = nullptr;
	Texture2D* texZenithOcclusion = nullptr;
	View<ID3D11ComputeShader> probeUpdateCompute;
	View<ID3D11SamplerState> comparisonSampler;
	bool shadowAvailable = false;
	bool HasCurrentShadowData() const { return shadowAvailable; }
	bool HasProbeUpdateResources() const;
	float3 GetProbeCellSize() const;
	float3 GetProbeCell(float3 a_eyePosition) const;
	template <bool detailed = false>
	bool PrepareOcclusionCapture(const std::optional<float3>& worldEyePosition, CSX::ProfilerRecording::SkylightingSchedule* detail = nullptr);
	SkylightingCB GetCommonBufferData(bool inWorld);
	void Prepass();
	void SetupRenderTargetResources();
	void SetupResources();
	void ApplyProbeGridQuality();
	const char* GetPerformanceCostMeasurementWaitText() const;
	unsigned compilations = 0;
	std::function<void()> compile;
	void ClearShaderCache();
	void CompileComputeShaders()
	{
		++compilations;
		if (compile)
			compile();
	}
	Texture3D* texProbeArray = nullptr;
	Texture3D* texAccumFramesArray = nullptr;
	Texture3D* texShadowBitmask = nullptr;
	Texture3D* texShadowVisibility = nullptr;
	UINT probeArrayDims[3] = { 192, 192, 96 };
	void QueueResetSkylighting(bool rebuild = false);
	bool HasPendingReset() const;
	void EarlyPrepass();
	bool UpdateInteriorState();
	void ResetSkylighting();
};

struct ProbeGridPreset
{
	uint Width, Height, Depth;
};
uint ClampProbeGridQuality(uint quality) { return std::min(quality, 2u); }
const ProbeGridPreset& GetProbeGridPreset(uint quality)
{
	static constexpr ProbeGridPreset presets[] = { { 128, 128, 64 }, { 192, 192, 96 }, { 256, 256, 128 } };
	return presets[ClampProbeGridQuality(quality)];
}
#include "skylighting_lifecycle_under_test.h"

void Require(bool value, const char* message)
{
	if (!value)
		throw std::runtime_error(message);
}
struct Fixture
{
	RecordingContext context;
	Texture3D probes, confidence, mask, visibility, occlusion, zenith;
	RecordingState state;
	Renderer renderer;
	Deferred deferred;
	RE::Sky sky;
	ID3D11ComputeShader compute;
	ID3D11SamplerState sampler;
	ID3D11DepthStencilView dsv;
	ID3D11Device device;
	Skylighting::SkylightingCB published{};
	Skylighting feature;
	Fixture()
	{
		globals::game::isVR = false;
		RE::Main::scene = nullptr;
		RE::Main::reads = 0;
		Allocation::calls = Allocation::failAt = 0;
		Allocation::duringCreate = {};
		globals::d3d::device = nullptr;
		globals::d3d::context = &context;
		Util::interior = false;
		Util::eye = {};
		globals::state = &state;
		globals::game::renderer = &renderer;
		globals::game::shadowState = &renderer;
		globals::game::sky = &sky;
		globals::deferred = &deferred;
		deferred.directionalShadowLights = &occlusion;
		renderer.data.depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kSHADOWMAPS_ESRAM].depthSRV = &occlusion.srvObject;
		feature.texOcclusion = &occlusion;
		feature.texZenithOcclusion = &zenith;
		feature.probeUpdateCompute.value = &compute;
		feature.comparisonSampler.value = &sampler;
		state.update = [&] { published = feature.GetCommonBufferData(true); };
		feature.texProbeArray = &probes;
		feature.texAccumFramesArray = &confidence;
		feature.texShadowBitmask = &mask;
		feature.texShadowVisibility = &visibility;
		auto& precipitation = renderer.data.depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPRECIPITATION_OCCLUSION_MAP];
		precipitation.texture = &occlusion;
		precipitation.depthSRV = &occlusion.srvObject;
		precipitation.views[0] = &dsv;
	}
	void OwnResources()
	{
		feature.texOcclusion = new Texture2D;
		feature.texZenithOcclusion = new Texture2D;
		feature.texProbeArray = new Texture3D;
		feature.texAccumFramesArray = new Texture3D;
		feature.texShadowBitmask = new Texture3D;
		feature.texShadowVisibility = new Texture3D;
		feature.resourceDevice = &device;
		globals::d3d::device = &device;
	}
	void ReleaseResources()
	{
		delete feature.texOcclusion;
		delete feature.texZenithOcclusion;
		delete feature.texProbeArray;
		delete feature.texAccumFramesArray;
		delete feature.texShadowBitmask;
		delete feature.texShadowVisibility;
	}
	void Ready()
	{
		feature.ResetSkylighting();
		Capture();
		feature.settings.EnableIncrementalProbeUpdates = false;
		feature.settings.OcclusionUpdateInterval = 3;
		feature.settings.ProbeUpdateInterval = 6;
	}
	void Capture(uint advance = 1)
	{
		++state.frameCount;
		feature.frameCount += advance;
		feature.zenithFrame = false;
		feature.occlusionCaptureCorner = feature.nextOcclusionCorner;
		feature.lastOcclusionRenderFrame = state.frameCount;
		feature.lastOcclusionScheduleFrame = state.frameCount;
		feature.needsOcclusionRefresh = false;
	}
	bool CaptureIfDue()
	{
		if (!feature.PrepareOcclusionCapture(Util::eye))
			return false;
		feature.lastOcclusionRenderFrame = state.frameCount;
		feature.needsOcclusionRefresh = false;
		return true;
	}
	void Publish(bool inWorld = true) { published = feature.GetCommonBufferData(inWorld); }
};
void CheckScheduleReasons()
{
	Fixture f;
	f.Ready();
	f.feature.forcedFullUpdateFrames = 0;
	f.feature.prevCellID = f.feature.GetProbeCell({ Util::eye.x, Util::eye.y, Util::eye.z });
	f.feature.lastProbeUpdateFrame = f.state.frameCount;
	f.feature.occlusionScheduleCount = 0;
	const auto initialFrame = f.state.frameCount;
	CSX::ProfilerRecording::SkylightingSchedule detail;
	Require(!f.feature.PrepareOcclusionCapture<true>(Util::eye, &detail) && std::string(detail.decision) == "already_visited" && !detail.conditionsAvailable,
		"duplicate scheduling must not invent conditions");
	++f.state.frameCount;
	detail = {};
	Require(!f.feature.PrepareOcclusionCapture<true>(Util::eye, &detail) && std::string(detail.decision) == "occlusion_cadence_not_due" && !detail.occlusionCadenceDue,
		"occlusion cadence skip not identified");
	f.state.frameCount = initialFrame + 3;
	detail = {};
	Require(!f.feature.PrepareOcclusionCapture<true>(Util::eye, &detail) && std::string(detail.decision) == "probe_cadence_not_due" && detail.occlusionCadenceDue && !detail.probeCadenceDue,
		"probe cadence skip not identified");
	f.state.frameCount = initialFrame + 6;
	detail = {};
	Require(f.feature.PrepareOcclusionCapture<true>(Util::eye, &detail) && std::string(detail.decision) == "selected" && detail.probeCadenceDue && !detail.cellMoved && !detail.refreshRequested,
		"normal cadence capture not identified");
	++f.state.frameCount;
	Util::eye.x += f.feature.GetProbeCellSize().x * 2;
	f.feature.needsOcclusionRefresh = true;
	f.feature.forcedFullUpdateFrames = 2;
	detail = {};
	Require(f.feature.PrepareOcclusionCapture<true>(Util::eye, &detail) && detail.cellMoved && detail.refreshRequested && detail.recoveryFrames == 2 && !detail.occlusionCadenceDue,
		"overlapping movement, refresh and recovery reasons lost");
	++f.state.frameCount;
	f.feature.needsOcclusionRefresh = false;
	f.feature.occlusionScheduleCount = Skylighting::kZenithCaptureInterval - 1;
	detail = {};
	Require(f.feature.PrepareOcclusionCapture<true>(Util::eye, &detail) && detail.zenith, "zenith selection was not recorded");
}

void CheckPrecipitationCameraScheduling()
{
	for (const bool detailed : { false, true }) {
		Fixture f;
		f.Ready();
		f.feature.settings.EnableIncrementalProbeUpdates = true;
		f.feature.settings.OcclusionUpdateInterval = 5;
		f.feature.settings.ProbeUpdateInterval = 9;
		f.feature.forcedFullUpdateFrames = 0;
		f.feature.prevCellID = {};
		unsigned captures = 0;
		for (unsigned i = 0; i < 300; ++i) {
			++f.state.frameCount;
			const auto worldEye = Util::eye;
			Util::eye = { 8192, 4096, 2048 };
			CSX::ProfilerRecording::SkylightingSchedule detail;
			const bool selected = detailed ? f.feature.PrepareOcclusionCapture<true>(worldEye, &detail) : f.feature.PrepareOcclusionCapture<false>(worldEye, &detail);
			Require(!detail.cellMoved, "rain camera invented player movement");
			captures += selected;
			Util::eye = worldEye;
		}
		Require(captures == 60, "temporary rain camera bypassed capture cadence");
		++f.state.frameCount;
		const float3 movedEye{ f.feature.GetProbeCellSize().x * 2, 0, 0 };
		CSX::ProfilerRecording::SkylightingSchedule detail;
		Require(f.feature.PrepareOcclusionCapture<true>(movedEye, &detail) && detail.cellMoved && !detail.occlusionCadenceDue, "real movement failed to bypass cadence");
		++f.state.frameCount;
		for (const auto& unavailable : { std::optional<float3>{}, std::optional<float3>{ float3{ std::numeric_limits<float>::quiet_NaN(), 0, 0 } },
				 std::optional<float3>{ float3{ 0, 0, std::numeric_limits<float>::infinity() } } }) {
			detail = {};
			Require(!f.feature.PrepareOcclusionCapture<true>(unavailable, &detail) && !detail.conditionsAvailable && std::string(detail.decision) == "world_camera_unavailable", "invalid camera invented movement or consumed a capture");
			Require(!f.feature.GetOcclusionCullBelowZ(unavailable), "invalid camera enabled below-grid culling");
		}
	}
}

void CheckScheduleDetailParity()
{
	const auto sequence = [](bool detailed) {
		Fixture f;
		f.Ready();
		f.feature.forcedFullUpdateFrames = 0;
		f.feature.prevCellID = f.feature.GetProbeCell({ Util::eye.x, Util::eye.y, Util::eye.z });
		std::vector<std::array<uint, 5>> decisions;
		for (uint frame = 0; frame < 90; ++frame) {
			++f.state.frameCount;
			if (frame == 30)
				Util::eye.x += f.feature.GetProbeCellSize().x * 2;
			if (frame == 50)
				f.feature.needsOcclusionRefresh = true;
			CSX::ProfilerRecording::SkylightingSchedule detail;
			detail.decision = "untouched";
			const bool selected = detailed ? f.feature.PrepareOcclusionCapture<true>(Util::eye, &detail) : f.feature.PrepareOcclusionCapture<false>(Util::eye, &detail);
			if (!detailed)
				Require(std::string(detail.decision) == "untouched" && !detail.conditionsAvailable, "ordinary scheduling wrote diagnostic metadata");
			decisions.push_back({ selected, f.feature.frameCount, f.feature.occlusionScheduleCount, f.feature.occlusionCaptureCorner, f.feature.zenithFrame });
			if (selected) {
				f.feature.lastOcclusionRenderFrame = f.state.frameCount;
				f.feature.lastProbeUpdateFrame = f.state.frameCount;
				f.feature.needsOcclusionRefresh = false;
				f.feature.prevCellID = f.feature.GetProbeCell({ Util::eye.x, Util::eye.y, Util::eye.z });
			}
		}
		return decisions;
	};
	Require(sequence(false) == sequence(true), "detailed recording changed capture scheduling");
}

void CheckOcclusionCutoff()
{
	Fixture f;
	f.Ready();
	f.Publish();
	const auto cutoff = f.feature.GetOcclusionCullBelowZ(Util::eye);
	Require(cutoff.has_value(), "a current world grid must allow conservative culling");
	++f.state.frameCount;
	Require(f.feature.GetOcclusionCullBelowZ(Util::eye) == cutoff, "the previous frame's matching grid remains valid");
	++f.state.frameCount;
	Require(!f.feature.GetOcclusionCullBelowZ(Util::eye), "a stale world grid must not cull occluders");
	f.Publish();
	Util::eye.z += f.feature.GetProbeCellSize().z;
	Require(!f.feature.GetOcclusionCullBelowZ(Util::eye), "a changed capture height must not use the old grid");
	Util::eye = {};
	Util::eye.x = std::numeric_limits<float>::quiet_NaN();
	Require(!f.feature.GetOcclusionCullBelowZ(Util::eye), "nonfinite camera data must retain occluders");
	Util::eye = {};
	f.state.isMapMenuOpen = true;
	Require(!f.feature.GetOcclusionCullBelowZ(Util::eye), "map views must not use the world cutoff");
	f.state.isMapMenuOpen = false;
	globals::game::shadowState = nullptr;
	Require(!f.feature.GetOcclusionCullBelowZ(Util::eye), "missing camera state must retain occluders");
	globals::game::shadowState = &f.renderer;
	f.feature.QueueResetSkylighting();
	Require(!f.feature.GetOcclusionCullBelowZ(Util::eye), "a pending reset must invalidate the cutoff");
	f.feature.occlusionCullBelowZ = cutoff;
	f.feature.ResetSkylighting();
	Require(!f.feature.worldProbeGrid && !f.feature.occlusionCullBelowZ, "reset must clear published and active cutoff state");
}

unsigned CheckMovementInitialization()
{
	unsigned scenarios = 0;
	for (uint depth : { 64u, 96u, 128u }) {
		for (uint axis = 0; axis < 3; ++axis) {
			for (float direction : { -1.0f, 1.0f }) {
				for (bool roofFirst : { false, true }) {
					Fixture f;
					f.Ready();
					f.feature.probeArrayDims[0] = f.feature.probeArrayDims[1] = depth * 2;
					f.feature.probeArrayDims[2] = depth;
					f.feature.forcedFullUpdateFrames = 0;
					f.feature.settings.EnableIncrementalProbeUpdates = true;
					f.feature.settings.StableSliceCount = 11;
					f.feature.settings.OcclusionUpdateInterval = 6;
					f.feature.occlusionScheduleCount = roofFirst ? Skylighting::kZenithCaptureInterval - 1 : 0;
					const float distance = direction * f.feature.settings.ProbeFieldSize / (depth * 2);
					if (axis == 0)
						Util::eye.x = distance;
					else if (axis == 1)
						Util::eye.y = distance;
					else
						Util::eye.z = distance;
					const auto clears = f.context.clearCount;
					for (uint capture = 0; capture < (roofFirst ? 2u : 1u); ++capture) {
						++f.state.frameCount;
						Require(f.CaptureIfDue(), "movement initialization must have a fresh capture");
						f.Publish();
						Require(f.published.ProbeUpdateSliceCount == depth && f.feature.forceProbeUpdateThisFrame, "new border probes require complete initialization");
						f.feature.Prepass();
						f.feature.Prepass();
						Require(f.context.dispatchCount == capture + 1, "movement must consume each capture only once");
						if (roofFirst && capture == 0) {
							Require(f.feature.prevCellID.x == 0 && f.feature.prevCellID.y == 0 && f.feature.prevCellID.z == 0, "roof capture must not commit movement before sky initialization");
						}
					}
					f.Publish();
					Require(!f.feature.forceProbeUpdateThisFrame && !f.feature.forcedFullUpdateFrames && f.published.ProbeUpdateSliceCount == 11, "one sky capture must return movement to sliced updates");
					Require(f.context.clearCount == clears, "overlapping movement must preserve existing history");
					++f.state.frameCount;
					Require(!f.CaptureIfDue(), "movement must immediately return to capture throttling");
					f.Publish();
					const auto computeCalls = f.context.computeStateCalls;
					f.context.unboundSlots.clear();
					f.feature.Prepass();
					Require(f.context.computeStateCalls == computeCalls && f.context.unboundSlots.empty(), "idle frames must leave compute state and read-only probe bindings alone");
					f.feature.shadowAvailable = true;
					f.Publish();
					f.feature.Prepass();
					Require(f.context.clearCount == clears + 2 && f.context.computeStateCalls == computeCalls, "shadow recovery must clear idle histories without touching compute state");
					Require(f.context.pixelResources[50] == &f.probes.srvObject && f.context.pixelResources[53] == &f.visibility.srvObject, "idle shadow recovery must restore consumer bindings");
					++scenarios;
				}
			}
		}
	}
	for (uint axis = 0; axis < 3; ++axis) {
		for (uint remainingWarmup : { 0u, 4u }) {
			for (bool freshCapture : { false, true }) {
				Fixture f;
				f.Ready();
				f.Publish();
				f.feature.Prepass();
				f.feature.forcedFullUpdateFrames = remainingWarmup;
				const float field = f.feature.settings.ProbeFieldSize;
				if (axis == 0)
					Util::eye.x = field;
				else if (axis == 1)
					Util::eye.y = -field;
				else
					Util::eye.z = field * 0.5f;
				++f.state.frameCount;
				if (freshCapture)
					Require(f.CaptureIfDue(), "disjoint movement must allow a capture before publication");
				f.Publish();
				Require(!f.published.Enabled && f.feature.HasPendingReset(), "a disjoint relocation must disable old history even during warmup or without a capture");
				const auto clears = f.context.clearCount;
				const auto dispatches = f.context.dispatchCount;
				f.feature.Prepass();
				Require(f.context.dispatchCount == dispatches, "a pending relocation reset must not dispatch against old history");
				f.feature.EarlyPrepass();
				Require(f.context.clearCount == clears + 4 && f.feature.forcedFullUpdateFrames == Skylighting::kProbeHistoryWarmupUpdates, "a disjoint relocation must clear old history and retain complete reset warmup");
				f.Publish();
				Require(!f.published.Enabled, "cleared relocation history must wait for a new sky capture");
				for (uint capture = 0; f.feature.forcedFullUpdateFrames; ++capture) {
					Require(capture < 80, "disjoint relocation recovery must complete");
					++f.state.frameCount;
					Require(f.CaptureIfDue(), "disjoint relocation recovery must bypass capture throttling");
					f.Publish();
					Require(f.published.Enabled && !f.feature.HasPendingReset(), "cleared history must accept the new grid without repeatedly invalidating it");
					f.feature.Prepass();
				}
				++scenarios;
			}
		}
	}
	return scenarios;
}

unsigned CheckMovementOverlapBoundary()
{
	unsigned scenarios = 0;
	for (uint depth : { 64u, 96u, 128u }) {
		for (uint axis = 0; axis < 3; ++axis) {
			for (float direction : { -1.0f, 1.0f }) {
				for (int boundaryOffset : { -1, 0, 1 }) {
					Fixture f;
					f.Ready();
					f.feature.probeArrayDims[0] = f.feature.probeArrayDims[1] = depth * 2;
					f.feature.probeArrayDims[2] = depth;
					f.Publish();
					f.feature.Prepass();
					f.feature.forcedFullUpdateFrames = 0;
					const float cells = static_cast<float>(static_cast<int>(f.feature.probeArrayDims[axis]) + boundaryOffset);
					const float distance = direction * cells * f.feature.settings.ProbeFieldSize / (depth * 2);
					if (axis == 0)
						Util::eye.x = distance;
					else if (axis == 1)
						Util::eye.y = distance;
					else
						Util::eye.z = distance;
					f.Capture();
					const auto clears = f.context.clearCount;
					const auto dispatches = f.context.dispatchCount;
					f.Publish();
					f.feature.Prepass();
					if (boundaryOffset < 0) {
						Require(f.published.Enabled && !f.feature.HasPendingReset(), "a one-cell overlap must retain existing history");
						Require(f.context.dispatchCount == dispatches + 1 && f.context.dispatchedSlices == depth, "the largest overlapping move must initialize every new border in one dispatch");
						f.Publish();
						Require(!f.feature.forceProbeUpdateThisFrame && !f.feature.forcedFullUpdateFrames, "overlap boundary movement must return to the configured cadence");
					} else {
						Require(!f.published.Enabled && f.feature.HasPendingReset(), "touching and separated grids must invalidate previous history");
						Require(f.context.dispatchCount == dispatches, "disjoint history must remain unused until reset");
					}
					Require(f.context.clearCount == clears, "movement publication must leave history clears to the reset owner");
					++scenarios;
				}
			}
		}
	}
	return scenarios;
}

unsigned CheckCadenceMatrix()
{
	unsigned scenarios = 0;
	for (uint depth : { 64u, 96u, 128u }) {
		for (bool incremental : { false, true }) {
			for (uint captureInterval = 1; captureInterval <= 32; ++captureInterval) {
				for (uint probeInterval = captureInterval; probeInterval <= 32; ++probeInterval) {
					Fixture f;
					f.Ready();
					f.feature.probeArrayDims[0] = f.feature.probeArrayDims[1] = depth * 2;
					f.feature.probeArrayDims[2] = depth;
					f.feature.settings.EnableIncrementalProbeUpdates = incremental;
					f.feature.settings.StableSliceCount = 13;
					f.feature.settings.OcclusionUpdateInterval = captureInterval;
					f.feature.settings.ProbeUpdateInterval = probeInterval;
					for (uint travel = 0; travel < 2; ++travel) {
						f.feature.ResetSkylighting();
						for (uint capture = 0; f.feature.forcedFullUpdateFrames; ++capture) {
							Require(capture < Skylighting::kProbeHistoryWarmupUpdates * 2, "roof captures must not stall sky recovery");
							++f.state.frameCount;
							Require(f.CaptureIfDue(), "every reset-recovery frame must bypass capture throttling");
							Require(!f.CaptureIfDue(), "a rendered frame must not capture twice");
							f.Publish();
							Require(f.published.ProbeUpdateSliceCount == depth, "reset recovery must retain full-grid dispatches");
							const auto dispatches = f.context.dispatchCount;
							f.feature.Prepass();
							f.feature.Prepass();
							Require(f.context.dispatchCount == dispatches + 1, "recovery must consume each new capture exactly once");
						}
						Require(!f.feature.forcedFullUpdateFrames, "stationary recovery must complete without camera motion");
						std::vector<uint> coverage(depth);
						uint captures = 0;
						uint roofCaptures = 0;
						const uint firstScheduleCount = f.feature.occlusionScheduleCount;
						const uint frames = 8 * ((depth + 12) / 13) * probeInterval;
						for (uint elapsed = 1; elapsed <= frames; ++elapsed) {
							++f.state.frameCount;
							const bool captured = f.CaptureIfDue();
							captures += captured;
							roofCaptures += captured && f.feature.zenithFrame;
							Require(!f.CaptureIfDue(), "skipped and rendered opportunities must be counted only once per frame");
							f.Publish();
							const auto dispatches = f.context.dispatchCount;
							const uint corner = f.feature.occlusionCaptureCorner;
							f.feature.Prepass();
							Require(f.context.dispatchCount <= dispatches + captured && (!captured || f.feature.zenithFrame || f.context.dispatchCount == dispatches + 1), "sky captures must be consumed; roof depth also serves receivers without dispatch");
							if (f.context.dispatchCount == dispatches || f.feature.zenithFrame)
								continue;
							const uint end = f.published.ProbeUpdateSliceStart + f.published.ProbeUpdateSliceCount;
							for (uint z = f.published.ProbeUpdateSliceStart; z < end; ++z)
								coverage[z] |= GetOcclusionCornerBit(corner);
						}
						Require(captures <= frames / captureInterval && (!incremental || captures == frames / captureInterval), "only unused full-grid sky captures may be skipped");
						Require(roofCaptures == (firstScheduleCount + frames / captureInterval) / Skylighting::kZenithCaptureInterval, "unused sky captures must not delay roof captures");
						Require(std::all_of(coverage.begin(), coverage.end(), [](uint mask) { return mask == 15; }), "capture and probe intervals must not starve any quadrant");
						const auto clears = f.context.clearCount;
						const uint covered = f.feature.probeUpdateCornerMask;
						for (bool reduced : { false, true }) {
							f.feature.settings.EnableReducedUpdateFrequency = reduced;
							f.Publish();
							Require(f.context.clearCount == clears && f.feature.probeUpdateCornerMask == covered, "cadence edits must preserve history and partial quadrant coverage");
						}
					}
					++scenarios;
				}
			}
		}
	}
	return scenarios;
}

unsigned CheckDelayedCadenceRecovery()
{
	for (uint firstFrame : { 0u, UINT32_MAX - 40u }) {
		Fixture f;
		f.Ready();
		f.state.frameCount = firstFrame;
		f.feature.frameCount = UINT32_MAX - 1u;
		f.feature.settings.EnableIncrementalProbeUpdates = true;
		f.feature.settings.StableSliceCount = 13;
		f.feature.settings.OcclusionUpdateInterval = 32;
		f.feature.settings.ProbeUpdateInterval = 32;
		f.feature.ResetSkylighting();
		for (uint sample = 0; sample < 2; ++sample) {
			++f.state.frameCount;
			Require(f.CaptureIfDue(), "recovery must start without camera motion");
			f.Publish();
			f.feature.Prepass();
		}
		const uint remaining = f.feature.forcedFullUpdateFrames;
		const uint covered = f.feature.probeUpdateCornerMask;
		const uint pendingCorner = f.feature.nextOcclusionCorner;
		const auto dispatches = f.context.dispatchCount;
		f.feature.probeUpdateCompute.value = nullptr;
		for (uint missed = 0; missed < 7; ++missed) {
			++f.state.frameCount;
			Require(f.CaptureIfDue(), "unfinished recovery must keep captures available during shader outages");
			f.Publish();
			f.feature.Prepass();
			Require(f.feature.forcedFullUpdateFrames == remaining && f.feature.probeUpdateCornerMask == covered, "missed dispatches must preserve recovery and consumed quadrants");
			Require(f.context.dispatchCount == dispatches && f.feature.occlusionCaptureCorner == pendingCorner, "unconsumed captures must retry the pending quadrant");
		}
		f.feature.probeUpdateCompute.value = &f.compute;
		for (uint capture = 0; f.feature.forcedFullUpdateFrames; ++capture) {
			Require(capture < Skylighting::kProbeHistoryWarmupUpdates * 2, "interrupted sky recovery must remain bounded");
			++f.state.frameCount;
			Require(f.CaptureIfDue(), "interrupted recovery must resume across frame-counter wrap");
			f.Publish();
			f.feature.Prepass();
		}
		Require(!f.feature.forcedFullUpdateFrames, "interrupted recovery must finish after all quadrants are consumed");
		++f.state.frameCount;
		Require(!f.CaptureIfDue(), "capture throttling must resume immediately after recovery");
		f.Publish();
		const auto recoveredDispatches = f.context.dispatchCount;
		f.feature.Prepass();
		Require(f.context.dispatchCount == recoveredDispatches, "old capture must not advance stationary probes");
		f.feature.settings.EnableIncrementalProbeUpdates = false;
		Util::eye.x += f.feature.settings.ProbeFieldSize / f.feature.probeArrayDims[0];
		uint movementCaptures = 0;
		for (bool skyConsumed = false; !skyConsumed;) {
			Require(++movementCaptures <= 2, "movement needs one sky capture and at most one intervening roof capture");
			++f.state.frameCount;
			Require(f.CaptureIfDue(), "movement and its recovery sweep must bypass capture throttling");
			f.Publish();
			Require(f.published.ProbeUpdateSliceCount == 96, "movement recovery must cover the complete grid");
			f.feature.Prepass();
			skyConsumed = !f.feature.zenithFrame;
		}
		Require(!f.feature.forcedFullUpdateFrames && f.context.dispatchCount == recoveredDispatches + movementCaptures, "movement must return to throttled updates after its first sky capture");
		++f.state.frameCount;
		Require(!f.CaptureIfDue(), "movement recovery must return to configured capture delays");
		f.state.frameCount = UINT32_MAX - 15u;
		f.feature.lastOcclusionRenderFrame = f.state.frameCount;
		f.feature.lastOcclusionScheduleFrame = f.state.frameCount;
		f.feature.lastProbeUpdateFrame = f.state.frameCount;
		const auto beforeWrap = f.context.dispatchCount;
		for (uint elapsed = 1; elapsed <= 32; ++elapsed) {
			++f.state.frameCount;
			Require(f.CaptureIfDue() == (elapsed == 32), "capture interval must remain exact across render-frame wrap");
			f.Publish();
			f.feature.Prepass();
			Require(f.context.dispatchCount == beforeWrap + (elapsed == 32 ? 1u : 0u), "probe interval must remain exact across render-frame wrap");
		}
	}
	return 2;
}

void CheckRoofCoverageLifecycle()
{
	Fixture f;
	f.Ready();
	f.Publish();
	Require(!f.published.ZenithValid, "coverage must remain unknown until a complete capture is published");
	f.feature.zenithEyePending = true;
	f.feature.zenithCaptureFrame = f.state.frameCount;
	f.Publish(false);
	Require(f.feature.zenithEyePending && !f.feature.zenithValid, "non-world publication must not claim the capture camera");
	Util::eye = { 10, 20, 30 };
	f.Publish();
	Require(f.published.ZenithValid && !f.feature.zenithEyePending && f.published.ZenithOffset.x == 0, "world publication must associate the capture with its camera");
	Util::eye = { 12, 24, 36 };
	f.Publish();
	Require(f.published.ZenithOffset.x == 2 && f.published.ZenithOffset.y == 4 && f.published.ZenithOffset.z == 6, "camera motion must retain the roof capture's reference frame");
	f.feature.zenithEyePending = true;
	++f.state.frameCount;
	f.Publish();
	Require(!f.published.ZenithValid && !f.feature.zenithEyePending, "missed capture-frame publication must not associate depth with a later camera");
	f.context.pixelResources[51] = f.confidence.srv.get();
	f.context.duringClear = [&] { Require(!f.context.pixelResources[51], "packed coverage must be unbound before UAV writes"); };
	f.feature.ResetSkylighting();
	Require(!f.feature.zenithValid && !f.feature.zenithEyePending && f.context.pixelResources[51] == f.confidence.srv.get(), "reset must invalidate coverage and restore its consumer binding");
	Util::eye = {};
	f.feature.frameCount = 0;
	for (uint capture = 1; capture <= 14; ++capture) {
		++f.state.frameCount;
		Require(f.CaptureIfDue(), "warmup must allow sky and roof captures");
		f.Publish();
		const auto remaining = f.feature.forcedFullUpdateFrames;
		const auto cornerMask = f.feature.probeUpdateCornerMask;
		const auto nextCorner = f.feature.nextOcclusionCorner;
		const auto cursor = f.feature.probeUpdateSliceCursor;
		const auto dispatches = f.context.dispatchCount;
		const bool roof = capture % 7 == 0;
		Require(f.feature.zenithFrame == roof && f.published.AccumulateOcclusion == !roof, "only every seventh capture must suspend sky accumulation");
		f.feature.Prepass();
		f.feature.Prepass();
		Require(f.context.dispatchCount == dispatches + 1, "roof and sky captures must each dispatch at most once");
		if (roof)
			Require(f.feature.forcedFullUpdateFrames == remaining && f.feature.probeUpdateCornerMask == cornerMask && f.feature.nextOcclusionCorner == nextCorner && f.feature.probeUpdateSliceCursor == cursor, "roof updates must not consume sky quadrants or slice progress");
	}
	Require(f.context.pixelResources[51] == f.confidence.srv.get() && f.context.pixelResources[52] == f.zenith.srv.get(), "pixel consumers must receive both coverage inputs");
	f.feature.QueueResetSkylighting();
	f.feature.Prepass();
	Require(!f.context.pixelResources[51] && !f.context.pixelResources[52], "inactive sampling must unbind both coverage inputs");
}

void CheckReceiverPreparation()
{
	for (bool vr : { false, true }) {
		for (unsigned mutation = 0; mutation < 15; ++mutation) {
			Fixture f;
			f.Ready();
			globals::game::isVR = vr;
			Util::eye = { -7, -3, 2 };
			f.feature.settings.EnableIncrementalProbeUpdates = true;
			f.feature.forcedFullUpdateFrames = 0;
			f.Publish();
			RE::NiCamera occlusionCamera, worldCamera;
			RE::SceneGraph scene;
			scene.data.camera.value = &worldCamera;
			RE::Main::scene = &scene;
			worldCamera.world.translate = { 57, 230, -121 };
			SkylightingReceiverCulling::Matrix projection{ 0.0001f, 0, 0, 0, 0, 0, 0.0001f, 0, 0, 0.00001f, 0, 0.5f, 0, 0, 0, 1 };
			auto& nativeProjection = vr ? occlusionCamera.vr : occlusionCamera.flat;
			std::memcpy(nativeProjection.worldToCam, projection.data(), sizeof(projection));
			std::optional<float3> eye = Util::eye;
			switch (mutation) {
			case 1:
				f.feature.settings.EnableReceiverCulling = false;
				break;
			case 2:
				f.feature.receiverCullingUnsupported = true;
				break;
			case 3:
				f.feature.zenithFrame = true;
				break;
			case 4:
				f.feature.forcedFullUpdateFrames = 1;
				break;
			case 6:
				f.feature.texOcclusion = nullptr;
				break;
			case 7:
				f.feature.settings.EnableIncrementalProbeUpdates = false;
				break;
			case 8:
				eye.reset();
				break;
			case 9:
				++f.feature.activeSliceCount;
				break;
			case 10:
				f.feature.probeUpdateSliceCursor = f.feature.probeArrayDims[2];
				break;
			case 11:
				eye->x += 1000;
				break;
			case 12:
				RE::Main::scene = nullptr;
				break;
			case 13:
				scene.data.camera.value = nullptr;
				break;
			case 14:
				worldCamera.world.translate.x = std::numeric_limits<float>::quiet_NaN();
				break;
			}
			f.feature.receiverCapture.emplace();
			f.feature.PrepareReceiverCulling(eye, mutation == 5 ? nullptr : &occlusionCamera);
			Require(RE::Main::reads == 0, "receiver preparation read the camera before collection");
			f.feature.CompleteReceiverCulling();
			Require(!f.feature.receiverCamera, "completed receiver footprint retained a borrowed camera");
			const bool expected = mutation == 0 || (!vr && mutation >= 12);
			Require(f.feature.receiverCapture.has_value() == expected, "receiver preparation eligibility mismatch");
			if (mutation > 0 && mutation < 12)
				Require(RE::Main::reads == 0, "ineligible capture inspected the world camera");
			if (!vr)
				Require(RE::Main::reads == 0, "flat capture added a VR camera lookup");
			if (expected) {
				const auto& capture = *f.feature.receiverCapture;
				const SkylightingReceiverCulling::Vector worldEye{ Util::eye.x, Util::eye.y, Util::eye.z };
				const SkylightingReceiverCulling::Vector origin = vr ? SkylightingReceiverCulling::Vector{ 57, 230, -121 } : worldEye;
				for (unsigned axis = 0; axis < 3; ++axis)
					Require(capture.footprint.receiverOffset[axis] == origin[axis] - worldEye[axis], "receiver origin did not use the engine world camera relative to the probe eye");
				for (unsigned row = 0; row < 3; ++row)
					for (unsigned axis = 0; axis < 3; ++axis)
						projection[row * 4 + 3] += projection[row * 4 + axis] * origin[axis];
				std::memcpy(&f.feature.OcclusionTransform, projection.data(), sizeof(projection));
				f.Publish();
				Require(f.published.Enabled && !f.feature.receiverCullingUnsupported, "prepared capture failed projection validation");
				f.feature.Prepass();
				Require(f.context.dispatchCount == 1, "prepared capture did not update probes");
			}
		}
	}
}

void CheckReceiverCollectionProjection()
{
	using namespace SkylightingReceiverCulling;
	const auto& pair = collectedCameraProjection;
	for (bool vr : { false, true }) {
		Fixture f;
		f.Ready();
		globals::game::isVR = vr;
		Util::eye = { pair.cameraOrigin[0], pair.cameraOrigin[1], pair.cameraOrigin[2] };
		if (vr)
			Util::eye.x -= 2;
		f.feature.settings.EnableIncrementalProbeUpdates = true;
		f.feature.forcedFullUpdateFrames = 0;
		f.feature.prevCellID = f.feature.GetProbeCell(Util::eye);
		f.Publish();
		RE::NiCamera camera, worldCamera;
		RE::SceneGraph scene;
		scene.data.camera.value = &worldCamera;
		RE::Main::scene = &scene;
		worldCamera.world.translate = { pair.cameraOrigin[0], pair.cameraOrigin[1], pair.cameraOrigin[2] };
		camera.data.viewFrustum = { pair.frustum[0], pair.frustum[1], pair.frustum[2], pair.frustum[3], true };
		auto& native = vr ? camera.vr : camera.flat;
		std::memcpy(native.worldToCam, scheduledCameraProjection.data(), sizeof(native.worldToCam));
		f.feature.PrepareReceiverCulling(Util::eye, &camera);
		Require(f.feature.receiverCamera == &camera && f.feature.receiverCapture && !f.feature.receiverCapture->footprint.count,
			"capture consumed its preliminary projection before scene collection");
		const auto grid = f.feature.receiverCapture->grid;
		const Vector offset{ vr ? 2.0f : 0.0f, 0, 0 };
		const Vector eye{ Util::eye.x, Util::eye.y, Util::eye.z };
		const auto preliminary = Footprint::FromCamera(grid, scheduledCameraProjection, pair.frustum, true, 1024, offset);
		Require(!preliminary.MatchesProjection(pair.shader, eye, grid.offset, 1024), "regression fixture did not exercise a changed projection");
		f.feature.inOcclusion = true;
		f.Publish();
		Require(!f.published.Enabled && !f.feature.receiverCullingUnsupported, "unfinished mask was published or disabled receiver culling");
		std::memcpy(native.worldToCam, pair.native.data(), sizeof(native.worldToCam));
		f.feature.CompleteReceiverCulling();
		Require(!f.feature.receiverCamera && f.feature.receiverCapture && f.feature.receiverCapture->footprint.count,
			"collected projection did not produce receiver coverage");
		const auto completedProjection = f.feature.receiverCapture->footprint.projection;
		Require(f.feature.receiverCapture->footprint.MatchesProjection(pair.shader, eye, grid.offset, 1024),
			"collected projection disagrees with the rendered projection");
		f.Publish();
		Require(!f.published.Enabled && !f.feature.receiverCullingUnsupported,
			"completed footprint published an unfinished mask");
		std::memcpy(native.worldToCam, scheduledCameraProjection.data(), sizeof(native.worldToCam));
		const auto reads = RE::Main::reads;
		f.feature.CompleteReceiverCulling();
		Require(RE::Main::reads == reads && f.feature.receiverCapture->footprint.projection == completedProjection,
			"subsequent geometry rebuilt a completed footprint");
		f.feature.EndReceiverCollection();
		Require(f.feature.receiverCapture.has_value(), "collection cleanup discarded completed coverage");
		f.feature.inOcclusion = false;
		std::memcpy(&f.feature.OcclusionTransform, pair.shader.data(), sizeof(pair.shader));
		f.Publish();
		f.feature.Prepass();
		Require(f.published.Enabled && !f.feature.receiverCullingUnsupported && f.context.dispatchCount == 1,
			"settled capture did not reach probe update");
		f.feature.PrepareReceiverCulling(Util::eye, &camera);
		Require(f.feature.receiverCamera, "empty collection fixture was not armed");
		f.feature.EndReceiverCollection();
		Require(!f.feature.receiverCamera && !f.feature.receiverCapture, "empty collection retained pending coverage");
		f.feature.PrepareReceiverCulling(Util::eye, &camera);
		f.feature.ResetSkylighting();
		Require(!f.feature.receiverCamera && !f.feature.receiverCapture, "reset retained a borrowed capture camera");
	}
}

void CheckReceiverCaptureContract()
{
	{
		Fixture f;
		f.Ready();
		Require(!f.feature.GetReceiverGrid({ 1e30f, 0, 0 }, 0, 1).count, "overflowing cell enabled receiver culling");
		f.feature.probeArrayDims[0] = 0;
		Require(!f.feature.GetReceiverGrid({}, 0, 1).count, "empty grid enabled receiver culling");
	}
	for (unsigned scenario = 0; scenario < 32; ++scenario) {
		const unsigned mutation = scenario % 8;
		Fixture f;
		f.Ready();
		if (scenario >= 16)
			Util::eye = { -7, -3, 2 };
		const SkylightingReceiverCulling::Vector worldEye{ Util::eye.x, Util::eye.y, Util::eye.z };
		f.feature.settings.EnableIncrementalProbeUpdates = true;
		f.feature.forcedFullUpdateFrames = 0;
		f.Publish();
		const auto grid = f.feature.GetReceiverGrid({}, f.feature.probeUpdateSliceStart, f.feature.probeUpdateSliceCount);
		SkylightingReceiverCulling::Matrix projection{ 0.0001f, 0, 0, 0, 0, 0, 0.0001f, 0, 0, 0.00001f, 0, 0.5f, 0, 0, 0, 1 };
		const SkylightingReceiverCulling::Vector receiverOffset = (scenario / 8) % 2 ? SkylightingReceiverCulling::Vector{ 57, 230, -121 } : SkylightingReceiverCulling::Vector{};
		f.feature.receiverCapture = SkylightingReceiverCulling::Capture{ grid,
			SkylightingReceiverCulling::Footprint::Build(grid, projection, 1024, receiverOffset), f.feature.frameCount, 1024, worldEye };
		for (unsigned row = 0; row < 3; ++row)
			for (unsigned axis = 0; axis < 3; ++axis)
				projection[row * 4 + 3] += projection[row * 4 + axis] * (receiverOffset[axis] + worldEye[axis]);
		Require(f.feature.receiverCapture->footprint.count != 0, "receiver fixture did not enable filtering");
		if (mutation == 1)
			++f.feature.settings.StableSliceCount;
		if (mutation == 2)
			Util::eye.x += 1000;
		if (mutation == 3)
			projection[0] *= 1.25f;
		if (mutation == 4)
			projection[3] += 1;
		if (mutation == 5)
			f.feature.ResetSkylighting();
		if (mutation >= 6) {
			Util::eye.x += 20;
			Require(f.feature.GetReceiverGrid(f.feature.GetProbeCell(Util::eye), grid.start, grid.count) == grid, "eye-motion fixture changed probe cells");
			if (mutation == 7)
				projection[3] += 1;
		}
		std::memcpy(&f.feature.OcclusionTransform, projection.data(), sizeof(projection));
		f.Publish();
		if (mutation == 0) {
			Require(f.published.Enabled && !f.feature.needsOcclusionRefresh, "matching capture was rejected");
			f.feature.Prepass();
			Require(f.context.dispatchCount == 1, "matching capture did not dispatch");
			f.feature.probeUpdateSliceCursor += f.feature.settings.StableSliceCount;
			f.Publish();
			Require(f.published.Enabled, "consumed capture blocked subsequent publication");
		} else if (mutation == 6) {
			Require(f.published.Enabled && !f.feature.needsOcclusionRefresh && !f.feature.receiverCullingUnsupported,
				"eye movement disabled previous lighting or forced extra captures");
			const auto cursor = f.feature.probeUpdateSliceCursor;
			f.feature.Prepass();
			f.Publish();
			f.feature.Prepass();
			Require(f.context.dispatchCount == 0 && f.feature.probeUpdateSliceCursor == cursor && !f.feature.lastProbeUpdateFrame,
				"expired capture advanced probe history");
			++f.state.frameCount;
			Require(!f.CaptureIfDue(), "eye movement bypassed normal capture cadence");
			f.state.frameCount += f.feature.settings.OcclusionUpdateInterval - 1;
			Require(f.CaptureIfDue(), "eye movement blocked the next scheduled capture");
			f.feature.receiverCapture.reset();
			for (unsigned row = 0; row < 3; ++row)
				projection[row * 4 + 3] += projection[row * 4] * (Util::eye.x - worldEye[0]);
			std::memcpy(&f.feature.OcclusionTransform, projection.data(), sizeof(projection));
			f.Publish();
			f.feature.Prepass();
			Require(f.published.Enabled && f.context.dispatchCount == 1 && !f.feature.receiverCullingUnsupported,
				"fresh capture did not recover after transient eye movement");
		} else {
			Require(!f.published.Enabled && f.feature.needsOcclusionRefresh, "mismatched capture was consumed");
			Require(f.feature.receiverCullingUnsupported == (mutation == 3 || mutation == 4 || mutation == 7), "projection failure and transient eye movement were conflated");
			if (mutation == 5)
				Require(!f.feature.receiverCapture, "reset retained receiver coverage");
		}
	}
}

int main()
try {
	CheckOcclusionCutoff();
	CheckRoofCoverageLifecycle();
	unsigned scenarios = 0;
	for (unsigned outcome = 0; outcome < 3; ++outcome) {
		Fixture f;
		f.Ready();
		f.Publish();
		Require(f.published.Enabled, "fixture must start with usable probe history");
		const auto clears = f.context.clearCount;
		f.feature.compile = [&] {
			Require(f.feature.HasPendingReset(), "shader reload must invalidate history before compiling");
			Require(!f.feature.probeUpdateCompute, "shader reload must release the old compute shader");
			if (outcome == 2)
				throw std::runtime_error("injected shader compilation failure");
			if (outcome == 0)
				f.feature.probeUpdateCompute.value = &f.compute;
		};
		bool threw = false;
		try {
			f.feature.ClearShaderCache();
		} catch (const std::runtime_error& e) {
			Require(std::string(e.what()) == "injected shader compilation failure", "shader reload must only propagate the injected compile failure");
			threw = true;
		}
		Require(threw == (outcome == 2), "shader reload must preserve compilation failure behavior");
		Require(f.feature.compilations == 1 && f.feature.HasPendingReset(), "every reload outcome must retain queued invalidation");
		Require(f.context.clearCount == clears && f.context.dispatchCount == 0, "shader reload must leave GPU history work to the render thread");
		f.feature.EarlyPrepass();
		Require(f.context.clearCount == clears + 4 && !f.feature.HasPendingReset(), "render thread must clear the invalidated history");
		Require(f.feature.needsOcclusionRefresh && !f.published.Enabled, "render reset must revoke published probes until fresh capture");
		f.feature.Prepass();
		Require(f.context.dispatchCount == 0, "reloaded probes must not dispatch before fresh capture");
		f.Capture();
		f.Publish();
		f.feature.Prepass();
		Require(f.published.Enabled == (outcome == 0), "fresh capture must only expose successfully compiled probes");
		Require(f.context.dispatchCount == (outcome == 0 ? 1u : 0u), "failed shader reloads must keep probe dispatch disabled");
		++scenarios;
	}
	for (unsigned route = 0; route < 6; ++route) {
		Fixture f;
		f.Ready();
		f.feature.shadowAvailable = true;
		f.feature.forcedFullUpdateFrames = 0;
		f.feature.lastProbeUpdateFrame = f.state.frameCount;
		if (route == 1) {
			f.feature.settings.EnableIncrementalProbeUpdates = true;
			f.feature.activeSliceCount = f.feature.settings.StableSliceCount;
			f.feature.probeUpdateCornerMask = GetOcclusionCornerBit(f.feature.occlusionCaptureCorner);
		}
		f.Publish();
		f.mask.uavObject.uints.fill(0);
		f.visibility.uavObject.floats.fill(0.0f);
		f.probes.uavObject.floats.fill(7.0f);
		f.confidence.uavObject.uints.fill(0x0913u);
		const auto clears = f.context.clearCount;
		f.context.pixelResources[50] = f.probes.srv.get();
		f.context.pixelResources[53] = f.visibility.srv.get();
		f.feature.shadowAvailable = false;
		if (route == 2)
			f.state.isMapMenuOpen = true;
		if (route == 5)
			f.visibility.uav.value = nullptr;
		if (route != 4)
			f.Publish();
		if (route != 3)
			f.feature.Prepass();
		Require(f.feature.shadowHistoryNeedsReset, "observed shadow loss must survive skipped passes and buffer publication");
		Require(!f.published.ShadowDataAvailable, "shadow loss must revoke shader availability even after publication");
		Require(f.context.clearCount == clears && f.context.dispatchCount == 0, "outage observation must preserve the probe update schedule");
		f.state.isMapMenuOpen = false;
		f.feature.shadowAvailable = true;
		if (route == 5) {
			f.Publish();
			f.feature.Prepass();
			Require(f.feature.shadowHistoryNeedsReset && f.context.clearCount == clears, "missing recovery UAV must retain the pending clear");
			f.visibility.uav.value = &f.visibility.uavObject;
		}
		if (route != 4)
			f.Publish();
		f.context.duringClear = [&] {
			Require(!f.context.pixelResources[53], "recovery must unbind visibility before clearing its history");
		};
		f.feature.Prepass();
		Require(f.context.clearCount == clears + 2 && !f.feature.shadowHistoryNeedsReset, "recovery must clear both complete shadow volumes once");
		Require(f.context.dispatchCount == 0 && f.published.ShadowDataAvailable, "recovery must publish lit fallback even without a scheduled dispatch");
		Require(f.mask.uavObject.uints == std::array<UINT, 4>{ UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX }, "recovery must discard all old directional samples");
		Require(f.visibility.uavObject.floats == std::array<float, 4>{ 1, 1, 1, 1 }, "recovery must initialize directional visibility to fully lit");
		Require(f.probes.uavObject.floats == std::array<float, 4>{ 7, 7, 7, 7 } && f.confidence.uavObject.uints == std::array<UINT, 4>{ 0x0913, 0x0913, 0x0913, 0x0913 }, "shadow recovery must retain ambient SH and packed accumulation");
		Require(f.context.pixelResources[50] == f.probes.srv.get() && f.context.pixelResources[53] == f.visibility.srv.get(), "recovery must restore probe consumer bindings");
		if (route == 4)
			Require(f.state.updates == 2, "late loss and recovery must each refresh their published availability");
		f.Publish();
		f.feature.Prepass();
		Require(f.context.clearCount == clears + 2, "stable shadow availability must not repeatedly clear history");
		++scenarios;
	}
	for (unsigned failure = 1; failure <= 19; ++failure) {
		Fixture f;
		f.OwnResources();
		f.Ready();
		const auto* probes = f.feature.texProbeArray;
		const auto* occlusion = f.feature.texOcclusion;
		const auto* zenith = f.feature.texZenithOcclusion;
		const auto liveTextures = Allocation::liveTextures;
		const auto clears = f.context.clearCount;
		f.feature.settings.ProbeGridQuality = 0;
		f.feature.QueueResetSkylighting(true);
		Allocation::failAt = failure;
		f.feature.EarlyPrepass();
		Require(f.feature.resourceRebuildFailed && f.feature.HasPendingReset(), "allocation failure must retain an explicit failed state");
		Require(!f.feature.IsRuntimeActive(), "failed rebuild must select the vanilla precipitation fallback");
		Require(f.feature.texProbeArray == probes && f.feature.texOcclusion == occlusion && f.feature.texZenithOcclusion == zenith && f.feature.probeArrayDims[2] == 96, "partial rebuild must retain the active resources and grid");
		Require(Allocation::liveTextures == liveTextures && f.context.clearCount == clears, "partial replacements must be released without clearing active history");
		Require(std::string(f.feature.GetPerformanceCostMeasurementWaitText()).find("failed") != std::string::npos, "rebuild failure must be visible without logging");
		f.Publish();
		Require(!f.published.Enabled, "failed rebuild must block sampling");
		++f.state.frameCount;
		f.feature.EarlyPrepass();
		Require(Allocation::calls == failure, "failed allocations must not retry every frame");
		Allocation::failAt = 0;
		f.feature.QueueResetSkylighting();
		++f.state.frameCount;
		f.feature.EarlyPrepass();
		Require(!f.feature.resourceRebuildFailed && !f.feature.HasPendingReset() && f.feature.probeArrayDims[2] == 64, "fresh reset request must retry and publish the complete replacement");
		Require(Allocation::liveTextures == liveTextures && f.feature.needsOcclusionRefresh, "successful rebuild must release old resources and require fresh capture");
		f.ReleaseResources();
		++scenarios;
	}
	for (unsigned missing = 0; missing < 6; ++missing) {
		Fixture f;
		f.OwnResources();
		auto& precipitation = f.renderer.data.depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPRECIPITATION_OCCLUSION_MAP];
		if (missing == 0)
			globals::d3d::device = nullptr;
		if (missing == 1)
			globals::d3d::context = nullptr;
		if (missing == 2)
			globals::game::renderer = nullptr;
		if (missing == 3)
			precipitation.texture = nullptr;
		if (missing == 4)
			precipitation.depthSRV = nullptr;
		if (missing == 5)
			precipitation.views[0] = nullptr;
		f.feature.SetupResources();
		Require(Allocation::calls == 0 && f.feature.queuedRebuildSkylighting, "missing rebuild inputs must preserve pending work without allocating");
		f.ReleaseResources();
		++scenarios;
	}
	{
		Fixture f;
		f.OwnResources();
		Allocation::duringCreate = [&] { f.feature.QueueResetSkylighting(true); };
		Allocation::failAt = 2;
		f.feature.SetupResources();
		Require(f.feature.resourceRebuildFailed && f.feature.queuedRebuildSkylighting, "request during a failed rebuild must survive");
		Allocation::failAt = 0;
		f.feature.EarlyPrepass();
		Require(!f.feature.HasPendingReset(), "retained request must recover a failed rebuild");
		Allocation::duringCreate = [&] { f.feature.QueueResetSkylighting(true); };
		f.feature.SetupResources();
		Require(f.feature.queuedRebuildSkylighting && !f.feature.resourceRebuildFailed, "request during a successful rebuild must survive publication");
		f.ReleaseResources();
		++scenarios;
	}
	{
		Fixture f;
		f.Ready();
		f.Publish();
		Require(f.published.Enabled, "fixture must publish active probes before late invalidation");
		f.feature.QueueResetSkylighting();
		f.feature.EarlyPrepass();
		Require(!f.published.Enabled && !f.feature.probeUpdateBufferEnabled && f.state.updates == 1, "early reset must invalidate already-published probe data");
		f.Capture();
		f.feature.Prepass();
		Require(f.context.dispatchCount == 0, "fresh capture must not authorize dispatch with stale probe constants");
		f.Publish();
		f.feature.Prepass();
		Require(f.context.dispatchCount == 1, "fresh publication must resume probe dispatch");
		++scenarios;
	}
	{
		Fixture f;
		f.Ready();
		f.feature.QueueResetSkylighting(true);
		f.feature.ResetSkylighting();
		Require(!f.feature.queuedResetSkylighting && f.feature.queuedRebuildSkylighting, "history reset must leave resource rebuild pending");
		f.feature.needsOcclusionRefresh = false;
		f.Publish();
		Require(!f.published.Enabled, "pending resource rebuild must block probe sampling");
		f.feature.EarlyPrepass();
		Require(Allocation::calls == 0 && f.feature.HasPendingReset(), "missing device must retain resource rebuild");
		f.OwnResources();
		++f.state.frameCount;
		f.feature.EarlyPrepass();
		Require(Allocation::calls == 19 && !f.feature.HasPendingReset(), "resource rebuild must survive consumption of its reset flag");
		f.ReleaseResources();
		globals::d3d::device = nullptr;
		++scenarios;
	}
	{
		Fixture f;
		f.state.blocked = true;
		f.feature.EarlyPrepass();
		Require(f.context.clearCount == 0 && f.feature.queuedResetSkylighting, "load guard must retain reset");
		f.state.blocked = false;
		Util::rendererAvailable = false;
		++f.state.frameCount;
		f.feature.EarlyPrepass();
		Require(f.context.clearCount == 0 && f.feature.queuedResetSkylighting, "renderer contention must retain reset");
		Util::rendererAvailable = true;
		++f.state.frameCount;
		f.context.pixelResources[50] = &f.probes.srvObject;
		f.context.pixelResources[53] = &f.visibility.srvObject;
		f.feature.EarlyPrepass();
		Require(f.context.clearCount == 4 && !f.feature.queuedResetSkylighting, "safe frame must apply reset once");
		Require(f.context.pixelResources[50] == &f.probes.srvObject && f.context.pixelResources[53] == &f.visibility.srvObject, "reset must restore pixel bindings");
		f.feature.QueueResetSkylighting();
		f.feature.EarlyPrepass();
		Require(f.context.clearCount == 4 && f.feature.queuedResetSkylighting, "late request must wait for next frame");
		++f.state.frameCount;
		f.feature.EarlyPrepass();
		Require(f.context.clearCount == 8, "next frame must consume late reset");
		++scenarios;
	}

	{
		Fixture f;
		f.feature.QueueResetSkylighting();
		f.feature.QueueResetSkylighting();
		Require(f.context.clearCount == 0, "queueing must not touch the graphics context");
		f.feature.ResetSkylighting();
		Require(f.context.clearCount == 4, "duplicate requests must coalesce into one reset");
		Require(!f.feature.queuedResetSkylighting, "completed reset must consume its request");
		Require(f.feature.needsOcclusionRefresh, "cleared probes still require a fresh capture");
		Require(f.context.unboundSlots == std::vector<UINT>{ 50, 51, 53, 50, 51, 53 }, "history SRVs must be unbound before clears");
		Require(f.probes.uavObject.floats[0] > 3.54f && f.probes.uavObject.floats[1] == 0, "SH clear must be neutral");
		Require(f.confidence.uavObject.uints == std::array<UINT, 4>{ 0x4000, 0x4000, 0x4000, 0x4000 }, "confidence and jitter must reset while roof coverage starts unknown");
		Require(f.mask.uavObject.uints[0] == UINT32_MAX, "shadow history must start fully lit");
		Require(f.visibility.uavObject.floats == std::array<float, 4>{ 1, 1, 1, 1 }, "visibility must start fully lit");
		Require(f.feature.forceProbeUpdateThisFrame && f.feature.forcedFullUpdateFrames == Skylighting::kProbeHistoryWarmupUpdates, "rebuild must force a full probe update");
		Require(!f.feature.lastProbeUpdateFrame && !f.feature.lastOcclusionRenderFrame && f.feature.nextOcclusionCorner == 0, "rebuild must restart cadence and quadrant coverage");
		Require(f.feature.probeUpdateSliceCursor == 0 && f.feature.probeUpdateCornerMask == 0, "rebuild must restart the slice sweep");
		++scenarios;
	}
	{
		Fixture f;
		f.context.duringClear = [&]() { f.feature.QueueResetSkylighting(); };
		f.feature.ResetSkylighting();
		Require(f.feature.queuedResetSkylighting, "request delivered during reset must survive");
		f.feature.ResetSkylighting();
		Require(!f.feature.queuedResetSkylighting && f.context.clearCount == 8, "retained request must run on the next reset");
		++scenarios;
	}
	{
		Fixture f;
		globals::d3d::context = nullptr;
		f.feature.needsOcclusionRefresh = false;
		f.feature.ResetSkylighting();
		Require(f.feature.queuedResetSkylighting && f.feature.needsOcclusionRefresh, "missing context must retain invalidation");
		Require(f.context.clearCount == 0, "missing context must not issue GPU work");
		globals::d3d::context = &f.context;
		f.feature.ResetSkylighting();
		Require(!f.feature.queuedResetSkylighting && f.context.clearCount == 4, "reset must recover when the context returns");
		++scenarios;
	}
	for (unsigned missing = 0; missing < 12; ++missing) {
		Fixture f;
		switch (missing) {
		case 0:
			f.feature.texProbeArray = nullptr;
			break;
		case 1:
			f.probes.srv.value = nullptr;
			break;
		case 2:
			f.probes.uav.value = nullptr;
			break;
		case 3:
			f.feature.texAccumFramesArray = nullptr;
			break;
		case 4:
			f.confidence.uav.value = nullptr;
			break;
		case 5:
			f.feature.texShadowBitmask = nullptr;
			break;
		case 6:
			f.mask.srv.value = nullptr;
			break;
		case 7:
			f.mask.uav.value = nullptr;
			break;
		case 8:
			f.feature.texShadowVisibility = nullptr;
			break;
		case 9:
			f.visibility.srv.value = nullptr;
			break;
		case 10:
			f.visibility.uav.value = nullptr;
			break;
		case 11:
			f.confidence.srv.value = nullptr;
			break;
		}
		f.feature.needsOcclusionRefresh = false;
		f.feature.ResetSkylighting();
		Require(f.feature.queuedResetSkylighting && f.feature.needsOcclusionRefresh, "missing history resource must preserve reset and capture requirements");
		Require(f.context.clearCount == 0, "partial resources must not be cleared");
		++scenarios;
	}
	{
		Fixture f;
		Require(!f.feature.UpdateInteriorState(), "exterior classification mismatch");
		f.feature.ResetSkylighting();
		f.feature.needsOcclusionRefresh = false;
		Require(!f.feature.UpdateInteriorState() && !f.feature.queuedResetSkylighting, "stable exterior must retain cached history");
		Util::interior = true;
		Require(f.feature.UpdateInteriorState() && f.feature.queuedResetSkylighting, "interior entry must invalidate history");
		f.feature.ResetSkylighting();
		Require(f.feature.UpdateInteriorState() && !f.feature.queuedResetSkylighting, "stable interior must not repeatedly queue resets");
		Util::interior = false;
		Require(!f.feature.UpdateInteriorState() && f.feature.queuedResetSkylighting, "exterior return must invalidate history");
		Require(f.context.clearCount == 8, "transition detection must not touch graphics resources");
		++scenarios;
	}

	{
		Fixture f;
		f.Ready();
		f.feature.forcedFullUpdateFrames = 0;
		const float cellSize = f.feature.settings.ProbeFieldSize / f.feature.probeArrayDims[0];
		Util::eye.x = 2 * cellSize;
		f.Publish();
		Require(f.published.Enabled && f.published.ValidMargin[0] == -2, "first publication must carry the newly exposed probe margin");
		f.Publish();
		Require(f.published.ValidMargin[0] == -2 && f.feature.forceProbeUpdateThisFrame && !f.feature.forcedFullUpdateFrames, "repeated HDR publication must retain movement without starting a recovery sweep");
		f.feature.Prepass();
		Require(f.context.dispatchCount == 1 && f.context.dispatchedSlices == 96, "first valid dispatch must update the entire probe depth");
		Require(f.feature.prevCellID.x == 2 && !f.feature.forcedFullUpdateFrames, "one fresh sky quadrant must finish movement initialization");
		f.Publish();
		Require(f.published.ValidMargin[0] == 0 && !f.feature.forceProbeUpdateThisFrame, "one sky dispatch must retire movement debt");
		for (uint frame = 1; frame <= 6; ++frame) {
			f.Capture();
			f.Publish();
			f.feature.Prepass();
		}
		Require(f.context.dispatchCount == 2, "stable updates must retain the configured six-frame cadence");
		++scenarios;
	}
	for (uint unavailable = 0; unavailable < 8; ++unavailable) {
		Fixture f;
		f.Ready();
		Util::eye.x = f.feature.settings.ProbeFieldSize / f.feature.probeArrayDims[0];
		f.Publish();
		if (unavailable == 0)
			f.feature.probeUpdateCompute.value = nullptr;
		if (unavailable == 1)
			globals::d3d::context = nullptr;
		if (unavailable == 2)
			f.sky.mode.value = RE::Sky::Mode::kNone;
		if (unavailable == 3)
			f.visibility.srv.value = nullptr;
		if (unavailable == 4)
			f.feature.texZenithOcclusion = nullptr;
		if (unavailable == 5)
			f.zenith.srv.value = nullptr;
		if (unavailable == 6)
			f.zenith.dsv.value = nullptr;
		if (unavailable == 7)
			f.confidence.srv.value = nullptr;
		f.feature.Prepass();
		Require(f.context.dispatchCount == 0 && f.feature.forcedFullUpdateFrames == Skylighting::kProbeHistoryWarmupUpdates && f.feature.prevCellID.x == 0, "unavailable pass inputs must preserve all outstanding update debt");
		if (unavailable != 1) {
			Require(!f.published.Enabled && f.state.updates == 1, "late input loss must disable the published buffer before unbinding probes");
			f.Publish();
			Require(!f.published.Enabled && f.feature.forcedFullUpdateFrames == Skylighting::kProbeHistoryWarmupUpdates, "unavailable buffer queries must not retire rebuild debt");
		}
		f.feature.probeUpdateCompute.value = &f.compute;
		globals::d3d::context = &f.context;
		f.sky.mode.value = RE::Sky::Mode::kFull;
		f.visibility.srv.value = &f.visibility.srvObject;
		f.feature.texZenithOcclusion = &f.zenith;
		f.zenith.srv.value = &f.zenith.srvObject;
		f.zenith.dsv.value = &f.zenith.dsvObject;
		f.confidence.srv.value = &f.confidence.srvObject;
		f.Publish();
		Require(f.published.Enabled && f.published.ValidMargin[0] == -1, "recovery must preserve the pending movement margin");
		f.feature.Prepass();
		Require(f.context.dispatchCount == 1 && f.feature.forcedFullUpdateFrames == Skylighting::kProbeHistoryWarmupUpdates, "resource recovery must consume one quadrant without ending warmup");
		++scenarios;
	}
	{
		Fixture f;
		f.Ready();
		f.Publish();
		f.feature.QueueResetSkylighting();
		f.feature.Prepass();
		Require(f.context.dispatchCount == 0 && !f.published.Enabled && f.state.updates == 1, "late load invalidation must disable the uploaded settings before unbinding");
		Require(!f.context.pixelResources[50] && !f.context.pixelResources[53], "invalidated histories must be unbound");
		Require(f.feature.queuedResetSkylighting, "blocked sampling must preserve the reset request for capture");
		f.feature.Prepass();
		Require(f.state.updates == 1, "already-disabled buffers must not be republished repeatedly");
		++scenarios;
	}
	{
		Fixture f;
		f.Ready();
		f.feature.needsOcclusionRefresh = true;
		f.Publish();
		f.feature.needsOcclusionRefresh = false;
		f.feature.Prepass();
		Require(f.context.dispatchCount == 0 && f.feature.forcedFullUpdateFrames == Skylighting::kProbeHistoryWarmupUpdates, "a later capture cannot authorize dispatch with a disabled published buffer");
		f.Publish(false);
		f.feature.Prepass();
		Require(f.context.dispatchCount == 0, "reflection publication must not authorize a world probe update");
		f.Publish();
		f.feature.Prepass();
		Require(f.context.dispatchCount == 1 && f.feature.forcedFullUpdateFrames == Skylighting::kProbeHistoryWarmupUpdates, "fresh world publication must authorize the first recovery quadrant");
		++scenarios;
	}
	{
		Fixture f;
		f.OwnResources();
		f.Ready();
		f.feature.forcedFullUpdateFrames = 0;
		const auto* probes = f.feature.texProbeArray;
		f.feature.texProbeArray->uavObject.floats[0] = 1.25f;
		f.feature.zenithValid = true;
		const uint clears = f.context.clearCount;
		f.feature.SetupRenderTargetResources();
		Require(!f.feature.queuedResetSkylighting && f.feature.needsOcclusionRefresh && !f.feature.zenithValid, "target replacement must request fresh depth without discarding world history");
		Require(f.context.clearCount == clears && f.feature.texProbeArray == probes && probes->uavObject.floats[0] == 1.25f && !f.feature.forcedFullUpdateFrames, "same-device replacement must preserve world-space histories and update cadence");
		f.ReleaseResources();
		++scenarios;
	}
	for (uint failure = 1; failure <= 6; ++failure) {
		Fixture f;
		f.OwnResources();
		f.Ready();
		const auto* occlusion = f.feature.texOcclusion;
		const auto* zenith = f.feature.texZenithOcclusion;
		const auto liveTextures = Allocation::liveTextures;
		Allocation::failAt = failure;
		f.feature.SetupRenderTargetResources();
		Require(f.feature.texOcclusion == occlusion && f.feature.texZenithOcclusion == zenith && Allocation::liveTextures == liveTextures, "failed target replacement must retain both complete old targets without leaks");
		Require(f.feature.resourceRebuildFailed && f.feature.HasPendingReset() && !f.feature.IsRuntimeActive(), "target failures must disable sampling until an explicit recovery request");
		f.ReleaseResources();
		++scenarios;
	}
	for (uint depth : { 64u, 96u, 128u }) {
		for (uint slices : { 1u, 11u, 13u, 128u }) {
			Fixture f;
			f.Ready();
			f.feature.probeArrayDims[2] = depth;
			f.feature.settings.EnableIncrementalProbeUpdates = true;
			f.feature.settings.StableSliceCount = slices;
			for (uint sample = 0; sample < Skylighting::kProbeHistoryWarmupUpdates; ++sample) {
				f.Capture();
				f.Publish();
				Require(f.published.ProbeUpdateSliceStart == 0 && f.published.ProbeUpdateSliceCount == depth, "reset recovery must remain full-grid while stationary");
				f.feature.Prepass();
				const auto remaining = f.feature.forcedFullUpdateFrames;
				f.Publish();
				f.feature.Prepass();
				Require(f.context.dispatchCount == sample + 1 && f.feature.forcedFullUpdateFrames == remaining, "duplicate publication and prepass must not consume a capture twice");
			}
			Require(!f.feature.forcedFullUpdateFrames, "fifteen quadrant sweeps must finish reset recovery");
			f.feature.settings.EnableReducedUpdateFrequency = false;
			const uint count = std::min(slices, depth);
			std::vector<uint> coverage(depth);
			for (uint capture = 0; capture < 4 * ((depth + count - 1) / count); ++capture) {
				f.Capture();
				f.Publish();
				const uint start = f.published.ProbeUpdateSliceStart;
				const uint end = start + f.published.ProbeUpdateSliceCount;
				Require(end > start && end <= depth, "every tail batch must remain within its probe grid");
				for (uint z = start; z < end; ++z)
					coverage[z] |= GetOcclusionCornerBit(f.feature.occlusionCaptureCorner);
				const auto dispatches = f.context.dispatchCount;
				f.feature.Prepass();
				Require(f.context.dispatchCount == dispatches + 1, "each fresh slice quadrant must be dispatched");
			}
			Require(std::all_of(coverage.begin(), coverage.end(), [](uint mask) { return mask == 15; }), "every slice must consume all four quadrants");
			++scenarios;
		}
	}
	{
		Fixture f;
		f.Ready();
		f.Publish();
		for (uint repeat = 0; repeat < 8; ++repeat) {
			f.Capture(4);
			f.feature.occlusionCaptureCorner = 0;
			f.Publish();
			f.feature.Prepass();
		}
		Require(f.feature.forcedFullUpdateFrames == Skylighting::kProbeHistoryWarmupUpdates, "repeated quadrants cannot exhaust reset recovery");
		for (uint sample = 0; sample < 8; ++sample) {
			f.Capture();
			f.Publish();
			f.feature.Prepass();
		}
		const uint remaining = f.feature.forcedFullUpdateFrames;
		Require(remaining == Skylighting::kProbeHistoryWarmupUpdates - 8, "two complete sweeps must be retired");
		for (bool enabled : { true, false, true }) {
			f.feature.settings.EnableIncrementalProbeUpdates = enabled;
			f.feature.settings.StableSliceCount = 0;
			Util::eye.x += f.feature.settings.ProbeFieldSize / f.feature.probeArrayDims[0];
			for (uint missed = 0; missed < 8; ++missed) {
				++f.state.frameCount;
				f.Publish();
				f.feature.Prepass();
			}
			Require(f.feature.forcedFullUpdateFrames == remaining, "movement, mode edits and missing captures cannot shorten reset recovery");
		}
		for (uint sample = 0; sample < remaining; ++sample) {
			f.Capture();
			f.Publish();
			Require(f.published.ProbeUpdateSliceCount == 96, "interrupted recovery must resume full-grid updates");
			f.feature.Prepass();
		}
		f.Publish();
		Require(!f.feature.forcedFullUpdateFrames && f.published.ProbeUpdateSliceCount == 1, "recovery must finish into the newly bounded slice schedule");
		const auto clears = f.context.clearCount;
		f.probes.uavObject.floats.fill(7);
		for (uint sample = 0; sample < 2; ++sample) {
			f.Capture();
			f.Publish();
			f.feature.Prepass();
		}
		f.feature.settings.StableSliceCount = 32;
		f.Publish();
		Require(f.feature.probeUpdateSliceCursor == 0 && f.feature.probeUpdateCornerMask == 0, "new slice budget must restart partial quadrant coverage");
		Require(f.context.clearCount == clears && f.probes.uavObject.floats[0] == 7, "schedule changes must retain lighting history");
		for (uint sample = 0; sample < 4; ++sample) {
			f.Capture();
			f.Publish();
			f.feature.Prepass();
			Require(f.feature.probeUpdateSliceCursor == (sample == 3 ? 32u : 0u), "enlarged batches need their own complete quadrant sweep");
		}
		++scenarios;
	}
	{
		Fixture f;
		f.Ready();
		f.Publish();
		const auto publishedCapture = f.feature.probeUpdateCapture;
		f.Capture();
		f.feature.Prepass();
		Require(f.feature.probeUpdateCapture != publishedCapture && f.state.updates == 1 && f.context.dispatchCount == 1, "late captures must publish their constants before dispatch");
		++f.state.frameCount;
		f.Publish();
		f.feature.Prepass();
		Require(f.context.dispatchCount == 1, "old captures must not be consumed in a later frame");
		f.feature.frameCount = UINT32_MAX;
		f.Capture();
		f.Publish();
		f.feature.Prepass();
		Require(f.context.dispatchCount == 2 && f.feature.lastProbeUpdateCapture == 0u, "capture counter wrap must remain usable");
		++scenarios;
	}
	{
		Fixture f;
		f.Ready();
		f.feature.forcedFullUpdateFrames = 0;
		f.feature.settings.OcclusionUpdateInterval = 6;
		f.feature.settings.ProbeUpdateInterval = 13;
		f.Publish();
		f.feature.Prepass();
		Require(f.context.dispatchCount == 1, "fixture must start with a consumed full-grid capture");
		for (uint elapsed = 1; elapsed <= 36; ++elapsed) {
			if (elapsed % 6 == 0)
				f.Capture();
			else
				++f.state.frameCount;
			f.Publish();
			f.feature.Prepass();
			f.feature.Prepass();
			Require(f.context.dispatchCount == 1 + elapsed / 18, "due work must consume the next capture without cadence aliasing or duplicate-frame acceleration");
		}
		++scenarios;
	}
	CheckScheduleReasons();
	CheckReceiverPreparation();
	CheckReceiverCollectionProjection();
	CheckReceiverCaptureContract();
	CheckPrecipitationCameraScheduling();
	CheckScheduleDetailParity();
	scenarios += CheckCadenceMatrix();
	scenarios += CheckMovementInitialization();
	scenarios += CheckMovementOverlapBoundary();
	scenarios += CheckDelayedCadenceRecovery();
	std::cout << scenarios << " production lifecycle scenarios passed\n";
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
