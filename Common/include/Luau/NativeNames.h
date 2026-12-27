// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <stddef.h>
#include <string.h>

// Luwu Native Classes (rfcs/classes/native-classes-and-traits.md): the names an embedder's class or trait takes, which the VM checks when it
// builds one and the checker checks in a declaration's `__type`. `typeof` of its objects is its namespace, `.` and its
// name. The VM builds as C++11, so this header takes pointers and lengths.

namespace Luau
{

// The words a class name can't be, as in Luwu source
inline bool isNativeReservedWord(const char* name, size_t length)
{
    static const char* const kReservedWords[] = {
        "and", "break", "do", "else", "elseif", "end", "false", "for", "function", "if", "in",
        "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while",
    };

    for (const char* word : kReservedWords)
    {
        if (strlen(word) == length && memcmp(word, name, length) == 0)
            return true;
    }
    return false;
}

// Whether `name` is an identifier that isn't a reserved word
inline bool isValidNativeClassName(const char* name, size_t length)
{
    if (length == 0)
        return false;

    bool startsword = (name[0] >= 'a' && name[0] <= 'z') || (name[0] >= 'A' && name[0] <= 'Z') || name[0] == '_';
    if (!startsword)
        return false;

    for (size_t i = 0; i < length; i++)
    {
        char c = name[i];
        bool wordchar = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        if (!wordchar)
            return false;
    }

    return !isNativeReservedWord(name, length);
}

// Whether `ns` is a require-by-string path: an optional `@` first, then non-empty `/`-separated components of ASCII
// letters, digits, `_`, `-` and `.`
inline bool isValidNativeNamespace(const char* ns, size_t length)
{
    size_t start = length > 0 && ns[0] == '@' ? 1 : 0;
    bool componentempty = true;

    for (size_t i = start; i < length; i++)
    {
        char c = ns[i];
        if (c == '/')
        {
            if (componentempty)
                return false;
            componentempty = true;
            continue;
        }

        bool pathchar = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!pathchar)
            return false;
        componentempty = false;
    }

    return !componentempty;
}

// Whether `typeName` is what `typeof` gives for an object of a native class: a valid namespace, `.` and a valid class
// name. Sets `nameStart` to where the class name starts.
inline bool isValidNativeTypeName(const char* typeName, size_t length, size_t& nameStart)
{
    size_t dot = length;
    while (dot > 0 && typeName[dot - 1] != '.')
        dot--;
    if (dot < 2)
        return false;

    nameStart = dot;
    return isValidNativeNamespace(typeName, dot - 1) && isValidNativeClassName(typeName + dot, length - dot);
}

} // namespace Luau
