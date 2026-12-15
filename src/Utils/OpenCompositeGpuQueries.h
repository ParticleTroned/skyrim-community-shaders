#pragma once

#include "OpenCompositeTiming.h"

#include <d3d11.h>
#include <winrt/base.h>

namespace Util::OpenCompositeTiming
{
	/** Nonblocking application GPU intervals; occupied query slots are owned by Collector. */
	class GpuQueries
	{
	public:
		bool Matches(ID3D11Device* device, ID3D11DeviceContext* context) const;
		void SetDevice(ID3D11Device* device, ID3D11DeviceContext* context);
		bool Start(std::size_t slot);
		void Finish(std::size_t slot);
		QueryResult Read(std::size_t slot);

	private:
		struct Queries
		{
			winrt::com_ptr<ID3D11Query> disjoint, begin, end;
		};
		void Fail(HRESULT result);
		std::array<Queries, kQueryCount> slots;
		winrt::com_ptr<ID3D11Device> device;
		winrt::com_ptr<ID3D11DeviceContext> context;
		bool failed = false;
	};
}
