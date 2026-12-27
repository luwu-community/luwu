// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

// Luwu Destructuring (rfcs/destructuring.md): `const .{ * } = foo` is an error that writes out the pattern to use in its
// place. The VM raises it with the names in the value. The type checkers report it with the names in the value's type.
// This header is shared by both and builds as C++11 for the VM.

#include <stddef.h>

#include <functional>
#include <set>
#include <string>
#include <vector>

namespace Luau
{

// Where a `.{ * }` is in the source, worked out by the parser. The compiler stores it as a string constant.
struct GlobSource
{
    // The value being destructured as written, like `foo` or `require("chimera")`. In a loop, the path from the item to
    // the value, empty for the item itself. Also empty for an expression that writes out a table or is too long to quote.
    std::string subject;
    bool inLoop = false;
    // In a loop, what it loops over
    std::string loopValue;
    // The variable or module a name is prefixed with when it would replace a builtin global
    std::string prefix;
    // The source text around the pattern, up to the end of its declaration or loop header. Both are empty when that is
    // too long, spans lines, or has a value that writes out a table.
    std::string before;
    std::string after;
    // Most of the file's locals with several words are camelCase
    bool camelCase = false;
};

std::string encodeGlobSource(const GlobSource& source);
GlobSource decodeGlobSource(const char* data, size_t size);

// One value the written out pattern binds
struct GlobBinding
{
    // The string key, or the number `index` when `byIndex`
    std::string key;
    double index = 0;
    bool byIndex = false;
    // The local it's bound to
    std::string name;
};

// The pattern to write in place of a `.{ * }`
struct GlobPattern
{
    // Sorted. String keys come before numbers.
    std::vector<GlobBinding> bindings;
    // `.[a, b, c]`: `bindings` are the first elements, bound by index
    bool array = false;
    // How many values there are to bind. `bindings` can hold fewer.
    size_t total = 0;
    // Values with a key that a pattern has no short way to write: a table, a fraction, or a very long string
    size_t unlisted = 0;
};

// The keys found in a value. It holds a bounded number of them, however many are added.
class GlobKeys
{
public:
    explicit GlobKeys(size_t limit);

    void add(const char* key, size_t size);
    void add(double key);
    void addUnlisted();

    bool empty() const;

    // Names a local for every key held. `isBuiltin` says whether a name is a builtin global.
    GlobPattern pattern(const GlobSource& source, const std::function<bool(const std::string&)>& isBuiltin) const;

private:
    size_t limit;
    std::set<std::string> names;
    std::set<double> indices;
    size_t nameCount = 0;
    size_t indexCount = 0;
    double largestIndex = 0;
    size_t unlisted = 0;
};

// The most names an error lists. A function has room for 200 locals.
const size_t kGlobNameLimit = 64;

// Writes every binding of `pattern`: `.{ a, ["b-c"] as b_c }` or `.[a, b, c]`
std::string toString(const GlobPattern& pattern);

enum class GlobReader
{
    // Has the value, and in a loop has only the first item
    Runtime,
    // Has the value's type
    Checker,
};

// The error for a value whose names are known
std::string globPatternMessage(const GlobSource& source, const GlobPattern& pattern, GlobReader reader);

// The error for a value with nothing to read. `description` is what it is, like `nil` or `an empty table`.
std::string globNothingMessage(const GlobSource& source, const std::string& description, GlobReader reader);

// The error for a value whose names can't be listed. `reason` completes "can't be listed because".
std::string globUnlistableMessage(const GlobSource& source, const std::string& reason, GlobReader reader);

// The type checkers' error for an array, whose length its type doesn't say
std::string globArrayTypeMessage(const GlobSource& source);

} // namespace Luau
