#include "NvidiaApi.h"

namespace
{
#include <nvapi_interface.h>
}

namespace Util::NvidiaApi
{
	void* ResolveInterface(QueryInterface query, std::string_view name)
	{
		if (query)
			for (const auto& entry : nvapi_interface_table)
				if (entry.func == name)
					return query(entry.id);
		return nullptr;
	}
}
