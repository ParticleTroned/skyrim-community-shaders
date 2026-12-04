#include "Utils/SharedShaderBlob.h"

#include <array>
#include <cstring>
#include <iostream>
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

	void CheckRetainedPayload()
	{
		const std::vector<char> payload{ 0, 17, 42, 0 };
		auto bytes = std::make_shared<const std::vector<char>>(payload);
		const auto* original = bytes->data();
		std::weak_ptr<const std::vector<char>> lifetime = bytes;
		auto first = Util::SharedShaderBlob::Share(bytes);
		auto second = Util::SharedShaderBlob::Share(std::move(bytes));
		Require(!Util::SharedShaderBlob::Share(nullptr));
		Require(first->GetBufferPointer() == original && second->GetBufferPointer() == original);
		first = nullptr;
		std::atomic_bool correct{ true };
		std::vector<std::jthread> readers;
		for (unsigned i = 0; i < 8; ++i) {
			readers.emplace_back([held = second, &correct, payload, original] {
				for (unsigned iteration = 0; iteration < 10000; ++iteration) {
					auto copy = held;
					if (copy->GetBufferPointer() != original || copy->GetBufferSize() != payload.size() ||
						std::memcmp(copy->GetBufferPointer(), payload.data(), payload.size()) != 0)
						correct.store(false, std::memory_order_relaxed);
				}
			});
		}
		second = nullptr;
		readers.clear();
		Require(correct.load() && lifetime.expired());
	}

}

int main()
{
	CheckBlobSharing();
	CheckRetainedPayload();
	std::cout << "Shared bytecode ownership checks passed\n";
}
