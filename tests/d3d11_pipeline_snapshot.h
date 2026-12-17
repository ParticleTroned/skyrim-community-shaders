#pragma once

#include <d3d11.h>

#include <array>
#include <cstdint>
#include <vector>

namespace D3D11ShaderTest
{
	// Compare observable values without keeping extra references alive across the draw.
	struct PipelineSnapshot
	{
		std::vector<uint8_t> bytes;
		template <class T>
		void Value(const T& value)
		{
			const auto* data = reinterpret_cast<const uint8_t*>(&value);
			bytes.insert(bytes.end(), data, data + sizeof(value));
		}
		template <class T>
		void Object(T* value)
		{
			Value(value);
			if (value)
				value->Release();
		}
		explicit PipelineSnapshot(ID3D11DeviceContext* context)
		{
			ID3D11RenderTargetView* targets[8]{};
			ID3D11DepthStencilView* dsv = nullptr;
			context->OMGetRenderTargets(8, targets, &dsv);
			for (auto* target : targets)
				Object(target);
			Object(dsv);
			ID3D11BlendState* blend = nullptr;
			FLOAT factors[4]{};
			UINT sampleMask = 0;
			context->OMGetBlendState(&blend, factors, &sampleMask);
			Object(blend);
			Value(factors);
			Value(sampleMask);
			ID3D11DepthStencilState* depth = nullptr;
			UINT stencilRef = 0;
			context->OMGetDepthStencilState(&depth, &stencilRef);
			Object(depth);
			Value(stencilRef);
			ID3D11RasterizerState* raster = nullptr;
			context->RSGetState(&raster);
			Object(raster);
			UINT viewportCount = 16, scissorCount = 16;
			D3D11_VIEWPORT viewports[16]{};
			D3D11_RECT scissors[16]{};
			context->RSGetViewports(&viewportCount, viewports);
			context->RSGetScissorRects(&scissorCount, scissors);
			Value(viewportCount);
			Value(viewports);
			Value(scissorCount);
			Value(scissors);
			ID3D11VertexShader* vs = nullptr;
			ID3D11PixelShader* ps = nullptr;
			context->VSGetShader(&vs, nullptr, nullptr);
			ID3D11ClassInstance* classes[D3D11_SHADER_MAX_INTERFACES]{};
			UINT classCount = D3D11_SHADER_MAX_INTERFACES;
			context->PSGetShader(&ps, classes, &classCount);
			Object(vs);
			Object(ps);
			Value(classCount);
			for (auto* instance : classes)
				Object(instance);
			ID3D11InputLayout* layout = nullptr;
			context->IAGetInputLayout(&layout);
			Object(layout);
			D3D11_PRIMITIVE_TOPOLOGY topology{};
			context->IAGetPrimitiveTopology(&topology);
			Value(topology);
			ID3D11Buffer* vertex[2]{};
			ID3D11Buffer* index = nullptr;
			UINT stride[2]{}, vertexOffset[2]{}, indexOffset = 0;
			DXGI_FORMAT format{};
			context->IAGetVertexBuffers(0, 2, vertex, stride, vertexOffset);
			context->IAGetIndexBuffer(&index, &format, &indexOffset);
			for (auto* buffer : vertex)
				Object(buffer);
			Object(index);
			Value(stride);
			Value(vertexOffset);
			Value(format);
			Value(indexOffset);
			using Getter = void (STDMETHODCALLTYPE ID3D11DeviceContext::*)(UINT, UINT, ID3D11ShaderResourceView**);
			for (auto getter : std::array<Getter, 6>{ &ID3D11DeviceContext::VSGetShaderResources, &ID3D11DeviceContext::HSGetShaderResources,
					 &ID3D11DeviceContext::DSGetShaderResources, &ID3D11DeviceContext::GSGetShaderResources,
					 &ID3D11DeviceContext::PSGetShaderResources, &ID3D11DeviceContext::CSGetShaderResources }) {
				ID3D11ShaderResourceView* views[128]{};
				(context->*getter)(0, 128, views);
				for (auto* view : views)
					Object(view);
			}
			ID3D11Buffer* buffers[14]{};
			context->VSGetConstantBuffers(0, 14, buffers);
			for (auto* buffer : buffers)
				Object(buffer);
			context->PSGetConstantBuffers(0, 14, buffers);
			for (auto* buffer : buffers)
				Object(buffer);
			ID3D11SamplerState* samplers[16]{};
			context->PSGetSamplers(0, 16, samplers);
			for (auto* sampler : samplers)
				Object(sampler);
			ID3D11UnorderedAccessView* unordered[8]{};
			context->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 8, unordered);
			for (auto* view : unordered)
				Object(view);
			context->CSGetUnorderedAccessViews(0, 8, unordered);
			for (auto* view : unordered)
				Object(view);
			ID3D11Buffer* streams[4]{};
			context->SOGetTargets(4, streams);
			for (auto* buffer : streams)
				Object(buffer);
			ID3D11Predicate* predicate = nullptr;
			BOOL predicateValue = FALSE;
			context->GetPredication(&predicate, &predicateValue);
			Object(predicate);
			Value(predicateValue);
		}
	};
}
