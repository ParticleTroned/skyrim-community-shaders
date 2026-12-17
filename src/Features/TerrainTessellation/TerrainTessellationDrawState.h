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
		explicit DrawState(ID3D11DeviceContext1* context, bool decalConstants = false, bool decalResources = false) :
			context(context), decalConstants(decalConstants), decalResources(decalResources)
		{
			context->VSGetShader(vs.shader.put(), vs.classes.Put(), &vs.classCount);
			context->HSGetShader(hs.shader.put(), hs.classes.Put(), &hs.classCount);
			context->DSGetShader(ds.shader.put(), ds.classes.Put(), &ds.classCount);
			context->VSGetConstantBuffers1(0, BufferCount, vertexBuffers.Put(), vertexFirst.data(), vertexCount.data());
			context->DSGetConstantBuffers1(0, BufferCount, domainBuffers.Put(), domainFirst.data(), domainCount.data());
			context->HSGetConstantBuffers1(3, 1, hullBuffer.put(), &hullFirst, &hullCount);
			if (decalConstants)
				context->HSGetConstantBuffers1(4, 1, decalHullBuffer.put(), &decalHullFirst, &decalHullCount);
			if (decalResources) {
				context->VSGetShaderResources(1, 1, vertexDecals.put());
				context->DSGetShaderResources(1, 1, domainDecals.put());
			}
			context->HSGetShaderResources(0, 1, hullHeight.put());
			context->DSGetShaderResources(0, 1, domainHeight.put());
			context->IAGetIndexBuffer(indices.put(), &format, &offset);
			context->IAGetPrimitiveTopology(&topology);
		}
		~DrawState()
		{
			if (materialResources) {
				auto* parameters = materialHullBuffer.get();
				context->HSSetConstantBuffers1(7, 1, &parameters, &materialHullFirst, &materialHullCount);
				auto* attributes = materialHullAttributes.get();
				context->HSSetShaderResources(9, 1, &attributes);
				context->DSSetShaderResources(3, 7, materialViews.Data());
				auto* sampler = materialSampler.get();
				context->DSSetSamplers(0, 1, &sampler);
			}
			context->VSSetShader(vs.shader.get(), vs.classes.Data(), vs.classCount);
			context->HSSetShader(hs.shader.get(), hs.classes.Data(), hs.classCount);
			context->DSSetShader(ds.shader.get(), ds.classes.Data(), ds.classCount);
			context->DSSetConstantBuffers1(0, BufferCount, domainBuffers.Data(), domainFirst.data(), domainCount.data());
			auto* buffer = hullBuffer.get();
			context->HSSetConstantBuffers1(3, 1, &buffer, &hullFirst, &hullCount);
			if (decalConstants) {
				auto* decalBuffer = decalHullBuffer.get();
				context->HSSetConstantBuffers1(4, 1, &decalBuffer, &decalHullFirst, &decalHullCount);
			}
			if (decalResources) {
				auto* decals = vertexDecals.get();
				context->VSSetShaderResources(1, 1, &decals);
				decals = domainDecals.get();
				context->DSSetShaderResources(1, 1, &decals);
			}
			if (patchCulling) {
				auto* geometry = cullGeometry.get();
				context->HSSetConstantBuffers1(2, 1, &geometry, &cullGeometryFirst, &cullGeometryCount);
				context->HSSetConstantBuffers1(12, 2, cullView.Data(), cullViewFirst.data(), cullViewCount.data());
				auto* bounds = hullBounds.get();
				context->HSSetShaderResources(2, 1, &bounds);
			}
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
		/** Retains the caller's material bindings until this draw has finished. */
		void BindMaterial(ID3D11Buffer* parameters, ID3D11ShaderResourceView* const* views, ID3D11SamplerState* sampler)
		{
			if (!materialResources) {
				context->HSGetConstantBuffers1(7, 1, materialHullBuffer.put(), &materialHullFirst, &materialHullCount);
				context->HSGetShaderResources(9, 1, materialHullAttributes.put());
				context->DSGetShaderResources(3, 7, materialViews.Put());
				context->DSGetSamplers(0, 1, materialSampler.put());
				materialResources = true;
			}
			context->HSSetConstantBuffers(7, 1, &parameters);
			context->HSSetShaderResources(9, 1, views + 6);
			context->DSSetConstantBuffers(7, 1, &parameters);
			context->DSSetShaderResources(3, 7, views);
			context->DSSetSamplers(0, 1, &sampler);
		}
		/** Reuses this draw's native projection, including CB subranges and stereo state. */
		void BindCullConstants()
		{
			if (!patchCulling) {
				context->HSGetConstantBuffers1(2, 1, cullGeometry.put(), &cullGeometryFirst, &cullGeometryCount);
				context->HSGetConstantBuffers1(12, 2, cullView.Put(), cullViewFirst.data(), cullViewCount.data());
				context->HSGetShaderResources(2, 1, hullBounds.put());
				patchCulling = true;
			}
			context->HSSetConstantBuffers1(2, 1, vertexBuffers.Data() + 2, vertexFirst.data() + 2, vertexCount.data() + 2);
			context->HSSetConstantBuffers1(12, 2, vertexBuffers.Data() + 12, vertexFirst.data() + 12, vertexCount.data() + 12);
		}
		/** The cached camera describes only the matching buffer at its original constant range. */
		bool UsesFrameBuffer(ID3D11Buffer* buffer, UINT minimumConstants) const noexcept
		{
			return buffer && vertexBuffers.Data()[12] == buffer && vertexFirst[12] == 0 && vertexCount[12] >= minimumConstants;
		}
		/** Depth-plane rejection is valid only when this pass clips depth rather than clamping it. */
		bool DepthClipEnabled() const
		{
			winrt::com_ptr<ID3D11RasterizerState> rasterizer;
			context->RSGetState(rasterizer.put());
			if (!rasterizer)
				return true;
			D3D11_RASTERIZER_DESC description{};
			rasterizer->GetDesc(&description);
			return description.DepthClipEnable != FALSE;
		}
		/** Returns the first incompatible native binding, or null when the draw is safe. */
		const char* NativeFailureReason(ID3D11VertexShader* shader, ID3D11Buffer* expectedIndices = nullptr) const noexcept
		{
			if (vs.shader.get() != shader)
				return "The terrain vertex shader changed before drawing";
			if (expectedIndices && indices.get() != expectedIndices)
				return "The terrain index buffer changed before drawing";
			if (hs.shader)
				return "Another hull shader is active on a terrain pass";
			if (ds.shader)
				return "Another domain shader is active on a terrain pass";
			if (topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST)
				return "A terrain pass does not use a triangle list";
			if (format != DXGI_FORMAT_R16_UINT)
				return "A terrain pass does not use 16-bit indices";
			if (offset != 0)
				return "A terrain pass uses a nonzero index buffer offset";
			return nullptr;
		}

	private:
		ID3D11DeviceContext1* context;
		bool decalConstants, decalResources;
		bool patchCulling = false;
		bool materialResources = false;
		Util::detail::StateReferences<ID3D11ShaderResourceView, 7> materialViews;
		winrt::com_ptr<ID3D11SamplerState> materialSampler;
		winrt::com_ptr<ID3D11Buffer> materialHullBuffer;
		winrt::com_ptr<ID3D11ShaderResourceView> materialHullAttributes;
		UINT materialHullFirst{}, materialHullCount{};
		winrt::com_ptr<ID3D11Buffer> cullGeometry;
		Util::detail::StateReferences<ID3D11Buffer, 2> cullView;
		UINT cullGeometryFirst{}, cullGeometryCount{};
		std::array<UINT, 2> cullViewFirst{}, cullViewCount{};
		winrt::com_ptr<ID3D11ShaderResourceView> hullBounds;
		Stage<ID3D11VertexShader> vs;
		Stage<ID3D11HullShader> hs;
		Stage<ID3D11DomainShader> ds;
		Util::detail::StateReferences<ID3D11Buffer, BufferCount> vertexBuffers, domainBuffers;
		std::array<UINT, BufferCount> vertexFirst{}, vertexCount{}, domainFirst{}, domainCount{};
		winrt::com_ptr<ID3D11Buffer> hullBuffer, indices;
		winrt::com_ptr<ID3D11Buffer> decalHullBuffer;
		winrt::com_ptr<ID3D11ShaderResourceView> vertexDecals, domainDecals;
		UINT decalHullFirst = 0, decalHullCount = 0;
		winrt::com_ptr<ID3D11ShaderResourceView> hullHeight, domainHeight;
		UINT hullFirst = 0, hullCount = 0, offset = 0;
		DXGI_FORMAT format{};
		D3D11_PRIMITIVE_TOPOLOGY topology{};
	};
}
