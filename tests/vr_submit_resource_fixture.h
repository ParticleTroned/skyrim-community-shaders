#pragma once

#include <cstdint>
#include <stdexcept>
#include <utility>

inline void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

// Stack storage keeps a rejected owner's reference count inspectable after release.
struct ID3D11Resource
{
	unsigned references = 1;
	unsigned acquisitions = 0;
	unsigned releases = 0;
	void AddRef()
	{
		Require(references != 0, "Retained an already released texture");
		++references;
		++acquisitions;
	}
	void Release()
	{
		Require(references != 0, "Released an unowned texture");
		--references;
		++releases;
	}
};

namespace winrt
{
	template <class T>
	class com_ptr
	{
	public:
		com_ptr() = default;
		com_ptr(const com_ptr& other) { copy_from(other.value_); }
		com_ptr(com_ptr&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
		~com_ptr() { clear(); }
		com_ptr& operator=(const com_ptr& other)
		{
			copy_from(other.value_);
			return *this;
		}
		com_ptr& operator=(com_ptr&& other) noexcept
		{
			if (this != &other) {
				clear();
				value_ = std::exchange(other.value_, nullptr);
			}
			return *this;
		}
		com_ptr& operator=(std::nullptr_t)
		{
			clear();
			return *this;
		}
		void copy_from(T* input)
		{
			if (input)
				input->AddRef();
			clear();
			value_ = input;
		}
		[[nodiscard]] T* get() const { return value_; }
		[[nodiscard]] T* operator->() const { return value_; }
		explicit operator bool() const { return value_ != nullptr; }
		T** put() { clear(); return &value_; }

	private:
		void clear()
		{
			if (auto* previous = std::exchange(value_, nullptr))
				previous->Release();
		}
		T* value_ = nullptr;
	};
}

using UINT = unsigned;
struct D3D11_BOX
{
	UINT left = 0, top = 0, front = 0, right = 0, bottom = 0, back = 0;
};
struct D3D11_TEXTURE2D_DESC
{
	uint32_t Width = 0, Height = 0, MipLevels = 1, ArraySize = 1, Format = 28;
	struct { uint32_t Count = 1, Quality = 0; } SampleDesc{};
};
struct ID3D11Texture2D : ID3D11Resource
{
	D3D11_TEXTURE2D_DESC desc;
	void GetDesc(D3D11_TEXTURE2D_DESC* result) const { *result = desc; }
	long QueryInterface(ID3D11Texture2D** result)
	{
		*result = this;
		AddRef();
		return 0;
	}
};
struct ID3D11UnorderedAccessView : ID3D11Resource
{
	ID3D11Texture2D* texture = nullptr;
	void GetResource(ID3D11Resource** output) const
	{
		*output = texture;
		if (texture) texture->AddRef();
	}
};
using ID3D11ShaderResourceView = ID3D11UnorderedAccessView;
struct Texture2D
{
	winrt::com_ptr<ID3D11Texture2D> resource;
	winrt::com_ptr<ID3D11UnorderedAccessView> uav;
	D3D11_TEXTURE2D_DESC desc;
};
