// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <stddef.h>

namespace Luau
{

// The size of the system's memory pages in bytes, a power of two
size_t getPageSize();

// `size` rounded up to whole pages
size_t alignToPageSize(size_t size);

} // namespace Luau
