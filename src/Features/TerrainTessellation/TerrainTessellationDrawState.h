#pragma once

#include "Utils/ManualDeviceContextState.h"

namespace TerrainTessellationD3D
{
	/** Restores only the bindings changed by a terrain patch draw, including CB subranges. */
	class DrawState
	{
		static constexpr UINT BufferCount = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
		template <class T>
		struct Stage
		{
			winrt::com_ptr<T> shader;
			Util::detail::StateReferences<ID3D11ClassInstance, D3D11_SHADER_MAX_INTERFACES> classes;
			UINT classCount = D3D11_SHADER_MAX_INTERFACES;
		};

	public:
		explicit DrawState(ID3D11DeviceContext1* context) : context(context)
		{
			context->VSGetShader(vs.shader.put(), vs.classes.Put(), &vs.classCount);
			context->HSGetShader(hs.shader.put(), hs.classes.Put(), &hs.classCount);
			context->DSGetShader(ds.shader.put(), ds.classes.Put(), &ds.classCount);
			context->VSGetConstantBuffers1(0, BufferCount, vertexBuffers.Put(), vertexFirst.data(), vertexCount.data());
			context->DSGetConstantBuffers1(0, BufferCount, domainBuffers.Put(), domainFirst.data(), domainCount.data());
			context->HSGetConstantBuffers1(3, 1, hullBuffer.put(), &hullFirst, &hullCount);
			context->HSGetShaderResources(0, 1, hullHeight.put());
			context->DSGetShaderResources(0, 1, domainHeight.put());
			context->IAGetIndexBuffer(indices.put(), &format, &offset);
			context->IAGetPrimitiveTopology(&topology);
		}
		~DrawState()
		{
			context->VSSetShader(vs.shader.get(), vs.classes.Data(), vs.classCount);
			context->HSSetShader(hs.shader.get(), hs.classes.Data(), hs.classCount);
			context->DSSetShader(ds.shader.get(), ds.classes.Data(), ds.classCount);
			context->DSSetConstantBuffers1(0, BufferCount, domainBuffers.Data(), domainFirst.data(), domainCount.data());
			auto* buffer = hullBuffer.get();
			context->HSSetConstantBuffers1(3, 1, &buffer, &hullFirst, &hullCount);
			auto* height = hullHeight.get();
			context->HSSetShaderResources(0, 1, &height);
			height = domainHeight.get();
			context->DSSetShaderResources(0, 1, &height);
			context->IASetIndexBuffer(indices.get(), format, offset);
			context->IASetPrimitiveTopology(topology);
		}
		DrawState(const DrawState&) = delete;
		DrawState& operator=(const DrawState&) = delete;
		/** The domain shader reuses the native vertex transform and stereo constants. */
		void BindDomainConstants() const
		{
			context->DSSetConstantBuffers1(0, BufferCount, vertexBuffers.Data(), vertexFirst.data(), vertexCount.data());
		}
		bool IsNative(ID3D11VertexShader* shader, ID3D11Buffer* expectedIndices = nullptr) const noexcept
		{
			return vs.shader.get() == shader && (!expectedIndices || indices.get() == expectedIndices) &&
			       !hs.shader && !ds.shader && topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && format == DXGI_FORMAT_R16_UINT && offset == 0;
		}

	private:
		ID3D11DeviceContext1* context;
		Stage<ID3D11VertexShader> vs;
		Stage<ID3D11HullShader> hs;
		Stage<ID3D11DomainShader> ds;
		Util::detail::StateReferences<ID3D11Buffer, BufferCount> vertexBuffers, domainBuffers;
		std::array<UINT, BufferCount> vertexFirst{}, vertexCount{}, domainFirst{}, domainCount{};
		winrt::com_ptr<ID3D11Buffer> hullBuffer, indices;
		winrt::com_ptr<ID3D11ShaderResourceView> hullHeight, domainHeight;
		UINT hullFirst = 0, hullCount = 0, offset = 0;
		DXGI_FORMAT format{};
		D3D11_PRIMITIVE_TOPOLOGY topology{};
	};
}
