#include "ShaderPackageIncludes.h"
#include "d3d11_shader_test.h"

#include <d3dcompiler.h>
#include <winrt/base.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <iostream>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

using std::uint32_t;
using std::uint64_t;
using uint = uint32_t;

struct RecordingContext
{
	struct Submission
	{
		UINT x, y, z;
		winrt::com_ptr<ID3D11Buffer> constants;
		winrt::com_ptr<ID3D11UnorderedAccessView> output;
	};
	struct Copy
	{
		winrt::com_ptr<ID3D11Resource> destination, source;
		UINT destinationIndex, sourceIndex;
	};
	ID3D11DeviceContext* context;
	unsigned uploads = 0, sharedBinds = 0, mipCopies = 0, fullCopies = 0;
	std::vector<Submission> submissions;
	std::vector<Copy> copies;
	std::function<void()> beforeDispatch;
	bool executeShaders = false;
	HRESULT Map(ID3D11Resource* resource, UINT index, D3D11_MAP mode, UINT flags, D3D11_MAPPED_SUBRESOURCE* mapped)
	{
		++uploads;
		return context->Map(resource, index, mode, flags, mapped);
	}
	void Unmap(ID3D11Resource* resource, UINT index) { context->Unmap(resource, index); }
	void UpdateSubresource(ID3D11Resource* resource, UINT index, const D3D11_BOX* box, const void* data, UINT pitch, UINT depthPitch)
	{
		++uploads;
		context->UpdateSubresource(resource, index, box, data, pitch, depthPitch);
	}
	void CSSetConstantBuffers(UINT slot, UINT count, ID3D11Buffer* const* buffers) { context->CSSetConstantBuffers(slot, count, buffers); }
	void CSSetShader(ID3D11ComputeShader* shader, ID3D11ClassInstance* const* instances, UINT count) { context->CSSetShader(shader, instances, count); }
	void CSSetShaderResources(UINT slot, UINT count, ID3D11ShaderResourceView* const* views) { context->CSSetShaderResources(slot, count, views); }
	void CSSetUnorderedAccessViews(UINT slot, UINT count, ID3D11UnorderedAccessView* const* views, const UINT* counts) { context->CSSetUnorderedAccessViews(slot, count, views, counts); }
	void CSSetSamplers(UINT slot, UINT count, ID3D11SamplerState* const* samplers) { context->CSSetSamplers(slot, count, samplers); }
	void ClearUnorderedAccessViewUint(ID3D11UnorderedAccessView* view, const UINT* values) { context->ClearUnorderedAccessViewUint(view, values); }
	void GenerateMips(ID3D11ShaderResourceView* view) { context->GenerateMips(view); }
	void CopySubresourceRegion(ID3D11Resource* dst, UINT index, UINT x, UINT y, UINT z, ID3D11Resource* src, UINT srcIndex, const D3D11_BOX* box)
	{
		++mipCopies;
		Copy copy{};
		copy.destination.copy_from(dst);
		copy.source.copy_from(src);
		copy.destinationIndex = index;
		copy.sourceIndex = srcIndex;
		copies.push_back(std::move(copy));
		winrt::com_ptr<ID3D11Texture2D> texture;
		D3D11ShaderTest::Check(dst->QueryInterface(IID_PPV_ARGS(texture.put())));
		D3D11_TEXTURE2D_DESC desc{};
		texture->GetDesc(&desc);
		// Compressed publication is checked by submission; WARP exercises constants and bindings.
		if (desc.Format != DXGI_FORMAT_BC6H_UF16)
			context->CopySubresourceRegion(dst, index, x, y, z, src, srcIndex, box);
	}
	void CopyResource(ID3D11Resource* dst, ID3D11Resource* src)
	{
		++fullCopies;
		context->CopyResource(dst, src);
	}
	void Dispatch(UINT x, UINT y, UINT z)
	{
		if (beforeDispatch)
			beforeDispatch();
		Submission call{ x, y, z };
		context->CSGetConstantBuffers(0, 1, call.constants.put());
		context->CSGetUnorderedAccessViews(0, 1, call.output.put());
		submissions.push_back(std::move(call));
		if (executeShaders)
			context->Dispatch(x, y, z);
	}
};

namespace globals
{
	namespace d3d
	{
		ID3D11Device* device = nullptr;
		RecordingContext* context = nullptr;
	}
	namespace game
	{
		struct Calendar
		{
			float hours = 0;
			float GetHoursPassed() const { return hours; }
		};
		Calendar* calendar = nullptr;
	}
	struct ShaderCache
	{
		template <class T>
		bool Clear(T)
		{
			return true;
		}
	} cache;
	auto* shaderCache = &cache;
}
namespace DX
{
	int failAfter = -1;
	void ThrowIfFailed(HRESULT result)
	{
		D3D11ShaderTest::Check(result);
		if (failAfter >= 0 && failAfter-- == 0)
			throw std::runtime_error("Injected resource setup failure");
	}
}
namespace logger
{
	template <class... T>
	void error(const char* message, T&&... args)
	{
		std::cerr << std::vformat(message, std::make_format_args(args...)) << '\n';
	}
	template <class... T>
	void debug(const char*, T&&...)
	{}
}
namespace Util
{
	template <class T>
	struct LazyShader
	{};
	bool IsInterior() { return false; }
	void BindSharedDataConstantBuffersForCS(RecordingContext* context) { ++context->sharedBinds; }
}
namespace RE::BSShader::Types
{
	constexpr int ImageSpace = 0;
}

#include "../src/Buffer.h"

struct DynamicCubemaps
{
#include "cubemap_limits.h"

#include "cubemap_compression_members.h"
#include "cubemap_lighting_members.h"
#include "cubemap_schedule_members.h"
#include "cubemap_specular_members.h"
	uint32_t activeCubemapMipLevels = 0;
	Texture2D* envInferredTexture = nullptr;
	ID3D11SamplerState* computeSampler = nullptr;
	bool captureResourcesReady = true, stageReady = true;
	unsigned captures = 0;
	ID3D11ShaderResourceView* capturedScene = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> noopShader;
	winrt::com_ptr<ID3D11ComputeShader> filterShader, encoderShader;
	ID3D11ComputeShader* GetComputeShaderSpecularIrradiance() { return stageReady ? (filterShader ? filterShader.get() : noopShader.get()) : nullptr; }
	ID3D11ComputeShader* GetComputeShaderBC6HEncode() { return stageReady ? (encoderShader ? encoderShader.get() : noopShader.get()) : nullptr; }
	bool SetupCapturePublicationResources(const D3D11_TEXTURE2D_DESC&, const D3D11_SHADER_RESOURCE_VIEW_DESC&);
	bool SetupCompressionResources(const D3D11_TEXTURE2D_DESC&);
	bool Irradiance(bool);
	bool CompressToBC6H(bool);
	void UpdateCubemap(ID3D11ShaderResourceView* scene, void (*beforeRead)(void*) = nullptr, void* context = nullptr);
	bool UpdateCubemapCapture(bool, ID3D11ShaderResourceView* scene, void (*beforeRead)(void*), void* context)
	{
		if (!stageReady)
			return false;
		if (beforeRead)
			beforeRead(context);
		capturedScene = scene;
		++captures;
		return true;
	}
	bool Inferrence(bool) { return stageReady; }
	~DynamicCubemaps()
	{
		delete envTexture;
		delete envReflectionsTexture;
		delete envInferredTexture;
		if (computeSampler)
			computeSampler->Release();
	}
};

namespace
{
#include "cubemap_cadence_constants.h"
#include "cubemap_constants_helper.h"
	CubemapFoveationState foveation;
	CubemapFoveationState GetDynamicCubemapFoveationState(const DynamicCubemaps&) { return foveation; }
	const void* GetActiveWetterness() { return nullptr; }
}

#define CS_GPU_PASS_SELECT(condition, ...) (void)(condition)
#define CS_GPU_PASS(...)
#define ZoneScoped
#include "cubemap_resources.h"
#include "cubemap_schedule.h"
#include "cubemap_stages.h"

namespace
{
	using D3D11ShaderTest::Check;
	void Require(bool value, const char* message)
	{
		if (!value)
			throw std::runtime_error(message);
	}

	template <class T>
	void CheckConstants(ID3D11Buffer* buffer, const T& expected)
	{
		Require(buffer != nullptr, "Missing mip constants");
		D3D11_BUFFER_DESC desc{};
		buffer->GetDesc(&desc);
		Require(desc.Usage == D3D11_USAGE_IMMUTABLE && desc.CPUAccessFlags == 0 &&
					desc.BindFlags == D3D11_BIND_CONSTANT_BUFFER && desc.ByteWidth == GetCBufferSize(sizeof(T)),
			"Unexpected constant-buffer allocation");
		char name[128]{};
		UINT nameSize = sizeof(name);
		Check(buffer->GetPrivateData(Util::WKPDID_D3DDebugObjectNameT, &nameSize, name));
		Require(std::string_view(name, nameSize).starts_with("DynamicCubemaps::"), "Unnamed constant buffer");
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		winrt::com_ptr<ID3D11Buffer> staging;
		Check(globals::d3d::device->CreateBuffer(&desc, nullptr, staging.put()));
		Util::SetResourceName(staging.get(), "CubemapTest::Readback");
		auto* context = globals::d3d::context->context;
		context->CopyResource(staging.get(), buffer);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		Check(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped));
		std::array<std::byte, GetCBufferSize(sizeof(T))> bytes{};
		std::memcpy(bytes.data(), &expected, sizeof(expected));
		const bool equal = std::memcmp(mapped.pData, bytes.data(), bytes.size()) == 0;
		context->Unmap(staging.get(), 0);
		Require(equal, "Constants or aligned padding differ from the original upload");
	}

	D3D11_TEXTURE2D_DESC Description(uint32_t size)
	{
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = desc.Height = size;
		desc.MipLevels = std::bit_width(size);
		desc.ArraySize = 6;
		desc.Format = DXGI_FORMAT_R11G11B10_FLOAT;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET;
		desc.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE | D3D11_RESOURCE_MISC_GENERATE_MIPS;
		return desc;
	}

	D3D11_SHADER_RESOURCE_VIEW_DESC ViewDescription(const D3D11_TEXTURE2D_DESC& desc)
	{
		D3D11_SHADER_RESOURCE_VIEW_DESC view{};
		view.Format = desc.Format;
		view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
		view.TextureCube.MipLevels = desc.MipLevels;
		return view;
	}

	void CheckSetup(DynamicCubemaps& cubemap)
	{
		for (auto size : { 128u, 256u, 128u }) {
			const auto desc = Description(size);
			Require(cubemap.SetupCapturePublicationResources(desc, ViewDescription(desc)), "Filter setup failed");
			Require(cubemap.SetupCompressionResources(desc), "Compression setup failed");
			const float step = 1.0f / std::max(float(desc.MipLevels - 1), 1.0f);
			for (uint32_t level = 0; level < DynamicCubemaps::kMaxCubemapMipLevels; ++level) {
				if (level < desc.MipLevels) {
					const uint blocks = std::max(1u, std::max(1u, size >> level) / 4);
					CheckConstants(cubemap.bc6hEncodeCBs[level]->resource.get(), DynamicCubemaps::BC6HEncodeCB{ blocks, blocks, level, 0 });
					if (level)
						CheckConstants(cubemap.spmapCBs[level - 1]->resource.get(), DynamicCubemaps::SpecularMapFilterSettingsCB{ level * step });
				} else {
					Require(!cubemap.bc6hEncodeCBs[level] && !cubemap.spmapCBs[level - 1], "Resource recreation retained unused mip buffers");
				}
			}
		}
		const auto desc = Description(128);
		auto* filter = cubemap.spmapCBs[0]->resource.get();
		auto* encoder = cubemap.bc6hEncodeCBs[0]->resource.get();
		DX::failAfter = 3;
		Require(!cubemap.SetupCapturePublicationResources(desc, ViewDescription(desc)), "Filter allocation failure was accepted");
		Require(cubemap.spmapCBs[0]->resource.get() == filter, "Failed filter setup published partial constants");
		DX::failAfter = 3;
		bool failed = false;
		try {
			cubemap.SetupCompressionResources(desc);
		} catch (const std::runtime_error&) {
			failed = true;
		}
		Require(failed && cubemap.bc6hEncodeCBs[0]->resource.get() == encoder, "Failed compression setup published partial constants");
		Require(cubemap.SetupCompressionResources(desc), "Compression recovery failed");
	}

	void CheckStages(DynamicCubemaps& cubemap, RecordingContext& calls, uint32_t size)
	{
		const auto initialUploads = calls.uploads;
		const auto desc = Description(size);
		const auto view = ViewDescription(desc);
		Require(cubemap.SetupCapturePublicationResources(desc, view) && cubemap.SetupCompressionResources(desc), "Stage resources failed");
		cubemap.activeCubemapMipLevels = desc.MipLevels;
		for (auto** texture : { &cubemap.envTexture, &cubemap.envReflectionsTexture, &cubemap.envInferredTexture }) {
			auto replacement = std::make_unique<Texture2D>(desc, "CubemapTest::FloatCube");
			replacement->CreateSRV(view);
			delete *texture;
			*texture = replacement.release();
		}
		for (bool reflections : { false, true }) {
			calls.submissions.clear();
			calls.mipCopies = calls.fullCopies = 0;
			Require(cubemap.Irradiance(reflections), "Filtering failed");
			Require(calls.submissions.size() == desc.MipLevels - 1 && calls.mipCopies == 6, "Filtering changed its work count");
			for (uint32_t level = 1; level < desc.MipLevels; ++level) {
				const auto& call = calls.submissions[level - 1];
				const auto groups = std::max(1u, ((size >> level) + 7u) / 8u);
				Require(call.x == groups && call.y == groups && call.z == 6 && call.constants.get() == cubemap.spmapCBs[level - 1]->resource.get() && call.output == cubemap.filteredUAVs[level - 1], "Filter dispatched with the wrong mip or constants");
			}
			calls.submissions.clear();
			calls.mipCopies = 0;
			calls.copies.clear();
			Require(cubemap.CompressToBC6H(reflections), "Compression failed");
			Require(calls.submissions.size() == desc.MipLevels && calls.mipCopies == desc.MipLevels * 6 && calls.fullCopies == 1 && cubemap.cubemapValid[reflections ? 1 : 0], "Complete cubemap publication changed");
			for (uint32_t level = 0; level < desc.MipLevels; ++level) {
				const auto& call = calls.submissions[level];
				const auto groups = std::max(1u, (std::max(1u, (size >> level) / 4) + 7u) / 8u);
				Require(call.x == groups && call.y == groups && call.z == 6 && call.constants.get() == cubemap.bc6hEncodeCBs[level]->resource.get() && call.output == cubemap.bc6hScratchUAVs[level], "Encoder dispatched with the wrong mip or constants");
				for (uint32_t face = 0; face < 6; ++face) {
					const auto& copy = calls.copies[level * 6 + face];
					const auto* destination = reflections ? cubemap.envReflectionsTextureBC6H.get() : cubemap.envTextureBC6H.get();
					const bool tail = (size >> level) < 4;
					const auto* source = tail ? cubemap.bc6hTailScratchTexture.get() : cubemap.bc6hScratchTexture.get();
					const uint32_t sourceIndex = tail ? (2 - std::bit_width(size >> level)) * 6 + face : face * source->desc.MipLevels + level;
					Require(copy.destination.get() == destination->resource.get() && copy.destinationIndex == face * desc.MipLevels + level && copy.source.get() == source->resource.get() && copy.sourceIndex == sourceIndex, "Publication copied the wrong face, mip or cubemap");
				}
			}
			winrt::com_ptr<ID3D11Buffer> bound;
			calls.context->CSGetConstantBuffers(0, 1, bound.put());
			Require(!bound && calls.uploads == initialUploads, "Stage leaked its constants or uploaded them at runtime");
		}
	}

	void CheckCadence(DynamicCubemaps& cubemap, RecordingContext& calls)
	{
		using Task = DynamicCubemaps::NextTask;
		foveation = { true, false };
		cubemap.nextTask = Task::kCapture;
		cubemap.nextCadenceTaskFrame = 20;
		for (unsigned i = 0; i < 19; ++i)
			cubemap.UpdateCubemap(nullptr);
		Require(calls.sharedBinds == 0 && cubemap.captures == 0, "Cadence-skipped frames still bound or captured");
		bool materialized = false;
		const auto* expectedScene = cubemap.envTexture->srv.get();
		cubemap.UpdateCubemap(cubemap.envTexture->srv.get(), [](void* flag) { *static_cast<bool*>(flag) = true; }, &materialized);
		Require(calls.sharedBinds == 1 && cubemap.captures == 1 && materialized && cubemap.capturedScene == expectedScene && cubemap.nextTask == Task::kInferrence, "Due capture did not retain its binding/callback/order");
		foveation = { false, true };
		cubemap.nextTask = Task::kCapture2;
		cubemap.UpdateCubemap(nullptr);
		Require(calls.sharedBinds == 1 && cubemap.nextTask == Task::kCapture, "Hidden reflection task still bound constants");
		foveation = { true, false };
		cubemap.MarkCubemapRefreshHighPriority();
		cubemap.UpdateCubemap(nullptr);
		Require(calls.sharedBinds == 2 && cubemap.nextTask == Task::kInferrence, "Priority refresh was throttled");
		cubemap.stageReady = false;
		cubemap.nextTask = Task::kIrradiance;
		const auto submitted = calls.submissions.size();
		cubemap.UpdateCubemap(nullptr);
		Require(cubemap.nextTask == Task::kIrradiance && calls.submissions.size() == submitted, "Shader failure advanced or submitted the task");
		cubemap.stageReady = true;
		foveation = {};
		cubemap.activeReflections = true;
		cubemap.nextTask = Task::kCapture;
		for (auto expected : { Task::kInferrence, Task::kIrradiance, Task::kBC6HCompress, Task::kCapture2,
				 Task::kInferrence2, Task::kIrradiance2, Task::kBC6HCompress2, Task::kCapture }) {
			cubemap.UpdateCubemap(nullptr);
			Require(cubemap.nextTask == expected, "Cubemap stage order changed");
		}
	}

	winrt::com_ptr<ID3D11ShaderReflection> Compile(const wchar_t* path, bool vr, winrt::com_ptr<ID3D11ComputeShader>& shader)
	{
		PackageIncludes includes("package/Shaders", "features/Dynamic Cubemaps/Shaders");
		const D3D_SHADER_MACRO defines[]{ { "CSHADER", "1" }, { vr ? "VR" : nullptr, "1" }, { nullptr, nullptr } };
		winrt::com_ptr<ID3DBlob> bytecode, errors;
		const auto result = D3DCompileFromFile(path, defines, &includes, "main", "cs_5_0",
			D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
			0, bytecode.put(), errors.put());
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		shader = nullptr;
		Check(globals::d3d::device->CreateComputeShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, shader.put()));
		Util::SetResourceName(shader.get(), "CubemapTest::ProductionShader");
		winrt::com_ptr<ID3D11ShaderReflection> reflection;
		Check(D3DReflect(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), IID_PPV_ARGS(reflection.put())));
		return reflection;
	}

	std::vector<std::byte> ReadTexture(const Texture2D& texture)
	{
		auto desc = texture.desc;
		const UINT pixelSize = desc.Format == DXGI_FORMAT_R11G11B10_FLOAT ? 4 : 16;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = desc.MiscFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		winrt::com_ptr<ID3D11Texture2D> staging;
		Check(globals::d3d::device->CreateTexture2D(&desc, nullptr, staging.put()));
		Util::SetResourceName(staging.get(), "CubemapTest::TextureReadback");
		auto* context = globals::d3d::context->context;
		context->CopyResource(staging.get(), texture.resource.get());
		std::vector<std::byte> bytes;
		for (UINT face = 0; face < desc.ArraySize; ++face) {
			for (UINT mip = 0; mip < desc.MipLevels; ++mip) {
				const auto index = D3D11CalcSubresource(mip, face, desc.MipLevels);
				D3D11_MAPPED_SUBRESOURCE mapped{};
				Check(context->Map(staging.get(), index, D3D11_MAP_READ, 0, &mapped));
				const auto width = std::max(1u, desc.Width >> mip);
				const auto height = std::max(1u, desc.Height >> mip);
				for (UINT y = 0; y < height; ++y) {
					const auto* row = static_cast<const std::byte*>(mapped.pData) + y * mapped.RowPitch;
					bytes.insert(bytes.end(), row, row + width * pixelSize);
				}
				context->Unmap(staging.get(), index);
			}
		}
		return bytes;
	}

	void InitializeInput(DynamicCubemaps& cubemap)
	{
		D3D11_UNORDERED_ACCESS_VIEW_DESC desc{};
		desc.Format = cubemap.envInferredTexture->desc.Format;
		desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
		desc.Texture2DArray.ArraySize = 1;
		for (UINT face = 0; face < 6; ++face) {
			desc.Texture2DArray.FirstArraySlice = face;
			winrt::com_ptr<ID3D11UnorderedAccessView> view;
			Check(globals::d3d::device->CreateUnorderedAccessView(cubemap.envInferredTexture->resource.get(), &desc, view.put()));
			Util::SetResourceName(view.get(), "CubemapTest::InputFace UAV");
			const float color[]{ 0.05f + face * 0.2f, 1.5f / (face + 1), 0.2f + face * 0.3f, 1.0f };
			globals::d3d::context->context->ClearUnorderedAccessViewFloat(view.get(), color);
		}
	}

	void CheckShaderOutput(DynamicCubemaps& cubemap, RecordingContext& calls)
	{
		Compile(L"features/Dynamic Cubemaps/Shaders/DynamicCubemaps/BC6HEncodeCS.hlsl", false, cubemap.encoderShader);
		D3D11_SAMPLER_DESC sampler{};
		sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
		sampler.MaxLOD = D3D11_FLOAT32_MAX;
		Check(globals::d3d::device->CreateSamplerState(&sampler, &cubemap.computeSampler));
		Util::SetResourceName(cubemap.computeSampler, "CubemapTest::ComputeSampler");
		ConstantBuffer reference(ConstantBufferDesc<DynamicCubemaps::SpecularMapFilterSettingsCB>(), "CubemapTest::OriginalDynamicConstants");
		for (bool vr : { false, true }) {
			auto reflection = Compile(L"features/Dynamic Cubemaps/Shaders/DynamicCubemaps/SpecularIrradianceCS.hlsl", vr, cubemap.filterShader);
			D3D11ShaderTest::ConstantBuffer feature(globals::d3d::device, reflection.get(), "SharedData::FeatureData");
			for (auto size : { 128u, 256u }) {
				CheckStages(cubemap, calls, size);
				InitializeInput(cubemap);
				for (uint32_t linear : { 0u, 1u }) {
					feature.SetMember("SharedData::linearLightingSettings", "enableLinearLighting", linear);
					feature.Bind(calls.context);
					calls.executeShaders = true;
					auto run = [&](bool originalUploads) {
						uint32_t level = 1;
						bool filtering = true;
						if (originalUploads) {
							calls.beforeDispatch = [&] {
								if (filtering) {
									const float step = 1.0f / std::max(float(cubemap.activeCubemapMipLevels - 1), 1.0f);
									reference.Update(DynamicCubemaps::SpecularMapFilterSettingsCB{ level * step });
								} else {
									const uint32_t blocks = std::max(1u, std::max(1u, size >> level) / 4);
									reference.Update(DynamicCubemaps::BC6HEncodeCB{ blocks, blocks, level, 0 });
								}
								auto* buffer = reference.CB();
								calls.context->CSSetConstantBuffers(0, 1, &buffer);
								++level;
							};
						}
						Require(cubemap.Irradiance(false), "Shader-output filtering failed");
						filtering = false;
						level = 0;
						Require(cubemap.CompressToBC6H(false), "Shader-output encoding failed");
						calls.beforeDispatch = {};
						return std::array{ ReadTexture(*cubemap.envFilteredTexture), ReadTexture(*cubemap.bc6hScratchTexture), ReadTexture(*cubemap.bc6hTailScratchTexture) };
					};
					const auto before = calls.uploads;
					const auto actual = run(false);
					Require(calls.uploads == before, "Immutable shader execution still uploaded mip constants");
					const auto expected = run(true);
					Require(calls.uploads - before == cubemap.activeCubemapMipLevels * 2 - 1, "Reference did not exercise every original upload");
					Require(actual == expected, "Immutable constants changed filtered texels or encoded blocks");
					for (const auto& output : actual)
						Require(std::any_of(output.begin(), output.end(), [](std::byte value) { return value != std::byte{}; }), "Shader comparison produced only empty data");
					calls.executeShaders = false;
				}
			}
		}
		std::cout << "Bit-identical filtered texels and BC6H blocks: 128/256, flat/VR, Linear Lighting off/on\n";
	}
}

int main()
{
	try {
		winrt::com_ptr<ID3D11Device> device;
		winrt::com_ptr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
		RecordingContext calls{ context.get() };
		globals::d3d::device = device.get();
		globals::d3d::context = &calls;
		DynamicCubemaps cubemap;
		const char source[] = "[numthreads(1,1,1)] void main() {}";
		winrt::com_ptr<ID3DBlob> blob;
		Check(D3DCompile(source, sizeof(source), nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, blob.put(), nullptr));
		Check(device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, cubemap.noopShader.put()));
		Util::SetResourceName(cubemap.noopShader.get(), "CubemapTest::NoopShader");
		CheckSetup(cubemap);
		CheckStages(cubemap, calls, 128);
		CheckStages(cubemap, calls, 256);
		CheckCadence(cubemap, calls);
		Require(calls.uploads == 0, "Mip stages performed dynamic uploads");
		CheckShaderOutput(cubemap, calls);
		std::cout << "Cubemap immutable constants, dispatch bindings and cadence checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
