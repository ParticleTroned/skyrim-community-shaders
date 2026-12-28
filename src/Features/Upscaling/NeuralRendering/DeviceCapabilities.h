#pragma once

#include "Utils/ComIdentity.h"

#include <array>
#include <cstddef>
#include <d3d11_4.h>
#include <utility>
#include <wrl/client.h>

namespace NeuralRendering
{
	/** Successful immutable capability results for one retained device; caller serializes access. */
	class DeviceCapabilities
	{
	public:
		/** Retain the canonical identity; unresolved identities use uncached queries. */
		void SetDevice(ID3D11Device* device) noexcept
		{
			if (identity_ && device_.Get() == device)
				return;
			auto identity = Util::GetComIdentity(device);
			if (!identity || identity_ != identity)
				ClearValues();
			device_ = device;
			identity_ = std::move(identity);
		}

		/** Release device ownership and every cached capability result. */
		void Reset() noexcept
		{
			ClearValues();
			identity_.Reset();
			device_.Reset();
		}

		/** Check NT-handle sharing; failed queries remain retryable. */
		[[nodiscard]] bool SupportsSharedResources() noexcept
		{
			if (!device_)
				return false;
			auto options = options5_;
			if (!options5Valid_) {
				if (FAILED(device_->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS5, &options, sizeof(options))))
					return false;
				if (identity_) {
					options5_ = options;
					options5Valid_ = true;
				}
			}
			return options.SharedResourceTier >= D3D11_SHARED_RESOURCE_TIER_1;
		}

		/** Apply the current request's required bits to successful raw format support. */
		[[nodiscard]] bool SupportsFormat(DXGI_FORMAT format, UINT requiredSupport) noexcept
		{
			return HasFormatSupport(format, requiredSupport, FormatQuery::Primary);
		}

		/** Check cross-D3D11/D3D12 sharing from extended format support. */
		[[nodiscard]] bool SupportsSharedFormat(DXGI_FORMAT format) noexcept
		{
			return HasFormatSupport(format, D3D11_FORMAT_SUPPORT2_SHAREABLE, FormatQuery::Extended);
		}

	private:
		enum class FormatQuery : std::size_t
		{
			Primary,
			Extended
		};

		struct FormatCapabilities
		{
			DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
			std::array<UINT, 2> support{};
			std::array<bool, 2> valid{};
		};

		void ClearValues() noexcept
		{
			formats_ = {};
			options5_ = {};
			options5Valid_ = false;
		}

		FormatCapabilities* FindFormat(DXGI_FORMAT format) noexcept
		{
			if (!identity_)
				return nullptr;
			FormatCapabilities* empty = nullptr;
			for (auto& entry : formats_) {
				if (entry.format == format)
					return &entry;
				if (!empty && entry.format == DXGI_FORMAT_UNKNOWN)
					empty = &entry;
			}
			// An unusual format mix falls back to querying without evicting common formats.
			return empty;
		}

		bool HasFormatSupport(DXGI_FORMAT format, UINT requiredSupport, FormatQuery query) noexcept
		{
			if (!device_ || format == DXGI_FORMAT_UNKNOWN)
				return false;
			auto* entry = FindFormat(format);
			const auto index = static_cast<std::size_t>(query);
			UINT support = 0;
			if (entry && entry->valid[index]) {
				support = entry->support[index];
			} else {
				HRESULT result;
				if (query == FormatQuery::Primary) {
					result = device_->CheckFormatSupport(format, &support);
				} else {
					D3D11_FEATURE_DATA_FORMAT_SUPPORT2 extended{ .InFormat = format };
					result = device_->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &extended, sizeof(extended));
					support = extended.OutFormatSupport2;
				}
				if (FAILED(result))
					return false;
				if (entry) {
					entry->format = format;
					entry->support[index] = support;
					entry->valid[index] = true;
				}
			}
			return (support & requiredSupport) == requiredSupport;
		}

		// Both interfaces stay alive, so raw-address hits cannot outlive their COM identity.
		Microsoft::WRL::ComPtr<ID3D11Device> device_;
		Microsoft::WRL::ComPtr<IUnknown> identity_;
		std::array<FormatCapabilities, 16> formats_{};
		D3D11_FEATURE_DATA_D3D11_OPTIONS5 options5_{};
		bool options5Valid_ = false;
	};
}
