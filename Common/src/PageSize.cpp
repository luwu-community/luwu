// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/PageSize.h"

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace Luau
{

size_t getPageSize()
{
#if defined(_WIN32)
    return 4096;
#elif defined(__FreeBSD__) && !(_POSIX_C_SOURCE >= 200112L)
    static const size_t size = getpagesize();
    return size;
#else
    static const size_t size = sysconf(_SC_PAGESIZE);
    return size;
#endif
}

size_t alignToPageSize(size_t size)
{
    size_t page = getPageSize();
    return (size + page - 1) & ~(page - 1);
}

} // namespace Luau
