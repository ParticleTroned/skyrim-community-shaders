#pragma once

#include <cstddef>

namespace Util
{
	/** Copy an exclusively owned mapping into non-overlapping CPU memory; zero bytes permits null pointers. */
	void CopyFromMappedBuffer(void* destination, const void* source, std::size_t bytes);
}
