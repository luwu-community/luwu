// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details

#include "Luau/Allocator.h"

namespace Luau
{

Allocator::Allocator()
    : Allocator(PageSource())
{
}

Allocator::Allocator(const PageSource& source)
    : source(source)
    , root(newPage(sizeof(Page::data)))
    , offset(0)
{
    root->next = nullptr;
}

Allocator::Allocator(Allocator&& rhs)
    : source(rhs.source)
    , refused(rhs.refused)
    , root(rhs.root)
    , offset(rhs.offset)
{
    rhs.root = nullptr;
    rhs.offset = 0;
}

Allocator::~Allocator()
{
    Page* page = root;

    while (page)
    {
        Page* next = page->next;

        if (page->sourceSize != 0)
            source.release(source.context, page, page->sourceSize);
        else
            operator delete(page);

        page = next;
    }
}

Allocator::Page* Allocator::newPage(size_t dataSize)
{
    const size_t size = offsetof(Page, data) + dataSize;
    void* memory = source.allocate ? source.allocate(source.context, size) : nullptr;
    const size_t sourceSize = memory ? size : 0;
    if (!memory)
    {
        refused = refused || source.allocate != nullptr;
        memory = operator new(size);
    }

    Page* page = static_cast<Page*>(memory);
    page->sourceSize = sourceSize;
    return page;
}

void* Allocator::allocate(size_t size)
{
    constexpr size_t align = alignof(void*) > alignof(double) ? alignof(void*) : alignof(double);

    if (root)
    {
        uintptr_t data = reinterpret_cast<uintptr_t>(root->data);
        uintptr_t result = (data + offset + align - 1) & ~(align - 1);
        if (result + size <= data + sizeof(root->data))
        {
            offset = result - data + size;
            return reinterpret_cast<void*>(result);
        }
    }

    // allocate new page
    size_t pageSize = size > sizeof(root->data) ? size : sizeof(root->data);
    Page* page = newPage(pageSize);

    page->next = root;

    root = page;
    offset = size;

    return page->data;
}

} // namespace Luau
