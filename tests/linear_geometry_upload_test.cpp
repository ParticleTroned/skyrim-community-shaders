#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>

struct ID3D11Buffer
{};
struct ConstantBuffer
{
	inline static unsigned liveInstances = 0;
	inline static unsigned destroyedInstances = 0;
	inline static bool failCreation = false;
	template <class T>
	ConstantBuffer(T, const char*)
	{
		if (failCreation)
			throw std::runtime_error("creation failed");
		++liveInstances;
	}
	~ConstantBuffer()
	{
		--liveInstances;
		++destroyedInstances;
	}
	ID3D11Buffer resource;
	std::array<std::byte, 16> bytes{};
	unsigned uploads = 0;
	bool fail = false;
	template <class T>
	void Update(const T& data)
	{
		if (fail)
			throw std::runtime_error("upload failed");
		std::memcpy(bytes.data(), &data, sizeof(data));
		++uploads;
	}
	ID3D11Buffer* CB() { return &resource; }
};
template <class T>
int ConstantBufferDesc()
{
	return 0;
}
namespace RE
{
	struct BSLightingShaderProperty
	{
		float emissiveMult = 1;
		void* GetRTTI() { return this; }
	};
	struct BSRenderPass
	{
		BSLightingShaderProperty* shaderProperty = nullptr;
	};
}
enum class DXGI_FORMAT
{
	Unknown,
	UNORM,
	SRGB
};
struct D3D11_SHADER_RESOURCE_VIEW_DESC
{
	DXGI_FORMAT Format{};
};
struct TestView
{
	DXGI_FORMAT format = DXGI_FORMAT::Unknown;
	unsigned queries = 0;
	void GetDesc(D3D11_SHADER_RESOURCE_VIEW_DESC* desc)
	{
		++queries;
		desc->Format = format;
	}
};
namespace DirectX
{
	bool IsSRGB(DXGI_FORMAT format) { return format == DXGI_FORMAT::SRGB; }
}
namespace REX::W32
{
	TestView* AsReal(TestView* view) { return view; }
}
namespace SIE::ShaderCache
{
	enum class LightingShaderFlags : uint32_t
	{
		ProjectedUV = 1 << 15
	};
	enum class LightingShaderTechniques : uint32_t
	{
		Hair = 6
	};
}
namespace globals
{
	namespace game
	{
		bool isVR = false;
		struct ShadowState
		{
			struct Data
			{
				TestView* PSTexture[16]{};
			} flat, vr;
			Data& GetRuntimeData() { return flat; }
			Data& GetVRRuntimeData() { return vr; }
		};
		ShadowState* shadowState = nullptr;
	}
	namespace rtti
	{
		struct Type
		{
			void* value = nullptr;
			void* get() const { return value; }
		} BSLightingShaderPropertyRTTI;
	}
	namespace d3d
	{
		struct Context
		{
			unsigned binds = 0;
			ID3D11Buffer* bound = nullptr;
			void PSSetConstantBuffers(unsigned slot, unsigned count, ID3D11Buffer** buffer)
			{
				if (slot != 8 || count != 1)
					throw std::runtime_error("wrong binding");
				bound = *buffer;
				++binds;
			}
		} testContext;
		Context* context = &testContext;
	}
}
#define GET_INSTANCE_MEMBER(value, source) \
	auto& value = globals::game::isVR ? source->GetVRRuntimeData().value : source->GetRuntimeData().value;
struct State
{
#include "projected_texture_flags.h"
	uint32_t currentPixelDescriptor = 0;
	struct
	{
		uint32_t ExtraFeatureDescriptor = 0;
	} permutationData;
	void UpdateProjectedTexturePermutation(RE::BSRenderPass* pass);
};
#include "projected_texture_permutation.h"
constexpr unsigned kPerGeometryCBRegister = 8;
struct LinearLighting
{
#include "linear_geometry_payload.h"
	std::array<std::byte, sizeof(PerGeometryData)> lastUploadedPerGeometryBytes{};
	bool perGeometryUploadValid = false;
	bool enabled = true;
	bool IsRuntimeEnabled() const { return enabled; }
	void SetupResources();
	void BSLightingShader_SetupGeometry(RE::BSRenderPass* pass);
};
#include "linear_geometry_resources.h"
#include "linear_geometry_upload.h"

void Require(bool value)
{
	if (!value)
		throw std::runtime_error("geometry upload contract failed");
}
void CheckGeometryUploads()
{
	LinearLighting lighting;
	RE::BSLightingShaderProperty property;
	RE::BSRenderPass pass{ &property };
	globals::rtti::BSLightingShaderPropertyRTTI.value = &property;
	lighting.SetupResources();
	Require(ConstantBuffer::liveInstances == 1);
	auto& context = globals::d3d::testContext;
	for (std::uint32_t bits : { 0u, 0x80000000u, 0x3f800000u, 0x7f800000u, 0x7fc00001u, 0x7fc00002u, 1u }) {
		property.emissiveMult = std::bit_cast<float>(bits);
		const auto uploads = lighting.PerGeometryCB->uploads;
		const auto binds = context.binds;
		lighting.BSLightingShader_SetupGeometry(&pass);
		context.bound = nullptr;
		lighting.BSLightingShader_SetupGeometry(&pass);
		Require(lighting.PerGeometryCB->uploads == uploads + 1 && context.binds == binds + 2);
		Require(context.bound == lighting.PerGeometryCB->CB());
		Require(std::memcmp(lighting.PerGeometryCB->bytes.data(), &property.emissiveMult, sizeof(float)) == 0);
	}
	const auto binds = context.binds;
	lighting.enabled = false;
	lighting.BSLightingShader_SetupGeometry(&pass);
	Require(context.binds == binds);
	lighting.enabled = true;
	lighting.BSLightingShader_SetupGeometry(nullptr);
	const float neutralEmission = 1;
	Require(context.binds == binds + 1 &&
			std::memcmp(lighting.PerGeometryCB->bytes.data(), &neutralEmission, sizeof(float)) == 0);
	property.emissiveMult = 2;
	lighting.PerGeometryCB->fail = true;
	bool failed = false;
	try {
		lighting.BSLightingShader_SetupGeometry(&pass);
	} catch (const std::runtime_error&) {
		failed = true;
	}
	Require(failed && !lighting.perGeometryUploadValid && context.binds == binds + 1);
	lighting.PerGeometryCB->fail = false;
	lighting.BSLightingShader_SetupGeometry(&pass);
	Require(lighting.perGeometryUploadValid);
	const auto destroyedBeforeReplacement = ConstantBuffer::destroyedInstances;
	lighting.SetupResources();
	Require(ConstantBuffer::liveInstances == 1 &&
			ConstantBuffer::destroyedInstances == destroyedBeforeReplacement + 1 &&
			!lighting.perGeometryUploadValid);
	lighting.BSLightingShader_SetupGeometry(&pass);
	Require(lighting.PerGeometryCB->uploads == 1);
	auto* retainedBuffer = lighting.PerGeometryCB.get();
	ConstantBuffer::failCreation = true;
	failed = false;
	try {
		lighting.SetupResources();
	} catch (const std::runtime_error&) {
		failed = true;
	}
	ConstantBuffer::failCreation = false;
	Require(failed && lighting.PerGeometryCB.get() == retainedBuffer &&
			ConstantBuffer::liveInstances == 1 &&
			ConstantBuffer::destroyedInstances == destroyedBeforeReplacement + 1 &&
			!lighting.perGeometryUploadValid);
	lighting.BSLightingShader_SetupGeometry(&pass);
	Require(lighting.PerGeometryCB->uploads == 2 && lighting.perGeometryUploadValid &&
			context.bound == lighting.PerGeometryCB->CB());
	pass.shaderProperty = nullptr;
	lighting.BSLightingShader_SetupGeometry(&pass);
	const float defaultEmission = 1;
	Require(std::memcmp(lighting.PerGeometryCB->bytes.data(), &defaultEmission, sizeof(float)) == 0);
}

void CheckProjectedViews()
{
	constexpr auto srgbBit = static_cast<uint32_t>(State::ExtraFeatureDescriptors::ProjectedTextureIsSRGB);
	constexpr auto unrelated = ~srgbBit;
	constexpr auto projected = static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::ProjectedUV);
	State state;
	RE::BSRenderPass pass;
	globals::game::ShadowState shadow;
	TestView encoded{ DXGI_FORMAT::UNORM }, linear{ DXGI_FORMAT::SRGB };
	for (bool vr : { false, true }) {
		globals::game::isVR = vr;
		shadow.flat.PSTexture[3] = &encoded;
		shadow.vr.PSTexture[3] = &linear;
		for (unsigned condition = 0; condition < 6; ++condition) {
			globals::game::shadowState = condition == 1 ? nullptr : &shadow;
			state.currentPixelDescriptor = condition == 2 ? 0 : projected;
			if (condition == 3)
				state.currentPixelDescriptor |= static_cast<uint32_t>(SIE::ShaderCache::LightingShaderTechniques::Hair) << 24;
			state.permutationData.ExtraFeatureDescriptor = unrelated | srgbBit;
			const auto before = encoded.queries + linear.queries;
			state.UpdateProjectedTexturePermutation(condition == 0 ? nullptr : &pass);
			const bool query = condition >= 4;
			Require(encoded.queries + linear.queries == before + (query ? 1 : 0));
			Require(state.permutationData.ExtraFeatureDescriptor == (unrelated | (query && vr ? srgbBit : 0)));
		}
		auto& active = vr ? shadow.vr : shadow.flat;
		for (auto* view : { &linear, &encoded, static_cast<TestView*>(nullptr), &linear }) {
			active.PSTexture[3] = view;
			state.UpdateProjectedTexturePermutation(&pass);
			Require(state.permutationData.ExtraFeatureDescriptor == (unrelated | (view == &linear ? srgbBit : 0)));
		}
	}
	globals::game::shadowState = nullptr;
}

int main()
{
	CheckGeometryUploads();
	CheckProjectedViews();
	Require(ConstantBuffer::liveInstances == 0);
}
