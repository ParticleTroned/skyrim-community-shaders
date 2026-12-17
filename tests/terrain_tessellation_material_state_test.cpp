#include "Features/TerrainTessellation/TerrainTessellationMaterialWork.h"
#include "Features/TerrainTessellation/TerrainTessellationSurface.h"
#include "Features/TerrainTessellationSettings.h"
#include "Utils/Finite.h"
#include "d3d_resource_naming.h"
#include <DirectXPackedVector.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <limits>
#include <memory>
#include <shared_mutex>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <winrt/base.h>

namespace DX
{
	void ThrowIfFailed(HRESULT value) { winrt::check_hresult(value); }
}
namespace REX::W32
{
	template <class T>
	T* AsReal(T* value)
	{
		return value;
	}
}
namespace RE
{
	template <class T>
	using NiPointer = std::shared_ptr<T>;
	struct RendererTexture
	{
		ID3D11ShaderResourceView* resourceView = nullptr;
	};
	struct NiSourceTexture
	{
		RendererTexture* rendererTexture = nullptr;
	};
	struct NiColorA
	{
		float red = 0, green = 0;
	};
	struct BSShaderMaterial
	{
		enum class Feature
		{
			kMultiTexLand,
			kMultiTexLandLODBlend
		};
		std::array<std::array<float, 2>, 2> texCoordOffset{};
		std::array<std::array<float, 2>, 2> texCoordScale{ std::array<float, 2>{ 1, 1 }, { 1, 1 } };
		uint32_t hashKey = 1;
		Feature GetFeature() const { return Feature::kMultiTexLand; }
	};
	struct BSLightingShaderMaterialLandscape : BSShaderMaterial
	{
		uint32_t numLandscapeTextures = 1;
		NiColorA landBlendParams;
		NiPointer<NiSourceTexture> diffuseTexture;
		std::array<NiPointer<NiSourceTexture>, 5> landscapeDiffuseTexture;
	};
	struct BSLightingShaderProperty
	{
		BSShaderMaterial* material = nullptr;
		const void* rtti = nullptr;
		const void* GetRTTI() const { return rtti; }
	};
	struct BSGeometry
	{
		struct Runtime
		{
			NiPointer<BSLightingShaderProperty> shaderProperty = std::make_shared<BSLightingShaderProperty>();
		} data;
		auto& GetGeometryRuntimeData() { return data; }
	};
}
struct BSLightingShaderMaterialPBRLandscape : RE::BSLightingShaderMaterialLandscape
{
	inline static const BSLightingShaderMaterialPBRLandscape* registered = nullptr;
	std::array<float, 6> displacementScales{ 1, 1, 1, 1, 1, 1 };
	std::array<bool, 6> isPbr{ true, true, true, true, true, true };
	std::array<RE::NiPointer<RE::NiSourceTexture>, 6> landscapeDisplacementTextures;
	static const BSLightingShaderMaterialPBRLandscape* GetRegistered(const RE::BSShaderMaterial* value)
	{
		return value == registered ? registered : nullptr;
	}
};
struct TerrainTessellationCache
{
	struct Renderer
	{
		const std::byte* rawVertexData = nullptr;
	};
	struct Quad
	{
		std::shared_ptr<RE::BSGeometry> geometry = std::make_shared<RE::BSGeometry>();
		Renderer* originalRenderer = nullptr;
	};
};
namespace globals
{
	namespace rtti
	{
		inline auto BSLightingShaderPropertyRTTI = std::make_shared<int>();
	}
	namespace game
	{
		struct Graphics
		{
			RE::NiPointer<RE::NiSourceTexture> defaultTextureBlack, defaultTextureNormalMap;
			auto& GetRuntimeData() { return *this; }
		};
		inline Graphics graphics;
		inline auto* graphicsState = &graphics;
	}
	namespace features
	{
		struct Extended
		{
			bool loaded = true;
			struct Settings
			{
				float ParallaxStrength = 1;
				uint32_t EnableParallax = 1, EnableTerrain = 1, EnableHeightBlending = 1;
			} settings;
		};
		inline Extended extendedMaterials;
		struct Variation
		{
			bool loaded = false;
		};
		inline Variation terrainVariation;
		struct PBR
		{
			bool loaded = true;
			struct Settings
			{
				uint32_t Enabled = 1;
			} settings;
		};
		inline PBR truePBR;
		struct Helper
		{
			bool enabled = false;
			struct Slots
			{
				std::array<RE::NiPointer<RE::NiSourceTexture>, 6> parallax;
			};
			std::shared_mutex extendedSlotsMutex;
			std::unordered_map<uint32_t, Slots> extendedSlots;
			bool IsRuntimeEnabled() const { return enabled; }
		};
		inline Helper terrainHelper;
	}
}
#include "terrain_material_under_test.h"

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

struct MaterialHeightFixture
{
	winrt::com_ptr<ID3D11ShaderResourceView> view;
	RE::RendererTexture renderer;
	RE::NiPointer<RE::NiSourceTexture> source = std::make_shared<RE::NiSourceTexture>();
	MaterialHeightFixture(ID3D11Device& device, DXGI_FORMAT format, UINT width = 64, UINT levels = 4)
	{
		D3D11_TEXTURE2D_DESC description{};
		description.Width = description.Height = width;
		description.MipLevels = levels;
		description.ArraySize = description.SampleDesc.Count = 1;
		description.Format = format;
		description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		winrt::com_ptr<ID3D11Texture2D> texture;
		winrt::check_hresult(device.CreateTexture2D(&description, nullptr, texture.put()));
		Util::SetResourceName(texture.get(), "TerrainMaterialStateTest::Height");
		winrt::check_hresult(device.CreateShaderResourceView(texture.get(), nullptr, view.put()));
		Util::SetResourceName(view.get(), "TerrainMaterialStateTest::Height SRV");
		renderer.resourceView = view.get();
		source->rendererTexture = &renderer;
	}
};

int main()
{
	try {
		winrt::com_ptr<ID3D11Device> device;
		winrt::com_ptr<ID3D11DeviceContext> context;
		winrt::check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG,
			nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
		MaterialHeightFixture valid(*device, DXGI_FORMAT_R8G8B8A8_UNORM), integer(*device, DXGI_FORMAT_R32_UINT);
		using Material = TerrainTessellationMaterial;
		using namespace TerrainTessellationSurface;
		std::array<std::byte, VertexCount * VertexStride> native{};
		for (uint32_t index = 0; index < VertexCount; ++index) {
			const uint32_t uv = uint32_t(DirectX::PackedVector::XMConvertFloatToHalf(float(index % 17))) |
			                    uint32_t(DirectX::PackedVector::XMConvertFloatToHalf(float(index / 17))) << 16;
			const uint32_t weights = 128u | (127u << 8);
			std::memcpy(native.data() + index * VertexStride + 16, &uv, 4);
			std::memcpy(native.data() + index * VertexStride + 32, &weights, 4);
		}
		TerrainTessellationCache::Renderer renderer{ native.data() };
		TerrainTessellationCache::Quad quad;
		quad.originalRenderer = &renderer;
		auto& property = *quad.geometry->data.shaderProperty;
		property.rtti = globals::rtti::BSLightingShaderPropertyRTTI.get();
		BSLightingShaderMaterialPBRLandscape pbr;
		BSLightingShaderMaterialPBRLandscape::registered = &pbr;
		property.material = &pbr;
		pbr.numLandscapeTextures = 2;
		pbr.landscapeDisplacementTextures[0] = valid.source;
		pbr.landscapeDisplacementTextures[1] = integer.source;
		pbr.displacementScales[1] = 0;
		TerrainTessellationPolicy::Settings settings;
		Require(Material::CaptureFrame(settings).mode == 0, "Disabled material path captured settings");
		settings.MaterialDisplacement = true;
		auto frame = Material::CaptureFrame(settings);
		Material material;
		std::shared_ptr<Material::Surface> surface;
		bool changed = false;
		Require(material.Prepare(surface, quad, frame, *device, *context, changed), "Valid first layer rejected");
		for (const auto& region : surface->detailRegions)
			Require(region.layers == 3 && region.minimumHeight == 0 && region.maximumHeight == 0,
				"Material detail bounds must retain immutable corner activity, including currently inactive height layers");
		Require(!surface->heights[1] && surface->dimensions[1][2] == 0, "Inactive height retained unvalidated texture state");
		const auto* attributes = surface->attributes.get();
		const auto* constants = surface->constants.get();
		Require(material.Prepare(surface, quad, frame, *device, *context, changed) && !changed &&
					surface->attributes.get() == attributes && surface->constants.get() == constants,
			"Warm material preparation replaced immutable resources");
		pbr.displacementScales[1] = 1;
		Require(!material.Prepare(surface, quad, frame, *device, *context, changed) && surface->reason == Material::Reason::Texture && changed,
			"Activating an integer height bypassed shader-sampling validation");
		pbr.landscapeDisplacementTextures[1] = valid.source;
		Require(material.Prepare(surface, quad, frame, *device, *context, changed) && surface->dimensions[1][2] == 4 &&
					surface->parameters.layers[1][2] == 3,
			"Valid replacement did not restore correct mip metadata");
		pbr.displacementScales[1] = 0;
		Require(material.Prepare(surface, quad, frame, *device, *context, changed) && changed && !surface->heights[1],
			"Disabling a layer did not release its sampling state");
		pbr.numLandscapeTextures = 1;
		pbr.landscapeDisplacementTextures[5] = integer.source;
		pbr.displacementScales[5] = std::numeric_limits<float>::quiet_NaN();
		Require(material.Prepare(surface, quad, frame, *device, *context, changed), "Unused PBR slots affected active layers");
		pbr.displacementScales[0] = 0;
		Require(!material.Prepare(surface, quad, frame, *device, *context, changed) && surface->reason == Material::Reason::NoLayers && !surface->heights[0],
			"Zero-scale material did not retain native rendering");
		pbr.displacementScales[0] = 1;
		pbr.texCoordScale[1][0] = 2;
		Require(!material.Prepare(surface, quad, frame, *device, *context, changed), "Inconsistent UV transforms were accepted");
		pbr.texCoordScale[1][0] = 1;
		const uint32_t invalidUV = 0x7e007e00;
		std::memcpy(native.data() + 16, &invalidUV, 4);
		surface.reset();
		Require(!material.Prepare(surface, quad, frame, *device, *context, changed) && surface->reason == Material::Reason::Attributes,
			"Nonfinite native attributes were accepted");
		std::memset(native.data() + 16, 0, 4);
		surface.reset();
		RE::BSLightingShaderMaterialLandscape legacy;
		legacy.diffuseTexture = valid.source;
		property.material = &legacy;
		frame.legacyTerrain = false;
		frame.helper = true;
		globals::features::terrainHelper.extendedSlots[legacy.hashKey].parallax[5] = valid.source;
		Require(!material.Prepare(surface, quad, frame, *device, *context, changed), "Unused helper layer enabled material displacement");
		globals::features::terrainHelper.extendedSlots[legacy.hashKey].parallax[0] = valid.source;
		Require(material.Prepare(surface, quad, frame, *device, *context, changed) && surface->parameters.layers[0][1] == 0,
			"Active helper height was not used");
		globals::features::terrainHelper.extendedSlots.clear();
		frame.legacyTerrain = true;
		Require(material.Prepare(surface, quad, frame, *device, *context, changed) && surface->parameters.layers[0][1] == 3,
			"Legacy alpha height fallback was not preserved");
		const auto info = device.as<ID3D11InfoQueue>();
		for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i) {
			SIZE_T size = 0;
			info->GetMessage(i, nullptr, &size);
			std::vector<std::byte> bytes(size);
			auto* message = reinterpret_cast<D3D11_MESSAGE*>(bytes.data());
			winrt::check_hresult(info->GetMessage(i, message, &size));
			Require(message->Severity > D3D11_MESSAGE_SEVERITY_WARNING, message->pDescription);
		}
		std::puts("Material snapshot transitions, formats, mips, active slots, UV rejection and resource reuse passed; D3D11 zero warnings/errors.");
	} catch (const winrt::hresult_error& error) {
		std::fprintf(stderr, "D3D11 failure: 0x%08X\n", uint32_t(error.code()));
		return 1;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
