#include "Utils/RetiredShader.h"
#include "Utils/ShaderAllocation.h"
#include "Utils/SharedShaderBlob.h"

#include <array>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

namespace
{
	void Require(bool a_condition)
	{
		if (!a_condition)
			throw std::runtime_error("Shared shader lifetime invariant failed");
	}

	void CheckBlobSharing()
	{
		constexpr std::array<unsigned char, 5> payload{ 0, 0x80, 0xff, 17, 0 };
		winrt::com_ptr<ID3DBlob> native;
		Require(SUCCEEDED(D3DCreateBlob(payload.size(), native.put())));
		std::memcpy(native->GetBufferPointer(), payload.data(), payload.size());
		auto shared = Util::SharedShaderBlob::Copy(*native.get());
		std::memset(native->GetBufferPointer(), 0, payload.size());
		native = nullptr;
		Require(std::memcmp(shared->GetBufferPointer(), payload.data(), payload.size()) == 0);
		Require(shared->QueryInterface(__uuidof(ID3DBlob), nullptr) == E_POINTER);
		void* unsupported = shared.get();
		Require(shared->QueryInterface(GUID_NULL, &unsupported) == E_NOINTERFACE && unsupported == nullptr);
		winrt::com_ptr<ID3DBlob> queried;
		Require(SUCCEEDED(shared->QueryInterface(__uuidof(ID3DBlob), queried.put_void())));
		queried = nullptr;

		std::atomic_bool correct{ true };
		std::vector<std::jthread> readers;
		for (unsigned i = 0; i < 8; ++i) {
			readers.emplace_back([held = shared, &correct, payload] {
				for (unsigned iteration = 0; iteration < 10000; ++iteration) {
					auto copy = held;
					if (copy->GetBufferSize() != payload.size() ||
						std::memcmp(copy->GetBufferPointer(), payload.data(), payload.size()) != 0)
						correct.store(false, std::memory_order_relaxed);
				}
			});
		}
		// Removing a cache owner must not invalidate bytecode already borrowed by workers.
		shared = nullptr;
		readers.clear();
		Require(correct.load());
	}

	struct Driver
	{
		unsigned releases = 0;
		void Release() { ++releases; }
	};
	struct Wrapper
	{
		Driver* shader = nullptr;
		unsigned* destructions = nullptr;
		~Wrapper() { ++*destructions; }
	};

	void CheckRetirement()
	{
		Driver driver;
		unsigned destructions = 0;
		using Owner = Util::ShaderAllocation::TrailingBytesOwner<Wrapper>;
		std::vector<Util::RetiredShader<Owner>> retired;
		for (unsigned i = 0; i < 64; ++i) {
			auto wrapper = Util::ShaderAllocation::MakeWithTrailingBytes<Wrapper>(16);
			wrapper->shader = &driver;
			wrapper->destructions = &destructions;
			auto* borrowed = wrapper.get();
			retired.emplace_back(std::move(wrapper));
			Require(!wrapper && borrowed->shader == &driver && driver.releases == 0);
		}
		Require(destructions == 0);
		decltype(retired) renderBoundary;
		renderBoundary.swap(retired);
		Require(retired.empty() && driver.releases == 0);
		renderBoundary.clear();
		Require(driver.releases == 64 && destructions == 64);
	}
}

int main()
{
	CheckBlobSharing();
	CheckRetirement();
	std::cout << "Shared bytecode and shader retirement checks passed\n";
}
