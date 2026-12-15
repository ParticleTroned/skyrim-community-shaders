#include "OpenCompositeGpuQueries.h"
#include "ResourceName.h"

#include <spdlog/spdlog.h>

namespace Util::OpenCompositeTiming
{
	bool GpuQueries::Matches(ID3D11Device* a_device, ID3D11DeviceContext* a_context) const
	{
		return device.get() == a_device && context.get() == a_context;
	}

	void GpuQueries::SetDevice(ID3D11Device* a_device, ID3D11DeviceContext* a_context)
	{
		slots = {};
		context.copy_from(a_context);
		device.copy_from(a_device);
		failed = false;
	}

	void GpuQueries::Fail(HRESULT result)
	{
		if (!failed)
			spdlog::warn("OpenComposite GPU timing unavailable (HRESULT 0x{:08X}); CPU and cadence sampling remain active", static_cast<std::uint32_t>(result));
		failed = true;
	}

	bool GpuQueries::Start(std::size_t slot)
	{
		if (failed || !device || !context)
			return false;
		auto& query = slots.at(slot);
		if (!query.disjoint) {
			const auto create = [&](D3D11_QUERY type, winrt::com_ptr<ID3D11Query>& target, const char* name) {
				const D3D11_QUERY_DESC desc{ type, 0 };
				const HRESULT result = device->CreateQuery(&desc, target.put());
				if (FAILED(result)) {
					Fail(result);
					return false;
				}
				Util::SetResourceName(target.get(), name);
				return true;
			};
			if (!create(D3D11_QUERY_TIMESTAMP_DISJOINT, query.disjoint, "OpenCompositeTiming::Disjoint") ||
				!create(D3D11_QUERY_TIMESTAMP, query.begin, "OpenCompositeTiming::Begin") ||
				!create(D3D11_QUERY_TIMESTAMP, query.end, "OpenCompositeTiming::End"))
				return false;
		}
		context->Begin(query.disjoint.get());
		context->End(query.begin.get());
		return true;
	}

	void GpuQueries::Finish(std::size_t slot)
	{
		const auto& query = slots.at(slot);
		context->End(query.end.get());
		context->End(query.disjoint.get());
	}

	QueryResult GpuQueries::Read(std::size_t slot)
	{
		if (failed)
			return { true, 0.0f };
		const auto& query = slots.at(slot);
		D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint{};
		UINT64 begin = 0, end = 0;
		const HRESULT disjointResult = context->GetData(query.disjoint.get(), &disjoint, sizeof(disjoint), D3D11_ASYNC_GETDATA_DONOTFLUSH);
		const HRESULT beginResult = context->GetData(query.begin.get(), &begin, sizeof(begin), D3D11_ASYNC_GETDATA_DONOTFLUSH);
		const HRESULT endResult = context->GetData(query.end.get(), &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH);
		for (const auto result : { disjointResult, beginResult, endResult }) {
			if (FAILED(result)) {
				Fail(result);
				return { true, 0.0f };
			}
		}
		if (disjointResult != S_OK || beginResult != S_OK || endResult != S_OK)
			return {};
		if (disjoint.Disjoint || disjoint.Frequency == 0 || end <= begin)
			return { true, 0.0f };
		const double ms = static_cast<double>(end - begin) * 1000.0 / static_cast<double>(disjoint.Frequency);
		return { true, ProfilerTiming::IsValidSample(ms) ? static_cast<float>(ms) : 0.0f };
	}
}
