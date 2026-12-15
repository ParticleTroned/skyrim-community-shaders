#include "BSLightingShaderMaterialPBR.h"

#include "TruePBR.h"
#include "Utils/Finite.h"

static bool IsTextureSet(RE::BSTextureSet* textureSet)
{
	if (textureSet == nullptr) {
		return true;
	}

	static const auto* textureSetRTTI = REL::Relocation<const RE::NiRTTI*>{ RE::BSTextureSet::Ni_RTTI }.get();
	const auto* rtti = textureSet->GetRTTI();
	return rtti != nullptr && rtti->IsKindOf(textureSetRTTI);
}

/** @brief Clears malformed links before invoking BSTextureSet virtual methods. */
static void DiscardMislinkedTextureSet(RE::NiPointer<RE::BSTextureSet>& textureSet)
{
	if (!IsTextureSet(textureSet.get())) {
		textureSet.reset();
	}
}

BSLightingShaderMaterialPBR::~BSLightingShaderMaterialPBR()
{
	All.Unregister(this);
}

BSLightingShaderMaterialPBR* BSLightingShaderMaterialPBR::Make()
{
	auto* scrapHeap = globals::game::memoryManager->GetThreadScrapHeap();
	auto* material = static_cast<BSLightingShaderMaterialPBR*>(scrapHeap->Allocate(sizeof(BSLightingShaderMaterialPBR), 8));
	if (material) {
		std::memset(material, 0, sizeof(BSLightingShaderMaterialPBR));
		std::construct_at(material);
	}
	return material;
}

RE::BSShaderMaterial* BSLightingShaderMaterialPBR::Create()
{
	// Must use regular heap (not scrap heap like Make()). BSLightingShaderProperty::LinkObject
	// calls ScrapHeap::Free() after LinkMaterial — if Create() used scrap heap, it would pop
	// the canonical off the stack, causing immediate use-after-free in property->material.
	auto* material = new BSLightingShaderMaterialPBR();
	All.Register(material);
	return material;
}

void BSLightingShaderMaterialPBR::CopyMembers(RE::BSShaderMaterial* that)
{
	BSLightingShaderMaterialBase::CopyMembers(that);

	auto* pbrThat = static_cast<BSLightingShaderMaterialPBR*>(that);

	loadedWithFeature = pbrThat->loadedWithFeature;
	pbrFlags = pbrThat->pbrFlags;
	coatRoughness = pbrThat->coatRoughness;
	coatSpecularLevel = pbrThat->coatSpecularLevel;
	fuzzColor = pbrThat->fuzzColor;
	fuzzWeight = pbrThat->fuzzWeight;
	fuzzRoughness = pbrThat->fuzzRoughness;
	fuzzRoughnessTexture = pbrThat->fuzzRoughnessTexture;
	subsurfaceBalance = pbrThat->subsurfaceBalance;
	thinSurfaceSpecularWeight = pbrThat->thinSurfaceSpecularWeight;
	thinSurfaceBackSpecularWeight = pbrThat->thinSurfaceBackSpecularWeight;
	thinSurfaceBackRoughnessScale = pbrThat->thinSurfaceBackRoughnessScale;
	grassThinSurfaceOverride = pbrThat->grassThinSurfaceOverride;
	nifFuzzOverride = pbrThat->nifFuzzOverride;
	glintParameters = pbrThat->glintParameters;
	projectedMaterialBaseColorScale = pbrThat->projectedMaterialBaseColorScale;
	projectedMaterialRoughness = pbrThat->projectedMaterialRoughness;
	projectedMaterialSpecularLevel = pbrThat->projectedMaterialSpecularLevel;
	projectedMaterialGlintParameters = pbrThat->projectedMaterialGlintParameters;

	rmaosTexture = pbrThat->rmaosTexture;
	emissiveTexture = pbrThat->emissiveTexture;
	displacementTexture = pbrThat->displacementTexture;
	featuresTexture0 = pbrThat->featuresTexture0;
	featuresTexture1 = pbrThat->featuresTexture1;

	All.Copy(this, pbrThat);
}

std::uint32_t BSLightingShaderMaterialPBR::ComputeCRC32(uint32_t srcHash)
{
	struct HashContainer
	{
		uint32_t pbrFlags = 0;
		float coatRoughness = 0.f;
		float coatSpecularLevel = 0.f;
		std::array<float, 3> fuzzColor = { 0.f, 0.f, 0.f };
		float fuzzWeight = 0.f;
		float fuzzRoughness = 0.f;
		uint32_t fuzzRoughnessTexture = 0;
		float subsurfaceBalance = 0.f;
		float thinSurfaceSpecularWeight = 0.f;
		float thinSurfaceBackSpecularWeight = 0.f;
		float thinSurfaceBackRoughnessScale = 0.f;
		uint32_t grassOverrideFlags = 0;
		float screenSpaceScale = 0.f;
		float logMicrofacetDensity = 0.f;
		float microfacetRoughness = 0.f;
		float densityRandomization = 0.f;
		std::array<float, 3> projectedMaterialBaseColorScale = { 0.f, 0.f, 0.f };
		float projectedMaterialRoughness = 0.f;
		float projectedMaterialSpecularLevel = 0.f;
		float projectedMaterialScreenSpaceScale = 0.f;
		float projectedMaterialLogMicrofacetDensity = 0.f;
		float projectedMaterialMicrofacetRoughness = 0.f;
		float projectedMaterialDensityRandomization = 0.f;
		uint32_t rmaodHash = 0;
		uint32_t emissiveHash = 0;
		uint32_t displacementHash = 0;
		uint32_t features0Hash = 0;
		uint32_t features1Hash = 0;
		uint32_t baseHash = 0;
	} hashes;

	hashes.pbrFlags = pbrFlags.underlying();
	hashes.coatRoughness = coatRoughness * 100.f;
	hashes.coatSpecularLevel = coatSpecularLevel * 100.f;
	hashes.fuzzColor[0] = fuzzColor[0] * 100.f;
	hashes.fuzzColor[1] = fuzzColor[1] * 100.f;
	hashes.fuzzColor[2] = fuzzColor[2] * 100.f;
	hashes.fuzzWeight = fuzzWeight * 100.f;
	hashes.fuzzRoughness = fuzzRoughness;
	hashes.fuzzRoughnessTexture = fuzzRoughnessTexture ? 1u : 0u;
	hashes.subsurfaceBalance = subsurfaceBalance;
	hashes.thinSurfaceSpecularWeight = thinSurfaceSpecularWeight;
	hashes.thinSurfaceBackSpecularWeight = thinSurfaceBackSpecularWeight;
	hashes.thinSurfaceBackRoughnessScale = thinSurfaceBackRoughnessScale;
	hashes.grassOverrideFlags = (grassThinSurfaceOverride ? 1u : 0u) | (nifFuzzOverride ? 2u : 0u);
	hashes.screenSpaceScale = glintParameters.screenSpaceScale * 100.f;
	hashes.logMicrofacetDensity = glintParameters.logMicrofacetDensity * 100.f;
	hashes.microfacetRoughness = glintParameters.microfacetRoughness * 100.f;
	hashes.densityRandomization = glintParameters.densityRandomization * 100.f;
	hashes.projectedMaterialBaseColorScale[0] = projectedMaterialBaseColorScale[0] * 100.f;
	hashes.projectedMaterialBaseColorScale[1] = projectedMaterialBaseColorScale[1] * 100.f;
	hashes.projectedMaterialBaseColorScale[2] = projectedMaterialBaseColorScale[2] * 100.f;
	hashes.projectedMaterialRoughness = projectedMaterialRoughness * 100.f;
	hashes.projectedMaterialSpecularLevel = projectedMaterialSpecularLevel * 100.f;
	hashes.projectedMaterialScreenSpaceScale = projectedMaterialGlintParameters.screenSpaceScale * 100.f;
	hashes.projectedMaterialLogMicrofacetDensity = projectedMaterialGlintParameters.logMicrofacetDensity * 100.f;
	hashes.projectedMaterialMicrofacetRoughness = projectedMaterialGlintParameters.microfacetRoughness * 100.f;
	hashes.projectedMaterialDensityRandomization = projectedMaterialGlintParameters.densityRandomization * 100.f;
	DiscardMislinkedTextureSet(textureSet);
	if (textureSet != nullptr) {
		hashes.rmaodHash = RE::BSCRC32<const char*>()(textureSet->GetTexturePath(RmaosTexture));
		hashes.emissiveHash = RE::BSCRC32<const char*>()(textureSet->GetTexturePath(EmissiveTexture));
		hashes.displacementHash = RE::BSCRC32<const char*>()(textureSet->GetTexturePath(DisplacementTexture));
		hashes.features0Hash = RE::BSCRC32<const char*>()(textureSet->GetTexturePath(FeaturesTexture0));
		hashes.features1Hash = RE::BSCRC32<const char*>()(textureSet->GetTexturePath(FeaturesTexture1));
	}

	hashes.baseHash = BSLightingShaderMaterialBase::ComputeCRC32(srcHash);

	return RE::detail::GenerateCRC32({ reinterpret_cast<const std::uint8_t*>(&hashes), sizeof(HashContainer) });
}

RE::BSShaderMaterial::Feature BSLightingShaderMaterialPBR::GetFeature() const
{
	return RE::BSShaderMaterial::Feature::kDefault;
	//return FEATURE;
}

void BSLightingShaderMaterialPBR::ApplyTextureSetData(const TruePBR::PBRTextureSetData& textureSetData)
{
	specularColorScale = textureSetData.roughnessScale;
	specularPower = textureSetData.specularLevel;
	rimLightPower = textureSetData.displacementScale;
	fuzzRoughness = Util::ClampFinite(textureSetData.fuzzRoughness, -1.f, 1.f, -1.f);
	fuzzRoughnessTexture = textureSetData.fuzzRoughnessTexture;
	subsurfaceBalance = Util::ClampFinite(textureSetData.subsurfaceBalance, 0.f, 1.f, 0.75f);
	thinSurfaceSpecularWeight = Util::ClampFinite(textureSetData.thinSurfaceSpecularWeight, 0.f, 1.f, 0.5f);
	thinSurfaceBackSpecularWeight = Util::ClampFinite(textureSetData.thinSurfaceBackSpecularWeight, 0.f, 1.f, 0.5f);
	thinSurfaceBackRoughnessScale = Util::ClampFinite(textureSetData.thinSurfaceBackRoughnessScale, 0.f, 3.f, 1.f);

	if (pbrFlags.any(PBRFlags::TwoLayer)) {
		specularColor = textureSetData.coatColor;
		subSurfaceLightRolloff = textureSetData.coatStrength;
		coatRoughness = textureSetData.coatRoughness;
		coatSpecularLevel = textureSetData.coatSpecularLevel;
	} else {
		if (pbrFlags.any(PBRFlags::Subsurface)) {
			specularColor = textureSetData.subsurfaceColor;
			subSurfaceLightRolloff = textureSetData.subsurfaceOpacity;
		}

		if (pbrFlags.any(PBRFlags::Fuzz)) {
			fuzzColor = textureSetData.fuzzColor;
			fuzzWeight = textureSetData.fuzzWeight;
		}
	}

	glintParameters = textureSetData.glintParameters;
	ApplyNifOverrides();
}

void BSLightingShaderMaterialPBR::ApplyNifOverrides()
{
	if (grassThinSurfaceOverride) {
		subsurfaceBalance = (*grassThinSurfaceOverride)[0];
		thinSurfaceSpecularWeight = (*grassThinSurfaceOverride)[1];
		thinSurfaceBackSpecularWeight = (*grassThinSurfaceOverride)[2];
		thinSurfaceBackRoughnessScale = (*grassThinSurfaceOverride)[3];
	}
	if (nifFuzzOverride) {
		fuzzRoughness = (*nifFuzzOverride)[0];
		fuzzRoughnessTexture = (*nifFuzzOverride)[1] == 1.f;
	}
}

bool BSLightingShaderMaterialPBR::ApplyNifFuzzParameters(std::span<const float> parameters)
{
	if (parameters.size() != 2 || !Util::IsFinite(parameters[0]) || !Util::IsFinite(parameters[1]) ||
		(parameters[1] != 0.f && parameters[1] != 1.f))
		return false;
	nifFuzzOverride = std::array{ parameters[0] < 0.f ? -1.f : std::min(parameters[0], 1.f), parameters[1] };
	ApplyNifOverrides();
	return true;
}

void BSLightingShaderMaterialPBR::ApplyMaterialObjectData(const TruePBR::PBRMaterialObjectData& materialObjectData)
{
	projectedMaterialBaseColorScale = materialObjectData.baseColorScale;
	projectedMaterialRoughness = materialObjectData.roughness;
	projectedMaterialSpecularLevel = materialObjectData.specularLevel;
	projectedMaterialGlintParameters = materialObjectData.glintParameters;
}

void BSLightingShaderMaterialPBR::ClearMaterialObjectData()
{
	projectedMaterialBaseColorScale = { 1.f, 1.f, 1.f };
	projectedMaterialRoughness = 1.f;
	projectedMaterialSpecularLevel = 0.04f;
	projectedMaterialGlintParameters = GlintParameters{};
}

void BSLightingShaderMaterialPBR::OnLoadTextureSet(std::uint64_t arg1, RE::BSTextureSet* inTextureSet)
{
	const auto& stateData = globals::game::graphicsState->GetRuntimeData();

	if (diffuseTexture == nullptr || diffuseTexture == stateData.defaultTextureNormalMap) {
		if (!IsTextureSet(inTextureSet)) {
			textureSet.reset();
			inTextureSet = nullptr;
		}
		BSLightingShaderMaterialBase::OnLoadTextureSet(arg1, inTextureSet);

		auto* lock = reinterpret_cast<volatile long*>(&textureSetLock);
		while (_InterlockedCompareExchange(lock, 1, 0)) {
			Sleep(0);
		}
		_mm_mfence();

		if (inTextureSet != nullptr) {
			textureSet = RE::NiPointer(inTextureSet);
		}
		DiscardMislinkedTextureSet(textureSet);
		TruePBR::PBRTextureSetData* textureSetData = nullptr;
		if (textureSet != nullptr) {
			textureSet->SetTexture(RmaosTexture, rmaosTexture);
			textureSet->SetTexture(EmissiveTexture, emissiveTexture);
			textureSet->SetTexture(DisplacementTexture, displacementTexture);
			textureSet->SetTexture(FeaturesTexture0, featuresTexture0);
			textureSet->SetTexture(FeaturesTexture1, featuresTexture1);

			auto* bgsTextureSet = globals::features::truePBR.currentTextureSet;
			if (bgsTextureSet == nullptr) {
				bgsTextureSet = skyrim_cast<RE::BGSTextureSet*>(inTextureSet);
			}
			textureSetData = globals::features::truePBR.GetPBRTextureSetData(bgsTextureSet);
			if (textureSetData)
				ApplyTextureSetData(*textureSetData);
		}
		All.Update(this, [textureSetData](auto& extensions) {
			extensions.textureSetData = textureSetData;
		});

		if (lock != nullptr) {
			*lock = 0;
			_mm_mfence();
		}
	}
}

void BSLightingShaderMaterialPBR::ClearTextures()
{
	BSLightingShaderMaterialBase::ClearTextures();
	rmaosTexture.reset();
	emissiveTexture.reset();
	displacementTexture.reset();
	featuresTexture0.reset();
	featuresTexture1.reset();
}

void BSLightingShaderMaterialPBR::ReceiveValuesFromRootMaterial(bool skinned, bool rimLighting, bool softLighting, bool backLighting, bool MSN, const char* rootName, const char* geometryName)
{
	BSLightingShaderMaterialBase::ReceiveValuesFromRootMaterial(skinned, rimLighting, softLighting, backLighting, MSN, rootName, geometryName);
	const auto& stateData = globals::game::graphicsState->GetRuntimeData();
	if (rmaosTexture == nullptr) {
		rmaosTexture = stateData.defaultTextureWhite;
	}
	if (emissiveTexture == nullptr) {
		emissiveTexture = stateData.defaultTextureBlack;
	}
	if (displacementTexture == nullptr) {
		displacementTexture = stateData.defaultTextureBlack;
	}
	if (featuresTexture0 == nullptr) {
		featuresTexture0 = stateData.defaultTextureWhite;
	}
	if (featuresTexture1 == nullptr) {
		featuresTexture1 = stateData.defaultTextureWhite;
	}
}

uint32_t BSLightingShaderMaterialPBR::GetTextures(RE::NiSourceTexture** textures)
{
	uint32_t textureIndex = 0;
	if (diffuseTexture != nullptr) {
		textures[textureIndex++] = diffuseTexture.get();
	}
	if (normalTexture != nullptr) {
		textures[textureIndex++] = normalTexture.get();
	}
	if (rimSoftLightingTexture != nullptr) {
		textures[textureIndex++] = rimSoftLightingTexture.get();
	}
	if (specularBackLightingTexture != nullptr) {
		textures[textureIndex++] = specularBackLightingTexture.get();
	}
	if (rmaosTexture != nullptr) {
		textures[textureIndex++] = rmaosTexture.get();
	}
	if (emissiveTexture != nullptr) {
		textures[textureIndex++] = emissiveTexture.get();
	}
	if (displacementTexture != nullptr) {
		textures[textureIndex++] = displacementTexture.get();
	}
	if (featuresTexture0 != nullptr) {
		textures[textureIndex++] = featuresTexture0.get();
	}
	if (featuresTexture1 != nullptr) {
		textures[textureIndex++] = featuresTexture1.get();
	}

	return textureIndex;
}

void BSLightingShaderMaterialPBR::LoadBinary(RE::NiStream& stream)
{
	BSLightingShaderMaterialBase::LoadBinary(stream);

	if (loadedWithFeature == RE::BSLightingShaderMaterial::Feature::kMultilayerParallax) {
		std::array<float, 4> parameters;
		stream.iStr->read(parameters.data(), 4);

		coatRoughness = parameters[0];
		coatSpecularLevel = parameters[1];

		fuzzColor = { parameters[0],
			parameters[1],
			parameters[2] };
		fuzzWeight = parameters[3];

		glintParameters.screenSpaceScale = parameters[0];
		glintParameters.logMicrofacetDensity = parameters[1];
		glintParameters.microfacetRoughness = parameters[2];
		glintParameters.densityRandomization = parameters[3];

		if (stream.header.version > 0x4A) {
			float environmentMapScale;
			stream.iStr->read(&environmentMapScale, 1);
			fuzzRoughness = Util::IsFinite(environmentMapScale) && environmentMapScale >= 0.f && environmentMapScale < 1.f ? environmentMapScale : -1.f;
		}
	}
}

float BSLightingShaderMaterialPBR::GetRoughnessScale() const
{
	return specularColorScale;
}

float BSLightingShaderMaterialPBR::GetSpecularLevel() const
{
	return specularPower;
}

float BSLightingShaderMaterialPBR::GetDisplacementScale() const
{
	return rimLightPower;
}

const RE::NiColor& BSLightingShaderMaterialPBR::GetSubsurfaceColor() const
{
	return specularColor;
}

float BSLightingShaderMaterialPBR::GetSubsurfaceOpacity() const
{
	return subSurfaceLightRolloff;
}

const RE::NiColor& BSLightingShaderMaterialPBR::GetCoatColor() const
{
	return specularColor;
}

float BSLightingShaderMaterialPBR::GetCoatStrength() const
{
	return subSurfaceLightRolloff;
}

float BSLightingShaderMaterialPBR::GetCoatRoughness() const
{
	return coatRoughness;
}

float BSLightingShaderMaterialPBR::GetCoatSpecularLevel() const
{
	return coatSpecularLevel;
}

const std::array<float, 3>& BSLightingShaderMaterialPBR::GetProjectedMaterialBaseColorScale() const
{
	return projectedMaterialBaseColorScale;
}

float BSLightingShaderMaterialPBR::GetProjectedMaterialRoughness() const
{
	return projectedMaterialRoughness;
}

float BSLightingShaderMaterialPBR::GetProjectedMaterialSpecularLevel() const
{
	return projectedMaterialSpecularLevel;
}

const GlintParameters& BSLightingShaderMaterialPBR::GetProjectedMaterialGlintParameters() const
{
	return projectedMaterialGlintParameters;
}

const RE::NiColor& BSLightingShaderMaterialPBR::GetFuzzColor() const
{
	return fuzzColor;
}

float BSLightingShaderMaterialPBR::GetFuzzWeight() const
{
	return fuzzWeight;
}

float BSLightingShaderMaterialPBR::GetFuzzRoughness() const
{
	return Util::IsFinite(fuzzRoughness) && fuzzRoughness >= 0.f ? std::min(fuzzRoughness, 1.f) : -1.f;
}

const GlintParameters& BSLightingShaderMaterialPBR::GetGlintParameters() const
{
	return glintParameters;
}
