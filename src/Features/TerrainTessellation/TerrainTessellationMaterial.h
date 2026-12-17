#pragma once

#include "../TerrainTessellationSettings.h"
#include "TerrainTessellationCache.h"
#include "TerrainTessellationMaterialWork.h"

#include <array>
#include <memory>
#include <string_view>

/** Publishes one retained material snapshot per admitted chunk and render frame. */
class TerrainTessellationMaterial
{
public:
	enum class Reason : size_t
	{
		Ready,
		Unsupported,
		NoLayers,
		Attributes,
		UVs,
		Texture,
		AutomaticCost
	};
	static constexpr std::array<std::string_view, 7> ReasonNames{ "ready", "unsupportedOrInactive", "noHeightLayers", "invalidAttributes", "invalidUVs", "missingHeightTexture", "automaticCost" };
	using Vector = std::array<float, 4>;
	struct Parameters
	{
		Vector uvTransform{};
		Vector landBlend{};
		std::array<Vector, 6> layers{};
		Vector geometry{};
		bool operator==(const Parameters&) const = default;
	};
	static_assert(sizeof(Parameters) == 144);
	struct Frame
	{
		uint32_t mode = 0, factor = 8;
		float strength = 0;
		bool automatic = true;
		bool parallax = false, legacyTerrain = false, heightBlending = false, variation = false, pbr = false, helper = false;
		bool operator==(const Frame&) const = default;
	};
	struct Surface
	{
		winrt::com_ptr<ID3D11ShaderResourceView> attributes;
		std::array<winrt::com_ptr<ID3D11ShaderResourceView>, 6> heights;
		winrt::com_ptr<ID3D11Buffer> constants;
		Parameters parameters{};
		Vector uvSteps{};
		std::array<float, 6> layerCoverage{};
		TerrainTessellationMaterialWork::Regions detailRegions{};
		float activeLayers = 1;
		std::array<std::array<uint32_t, 3>, 6> dimensions{};
		bool ready = false, attributesChecked = false;
		Reason reason = Reason::NoLayers;
	};

	/** Reads the existing render-frame material settings only when the prototype is requested. */
	static Frame CaptureFrame(const TerrainTessellationPolicy::Settings& settings);
	/** Reuses immutable native attributes and uploads constants only when material inputs change. */
	bool Prepare(std::shared_ptr<Surface>& surface, const TerrainTessellationCache::Quad& quad,
		const Frame& frame, ID3D11Device& device, ID3D11DeviceContext& context, bool& changed);
	ID3D11SamplerState* Sampler() const { return sampler.get(); }
	void Clear() { sampler = nullptr; }

private:
	winrt::com_ptr<ID3D11SamplerState> sampler;
};
