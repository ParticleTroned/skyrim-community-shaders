#include <atomic>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

using json = nlohmann::json;
using Defines = std::vector<std::pair<const char*, const char*>>;

struct ID3D11ComputeShader
{
	std::string filename;
	Defines defines;
};
struct D3D_SHADER_MACRO
{
	const char* Name;
	const char* Definition;
};
namespace winrt
{
	template <class T>
	struct com_ptr : std::unique_ptr<T>
	{
		using std::unique_ptr<T>::operator=;
		void attach(T* value) { this->reset(value); }
	};
}
namespace REL
{
	struct Module
	{
		static inline bool vr = true;
		static bool IsVR() { return vr; }
	};
}
namespace logger
{
	template <class... Args>
	void warn(Args&&...)
	{}
	template <class... Args>
	void info(Args&&...)
	{}
}
namespace globals
{
	struct ShaderCache
	{
		bool IsDiskCacheActive() const { return false; }
		bool IsSkipUnchangedShaders() const { return false; }
	} shaderCacheStorage;
	auto* shaderCache = &shaderCacheStorage;
}

bool HasDefine(const Defines& defines, std::string_view name)
{
	for (const auto& define : defines)
		if (name == define.first)
			return true;
	return false;
}
namespace Util
{
	struct ShaderCompileTiming
	{};
	namespace ShaderDefines
	{
		std::string Serialize(const std::vector<D3D_SHADER_MACRO>&)
		{
			throw std::logic_error("unexpected disk cache preparation");
		}
	}
	bool PrecacheShader(const std::filesystem::path::value_type*, const Defines&, const char*)
	{
		throw std::logic_error("unexpected disk cache preparation");
	}
	int compileCalls = 0;
	int optionalCalls = 0;
	int failure = 0;
	bool failGI = false;
	int requiredFailure = 0;
	ID3D11ComputeShader* CompileShader(const std::filesystem::path::value_type* path, const Defines& defines, const char*, const char*, ShaderCompileTiming*)
	{
		++compileCalls;
		const auto filename = std::filesystem::path(path).filename().string();
		if (filename == "giOCUEffect.cs.hlsl") {
			++optionalCalls;
			if (HasDefine(defines, "GI") == failGI) {
				if (failure == 1)
					return nullptr;
				if (failure == 2)
					throw std::runtime_error("injected optional compiler failure");
			}
		} else if (filename == "gi.cs.hlsl") {
			if (requiredFailure == 1)
				return nullptr;
			if (requiredFailure == 2)
				throw std::runtime_error("injected required compiler failure");
		}
		return new ID3D11ComputeShader{ filename, defines };
	}
}

// Only compiler/engine boundaries are substituted; compile the production
// batch, setting transition and DevBench handler below without reimplementing them.
struct ScreenSpaceGI
{
	struct Settings
	{
		bool Enabled = true, ExperimentalOCUEffectFoveation = true;
		int ResolutionMode = 0;
		bool EnableTemporalDenoiser = true, EnableGI = true;
		bool EnableExperimentalSpecularGI = false, EnableAdaptiveSampling = true;
	} settings;
	bool loaded = true, resources = true, recompileFlag = false;
	std::atomic_bool queuedResetHistory{ false }, ocuEffectActive{ false };
	std::atomic<const char*> ocuEffectStatus{ "disabled" };
	winrt::com_ptr<ID3D11ComputeShader> prefilterDepthsCompute, prefilterNormalCompute, prefilterNormalAOOnlyCompute,
		prefilterRadianceCompute, radianceDisoccAOOnlyCompute, radianceDisoccCompute,
		giAOOnlyCompute, giCompute, centerGIMaskedAOOnlyCompute, centerGIMaskedCompute,
		upsampleAOOnlyCompute, upsampleCompute, centerBlendAOOnlyCompute, centerBlendCompute,
		giAOOnlyOCUEffectCompute, giOCUEffectCompute, giAOOnlyEye0OnlyCompute, giEye0OnlyCompute,
		reprojectAOOnlyCompute, reprojectCompute, stereoSyncAOOnlyCompute, stereoSyncCompute,
		centerStereoSyncAOOnlyCompute, centerStereoSyncCompute, blurCompute;
	bool HasGIResources() const { return resources; }
	bool IsGIActive() const { return settings.EnableGI && HasGIResources(); }
	bool IsSpecularGIActive() const { return IsGIActive() && settings.EnableExperimentalSpecularGI; }
	bool CompileComputeShaders(Util::ShaderCompileTiming* timing = nullptr, bool prepareCache = false);
	bool RequiredShadersOK() const;
	bool PrewarmShaders(Util::ShaderCompileTiming* timing = nullptr);
	void SetOCUEffectFoveationEnabled(bool enabled);
};
// These compiler/readiness scenarios use normal AO/GI without a shared mask.
bool IsRuntimeFoveatedActive(const ScreenSpaceGI::Settings&) { return false; }
float ResolveFoveatedSharedMaskScale(const ScreenSpaceGI::Settings&) { return 0.0f; }
#include "ocu_setting_under_test.h"
#include "ocu_shader_batch_under_test.h"

namespace globals
{
	namespace features
	{
		ScreenSpaceGI screenSpaceGI;
	}
	namespace game
	{
		bool& isVR = REL::Module::vr;
	}
}
int mainThreadCalls = 0;
json RunOnMainThread(std::function<json()> run)
{
	++mainThreadCalls;
	return run();
}
#include "ocu_devbench_under_test.h"

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

void TestShaderFailures()
{
	for (bool gi : { false, true }) {
		for (int failure : { 1, 2 }) {
			ScreenSpaceGI effect;
			Util::failure = 0;
			Require(effect.CompileComputeShaders(), "initial compile failed");
			Util::failure = failure;
			Util::failGI = gi;
			effect.recompileFlag = true;
			Require(effect.PrewarmShaders() && !effect.recompileFlag && effect.RequiredShadersOK(), "optional failure blocked native batch or caused retry loop");
			Require(effect.giCompute && effect.giAOOnlyCompute && effect.prefilterDepthsCompute, "native fallback was discarded");
			Require(static_cast<bool>(effect.giOCUEffectCompute) != gi && static_cast<bool>(effect.giAOOnlyOCUEffectCompute) == gi,
				"optional failure retained stale shader or discarded the independent variant");
		}
	}
	Util::failure = 0;
}

void TestRequiredPrewarmFailures()
{
	for (bool resources : { false, true })
		for (int failure : { 1, 2 }) {
			ScreenSpaceGI effect;
			effect.resources = resources;
			effect.settings.EnableGI = false;
			effect.settings.EnableTemporalDenoiser = false;
			Require(effect.PrewarmShaders() && effect.RequiredShadersOK(), "initial required cohort failed");
			const int previousCalls = Util::compileCalls;
			Require(effect.PrewarmShaders() && Util::compileCalls == previousCalls, "ready cohort was recompiled");

			effect.settings.ResolutionMode = failure;
			effect.settings.EnableGI = true;
			effect.settings.EnableTemporalDenoiser = true;
			effect.recompileFlag = true;
			Util::requiredFailure = failure;
			Util::optionalCalls = 0;
			Require(!effect.PrewarmShaders() && !effect.recompileFlag, "required failure escaped or caused a draw retry loop");
			Require(!effect.RequiredShadersOK(), "failed prewarm admitted the previous quality cohort");
			for (auto* shader : {
					 effect.prefilterDepthsCompute.get(), effect.prefilterNormalCompute.get(), effect.prefilterNormalAOOnlyCompute.get(),
					 effect.prefilterRadianceCompute.get(), effect.radianceDisoccAOOnlyCompute.get(), effect.radianceDisoccCompute.get(),
					 effect.giAOOnlyCompute.get(), effect.giCompute.get(), effect.centerGIMaskedAOOnlyCompute.get(), effect.centerGIMaskedCompute.get(),
					 effect.upsampleAOOnlyCompute.get(), effect.upsampleCompute.get(), effect.centerBlendAOOnlyCompute.get(), effect.centerBlendCompute.get(),
					 effect.giAOOnlyOCUEffectCompute.get(), effect.giOCUEffectCompute.get(), effect.giAOOnlyEye0OnlyCompute.get(), effect.giEye0OnlyCompute.get(),
					 effect.reprojectAOOnlyCompute.get(), effect.reprojectCompute.get(), effect.stereoSyncAOOnlyCompute.get(), effect.stereoSyncCompute.get(),
					 effect.centerStereoSyncAOOnlyCompute.get(), effect.centerStereoSyncCompute.get(), effect.blurCompute.get() })
				Require(!shader, "failed prewarm retained a usable shader from a previous or partial cohort");
			Require(Util::optionalCalls == 0, "failed required batch attempted optional permutations");

			Util::requiredFailure = 0;
			Require(effect.PrewarmShaders() && effect.RequiredShadersOK(), "explicit prewarm retry could not recover");
			Require(HasDefine(effect.giAOOnlyCompute->defines, failure == 1 ? "HALF_RES" : "QUARTER_RES") &&
						HasDefine(effect.giAOOnlyCompute->defines, "TEMPORAL_DENOISER"), "retry reused the previous quality permutation");
			Require(!resources || (effect.giCompute && HasDefine(effect.giCompute->defines, "GI")), "retry omitted newly requested GI");
		}
}

void TestPermutations()
{
	for (bool vr : { false, true })
		for (bool enabled : { false, true })
			for (bool resources : { false, true })
				for (int resolution : { 0, 1, 2 })
					for (bool temporal : { false, true })
						for (bool adaptive : { false, true }) {
							REL::Module::vr = vr;
							ScreenSpaceGI effect;
							effect.resources = resources;
							effect.settings = { true, enabled, resolution, temporal, true, false, adaptive };
							Require(effect.CompileComputeShaders(), "permutation compile failed");
							Require(static_cast<bool>(effect.giOCUEffectCompute) == (vr && enabled && resources), "GI variant eligibility wrong");
							Require(static_cast<bool>(effect.giAOOnlyOCUEffectCompute) == (vr && enabled), "AO variant eligibility wrong");
							for (auto* shader : { effect.giOCUEffectCompute.get(), effect.giAOOnlyOCUEffectCompute.get() }) {
								if (!shader)
									continue;
								Require(HasDefine(shader->defines, "VR") && HasDefine(shader->defines, "HALF_RES") == (resolution == 1) &&
											HasDefine(shader->defines, "QUARTER_RES") == (resolution == 2) &&
											HasDefine(shader->defines, "TEMPORAL_DENOISER") == temporal && HasDefine(shader->defines, "ADAPTIVE_SAMPLING") == adaptive &&
											HasDefine(shader->defines, "GI") == (shader == effect.giOCUEffectCompute.get()),
									"optional and native compilation policies diverged");
							}
							effect.settings.ExperimentalOCUEffectFoveation = false;
							Require(effect.CompileComputeShaders() && !effect.giOCUEffectCompute && !effect.giAOOnlyOCUEffectCompute, "disabled permutation retained optional shaders");
						}
}

void TestNormalPrefilterProfiles()
{
	for (bool vr : { false, true })
		for (bool resources : { false, true })
			for (bool gi : { false, true })
				for (int resolution : { 0, 1, 2 }) {
					REL::Module::vr = vr;
					ScreenSpaceGI effect;
					effect.resources = resources;
					effect.settings.EnableGI = gi;
					effect.settings.ResolutionMode = resolution;
					Require(effect.CompileComputeShaders(), "normal profile compilation failed");
					Require(effect.prefilterNormalAOOnlyCompute && !HasDefine(effect.prefilterNormalAOOnlyCompute->defines, "GI"),
						"AO normal mip0 requires its independent shader");
					Require(static_cast<bool>(effect.prefilterNormalCompute) == resources, "GI normal chain ignored the resource profile");
					for (auto* shader : { effect.prefilterNormalAOOnlyCompute.get(), effect.prefilterNormalCompute.get() }) {
						if (!shader)
							continue;
						Require(HasDefine(shader->defines, "GI") == (shader == effect.prefilterNormalCompute.get()) &&
									HasDefine(shader->defines, "VR") == vr &&
									HasDefine(shader->defines, "HALF_RES") == (resolution == 1) &&
									HasDefine(shader->defines, "QUARTER_RES") == (resolution == 2) &&
									!HasDefine(shader->defines, "TEMPORAL_DENOISER"),
							"normal profile inherited unrelated settings or lost its sampling permutation");
					}
					effect.resources = false;
					Require(effect.CompileComputeShaders() && !effect.prefilterNormalCompute && effect.prefilterNormalAOOnlyCompute,
						"AO profile retained an unused GI normal shader");
				}
}

void TestDevBench()
{
	auto& effect = globals::features::screenSpaceGI;
	REL::Module::vr = true;
	effect.settings.ExperimentalOCUEffectFoveation = false;
	json request = { { "action", "set_ocu_foveation" } };
	Require(BuildOCUEffectFoveationResult(request).contains("error") && mainThreadCalls == 0, "missing boolean accepted");
	for (const json& invalid : { json(nullptr), json(1), json("true"), json::array(), json::object() }) {
		request["enabled"] = invalid;
		Require(BuildOCUEffectFoveationResult(request).contains("error") && mainThreadCalls == 0, "invalid boolean reached mutation");
	}
	request["enabled"] = true;
	for (bool vr : { false, true }) {
		REL::Module::vr = vr;
		effect.loaded = !vr;
		Require(BuildOCUEffectFoveationResult(request).contains("error") && !effect.settings.ExperimentalOCUEffectFoveation, "unavailable runtime accepted mutation");
	}
	effect.loaded = true;
	Require(BuildOCUEffectFoveationResult(request).at("requested") == true && effect.recompileFlag && effect.queuedResetHistory,
		"enable did not stage shaders and history reset");
	effect.recompileFlag = false;
	effect.queuedResetHistory = false;
	BuildOCUEffectFoveationResult(request);
	Require(!effect.recompileFlag && !effect.queuedResetHistory, "idempotent request recompiled shaders");
	effect.ocuEffectActive = true;
	const auto status = BuildOCUEffectFoveationResult({ { "action", "ocu_foveation" } });
	Require(status.at("active") == true && !effect.recompileFlag, "inspection mutated setting");
	request["enabled"] = false;
	Require(BuildOCUEffectFoveationResult(request).at("active") == false && !effect.ocuEffectActive && effect.recompileFlag && effect.queuedResetHistory,
		"disable retained active telemetry or history");
}

int main()
{
	try {
		TestShaderFailures();
		TestRequiredPrewarmFailures();
		TestPermutations();
		TestNormalPrefilterProfiles();
		TestDevBench();
		std::cout << "PASS: optional failure isolation, required prewarm failure/recovery, 96 shader configurations and OCU-disable rebuilds, 24 normal profiles and DevBench setting lifecycle\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
