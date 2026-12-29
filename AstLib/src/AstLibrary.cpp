// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "AstLibrary.h"
#include "AstNodes.gen.h"
#include "AstShapes.h"

#include "luaast.h"

#include "Luau/Common.h"
#include "Luau/BuiltinGlobals.h"
#include "Luau/Cst.h"
#include "Luau/Parser.h"

#include "lualib.h"

#ifdef _MSC_VER
#include <intrin.h>
#endif

#include "lapi.h"
#include "ldo.h"
#include "lgc.h"
#include "lmem.h"
#include "lstate.h"
#include "lstring.h"
#include "ltable.h"

#include <algorithm>
#include <cmath>
#include <stdio.h>
#include <string.h>
#include <unordered_map>
#include <unordered_set>

LUAU_FASTFLAG(DebugLuwuAstLibrary)

namespace Luau
{
namespace AstLib
{

// Luwu ast library: the classes that follow the generated node classes and traits, in ClassId order
enum ExtraClass
{
    kExtraNodeList,
    kExtraDocument,
    kExtraComments,
    kExtraComment,
    kExtraLocation,
    kExtraSyntaxError,
    kExtraFragment,
    kExtraQuery,
    kExtraPath,
    kExtraPathRule,
    kExtraPropertyRule,
    // what a document's nodes were built from. Luwu code never sees one.
    kExtraParse,
    kExtraCount,
};

// A Path's private members. Exactly one of the root slots is set.
enum PathSlot
{
    // the module's `require` path, for a path from a module
    kPathModuleSlot,
    // the global's name, for a path from a global
    kPathGlobalSlot,
    // the Binding, for a path from a local
    kPathBindingSlot,
    // the names read from the root, in order
    kPathStepsSlot,
};

// The private members of a rule `ast.Call:to(path)`, `path:children()` or `path:descendants()` makes
enum PathRuleSlot
{
    // the node class it finds, or nil for `children` and `descendants`
    kPathRuleKindSlot,
    kPathRulePathSlot,
    // true for `descendants`
    kPathRuleDeepSlot,
};

// The private member of a rule `ast.Table:with(name)` makes: the property's key
enum PropertyRuleSlot
{
    kPropertyRuleNameSlot,
};

// A Query's private members
enum QuerySlot
{
    // the nodes found, in tree order
    kQueryMatchesSlot,
    // how many of them `next`, `all` and loops have produced
    kQueryProducedSlot,
};

// A Document's members
enum DocumentSlot
{
    kDocRootSlot,
    kDocErrorsSlot,
    // the text the tree was parsed from: what `ast.parse` was given, or what `update` printed
    kDocOriginalTextSlot,
    // private: the Parse object the tree is built from, which `update` replaces
    kDocParseSlot,
};

// A Parse's private members. Its native data is the DocumentState. Each node, list, comment and syntax error holds the
// Parse it was built from, so a parse that `update` replaced is collected with the last object built from it.
enum ParseSlot
{
    kParseDocumentSlot,
    // the table from a C++ node's address to the object built for it
    kParseNodesSlot,
    // each object built from the parse, and each NodeList it filled, to the values its fields or entries started with, so
    // printing can tell what changed. Its keys are weak. It can't be on the Document: a removed node's children hold the
    // node as their parent, and the Document would keep them all.
    kParseOriginalsSlot,
};

// A Comment's and a SyntaxError's private members, after their public ones, which say where they are
enum PlacedSlot
{
    kCommentTextSlot,
    kCommentPrefixSlot,
    kCommentIsDocSlot,
    kCommentOwnerSlot,
    kCommentParseSlot,
    kCommentOriginSlot,
};

enum SyntaxErrorSlot
{
    kErrorMessageSlot,
    kErrorParseSlot,
    kErrorOriginSlot,
};

static const char* const kStateKey = "luwu.ast";
static const char* const kClassesKey = "luwu.ast.classes";

// The longest source a node's `__tostring` shows before cutting it off
static const size_t kLabelSourceLength = 40;

// How deep `inspect` and `query` follow fields and lists. A parse stays far below it, but nodes Luwu code made can nest
// without a limit or form a cycle, which would overflow the C stack.
static const int kWalkDepth = 4000;

// How much of the C stack one walk can use. kWalkDepth alone isn't enough: 4000 levels can use more than the 2 MB of
// stack that a secondary thread often gets.
static const uintptr_t kWalkStackSize = 512 * 1024;

static uintptr_t stackposition()
{
#ifdef _MSC_VER
    return uintptr_t(_AddressOfReturnAddress());
#else
    return uintptr_t(__builtin_frame_address(0));
#endif
}

// Limits how deep one walk over objects can go. Construct it where the walk starts.
struct WalkLimit
{
    uintptr_t start = stackposition();

    bool exceeded(int depth) const
    {
        const uintptr_t position = stackposition();
        const uintptr_t used = position < start ? start - position : position - start;
        return depth > kWalkDepth || used > kWalkStackSize;
    }
};

// What every Builder and method reaches: the library's classes, by ClassId
struct LibraryState
{
    std::vector<LuauClass*> classes;
    // the classes with reference fields (kReferenceSlots), each with one bit per such slot. There are only a few, so a
    // scan is cheaper than a hash lookup on every field the builder sets.
    std::vector<std::pair<const LuauClass*, uint64_t>> references;
    // for each class, the RTTI indices of the C++ node classes that can give objects of it (listProducers)
    std::vector<std::vector<int>> producers;
    // the generated node classes. A Luwu class can implement the Node trait, but only these have the NodeSlot members.
    std::unordered_set<LuauClass*> nodeclasses;
    // the generated classes the methods name, or -1 when the schema has none by that name
    ClassId identifier = -1;
    ClassId nodetrait = -1;
    // how many steps walks have taken (see spend)
    unsigned work = 0;
};

// How many steps a walk takes between calls to the host's interrupt
static const unsigned kInterruptInterval = 1024;

// Counts a step of a walk and lets the host's interrupt stop it with an error. The interrupt can run Luwu code that
// changes the tree and collects garbage, so a walk calls this only while everything it still reads is on the stack.
static void spend(lua_State* L, LibraryState* library)
{
    if (++library->work % kInterruptInterval != 0)
        return;

    void (*interrupt)(lua_State*, int) = L->global->cb.interrupt;
    if (!interrupt)
        return;

    // this interrupt is not yieldable
    L->nCcalls++;
    interrupt(L, -1);
    L->nCcalls--;
}

// Text a walk builds in C++ memory, which the host's memory limit doesn't see
struct TextLimit
{
    size_t nextcheck = 1024 * 1024;

    // Raises when a string of `size` bytes can't be allocated. Checks again each time the size doubles.
    void check(lua_State* L, const char* method, size_t size)
    {
        if (size < nextcheck)
            return;
        if (size > MAXSSIZE)
            luaL_error(L, "%s: the text is too long for a string", method);

        void* block = luaM_new_(L, size, L->activememcat);
        luaM_free_(L, block, size, L->activememcat);
        nextcheck = std::min(size * 2, size_t(MAXSSIZE) + 1);
    }
};

static ClassId extraclass(ExtraClass extra)
{
    return kNodeClassCount + kNodeTraitCount + extra;
}

static LibraryState* librarystate(lua_State* L)
{
    lua_getfield(L, LUA_REGISTRYINDEX, kStateKey);
    LibraryState* library = static_cast<LibraryState*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    if (!library)
        luaL_error(L, "the ast library isn't open");
    return library;
}

static LuauClass* classof(LibraryState* library, ClassId id)
{
    LUAU_ASSERT(id >= 0 && size_t(id) < library->classes.size());
    return library->classes[id];
}

static TValue* member(LuauObject* object, int slot)
{
    LUAU_ASSERT(uint32_t(slot) < object->numberofmembers);
    return &luaR_members(object)[slot];
}

static void setmember(lua_State* L, LuauObject* object, int slot, const TValue* value)
{
    setobj(L, member(object, slot), value);
    luaC_barrier(L, object, value);
}

static void pushtvalue(lua_State* L, const TValue* value)
{
    luaD_checkstack(L, 1);
    setobj2s(L, L->top, value);
    incr_top(L);
}

// Holds `value` on the stack while a walk reads it, until the walk pops it with lua_pop. Filling a list on the way runs
// GC steps, which could otherwise free a node, list or table that no field holds anymore.
static void anchor(lua_State* L, const TValue* value)
{
    luaL_checkstack(L, 1, "the syntax tree is nested too deeply");
    luaC_threadbarrier(L);
    pushtvalue(L, value);
}

static void anchorobject(lua_State* L, LuauObject* object)
{
    TValue value;
    setobjectvalue(L, &value, object);
    anchor(L, &value);
}

// Pushes a new object of `classdef` with every member nil
static LuauObject* pushnewobject(lua_State* L, LuauClass* classdef)
{
    luaD_checkstack(L, 1);
    LuauObject* object = luaR_newobject(L, classdef);
    setobjectvalue(L, L->top, object);
    incr_top(L);
    return object;
}

static bool isnode(LibraryState* library, const TValue* value)
{
    return ttisobject(value) && library->nodeclasses.count(objectvalue(value)->lclass) != 0;
}

static bool isnodelist(LibraryState* library, const TValue* value)
{
    return ttisobject(value) && objectvalue(value)->lclass == classof(library, extraclass(kExtraNodeList));
}

// Whether field `slot` of objects of `classdef` points to a node declared elsewhere instead of holding a child
static bool isreference(LibraryState* library, const LuauClass* classdef, uint32_t slot)
{
    for (const auto& [candidate, slots] : library->references)
    {
        if (candidate == classdef)
            return slot < 64 && (slots & (uint64_t(1) << slot)) != 0;
    }
    return false;
}

// The Parse in `object`'s field `slot`, or NULL when the field holds anything else. Luwu code can write a node's private
// fields while constructing it, so the field's class is checked before anything reads the Parse's slots or native data.
static LuauObject* parseobject(LibraryState* library, LuauObject* object, int slot)
{
    const TValue* parse = member(object, slot);
    bool isparse = ttisobject(parse) && objectvalue(parse)->lclass == classof(library, extraclass(kExtraParse));
    return isparse ? objectvalue(parse) : NULL;
}

static DocumentState* stateof(LuauObject* parse)
{
    return *static_cast<DocumentState**>(luaR_objectdata(parse));
}

// The Document of the Parse in `object`'s field `slot`, or NULL for an object Luwu code made
static LuauObject* documentobject(LibraryState* library, LuauObject* object, int slot)
{
    LuauObject* parse = parseobject(library, object, slot);
    return parse ? objectvalue(member(parse, kParseDocumentSlot)) : NULL;
}

// The Parse `document`'s tree is built from now
static LuauObject* currentparse(LuauObject* document)
{
    return objectvalue(member(document, kDocParseSlot));
}

// The parse `object` was built from when it's still its Document's, or NULL when `Document:update` replaced it or Luwu
// code made the object
static DocumentState* documentstate(LibraryState* library, LuauObject* object, int slot)
{
    LuauObject* parse = parseobject(library, object, slot);
    if (!parse || currentparse(objectvalue(member(parse, kParseDocumentSlot))) != parse)
        return NULL;
    return stateof(parse);
}

static const void* originof(LuauObject* object, int slot)
{
    const TValue* origin = member(object, slot);
    return ttislightuserdata(origin) ? pvalue(origin) : NULL;
}

// The slot of the field `name` of `classdef`, or -1
static int fieldslot(lua_State* L, LuauClass* classdef, const char* name)
{
    const TValue* offset = luaH_getstr(classdef->memberstooffset, luaS_new(L, name));
    if (ttisnil(offset))
        return -1;
    int slot = int(nvalue(offset));
    return uint32_t(slot) < classdef->numberofinstancemembers ? slot : -1;
}

/*
** DocumentState
*/

DocumentState::DocumentState(lua_State* L)
    : mainthread(L->global->mainthread)
    , memcat(L->activememcat)
    , allocator(PageSource{this, allocatepage, releasepage})
{
}

void* DocumentState::allocatepage(void* context, size_t size)
{
    DocumentState* state = static_cast<DocumentState*>(context);
    return luaM_trynew_(state->mainthread, size, state->memcat);
}

void DocumentState::releasepage(void* context, void* page, size_t size)
{
    DocumentState* state = static_cast<DocumentState*>(context);
    luaM_free_(state->mainthread, page, size, state->memcat);
}

void DocumentState::retain()
{
    refs++;
}

void DocumentState::release()
{
    if (--refs == 0)
        delete this;
}

void DocumentState::checkmemory(lua_State* L)
{
    if (!allocator.failed())
        return;
    allocator.clearFailure();
    luaD_throw(L, LUA_ERRMEM);
}

size_t CstTable::hash(const AstNode* node)
{
    // the arena aligns nodes to 8 bytes, so the low bits say nothing
    size_t address = reinterpret_cast<size_t>(node) >> 3;
    return address ^ (address >> 12);
}

void CstTable::fill(Allocator& arena, const CstNodeMap& nodes)
{
    if (nodes.size() == 0)
        return;

    size_t capacity = 8;
    while (capacity * 3 < nodes.size() * 4)
        capacity *= 2;
    entries = static_cast<Entry*>(arena.allocate(capacity * sizeof(Entry)));
    std::fill(entries, entries + capacity, Entry{nullptr, nullptr});
    mask = capacity - 1;

    for (const auto& [node, cst] : nodes)
    {
        size_t index = hash(node) & mask;
        while (entries[index].node)
            index = (index + 1) & mask;
        entries[index] = {node, cst};
    }
}

CstNode* CstTable::find(const AstNode* node) const
{
    if (!entries || !node)
        return nullptr;

    size_t index = hash(node) & mask;
    while (entries[index].node && entries[index].node != node)
        index = (index + 1) & mask;
    return entries[index].cst;
}

size_t byteoffset(const DocumentState& state, const Position& position)
{
    if (position.line >= state.lineoffsets.size())
        return state.source.size();
    return std::min(state.lineoffsets[position.line] + position.column, state.source.size());
}

static std::string sourceof(const DocumentState& state, const Location& location)
{
    size_t begin = byteoffset(state, location.begin);
    size_t end = std::max(begin, byteoffset(state, location.end));
    return std::string(state.source.substr(begin, end - begin));
}

static void computelineoffsets(DocumentState& state)
{
    state.lineoffsets.reserve(1 + size_t(std::count(state.source.begin(), state.source.end(), '\n')));
    state.lineoffsets.push_back(0);
    for (size_t i = 0; i < state.source.size(); ++i)
    {
        if (state.source[i] == '\n')
            state.lineoffsets.push_back(i + 1);
    }
}

/*
** Attaching comments: a whole-line comment goes above the next statement, table item, class member, table type property
** or union member when nothing but whitespace and other comments sits between them. Otherwise a comment trails the one
** that ends before it on its line, and one that does neither is attached to nothing. Type properties and union members
** are targets because type definitions document each field and each stringleton there.
*/

struct CommentTarget
{
    const void* key;
    Location location;
};

// Collects every comment target (see above), keyed the way the builders key the objects for them
struct TargetCollector : AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md):
    // the library works on the code as written, not the clauses a pattern makes
    bool visitsPatternClauses() const override
    {
        return false;
    }

    DocumentState& state;
    const CstTable& cst;
    std::vector<CommentTarget> targets;

    explicit TargetCollector(DocumentState& state)
        : state(state)
        , cst(state.cst)
    {
    }

    bool visit(AstStatBlock* block) override
    {
        for (size_t i = 0; i < block->body.size; ++i)
        {
            // A statement that's only a call is the call (the schema's `forwards`)
            AstStat* stat = block->body.data[i];
            const void* key = statementkey(state, block->body, i);
            if (!key)
                continue;
            if (AstStatExpr* expr = stat->as<AstStatExpr>(); expr && expr->expr->is<AstExprCall>())
                key = expr->expr;
            AstStatClass* declaration = stat->as<AstStatClass>();
            targets.push_back({key, declaration ? classlocation(state, declaration) : stat->location});
        }
        return true;
    }

    bool visit(AstStatClass* node) override
    {
        for (const AstClassMember& member : node->members)
            targets.push_back({&member, memberlocation(member)});
        for (const AstClassNestedDeclaration& nested : node->nestedDeclarations)
        {
            if (!islatertag(state, nested.classDecl))
                targets.push_back({&nested, memberlocation(state, nested)});
        }
        return true;
    }

    bool visit(AstExprTable* table) override
    {
        for (const AstExprTable::Item& item : table->items)
        {
            Location location = item.key ? Location(item.key->location, item.value->location) : item.value->location;
            targets.push_back({&item, location});
        }
        return true;
    }

    bool visit(AstTypeTable* table) override
    {
        for (const AstTableProp& prop : table->props)
            targets.push_back({&prop, Location(prop.location, prop.type->location)});
        if (table->indexer)
            targets.push_back({table->indexer, table->indexer->location});
        for (AstStatTypeAlias* declaration : table->declarations)
            targets.push_back({declaration, declaration->location});
        return true;
    }

    bool visit(AstStatDeclareExternType* declaration) override
    {
        for (const AstDeclaredExternTypeProperty& prop : declaration->props)
            targets.push_back({&prop, prop.location});
        return true;
    }

    // A member starts at the `|` written before it, so a comment above `| "Read"` goes above "Read"
    bool visit(AstTypeUnion* type) override
    {
        CstNode* found = cst.find(type);
        const CstTypeUnion* separators = found ? found->as<CstTypeUnion>() : nullptr;
        for (size_t i = 0; i < type->types.size; ++i)
        {
            AstType* member = type->types.data[i];
            Location location = member->location;
            if (separators && i == 0 && separators->leadingPosition.hasValue())
                location.begin = separators->leadingPosition;
            else if (separators && i > 0 && i - 1 < separators->separatorPositions.size)
                location.begin = separators->separatorPositions.data[i - 1];
            targets.push_back({member, location});
        }
        return true;
    }
};

static bool isblank(const DocumentState& state, size_t from, size_t to)
{
    for (size_t i = from; i < to && i < state.source.size(); ++i)
    {
        if (!isspace(static_cast<unsigned char>(state.source[i])))
            return false;
    }
    return true;
}

// Whether only whitespace comes before `position` on its line
static bool startsline(const DocumentState& state, const Position& position)
{
    if (position.line >= state.lineoffsets.size())
        return false;
    return isblank(state, state.lineoffsets[position.line], byteoffset(state, position));
}

// What attachcomments knows about the gaps between comments, computed once so attaching every comment takes linear time
struct CommentGaps
{
    // the byte offset of the first character after each comment that isn't whitespace, or the source's size
    std::vector<size_t> nextnonblank;
    // for each comment, the last comment it reaches through whitespace and comments alone
    std::vector<size_t> runend;
};

static CommentGaps commentgaps(const DocumentState& state)
{
    const ArenaVector<Comment>& comments = state.commentlocations;
    CommentGaps gaps;
    gaps.nextnonblank.resize(comments.size());
    gaps.runend.resize(comments.size());

    for (size_t i = 0; i < comments.size(); ++i)
    {
        size_t offset = byteoffset(state, comments[i].location.end);
        while (offset < state.source.size() && isspace(static_cast<unsigned char>(state.source[offset])))
            ++offset;
        gaps.nextnonblank[i] = offset;
    }

    for (size_t i = comments.size(); i-- > 0;)
    {
        bool blanktonext = i + 1 < comments.size() && gaps.nextnonblank[i] >= byteoffset(state, comments[i + 1].location.begin);
        gaps.runend[i] = blanktonext ? gaps.runend[i + 1] : i;
    }

    return gaps;
}

// Whether only whitespace and the comments after `index` sit between comment `index` and `target`
static bool directlyabove(const DocumentState& state, const CommentGaps& gaps, size_t index, const CommentTarget& target)
{
    const ArenaVector<Comment>& comments = state.commentlocations;
    auto after = std::lower_bound(
        comments.begin() + index + 1,
        comments.end(),
        target.location.begin,
        [](const Comment& comment, const Position& position)
        {
            return comment.location.begin < position;
        }
    );
    size_t last = size_t(after - comments.begin()) - 1;
    if (gaps.runend[index] < last)
        return false;

    size_t to = std::min(byteoffset(state, target.location.begin), state.source.size());
    return gaps.nextnonblank[last] >= to;
}

static void attachcomments(DocumentState& state)
{
    const ArenaVector<Comment>& comments = state.commentlocations;
    if (comments.empty() || !state.root)
        return;

    TargetCollector collector(state);
    state.root->visit(&collector);

    std::vector<CommentTarget> bybegin = collector.targets;
    std::sort(
        bybegin.begin(),
        bybegin.end(),
        [](const CommentTarget& a, const CommentTarget& b)
        {
            return a.location.begin < b.location.begin;
        }
    );
    // by end, and among targets ending together, the outermost (earliest begin) last
    std::vector<CommentTarget> byend = collector.targets;
    std::sort(
        byend.begin(),
        byend.end(),
        [](const CommentTarget& a, const CommentTarget& b)
        {
            if (a.location.end != b.location.end)
                return a.location.end < b.location.end;
            return b.location.begin < a.location.begin;
        }
    );

    CommentGaps gaps = commentgaps(state);
    for (size_t index = 0; index < comments.size(); ++index)
    {
        const Location& location = comments[index].location;

        auto next = std::lower_bound(
            bybegin.begin(),
            bybegin.end(),
            location.end,
            [](const CommentTarget& target, const Position& position)
            {
                return target.location.begin < position;
            }
        );
        bool above = next != bybegin.end() && startsline(state, location.begin) && directlyabove(state, gaps, index, *next);
        if (above)
        {
            state.comments.try_emplace(next->key, state.allocator).first->second.above.push_back(index);
            continue;
        }

        auto before = std::upper_bound(
            byend.begin(),
            byend.end(),
            location.begin,
            [](const Position& position, const CommentTarget& target)
            {
                return position < target.location.end;
            }
        );
        if (before == byend.begin())
            continue;
        --before;

        bool trails = before->location.end.line == location.begin.line;
        DocumentState::Attached& attached = state.comments.try_emplace(before->key, state.allocator).first->second;
        if (trails && attached.after < 0)
            attached.after = int(index);
    }
}

/*
** Builder
*/

Builder::Builder(lua_State* L, int parseindex)
    : L(L)
    , state(stateof(objectvalue(luaA_toobject(L, parseindex))))
    , library(librarystate(L))
    , parseindex(lua_absindex(L, parseindex))
{
}

LuauClass* Builder::classof(ClassId id)
{
    return AstLib::classof(library, id);
}

static LuaTable* identitytable(lua_State* L, int parseindex)
{
    LuauObject* parse = objectvalue(luaA_toobject(L, parseindex));
    return hvalue(member(parse, kParseNodesSlot));
}

bool Builder::reuse(const void* key)
{
    const TValue* existing = luaH_getp(identitytable(L, parseindex), const_cast<void*>(key), 0);
    if (ttisnil(existing))
        return false;

    pushtvalue(L, existing);
    return true;
}

static void pushcomment(Builder& b, size_t index, const TValue* owner);

void Builder::begin(ClassId id, const void* key, const Location& location, const void* subject, int source)
{
    luaL_checkstack(L, LUA_MINSTACK, "the syntax tree is nested too deeply");
    LuauObject* object = pushnewobject(L, classof(id));

    setmember(L, object, kParseSlot, parse());
    TValue origin;
    setpvalue(&origin, const_cast<void*>(key), 0);
    setmember(L, object, kOriginSlot, &origin);

    state->origins[key] = {location, id, subject ? subject : key, source};
    state->checkmemory(L);

    auto attached = state->comments.find(key);
    if (attached == state->comments.end())
        return;

    LuauObject* comments = pushnewobject(L, classof(extraclass(kExtraComments)));
    lua_createtable(L, int(attached->second.above.size()), 0);
    for (size_t i = 0; i < attached->second.above.size(); ++i)
    {
        pushcomment(*this, attached->second.above[i], L->top - 3);
        lua_rawseti(L, -2, int(i + 1));
    }
    setmember(L, comments, 0, L->top - 1);
    lua_pop(L, 1);
    if (attached->second.after >= 0)
    {
        pushcomment(*this, size_t(attached->second.after), L->top - 2);
        setmember(L, comments, 1, L->top - 1);
        lua_pop(L, 1);
    }
    setmember(L, object, kCommentsSlot, L->top - 1);
    lua_pop(L, 1);
}

// Records `parent` as what holds `value` when it's a node or a NodeList
static void setparent(lua_State* L, LibraryState* library, const TValue* value, LuauObject* parent)
{
    TValue holder;
    setobjectvalue(L, &holder, parent);
    if (isnode(library, value))
        setmember(L, objectvalue(value), kParentSlot, &holder);
    else if (isnodelist(library, value))
        setmember(L, objectvalue(value), kListOwnerSlot, &holder);
}

void Builder::set(int slot)
{
    LuauObject* object = objectvalue(L->top - 2);
    if (!isreference(library, object->lclass, uint32_t(slot)))
        setparent(L, library, L->top - 1, object);
    setmember(L, object, slot, L->top - 1);
    original(L->top - 2, slot, L->top - 1);
    lua_pop(L, 1);
}

void Builder::original(const TValue* ownerslot, int index, const TValue* valueslot)
{
    // copied first: they may point into the stack, which growing it moves
    TValue ownercopy;
    TValue valuecopy;
    setobj(L, &ownercopy, ownerslot);
    setobj(L, &valuecopy, valueslot);
    const TValue* owner = &ownercopy;
    const TValue* value = &valuecopy;
    luaL_checkstack(L, 3, "the syntax tree is nested too deeply");
    LuaTable* originals = hvalue(member(objectvalue(parse()), kParseOriginalsSlot));
    const TValue* existing = luaH_get(originals, owner);
    if (ttisnil(existing))
    {
        lua_newtable(L);
        TValue* entry = luaH_set(L, originals, owner);
        setobj2t(L, entry, L->top - 1);
        luaC_barriert(L, originals, L->top - 1);
        lua_pop(L, 1);
        existing = luaH_get(originals, owner);
    }

    LuaTable* values = hvalue(existing);
    TValue* entry = luaH_setnum(L, values, index);
    setobj2t(L, entry, value);
    luaC_barriert(L, values, value);
}

void Builder::lazy(const void* data, size_t count, FillEntries fill, ClassId element, bool optional)
{
    if (count == 0 && optional)
    {
        lua_pushnil(L);
        return;
    }

    LuauObject* list = pushnewobject(L, classof(extraclass(kExtraNodeList)));
    setmember(L, list, kListParseSlot, parse());
    if (count == 0)
    {
        luaR_dequeinit(L, list, classof(element), 0);
        return;
    }

    PendingList* entries = state->allocator.alloc<PendingList>(PendingList{data, count, fill, element});
    state->checkmemory(L);
    TValue pending;
    setpvalue(&pending, entries, 0);
    setmember(L, list, kListPendingSlot, &pending);
}

void Builder::strings(const AstArray<AstArray<char>>& strings)
{
    lua_createtable(L, int(strings.size), 0);
    for (size_t i = 0; i < strings.size; ++i)
    {
        lua_pushlstring(L, strings.data[i].data, strings.data[i].size);
        lua_rawseti(L, -2, int(i + 1));
    }
}

void Builder::append()
{
    LuauObject* list = objectvalue(L->top - 2);
    const TValue* owner = member(list, kListOwnerSlot);
    if (ttisobject(owner) && isnode(library, L->top - 1))
        setmember(L, objectvalue(L->top - 1), kParentSlot, owner);
    luaR_dequepushback(L, list, L->top - 1);
    lua_pop(L, 1);
}

// Builds a NodeList's pending entries, as the class's fill hook. The list stays unchanged until every entry is built.
// A build that runs out of memory can then run again.
static void fillnodelist(lua_State* L, LuauObject* list)
{
    TValue* pendingslot = member(list, kListPendingSlot);
    LibraryState* library = librarystate(L);
    if (!ttislightuserdata(pendingslot))
    {
        luaR_dequeinit(L, list, classof(library, library->nodetrait), 0);
        return;
    }

    PendingList* pending = static_cast<PendingList*>(pvalue(pendingslot));
    luaL_checkstack(L, LUA_MINSTACK, "the syntax tree is nested too deeply");
    pushtvalue(L, member(list, kListParseSlot));
    // a list removed from the tree before `Document:update` builds from the parse it came from, which it holds
    Builder b(L, -1);

    TValue listvalue;
    setobjectvalue(L, &listvalue, list);
    pushtvalue(L, &listvalue);

    // `built` collects the entries and gets the list's owner to be their parent
    LuauObject* built = pushnewobject(L, b.classof(extraclass(kExtraNodeList)));
    setmember(L, built, kListOwnerSlot, member(list, kListOwnerSlot));
    luaR_dequeinit(L, built, b.classof(pending->element), uint32_t(pending->count));
    pending->fill(b, pending->data, pending->count);

    LuauStorage* storage = luaR_storage(built);
    uint32_t count = storage ? storage->count : 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        TValue entry;
        luaR_storageread(luaR_storage(built), i, &entry);
        b.original(&listvalue, int(i + 1), &entry);
    }

    // the last allocation: the list has room for every entry after it
    luaR_dequeinit(L, list, b.classof(pending->element), uint32_t(pending->count));
    for (uint32_t i = 0; i < count; ++i)
    {
        TValue entry;
        luaR_storageread(luaR_storage(built), i, &entry);
        luaR_dequepushback(L, list, &entry);
    }
    setnilvalue(pendingslot);
    lua_pop(L, 3);
}


/*
** Value pushers
*/

void pushValue(Builder& b, AstNode* node)
{
    if (node)
        b.state->nodes.insert(node);
    buildNode(b, node);
}

void pushValue(Builder& b, AstName name)
{
    if (name.value)
        lua_pushstring(b.L, name.value);
    else
        lua_pushnil(b.L);
}

void pushValue(Builder& b, const std::optional<AstName>& name)
{
    if (name)
        pushValue(b, *name);
    else
        lua_pushnil(b.L);
}

void pushValue(Builder& b, const AstArray<char>& text)
{
    lua_pushlstring(b.L, text.data, text.size);
}

void pushValue(Builder& b, bool value)
{
    lua_pushboolean(b.L, value);
}

void pushValue(Builder& b, double value)
{
    lua_pushnumber(b.L, value);
}

void compareops(Builder& b, const AstArray<AstExprBinary::Op>& ops)
{
    lua_createtable(b.L, int(ops.size), 0);
    for (size_t i = 0; i < ops.size; ++i)
    {
        pushValue(b, ops.data[i]);
        lua_rawseti(b.L, -2, int(i + 1));
    }
}

void builtinglobal(Builder& b, AstExprGlobal* node)
{
    lua_pushboolean(b.L, node->name.value && isBuiltinGlobal(node->name.value));
}

// How many `__index` tables rawglobal follows: a sandboxed thread's globals are one proxy deep
static const int kGlobalsDepth = 4;

// The global `name` as the host opened it, read raw: from the main thread's globals, then through the `__index` tables
// of their metatables, which is where a sandboxed thread's globals keep the libraries (luaL_sandboxthread). This runs
// while a list fills, where a global read that called a script's `__index` could free the nodes a walk is reading.
static const TValue* rawglobal(lua_State* L, const char* name)
{
    TString* key = luaS_new(L, name);
    LuaTable* globals = L->global->mainthread->gt;
    for (int depth = 0; globals && depth < kGlobalsDepth; ++depth)
    {
        const TValue* value = luaH_getstr(globals, key);
        if (!ttisnil(value))
            return value;

        LuaTable* metatable = globals->metatable;
        const TValue* index = metatable ? luaH_getstr(metatable, L->global->tmname[TM_INDEX]) : luaO_nilobject;
        globals = ttistable(index) ? hvalue(index) : NULL;
    }
    return luaO_nilobject;
}

void builtinproperty(Builder& b, AstExprIndexName* node)
{
    AstExprGlobal* library = node->expr->as<AstExprGlobal>();
    bool islibrary = library && library->name.value && isBuiltinGlobal(library->name.value) && node->index.value;
    if (!islibrary)
    {
        lua_pushboolean(b.L, false);
        return;
    }

    lua_State* L = b.L;
    const TValue* table = rawglobal(L, library->name.value);
    bool hasmember = ttistable(table) && !ttisnil(luaH_getstr(hvalue(table), luaS_new(L, node->index.value)));
    lua_pushboolean(L, hasmember);
}

/*
** Comments, locations and syntax errors
*/

static const char* commentprefix(const DocumentState& state, const Comment& comment, std::string& storage)
{
    size_t begin = byteoffset(state, comment.location.begin);
    const std::string_view source = state.source;
    bool block = comment.type == Lexeme::BlockComment || comment.type == Lexeme::BrokenComment;
    if (!block)
    {
        bool triple = source.compare(begin, 3, "---") == 0 && source.compare(begin, 4, "----") != 0;
        return triple ? "---" : "--";
    }

    // `--[`, any number of `=`, `[`
    size_t end = begin + 3;
    while (end < source.size() && source[end] == '=')
        end++;
    storage = source.substr(begin, end + 1 - begin);
    return storage.c_str();
}

// Pushes the Comment object for comment `index` of the parse, owned by `owner` (nil when it's attached to nothing)
static void pushcomment(Builder& b, size_t index, const TValue* owner)
{
    lua_State* L = b.L;
    const Comment& comment = b.state->commentlocations[index];
    TValue ownervalue;
    setobj(L, &ownervalue, owner);

    if (b.reuse(&comment))
    {
        // the node that first built this comment may have run out of memory before it was recorded for reuse
        if (!ttisnil(&ownervalue))
            setmember(L, objectvalue(L->top - 1), kCommentOwnerSlot, &ownervalue);
        return;
    }

    LuauObject* object = pushnewobject(L, b.classof(extraclass(kExtraComment)));
    std::string prefixstorage;
    const char* prefix = commentprefix(*b.state, comment, prefixstorage);
    std::string text = sourceof(*b.state, comment.location);
    size_t prefixlength = strlen(prefix);
    std::string body = text.substr(std::min(prefixlength, text.size()));
    bool block = prefix[2] == '[';
    if (block && comment.type == Lexeme::BlockComment)
    {
        // the closing `]`, the `=`s and `]`
        size_t closing = prefixlength - 2;
        body = body.substr(0, body.size() >= closing ? body.size() - closing : 0);
    }

    lua_pushlstring(L, body.data(), body.size());
    setmember(L, object, kCommentTextSlot, L->top - 1);
    lua_pop(L, 1);
    lua_pushstring(L, prefix);
    setmember(L, object, kCommentPrefixSlot, L->top - 1);
    lua_pop(L, 1);

    bool isdoc = strcmp(prefix, "---") == 0 || (block && prefix[3] == '=');
    TValue flag;
    setbvalue(&flag, isdoc);
    setmember(L, object, kCommentIsDocSlot, &flag);
    setmember(L, object, kCommentOwnerSlot, &ownervalue);
    setmember(L, object, kCommentParseSlot, b.parse());
    TValue origin;
    setpvalue(&origin, const_cast<Comment*>(&comment), 0);
    setmember(L, object, kCommentOriginSlot, &origin);

    b.state->origins[&comment] = {comment.location};
    b.remember(&comment);
    b.state->checkmemory(L);
}

void Builder::remember(const void* key)
{
    LuaTable* nodes = identitytable(L, parseindex);
    TValue* slot = luaH_setp(L, nodes, const_cast<void*>(key), 0);
    setobj2t(L, slot, L->top - 1);
    luaC_barriert(L, nodes, L->top - 1);
}

const TValue* Builder::parse()
{
    return luaA_toobject(L, parseindex);
}

// Pushes `location` as two Location objects, its begin and its end, 1-based
static int pushlocation(lua_State* L, LibraryState* library, const Location& location)
{
    const Position* positions[] = {&location.begin, &location.end};
    for (const Position* position : positions)
    {
        LuauObject* object = pushnewobject(L, classof(library, extraclass(kExtraLocation)));
        TValue number;
        setnvalue(&number, double(position->line + 1));
        setmember(L, object, 0, &number);
        setnvalue(&number, double(position->column + 1));
        setmember(L, object, 1, &number);
    }
    return 2;
}

// The location recorded for the C++ node or struct in `object`'s origin slot, or NULL for an object Luwu code made
static const Location* locationof(LibraryState* library, LuauObject* object, int parseslot, int originslot)
{
    DocumentState* state = documentstate(library, object, parseslot);
    const void* origin = originof(object, originslot);
    if (!state || !origin)
        return NULL;
    auto found = state->origins.find(origin);
    return found == state->origins.end() ? NULL : &found->second.location;
}

/*
** Node methods, shared by every node class through the traits
*/

static LuauObject* checknode(lua_State* L, LibraryState* library, const char* method)
{
    if (lua_gettop(L) < 1 || !isnode(library, L->base))
        luaL_error(L, "Node:%s: expected a syntax tree node as 'self', got %s", method, luaL_typename(L, 1));
    return objectvalue(L->base);
}

LuauObject* checknodeself(lua_State* L, ClassId id, const char* method)
{
    LibraryState* library = librarystate(L);
    LuauClass* expected = classof(library, id);
    LuauObject* self = lua_gettop(L) >= 1 && isnode(library, L->base) ? objectvalue(L->base) : NULL;
    bool matches = self && (self->lclass == expected || (expected->istrait && luaR_implements(self->lclass, expected)));
    if (!matches)
        luaL_error(L, "%s: expected %s as 'self', got %s", method, getstr(expected->name), luaL_typename(L, 1));
    return self;
}

// Whether `object`'s Document built it from `origin`: the parse recorded `origin` for `object`'s class
static bool builtfrom(const DocumentState* state, LibraryState* library, const LuauObject* object, const void* origin)
{
    if (!state || !origin)
        return false;
    auto found = state->origins.find(origin);
    return found != state->origins.end() && found->second.id >= 0 && classof(library, found->second.id) == object->lclass;
}

// The parse that built `node`: its Document's parse, or one that `Document:update` replaced after the node was taken out
// of the tree. NULL for a node Luwu code made.
static DocumentState* parseof(LibraryState* library, LuauObject* node)
{
    LuauObject* parse = parseobject(library, node, kParseSlot);
    DocumentState* state = parse ? stateof(parse) : NULL;
    return builtfrom(state, library, node, originof(node, kOriginSlot)) ? state : NULL;
}

const void* trustedorigin(lua_State* L, ClassId id, const char* method)
{
    LuauObject* self = checknodeself(L, id, method);
    LibraryState* library = librarystate(L);
    DocumentState* state = documentstate(library, self, kParseSlot);
    const void* origin = originof(self, kOriginSlot);
    if (!builtfrom(state, library, self, origin))
        return NULL;

    luaD_checkstack(L, 1);
    setobj2s(L, L->top, member(self, kParseSlot));
    incr_top(L);
    return origin;
}

AstNode* trustednode(const DocumentState* state, const void* origin)
{
    if (!state || !origin || state->nodes.count(origin) == 0)
        return NULL;
    return static_cast<AstNode*>(const_cast<void*>(origin));
}

const AstLocal* trustedlocal(lua_State* L, const TValue* binding)
{
    LibraryState* library = librarystate(L);
    if (!ttisobject(binding) || objectvalue(binding)->lclass != classof(library, kClass_Binding))
        return NULL;

    LuauObject* object = objectvalue(binding);
    const void* origin = originof(object, kOriginSlot);
    bool built = builtfrom(documentstate(library, object, kParseSlot), library, object, origin);
    return built ? static_cast<const AstLocal*>(origin) : NULL;
}
static int node_location(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* node = checknode(L, library, "location");
    const Location* location = locationof(library, node, kParseSlot, kOriginSlot);
    if (!location)
        luaL_error(L, "Node:location: this %s wasn't parsed from source, so it has no location", getstr(node->lclass->name));
    return pushlocation(L, library, *location);
}

// Whether `holder` holds `value` in one of its fields, directly or in a NodeList whose entries are built. Gives the list
// and the position in it through `list` and `position` when it's in one.
static bool holds(LibraryState* library, LuauObject* holder, const TValue* value, LuauObject** list, uint32_t* position)
{
    for (uint32_t slot = kFirstFieldSlot; slot < holder->numberofmembers; ++slot)
    {
        if (isreference(library, holder->lclass, slot))
            continue;

        const TValue* field = member(holder, int(slot));
        if (luaO_rawequalObj(field, value))
            return true;
        if (!isnodelist(library, field))
            continue;

        LuauObject* candidate = objectvalue(field);
        LuauStorage* storage = luaR_storage(candidate);
        for (uint32_t i = 0; storage && i < storage->count; ++i)
        {
            TValue entry;
            luaR_storageread(storage, i, &entry);
            if (!luaO_rawequalObj(&entry, value))
                continue;
            if (list)
                *list = candidate;
            if (position)
                *position = i + 1;
            return true;
        }
    }
    return false;
}

// The node recorded as holding `node`, when it still holds it
static LuauObject* confirmedparent(lua_State* L, LibraryState* library, LuauObject* node)
{
    const TValue* parent = member(node, kParentSlot);
    if (!ttisobject(parent))
        return NULL;

    TValue self;
    setobjectvalue(L, &self, node);
    return holds(library, objectvalue(parent), &self, NULL, NULL) ? objectvalue(parent) : NULL;
}

static bool contains(const Location& outer, const Location& inner)
{
    return !(inner.begin < outer.begin) && !(outer.end < inner.end);
}

// Walks down to `target`, building the objects on the way. With `where`, it only enters children whose location holds it.
// Building a child records its parent (Builder::set, Builder::append), so the target's parent is known once this
// reaches the target.
struct Descent
{
    lua_State* L;
    LibraryState* library;
    LuauObject* target;
    const Location* where;
    // The nodes and lists already entered. Luwu code can put one in several places, and it's only walked once.
    std::unordered_set<LuauObject*> seen;
    WalkLimit limit;
    // The first node or list the walk found in a second place
    LuauObject* twice = NULL;

    // Whether the walk down from `from` reaches the target
    bool descend(LuauObject* from, int depth);
    bool fields(LuauObject* from, int depth);
    bool list(LuauObject* list, int depth);
};

bool Descent::fields(LuauObject* from, int depth)
{
    for (uint32_t slot = kFirstFieldSlot; slot < from->lclass->numberofinstancemembers; ++slot)
    {
        if (isreference(library, from->lclass, slot))
            continue;

        TValue field;
        setobj(L, &field, member(from, int(slot)));
        if (isnodelist(library, &field))
        {
            if (descend(objectvalue(&field), depth))
                return true;
            continue;
        }
        if (!isnode(library, &field))
            continue;

        LuauObject* child = objectvalue(&field);
        if (child == target)
            return true;
        const Location* location = locationof(library, child, kParseSlot, kOriginSlot);
        bool enters = !where || !location || contains(*location, *where);
        if (enters && descend(child, depth + 1))
            return true;
    }
    return false;
}

bool Descent::list(LuauObject* list, int depth)
{
    luaR_readycontainer(L, list);
    for (uint32_t i = 0;; ++i)
    {
        LuauStorage* storage = luaR_storage(list);
        if (!storage || i >= storage->count)
            break;
        TValue entry;
        luaR_storageread(storage, i, &entry);
        if (!isnode(library, &entry))
            continue;
        if (objectvalue(&entry) == target)
            return true;
        const Location* location = locationof(library, objectvalue(&entry), kParseSlot, kOriginSlot);
        bool enters = !where || !location || contains(*location, *where);
        if (enters && descend(objectvalue(&entry), depth + 1))
            return true;
    }
    return false;
}

// `from` stays on the stack while `fields` or `list` reads it
bool Descent::descend(LuauObject* from, int depth)
{
    if (limit.exceeded(depth))
        luaL_error(L, "the syntax tree is nested too deeply");
    if (!seen.insert(from).second)
    {
        // the parser itself puts some bindings in two places
        if (!twice && from->lclass != classof(library, kClass_Binding))
            twice = from;
        return false;
    }

    TValue value;
    setobjectvalue(L, &value, from);
    anchor(L, &value);
    spend(L, library);
    bool reached = isnodelist(library, &value) ? list(from, depth) : fields(from, depth);
    lua_pop(L, 1);
    return reached;
}

// The node that holds `node`. When nothing holds it yet, because it was reached some other way than through its parent
// (`uses()`, `declaration()`) or an edit moved it, its document's tree is walked down to it, building only the objects
// whose location holds it, and then the whole tree when its locations don't lead there.
static LuauObject* parentof(lua_State* L, LibraryState* library, LuauObject* node)
{
    if (LuauObject* parent = confirmedparent(L, library, node))
        return parent;

    LuauObject* document = documentobject(library, node, kParseSlot);
    if (!document)
        return NULL;

    const TValue* root = member(document, kDocRootSlot);
    if (!ttisobject(root) || objectvalue(root) == node)
        return NULL;

    // keep both alive: an interrupt can run Luwu code that removes them from the tree
    LuauObject* top = objectvalue(root);
    anchorobject(L, node);
    anchorobject(L, top);
    luaL_checkstack(L, LUA_MINSTACK, "the syntax tree is nested too deeply");

    const Location* where = locationof(library, node, kParseSlot, kOriginSlot);
    Location target = where ? *where : Location();
    bool reached = where && Descent{L, library, node, &target}.descend(top, 0);
    if (!reached)
        Descent{L, library, node, NULL}.descend(top, 0);
    lua_pop(L, 2);
    return confirmedparent(L, library, node);
}

static int node_parent(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* node = checknode(L, library, "parent");
    LuauObject* parent = parentof(L, library, node);
    if (!parent)
        return 0;

    lua_settop(L, 0);
    TValue value;
    setobjectvalue(L, &value, parent);
    pushtvalue(L, &value);
    return 1;
}

// `Node:ancestors(depth)`: a query producing the node's parent, then its parent, up to the root or `depth` nodes up
static int node_ancestors(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* node = checknode(L, library, "ancestors");
    int depth = lua_isnoneornil(L, 2) ? INT_MAX : luaL_checkinteger(L, 2);
    luaL_argcheck(L, depth >= 1, 2, "expected a depth of at least 1");
    // keep the node on the stack so the garbage collector can't free it
    lua_settop(L, 1);
    lua_newtable(L);
    int count = 0;
    // Luwu code can put a node inside itself, so stop at the first node seen twice
    std::unordered_set<LuauObject*> seen;
    for (LuauObject* parent = parentof(L, library, node); parent && count < depth; parent = parentof(L, library, parent))
    {
        if (!seen.insert(parent).second)
            break;
        TValue value;
        setobjectvalue(L, &value, parent);
        pushtvalue(L, &value);
        lua_rawseti(L, 2, ++count);
        spend(L, library);
    }
    return pushquery(L);
}

// Pushes the NodeList holding `node` and its position there, or two nils
static int pushsiblings(lua_State* L, LibraryState* library, LuauObject* node)
{
    LuauObject* parent = parentof(L, library, node);
    LuauObject* list = NULL;
    uint32_t position = 0;
    TValue self;
    setobjectvalue(L, &self, node);
    if (!parent || !holds(library, parent, &self, &list, &position) || !list)
    {
        lua_pushnil(L);
        lua_pushnil(L);
        return 2;
    }

    TValue value;
    setobjectvalue(L, &value, list);
    pushtvalue(L, &value);
    lua_pushnumber(L, double(position));
    return 2;
}

static int node_siblings(lua_State* L)
{
    LibraryState* library = librarystate(L);
    return pushsiblings(L, library, checknode(L, library, "siblings"));
}

// Luwu ast library: a node's source is the text it was parsed from. Edited and new nodes can't be printed yet.
// `node:original()`: the node's text as it was parsed
static int node_original(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* node = checknode(L, library, "original");
    const Location* location = locationof(library, node, kParseSlot, kOriginSlot);
    DocumentState* state = documentstate(library, node, kParseSlot);
    if (!location || !state)
        luaL_error(L, "Node:original: this %s wasn't parsed from source, so it has no original text", getstr(node->lclass->name));

    std::string text = sourceof(*state, *location);
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

static int node_tostring(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* node = checknode(L, library, "__tostring");
    const char* name = getstr(node->lclass->name);
    const Location* location = locationof(library, node, kParseSlot, kOriginSlot);
    DocumentState* state = documentstate(library, node, kParseSlot);
    if (!location || !state)
    {
        lua_pushfstring(L, "%s (not from source)", name);
        return 1;
    }

    std::string text = sourceof(*state, *location);
    std::string firstline = text.substr(0, text.find('\n'));
    bool cut = firstline.size() > kLabelSourceLength || firstline.size() < text.size();
    if (firstline.size() > kLabelSourceLength)
        firstline.resize(kLabelSourceLength);
    lua_pushfstring(
        L, "%s at %d:%d: %s%s", name, int(location->begin.line + 1), int(location->begin.column + 1), firstline.c_str(), cut ? "..." : ""
    );
    return 1;
}

/*
** inspect: the tree in constructor form
*/

struct Inspector
{
    lua_State* L;
    LibraryState* library;
    std::string out;
    std::unordered_set<LuauObject*> printedbindings;
    // The nodes, lists and tables being shown. One found inside itself shows as `{...}`.
    std::unordered_set<const void*> open;
    WalkLimit limit;
    TextLimit textlimit;

    void indent(int depth)
    {
        out.append(size_t(depth) * 4, ' ');
    }

    void string(const TValue* value)
    {
        out += '"';
        for (const char* c = svalue(value); *c; ++c)
        {
            if (*c == '"' || *c == '\\')
                out += '\\';
            if (*c == '\n')
            {
                out += "\\n";
                continue;
            }
            out += *c;
        }
        out += '"';
    }

    bool isbinding(LuauObject* object)
    {
        return strcmp(getstr(object->lclass->name), "Binding") == 0;
    }

    bool isidentifier(LuauObject* object)
    {
        return library->identifier >= 0 && object->lclass == classof(library, library->identifier);
    }

    // Whether a field shows: nil, false and empty lists are left out, except an Identifier's `binding` and `builtin`
    bool shows(LuauObject* holder, const char* name, const TValue* value)
    {
        bool identityfield = isidentifier(holder) && (strcmp(name, "binding") == 0 || strcmp(name, "builtin") == 0);
        if (identityfield)
            return true;
        if (ttisnil(value) || (ttisboolean(value) && !bvalue(value)))
            return false;
        if (isnodelist(library, value))
        {
            luaR_readycontainer(L, objectvalue(value));
            LuauStorage* storage = luaR_storage(objectvalue(value));
            return storage && storage->count > 0;
        }
        return true;
    }

    void value(const TValue* value, int depth, bool reference)
    {
        if (limit.exceeded(depth))
            luaL_error(L, "Node:inspect: the tree is nested too deeply");
        textlimit.check(L, "Node:inspect", out.size());
        if (ttisnil(value))
            out += "nil";
        else if (ttisboolean(value))
            out += bvalue(value) ? "true" : "false";
        else if (ttisnumber(value))
        {
            char buffer[64];
            snprintf(buffer, sizeof(buffer), "%.14g", nvalue(value));
            out += buffer;
        }
        else if (ttisstring(value))
            string(value);
        else if (isnodelist(library, value))
            list(objectvalue(value), depth);
        else if (isnode(library, value))
            node(objectvalue(value), depth, reference);
        else if (ttistable(value))
            table(hvalue(value), depth);
        else
            out += luaT_objtypename(L, value);
    }

    void list(LuauObject* list, int depth)
    {
        if (!open.insert(list).second)
        {
            out += "{...}";
            return;
        }
        anchorobject(L, list);
        spend(L, library);
        luaR_readycontainer(L, list);
        out += "{\n";
        // showing an entry can fill other lists, which can change this one
        for (uint32_t i = 0;; ++i)
        {
            LuauStorage* storage = luaR_storage(list);
            if (!storage || i >= storage->count)
                break;
            TValue entry;
            luaR_storageread(storage, i, &entry);
            indent(depth + 1);
            value(&entry, depth + 1, false);
            out += ",\n";
        }
        indent(depth);
        out += "}";
        open.erase(list);
        lua_pop(L, 1);
    }

    void table(LuaTable* table, int depth)
    {
        if (!open.insert(table).second)
        {
            out += "{...}";
            return;
        }
        TValue held;
        sethvalue(L, &held, table);
        anchor(L, &held);
        spend(L, library);
        out += "{ ";
        for (int i = 1;; ++i)
        {
            TValue item;
            setobj(L, &item, luaH_getnum(table, i));
            if (ttisnil(&item))
                break;
            if (i > 1)
                out += ", ";
            value(&item, depth + 1, false);
        }
        out += " }";
        open.erase(table);
        lua_pop(L, 1);
    }

    void node(LuauObject* node, int depth, bool reference)
    {
        bool printed = isbinding(node) && printedbindings.count(node);
        if (reference || printed)
        {
            int nameslot = fieldslot(L, node->lclass, "name");
            out += '@';
            if (nameslot >= 0 && ttisstring(member(node, nameslot)))
                out += svalue(member(node, nameslot));
            return;
        }
        if (isbinding(node))
            printedbindings.insert(node);
        if (!open.insert(node).second)
        {
            out += getstr(node->lclass->name);
            out += " {...}";
            return;
        }

        anchorobject(L, node);
        spend(L, library);
        out += getstr(node->lclass->name);
        std::string fields;
        bool any = false;
        out += " {";
        for (uint32_t slot = kFirstFieldSlot; slot < node->lclass->numberofinstancemembers; ++slot)
        {
            const char* name = getstr(node->lclass->offsettomember[slot]);
            const TValue* field = member(node, int(slot));
            if (!shows(node, name, field))
                continue;

            // a const field that holds a Binding points to a declaration elsewhere
            bool isreference = (node->lclass->memberflags[slot] & LBC_CLASSMEMBER_CONST) && isnode(library, field) && !ttisnil(field);
            out += any ? "\n" : "\n";
            indent(depth + 1);
            out += name;
            out += " = ";
            value(field, depth + 1, isreference);
            out += ",";
            any = true;
        }
        if (any)
        {
            out += "\n";
            indent(depth);
        }
        out += "}";
        open.erase(node);
        lua_pop(L, 1);
    }
};

static int node_inspect(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* node = checknode(L, library, "inspect");
    Inspector inspector{L, library, {}, {}, {}};
    inspector.node(node, 0, false);
    lua_pushlstring(L, inspector.out.data(), inspector.out.size());
    return 1;
}

/*
** Printing: a document or node back to source text. A node whose fields still hold what they were built with prints
** exactly as written, comments included. A changed node keeps its text around the changes: a replaced child is
** spliced in from its own source, list entries are inserted and removed around the ones kept, and a changed field is
** written where the schema says its token is (kFieldWrites). An optional token is added or removed. Nodes made with
** constructors don't print yet.
*/

// The bytes [begin, end) of a document's source that printing replaces with `text`
struct Edit
{
    size_t begin;
    size_t end;
    std::string text;
    // written by a field's spelling, which wins over a child's edit at the same place
    bool field = false;
};

static const char* const kNewNodeMessage =
    "making new nodes this way isn't supported yet, create new nodes with ast.expr(source) instead";

// For each of a list's current entries, the index of the original entry it keeps, or -1: the longest run of entries
// both lists have in the same order, starting as early in `current` as it can. Every original entry is a different
// node, so that run is the longest increasing run of the original indexes of the current entries. Finding it this way
// takes O(n log n) time and linear memory. Comparing every pair of entries takes O(m * n) of both.
static std::vector<long> keptentries(const std::vector<TValue>& original, const std::vector<TValue>& current)
{
    std::unordered_map<const LuauObject*, long> indexes;
    for (size_t i = 0; i < original.size(); ++i)
        indexes[objectvalue(&original[i])] = long(i);

    size_t n = current.size();
    std::vector<long> was(n, -1);
    for (size_t j = 0; j < n; ++j)
    {
        auto found = ttisobject(&current[j]) ? indexes.find(objectvalue(&current[j])) : indexes.end();
        if (found != indexes.end())
            was[j] = found->second;
    }

    // From the back. Of the runs of length k + 1, heads[k] starts the one whose first original index is largest: more
    // entries before it can extend that run. Those indexes fall as k grows.
    std::vector<size_t> heads;
    std::vector<long> next(n, -1);
    for (size_t j = n; j-- > 0;)
    {
        if (was[j] < 0)
            continue;

        auto longer = std::partition_point(
            heads.begin(),
            heads.end(),
            [&](size_t head)
            {
                return was[head] > was[j];
            }
        );
        if (longer != heads.begin())
            next[j] = long(*(longer - 1));
        if (longer == heads.end())
            heads.push_back(j);
        else
            *longer = j;
    }

    std::vector<long> keptat(n, -1);
    for (long j = heads.empty() ? -1 : long(heads.back()); j >= 0; j = next[size_t(j)])
        keptat[size_t(j)] = was[size_t(j)];
    return keptat;
}

static std::string stringof(const TValue* value);

// How tightly an expression holds the operators around it, on the scale of Parser.cpp's binary priorities. Each side
// counts every expression along that edge: `t is number / y` is a `/`, but `is` is what an operator to its left meets.
struct Grip
{
    // An operator to its left takes part of it apart unless that operator's right priority is lower than this
    int left;
    // An operator after it goes inside it when that operator's left priority is higher than this. 0 when the expression
    // takes everything after it, as the `else` branch of an `if` expression does.
    int right;
    bool comparison;
    // True when the expression ends in the type of a cast. The parser reads a following `<` or `?` as part of that type.
    bool endsintype;
};

// Names, calls, literals and anything else no operator can split
constexpr int kAtomGrip = 100;
constexpr Grip kAtom = {kAtomGrip, kAtomGrip, false, false};
// The priority `-`, `not`, `#` and `<-` parse their operand with (Parser.cpp, unaryPriority)
constexpr int kUnaryGrip = 8;

struct Printer
{
    lua_State* L;
    LibraryState* library;
    const char* method;
    // whether each node prints exactly as written; a node is marked clean while it's checked, so a cycle ends
    std::unordered_map<LuauObject*, bool> clean;
    // The objects built from a parse whose own fields or entries changed
    struct Changes
    {
        // where each one is in the parse's source
        std::vector<std::pair<size_t, size_t>> ranges;
        // Set when another document's update took a changed one. That object has no place in this parse's source.
        bool elsewhere = false;
    };
    // The changes for each parse. A list nothing filled holds objects other methods may have built and changed
    // (`binding:uses()`), and these say whether it has to be filled and compared.
    std::unordered_map<const DocumentState*, Changes> changed;
    // how many text and isclean calls are running, so a long chain of nodes raises instead of overflowing the C stack
    int depth = 0;
    WalkLimit limit;
    // The text of nodes that appear in several places, so each is only printed once
    std::unordered_map<LuauObject*, std::string> texts;
    std::unordered_set<LuauObject*> printed;
    // the nodes being printed, to find one that's inside itself
    std::unordered_set<LuauObject*> open;
    // the grip of each node asked about, to work each out once
    std::unordered_map<LuauObject*, Grip> grips;
    // how many bytes of text the unfinished calls to `text` have built
    size_t held = 0;
    TextLimit textlimit;
    static constexpr const char* kTooDeepMessage = "the syntax tree is nested too deeply";

    struct DepthGuard
    {
        Printer& printer;

        // The error leaves out the node's path: past the limit it's thousands of characters, which would cut the
        // message off
        explicit DepthGuard(Printer& printer)
            : printer(printer)
        {
            if (printer.limit.exceeded(++printer.depth))
                luaL_error(printer.L, "%s: %s", printer.method, kTooDeepMessage);
        }

        ~DepthGuard()
        {
            --printer.depth;
        }
    };

    l_noret fail(const std::string& path, const std::string& what)
    {
        luaL_error(L, "%s: %s: %s", method, path.c_str(), what.c_str());
    }

    // The values `object`'s fields or entries started with, or NULL when it wasn't built from a parse
    LuaTable* originalsof(LuauObject* object, int parseslot)
    {
        LuauObject* parse = parseobject(library, object, parseslot);
        if (!parse)
            return NULL;

        LuaTable* originals = hvalue(member(parse, kParseOriginalsSlot));
        TValue key;
        setobjectvalue(L, &key, object);
        const TValue* found = luaH_get(originals, &key);
        return ttistable(found) ? hvalue(found) : NULL;
    }

    // The value field `slot` started with. A node built from the parse with no fields set has no snapshot: all of its
    // fields started nil.
    static const TValue* originalof(LuaTable* originals, int slot)
    {
        return originals ? luaH_getnum(originals, slot) : luaO_nilobject;
    }

    // Where `node` is in the source of the parse that built it, when one did
    bool placeof(LuauObject* node, DocumentState** state, size_t* begin, size_t* end)
    {
        *state = parseof(library, node);
        if (!*state)
            return false;

        const Location& location = originrecord(node, **state).location;
        *begin = byteoffset(**state, location.begin);
        *end = std::max(*begin, byteoffset(**state, location.end));
        return true;
    }

    std::vector<TValue> entriesof(LuauObject* list)
    {
        luaR_readycontainer(L, list);
        std::vector<TValue> entries;
        LuauStorage* storage = luaR_storage(list);
        for (uint32_t i = 0; storage && i < storage->count; ++i)
        {
            TValue entry;
            luaR_storageread(storage, i, &entry);
            entries.push_back(entry);
        }
        return entries;
    }

    std::vector<TValue> originalentries(LuauObject* list)
    {
        LuaTable* originals = originalsof(list, kListParseSlot);
        std::vector<TValue> entries;
        for (int i = 1; originals && !ttisnil(luaH_getnum(originals, i)); ++i)
            entries.push_back(*luaH_getnum(originals, i));
        return entries;
    }

    bool isclean(const TValue* value)
    {
        if (isnodelist(library, value))
            return listclean(objectvalue(value));
        if (!isnode(library, value))
            return true;

        LuauObject* node = objectvalue(value);
        auto known = clean.find(node);
        if (known != clean.end())
            return known->second;

        DepthGuard guard(*this);
        clean[node] = true;
        bool result = nodeclean(node);
        clean[node] = result;
        return result;
    }

    bool nodeclean(LuauObject* node)
    {
        DocumentState* state = NULL;
        size_t begin = 0;
        size_t end = 0;
        LuaTable* originals = originalsof(node, kParseSlot);
        if (!placeof(node, &state, &begin, &end))
            return false;

        for (uint32_t slot = kFirstFieldSlot; slot < node->lclass->numberofinstancemembers; ++slot)
        {
            if (isreference(library, node->lclass, slot))
                continue;
            const TValue* now = member(node, int(slot));
            bool same = luaO_rawequalObj(now, originalof(originals, int(slot)));
            if (!same || !isclean(now))
                return false;
        }
        return true;
    }

    bool fieldschanged(LuauObject* node, LuaTable* originals)
    {
        for (uint32_t slot = kFirstFieldSlot; slot < node->lclass->numberofinstancemembers; ++slot)
        {
            bool skipped = isreference(library, node->lclass, slot);
            if (!skipped && !luaO_rawequalObj(member(node, int(slot)), originalof(originals, int(slot))))
                return true;
        }
        return false;
    }

    bool entrieschanged(LuauObject* list)
    {
        // A list nothing filled holds what the parse gave it. Filling it here would add keys to the `originals` table
        // changedranges is walking.
        if (ttislightuserdata(member(list, kListPendingSlot)))
            return false;

        std::vector<TValue> now = entriesof(list);
        std::vector<TValue> then = originalentries(list);
        if (now.size() != then.size())
            return true;
        for (size_t i = 0; i < now.size(); ++i)
        {
            if (!luaO_rawequalObj(&now[i], &then[i]))
                return true;
        }
        return false;
    }

    // The changes to the objects built from `parse`, from its `originals`
    const Changes& changesof(LuauObject* parse)
    {
        const DocumentState* state = stateof(parse);
        LuauObject* document = objectvalue(member(parse, kParseDocumentSlot));
        auto known = changed.find(state);
        if (known != changed.end())
            return known->second;

        Changes changes;
        luaL_checkstack(L, 3, "the syntax tree is nested too deeply");
        pushtvalue(L, member(parse, kParseOriginalsSlot));
        lua_pushnil(L);
        while (lua_next(L, -2))
        {
            const TValue* key = luaA_toobject(L, -2);
            LuauObject* object = ttisobject(key) ? objectvalue(key) : NULL;
            bool islist = isnodelist(library, key);
            bool moved = object && (islist ? entrieschanged(object) : fieldschanged(object, hvalue(luaA_toobject(L, -1))));
            if (moved)
                addchange(changes, state, document, islist ? member(object, kListOwnerSlot) : key);
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
        return changed[state] = std::move(changes);
    }

    // Records where `changedvalue`, a node built from `document` whose fields or entries changed, is in `state`'s source
    void addchange(Changes& changes, const DocumentState* state, LuauObject* document, const TValue* changedvalue)
    {
        LuauObject* placed = ttisobject(changedvalue) ? objectvalue(changedvalue) : NULL;
        if (!placed || documentobject(library, placed, kParseSlot) != document)
        {
            changes.elsewhere = true;
            return;
        }

        // an update moves the nodes in the tree onto a new parse, and leaves the ones removed from it on the old one
        DocumentState* where = NULL;
        size_t begin = 0;
        size_t end = 0;
        if (placeof(placed, &where, &begin, &end) && where == state)
            changes.ranges.push_back({begin, end});
    }

    bool listclean(LuauObject* list)
    {
        // a list nothing filled still holds what the parse gave it, unless an object inside it was reached another way
        // and changed: then it's filled, which reuses those objects, and compared like any other
        if (ttislightuserdata(member(list, kListPendingSlot)))
        {
            const TValue* owner = member(list, kListOwnerSlot);
            DocumentState* state = NULL;
            size_t begin = 0;
            size_t end = 0;
            LuauObject* parse = parseobject(library, list, kListParseSlot);
            if (!parse || !ttisobject(owner) || !placeof(objectvalue(owner), &state, &begin, &end))
                return true;

            const Changes& changes = changesof(parse);
            bool touched = changes.elsewhere;
            for (const auto& range : changes.ranges)
                touched = touched || (range.first >= begin && range.second <= end);
            if (!touched)
                return true;
        }

        std::vector<TValue> now = entriesof(list);
        std::vector<TValue> then = originalentries(list);
        if (now.size() != then.size())
            return false;
        for (size_t i = 0; i < now.size(); ++i)
        {
            if (!luaO_rawequalObj(&now[i], &then[i]) || !isclean(&now[i]))
                return false;
        }
        return true;
    }

    std::string fieldname(LuauObject* node, uint32_t slot)
    {
        TString* name = node->lclass->offsettomember[slot];
        return name ? getstr(name) : "?";
    }

    void hold(size_t size)
    {
        held += size;
        textlimit.check(L, method, held);
    }

    // The text `value`, a node, prints as. Printing never runs the host's interrupt: it reads fields and entries across
    // these calls, and an interrupt could change them. Its work is bounded by the nodes and the size of the text.
    std::string text(const TValue* value, const std::string& path)
    {
        if (!isnode(library, value))
            fail(path, std::string("expected a node, got ") + luaT_objtypename(L, value));

        LuauObject* node = objectvalue(value);
        auto known = texts.find(node);
        if (known != texts.end())
        {
            hold(known->second.size());
            return known->second;
        }

        DepthGuard guard(*this);
        DocumentState* state = NULL;
        size_t begin = 0;
        size_t end = 0;
        if (!placeof(node, &state, &begin, &end))
            fail(path, kNewNodeMessage);
        if (!open.insert(node).second)
        {
            const Position& start = originrecord(node, *state).location.begin;
            luaL_error(
                L, "%s: the %s at %d:%d is inside itself", method, getstr(node->lclass->name), int(start.line + 1), int(start.column + 1)
            );
        }

        const size_t outer = held;
        std::string result = spliced(node, *state, begin, end, path);
        open.erase(node);
        held = outer;
        hold(result.size());
        if (!printed.insert(node).second)
            texts[node] = result;
        return result;
    }

    // A Document's code as it is now: all of `state`'s source with the changes to `root`, the Document's root, made
    std::string documenttext(LuauObject* root, DocumentState& state)
    {
        // Another document's update takes every node in that document's tree. That includes this root when Luwu code
        // put it there.
        DocumentState* where = NULL;
        size_t begin = 0;
        size_t end = 0;
        if (!placeof(root, &where, &begin, &end) || where != &state)
            fail("root", "this document's root belongs to another document after that document's update");
        return spliced(root, state, 0, state.source.size(), "root");
    }

    // `node`'s text, the bytes [begin, end) of `state`'s source with its changes made
    std::string spliced(LuauObject* node, DocumentState& state, size_t begin, size_t end, const std::string& path)
    {
        TValue nodevalue;
        setobjectvalue(L, &nodevalue, node);
        if (isclean(&nodevalue))
            return std::string(state.source.substr(begin, end - begin));

        LuaTable* originals = originalsof(node, kParseSlot);

        std::vector<Edit> edits;
        for (uint32_t slot = kFirstFieldSlot; slot < node->lclass->numberofinstancemembers; ++slot)
        {
            if (isreference(library, node->lclass, slot))
                continue;

            const TValue* now = member(node, int(slot));
            const TValue* then = originalof(originals, int(slot));
            // a new operator can need parentheses around an operand that didn't change
            bool recheck = isnode(library, now) && (reshaped(node) || reshaped(objectvalue(now)));
            if (luaO_rawequalObj(now, then) && isclean(now) && !recheck)
                continue;

            std::string fieldpath = path + "." + fieldname(node, slot);
            if (isnodelist(library, then) || isnodelist(library, now))
                listedits(then, now, state, edits, fieldpath);
            else if (isnode(library, then))
                childedit(node, fieldname(node, slot), then, now, state, edits, fieldpath);
            else if (isnode(library, now))
                fail(fieldpath, "adding a node where the source had none isn't supported yet");
            else
                writefield(node, slot, then, state, edits, fieldpath);
        }
        std::string result = applied(state, begin, end, edits, path);
        if (isa(node, kClass_Try))
            checktryoperand(node, result, path);
        return result;
    }

    // Luwu try expressions: raises when `written`, the text of the Try `node`, can't be read back as that `try`. `try` is
    // a contextual keyword. `try { 1 }` and `try (x)` call a function with that name, even when the parentheses were added.
    // The tokens accepted here are Parser::tryExpressionFollows's in a Luwu file.
    void checktryoperand(LuauObject* node, const std::string& written, const std::string& path)
    {
        Allocator allocator;
        AstNameTable names(allocator);
        Lexer lexer(written.data(), written.size(), names);
        lexer.setSkipComments(true);
        if (lexer.next().type != Lexeme::Name || AstName(lexer.current().name) != "try")
            return;

        const Lexeme next = lexer.lookahead();
        bool matcharms = false;
        const TValue* operand = field(node, "expr");
        if (isnode(library, operand) && isa(objectvalue(operand), kClass_MatchExpr))
            matcharms = next.type == Lexeme::Name && AstName(next.name) == "match";

        bool taken = false;
        // switches on an int because the '#' and '.' tokens have no Lexeme::Type name
        switch (int(next.type))
        {
        case Lexeme::Number:
        case Lexeme::ReservedNil:
        case Lexeme::ReservedTrue:
        case Lexeme::ReservedFalse:
        case Lexeme::ReservedNot:
        case '#':
        case Lexeme::Dot3:
        case Lexeme::InterpStringBegin:
        case Lexeme::InterpStringSimple:
        case Lexeme::Name:
        case Lexeme::ReservedFunction:
        case Lexeme::ReservedIf:
        case Lexeme::ReservedDo:
            taken = true;
            break;
        case '.':
        {
            const Lexeme second = lexer.lookaheadSecond();
            taken = second.type == '(' || second.type == '{';
            break;
        }
        default:
            break;
        }

        if (!taken || matcharms)
            fail(path + ".expr", "an expression that starts with " + next.toString() + " can't be written after 'try'");
    }

    // The edit for a child node that changed or was replaced. When the child is where one of `node`'s spellers writes
    // (the binding `x` that is also the key in `.{ x }`), the speller writes both.
    void childedit(
        LuauObject* node,
        const std::string& slotname,
        const TValue* then,
        const TValue* now,
        DocumentState& state,
        std::vector<Edit>& edits,
        const std::string& path
    )
    {
        if (ttisnil(now))
            fail(path, "removing a node this way isn't supported yet");

        DocumentState* childstate = NULL;
        size_t childbegin = 0;
        size_t childend = 0;
        if (!placeof(objectvalue(then), &childstate, &childbegin, &childend) || childstate != &state)
            fail(path, "the node it replaced isn't from this document");

        if (const FieldWrite* write = spellerat(node, state, childbegin, childend))
        {
            edits.push_back({childbegin, childend, write->speller(*this, node, path), true});
            return;
        }

        std::string written = text(now, path);
        if (wraps(node, slotname, then, now))
            written = "(" + written + ")";
        edits.push_back({childbegin, childend, glued(state, childbegin, childend, written)});
    }

    bool isa(LuauObject* node, ClassId id)
    {
        return node->lclass == classof(library, id);
    }

    // Whether `node`'s own operator changed, which changes how tightly it binds
    bool reshaped(LuauObject* node)
    {
        if (!parseof(library, node))
            return false;
        if (isa(node, kClass_Number))
            return haschanged(node, "value");
        return fieldslot(L, node->lclass, "op") >= 0 && haschanged(node, "op");
    }

    // The priorities of `node`, a Binary, from the operator it has now
    std::optional<Parser::BinaryOpPriority> prioritiesof(LuauObject* node)
    {
        DocumentState* state = parseof(library, node);
        int slot = fieldslot(L, node->lclass, "op");
        const FieldWrite* write = state && slot >= 0 ? fieldwrite(originrecord(node, *state), slot) : nullptr;
        const std::string op = stringof(field(node, "op"));
        for (int i = 0; write && i < write->wordcount; ++i)
        {
            if (op != write->words[2 * i])
                continue;

            for (int candidate = 0; candidate < AstExprBinary::Op__Count; ++candidate)
            {
                if (toString(AstExprBinary::Op(candidate)) == write->words[2 * i + 1])
                    return Parser::binaryOpPriority(AstExprBinary::Op(candidate));
            }
        }
        return std::nullopt;
    }

    // Whether field `slot` of `node` needs parentheses around its new value `now`. `then` is the field's old value.
    bool wraps(LuauObject* node, const std::string& slot, const TValue* then, const TValue* now)
    {
        LuauObject* child = objectvalue(now);
        bool changed = !luaO_rawequalObj(then, now) || reshaped(node) || reshaped(child);
        return needsparentheses(node, slot, child, gripof(child), changed);
    }

    // The grip of the operand in field `slot` of `node`, as it prints: parentheses make it an atom
    Grip operandgrip(LuauObject* node, const char* slot)
    {
        const TValue* now = field(node, slot);
        if (!isnode(library, now))
            return kAtom;

        const TValue* then = originalof(originalsof(node, kParseSlot), fieldslot(L, node->lclass, slot));
        return wraps(node, slot, then, now) ? kAtom : gripof(objectvalue(now));
    }

    // Whether `node` is a comparison: a comparison operator next to it would join it into a chain
    bool compares(LuauObject* node)
    {
        if (isa(node, kClass_CompareChain) || isa(node, kClass_Is) || isa(node, kClass_Implements))
            return true;
        if (!isa(node, kClass_Binary))
            return false;

        const int comparison = Parser::binaryOpPriority(AstExprBinary::CompareEq).left;
        std::optional<Parser::BinaryOpPriority> priority = prioritiesof(node);
        return priority && priority->left == comparison && priority->right == comparison;
    }

    // `return`, `break`, or `continue` where a value goes, as after `or`
    bool isleave(LuauObject* node)
    {
        return isa(node, kClass_Return) || isa(node, kClass_Break) || isa(node, kClass_Continue);
    }

    Grip gripof(LuauObject* node)
    {
        auto known = grips.find(node);
        if (known != grips.end())
            return known->second;

        DepthGuard guard(*this);
        Grip grip = workoutgrip(node);
        grips.emplace(node, grip);
        return grip;
    }

    Grip workoutgrip(LuauObject* node)
    {
        const int comparison = Parser::binaryOpPriority(AstExprBinary::CompareEq).left;

        if (isa(node, kClass_Binary))
        {
            std::optional<Parser::BinaryOpPriority> priority = prioritiesof(node);
            if (!priority)
                return kAtom;

            Grip left = operandgrip(node, "left");
            Grip right = operandgrip(node, "right");
            return {
                std::min<int>(priority->left, left.left),
                std::min<int>(priority->right, right.right),
                compares(node),
                right.endsintype,
            };
        }
        if (isa(node, kClass_CompareChain))
        {
            const TValue* operands = field(node, "operands");
            std::vector<TValue> entries = isnodelist(library, operands) ? entriesof(objectvalue(operands)) : std::vector<TValue>{};
            if (entries.empty() || !isnode(library, &entries.front()) || !isnode(library, &entries.back()))
                return {comparison, comparison, true, false};

            Grip first = gripof(objectvalue(&entries.front()));
            Grip last = gripof(objectvalue(&entries.back()));
            return {std::min(comparison, first.left), std::min(comparison, last.right), true, last.endsintype};
        }
        // an operator after a pattern applies to the whole `is` expression
        if (isa(node, kClass_Is) || isa(node, kClass_Implements))
            return {std::min(comparison, operandgrip(node, "value").left), kAtomGrip, true, false};
        if (isa(node, kClass_Unary) || isa(node, kClass_Pop))
        {
            Grip operand = operandgrip(node, isa(node, kClass_Unary) ? "operand" : "container");
            return {kAtomGrip, std::min(kUnaryGrip, operand.right), false, operand.endsintype};
        }
        if (isa(node, kClass_Cast))
            return {operandgrip(node, "expr").left, kAtomGrip, false, true};
        if (isa(node, kClass_Number))
        {
            const TValue* value = field(node, "value");
            bool negative = ttisnumber(value) && std::signbit(nvalue(value));
            return negative ? Grip{kAtomGrip, kUnaryGrip, false, false} : kAtom;
        }
        // `x ? v` and `x ? case ...` bind looser than every operator
        if (isa(node, kClass_OkCoalesce))
            return {0, 0, false, false};
        if (isa(node, kClass_MatchExpr))
        {
            const TValue* skipsok = field(node, "skipsok");
            bool startswithvalue = ttisboolean(skipsok) && bvalue(skipsok);
            return {startswithvalue ? 0 : kAtomGrip, 0, false, false};
        }
        // An expression opened by a keyword, such as `if` or `do`, also takes the operators written after the expression
        bool open = isa(node, kClass_IfExpr) || isa(node, kClass_DoExpr) || isa(node, kClass_Try) || isleave(node);
        return open ? Grip{kAtomGrip, 0, false, false} : kAtom;
    }

    // Whether `child`, written as the operand on the left of the operator `op`, needs parentheses
    static bool splitsleft(const Grip& grip, const Parser::BinaryOpPriority& priority, bool lessthan)
    {
        bool readsgenerics = lessthan && grip.endsintype;
        return grip.right < priority.left || readsgenerics;
    }

    // Whether `child`, written as the operand on the right of an operator, needs parentheses. `changed` is false for an
    // operand the source already had there: an `if` expression there takes nothing it didn't take before.
    static bool splitsright(const Grip& grip, const Parser::BinaryOpPriority& priority, bool changed)
    {
        return grip.left <= priority.right || (changed && grip.right == 0);
    }

    // Whether `child` needs parentheses to stay one operand as field `slot` of `parent`. `changed` is false when the
    // source already had `child` there under the same operator, though something inside it may have changed.
    bool needsparentheses(LuauObject* parent, const std::string& slot, LuauObject* child, const Grip& grip, bool changed)
    {
        const int comparison = Parser::binaryOpPriority(AstExprBinary::CompareEq).left;

        if (isa(parent, kClass_Binary))
        {
            std::optional<Parser::BinaryOpPriority> priority = prioritiesof(parent);
            if (!priority)
                return false;
            // `a < b < c` is a chain, which compares `b` twice and `a` with `b`
            if (changed && grip.comparison && compares(parent))
                return true;

            if (slot == "left")
            {
                // `(x is T) .. y` reads better than `x is T .. y` and means the same
                bool pattern = changed && priority->left > comparison && (isa(child, kClass_Is) || isa(child, kClass_Implements));
                return pattern || splitsleft(grip, *priority, stringof(field(parent, "op")) == "lt");
            }

            // `x or return v` needs no parentheses, under `and` neither
            if (isleave(child) && priority->right < comparison)
                return false;
            return splitsright(grip, *priority, changed);
        }

        bool unary = (isa(parent, kClass_Unary) && slot == "operand") || (isa(parent, kClass_Pop) && slot == "container");
        if (unary)
            return grip.left <= kUnaryGrip || (changed && grip.right == 0);

        if (isa(parent, kClass_Cast) && slot == "expr")
            return grip.left < kAtomGrip || grip.right < kAtomGrip || grip.endsintype;

        bool matched = (isa(parent, kClass_Is) || isa(parent, kClass_Implements)) && slot == "value";
        if (matched)
            return (changed && grip.comparison) || grip.right < comparison;

        if (isa(parent, kClass_OkCoalesce) && slot == "left")
            return grip.right == 0 || grip.endsintype;

        // what a call, `.`, `[` or `?` can follow without parentheses
        bool prefixslot = (isa(parent, kClass_Call) && slot == "callee") || (isa(parent, kClass_MethodCall) && slot == "object")
            || (isa(parent, kClass_Property) && slot == "object") || (isa(parent, kClass_Index) && slot == "object")
            || (isa(parent, kClass_Instantiate) && slot == "expr") || (isa(parent, kClass_OkTest) && slot == "expr");
        if (!prefixslot)
            return false;

        bool prefix = isa(child, kClass_Identifier) || isa(child, kClass_Property) || isa(child, kClass_Index) || isa(child, kClass_Call)
            || isa(child, kClass_MethodCall) || isa(child, kClass_Group) || isa(child, kClass_Instantiate);
        // `x?.y` is one step of a chain, while the test `x?` needs `(x?).y`
        if (isa(child, kClass_OkTest))
        {
            const TValue* chainstep = field(child, "ischainstep");
            prefix = ttisboolean(chainstep) && bvalue(chainstep);
        }
        return !prefix;
    }

    // What `state` recorded when it built `node`, which placeof has checked it did
    const DocumentState::Origin& originrecord(LuauObject* node, const DocumentState& state)
    {
        auto found = state.origins.find(originof(node, kOriginSlot));
        LUAU_ASSERT(found != state.origins.end());
        return found->second;
    }

    // How field `slot` of a node built from `origin` is written, or NULL when printing can't write it
    static const FieldWrite* fieldwrite(const DocumentState::Origin& origin, int slot)
    {
        for (int i = 0; i < kFieldWriteCount; ++i)
        {
            const FieldWrite& write = kFieldWrites[i];
            bool fromsource = write.source < 0 || write.source == origin.source;
            if (write.id == origin.id && write.slot == slot && fromsource)
                return &write;
        }
        return NULL;
    }

    // The field of `node` whose speller writes the bytes [begin, end), or NULL
    const FieldWrite* spellerat(
        LuauObject* node,
        DocumentState& state,
        size_t begin,
        size_t end
    )
    {
        const DocumentState::Origin& origin = originrecord(node, state);
        for (int i = 0; i < kFieldWriteCount; ++i)
        {
            const FieldWrite& write = kFieldWrites[i];
            bool spells = write.kind == SpellKind::Helper && write.id == origin.id && write.source == origin.source;
            if (!spells)
                continue;

            WriteSite site = write.find(state, origin.subject);
            bool same = site.at && byteoffset(state, site.at->begin) == begin && byteoffset(state, site.at->end) == end;
            if (same)
                return &write;
        }
        return NULL;
    }

    // The edit for field `slot` of `node`, a name, literal, keyword or operator, which changed from `then`
    void writefield(
        LuauObject* node,
        uint32_t slot,
        const TValue* then,
        DocumentState& state,
        std::vector<Edit>& edits,
        const std::string& path
    )
    {
        const DocumentState::Origin& origin = originrecord(node, state);
        const FieldWrite* write = fieldwrite(origin, int(slot));
        std::string field = std::string(getstr(node->lclass->name)) + "." + fieldname(node, slot);
        if (!write)
            fail(path, "changing " + field + " isn't supported yet");
        if (write->kind == SpellKind::ReadOnly)
            fail(path, field + " is read-only: it describes how the source is written");
        if (write->kind == SpellKind::Unprinted)
            return;

        WriteSite site = write->find(state, origin.subject);
        std::string spelled = spell(*write, node, member(node, int(slot)), path);
        if (!site.at)
        {
            if (spelled.empty())
                return;
            if (!site.insert)
                fail(path, write->absent ? write->absent : "the source has no place to write " + field);

            size_t at = byteoffset(state, *site.insert);
            edits.push_back({at, at, glued(state, at, at, spaced(spelled, write->spacing)), true});
            return;
        }

        size_t begin = byteoffset(state, site.at->begin);
        size_t end = std::max(begin, byteoffset(state, site.at->end));
        // the tree keeps only where the token starts: it ends where the old value's spelling does
        if (site.startonly)
        {
            LUAU_ASSERT(write->kind != SpellKind::Helper);
            end = std::min(state.source.size(), begin + spell(*write, node, then, path).size());
        }
        if (spelled.empty())
            end = widened(state, end, write->spacing);
        edits.push_back({begin, end, glued(state, begin, end, spelled), true});
    }

    // The text `value`, field `write` of `node`, is written as
    std::string spell(
        const FieldWrite& write,
        LuauObject* node,
        const TValue* value,
        const std::string& path
    )
    {
        switch (write.kind)
        {
        case SpellKind::Name:
            return name(value, path);
        case SpellKind::Words:
            return word(write, value, path);
        case SpellKind::Helper:
            return write.speller(*this, node, path);
        case SpellKind::ReadOnly:
        case SpellKind::Unprinted:
            break;
        }
        return "";
    }

    // Whether `c` can be part of a name; bytes past ASCII are, for Unicode names
    static bool isnamechar(char c)
    {
        return isalnum(static_cast<unsigned char>(c)) || c == '_' || static_cast<unsigned char>(c) >= 0x80;
    }

    static bool isname(const std::string& text)
    {
        if (text.empty() || isdigit(static_cast<unsigned char>(text[0])))
            return false;
        return std::all_of(text.begin(), text.end(), isnamechar);
    }

    // `value` as a name, which has to be a string that's an identifier
    std::string name(const TValue* value, const std::string& path)
    {
        if (!ttisstring(value))
            fail(path, std::string("expected a name, got ") + luaT_objtypename(L, value));

        std::string text(svalue(value), tsvalue(value)->len);
        if (!isname(text))
            fail(path, "'" + text + "' isn't a name: a name starts with a letter or '_' and has only letters, digits and '_'");
        if (Lexer::isReserved(text))
            fail(path, "'" + text + "' is a keyword, so it can't be a name");
        return text;
    }

    // The text `write` gives `value`
    std::string word(const FieldWrite& write, const TValue* value, const std::string& path)
    {
        std::string key;
        if (ttisnil(value))
            key = "nil";
        else if (ttisboolean(value))
            key = l_isfalse(value) ? "false" : "true";
        else if (ttisstring(value))
            key = std::string(svalue(value), tsvalue(value)->len);

        std::string accepted;
        for (int i = 0; i < write.wordcount; ++i)
        {
            const char* written = write.words[2 * i];
            if (!key.empty() && key == written)
                return write.words[2 * i + 1];
            accepted += std::string(i > 0 ? ", " : "") + written;
        }

        std::string shown = key;
        if (ttisstring(value))
            shown = "'" + key + "'";
        else if (key.empty())
            shown = luaT_objtypename(L, value);
        fail(path, "can't write " + shown + " here; this field takes " + accepted);
    }

    // `text` with the space `spacing` puts after an added token
    static std::string spaced(const std::string& text, Spacing spacing)
    {
        return spacing == Spacing::After ? text + " " : text;
    }

    // Where a removed token that ends at `end` stops, with the spaces `spacing` puts after it
    static size_t widened(const DocumentState& state, size_t end, Spacing spacing)
    {
        while (spacing == Spacing::After && end < state.source.size() && (state.source[end] == ' ' || state.source[end] == '\t'))
            ++end;
        return end;
    }

    // `text`, which replaces the bytes [begin, end), with a space where it would join the text around it into one token:
    // `not` after a name, or `-` after `-`, which starts a comment
    static std::string glued(
        const DocumentState& state,
        size_t begin,
        size_t end,
        const std::string& text
    )
    {
        if (text.empty())
            return text;

        auto joins = [](char left, char right)
        {
            return (isnamechar(left) && isnamechar(right)) || (left == '-' && right == '-');
        };
        const std::string_view source = state.source;
        std::string out = text;
        if (begin > 0 && joins(source[begin - 1], text.front()))
            out = " " + out;

        // `1..b` is a malformed number
        size_t word = text.size();
        while (word > 0 && isnamechar(text[word - 1]))
            --word;
        bool number = word < text.size() && text[word] >= '0' && text[word] <= '9';
        if (end < source.size() && (joins(text.back(), source[end]) || (number && source[end] == '.')))
            out += " ";
        return out;
    }

    // What the spellers read: a field of `node` by name, and whether it changed since the parse
    const TValue* field(LuauObject* node, const char* name)
    {
        int slot = fieldslot(L, node->lclass, name);
        return slot >= 0 ? member(node, slot) : luaO_nilobject;
    }

    bool haschanged(LuauObject* node, const char* name)
    {
        int slot = fieldslot(L, node->lclass, name);
        LuaTable* originals = originalsof(node, kParseSlot);
        return slot >= 0 && !luaO_rawequalObj(member(node, slot), originalof(originals, slot));
    }

    // The C++ node or struct `node` was built from, where printing finds its fields' tokens
    const void* subject(LuauObject* node)
    {
        DocumentState* state = parseof(library, node);
        LUAU_ASSERT(state);
        return originrecord(node, *state).subject;
    }

    // Whether the source of `node`, which its document built, starts with `prefix`
    bool startswith(LuauObject* node, const char* prefix)
    {
        DocumentState* state = NULL;
        size_t begin = 0;
        size_t end = 0;
        return placeof(node, &state, &begin, &end) && state->source.compare(begin, strlen(prefix), prefix) == 0;
    }

    // `value` as a string literal written with `style`
    static std::string quoted(const std::string& value, const std::string& style)
    {
        if (style == "none")
            return value;

        if (style == "long")
        {
            std::string level;
            while (value.find("]" + level + "]") != std::string::npos)
                level += "=";
            // the parser drops a newline right after the opening bracket: a value that starts with one gets a second
            std::string first = !value.empty() && value[0] == '\n' ? "\n" : "";
            return "[" + level + "[" + first + value + "]" + level + "]";
        }

        char quote = style == "single" ? '\'' : style == "backtick" ? '`' : '"';
        std::string out(1, quote);
        for (size_t i = 0; i < value.size(); ++i)
        {
            unsigned char c = static_cast<unsigned char>(value[i]);
            bool brace = quote == '`' && c == '{';
            if (c == static_cast<unsigned char>(quote) || c == '\\' || brace)
            {
                out += '\\';
                out += char(c);
            }
            else if (c == '\n')
                out += "\\n";
            else if (c == '\t')
                out += "\\t";
            else if (c == '\r')
                out += "\\r";
            else if (c < 0x20 || c == 0x7f)
            {
                // three digits: a digit after a shorter escape would be read as part of it
                char escape[8];
                snprintf(escape, sizeof(escape), "\\%03d", int(c));
                out += escape;
            }
            else
                out += char(c);
        }
        out += quote;
        return out;
    }

    // The edits that turn a list's original entries into its current ones: entries kept in order keep their text and
    // what's between them, removed ones are cut out, and new ones are put next to the closest kept entry
    void listedits(const TValue* then, const TValue* now, DocumentState& state, std::vector<Edit>& edits, const std::string& path)
    {
        if (!isnodelist(library, then))
            fail(path, "adding to a list the source didn't have isn't supported yet");

        std::vector<TValue> original = isnodelist(library, then) ? originalentries(objectvalue(then)) : std::vector<TValue>{};
        if (ttislightuserdata(member(objectvalue(then), kListPendingSlot)))
            original = entriesof(objectvalue(then));
        std::vector<TValue> current = isnodelist(library, now) ? entriesof(objectvalue(now)) : std::vector<TValue>{};
        if (original.empty())
            fail(path, "adding to an empty list isn't supported yet");

        std::vector<size_t> begins;
        std::vector<size_t> ends;
        for (size_t i = 0; i < original.size(); ++i)
        {
            DocumentState* entrystate = NULL;
            size_t entrybegin = 0;
            size_t entryend = 0;
            if (!placeof(objectvalue(&original[i]), &entrystate, &entrybegin, &entryend) || entrystate != &state)
                fail(path, "an entry it started with isn't from this document");
            begins.push_back(entrybegin);
            ends.push_back(entryend);
        }

        bool onlines = goesonlines(objectvalue(then), objectvalue(&original[0]));
        const std::string indent = indentof(state, begins[0]);
        std::string separator = onlines ? "\n" + indent : listseparator(state, begins, ends);

        size_t m = original.size();
        size_t n = current.size();
        std::vector<long> keptat = keptentries(original, current);
        std::vector<bool> kept(m, false);
        for (long i : keptat)
        {
            if (i >= 0)
                kept[size_t(i)] = true;
        }

        const TValue* owner = member(objectvalue(then), kListOwnerSlot);
        if (ttisobject(owner) && isa(objectvalue(owner), kClass_CompareChain))
        {
            if (chainedits(objectvalue(owner), original, current, begins, ends, state, edits, path))
                return;
        }

        auto entrytext = [&](size_t j)
        {
            std::string entry = text(&current[j], path + "[" + std::to_string(j + 1) + "]");
            // a kept entry's lines are already indented for this list
            if (!onlines || keptat[j] >= 0)
                return entry;

            std::string indented = reindented(entry, writtenindent(objectvalue(&current[j])), indent);
            hold(indented.size());
            return indented;
        };

        bool anykept = std::find(kept.begin(), kept.end(), true) != kept.end();
        if (!anykept)
        {
            std::string joined;
            for (size_t j = 0; j < n; ++j)
                joined += (j ? separator : "") + entrytext(j);
            edits.push_back({begins[0], ends[m - 1], joined});
            return;
        }

        // removed runs of entries
        for (size_t i = 0; i < m;)
        {
            if (kept[i])
            {
                ++i;
                continue;
            }
            size_t last = i;
            while (last + 1 < m && !kept[last + 1])
                ++last;
            bool wholelines = onlines && startsline(state, begins[i]) && endsline(state, ends[last]);
            if (wholelines)
                edits.push_back({linestart(state, begins[i]), lineafter(state, ends[last]), ""});
            else if (last + 1 < m)
                edits.push_back({begins[i], begins[last + 1], ""});
            else
                edits.push_back({ends[i - 1], ends[last], ""});
            i = last + 1;
        }

        // the original index of the closest kept entry before and after each current one, or -1
        std::vector<long> keptbefore(n, -1);
        std::vector<long> keptafter(n, -1);
        for (size_t j = 1; j < n; ++j)
            keptbefore[j] = keptat[j - 1] >= 0 ? keptat[j - 1] : keptbefore[j - 1];
        for (size_t j = n; j-- > 1;)
            keptafter[j - 1] = keptat[j] >= 0 ? keptat[j] : keptafter[j];

        // kept entries that changed, and new entries next to the closest kept one
        for (size_t j = 0; j < n; ++j)
        {
            if (keptat[j] >= 0)
            {
                size_t i = size_t(keptat[j]);
                if (!isclean(&current[j]))
                    edits.push_back({begins[i], ends[i], entrytext(j)});
                continue;
            }

            long before = keptbefore[j];
            // a statement or member goes on a separate line, after the kept one's trailing comment or before its line
            if (before >= 0)
            {
                size_t end = ends[size_t(before)];
                size_t at = onlines && endsline(state, end) ? lineend(state, end) : end;
                edits.push_back({at, at, separator + entrytext(j)});
                continue;
            }

            long after = keptafter[j];
            if (onlines && startsline(state, begins[size_t(after)]))
            {
                size_t at = linestart(state, begins[size_t(after)]);
                edits.push_back({at, at, indentof(state, begins[size_t(after)]) + entrytext(j) + "\n"});
            }
            else
            {
                edits.push_back({begins[size_t(after)], begins[size_t(after)], entrytext(j) + separator});
            }
        }
    }

    // The edits for the operands of `chain`, a CompareChain, whose separators are its read-only operators. Operands
    // replaced one for one are written where they were. Returns false when operands were only removed from the ends,
    // for the edits that any list gets to apply.
    bool chainedits(
        LuauObject* chain,
        const std::vector<TValue>& original,
        const std::vector<TValue>& current,
        const std::vector<size_t>& begins,
        const std::vector<size_t>& ends,
        DocumentState& state,
        std::vector<Edit>& edits,
        const std::string& path
    )
    {
        if (current.size() != original.size())
        {
            auto same = [](const TValue& a, const TValue& b)
            {
                return luaO_rawequalObj(&a, &b) != 0;
            };
            auto run = std::search(original.begin(), original.end(), current.begin(), current.end(), same);
            bool trimmed = current.size() >= 2 && run != original.end();
            if (!trimmed)
                fail(
                    path,
                    "a comparison chain's read-only operators only allow replacing its operands, or removing them from either end while two "
                    "are left"
                );
            return false;
        }

        const TValue* ops = field(chain, "ops");
        const Parser::BinaryOpPriority priority = Parser::binaryOpPriority(AstExprBinary::CompareEq);

        for (size_t i = 0; i < current.size(); ++i)
        {
            bool replaced = !luaO_rawequalObj(&original[i], &current[i]);
            if (!replaced && isclean(&current[i]))
                continue;

            std::string written = text(&current[i], path + "[" + std::to_string(i + 1) + "]");
            LuauObject* child = objectvalue(&current[i]);
            const bool changed = replaced || reshaped(child);
            const Grip grip = gripof(child);
            bool lessthan = i + 1 < current.size() && ttistable(ops) && stringof(luaH_getnum(hvalue(ops), int(i + 1))) == "lt";
            bool splits = (changed && grip.comparison) || (i > 0 && splitsright(grip, priority, changed))
                || (i + 1 < current.size() && splitsleft(grip, priority, lessthan));
            if (splits)
                written = "(" + written + ")";
            edits.push_back({begins[i], ends[i], glued(state, begins[i], ends[i], written)});
        }
        return true;
    }

    // Whether the entries of `list` go on separate lines. A block's statements and a class's members do. The calls in
    // `f(g(), h())` are statement nodes in another kind of list and don't. `entry` is an entry the list started with.
    bool goesonlines(LuauObject* list, LuauObject* entry)
    {
        const TValue* owner = member(list, kListOwnerSlot);
        bool inblock = ttisobject(owner) && objectvalue(owner)->lclass == classof(library, kClass_Block);
        return inblock || luaR_implements(entry->lclass, classof(library, kTrait_MemberNode));
    }

    // Whether only whitespace comes before `offset` on its line
    static bool startsline(const DocumentState& state, size_t offset)
    {
        return linestart(state, offset) + indentof(state, offset).size() == offset;
    }

    // Whether only a `;` and a comment to the end of the line come after `offset` on its line
    static bool endsline(const DocumentState& state, size_t offset)
    {
        std::string_view rest = std::string_view(state.source).substr(offset, lineend(state, offset) - offset);
        size_t next = rest.find_first_not_of(" \t\r;");
        if (next == std::string_view::npos)
            return true;

        // `--[[ ]]` and `--[=[ ]=]` can end before the line does
        rest.remove_prefix(next);
        bool block = rest.substr(0, 4) == "--[[" || rest.substr(0, 4) == "--[=";
        return rest.substr(0, 2) == "--" && !block;
    }

    // The indentation of the line `node` was written on
    std::string writtenindent(LuauObject* node)
    {
        DocumentState* state = NULL;
        size_t begin = 0;
        size_t end = 0;
        return placeof(node, &state, &begin, &end) ? indentof(*state, begin) : std::string();
    }

    // `text` with the indentation `from` replaced by `to` on every line after the first
    static std::string reindented(const std::string& text, const std::string& from, const std::string& to)
    {
        std::string out;
        for (size_t i = 0; i < text.size(); ++i)
        {
            out += text[i];
            if (text[i] != '\n')
                continue;

            if (text.compare(i + 1, from.size(), from) == 0)
                i += from.size();
            bool blank = i + 1 < text.size() && text[i + 1] == '\n';
            if (!blank)
                out += to;
        }
        return out;
    }

    static std::string indentof(const DocumentState& state, size_t offset)
    {
        size_t start = linestart(state, offset);
        size_t stop = start;
        while (stop < state.source.size() && (state.source[stop] == ' ' || state.source[stop] == '\t'))
            ++stop;
        return std::string(state.source.substr(start, stop - start));
    }

    static size_t linestart(const DocumentState& state, size_t offset)
    {
        while (offset > 0 && state.source[offset - 1] != '\n')
            --offset;
        return offset;
    }

    // where the line holding `offset` ends, before its newline
    static size_t lineend(const DocumentState& state, size_t offset)
    {
        size_t newline = state.source.find('\n', offset);
        return newline == std::string::npos ? state.source.size() : newline;
    }

    static size_t lineafter(const DocumentState& state, size_t offset)
    {
        size_t newline = state.source.find('\n', offset);
        return newline == std::string::npos ? state.source.size() : newline + 1;
    }

    // What goes between a list's entries: what the source wrote between the first two, unless that holds a comment
    static std::string listseparator(const DocumentState& state, const std::vector<size_t>& begins, const std::vector<size_t>& ends)
    {
        if (begins.size() < 2)
            return ", ";
        std::string between(state.source.substr(ends[0], begins[1] - ends[0]));
        return between.find("--") == std::string::npos ? between : ", ";
    }

    std::string applied(DocumentState& state, size_t begin, size_t end, std::vector<Edit>& edits, const std::string& path)
    {
        // by where they start; at one place, insertions first, then the widest edit, then a field before a child
        std::stable_sort(
            edits.begin(),
            edits.end(),
            [](const Edit& a, const Edit& b)
            {
                if (a.begin != b.begin)
                    return a.begin < b.begin;
                bool ainserts = a.begin == a.end;
                bool binserts = b.begin == b.end;
                if (ainserts != binserts)
                    return ainserts;
                if (a.end != b.end)
                    return a.end > b.end;
                return a.field && !b.field;
            }
        );

        std::string out;
        size_t cursor = begin;
        bool edited = false;
        for (const Edit& edit : edits)
        {
            // An edit inside one already made changes text that edit rewrote from the same tree: a binding the pattern
            // around it writes too, or a child of a node a field's speller writes whole
            bool inside = edited && edit.begin < cursor && edit.end <= cursor;
            if (inside)
                continue;
            if (edit.begin < cursor || edit.end > end)
                fail(path, "two changes overlap in the source; print the parts separately");

            out += state.source.substr(cursor, edit.begin - cursor);
            out += edit.text;
            cursor = edit.end;
            edited = true;
        }
        out += state.source.substr(cursor, end - cursor);
        return out;
    }
};

/*
** Spellers: fields printing writes from more than their own value (Ast/schema, `spell = "@name"`)
*/

static std::string stringof(const TValue* value)
{
    return ttisstring(value) ? std::string(svalue(value), tsvalue(value)->len) : std::string();
}

// The class name of `value`, a node, or ""
static const char* classnameof(LibraryState* library, const TValue* value)
{
    return isnode(library, value) ? getstr(objectvalue(value)->lclass->name) : "";
}

// Local's `isconst` and `isexported` share its keyword: `export`, `const` or `local`
std::string spell_localkeyword(Printer& printer, LuauObject* node, const std::string& path)
{
    bool exported = !l_isfalse(printer.field(node, "isexported"));
    bool isconst = !l_isfalse(printer.field(node, "isconst"));
    if (exported && !isconst)
        printer.fail(path, "an exported value is always const: set isconst to true too");
    if (exported)
        return "export";
    return isconst ? "const" : "local";
}

// A String's value written with its `quotestyle`
std::string spell_stringliteral(Printer& printer, LuauObject* node, const std::string& path)
{
    const TValue* value = printer.field(node, "value");
    if (!ttisstring(value))
        printer.fail(path, std::string("expected a string, got ") + luaT_objtypename(printer.L, value));

    std::string style = stringof(printer.field(node, "quotestyle"));
    if (style == "none")
        return printer.name(value, path);
    return Printer::quoted(stringof(value), style);
}

// A Number's value in the shortest spelling that reads back the same
std::string spell_numberliteral(Printer& printer, LuauObject* node, const std::string& path)
{
    const TValue* value = printer.field(node, "value");
    if (!ttisnumber(value))
        printer.fail(path, std::string("expected a number, got ") + luaT_objtypename(printer.L, value));
    if (!std::isfinite(nvalue(value)))
        printer.fail(path, "a number literal can't be inf or nan");

    pushtvalue(printer.L, value);
    std::string written = luaL_tolstring(printer.L, -1, NULL);
    lua_pop(printer.L, 2);
    return written;
}

// An Integer from its `text`, or from its digits and suffix: `value` changes the digits, and `suffix` or `mode` the suffix
std::string spell_integerliteral(Printer& printer, LuauObject* node, const std::string& path)
{
    std::string text = stringof(printer.field(node, "text"));
    bool startsdigit = !text.empty() && isdigit(static_cast<unsigned char>(text[0]));
    if (printer.haschanged(node, "text"))
    {
        if (!startsdigit)
            printer.fail(path, "'" + text + "' isn't an integer literal: write a digit first, like `7int`");
        return text;
    }

    // every suffix starts with `i` or `u`, which no digit of any base is (AstShapes.cpp, integersuffix)
    size_t suffixat = text.find_first_of("iu");
    std::string digits = text.substr(0, suffixat);
    std::string suffix = suffixat == std::string::npos ? std::string() : text.substr(suffixat);

    if (printer.haschanged(node, "value"))
    {
        const TValue* value = printer.field(node, "value");
        double number = ttisnumber(value) ? nvalue(value) : 0.0;
        bool integral = ttisnumber(value) && std::isfinite(number) && std::floor(number) == number && number >= 0;
        if (!integral)
            printer.fail(path, "an integer literal's value has to be a whole number of 0 or more");
        char buffer[32];
        snprintf(buffer, sizeof(buffer), "%.0f", number);
        digits = buffer;
    }

    if (printer.haschanged(node, "suffix"))
        suffix = stringof(printer.field(node, "suffix"));
    else if (printer.haschanged(node, "mode"))
        suffix = stringof(printer.field(node, "mode"));
    return digits + suffix;
}

// A SingletonType's string, with the quotes the source used, or its boolean
std::string spell_singletonliteral(Printer& printer, LuauObject* node, const std::string& path)
{
    const TValue* value = printer.field(node, "value");
    if (ttisboolean(value))
        return l_isfalse(value) ? "false" : "true";
    if (!ttisstring(value))
        printer.fail(path, std::string("expected a string or a boolean, got ") + luaT_objtypename(printer.L, value));
    return Printer::quoted(stringof(value), printer.startswith(node, "'") ? "single" : "double");
}

// A TableProperty from its key to its value, written with its `syntax`: `name = v`, `["name"] = v` or `.{ name }`
std::string spell_tablepropertysyntax(Printer& printer, LuauObject* node, const std::string& path)
{
    std::string syntax = stringof(printer.field(node, "syntax"));
    const TValue* key = printer.field(node, "key");
    const TValue* value = printer.field(node, "value");
    bool stringkey = strcmp(classnameof(printer.library, key), "String") == 0;
    LuauObject* keynode = stringkey ? objectvalue(key) : NULL;

    if (syntax == "brackets")
    {
        std::string style = keynode ? stringof(printer.field(keynode, "quotestyle")) : "";
        std::string written = keynode && style == "none" ? Printer::quoted(stringof(printer.field(keynode, "value")), "double")
                                                         : printer.text(key, path + ".key");
        return "[" + written + "] = " + printer.text(value, path + ".value");
    }

    if (!keynode)
        printer.fail(path, "only a property whose key is a String can be written as `name = value`");
    std::string keyname = printer.name(printer.field(keynode, "value"), path + ".key");

    if (syntax == "restructured")
    {
        const TValue* valuename = strcmp(classnameof(printer.library, value), "Identifier") == 0
                                      ? printer.field(objectvalue(value), "name")
                                      : luaO_nilobject;
        bool same = stringof(valuename) == keyname;
        const TValue* parent = member(node, kParentSlot);
        bool dottable = ttisobject(parent) && printer.startswith(objectvalue(parent), ".{");
        if (printer.haschanged(node, "syntax") && !same)
            printer.fail(path, "`.{ " + keyname + " }` needs the value to be the name '" + keyname + "'");
        if (printer.haschanged(node, "syntax") && !dottable)
            printer.fail(path, "only a `.{ }` table can write a property as `.{ name }`");
        // a rename makes the key and value differ, which `.{ }` writes as `name = value`
        if (same)
            return keyname;
    }
    return keyname + " = " + printer.text(value, path + ".value");
}

// A TableType written as an array, `{ T }`, or with its indexer, `{ [number]: T }`
std::string spell_tabletype(Printer& printer, LuauObject* node, const std::string& path)
{
    const TValue* props = printer.field(node, "props");
    const TValue* indexer = printer.field(node, "indexer");
    bool hasprops = isnodelist(printer.library, props) && !printer.entriesof(objectvalue(props)).empty();
    bool hasdeclarations = !ttisnil(printer.field(node, "declarations"));
    if (hasprops || hasdeclarations || !isnode(printer.library, indexer))
        printer.fail(path, "only a table type with an indexer and no properties or types can be written as an array");

    LuauObject* index = objectvalue(indexer);
    const TValue* key = printer.field(index, "key");
    bool numberkey = strcmp(classnameof(printer.library, key), "TypeReference") == 0 &&
                     stringof(printer.field(objectvalue(key), "name")) == "number" &&
                     ttisnil(printer.field(objectvalue(key), "module"));
    if (!numberkey)
        printer.fail(path, "only a table type indexed by number can be written as an array");

    std::string element = printer.text(printer.field(index, "value"), path + ".indexer.value");
    if (!l_isfalse(printer.field(node, "isarray")))
        return "{ " + element + " }";
    return "{ [number]: " + element + " }";
}

// A destructured key's name. In `.{ x }` the key is the binding's name too, so a key or binding renamed apart from
// the other is written `key as binding`.
std::string spell_destructurekey(Printer& printer, LuauObject* node, const std::string& path)
{
    std::string name = printer.name(printer.field(node, "name"), path);
    const AstDestructureField* entry = static_cast<const AstDestructureField*>(printer.subject(node));
    bool shorthand = entry && !entry->asLocation && entry->target.local && entry->target.local->location.begin == entry->keyLocation.begin;
    if (!shorthand)
        return name;

    // a DestructureEntry's target is the Binding; a DestructuringPattern's pattern holds it
    const TValue* target = printer.field(node, "target");
    if (!isnode(printer.library, target))
        target = printer.field(node, "pattern");
    if (isnode(printer.library, target) && strcmp(classnameof(printer.library, target), "Pattern") == 0)
        target = printer.field(objectvalue(target), "binding");
    if (strcmp(classnameof(printer.library, target), "Binding") != 0)
        return name;

    std::string binding = printer.name(printer.field(objectvalue(target), "name"), path);
    return binding == name ? name : name + " as " + binding;
}

// The `const` of a declaration nested in a class, trait or enum. Without a placement it's const whether that's written
// or not, and types are always const.
std::string spell_nestedconst(Printer& printer, LuauObject* node, const std::string& path)
{
    if (!l_isfalse(printer.field(node, "isconst")))
        return "const";

    const AstClassNestedDeclaration* nested = static_cast<const AstClassNestedDeclaration*>(printer.subject(node));
    bool placed = nested->placementLocation || nested->inheritPattern;
    if (nested->typeAlias)
        printer.fail(path, "a type is always const");
    if (!placed)
        printer.fail(path, "a nested declaration is const unless a placement like `own` is written before it");
    return "";
}

// `node:source()`: the node's code as it is now, with every change made to it
static int node_source(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* node = checknode(L, library, "source");
    TValue value;
    setobjectvalue(L, &value, node);
    Printer printer{L, library, "Node:source", {}};
    std::string text = printer.text(&value, getstr(node->lclass->name));
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

/*
** query: the nodes of any of several classes, or of the classes implementing a trait, in a subtree
*/

struct Query
{
    lua_State* L;
    LibraryState* library;
    // A node matches when it's an object of one of these classes or implements one of these traits
    std::vector<LuauClass*> kinds;
    // or when it's an object of a rule's class whose path equals the rule's (`ast.Call:to(path)`). A rule with no class is
    // a Path itself, which finds the expressions and bindings that refer to it.
    std::vector<std::pair<LuauClass*, PathValue>> pathrules;
    // or when it's an expression or binding whose path reads one name from one of these (`path:children()`)
    std::vector<PathValue> childrules;
    // or when it's an expression or binding whose path reads names from one of these (`path:descendants()`) and isn't
    // part of a longer read that does
    std::vector<PathValue> descendantrules;
    // The path of the read a descendants rule found that the walk is under. The expressions it reads through (`fs.path`
    // in `fs.path.join`, `x` in `(x :: any)`) are part of that read, so they don't match.
    const PathValue* reading = nullptr;
    // set by `matches`: the path of a node a descendants rule found, or that's part of a read one found
    bool indescendant = false;
    PathValue descendantpath;
    // or when it's a Table with a property whose key is statically one of these (`ast.Table:with(name)`)
    std::vector<std::string> properties;
    // the indexes paths read, one per parse
    std::unordered_map<DocumentState*, PathIndex> indexes;
    bool comments = false;
    int result = 0;
    int count = 0;
    std::unordered_set<LuauObject*> seen;
    // With `prune`, the walk skips a node built from a C++ node in `barren`: nothing under that C++ node can match. An
    // object whose origin isn't a C++ node (a struct, or a helper's key inside one) is never in it.
    bool prune = false;
    std::unordered_set<const void*> barren;
    WalkLimit limit;

    // pathof retained each parse because its index points into it
    ~Query()
    {
        for (const auto& index : indexes)
            index.first->release();
    }

    bool mayhold(LuauObject* node)
    {
        return !barren.count(originof(node, kOriginSlot));
    }

    void add(const TValue* value)
    {
        pushtvalue(L, value);
        lua_rawseti(L, result, ++count);
    }

    bool covers(LuauClass* lclass) const
    {
        for (LuauClass* kind : kinds)
        {
            if (lclass == kind || (kind->istrait && luaR_implements(lclass, kind)))
                return true;
        }
        return false;
    }

    // Whether a rule object finds objects of `lclass`
    bool findsclass(LuauClass* lclass) const
    {
        if (!properties.empty() && lclass == classof(library, kClass_Table))
            return true;
        for (const auto& rule : pathrules)
        {
            if (rule.first == lclass || (!rule.first && refersto(lclass)))
                return true;
        }
        return (!childrules.empty() || !descendantrules.empty()) && refersto(lclass);
    }

    // Whether a node reads its path through its children: `object.name`, `object[key]`, `(expr)` and `expr :: T`. An
    // `if` or `do` expression's branches are reads of their own.
    bool readsthrough(LuauClass* lclass) const
    {
        return lclass == classof(library, kClass_Property) || lclass == classof(library, kClass_Index)
            || lclass == classof(library, kClass_Group) || lclass == classof(library, kClass_Cast);
    }

    // Whether objects of `lclass` can have a path: expressions and bindings
    bool refersto(LuauClass* lclass) const
    {
        return lclass == classof(library, kClass_Binding) || luaR_implements(lclass, classof(library, kTrait_Expr));
    }

    bool hasproperty(LuauObject* table)
    {
        DocumentState* state = documentstate(library, table, kParseSlot);
        const void* origin = originof(table, kOriginSlot);
        AstNode* node = builtfrom(state, library, table, origin) ? trustednode(state, origin) : nullptr;
        AstExprTable* constructor = node ? node->as<AstExprTable>() : nullptr;
        for (const std::string& name : properties)
        {
            if (constructor && lastproperty(L, *state, constructor, name.c_str()))
                return true;
        }
        return false;
    }

    // The path of a node its Document built: a Binding's, an expression's, or with `callee`, a Call's callee's
    bool pathof(LuauObject* node, bool callee, PathValue& path)
    {
        DocumentState* state = documentstate(library, node, kParseSlot);
        const void* origin = originof(node, kOriginSlot);
        if (!builtfrom(state, library, node, origin))
            return false;

        auto [found, added] = indexes.try_emplace(state);
        if (added)
            state->retain();
        PathIndex& index = found->second;
        index.root = state->root;
        if (node->lclass == classof(library, kClass_Binding))
            return localpath(index, static_cast<const AstLocal*>(origin), path);

        AstNode* built = trustednode(state, origin);
        AstExpr* expr = built ? built->asExpr() : nullptr;
        AstExprCall* call = expr ? expr->as<AstExprCall>() : nullptr;
        if (callee)
            expr = call ? call->func : nullptr;
        return expr && exprpath(index, expr, path);
    }

    // Whether `path` starts with `prefix`'s root and names, and reads `extra` more names after them (any number with -1)
    static bool extends(const PathValue& path, const PathValue& prefix, int extra)
    {
        if (path.kind != prefix.kind || path.name != prefix.name || path.local != prefix.local)
            return false;
        size_t count = prefix.steps.size();
        bool longer = extra < 0 ? path.steps.size() >= count : path.steps.size() == count + size_t(extra);
        return longer && std::equal(prefix.steps.begin(), prefix.steps.end(), path.steps.begin());
    }

    bool matches(LuauObject* object)
    {
        indescendant = false;
        if (covers(object->lclass))
            return true;
        if (!findsclass(object->lclass))
            return false;
        if (object->lclass == classof(library, kClass_Table) && hasproperty(object))
            return true;

        // each path is worked out once, and only when a rule needs it
        PathValue own;
        PathValue callee;
        bool ownknown = false;
        bool calleeknown = false;
        bool ownread = false;
        bool calleeread = false;
        for (const auto& rule : pathrules)
        {
            bool bycallee = rule.first && rule.first == classof(library, kClass_Call);
            bool applies = rule.first ? rule.first == object->lclass : refersto(object->lclass);
            if (!applies)
                continue;

            bool& read = bycallee ? calleeread : ownread;
            bool& known = bycallee ? calleeknown : ownknown;
            PathValue& path = bycallee ? callee : own;
            if (!read)
            {
                read = true;
                known = pathof(object, bycallee, path);
            }
            if (known && rule.second == path)
                return true;
        }
        if ((childrules.empty() && descendantrules.empty()) || !refersto(object->lclass))
            return false;

        if (!ownread)
            ownknown = pathof(object, false, own);
        if (!ownknown)
            return false;

        for (const PathValue& parent : childrules)
        {
            if (extends(own, parent, 1))
                return true;
        }
        for (const PathValue& ancestor : descendantrules)
        {
            if (!extends(own, ancestor, -1))
                continue;

            // the walk reaches a read before the expressions it reads through, and those carry a prefix of its path
            indescendant = true;
            descendantpath = own;
            const bool partof = reading && extends(*reading, own, -1);
            return own.steps.size() > ancestor.steps.size() && !partof;
        }
        return false;
    }

    void addcomments(LuauObject* node)
    {
        const TValue* attached = member(node, kCommentsSlot);
        if (!ttisobject(attached))
            return;

        LuauObject* holder = objectvalue(attached);
        if (holder->lclass != classof(library, extraclass(kExtraComments)))
            return;
        const TValue* above = member(holder, 0);
        for (int i = 1; ttistable(above); ++i)
        {
            const TValue* comment = luaH_getnum(hvalue(above), i);
            if (ttisnil(comment))
                break;
            add(comment);
        }
        if (ttisobject(member(holder, 1)))
            add(member(holder, 1));
    }

    void visit(const TValue* value, int depth)
    {
        if (limit.exceeded(depth))
            luaL_error(L, "query: the tree is nested too deeply");
        if (isnodelist(library, value))
        {
            LuauObject* list = objectvalue(value);
            anchorobject(L, list);
            spend(L, library);
            luaR_readycontainer(L, list);
            LuauStorage* storage = luaR_storage(list);
            for (uint32_t i = 0; storage && i < storage->count; ++i)
            {
                TValue entry;
                luaR_storageread(storage, i, &entry);
                visit(&entry, depth + 1);
                storage = luaR_storage(list);
            }
            lua_pop(L, 1);
            return;
        }
        if (!isnode(library, value))
            return;

        LuauObject* node = objectvalue(value);
        if (!seen.insert(node).second)
            return;
        anchorobject(L, node);
        spend(L, library);
        const PathValue* outer = reading;
        indescendant = false;
        if (comments)
            addcomments(node);
        else if (matches(node))
            add(value);

        // a read passes its path to the expressions it reads through, which pass the outermost read's path on
        PathValue found;
        const bool partof = indescendant && outer && extends(*outer, descendantpath, -1);
        if (indescendant && !partof)
            found = descendantpath;
        reading = !indescendant || !readsthrough(node->lclass) ? nullptr : partof ? outer : &found;
        children(node, depth);
        reading = outer;
        lua_pop(L, 1);
    }

    // Reference fields point to nodes declared elsewhere (an Identifier's `binding`), so the walk doesn't follow them
    void children(LuauObject* node, int depth)
    {
        if (prune && !mayhold(node))
            return;

        for (uint32_t slot = kFirstFieldSlot; slot < node->lclass->numberofinstancemembers; ++slot)
        {
            if (isreference(library, node->lclass, slot))
                continue;
            TValue field;
            setobj(L, &field, member(node, int(slot)));
            visit(&field, depth + 1);
        }
    }
};

// Collects a C++ node's direct children. AstNode::visit offers the node itself first and then its children, which this
// records without going further down. Types, type packs and attributes are children too, which AstVisitor skips unless
// told otherwise.
struct ChildCollector : AstVisitor
{
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md):
    // the library works on the code as written, not the clauses a pattern makes
    bool visitsPatternClauses() const override
    {
        return false;
    }

    AstNode* self;
    std::vector<AstNode*>* children;

    bool visit(AstNode* node) override
    {
        if (node == self)
            return true;
        children->push_back(node);
        return false;
    }

    bool visit(AstType* node) override
    {
        return visit(static_cast<AstNode*>(node));
    }

    bool visit(AstTypePack* node) override
    {
        return visit(static_cast<AstNode*>(node));
    }

    bool visit(AstAttr* node) override
    {
        return visit(static_cast<AstNode*>(node));
    }
};

// The C++ nodes in a destructuring pattern that AstVisitor doesn't reach: each field's key (`[key] as name`, and the
// position `.(a, b)` reads) and the tests nested in it (`Cat(name is string)`)
static void addpatternchildren(const AstDestructurePattern* pattern, std::vector<AstNode*>& children)
{
    if (!pattern)
        return;
    if (pattern->test)
        children.push_back(pattern->test);
    for (const AstDestructureField& field : pattern->fields)
    {
        if (field.keyExpr)
            children.push_back(field.keyExpr);
        addpatternchildren(&field.target, children);
    }
}

// The children of `node` that AstVisitor doesn't reach but the library builds objects from: the parts of a
// destructuring declaration's or loop's patterns
static void addhiddenchildren(AstNode* node, std::vector<AstNode*>& children)
{
    if (AstStatLocal* local = node->as<AstStatLocal>())
    {
        addpatternchildren(local->destructure, children);
    }
    else if (AstStatForIn* loop = node->as<AstStatForIn>())
    {
        for (const AstDestructurePattern* pattern : loop->destructure)
            addpatternchildren(pattern, children);
    }
}

// Finds the C++ nodes whose objects a query can skip: nothing under them can match
struct BarrenMarker
{
    lua_State* L;
    LibraryState* library;
    const DocumentState& state;
    // the C++ node classes (by RTTI index) that can give a match
    const std::vector<bool>& wanted;
    // Where each object built from the parse whose fields or entries changed starts in the source, in order. A subtree
    // holding one may hold any node now.
    const std::vector<size_t>& changed;
    std::unordered_set<const void*>& barren;
    // the children of the nodes being visited: each call appends its node's children and takes them off again, so the
    // walk allocates nothing per node
    std::vector<AstNode*> scratch;

    // Records in `barren` each node in `node`'s subtree that can't hold a match. Gives whether `node`'s subtree can.
    bool mark(AstNode* node)
    {
        spend(L, library);
        size_t first = scratch.size();
        ChildCollector collector;
        collector.self = node;
        collector.children = &scratch;
        node->visit(&collector);
        addhiddenchildren(node, scratch);
        size_t last = scratch.size();

        bool holds = size_t(node->classIndex) < wanted.size() && wanted[size_t(node->classIndex)];
        for (size_t i = first; i < last; ++i)
        {
            bool childholds = mark(scratch[i]);
            holds = holds || childholds;
        }
        scratch.resize(first);
        holds = holds || changedwithin(node);
        if (!holds)
            barren.insert(node);
        return holds;
    }

    // Whether a changed object starts inside `node`. Counting an object that started there and moved away only costs time.
    bool changedwithin(AstNode* node) const
    {
        size_t begin = byteoffset(state, node->location.begin);
        size_t end = std::max(begin, byteoffset(state, node->location.end));
        auto next = std::lower_bound(changed.begin(), changed.end(), begin);
        return next != changed.end() && *next <= end;
    }
};

// Lets `query` skip subtrees that can't hold a match, when every class its kinds cover comes from C++ nodes only
// (kQueryableClasses): the C++ nodes that can give each class are listed by listProducers. The subtrees are found in
// `document`'s parse, so a subtree whose objects Luwu code changed is never skipped.
static void preparepruning(LuauObject* document, Query& query, const char* method)
{
    LibraryState* library = query.library;
    DocumentState* state = document ? stateof(currentparse(document)) : NULL;
    if (!state || !state->root)
        return;

    std::vector<bool> wanted;
    for (int id = 0; id < kNodeClassCount; ++id)
    {
        LuauClass* candidate = classof(library, id);
        if (!query.covers(candidate) && !query.findsclass(candidate))
            continue;
        if (!kQueryableClasses[id])
            return;

        for (int classIndex : library->producers[size_t(id)])
        {
            if (size_t(classIndex) >= wanted.size())
                wanted.resize(size_t(classIndex) + 1, false);
            wanted[size_t(classIndex)] = true;
        }
    }

    // A changed object that moved to another document can't be placed in this one's source
    Printer printer{query.L, library, method, {}};
    const Printer::Changes& changes = printer.changesof(currentparse(document));
    if (changes.elsewhere)
        return;

    std::vector<size_t> changed;
    for (const auto& range : changes.ranges)
        changed.push_back(range.first);
    std::sort(changed.begin(), changed.end());

    BarrenMarker marker{query.L, library, *state, wanted, changed, query.barren, {}};
    marker.mark(state->root);
    query.prune = true;
}

/*
** Paths and the rules that compare them
*/

// Pushes a Path object for `path`. `binding` is the Binding object of a path from a local.
static void pushpathobject(lua_State* L, LibraryState* library, const PathValue& path, const TValue* binding)
{
    LuauObject* object = pushnewobject(L, classof(library, extraclass(kExtraPath)));
    bool named = path.kind == PathValue::Module || path.kind == PathValue::Global;
    if (named)
    {
        lua_pushlstring(L, path.name.data(), path.name.size());
        setmember(L, object, path.kind == PathValue::Module ? kPathModuleSlot : kPathGlobalSlot, luaA_toobject(L, -1));
        lua_pop(L, 1);
    }
    else if (binding)
    {
        setmember(L, object, kPathBindingSlot, binding);
    }

    lua_createtable(L, int(path.steps.size()), 0);
    for (size_t i = 0; i < path.steps.size(); ++i)
    {
        lua_pushlstring(L, path.steps[i].data(), path.steps[i].size());
        lua_rawseti(L, -2, int(i + 1));
    }
    setmember(L, object, kPathStepsSlot, luaA_toobject(L, -1));
    lua_pop(L, 1);
}

void pushpath(Builder& b, const PathValue& path)
{
    lua_State* L = b.L;
    if (path.kind != PathValue::Local)
    {
        pushpathobject(L, librarystate(L), path, nullptr);
        return;
    }

    pushValue(b, path.local);
    TValue binding;
    setobj(L, &binding, luaA_toobject(L, -1));
    pushpathobject(L, librarystate(L), path, &binding);
    lua_remove(L, -2);
}

// The PathValue a Path object holds. False for a path from a Binding its Document didn't build, which no node's path
// equals.
static bool readpath(lua_State* L, LuauObject* object, PathValue& path)
{
    path = PathValue{};
    const TValue* module = member(object, kPathModuleSlot);
    const TValue* global = member(object, kPathGlobalSlot);
    if (ttisstring(module) || ttisstring(global))
    {
        const TValue* name = ttisstring(module) ? module : global;
        path.kind = ttisstring(module) ? PathValue::Module : PathValue::Global;
        path.name.assign(svalue(name), tsvalue(name)->len);
    }
    else
    {
        path.local = trustedlocal(L, member(object, kPathBindingSlot));
        if (!path.local)
            return false;
        path.kind = PathValue::Local;
    }

    LuaTable* steps = hvalue(member(object, kPathStepsSlot));
    for (int i = 1;; ++i)
    {
        const TValue* step = luaH_getnum(steps, i);
        if (!ttisstring(step))
            break;
        path.steps.emplace_back(svalue(step), tsvalue(step)->len);
    }
    return true;
}

static LuauObject* checkpath(lua_State* L, int idx, const char* method)
{
    LibraryState* library = librarystate(L);
    const TValue* value = luaA_toobject(L, idx);
    if (!value || !ttisobject(value) || objectvalue(value)->lclass != classof(library, extraclass(kExtraPath)))
        luaL_error(L, "%s: expected an ast.Path, got %s", method, luaL_typename(L, idx));
    return objectvalue(value);
}

// `path:join(name, ...)`: the path that reads `name`, then each name after it, from what `path` refers to
static int path_join(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* self = checkpath(L, 1, "Path:join");
    int top = lua_gettop(L);
    for (int i = 2; i <= top; ++i)
        luaL_checktype(L, i, LUA_TSTRING);

    LuauObject* joined = pushnewobject(L, classof(library, extraclass(kExtraPath)));
    setmember(L, joined, kPathModuleSlot, member(self, kPathModuleSlot));
    setmember(L, joined, kPathGlobalSlot, member(self, kPathGlobalSlot));
    setmember(L, joined, kPathBindingSlot, member(self, kPathBindingSlot));

    LuaTable* steps = hvalue(member(self, kPathStepsSlot));
    int count = luaH_getn(steps);
    lua_createtable(L, count + top - 1, 0);
    for (int i = 1; i <= count; ++i)
    {
        pushtvalue(L, luaH_getnum(steps, i));
        lua_rawseti(L, -2, i);
    }
    for (int i = 2; i <= top; ++i)
    {
        lua_pushvalue(L, i);
        lua_rawseti(L, -2, count + i - 1);
    }
    setmember(L, joined, kPathStepsSlot, luaA_toobject(L, -1));
    lua_pop(L, 1);
    return 1;
}

// Two paths are equal when they have the same root (the same module, global or Binding object) and read the same names
static int path_eq(lua_State* L)
{
    LuauObject* a = checkpath(L, 1, "Path:__eq");
    LuauObject* b = checkpath(L, 2, "Path:__eq");
    bool equal = true;
    for (int slot = kPathModuleSlot; slot <= kPathBindingSlot && equal; ++slot)
        equal = luaO_rawequalObj(member(a, slot), member(b, slot));

    LuaTable* left = hvalue(member(a, kPathStepsSlot));
    LuaTable* right = hvalue(member(b, kPathStepsSlot));
    int count = luaH_getn(left);
    equal = equal && count == luaH_getn(right);
    for (int i = 1; i <= count && equal; ++i)
        equal = luaO_rawequalObj(luaH_getnum(left, i), luaH_getnum(right, i));

    lua_pushboolean(L, equal);
    return 1;
}

// `require("@std/thread").spawn`, `string.format`, or a Binding's name and the names read from it
static int path_tostring(lua_State* L)
{
    LuauObject* self = checkpath(L, 1, "Path:__tostring");
    std::string text;
    const TValue* module = member(self, kPathModuleSlot);
    const TValue* global = member(self, kPathGlobalSlot);
    const TValue* binding = member(self, kPathBindingSlot);
    if (ttisstring(module))
        text = std::string("require(\"") + svalue(module) + "\")";
    else if (ttisstring(global))
        text = svalue(global);
    else if (ttisobject(binding) && ttisstring(member(objectvalue(binding), kSlot_Binding_name)))
        text = svalue(member(objectvalue(binding), kSlot_Binding_name));

    LuaTable* steps = hvalue(member(self, kPathStepsSlot));
    for (int i = 1; ttisstring(luaH_getnum(steps, i)); ++i)
        text = text + "." + svalue(luaH_getnum(steps, i));

    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

// Pushes a PathRule without a class: `path:children()`, or with `deep`, `path:descendants()`
static int pushreadsrule(lua_State* L, const char* method, bool deep)
{
    LibraryState* library = librarystate(L);
    TValue path;
    TValue isdeep;
    setobjectvalue(L, &path, checkpath(L, 1, method));
    setbvalue(&isdeep, deep);
    LuauObject* rule = pushnewobject(L, classof(library, extraclass(kExtraPathRule)));
    setmember(L, rule, kPathRulePathSlot, &path);
    setmember(L, rule, kPathRuleDeepSlot, &isdeep);
    return 1;
}

// `path:children()`: a rule finding the expressions and bindings whose path reads one name from `path`
static int path_children(lua_State* L)
{
    return pushreadsrule(L, "Path:children", false);
}

// `path:descendants()`: a rule finding the expressions and bindings that read one or more names from `path`, each as the
// whole read: `fs.path.join` in `fs.path.join(a)` for `fs`, not the `fs.path` inside it
static int path_descendants(lua_State* L)
{
    return pushreadsrule(L, "Path:descendants", true);
}

// `ast.Call:to(path)` and `ast.Binding:to(path)`: a rule finding the calls whose callee, or the bindings whose value,
// refers to `path`
static int node_to(lua_State* L)
{
    LibraryState* library = librarystate(L);
    const TValue* self = luaA_toobject(L, 1);
    bool callable = self && ttisclass(self) && (classvalue(self) == classof(library, kClass_Call) || classvalue(self) == classof(library, kClass_Binding));
    if (!callable)
        luaL_error(L, "to: expected ast.Call or ast.Binding as 'self'; call it as ast.Call:to(path)");

    TValue kind;
    TValue path;
    setobj(L, &kind, self);
    setobjectvalue(L, &path, checkpath(L, 2, "to"));
    LuauObject* rule = pushnewobject(L, classof(library, extraclass(kExtraPathRule)));
    setmember(L, rule, kPathRuleKindSlot, &kind);
    setmember(L, rule, kPathRulePathSlot, &path);
    return 1;
}

// `ast.Table:with(name)`: a rule finding the tables with a property whose key is statically `name`
static int table_with(lua_State* L)
{
    LibraryState* library = librarystate(L);
    const TValue* self = luaA_toobject(L, 1);
    if (!self || !ttisclass(self) || classvalue(self) != classof(library, kClass_Table))
        luaL_error(L, "with: expected ast.Table as 'self'; call it as ast.Table:with(name)");
    luaL_checktype(L, 2, LUA_TSTRING);

    TValue name;
    setobj(L, &name, luaA_toobject(L, 2));
    LuauObject* rule = pushnewobject(L, classof(library, extraclass(kExtraPropertyRule)));
    setmember(L, rule, kPropertyRuleNameSlot, &name);
    return 1;
}

// `Expr:path()` and `Binding:path()`
static int node_path(lua_State* L)
{
    LibraryState* library = librarystate(L);
    bool binding = lua_gettop(L) >= 1 && ttisobject(L->base) && objectvalue(L->base)->lclass == classof(library, kClass_Binding);
    return binding ? binding_path(L) : expr_path(L);
}

// A rule `query` takes: a node trait, or a class whose value implements ast.Rule (every node class does). `ast.Comment`
// isn't a rule but finds comments.
static LuauClass* checkkind(lua_State* L, LibraryState* library, int idx, const char* method)
{
    const TValue* kind = luaA_toobject(L, idx);
    if (!kind || !ttisclass(kind))
        luaL_error(L, "%s: expected an ast.Rule, got %s", method, luaL_typename(L, idx));

    LuauClass* classdef = classvalue(kind);
    LuauClass* rule = classof(library, kTrait_Rule);
    bool isrule = luaR_valueimplements(L, classdef, rule);
    if (!isrule)
        luaL_error(L, "%s: expected an ast.Rule, got %s '%s'", method, classdef->istrait ? "trait" : "class", getstr(classdef->name));
    return classdef;
}

// Reads the kinds a query asks for, every argument after `self`, and pushes the table that collects the matches.
// Comments aren't nodes, so `ast.Comment` can't be asked for together with node kinds.
static void startquery(lua_State* L, Query& query, const char* method)
{
    int top = lua_gettop(L);
    if (top < 2)
        luaL_error(L, "%s: expected an ast.Rule, got no value", method);

    LuauClass* comment = classof(query.library, extraclass(kExtraComment));
    LuauClass* pathrule = classof(query.library, extraclass(kExtraPathRule));
    for (int idx = 2; idx <= top; ++idx)
    {
        const TValue* value = luaA_toobject(L, idx);
        if (value && ttisobject(value) && objectvalue(value)->lclass == pathrule)
        {
            LuauObject* rule = objectvalue(value);
            PathValue path;
            readpath(L, objectvalue(member(rule, kPathRulePathSlot)), path);
            const TValue* kind = member(rule, kPathRuleKindSlot);
            if (ttisclass(kind))
                query.pathrules.push_back({classvalue(kind), path});
            else if (ttisboolean(member(rule, kPathRuleDeepSlot)) && bvalue(member(rule, kPathRuleDeepSlot)))
                query.descendantrules.push_back(path);
            else
                query.childrules.push_back(path);
            continue;
        }
        if (value && ttisobject(value) && objectvalue(value)->lclass == classof(query.library, extraclass(kExtraPath)))
        {
            PathValue path;
            readpath(L, objectvalue(value), path);
            query.pathrules.push_back({nullptr, path});
            continue;
        }
        if (value && ttisobject(value) && objectvalue(value)->lclass == classof(query.library, extraclass(kExtraPropertyRule)))
        {
            const TValue* name = member(objectvalue(value), kPropertyRuleNameSlot);
            query.properties.emplace_back(svalue(name), tsvalue(name)->len);
            continue;
        }

        LuauClass* kind = checkkind(L, query.library, idx, method);
        query.comments = query.comments || kind == comment;
        query.kinds.push_back(kind);
    }

    bool mixed = false;
    for (LuauClass* kind : query.kinds)
        mixed = mixed || (query.comments && kind != comment);
    if (mixed)
        luaL_error(L, "%s: ast.Comment needs a separate query from node kinds", method);

    luaL_checkstack(L, LUA_MINSTACK, "the syntax tree is nested too deeply");
    lua_newtable(L);
    query.result = lua_gettop(L);
}

int pushquery(lua_State* L)
{
    LibraryState* library = librarystate(L);
    int matches = lua_gettop(L);
    LuauObject* query = pushnewobject(L, classof(library, extraclass(kExtraQuery)));
    setmember(L, query, kQueryMatchesSlot, luaA_toobject(L, matches));
    TValue produced;
    setnvalue(&produced, 0);
    setmember(L, query, kQueryProducedSlot, &produced);
    lua_replace(L, matches);
    return 1;
}

static int node_query(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* node = checknode(L, library, "query");
    Query query{L, library};
    startquery(L, query, "Node:query");
    if (!query.comments)
        preparepruning(documentobject(library, node, kParseSlot), query, "Node:query");
    query.seen.insert(node);
    query.children(node, 0);
    return pushquery(L);
}

// The statement `offset` places from this one in its block, or nil
static int stepsibling(lua_State* L, const char* method, int offset)
{
    LibraryState* library = librarystate(L);
    LuauObject* node = checknode(L, library, method);
    pushsiblings(L, library, node);
    if (lua_isnil(L, -2))
        return 0;

    LuauObject* list = objectvalue(luaA_toobject(L, -2));
    double position = lua_tonumber(L, -1) + offset;
    LuauStorage* storage = luaR_storage(list);
    if (!storage || position < 1 || position > storage->count)
        return 0;

    TValue entry;
    luaR_storageread(storage, uint32_t(position) - 1, &entry);
    pushtvalue(L, &entry);
    return 1;
}

static int stat_next(lua_State* L)
{
    return stepsibling(L, "next", 1);
}

static int stat_previous(lua_State* L)
{
    return stepsibling(L, "previous", -1);
}

// The trait and class methods the schema can name, by name
static lua_CFunction nodemethod(const char* name)
{
    static const luaL_Reg kMethods[] = {
        {"location", node_location},
        {"parent", node_parent},
        {"ancestors", node_ancestors},
        {"siblings", node_siblings},
        {"source", node_source},
        {"original", node_original},
        {"inspect", node_inspect},
        {"query", node_query},
        {"__tostring", node_tostring},
        {"path", node_path},
        {"to", node_to},
        {"next", stat_next},
        {"previous", stat_previous},
        {"exits", doexpr_exits},
        {"has", placement_has},
        {"initializer", binding_initializer},
        {"uses", binding_uses},
        {"assignments", node_assignments},
        {"property", table_property},
        {"with", table_with},
        {"constant", expr_constant},
        {"module", expr_module},
        {"declaration", binding_declaration},
    };
    for (const luaL_Reg& method : kMethods)
    {
        if (strcmp(method.name, name) == 0)
            return method.func;
    }
    return NULL;
}

/*
** Comment, SyntaxError, NodeList and Document methods
*/

static int comment_location(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* comment = luaR_checknativeself(L, classof(library, extraclass(kExtraComment)), "location");
    const Location* location = locationof(library, comment, kCommentParseSlot, kCommentOriginSlot);
    if (!location)
        luaL_error(L, "Comment:location: this comment wasn't parsed from source, so it has no location");
    return pushlocation(L, library, *location);
}

static bool isblankline(const std::string& line)
{
    return line.find_first_not_of(" \t\r") == std::string::npos;
}

// `Comment:lines()`: the comment's text as lines, without the blank lines before and after them and without the
// indentation the lines that aren't blank share. A blank line inside stays as "".
static int comment_lines(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* comment = luaR_checknativeself(L, classof(library, extraclass(kExtraComment)), "lines");
    const TValue* textvalue = &luaR_members(comment)[kCommentTextSlot];
    std::string text = ttisstring(textvalue) ? std::string(svalue(textvalue), tsvalue(textvalue)->len) : std::string();

    std::vector<std::string> lines;
    size_t start = 0;
    while (start <= text.size())
    {
        size_t end = text.find('\n', start);
        if (end == std::string::npos)
            end = text.size();
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }

    size_t first = 0;
    while (first < lines.size() && isblankline(lines[first]))
        first++;
    size_t last = lines.size();
    while (last > first && isblankline(lines[last - 1]))
        last--;

    size_t indent = std::string::npos;
    for (size_t i = first; i < last; ++i)
    {
        if (!isblankline(lines[i]))
            indent = std::min(indent, lines[i].find_first_not_of(" \t"));
    }

    lua_createtable(L, int(last - first), 0);
    for (size_t i = first; i < last; ++i)
    {
        if (isblankline(lines[i]))
            lua_pushliteral(L, "");
        else
            lua_pushlstring(L, lines[i].data() + indent, lines[i].size() - indent);
        lua_rawseti(L, -2, int(i - first + 1));
    }
    return 1;
}

static int syntaxerror_location(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* error = luaR_checknativeself(L, classof(library, extraclass(kExtraSyntaxError)), "location");
    const Location* location = locationof(library, error, kErrorParseSlot, kErrorOriginSlot);
    if (!location)
        luaL_error(L, "SyntaxError:location: this error has no location");
    return pushlocation(L, library, *location);
}

// `ast.NodeList(a, b, c)`: a list Luwu code makes, which takes any node
static int nodelist_init(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* list = objectvalue(L->base);
    int count = lua_gettop(L) - 1;
    luaR_dequeinit(L, list, classof(library, library->nodetrait), uint32_t(count));
    for (int i = 2; i <= count + 1; ++i)
        luaR_dequepushback(L, list, luaA_toobject(L, i));
    return 0;
}

static void releaseparse(lua_State* L, void* data)
{
    DocumentState* state = *static_cast<DocumentState**>(data);
    if (state)
        state->release();
}

static int refuseconstruction(lua_State* L)
{
    luaL_error(L, "%s can't be made directly: ast.parse and ast.expr make them", luaL_typename(L, 1));
}

static LuauObject* checkdocument(lua_State* L, LibraryState* library, const char* method)
{
    return luaR_checknativeself(L, classof(library, extraclass(kExtraDocument)), method);
}

// `doc:source()`: the document's code as it is now, with every change made to its tree
static int document_source(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* document = checkdocument(L, library, "source");
    DocumentState* state = stateof(currentparse(document));
    const TValue* root = member(document, kDocRootSlot);
    if (!isnode(library, root))
    {
        lua_pushlstring(L, state->source.data(), state->source.size());
        return 1;
    }

    Printer printer{L, library, "Document:source", {}};
    std::string text = printer.documenttext(objectvalue(root), *state);
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

// `NodeList:query(kind, ...)`: Node:query over the list's entries, the entries included
static int nodelist_query(lua_State* L)
{
    LibraryState* library = librarystate(L);
    if (lua_gettop(L) < 1 || !isnodelist(library, L->base))
        luaL_error(L, "NodeList:query: expected a NodeList as 'self'");
    Query query{L, library};
    startquery(L, query, "NodeList:query");
    TValue list;
    setobj(L, &list, L->base);
    query.visit(&list, 0);
    return pushquery(L);
}

// `Document:requires(path)`: the never-reassigned locals holding `require(path)`
static int document_requires(lua_State* L)
{
    LibraryState* library = librarystate(L);
    checkdocument(L, library, "requires");
    size_t length = 0;
    const char* name = luaL_checklstring(L, 2, &length);
    PathValue path;
    path.kind = PathValue::Module;
    path.name.assign(name, length);
    pushpathobject(L, library, path, nullptr);
    return 1;
}


/*
** Document:update: reparses the code as it is now and moves the existing objects onto the new parse, so locations,
** paths, uses, comments and queries describe the current code again
*/

// defined with ast.parse below
static LuauObject* pushdocument(lua_State* L, LibraryState* library, int sourceindex);
static void pushoriginals(lua_State* L);
static void pusherrors(lua_State* L, LibraryState* library, LuauObject* document, const std::vector<ParseError>& errors);
static std::vector<ParseError> parsedocument(lua_State* L, DocumentState& state);

// The options the library parses with, which let the host's interrupt or memory limit stop the parse. An error can't
// unwind through the parser, so the interrupt runs in a protected call: its error stops the parse and stays on the stack
// for `finish`.
struct StoppableParse
{
    lua_State* L;
    DocumentState& state;
    CompileBudget budget;

    StoppableParse(lua_State* L, DocumentState& state)
        : L(L)
        , state(state)
    {
        budget.callback = interrupted;
        budget.context = this;
        budget.nextCheck = budget.interval;
    }

    ParseOptions options()
    {
        ParseOptions options;
        options.captureComments = true;
        options.storeCstData = true;
        options.noErrorLimit = true;
        options.language = Language::Luwu;
        options.budget = &budget;
        return options;
    }

    // Raises the error that stopped the parse, if one did
    void finish()
    {
        state.checkmemory(L);
        if (budget.stopped)
            lua_error(L);
    }

private:
    static int callinterrupt(lua_State* L)
    {
        if (void (*interrupt)(lua_State*, int) = L->global->cb.interrupt)
            interrupt(L, -1);
        return 0;
    }

    static int interrupted(void* context, unsigned long long)
    {
        StoppableParse* parse = static_cast<StoppableParse*>(context);
        if (parse->state.allocator.failed())
            return true;
        if (!parse->L->global->cb.interrupt)
            return false;
        return lua_cpcall(parse->L, callinterrupt, NULL) != LUA_OK;
    }
};

// Raises that the node or NodeList `twice` is in two places in the tree
static l_noret raisetwice(lua_State* L, LibraryState* library, LuauObject* twice)
{
    TValue repeated;
    setobjectvalue(L, &repeated, twice);
    bool islist = isnodelist(library, &repeated);
    // a list is named by a node that holds it
    anchorobject(L, islist ? objectvalue(member(twice, kListOwnerSlot)) : twice);
    // TODO: replace with Error.InvalidState in try-expressions
    luaL_error(
        L,
        "Document:update: %s is in the tree twice (%s). Take one out, or parse its code again to get a separate copy",
        islist ? "the same NodeList" : "the same node",
        luaL_tolstring(L, -1, NULL)
    );
}

// Moves the objects of a tree onto a new parse. The new parse bounds the work of the walk through both trees. The walk
// checks that every object has a match and fills tables for the new parse that nothing reads yet. Writes to the tree are
// queued for `commit`. `commit` makes them without allocating. An update that raises any error, such as running out of memory,
// leaves the tree as it was. The host's interrupt only runs here after an update has failed because it could change the tree
// during the walk.
struct Rebinder
{
    lua_State* L;
    LibraryState* library;
    // the Parse the Document is moving to
    TValue parse;
    // its new identity table and originals table, which the walk fills
    LuaTable* nodes;
    LuaTable* originals;
    WalkLimit limit;
    // the tree's root
    LuauObject* tree = NULL;
    // The new parse's object for each node and NodeList the walk has reached. The parser puts some bindings in two
    // places and the new parse does the same. A script that puts an object in two places gets two different matches.
    std::unordered_map<LuauObject*, LuauObject*> matched;
    // A field that points to a declaration elsewhere in the tree (`Identifier.binding`), and the object the new parse
    // built for that declaration
    struct Reference
    {
        LuauObject* holder;
        int slot;
        TValue target;
    };
    std::vector<Reference> references;
    // The writes `commit` makes: to an object's member, and to a NodeList's entry
    struct Write
    {
        LuauObject* object;
        int index;
        TValue value;
    };
    std::vector<Write> members;
    std::vector<Write> listentries;

    void queue(LuauObject* object, int slot, const TValue* value)
    {
        members.push_back({object, slot, *value});
    }

    // Every queued value is held by the old tree or the new one until this writes it
    void commit()
    {
        for (const Write& write : members)
            setmember(L, write.object, write.index, &write.value);

        for (const Write& write : listentries)
        {
            LuauStorage* storage = luaR_storage(write.object);
            luaR_storagewrite(storage, luaR_storageslot(storage, uint32_t(write.index)), &write.value);
            luaC_barrier(L, write.object, &write.value);
        }
    }

    void match(LuauObject* old, LuauObject* fresh)
    {
        auto [entry, added] = matched.emplace(old, fresh);
        if (!added && entry->second != fresh)
            raisetwice(L, library, old);
    }

    l_noret fail(const std::string& path)
    {
        // code with a node in two places may not parse back the same, such as a second `return`
        Descent walk{L, library, NULL, NULL};
        walk.descend(tree, 0);
        if (walk.twice)
            raisetwice(L, library, walk.twice);

        // TODO: replace with Error.InvalidState in try-expressions
        luaL_error(
            L,
            "Document:update: %s parsed back as different code, so the tree can't be updated; report this with the code",
            path.c_str()
        );
    }

    void put(LuaTable* table, const TValue* key, const TValue* value)
    {
        TValue* slot = luaH_set(L, table, key);
        setobj2t(L, slot, value);
        luaC_barriert(L, table, key);
        luaC_barriert(L, table, value);
    }

    // `owner`'s originals, the values its fields or entries have now
    LuaTable* snapshot(LuauObject* owner)
    {
        luaL_checkstack(L, 1, "the syntax tree is nested too deeply");
        lua_newtable(L);
        TValue key;
        setobjectvalue(L, &key, owner);
        put(originals, &key, luaA_toobject(L, -1));
        LuaTable* values = hvalue(luaA_toobject(L, -1));
        lua_pop(L, 1);
        return values;
    }

    void record(LuaTable* values, int index, const TValue* value)
    {
        TValue* slot = luaH_setnum(L, values, index);
        setobj2t(L, slot, value);
        luaC_barriert(L, values, value);
    }

    std::vector<TValue> entries(LuauObject* list)
    {
        luaR_readycontainer(L, list);
        std::vector<TValue> result;
        LuauStorage* storage = luaR_storage(list);
        for (uint32_t i = 0; storage && i < storage->count; ++i)
        {
            TValue entry;
            luaR_storageread(storage, i, &entry);
            result.push_back(entry);
        }
        return result;
    }

    // Gives `old` the comments the new parse attached to `fresh`. A query finds these objects and their owner through
    // the identity table.
    void comments(LuauObject* old, LuauObject* fresh)
    {
        const TValue* attached = member(fresh, kCommentsSlot);
        queue(old, kCommentsSlot, attached);
        if (!ttisobject(attached))
            return;

        TValue owner;
        setobjectvalue(L, &owner, old);
        LuauObject* holder = objectvalue(attached);
        auto adopt = [&](const TValue* comment)
        {
            if (!ttisobject(comment))
                return;
            setmember(L, objectvalue(comment), kCommentOwnerSlot, &owner);
            setmember(L, objectvalue(comment), kCommentParseSlot, &parse);
            put(nodes, member(objectvalue(comment), kCommentOriginSlot), comment);
        };
        const TValue* above = member(holder, 0);
        for (int i = 1; ttistable(above) && !ttisnil(luaH_getnum(hvalue(above), i)); ++i)
            adopt(luaH_getnum(hvalue(above), i));
        adopt(member(holder, 1));
    }

    void node(LuauObject* old, LuauObject* fresh, const std::string& path, int depth)
    {
        if (limit.exceeded(depth))
            luaL_error(L, "Document:update: the tree is nested too deeply");
        match(old, fresh);
        if (old->lclass != fresh->lclass)
            fail(path);

        TValue oldvalue;
        setobjectvalue(L, &oldvalue, old);
        queue(old, kParseSlot, &parse);
        queue(old, kOriginSlot, member(fresh, kOriginSlot));
        put(nodes, member(fresh, kOriginSlot), &oldvalue);
        comments(old, fresh);
        LuaTable* values = snapshot(old);

        for (uint32_t slot = kFirstFieldSlot; slot < old->lclass->numberofinstancemembers; ++slot)
        {
            const TValue* now = member(old, int(slot));
            const TValue* parsed = member(fresh, int(slot));
            std::string fieldpath = path + "." + getstr(old->lclass->offsettomember[slot]);
            // the value the field has after the update
            TValue next = *now;
            if (isreference(library, old->lclass, slot))
            {
                // `connect` sets it once every object is in the identity table
                references.push_back({old, int(slot), *parsed});
                continue;
            }
            else if (isnode(library, now) && isnode(library, parsed))
            {
                if (LuauObject* group = addedgroup(now, parsed))
                {
                    TValue holder;
                    setobjectvalue(L, &holder, old);
                    next = wrap(*now, group, holder, fieldpath, depth);
                    queue(old, int(slot), &next);
                }
                else
                {
                    node(objectvalue(now), objectvalue(parsed), fieldpath, depth + 1);
                }
            }
            else if (isnodelist(library, now) && isnodelist(library, parsed))
            {
                list(objectvalue(now), objectvalue(parsed), fieldpath, depth + 1);
            }
            else if (isnode(library, now) || isnode(library, parsed) || isnodelist(library, now) || isnodelist(library, parsed))
            {
                fail(fieldpath);
            }
            else
            {
                // the value as the new parse reads it, which printing may have spelled differently
                next = *parsed;
                queue(old, int(slot), &next);
            }

            record(values, int(slot), &next);
        }
    }

    // The Group that the new parse has around the object `old` because printing added parentheses there, or NULL
    LuauObject* addedgroup(const TValue* old, const TValue* parsed)
    {
        LuauClass* groupclass = classof(library, kClass_Group);
        bool added = objectvalue(parsed)->lclass == groupclass && objectvalue(old)->lclass != groupclass;
        return added ? objectvalue(parsed) : nullptr;
    }

    // Moves `operand` onto the new parse inside `group`, puts the Group in `holder` in place of `operand` and returns it
    TValue wrap(
        const TValue operand,
        LuauObject* group,
        const TValue holder,
        const std::string& path,
        int depth
    )
    {
        const TValue* inner = member(group, kSlot_Group_expr);
        if (!isnode(library, inner))
            fail(path);
        node(objectvalue(&operand), objectvalue(inner), path + ".expr", depth + 1);

        TValue grouped;
        setobjectvalue(L, &grouped, group);
        put(nodes, member(group, kOriginSlot), &grouped);
        queue(group, kParentSlot, &holder);
        queue(group, kSlot_Group_expr, &operand);
        queue(objectvalue(&operand), kParentSlot, &grouped);
        record(snapshot(group), kSlot_Group_expr, &operand);
        return grouped;
    }

    // Points each reference at what the new parse resolved it to, which changes when a declaration was added or removed
    void connect()
    {
        for (const Reference& reference : references)
        {
            const TValue* target = &reference.target;
            if (isnode(library, target))
            {
                const TValue* origin = member(objectvalue(target), kOriginSlot);
                const TValue* moved = luaH_get(nodes, origin);
                if (ttisnil(moved))
                    put(nodes, origin, target);
                else
                    target = moved;
            }
            queue(reference.holder, reference.slot, target);
        }
    }

    void list(LuauObject* old, LuauObject* fresh, const std::string& path, int depth)
    {
        match(old, fresh);
        std::vector<TValue> now = entries(old);
        std::vector<TValue> parsed = entries(fresh);
        if (now.size() != parsed.size())
            fail(path);

        queue(old, kListParseSlot, &parse);
        LuaTable* values = snapshot(old);

        for (size_t i = 0; i < now.size(); ++i)
        {
            std::string entrypath = path + "[" + std::to_string(i + 1) + "]";
            if (!isnode(library, &now[i]) || !isnode(library, &parsed[i]))
                fail(entrypath);

            if (LuauObject* group = addedgroup(&now[i], &parsed[i]))
            {
                TValue grouped = wrap(now[i], group, *member(old, kListOwnerSlot), entrypath, depth);
                listentries.push_back({old, int(i), grouped});
                record(values, int(i + 1), &grouped);
                continue;
            }

            node(objectvalue(&now[i]), objectvalue(&parsed[i]), entrypath, depth + 1);
            record(values, int(i + 1), &now[i]);
        }
    }
};

static int document_update(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* document = checkdocument(L, library, "update");
    LuauObject* old = currentparse(document);
    const TValue* root = member(document, kDocRootSlot);
    if (!isnode(library, root))
        return 0;

    Printer printer{L, library, "Document:update", {}};
    std::string text = printer.documenttext(objectvalue(root), *stateof(old));

    // the new parse, built into a scratch Document whose objects are only read
    lua_pushlstring(L, text.data(), text.size());
    LuauObject* scratch = pushdocument(L, library, lua_gettop(L));
    LuauObject* parse = currentparse(scratch);
    DocumentState* state = stateof(parse);
    std::vector<ParseError> errors = parsedocument(L, *state);
    bool replaced = currentparse(document) != old || !isnode(library, root);
    if (replaced)
        luaL_error(L, "Document:update: the host's interrupt changed the document while it was updating");

    pushtvalue(L, member(scratch, kDocParseSlot));
    Builder b(L, -1);
    pushValue(b, state->root);
    setmember(L, scratch, kDocRootSlot, L->top - 1);
    lua_pop(L, 1);

    luaL_checkstack(L, 3, "the syntax tree is nested too deeply");
    lua_newtable(L);
    int nodesindex = lua_gettop(L);
    pushoriginals(L);
    int originalsindex = lua_gettop(L);

    // The objects in the tree get new originals. Objects taken out of it keep the parse that built them, with its
    // originals. Printing reads those when Luwu code puts the objects back.
    Rebinder rebinder{L, library, {}, hvalue(luaA_toobject(L, nodesindex)), hvalue(luaA_toobject(L, originalsindex))};
    setobjectvalue(L, &rebinder.parse, parse);
    rebinder.tree = objectvalue(root);
    if (!isnode(library, member(scratch, kDocRootSlot)))
        rebinder.fail("root");
    rebinder.node(objectvalue(root), objectvalue(member(scratch, kDocRootSlot)), "root", 0);
    rebinder.connect();

    // Everything that allocates comes before the tree changes
    lua_newtable(L);
    int emptyindex = lua_gettop(L);
    pusherrors(L, library, scratch, errors);
    int errorsindex = lua_gettop(L);

    rebinder.commit();

    // The Document moves to the new parse. Nodes removed from the tree still hold the old one, whose identity table is
    // emptied because it holds the nodes that moved.
    setmember(L, old, kParseNodesSlot, luaA_toobject(L, emptyindex));
    TValue documentvalue;
    setobjectvalue(L, &documentvalue, document);
    setmember(L, parse, kParseDocumentSlot, &documentvalue);
    setmember(L, parse, kParseNodesSlot, luaA_toobject(L, nodesindex));
    setmember(L, parse, kParseOriginalsSlot, luaA_toobject(L, originalsindex));
    setmember(L, document, kDocParseSlot, &rebinder.parse);
    setmember(L, document, kDocOriginalTextSlot, member(scratch, kDocOriginalTextSlot));
    setmember(L, document, kDocErrorsSlot, luaA_toobject(L, errorsindex));
    lua_settop(L, 1);
    return 0;
}

static int document_query(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* document = checkdocument(L, library, "query");
    Query query{L, library};
    startquery(L, query, "Document:query");
    bool comments = query.comments;
    query.comments = false;
    TValue root;
    setobj(L, &root, member(document, kDocRootSlot));
    if (!comments)
    {
        preparepruning(document, query, "Document:query");
        query.visit(&root, 0);
        return pushquery(L);
    }

    // Every comment in source order: building the whole tree first gives the attached ones their owners
    query.kinds = {classof(library, library->nodetrait)};
    query.visit(&root, 0);
    lua_settop(L, 1);
    lua_newtable(L);
    pushtvalue(L, member(document, kDocParseSlot));
    Builder b(L, -1);
    TValue nothing;
    setnilvalue(&nothing);
    const ArenaVector<Comment>& all = b.state->commentlocations;
    for (size_t i = 0; i < all.size(); ++i)
    {
        pushcomment(b, i, &nothing);
        lua_rawseti(L, 2, int(i + 1));
    }
    lua_settop(L, 2);
    return pushquery(L);
}

/*
** Query: `next`, `all` and loops over the nodes a query found
*/

static LuauObject* checkquery(lua_State* L, const char* method)
{
    return luaR_checknativeself(L, classof(librarystate(L), extraclass(kExtraQuery)), method);
}

static LuaTable* querymatches(LuauObject* query)
{
    return hvalue(member(query, kQueryMatchesSlot));
}

static int query_next(lua_State* L)
{
    LuauObject* query = checkquery(L, "next");
    int produced = int(nvalue(member(query, kQueryProducedSlot)));
    LuaTable* matches = querymatches(query);
    if (produced >= luaH_getn(matches))
    {
        lua_pushnil(L);
        return 1;
    }

    TValue next;
    setnvalue(&next, double(produced + 1));
    setmember(L, query, kQueryProducedSlot, &next);
    pushtvalue(L, luaH_getnum(matches, produced + 1));
    return 1;
}

static int query_all(lua_State* L)
{
    LuauObject* query = checkquery(L, "all");
    int produced = int(nvalue(member(query, kQueryProducedSlot)));
    LuaTable* matches = querymatches(query);
    int count = luaH_getn(matches);
    int left = count > produced ? count - produced : 0;

    lua_createtable(L, left, 0);
    for (int i = 1; i <= left; ++i)
    {
        pushtvalue(L, luaH_getnum(matches, produced + i));
        lua_rawseti(L, -2, i);
    }
    TValue end;
    setnvalue(&end, double(produced + left));
    setmember(L, query, kQueryProducedSlot, &end);
    return 1;
}

// A loop's step: the next node, which ends the loop once it's nil
static int query_step(lua_State* L)
{
    lua_settop(L, 1);
    return query_next(L);
}

static int query_iter(lua_State* L)
{
    checkquery(L, "__iter");
    lua_pushcfunction(L, query_step, "Query.next");
    lua_pushvalue(L, 1);
    lua_pushnil(L);
    return 3;
}

/*
** Building the library
*/

static const uint16_t kPrivate = LBC_CLASSMEMBER_PRIVATE;
static const uint16_t kConst = LBC_CLASSMEMBER_CONST;

// Records the class on top of the stack and anchors it against collection, since the library's table can be changed
static void anchorclass(lua_State* L, LibraryState* library, ClassId id, LuauClass* classdef)
{
    library->classes[id] = classdef;
    lua_getfield(L, LUA_REGISTRYINDEX, kClassesKey);
    lua_pushvalue(L, -2);
    lua_rawseti(L, -2, id + 1);
    lua_pop(L, 1);
}

static void addclass(lua_State* L, LibraryState* library, ClassId id, LuauClass* classdef)
{
    anchorclass(L, library, id, classdef);
    lua_setfield(L, -2, getstr(classdef->name));
}

// Makes `classdef` implement `traits` and every trait they need, as a class statement's `implements` list does
static void implementtraits(lua_State* L, LibraryState* library, LuauClass* classdef, const ClassId* traits, int count)
{
    std::vector<ClassId> all;
    std::vector<ClassId> queue(traits, traits + count);
    while (!queue.empty())
    {
        ClassId trait = queue.back();
        queue.pop_back();
        if (std::find(all.begin(), all.end(), trait) != all.end())
            continue;
        all.push_back(trait);
        const NodeTraitInfo& info = kNodeTraits[trait - kNodeClassCount];
        queue.insert(queue.end(), info.needs, info.needs + info.needcount);
    }
    if (all.empty())
        return;

    int n = int(all.size());
    luaL_checkstack(L, 2 * n, "too many traits");
    ptrdiff_t listed = savestack(L, L->top);
    for (ClassId trait : all)
    {
        setclassvalue(L, L->top, classof(library, trait));
        incr_top(L);
    }
    for (int i = 0; i < n; ++i)
    {
        setnvalue(L->top, 0);
        incr_top(L);
    }

    classdef->traitspending = true;
    luaR_implementtraits(L, classdef, restorestack(L, listed), uint32_t(n));
    L->top = restorestack(L, listed);
    luaR_runimplementedhooks(L, classdef);
}

static void addtraits(lua_State* L, LibraryState* library)
{
    for (int i = 0; i < kNodeTraitCount; ++i)
    {
        const NodeTraitInfo& info = kNodeTraits[i];
        std::vector<luaR_NativeMember> members;
        for (int m = 0; m < info.methodcount; ++m)
        {
            lua_CFunction method = nodemethod(info.methods[m]);
            if (!method)
                luaL_error(L, "the ast library has no method '%s' for trait '%s'", info.methods[m], info.name);
            members.push_back({info.methods[m], method, 0, NULL, false});
        }

        LuauClass* trait = luaR_newnativetrait(L, info.name, members.data(), int(members.size()));

        // what it needs, so the runtime sees that Expr needs Rule through Node (`class.implements(ast.Expr, ast.Rule)`)
        luaL_checkstack(L, info.needcount, "too many traits");
        for (int n = 0; n < info.needcount; ++n)
        {
            setclassvalue(L, L->top, classof(library, info.needs[n]));
            incr_top(L);
        }
        luaR_setneeds(L, trait, info.needcount);
        addclass(L, library, kNodeClassCount + i, trait);
        if (strcmp(info.name, "Node") == 0)
            library->nodetrait = kNodeClassCount + i;
    }
}

static void addnodeclasses(lua_State* L, LibraryState* library)
{
    for (int i = 0; i < kNodeClassCount; ++i)
    {
        const NodeClassInfo& info = kNodeClasses[i];
        std::vector<luaR_NativeMember> members = {
            {"comments", NULL, 0, NULL, false},
            {"document", NULL, kPrivate, NULL, false},
            {"origin", NULL, kPrivate, NULL, false},
            {"holder", NULL, kPrivate, NULL, false},
        };
        members.insert(members.end(), info.fields, info.fields + info.fieldcount);
        for (int m = 0; m < info.methodcount; ++m)
        {
            lua_CFunction method = nodemethod(info.methods[m]);
            if (!method)
                luaL_error(L, "the ast library has no method '%s' for class '%s'", info.methods[m], info.name);
            members.push_back({info.methods[m], method, 0, NULL, false});
        }
        // statics go last (luaR_newnativeclass)
        members.insert(members.end(), info.statics, info.statics + info.staticcount);
        for (int m = 0; m < info.classmethodcount; ++m)
        {
            lua_CFunction method = nodemethod(info.classmethods[m]);
            if (!method)
                luaL_error(L, "the ast library has no function '%s' for class '%s'", info.classmethods[m], info.name);
            members.push_back({info.classmethods[m], method, LBC_CLASSMEMBER_ONVALUE, NULL, false});
        }
        LuauClass* classdef = luaR_newnativeclass(L, info.name, members.data(), int(members.size()), NULL);
        implementtraits(L, library, classdef, info.traits, info.traitcount);
        addclass(L, library, i, classdef);
        library->nodeclasses.insert(classdef);

        if (strcmp(info.name, "Identifier") == 0)
            library->identifier = i;
    }
}

// The number of members in a member table
template<size_t N>
static int membercount(const luaR_NativeMember (&)[N])
{
    return int(N);
}

// Registers the class of the rule objects a rule helper makes, on top of the stack, and pops it. It implements ast.Rule
// and is anchored like the library's classes, but it isn't in the library's table: rules come from the helpers.
static void addruleclass(lua_State* L, LibraryState* library, ClassId id, LuauClass* classdef)
{
    ClassId rule = kTrait_Rule;
    implementtraits(L, library, classdef, &rule, 1);
    library->classes[id] = classdef;
    lua_getfield(L, LUA_REGISTRYINDEX, kClassesKey);
    lua_pushvalue(L, -2);
    lua_rawseti(L, -2, id + 1);
    lua_pop(L, 2);
}

/*
** __tostring for the classes that aren't nodes, so printing one while debugging says what it is
*/

static int pushstring(lua_State* L, const std::string& text)
{
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

static std::string plural(int count, const char* noun)
{
    return std::to_string(count) + " " + noun + (count == 1 ? "" : "s");
}

static int countof(const TValue* table)
{
    return ttistable(table) ? luaH_getn(hvalue(table)) : 0;
}

// `Document (3 lines, 1 syntax error)`
static int document_tostring(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* document = checkdocument(L, library, "__tostring");
    DocumentState* state = stateof(currentparse(document));
    int lines = int(state->lineoffsets.size());
    int errors = countof(member(document, kDocErrorsSlot));
    std::string text = "Document (" + plural(lines, "line");
    if (errors > 0)
        text += ", " + plural(errors, "syntax error");
    return pushstring(L, text + ")");
}

// `Query (2 nodes left)`
static int query_tostring(lua_State* L)
{
    LuauObject* query = checkquery(L, "__tostring");
    int left = luaH_getn(querymatches(query)) - int(nvalue(member(query, kQueryProducedSlot)));
    return pushstring(L, "Query (" + plural(left > 0 ? left : 0, "node") + " left)");
}

// `ast.Call:to(require("@std/thread").spawn)`, `require("@std/fs").path:children()` or `:descendants()`
static int pathrule_tostring(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* rule = luaR_checknativeself(L, classof(library, extraclass(kExtraPathRule)), "__tostring");
    const TValue* kind = member(rule, kPathRuleKindSlot);
    pushtvalue(L, member(rule, kPathRulePathSlot));
    std::string path = luaL_tolstring(L, -1, NULL);
    const TValue* deep = member(rule, kPathRuleDeepSlot);
    if (!ttisclass(kind))
        return pushstring(L, path + (ttisboolean(deep) && bvalue(deep) ? ":descendants()" : ":children()"));
    return pushstring(L, std::string("ast.") + getstr(classvalue(kind)->name) + ":to(" + path + ")");
}

// `ast.Table:with("path")`
static int propertyrule_tostring(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* rule = luaR_checknativeself(L, classof(library, extraclass(kExtraPropertyRule)), "__tostring");
    const TValue* name = member(rule, kPropertyRuleNameSlot);
    return pushstring(L, std::string("ast.Table:with(\"") + (ttisstring(name) ? svalue(name) : "?") + "\")");
}

// `Comments (1 above, 1 after)`
static int comments_tostring(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* comments = luaR_checknativeself(L, classof(library, extraclass(kExtraComments)), "__tostring");
    std::string text = "Comments (" + std::to_string(countof(member(comments, 0))) + " above";
    if (ttisobject(member(comments, 1)))
        text += ", 1 after";
    return pushstring(L, text + ")");
}

static std::string where(const Location* location)
{
    if (!location)
        return "";
    return " at " + std::to_string(location->begin.line + 1) + ":" + std::to_string(location->begin.column + 1);
}

// `Comment at 1:1: -- the cat's name`
static int comment_tostring(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* comment = luaR_checknativeself(L, classof(library, extraclass(kExtraComment)), "__tostring");
    const TValue* prefix = member(comment, kCommentPrefixSlot);
    const TValue* text = member(comment, kCommentTextSlot);
    std::string body = std::string(ttisstring(prefix) ? svalue(prefix) : "--") + (ttisstring(text) ? svalue(text) : "");
    std::string firstline = body.substr(0, body.find('\n'));
    const Location* location = locationof(library, comment, kCommentParseSlot, kCommentOriginSlot);
    return pushstring(L, "Comment" + where(location) + ": " + firstline);
}

// `3:7`, the line and column
static int location_tostring(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* location = luaR_checknativeself(L, classof(library, extraclass(kExtraLocation)), "__tostring");
    pushtvalue(L, member(location, 0));
    std::string line = luaL_tolstring(L, -1, NULL);
    pushtvalue(L, member(location, 1));
    std::string column = luaL_tolstring(L, -1, NULL);
    return pushstring(L, line + ":" + column);
}

// `SyntaxError at 3:9: Expected identifier when parsing expression, got ')'`
static int syntaxerror_tostring(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* error = luaR_checknativeself(L, classof(library, extraclass(kExtraSyntaxError)), "__tostring");
    const TValue* message = member(error, kErrorMessageSlot);
    const Location* location = locationof(library, error, kErrorParseSlot, kErrorOriginSlot);
    return pushstring(L, "SyntaxError" + where(location) + ": " + (ttisstring(message) ? svalue(message) : ""));
}

// `Fragment (1 syntax error): Binary at 1:1: 1 +`
static int fragment_tostring(lua_State* L)
{
    LibraryState* library = librarystate(L);
    LuauObject* fragment = luaR_checknativeself(L, classof(library, extraclass(kExtraFragment)), "__tostring");
    std::string text = "Fragment (" + plural(countof(member(fragment, 1)), "syntax error") + ")";
    if (!ttisnil(member(fragment, 0)))
    {
        pushtvalue(L, member(fragment, 0));
        text += std::string(": ") + luaL_tolstring(L, -1, NULL);
    }
    return pushstring(L, text);
}

static void addextraclasses(lua_State* L, LibraryState* library)
{
    static const luaR_NativeMember kNodeListMembers[] = {
        {"document", NULL, kPrivate, NULL, false},
        {"owner", NULL, kPrivate, NULL, false},
        {"pending", NULL, kPrivate, NULL, false},
        {"query", nodelist_query, 0, NULL, false},
    };
    LuauClass* nodelist = luaR_newdequeclass(L, "NodeList", "nodelist", kNodeListMembers, membercount(kNodeListMembers), nodelist_init, fillnodelist);
    addclass(L, library, extraclass(kExtraNodeList), nodelist);

    static const luaR_NativeMember kDocumentMembers[] = {
        {"root", NULL, kConst, NULL, false},
        {"errors", NULL, kConst, NULL, false},
        {"original", NULL, kConst, NULL, false},
        {"parse", NULL, kPrivate, NULL, false},
        {"source", document_source, 0, NULL, false},
        {"update", document_update, 0, NULL, false},
        {"query", document_query, 0, NULL, false},
        {"requires", document_requires, 0, NULL, false},
        {"__tostring", document_tostring, 0, NULL, false},
    };
    LuauClass* document = luaR_newnativeclass(L, "Document", kDocumentMembers, membercount(kDocumentMembers), refuseconstruction);
    addclass(L, library, extraclass(kExtraDocument), document);

    static const luaR_NativeMember kParseMembers[] = {
        {"document", NULL, kPrivate, NULL, false},
        {"nodes", NULL, kPrivate, NULL, false},
        {"originals", NULL, kPrivate, NULL, false},
    };
    LuauClass* parse = luaR_newnativeclass(L, "Parse", kParseMembers, membercount(kParseMembers), refuseconstruction);
    luaR_setclassnativedata(parse, sizeof(DocumentState*), releaseparse);
    anchorclass(L, library, extraclass(kExtraParse), parse);
    lua_pop(L, 1);

    static const luaR_NativeMember kCommentsMembers[] = {
        {"above", NULL, 0, NULL, false},
        {"after", NULL, 0, NULL, false},
        {"__tostring", comments_tostring, 0, NULL, false},
    };
    addclass(L, library, extraclass(kExtraComments), luaR_newnativeclass(L, "Comments", kCommentsMembers, membercount(kCommentsMembers), NULL));

    static const luaR_NativeMember kCommentMembers[] = {
        {"text", NULL, kConst, NULL, false},
        {"prefix", NULL, kConst, NULL, false},
        {"isdoc", NULL, kConst, NULL, false},
        {"owner", NULL, kConst, NULL, false},
        {"document", NULL, kPrivate, NULL, false},
        {"origin", NULL, kPrivate, NULL, false},
        {"location", comment_location, 0, NULL, false},
        {"lines", comment_lines, 0, NULL, false},
        {"__tostring", comment_tostring, 0, NULL, false},
    };
    addclass(L, library, extraclass(kExtraComment), luaR_newnativeclass(L, "Comment", kCommentMembers, membercount(kCommentMembers), NULL));
    ClassId rule = kTrait_Rule;
    implementtraits(L, library, classof(library, extraclass(kExtraComment)), &rule, 1);

    static const luaR_NativeMember kLocationMembers[] = {
        {"line", NULL, kConst, NULL, false},
        {"column", NULL, kConst, NULL, false},
        {"__tostring", location_tostring, 0, NULL, false},
    };
    addclass(L, library, extraclass(kExtraLocation), luaR_newnativeclass(L, "Location", kLocationMembers, membercount(kLocationMembers), luaR_fieldsinit));

    static const luaR_NativeMember kSyntaxErrorMembers[] = {
        {"message", NULL, kConst, NULL, false},
        {"document", NULL, kPrivate, NULL, false},
        {"origin", NULL, kPrivate, NULL, false},
        {"location", syntaxerror_location, 0, NULL, false},
        {"__tostring", syntaxerror_tostring, 0, NULL, false},
    };
    addclass(L, library, extraclass(kExtraSyntaxError), luaR_newnativeclass(L, "SyntaxError", kSyntaxErrorMembers, membercount(kSyntaxErrorMembers), refuseconstruction));

    static const luaR_NativeMember kFragmentMembers[] = {
        {"node", NULL, kConst, NULL, false},
        {"errors", NULL, kConst, NULL, false},
        {"__tostring", fragment_tostring, 0, NULL, false},
    };
    addclass(L, library, extraclass(kExtraFragment), luaR_newnativeclass(L, "Fragment", kFragmentMembers, membercount(kFragmentMembers), refuseconstruction));

    static const luaR_NativeMember kQueryMembers[] = {
        {"matches", NULL, kPrivate, NULL, false},
        {"produced", NULL, kPrivate, NULL, false},
        {"next", query_next, 0, NULL, false},
        {"all", query_all, 0, NULL, false},
        {"__iter", query_iter, 0, NULL, false},
        {"__tostring", query_tostring, 0, NULL, false},
    };
    addclass(L, library, extraclass(kExtraQuery), luaR_newnativeclass(L, "Query", kQueryMembers, membercount(kQueryMembers), refuseconstruction));

    static const luaR_NativeMember kPathMembers[] = {
        {"module", NULL, kPrivate, NULL, false},
        {"global", NULL, kPrivate, NULL, false},
        {"binding", NULL, kPrivate, NULL, false},
        {"steps", NULL, kPrivate, NULL, false},
        {"join", path_join, 0, NULL, false},
        {"children", path_children, 0, NULL, false},
        {"descendants", path_descendants, 0, NULL, false},
        {"__eq", path_eq, 0, NULL, false},
        {"__tostring", path_tostring, 0, NULL, false},
    };
    addclass(L, library, extraclass(kExtraPath), luaR_newnativeclass(L, "Path", kPathMembers, membercount(kPathMembers), refuseconstruction));
    implementtraits(L, library, classof(library, extraclass(kExtraPath)), &rule, 1);

    static const luaR_NativeMember kPathRuleMembers[] = {
        {"kind", NULL, kPrivate, NULL, false},
        {"path", NULL, kPrivate, NULL, false},
        {"deep", NULL, kPrivate, NULL, false},
        {"__tostring", pathrule_tostring, 0, NULL, false},
    };
    LuauClass* pathrule = luaR_newnativeclass(L, "PathRule", kPathRuleMembers, membercount(kPathRuleMembers), refuseconstruction);
    addruleclass(L, library, extraclass(kExtraPathRule), pathrule);

    static const luaR_NativeMember kPropertyRuleMembers[] = {
        {"name", NULL, kPrivate, NULL, false},
        {"__tostring", propertyrule_tostring, 0, NULL, false},
    };
    LuauClass* propertyrule = luaR_newnativeclass(L, "PropertyRule", kPropertyRuleMembers, membercount(kPropertyRuleMembers), refuseconstruction);
    addruleclass(L, library, extraclass(kExtraPropertyRule), propertyrule);
}

/*
** ast.parse and ast.expr
*/

static void checkresults(lua_State* L, const char* function)
{
    if (!L->global->builtinclasses[LUWU_BUILTIN_OK])
        luaL_error(L, "%s needs the result library for its Ok and Err: open it (luaopen_result) before the ast library", function);
}

// Pushes an empty table for a Parse's `originals`, with weak keys
// allow(copied-code): Serialization's pushWeakKeyedTable is the same few stack operations. The two libraries share only the
// VM's public API. It has no function for a weak table.
static void pushoriginals(lua_State* L)
{
    lua_newtable(L);
    lua_createtable(L, 0, 1);
    lua_pushliteral(L, "k");
    lua_setfield(L, -2, "__mode");
    lua_setmetatable(L, -2);
}

// Pushes a new Document whose Parse holds the source at `sourceindex`, not parsed yet
static LuauObject* pushdocument(lua_State* L, LibraryState* library, int sourceindex)
{
    size_t length = 0;
    const char* source = luaL_checklstring(L, sourceindex, &length);
    luaL_checkstack(L, LUA_MINSTACK, "the syntax tree is nested too deeply");

    LuauObject* document = pushnewobject(L, classof(library, extraclass(kExtraDocument)));
    setmember(L, document, kDocOriginalTextSlot, luaA_toobject(L, sourceindex));

    LuauObject* parse = pushnewobject(L, classof(library, extraclass(kExtraParse)));
    setmember(L, parse, kParseDocumentSlot, L->top - 2);
    lua_newtable(L);
    setmember(L, parse, kParseNodesSlot, L->top - 1);
    lua_pop(L, 1);
    pushoriginals(L);
    setmember(L, parse, kParseOriginalsSlot, L->top - 1);
    lua_pop(L, 1);

    DocumentState* state = new DocumentState(L);
    *static_cast<DocumentState**>(luaR_objectdata(parse)) = state;
    setmember(L, document, kDocParseSlot, L->top - 1);
    lua_pop(L, 1);

    // the lexer reads the byte after the source
    char* text = static_cast<char*>(state->allocator.allocate(length + 1));
    memcpy(text, source, length);
    text[length] = 0;
    state->source = std::string_view(text, length);
    computelineoffsets(*state);
    state->checkmemory(L);
    return document;
}

// Moves what the library reads from the parser's result into the parse's arena, and gives the syntax errors, which
// pusherrors turns into objects. Raises the error that stopped the parse, if one did.
template<typename Result>
static std::vector<ParseError> keepresult(DocumentState& state, StoppableParse& parse, Result& result)
{
    parse.finish();
    state.commentlocations.assign(result.commentLocations.begin(), result.commentLocations.end());
    state.cst.fill(state.allocator, result.cstNodeMap);
    state.checkmemory(parse.L);
    return std::move(result.errors);
}

// Parses `state`'s source as a module
static std::vector<ParseError> parsedocument(lua_State* L, DocumentState& state)
{
    StoppableParse parse(L, state);
    AstNameTable names(state.allocator);
    ParseResult result = Parser::parse(state.source.data(), state.source.size(), names, state.allocator, parse.options());
    std::vector<ParseError> errors = keepresult(state, parse, result);
    state.root = result.root;
    state.tree = result.root;
    attachcomments(state);
    state.checkmemory(L);
    return errors;
}

// Pushes a table of SyntaxError objects for `errors`, the ones `document`'s current parse gave
static void pusherrors(lua_State* L, LibraryState* library, LuauObject* document, const std::vector<ParseError>& errors)
{
    DocumentState* state = stateof(currentparse(document));
    // reserved once, since the origins point to the entries
    state->errorlocations.reserve(errors.size());
    lua_createtable(L, int(errors.size()), 0);
    for (size_t i = 0; i < errors.size(); ++i)
    {
        LuauObject* error = pushnewobject(L, classof(library, extraclass(kExtraSyntaxError)));
        lua_pushstring(L, errors[i].getMessage().c_str());
        setmember(L, error, kErrorMessageSlot, L->top - 1);
        lua_pop(L, 1);
        setmember(L, error, kErrorParseSlot, member(document, kDocParseSlot));

        state->errorlocations.push_back(errors[i].getLocation());
        Location* location = &state->errorlocations.back();
        TValue origin;
        setpvalue(&origin, location, 0);
        setmember(L, error, kErrorOriginSlot, &origin);
        state->origins[location] = {*location};
        state->checkmemory(L);
        lua_rawseti(L, -2, int(i + 1));
    }
}

static int ast_parse(lua_State* L)
{
    checkresults(L, "ast.parse");
    LibraryState* library = librarystate(L);
    LuauObject* document = pushdocument(L, library, 1);
    int documentindex = lua_gettop(L);
    DocumentState* state = stateof(currentparse(document));
    std::vector<ParseError> errors = parsedocument(L, *state);

    pushtvalue(L, member(document, kDocParseSlot));
    Builder b(L, -1);
    pushValue(b, state->root);
    setmember(L, document, kDocRootSlot, L->top - 1);
    lua_pop(L, 2);
    pusherrors(L, library, document, errors);
    setmember(L, document, kDocErrorsSlot, L->top - 1);
    lua_pop(L, 1);

    if (errors.empty())
        lua_pushresultok(L, documentindex);
    else
        lua_pushresulterr(L, documentindex);
    return 1;
}

static int ast_expr(lua_State* L)
{
    checkresults(L, "ast.expr");
    LibraryState* library = librarystate(L);
    LuauObject* document = pushdocument(L, library, 1);
    DocumentState* state = stateof(currentparse(document));

    StoppableParse parse(L, *state);
    AstNameTable names(state->allocator);
    ParseNodeResult<AstExpr> parsed =
        Parser::parseExpr(state->source.data(), state->source.size(), names, state->allocator, parse.options());
    std::vector<ParseError> errors = keepresult(*state, parse, parsed);
    state->tree = parsed.root;

    pushtvalue(L, member(document, kDocParseSlot));
    Builder b(L, -1);
    pushValue(b, parsed.root);
    int nodeindex = lua_gettop(L);
    if (errors.empty())
    {
        lua_pushresultok(L, nodeindex);
        return 1;
    }

    LuauObject* fragment = pushnewobject(L, classof(library, extraclass(kExtraFragment)));
    setmember(L, fragment, 0, luaA_toobject(L, nodeindex));
    pusherrors(L, library, document, errors);
    setmember(L, fragment, 1, L->top - 1);
    lua_pop(L, 1);
    lua_pushresulterr(L, -1);
    return 1;
}

static void releaselibrary(lua_State* L, void* data)
{
    static_cast<LibraryState*>(data)->~LibraryState();
}

} // namespace AstLib
} // namespace Luau

int luaopen_ast(lua_State* L)
{
    using namespace Luau::AstLib;
    if (!FFlag::DebugLuwuAstLibrary)
        return 0;

    void* storage = lua_newuserdatadtor(L, sizeof(LibraryState), releaselibrary);
    LibraryState* library = new (storage) LibraryState();
    library->classes.resize(size_t(kNodeClassCount + kNodeTraitCount + kExtraCount), NULL);
    lua_setfield(L, LUA_REGISTRYINDEX, kStateKey);
    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, kClassesKey);

    lua_createtable(L, 0, kNodeClassCount + kNodeTraitCount + kExtraCount + 2);
    addtraits(L, library);
    addnodeclasses(L, library);
    addextraclasses(L, library);

    for (int i = 0; i < kReferenceSlotCount; ++i)
    {
        const ReferenceSlot& reference = kReferenceSlots[i];
        LUAU_ASSERT(reference.slot < 64);
        const LuauClass* classdef = classof(library, reference.id);
        uint64_t bit = uint64_t(1) << reference.slot;
        auto existing = std::find_if(
            library->references.begin(),
            library->references.end(),
            [classdef](const std::pair<const LuauClass*, uint64_t>& entry)
            {
                return entry.first == classdef;
            }
        );
        if (existing == library->references.end())
            library->references.push_back({classdef, bit});
        else
            existing->second |= bit;
    }
    std::vector<Producer> producers;
    listProducers(producers);
    library->producers.resize(size_t(kNodeClassCount));
    for (const Producer& producer : producers)
        library->producers[size_t(producer.id)].push_back(producer.classIndex);

    lua_pushcfunction(L, ast_parse, "ast.parse");
    lua_setfield(L, -2, "parse");
    lua_pushcfunction(L, ast_expr, "ast.expr");
    lua_setfield(L, -2, "expr");

    lua_pushvalue(L, -1);
    lua_setglobal(L, LUA_ASTLIBNAME);
    return 1;
}
