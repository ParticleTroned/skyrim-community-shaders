#pragma once

#include <atomic>
#include <cstdint>
#include <d3dcompiler.h>
#include <vector>
#include <winrt/base.h>

namespace Util
{
	/// Owns bytecode whose COM references may cross compiler/cache/writer threads.
	class SharedShaderBlob final : public ID3DBlob
	{
	public:
		/// Copies a caller-local compiler blob once before publishing it to other threads.
		static winrt::com_ptr<SharedShaderBlob> Copy(ID3DBlob& a_blob)
		{
			winrt::com_ptr<SharedShaderBlob> result;
			result.attach(new SharedShaderBlob(a_blob));
			return result;
		}

		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID a_id, void** a_result) override
		{
			if (!a_result)
				return E_POINTER;
			*a_result = nullptr;
			if (a_id != __uuidof(IUnknown) && a_id != __uuidof(ID3DBlob))
				return E_NOINTERFACE;
			*a_result = static_cast<ID3DBlob*>(this);
			AddRef();
			return S_OK;
		}

		ULONG STDMETHODCALLTYPE AddRef() override { return references.fetch_add(1, std::memory_order_relaxed) + 1; }
		ULONG STDMETHODCALLTYPE Release() override
		{
			const auto remaining = references.fetch_sub(1, std::memory_order_acq_rel) - 1;
			if (remaining == 0)
				delete this;
			return remaining;
		}
		LPVOID STDMETHODCALLTYPE GetBufferPointer() override { return bytes.data(); }
		SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return bytes.size(); }

	private:
		explicit SharedShaderBlob(ID3DBlob& a_blob)
		{
			if (const auto size = a_blob.GetBufferSize()) {
				const auto* begin = static_cast<const std::uint8_t*>(a_blob.GetBufferPointer());
				bytes.assign(begin, begin + size);
			}
		}
		std::atomic<ULONG> references{ 1 };
		std::vector<std::uint8_t> bytes;
	};
}
