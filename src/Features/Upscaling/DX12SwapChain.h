#pragma once

#include <Windows.Foundation.h>
#include <stdio.h>
#include <winrt/base.h>
#include <wrl\client.h>
#include <wrl\wrappers\corewrappers.h>

#include <d3d11_4.h>
#include <directx/d3d12.h>

#include <directx/d3dx12.h>

#include <array>
#include <atomic>
#include <memory>
#include <string>

class WrappedResource
{
public:
	/** Creates a named shared texture and views, publishing ownership only after success. */
	WrappedResource(D3D11_TEXTURE2D_DESC a_texDesc, ID3D11Device5* a_d3d11Device, ID3D12Device* a_d3d12Device, const std::string& a_name);
	/** Retains an NT-shared texture and names its D3D12 alias, preserving the source name. */
	WrappedResource(ID3D11Texture2D* a_texture, ID3D12Device* a_d3d12Device, const std::string& a_name, HANDLE a_sharedHandle = nullptr);
	~WrappedResource() = default;
	WrappedResource(const WrappedResource&) = delete;
	WrappedResource& operator=(const WrappedResource&) = delete;
	WrappedResource(WrappedResource&&) = delete;
	WrappedResource& operator=(WrappedResource&&) = delete;

	winrt::com_ptr<ID3D11Texture2D> resource11;
	winrt::com_ptr<ID3D11ShaderResourceView> srv;
	winrt::com_ptr<ID3D11UnorderedAccessView> uav;
	winrt::com_ptr<ID3D11RenderTargetView> rtv;
	winrt::com_ptr<ID3D12Resource> resource;
};

/** Device and queue shared by the runtime upscaler and its teardown fences. */
struct DX12SwapChain
{
	winrt::com_ptr<ID3D12Device> d3d12Device;
	winrt::com_ptr<ID3D12CommandQueue> commandQueue;
	winrt::com_ptr<ID3D11Device5> d3d11Device;
	winrt::com_ptr<ID3D11DeviceContext4> d3d11Context;

	void CreateD3D12Device(IDXGIAdapter* a_adapter);
	void SetD3D11Device(ID3D11Device* a_d3d11Device);
	void SetD3D11DeviceContext(ID3D11DeviceContext* a_d3d11Context);
};
