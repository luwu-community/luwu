// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/ParseResult.h"
#include "Luau/Lexer.h"

#include "lua.h"
#include "lclass.h"
#include "lobject.h"

#include <atomic>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Luwu ast library: the internals the generated node tables (AstNodes.gen.cpp) and the hand-written library
// (AstLibrary.cpp) share.

namespace Luau
{
namespace AstLib
{

// Every node class's first members, in this order, before the fields the schema gives it
enum NodeSlot
{
    // `comments`: a Comments object, or nil
    kCommentsSlot = 0,
    // private: the Document object the node was built from, or nil for a node Luwu code made
    kDocumentSlot,
    // private: the C++ node or struct the node was built from, as light userdata, or nil
    kOriginSlot,
    // private: the node whose field or list held this one when it was built (Node:parent checks it still does)
    kParentSlot,
    kFirstFieldSlot,
};

// A NodeList's members after VecDeque's two (the storage and `type`)
enum NodeListSlot
{
    // private: the Document object, or nil for a list Luwu code made
    kListDocumentSlot = 2,
    // private: the node the list is a field of
    kListOwnerSlot,
    // private: light userdata pointing to the PendingList that builds its entries, until they're built
    kListPendingSlot,
};

class Builder;
struct DocumentState;
struct LibraryState;

// Builds the entries of a NodeList from `data`, pushing each on the stack for the list to take (Builder::list)
typedef void (*FillEntries)(Builder& builder, const void* data, size_t count);

// What a NodeList still has to build: `count` C++ values at `data`, which `fill` turns into nodes
struct PendingList
{
    const void* data;
    size_t count;
    FillEntries fill;
    // the class or trait every entry is (an index into the library's classes, see ClassId)
    int element;
    // the parse `data` points into, which stops being the Document's parse when `Document:update` replaces it
    DocumentState* state;
};

// What a parse gave: the C++ tree and everything the library reads from it. Refcounted, never changed after parsing,
// so documents can share it (the planned luwu_AstDocument).
struct DocumentState
{
    std::atomic<int> refs{1};
    std::string source;
    Allocator allocator;
    AstNameTable names{allocator};
    ParseResult result;
    // the byte offset each line starts at, for turning a Location into source text
    std::vector<size_t> lineoffsets;
    // the comments attached to each statement, table item or member, by the C++ node's address: indexes into
    // `result.commentLocations`
    struct Attached
    {
        std::vector<size_t> above;
        int after = -1;
    };
    std::unordered_map<const void*, Attached> comments;
    // NodeLists waiting to be built point into this; it lives as long as the parse
    std::vector<std::unique_ptr<PendingList>> pending;
    // What the library built from each C++ node or struct, by its address: where it is in the source, and the class of
    // the object built from it (-1 for a comment or a syntax error). Methods read a C++ origin only when this says they
    // built it for the object's class, so a node Luwu code made with its private fields written reads nothing.
    // Printing finds a changed field's token from `subject`, the C++ node or struct the schema source `source` read.
    struct Origin
    {
        Location location;
        int id = -1;
        const void* subject = nullptr;
        int source = -1;
    };
    std::unordered_map<const void*, Origin> origins;
    // The origins that are syntax tree nodes, the only ones methods may turn back into an AstNode
    std::unordered_set<const void*> nodes;
    // The statement declaring each local and the local's index in it, filled by the first lookup (initializerof)
    struct Declaration
    {
        AstStat* statement;
        size_t index;
    };
    std::unordered_map<const AstLocal*, Declaration> declarations;
    bool declarationsindexed = false;

    // the parses `Document:update` replaced: removed nodes and lists still read their C++ nodes, so they live as long
    // as this one
    std::vector<DocumentState*> retired;

    ~DocumentState();
    void retain();
    void release();
};

// The byte offset of `position` in the source, clamped to its end
size_t byteoffset(const DocumentState& state, const Position& position);

// The ids of the library's classes and traits: the generated tables list them in this order (kNodeClasses, then
// kNodeTraits), and NodeList, Document, Comments, Comment, Location, SyntaxError and Fragment follow
typedef int ClassId;

struct NodeClassInfo
{
    const char* name;
    // the members after the four NodeSlot ones, in slot order
    const luaR_NativeMember* fields;
    int fieldcount;
    const ClassId* traits;
    int traitcount;
    // the class's own methods, which the library implements (AstLibrary.cpp: nodemethod)
    const char* const* methods;
    int methodcount;
    // the functions on the class value, which the generated code defines (`ast.Binary.isop`)
    const luaR_NativeMember* statics;
    int staticcount;
    // the functions on the class value that the library implements (`ast.Call:to`), by name (nodemethod)
    const char* const* classmethods;
    int classmethodcount;
};

struct NodeTraitInfo
{
    const char* name;
    const ClassId* needs;
    int needcount;
    // the trait's methods, which the library implements (AstLibrary.cpp: traitmethods)
    const char* const* methods;
    int methodcount;
};

// Generated (AstNodes.gen.cpp)
extern const NodeClassInfo kNodeClasses[];
extern const int kNodeClassCount;
extern const NodeTraitInfo kNodeTraits[];
extern const int kNodeTraitCount;

// Generated: pushes the object for `node`, building it with the class its sources pick
void buildNode(Builder& builder, AstNode* node);

// A field that points to a node declared elsewhere (`Identifier.binding`), which isn't the holder's child
struct ReferenceSlot
{
    ClassId id;
    int slot;
};

// A C++ node class, by its RTTI index, whose objects or the objects its helpers build under it can be of class `id`
struct Producer
{
    int classIndex;
    ClassId id;
};

// Generated (AstNodes.gen.cpp)
extern const ReferenceSlot kReferenceSlots[];
extern const int kReferenceSlotCount;
// Whether every object of each class comes from a C++ node, so `query` can skip C++ subtrees that hold none
extern const bool kQueryableClasses[];
void listProducers(std::vector<Producer>& out);

// The Luwu name of a C++ enum value, generated for each enum the schema lists
// (pushValue overloads are declared in AstNodes.gen.cpp)

// Builds node objects from a document's C++ tree. Every C++ node gets one object per document: the document's
// identity table maps the node's address to it.
class Builder
{
public:
    Builder(lua_State* L, int documentindex);
    // Builds from `state`, a parse the Document at `documentindex` had before `Document:update` replaced it
    Builder(lua_State* L, int documentindex, DocumentState* state);

    lua_State* L;
    DocumentState* state;

    // Pushes the object for `key` and returns true when it was built before
    bool reuse(const void* key);
    // Pushes a new object of class `id` for `key` and records it, with its comments and location. `subject` and `source`
    // say which schema source's writes print its fields (Origin): the C++ struct and the source's id (kSource_...).
    void begin(ClassId id, const void* key, const Location& location, const void* subject = nullptr, int source = -1);
    // Pops the value on top into slot `slot` of the object under it, recording the object as the value's parent when
    // the value is a node or a NodeList
    void set(int slot);

    // Pushes a NodeList of `element` for `array`, whose entries are built on first use. With `optional`, an empty array
    // gives nil instead.
    template<typename T>
    void list(const AstArray<T>& array, ClassId element, bool optional);
    // Pushes a NodeList whose `count` entries `fill` builds from `data` on first use
    void lazy(const void* data, size_t count, FillEntries fill, ClassId element, bool optional);
    // Pushes a table of strings
    void strings(const AstArray<AstArray<char>>& strings);
    // Pops the value on top into the back of the NodeList under it (a FillEntries function's step)
    void append();

    // The library's class or trait `id`
    LuauClass* classof(ClassId id);
    // Records the object on top of the stack as the one built for `key`
    void remember(const void* key);
    // Records `value` as the value field or entry `index` of `owner`, an object or NodeList built from the parse, started
    // with (the Document's `originals`), so printing can tell what changed
    void original(const TValue* ownerslot, int index, const TValue* valueslot);
    // The Document object the nodes are built from
    const TValue* document();

private:
    LibraryState* library;
    int documentindex;
};

/*
** Writing changed fields when printing (Printer in AstLibrary.cpp). The schema says where each field's token is
** (`write` on a source) and how its values are spelled (`spell` on a field); the generator turns that into kFieldWrites.
*/

struct Printer;

// How printing spells a changed field (schema.luwu, SpellKind)
enum class SpellKind
{
    Name,
    Words,
    Helper,
    ReadOnly,
    Unprinted,
};

// Whether printing adds and removes a space after a token: `export type` has one (After), `T?` and `T...` don't (None)
enum class Spacing
{
    After,
    None,
};

// Where a field's token is in the source
struct WriteSite
{
    // the token, or nullopt when the source left it out
    std::optional<Location> at;
    // `at` holds only the token's start: the token ends where the old value's spelling does
    bool startonly = false;
    // where a left-out token is inserted, or nullopt when it can't be
    std::optional<Position> insert;

    void token(const Location& location)
    {
        at = location;
    }
    void token(const std::optional<Location>& location)
    {
        at = location;
    }
    void token(const Position& position)
    {
        if (position == Position::missing())
            return;
        at = Location(position, position);
        startonly = true;
    }
    void token(const std::optional<Position>& position)
    {
        if (position)
            token(*position);
    }
    void insertat(const Position& position)
    {
        if (position != Position::missing())
            insert = position;
    }
    void insertat(const std::optional<Position>& position)
    {
        if (position)
            insertat(*position);
    }
};

typedef WriteSite (*FindSite)(const DocumentState& state, const void* subject);
// A speller a field names with `spell = "@name"`: the text for the field's current value. Raises through `printer` when
// the value can't be written.
typedef std::string (*SpellField)(Printer& printer, LuauObject* node, const std::string& path);

// How printing writes field `slot` of class `id` built from source `source` (-1: from any source)
struct FieldWrite
{
    ClassId id;
    int slot;
    int source;
    FindSite find;
    SpellKind kind;
    // pairs of a value as a string (`true`, `nil`, `add`) and its text, for Words
    const char* const* words;
    int wordcount;
    SpellField speller;
    Spacing spacing;
    // what printing says when the source left the token out and it can't be added, or NULL
    const char* absent;
};

// Generated (AstNodes.gen.cpp)
extern const FieldWrite kFieldWrites[];
extern const int kFieldWriteCount;

// The value pushers the generated code calls through Builder: one per C++ type a schema field reads
void pushValue(Builder& b, AstNode* node);
void pushValue(Builder& b, AstName name);
void pushValue(Builder& b, const std::optional<AstName>& name);
void pushValue(Builder& b, const AstArray<char>& text);
void pushValue(Builder& b, bool value);
void pushValue(Builder& b, double value);

template<typename T>
inline void pushNodeValue(Builder& b, T* node)
{
    pushValue(b, static_cast<AstNode*>(node));
}

// Builds the entries of a lazy list of `T`s: each element's value, added at the back of the list on top of the stack.
// The generated pushValue overloads for structs and enums are found through `b`'s namespace when this is instantiated.
template<typename T>
void fillArray(Builder& b, const void* data, size_t count)
{
    const T* items = static_cast<const T*>(data);
    for (size_t i = 0; i < count; ++i)
    {
        pushValue(b, items[i]);
        b.append();
    }
}

template<typename T>
void Builder::list(const AstArray<T>& array, ClassId element, bool optional)
{
    lazy(array.data, array.size, &fillArray<T>, element, optional);
}

// The `self` of the node method `method`: an object of the library's node class `id`, or of one of its node classes that
// implements trait `id`. Raises for anything else, because the methods read the C++ node from the private slots.
LuauObject* checknodeself(lua_State* L, ClassId id, const char* method);

// The C++ origin of the node method `method`'s `self`, a node of class or trait `id`, when its Document built `self`
// from it. Pushes that Document for a Builder. NULL, pushing nothing, for a node Luwu code made, whatever its private
// fields hold.
const void* trustedorigin(lua_State* L, ClassId id, const char* method);

// The syntax tree node `origin` is, when `state` built a node from it, or NULL. Callers narrow it with AstNode::as.
AstNode* trustednode(const DocumentState* state, const void* origin);

// The AstLocal the Binding object `binding` was built from, when its Document built it from one, or NULL for anything
// else, a Binding Luwu code made included
const AstLocal* trustedlocal(lua_State* L, const TValue* binding);

// Helpers a schema field names with `@`
void builtinglobal(Builder& b, AstExprGlobal* node);
void builtinproperty(Builder& b, AstExprIndexName* node);

} // namespace AstLib
} // namespace Luau
