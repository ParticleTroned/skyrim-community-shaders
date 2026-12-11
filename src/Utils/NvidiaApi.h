#pragma once

#include <Windows.h>
#include <nvapi.h>
#include <string_view>

namespace Util::NvidiaApi
{
	using QueryInterface = void*(__cdecl*)(unsigned int);

	/** Look up a documented entry point in the pinned SDK's shared interface table. */
	[[nodiscard]] void* ResolveInterface(QueryInterface query, std::string_view name);

	template <class T>
	T Resolve(QueryInterface query, std::string_view name)
	{
		return reinterpret_cast<T>(ResolveInterface(query, name));
	}
}
