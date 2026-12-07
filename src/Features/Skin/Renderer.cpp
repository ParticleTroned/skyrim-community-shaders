#include "Features/Skin.h"
#include "Profiles.h"

#include "Globals.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/DdsResource.h"
#include "Utils/StringUtils.h"

#include <DirectXTex.h>
#include <algorithm>
#include <cstring>

namespace
{
	constexpr UINT PerGeometrySlot = 7;
	constexpr UINT DetailSlot = 72;
	constexpr UINT ThicknessSlot = 99;
	constexpr UINT ExtraSlot = 74;
	constexpr UINT SamplerSlot = 7;
	constexpr size_t MaxTextureEntries = 256;
	constexpr size_t TextureLoadsPerFrame = 4;

	winrt::com_ptr<ID3D11ShaderResourceView> LoadTexture(const char* a_path, const char* a_name, bool* a_reconstructZ = nullptr, bool* a_grayscale = nullptr)
	{
		RE::BSResourceNiBinaryStream stream(a_path);
		if (!stream.good())
			return {};
		try {
			DirectX::ScratchImage image;
			DX::ThrowIfFailed(Util::LoadDDSImageFromResource(a_path, image));
			const auto format = DirectX::MakeLinear(image.GetMetadata().format);
			switch (format) {
			case DXGI_FORMAT_R8_UNORM:
			case DXGI_FORMAT_R8G8B8A8_UNORM:
			case DXGI_FORMAT_B8G8R8A8_UNORM:
			case DXGI_FORMAT_BC1_UNORM:
			case DXGI_FORMAT_BC2_UNORM:
			case DXGI_FORMAT_BC3_UNORM:
			case DXGI_FORMAT_BC4_UNORM:
			case DXGI_FORMAT_BC5_UNORM:
			case DXGI_FORMAT_BC7_UNORM:
				break;
			default:
				throw std::runtime_error("Skin maps require an unsigned normalized DDS format");
			}
			if (!a_reconstructZ && format == DXGI_FORMAT_BC5_UNORM)
				throw std::runtime_error("Skin parameter and wetness maps require color or grayscale channels");
			const bool grayscale = format == DXGI_FORMAT_R8_UNORM || format == DXGI_FORMAT_BC4_UNORM;
			if (grayscale && !a_grayscale)
				throw std::runtime_error("Skin detail and parameter maps require multiple channels");
			image.OverrideFormat(format);
			auto view = Util::CreateDDSTextureFromImage(globals::d3d::device, image, a_name);
			if (a_reconstructZ)
				*a_reconstructZ = format == DXGI_FORMAT_BC5_UNORM;
			if (a_grayscale)
				*a_grayscale = grayscale;
			return view;
		} catch (const std::exception& error) {
			logger::warn("Advanced Skin texture {} unavailable: {}", a_path, error.what());
			return {};
		}
	}

	std::string_view TextureBase(const RE::BSLightingShaderMaterialBase& a_material)
	{
		auto path = [](const RE::NiSourceTexture* texture, RE::BSTextureSet* set, RE::BSTextureSet::Texture slot) -> std::string_view {
			if (texture && !texture->name.empty())
				return texture->name.c_str();
			const auto* value = set ? set->GetTexturePath(slot) : nullptr;
			return value ? value : "";
		};
		const auto specular = path(a_material.specularBackLightingTexture.get(), a_material.textureSet.get(), RE::BSTextureSet::Texture::kSpecular);
		if (Util::IEndsWithAsciiInsensitive(specular, "_s.dds"))
			return specular.substr(0, specular.size() - 6);
		const auto normal = path(a_material.normalTexture.get(), a_material.textureSet.get(), RE::BSTextureSet::Texture::kNormal);
		for (std::string_view suffix : { "_msn.dds", "_n.dds", ".dds" })
			if (Util::IEndsWithAsciiInsensitive(normal, suffix))
				return normal.substr(0, normal.size() - suffix.size());
		return {};
	}

	const RE::BSLightingShaderMaterialBase* SkinMaterial(const RE::BSShaderProperty* a_property)
	{
		const auto* material = a_property ? a_property->material : nullptr;
		using Feature = RE::BSShaderMaterial::Feature;
		return material && material->GetType() == RE::BSShaderMaterial::Type::kLighting &&
		               (material->GetFeature() == Feature::kFaceGen || material->GetFeature() == Feature::kFaceGenRGBTint) ?
		           static_cast<const RE::BSLightingShaderMaterialBase*>(material) :
		           nullptr;
	}

	bool HasThickness(const RE::BSLightingShaderMaterialBase& a_material)
	{
		auto* set = a_material.textureSet.get();
		if (!set)
			return false;
		// Mesh slot 2 and TXST entry 3 address the same skin thickness input.
		if (auto* form = skyrim_cast<RE::BGSTextureSet*>(set))
			return !form->textures[3].textureName.empty();
		const auto* path = set->GetTexturePath(RE::BSTextureSet::Texture::kSubsurfaceTint);
		return path && *path;
	}

	bool IsHead(const RE::BSRenderPass& a_pass)
	{
		if (a_pass.shaderProperty->material->GetFeature() == RE::BSShaderMaterial::Feature::kFaceGen)
			return true;
		for (auto* node = a_pass.geometry->parent; node; node = node->parent)
			if (netimmerse_cast<RE::BSFaceGenNiNode*>(node))
				return true;
		return false;
	}
}

Skin::SamplerState::SamplerState(ID3D11DeviceContext* a_context) : context(a_context)
{
	context->PSGetSamplers(SamplerSlot, 1, previous.put());
}

Skin::SamplerState::~SamplerState()
{
	auto* sampler = previous.get();
	context->PSSetSamplers(SamplerSlot, 1, &sampler);
}

void Skin::EndPass()
{
	samplerState.reset();
	resourcesDirty = false;
}

void Skin::ResetResources()
{
	EndPass();
	pendingViews = {};
	pendingThickness = nullptr;
	extraTextures.clear();
	pendingTextureCount = 0;
	hasTextureLoadFrame = false;
	actorWetness.clear();
	hasPreviousData = false;
	lastPruneFrame = 0;
}

void Skin::ReloadTextures()
{
	EndPass();
	pendingViews = {};
	pendingThickness = nullptr;
	extraTextures.clear();
	pendingTextureCount = 0;
	hasTextureLoadFrame = false;
	LoadDetailTexture();
}

void Skin::LoadDetailTexture()
{
	bool reconstruct = false;
	if (auto replacement = LoadTexture("Shaders\\Skin\\skin_detail_n.dds", "Skin::Detail", &reconstruct)) {
		detailTexture = std::move(replacement);
		detailReconstructZ = reconstruct;
	} else
		logger::warn("Advanced Skin detail reload failed; retaining the previous valid detail texture");
}

void Skin::SetupResources()
{
	ResetResources();
	SkinProfiles::ResetIfCreated();
	profileGeometryCB.reset();
	hasPreviousProfileData = false;
	perGeometryCB.reset();
	detailTexture = nullptr;
	detailSampler = nullptr;
	resourceError.clear();
	try {
		auto description = ConstantBufferDesc<PerGeometryData>(false);
		description.ByteWidth = sizeof(PerGeometryData);
		perGeometryCB = std::make_unique<ConstantBuffer>(description, "Skin::PerGeometry");
		D3D11_SAMPLER_DESC sampler{};
		sampler.Filter = D3D11_FILTER_ANISOTROPIC;
		sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
		sampler.MaxAnisotropy = 16;
		sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
		sampler.MaxLOD = D3D11_FLOAT32_MAX;
		DX::ThrowIfFailed(globals::d3d::device->CreateSamplerState(&sampler, detailSampler.put()));
		Util::SetResourceName(detailSampler.get(), "Skin::DetailSampler");
		LoadDetailTexture();
	} catch (const std::exception& error) {
		resourceError = error.what();
		logger::error("Advanced Skin resources unavailable; retaining normal lighting: {}", resourceError);
	}
}

void Skin::Prepass()
{
	if (settings.EnableSkin && resourceError.empty() && SkinProfiles::Enabled()) {
		try {
			if (!profileGeometryCB)
				profileGeometryCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<ProfileGeometryData>(false), "Skin::ProfileGeometry");
			SkinProfiles::Get().Prepass(*this);
		} catch (const std::exception& error) {
			SkinProfiles::SetEnabled(false);
			logger::warn("Skin profile resources unavailable: {}", error.what());
		}
	}
	if (!settings.EnableSkin || !resourceError.empty() || pendingTextureCount == 0 ||
		(hasTextureLoadFrame && lastTextureLoadFrame == globals::state->frameCount))
		return;
	lastTextureLoadFrame = globals::state->frameCount;
	hasTextureLoadFrame = true;
	size_t loadedCount = 0;
	for (auto& [path, entry] : extraTextures) {
		if (!entry.pending)
			continue;
		const auto resourcePath = Util::ToLowerAscii(path);
		entry.views[0] = LoadTexture((resourcePath + "_wet.dds").c_str(), "Skin::Wetness", nullptr, &entry.wetnessIsGrayscale);
		entry.views[1] = LoadTexture((resourcePath + "_rfaos.dds").c_str(), "Skin::Parameters");
		entry.pending = false;
		--pendingTextureCount;
		if (++loadedCount == TextureLoadsPerFrame)
			break;
	}
}

Skin::ExtraTextures* Skin::FindExtraTextures(const RE::BSLightingShaderMaterialBase& a_material)
{
	const auto key = TextureBase(a_material);
	if (key.empty())
		return nullptr;
	const auto frame = globals::state->frameCount;
	if (auto it = extraTextures.find(key); it != extraTextures.end()) {
		it->second.lastFrame = frame;
		return &it->second;
	}
	if (extraTextures.size() >= MaxTextureEntries) {
		const auto oldest = std::ranges::max_element(extraTextures, [frame](const auto& a, const auto& b) {
			return frame - a.second.lastFrame < frame - b.second.lastFrame;
		});
		if (oldest->second.lastFrame == frame)
			return nullptr;
		if (oldest->second.pending)
			--pendingTextureCount;
		extraTextures.erase(oldest);
	}
	auto& entry = extraTextures.try_emplace(std::string(key), ExtraTextures{ {}, frame, true }).first->second;
	++pendingTextureCount;
	return &entry;
}

bool Skin::IsOverlay(const RE::BSRenderPass& a_pass)
{
	if (!SkinMaterial(a_pass.shaderProperty) || !a_pass.shaderProperty->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kSkinned))
		return false;
	const auto& geometry = *a_pass.geometry;
	const auto* alpha = geometry.GetGeometryRuntimeData().alphaProperty.get();
	if (!alpha || !alpha->GetAlphaBlending())
		return false;
	if (geometry.name.empty())
		return false;
	std::string_view name = geometry.name.c_str();
	const auto separator = name.find(" [");
	if (separator == std::string_view::npos)
		return false;
	const auto part = name.substr(0, separator);
	if (part != "Body" && part != "Hands" && part != "Feet" && part != "Face" && part != "Hair")
		return false;
	name.remove_prefix(separator + 2);
	if (name.starts_with("SOvl"))
		name.remove_prefix(4);
	else if (name.starts_with("Ovl"))
		name.remove_prefix(3);
	else
		return false;
	if (!name.ends_with(']'))
		return false;
	name.remove_suffix(1);
	return !name.empty() && name.find_first_not_of("0123456789") == std::string_view::npos;
}

void Skin::BeginPass(RE::BSRenderPass* a_pass)
{
	EndPass();
	if (!loaded || !settings.EnableSkin || !perGeometryCB || !resourceError.empty() ||
		!globals::shaderCache->IsEnabled() || globals::state->selectedCustomPixelShaderType != RE::BSShader::Type::Lighting)
		return;
	pendingViews = {};
	pendingThickness = nullptr;
	pendingDetail = nullptr;
	pendingProfile = false;
	useDetailSampler = false;
	PerGeometryData data{};
	data.flags.w = -1;
	if (a_pass && a_pass->geometry && a_pass->shaderProperty && !IsOverlay(*a_pass)) {
		if (IsWetnessEnabled())
			data.wetness = GetWetness(a_pass->geometry, a_pass->shaderProperty->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kSkinned));
		if (const auto* material = SkinMaterial(a_pass->shaderProperty)) {
			const auto& lighting = *material;
			bool grayscale = false;
			if (const auto* textures = FindExtraTextures(lighting)) {
				pendingViews = textures->views;
				grayscale = textures->wetnessIsGrayscale;
			}
			const auto* thickness = lighting.rimSoftLightingTexture.get();
			if (thickness && thickness->rendererTexture && !thickness->name.empty() && HasThickness(lighting))
				pendingThickness.copy_from(REX::W32::AsReal(thickness->rendererTexture->resourceView));
			const float detailFlags = float(detailReconstructZ) + (IsHead(*a_pass) ? 2.0f : 0.0f);
			data.flags = float4(float(bool(pendingViews[1])), pendingViews[0] ? (grayscale ? 2.0f : 1.0f) : 0.0f, detailFlags, float(bool(pendingThickness)));
			useDetailSampler = settings.EnableSkinDetail && settings.SkinDetailStrength != 0 && detailTexture && detailSampler;
			if (SkinProfiles::Enabled()) {
				const auto originalViews = pendingViews;
				const bool originalGrayscale = grayscale;
				try {
					if (auto profile = SkinProfiles::Get().Find(*a_pass); profile && profileGeometryCB) {
						pendingDetail = detailTexture;
						if (profile->replace[0])
							pendingViews[1] = profile->views[0];
						if (profile->replace[1]) {
							pendingViews[0] = profile->views[1];
							grayscale = profile->grayscale;
						}
						if (profile->replace[2])
							pendingDetail = profile->views[2];
						const bool reconstruct = profile->replace[2] ? profile->reconstructNormal : detailReconstructZ;
						data.flags.x = float(bool(pendingViews[1]));
						data.flags.y = pendingViews[0] ? (grayscale ? 2.0f : 1.0f) : 0.0f;
						data.flags.z = float(reconstruct) + (IsHead(*a_pass) ? 2.0f : 0.0f) + 4.0f;
						profile->data.skinDetailParams.w = float(profile->data.skinDetailParams.w > 0 && pendingDetail && detailSampler);
						useDetailSampler = profile->data.skinDetailParams.w > 0;
						const ProfileGeometryData upload{ data, profile->data };
						if (!hasPreviousProfileData || std::memcmp(&previousProfileData, &upload, sizeof(upload))) {
							profileGeometryCB->Update(upload);
							previousProfileData = upload;
							hasPreviousProfileData = true;
						}
						pendingProfile = true;
					}
				} catch (const std::exception& error) {
					SkinProfiles::SetEnabled(false);
					pendingViews = originalViews;
					pendingDetail = detailTexture;
					data.flags = float4(float(bool(pendingViews[1])), pendingViews[0] ? (originalGrayscale ? 2.0f : 1.0f) : 0.0f, detailFlags, float(bool(pendingThickness)));
					useDetailSampler = settings.EnableSkinDetail && settings.SkinDetailStrength != 0 && detailTexture && detailSampler;
					logger::warn("Skin profile preparation failed: {}", error.what());
				}
			}
		}
	}
	if (!pendingProfile && (!hasPreviousData || std::memcmp(&previousData, &data, sizeof(data)) != 0)) {
		perGeometryCB->Update(data);
		previousData = data;
		hasPreviousData = true;
	}
	resourcesDirty = true;
}

void Skin::SetShaderResources(ID3D11DeviceContext* a_context)
{
	if (!resourcesDirty)
		return;
	ID3D11Buffer* buffer = pendingProfile ? profileGeometryCB->CB() : perGeometryCB->CB();
	a_context->PSSetConstantBuffers(PerGeometrySlot, 1, &buffer);
	resourcesDirty = false;
	if (!pendingProfile && previousData.flags.w < 0)
		return;
	const std::array views{ pendingViews[0].get(), pendingViews[1].get() };
	a_context->PSSetShaderResources(ExtraSlot, static_cast<UINT>(views.size()), views.data());
	ID3D11ShaderResourceView* thickness = pendingThickness.get();
	a_context->PSSetShaderResources(ThicknessSlot, 1, &thickness);
	ID3D11ShaderResourceView* detail = pendingProfile ? pendingDetail.get() : detailTexture.get();
	a_context->PSSetShaderResources(DetailSlot, 1, &detail);
	if (useDetailSampler) {
		samplerState.emplace(a_context);
		auto* sampler = detailSampler.get();
		a_context->PSSetSamplers(SamplerSlot, 1, &sampler);
	}
}
