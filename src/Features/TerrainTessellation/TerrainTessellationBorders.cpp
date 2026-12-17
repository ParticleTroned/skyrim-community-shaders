#include "TerrainTessellationBorders.h"

#include "Globals.h"
#include "ShaderCache.h"
#include "State.h"
#include "TerrainTessellationDecals.h"
#include "TerrainTessellationPipelines.h"

#include <RE/B/BSLightingShaderProperty.h>
#include <RE/B/BSRenderPass.h>
#include <REL/Relocation.h>

namespace
{
	constexpr size_t MaximumCells = 1024, MaximumPasses = 128, MaximumShaders = 1024;
	constexpr uint32_t UtilityTechniqueStart = 0x2B;

	bool Descriptors(const RE::BSRenderPass& pass, uint32_t& vertex, uint32_t& pixel)
	{
		if (!pass.shader)
			return false;
		const auto type = pass.shader->shaderType.get();
		if (type == RE::BSShader::Type::Lighting && pass.passEnum >= SIE::ShaderCache::LightingTechniqueStart) {
			static REL::Relocation<uint32_t(uint32_t)> vertexTechnique{ REL::VariantID(101632, 108699, 0x1371E60) };
			static REL::Relocation<uint32_t(uint32_t)> pixelTechnique{ REL::VariantID(101633, 108700, 0x1371E90) };
			const auto raw = pass.passEnum - SIE::ShaderCache::LightingTechniqueStart;
			vertex = vertexTechnique(raw);
			pixel = pixelTechnique(raw);
			return true;
		}
		if (type == RE::BSShader::Type::Utility && pass.passEnum >= UtilityTechniqueStart) {
			// SetupTechnique filters geometry flags differently for each native stage.
			static REL::Relocation<uint32_t(uint32_t)> vertexTechnique{ REL::VariantID(101730, 109050, 0x1372A90) };
			static REL::Relocation<uint32_t(uint32_t)> pixelTechnique{ REL::VariantID(101731, 109051, 0x1372B00) };
			const auto raw = pass.passEnum - UtilityTechniqueStart;
			vertex = vertexTechnique(raw);
			pixel = pixelTechnique(raw);
			return true;
		}
		return false;
	}

	bool CurrentDescriptorsMatch(const RE::BSRenderPass& pass)
	{
		uint32_t vertex = 0, pixel = 0;
		return globals::state->currentShader == pass.shader && Descriptors(pass, vertex, pixel) &&
		       vertex == globals::state->currentVertexDescriptor && pixel == globals::state->currentPixelDescriptor;
	}
}

void TerrainTessellationBorders::BeginFrame(bool requested, uint64_t currentFrame, uint32_t mode, float x, float y, float radius, bool prepareDraws)
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	joinedCells = 0;
#endif
	if (!requested && !prepareDraws) {
		if (enabled || preparing)
			Clear();
		return;
	}
	if (!requested) {
		plans.clear();
		failed = false;
	}
	enabled = requested;
	preparing = prepareDraws;
	frame = currentFrame;
	if (cullingMode != mode)
		shaders.clear();
	cullingMode = mode;
	shaderRevision = globals::shaderCache->GetGraphicsShaderRevision();
	playerX = x;
	playerY = y;
	range = radius;
	std::erase_if(plans, [&](const auto& entry) { return entry.second.frame + 1 < frame; });
	std::erase_if(shaders, [&](const auto& entry) { return entry.second.frame + 1 < frame; });
}

void TerrainTessellationBorders::Clear()
{
	plans.clear();
	shaders.clear();
	enabled = preparing = failed = false;
}

bool TerrainTessellationBorders::Ready(const TerrainTessellationCache::Quad& quad, const RE::BSRenderPass* current,
	TerrainTessellationPipelines& pipelines, bool footprints, bool material)
{
	return !preparing || ((!current || CurrentDescriptorsMatch(*current)) &&
							 PrepareGeometry(*quad.geometry, current, pipelines, footprints, material));
}

bool TerrainTessellationBorders::Shared(const TerrainTessellationCache::Quad& quad, const RE::BSRenderPass& pass,
	TerrainTessellationCache& cache, TerrainTessellationPipelines& pipelines)
{
	if (!enabled)
		return false;
	try {
		const auto found = plans.find(quad.cell.get());
		if (found != plans.end() && found->second.frame == frame)
			return found->second.ready && std::ranges::any_of(found->second.quads, [&](const auto& sibling) { return sibling.get() == &quad; });
		if (failed)
			return false;
		if (found == plans.end() && plans.size() == MaximumCells)
			return false;
		auto& plan = plans[quad.cell.get()];
		plan.frame = frame;
		plan.ready = false;
		if (pass.geometry != quad.geometry.get()) {
			plan.compatibleFrame = 0;
			return false;
		}
		plan.quads = cache.FindCell(quad);
		if (!plan.quads[0]) {
			plan.compatibleFrame = 0;
			return false;
		}
		if (!CurrentDescriptorsMatch(pass))
			return false;
		plan.ready = Prepare(plan, pass, pipelines);
#ifdef DEVBENCH_BRIDGE_ENABLED
		joinedCells += plan.ready;
#endif
		return plan.ready;
	} catch (const std::exception& error) {
		failed = true;
		logger::warn("Terrain Tessellation retained protected borders: {}", error.what());
		return false;
	}
}

bool TerrainTessellationBorders::Prepare(Plan& plan, const RE::BSRenderPass& current, TerrainTessellationPipelines& pipelines)
{
	const bool consecutive = plan.compatibleFrame != 0 && plan.compatibleFrame + 1 == frame;
	plan.compatibleFrame = 0;
	bool foundCurrent = false, ready = true;
	uint64_t flags = 0;
	for (size_t index = 0; index < plan.quads.size(); ++index) {
		const auto& quad = *plan.quads[index];
		if (!TerrainTessellationSurface::RangeIntersects(
				{ quad.modelMinimum.x, quad.modelMinimum.y, quad.modelMaximum.x, quad.modelMaximum.y },
				playerX - quad.worldOrigin.x, playerY - quad.worldOrigin.y, range) ||
			TerrainTessellationDecals::IsProtected(quad.geometry.get()))
			return false;
		const auto* base = quad.geometry->GetGeometryRuntimeData().shaderProperty.get();
		if (!base || base->GetRTTI() != globals::rtti::BSLightingShaderPropertyRTTI.get())
			return false;
		if (!base->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kMultiTextureLandscape) ||
			(index && flags != base->flags.underlying()))
			return false;
		flags = base->flags.underlying();
	}
	// Retire previous-frame footprint parameters before selecting non-footprint bundles.
	plan.compatibleFrame = frame;
	for (const auto& quad : plan.quads) {
		const bool isCurrent = current.geometry == quad->geometry.get();
		foundCurrent = foundCurrent || isCurrent;
		ready = PrepareGeometry(*quad->geometry, isCurrent ? &current : nullptr, pipelines, false, false) && ready;
	}
	return consecutive && foundCurrent && ready;
}

bool TerrainTessellationBorders::PrepareGeometry(const RE::BSGeometry& geometry, const RE::BSRenderPass* current,
	TerrainTessellationPipelines& pipelines, bool footprints, bool material)
{
	const auto* base = geometry.GetGeometryRuntimeData().shaderProperty.get();
	if (!base || base->GetRTTI() != globals::rtti::BSLightingShaderPropertyRTTI.get() ||
		!base->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kMultiTextureLandscape))
		return false;
	const auto& property = *static_cast<const RE::BSLightingShaderProperty*>(base);
	const std::array heads{ property.renderPassList.head, property.arrayQueue[0].head, property.arrayQueue[1].head,
		property.arrayQueue[2].head, property.shadowMapOrMaskPasses.head, property.occlusionPasses.head,
		property.volumetricShadowUtilityPasses.head, property.depthPass };
	bool ready = true, foundCurrent = current == nullptr;
	size_t count = 0;
	for (const auto* head : heads)
		for (const auto* pass = head; pass; pass = pass->next) {
			if (++count > MaximumPasses || pass->geometry != &geometry || pass->shaderProperty != &property)
				return false;
			// Shadow submission owners copy passes while preserving their pipeline identity.
			foundCurrent = foundCurrent || (pass->geometry == current->geometry && pass->shaderProperty == current->shaderProperty &&
											   pass->shader == current->shader && pass->passEnum == current->passEnum);
			ready = Ready(*pass, pipelines, footprints, material) && ready;
		}
	return count != 0 && foundCurrent && ready;
}

bool TerrainTessellationBorders::Ready(const RE::BSRenderPass& pass, TerrainTessellationPipelines& pipelines, bool footprints, bool material)
{
	if (!pass.shader)
		return false;
	const auto type = pass.shader->shaderType.get();
	const auto key = (uint64_t(footprints) << 63) | (uint64_t(material) << 62) | (uint64_t(type) << 32) | pass.passEnum;
	if (const auto found = shaders.find(key); found != shaders.end() && found->second.frame == frame)
		return found->second.shader == pass.shader && found->second.ready;
	if (shaders.size() == MaximumShaders && !shaders.contains(key))
		return false;
	auto& result = shaders[key];
	uint32_t nativeVertex = 0, nativePixel = 0;
	if (!Descriptors(pass, nativeVertex, nativePixel))
		return false;
	auto vertex = nativeVertex, pixel = nativePixel;
	globals::state->ModifyShaderLookup(*pass.shader, vertex, pixel, type == RE::BSShader::Type::Lighting);
	const auto forwardPixel = type == RE::BSShader::Type::Lighting ?
	                              pixel & ~(uint32_t(SIE::ShaderCache::LightingShaderFlags::Deferred) | SIE::ShaderCache::GetCharacterCategoryFlag(type)) :
	                              pixel;
	const std::array descriptors{ vertex, forwardPixel, pixel };
	if (result.ready && result.shader == pass.shader && result.revision == shaderRevision && result.descriptors == descriptors) {
		result.frame = frame;
		return true;
	}
	result = { frame, shaderRevision, pass.shader, descriptors, false };
	bool ready = true;
	// Unseen forward/depth variants need a request before native draws can complete this dependency set.
	const bool queueShaders = preparing && globals::shaderCache->IsAsync();
	ready = (queueShaders ? globals::shaderCache->GetVertexShader(*pass.shader, vertex, SIE::ShaderCache::VertexShaderLookup::Compile) :
							globals::shaderCache->GetVertexShaderIfCached(*pass.shader, vertex)) &&
	        ready;
	const bool depthOnly = type == RE::BSShader::Type::Utility &&
	                       (nativePixel & (uint32_t(SIE::ShaderCache::UtilityShaderFlags::RenderDepth) | uint32_t(SIE::ShaderCache::UtilityShaderFlags::RenderShadowmap))) &&
	                       !(nativePixel & uint32_t(SIE::ShaderCache::UtilityShaderFlags::AlphaTest));
	const bool pixelRequired = !depthOnly || std::ranges::any_of(pass.shader->pixelShaders, [&](const auto* shader) { return shader && shader->id == nativePixel; });
	for (auto requiredPixel : { forwardPixel, pixel }) {
		if (pixelRequired)
			ready = globals::shaderCache->GetPixelShader(*pass.shader, requiredPixel,
						queueShaders ? SIE::ShaderCache::PixelShaderLookup::Compile : SIE::ShaderCache::PixelShaderLookup::Cached) &&
			        ready;
		if (type != RE::BSShader::Type::Lighting)
			break;
	}
	for (uint32_t mode : { 0u, cullingMode }) {
		ready = pipelines.Get(*pass.shader, vertex, false, footprints, false, mode, material) && ready;
		if (type == RE::BSShader::Type::Utility && (nativeVertex & uint32_t(SIE::ShaderCache::UtilityShaderFlags::RenderDepth)))
			ready = pipelines.Get(*pass.shader, vertex, true, footprints, false, mode, material) && ready;
		if (cullingMode == 0)
			break;
	}
	return result.ready = ready;
}
