#include "Features/ScreenSpaceGIFoveationPolicy.h"

#include <algorithm>
#include <array>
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
struct float2
{
	float x = 0.0f, y = 0.0f;
};
namespace ScreenSpaceGIDetail
{
	struct FoveatedMask;
}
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
		bool EnableStereoSync = false, UseStereoReproject = false, EnableBlur = true;
	} settings;
	bool loaded = true, resources = true, recompileFlag = false;
	std::atomic_bool queuedResetHistory{ false }, ocuEffectActive{ false };
	std::atomic<const char*> ocuEffectStatus{ "disabled" };
	winrt::com_ptr<ID3D11ComputeShader> prefilterDepthsCompute, prefilterNormalCompute, prefilterNormalAOOnlyCompute,
		prefilterRadianceCompute, radianceDisoccAOOnlyCompute, radianceDisoccCompute,
		giAOOnlyCompute, giCompute, centerGIMaskedAOOnlyCompute,
		upsampleAOOnlyCompute, upsampleCompute, centerBlendAOOnlyCompute,
		giAOOnlyOCUEffectCompute, giOCUEffectCompute, giAOOnlyEye0OnlyCompute, giEye0OnlyCompute,
		reprojectAOOnlyCompute, reprojectCompute, stereoSyncAOOnlyCompute, stereoSyncCompute,
		blurCompute;
	struct Texture
	{
		bool srv = true, uav = true;
	};
	std::unique_ptr<Texture> texNoise = std::make_unique<Texture>(), texWorkingDepth = std::make_unique<Texture>(),
							 texNormal = std::make_unique<Texture>(), texCenterAo = std::make_unique<Texture>(),
							 texPrevGeo = std::make_unique<Texture>(), texRadiance = std::make_unique<Texture>(), texRadianceTemp = std::make_unique<Texture>();
	std::array<std::unique_ptr<Texture>, 2> texAo{ std::make_unique<Texture>(), std::make_unique<Texture>() },
		texAccumFrames{ std::make_unique<Texture>(), std::make_unique<Texture>() },
		texIlY{ std::make_unique<Texture>(), std::make_unique<Texture>() },
		texIlCoCg{ std::make_unique<Texture>(), std::make_unique<Texture>() },
		texGiSpecular{ std::make_unique<Texture>(), std::make_unique<Texture>() };
	bool ssgiCB = true, pointClampSampler = true, linearClampSampler = true;
	std::array<bool, 5> uavNormal{ true, true, true, true, true },
		uavWorkingDepth{ true, true, true, true, true }, uavRadiance{ true, true, true, true, true };
	bool UseStereoReprojection(bool runGI) const;
	bool ShadersOK(const ScreenSpaceGIDetail::FoveatedMask&, bool runGI, bool useStereoReproject) const;
	bool HasGIResources() const { return resources; }
	bool IsGIActive() const { return settings.EnableGI && HasGIResources(); }
	bool IsSpecularGIActive() const { return IsGIActive() && settings.EnableExperimentalSpecularGI; }
	bool CompileComputeShaders(Util::ShaderCompileTiming* timing = nullptr, bool prepareCache = false);
	bool RequiredShadersOK() const;
	bool PrewarmShaders(Util::ShaderCompileTiming* timing = nullptr);
	void SetOCUEffectFoveationEnabled(bool enabled);
};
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
					 effect.giAOOnlyCompute.get(), effect.giCompute.get(), effect.centerGIMaskedAOOnlyCompute.get(),
					 effect.upsampleAOOnlyCompute.get(), effect.upsampleCompute.get(), effect.centerBlendAOOnlyCompute.get(),
					 effect.giAOOnlyOCUEffectCompute.get(), effect.giOCUEffectCompute.get(), effect.giAOOnlyEye0OnlyCompute.get(), effect.giEye0OnlyCompute.get(),
					 effect.reprojectAOOnlyCompute.get(), effect.reprojectCompute.get(), effect.stereoSyncAOOnlyCompute.get(), effect.stereoSyncCompute.get(),
					 effect.blurCompute.get() })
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

void TestActiveRouteReadiness()
{
	REL::Module::vr = true;
	const FoveatedMask regular{};
	FoveatedMask masked{ .status = { true, ScreenSpaceGIFoveation::BlockReason::None }, .scale = .7f };
	ScreenSpaceGI effect;
	effect.resources = false;
	effect.settings.EnableGI = false;
	effect.settings.EnableTemporalDenoiser = false;
	Require(effect.CompileComputeShaders(), "masked route compilation failed");
	effect.texNormal.reset();
	effect.texPrevGeo.reset();
	effect.texAccumFrames[0].reset();
	effect.texAccumFrames[1].reset();
	effect.texCenterAo.reset();
	effect.prefilterNormalAOOnlyCompute = nullptr;
	effect.radianceDisoccAOOnlyCompute = nullptr;
	effect.giAOOnlyCompute = nullptr;
	effect.centerBlendAOOnlyCompute = nullptr;
	effect.upsampleAOOnlyCompute = nullptr;
	effect.giAOOnlyEye0OnlyCompute = nullptr;
	effect.reprojectAOOnlyCompute = nullptr;
	effect.stereoSyncAOOnlyCompute = nullptr;
	Require(effect.ShadersOK(masked, false, false) && !effect.RequiredShadersOK(),
		"Hard masked AO must ignore inactive routes while prewarm requires its complete cohort");
	effect.uavWorkingDepth[4] = false;
	Require(!effect.ShadersOK(masked, false, false), "Masked AO admitted incomplete source depth preparation");
	effect.uavWorkingDepth[4] = true;
	effect.texAo[1]->uav = false;
	Require(!effect.ShadersOK(masked, false, false), "Masked AO admitted an incomplete output pair");
	effect.texAo[1]->uav = true;
	masked.feather = .05f;
	Require(!effect.ShadersOK(masked, false, false), "Fractional masked AO lost its blend dependency");
	effect.texCenterAo = std::make_unique<ScreenSpaceGI::Texture>();
	effect.centerBlendAOOnlyCompute.attach(new ID3D11ComputeShader{});
	Require(effect.ShadersOK(masked, false, false), "Fractional masked AO rejected its complete blend route");

	ScreenSpaceGI standard;
	standard.settings.EnableGI = false;
	standard.settings.EnableTemporalDenoiser = false;
	Require(standard.CompileComputeShaders(), "regular route compilation failed");
	standard.texPrevGeo.reset();
	standard.texAccumFrames[0].reset();
	standard.texAccumFrames[1].reset();
	Require(standard.ShadersOK(regular, false, false), "Stateless AO required unused history");
	standard.settings.EnableTemporalDenoiser = true;
	Require(!standard.ShadersOK(regular, false, false), "Temporal AO admitted absent history");
	standard.texPrevGeo = std::make_unique<ScreenSpaceGI::Texture>();
	standard.texAccumFrames[0] = std::make_unique<ScreenSpaceGI::Texture>();
	standard.texAccumFrames[1] = std::make_unique<ScreenSpaceGI::Texture>();
	Require(standard.ShadersOK(regular, false, false), "Temporal AO rejected available history");
	standard.settings.EnableTemporalDenoiser = false;
	standard.settings.EnableStereoSync = standard.settings.UseStereoReproject = true;
	Require(standard.UseStereoReprojection(false) && standard.ShadersOK(regular, false, true),
		"Regular stereo reprojection lost its selected route");
	standard.reprojectAOOnlyCompute = nullptr;
	Require(!standard.UseStereoReprojection(false) && standard.ShadersOK(regular, false, false),
		"Missing optional reprojection must preserve stereo-sync fallback");
	standard.stereoSyncAOOnlyCompute = nullptr;
	Require(!standard.ShadersOK(regular, false, false), "Stereo sync admitted a missing active shader");
	standard.settings.EnableStereoSync = false;
	standard.upsampleAOOnlyCompute = nullptr;
	Require(standard.ShadersOK(regular, false, false), "Full resolution required an inactive upsample");
	standard.settings.ResolutionMode = 1;
	Require(!standard.ShadersOK(regular, false, false), "Reduced resolution admitted a missing upsample");

	ScreenSpaceGI locationGated;
	locationGated.settings.EnableTemporalDenoiser = false;
	Require(locationGated.CompileComputeShaders(), "location-gated route compilation failed");
	locationGated.texRadiance.reset();
	locationGated.texRadianceTemp.reset();
	Require(locationGated.ShadersOK(regular, false, false), "Location-gated GI required unused radiance");
	locationGated.texIlY[1].reset();
	Require(!locationGated.ShadersOK(regular, false, false), "Location-gated GI admitted an absent neutral-clear output");
	locationGated.settings.EnableGI = false;
	Require(locationGated.ShadersOK(regular, false, false), "AO-only route required unused GI clear targets");
}

namespace MaskedSubmission
{
	using uint = unsigned;
	using FLOAT = float;
	struct Texture
	{
		std::unique_ptr<unsigned> srv, uav, resource;
		explicit Texture(unsigned id) : srv(std::make_unique<unsigned>(id)), uav(std::make_unique<unsigned>(id)), resource(std::make_unique<unsigned>(id)) {}
	};
	namespace REX::W32
	{
		unsigned* AsReal(unsigned* view) { return view; }
	}
	struct Trace
	{
		std::vector<unsigned> clears, dispatches;
		std::vector<std::pair<unsigned, unsigned>> copies;
		unsigned* output = nullptr;
		void ClearUnorderedAccessViewFloat(unsigned* view, const float*) { clears.push_back(*view); }
		void CSSetShaderResources(unsigned, unsigned, unsigned* const*) {}
		void CSSetUnorderedAccessViews(unsigned, unsigned, unsigned* const* views, const unsigned*) { output = views[0]; }
	};
	unsigned Run(bool centerBlendNeeded, unsigned inputAoTexIdx, Trace& trace)
	{
		const bool centerMaskEnabled = true;
		auto* context = &trace;
		std::array<std::unique_ptr<Texture>, 2> texAo{ std::make_unique<Texture>(10), std::make_unique<Texture>(11) };
		auto texCenterAo = std::make_unique<Texture>(20), texWorkingDepth = std::make_unique<Texture>(30), texNoise = std::make_unique<Texture>(40);
		auto centerGIMaskedAOOnlyCompute = std::make_unique<ID3D11ComputeShader>(), centerBlendAOOnlyCompute = std::make_unique<ID3D11ComputeShader>();
		unsigned normal = 50;
		struct RenderTarget
		{
			unsigned* SRV;
		};
		std::array<RenderTarget, 1> rts{ RenderTarget{ &normal } };
		constexpr unsigned NORMALROUGHNESS = 0;
		std::array<unsigned*, 11> srvs{};
		std::array<unsigned*, 6> uavs{};
		const auto resetViews = [&]() { srvs.fill(nullptr); uavs.fill(nullptr); context->output = nullptr; };
		const auto dispatchCenterShader = [&](ID3D11ComputeShader*, const char*) {
			Require(!trace.clears.empty() && context->output, "Masked AO dispatched before output clear/binding");
			trace.dispatches.push_back(*context->output);
		};
		const auto copyTextureRects = [&](unsigned* destination, unsigned* source) { trace.copies.emplace_back(*destination, *source); };
#include "ssgi_masked_submit_under_test.h"
		return inputAoTexIdx;
	}
}

void TestMaskedSubmission()
{
	for (unsigned input : { 0u, 1u }) {
		MaskedSubmission::Trace hard;
		const auto output = MaskedSubmission::Run(false, input, hard);
		Require(output == !input && hard.clears == std::vector<unsigned>{ 10u + !input } && hard.dispatches == hard.clears && hard.copies.empty(),
			"Hard masked AO must clear, directly dispatch and publish the same final output without blend/copy");
		MaskedSubmission::Trace fractional;
		const auto blendedOutput = MaskedSubmission::Run(true, input, fractional);
		Require(blendedOutput == input && fractional.clears == std::vector<unsigned>{ 10u + input } &&
					fractional.dispatches == std::vector<unsigned>{ 20u, 10u + !input } &&
					fractional.copies == std::vector<std::pair<unsigned, unsigned>>{ { 10u + input, 10u + !input } },
			"Fractional AO must retain its intermediate, blend and copy into the cleared base output");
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
		TestActiveRouteReadiness();
		TestMaskedSubmission();
		TestDevBench();
		std::cout << "PASS: optional failure isolation, required prewarm failure/recovery, 96 shader configurations and OCU-disable rebuilds, 24 normal profiles, active-route/prewarm readiness, hard/fractional masked submission and DevBench setting lifecycle\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
