#include "GeometryDemand.h"
#include "Features/ExtendedMaterials.h"
#include "Features/TerrainHelper.h"
#include "Globals.h"
#include "Policy.h"
#include "State.h"
#include "TruePBR/BSLightingShaderMaterialPBR.h"
#include "TruePBR/BSLightingShaderMaterialPBRLandscape.h"
#include "Utils/Finite.h"
#include "Utils/Game.h"
#include <RE/B/BSLightingShaderMaterialFacegen.h>
#include <RE/B/BSLightingShaderMaterialMultiLayerParallax.h>
#include <RE/B/BSLightingShaderMaterialParallax.h>
#include <RE/B/BSLightingShaderMaterialParallaxOcc.h>
#include <RE/M/Main.h>
#include <RE/N/NiTimeController.h>
#include <RE/P/PlayerCharacter.h>
#include <RE/T/TESObjectREFR.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <shared_mutex>
#include <span>

namespace StreamingTextures
{
	static bool HasSupportedObjectControllers(const RE::NiTimeController* controller)
	{
		unsigned count = 0;
		for (; controller; controller = controller->GetNext())
			if (++count > 16 || controller->IsVertexController())
				return false;
		return true;
	}

	void SceneCoverage::Observe(const RE::NiAVObject* object, const RE::TESObjectREFR* player)
	{
		if (auto* reference = Util::GetOwnUserData(object)) {
			auto* base = reference->GetBaseObject();
			staticOwner = base && (base->GetFormType() == RE::FormType::Static || base->GetFormType() == RE::FormType::Land);
			const bool actor = reference->IsActor();
			actorOwner = actor && reference != player;
			worldObjectOwner = base && !actor;
			protectedHierarchy |= !(worldObjectOwner || actorOwner);
		}
		const auto* controllers = object->GetControllers();
		animatedHierarchy |= controllers != nullptr;
		protectedHierarchy |= !actorOwner && controllers && !HasSupportedObjectControllers(controllers);
	}

	bool SceneCoverage::RequiresWorldObjects(const RE::BSGeometry* geometry) const
	{
		return !actorOwner && worldObjectOwner && (!staticOwner || animatedHierarchy || geometry->GetGeometryRuntimeData().skinInstance);
	}

	static RE::NiPointer<RE::NiAVObject> ReferenceRootFor(RE::BSGeometry* geometry, bool actor)
	{
		const auto* player = RE::PlayerCharacter::GetSingleton();
		if (!geometry || !player)
			return {};
		RE::NiPointer<RE::TESObjectREFR> owner;
		RE::NiAVObject* root = nullptr;
		unsigned depth = 0;
		for (const RE::NiAVObject* node = geometry; node && depth++ < 64; node = node->parent) {
			if (!actor && !HasSupportedObjectControllers(node->GetControllers()))
				return {};
			if (auto* reference = Util::GetOwnUserData(node)) {
				if (owner && reference != owner.get())
					return {};
				if (!owner) {
					if (reference->IsActor() != actor || reference == player || !reference->GetBaseObject())
						return {};
					owner = reference->GetHandle().get();
					if (!owner || owner.get() != reference)
						return {};
					root = owner->Get3D(false);
				}
			}
			if (!root || node != root)
				continue;
			if (!actor) {
				const auto* worldRoot = RE::Main::WorldRootNode();
				for (const auto* ancestor = root; ancestor && depth++ < 64; ancestor = ancestor->parent) {
					if (!HasSupportedObjectControllers(ancestor->GetControllers()))
						return {};
					if (ancestor == worldRoot)
						return RE::NiPointer<RE::NiAVObject>(root);
					if (auto* reference = Util::GetOwnUserData(ancestor); reference && reference != owner.get())
						return {};
				}
				return {};
			}
			return RE::NiPointer<RE::NiAVObject>(root);
		}
		return {};
	}

	std::optional<ReferenceBounds> ActorBoundsFor(RE::BSGeometry* geometry)
	{
		const auto root = ReferenceRootFor(geometry, true);
		if (!root)
			return std::nullopt;
		const auto& position = root->world.translate;
		const double scale = std::abs(double(root->world.scale));
		if (!Util::IsFinite(scale) || scale <= 0 || !Util::IsFinite(position.x) || !Util::IsFinite(position.y) || !Util::IsFinite(position.z))
			return std::nullopt;
		// Animated mesh bounds may be small or stale; include a whole-body movement envelope.
		constexpr double minimumActorRadius = 128;
		ReferenceBounds result{ { position.x, position.y, position.z }, minimumActorRadius * scale };
		for (const auto* object : { static_cast<const RE::NiAVObject*>(root.get()), static_cast<const RE::NiAVObject*>(geometry) }) {
			const auto& bound = object->worldBound;
			if (!Util::IsFinite(bound.radius) || bound.radius < 0 || !Util::IsFinite(bound.center.x) || !Util::IsFinite(bound.center.y) || !Util::IsFinite(bound.center.z))
				return std::nullopt;
			if (bound.radius > 0)
				result.radius = std::max(result.radius, double(bound.radius) + std::hypot(double(bound.center.x) - position.x, double(bound.center.y) - position.y, double(bound.center.z) - position.z));
		}
		return result;
	}

	std::optional<ReferenceBounds> WorldObjectBoundsFor(RE::BSGeometry* geometry, Util::GeometryBoundsBudget& budget)
	{
		const auto root = ReferenceRootFor(geometry, false);
		if (!root)
			return std::nullopt;
		bool refined = false;
		const bool skinned = geometry->GetGeometryRuntimeData().skinInstance != nullptr;
		auto bounds = Util::ReadGeometryBounds(*geometry, budget, skinned, refined);
		// Partial skins and morphing meshes cannot establish current detail demand.
		if (!bounds.IsValid() || (skinned && !refined))
			return std::nullopt;
		if (!skinned) {
			const auto& model = geometry->GetModelData().modelBound;
			const auto& world = geometry->world;
			std::array<std::array<float, 3>, 3> rotation{};
			for (std::size_t row = 0; row < 3; ++row)
				for (std::size_t column = 0; column < 3; ++column)
					rotation[row][column] = world.rotate.entry[row][column];
			const auto transformed = Util::TransformGeometrySphere({ model.center.x, model.center.y, model.center.z }, model.radius,
				rotation, { world.translate.x, world.translate.y, world.translate.z }, world.scale);
			if (!transformed.IsValid())
				return std::nullopt;
			bounds.Include(transformed);
		}
		ReferenceBounds result;
		std::array<double, 3> extent{};
		for (std::size_t axis = 0; axis < 3; ++axis) {
			result.center[axis] = (double(bounds.minimum[axis]) + bounds.maximum[axis]) * 0.5;
			extent[axis] = (double(bounds.maximum[axis]) - bounds.minimum[axis]) * 0.5;
		}
		result.radius = std::hypot(extent[0], extent[1], extent[2]);
		return result;
	}

	static bool SharesTextureResource(const RE::NiSourceTexture* first, const RE::NiSourceTexture* second)
	{
		return first && second && (first == second || (first->rendererTexture && second->rendererTexture && first->rendererTexture->texture && first->rendererTexture->texture == second->rendererTexture->texture));
	}

	using TexturePointer = decltype(RE::BSLightingShaderMaterialBase::diffuseTexture);
	struct TerrainLayers
	{
		const RE::NiSourceTexture* diffuse = nullptr;
		const RE::NiSourceTexture* normal = nullptr;
		std::span<const TexturePointer> additionalDiffuse, additionalNormal;
	};

	static std::optional<TerrainLayers> GetTerrainLayers(const RE::BSLightingShaderMaterialBase* material, const BSLightingShaderMaterialPBRLandscape* pbr)
	{
		if (pbr) {
			if (!pbr->numLandscapeTextures || pbr->numLandscapeTextures > BSLightingShaderMaterialPBRLandscape::NumTiles)
				return std::nullopt;
			return TerrainLayers{ pbr->landscapeBaseColorTextures[0].get(), pbr->landscapeNormalTextures[0].get(),
				std::span<const TexturePointer>(pbr->landscapeBaseColorTextures).subspan(1, pbr->numLandscapeTextures - 1),
				std::span<const TexturePointer>(pbr->landscapeNormalTextures).subspan(1, pbr->numLandscapeTextures - 1) };
		}
		const auto* terrain = static_cast<const RE::BSLightingShaderMaterialLandscape*>(material);
		if (!terrain->numLandscapeTextures || terrain->numLandscapeTextures > 6)
			return std::nullopt;
		return TerrainLayers{ material->diffuseTexture.get(), material->normalTexture.get(),
			std::span<const TexturePointer>(terrain->landscapeDiffuseTexture).first(terrain->numLandscapeTextures - 1),
			std::span<const TexturePointer>(terrain->landscapeNormalTexture).first(terrain->numLandscapeTextures - 1) };
	}

	static bool IsDefaultTerrainTexture(const RE::NiSourceTexture* texture)
	{
		if (!globals::game::graphicsState)
			return false;
		const auto& defaults = globals::game::graphicsState->GetRuntimeData();
		return SharesTextureResource(texture, defaults.defaultTextureBlack.get()) || SharesTextureResource(texture, defaults.defaultTextureNormalMap.get());
	}

	void MaterialTextureSlots::Add(const RE::NiSourceTexture* texture, std::uint32_t categories)
	{
		if (!texture)
			return;
		if (count == slots.size()) {
			valid = false;
			return;
		}
		slots[count++] = { texture, texture->rendererTexture ? texture->rendererTexture->texture : nullptr, categories };
	}

	std::optional<std::uint32_t> MaterialTextureSlots::CategoriesFor(const RE::NiSourceTexture* texture) const
	{
		if (!valid || !texture || IsDefaultTerrainTexture(texture))
			return std::nullopt;
		const auto resource = texture->rendererTexture ? texture->rendererTexture->texture : nullptr;
		std::optional<std::uint32_t> required;
		bool bound = false;
		for (std::size_t i = 0; i < count; ++i) {
			const auto& slot = slots[i];
			bound |= slot.texture == texture;
			if (slot.texture == texture || (resource && slot.resource == resource)) {
				if (slot.categories == UINT32_MAX)
					return std::nullopt;
				required = required.value_or(0) | slot.categories;
			}
		}
		return bound ? required : std::nullopt;
	}

	static void DescribeMaterialSlots(const RE::BSLightingShaderMaterialBase* material, const BSLightingShaderMaterialPBR* pbr,
		const TerrainLayers* layers, const BSLightingShaderMaterialPBRLandscape* landscape, MaterialTextureSlots& slots)
	{
		slots.Add(material->rimSoftLightingTexture.get(), LightingMaps);
		slots.Add(material->specularBackLightingTexture.get(), LightingMaps);
		const auto feature = material->GetFeature();
		if (feature == RE::BSShaderMaterial::Feature::kMultiTexLandLODBlend) {
			if (!layers) {
				slots.valid = false;
				return;
			}
			slots.Add(layers->diffuse, 0);
			slots.Add(layers->normal, 0);
			for (const auto& texture : layers->additionalDiffuse)
				slots.Add(texture.get(), 0);
			for (const auto& texture : layers->additionalNormal)
				slots.Add(texture.get(), 0);
			if (landscape) {
				slots.Add(landscape->terrainOverlayTexture.get(), TerrainDetailMaps);
				slots.Add(landscape->terrainNoiseTexture.get(), TerrainDetailMaps);
				for (std::uint32_t i = 0; i < landscape->numLandscapeTextures; ++i) {
					slots.Add(landscape->landscapeDisplacementTextures[i].get(), HeightMaps);
					slots.Add(landscape->landscapeRMAOSTextures[i].get(), MaterialProperties);
				}
			} else {
				const auto* terrain = static_cast<const RE::BSLightingShaderMaterialLandscape*>(material);
				slots.Add(terrain->terrainOverlayTexture.get(), TerrainDetailMaps);
				slots.Add(terrain->terrainNoiseTexture.get(), TerrainDetailMaps);
				auto& helper = globals::features::terrainHelper;
				const std::shared_lock lock(helper.extendedSlotsMutex);
				const auto found = helper.extendedSlots.find(material->hashKey);
				if (found != helper.extendedSlots.end())
					for (const auto& texture : found->second.parallax)
						slots.Add(texture.get(), HeightMaps);
			}
			return;
		}
		slots.Add(material->diffuseTexture.get(), 0);
		slots.Add(material->normalTexture.get(), 0);
		if (pbr) {
			slots.Add(pbr->rmaosTexture.get(), MaterialProperties);
			slots.Add(pbr->emissiveTexture.get(), GlowMaps);
			slots.Add(pbr->displacementTexture.get(), HeightMaps);
			slots.Add(pbr->featuresTexture0.get(), LayerMaps);
			slots.Add(pbr->featuresTexture1.get(), LayerMaps);
		} else if (feature == RE::BSShaderMaterial::Feature::kFaceGen) {
			const auto* face = static_cast<const RE::BSLightingShaderMaterialFacegen*>(material);
			slots.Add(face->tintTexture.get(), CharacterDetailMaps);
			slots.Add(face->detailTexture.get(), CharacterDetailMaps);
			slots.Add(face->subsurfaceTexture.get(), CharacterDetailMaps);
		} else if (feature == RE::BSShaderMaterial::Feature::kGlowMap) {
			slots.Add(static_cast<const RE::BSLightingShaderMaterialGlowmap*>(material)->glowTexture.get(), GlowMaps);
		} else if (feature == RE::BSShaderMaterial::Feature::kEnvironmentMap) {
			const auto* env = static_cast<const RE::BSLightingShaderMaterialEnvmap*>(material);
			slots.Add(env->envTexture.get(), UINT32_MAX);
			slots.Add(env->envMaskTexture.get(), ReflectionMasks);
		} else if (feature == RE::BSShaderMaterial::Feature::kParallax) {
			slots.Add(static_cast<const RE::BSLightingShaderMaterialParallax*>(material)->heightTexture.get(), HeightMaps);
		} else if (feature == RE::BSShaderMaterial::Feature::kParallaxOcc) {
			slots.Add(static_cast<const RE::BSLightingShaderMaterialParallaxOcc*>(material)->heightTexture.get(), HeightMaps);
		} else if (feature == RE::BSShaderMaterial::Feature::kMultilayerParallax) {
			const auto* multiLayer = static_cast<const RE::BSLightingShaderMaterialMultiLayerParallax*>(material);
			slots.Add(multiLayer->layerTexture.get(), LayerMaps);
			slots.Add(multiLayer->envTexture.get(), UINT32_MAX);
			slots.Add(multiLayer->envMaskTexture.get(), ReflectionMasks);
		}
	}

	static bool UsesExtendedParallax(const RE::BSLightingShaderMaterialBase* material, const BSLightingShaderMaterialPBR* pbr,
		const BSLightingShaderMaterialPBRLandscape* landscape)
	{
		const auto& extended = globals::features::extendedMaterials;
		if (!extended.loaded || extended.settings.ParallaxStrength <= 0)
			return false;
		const auto feature = material->GetFeature();
		if (feature == RE::BSShaderMaterial::Feature::kEnvironmentMap)
			return extended.settings.EnableComplexMaterial && static_cast<const RE::BSLightingShaderMaterialEnvmap*>(material)->envMaskTexture;
		if (pbr) {
			if (pbr->pbrFlags.any(PBRFlags::InterlayerParallax))
				return true;
			return extended.settings.EnableParallax && pbr->displacementTexture &&
			       (!globals::game::graphicsState || pbr->displacementTexture != globals::game::graphicsState->GetRuntimeData().defaultTextureBlack);
		}
		if (feature != RE::BSShaderMaterial::Feature::kMultiTexLandLODBlend)
			return false;
		if (landscape)
			return extended.settings.EnableParallax && std::ranges::any_of(landscape->landscapeDisplacementTextures, [](const auto& texture) {
				return texture && (!globals::game::graphicsState || !SharesTextureResource(texture.get(), globals::game::graphicsState->GetRuntimeData().defaultTextureBlack.get()));
			});
		if (extended.settings.EnableTerrain)
			return true;
		auto& helper = globals::features::terrainHelper;
		if (!extended.settings.EnableParallax || !helper.IsRuntimeEnabled())
			return false;
		const std::shared_lock lock(helper.extendedSlotsMutex);
		const auto slots = helper.extendedSlots.find(material->hashKey);
		return slots != helper.extendedSlots.end() && std::ranges::any_of(slots->second.parallax, [](const auto& texture) {
			return texture && (!globals::game::graphicsState || texture != globals::game::graphicsState->GetRuntimeData().defaultTextureNormalMap);
		});
	}

	RE::BSLightingShaderMaterialBase* StreamingMaterial(RE::BSGeometry* geometry, std::uint32_t* categories, bool actor, MaterialTextureSlots* slots, bool worldObject
#ifdef DEVBENCH_BRIDGE_ENABLED
		,
		MaterialInspection* inspection
#endif
	)
	{
		const auto reject = [&]([[maybe_unused]] MaterialRejection reason) -> RE::BSLightingShaderMaterialBase* {
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (inspection)
				inspection->reason = reason;
#endif
			return nullptr;
		};
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (inspection) {
			*inspection = {};
			inspection->geometryType = geometry ? geometry->GetType().underlying() : 0;
		}
#endif
		if (slots) {
			slots->count = 0;
			slots->valid = true;
		}
		std::uint32_t required = 0;
		if (categories)
			*categories = 0;
		if (!geometry)
			return reject(MaterialRejection::GeometryType);
		const auto type = geometry->GetType();
		// Dynamic actor meshes require independently validated whole-actor bounds.
		if (type != RE::BSGeometry::Type::kTriShape && type != RE::BSGeometry::Type::kSubIndexTriShape &&
			type != RE::BSGeometry::Type::kMultiIndexTriShape && type != RE::BSGeometry::Type::kMultiStreamInstanceTriShape &&
			type != RE::BSGeometry::Type::kSubIndexLandTriShape && !(actor && type == RE::BSGeometry::Type::kDynamicTriShape))
			return reject(MaterialRejection::GeometryType);
		const auto& data = geometry->GetGeometryRuntimeData();
		const auto* property = data.shaderProperty.get();
		if (!property)
			return reject(MaterialRejection::MissingProperty);
		if (!property->material)
			return reject(MaterialRejection::MissingMaterial);
		if (data.skinInstance && !actor && !worldObject)
			return reject(MaterialRejection::Skin);
		if (geometry->GetControllers() && !actor && !worldObject)
			return reject(MaterialRejection::GeometryController);
		using Flag = RE::BSShaderProperty::EShaderPropertyFlag;
		if (worldObject && !data.skinInstance && (property->flags.underlying() & static_cast<std::uint64_t>(Flag::kSkinned)))
			return reject(MaterialRejection::Skin);
		constexpr auto excluded = static_cast<std::uint64_t>(Flag::kSkinned) | static_cast<std::uint64_t>(Flag::kFace) |
		                          static_cast<std::uint64_t>(Flag::kFaceGenRGBTint) | static_cast<std::uint64_t>(Flag::kHairTint) |
		                          static_cast<std::uint64_t>(Flag::kCharacterLighting) | static_cast<std::uint64_t>(Flag::kEyeReflect) |
		                          static_cast<std::uint64_t>(Flag::kLODLandscape) |
		                          static_cast<std::uint64_t>(Flag::kLODObjects) | static_cast<std::uint64_t>(Flag::kHDLODObjects) |
		                          static_cast<std::uint64_t>(Flag::kCloudLOD) | static_cast<std::uint64_t>(Flag::kBillboard) |
		                          static_cast<std::uint64_t>(Flag::kTreeAnim) | static_cast<std::uint64_t>(Flag::kProjectedUV) |
		                          static_cast<std::uint64_t>(Flag::kParallax) | static_cast<std::uint64_t>(Flag::kParallaxOcclusion) |
		                          static_cast<std::uint64_t>(Flag::kMultiLayerParallax) | static_cast<std::uint64_t>(Flag::kTempRefraction) |
		                          static_cast<std::uint64_t>(Flag::kRefraction) | static_cast<std::uint64_t>(Flag::kRefractionFalloff);
		if (const auto* alpha = data.alphaProperty.get()) {
			if (alpha->GetControllers())
				return reject(MaterialRejection::AlphaController);
			if (alpha->GetAlphaBlending() && !(actor && property->material->GetFeature() == RE::BSShaderMaterial::Feature::kHairTint))
				return reject(MaterialRejection::AlphaBlending);
			if (!actor && alpha->GetAlphaTesting())
				required |= AlphaTestedStatics;
		}
		constexpr auto emissive = static_cast<std::uint64_t>(Flag::kOwnEmit) |
		                          static_cast<std::uint64_t>(Flag::kExternalEmittance) | static_cast<std::uint64_t>(Flag::kGlowMap);
		if (property->GetControllers())
			return reject(MaterialRejection::PropertyController);
		if (property->material->GetType() != RE::BSShaderMaterial::Type::kLighting)
			return reject(MaterialRejection::MaterialType);
		auto* material = static_cast<RE::BSLightingShaderMaterialBase*>(property->material);
		const auto feature = property->material->GetFeature();
		constexpr auto parallaxFlags = static_cast<std::uint64_t>(Flag::kParallax) | static_cast<std::uint64_t>(Flag::kParallaxOcclusion) |
		                               static_cast<std::uint64_t>(Flag::kMultiLayerParallax);
		constexpr auto characterFlags = static_cast<std::uint64_t>(Flag::kFace) | static_cast<std::uint64_t>(Flag::kFaceGenRGBTint) |
		                                static_cast<std::uint64_t>(Flag::kHairTint) | static_cast<std::uint64_t>(Flag::kCharacterLighting);
		const auto actorFlags = (actor ? characterFlags : 0ull) | ((actor || worldObject) ? static_cast<std::uint64_t>(Flag::kSkinned) : 0ull);
		// PBR reports the default feature; validate its layout once per material, before visiting textures.
		const auto* candidate = reinterpret_cast<const BSLightingShaderMaterialPBR*>(material);
		const auto* pbr = feature == RE::BSShaderMaterial::Feature::kDefault &&
		                          !(property->flags.underlying() & (excluded & ~parallaxFlags & ~actorFlags)) &&
		                          BSLightingShaderMaterialPBR::All.Contains(const_cast<BSLightingShaderMaterialPBR*>(candidate)) ?
		                      candidate :
		                      nullptr;
		const bool terrain = feature == RE::BSShaderMaterial::Feature::kMultiTexLandLODBlend;
		if ((actor || worldObject) && terrain)
			return reject(MaterialRejection::MaterialFeature);
		const bool nativeParallax = feature == RE::BSShaderMaterial::Feature::kParallax ||
		                            feature == RE::BSShaderMaterial::Feature::kParallaxOcc || feature == RE::BSShaderMaterial::Feature::kMultilayerParallax;
		const bool knownParallaxLayout = nativeParallax || terrain || feature == RE::BSShaderMaterial::Feature::kEnvironmentMap || pbr;
		const bool character = feature == RE::BSShaderMaterial::Feature::kFaceGen || feature == RE::BSShaderMaterial::Feature::kFaceGenRGBTint ||
		                       feature == RE::BSShaderMaterial::Feature::kHairTint || (property->flags.underlying() & characterFlags);
		if (actor && !data.skinInstance && !character)
			return reject(MaterialRejection::Skin);
		if (actor)
			required |= character ? Characters : Clothing;
		if (worldObject)
			required |= WorldObjects;
		const auto protectedFlags = (knownParallaxLayout ? excluded & ~parallaxFlags : excluded) & ~actorFlags;
		if (terrain)
			required |= Terrain;
		if ((type == RE::BSGeometry::Type::kSubIndexLandTriShape ||
				(property->flags.underlying() & static_cast<std::uint64_t>(Flag::kMultiTextureLandscape))) &&
			!terrain)
			return reject(MaterialRejection::MaterialFeature);
		if (!actor && ((property->flags.underlying() & emissive) || feature == RE::BSShaderMaterial::Feature::kGlowMap))
			required |= EmissiveStatics;
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (inspection) {
			inspection->flags = property->flags.underlying();
			inspection->disallowedFlags = property->flags.underlying() & protectedFlags;
			inspection->materialType = static_cast<std::uint32_t>(property->material->GetType());
			inspection->materialFeature = static_cast<std::uint32_t>(feature);
		}
#endif
		if (property->flags.underlying() & protectedFlags)
			return reject(MaterialRejection::ShaderFlags);
		using Feature = RE::BSShaderMaterial::Feature;
		switch (feature) {
		case Feature::kFaceGen:
		case Feature::kFaceGenRGBTint:
		case Feature::kHairTint:
			if (!actor)
				return reject(MaterialRejection::MaterialFeature);
			break;
		case Feature::kDefault:
		case Feature::kEnvironmentMap:
		case Feature::kGlowMap:
		case Feature::kMultiIndexTriShapeSnow:
		case Feature::kMultiTexLandLODBlend:
		case Feature::kParallax:
		case Feature::kParallaxOcc:
		case Feature::kMultilayerParallax:
			break;
		default:
			return reject(MaterialRejection::MaterialFeature);
		}
		// Resolve PBR terrain once before interpreting either layout's layer arrays.
		const auto* landscape = terrain ? BSLightingShaderMaterialPBRLandscape::GetRegistered(material) : nullptr;
		if (terrain && (property->flags.underlying() & static_cast<std::uint64_t>(Flag::kVertexLighting)) && !landscape)
			return reject(MaterialRejection::MaterialFeature);
		const auto layers = terrain ? GetTerrainLayers(material, landscape) : std::nullopt;
		if (terrain && !layers)
			return reject(MaterialRejection::MaterialFeature);
		if (nativeParallax || (property->flags.underlying() & parallaxFlags) || UsesExtendedParallax(material, pbr, landscape))
			required |= Parallax;
		if (pbr) {
			if (!actor && pbr->emissiveTexture && (!globals::game::graphicsState || pbr->emissiveTexture != globals::game::graphicsState->GetRuntimeData().defaultTextureBlack))
				required |= EmissiveStatics;
		}
		if (material->diffuseRenderTargetSourceIndex != -1)
			return reject(MaterialRejection::RenderTarget);
		if (material->materialAlpha != 1.0f)
			return reject(MaterialRejection::MaterialAlpha);
		if (material->refractionPower != 0)
			return reject(MaterialRejection::Refraction);
		if (slots) {
			DescribeMaterialSlots(material, pbr, layers ? &*layers : nullptr, landscape, *slots);
			if (!slots->valid)
				return reject(MaterialRejection::AuxiliaryTextures);
		}
		if (categories)
			*categories = required;
		return material;
	}

	double RequiredEdge(RE::BSGeometry* geometry, const DemandContext& demand)
	{
		return RequiredEdgeForValidatedMaterial(geometry, StreamingMaterial(geometry), demand);
	}

	double RequiredEdgeForValidatedMaterial(RE::BSGeometry* geometry, const RE::BSLightingShaderMaterialBase* material, const DemandContext& demand, const ReferenceBounds* bounds)
	{
		const auto invalid = std::numeric_limits<double>::infinity();
		if (!geometry || !material || !globals::state || !demand.Fresh(globals::state->frameCount, GetTickCount64()))
			return invalid;
		double uvSpan = 1.0;
		for (const auto& scale : material->texCoordScale) {
			if (!std::isfinite(scale.x) || !std::isfinite(scale.y) || !scale.x || !scale.y)
				return invalid;
			uvSpan = std::min({ uvSpan, std::abs(double(scale.x)), std::abs(double(scale.y)) });
		}
		if (material->GetFeature() == RE::BSShaderMaterial::Feature::kMultilayerParallax) {
			const auto* layers = static_cast<const RE::BSLightingShaderMaterialMultiLayerParallax*>(material);
			const double u = layers->parallaxInnerLayerUScale, v = layers->parallaxInnerLayerVScale;
			if (!Util::IsFinite(u) || !Util::IsFinite(v) || !u || !v)
				return invalid;
			// The inner layer can magnify UVs independently of the surface texture.
			uvSpan *= std::min({ 1.0, std::abs(u), std::abs(v) });
		}
		const auto& bound = geometry->worldBound;
		const std::array<double, 3> center = bounds ? bounds->center : std::array<double, 3>{ bound.center.x, bound.center.y, bound.center.z };
		const double radius = bounds ? bounds->radius : bound.radius;
		auto eyes = demand.eyes;
		for (unsigned i = 0; i < demand.eyeCount; ++i) {
			const auto& p = demand.positions[i];
			const std::array<double, 3> offset{ center[0] - p[0], center[1] - p[1], center[2] - p[2] };
			// Include a movement horizon so walking does not immediately outrun an in-flight refill.
			const double distance = std::hypot(offset[0], offset[1], offset[2]);
			if (!Util::IsFinite(radius) || radius <= 0)
				return invalid;
			eyes[i].distanceToBound = distance - radius - TextureStreamingPolicy::MovementHorizon;
		}
		return TextureStreamingPolicy::RequiredEdge(eyes, demand.eyeCount, 2.0 * radius, demand.mipBias) / uvSpan;
	}
}
