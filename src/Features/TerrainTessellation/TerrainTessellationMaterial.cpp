#include "TerrainTessellationMaterial.h"

#include "Features/ExtendedMaterials.h"
#include "Features/TerrainHelper.h"
#include "Features/TerrainVariation.h"
#include "Globals.h"
#include "TruePBR/BSLightingShaderMaterialPBRLandscape.h"
#include "Utils/D3D.h"
#include "Utils/Finite.h"

#include <DirectXPackedVector.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <shared_mutex>

namespace
{
	using Surface = TerrainTessellationMaterial::Surface;
	using Frame = TerrainTessellationMaterial::Frame;
	using Parameters = TerrainTessellationMaterial::Parameters;
	using Textures = std::array<RE::NiPointer<RE::NiSourceTexture>, 6>;
	using namespace TerrainTessellationSurface;

	bool CaptureMaterial(const TerrainTessellationCache::Quad& quad, const Frame& frame, Parameters& parameters, Textures& textures)
	{
		auto* property = quad.geometry->GetGeometryRuntimeData().shaderProperty.get();
		if (!property || property->GetRTTI() != globals::rtti::BSLightingShaderPropertyRTTI.get())
			return false;
		auto* material = static_cast<RE::BSLightingShaderProperty*>(property)->material;
		if (!material)
			return false;
		for (size_t axis = 0; axis < 2; ++axis) {
			const auto offset = material->texCoordOffset[0][axis];
			const auto scale = material->texCoordScale[0][axis];
			if (!Util::IsFinite(offset) || !Util::IsFinite(scale) || std::abs(scale) < 1e-6f ||
				material->texCoordOffset[1][axis] != offset || material->texCoordScale[1][axis] != scale)
				return false;
			parameters.uvTransform[axis] = offset;
			parameters.uvTransform[axis + 2] = scale;
		}
		const auto* pbr = BSLightingShaderMaterialPBRLandscape::GetRegistered(material);
		const RE::NiColorA* blend = nullptr;
		if (pbr) {
			if (!frame.pbr || !frame.parallax || pbr->numLandscapeTextures == 0 || pbr->numLandscapeTextures > 6)
				return false;
			blend = &pbr->landBlendParams;
			for (size_t layer = 0; layer < pbr->numLandscapeTextures; ++layer) {
				const auto scale = pbr->displacementScales[layer];
				if (!Util::IsFinite(scale) || scale < 0 || scale > 64)
					return false;
				if (scale > 0 && pbr->isPbr[layer] && pbr->landscapeDisplacementTextures[layer] &&
					pbr->landscapeDisplacementTextures[layer] != globals::game::graphicsState->GetRuntimeData().defaultTextureBlack) {
					textures[layer] = pbr->landscapeDisplacementTextures[layer];
					parameters.layers[layer][0] = scale;
				}
			}
		} else {
			if (material->GetFeature() != RE::BSShaderMaterial::Feature::kMultiTexLandLODBlend &&
				material->GetFeature() != RE::BSShaderMaterial::Feature::kMultiTexLand)
				return false;
			const auto* landscape = static_cast<const RE::BSLightingShaderMaterialLandscape*>(material);
			if (landscape->numLandscapeTextures == 0 || landscape->numLandscapeTextures > 6)
				return false;
			blend = &landscape->landBlendParams;
			bool helperHeight = false;
			if (frame.helper && frame.parallax) {
				auto& helper = globals::features::terrainHelper;
				const std::shared_lock lock(helper.extendedSlotsMutex);
				if (const auto found = helper.extendedSlots.find(material->hashKey); found != helper.extendedSlots.end())
					for (size_t layer = 0; layer < landscape->numLandscapeTextures; ++layer)
						if (found->second.parallax[layer] && found->second.parallax[layer] != globals::game::graphicsState->GetRuntimeData().defaultTextureNormalMap) {
							textures[layer] = found->second.parallax[layer];
							helperHeight = true;
						}
			}
			if (!frame.legacyTerrain && !helperHeight)
				return false;
			for (size_t layer = 0; layer < landscape->numLandscapeTextures; ++layer) {
				parameters.layers[layer][0] = 1;
				if (!textures[layer]) {
					textures[layer] = layer == 0 ? landscape->diffuseTexture : landscape->landscapeDiffuseTexture[layer - 1];
					parameters.layers[layer][1] = 3;
				}
			}
		}
		parameters.landBlend = { blend->red, blend->green, 0, 0 };
		return Util::IsFinite(blend->red) && Util::IsFinite(blend->green);
	}

	bool CreateAttributes(Surface& surface, const TerrainTessellationCache::Quad& quad, ID3D11Device& device)
	{
		const auto* renderer = quad.originalRenderer;
		if (!renderer || !renderer->rawVertexData)
			return false;
		surface.layerCoverage = {};
		surface.detailRegions = {};
		std::array<std::array<uint32_t, 4>, VertexCount> attributes{};
		std::array<std::array<float, 2>, VertexCount> uv{};
		for (size_t vertex = 0; vertex < VertexCount; ++vertex) {
			const auto* bytes = renderer->rawVertexData + vertex * VertexStride;
			std::memcpy(&attributes[vertex][0], bytes + 16, 4);
			std::memcpy(&attributes[vertex][1], bytes + 32, 8);
			uint32_t layers = 0;
			for (size_t layer = 0; layer < 6; ++layer)
				if (((attributes[vertex][1 + layer / 4] >> ((layer % 4) * 8)) & 255) > 2) {
					surface.layerCoverage[layer] += 1.0f / VertexCount;
					layers |= 1u << layer;
				}
			float height;
			std::memcpy(&height, bytes + 8, sizeof(height));
			if (!TerrainTessellationMaterialWork::AddVertex(surface.detailRegions, uint32_t(vertex), layers, height))
				return false;

			uv[vertex] = { DirectX::PackedVector::XMConvertHalfToFloat(uint16_t(attributes[vertex][0])),
				DirectX::PackedVector::XMConvertHalfToFloat(uint16_t(attributes[vertex][0] >> 16)) };
			if (!Util::IsFinite(uv[vertex][0]) || !Util::IsFinite(uv[vertex][1]))
				return false;
		}
		surface.uvSteps = { uv[1][0] - uv[0][0], uv[1][1] - uv[0][1],
			uv[QuadDimension][0] - uv[0][0], uv[QuadDimension][1] - uv[0][1] };
		for (size_t vertex = 0; vertex < VertexCount; ++vertex)
			for (size_t axis = 0; axis < 2; ++axis) {
				const float expected = uv[0][axis] + float(vertex % QuadDimension) * surface.uvSteps[axis] +
				                       float(vertex / QuadDimension) * surface.uvSteps[axis + 2];
				if (std::abs(uv[vertex][axis] - expected) > std::max(0.001f, std::abs(expected) * 0.001f))
					return false;
			}
		D3D11_TEXTURE2D_DESC description{};
		description.Width = description.Height = QuadDimension;
		description.MipLevels = description.ArraySize = 1;
		description.Format = DXGI_FORMAT_R32G32B32A32_UINT;
		description.SampleDesc = { 1, 0 };
		description.Usage = D3D11_USAGE_IMMUTABLE;
		description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		D3D11_SUBRESOURCE_DATA data{ attributes.data(), QuadDimension * sizeof(attributes[0]), 0 };
		winrt::com_ptr<ID3D11Texture2D> texture;
		DX::ThrowIfFailed(device.CreateTexture2D(&description, &data, texture.put()));
		Util::SetResourceName(texture.get(), "TerrainTessellation::MaterialAttributes");
		DX::ThrowIfFailed(device.CreateShaderResourceView(texture.get(), nullptr, surface.attributes.put()));
		Util::SetResourceName(surface.attributes.get(), "TerrainTessellation::MaterialAttributes SRV");
		return true;
	}

	bool TextureDimensions(ID3D11ShaderResourceView& view, ID3D11Device& device, std::array<uint32_t, 3>& dimensions)
	{
		D3D11_SHADER_RESOURCE_VIEW_DESC description{};
		view.GetDesc(&description);
		if (description.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D)
			return false;
		UINT support = 0;
		if (FAILED(device.CheckFormatSupport(description.Format, &support)) || !(support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE))
			return false;
		winrt::com_ptr<ID3D11Resource> resource;
		view.GetResource(resource.put());
		const auto texture = resource.try_as<ID3D11Texture2D>();
		if (!texture)
			return false;
		D3D11_TEXTURE2D_DESC textureDescription{};
		texture->GetDesc(&textureDescription);
		const auto first = description.Texture2D.MostDetailedMip;
		if (first >= textureDescription.MipLevels || first >= 32)
			return false;
		dimensions = { std::max(1u, textureDescription.Width >> first), std::max(1u, textureDescription.Height >> first),
			std::min(description.Texture2D.MipLevels, textureDescription.MipLevels - first) };
		return dimensions[2] != 0;
	}
}

TerrainTessellationMaterial::Frame TerrainTessellationMaterial::CaptureFrame(const TerrainTessellationPolicy::Settings& settings)
{
	Frame frame;
	if (!settings.MaterialDisplacement || !globals::features::extendedMaterials.loaded)
		return frame;
	const auto material = globals::features::extendedMaterials.settings;
	frame.strength = Util::ClampFinite(material.ParallaxStrength, 0.0f, 2.0f, 0.0f);
	frame.mode = settings.AggressiveMaterialDisplacement ? 2 : 1;
	frame.factor = settings.MaterialFactor;
	frame.automatic = settings.AutomaticMaterialDisplacement;
	frame.parallax = material.EnableParallax != 0;
	frame.legacyTerrain = material.EnableTerrain != 0;
	if (!frame.parallax && !frame.legacyTerrain)
		frame.mode = 0;
	frame.heightBlending = material.EnableHeightBlending != 0;
	frame.variation = globals::features::terrainVariation.loaded;
	frame.pbr = globals::features::truePBR.loaded && globals::features::truePBR.settings.Enabled != 0;
	frame.helper = globals::features::terrainHelper.IsRuntimeEnabled();
	return frame;
}

bool TerrainTessellationMaterial::Prepare(std::shared_ptr<Surface>& surface, const TerrainTessellationCache::Quad& quad,
	const Frame& frame, ID3D11Device& device, ID3D11DeviceContext& context, bool& changed)
{
	changed = false;
	if (!surface)
		surface = std::make_shared<Surface>();
	const bool previous = surface->ready;
	surface->ready = false;
	changed = previous;
	const auto reject = [&](Reason reason) {
		surface->reason = reason;
		surface->heights = {};
		surface->dimensions = {};
		return false;
	};
	Parameters parameters;
	Textures textures;
	if (!CaptureMaterial(quad, frame, parameters, textures)) {
		return reject(Reason::Unsupported);
	}
	if (std::ranges::none_of(parameters.layers, [](const auto& layer) { return layer[0] > 0; })) {
		return reject(Reason::NoLayers);
	}
	if (!surface->attributes && !surface->attributesChecked) {
		surface->attributesChecked = true;
		CreateAttributes(*surface, quad, device);
	}
	if (!surface->attributes) {
		return reject(Reason::Attributes);
	}
	const auto& step = surface->uvSteps;
	const float du = std::hypot(step[0] * parameters.uvTransform[2], step[1] * parameters.uvTransform[3]);
	const float dv = std::hypot(step[2] * parameters.uvTransform[2], step[3] * parameters.uvTransform[3]);
	const float uvStep = std::max(du, dv);
	if (!Util::IsFinite(uvStep) || uvStep < 1e-6f) {
		return reject(Reason::UVs);
	}
	parameters.geometry = { Spacing / uvStep, frame.heightBlending ? 3.0f : 1.0f, 0, TerrainTessellationLimits::MaximumMaterialOffset };
	bool resourcesChanged = false;
	float activeLayers = 0;
	for (size_t layer = 0; layer < 6; ++layer) {
		auto* source = parameters.layers[layer][0] > 0 && textures[layer] ? textures[layer]->rendererTexture : nullptr;
		auto* view = source ? REX::W32::AsReal(source->resourceView) : nullptr;
		if (parameters.layers[layer][0] > 0) {
			activeLayers += surface->layerCoverage[layer];
			if (!view || ((surface->heights[layer].get() != view || surface->dimensions[layer][2] == 0) && !TextureDimensions(*view, device, surface->dimensions[layer]))) {
				return reject(Reason::Texture);
			}
			const auto& dimensions = surface->dimensions[layer];
			parameters.layers[layer][2] = std::clamp(std::log2(std::max(dimensions[0], dimensions[1]) * uvStep / frame.factor), 0.0f, float(dimensions[2] - 1));
		} else {
			surface->dimensions[layer] = {};
		}
		if (surface->heights[layer].get() != view) {
			resourcesChanged = true;
			surface->heights[layer].copy_from(view);
		}
	}
	if (!sampler) {
		D3D11_SAMPLER_DESC description{};
		description.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		description.AddressU = description.AddressV = description.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
		description.MaxLOD = D3D11_FLOAT32_MAX;
		DX::ThrowIfFailed(device.CreateSamplerState(&description, sampler.put()));
		Util::SetResourceName(sampler.get(), "TerrainTessellation::MaterialSampler");
	}
	if (!surface->constants) {
		D3D11_BUFFER_DESC description{};
		description.ByteWidth = sizeof(Parameters);
		description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		D3D11_SUBRESOURCE_DATA data{ &parameters, 0, 0 };
		DX::ThrowIfFailed(device.CreateBuffer(&description, &data, surface->constants.put()));
		Util::SetResourceName(surface->constants.get(), "TerrainTessellation::MaterialParameters");
	} else if (parameters != surface->parameters) {
		context.UpdateSubresource(surface->constants.get(), 0, nullptr, &parameters, 0, 0);
	}
	changed = previous && (resourcesChanged || parameters != surface->parameters);
	surface->activeLayers = std::clamp(activeLayers, 1.0f, 6.0f);
	surface->parameters = parameters;
	surface->ready = true;
	surface->reason = Reason::Ready;
	return true;
}
