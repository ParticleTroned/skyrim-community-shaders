#include "VRDepthCullingTemporal.h"
#include "Diagnostics/CullingDetail.h"
#include "Features/RenderDoc.h"
#include "GpuPass.h"
#include "Profiler.h"

#include "Features/ReverseZ.h"
#include "Globals.h"
#include "State.h"
#include "Utils/D3D.h"
#include "VRDepthCullingSubmissionPolicy.h"
#include "VRDepthCullingTemporalPolicy.h"
#include "VRDepthCullingVisibilityHistory.h"

#include "RE/M/MapMenu.h"
#include "RE/M/MenuOpenCloseEvent.h"
#include "RE/N/NiCamera.h"
#include "RE/N/NiPoint3.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <utility>

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Globals.h"
#	include "Profiler.h"

#	include <chrono>
#endif

namespace VRDepthCullingTemporal
{
	namespace
	{
		using namespace VRDepthCullingTemporalPolicy;
		namespace SubmissionPolicy = VRDepthCullingSubmissionPolicy;
		using SubmissionPolicy::Reason;
		inline constexpr std::size_t kObjectCountOffset = 0xB0;
		inline constexpr std::size_t kTransformsOffset = 0xB8;
		inline constexpr std::size_t kResultSelectorOffset = 0xC0;
		inline constexpr std::size_t kResultsOffset = 0xD0;

		struct ProducerPose
		{
			RE::NiMatrix3 rotation{};
			RE::NiPoint3 translation{};
			bool valid = false;
		};

		struct DepthEvidence
		{
			std::array<SubmissionPolicy::Eye, 2> eyes{};
			std::array<SubmissionPolicy::Frustum, 2> readbackFrusta{};
			SubmissionPolicy::Scene scene{};
			std::uint64_t resourceGeneration = 0;
			std::uint32_t frame = 0;
			std::uint32_t sourceWidth = 0, sourceHeight = 0;
			float activeWidth = 0, activeHeight = 0;
			std::uintptr_t sourceView = 0, reducedTarget = 0, camera = 0;
			SubmissionPolicy::DepthConvention convention = SubmissionPolicy::DepthConvention::Standard;
			Reason reason = Reason::MissingDepth;
		};

		struct DepthResourceCache
		{
			winrt::com_ptr<ID3D11ShaderResourceView> source;
			winrt::com_ptr<ID3D11Texture2D> reduced;
			std::uint64_t generation = 0;
			D3D11_TEXTURE2D_DESC sourceDesc{}, reducedDesc{};
			bool valid = false;
		};

		struct MotionDelta
		{
			double rotationCosine = -1.0;
			float translationSquared = 0.0f;
		};

		// These hooks execute in order on the render-depth thread.
		ProducerPose g_producerPose{};
		DepthEvidence g_preparedDepth{}, g_producerDepth{};
		DepthResourceCache g_depthResources{};
		SubmissionPolicy::Handoff g_handoff{};
		NativeVisibilityHistory g_visibilityHistory{};
		SubmissionPolicy::ReadbackProjection g_pendingReadbackProjection{};
		bool g_depthPrepared = false;
		std::atomic_bool g_installed{ false };
		std::atomic_bool g_cullingEnabled{ false };
		std::atomic_uint64_t g_cullingEpoch{ 1 };
		std::atomic_uint64_t g_producerPoseEpoch{ 0 };
		std::atomic<Mode> g_mode{ Mode::Balanced };
		std::atomic_uint64_t g_policyEpoch{ 2 };
#ifdef DEVBENCH_BRIDGE_ENABLED
		VRDepthCullingTelemetryPolicy::WriterGate g_telemetryGate;
		std::atomic_uint64_t g_recoveryChecks{ 0 }, g_coherentEarlyExits{ 0 };
		std::atomic_uint64_t g_submissionValidationCalls{ 0 }, g_depthEvidenceValidationCalls{ 0 };
		std::atomic_uint64_t g_maximumPromotedPerReadback{ 0 };
		std::atomic_uint64_t g_envelopeMisses{ 0 };
		std::atomic_uint64_t g_recoveryAttempts{ 0 };
		std::atomic_uint64_t g_objectsInspected{ 0 };
		std::atomic_uint64_t g_invalidTransforms{ 0 };
		std::atomic_uint64_t g_invalidMotionEnvelopes{ 0 };
		std::atomic_uint64_t g_frustumTests{ 0 };
		std::atomic_uint64_t g_totalEligible{ 0 };
		std::atomic_uint64_t g_totalPromoted{ 0 };
		std::atomic_uint64_t g_motionExpansions{ 0 }, g_budgetSaturated{ 0 }, g_eligibleUnpromoted{ 0 };
		std::atomic_uint64_t g_directEligible{ 0 }, g_expandedEligible{ 0 }, g_transitionPromoted{ 0 };
		std::array<std::atomic_uint64_t, static_cast<std::size_t>(Reason::Count)> g_submissionReasons{};
		std::atomic_uint32_t g_lastProducerAge{ 0 };
		std::atomic_bool g_lastProducerAgeKnown{ false };
		std::atomic<Reason> g_lastSubmissionReason{ Reason::MissingProducer };
		std::atomic_uint64_t g_totalDurationNanoseconds{ 0 };
		std::atomic_uint64_t g_maximumDurationNanoseconds{ 0 };
		std::array<std::atomic_uint64_t, Status::DurationBinCount> g_durationHistogram{};
		std::atomic_uint32_t g_lastObjectCount{ 0 };
		std::atomic_uint32_t g_lastEligibleCount{ 0 };
		std::atomic_uint32_t g_lastPromotedCount{ 0 };
		std::atomic_bool g_visibilityHistoryAvailable{ false };
		std::atomic_uint64_t g_visibilityHistoryRetained{ 0 }, g_visibilityHistoryCapacityMisses{ 0 };
		std::atomic_uint32_t g_visibilityHistoryEntries{ 0 }, g_lastVisibilityHistoryRetained{ 0 };

		void ClearLastRecoveryStatus()
		{
			if (!CSX::ProfilerRecording::CullingDetail::Enabled())
				return;
			g_lastObjectCount.store(0, std::memory_order_relaxed);
			g_lastEligibleCount.store(0, std::memory_order_relaxed);
			g_lastPromotedCount.store(0, std::memory_order_relaxed);
		}

		void UpdateMaximum(std::atomic_uint64_t& a_target, std::uint64_t a_value)
		{
			auto current = a_target.load(std::memory_order_relaxed);
			while (current < a_value &&
				   !a_target.compare_exchange_weak(
					   current, a_value, std::memory_order_relaxed, std::memory_order_relaxed)) {}
		}

		struct RecoveryTelemetryScope
		{
			explicit RecoveryTelemetryScope(const VRDepthCullingTelemetryPolicy::WriterScope& a_writer)
			{
				if (!a_writer.IsActive())
					return;
				active = true;
				started = std::chrono::steady_clock::now();
			}
			RecoveryTelemetryScope(const RecoveryTelemetryScope&) = delete;
			RecoveryTelemetryScope& operator=(const RecoveryTelemetryScope&) = delete;

			~RecoveryTelemetryScope()
			{
				if (!active)
					return;
				const auto elapsed = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
					std::chrono::steady_clock::now() - started)
						.count());
				g_envelopeMisses.fetch_add(coherenceMisses, std::memory_order_relaxed);
				g_recoveryAttempts.fetch_add(recoveryAttempts, std::memory_order_relaxed);
				g_objectsInspected.fetch_add(objectsInspected, std::memory_order_relaxed);
				g_invalidTransforms.fetch_add(invalidTransforms, std::memory_order_relaxed);
				g_invalidMotionEnvelopes.fetch_add(invalidMotionEnvelopes, std::memory_order_relaxed);
				g_frustumTests.fetch_add(frustumTests, std::memory_order_relaxed);
				g_totalEligible.fetch_add(eligible, std::memory_order_relaxed);
				g_totalPromoted.fetch_add(promoted, std::memory_order_relaxed);
				g_motionExpansions.fetch_add(motionExpansions, std::memory_order_relaxed);
				g_budgetSaturated.fetch_add(eligible > kBalancedPromotionBudget, std::memory_order_relaxed);
				g_eligibleUnpromoted.fetch_add(eligible - promoted, std::memory_order_relaxed);
				g_directEligible.fetch_add(directEligible, std::memory_order_relaxed);
				g_expandedEligible.fetch_add(eligible - directEligible, std::memory_order_relaxed);
				g_totalDurationNanoseconds.fetch_add(elapsed, std::memory_order_relaxed);
				UpdateMaximum(g_maximumDurationNanoseconds, elapsed);
				g_durationHistogram[VRDepthCullingTelemetryPolicy::DurationBin(elapsed)].fetch_add(1, std::memory_order_relaxed);
			}

			bool active = false;
			std::chrono::steady_clock::time_point started{};
			std::uint64_t coherenceMisses = 1;
			std::uint64_t recoveryAttempts = 0;
			std::uint64_t objectsInspected = 0;
			std::uint64_t invalidTransforms = 0;
			std::uint64_t invalidMotionEnvelopes = 0;
			std::uint64_t frustumTests = 0;
			std::uint64_t eligible = 0;
			std::uint64_t promoted = 0;
			std::uint64_t motionExpansions = 0;
			std::uint64_t directEligible = 0;
		};

		void RecordSubmission(const VRDepthCullingTelemetryPolicy::WriterScope& a_writer,
			Reason a_reason, const SubmissionPolicy::Submission& a_stamp, std::uint32_t a_promoted = 0)
		{
			if (!a_writer.IsActive())
				return;
			const bool ageKnown = a_stamp.produced && a_stamp.frameKnown && globals::state;
			const auto age = ageKnown ? SubmissionPolicy::Age(a_stamp.frame, globals::state->frameCount) : 0;
			g_submissionReasons[static_cast<std::size_t>(a_reason)].fetch_add(1, std::memory_order_relaxed);
			g_lastSubmissionReason.store(a_reason, std::memory_order_relaxed);
			g_lastProducerAge.store(age, std::memory_order_relaxed);
			g_lastProducerAgeKnown.store(ageKnown, std::memory_order_relaxed);
			g_transitionPromoted.fetch_add(a_promoted, std::memory_order_relaxed);
		}
#endif

		inline constexpr std::size_t kMapSuppressionOffset = 0xC8;

		void InvalidateProducerEpoch()
		{
			g_cullingEpoch.fetch_add(1, std::memory_order_acq_rel);
			g_producerPoseEpoch.store(0, std::memory_order_release);
		}

		bool IsBalancedRecoveryActive(std::uint64_t a_cullingEpoch, std::uint64_t a_policyEpoch)
		{
			return (a_policyEpoch & 1u) == 0 &&
			       g_cullingEnabled.load(std::memory_order_acquire) &&
			       g_mode.load(std::memory_order_acquire) == Mode::Balanced &&
			       g_cullingEpoch.load(std::memory_order_acquire) == a_cullingEpoch &&
			       g_policyEpoch.load(std::memory_order_acquire) == a_policyEpoch;
		}

		class MapMenuEvents final : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
		{
		public:
			explicit MapMenuEvents(std::byte** a_cullerSlot) : cullerSlot(a_cullerSlot) {}

			RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
			{
				if (a_event && a_event->menuName == RE::MapMenu::MENU_NAME) {
					InvalidateProducerEpoch();
					// Map suppression is separate from the location's global culling enablement.
					if (!a_event->opening) {
						if (auto* culler = *cullerSlot)
							culler[kMapSuppressionOffset] = std::byte{ 0 };
					}
				}
				return RE::BSEventNotifyControl::kContinue;
			}

		private:
			std::byte** const cullerSlot;
		};

		template <class T>
		T ReadCullerField(const std::byte* a_culler, std::size_t a_offset)
		{
			static_assert(std::is_trivially_copyable_v<T>);
			T value{};
			std::memcpy(&value, a_culler + a_offset, sizeof(value));
			return value;
		}

		SubmissionPolicy::Batch ReadBatch(void* a_culler)
		{
			if (!a_culler)
				return {};
			const auto* bytes = static_cast<const std::byte*>(a_culler);
			const auto selector = ReadCullerField<std::uint32_t>(bytes, kResultSelectorOffset);
			return {
				.culler = reinterpret_cast<std::uintptr_t>(a_culler),
				.transforms = ReadCullerField<std::uintptr_t>(bytes, kTransformsOffset),
				.results = selector <= 1 ? ReadCullerField<std::uintptr_t>(bytes, kResultsOffset + selector * sizeof(void*)) : 0,
				.count = ReadCullerField<std::uint32_t>(bytes, kObjectCountOffset),
				.selector = selector
			};
		}

		bool ReadDiagnosticBatch(void* culler, SubmissionPolicy::Batch& batch, bool& uploaded) noexcept
		{
			__try {
				batch = ReadBatch(culler);
				uploaded = culler && ReadCullerField<bool>(static_cast<const std::byte*>(culler), 0xC9);
				return true;
			} __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
				return false;
			}
		}

		bool ReadDiagnosticItem(const SubmissionPolicy::Batch& batch, std::uint32_t index, std::uint32_t& result, OBBTransform* transform) noexcept
		{
			__try {
				result = reinterpret_cast<const std::uint32_t*>(batch.results)[index];
				if (transform)
					*transform = reinterpret_cast<const OBBTransform*>(batch.transforms)[index];
				return true;
			} __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
				return false;
			}
		}

		// Extra result scans and formatted markers belong exclusively to an active profiler capture.
		__declspec(noinline) void RecordNativeCulling(void* culler, CSX::ProfilerRecording::CullingDetail::NativeStage stage,
			bool readable = true, const SubmissionPolicy::Submission& submission = {}) noexcept
		{
			namespace Detail = CSX::ProfilerRecording::CullingDetail;
			if (!globals::state)
				return;
			auto* frame = Detail::Current(globals::state->frameCount);
			if (!frame)
				return;
			Profiler::ScopedCpuPass timing(globals::profiler, "VR::CullingDiagnostics");
			if (frame->nativeCount == frame->native.size()) {
				++frame->nativeOmitted;
				return;
			}
			Detail::NativeBatch observed;
			observed.stage = stage;
			observed.capacity = VRDepthCullingCapacity::GetEffectiveCapacity();
			observed.balanced = g_mode.load(std::memory_order_relaxed) == Mode::Balanced;
			observed.sequence = submission.sequence;
			observed.producerFrame = submission.frame;
			SubmissionPolicy::Batch batch;
			const bool batchReadable = ReadDiagnosticBatch(culler, batch, observed.uploaded);
			observed.producerKnown = batchReadable && submission.produced && submission.frameKnown && submission.batch == batch;
			observed.culler = batch.culler;
			observed.results = batch.results;
			observed.transforms = batch.transforms;
			observed.count = batch.count;
			observed.selector = batch.selector;
			observed.valid = readable && batchReadable && batch.culler && batch.selector <= 1 && batch.count <= kMaximumObjects &&
			                 (!batch.count || (batch.results && batch.transforms)) && (!observed.capacity || batch.count <= observed.capacity);
			try {
				const auto* renderDoc = RenderDoc::GetSingleton();
				const bool markers = globals::state->PerfMarkersConsumed() && renderDoc && renderDoc->IsFrameCapturing();
				if (observed.valid && stage != Detail::NativeStage::Submitted) {
					for (std::uint32_t index = 0; index < batch.count; ++index) {
						std::uint32_t value{};
						OBBTransform transform;
						if (!ReadDiagnosticItem(batch, index, value, markers ? &transform : nullptr)) {
							observed.valid = false;
							break;
						}
						value ? ++observed.visible : ++observed.hidden;
						if (markers) {
							const auto& m = transform.entry;
							globals::state->SetPerfMarker("NativeCulling frame={} culler={:x} results={:x} stage={} selector={} index={} result={} obb=[{},{},{},{};{},{},{},{};{},{},{},{};{},{},{},{}]",
								frame->frame, batch.culler, batch.results, Detail::StageName(stage), batch.selector, index, value,
								m[0][0], m[0][1], m[0][2], m[0][3], m[1][0], m[1][1], m[1][2], m[1][3],
								m[2][0], m[2][1], m[2][2], m[2][3], m[3][0], m[3][1], m[3][2], m[3][3]);
						}
					}
				}
				if (markers)
					globals::state->SetPerfMarker("NativeCulling summary frame={} stage={} count={} capacity={} valid={} hidden={} visible={} sequence={} producerKnown={} producerFrame={} balanced={} uploaded={}",
						frame->frame, Detail::StageName(stage), observed.count, observed.capacity, observed.valid, observed.hidden, observed.visible,
						observed.sequence, observed.producerKnown, observed.producerFrame, observed.balanced, observed.uploaded);
			} catch (const std::exception& error) {
				observed.valid = false;
				logger::warn("Native culling diagnostic unavailable: {}", error.what());
			}
			Detail::RecordNative(*frame, observed);
		}

		bool CaptureEyes(RE::NiCamera* a_camera, DepthEvidence& a_evidence)
		{
			if (!a_camera || !globals::game::graphicsState)
				return false;
			using FindCamera = const std::byte* (*)(RE::BSGraphics::State*, RE::NiCamera*, bool);
			static REL::Relocation<FindCamera> findCamera{ REL::Offset(0xDD1AD0) };
			const auto* cache = findCamera(globals::game::graphicsState, a_camera, false);
			// VR's cache has BSTArray members; the ALL-runtime convenience layout does not.
			if (!cache || ReadCullerField<std::uint32_t>(cache, 0x6C) != 2 ||
				ReadCullerField<std::uint32_t>(cache, 0x18) != 2 || ReadCullerField<std::uint32_t>(cache, 0x30) != 2)
				return false;
			const auto* views = ReadCullerField<const RE::BSGraphics::ViewData*>(cache, 0x08);
			const auto* positions = ReadCullerField<const RE::NiPoint3*>(cache, 0x20);
			if (!views || !positions)
				return false;
			for (std::size_t eye = 0; eye < a_evidence.eyes.size(); ++eye) {
				auto& output = a_evidence.eyes[eye];
				std::memcpy(output.view.data(), &views[eye].viewMat, sizeof(output.view));
				std::memcpy(output.projection.data(), &views[eye].projMatrixUnjittered, sizeof(output.projection));
				std::memcpy(output.viewProjection.data(), &views[eye].viewProjMat, sizeof(output.viewProjection));
				std::memcpy(output.position.data(), &positions[eye], sizeof(output.position));
				std::memcpy(output.viewport.data(), views[eye].viewPort, sizeof(output.viewport));
				std::memcpy(output.depthRange.data(), &views[eye].viewDepthRange, sizeof(output.depthRange));
				if (!SubmissionPolicy::IsValid(output))
					return false;
			}
			return true;
		}

		SubmissionPolicy::ReadbackProjection CaptureReadbackProjection(std::uint64_t a_cullingEpoch, std::uint64_t a_policyEpoch)
		{
			auto* camera = RE::Main::WorldRootCamera();
			if (!camera)
				return {};
			SubmissionPolicy::ReadbackProjection projection{ {}, reinterpret_cast<std::uintptr_t>(camera), a_cullingEpoch, a_policyEpoch };
			const auto& cameraFrusta = camera->GetVRRuntimeData().eyeFrustums;
			if (cameraFrusta.size() != projection.frusta.size() || !cameraFrusta.data())
				return {};
			const auto* frusta = cameraFrusta.data();
			for (std::size_t eye = 0; eye < projection.frusta.size(); ++eye) {
				const auto& native = frusta[eye];
				projection.frusta[eye] = { { native.fLeft, native.fRight, native.fTop, native.fBottom, native.fNear, native.fFar }, native.bOrtho };
			}
			return projection;
		}

		SubmissionPolicy::Scene CaptureScene()
		{
			const auto* tes = globals::game::tes;
			if (!tes)
				return {};
			return { reinterpret_cast<std::uintptr_t>(tes->interiorCell),
				tes->interiorCell ? 0 : reinterpret_cast<std::uintptr_t>(tes->GetRuntimeData2().worldSpace) };
		}

		bool CaptureActiveDepthExtent(std::uint32_t a_sourceWidth, std::uint32_t a_sourceHeight, float& a_width, float& a_height)
		{
			auto* graphics = globals::game::graphicsState;
			if (!graphics)
				return false;
			const auto& dynamic = graphics->GetRuntimeData();
			const float widthRatio = dynamic.dynamicResolutionLock ? 1 : dynamic.dynamicResolutionWidthRatio;
			const float heightRatio = dynamic.dynamicResolutionLock ? 1 : dynamic.dynamicResolutionHeightRatio;
			if (!std::isfinite(widthRatio) || !std::isfinite(heightRatio) || widthRatio <= 0 || widthRatio > 1 || heightRatio <= 0 || heightRatio > 1)
				return false;
			a_width = a_sourceWidth * widthRatio;
			a_height = a_sourceHeight * heightRatio;
			return SubmissionPolicy::IsSupportedStereoLayout(a_sourceWidth, a_sourceHeight, a_width, a_height);
		}

		void CaptureDepthEvidence(DepthEvidence& a_evidence)
		{
			a_evidence = {};
			if (!g_cullingEnabled.load(std::memory_order_acquire) || g_mode.load(std::memory_order_acquire) != Mode::Balanced)
				return;
			auto* renderer = globals::game::renderer;
			auto* graphics = globals::game::graphicsState;
			if (!renderer || !graphics || !globals::state)
				return;
			const auto generation = globals::state->GetRenderTargetResourcePublicationGeneration();
			if (!generation || generation != globals::state->GetCompletedRenderTargetResourcePublicationGeneration())
				return;
			auto& targets = renderer->GetDepthStencilData().depthStencils;
			auto* source = REX::W32::AsReal(targets[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY].depthSRV);
			auto* reduced = REX::W32::AsReal(targets[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN_DOWNSAMPLE].texture);
			auto& cache = g_depthResources;
			if (cache.generation != generation || cache.source.get() != source || cache.reduced.get() != reduced) {
				cache = {};
				cache.generation = generation;
				cache.source.copy_from(source);
				cache.reduced.copy_from(reduced);
				D3D11_SHADER_RESOURCE_VIEW_DESC view{};
				if (source && reduced && Util::GetTexture2DDesc(source, cache.sourceDesc)) {
					source->GetDesc(&view);
					reduced->GetDesc(&cache.reducedDesc);
					cache.valid = cache.sourceDesc.Width > 1 && cache.sourceDesc.Height > 0 && cache.sourceDesc.Width % 2 == 0 &&
					              cache.sourceDesc.ArraySize == 1 && cache.sourceDesc.SampleDesc.Count == 1 &&
					              view.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D && view.Texture2D.MostDetailedMip == 0 &&
					              (view.Format == DXGI_FORMAT_R32_FLOAT || view.Format == DXGI_FORMAT_R24_UNORM_X8_TYPELESS || view.Format == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS) &&
					              SubmissionPolicy::IsSupportedRasterExtent(cache.reducedDesc.Width, cache.reducedDesc.Height) &&
					              cache.reducedDesc.ArraySize == 1 && cache.reducedDesc.SampleDesc.Count == 1;
				}
			}
			if (!cache.valid)
				return;
			if (globals::features::reverseZ.IsActive() &&
				(!globals::features::reverseZ.IsConvertedDepthTarget(RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY) ||
					!globals::features::reverseZ.IsConvertedDepthTarget(RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN_DOWNSAMPLE) ||
					cache.sourceDesc.Format != DXGI_FORMAT_R32G8X24_TYPELESS || cache.reducedDesc.Format != DXGI_FORMAT_R32G8X24_TYPELESS))
				return;
			auto& evidence = a_evidence;
			evidence.frame = globals::state->frameCount;
			evidence.resourceGeneration = generation;
			evidence.convention = globals::features::reverseZ.GetConvention();
			evidence.sourceView = reinterpret_cast<std::uintptr_t>(source);
			evidence.reducedTarget = reinterpret_cast<std::uintptr_t>(reduced);
			evidence.sourceWidth = cache.sourceDesc.Width;
			evidence.sourceHeight = cache.sourceDesc.Height;
			if (!CaptureActiveDepthExtent(evidence.sourceWidth, evidence.sourceHeight, evidence.activeWidth, evidence.activeHeight)) {
				evidence.reason = Reason::LayoutChanged;
				return;
			}
			evidence.scene = CaptureScene();
			if (!SubmissionPolicy::IsValid(evidence.scene)) {
				evidence.reason = Reason::InvalidView;
				return;
			}
			auto* camera = RE::Main::WorldRootCamera();
			evidence.camera = reinterpret_cast<std::uintptr_t>(camera);
			evidence.reason = CaptureEyes(camera, evidence) ? Reason::None : Reason::InvalidView;
		}

		bool IsDepthPreparationCurrent()
		{
			if (!globals::state || !globals::game::renderer || g_preparedDepth.frame != globals::state->frameCount ||
				g_preparedDepth.resourceGeneration != globals::state->GetRenderTargetResourcePublicationGeneration() ||
				g_preparedDepth.resourceGeneration != globals::state->GetCompletedRenderTargetResourcePublicationGeneration())
				return false;
			const auto& targets = globals::game::renderer->GetDepthStencilData().depthStencils;
			return g_preparedDepth.sourceView == reinterpret_cast<std::uintptr_t>(targets[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY].depthSRV) &&
			       g_preparedDepth.reducedTarget == reinterpret_cast<std::uintptr_t>(targets[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN_DOWNSAMPLE].texture);
		}

		bool TryCalculateMotionDelta(const RE::NiTransform& a_currentView, MotionDelta& a_delta)
		{
			if (!g_producerPose.valid)
				return false;

			double relativeRotationTrace = 0.0;
			for (std::size_t row = 0; row < 3; ++row) {
				for (std::size_t column = 0; column < 3; ++column) {
					relativeRotationTrace += static_cast<double>(g_producerPose.rotation.entry[row][column]) *
					                         static_cast<double>(a_currentView.rotate.entry[row][column]);
				}
			}
			if (!std::isfinite(relativeRotationTrace))
				return false;
			a_delta.rotationCosine = std::clamp((relativeRotationTrace - 1.0) * 0.5, -1.0, 1.0);
			const auto translationDelta = a_currentView.translate - g_producerPose.translation;
			a_delta.translationSquared = translationDelta.SqrLength();
			return std::isfinite(a_delta.rotationCosine) && std::isfinite(a_delta.translationSquared) &&
			       a_delta.translationSquared >= 0.0f;
		}

		void CaptureProducerPose(std::uint64_t a_cullingEpoch)
		{
			g_producerPose.valid = false;
			if (!g_cullingEnabled.load(std::memory_order_acquire) ||
				g_mode.load(std::memory_order_acquire) == Mode::Legacy) {
				return;
			}

			const auto* camera = RE::Main::WorldRootCamera();
			if (camera) {
				g_producerPose.rotation = camera->world.rotate;
				g_producerPose.translation = camera->world.translate;
				g_producerPose.valid = true;
			}
			if (g_cullingEnabled.load(std::memory_order_acquire) &&
				g_cullingEpoch.load(std::memory_order_acquire) == a_cullingEpoch) {
				g_producerPoseEpoch.store(a_cullingEpoch, std::memory_order_release);
			}
		}

		void RecoverHighRiskObjects(const SubmissionPolicy::Batch& a_batch, const SubmissionPolicy::Handoff::Consumed& a_consumed,
			const SubmissionPolicy::ReadbackProjection& a_currentProjection)
		{
#ifdef DEVBENCH_BRIDGE_ENABLED
			CS_PROFILE_CPU_SCOPE("VR::DepthCullingRecovery");
#endif
			if (!g_cullingEnabled.load(std::memory_order_acquire) ||
				g_mode.load(std::memory_order_acquire) != Mode::Balanced) {
				return;
			}
#ifdef DEVBENCH_BRIDGE_ENABLED
			const VRDepthCullingTelemetryPolicy::WriterScope telemetryWriter(g_telemetryGate, CSX::ProfilerRecording::CullingDetail::Enabled());
			const bool diagnosticsActive = telemetryWriter.IsActive();
			bool coherentEarlyExit = false, submissionValidated = false, depthValidated = false;
			std::uint64_t observedPromotions = 0;
			// Keep all stages of this readback on the same side of a telemetry reset.
			const SKSE::stl::scope_exit publishDiagnostics([&] {
				if (!diagnosticsActive)
					return;
				g_recoveryChecks.fetch_add(1, std::memory_order_relaxed);
				g_coherentEarlyExits.fetch_add(coherentEarlyExit, std::memory_order_relaxed);
				g_submissionValidationCalls.fetch_add(submissionValidated, std::memory_order_relaxed);
				g_depthEvidenceValidationCalls.fetch_add(depthValidated, std::memory_order_relaxed);
				UpdateMaximum(g_maximumPromotedPerReadback, observedPromotions);
			});
#endif
			const auto cullingEpoch = g_cullingEpoch.load(std::memory_order_acquire);
			const auto policyEpoch = g_policyEpoch.load(std::memory_order_acquire);
			if ((policyEpoch & 1u) != 0)
				return;
			auto* camera = RE::Main::WorldRootCamera();
			const auto& stamp = a_consumed.stamp;
			if (g_producerPoseEpoch.load(std::memory_order_acquire) != cullingEpoch) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				RecordSubmission(telemetryWriter, Reason::EpochMismatch, stamp);
#endif
				return;
			}

			MotionDelta motion{};
			if (!camera || !TryCalculateMotionDelta(camera->world, motion)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				RecordSubmission(telemetryWriter, Reason::InvalidView, stamp);
#endif
				return;
			}
			// Native-positive grace is separate; coherent poses need no speculative discovery.
			if (IsViewCoherent(true, motion.rotationCosine, motion.translationSquared)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				coherentEarlyExit = true;
#endif
				return;
			}
#ifdef DEVBENCH_BRIDGE_ENABLED
			submissionValidated = true;
#endif
			auto reason = SubmissionPolicy::Match(stamp, a_batch, a_consumed.sequence, cullingEpoch, policyEpoch);
			if (reason != Reason::None) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				RecordSubmission(telemetryWriter, reason, stamp);
#endif
				return;
			}
			reason = g_producerDepth.reason;
			if (reason == Reason::None && g_producerDepth.camera != reinterpret_cast<std::uintptr_t>(camera))
				reason = Reason::InvalidView;
			DepthEvidence currentDepth{};
			if (reason == Reason::None) {
				// Revalidate replaced resources; compatible packed stereo sizes need not match.
#ifdef DEVBENCH_BRIDGE_ENABLED
				depthValidated = true;
#endif
				CaptureDepthEvidence(currentDepth);
				reason = currentDepth.reason;
			}
			if (reason == Reason::None && !SubmissionPolicy::Matches(a_currentProjection, currentDepth.camera, cullingEpoch, policyEpoch))
				reason = Reason::InvalidView;
			if (reason == Reason::None && g_producerDepth.convention != currentDepth.convention)
				reason = Reason::MissingDepth;
			if (reason == Reason::None && g_producerDepth.scene != currentDepth.scene)
				reason = Reason::SceneChanged;
			if (reason == Reason::None) {
				for (std::size_t eye = 0; eye < currentDepth.eyes.size(); ++eye) {
					if (!SubmissionPolicy::SameProjection(g_producerDepth.eyes[eye], currentDepth.eyes[eye]) ||
						!SubmissionPolicy::SameProjection(g_producerDepth.readbackFrusta[eye], a_currentProjection.frusta[eye]))
						reason = Reason::ProjectionChanged;
				}
			}
			if (reason == Reason::None && SubmissionPolicy::IsCameraCut(motion.rotationCosine, motion.translationSquared))
				reason = Reason::CameraCut;
			if (!SubmissionPolicy::CanRecover(reason)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				RecordSubmission(telemetryWriter, reason, stamp);
#endif
				return;
			}
			if (reason == Reason::None && (g_producerDepth.resourceGeneration != currentDepth.resourceGeneration ||
											  g_producerDepth.sourceView != currentDepth.sourceView || g_producerDepth.reducedTarget != currentDepth.reducedTarget))
				reason = Reason::CompatibleResourceChange;
#ifdef DEVBENCH_BRIDGE_ENABLED
			RecoveryTelemetryScope telemetry(telemetryWriter);
			if (telemetry.active)
				ClearLastRecoveryStatus();
#endif
			MotionEnvelope envelope{};
			if (!TryBuildMotionEnvelope(motion.rotationCosine, motion.translationSquared, envelope)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				if (telemetry.active)
					++telemetry.invalidMotionEnvelopes;
#endif
				return;
			}
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (telemetry.active)
				telemetry.recoveryAttempts = 1;
#endif

			const auto objectCount = a_batch.count;
			const auto* transforms = reinterpret_cast<const OBBTransform*>(a_batch.transforms);
			auto* results = reinterpret_cast<std::uint32_t*>(a_batch.results);

			CandidateSet<kBalancedPromotionBudget> candidates;
#ifdef DEVBENCH_BRIDGE_ENABLED
			std::uint32_t eligibleCount = 0;
#endif
			for (std::uint32_t index = 0; index < objectCount; ++index) {
#ifdef DEVBENCH_BRIDGE_ENABLED
				if (telemetry.active)
					++telemetry.objectsInspected;
#endif
				if (results[index] != 0)
					continue;

				BoundingSphere sphere{};
				if (!TryBuildBoundingSphere(transforms[index], sphere)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
					if (telemetry.active)
						++telemetry.invalidTransforms;
#endif
					continue;
				}
				const RE::NiPoint3 center{ sphere.center[0], sphere.center[1], sphere.center[2] };
				const auto positionDelta = center - camera->world.translate;
				const float distanceSquared = positionDelta.SqrLength();
				const auto relevance = ClassifySphere(sphere.radius, distanceSquared, envelope, [&](float radius) {
#ifdef DEVBENCH_BRIDGE_ENABLED
						if (telemetry.active) ++telemetry.frustumTests;
#endif
						return camera->PointInFrustum(center, radius); }, [&] {
#ifdef DEVBENCH_BRIDGE_ENABLED
					if (telemetry.active)
						++telemetry.motionExpansions;
#endif
				});
				if (relevance == Relevance::Invalid) {
#ifdef DEVBENCH_BRIDGE_ENABLED
					if (telemetry.active)
						++telemetry.invalidMotionEnvelopes;
#endif
					continue;
				}
				if (relevance == Relevance::Excluded)
					continue;
				const bool directlyVisible = relevance == Relevance::Direct;

#ifdef DEVBENCH_BRIDGE_ENABLED
				++eligibleCount;
				if (telemetry.active)
					telemetry.directEligible += directlyVisible;
#endif
				candidates.Add({ index, CalculateRiskScore(sphere.radius, distanceSquared), directlyVisible });
			}

#ifdef DEVBENCH_BRIDGE_ENABLED
			// Candidate discovery is measured even if a policy change cancels promotion.
			if (telemetry.active)
				telemetry.eligible = eligibleCount;
#endif
			if (!IsBalancedRecoveryActive(cullingEpoch, policyEpoch)) {
				return;
			}

			[[maybe_unused]] const auto promotedCount = SubmissionPolicy::ApplyRecovery(reason, a_consumed, a_batch, cullingEpoch, policyEpoch,
				{ results, objectCount }, candidates);

#ifdef DEVBENCH_BRIDGE_ENABLED
			observedPromotions = promotedCount;
			RecordSubmission(telemetryWriter, reason, stamp, reason == Reason::ProjectionChanged || reason == Reason::SceneChanged || reason == Reason::CameraCut ? promotedCount : 0);
			if (telemetry.active) {
				telemetry.promoted = promotedCount;
				g_lastObjectCount.store(objectCount, std::memory_order_relaxed);
				g_lastEligibleCount.store(eligibleCount, std::memory_order_relaxed);
				g_lastPromotedCount.store(promotedCount, std::memory_order_relaxed);
			}
			if (!IsBalancedRecoveryActive(cullingEpoch, policyEpoch))
				ClearLastRecoveryStatus();
#endif
		}

		void ClearVisibilityHistory()
		{
			g_visibilityHistory.Clear();
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (CSX::ProfilerRecording::CullingDetail::Enabled()) {
				g_visibilityHistoryEntries.store(0, std::memory_order_relaxed);
				g_lastVisibilityHistoryRetained.store(0, std::memory_order_relaxed);
			}
#endif
		}

		void RetainNativeVisibility(const SubmissionPolicy::Batch& a_batch, const SubmissionPolicy::Handoff::Consumed& a_consumed,
			const SubmissionPolicy::ReadbackProjection& a_projection)
		{
#ifdef DEVBENCH_BRIDGE_ENABLED
			CS_PROFILE_CPU_SCOPE("VR::DepthCullingHistory");
			const VRDepthCullingTelemetryPolicy::WriterScope telemetryWriter(g_telemetryGate, CSX::ProfilerRecording::CullingDetail::Enabled());
#endif
			auto* camera = RE::Main::WorldRootCamera();
			const auto& depth = g_producerDepth;
			const auto cullingEpoch = a_projection.cullingEpoch;
			const auto policyEpoch = a_projection.policyEpoch;
			float activeWidth = 0, activeHeight = 0;
			const auto valid = IsBalancedRecoveryActive(cullingEpoch, policyEpoch) && globals::state && camera &&
			                   SubmissionPolicy::Match(a_consumed.stamp, a_batch, a_consumed.sequence, cullingEpoch, policyEpoch) == Reason::None &&
			                   depth.reason == Reason::None && depth.camera == reinterpret_cast<std::uintptr_t>(camera) &&
			                   depth.scene == CaptureScene() && depth.convention == globals::features::reverseZ.GetConvention() &&
			                   depth.resourceGeneration == globals::state->GetRenderTargetResourcePublicationGeneration() &&
			                   depth.resourceGeneration == globals::state->GetCompletedRenderTargetResourcePublicationGeneration() &&
			                   CaptureActiveDepthExtent(depth.sourceWidth, depth.sourceHeight, activeWidth, activeHeight) &&
			                   activeWidth == depth.activeWidth && activeHeight == depth.activeHeight &&
			                   SubmissionPolicy::Matches(a_projection, depth.camera, cullingEpoch, policyEpoch);
			if (!valid) {
				ClearVisibilityHistory();
				return;
			}
			MotionDelta motion{};
			if (!TryCalculateMotionDelta(camera->world, motion) || SubmissionPolicy::IsCameraCut(motion.rotationCosine, motion.translationSquared) ||
				!SubmissionPolicy::SameProjection(depth.readbackFrusta[0], a_projection.frusta[0]) ||
				!SubmissionPolicy::SameProjection(depth.readbackFrusta[1], a_projection.frusta[1])) {
				ClearVisibilityHistory();
				return;
			}
			const NativeVisibilityHistory::Domain domain{ a_batch.culler, depth.camera, depth.sourceView, depth.reducedTarget,
				depth.scene, depth.resourceGeneration, cullingEpoch, policyEpoch, depth.convention, depth.activeWidth, depth.activeHeight };
			auto results = std::span{ reinterpret_cast<std::uint32_t*>(a_batch.results), a_batch.count };
			const auto retained = g_visibilityHistory.Observe(domain, a_consumed.sequence,
				{ reinterpret_cast<const OBBTransform*>(a_batch.transforms), a_batch.count }, results);
			if (!IsBalancedRecoveryActive(cullingEpoch, policyEpoch) || ReadBatch(reinterpret_cast<void*>(a_batch.culler)) != a_batch) {
				ClearVisibilityHistory();
				return;
			}
			[[maybe_unused]] const auto promoted = SubmissionPolicy::ApplyRetention(a_consumed, a_batch, cullingEpoch, policyEpoch, results, retained.indices);
#ifdef DEVBENCH_BRIDGE_ENABLED
			g_visibilityHistoryEntries.store(static_cast<std::uint32_t>(g_visibilityHistory.Size()), std::memory_order_relaxed);
			if (telemetryWriter.IsActive()) {
				g_visibilityHistoryRetained.fetch_add(promoted, std::memory_order_relaxed);
				g_visibilityHistoryCapacityMisses.fetch_add(retained.capacityMisses, std::memory_order_relaxed);
				g_lastVisibilityHistoryRetained.store(promoted, std::memory_order_relaxed);
			}
#endif
		}

		struct CheckedNativeDepthReadbackCopy
		{
			static constexpr std::size_t kStagingBufferOffset = 0x18;
			static constexpr std::size_t kElementCapacityOffset = 0x28;

			static HRESULT Copy(const std::byte* a_buffer, void* a_destination, std::uint32_t a_stride, std::uint32_t a_count)
			{
				if (!a_buffer || !a_destination || a_stride != sizeof(std::uint32_t))
					return E_INVALIDARG;
				const auto capacity = ReadCullerField<std::uint32_t>(a_buffer, kElementCapacityOffset);
				const auto count = a_count ? a_count : capacity;
				if (!capacity || capacity > kMaximumObjects || count > capacity)
					return E_INVALIDARG;
				auto* staging = ReadCullerField<ID3D11Resource*>(a_buffer, kStagingBufferOffset);
				auto* context = globals::d3d::context;
				HRESULT result = E_POINTER;
				if (context && staging) {
					D3D11_MAPPED_SUBRESOURCE mapped{};
					result = context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
					if (SUCCEEDED(result)) {
						const auto unmap = SKSE::stl::scope_exit([&]() { context->Unmap(staging, 0); });
						if (mapped.pData) {
							std::memcpy(a_destination, mapped.pData, count * sizeof(std::uint32_t));
							return S_OK;
						}
						result = E_POINTER;
					}
				}
				// Missing GPU evidence must not hide objects or reuse the previous batch.
				std::fill_n(static_cast<std::uint32_t*>(a_destination), count, 1u);
				return result;
			}

			static void thunk(void*, const std::byte* a_buffer, void* a_destination, std::uint32_t a_stride, std::uint32_t a_count)
			{
				lastResult = Copy(a_buffer, a_destination, a_stride, a_count);
				if (FAILED(lastResult) && lastResult != lastReportedFailure) {
					const auto reason = globals::d3d::device ? globals::d3d::device->GetDeviceRemovedReason() : E_POINTER;
					logger::error("VR: native depth-culling readback failed; discarding visibility evidence. result=0x{:08X} deviceReason=0x{:08X}",
						static_cast<std::uint32_t>(lastResult), static_cast<std::uint32_t>(reason));
				}
				lastReportedFailure = lastResult;
			}

			static void Install()
			{
				if (installed)
					return;
				// Only replace the verified VR culler call; other native readers keep their ABI.
				const auto callsite = REL::Offset(0x13562A6).address();
				if (!REL::verify_code(callsite, REL::make_pattern<"E8 05 AF A6 FF">()) ||
					!REL::verify_code(REL::Offset(0xDC11B0).address(), REL::make_pattern<"48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57">())) {
					logger::error("VR: checked native depth readback not installed because its callsite or helper was not recognized");
					return;
				}
				stl::write_thunk_call<CheckedNativeDepthReadbackCopy>(callsite);
				installed = true;
			}
			static inline bool installed = false;
			static inline thread_local HRESULT lastResult = S_OK;
			static inline thread_local HRESULT lastReportedFailure = S_OK;
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct DepthCullingReadback
		{
			static bool ReadNative(void* a_culler, const SubmissionPolicy::Submission& submission = {})
			{
#ifdef DEVBENCH_BRIDGE_ENABLED
				CS_PROFILE_CPU_SCOPE("VR::NativeDepthReadback");
#endif
				const auto previousResult = std::exchange(CheckedNativeDepthReadbackCopy::lastResult, E_PENDING);
				const auto restoreResult = SKSE::stl::scope_exit([&]() {
					CheckedNativeDepthReadbackCopy::lastResult = previousResult;
				});
				func(a_culler);
				const bool valid = SUCCEEDED(CheckedNativeDepthReadbackCopy::lastResult);
				if (CSX::ProfilerRecording::CullingDetail::Enabled())
					RecordNativeCulling(a_culler, CSX::ProfilerRecording::CullingDetail::NativeStage::Readback, valid, submission);
				return valid;
			}

			static void thunk(void* a_culler)
			{
				g_pendingReadbackProjection = {};
				const auto consumed = g_handoff.Consume();
				bool readSucceeded = false;
				const auto finishDiagnostics = SKSE::stl::scope_exit([&] {
					if (CSX::ProfilerRecording::CullingDetail::Enabled())
						RecordNativeCulling(a_culler, CSX::ProfilerRecording::CullingDetail::NativeStage::Final, readSucceeded, consumed.stamp);
				});
				g_depthPrepared = false;
				if (!g_cullingEnabled.load(std::memory_order_acquire) || g_mode.load(std::memory_order_acquire) != Mode::Balanced) {
					ClearVisibilityHistory();
					readSucceeded = ReadNative(a_culler, consumed.stamp);
					return;
				}
				const auto cullingEpoch = g_cullingEpoch.load(std::memory_order_acquire);
				const auto policyEpoch = g_policyEpoch.load(std::memory_order_acquire);
				const auto projection = CaptureReadbackProjection(cullingEpoch, policyEpoch);
				const auto batch = ReadBatch(a_culler);
				readSucceeded = ReadNative(a_culler, consumed.stamp);
				if (!readSucceeded) {
					ClearVisibilityHistory();
					return;
				}
				if (ReadBatch(a_culler) == batch) {
					RetainNativeVisibility(batch, consumed, projection);
					if (CSX::ProfilerRecording::CullingDetail::Enabled())
						RecordNativeCulling(a_culler, CSX::ProfilerRecording::CullingDetail::NativeStage::Retained, true, consumed.stamp);
					RecoverHighRiskObjects(batch, consumed, projection);
				} else {
					ClearVisibilityHistory();
#ifdef DEVBENCH_BRIDGE_ENABLED
					const VRDepthCullingTelemetryPolicy::WriterScope telemetryWriter(g_telemetryGate, CSX::ProfilerRecording::CullingDetail::Enabled());
					RecordSubmission(telemetryWriter, Reason::BatchMismatch, consumed.stamp);
#endif
				}
				if (IsBalancedRecoveryActive(cullingEpoch, policyEpoch))
					g_pendingReadbackProjection = projection;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct DepthCullingRender
		{
			__declspec(noinline) static void RenderCaptured(RE::BSImagespaceShader* shader, std::uint32_t param)
			{
				RecordNativeCulling(shader, CSX::ProfilerRecording::CullingDetail::NativeStage::Submitted);
				CS_GPU_PASS("VR::NativeDepthCulling");
				globals::features::reverseZ.RenderOcclusionBounds(shader, param, func.get());
			}
			static void RenderNative(RE::BSImagespaceShader* a_shader, std::uint32_t a_param)
			{
				if (CSX::ProfilerRecording::CullingDetail::Enabled()) {
					RenderCaptured(a_shader, a_param);
					return;
				}
				globals::features::reverseZ.RenderOcclusionBounds(a_shader, a_param, func.get());
			}

			static void thunk(RE::BSImagespaceShader* a_shader, std::uint32_t a_param)
			{
				g_handoff.Invalidate();
				if (!g_cullingEnabled.load(std::memory_order_acquire) || g_mode.load(std::memory_order_acquire) != Mode::Balanced) {
					RenderNative(a_shader, a_param);
					return;
				}
				const auto batch = ReadBatch(a_shader);
				const auto cullingEpoch = g_cullingEpoch.load(std::memory_order_acquire);
				const auto policyEpoch = g_policyEpoch.load(std::memory_order_acquire);
				const bool prepared = std::exchange(g_depthPrepared, false);
				const bool depthCurrent = IsDepthPreparationCurrent();
				const bool uploaded = a_shader && ReadCullerField<bool>(reinterpret_cast<const std::byte*>(a_shader), 0xC9);
				RenderNative(a_shader, a_param);
				if (prepared && uploaded && SubmissionPolicy::IsValid(batch) && ReadBatch(a_shader) == batch &&
					IsBalancedRecoveryActive(cullingEpoch, policyEpoch) &&
					g_producerPoseEpoch.load(std::memory_order_acquire) == cullingEpoch) {
					g_producerDepth = g_preparedDepth;
					if (g_producerDepth.reason == Reason::None && (!depthCurrent || !IsDepthPreparationCurrent()))
						g_producerDepth.reason = Reason::MissingDepth;
					g_handoff.Publish({ batch, 0, cullingEpoch, policyEpoch,
						globals::state ? globals::state->frameCount : 0, true, globals::state != nullptr });
				}
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct DepthCullingDownscale
		{
			static void thunk(RE::BSSceneGraph* a_scene)
			{
				const auto projection = std::exchange(g_pendingReadbackProjection, {});
				g_depthPrepared = false;
				g_handoff.Invalidate();
				globals::features::reverseZ.PrepareOcclusionDepthRange();
				func(a_scene);
				if (!g_cullingEnabled.load(std::memory_order_acquire) || g_mode.load(std::memory_order_acquire) != Mode::Balanced)
					return;
#ifdef DEVBENCH_BRIDGE_ENABLED
				CS_PROFILE_CPU_SCOPE("VR::DepthCullingProducerValidation");
#endif
				CaptureDepthEvidence(g_preparedDepth);
				// Compare live frusta at readback on both sides; depth rendering uses temporary camera bounds.
				if (g_preparedDepth.reason == Reason::None) {
					if (SubmissionPolicy::Matches(projection, g_preparedDepth.camera,
							g_cullingEpoch.load(std::memory_order_acquire), g_policyEpoch.load(std::memory_order_acquire)))
						g_preparedDepth.readbackFrusta = projection.frusta;
					else
						g_preparedDepth.reason = Reason::InvalidView;
				}
				// A UI transition during depth preparation must not relabel older evidence with a new epoch.
				CaptureProducerPose(projection.cullingEpoch);
				static REL::Relocation<const bool*> depthReady{ REL::Offset(0x1ED4180) };
				// Native submission ownership survives a missing pose; recovery handles invalid view evidence.
				g_depthPrepared = *depthReady;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		std::byte** ResolveNativeMapCuller()
		{
			const auto load = REL::Offset(0x1321DF9).address();
			const auto test = REL::Offset(0x1321E17).address();
			// Resolve the current culler through the native consumer, without caching its object lifetime.
			if (!REL::verify_code(load, REL::make_pattern<"48 8B 0D ?? ?? ?? ??">()) ||
				!REL::verify_code(test, REL::make_pattern<"80 B9 ?? ?? ?? ?? 00">()) ||
				ReadCullerField<std::uint32_t>(reinterpret_cast<const std::byte*>(test), 2) != kMapSuppressionOffset)
				return nullptr;
			const auto displacement = ReadCullerField<std::int32_t>(reinterpret_cast<const std::byte*>(load), 3);
			return reinterpret_cast<std::byte**>(load + 7 + displacement);
		}

		bool IsCallInstruction(std::uintptr_t a_address)
		{
			return *reinterpret_cast<const std::uint8_t*>(a_address) == 0xE8;
		}
	}

	void Install()
	{
		if (g_installed.load(std::memory_order_acquire))
			return;
		if (!REL::Module::IsVR())
			return;
		if (REL::Module::get().version() != SKSE::RUNTIME_VR_1_4_15) {
			logger::error(
				"VR: temporal depth-culling recovery not installed for unsupported runtime {}",
				REL::Module::get().version().string());
			return;
		}

		CheckedNativeDepthReadbackCopy::Install();
		const auto readbackCallsite = REL::Offset(0x132208B).address();
		const auto renderCallsite =
			REL::RelocationID(100421, 107139).address() + REL::Relocate(0x3B1, 0);
		const auto downscaleCallsite = REL::RelocationID(100421, 107139).address() + REL::Relocate(0x37F, 0);
		if (!IsCallInstruction(readbackCallsite) || !IsCallInstruction(renderCallsite) || !IsCallInstruction(downscaleCallsite)) {
			logger::error("VR: temporal depth-culling recovery not installed because a hook callsite was not recognized");
			return;
		}

		const bool historyAvailable = g_visibilityHistory.Prepare();
		if (!historyAvailable)
			logger::warn("VR: native visibility history allocation failed; ranked recovery remains available");
#ifdef DEVBENCH_BRIDGE_ENABLED
		g_visibilityHistoryAvailable.store(historyAvailable, std::memory_order_release);
#endif
		stl::write_thunk_call<DepthCullingReadback>(readbackCallsite);
		// Frame annotations may already wrap this call; preserve that current target in the thunk chain.
		stl::write_thunk_call<DepthCullingRender>(renderCallsite);
		stl::write_thunk_call<DepthCullingDownscale>(downscaleCallsite);
		g_installed.store(true, std::memory_order_release);
		logger::info(
			"VR: installed temporal depth-culling recovery (default balanced budget {})",
			kBalancedPromotionBudget);
	}

	void InvalidateDepthGeneration()
	{
		ClearVisibilityHistory();
		g_handoff.Invalidate();
		g_pendingReadbackProjection = {};
		g_preparedDepth = {};
		g_producerDepth = {};
		g_depthResources = {};
		g_depthPrepared = false;
		g_producerPose = {};
		InvalidateProducerEpoch();
	}

	void RegisterMapEvents()
	{
		if (!globals::game::isVR || REL::Module::get().version() != SKSE::RUNTIME_VR_1_4_15)
			return;
		auto* ui = globals::game::ui;
		if (!ui) {
			logger::error("VR: depth-culling map lifecycle unavailable because UI is missing");
			return;
		}
		static bool registered = false;
		if (registered)
			return;
		auto** cullerSlot = ResolveNativeMapCuller();
		if (!cullerSlot) {
			logger::error("VR: depth-culling map repair unavailable because the native suppression layout changed");
			return;
		}
		static MapMenuEvents events(cullerSlot);
		ui->AddEventSink(&events);
		registered = true;
	}

	void SetMode(Mode a_mode)
	{
		a_mode = NormalizeMode(a_mode);
		const auto current = g_mode.load(std::memory_order_acquire);
		if (current == a_mode)
			return;
		// The main-thread writer leaves an odd epoch while publishing a new policy.
		g_policyEpoch.fetch_add(1, std::memory_order_acq_rel);
		const auto previous = g_mode.exchange(a_mode, std::memory_order_acq_rel);
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (a_mode != Mode::Balanced)
			ClearLastRecoveryStatus();
#endif
		if (previous == Mode::Legacy || a_mode == Mode::Legacy) {
			// Legacy does not keep a producer pose warm. Require a new pose whenever
			// crossing that boundary so Balanced cannot consume an arbitrarily old one.
			InvalidateProducerEpoch();
		}
		g_policyEpoch.fetch_add(1, std::memory_order_release);
	}

	void SetCullingEnabled(bool a_enabled)
	{
		const bool wasEnabled = g_cullingEnabled.load(std::memory_order_acquire);
		if (wasEnabled == a_enabled)
			return;

		g_cullingEpoch.fetch_add(1, std::memory_order_acq_rel);
		g_cullingEnabled.store(a_enabled, std::memory_order_release);
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (!a_enabled)
			ClearLastRecoveryStatus();
#endif
	}

	Mode GetMode()
	{
		return g_mode.load(std::memory_order_acquire);
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	Status GetStatus()
	{
		const auto mode = GetMode();
		const bool cullingEnabled = g_cullingEnabled.load(std::memory_order_acquire);
		const bool recoveryActive = cullingEnabled && mode == Mode::Balanced;
		return {
			.installed = g_installed.load(std::memory_order_acquire),
			.cullingEnabled = cullingEnabled,
			.telemetryEnabled = g_telemetryGate.IsEnabled() && CSX::ProfilerRecording::CullingDetail::Enabled(),
			.mode = mode,
			.recoveryChecks = g_recoveryChecks.load(std::memory_order_relaxed),
			.coherentEarlyExits = g_coherentEarlyExits.load(std::memory_order_relaxed),
			.submissionValidationCalls = g_submissionValidationCalls.load(std::memory_order_relaxed),
			.depthEvidenceValidationCalls = g_depthEvidenceValidationCalls.load(std::memory_order_relaxed),
			.maximumPromotedPerReadback = g_maximumPromotedPerReadback.load(std::memory_order_relaxed),
			.visibilityHistoryAvailable = g_visibilityHistoryAvailable.load(std::memory_order_acquire),
			.visibilityHistoryEntries = recoveryActive ? g_visibilityHistoryEntries.load(std::memory_order_relaxed) : 0,
			.visibilityHistoryRetained = g_visibilityHistoryRetained.load(std::memory_order_relaxed),
			.visibilityHistoryCapacityMisses = g_visibilityHistoryCapacityMisses.load(std::memory_order_relaxed),
			.lastVisibilityHistoryRetained = recoveryActive ? g_lastVisibilityHistoryRetained.load(std::memory_order_relaxed) : 0,
			.envelopeMisses = g_envelopeMisses.load(std::memory_order_relaxed),
			.recoveryAttempts = g_recoveryAttempts.load(std::memory_order_relaxed),
			.objectsInspected = g_objectsInspected.load(std::memory_order_relaxed),
			.invalidTransforms = g_invalidTransforms.load(std::memory_order_relaxed),
			.invalidMotionEnvelopes = g_invalidMotionEnvelopes.load(std::memory_order_relaxed),
			.frustumTests = g_frustumTests.load(std::memory_order_relaxed),
			.totalEligible = g_totalEligible.load(std::memory_order_relaxed),
			.totalPromoted = g_totalPromoted.load(std::memory_order_relaxed),
			.motionExpansions = g_motionExpansions.load(std::memory_order_relaxed),
			.budgetSaturated = g_budgetSaturated.load(std::memory_order_relaxed),
			.eligibleUnpromoted = g_eligibleUnpromoted.load(std::memory_order_relaxed),
			.directEligible = g_directEligible.load(std::memory_order_relaxed),
			.expandedEligible = g_expandedEligible.load(std::memory_order_relaxed),
			.transitionPromoted = g_transitionPromoted.load(std::memory_order_relaxed),
			.lastProducerAge = g_lastProducerAge.load(std::memory_order_relaxed),
			.lastProducerAgeKnown = g_lastProducerAgeKnown.load(std::memory_order_relaxed),
			.lastSubmissionReason = g_lastSubmissionReason.load(std::memory_order_relaxed),
			.submissionReasons = [] {
				std::array<std::uint64_t, static_cast<std::size_t>(Reason::Count)> reasons{};
				for (std::size_t index = 0; index < reasons.size(); ++index)
					reasons[index] = g_submissionReasons[index].load(std::memory_order_relaxed);
				return reasons; }(),
			.totalDurationNanoseconds = g_totalDurationNanoseconds.load(std::memory_order_relaxed),
			.maximumDurationNanoseconds = g_maximumDurationNanoseconds.load(std::memory_order_relaxed),
			.durationHistogram = [&] {
				std::array<std::uint64_t, Status::DurationBinCount> bins{};
				for (std::size_t index = 0; index < bins.size(); ++index)
					bins[index] = g_durationHistogram[index].load(std::memory_order_relaxed);
				return bins; }(),
			.lastObjectCount = recoveryActive ? g_lastObjectCount.load(std::memory_order_relaxed) : 0,
			.lastEligibleCount = recoveryActive ? g_lastEligibleCount.load(std::memory_order_relaxed) : 0,
			.lastPromotedCount = recoveryActive ? g_lastPromotedCount.load(std::memory_order_relaxed) : 0,
		};
	}

	void SetTelemetryEnabled(bool a_enabled)
	{
		g_telemetryGate.SetEnabled(a_enabled);
	}

	bool TryResetStatus()
	{
		if (!g_telemetryGate.TryLockForReset())
			return false;
		g_recoveryChecks.store(0, std::memory_order_relaxed);
		g_coherentEarlyExits.store(0, std::memory_order_relaxed);
		g_submissionValidationCalls.store(0, std::memory_order_relaxed);
		g_depthEvidenceValidationCalls.store(0, std::memory_order_relaxed);
		g_maximumPromotedPerReadback.store(0, std::memory_order_relaxed);
		g_visibilityHistoryRetained.store(0, std::memory_order_relaxed);
		g_visibilityHistoryCapacityMisses.store(0, std::memory_order_relaxed);
		g_lastVisibilityHistoryRetained.store(0, std::memory_order_relaxed);
		g_envelopeMisses.store(0, std::memory_order_relaxed);
		g_recoveryAttempts.store(0, std::memory_order_relaxed);
		g_objectsInspected.store(0, std::memory_order_relaxed);
		g_invalidTransforms.store(0, std::memory_order_relaxed);
		g_invalidMotionEnvelopes.store(0, std::memory_order_relaxed);
		g_frustumTests.store(0, std::memory_order_relaxed);
		g_totalEligible.store(0, std::memory_order_relaxed);
		g_totalPromoted.store(0, std::memory_order_relaxed);
		g_motionExpansions.store(0, std::memory_order_relaxed);
		g_budgetSaturated.store(0, std::memory_order_relaxed);
		g_eligibleUnpromoted.store(0, std::memory_order_relaxed);
		g_directEligible.store(0, std::memory_order_relaxed);
		g_expandedEligible.store(0, std::memory_order_relaxed);
		g_transitionPromoted.store(0, std::memory_order_relaxed);
		g_lastProducerAge.store(0, std::memory_order_relaxed);
		g_lastProducerAgeKnown.store(false, std::memory_order_relaxed);
		g_lastSubmissionReason.store(Reason::MissingProducer, std::memory_order_relaxed);
		for (auto& reason : g_submissionReasons) reason.store(0, std::memory_order_relaxed);
		g_totalDurationNanoseconds.store(0, std::memory_order_relaxed);
		g_maximumDurationNanoseconds.store(0, std::memory_order_relaxed);
		for (auto& bin : g_durationHistogram)
			bin.store(0, std::memory_order_relaxed);
		ClearLastRecoveryStatus();
		g_telemetryGate.UnlockAfterReset();
		return true;
	}
#endif
}
