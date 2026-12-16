#include "ReverseZ.h"
#include "Menu/SettingsPage.h"
#include "Utils/GraphicsCameraState.h"

#include "Diagnostics/PerformanceCostExperiments.h"
#include "Features/VRDepthCullingTemporal.h"
#include "Globals.h"
#include "Menu.h"
#include "Menu/PerformanceTuningRenderer.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/DepthConvention.h"
#include "Utils/DeviceContextState.h"
#include "Utils/LazyShader.h"
#include "Utils/NativeDepthShader.h"
#include "Utils/UI.h"
#include <stdexcept>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <immintrin.h>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <shared_mutex>
#include <span>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

// C4324: CameraStateEntry embeds the alignas(16) ViewData.
#pragma warning(disable: 4324)

#define I18N_KEY_PREFIX "feature.reverse_z."

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	ReverseZ::Settings,
	EnableReverseZBuffer)

namespace
{
	using RENDER_TARGET_DEPTHSTENCIL = RE::RENDER_TARGETS_DEPTHSTENCIL::RENDER_TARGET_DEPTHSTENCIL;

	// Depth targets the engine rasterizes the visible scene through. A target left out here
	// keeps the standard convention, so anything reading it needs no ToStandardDepth wrapping.
	constexpr RENDER_TARGET_DEPTHSTENCIL kReverseTargets[] = {
		RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN,
		RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN_COPY,
		RE::RENDER_TARGETS_DEPTHSTENCIL::kDECAL_OCCLUSION,
		RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY,
		RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_WATER_COPY,
		RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN_DOWNSAMPLE,
	};

	constexpr DXGI_FORMAT kStandardDepthTypeless = DXGI_FORMAT_R24G8_TYPELESS;
	constexpr DXGI_FORMAT kFloatDepthTypeless = DXGI_FORMAT_R32G8X24_TYPELESS;

	using CameraStateEntry = Util::GraphicsCamera::FlatStateEntry;
	using CameraStateEntryVR = Util::GraphicsCamera::StereoStateEntry;

	std::shared_mutex g_viewMutex;
	struct ViewVerdict
	{
		winrt::com_ptr<ID3D11DepthStencilView> view;  // pins the address so a released view cannot hand its verdict to a new one
		bool reverse;
	};
	std::unordered_map<ID3D11DepthStencilView*, ViewVerdict> g_viewIsReverse;

	std::mutex g_stateMutex;
	struct ReversedState
	{
		winrt::com_ptr<ID3D11DepthStencilState> source;
		winrt::com_ptr<ID3D11DepthStencilState> reversed;
	};
	std::unordered_map<ID3D11DepthStencilState*, ReversedState> g_reversedStates;

	std::mutex g_rasterMutex;
	struct ReversedRasterState
	{
		winrt::com_ptr<ID3D11RasterizerState> source;
		winrt::com_ptr<ID3D11RasterizerState> reversed;
	};
	std::unordered_map<ID3D11RasterizerState*, ReversedRasterState> g_reversedRasterStates;
	winrt::com_ptr<ID3D11DepthStencilState> g_rejectedDepthState;
	std::atomic_bool g_renderingRejected{ false };

	bool PrepareRejectedDepthState(ID3D11Device* device)
	{
		if (g_rejectedDepthState)
			return true;
		D3D11_DEPTH_STENCIL_DESC desc{};
		desc.DepthEnable = TRUE;
		desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		desc.DepthFunc = D3D11_COMPARISON_NEVER;
		desc.FrontFace = desc.BackFace = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS };
		if (FAILED(device->CreateDepthStencilState(&desc, g_rejectedDepthState.put())))
			return false;
		Util::SetResourceName(g_rejectedDepthState.get(), "ReverseZ::RejectedDepthState");
		return true;
	}

	winrt::com_ptr<ID3D11DepthStencilState> g_requestedState;
	// The mapping tables retain both immutable states for the process lifetime.
	ID3D11DepthStencilState* g_cachedReversedState = nullptr;
	ID3D11DepthStencilState* g_boundState = nullptr;
	UINT g_requestedStencilRef = 0;
	winrt::com_ptr<ID3D11RasterizerState> g_requestedRasterState;
	ID3D11RasterizerState* g_cachedReversedRasterState = nullptr;
	ID3D11RasterizerState* g_boundRasterState = nullptr;
	bool g_reverseTargetBound = false;
	bool g_standardSceneDepthBound = false;
	struct SceneDepthAlias
	{
		winrt::com_ptr<ID3D11DepthStencilView> view;
		winrt::com_ptr<ID3D11Resource> resource;
	};
	// Retained views prevent address reuse; only immutable resource identity is cached.
	std::array<SceneDepthAlias, std::size(kReverseTargets)> g_sceneDepthAliases;
	size_t g_nextSceneDepthAlias = 0;

	void ResetSceneDepthAliases()
	{
		g_sceneDepthAliases = {};
		g_nextSceneDepthAlias = 0;
	}

	bool g_projectionReversed = false;
	bool g_nearMaskBound = false;
	std::atomic<bool> g_reversalActive{ false };

	D3D11_VIEWPORT g_requestedViewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
	D3D11_VIEWPORT g_mappedViewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
	UINT g_requestedViewportCount = 0;
	bool g_isolatedContext = false;
	struct NativeViewportCorrection
	{
		float maxDepth;
		float headroom;
		float farDepthInset;
		bool standardScene;
	};
	std::optional<NativeViewportCorrection> g_nativeViewportCorrection;
	struct OcclusionDepthRange
	{
		// Missing scene depth must keep in-frustum bounds visible.
		float minDepth = 1.0f, maxDepth = 1.0f;
	};
	OcclusionDepthRange g_preparedOcclusionDepthRange, g_activeOcclusionDepthRange;
	bool g_occlusionTesting = false;

	bool ShouldFlip()
	{
		return g_reverseTargetBound &&
		       (g_projectionReversed || g_nearMaskBound || g_renderingRejected.load(std::memory_order_relaxed)) &&
		       !Util::IsAccessingPhysicalContextBindings();
	}

	std::span<const float> NativeViewportDepthBiases();
	RE::BSGraphics::ViewData* PublishedViewData(uint32_t a_eye);
	uint32_t PublishedDepthStencilTarget();

	// A shared near-end reserve keeps native layers independent of primitive size and leaves the far endpoint unchanged.
	constexpr float kFlatViewportHeadroom = 1e-3f;

	std::optional<NativeViewportCorrection> ResolveFlatViewportCorrection(const D3D11_VIEWPORT& a_viewport)
	{
		if (!globals::features::reverseZ.IsActive())
			return std::nullopt;
		const auto& native = globals::game::shadowState->GetRuntimeData();
		if (a_viewport.MinDepth != 0.0f || std::memcmp(&native.viewPort, &a_viewport, sizeof(a_viewport)) != 0)
			return std::nullopt;
		const auto* view = PublishedViewData(0);
		if (!view || view->viewDepthRange.x != 0.0f || !std::isfinite(view->viewDepthRange.y) || view->viewDepthRange.y > 1.0f)
			return std::nullopt;
		const float offset = view->viewDepthRange.y - a_viewport.MaxDepth;
		if (!(a_viewport.MaxDepth > kFlatViewportHeadroom && offset >= 0.0f && offset < kFlatViewportHeadroom))
			return std::nullopt;
		return NativeViewportCorrection{ view->viewDepthRange.y, kFlatViewportHeadroom - offset, 0.0f, false };
	}

	std::optional<NativeViewportCorrection> ResolveNativeViewportCorrection(const D3D11_VIEWPORT& a_viewport)
	{
		if (!globals::game::shadowState || g_isolatedContext || Util::IsAccessingPhysicalContextBindings())
			return std::nullopt;
		if (!globals::game::isVR)
			return ResolveFlatViewportCorrection(a_viewport);
		const auto& native = globals::game::shadowState->GetVRRuntimeData();
		if (std::memcmp(&native.viewPort, &a_viewport, sizeof(a_viewport)) != 0)
			return std::nullopt;
		const bool standardScene = !globals::features::reverseZ.IsActive();
		if (standardScene && std::find(std::begin(kReverseTargets), std::end(kReverseTargets), PublishedDepthStencilTarget()) == std::end(kReverseTargets))
			return std::nullopt;
		const auto biases = NativeViewportDepthBiases();
		if (native.rasterStateDepthBiasMode >= biases.size())
			return std::nullopt;
		const float bias = biases[native.rasterStateDepthBiasMode];
		if (!std::isfinite(bias) || bias < 0.0f)
			return std::nullopt;
		const auto* left = PublishedViewData(0);
		const auto* right = PublishedViewData(1);
		if (!left || !right || left->viewDepthRange.x != right->viewDepthRange.x || left->viewDepthRange.y != right->viewDepthRange.y)
			return std::nullopt;
		const auto& range = left->viewDepthRange;
		if (!std::isfinite(range.x) || !std::isfinite(range.y) ||
			range.x < 0.0f || range.y > 1.0f || bias >= range.y - range.x ||
			native.viewPort.minDepth != range.x || native.viewPort.maxDepth != range.y - bias)
			return std::nullopt;
		float maximumBias = 0;
		uint32_t layerRank = 0;
		for (auto layer = biases.begin(); layer != biases.end(); ++layer) {
			const float layerBias = *layer;
			if (!std::isfinite(layerBias) || layerBias < 0 || layerBias >= range.y - range.x)
				return std::nullopt;
			maximumBias = std::max(maximumBias, layerBias);
			if (standardScene && layerBias < bias && std::find(biases.begin(), layer, layerBias) == layer)
				++layerRank;
		}
		// Near-relative spacing covers small overlay mesh offsets; a bounded D24 reserve preserves distant layer order.
		constexpr float standardHeadroomScale = 32.0f;
		constexpr float constrainedHeadroomScale = 8.0f;
		constexpr float standardLayerDepthStep = 4.0f / 16777215.0f;
		constexpr float standardOverlayRoundingMargin = 1.0f / 16777215.0f;
		constexpr float constrainedOverlayRoundingMargin = 3.0f / 16777215.0f;
		const float availableHeadroom = (range.y - range.x) * 0.5f;
		const bool expandedHeadroom = standardScene && maximumBias * standardHeadroomScale <= availableHeadroom;
		// Narrow intervals retain smaller layer reserves when the expanded reserve would consume more than half the range.
		const float scale = expandedHeadroom                                                             ? standardHeadroomScale :
		                    standardScene && maximumBias * constrainedHeadroomScale <= availableHeadroom ? constrainedHeadroomScale :
		                                                                                                   1.0f;
		const float roundingMargin = scale > 1.0f && layerRank > 0 ?
		                                 (expandedHeadroom ? standardOverlayRoundingMargin : constrainedOverlayRoundingMargin) :
		                                 0.0f;
		// Bound far separation by the native bias and reject intervals that collapse after float rounding.
		const float farDepthInset = standardScene ? std::min(bias, layerRank * standardLayerDepthStep + roundingMargin) : 0.0f;
		const float headroom = (maximumBias - bias) * scale;
		if (standardScene && range.x + headroom >= range.y - farDepthInset)
			return std::nullopt;
		return NativeViewportCorrection{ range.y, headroom, farDepthInset, standardScene };
	}

	bool HasNativeViewportCorrection(bool a_flip)
	{
		return g_nativeViewportCorrection && !g_nearMaskBound &&
		       (a_flip ? g_projectionReversed : g_standardSceneDepthBound && g_nativeViewportCorrection->standardScene);
	}

	D3D11_VIEWPORT UnbiasedSceneViewport(const D3D11_VIEWPORT& a_viewport, bool a_flip)
	{
		auto viewport = a_viewport;
		if (HasNativeViewportCorrection(a_flip))
			viewport.MaxDepth = g_nativeViewportCorrection->maxDepth;
		return viewport;
	}

	D3D11_VIEWPORT MirrorViewportDepth(const D3D11_VIEWPORT& a_viewport)
	{
		D3D11_VIEWPORT mirrored = a_viewport;
		mirrored.MinDepth = 1.0f - a_viewport.MaxDepth;
		mirrored.MaxDepth = 1.0f - a_viewport.MinDepth;
		return mirrored;
	}

	D3D11_VIEWPORT MapSceneViewportDepth(const D3D11_VIEWPORT& a_viewport, bool a_flip)
	{
		auto mapped = UnbiasedSceneViewport(a_viewport, a_flip);
		if (a_flip)
			mapped = MirrorViewportDepth(mapped);
		if (HasNativeViewportCorrection(a_flip)) {
			if (a_flip)
				mapped.MaxDepth -= g_nativeViewportCorrection->headroom;
			else {
				mapped.MinDepth += g_nativeViewportCorrection->headroom;
				mapped.MaxDepth -= g_nativeViewportCorrection->farDepthInset;
			}
		}
		return mapped;
	}

	void CaptureOcclusionDepthRange(std::span<const float> a_viewportDepthBiases = {})
	{
		g_preparedOcclusionDepthRange = {};
		if (!ShouldFlip() || g_requestedViewportCount != 1)
			return;
		auto requested = g_requestedViewports[0];
		if (!std::isfinite(requested.MinDepth) || !std::isfinite(requested.MaxDepth) ||
			requested.MinDepth < 0.0f || requested.MaxDepth > 1.0f || requested.MinDepth > requested.MaxDepth)
			return;
		const auto viewport = MapSceneViewportDepth(requested, true);
		if (viewport.MinDepth != g_mappedViewports[0].MinDepth || viewport.MaxDepth != g_mappedViewports[0].MaxDepth)
			return;
		requested = UnbiasedSceneViewport(requested, true);
		if (HasNativeViewportCorrection(true)) {
			// The uncompressed interval covers every scene layer regardless of the producer's last material.
			const auto range = MirrorViewportDepth(requested);
			g_preparedOcclusionDepthRange = { range.MinDepth, range.MaxDepth };
			return;
		}
		float maximumBias = 0.0f;
		for (const float bias : a_viewportDepthBiases) {
			if (!std::isfinite(bias) || std::abs(bias) > 1.0f)
				return;
			maximumBias = std::max(maximumBias, bias);
		}
		// Native bias subtracts from standard MaxDepth before viewport reversal.
		auto biasedViewport = requested;
		biasedViewport.MaxDepth -= maximumBias;
		if (biasedViewport.MaxDepth >= biasedViewport.MinDepth) {
			const auto range = MirrorViewportDepth(biasedViewport);
			g_preparedOcclusionDepthRange = { range.MinDepth, range.MaxDepth };
		}
	}

	D3D11_VIEWPORT MapViewportDepth(const D3D11_VIEWPORT& a_viewport, bool a_flip)
	{
		auto mapped = MapSceneViewportDepth(a_viewport, a_flip);
		if (a_flip && g_occlusionTesting) {
			mapped.MinDepth = g_activeOcclusionDepthRange.minDepth;
			mapped.MaxDepth = g_activeOcclusionDepthRange.maxDepth;
		}
		return mapped;
	}

	DXGI_FORMAT ToFloatDepthFormat(DXGI_FORMAT a_format)
	{
		switch (a_format) {
		case DXGI_FORMAT_R24G8_TYPELESS:
			return DXGI_FORMAT_R32G8X24_TYPELESS;
		case DXGI_FORMAT_D24_UNORM_S8_UINT:
			return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
		case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
			return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
		case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
			return DXGI_FORMAT_X32_TYPELESS_G8X24_UINT;
		default:
			return a_format;
		}
	}

	/** @brief Recreates a_source's view on a_texture in the float format; true when there is nothing to recreate. */
	bool RecreateFloatView(ID3D11Device* a_device, ID3D11Texture2D* a_texture, ID3D11DepthStencilView* a_source, winrt::com_ptr<ID3D11DepthStencilView>& o_view)
	{
		if (!a_source)
			return true;
		D3D11_DEPTH_STENCIL_VIEW_DESC desc{};
		a_source->GetDesc(&desc);
		desc.Format = ToFloatDepthFormat(desc.Format);
		return SUCCEEDED(a_device->CreateDepthStencilView(a_texture, &desc, o_view.put()));
	}

	/** @copydoc RecreateFloatView */
	bool RecreateFloatView(ID3D11Device* a_device, ID3D11Texture2D* a_texture, ID3D11ShaderResourceView* a_source, winrt::com_ptr<ID3D11ShaderResourceView>& o_view)
	{
		if (!a_source)
			return true;
		D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
		a_source->GetDesc(&desc);
		desc.Format = ToFloatDepthFormat(desc.Format);
		return SUCCEEDED(a_device->CreateShaderResourceView(a_texture, &desc, o_view.put()));
	}

	/** @brief Releases the engine's view in a_slot and hands it the rebuilt one, named a_name. */
	template <class EngineView, class View>
	void ReplaceEngineView(EngineView*& a_slot, winrt::com_ptr<View>& a_view, const char* a_name)
	{
		if (!a_slot)
			return;
		a_slot->Release();
		auto* view = a_view.detach();
		a_slot = REX::W32::AsW32(view);
		Util::SetResourceName(view, "%s", a_name);
	}

	D3D11_COMPARISON_FUNC FlipComparison(D3D11_COMPARISON_FUNC a_func)
	{
		switch (a_func) {
		case D3D11_COMPARISON_LESS:
			return D3D11_COMPARISON_GREATER;
		case D3D11_COMPARISON_LESS_EQUAL:
			return D3D11_COMPARISON_GREATER_EQUAL;
		case D3D11_COMPARISON_GREATER:
			return D3D11_COMPARISON_LESS;
		case D3D11_COMPARISON_GREATER_EQUAL:
			return D3D11_COMPARISON_LESS_EQUAL;
		default:
			return a_func;
		}
	}

	enum class ZAxis
	{
		kUnknown,
		kRow2,
		kCol2,
	};

	ZAxis DetectZAxis(const Matrix& a_proj)
	{
		if (std::abs(a_proj.m[3][3]) > 1e-4f)
			return ZAxis::kUnknown;
		const bool col2 = std::abs(std::abs(a_proj.m[3][2]) - 1.0f) < 1e-3f;
		const bool row2 = std::abs(std::abs(a_proj.m[2][3]) - 1.0f) < 1e-3f;
		if (col2 && !row2)
			return ZAxis::kCol2;
		if (row2 && !col2)
			return ZAxis::kRow2;
		// A small near plane also pushes m[3][2] toward -1, so an ambiguous axis trusts m[2][3],
		// which the perspective divide makes exactly 1.
		return row2 ? ZAxis::kRow2 : ZAxis::kUnknown;
	}

	bool AlreadyReversed(const Matrix& matrix, ZAxis axis)
	{
		// The depth and W directions remain parallel after camera rotation/translation.
		float forwardDepth = 0;
		for (int component = 0; component < 3; ++component)
			forwardDepth += axis == ZAxis::kCol2 ? matrix.m[2][component] * matrix.m[3][component] :
			                                       matrix.m[component][2] * matrix.m[component][3];
		return forwardDepth <= 0.0f;
	}

	void ReverseClipZ(Matrix& matrix, ZAxis axis, float nearPlane, float farPlane)
	{
		if (axis == ZAxis::kCol2)
			Depth::SetReverseUpload(matrix, nearPlane, farPlane);
		else
			Depth::SetReverseProjection(matrix, nearPlane, farPlane);
	}

	// Published and uploaded cameras can precede the engine's global near/far update.
	void ReverseClipZ(Matrix& matrix, ZAxis axis)
	{
		if (axis == ZAxis::kCol2) {
			for (int col = 0; col < 4; ++col)
				matrix.m[2][col] = matrix.m[3][col] - matrix.m[2][col];
		} else {
			for (int row = 0; row < 4; ++row)
				matrix.m[row][2] = matrix.m[row][3] - matrix.m[row][2];
		}
	}

	/**
	 * @brief The engine's published per-eye camera, which b12's camera matrices are filled from.
	 *
	 * EYE_POSITION's eye[] array is its only member, so the array's address is eye 0's ViewData
	 * and entries sit sizeof(ViewData) apart. getEye() returns by value and cannot be written through.
	 */
	RE::BSGraphics::ViewData* PublishedViewData(uint32_t a_eye)
	{
		auto* shadowState = globals::game::shadowState;
		if (!shadowState)
			return nullptr;
		if (globals::game::isVR) {
			auto* eyes = reinterpret_cast<RE::BSGraphics::ViewData*>(std::addressof(shadowState->GetVRRuntimeData().cameraData));
			return eyes + a_eye;
		}
		return a_eye == 0 ? reinterpret_cast<RE::BSGraphics::ViewData*>(std::addressof(shadowState->GetRuntimeData().cameraData)) : nullptr;
	}

	constexpr uint32_t kStereoEyeCount = 2;

	uint32_t PublishedEyeCount()
	{
		return globals::game::isVR ? kStereoEyeCount : 1u;
	}

	uint32_t PublishedDepthStencilTarget()
	{
		auto* shadowState = globals::game::shadowState;
		if (!shadowState)
			return static_cast<uint32_t>(RE::RENDER_TARGETS_DEPTHSTENCIL::kNONE);
		return globals::game::isVR ? shadowState->GetVRRuntimeData().depthStencil : shadowState->GetRuntimeData().depthStencil;
	}

	bool PublishedProjectionIsReversed()
	{
		for (uint32_t eye = 0; eye < PublishedEyeCount(); ++eye) {
			auto* viewData = PublishedViewData(eye);
			if (!viewData)
				return false;
			const auto axis = DetectZAxis(viewData->projMat);
			if (axis == ZAxis::kUnknown || !AlreadyReversed(viewData->projMat, axis))
				return false;
		}
		return true;
	}

	void ReapplyMappedStates(ID3D11DeviceContext* This);
	void ReapplyNearPlaneShader(ID3D11DeviceContext* context);
	void RefreshBoundDepthTarget();

	void SetProjectionReversed(bool a_reversed)
	{
		if (a_reversed == g_projectionReversed)
			return;
		g_projectionReversed = a_reversed;
		if (auto* context = globals::d3d::context)
			ReapplyMappedStates(context);
	}

	/** @brief References one eye's uploaded camera matrices and their matching inverses. */
	struct UploadedEye
	{
		Matrix& proj;
		Matrix& viewProj;
		Matrix& viewProjUnjittered;
		Matrix& projUnjittered;
		Matrix& projUnjitteredInverse;
		Matrix& viewProjInverse;
		Matrix& projInverse;
		Matrix& previousViewProj;
	};

	UploadedEye FlatUploadedEye(globals::FrameBuffer& a_frameBuffer)
	{
		return { a_frameBuffer.CameraProj, a_frameBuffer.CameraViewProj, a_frameBuffer.CameraViewProjUnjittered,
			a_frameBuffer.CameraProjUnjittered, a_frameBuffer.CameraProjUnjitteredInverse,
			a_frameBuffer.CameraViewProjInverse, a_frameBuffer.CameraProjInverse, a_frameBuffer.CameraPreviousViewProjUnjittered };
	}

	UploadedEye VRUploadedEye(globals::FrameBufferVR& a_frameBuffer, uint32_t a_eye)
	{
		return { a_frameBuffer.CameraProj[a_eye], a_frameBuffer.CameraViewProj[a_eye], a_frameBuffer.CameraViewProjUnjittered[a_eye],
			a_frameBuffer.CameraProjUnjittered[a_eye], a_frameBuffer.CameraProjUnjitteredInverse[a_eye],
			a_frameBuffer.CameraViewProjInverse[a_eye], a_frameBuffer.CameraProjInverse[a_eye], a_frameBuffer.CameraPreviousViewProjUnjittered[a_eye] };
	}

	/** @brief Retains inverses of exact normalized inputs for one eye on its upload thread. */
	struct UploadedEyeInverseCache
	{
		struct Entry
		{
			Matrix input{}, inverse{};
			bool valid = false;

			const Matrix& Resolve(const Matrix& matrix)
			{
				if (!valid || std::memcmp(input.m, matrix.m, sizeof(input.m)) != 0) {
					input = matrix;
					inverse = matrix.Invert();
					valid = true;
				}
				return inverse;
			}
		};
		Entry projUnjittered, viewProj, proj;
		uint64_t generation = 0;
		unsigned floatingPointControl = 0;

		void Prepare(uint64_t targetGeneration)
		{
			// Arithmetic control must match; sticky exception flags are outputs of earlier work.
			const auto control = _mm_getcsr() & (_MM_MASK_MASK | _MM_ROUND_MASK | _MM_FLUSH_ZERO_MASK | _MM_DENORMALS_ZERO_MASK);
			if (generation != targetGeneration || floatingPointControl != control) {
				projUnjittered.valid = viewProj.valid = proj.valid = false;
				generation = targetGeneration;
				floatingPointControl = control;
			}
		}
	};

	/** @brief Normalizes every camera/history matrix and reuses only exact matching inverses. */
	void FixupUploadedEye(const UploadedEye& eye, UploadedEyeInverseCache& cache, uint64_t targetGeneration)
	{
		for (auto* matrix : { &eye.proj, &eye.viewProj, &eye.viewProjUnjittered, &eye.projUnjittered, &eye.previousViewProj })
			if (!AlreadyReversed(*matrix, ZAxis::kCol2))
				ReverseClipZ(*matrix, ZAxis::kCol2);
		cache.Prepare(targetGeneration);
		eye.projUnjitteredInverse = cache.projUnjittered.Resolve(eye.projUnjittered);
		eye.viewProjInverse = cache.viewProj.Resolve(eye.viewProj);
		eye.projInverse = cache.proj.Resolve(eye.proj);
	}

}

std::pair<std::string, std::vector<std::string>> ReverseZ::GetFeatureSummary()
{
	return { "Improves distant depth precision using floating-point reversed scene depth. Requires a restart and additional depth memory/bandwidth.",
		{ "Reverse Z is disabled by default", "Preserves existing near/far planes and culling modes" } };
}
void ReverseZ::LoadSettings(json& value) { settings = value; }
void ReverseZ::SaveSettings(json& value) { value = settings; }
void ReverseZ::RestoreDefaultSettings() { settings = {}; }
bool ReverseZ::IsEnabledAtStartup() const
{
	return settings.EnableReverseZBuffer && (!globals::state || !globals::state->IsFeatureDisabled("ReverseZ"));
}
bool ReverseZ::SetEnabledAtStartup(bool enabled, std::string* error)
{
	if (error)
		error->clear();
	const auto reject = [error](const char* reason) {
		if (error)
			*error = reason;
		if (globals::menu)
			globals::menu->ReportSettingsSaveResult(false, reason);
		return false;
	};
	if (!loaded)
		return reject("Reverse Z was not changed because its feature package is unavailable. Restore the package and restart the game.");
	if (settings.EnableReverseZBuffer == enabled && (!globals::state || !globals::state->GetDisabledFeatures().contains("ReverseZ")))
		return true;
	if (!globals::menu || !globals::state)
		return reject("Reverse Z settings are not ready yet.");
	if (globals::state->IsPersistentMutationBlocked() || PerformanceTuningRenderer::BlocksSettingsInteraction())
		return reject("Finish the active settings operation or performance measurement before changing Reverse Z.");
	if (!globals::menu->PrepareSettingsMutation())
		return reject("Reverse Z was not changed because the saved settings baseline could not be preserved.");
	settings.EnableReverseZBuffer = enabled;
	if (globals::state)
		globals::state->GetDisabledFeatures().erase("ReverseZ");
	if (globals::menu)
		globals::menu->RequestSettingsDirtyCheck();
	return true;
}
bool ReverseZ::HasPendingBootChange() const
{
	return bootLatched && requestedThisBoot != (loaded && IsEnabledAtStartup());
}
json ReverseZ::GetDiagnostics() const
{
	std::scoped_lock lock(failureMutex);
	return { { "requested", IsEnabledAtStartup() }, { "bootRequested", requestedThisBoot },
		{ "active", IsActive() }, { "renderingBlocked", g_renderingRejected.load(std::memory_order_acquire) },
		{ "generation", GetGeneration() }, { "additionalDepthBytesPerPixel", GetAdditionalDepthBytesPerPixel() },
		{ "convertedTargetMask", convertedTargetMask }, { "failure", failure },
		{ "failurePhase", failurePhase }, { "failureGeneration", failureGeneration },
		{ "activationRejected", activationRejectedThisBoot },
		{ "restartRequired", !failure.empty() || HasPendingBootChange() } };
}
void ReverseZ::DrawSettings()
{
	if (!globals::state)
		return;
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Depth precision");
	Util::AddTooltip("Depth precision controls the Reverse Z feature.");
	bool enabled = IsEnabledAtStartup();
	if (Util::Widgets::Checkbox("Enable Reverse Z (restart required)", &enabled))
		SetEnabledAtStartup(enabled);
	Util::AddTooltip("Reduces flickering where distant surfaces overlap. Off uses the original depth handling. Uses extra graphics memory and may cost performance. Save and restart to apply.");
	if (HasPendingBootChange()) {
		Util::Text::Warning("Restart required");
		Util::AddTooltip("Save settings and restart the game to apply the Reverse Z change.");
	}
	ImGui::TextUnformatted(IsActive() ? "Active: Reverse Z" : "Active: Standard Z");
	std::scoped_lock lock(failureMutex);
	if (!failure.empty())
		Util::Text::WrappedError("%s (phase: %s, target generation: %llu). %s Restart to retry Reverse Z, or disable it and restart.",
			failure.c_str(), failurePhase, static_cast<unsigned long long>(failureGeneration),
			IsActive() ? "Scene rendering is blocked." : "Standard depth remains active for this session.");
}

void ReverseZ::LatchBootState()
{
	if (bootLatched)
		return;
	bootLatched = true;
	requestedThisBoot = loaded && IsEnabledAtStartup();
	logger::info("ReverseZ boot request: {}", requestedThisBoot ? "enabled" : "disabled");
}

bool ReverseZ::HasShaderDefine(RE::BSShader::Type)
{
	LatchBootState();
	return activeThisBoot;
}

void ReverseZ::DataLoaded()
{
	LatchBootState();
}

void ReverseZ::SetupResources() {}

bool ReverseZ::PrepareDepthTargets()
{
	ResetSceneDepthAliases();
	g_preparedOcclusionDepthRange = {};
	LatchBootState();
	if (!requestedThisBoot || activationRejectedThisBoot)
		return true;
	if (g_renderingRejected.load(std::memory_order_acquire))
		return RejectDepthPreparation("Scene rendering already blocked until restart");
	auto* renderer = globals::game::renderer;
	auto* device = globals::d3d::device;
	if (!globals::shaderCache || !globals::shaderCache->IsEnabled() || !globals::state ||
		!globals::state->enableVShaders || !globals::state->enablePShaders)
		return RejectDepthPreparation("Reverse Z requires scene vertex and pixel shader replacements");
	if (!renderer || !device || !globals::d3d::context)
		return RejectDepthPreparation("Renderer, device or context unavailable during depth preparation");
	if (FAILED(device->GetDeviceRemovedReason()))
		return RejectDepthPreparation("D3D device lost during depth preparation");
	if (globals::game::isVR && !globals::IsVRFrameBufferUploadHookReady())
		return RejectDepthPreparation("Validated VR framebuffer upload hook unavailable");
	InstallRuntimeHooks();
	if (!runtimeHooksInstalled || !cameraHooksInstalled)
		return RejectDepthPreparation("Required depth hooks unavailable");
	if (!PrepareNativeShaders())
		return RejectDepthPreparation("Required native VR shader preparation failed");
	if (!PrepareRejectedDepthState(device) || !GetReversedState(nullptr) || g_renderingRejected.load(std::memory_order_relaxed))
		return RejectDepthPreparation("Default reversed depth state unavailable");
	using Data = std::remove_reference_t<decltype(renderer->GetDepthStencilData().depthStencils[0])>;
	constexpr size_t count = std::extent_v<decltype(Data::views)>;
	struct Staged
	{
		Data* target{};
		uint32_t index{};
		winrt::com_ptr<ID3D11Texture2D> texture;
		std::array<winrt::com_ptr<ID3D11DepthStencilView>, count> views, readOnly;
		winrt::com_ptr<ID3D11ShaderResourceView> depth, stencil;
	};
	std::vector<Staged> staged;
	winrt::com_ptr<ID3D11DepthStencilView> boundDepth;
	std::array<winrt::com_ptr<ID3D11RenderTargetView>, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> boundColors;
	std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> colorViews{};
	globals::d3d::context->OMGetRenderTargets(static_cast<UINT>(colorViews.size()), colorViews.data(), boundDepth.put());
	for (size_t i = 0; i < colorViews.size(); ++i) boundColors[i].attach(colorViews[i]);
	ID3D11DepthStencilView* replacementBoundDepth = nullptr;
	uint64_t extraBytes = 0, mainPixels = 0;
	for (auto target : kReverseTargets) {
		auto& data = renderer->GetDepthStencilData().depthStencils[target];
		if (!data.texture) {
			if (target == RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN ||
				(globals::game::isVR && target == RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN_DOWNSAMPLE))
				return RejectDepthPreparation("Required scene depth target absent");
			continue;
		}
		Staged item;
		item.target = &data;
		item.index = static_cast<uint32_t>(target);
		D3D11_TEXTURE2D_DESC desc{};
		REX::W32::AsReal(data.texture)->GetDesc(&desc);
		if (desc.Format != kStandardDepthTypeless)
			return RejectDepthPreparation("Unexpected scene depth format");
		if (target == RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN)
			mainPixels = uint64_t(desc.Width) * desc.Height;
		for (UINT mip = 0; mip < desc.MipLevels; ++mip)
			extraBytes += uint64_t(std::max(1u, desc.Width >> mip)) * std::max(1u, desc.Height >> mip) * desc.ArraySize * desc.SampleDesc.Count * 4u;
		desc.Format = kFloatDepthTypeless;
		if (FAILED(device->CreateTexture2D(&desc, nullptr, item.texture.put())))
			return RejectDepthPreparation("Floating-point scene depth allocation failed");
		Util::SetResourceName(item.texture.get(), "ReverseZ::SceneDepth");
		for (size_t i = 0; i < count; ++i)
			if (!RecreateFloatView(device, item.texture.get(), REX::W32::AsReal(data.views[i]), item.views[i]) ||
				!RecreateFloatView(device, item.texture.get(), REX::W32::AsReal(data.readOnlyViews[i]), item.readOnly[i]))
				return RejectDepthPreparation("Scene depth view preparation failed");
		if (!RecreateFloatView(device, item.texture.get(), REX::W32::AsReal(data.depthSRV), item.depth) ||
			!RecreateFloatView(device, item.texture.get(), REX::W32::AsReal(data.stencilSRV), item.stencil))
			return RejectDepthPreparation("Scene depth SRV preparation failed");
		// Staged views are not registered yet, so these clears use physical depth.
		for (const auto& view : item.views)
			if (view)
				globals::d3d::context->ClearDepthStencilView(view.get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.0f, 0);
		staged.push_back(std::move(item));
	}
	if (staged.empty())
		return RejectDepthPreparation("No scene depth targets available");
	// The owner retains the preceding generation before creation. These new
	// standard resources have never been submitted to the GPU.
	decltype(g_viewIsReverse) preparedViews;
	preparedViews.reserve(staged.size() * count * 2);
	for (const auto& item : staged) {
		for (const auto* views : { &item.views, &item.readOnly })
			for (const auto& view : *views)
				if (view)
					preparedViews.emplace(view.get(), ViewVerdict{ view, true });
	}
	std::unique_lock lock(g_viewMutex);
	g_viewIsReverse.swap(preparedViews);
	convertedTargetMask = 0;
	for (auto& item : staged) {
		auto& data = *item.target;
		for (size_t i = 0; i < count; ++i) {
			if (REX::W32::AsReal(data.views[i]) == boundDepth.get())
				replacementBoundDepth = item.views[i].get();
			if (REX::W32::AsReal(data.readOnlyViews[i]) == boundDepth.get())
				replacementBoundDepth = item.readOnly[i].get();
			ReplaceEngineView(data.views[i], item.views[i], "ReverseZ::SceneDepth DSV");
			ReplaceEngineView(data.readOnlyViews[i], item.readOnly[i], "ReverseZ::SceneDepth RODSV");
		}
		ReplaceEngineView(data.depthSRV, item.depth, "ReverseZ::SceneDepth SRV");
		ReplaceEngineView(data.stencilSRV, item.stencil, "ReverseZ::SceneDepth Stencil SRV");
		data.texture->Release();
		data.texture = REX::W32::AsW32(item.texture.detach());
		convertedTargetMask |= 1u << item.index;
	}
	lock.unlock();
	depthTargetsConverted = true;
	extraDepthBytesPerPixel = mainPixels ? double(extraBytes) / mainPixels : 0;
	VRDepthCullingTemporal::InvalidateDepthGeneration();
	generation.fetch_add(1, std::memory_order_release);
	// New-generation shader work must observe the committed depth convention.
	if (!activeThisBoot.exchange(true, std::memory_order_acq_rel) && globals::shaderCache)
		globals::shaderCache->Clear();
	if (replacementBoundDepth)
		globals::d3d::context->OMSetRenderTargets(static_cast<UINT>(colorViews.size()), colorViews.data(), replacementBoundDepth);
	return true;
}

bool ReverseZ::IsConvertedDepthTarget(uint32_t a_target) const
{
	return a_target < 32 && ((convertedTargetMask >> a_target) & 1u) != 0;
}

bool ReverseZ::IsReverseDepthView(ID3D11DepthStencilView* view) const
{
	if (!activeThisBoot || !view || (!g_reversalActive.load(std::memory_order_acquire) && !g_renderingRejected.load(std::memory_order_acquire)))
		return false;
	std::shared_lock lock(g_viewMutex);
	return g_viewIsReverse.contains(view);
}
void ReverseZ::RegisterSceneDepthView(ID3D11DepthStencilView* view)
{
	if (!activeThisBoot || !view)
		return;
	std::unique_lock lock(g_viewMutex);
	ViewVerdict verdict{ {}, true };
	verdict.view.copy_from(view);
	g_viewIsReverse.insert_or_assign(view, std::move(verdict));
}

void ReverseZ::UnregisterSceneDepthView(ID3D11DepthStencilView* view)
{
	if (!view)
		return;
	std::unique_lock lock(g_viewMutex);
	g_viewIsReverse.erase(view);
}

ID3D11DepthStencilView* ReverseZ::ResolveCubemapFaceDepthView(ID3D11RenderTargetView* a_renderTarget, ID3D11DepthStencilView* a_depthView) const
{
	if (!a_renderTarget || !a_depthView || !IsReverseDepthView(a_depthView))
		return a_depthView;
	auto* renderer = globals::game::renderer;
	if (!renderer)
		return a_depthView;
	const auto& cubemap = renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS];
	for (auto* faceView : cubemap.cubeSideRTV) {
		if (REX::W32::AsReal(faceView) == a_renderTarget) {
			auto* cubemapDepth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kCUBEMAP_REFLECTIONS].views[0];
			return cubemapDepth ? REX::W32::AsReal(cubemapDepth) : a_depthView;
		}
	}
	return a_depthView;
}

void ReverseZ::RecordFailure(const char* reason, const char* phase, uint64_t targetGeneration)
{
	std::scoped_lock lock(failureMutex);
	if (!failure.empty())
		return;
	failure = reason;
	failurePhase = phase;
	failureGeneration = targetGeneration;
	logger::error("ReverseZ: {} (phase: {}, target generation: {}). {} Restart to retry Reverse Z, or disable it and restart.",
		failure, failurePhase, failureGeneration,
		IsActive() ? "Scene rendering blocked." : "Activation declined; standard depth retained for this session.");
}

bool ReverseZ::RejectDepthPreparation(const char* reason)
{
	const bool active = IsActive();
	g_renderingRejected.store(active, std::memory_order_release);
	RecordFailure(reason, active ? "target_recreation" : "activation", GetGeneration() + 1);
	if (active) {
		std::scoped_lock lock(failureMutex);
		throw std::runtime_error(failure);
	}
	activationRejectedThisBoot = true;
	return true;
}

void ReverseZ::RejectRendering(const char* reason)
{
	if (!g_renderingRejected.exchange(true, std::memory_order_acq_rel)) {
		RecordFailure(reason, IsActive() ? "rendering" : "activation", GetGeneration() + (IsActive() ? 0 : 1));
		// An invalid first world camera must also block the already-bound menu depth target.
		if (IsActive() && !g_reversalActive.load(std::memory_order_acquire))
			RefreshBoundDepthTarget();
	}
}

ID3D11RasterizerState* ReverseZ::GetReversedRasterizerState(ID3D11RasterizerState* a_state)
{
	if (!a_state || g_renderingRejected.load(std::memory_order_relaxed))
		return nullptr;

	std::scoped_lock lock(g_rasterMutex);
	if (auto it = g_reversedRasterStates.find(a_state); it != g_reversedRasterStates.end())
		return it->second.reversed ? it->second.reversed.get() : a_state;

	ReversedRasterState entry;
	entry.source.copy_from(a_state);

	D3D11_RASTERIZER_DESC desc{};
	a_state->GetDesc(&desc);
	if (desc.DepthBias == 0 && desc.SlopeScaledDepthBias == 0.0f && desc.DepthBiasClamp == 0.0f) {
		g_reversedRasterStates.insert_or_assign(a_state, std::move(entry));
		return a_state;
	}
	if (desc.DepthBias == std::numeric_limits<INT>::min() || !std::isfinite(desc.SlopeScaledDepthBias) || !std::isfinite(desc.DepthBiasClamp)) {
		RejectRendering("Depth bias cannot be represented");
		return nullptr;
	}
	desc.DepthBias = -desc.DepthBias;
	desc.SlopeScaledDepthBias = -desc.SlopeScaledDepthBias;
	desc.DepthBiasClamp = -desc.DepthBiasClamp;

	if (FAILED(globals::d3d::device->CreateRasterizerState(&desc, entry.reversed.put()))) {
		RejectRendering("Rasterizer state creation failed");
		return nullptr;
	}
	Util::SetResourceName(entry.reversed.get(), "ReverseZ::RasterizerState");
	auto* raw = entry.reversed.get();
	g_reversedRasterStates.insert_or_assign(a_state, std::move(entry));
	return raw;
}

ID3D11DepthStencilState* ReverseZ::GetReversedState(ID3D11DepthStencilState* a_state)
{
	if (g_renderingRejected.load(std::memory_order_relaxed))
		return g_rejectedDepthState.get();
	std::scoped_lock lock(g_stateMutex);
	if (auto it = g_reversedStates.find(a_state); it != g_reversedStates.end())
		return it->second.reversed ? it->second.reversed.get() : a_state;

	ReversedState entry;
	entry.source.copy_from(a_state);

	D3D11_DEPTH_STENCIL_DESC desc{};
	if (a_state)
		a_state->GetDesc(&desc);
	else {
		desc.DepthEnable = TRUE;
		desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
		desc.DepthFunc = D3D11_COMPARISON_LESS;
		desc.StencilReadMask = desc.StencilWriteMask = D3D11_DEFAULT_STENCIL_READ_MASK;
		desc.FrontFace = desc.BackFace = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS };
	}
	desc.DepthFunc = FlipComparison(desc.DepthFunc);

	if (FAILED(globals::d3d::device->CreateDepthStencilState(&desc, entry.reversed.put()))) {
		RejectRendering("Depth state creation failed");
		return g_rejectedDepthState.get();
	}
	Util::SetResourceName(entry.reversed.get(), "ReverseZ::DepthStencilState");
	auto* raw = entry.reversed.get();
	g_reversedStates.insert_or_assign(a_state, std::move(entry));
	return raw;
}

void ReverseZ::ApplyReverseProjection(void* a_cameraStateEntry, const RE::NiCamera* a_camera)
{
	if (!activeThisBoot || !depthTargetsConverted || !a_cameraStateEntry || !a_camera)
		return;
	if (a_camera != RE::Main::WorldRootCamera())
		return;

	std::span<RE::BSGraphics::ViewData> eyes;
	const RE::NiFrustum* frusta = nullptr;
	if (globals::game::isVR) {
		const auto& cameraFrusta = a_camera->GetVRRuntimeData().eyeFrustums;
		if (cameraFrusta.size() != kStereoEyeCount || !cameraFrusta.data()) {
			RejectRendering("Missing stereo camera frusta");
			ReapplyMappedStates(globals::d3d::context);
			return;
		}
		auto& vrEyes = static_cast<CameraStateEntryVR*>(a_cameraStateEntry)->viewData;
		if (vrEyes.size() != kStereoEyeCount || !vrEyes.data()) {
			RejectRendering("Incomplete stereo camera state");
			ReapplyMappedStates(globals::d3d::context);
			return;
		}
		eyes = { vrEyes.data(), vrEyes.size() };
		frusta = cameraFrusta.data();
	} else {
		eyes = { &static_cast<CameraStateEntry*>(a_cameraStateEntry)->viewData, 1 };
		frusta = &a_camera->GetRuntimeData2().viewFrustum;
	}

	// Admit the complete camera before changing either eye's depth convention.
	std::array<ZAxis, kStereoEyeCount> axes{};
	for (size_t eye = 0; eye < eyes.size(); ++eye) {
		const auto& frustum = frusta[eye];
		if (!Depth::IsValidRange(frustum.fNear, frustum.fFar)) {
			RejectRendering("Invalid camera frustum");
			ReapplyMappedStates(globals::d3d::context);
			return;
		}
		axes[eye] = DetectZAxis(eyes[eye].projMat);
		if ((axes[eye] == ZAxis::kUnknown) != (axes[0] == ZAxis::kUnknown)) {
			RejectRendering("Inconsistent stereo projection kinds");
			ReapplyMappedStates(globals::d3d::context);
			return;
		}
	}
	if (axes[0] == ZAxis::kUnknown)
		return;
	uint32_t eyeIndex = 0;
	for (auto& viewData : eyes) {
		const auto axis = axes[eyeIndex];
		const auto& frustum = frusta[eyeIndex++];
		for (auto* matrix : { &viewData.projMat, &viewData.projMatrixUnjittered, &viewData.viewProjMat, &viewData.viewProjMatrixUnjittered })
			if (!AlreadyReversed(*matrix, axis))
				ReverseClipZ(*matrix, axis, frustum.fNear, frustum.fFar);
	}
	if (!g_reversalActive.exchange(true, std::memory_order_acq_rel)) {
		RefreshBoundDepthTarget();
		logger::info("ReverseZ: world-camera depth reversal activated");
	}
}

void ReverseZ::ReversePublishedProjection()
{
	// A reversal before the targets exist would put the standard depth targets behind a
	// reversed projection, which inverts every depth test and clear with nothing to match it.
	if (!activeThisBoot || !depthTargetsConverted || !g_reversalActive.load(std::memory_order_acquire))
		return;
	if (!IsConvertedDepthTarget(PublishedDepthStencilTarget()))
		return;

	std::array<RE::BSGraphics::ViewData*, kStereoEyeCount> eyes{};
	std::array<ZAxis, kStereoEyeCount> axes{};
	const auto eyeCount = PublishedEyeCount();
	for (uint32_t eye = 0; eye < eyeCount; ++eye) {
		eyes[eye] = PublishedViewData(eye);
		if (!eyes[eye]) {
			RejectRendering("Published scene camera unavailable");
			ReapplyMappedStates(globals::d3d::context);
			return;
		}
		axes[eye] = DetectZAxis(eyes[eye]->projMat);
		if ((axes[eye] == ZAxis::kUnknown) != (axes[0] == ZAxis::kUnknown)) {
			RejectRendering("Inconsistent published projection kinds");
			ReapplyMappedStates(globals::d3d::context);
			return;
		}
	}
	uint32_t eyeIndex = 0;
	for (auto* viewData : std::span{ eyes.data(), eyeCount }) {
		const auto axis = axes[eyeIndex++];
		if (axis == ZAxis::kUnknown)
			continue;
		for (auto* matrix : { &viewData->projMat, &viewData->projMatrixUnjittered, &viewData->viewProjMat, &viewData->viewProjMatrixUnjittered })
			if (!AlreadyReversed(*matrix, axis))
				ReverseClipZ(*matrix, axis);
	}
}

bool ReverseZ::ExpectPublishedReversal(const RE::NiCamera* a_camera, bool a_renderingCubemap) const
{
	if (!activeThisBoot || !depthTargetsConverted || !a_camera || !g_reversalActive.load(std::memory_order_acquire))
		return false;
	if (a_renderingCubemap)
		return false;
	if (a_camera == RE::Main::WorldRootCamera())
		return true;
	if (!IsConvertedDepthTarget(PublishedDepthStencilTarget()))
		return false;
	return !a_camera->GetRuntimeData2().viewFrustum.bOrtho;
}

bool ReverseZ::FixupMappedFrameBuffer(globals::FrameBuffer& buffer)
{
	if (activeThisBoot && g_reversalActive.load(std::memory_order_acquire) && g_projectionReversed) {
		static thread_local UploadedEyeInverseCache cache;
		FixupUploadedEye(FlatUploadedEye(buffer), cache, GetGeneration());
		return true;
	}
	return false;
}
bool ReverseZ::FixupMappedFrameBufferVR(globals::FrameBufferVR& buffer)
{
	if (!activeThisBoot || !g_reversalActive.load(std::memory_order_acquire) || !g_projectionReversed)
		return false;
	static thread_local std::array<UploadedEyeInverseCache, kStereoEyeCount> caches;
	const auto targetGeneration = GetGeneration();
	for (uint32_t eye = 0; eye < kStereoEyeCount; ++eye) FixupUploadedEye(VRUploadedEye(buffer, eye), caches[eye], targetGeneration);
	return true;
}

namespace
{
	struct BSGraphics_State_BuildCameraStateData
	{
		static void thunk(RE::BSGraphics::State* a_state, void* a_entry, RE::NiCamera* a_camera, char a_jitter)
		{
			func(a_state, a_entry, a_camera, a_jitter);
			globals::features::reverseZ.ApplyReverseProjection(a_entry, a_camera);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSGraphics_State_SetCameraData
	{
		static void thunk(RE::BSGraphics::State* a_state, const RE::NiCamera* a_camera, std::uint32_t a_flags)
		{
			const bool renderingCubemap = globals::state && (globals::state->permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections)) != 0;
			const bool expectReversed = globals::features::reverseZ.ExpectPublishedReversal(a_camera, renderingCubemap);
			SetProjectionReversed(expectReversed);
			func(a_state, a_camera, a_flags);
			if (expectReversed && !renderingCubemap)
				globals::features::reverseZ.ReversePublishedProjection();
			SetProjectionReversed(g_reversalActive.load(std::memory_order_relaxed) && PublishedProjectionIsReversed());
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Only the immediate context uses these mappings; immutable states survive depth-target changes.
	ID3D11DepthStencilState* ResolveRequestedDepthState()
	{
		if (!ShouldFlip())
			return g_requestedState.get();
		if (g_renderingRejected.load(std::memory_order_relaxed))
			return g_rejectedDepthState.get();
		if (!g_cachedReversedState)
			g_cachedReversedState = globals::features::reverseZ.GetReversedState(g_requestedState.get());
		return g_cachedReversedState;
	}

	ID3D11RasterizerState* ResolveRequestedRasterState()
	{
		if (!ShouldFlip())
			return g_requestedRasterState.get();
		if (!g_requestedRasterState || g_renderingRejected.load(std::memory_order_relaxed))
			return nullptr;
		if (!g_cachedReversedRasterState)
			g_cachedReversedRasterState = globals::features::reverseZ.GetReversedRasterizerState(g_requestedRasterState.get());
		return g_cachedReversedRasterState;
	}

	struct ID3D11DeviceContext_OMSetDepthStencilState
	{
		static void thunk(ID3D11DeviceContext* This, ID3D11DepthStencilState* pDepthStencilState, UINT StencilRef)
		{
			if (This == globals::d3d::context) {
				if (g_requestedState.get() != pDepthStencilState)
					g_cachedReversedState = nullptr;
				g_requestedState.copy_from(pDepthStencilState);
				g_requestedStencilRef = StencilRef;
				g_boundState = ResolveRequestedDepthState();
				func(This, g_boundState, StencilRef);
				return;
			}
			func(This, pDepthStencilState, StencilRef);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_RSSetState
	{
		static void thunk(ID3D11DeviceContext* This, ID3D11RasterizerState* pRasterizerState)
		{
			if (This == globals::d3d::context) {
				if (g_requestedRasterState.get() != pRasterizerState)
					g_cachedReversedRasterState = nullptr;
				g_requestedRasterState.copy_from(pRasterizerState);
				g_boundRasterState = ResolveRequestedRasterState();
				if (ShouldFlip() && g_renderingRejected.load(std::memory_order_relaxed)) {
					g_boundState = g_rejectedDepthState.get();
					ID3D11DeviceContext_OMSetDepthStencilState::func(This, g_boundState, g_requestedStencilRef);
				}
				func(This, g_boundRasterState);
				return;
			}
			func(This, pRasterizerState);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_RSSetViewports
	{
		static void thunk(ID3D11DeviceContext* This, UINT NumViewports, const D3D11_VIEWPORT* pViewports)
		{
			if (This != globals::d3d::context || NumViewports > D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE || (NumViewports && !pViewports)) {
				func(This, NumViewports, pViewports);
				return;
			}
			D3D11_VIEWPORT requested[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
			D3D11_VIEWPORT mapped[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
			const bool flip = ShouldFlip();
			g_nativeViewportCorrection = NumViewports == 1 ? ResolveNativeViewportCorrection(pViewports[0]) : std::nullopt;
			for (UINT i = 0; i < NumViewports; ++i) {
				requested[i] = pViewports[i];
				mapped[i] = MapViewportDepth(requested[i], flip);
			}
			std::memcpy(g_requestedViewports, requested, sizeof(D3D11_VIEWPORT) * NumViewports);
			std::memcpy(g_mappedViewports, mapped, sizeof(D3D11_VIEWPORT) * NumViewports);
			g_requestedViewportCount = NumViewports;
			func(This, NumViewports, mapped);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	void ReapplyMappedViewports(ID3D11DeviceContext* a_context, bool a_flip, bool a_reference = false)
	{
		if (g_requestedViewportCount == 0)
			return;
		bool changed = a_reference;
		for (UINT i = 0; i < g_requestedViewportCount; ++i) {
			const auto mapped = MapViewportDepth(g_requestedViewports[i], a_flip);
			changed |= std::memcmp(&mapped, &g_mappedViewports[i], sizeof(mapped)) != 0;
			g_mappedViewports[i] = mapped;
		}
		if (changed)
			ID3D11DeviceContext_RSSetViewports::func(a_context, g_requestedViewportCount, g_mappedViewports);
	}

	void ReapplyMappedStates(ID3D11DeviceContext* This)
	{
		const bool flip = ShouldFlip();
		const bool reference = CSX::Diagnostics::PerformanceCosts::ReferenceEnabled(CSX::Diagnostics::PerformanceCosts::Point::ReverseZBindings);
		auto* depthState = ResolveRequestedDepthState();
		auto* rasterState = ResolveRequestedRasterState();
		// Rasterizer conversion may reject rendering after depth resolution.
		if (flip && g_renderingRejected.load(std::memory_order_relaxed))
			depthState = g_rejectedDepthState.get();
		if (reference || g_boundState != depthState) {
			g_boundState = depthState;
			ID3D11DeviceContext_OMSetDepthStencilState::func(This, g_boundState, g_requestedStencilRef);
		}
		if (reference || g_boundRasterState != rasterState) {
			g_boundRasterState = rasterState;
			ID3D11DeviceContext_RSSetState::func(This, g_boundRasterState);
		}
		ReapplyMappedViewports(This, flip, reference);
	}

	struct OcclusionViewportScope
	{
		explicit OcclusionViewportScope(ID3D11DeviceContext* a_context) :
			context(a_context), previous(g_occlusionTesting), previousRange(g_activeOcclusionDepthRange)
		{
			if (!previous)
				g_activeOcclusionDepthRange = std::exchange(g_preparedOcclusionDepthRange, {});
			g_occlusionTesting = true;
			ReapplyMappedViewports(context, ShouldFlip());
		}
		OcclusionViewportScope(const OcclusionViewportScope&) = delete;
		OcclusionViewportScope& operator=(const OcclusionViewportScope&) = delete;
		~OcclusionViewportScope()
		{
			g_occlusionTesting = previous;
			g_activeOcclusionDepthRange = previousRange;
			ReapplyMappedViewports(context, ShouldFlip());
		}

		ID3D11DeviceContext* context;
		bool previous;
		OcclusionDepthRange previousRange;
	};

	bool IsNativeSceneDepthView(ID3D11DepthStencilView* a_view)
	{
		if (!a_view || !globals::game::renderer)
			return false;
		const auto& targets = globals::game::renderer->GetDepthStencilData().depthStencils;
		for (const auto index : kReverseTargets) {
			const auto& target = targets[index];
			for (size_t i = 0; i < std::size(target.views); ++i)
				if (a_view == REX::W32::AsReal(target.views[i]) || a_view == REX::W32::AsReal(target.readOnlyViews[i]))
					return true;
		}
		auto alias = std::find_if(g_sceneDepthAliases.begin(), g_sceneDepthAliases.end(),
			[a_view](const auto& entry) { return entry.view.get() == a_view; });
		if (alias == g_sceneDepthAliases.end()) {
			alias = g_sceneDepthAliases.begin() + g_nextSceneDepthAlias;
			g_nextSceneDepthAlias = (g_nextSceneDepthAlias + 1) % g_sceneDepthAliases.size();
			*alias = {};
			alias->view.copy_from(a_view);
			D3D11_DEPTH_STENCIL_VIEW_DESC desc{};
			a_view->GetDesc(&desc);
			if (desc.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D && desc.Texture2D.MipSlice == 0)
				a_view->GetResource(alias->resource.put());
		}
		if (alias->resource) {
			// Recheck live targets so a retained view cannot inherit ownership across recreation.
			for (const auto index : kReverseTargets)
				if (alias->resource.get() == REX::W32::AsReal(targets[index].texture))
					return true;
		}
		return false;
	}

	void UpdateBoundDepthTarget(ID3D11DeviceContext* This, ID3D11DepthStencilView* pDepthStencilView)
	{
		if (This != globals::d3d::context)
			return;
		// Custom passes can change the physical target without updating the engine's shadow state.
		const bool standardBound = globals::game::isVR && !g_isolatedContext &&
		                           !globals::features::reverseZ.IsActive() && IsNativeSceneDepthView(pDepthStencilView);
		const bool standardChanged = std::exchange(g_standardSceneDepthBound, standardBound) != standardBound;
		const bool reverseBound = globals::features::reverseZ.IsReverseDepthView(pDepthStencilView);
		if (reverseBound == g_reverseTargetBound) {
			if (standardChanged)
				ReapplyMappedViewports(This, ShouldFlip());
			return;
		}
		g_reverseTargetBound = reverseBound;
		ReapplyMappedStates(This);
		ReapplyNearPlaneShader(This);
	}

	void RefreshBoundDepthTarget()
	{
		if (auto* context = globals::d3d::context) {
			winrt::com_ptr<ID3D11DepthStencilView> depth;
			context->OMGetRenderTargets(0, nullptr, depth.put());
			UpdateBoundDepthTarget(context, depth.get());
		}
	}

	struct ID3D11DeviceContext_ClearDepthStencilView
	{
		static void thunk(ID3D11DeviceContext* This, ID3D11DepthStencilView* pDepthStencilView, UINT ClearFlags, FLOAT Depth, UINT8 Stencil)
		{
			// Converted targets also host standard-projection menu passes.
			if (This == globals::d3d::context && g_projectionReversed && (ClearFlags & D3D11_CLEAR_DEPTH) && globals::features::reverseZ.IsReverseDepthView(pDepthStencilView))
				Depth = 1.0f - Depth;
			func(This, pDepthStencilView, ClearFlags, Depth, Stencil);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	ID3D11RenderTargetView* g_lastClearedCubeFace = nullptr;

	ID3D11DepthStencilView* ResolveFaceDepth(ID3D11DeviceContext* This, ID3D11RenderTargetView* a_renderTarget, ID3D11DepthStencilView* a_depthView)
	{
		auto* resolved = globals::features::reverseZ.ResolveCubemapFaceDepthView(a_renderTarget, a_depthView);
		if (resolved == a_depthView) {
			if (a_renderTarget)
				g_lastClearedCubeFace = nullptr;
			return a_depthView;
		}
		if (a_renderTarget != g_lastClearedCubeFace) {
			g_lastClearedCubeFace = a_renderTarget;
			ID3D11DeviceContext_ClearDepthStencilView::func(This, resolved, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
		}
		return resolved;
	}

	struct ID3D11DeviceContext_OMSetRenderTargets
	{
		static void thunk(ID3D11DeviceContext* This, UINT NumViews, ID3D11RenderTargetView* const* ppRenderTargetViews, ID3D11DepthStencilView* pDepthStencilView)
		{
			if (This == globals::d3d::context && NumViews > 0 && ppRenderTargetViews)
				pDepthStencilView = ResolveFaceDepth(This, ppRenderTargetViews[0], pDepthStencilView);
			func(This, NumViews, ppRenderTargetViews, pDepthStencilView);
			UpdateBoundDepthTarget(This, pDepthStencilView);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews
	{
		static void thunk(ID3D11DeviceContext* This, UINT NumRTVs, ID3D11RenderTargetView* const* ppRenderTargetViews, ID3D11DepthStencilView* pDepthStencilView, UINT UAVStartSlot, UINT NumUAVs, ID3D11UnorderedAccessView* const* ppUnorderedAccessViews, const UINT* pUAVInitialCounts)
		{
			if (This == globals::d3d::context && NumRTVs != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL && NumRTVs > 0 && ppRenderTargetViews)
				pDepthStencilView = ResolveFaceDepth(This, ppRenderTargetViews[0], pDepthStencilView);
			func(This, NumRTVs, ppRenderTargetViews, pDepthStencilView, UAVStartSlot, NumUAVs, ppUnorderedAccessViews, pUAVInitialCounts);
			if (NumRTVs != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL)
				UpdateBoundDepthTarget(This, pDepthStencilView);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_OMGetDepthStencilState
	{
		static void thunk(ID3D11DeviceContext* This, ID3D11DepthStencilState** ppDepthStencilState, UINT* pStencilRef)
		{
			func(This, ppDepthStencilState, pStencilRef);
			if (This != globals::d3d::context || Util::IsAccessingPhysicalContextBindings() || !ppDepthStencilState || !*ppDepthStencilState)
				return;
			if (*ppDepthStencilState != g_boundState || g_requestedState.get() == g_boundState)
				return;
			if (g_requestedState)
				g_requestedState->AddRef();
			(*ppDepthStencilState)->Release();
			*ppDepthStencilState = g_requestedState.get();
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_RSGetState
	{
		static void thunk(ID3D11DeviceContext* This, ID3D11RasterizerState** ppRasterizerState)
		{
			func(This, ppRasterizerState);
			if (This != globals::d3d::context || Util::IsAccessingPhysicalContextBindings() || !ppRasterizerState)
				return;
			if (*ppRasterizerState != g_boundRasterState || !g_requestedRasterState || g_requestedRasterState.get() == g_boundRasterState)
				return;
			g_requestedRasterState->AddRef();
			if (*ppRasterizerState)
				(*ppRasterizerState)->Release();
			*ppRasterizerState = g_requestedRasterState.get();
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_RSGetViewports
	{
		static void thunk(ID3D11DeviceContext* This, UINT* pNumViewports, D3D11_VIEWPORT* pViewports)
		{
			const UINT capacity = pNumViewports ? *pNumViewports : 0;
			func(This, pNumViewports, pViewports);
			if (This != globals::d3d::context || Util::IsAccessingPhysicalContextBindings() || !pNumViewports || !pViewports)
				return;
			const UINT count = std::min({ *pNumViewports, capacity, UINT(D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE) });
			if (*pNumViewports == g_requestedViewportCount && std::memcmp(pViewports, g_mappedViewports, sizeof(D3D11_VIEWPORT) * count) == 0)
				std::memcpy(pViewports, g_requestedViewports, sizeof(D3D11_VIEWPORT) * count);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	thread_local bool t_inOccluderDownscale = false;
	ID3D11VertexShader* g_boundVertexShader = nullptr;
	Util::LazyShader<ID3D11VertexShader> g_hiddenAreaMeshVS;
	Util::LazyShader<ID3D11PixelShader> g_occluderDownscalePS;

	/// Tracks whether a pixel shader is bound and swaps the depth-copy pixel shader during the VR occluder downscale.
	struct ID3D11DeviceContext_PSSetShader
	{
		static void thunk(ID3D11DeviceContext* This, ID3D11PixelShader* pPixelShader, ID3D11ClassInstance* const* ppClassInstances, UINT NumClassInstances)
		{
			if (g_reversalActive.load(std::memory_order_acquire) && globals::features::reverseZ.IsActive() && t_inOccluderDownscale && pPixelShader && This == globals::d3d::context) {
				if (auto* replacement = g_occluderDownscalePS.get())
					pPixelShader = replacement;
			}
			func(This, pPixelShader, ppClassInstances, NumClassInstances);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSImagespaceShaderDepthBuffer4xDownscale_Render
	{
		static void thunk(void* imageSpaceShader, RE::BSTriShape* shape, RE::ImageSpaceEffectParam* param)
		{
			const bool previous = t_inOccluderDownscale;
			const SKSE::stl::scope_exit restore([&]() noexcept { t_inOccluderDownscale = previous; });
			t_inOccluderDownscale = true;
			func(imageSpaceShader, shape, param);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	constexpr std::array<uint32_t, 4> kOccluderBoxVSChecksum{ 0x1cdddbca, 0xd69271b6, 0xcfcb199a, 0xcc9674f9 };
	Depth::NativeVertexShaderRegistry g_nativeVertexShaders;
	Util::LazyShader<ID3D11VertexShader> g_occluderBoxVS;

	/// Records the engine's occlusion box vertex shader by its DXBC checksum so VSSetShader can swap it.
	struct ID3D11Device_CreateVertexShader
	{
		static HRESULT STDMETHODCALLTYPE thunk(ID3D11Device* This, const void* pShaderBytecode, SIZE_T BytecodeLength, ID3D11ClassLinkage* pClassLinkage, ID3D11VertexShader** ppVertexShader)
		{
			const HRESULT hr = func(This, pShaderBytecode, BytecodeLength, pClassLinkage, ppVertexShader);
			constexpr size_t kChecksumOffset = 4;
			if (This == globals::d3d::device && SUCCEEDED(hr) && ppVertexShader && *ppVertexShader && pShaderBytecode && BytecodeLength >= kChecksumOffset + sizeof(kOccluderBoxVSChecksum)) {
				std::array<uint32_t, 4> checksum;
				std::memcpy(checksum.data(), static_cast<const uint8_t*>(pShaderBytecode) + kChecksumOffset, sizeof(checksum));
				const bool occluder = checksum == kOccluderBoxVSChecksum;
				if (occluder || Depth::IsFixedNearPlaneVertexProgram(pShaderBytecode, BytecodeLength)) {
					g_nativeVertexShaders.Register(*ppVertexShader, occluder ? Depth::NativeVertexProgram::Occluder : Depth::NativeVertexProgram::NearPlane);
				}
			}
			return hr;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_VSSetShader
	{
		static void thunk(ID3D11DeviceContext* This, ID3D11VertexShader* pVertexShader, ID3D11ClassInstance* const* ppClassInstances, UINT NumClassInstances)
		{
			if (This == globals::d3d::context)
				g_boundVertexShader = pVertexShader;
			if (This == globals::d3d::context) {
				const bool active = g_reversalActive.load(std::memory_order_acquire) && globals::features::reverseZ.IsActive();
				const auto program = active ? g_nativeVertexShaders.Classify(pVertexShader) : Depth::NativeVertexProgram::Other;
				if (program == Depth::NativeVertexProgram::Occluder)
					pVertexShader = g_occluderBoxVS.get();
				const bool nearMask = active && pVertexShader &&
				                      (pVertexShader == g_hiddenAreaMeshVS.get() || program == Depth::NativeVertexProgram::NearPlane);
				if (nearMask && g_reverseTargetBound)
					pVertexShader = g_hiddenAreaMeshVS.get();
				if (nearMask != g_nearMaskBound) {
					g_nearMaskBound = nearMask;
					ReapplyMappedStates(This);
				}
			}
			func(This, pVertexShader, ppClassInstances, NumClassInstances);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	void ReapplyNearPlaneShader(ID3D11DeviceContext* context)
	{
		if (g_nearMaskBound && g_boundVertexShader)
			ID3D11DeviceContext_VSSetShader::func(context, g_reverseTargetBound ? g_hiddenAreaMeshVS.get() : g_boundVertexShader, nullptr, 0);
	}

	void ResetTrackedContextState(bool a_isolated = false)
	{
		// Clearing bindings cannot end an enclosing isolated pass.
		g_isolatedContext |= a_isolated;
		g_requestedState = nullptr;
		g_cachedReversedState = nullptr;
		g_boundState = nullptr;
		g_requestedStencilRef = 0;
		g_requestedRasterState = nullptr;
		g_cachedReversedRasterState = nullptr;
		g_boundRasterState = nullptr;
		g_requestedViewportCount = 0;
		g_nativeViewportCorrection.reset();
		g_reverseTargetBound = false;
		g_standardSceneDepthBound = false;
		g_nearMaskBound = false;
		g_lastClearedCubeFace = nullptr;
		g_boundVertexShader = nullptr;
		g_preparedOcclusionDepthRange = {};
		// Clearing pipeline bindings cannot end an enclosing native occlusion pass.
		if (a_isolated || !g_occlusionTesting) {
			g_activeOcclusionDepthRange = {};
			g_occlusionTesting = false;
		}
	}

	struct ReverseContextStateSnapshot
	{
		explicit ReverseContextStateSnapshot(ID3D11DeviceContext* a_context) noexcept : context(a_context)
		{
			vertexShader.copy_from(g_boundVertexShader);
			std::copy_n(g_requestedViewports, viewportCount, requestedViewports.begin());
			std::copy_n(g_mappedViewports, viewportCount, mappedViewports.begin());
			// Isolated overlay states have no scene-depth ownership.
			ResetTrackedContextState(true);
		}

		~ReverseContextStateSnapshot() noexcept
		{
			if (context != globals::d3d::context)
				return;
			g_requestedState = std::move(requestedState);
			g_cachedReversedState = cachedReversedState;
			g_boundState = boundState;
			g_requestedStencilRef = stencilRef;
			g_requestedRasterState = std::move(requestedRasterState);
			g_cachedReversedRasterState = cachedReversedRasterState;
			g_boundRasterState = boundRasterState;
			g_requestedViewportCount = viewportCount;
			g_isolatedContext = isolatedContext;
			g_nativeViewportCorrection = nativeViewportCorrection;
			std::copy_n(requestedViewports.begin(), viewportCount, g_requestedViewports);
			std::copy_n(mappedViewports.begin(), viewportCount, g_mappedViewports);
			g_reverseTargetBound = reverseTargetBound;
			g_standardSceneDepthBound = standardSceneDepthBound;
			g_projectionReversed = projectionReversed;
			g_nearMaskBound = nearMaskBound;
			g_lastClearedCubeFace = lastClearedCubeFace;
			g_boundVertexShader = vertexShader.get();
			g_preparedOcclusionDepthRange = preparedOcclusionDepthRange;
			g_activeOcclusionDepthRange = activeOcclusionDepthRange;
			g_occlusionTesting = occlusionTesting;
			if (g_renderingRejected.load(std::memory_order_relaxed) && reverseTargetBound)
				ReapplyMappedStates(context);
		}

		ID3D11DeviceContext* context;
		winrt::com_ptr<ID3D11DepthStencilState> requestedState = g_requestedState;
		ID3D11DepthStencilState* cachedReversedState = g_cachedReversedState;
		ID3D11DepthStencilState* boundState = g_boundState;
		UINT stencilRef = g_requestedStencilRef;
		winrt::com_ptr<ID3D11RasterizerState> requestedRasterState = g_requestedRasterState;
		ID3D11RasterizerState* cachedReversedRasterState = g_cachedReversedRasterState;
		ID3D11RasterizerState* boundRasterState = g_boundRasterState;
		UINT viewportCount = g_requestedViewportCount;
		bool isolatedContext = g_isolatedContext;
		std::optional<NativeViewportCorrection> nativeViewportCorrection = g_nativeViewportCorrection;
		std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> requestedViewports{}, mappedViewports{};
		bool reverseTargetBound = g_reverseTargetBound;
		bool standardSceneDepthBound = g_standardSceneDepthBound;
		bool projectionReversed = g_projectionReversed;
		bool nearMaskBound = g_nearMaskBound;
		ID3D11RenderTargetView* lastClearedCubeFace = g_lastClearedCubeFace;
		winrt::com_ptr<ID3D11VertexShader> vertexShader;
		OcclusionDepthRange preparedOcclusionDepthRange = g_preparedOcclusionDepthRange;
		OcclusionDepthRange activeOcclusionDepthRange = g_activeOcclusionDepthRange;
		bool occlusionTesting = g_occlusionTesting;
	};

	void CaptureReverseContextState(ID3D11DeviceContext* context, Util::DeviceContextStateSnapshot& snapshot) noexcept
	{
		if (!context || !globals::d3d::context)
			return;
		if (context != globals::d3d::context) {
			winrt::com_ptr<ID3D11DeviceContext> canonical;
			if (FAILED(context->QueryInterface(__uuidof(ID3D11DeviceContext), canonical.put_void())) || canonical.get() != globals::d3d::context)
				return;
		}
		snapshot.Emplace<ReverseContextStateSnapshot>(globals::d3d::context);
	}

	struct ID3D11DeviceContext_ClearState
	{
		static void thunk(ID3D11DeviceContext* context)
		{
			func(context);
			if (context != globals::d3d::context)
				return;
			ResetTrackedContextState();
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

void ReverseZ::InstallRuntimeHooks()
{
	LatchBootState();
	if (runtimeHooksInstalled || (!requestedThisBoot && !globals::game::isVR))
		return;
	// Frame-buffer observers must be ready before reversed depth targets are published.
	auto* context = globals::d3d::context;
	if (!context)
		return;
	context->OMGetDepthStencilState(g_requestedState.put(), &g_requestedStencilRef);
	g_boundState = g_requestedState.get();
	context->RSGetState(g_requestedRasterState.put());
	g_boundRasterState = g_requestedRasterState.get();
	g_requestedViewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
	context->RSGetViewports(&g_requestedViewportCount, g_requestedViewports);
	g_nativeViewportCorrection = g_requestedViewportCount == 1 ? ResolveNativeViewportCorrection(g_requestedViewports[0]) : std::nullopt;
	std::copy_n(g_requestedViewports, g_requestedViewportCount, g_mappedViewports);
	runtimeHooksInstalled = true;
	Util::captureDeviceContextState = CaptureReverseContextState;
	stl::detour_vfunc<44, ID3D11DeviceContext_RSSetViewports>(context);
	stl::detour_vfunc<95, ID3D11DeviceContext_RSGetViewports>(context);
	stl::detour_vfunc<110, ID3D11DeviceContext_ClearState>(context);
	stl::detour_vfunc<33, ID3D11DeviceContext_OMSetRenderTargets>(context);
	stl::detour_vfunc<34, ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews>(context);
	if (!requestedThisBoot) {
		RefreshBoundDepthTarget();
		logger::info("ReverseZ: installed standard-depth VR viewport layer correction");
		return;
	}

	stl::detour_vfunc<36, ID3D11DeviceContext_OMSetDepthStencilState>(context);
	stl::detour_vfunc<43, ID3D11DeviceContext_RSSetState>(context);
	stl::detour_vfunc<53, ID3D11DeviceContext_ClearDepthStencilView>(context);
	stl::detour_vfunc<92, ID3D11DeviceContext_OMGetDepthStencilState>(context);
	stl::detour_vfunc<94, ID3D11DeviceContext_RSGetState>(context);
	if (globals::game::isVR) {
		stl::detour_vfunc<9, ID3D11DeviceContext_PSSetShader>(context);
		stl::detour_vfunc<11, ID3D11DeviceContext_VSSetShader>(context);
		stl::detour_vfunc<12, ID3D11Device_CreateVertexShader>(globals::d3d::device);
		stl::write_vfunc<0x1, BSImagespaceShaderDepthBuffer4xDownscale_Render>(RE::VTABLE_BSImagespaceShaderDepthBuffer4xDownscale[3]);
	}

	logger::info("ReverseZ: installed depth-state, depth-clear and state read-back hooks");
}

namespace
{
	std::span<const float> NativeViewportDepthBiases()
	{
		static REL::Relocation<const float*> viewportDepthBiases{ REL::Offset(0x317EA28) };
		return { viewportDepthBiases.get(), 12 };
	}
}

void ReverseZ::PrepareOcclusionDepthRange()
{
	if (IsActive() && globals::game::isVR) {
		// Bounds carry no material IDs, so cover all twelve native world viewport-bias modes.
		CaptureOcclusionDepthRange(NativeViewportDepthBiases());
	}
}

void ReverseZ::RenderOcclusionBounds(RE::BSImagespaceShader* a_shader, uint32_t a_param,
	void (*a_render)(RE::BSImagespaceShader*, uint32_t))
{
	if (!IsActive() || !g_reversalActive.load(std::memory_order_acquire)) {
		a_render(a_shader, a_param);
		return;
	}
	const OcclusionViewportScope viewport(globals::d3d::context);
	a_render(a_shader, a_param);
}

bool ReverseZ::PrepareNativeShaders()
{
	if (!globals::game::isVR)
		return true;
	const std::vector<std::pair<const char*, const char*>> defines{ { "REVERSE_Z", "1" } };
	return g_occluderDownscalePS.Get(L"Data/Shaders/ReverseZ/OccluderDepthDownscalePS.hlsl", defines, "ps_5_0") &&
	       g_occluderBoxVS.Get(L"Data/Shaders/ReverseZ/OccluderBoxVS.hlsl", defines, "vs_5_0") &&
	       g_hiddenAreaMeshVS.Get(L"Data/Shaders/ReverseZ/HiddenAreaMeshVS.hlsl", defines, "vs_5_0");
}

void ReverseZ::PostPostLoad()
{
	LatchBootState();
	if (!requestedThisBoot)
		return;
	stl::detour_thunk<BSGraphics_State_BuildCameraStateData>(REL::RelocationID(75711, 77520));
	stl::detour_thunk<BSGraphics_State_SetCameraData>(REL::RelocationID(75694, 77503));
	cameraHooksInstalled = true;
	logger::info("ReverseZ: installed camera state build and publish hooks");
}

#undef I18N_KEY_PREFIX
