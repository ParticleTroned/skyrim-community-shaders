#include "TerrainTessellationPipelines.h"

#include "ShaderCache.h"
#include "Utils/D3D.h"

#include <stdexcept>

const TerrainTessellationPipelines::Pipeline* TerrainTessellationPipelines::Get(const RE::BSShader& shader, uint32_t descriptor, bool offsetDepth)
{
	const auto type = shader.shaderType.get();
	const auto key = (uint64_t(offsetDepth) << 63) | (uint64_t(type) << 32) | descriptor;
	if (const auto found = pipelines.find(key); found != pipelines.end())
		return &found->second;
	const auto definitions = SIE::ShaderCache::GetDescriptorDefines(shader, descriptor);
	const auto has = [&](std::string_view name) {
		return std::ranges::any_of(definitions, [&](const auto& define) { return define.first == name; });
	};
	if (offsetDepth && (type != RE::BSShader::Type::Utility || !has("RENDER_DEPTH")))
		return nullptr;
	if (has("SKINNED") || has("LOD_LANDSCAPE") || has("LODLANDSCAPE") || has("LODLANDNOISE") ||
		has("LOD_OBJECT") || has("WORLD_MAP") || has("MODELSPACENORMALS") || has("TREE_ANIM"))
		return nullptr;
	const wchar_t* path = nullptr;
	if (type == RE::BSShader::Type::Lighting && has("LANDSCAPE"))
		path = L"Data\\Shaders\\TerrainTessellation\\TerrainLighting.hlsl";
	else if (type == RE::BSShader::Type::Utility) {
		const bool shadowMask = has("RENDER_SHADOWMASK") || has("RENDER_SHADOWMASKSPOT") || has("RENDER_SHADOWMASKPB") || has("RENDER_SHADOWMASKDPB");
		const bool screenFilter = std::ranges::any_of(definitions, [](const auto& define) { return define.first == "SHADOWFILTER" && define.second == "2"; });
		if ((shadowMask && has("RENDER_DEPTH")) || screenFilter ||
			has("STENCIL_ABOVE_WATER") || has("RENDER_NORMAL_CLEAR") || has("LOCALMAP_FOGOFWAR"))
			return nullptr;
		if (!has("TEXTURE") && (has("RENDER_NORMAL") || has("RENDER_BASE_TEXTURE") || has("ALPHA_TEST") || has("DEBUG_SHADOWSPLIT")))
			return nullptr;
		path = L"Data\\Shaders\\TerrainTessellation\\TerrainUtility.hlsl";
	}
	if (!path)
		return nullptr;
	const auto* base = offsetDepth ? Get(shader, descriptor) : nullptr;
	if (offsetDepth && !base)
		return nullptr;
	if (pipelines.size() >= 256)
		throw std::runtime_error("Terrain shader variant limit exceeded");
	std::vector<std::pair<const char*, const char*>> defines;
	defines.reserve(definitions.size() + size_t(offsetDepth));
	for (const auto& [name, value] : definitions)
		defines.emplace_back(name.c_str(), value.c_str());
	if (offsetDepth)
		defines.emplace_back("OFFSET_DEPTH", "");
	Pipeline pipeline;
	if (base) {
		// Only the domain entry point applies the depth offset to the evaluated surface.
		pipeline.vertex = base->vertex;
		pipeline.hull = base->hull;
	} else {
		pipeline.vertex.attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(path, defines, "vs_5_0", "TerrainVS")));
		pipeline.hull.attach(static_cast<ID3D11HullShader*>(Util::CompileShader(path, defines, "hs_5_0", "TerrainHS")));
	}
	pipeline.domain.attach(static_cast<ID3D11DomainShader*>(Util::CompileShader(path, defines, "ds_5_0", "TerrainDS")));
	if (!pipeline.vertex || !pipeline.hull || !pipeline.domain)
		throw std::runtime_error("Terrain vertex/hull/domain shader compilation failed");
	return &pipelines.emplace(key, std::move(pipeline)).first->second;
}
