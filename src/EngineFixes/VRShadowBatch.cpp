#include "VRShadowBatch.h"
#include "VRAlphaPassListFix.h"

#include "Diagnostics/InitialBatchesDetail.h"
#include "ShadowBatchSubmissions.h"
#include "Utils/NiRefCount.h"
#include "Utils/VirtualFunctionHook.h"
#include "VRShadowBatchLayout.h"
#include "VRShadowBatchPolicy.h"

#include <RE/B/BSFadeNode.h>
#include <RE/B/BSUtilityShader.h>
#include <RE/Offsets_VTABLE.h>
#include <REL/Module.h>
#include <REL/Relocation.h>
#include <array>
#include <atomic>
#include <bit>
#include <intrin.h>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <utility>

static_assert(VRShadowBatch::kRenderShadowmap == static_cast<std::uint32_t>(RE::BSUtilityShader::Flags::RenderShadowmap));
static_assert(VRShadowBatch::kTreeAnim == static_cast<std::uint32_t>(RE::BSUtilityShader::Flags::TreeAnim));

namespace VRShadowBatch
{
	void ReleaseFadeNode::operator()(RE::BSFadeNode* a_node) const noexcept
	{
		a_node->DecRefCount();
	}

	namespace
	{
		using Renderer = RE::BSBatchRenderer;
		using Pass = RE::BSRenderPass;
		// Initialized contiguous words retain the complete draw identity without a hash staging buffer.
		using Key = std::array<std::uint64_t, 8>;
		struct KeyHash
		{
			using is_avalanching = void;
			std::uint64_t operator()(const Key& a_key) const noexcept
			{
				return ankerl::unordered_dense::hash<std::string_view>{}({ reinterpret_cast<const char*>(a_key.data()), a_key.size() * sizeof(a_key[0]) });
			}
		};

		struct Payload
		{
			Pass pass{};
			RE::NiPointer<RE::BSGeometry> geometry;
			RE::NiPointer<RE::BSShaderProperty> property;
			FadeNodeOwner fadeNode;
		};
		using Store = ShadowBatch::Submissions<Key, Payload, KeyHash, false>;
		struct BatchState
		{
			std::recursive_mutex mutex;
			Store submissions;
		};
		std::mutex registryMutex;
		std::unordered_map<Renderer*, std::shared_ptr<BatchState>> registry;
		std::atomic_uint64_t registryRevision{};
		std::atomic_flag conflictReported{};
		std::atomic_flag allocationFailureReported{};

		void ReleaseRecords(BatchState& state, Store::Record* retired)
		{
			if (!retired)
				return;
			auto* tail = retired;
			for (auto* record = retired; record; record = record->next) {
				// Every published pass is overwritten in full. Only its owners need resetting.
				record->payload.geometry.reset();
				record->payload.property.reset();
				record->payload.fadeNode.reset();
				tail = record;
			}
			const std::lock_guard lock{ state.mutex };
			state.submissions.Recycle(retired, tail);
		}

		struct ReclaimOnExit
		{
			BatchState& state;
			bool pending{ true };
			~ReclaimOnExit()
			{
				if (!pending)
					return;
				Store::Record* retired;
				{
					const std::lock_guard lock{ state.mutex };
					retired = state.submissions.TakeRetired();
				}
				ReleaseRecords(state, retired);
			}
		};

		void Prune(Renderer* a_renderer, BatchState& a_state);

		struct NativeRead
		{
			BatchState& state;
			Renderer* renderer;
			bool completed{};
			std::optional<Store::ReadScope> reader;
			NativeRead(BatchState& a_state, Renderer* a_renderer) : state(a_state), renderer(a_renderer)
			{
				const std::lock_guard lock{ state.mutex };
				reader.emplace(state.submissions);
			}
			~NativeRead()
			{
				Store::Record* retired;
				{
					const std::lock_guard lock{ state.mutex };
					if (completed)
						Prune(renderer, state);
					reader.reset();
					retired = state.submissions.TakeRetired();
				}
				ReleaseRecords(state, retired);
			}
		};

		void ReportAllocationFailure()
		{
			if (!allocationFailureReported.test_and_set(std::memory_order_relaxed))
				logger::error("[VR shadow batch] Ownership allocation failed; affected shadow submission skipped");
		}

		std::shared_ptr<BatchState> FindState(Renderer* a_renderer, bool a_create = false)
		{
			struct Cache
			{
				Renderer* renderer{};
				std::uint64_t revision{};
				bool valid{}, missing{};
				std::weak_ptr<BatchState> state;
			};
			thread_local std::array<Cache, 8> caches;
			const auto address = reinterpret_cast<std::uintptr_t>(a_renderer);
			auto& cache = caches[((address >> 4) ^ (address >> 12)) & (caches.size() - 1)];
			// A weak cache cannot retain retired pools; the revision rejects reused renderer addresses.
			if (cache.valid && cache.renderer == a_renderer && cache.revision == registryRevision.load(std::memory_order_acquire)) {
				if (cache.missing && !a_create)
					return {};
				if (auto state = cache.state.lock())
					return state;
			}
			const std::lock_guard lock{ registryMutex };
			std::shared_ptr<BatchState> state;
			if (const auto found = registry.find(a_renderer); found != registry.end()) {
				state = found->second;
			} else if (a_create) {
				state = std::make_shared<BatchState>();
				registry.emplace(a_renderer, state);
				// Creation must invalidate negative entries held by every observing thread.
				registryRevision.fetch_add(1, std::memory_order_release);
			}
			cache.renderer = a_renderer;
			cache.revision = registryRevision.load(std::memory_order_relaxed);
			cache.valid = true;
			cache.missing = !state;
			cache.state = state;
			return state;
		}

		bool BucketEmpty(Renderer* a_renderer, std::uint64_t a_key)
		{
			return NativeLayout::BucketEmpty(a_renderer, static_cast<std::uint32_t>(a_key >> 32), static_cast<std::uint32_t>(a_key));
		}

		void Prune(Renderer* a_renderer, BatchState& a_state)
		{
			a_state.submissions.Prune([&](std::uint64_t key) { return BucketEmpty(a_renderer, key); });
		}

		struct TreeNodeLayout
		{
			std::uintptr_t fade = RE::VTABLE_BSFadeNode[0].address();
			std::uintptr_t leaf = RE::VTABLE_BSLeafAnimNode[0].address();
			std::uintptr_t tree = RE::VTABLE_BSTreeNode[0].address();
			REL::Segment text = REL::Module::get().segment(REL::Segment::textx);
		};

		bool TryRetainAncestor(const RE::BSGeometry& a_geometry, RE::BSFadeNode* a_node, const TreeNodeLayout& a_layout) noexcept
		{
			constexpr std::size_t leafAnimSlot = 0x40;  // VR 1.4.15 AsLeafAnimNode
			constexpr unsigned maxDepth = 64;
			if (reinterpret_cast<std::uintptr_t>(a_node) % alignof(RE::BSFadeNode))
				return false;
			__try {
				auto* parent = a_geometry.parent;
				for (unsigned depth = 0; parent && depth < maxDepth; ++depth, parent = parent->parent) {
					if (parent != a_node)
						continue;
					// Matching the cached address is insufficient. Never dispatch a virtual call to identify it.
					const auto table = NativeLayout::Read<std::uintptr_t>(parent, 0);
					if (!table || (table != a_layout.fade && table != a_layout.leaf && table != a_layout.tree))
						return false;
					const auto target = NativeLayout::Read<std::uintptr_t>(reinterpret_cast<const void*>(table), leafAnimSlot * sizeof(std::uintptr_t));
					return target - a_layout.text.address() < a_layout.text.size() &&
					       Util::TryIncrementNiRefCount(RE::stl::atomic_ref{ a_node->_refCount });
				}
				return false;
			} __except ((GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR) ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
				return false;
			}
		}

		bool RetainTreeFadeNode(const Pass& a_pass, FadeNodeOwner& a_owner)
		{
			auto* const node = a_pass.shaderProperty->fadeNode;
			if (!node)
				return true;
			// VR 1.4.15 bypasses leaf animation for its engine-owned default node.
			static const REL::Relocation<RE::BSFadeNode**> defaultNode{ REL::Offset(0x3422F50) };
			if (node == *defaultNode)
				return true;

			static const TreeNodeLayout layout;
			if (!TryRetainAncestor(*a_pass.geometry, node, layout))
				return false;
			a_owner.reset(node);
			// A shared shader property can be rebound while we walk the hierarchy.
			return a_pass.shaderProperty->fadeNode == node;
		}

		Key MakeKey(Pass* a_pass, bool a_sorted)
		{
			const auto bytes = static_cast<std::uint32_t>(a_pass->accumulationHint) |
			                   (static_cast<std::uint32_t>(a_pass->extraParam) << 8) |
			                   (static_cast<std::uint32_t>(std::bit_cast<std::uint8_t>(a_pass->LODMode)) << 16) |
			                   (static_cast<std::uint32_t>(a_pass->unk21) << 24);
			return { reinterpret_cast<std::uintptr_t>(a_pass), reinterpret_cast<std::uintptr_t>(a_pass->shader),
				reinterpret_cast<std::uintptr_t>(a_pass->shaderProperty), reinterpret_cast<std::uintptr_t>(a_pass->geometry),
				static_cast<std::uint64_t>(a_pass->passEnum) | (static_cast<std::uint64_t>(bytes) << 32),
				static_cast<std::uint64_t>(a_pass->unk24) | (static_cast<std::uint64_t>(a_sorted) << 32),
				a_pass->shaderProperty->flags.underlying(), reinterpret_cast<std::uintptr_t>(a_pass->shaderProperty->material) };
		}

		void ReportDuplicate(Renderer* a_renderer, Pass* a_pass, std::uint64_t a_bucket, std::uintptr_t a_firstCaller, std::uintptr_t a_caller)
		{
			if (conflictReported.test_and_set(std::memory_order_relaxed))
				return;
			logger::warn("[VR shadow batch] Duplicate suppressed: renderer={:p} pass={:p} geometry={:p} property={:p} technique={:X} bucket={} firstCaller={:X} caller={:X}",
				static_cast<void*>(a_renderer), static_cast<void*>(a_pass), static_cast<void*>(a_pass->geometry),
				static_cast<void*>(a_pass->shaderProperty), a_bucket >> 32, static_cast<std::uint32_t>(a_bucket), a_firstCaller, a_caller);
			std::array<void*, 16> stack{};
			const auto count = CaptureStackBackTrace(0, static_cast<DWORD>(stack.size()), stack.data(), nullptr);
			for (USHORT i = 0; i < count; ++i)
				logger::warn("[VR shadow batch] Conflict stack[{}]={:p}", i, stack[i]);
		}

		using Register = void (*)(Renderer*, Pass*, std::uint32_t);
		Register registerSorted{}, registerUnsorted{};
		using Reset = void (*)(Renderer*);
		Reset clearPasses{}, clearMap{}, destroy{};
		using RenderRange = void (*)(Renderer*, std::uint32_t, std::uint32_t, std::uint32_t);
		RenderRange renderRange{};
		using RenderStep = bool (*)(Renderer*, std::uint32_t*, std::uint32_t*, void*, std::uint32_t);
		RenderStep renderStep{};

		void RegisterSubmission(Renderer* a_renderer, Pass* a_pass, std::uint32_t a_technique, bool a_sorted, std::uintptr_t a_caller)
		{
			const auto original = a_sorted ? registerSorted : registerUnsorted;
			if (!a_pass || !a_pass->shader ||
				!IsIsolatedShadowPass(a_pass->shader->shaderType.get() == RE::BSShader::Type::Utility,
					a_technique, a_pass->numLights, a_pass->numShadowLights)) {
				original(a_renderer, a_pass, a_technique);
				return;
			}
			if (!a_pass->geometry || !a_pass->shaderProperty)
				return;
			auto& geometry = a_pass->geometry->GetGeometryRuntimeData();
			auto* shaderProperty = static_cast<RE::BSShaderProperty*>(geometry.shaderProperty.get());
			// Pin the verified ancestor before a registry lookup or renderer lock can block.
			FadeNodeOwner fadeNode;
			if (!shaderProperty || (IsAnimatedTreeShadow(a_technique) && !RetainTreeFadeNode(*a_pass, fadeNode)))
				return;
			auto* alpha = static_cast<RE::NiAlphaProperty*>(geometry.alphaProperty.get());
			const auto bucket = BucketKey(a_technique, BucketIndex(shaderProperty->flags.underlying(), alpha ? alpha->alphaFlags : 0));
			std::shared_ptr<BatchState> state;
			try {
				state = FindState(a_renderer, true);
			} catch (const std::bad_alloc&) {
				ReportAllocationFailure();
				return;
			}
			ReclaimOnExit reclaim{ *state, false };
			std::unique_lock lock{ state->mutex };
			Store::Admission admission{};
			try {
				admission = state->submissions.Admit(bucket, MakeKey(a_pass, a_sorted), a_caller, [&](Payload& payload) {
					payload.geometry.reset(a_pass->geometry);
					payload.property.reset(a_pass->shaderProperty);
					if (fadeNode)
						payload.fadeNode = std::move(fadeNode);
					payload.pass = *a_pass;
					payload.pass.next = nullptr;
					payload.pass.passGroupNext = nullptr;
					payload.pass.sceneLights = nullptr; }, [&] { return BucketEmpty(a_renderer, bucket); });
				if (!admission.inserted && fadeNode && admission.record->payload.fadeNode.get() != fadeNode.get()) {
					// A zero pass address reserves an owner-only entry. Rebinding must not duplicate the draw
					// or release the old node while a native reader may still be using it.
					const Key owner{ 0, reinterpret_cast<std::uintptr_t>(fadeNode.get()) };
					state->submissions.Admit(bucket, owner, a_caller, [&](Payload& payload) { payload.fadeNode = std::move(fadeNode); });
				}
				reclaim.pending = state->submissions.HasRetired();
			} catch (const std::bad_alloc&) {
				reclaim.pending = true;
				lock.unlock();
				ReportAllocationFailure();
				return;
			}
			if (!admission.inserted) {
				const auto firstCaller = admission.record->caller;
				lock.unlock();
				ReportDuplicate(a_renderer, a_pass, bucket, firstCaller, a_caller);
				return;
			}
			original(a_renderer, &admission.record->payload.pass, a_technique);
		}

		void RegisterSorted(Renderer* a_renderer, Pass* a_pass, std::uint32_t a_technique)
		{
			RegisterSubmission(a_renderer, a_pass, a_technique, true, reinterpret_cast<std::uintptr_t>(_ReturnAddress()));
		}
		void RegisterUnsorted(Renderer* a_renderer, Pass* a_pass, std::uint32_t a_technique)
		{
			RegisterSubmission(a_renderer, a_pass, a_technique, false, reinterpret_cast<std::uintptr_t>(_ReturnAddress()));
		}

		template <Reset& Original>
		void Clear(Renderer* a_renderer)
		{
			if (auto state = FindState(a_renderer)) {
				const ReclaimOnExit reclaim{ *state };
				const std::lock_guard lock{ state->mutex };
				Original(a_renderer);
				state->submissions.Clear();
			} else {
				Original(a_renderer);
			}
		}

		void Destroy(Renderer* a_renderer)
		{
			const VRAlphaPassListFix::RetirementScope lifetime;
			auto state = FindState(a_renderer);
			destroy(a_renderer);
			if (state) {
				const ReclaimOnExit reclaim{ *state };
				{
					const std::lock_guard lock{ state->mutex };
					state->submissions.Clear();
				}
				const std::lock_guard registryLock{ registryMutex };
				registry.erase(a_renderer);
				registryRevision.fetch_add(1, std::memory_order_release);
			}
		}

		void RenderActiveRange(Renderer* a_renderer, std::uint32_t a_first, std::uint32_t a_last, std::uint32_t a_flags)
		{
			if (auto state = FindState(a_renderer)) {
				NativeRead reader{ *state, a_renderer };
				renderRange(a_renderer, a_first, a_last, a_flags);
				reader.completed = true;
			} else {
				renderRange(a_renderer, a_first, a_last, a_flags);
			}
		}

		template <bool Detailed>
		__forceinline bool RenderBatchImpl(CSX::ProfilerRecording::InitialBatchesDetail::Capture* capture, Renderer* a_renderer, std::uint32_t* a_pass, std::uint32_t* a_bucket, void* a_list, std::uint32_t a_flags)
		{
			using namespace CSX::ProfilerRecording::InitialBatchesDetail;
			const auto native = [&] { return Measure<Detailed>(capture, Stage::NativeBatch, [&] { return renderStep(a_renderer, a_pass, a_bucket, a_list, a_flags); }); };
			if (auto state = Measure<Detailed>(capture, Stage::StateLookup, [&] { return FindState(a_renderer); })) {
				NativeRead reader{ *state, a_renderer };
				const auto result = native();
				reader.completed = true;
				return result;
			}
			return native();
		}

		__declspec(noinline) bool RecordBatch(Renderer* a_renderer, std::uint32_t* a_pass, std::uint32_t* a_bucket, void* a_list, std::uint32_t a_flags)
		{
			using namespace CSX::ProfilerRecording::InitialBatchesDetail;
			if (auto* capture = Active())
				return Measure<true>(capture, Stage::BatchStep, [&] { return RenderBatchImpl<true>(capture, a_renderer, a_pass, a_bucket, a_list, a_flags); }, a_pass ? *a_pass : 0, a_bucket ? *a_bucket : 0);
			return RenderBatchImpl<false>(nullptr, a_renderer, a_pass, a_bucket, a_list, a_flags);
		}

		bool RenderBatch(Renderer* a_renderer, std::uint32_t* a_pass, std::uint32_t* a_bucket, void* a_list, std::uint32_t a_flags)
		{
			// Keep capture stack storage and TLS access out of the normal rendering path.
			if (CSX::ProfilerRecording::WorldDetail::enabled.load(std::memory_order_acquire))
				return RecordBatch(a_renderer, a_pass, a_bucket, a_list, a_flags);
			return RenderBatchImpl<false>(nullptr, a_renderer, a_pass, a_bucket, a_list, a_flags);
		}
	}

	bool TryRetainTreeShadow(const RE::BSRenderPass& a_pass, FadeNodeOwner& a_owner)
	{
		if (!a_pass.shader || !IsLightlessUtility(a_pass.shader->shaderType.get() == RE::BSShader::Type::Utility, a_pass.numLights, a_pass.numShadowLights))
			return true;
		return a_pass.geometry && a_pass.shaderProperty && RetainTreeFadeNode(a_pass, a_owner);
	}

	void Install()
	{
		static_assert(sizeof(Renderer::PassGroup) == 0x30);
		static_assert(offsetof(Pass, passGroupNext) == 0x30);
		if (!REL::Module::IsVR())
			return;
		if (REL::Module::get().version() != SKSE::RUNTIME_VR_1_4_15)
			stl::report_and_fail("VR shadow batch isolation requires Skyrim VR 1.4.15.");
		for (const auto& site : kHookSites) {
			if (!Matches({ reinterpret_cast<const std::uint8_t*>(REL::Offset(site.rva).address()), site.prefix.size() }, site)) {
				logger::critical("[VR shadow batch] Unexpected hook bytes at SkyrimVR+{:X}; no isolation hooks installed", site.rva);
				stl::report_and_fail("Incompatible VR shadow batch hook. See CSX.log.");
			}
		}
		if (!Matches({ reinterpret_cast<const std::uint8_t*>(REL::Offset(kContiguousGroups.rva).address()), kContiguousGroups.prefix.size() }, kContiguousGroups))
			stl::report_and_fail("Unrecognized VR shadow batch array layout. See CSX.log.");

		struct Hook
		{
			void** original;
			void* replacement;
		};
		const std::array hooks{
			Hook{ reinterpret_cast<void**>(&registerSorted), reinterpret_cast<void*>(&RegisterSorted) },
			Hook{ reinterpret_cast<void**>(&registerUnsorted), reinterpret_cast<void*>(&RegisterUnsorted) },
			Hook{ reinterpret_cast<void**>(&clearPasses), reinterpret_cast<void*>(&Clear<clearPasses>) },
			Hook{ reinterpret_cast<void**>(&clearMap), reinterpret_cast<void*>(&Clear<clearMap>) },
			Hook{ reinterpret_cast<void**>(&renderRange), reinterpret_cast<void*>(&RenderActiveRange) },
			Hook{ reinterpret_cast<void**>(&renderStep), reinterpret_cast<void*>(&RenderBatch) },
			Hook{ reinterpret_cast<void**>(&destroy), reinterpret_cast<void*>(&Destroy) }
		};
		for (std::size_t i = 0; i < hooks.size(); ++i)
			*hooks[i].original = reinterpret_cast<void*>(REL::Offset(kHookSites[i].rva).address());
		struct Operations
		{
			std::span<const Hook> hooks;
			long Begin() const { return DetourTransactionBegin(); }
			long UpdateThread() const { return DetourUpdateThread(GetCurrentThread()); }
			long Attach(void**, void*) const
			{
				for (const auto& hook : hooks) {
					const auto result = DetourAttach(hook.original, hook.replacement);
					if (result != NO_ERROR)
						return result;
				}
				return NO_ERROR;
			}
			long Abort() const { return DetourTransactionAbort(); }
			long Commit() const { return DetourTransactionCommit(); }
		};
		const auto result = Util::detail::AttachDetourTransaction(nullptr, nullptr, Operations{ hooks });
		if (result.error != NO_ERROR) {
			logger::critical("[VR shadow batch] Atomic hook installation failed: {}", result.error);
			stl::report_and_fail("VR shadow batch isolation could not be installed. See CSX.log.");
		}
		logger::info("[VR shadow batch] Installed lightless shadow-map submission isolation and batch retirement hooks");
	}
}
