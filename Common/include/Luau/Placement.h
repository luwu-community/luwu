// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Bytecode.h"

#include <stddef.h>
#include <stdint.h>

#include <string>

namespace Luau
{

// Luwu Traits (rfcs/classes/traits.md): the words of an `inherit(...)` pattern. Each row has the enumerator, the spelling, and
// the word's bit in a member's flags. A word says who reads the member of the class or trait that declares it. A new word
// goes here and in LBC_CLASSMEMBER_PLACEMENT.
// - `own`: the declaring class or trait value (`Animal.x`).
// - `classes`: implementing classes' values (`Cat.x`). In a class, `own` and `classes` both mean the class value.
// - `objects`: objects (`cat.x`).
// - `traits`: each trait that needs the declaring one gets a copy.
// - `tags`: Luwu Tags (rfcs/tags.md): the tags that implement the trait.
#define LUWU_PLACEMENT_WORDS(X) \
    X(Own, "own", LBC_CLASSMEMBER_OWN) \
    X(Classes, "classes", LBC_CLASSMEMBER_CLASSES) \
    X(Objects, "objects", LBC_CLASSMEMBER_OBJECTS) \
    X(Traits, "traits", LBC_CLASSMEMBER_TRAITS) \
    X(Tags, "tags", LBC_CLASSMEMBER_TAGS)

enum class PlacementWord : uint32_t
{
#define X(word, text, bit) word = (bit),
    LUWU_PLACEMENT_WORDS(X)
#undef X
};

// Every word. Printed patterns follow this list.
constexpr PlacementWord kPlacementWords[] = {
#define X(word, text, bit) PlacementWord::word,
    LUWU_PLACEMENT_WORDS(X)
#undef X
};

// Luwu Traits (rfcs/classes/traits.md): a placement modifier that is one word. Each is short for an `inherit(...)` pattern.
enum class PlacementKeyword : uint8_t
{
    None,
    // `shared`: on the class value, and read through objects too
    Shared,
    // `static`: on the class value only
    Static,
    // `own`: on the declaring value only. Classes implementing a trait don't get it.
    Own,
};

// Luwu Traits (rfcs/classes/traits.md): who reads a member of a class or trait, a set of PlacementWord. It's stored as the
// words' LBC_CLASSMEMBER_* bits to convert from a member's flags without a table. No one reads a member with an empty
// placement: the VM's `__traitinit`, or one written with an `inherit()` that has no words.
class Placement
{
public:
    constexpr Placement()
        : bits(0)
    {
    }

    constexpr Placement(PlacementWord word)
        : bits(uint32_t(word))
    {
    }

    static constexpr Placement fromMemberFlags(uint32_t flags)
    {
        return Placement(flags & LBC_CLASSMEMBER_PLACEMENT, FromBits());
    }

    // The LBC_CLASSMEMBER_* bits of the words
    constexpr uint32_t memberFlags() const
    {
        return bits;
    }

    constexpr bool empty() const
    {
        return bits == 0;
    }

    // Whether any of `readers` reads the member
    constexpr bool isPlacedOn(Placement readers) const
    {
        return (bits & readers.bits) != 0;
    }

    // Whether the member is on a class's or trait's value
    constexpr bool isOnValue() const
    {
        return (bits & LBC_CLASSMEMBER_ONVALUE) != 0;
    }

    // Whether what a class makes or a tag declaration makes reads the member: objects or tags
    constexpr bool isOnInstances() const
    {
        return (bits & (LBC_CLASSMEMBER_OBJECTS | LBC_CLASSMEMBER_TAGS)) != 0;
    }

    // Whether the member is on a class's or trait's value, and objects and tags can't read it: `static`, `own`, a class
    // method (`Self`), a function without `self`. Such a member may share its name with one that isn't on the value.
    constexpr bool isValueOnly() const
    {
        return isOnValue() && !isOnInstances();
    }

    // Whether objects or tags read the member and no class or trait value does
    constexpr bool isInstancesOnly() const
    {
        return isOnInstances() && !isOnValue();
    }

    // Whether objects read the member and no class or trait value does, like a field without a modifier
    constexpr bool isObjectsOnly() const
    {
        return isPlacedOn(PlacementWord::Objects) && !isOnValue();
    }

    // Whether nothing that implements a trait gets its member: class values, objects and tags don't read it
    constexpr bool isTraitAlone() const
    {
        return (bits & (LBC_CLASSMEMBER_CLASSES | LBC_CLASSMEMBER_OBJECTS | LBC_CLASSMEMBER_TAGS)) == 0;
    }

    // Whether the class or trait value that declares the member reads it
    constexpr bool isOnDeclaringValue(bool inTrait) const
    {
        return inTrait ? isPlacedOn(PlacementWord::Own) : isOnValue();
    }

    constexpr Placement without(Placement readers) const
    {
        return Placement(bits & ~readers.bits, FromBits());
    }

    // The words that are in both
    constexpr Placement among(Placement readers) const
    {
        return Placement(bits & readers.bits, FromBits());
    }

    // The placement as its declaration means it. In a class, `own` and `classes` are one place, and either one gives both.
    // With `objects` too, every value of the class reads the member, as with `shared`.
    constexpr Placement in(bool inTrait) const
    {
        return inTrait || !isOnValue()
                   ? *this
                   : Placement(
                         bits | LBC_CLASSMEMBER_ONVALUE |
                             (isPlacedOn(PlacementWord::Objects) ? uint32_t(LBC_CLASSMEMBER_OBJECTS | LBC_CLASSMEMBER_TAGS) : 0u),
                         FromBits()
                     );
    }

    // What a class or tag reads of the placement when it makes `instances`: `Objects` for a class and `Tags` for a tag
    constexpr Placement forClassOf(PlacementWord instances) const
    {
        return without(instances == PlacementWord::Tags ? PlacementWord::Objects : PlacementWord::Tags);
    }

    // The placement of a trait's member once a class that makes `instances` implements the trait. It's `shared` when both
    // the class and what it makes read the member.
    Placement copiedToClass(PlacementWord instances) const;

    // Where implementing classes have a trait's scoped field with this placement. It's `objects` when each object has a value.
    // When the class has one value, it's `static` or `shared`. It's `own` when they have none.
    Placement ofScopedField() const;

    constexpr Placement operator|(Placement other) const
    {
        return Placement(bits | other.bits, FromBits());
    }

    constexpr bool operator==(Placement other) const
    {
        return bits == other.bits;
    }

    constexpr bool operator!=(Placement other) const
    {
        return bits != other.bits;
    }

private:
    struct FromBits
    {
    };

    constexpr Placement(uint32_t bits, FromBits)
        : bits(bits)
    {
    }

    uint32_t bits;
};

constexpr Placement operator|(PlacementWord a, PlacementWord b)
{
    return Placement(a) | Placement(b);
}

// The placements the keywords are short for
constexpr Placement kOwnPlacement = PlacementWord::Own;
constexpr Placement kStaticPlacement = PlacementWord::Own | PlacementWord::Classes;
constexpr Placement kSharedPlacement = kStaticPlacement | PlacementWord::Objects | PlacementWord::Tags;

// A new word has to be decided on here: `shared` covers every reader except the traits that need the declaring one
static_assert(
    (kSharedPlacement | PlacementWord::Traits) == Placement::fromMemberFlags(LBC_CLASSMEMBER_PLACEMENT),
    "every placement word is either in 'shared' or left out of it on purpose"
);

// The spelling of a word
const char* toString(PlacementWord word);

// The spelling of a keyword, or nullptr for `None`
const char* toString(PlacementKeyword keyword);

// The placement a keyword is short for. `None` gives an empty one. In a class, Placement::in makes `own` mean `static`.
Placement placementOf(PlacementKeyword keyword);

// The keyword that is short for `placement`, or `None` when only an `inherit(...)` pattern spells it
PlacementKeyword keywordOf(Placement placement);

// The keyword `text` spells, or `None`
PlacementKeyword findPlacementKeyword(const char* text);

// The word of an `inherit(...)` pattern that `text` spells, or nullptr
const PlacementWord* findPlacementWord(const char* text);

// The canonical pattern: `inherit(own & classes)`, never `inherit(classes & own)`
std::string toString(Placement placement);

// The placement `text` spells: a keyword, or an `inherit(...)` pattern with its words in any order. It's empty for any other
// text, a pattern that repeats a word included.
Placement parsePlacement(const char* text);

} // namespace Luau
