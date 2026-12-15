#include "Diagnostics/SkylightingDetailRuntime.h"
#include "Features/Skylighting.h"
#include "Utils/ScopedVirtualFunctionOverride.h"

#include <RE/B/BSGeometryListCullingProcess.h>
#include <RE/B/BSShaderAccumulator.h>
#include <RE/P/Precipitation.h>
#include <optional>

namespace CSX::ProfilerRecording::SkylightingSetupDetail
{
	namespace
	{
		std::atomic_flag observerBusy = ATOMIC_FLAG_INIT;
		int64_t ReadClock() noexcept
		{
			LARGE_INTEGER time{};
			return QueryPerformanceCounter(&time) ? time.QuadPart : 0;
		}
		using CollectionFunction = void (*)(RE::BSCullingProcess*, const RE::NiCamera*, RE::NiAVObject*, RE::NiVisibleArray*);
		using AppendFunction = void (*)(RE::BSCullingProcess*, RE::BSGeometry&, int32_t);
		using StartFunction = void (*)(RE::BSShaderAccumulator*, RE::NiCamera*);
		using RegisterFunction = void (*)(RE::BSShaderAccumulator*, RE::NiVisibleArray&);

		struct Targets
		{
			void** culler = reinterpret_cast<void**>(RE::VTABLE_BSGeometryListCullingProcess[0].address());
			void** accumulator = reinterpret_cast<void**>(RE::VTABLE_BSShaderAccumulator[0].address());
			void** property = reinterpret_cast<void**>(RE::VTABLE_BSLightingShaderProperty[0].address());
			CollectionFunction collection = reinterpret_cast<CollectionFunction>(culler[0x17]);
			AppendFunction append = reinterpret_cast<AppendFunction>(culler[0x19]);
			StartFunction start = reinterpret_cast<StartFunction>(accumulator[0x25]);
			RegisterFunction registerObjects = reinterpret_cast<RegisterFunction>(accumulator[0x27]);
		};
		Targets& OriginalTargets()
		{
			// Published targets have process lifetime, including calls entering during restoration.
			static Targets targets;
			return targets;
		}
		template <Stage stage, class Function>
		void Observe(const void* owner, Function&& function)
		{
			auto* context = Active();
			const bool matches = context && owner == (stage == Stage::SceneCollection || stage == Stage::GeometryAppend ? context->culler : context->accumulator);
			if (matches)
				Measure<true>(&context->capture, stage, std::forward<Function>(function));
			else
				function();
		}
		void Collect(RE::BSCullingProcess* culler, const RE::NiCamera* camera, RE::NiAVObject* scene, RE::NiVisibleArray* visible)
		{
			Observe<Stage::SceneCollection>(culler, [&] { OriginalTargets().collection(culler, camera, scene, visible); });
		}
		void Append(RE::BSCullingProcess* culler, RE::BSGeometry& geometry, int32_t group)
		{
			Observe<Stage::GeometryAppend>(culler, [&] { OriginalTargets().append(culler, geometry, group); });
		}
		void Start(RE::BSShaderAccumulator* accumulator, RE::NiCamera* camera)
		{
			Observe<Stage::AccumulatorStart>(accumulator, [&] { OriginalTargets().start(accumulator, camera); });
		}
		void Register(RE::BSShaderAccumulator* accumulator, RE::NiVisibleArray& visible)
		{
			Observe<Stage::AccumulatorRegister>(accumulator, [&] { OriginalTargets().registerObjects(accumulator, visible); });
		}

		class Hooks
		{
		public:
			Hooks(Capture& capture, const Context& context) : capture(capture)
			{
				const auto begin = capture.clock();
				Targets* available = nullptr;
				static bool targetFailureLogged = false;
				try {
					available = &OriginalTargets();
					targetFailureLogged = false;
				} catch (const std::exception& error) {
					if (!std::exchange(targetFailureLogged, true))
						logger::warn("Skylighting setup observers unavailable: {}", error.what());
					for (auto& hook : capture.hooks)
						hook.installError = ERROR_NOT_SUPPORTED;
					capture.hookInstallTicks = -1;
					return;
				}
				const auto& targets = *available;
				const bool knownCuller = context.culler && *static_cast<void** const*>(context.culler) == targets.culler;
				const bool knownAccumulator = context.accumulator && *static_cast<void** const*>(context.accumulator) == targets.accumulator;
				Install(0, knownCuller, targets.culler + 0x17, reinterpret_cast<void*>(targets.collection), reinterpret_cast<void*>(Collect));
				Install(1, knownCuller, targets.culler + 0x19, reinterpret_cast<void*>(targets.append), reinterpret_cast<void*>(Append));
				Install(2, knownAccumulator, targets.accumulator + 0x25, reinterpret_cast<void*>(targets.start), reinterpret_cast<void*>(Start));
				Install(3, knownAccumulator, targets.accumulator + 0x27, reinterpret_cast<void*>(targets.registerObjects), reinterpret_cast<void*>(Register));
				using Property = Skylighting::BSLightingShaderProperty_GetPrecipitationOcclusionMapRenderPassesImpl;
				Install(kPropertyHook, context.accumulator != nullptr, targets.property + 0x2D, reinterpret_cast<void*>(Property::thunk<false>), reinterpret_cast<void*>(Property::DetailedThunk));
				const auto end = capture.clock();
				capture.hookInstallTicks = begin > 0 && end >= begin ? end - begin : -1;
			}
			~Hooks()
			{
				const auto begin = capture.clock();
				// Slots can share a page; restore protection in reverse acquisition order.
				for (size_t i = hooks.size(); i-- > 0;) {
					if (!hooks[i])
						continue;
					hooks[i]->Restore();
					auto& status = capture.hooks[i];
					status.restoreError = hooks[i]->restoreError;
					status.protectionError = hooks[i]->protectionError;
					if (status.restoreError || status.protectionError) {
						capture.collectionComplete = false;
						logger::error("Skylighting setup observer {} restoration failed: pointer={}, protection={}", kStageNames[i], status.restoreError, status.protectionError);
					}
				}
				const auto end = capture.clock();
				capture.hookRestoreTicks = begin > 0 && end >= begin ? end - begin : -1;
			}

		private:
			void Install(size_t index, bool supported, void** slot, void* expected, void* replacement)
			{
				if (!supported) {
					capture.hooks[index].installError = ERROR_NOT_SUPPORTED;
					return;
				}
				hooks[index].emplace(slot, expected, replacement);
				capture.hooks[index].installed = hooks[index]->installed;
				capture.hooks[index].installError = hooks[index]->installError;
			}
			Capture& capture;
			std::array<std::optional<Util::ScopedVirtualFunctionOverride>, kHookCount> hooks;
		};
	}
}

namespace CSX::ProfilerRecording::SkylightingDetail
{
	void RunMaskSetup(const std::shared_ptr<Capture>& capture, RE::Precipitation* precipitation)
	{
		if (!capture || !WorldDetail::IsActiveOnOwnerThread() || !SkylightingSetupDetail::IsCurrent(capture->setupCpu)) {
			const SkylightingSetupDetail::Activation suspended(nullptr);
			Run<MaskSetup, true>(capture, [&] { precipitation->SetupMask(); });
			return;
		}
		namespace Setup = SkylightingSetupDetail;
		auto& detail = capture->setupCpu;
		detail.requested = true;
		const SKSE::stl::scope_exit finish([&]() noexcept { detail.finished = true; });
		// A nested or concurrent setup must not borrow another capture's temporary table ownership.
		if (Setup::active || Setup::observerBusy.test_and_set(std::memory_order_acquire)) {
			for (auto& hook : detail.hooks)
				hook.installError = ERROR_BUSY;
			const Setup::Activation suspended(nullptr);
			Run<MaskSetup, true>(capture, [&] { precipitation->SetupMask(); });
			detail.completed = true;
			return;
		}
		const SKSE::stl::scope_exit releaseObservers([]() noexcept { Setup::observerBusy.clear(std::memory_order_release); });
		detail.process = GetCurrentProcessId();
		detail.thread = GetCurrentThreadId();
		detail.clock = Setup::ReadClock;
		LARGE_INTEGER frequency{};
		if (QueryPerformanceFrequency(&frequency))
			detail.frequency = frequency.QuadPart;
		Setup::Context context{ detail, precipitation->occlusionData.cullingProcess, precipitation->occlusionData.accumulator.get() };
		const Setup::Hooks hooks(detail, context);
		Run<MaskSetup, true>(capture, [&] {
			detail.start = detail.clock();
			const Setup::Activation activation(&context);
			const SKSE::stl::scope_exit end([&]() noexcept {
				detail.end = detail.clock();
				detail.collectionComplete = Setup::IsCurrent(detail);
			});
			precipitation->SetupMask();
			detail.completed = true;
		});
	}
}
