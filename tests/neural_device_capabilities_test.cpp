#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <utility>

namespace D3DStub
{
	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	using UINT = std::uint32_t;
	using HRESULT = std::int32_t;
	constexpr HRESULT S_OK = 0, E_FAIL = -1;
	constexpr bool FAILED(HRESULT result) { return result < 0; }
	constexpr bool SUCCEEDED(HRESULT result) { return result >= 0; }
	enum DXGI_FORMAT : UINT
	{
		DXGI_FORMAT_UNKNOWN = 0,
		DXGI_FORMAT_R16G16B16A16_FLOAT = 10,
		DXGI_FORMAT_R32G32_FLOAT = 16,
		DXGI_FORMAT_R32_FLOAT = 41,
		DXGI_FORMAT_R24_UNORM_X8_TYPELESS = 46,
		DXGI_FORMAT_R8_UNORM = 61
	};
	constexpr UINT D3D11_FORMAT_SUPPORT_TEXTURE2D = 0x20;
	constexpr UINT D3D11_FORMAT_SUPPORT_SHADER_LOAD = 0x100;
	constexpr UINT D3D11_FORMAT_SUPPORT_SHADER_SAMPLE = 0x200;
	constexpr UINT D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW = 0x02000000;
	constexpr UINT D3D11_FORMAT_SUPPORT2_SHAREABLE = 0x400;
	constexpr UINT kAllSupport = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_LOAD |
	                             D3D11_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW;
	enum D3D11_FEATURE
	{
		D3D11_FEATURE_D3D11_OPTIONS5,
		D3D11_FEATURE_FORMAT_SUPPORT2
	};
	enum D3D11_SHARED_RESOURCE_TIER
	{
		D3D11_SHARED_RESOURCE_TIER_0,
		D3D11_SHARED_RESOURCE_TIER_1
	};
	struct D3D11_FEATURE_DATA_D3D11_OPTIONS5
	{
		D3D11_SHARED_RESOURCE_TIER SharedResourceTier{};
	};
	struct D3D11_FEATURE_DATA_FORMAT_SUPPORT2
	{
		DXGI_FORMAT InFormat{};
		UINT OutFormatSupport2{};
	};
	struct IUnknown
	{
		virtual HRESULT QueryInterface(int, void**) noexcept = 0;
		virtual UINT AddRef() noexcept = 0;
		virtual UINT Release() noexcept = 0;
		virtual ~IUnknown() = default;
	};
	struct ID3D11Device : IUnknown
	{
		virtual HRESULT CheckFormatSupport(DXGI_FORMAT, UINT*) noexcept = 0;
		virtual HRESULT CheckFeatureSupport(D3D11_FEATURE, void*, UINT) noexcept = 0;
	};
}

using namespace D3DStub;

namespace Microsoft::WRL
{
	// Retain/release behavior is exercised against the production cache and identity helper.
	template <class T>
	class ComPtr
	{
	public:
		ComPtr() = default;
		ComPtr(const ComPtr& other) { *this = other.pointer_; }
		ComPtr(ComPtr&& other) noexcept : pointer_(std::exchange(other.pointer_, nullptr)) {}
		~ComPtr() { Reset(); }
		ComPtr& operator=(T* pointer)
		{
			if (pointer)
				pointer->AddRef();
			Reset();
			pointer_ = pointer;
			return *this;
		}
		ComPtr& operator=(ComPtr&& other) noexcept
		{
			Reset();
			pointer_ = std::exchange(other.pointer_, nullptr);
			return *this;
		}
		void Reset()
		{
			if (auto* pointer = std::exchange(pointer_, nullptr))
				pointer->Release();
		}
		T* Get() const noexcept { return pointer_; }
		T* operator->() const noexcept { return pointer_; }
		T** operator&() noexcept
		{
			Reset();
			return &pointer_;
		}
		explicit operator bool() const noexcept { return pointer_ != nullptr; }
		bool operator==(const ComPtr& other) const noexcept { return pointer_ == other.pointer_; }

	private:
		T* pointer_ = nullptr;
	};
}

#define IID_PPV_ARGS(value) 0, reinterpret_cast<void**>(value)
#include "neural_capability_identity_under_test.h"
#include "neural_device_capabilities_under_test.h"
#undef IID_PPV_ARGS

namespace
{
	struct DeviceIdentity : IUnknown
	{
		UINT references = 1;
		bool retired = false;
		UINT AddRef() noexcept override { return ++references; }
		UINT Release() noexcept override
		{
			if (--references == 0)
				retired = true;
			return references;
		}
		HRESULT QueryInterface(int, void** result) noexcept override
		{
			AddRef();
			*result = static_cast<IUnknown*>(this);
			return S_OK;
		}
	};

	struct Device : ID3D11Device
	{
		explicit Device(DeviceIdentity& owner) : identity(owner)
		{
			primary.fill(kAllSupport);
			shared.fill(D3D11_FORMAT_SUPPORT2_SHAREABLE);
		}
		DeviceIdentity& identity;
		std::array<UINT, 128> primary{}, shared{}, primaryQueries{}, sharedQueries{};
		UINT identityQueries = 0, optionQueries = 0;
		UINT identityFailures = 0, primaryFailures = 0, sharedFailures = 0, optionFailures = 0;
		D3D11_SHARED_RESOURCE_TIER tier = D3D11_SHARED_RESOURCE_TIER_1;
		UINT AddRef() noexcept override { return identity.AddRef(); }
		UINT Release() noexcept override { return identity.Release(); }
		HRESULT QueryInterface(int id, void** result) noexcept override
		{
			++identityQueries;
			if (identityFailures) {
				--identityFailures;
				*result = nullptr;
				return E_FAIL;
			}
			return identity.QueryInterface(id, result);
		}
		HRESULT CheckFormatSupport(DXGI_FORMAT format, UINT* support) noexcept override
		{
			++primaryQueries.at(format);
			*support = primary.at(format);
			if (primaryFailures) {
				--primaryFailures;
				return E_FAIL;
			}
			return S_OK;
		}
		HRESULT CheckFeatureSupport(D3D11_FEATURE feature, void* data, UINT size) noexcept override
		{
			if (feature == D3D11_FEATURE_D3D11_OPTIONS5 && size == sizeof(D3D11_FEATURE_DATA_D3D11_OPTIONS5)) {
				++optionQueries;
				static_cast<D3D11_FEATURE_DATA_D3D11_OPTIONS5*>(data)->SharedResourceTier = tier;
				if (optionFailures) {
					--optionFailures;
					return E_FAIL;
				}
				return S_OK;
			}
			if (feature == D3D11_FEATURE_FORMAT_SUPPORT2 && size == sizeof(D3D11_FEATURE_DATA_FORMAT_SUPPORT2)) {
				auto& support = *static_cast<D3D11_FEATURE_DATA_FORMAT_SUPPORT2*>(data);
				++sharedQueries.at(support.InFormat);
				support.OutFormatSupport2 = shared.at(support.InFormat);
				if (sharedFailures) {
					--sharedFailures;
					return E_FAIL;
				}
				return S_OK;
			}
			return E_FAIL;
		}
		UINT QueryCount() const
		{
			UINT count = optionQueries;
			for (std::size_t i = 0; i < primaryQueries.size(); ++i)
				count += primaryQueries[i] + sharedQueries[i];
			return count;
		}
	};

	using NeuralRendering::DeviceCapabilities;
	struct Texture
	{
		struct Description
		{
			DXGI_FORMAT Format;
		} desc;
	};
	struct Resources
	{
		Texture color{ DXGI_FORMAT_R16G16B16A16_FLOAT }, output{ DXGI_FORMAT_R16G16B16A16_FLOAT }, motionVectors{ DXGI_FORMAT_R32G32_FLOAT };
	};

	const char* ValidateCapabilities(DeviceCapabilities& deviceCapabilities_, Device& device, Resources resources, bool hasControlMask)
	{
		const struct
		{
			ID3D11Device* device;
		} a_args{ &device };
		const auto& a_resources = resources;
		const Texture::Description depthViewDesc{ DXGI_FORMAT_R24_UNORM_X8_TYPELESS };
		const auto fail = [](const char* message) { return message; };
#include "neural_capability_validation_under_test.h"
		return nullptr;
	}

	void WarmValidation()
	{
		DeviceIdentity owner;
		Device device(owner);
		DeviceCapabilities capabilities;
		Require(!ValidateCapabilities(capabilities, device, {}, false), "Cold production capability validation must pass");
		Require(device.QueryCount() == 8, "A distinct depth format needs eight cold queries; color/output reuse raw bits");
		for (UINT i = 0; i < 16; ++i)
			Require(!ValidateCapabilities(capabilities, device, {}, false), "Warm production validation must pass");
		Require(device.QueryCount() == 8 && device.identityQueries == 1, "Warm admission must issue no capability or identity queries");
		Require(!ValidateCapabilities(capabilities, device, {}, true), "Adding a control mask must remain valid");
		Require(device.QueryCount() == 10, "First control mask needs only its two new format queries");
		Require(!ValidateCapabilities(capabilities, device, {}, true) && device.QueryCount() == 10, "Warm mask must reuse both results");
		Resources changed;
		changed.color.desc.Format = changed.output.desc.Format = static_cast<DXGI_FORMAT>(11);
		device.primary[11] = D3D11_FORMAT_SUPPORT_TEXTURE2D;
		Require(ValidateCapabilities(capabilities, device, changed, false), "Warm device must still validate a different resource format");
	}

	void RequiredMasksAndUnsupportedResults()
	{
		DeviceIdentity owner;
		Device device(owner);
		device.primary[DXGI_FORMAT_R32_FLOAT] = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
		device.shared[DXGI_FORMAT_R32_FLOAT] = 0;
		device.tier = D3D11_SHARED_RESOURCE_TIER_0;
		DeviceCapabilities capabilities;
		capabilities.SetDevice(&device);
		Require(capabilities.SupportsFormat(DXGI_FORMAT_R32_FLOAT, D3D11_FORMAT_SUPPORT_TEXTURE2D), "Supported subset must pass");
		Require(!capabilities.SupportsFormat(DXGI_FORMAT_R32_FLOAT, kAllSupport), "A stronger request must not reuse a prior boolean admission");
		Require(capabilities.SupportsFormat(DXGI_FORMAT_R32_FLOAT, device.primary[DXGI_FORMAT_R32_FLOAT]), "Raw supported mask remains reusable");
		Require(device.primaryQueries[DXGI_FORMAT_R32_FLOAT] == 1, "Required mask changes must reuse one raw query");
		Require(!capabilities.SupportsSharedFormat(DXGI_FORMAT_R32_FLOAT) && !capabilities.SupportsSharedFormat(DXGI_FORMAT_R32_FLOAT), "Successful unsupported shared results must remain false");
		Require(!capabilities.SupportsSharedResources() && !capabilities.SupportsSharedResources(), "Successful unsupported tier must remain false");
		Require(device.sharedQueries[DXGI_FORMAT_R32_FLOAT] == 1 && device.optionQueries == 1, "Successful unsupported values are immutable too");
	}

	void FailedQueriesRetry()
	{
		DeviceIdentity owner;
		Device device(owner);
		device.primaryFailures = device.sharedFailures = device.optionFailures = 1;
		DeviceCapabilities capabilities;
		capabilities.SetDevice(&device);
		Require(!capabilities.SupportsFormat(DXGI_FORMAT_R32_FLOAT, kAllSupport), "Failed primary query must fail admission");
		Require(!capabilities.SupportsSharedFormat(DXGI_FORMAT_R32_FLOAT), "Failed extended query must fail admission");
		Require(!capabilities.SupportsSharedResources(), "Failed options query must fail admission");
		for (UINT i = 0; i < 3; ++i) {
			Require(capabilities.SupportsFormat(DXGI_FORMAT_R32_FLOAT, kAllSupport), "Primary error must be retried");
			Require(capabilities.SupportsSharedFormat(DXGI_FORMAT_R32_FLOAT), "Extended error must be retried independently");
			Require(capabilities.SupportsSharedResources(), "Options error must be retried");
		}
		Require(device.primaryQueries[DXGI_FORMAT_R32_FLOAT] == 2 && device.sharedQueries[DXGI_FORMAT_R32_FLOAT] == 2 && device.optionQueries == 2,
			"Only failed capability queries should repeat");
	}

	void IdentityAndDeviceChanges()
	{
		DeviceIdentity firstOwner, secondOwner;
		Device first(firstOwner), alias(firstOwner), second(secondOwner);
		DeviceCapabilities capabilities;
		capabilities.SetDevice(&first);
		Require(capabilities.SupportsFormat(DXGI_FORMAT_R32_FLOAT, kAllSupport) && capabilities.SupportsSharedResources(), "First device must query capabilities");
		capabilities.SetDevice(&alias);
		Require(capabilities.SupportsFormat(DXGI_FORMAT_R32_FLOAT, kAllSupport) && capabilities.SupportsSharedResources(), "Aliases must share immutable capabilities");
		Require(alias.QueryCount() == 0 && alias.identityQueries == 1, "Canonical identity must allow alias reuse");
		second.primary[DXGI_FORMAT_R32_FLOAT] = 0;
		second.tier = D3D11_SHARED_RESOURCE_TIER_0;
		capabilities.SetDevice(&second);
		Require(!capabilities.SupportsFormat(DXGI_FORMAT_R32_FLOAT, kAllSupport) && !capabilities.SupportsSharedResources(), "Another device must not inherit support");
		Require(firstOwner.references == 1 && secondOwner.references == 3, "Cache must release old device and retain both new interfaces");
		capabilities.SetDevice(&first);
		Require(capabilities.SupportsFormat(DXGI_FORMAT_R32_FLOAT, kAllSupport), "Returning device must be queried afresh");
		Require(first.primaryQueries[DXGI_FORMAT_R32_FLOAT] == 2, "Only one canonical device may remain cached");
		capabilities.SetDevice(nullptr);
		Require(firstOwner.references == 1 && !capabilities.SupportsSharedResources() && !capabilities.SupportsFormat(DXGI_FORMAT_R32_FLOAT, kAllSupport), "Null device must release and disable cache");
	}

	void LifetimeAndAddressReuse()
	{
		DeviceIdentity oldOwner, newOwner;
		alignas(Device) std::byte storage[sizeof(Device)];
		auto* first = std::construct_at(reinterpret_cast<Device*>(storage), oldOwner);
		DeviceCapabilities capabilities;
		capabilities.SetDevice(first);
		Require(capabilities.SupportsFormat(DXGI_FORMAT_R32_FLOAT, kAllSupport), "First incarnation must query format");
		first->Release();
		Require(!oldOwner.retired && oldOwner.references == 2, "External release cannot retire a cached device or reuse its address");
		capabilities.Reset();
		Require(oldOwner.retired, "Reset must release all device ownership");
		std::destroy_at(first);
		auto* reused = std::construct_at(reinterpret_cast<Device*>(storage), newOwner);
		reused->primary[DXGI_FORMAT_R32_FLOAT] = 0;
		capabilities.SetDevice(reused);
		Require(!capabilities.SupportsFormat(DXGI_FORMAT_R32_FLOAT, kAllSupport), "Recycled interface address cannot inherit old bits");
		Require(reused->primaryQueries[DXGI_FORMAT_R32_FLOAT] == 1 && reused->identityQueries == 1, "Recycled address requires new identity and capability queries");
		capabilities.Reset();
		reused->Release();
		std::destroy_at(reused);
	}

	void UnresolvedIdentityAndBoundedStorage()
	{
		DeviceIdentity owner;
		Device device(owner);
		DeviceCapabilities capabilities;
		device.identityFailures = 1;
		capabilities.SetDevice(&device);
		for (UINT i = 0; i < 2; ++i)
			Require(capabilities.SupportsFormat(DXGI_FORMAT_R32_FLOAT, kAllSupport) && capabilities.SupportsSharedResources(), "Unresolved identity must preserve direct-query behavior");
		Require(device.primaryQueries[DXGI_FORMAT_R32_FLOAT] == 2 && device.optionQueries == 2, "Unresolved identity must not authorize caching");
		capabilities.SetDevice(&device);
		for (UINT i = 0; i < 2; ++i)
			Require(capabilities.SupportsFormat(DXGI_FORMAT_R32_FLOAT, kAllSupport) && capabilities.SupportsSharedResources(), "Later identity query must recover caching");
		Require(device.identityQueries == 2 && device.primaryQueries[DXGI_FORMAT_R32_FLOAT] == 3 && device.optionQueries == 3, "Identity failure must retry on next admission");
		capabilities.Reset();
		capabilities.SetDevice(&device);
		device.primaryFailures = 16;
		for (UINT format = 1; format <= 16; ++format)
			Require(!capabilities.SupportsFormat(static_cast<DXGI_FORMAT>(format), kAllSupport), "Failed queries must not reserve cache entries");
		for (UINT format = 1; format <= 16; ++format) {
			const auto value = static_cast<DXGI_FORMAT>(format);
			Require(capabilities.SupportsFormat(value, kAllSupport) && capabilities.SupportsFormat(value, kAllSupport), "Cache must retain successful results after failures");
			Require(device.primaryQueries[format] == 2, "Failed entries must be retried and successfully cached");
		}
		for (UINT i = 0; i < 3; ++i)
			Require(capabilities.SupportsFormat(static_cast<DXGI_FORMAT>(17), kAllSupport), "Full cache must preserve uncached capability answers");
		Require(device.primaryQueries[17] == 3, "Storage must remain bounded with an uncached fallback");
		Require(capabilities.SupportsFormat(static_cast<DXGI_FORMAT>(1), kAllSupport) && device.primaryQueries[1] == 2, "Overflow cannot evict common formats");
		const auto beforeUnknown = device.QueryCount();
		Require(!capabilities.SupportsFormat(DXGI_FORMAT_UNKNOWN, 0) && !capabilities.SupportsSharedFormat(DXGI_FORMAT_UNKNOWN), "Unknown format must be rejected");
		Require(device.QueryCount() == beforeUnknown, "Unknown format must never query the device");
	}
}

int main()
{
	try {
		WarmValidation();
		RequiredMasksAndUnsupportedResults();
		FailedQueriesRetry();
		IdentityAndDeviceChanges();
		LifetimeAndAddressReuse();
		UnresolvedIdentityAndBoundedStorage();
		std::puts("NR device capabilities: production admission, raw masks, retry, identity, lifetime, bounded storage passed");
		return 0;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
