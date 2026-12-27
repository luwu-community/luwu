// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Bytecode.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Luwu class reflection (rfcs/classes): the words of `member:is(...)` that the VM and Analysis both check

namespace Luau
{

static const uint32_t kClassMemberStatic = LBC_CLASSMEMBER_OWN | LBC_CLASSMEMBER_CLASSES;
static const uint32_t kClassMemberShared = kClassMemberStatic | LBC_CLASSMEMBER_OBJECTS;

// The words an `inherit(...)` pattern can list. The canonical pattern has this order: `inherit(own & classes & objects & traits & tags)`.
static const struct
{
    uint32_t bit;
    const char* word;
} kClassMemberPlacementWords[] = {
    {LBC_CLASSMEMBER_OWN, "own"},
    {LBC_CLASSMEMBER_CLASSES, "classes"},
    {LBC_CLASSMEMBER_OBJECTS, "objects"},
    {LBC_CLASSMEMBER_TRAITS, "traits"},
    {LBC_CLASSMEMBER_TAGS, "tags"},
};

// Luwu Tags (rfcs/tags.md): the placement that reflection reports for the bits `placement`. A tag reads a member as an
// object does, so `tags` is only named for a member that no object reads. That keeps a trait's `shared` member `shared`.
static inline uint32_t classMemberReportedPlacement(uint32_t placement)
{
    if (placement & LBC_CLASSMEMBER_OBJECTS)
        return placement & ~LBC_CLASSMEMBER_TAGS;
    return placement;
}

// The placement bits that `text` names: `own`, `static`, `shared`, or a canonical `inherit(...)` pattern. 0 for other text.
static inline uint32_t parseClassMemberPlacement(const char* text)
{
    if (strcmp(text, "own") == 0)
        return LBC_CLASSMEMBER_OWN;
    if (strcmp(text, "static") == 0)
        return kClassMemberStatic;
    if (strcmp(text, "shared") == 0)
        return kClassMemberShared;

    const size_t prefix = strlen("inherit(");
    if (strncmp(text, "inherit(", prefix) != 0)
        return 0;

    const char* rest = text + prefix;
    uint32_t placement = 0;
    for (const auto& word : kClassMemberPlacementWords)
    {
        const char* start = rest;
        if (placement != 0)
        {
            if (strncmp(start, " & ", 3) != 0)
                break;
            start += 3;
        }

        size_t length = strlen(word.word);
        if (strncmp(start, word.word, length) != 0)
            continue;

        placement |= word.bit;
        rest = start + length;
    }
    return strcmp(rest, ")") == 0 ? classMemberReportedPlacement(placement) : 0;
}

// The placement bits `placement` stands for in a class. Both `own` and `classes` place a member on the class value there.
static inline uint32_t classMemberPlacementInClass(uint32_t placement)
{
    return (placement & kClassMemberStatic) ? placement | kClassMemberStatic : placement;
}

// Whether no member can be both `a` and `b`, two words of member:is
static inline bool classMemberWordsContradict(const char* a, const char* b)
{
    static const char* const kContradictions[][2] = {
        {"public", "private"},
        {"field", "function"},
        {"variant", "associated"},
        // only a field is described as const, and a nested declaration is a field
        {"function", "const"},
        {"function", "nested"},
        {"function", "variant"},
        {"function", "associated"},
    };
    for (const auto& pair : kContradictions)
    {
        if ((strcmp(a, pair[0]) == 0 && strcmp(b, pair[1]) == 0) || (strcmp(a, pair[1]) == 0 && strcmp(b, pair[0]) == 0))
            return true;
    }

    uint32_t placementa = parseClassMemberPlacement(a);
    uint32_t placementb = parseClassMemberPlacement(b);
    // `own` and `static` differ in a trait but a member of a class is both
    if (placementa && placementb)
        return classMemberPlacementInClass(placementa) != classMemberPlacementInClass(placementb);

    // a variant is always an `own` member of its trait
    return (placementa && placementa != LBC_CLASSMEMBER_OWN && strcmp(b, "variant") == 0) ||
           (placementb && placementb != LBC_CLASSMEMBER_OWN && strcmp(a, "variant") == 0);
}

} // namespace Luau
