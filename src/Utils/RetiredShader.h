#pragma once

#include <utility>

namespace Util
{
	/// Retains wrapper storage and its driver reference until a render boundary.
	template <class Owner>
	struct RetiredShader
	{
		explicit RetiredShader(Owner&& a_wrapper) noexcept : wrapper(std::move(a_wrapper)) {}
		RetiredShader(RetiredShader&&) noexcept = default;
		RetiredShader& operator=(RetiredShader&&) = delete;
		~RetiredShader()
		{
			if (wrapper && wrapper->shader)
				wrapper->shader->Release();
		}
		Owner wrapper;
	};
}
