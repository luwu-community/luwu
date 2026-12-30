// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

// What Parser.cpp and ParseDeclaration.cpp share

#include "Luau/Parser.h"

#include <unordered_set>

namespace Luau
{

// Luwu Classes (rfcs/classes): `class` is a contextual keyword, so with the classes flags off a
// class declaration parses as a nonsense expression statement and reports something about assignments
// (upstream: "Incomplete statement: expected assignment or a function call").
// Users have read that as "my Luwu build is broken", so say what is actually wrong.
inline const LuwuFeature kClassesFeature{"classes", /* plural= */ true, "LuwuClasses"};

// Luwu Nested Declarations (rfcs/nested-declarations.md): types, classes and traits declared in class and trait bodies,
// type entries in table types and dotted type declarations
inline const LuwuFeature kNestedDeclarationsFeature{"nested declarations", /* plural= */ true, "DebugLuwuNestedDeclarations"};

// Luwu Declare Statements (rfcs/declare-statements.md): a declaration has no implementation to take a default from, so
// its defaults (class fields, primary constructor and function parameters) are written as types.
inline const char* const kDeclaredDefaultIsATypeError = "In a declaration, a default is written as its type: 'name = T'";

// Luwu Traits (rfcs/classes/traits.md): the contextual keywords of classes and traits, which can't name a trait
inline const std::unordered_set<std::string> CLASS_AND_TRAIT_KEYWORDS{
    "class",
    "trait",
    "public",
    "private",
    "const",
    "extends",
    "implements",
    "needs",
    "expect",
    "final",
    "shared",
    "static",
    "own",
    "scoped",
    "inherit",
};

template<typename T>
TempVector<T>::TempVector(std::vector<T>& storage)
    : storage(storage)
    , offset(storage.size())
    , size_(0)
{
}

template<typename T>
TempVector<T>::~TempVector()
{
    LUAU_ASSERT(storage.size() == offset + size_);
    storage.erase(storage.begin() + offset, storage.end());
}

template<typename T>
const T& TempVector<T>::operator[](size_t index) const
{
    LUAU_ASSERT(index < size_);
    return storage[offset + index];
}

template<typename T>
const T& TempVector<T>::front() const
{
    LUAU_ASSERT(size_ > 0);
    return storage[offset];
}

template<typename T>
const T& TempVector<T>::back() const
{
    LUAU_ASSERT(size_ > 0);
    return storage.back();
}

template<typename T>
bool TempVector<T>::empty() const
{
    return size_ == 0;
}

template<typename T>
size_t TempVector<T>::size() const
{
    return size_;
}

template<typename T>
void TempVector<T>::push_back(const T& item)
{
    LUAU_ASSERT(storage.size() == offset + size_);
    storage.push_back(item);
    size_++;
}

template<typename T>
AstArray<T> Parser::copy(const T* data, size_t size)
{
    AstArray<T> result;

    result.data = size ? static_cast<T*>(allocator.allocate(sizeof(T) * size)) : nullptr;
    result.size = size;

    // This is equivalent to std::uninitialized_copy, but without the exception guarantee
    // since our types don't have destructors
    for (size_t i = 0; i < size; ++i)
        new (result.data + i) T(data[i]);

    return result;
}

template<typename T>
AstArray<T> Parser::copy(const TempVector<T>& data)
{
    return copy(data.empty() ? nullptr : &data[0], data.size());
}

template<typename T>
AstArray<T> Parser::copy(std::initializer_list<T> data)
{
    return copy(data.size() == 0 ? nullptr : data.begin(), data.size());
}

} // namespace Luau
