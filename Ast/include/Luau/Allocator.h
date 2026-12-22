// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/Location.h"
#include "Luau/DenseHash.h"
#include "Luau/Common.h"

#include <vector>

namespace Luau
{

// Luwu: where an Allocator gets its pages, for an embedder that limits or counts memory. `allocate` returns NULL when it
// can't give the memory. Neither function may throw, because the parser calls them.
struct PageSource
{
    void* context = nullptr;
    void* (*allocate)(void* context, size_t size) = nullptr;
    void (*release)(void* context, void* page, size_t size) = nullptr;
};

class Allocator
{
public:
    Allocator();
    explicit Allocator(const PageSource& source);
    Allocator(Allocator&&);

    Allocator& operator=(Allocator&&) = delete;

    ~Allocator();

    void* allocate(size_t size);

    // Luwu: whether the source has refused a page. `allocate` still returns memory then, from operator new, so the code
    // using it can finish or stop cleanly. The owner should stop and raise an error.
    bool failed() const
    {
        return refused;
    }
    void clearFailure()
    {
        refused = false;
    }

    template<typename T, typename... Args>
    T* alloc(Args&&... args)
    {
        static_assert(std::is_trivially_destructible<T>::value, "Objects allocated with this allocator will never have their destructors run!");

        T* t = static_cast<T*>(allocate(sizeof(T)));
        new (t) T(std::forward<Args>(args)...);
        return t;
    }

private:
    struct Page
    {
        Page* next;
        // Luwu: the page's size when it came from `source`, or 0 when it came from operator new
        size_t sourceSize;

        alignas(8) char data[8192];
    };

    Page* newPage(size_t dataSize);

    PageSource source;
    bool refused = false;
    Page* root;
    size_t offset;
};

} // namespace Luau
