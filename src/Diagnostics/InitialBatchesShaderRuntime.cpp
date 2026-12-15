#include "Diagnostics/InitialBatchesShaderRuntime.h"
#include <RE/B/BSRenderPass.h>
#include <RE/B/BSShader.h>
#include <exception>

namespace CSX::ProfilerRecording::InitialBatchesDetail
{
	namespace
	{
		std::atomic_flag shaderObserversBusy = ATOMIC_FLAG_INIT;
		struct ShaderTargets
		{
			std::array<void**, kShaderTypes> tables{
				reinterpret_cast<void**>(RE::VTABLE_BSLightingShader[0].address()), reinterpret_cast<void**>(RE::VTABLE_BSGrassShader[0].address()),
				reinterpret_cast<void**>(RE::VTABLE_BSDistantTreeShader[0].address()), reinterpret_cast<void**>(RE::VTABLE_BSEffectShader[0].address()),
				reinterpret_cast<void**>(RE::VTABLE_BSWaterShader[0].address()), reinterpret_cast<void**>(RE::VTABLE_BSSkyShader[0].address()),
				reinterpret_cast<void**>(RE::VTABLE_BSParticleShader[0].address()), reinterpret_cast<void**>(RE::VTABLE_BSBloodSplatterShader[0].address())
			};
			std::array<std::array<void*, kShaderStages>, kShaderTypes> functions{};
			ShaderTargets()
			{
				for (size_t shader = 0; shader < tables.size(); ++shader)
					std::copy_n(tables[shader] + 2, kShaderStages, functions[shader].begin());
			}
		};
		ShaderTargets& Originals()
		{
			// Original destinations outlive calls that entered while their slots were being restored.
			static ShaderTargets targets;
			return targets;
		}
		template <size_t Shader, size_t Slot, class Function, class... Args>
		decltype(auto) Observe(ShaderInterval interval, Args... args)
		{
			const auto original = reinterpret_cast<Function>(Originals().functions[Shader][Slot]);
			auto* capture = Active();
			if (!capture || !capture->shaderObserversActive)
				return original(args...);
			if (capture->shaderScopes == kMaximumShaderScopes) {
				++capture->omittedShaderScopes;
				return original(args...);
			}
			++capture->shaderScopes;
			interval.shader = Shader;
			interval.stage = static_cast<Stage>(static_cast<size_t>(Stage::SetupTechnique) + Slot);
			CpuStageScope<Capture> timing(*capture, static_cast<size_t>(interval.stage));
			struct Retain
			{
				Capture& capture;
				CpuStageScope<Capture>& timing;
				ShaderInterval interval;
				~Retain()
				{
					if (timing.Finish()) {
						interval.start = timing.start;
						interval.end = timing.end;
						RetainLongest(capture.longestShaders, capture.longestShaderCount, capture.shortestShader, interval);
					}
				}
			} retain{ *capture, timing, interval };
			return original(args...);
		}
		template <size_t Shader>
		struct Observer
		{
			static bool SetupTechnique(RE::BSShader* shader, uint32_t technique)
			{
				return Observe<Shader, 0, decltype(&SetupTechnique)>({ .technique = technique }, shader, technique);
			}
			static void RestoreTechnique(RE::BSShader* shader, uint32_t technique)
			{
				Observe<Shader, 1, decltype(&RestoreTechnique)>({ .technique = technique }, shader, technique);
			}
			template <size_t Slot>
			static void Material(RE::BSShader* shader, const RE::BSShaderMaterial* material)
			{
				Observe<Shader, Slot, decltype(&Material<Slot>)>({ .material = reinterpret_cast<uintptr_t>(material) }, shader, material);
			}
			template <size_t Slot>
			static void Geometry(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t flags)
			{
				Observe<Shader, Slot, decltype(&Geometry<Slot>)>({ .technique = pass ? pass->passEnum : 0, .geometry = reinterpret_cast<uintptr_t>(pass ? pass->geometry : nullptr) }, shader, pass, flags);
			}
			static auto Functions()
			{
				return std::array<void*, kShaderStages>{ reinterpret_cast<void*>(SetupTechnique), reinterpret_cast<void*>(RestoreTechnique),
					reinterpret_cast<void*>(Material<2>), reinterpret_cast<void*>(Material<3>), reinterpret_cast<void*>(Geometry<4>), reinterpret_cast<void*>(Geometry<5>) };
			}
		};
	}

	ShaderObservers::ShaderObservers(Capture* value) noexcept : capture(value)
	{
		if (!capture || Active() != capture)
			return;
		capture->shaderObserversRequested = true;
		if (shaderObserversBusy.test_and_set(std::memory_order_acquire)) {
			for (auto& hook : capture->shaderHooks) hook.installError = ERROR_BUSY;
			return;
		}
		owns = true;
		const auto start = capture->clock();
		static bool failureReported = false;
		try {
			const auto& targets = Originals();
			failureReported = false;
			const std::array replacements{ Observer<0>::Functions(), Observer<1>::Functions(), Observer<2>::Functions(), Observer<3>::Functions(),
				Observer<4>::Functions(), Observer<5>::Functions(), Observer<6>::Functions(), Observer<7>::Functions() };
			for (size_t shader = 0; shader < kShaderTypes; ++shader)
				for (size_t slot = 0; slot < kShaderStages; ++slot) {
					const auto index = shader * kShaderStages + slot;
					auto& hook = hooks[index];
					hook.emplace(targets.tables[shader] + slot + 2, targets.functions[shader][slot], replacements[shader][slot]);
					capture->shaderHooks[index].installed = hook->installed;
					capture->shaderHooks[index].installError = hook->installError;
				}
			capture->shaderObserversActive = true;
		} catch (const std::exception& error) {
			for (auto& hook : capture->shaderHooks) hook.installError = ERROR_NOT_SUPPORTED;
			if (!std::exchange(failureReported, true))
				logger::warn("Initial batch shader observers unavailable: {}", error.what());
		} catch (...) {
			for (auto& hook : capture->shaderHooks) hook.installError = ERROR_NOT_SUPPORTED;
			if (!std::exchange(failureReported, true))
				logger::warn("Initial batch shader observer initialization failed");
		}
		const auto end = capture->clock();
		capture->shaderInstallTicks = start > 0 && end >= start ? end - start : -1;
	}

	ShaderObservers::~ShaderObservers()
	{
		if (!owns)
			return;
		capture->shaderObserversActive = false;
		const auto start = capture->clock();
		for (size_t i = hooks.size(); i-- > 0;) {
			if (!hooks[i])
				continue;
			hooks[i]->Restore();
			auto& status = capture->shaderHooks[i];
			status.restoreError = hooks[i]->restoreError;
			status.protectionError = hooks[i]->protectionError;
			if (status.restoreError || status.protectionError)
				logger::error("Initial batch shader observer {} restoration failed: pointer={}, protection={}", i, status.restoreError, status.protectionError);
		}
		const auto end = capture->clock();
		capture->shaderRestoreTicks = start > 0 && end >= start ? end - start : -1;
		shaderObserversBusy.clear(std::memory_order_release);
	}
}
