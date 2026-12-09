// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <map>
#include <string>

struct lua_State;

namespace Luau
{
namespace Serialization
{

// Luwu Serialization (rfcs/serialization.md): the formats one writer writes, which differ only in their syntax
enum class TreeSyntax
{
    Json,
    Luwon,
};

struct WriteOptions
{
    TreeSyntax syntax = TreeSyntax::Json;
    // JSON only: one entry per line, and objects' keys in byte order
    bool pretty = false;
    bool sorted = false;
    // JSON only: write the comments tables carry, as JSONC
    bool comments = false;
    // Luwon only: write a data file, `return <value>` and a newline, instead of the value alone
    bool statement = false;
    // Luwon data files only: write a table or object the value holds in more than one place once, as a const above the
    // `return`, and its name in each place
    bool consts = true;
    // Write what decoding needs to build every value back: classes' tags and the builtin data structures of `collections`
    // (Collections.h). Every format's `serialize` gets it as `options.lossless`; Luwon's default is true.
    bool lossless = false;
};

// The upvalues of an encode closure, which the writer reads, in this order
enum EncodeUpvalue
{
    // `collections.Vec`, `VecDeque`, `OrderedMap` and `Text`, in Collection's order (Collections.h), or nil without them
    EncodeVecClass = 1,
    EncodeVecDequeClass,
    EncodeOrderedMapClass,
    EncodeTextClass,
    // the format trait
    EncodeFormatTrait,
    // the class of the writer objects a class's `serialize` gets (pushTreeWriterClass)
    EncodeWriterClass,
    // the format's table with weak keys of each class's plan
    EncodePlanCache,
    // `serialization.Tagged`, which Luwon writes as the call it holds, or nil
    EncodeTaggedClass,
};

constexpr int kEncodeUpvalues = EncodeTaggedClass;

struct TreeWriteResult
{
    std::string text;
    // Why the value couldn't be written, empty when it was
    std::string problem;
    // Luwon: the classes whose tags have a namespace, by the name their calls use, which the file declares with their
    // `__tag`
    std::map<std::string, std::string> declaredTags;
};

// The `declare class` lines that give each name in `tags` its namespaced tag, ahead of a Luwon file's `return`
std::string luwonTagDeclarations(const std::map<std::string, std::string>& tags);

// Writes the value at `valueidx` with the options table at `optionsidx`, which a class's `serialize` gets. Called from an
// encode closure, whose upvalues are in EncodeUpvalue's order.
TreeWriteResult writeTree(lua_State* L, int valueidx, int optionsidx, const WriteOptions& options);

// `Json.encode(value, options?)`, the JSON text of a value, with EncodeUpvalue's upvalues
int jsonEncode(lua_State* L);

// `Jsonc.encode(value, options?)`: the JSON text of a value with the comments its tables carry
int jsoncEncode(lua_State* L);

// `Fmt.serialize(self, options, out)`'s default, which writes the object's named fields. A format's encode writes them
// directly when a class doesn't write its own.
int codecSerializeFields(lua_State* L);

// Pushes the class of the writer objects a class's `serialize` gets, which implements the trait `Writer` at `writertrait`
void pushTreeWriterClass(lua_State* L, int writertrait);

} // namespace Serialization
} // namespace Luau
