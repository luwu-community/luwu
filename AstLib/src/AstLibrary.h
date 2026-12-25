// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/ParseResult.h"
#include "Luau/Lexer.h"

#include "lua.h"
#include "lclass.h"
#include "lobject.h"

#include <string>
#include <string_view>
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
    // private: the Parse object the node was built from, or nil for a node Luwu code made
    kParseSlot,
    // private: the C++ node or struct the node was built from, as light userdata, or nil
    kOriginSlot,
    // private: the node whose field or list held this one when it was built (Node:parent checks it still does)
    kParentSlot,
    kFirstFieldSlot,
};

// A NodeList's members after VecDeque's two (the storage and `type`)
enum NodeListSlot
{
    // private: the Parse object the list was built from, or nil for a list Luwu code made
    kListParseSlot = 2,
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
};

// Gives a standard container memory from a parse's arena, which the Lua allocator provides. The arena frees it all with
// the parse, so memory a growing container leaves behind stays allocated until then.
template<typename T>
struct ArenaAllocator
{
    using value_type = T;

    Allocator* arena;

    ArenaAllocator(Allocator& arena)
        : arena(&arena)
    {
    }
    template<typename U>
    ArenaAllocator(const ArenaAllocator<U>& other)
        : arena(other.arena)
    {
    }

    T* allocate(size_t count)
    {
        static_assert(alignof(T) <= 8, "the arena aligns to 8 bytes");
        return static_cast<T*>(arena->allocate(count * sizeof(T)));
    }
    void deallocate(T*, size_t) {}

    template<typename U>
    bool operator==(const ArenaAllocator<U>& other) const
    {
        return arena == other.arena;
    }
    template<typename U>
    bool operator!=(const ArenaAllocator<U>& other) const
    {
        return arena != other.arena;
    }
};

template<typename T>
using ArenaVector = std::vector<T, ArenaAllocator<T>>;
template<typename K, typename V>
using ArenaMap = std::unordered_map<K, V, std::hash<K>, std::equal_to<K>, ArenaAllocator<std::pair<const K, V>>>;
template<typename K>
using ArenaSet = std::unordered_set<K, std::hash<K>, std::equal_to<K>, ArenaAllocator<K>>;

// The CST node of each C++ node that has one: an open-addressed table in the parse's arena, filled once
class CstTable
{
public:
    void fill(Allocator& arena, const CstNodeMap& nodes);
    // The CST node of `node`, or NULL
    CstNode* find(const AstNode* node) const;

private:
    struct Entry
    {
        const AstNode* node;
        CstNode* cst;
    };

    static size_t hash(const AstNode* node);

    Entry* entries = nullptr;
    size_t mask = 0;
};

// What a parse gave: the C++ tree and everything the library reads from it, never changed after parsing. Its memory
// comes from the Lua allocator, so the garbage collector counts it and the host's memory limit applies.
struct DocumentState
{
    int refs = 1;
    lua_State* mainthread;
    uint8_t memcat;
    // declared before everything that allocates from it
    Allocator allocator;
    std::string_view source;
    // NULL for ast.expr
    AstStatBlock* root = nullptr;
    // The whole parsed tree: `root`, or the expression ast.expr parsed
    AstNode* tree = nullptr;
    ArenaVector<Comment> commentlocations{allocator};
    CstTable cst;
    // where each syntax error is: a SyntaxError's origin points to its entry
    ArenaVector<Location> errorlocations{allocator};
    // the byte offset each line starts at, for turning a Location into source text
    ArenaVector<size_t> lineoffsets{allocator};
    // the comments attached to each statement, table item or member, by the C++ node's address: indexes into
    // `commentlocations`
    struct Attached
    {
        ArenaVector<size_t> above;
        int after = -1;

        explicit Attached(Allocator& arena)
            : above(arena)
        {
        }
    };
    ArenaMap<const void*, Attached> comments{allocator};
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
    ArenaMap<const void*, Origin> origins{allocator};
    // The origins that are syntax tree nodes, the only ones methods may turn back into an AstNode
    ArenaSet<const void*> nodes{allocator};
    // The statement declaring each local and the local's index in it, filled by the first lookup (initializerof)
    struct Declaration
    {
        AstStat* statement;
        size_t index;
    };
    ArenaMap<const AstLocal*, Declaration> declarations{allocator};
    bool declarationsindexed = false;
    // The tags of each `tag A, B` list in order, by each of its tags. A tag declared alone has a list of one. Filled by
    // the first lookup (taglist).
    ArenaMap<const AstStatClass*, AstArray<AstStatClass*>> taglists{allocator};
    bool taglistsindexed = false;

    explicit DocumentState(lua_State* L);
    DocumentState(const DocumentState&) = delete;
    DocumentState& operator=(const DocumentState&) = delete;

    // The Parse object holds one reference. A query holds another while it reads the C++ tree, because the host's
    // interrupt can update the document and collect the Parse object.
    void retain();
    void release();

    // Raises a memory error when the Lua allocator refused memory for the parse since the last check
    void checkmemory(lua_State* L);

private:
    static void* allocatepage(void* context, size_t size);
    static void releasepage(void* context, void* page, size_t size);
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

// Builds node objects from a parse's C++ tree. Every C++ node gets one object per parse: the Parse object's identity
// table maps the node's address to it.
class Builder
{
public:
    // Builds from the Parse object at `parseindex`
    Builder(lua_State* L, int parseindex);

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
    // with (the Parse's `originals`), so printing can tell what changed
    void original(const TValue* ownerslot, int index, const TValue* valueslot);
    // The Parse object the nodes are built from
    const TValue* parse();

private:
    LibraryState* library;
    int parseindex;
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
// from it. Pushes its Parse for a Builder. NULL, pushing nothing, for a node Luwu code made, whatever its private
// fields hold.
const void* trustedorigin(lua_State* L, ClassId id, const char* method);

// The syntax tree node `origin` is, when `state` built a node from it, or NULL. Callers narrow it with AstNode::as.
AstNode* trustednode(const DocumentState* state, const void* origin);

// The AstLocal the Binding object `binding` was built from, when its Document built it from one, or NULL for anything
// else, a Binding Luwu code made included
const AstLocal* trustedlocal(lua_State* L, const TValue* binding);

// Helpers a schema field names with `@`
void compareops(Builder& b, const AstArray<AstExprBinary::Op>& ops);
void builtinglobal(Builder& b, AstExprGlobal* node);
void builtinproperty(Builder& b, AstExprIndexName* node);

} // namespace AstLib
} // namespace Luau
