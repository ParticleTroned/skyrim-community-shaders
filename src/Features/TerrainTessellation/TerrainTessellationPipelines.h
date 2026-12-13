#pragma once

#include <d3d11.h>
#include <unordered_map>
#include <winrt/base.h>

/** Owns complete immutable VS/HS/DS variants; accessed only by the immediate-context thread. */
class TerrainTessellationPipelines
{
public:
	struct Pipeline
	{
		winrt::com_ptr<ID3D11VertexShader> vertex;
		winrt::com_ptr<ID3D11HullShader> hull;
		winrt::com_ptr<ID3D11DomainShader> domain;
	};
	/** Compiles a missing variant before drawing, so depth and material never wait on separate workers. */
	const Pipeline* Get(const RE::BSShader& shader, uint32_t descriptor, bool offsetDepth = false);
	void Clear() { pipelines.clear(); }
	size_t Size() const { return pipelines.size(); }

private:
	std::unordered_map<uint64_t, Pipeline> pipelines;
};
