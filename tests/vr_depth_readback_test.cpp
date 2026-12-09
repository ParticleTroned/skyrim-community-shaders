#include "Features/VRDepthCullingTemporalPolicy.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <type_traits>
#include <utility>

using HRESULT = std::int32_t;
constexpr HRESULT S_OK = 0, E_POINTER = static_cast<HRESULT>(0x80004003u), E_INVALIDARG = static_cast<HRESULT>(0x80070057u);
constexpr HRESULT kDeviceRemoved = static_cast<HRESULT>(0x887A0005u);
constexpr bool SUCCEEDED(HRESULT a_result) { return a_result >= 0; }
constexpr bool FAILED(HRESULT a_result) { return a_result < 0; }
constexpr unsigned D3D11_MAP_READ = 1;
using VRDepthCullingTemporalPolicy::kMaximumObjects;

void Require(bool a_condition, const char* a_message)
{
	if (!a_condition)
		throw std::runtime_error(a_message);
}

struct ID3D11Resource
{};
struct D3D11_MAPPED_SUBRESOURCE
{
	void* pData = nullptr;
};
namespace SKSE::stl
{
	template <class Callback>
	struct scope_exit
	{
		Callback callback;
		explicit scope_exit(Callback a_callback) : callback(std::move(a_callback)) {}
		~scope_exit() { callback(); }
	};
}
namespace REL
{
	template <std::size_t N>
	struct Pattern
	{
		char bytes[N];
		constexpr Pattern(const char (&a_bytes)[N]) { std::copy_n(a_bytes, N, bytes); }
	};
	template <Pattern Value>
	constexpr auto make_pattern()
	{
		return Value;
	}
	bool recognized = false, helperRecognized = false;
	unsigned verifications = 0;
	template <std::size_t N>
	bool verify_code(std::uintptr_t a_address, Pattern<N> a_pattern)
	{
		++verifications;
		if (a_address == 0x13562A6) {
			Require(std::strcmp(a_pattern.bytes, "E8 05 AF A6 FF") == 0, "Unexpected native call signature");
			return recognized;
		}
		Require(a_address == 0xDC11B0 && std::strcmp(a_pattern.bytes, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57") == 0,
			"Unexpected native helper signature");
		return helperRecognized;
	}
	struct Offset
	{
		std::uintptr_t value;
		explicit Offset(std::uintptr_t a_value) : value(a_value) {}
		std::uintptr_t address() const { return value; }
	};
	template <class T>
	struct Relocation
	{};
}
namespace stl
{
	unsigned installations = 0;
	template <class T>
	void write_thunk_call(std::uintptr_t a_address)
	{
		Require(a_address == 0x13562A6, "Unexpected native patch address");
		++installations;
	}
}
namespace logger
{
	unsigned errors = 0, installationErrors = 0;
	void error(const char*) { ++installationErrors; }
	void error(const char*, std::uint32_t, std::uint32_t) { ++errors; }
}
namespace globals::d3d
{
	struct Context
	{
		HRESULT result = S_OK;
		void* data = nullptr;
		unsigned maps = 0, unmaps = 0;
		HRESULT Map(ID3D11Resource*, unsigned a_subresource, unsigned a_type, unsigned a_flags, D3D11_MAPPED_SUBRESOURCE* a_mapped)
		{
			Require(a_subresource == 0 && a_type == D3D11_MAP_READ && a_flags == 0, "Native Map contract changed");
			++maps;
			a_mapped->pData = data;
			return result;
		}
		void Unmap(ID3D11Resource*, unsigned) { ++unmaps; }
	} testContext;
	Context* context = &testContext;
	struct Device
	{
		unsigned queries = 0;
		HRESULT GetDeviceRemovedReason()
		{
			++queries;
			return kDeviceRemoved;
		}
	} testDevice;
	Device* device = &testDevice;
}

#include "vr_depth_readback_under_test.h"

int main()
{
	using Copy = CheckedNativeDepthReadbackCopy;
	using namespace globals::d3d;
	Copy::Install();
	Require(!Copy::installed && stl::installations == 0 && logger::installationErrors == 1, "Unrecognized callsite was patched or failure swallowed");
	REL::recognized = true;
	Copy::Install();
	Require(!Copy::installed && stl::installations == 0 && logger::installationErrors == 2, "Modified helper was bypassed");
	REL::helperRecognized = true;
	Copy::Install();
	Copy::Install();
	Require(Copy::installed && stl::installations == 1 && REL::verifications == 5, "Readback guard installation was not idempotent");
	std::array<std::byte, 0x30> wrapper{};
	ID3D11Resource resource;
	ID3D11Resource* staging = &resource;
	std::uint32_t capacity = kMaximumObjects;
	std::memcpy(wrapper.data() + 0x18, &staging, sizeof(staging));
	std::memcpy(wrapper.data() + 0x28, &capacity, sizeof(capacity));
	std::array<std::uint32_t, kMaximumObjects> source{};
	for (std::uint32_t i = 0; i < source.size(); ++i)
		source[i] = i;
	std::array<std::uint32_t, kMaximumObjects + 2> destination{};
	destination.fill(0xABCD1234);
	testContext.data = source.data();
	Require(Copy::Copy(wrapper.data(), destination.data() + 1, 4, 84) == S_OK, "Valid native read failed");
	Require(std::equal(source.begin(), source.begin() + 84, destination.begin() + 1), "Readback contents changed");
	Require(destination[0] == 0xABCD1234 && destination[85] == 0xABCD1234 && testContext.unmaps == 1,
		"Readback overran its destination or did not unmap");
	Require(Copy::Copy(wrapper.data(), destination.data() + 1, 4, 0) == S_OK &&
				std::equal(source.begin(), source.end(), destination.begin() + 1),
		"Zero count lost native full-capacity behavior");
	Require(destination.front() == 0xABCD1234 && destination.back() == 0xABCD1234, "Full read crossed allocation bounds");
	testContext.result = kDeviceRemoved;
	testContext.data = reinterpret_cast<void*>(1);
	const auto unmaps = testContext.unmaps;
	Copy::thunk(nullptr, wrapper.data(), destination.data() + 1, 4, capacity);
	Require(Copy::lastResult == kDeviceRemoved && testContext.unmaps == unmaps,
		"Failed Map was accepted or unmapped");
	Require(std::all_of(destination.begin() + 1, destination.end() - 1, [](auto v) { return v == 1; }),
		"Failed readback retained occluded or stale visibility");
	Copy::thunk(nullptr, wrapper.data(), destination.data() + 1, 4, capacity);
	Require(logger::errors == 1 && testDevice.queries == 1, "Repeated failure spammed logging or device queries");
	testContext.result = S_OK;
	testContext.data = nullptr;
	Require(Copy::Copy(wrapper.data(), destination.data() + 1, 4, capacity) == E_POINTER && testContext.unmaps == unmaps + 1,
		"Successful Map with null data copied or leaked a mapping");
	context = nullptr;
	Require(Copy::Copy(wrapper.data(), destination.data() + 1, 4, 1) == E_POINTER, "Missing context accepted");
	context = &testContext;
	staging = nullptr;
	std::memcpy(wrapper.data() + 0x18, &staging, sizeof(staging));
	const auto missingStagingMaps = testContext.maps;
	Require(Copy::Copy(wrapper.data(), destination.data() + 1, 4, 1) == E_POINTER &&
				testContext.maps == missingStagingMaps && destination[1] == 1,
		"Missing staging buffer reached Map or retained stale occlusion");
	staging = &resource;
	std::memcpy(wrapper.data() + 0x18, &staging, sizeof(staging));
	const auto maps = testContext.maps;
	Require(Copy::Copy(wrapper.data(), destination.data() + 1, 4, capacity + 1) == E_INVALIDARG &&
				Copy::Copy(wrapper.data(), destination.data() + 1, 8, capacity) == E_INVALIDARG &&
				Copy::Copy(nullptr, destination.data() + 1, 4, 1) == E_INVALIDARG &&
				Copy::Copy(wrapper.data(), nullptr, 4, 1) == E_INVALIDARG && testContext.maps == maps,
		"Invalid range, stride or pointer reached Map");
	const auto beforeInvalidCapacity = destination;
	for (const auto invalidCapacity : { 0u, kMaximumObjects + 1 }) {
		std::memcpy(wrapper.data() + 0x28, &invalidCapacity, sizeof(invalidCapacity));
		Require(Copy::Copy(wrapper.data(), destination.data() + 1, 4, 1) == E_INVALIDARG &&
					testContext.maps == maps && destination == beforeInvalidCapacity,
			"Unproven capacity allowed Map or destination writes");
	}
	std::memcpy(wrapper.data() + 0x28, &capacity, sizeof(capacity));
	testContext.data = source.data();
	Copy::thunk(nullptr, wrapper.data(), destination.data() + 1, 4, capacity);
	Require(Copy::lastResult == S_OK && testDevice.queries == 1, "Successful path polled device health");
	testContext.result = kDeviceRemoved;
	Copy::thunk(nullptr, wrapper.data(), destination.data() + 1, 4, capacity);
	Require(logger::errors == 2, "A new failure transition was swallowed");
	Require(destination.front() == 0xABCD1234 && destination.back() == 0xABCD1234, "Failure fallback crossed allocation bounds");
}
