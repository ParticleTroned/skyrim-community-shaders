#include "D3D.h"
#include "Features/ReverseZ.h"
#include "ShaderCompileContext.h"

#include "Deferred.h"
#include "Features/TerrainBlending.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/Format.h"
#include "Utils/RendererContextAccess.h"
#include "Utils/ShaderDefines.h"
#include "Utils/ShaderInclude.h"
#include <DDSTextureLoader.h>
#include <DirectXTex.h>
#include <algorithm>
#include <cstring>
#include <d3dcompiler.h>
#include <limits>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <tuple>

namespace Util
{
	namespace
	{
		using ShaderCompileFailureKey = std::tuple<std::wstring, std::string, std::string, uint32_t, std::string>;
		std::mutex shaderCompileFailuresMutex;
		std::set<ShaderCompileFailureKey> shaderCompileFailures;
		uint64_t shaderCompileFailureGeneration = 0;
	}

	void ClearShaderCompileFailures()
	{
		std::lock_guard lock{ shaderCompileFailuresMutex };
		++shaderCompileFailureGeneration;
		shaderCompileFailures.clear();
	}

	VRDepthLayout DetectVRDepthLayout(uint32_t a_depthWidth, int a_viewportWidthPerEye)
	{
		if (!a_depthWidth || a_viewportWidthPerEye <= 0)
			return VRDepthLayout::Unknown;

		const float ratio = static_cast<float>(a_depthWidth) / static_cast<float>(a_viewportWidthPerEye);
		constexpr float kPerEyeMin = 0.85f;
		constexpr float kPerEyeMax = 1.15f;
		constexpr float kCombinedMin = 1.85f;
		constexpr float kCombinedMax = 2.15f;

		if (ratio >= kPerEyeMin && ratio <= kPerEyeMax)
			return VRDepthLayout::PerEye;
		if (ratio >= kCombinedMin && ratio <= kCombinedMax)
			return VRDepthLayout::CombinedStereo;

		// Fallback for slight runtime divergence from ideal ratios.
		if (ratio > 1.5f)
			return VRDepthLayout::CombinedStereo;
		if (ratio > 0.5f)
			return VRDepthLayout::PerEye;

		return VRDepthLayout::Unknown;
	}

	bool GetTexture2DDesc(ID3D11View* a_view, D3D11_TEXTURE2D_DESC& o_desc)
	{
		o_desc = {};
		if (!a_view)
			return false;

		winrt::com_ptr<ID3D11Resource> resource;
		a_view->GetResource(resource.put());
		if (!resource)
			return false;

		winrt::com_ptr<ID3D11Texture2D> texture;
		if (FAILED(resource->QueryInterface(IID_PPV_ARGS(texture.put()))))
			return false;

		texture->GetDesc(&o_desc);
		return true;
	}

	bool TryGetDepthSrvDimensions(ID3D11ShaderResourceView* a_depthSrv, uint32_t& o_width, uint32_t& o_height)
	{
		o_width = 0;
		o_height = 0;

		D3D11_TEXTURE2D_DESC desc{};
		if (!GetTexture2DDesc(a_depthSrv, desc) || !desc.Width || !desc.Height)
			return false;

		o_width = desc.Width;
		o_height = desc.Height;
		return true;
	}

	ID3D11ShaderResourceView* GetCurrentSceneDepthSRV(bool prefer16bit)
	{
		auto renderer = globals::game::renderer;
		if (!renderer)
			return nullptr;
		auto& depthCopy = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY];
		if (globals::deferred && globals::deferred->IsSceneDepthFinal())
			return REX::W32::AsReal(depthCopy.depthSRV);

		auto& tb = globals::features::terrainBlending;
		if (tb.loaded && tb.settings.Enabled) {
			auto* srv = prefer16bit && !globals::features::reverseZ.IsActive() ? (tb.blendedDepthTexture16 ? tb.blendedDepthTexture16->srv.get() : nullptr) : (tb.blendedDepthTexture ? tb.blendedDepthTexture->srv.get() : nullptr);
			if (srv)
				return srv;
		}

		return REX::W32::AsReal(depthCopy.depthSRV);
	}

	void BindFrameBufferConstantBuffersForCS(ID3D11DeviceContext* a_context)
	{
		if (!a_context)
			return;

		auto perFrame = globals::game::perFrame.get();
		if (!perFrame || !*perFrame)
			return;

		BindFrameBufferConstantBuffersForCS(a_context, *perFrame);
	}

	void BindFrameBufferConstantBuffersForCS(ID3D11DeviceContext* a_context, ID3D11Buffer* a_perFrame)
	{
		static REL::Relocation<ID3D11Buffer**> vrValues{ REL::Offset(0x3180688) };
		auto* values = vrValues.get();
		ID3D11Buffer* buffers[] = { a_perFrame, values ? *values : nullptr };
		// Leave b13 untouched until the engine publishes its stereo constants.
		a_context->CSSetConstantBuffers(12, buffers[1] ? 2u : 1u, buffers);
	}

	void BindSharedDataConstantBuffersForPS(ID3D11DeviceContext* a_context)
	{
		if (!a_context || !globals::state)
			return;

		ID3D11Buffer* buffers[2] = {
			globals::state->sharedDataCB ? globals::state->sharedDataCB->CB() : nullptr,
			globals::state->featureDataCB ? globals::state->featureDataCB->CB() : nullptr
		};
		a_context->PSSetConstantBuffers(5, 2, buffers);
	}

	void BindSharedDataConstantBuffersForCS(ID3D11DeviceContext* a_context)
	{
		if (!a_context || !globals::state)
			return;

		ID3D11Buffer* buffers[2] = {
			globals::state->sharedDataCB ? globals::state->sharedDataCB->CB() : nullptr,
			globals::state->featureDataCB ? globals::state->featureDataCB->CB() : nullptr
		};
		a_context->CSSetConstantBuffers(5, 2, buffers);
	}

	void BindGlobalConstantBuffersForCS(ID3D11DeviceContext* a_context)
	{
		BindSharedDataConstantBuffersForCS(a_context);
		BindFrameBufferConstantBuffersForCS(a_context);
	}

	ID3D11ShaderResourceView* GetSRVFromRTV(const ID3D11RenderTargetView* a_rtv)
	{
		if (a_rtv) {
			if (auto r = globals::game::renderer) {
				for (int i = 0; i < GetRenderTargetCount(); i++) {
					auto rt = r->GetRuntimeData().renderTargets[i];
					if (a_rtv == REX::W32::AsReal(rt.RTV)) {
						return REX::W32::AsReal(rt.SRV);
					}
				}
			}
		}
		return nullptr;
	}

	ID3D11RenderTargetView* GetRTVFromSRV(const ID3D11ShaderResourceView* a_srv)
	{
		if (a_srv) {
			if (auto r = globals::game::renderer) {
				for (int i = 0; i < GetRenderTargetCount(); i++) {
					auto rt = r->GetRuntimeData().renderTargets[i];
					if (a_srv == REX::W32::AsReal(rt.SRV) || a_srv == REX::W32::AsReal(rt.SRVCopy)) {
						return REX::W32::AsReal(rt.RTV);
					}
				}
			}
		}
		return nullptr;
	}

	std::string GetNameFromSRV(const ID3D11ShaderResourceView* a_srv)
	{
		using RENDER_TARGET = RE::RENDER_TARGETS::RENDER_TARGET;

		if (a_srv) {
			if (auto r = globals::game::renderer) {
				for (int i = 0; i < GetRenderTargetCount(); i++) {
					auto rt = r->GetRuntimeData().renderTargets[i];
					if (a_srv == REX::W32::AsReal(rt.SRV) || a_srv == REX::W32::AsReal(rt.SRVCopy)) {
						return std::string(magic_enum::enum_name(static_cast<RENDER_TARGET>(i)));
					}
				}
			}
		}
		return "NONE";
	}

	std::string GetNameFromRTV(const ID3D11RenderTargetView* a_rtv)
	{
		using RENDER_TARGET = RE::RENDER_TARGETS::RENDER_TARGET;
		if (a_rtv) {
			if (auto r = globals::game::renderer) {
				for (int i = 0; i < GetRenderTargetCount(); i++) {
					auto rt = r->GetRuntimeData().renderTargets[i];
					if (a_rtv == REX::W32::AsReal(rt.RTV)) {
						return std::string(magic_enum::enum_name(static_cast<RENDER_TARGET>(i)));
					}
				}
			}
		}
		return "NONE";
	}

	GUID WKPDID_D3DDebugObjectNameT = { 0x429b8c22, 0x9188, 0x4b0c, 0x87, 0x42, 0xac, 0xb0, 0xbf, 0x85, 0xc2, 0x00 };

	void SetResourceName(ID3D11DeviceChild* Resource, const char* Format, ...)
	{
		if (!Resource || !Format)
			return;

		char buffer[1024]{};
		va_list va;

		va_start(va, Format);
		int len = _vsnprintf_s(buffer, _TRUNCATE, Format, va);
		va_end(va);

		if (len < 0)
			len = static_cast<int>(strnlen(buffer, sizeof(buffer)));
		Resource->SetPrivateData(WKPDID_D3DDebugObjectNameT, static_cast<UINT>(len), buffer);
	}

	ID3D11DeviceChild* CompileShader(
		const wchar_t* FilePath,
		const std::vector<std::pair<const char*, const char*>>& Defines,
		const char* ProgramType,
		const char* Program,
		ShaderCompileTiming* a_timing)
	{
		HRESULT result;
		return CompileShader(FilePath, Defines, ProgramType, Program, result, a_timing);
	}

	ShaderCompileContext CaptureShaderCompileContext()
	{
		ShaderCompileContext result;
		result.device.copy_from(globals::d3d::device);
		result.developerMode = globals::state->IsDeveloperMode();
		result.defines.emplace_back("VR", "");
		if (result.developerMode) {
			result.defines.emplace_back("D3DCOMPILE_SKIP_OPTIMIZATION", "");
			result.defines.emplace_back("D3DCOMPILE_DEBUG", "");
		}
		const auto snapshot = globals::state->GetShaderDefinesSnapshot();
		result.defines.insert(result.defines.end(), snapshot->defines.begin(), snapshot->defines.end());
		result.reverseZ = globals::features::reverseZ.IsActive();
		result.flags = result.developerMode ? D3DCOMPILE_DEBUG : (D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3);
		if (globals::state->enablePartialPrecision.load(std::memory_order_relaxed))
			result.flags |= D3DCOMPILE_PARTIAL_PRECISION;
		if (globals::state->enableAvoidFlowControl.load(std::memory_order_relaxed))
			result.flags |= D3DCOMPILE_AVOID_FLOW_CONTROL;
		if (globals::shaderCache->IsDiskCache())
			result.flags |= D3DCOMPILE_SKIP_VALIDATION;
		return result;
	}

	static ID3D11DeviceChild* CompileShaderImpl(
		const wchar_t* FilePath,
		const std::vector<std::pair<const char*, const char*>>& Defines,
		const char* ProgramType,
		const char* Program,
		HRESULT& a_result,
		ShaderCompileTiming* a_timing, bool a_cacheOnly, const ShaderCompileContext* captured = nullptr, bool exactDefines = false)
	{
		a_result = E_INVALIDARG;
		const auto queryQpc = []() noexcept {
			LARGE_INTEGER value{};
			return QueryPerformanceCounter(&value) && value.QuadPart > 0 ?
			           static_cast<uint64_t>(value.QuadPart) :
			           0;
		};
		const auto accumulateElapsed = [](
										   uint64_t& a_destination,
										   uint64_t a_begin,
										   uint64_t a_end) noexcept {
			if (a_begin == 0 || a_end < a_begin)
				return;
			const uint64_t elapsed = a_end - a_begin;
			const uint64_t remaining =
				std::numeric_limits<uint64_t>::max() - a_destination;
			a_destination += std::min(elapsed, remaining);
		};
		if (!FilePath || !*FilePath || !ProgramType || !Program || !*Program)
			return nullptr;
		a_result = E_FAIL;
		if (!globals::state || !globals::shaderCache)
			return nullptr;
		const auto localContext = captured ? ShaderCompileContext{} : CaptureShaderCompileContext();
		const auto& context = captured ? *captured : localContext;
		auto* device = context.device.get();
		if (!device)
			return nullptr;
		const bool developerMode = context.developerMode;

		CustomInclude include(L"Data\\Shaders", FilePath);

		// Build defines (aka convert vector->D3DCONSTANT array)
		std::vector<D3D_SHADER_MACRO> macros;
		std::string str = Util::WStringToString(FilePath);

		for (auto& i : Defines) {
			if (i.first && _stricmp(i.first, "") != 0) {
				macros.push_back({ i.first, i.second });
			} else {
				logger::error("Failed to process shader defines for {}", str);
			}
		}

		const char* stageDefine = !_stricmp(ProgramType, "ps_5_0")                                       ? "PSHADER" :
		                          !_stricmp(ProgramType, "vs_5_0")                                       ? "VSHADER" :
		                          !_stricmp(ProgramType, "hs_5_0")                                       ? "HULLSHADER" :
		                          !_stricmp(ProgramType, "ds_5_0")                                       ? "DOMAINSHADER" :
		                          (!_stricmp(ProgramType, "cs_5_0") || !_stricmp(ProgramType, "cs_4_0")) ? "COMPUTESHADER" :
		                                                                                                   nullptr;
		if (!stageDefine) {
			a_result = E_INVALIDARG;
			return nullptr;
		}
		if (!exactDefines) {
			for (const auto& [name, definition] : context.defines)
				macros.push_back({ name.c_str(), definition.c_str() });
			macros.push_back({ stageDefine, "" });

			if (context.reverseZ && std::ranges::none_of(macros, [](const auto& macro) { return std::strcmp(macro.Name, "REVERSE_Z") == 0; }))
				macros.push_back({ "REVERSE_Z", "1" });
			// Add null terminating entry
			macros.push_back({ "WINPC", "" });
			macros.push_back({ "DX11", "" });
		}
		macros.push_back({ nullptr, nullptr });

		const uint32_t flags = context.flags;

		const ShaderCompileFailureKey failureKey{
			FilePath, ProgramType, Program, flags, ShaderDefines::Serialize(macros)
		};
		uint64_t failureGeneration;
		{
			std::lock_guard lock{ shaderCompileFailuresMutex };
			if (shaderCompileFailures.contains(failureKey))
				return nullptr;
			failureGeneration = shaderCompileFailureGeneration;
		}
		const auto recordFailure = [&] {
			std::lock_guard lock{ shaderCompileFailuresMutex };
			// An edit or reset must not inherit an older in-flight failure.
			if (failureGeneration == shaderCompileFailureGeneration)
				shaderCompileFailures.insert(failureKey);
		};

		auto compile = [&](const std::string* snapshot = nullptr) -> winrt::com_ptr<ID3DBlob> {
			a_result = E_FAIL;
			winrt::com_ptr<ID3DBlob> shaderBlob;
			winrt::com_ptr<ID3DBlob> shaderErrors;

			if (!snapshot && !std::filesystem::exists(FilePath)) {
				recordFailure();
				logger::error("Failed to compile shader; {} does not exist", str);
				return nullptr;
			}
			logger::debug("Compiling {} with {}", str, DefinesToString(macros));
			const uint64_t compilationBegin = a_timing ? queryQpc() : 0;
			const HRESULT compilationResult = a_result = snapshot ?
			                                                 D3DCompile(snapshot->data(), snapshot->size(), str.c_str(), nullptr, nullptr, Program,
																 ProgramType, flags, 0, shaderBlob.put(), shaderErrors.put()) :
			                                                 D3DCompileFromFile(
																 FilePath,
																 macros.data(),
																 &include,
																 Program,
																 ProgramType,
																 flags,
																 0,
																 shaderBlob.put(),
																 shaderErrors.put());
			if (a_timing) {
				accumulateElapsed(
					a_timing->bytecodeCompilationQpcTicks,
					compilationBegin,
					queryQpc());
			}
			if (FAILED(compilationResult)) {
				auto errorText = shaderErrors ? std::string_view(static_cast<const char*>(shaderErrors->GetBufferPointer()), shaderErrors->GetBufferSize()) : std::string_view("Unknown error");
				if (!errorText.empty() && errorText.back() == '\0')
					errorText.remove_suffix(1);
				if (IsShaderSourceFailure(compilationResult, errorText))
					recordFailure();
				logger::warn("Shader compilation failed:\n\n{}", errorText);
				return nullptr;
			}
			if (shaderErrors) {
				std::string warnings(static_cast<char*>(shaderErrors->GetBufferPointer()), shaderErrors->GetBufferSize());
				if (!warnings.empty() && warnings.back() == '\0')
					warnings.pop_back();
				logger::debug("[{}] Shader logs:\n{}", str, warnings);
			}
			return shaderBlob;
		};

		auto nameCompiledShader = [&](ID3D11DeviceChild* shader) {
			SetResourceName(
				shader,
				"Shader::%s::%s::%s",
				str.c_str(),
				ProgramType ? ProgramType : "",
				Program ? Program : "");
		};

		HRESULT hr = S_OK;
		winrt::com_ptr<ID3D11DeviceChild> regShader;
		auto createShader = [&](ID3DBlob* blob) {
			if (a_cacheOnly) {
				winrt::com_ptr<ID3D11ShaderReflection> reflection;
				a_result = D3DReflect(blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(reflection.put()));
				D3D11_SHADER_DESC desc{};
				if (FAILED(a_result) || FAILED(a_result = reflection->GetDesc(&desc)))
					return false;
				const auto stage = !_stricmp(ProgramType, "ps_5_0") ? D3D11_SHVER_PIXEL_SHADER :
				                   !_stricmp(ProgramType, "vs_5_0") ? D3D11_SHVER_VERTEX_SHADER :
				                   !_stricmp(ProgramType, "hs_5_0") ? D3D11_SHVER_HULL_SHADER :
				                   !_stricmp(ProgramType, "ds_5_0") ? D3D11_SHVER_DOMAIN_SHADER :
				                                                      D3D11_SHVER_COMPUTE_SHADER;
				a_result = D3D11_SHVER_GET_TYPE(desc.Version) == static_cast<UINT>(stage) &&
				                   D3D11_SHVER_GET_MAJOR(desc.Version) == unsigned(ProgramType[3] - '0') &&
				                   D3D11_SHVER_GET_MINOR(desc.Version) == unsigned(ProgramType[5] - '0') ?
				               S_OK :
				               E_INVALIDARG;
				return SUCCEEDED(a_result);
			}
			regShader = nullptr;
			const uint64_t objectCreationBegin = a_timing ? queryQpc() : 0;
			if (!_stricmp(ProgramType, "ps_5_0")) {
				winrt::com_ptr<ID3D11PixelShader> shader;
				hr = device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, shader.put());
				if (SUCCEEDED(hr))
					regShader.attach(shader.detach());
			} else if (!_stricmp(ProgramType, "vs_5_0")) {
				winrt::com_ptr<ID3D11VertexShader> shader;
				hr = device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, shader.put());
				if (SUCCEEDED(hr))
					regShader.attach(shader.detach());
			} else if (!_stricmp(ProgramType, "hs_5_0")) {
				winrt::com_ptr<ID3D11HullShader> shader;
				hr = device->CreateHullShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, shader.put());
				if (SUCCEEDED(hr))
					regShader.attach(shader.detach());
			} else if (!_stricmp(ProgramType, "ds_5_0")) {
				winrt::com_ptr<ID3D11DomainShader> shader;
				hr = device->CreateDomainShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, shader.put());
				if (SUCCEEDED(hr))
					regShader.attach(shader.detach());
			} else if (!_stricmp(ProgramType, "cs_5_0") || !_stricmp(ProgramType, "cs_4_0")) {
				winrt::com_ptr<ID3D11ComputeShader> shader;
				hr = device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, shader.put());
				if (SUCCEEDED(hr))
					regShader.attach(shader.detach());
			} else {
				return false;
			}
			if (a_timing) {
				accumulateElapsed(
					a_timing->d3dObjectCreationQpcTicks,
					objectCreationBegin,
					queryQpc());
			}
			a_result = FAILED(hr) ? hr : regShader ? S_OK :
			                                         E_FAIL;
			return SUCCEEDED(a_result);
		};

		const StandaloneShaderRequest request{ FilePath, macros, ProgramType, Program, flags, developerMode, {}, &include };
		if (!globals::shaderCache->CompileStandaloneShaderCached(request, compile, createShader,
				[&](const std::string& source) { return compile(&source); })) {
			if (FAILED(hr))
				logger::error("Failed to create shader object for {}:{} (HRESULT 0x{:08X})", str, Program, static_cast<uint32_t>(hr));
			if (SUCCEEDED(a_result))
				a_result = E_FAIL;
			return nullptr;
		}

		if (regShader)
			nameCompiledShader(regShader.get());
		a_result = S_OK;
		return regShader.detach();
	}

	ID3D11DeviceChild* CompileShader(
		const wchar_t* FilePath,
		const std::vector<std::pair<const char*, const char*>>& Defines,
		const char* ProgramType, const char* Program, HRESULT& a_result,
		ShaderCompileTiming* a_timing)
	{
		return CompileShaderImpl(FilePath, Defines, ProgramType, Program, a_result, a_timing, false);
	}

	ID3D11DeviceChild* CompileShader(const ShaderCompileContext& context, const wchar_t* path,
		const std::vector<std::pair<const char*, const char*>>& defines, const char* profile, const char* entry)
	{
		HRESULT result;
		return CompileShaderImpl(path, defines, profile, entry, result, nullptr, false, &context);
	}

	bool PrecacheShader(const ShaderCompileContext& context, const wchar_t* path,
		const std::vector<std::pair<const char*, const char*>>& defines, const char* profile, const char* entry)
	{
		if (!globals::shaderCache || !globals::shaderCache->IsDiskCacheActive() || !globals::shaderCache->IsSkipUnchangedShaders())
			return false;
		HRESULT result;
		CompileShaderImpl(path, defines, profile, entry, result, nullptr, true, &context, true);
		return SUCCEEDED(result);
	}

	bool PrecacheShader(const wchar_t* path,
		const std::vector<std::pair<const char*, const char*>>& defines,
		const char* profile, const char* entry)
	{
		if (!globals::shaderCache || !globals::shaderCache->IsDiskCacheActive() || !globals::shaderCache->IsSkipUnchangedShaders())
			return false;
		HRESULT result;
		try {
			CompileShaderImpl(path, defines, profile, entry, result, nullptr, true);
		} catch (const std::exception& error) {
			logger::warn("Shader cache preparation failed; retaining runtime compilation fallback: {}", error.what());
			return false;
		}
		return SUCCEEDED(result);
	}

	// RAII wrapper for D3D mapped resources
	class ScopedD3DMap
	{
	public:
		ScopedD3DMap(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT subresource, D3D11_MAP mapType, UINT mapFlags) :
			context_(context), resource_(resource), subresource_(subresource), mapped_(false)
		{
			if (context && resource) {
				HRESULT hr = context->Map(resource, subresource, mapType, mapFlags, &mappedResource_);
				mapped_ = SUCCEEDED(hr);
			}
		}

		~ScopedD3DMap()
		{
			if (mapped_ && context_ && resource_) {
				context_->Unmap(resource_, subresource_);
			}
		}

		// Non-copyable, non-movable for simplicity
		ScopedD3DMap(const ScopedD3DMap&) = delete;
		ScopedD3DMap& operator=(const ScopedD3DMap&) = delete;

		bool IsValid() const { return mapped_; }
		D3D11_MAPPED_SUBRESOURCE* GetMappedResource() { return mapped_ ? &mappedResource_ : nullptr; }

	private:
		ID3D11DeviceContext* context_;
		ID3D11Resource* resource_;
		UINT subresource_;
		bool mapped_;
		D3D11_MAPPED_SUBRESOURCE mappedResource_{};
	};

	// Helper function to validate highlight color components
	bool ValidateHighlightColor(const std::array<float, 4>& color)
	{
		for (size_t i = 0; i < 4; ++i) {
			if (color[i] < 0.0f || color[i] > 1.0f || !std::isfinite(color[i])) {
				return false;
			}
		}
		return true;
	}

	void ApplyHighlightTintToTexture(ID3D11Texture2D* texture, bool isHighlighted, const std::array<float, 4>& highlightColor)
	{
		if (!isHighlighted || !texture)
			return;

		// Validate input color values
		if (!ValidateHighlightColor(highlightColor)) {
			logger::error("ApplyHighlightTintToTexture: Invalid highlight color values. All components must be finite and in range [0.0, 1.0]");
			return;
		}

		// Get texture description and validate dimensions
		D3D11_TEXTURE2D_DESC desc;
		texture->GetDesc(&desc);

		// Performance consideration: warn about large textures (only once)
		const UINT pixelCount = desc.Width * desc.Height;
		const UINT largeTextureThreshold = 1024 * 1024;  // 1 megapixel
		if (pixelCount > largeTextureThreshold) {
			static std::once_flag largeTextureWarning;
			std::call_once(largeTextureWarning, [&]() {
				logger::warn("ApplyHighlightTintToTexture: Processing large texture ({}x{} = {} pixels). Consider using compute shader for better performance. This warning will only be shown once.",
					desc.Width, desc.Height, pixelCount);
			});
		}  // Create a temporary staging texture to read from
		ID3D11Texture2D* stagingTexture = nullptr;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;

		HRESULT hr = globals::d3d::device->CreateTexture2D(&desc, nullptr, &stagingTexture);
		if (FAILED(hr)) {
			logger::error("ApplyHighlightTintToTexture: Failed to create staging texture (HRESULT: 0x{:08X})", static_cast<uint32_t>(hr));
			return;
		}

		// RAII wrapper ensures staging texture is always released
		std::unique_ptr<ID3D11Texture2D, void (*)(ID3D11Texture2D*)> stagingGuard(
			stagingTexture, [](ID3D11Texture2D* tex) { if (tex) tex->Release(); });

		// Copy the original texture to staging
		globals::d3d::context->CopyResource(stagingTexture, texture);

		// Use RAII wrapper for mapping/unmapping
		ScopedD3DMap scopedMap(globals::d3d::context, stagingTexture, 0, D3D11_MAP_READ_WRITE, 0);
		if (!scopedMap.IsValid()) {
			logger::error("ApplyHighlightTintToTexture: Failed to map staging texture");
			return;
		}

		D3D11_MAPPED_SUBRESOURCE* mapped = scopedMap.GetMappedResource();
		if (!mapped || !mapped->pData) {
			logger::error("ApplyHighlightTintToTexture: Invalid mapped resource data");
			return;
		}

		// Apply highlight tint to each pixel
		uint8_t* pixels = static_cast<uint8_t*>(mapped->pData);
		const float blendAlpha = highlightColor[3];

		for (UINT y = 0; y < desc.Height; ++y) {
			for (UINT x = 0; x < desc.Width; ++x) {
				uint8_t* pixel = pixels + (y * mapped->RowPitch + x * 4);

				// Only tint non-transparent pixels (alpha > 0)
				if (pixel[3] > 0) {
					// Apply configurable highlight tint
					// Blend the original color with the highlight color
					float originalR = pixel[0] / 255.0f;
					float originalG = pixel[1] / 255.0f;
					float originalB = pixel[2] / 255.0f;

					// Blend: original * (1 - alpha) + highlight * alpha
					pixel[0] = static_cast<uint8_t>((originalR * (1.0f - blendAlpha) + highlightColor[0] * blendAlpha) * 255.0f);
					pixel[1] = static_cast<uint8_t>((originalG * (1.0f - blendAlpha) + highlightColor[1] * blendAlpha) * 255.0f);
					pixel[2] = static_cast<uint8_t>((originalB * (1.0f - blendAlpha) + highlightColor[2] * blendAlpha) * 255.0f);
					// Alpha stays the same
				}
			}
		}

		// ScopedD3DMap destructor will automatically unmap the resource
		// Copy the modified texture back
		globals::d3d::context->CopyResource(texture, stagingTexture);

		// stagingGuard destructor will automatically release the staging texture
	}

	HRESULT CreateOverlayTextureAndRTV(ID3D11Device* device, int width, int height, ID3D11Texture2D** outTex, ID3D11RenderTargetView** outRTV)
	{
		// Input validation
		if (!device) {
			logger::error("CreateOverlayTextureAndRTV: device parameter is null");
			return E_INVALIDARG;
		}

		if (!outTex || !outRTV) {
			logger::error("CreateOverlayTextureAndRTV: output parameters cannot be null");
			return E_INVALIDARG;
		}

		if (width <= 0 || height <= 0) {
			logger::error("CreateOverlayTextureAndRTV: invalid dimensions ({}x{})", width, height);
			return E_INVALIDARG;
		}

		// Initialize output parameters
		*outTex = nullptr;
		*outRTV = nullptr;

		D3D11_TEXTURE2D_DESC desc = {};
		desc.Width = width;
		desc.Height = height;
		desc.MipLevels = 0;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
		desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;

		HRESULT hr = device->CreateTexture2D(&desc, nullptr, outTex);
		if (FAILED(hr)) {
			logger::error("CreateOverlayTextureAndRTV: Failed to create texture (HRESULT: 0x{:08X})", static_cast<uint32_t>(hr));
			return hr;
		}

		hr = device->CreateRenderTargetView(*outTex, nullptr, outRTV);
		if (FAILED(hr)) {
			logger::error("CreateOverlayTextureAndRTV: Failed to create render target view (HRESULT: 0x{:08X})", static_cast<uint32_t>(hr));
			// Clean up the texture if RTV creation failed
			if (*outTex) {
				(*outTex)->Release();
				*outTex = nullptr;
			}
			return hr;
		}

		return S_OK;
	}

	HRESULT SaveTextureToFile(ID3D11Device* device, ID3D11DeviceContext* context, const std::filesystem::path& path, ID3D11Texture2D* tex)
	{
		// Input validation
		if (!device) {
			logger::error("SaveTextureToFile: device parameter is null");
			return E_INVALIDARG;
		}

		if (!context) {
			logger::error("SaveTextureToFile: context parameter is null");
			return E_INVALIDARG;
		}

		if (!tex) {
			logger::error("SaveTextureToFile: texture paramater is null");
			return E_INVALIDARG;
		}

		if (path.empty()) {
			logger::error("SaveTextureToFile: path parameter is empty");
			return E_INVALIDARG;
		}

		namespace fs = std::filesystem;

		DirectX::ScratchImage cpuImage;
		{
			const RendererOwnership ownership(GetRendererContextLock(globals::game::renderer, context), true);
			if (!ownership)
				return E_POINTER;
			if (const auto hr = CaptureTexture(device, context, tex, cpuImage); FAILED(hr))
				return hr;
		}

		const auto parent = path.parent_path();
		std::error_code ec;
		if (!parent.empty() && !fs::exists(parent, ec)) {
			if (!fs::create_directories(parent, ec)) {
				logger::error("SaveTextureToFile: failed to create directories");
				return HRESULT_FROM_WIN32(static_cast<DWORD>(ec.value()));
			}
		}

		const std::wstring tmp = path.wstring().append(L".tmp");
		if (const auto hr = SaveToDDSFile(cpuImage.GetImages(), cpuImage.GetImageCount(), cpuImage.GetMetadata(), DirectX::DDS_FLAGS_NONE, tmp.c_str()); FAILED(hr)) {
			logger::error("SaveTextureToFile: failed to save to file");
			fs::remove(tmp);
			return hr;
		}

		fs::rename(tmp, path, ec);
		if (ec) {
			fs::remove(path, ec);
			if (ec) {
				logger::error("SaveTextureToFile: failed to remove existing file");
				fs::remove(tmp);
				return HRESULT_FROM_WIN32(static_cast<DWORD>(ec.value()));
			}
			fs::rename(tmp, path, ec);
			if (ec) {
				logger::error("SaveTextureToFile: failed to rename file");
				fs::remove(tmp);
				return HRESULT_FROM_WIN32(static_cast<DWORD>(ec.value()));
			}
		}

		return S_OK;
	}

	HRESULT LoadTextureFromFile(ID3D11Device* device, const std::filesystem::path& path, ID3D11Texture2D** outTex, ID3D11ShaderResourceView** outSRV)
	{
		// Input validation
		if (!device) {
			logger::error("LoadTextureFromFile: device parameter is null");
			return E_INVALIDARG;
		}

		if (path.empty()) {
			logger::error("LoadTextureFromFile: path parameter is empty");
			return E_INVALIDARG;
		}

		*outTex = nullptr;
		*outSRV = nullptr;

		ID3D11Resource* resource;
		if (const auto hr = DirectX::CreateDDSTextureFromFile(device, path.wstring().c_str(), &resource, outSRV); FAILED(hr)) {
			logger::error("LoadTextureFromFile: failed to load resource from file");
			return hr;
		}

		const auto hr = resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(outTex));
		resource->Release();
		resource = nullptr;

		if (FAILED(hr)) {
			logger::error("LoadTextureFromFile: failed to query texture interface");
			(*outSRV)->Release();
			*outSRV = nullptr;
			*outTex = nullptr;
			return hr;
		}

		return S_OK;
	}
}  // namespace Util
