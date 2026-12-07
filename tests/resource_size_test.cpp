#include "Utils/ResourceSize.h"

#include <initializer_list>
#include <limits>
#include <stdexcept>

namespace
{
	void Check(bool condition)
	{
		if (!condition)
			throw std::runtime_error("Unexpected logical resource size");
	}
}

int main()
{
	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = desc.Height = 1024;
	desc.ArraySize = desc.SampleDesc.Count = desc.MipLevels = 1;
	desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	Check(Util::ResourcePayloadBytes(desc) == 4194304);
	desc.MipLevels = 0;
	Check(Util::ResourcePayloadBytes(desc) == 5592404);
	desc.MipLevels = 11;
	Check(Util::ResourcePayloadBytes(desc) == 5592404);
	desc.MipLevels = 12;
	Check(!Util::ResourcePayloadBytes(desc));
	desc.MipLevels = 1;
	desc.ArraySize = 2;
	desc.SampleDesc.Count = 4;
	Check(Util::ResourcePayloadBytes(desc) == 33554432);
	desc.MipLevels = 0;
	Check(!Util::ResourcePayloadBytes(desc));
	desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
	desc.Width = 7;
	desc.Height = 5;
	desc.Format = DXGI_FORMAT_BC1_UNORM;
	Check(Util::ResourcePayloadBytes(desc) == 32);
	desc.Format = DXGI_FORMAT_BC7_UNORM;
	Check(Util::ResourcePayloadBytes(desc) == 64);
	desc.Width = 1920;
	desc.Height = 1080;
	desc.Format = DXGI_FORMAT_NV12;
	Check(Util::ResourcePayloadBytes(desc) == 3110400);
	desc.Format = DXGI_FORMAT_P010;
	Check(Util::ResourcePayloadBytes(desc) == 6220800);
	desc.Format = DXGI_FORMAT_YUY2;
	Check(Util::ResourcePayloadBytes(desc) == 4147200);
	desc.Width = 9;
	desc.Height = 2;
	desc.Format = DXGI_FORMAT_R1_UNORM;
	Check(Util::ResourcePayloadBytes(desc) == 4);
	desc.Format = DXGI_FORMAT_UNKNOWN;
	Check(!Util::ResourcePayloadBytes(desc));
	desc.Format = DXGI_FORMAT_R8_UNORM;
	for (const auto invalid : { 0u, 3u, 64u }) {
		desc.SampleDesc.Count = invalid;
		Check(!Util::ResourcePayloadBytes(desc));
	}
	desc.SampleDesc.Count = 1;
	desc.Width = std::numeric_limits<UINT>::max();
	Check(!Util::ResourcePayloadBytes(desc));
	desc.Width = 0;
	Check(!Util::ResourcePayloadBytes(desc));
	desc.Width = 1;
	desc.MipLevels = std::numeric_limits<UINT>::max();
	Check(!Util::ResourcePayloadBytes(desc));
	desc.MipLevels = 1;
	desc.ArraySize = 0;
	Check(!Util::ResourcePayloadBytes(desc));
	desc.ArraySize = D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION + 1;
	Check(!Util::ResourcePayloadBytes(desc));
	D3D11_TEXTURE1D_DESC line{};
	line.Width = 8;
	line.ArraySize = 3;
	line.Format = DXGI_FORMAT_R8_UNORM;
	Check(Util::ResourcePayloadBytes(line) == 45);
	line.Width = D3D11_REQ_TEXTURE1D_U_DIMENSION + 1;
	Check(!Util::ResourcePayloadBytes(line));
	D3D11_TEXTURE3D_DESC volume{};
	volume.Width = volume.Height = volume.Depth = 4;
	volume.Format = DXGI_FORMAT_R8_UNORM;
	Check(Util::ResourcePayloadBytes(volume) == 73);
	volume.Depth = 0;
	Check(!Util::ResourcePayloadBytes(volume));
	volume.Depth = D3D11_REQ_TEXTURE3D_U_V_OR_W_DIMENSION + 1;
	Check(!Util::ResourcePayloadBytes(volume));
	Check(!Util::ResourcePayloadBytes(static_cast<ID3D11Resource*>(nullptr)));
}
