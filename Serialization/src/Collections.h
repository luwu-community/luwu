// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <string>
#include <string_view>

struct lua_State;

// Luwu Serialization (rfcs/serialization.md): the builtin data structures of the `collections` library in every format.
// A lossy encode writes each as the plain data it holds: a Vec or VecDeque as an array, an OrderedMap as a map, and a Text
// as a string. A lossless encode writes what decoding needs to build the same structure back. A Vec or VecDeque is a
// record of its element type and its elements: Luwon's `collections.Vec { type = types.number, elements = { 1, 2 } }`
// and JSON's `{ "$tag": "vec", "type": "types.number", "elements": [1, 2] }`. An empty one without an element type has
// no `type`. The others are Luwon's constructor call (LuwonCollection) and JSON's `{ "$tag": "text", "value": "hé" }`.
// Bundles aren't here: Luwon has syntax for them.

namespace Luau
{
namespace Serialization
{

enum class Collection
{
    None,
    Vec,
    VecDeque,
    OrderedMap,
    Text,
};

// How pushCollectionData lays out an OrderedMap
enum class CollectionData
{
    // a map from its keys to its values
    Plain,
    // a list of `{ key, value }` pairs in order, for JSON
    Pairs,
    // a list of `(key, value)` bundles in order, which its constructor takes
    Bundles,
};

// The class's name in `collections`, like "Vec"
const char* collectionName(Collection collection);

// The tag lossless JSON writes for it, which is what `typeof` gives its objects, like "vec"
const char* collectionTag(Collection collection);

// The call lossless Luwon writes to build it, like "collections.Vec.from"
const char* collectionConstructor(Collection collection);

// The collection whose JSON tag is `tag`, or None
Collection collectionTagged(std::string_view tag);

// The collection a Luwon call to `name` builds, or None
Collection collectionCalled(std::string_view name);

// Pushes `collections.<name>` for the collection, or nil when the runtime doesn't have it
void pushCollectionClass(lua_State* L, Collection collection);

// Pushes the plain data the collection at `idx` holds: a table of a Vec's items or an OrderedMap's entries laid out as
// `layout` says, or a Text's string
void pushCollectionData(lua_State* L, int idx, Collection collection, CollectionData layout);

// Pushes the element type of the Vec or VecDeque at `idx`, the value `v.type` holds, and returns true. Pushes nothing and
// returns false when it has none: it's empty and no type was given.
bool pushElementType(lua_State* L, int idx);

// Replaces the `count` values above `base` with the collection the constructor Luwon writes builds from them, or sets
// `problem` and returns false
bool buildCollectionFromCall(lua_State* L, Collection collection, int base, int count, std::string& problem);

// Pushes a new collection built from the lossless JSON object at `record`, whose `type` is a type value already, or sets
// `problem` and returns false with nothing pushed
bool pushCollectionFromRecord(lua_State* L, Collection collection, int record, std::string& problem);

} // namespace Serialization
} // namespace Luau
