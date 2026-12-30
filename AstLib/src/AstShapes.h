// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "AstLibrary.h"

#include "Luau/Cst.h"

#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Luwu ast library: the helpers the schema names with `@` (Ast/schema), which build nodes whose shape differs from the
// C++ tree: lists zipped from parallel arrays, `elseif` chains, condition chains, patterns and class members. Each pushes
// one value for the field the generated builder sets next.

namespace Luau
{
namespace AstLib
{

// Whether `local` is one the parser made rather than one the source names: a destructured value or a matched value
bool ishiddenlocal(const AstLocal* local);

// Luwu Tags (rfcs/tags.md): the tags declared together with the bodyless tag `tag`, in order: `A` and `B` for either tag
// of `tag A, B`. The C++ tree has a declaration for each one, and the library builds one Tag for the list.
AstArray<AstStatClass*> taglist(DocumentState& state, AstStatClass* tag);

// Whether `node` is a tag after the first in a `tag A, B` list. The first one's Tag holds it.
bool islatertag(DocumentState& state, AstStatClass* node);

// The `with ... end` body of the list `tag` is in, or NULL. In the C++ tree the body is a separate trait before the tags.
AstStatClass* tagbody(DocumentState& state, AstStatClass* tag);

// Whether another tag's Tag holds `node`: a later tag of a list, or a `with` body
bool isintag(DocumentState& state, AstStatClass* node);

// Where a class, trait, enum or tag declaration is in the source. One declared in a body starts at its keyword. The
// modifiers before that belong to the NestedDeclaration.
Location classlocation(DocumentState& state, AstStatClass* node);

// The key a statement of `body` is built under, or NULL for one that blocks leave out: the locals a destructuring
// declaration desugars to, the global a `declare class` declares, and what a Tag holds (isintag). A `do ... end`
// statement is keyed by its slot: its block is the DoStat's body.
const void* statementkey(DocumentState& state, const AstArray<AstStat*>& body, size_t index);

// Where a class or trait member is in the source
Location memberlocation(const AstClassMember& member);
Location memberlocation(DocumentState& state, const AstClassNestedDeclaration& nested);

// The value pushers for C++ types no schema class reads itself
void pushValue(Builder& b, const AstTypeOrPack& typeOrPack);
void pushValue(Builder& b, int value);

template<typename T>
void pushValue(Builder& b, const std::optional<T>& value)
{
    if (value)
        pushValue(b, *value);
    else
        lua_pushnil(b.L);
}

// Blocks and names
void statements(Builder& b, const AstArray<AstStat*>& body);
void globalname(Builder& b, AstName name, bool writtenAsSelf);
void selfname(Builder& b, AstExprSelfClass* node);
void localbindings(Builder& b, AstStatLocal* node, const AstArray<AstLocal*>& vars, AstDestructurePattern* pattern);
void generics(Builder& b, const AstArray<AstGenericType*>& types, const AstArray<AstGenericTypePack*>& packs);
void typealiases(Builder& b, const AstArray<AstTypeDestructureField>& fields);

// Functions
void receiver(Builder& b, AstLocal* self, const AstArray<AstLocal*>& args);
void params(Builder& b, AstExprFunction* node, const AstArray<AstLocal*>& args, const AstArray<AstExpr*>& defaults);
void vararg(Builder& b, AstExprFunction* node, bool vararg, AstTypePack* annotation);
void returns(Builder& b, AstTypePack* pack);

// Conditions and branches
void conditions(Builder& b, const void* owner, AstExpr* condition, const AstArray<AstIfClause>& clauses);
void elseifs(Builder& b, AstStatIf* node);
void elsebody(Builder& b, AstStatIf* node, AstStat* elsebody);
void exprelseifs(Builder& b, AstExprIfElse* node);
void elsevalue(Builder& b, AstExprIfElse* node, AstExpr* falseExpr);

// Loops
void forrange(Builder& b, AstStat* loop, AstLocal* var, AstExpr* from, AstExpr* to, AstExpr* step);
void forin(
    Builder& b,
    AstStat* loop,
    const AstArray<AstLocal*>& vars,
    const AstArray<AstDestructurePattern*>& patterns,
    const AstArray<AstExpr*>& values
);
void loopconditions(Builder& b, AstStatIf* whenGuard);
void loopbody(Builder& b, AstStatBlock* body, AstStatIf* whenGuard);

// Literals and errors
void quotestyle(Builder& b, AstExprConstantString* node, AstExprConstantString::QuoteStyle style);
void integertext(Builder& b, AstExprConstantInteger* node, const char* text);
void integersuffix(Builder& b, AstExprConstantInteger* node, const char* text);
void integervalue(Builder& b, int64_t value);
void integermode(Builder& b, uint8_t mode);
void errorparts(Builder& b, AstStatError* node, const AstArray<AstExpr*>& expressions, const AstArray<AstStat*>& statements);

// Types
void declaredsignature(
    Builder& b,
    AstStatDeclareFunction* node,
    const AstArray<AstAttr*>& attributes,
    const AstArray<AstGenericType*>& generics,
    const AstArray<AstGenericTypePack*>& genericPacks,
    const AstTypeList& params,
    const AstArray<AstArgumentName>& paramNames,
    bool vararg,
    AstTypePack* returnTypes,
    AstType* errorHint
);
void isarraytype(Builder& b, AstTypeTable* node);
void typeparams(Builder& b, AstTypeFunction* node, const AstTypeList& types, const AstArray<std::optional<AstArgumentName>>& names);
void uniontypes(Builder& b, AstTypeUnion* node, const AstArray<AstType*>& types);
bool hasoptional(const AstArray<AstType*>& types);
// `T?`: a union of one type and the `?`
bool isoptionaltype(AstTypeUnion* node);
// The Identifier for the `module` of `module.Type`, or nil
void moduleidentifier(Builder& b, AstTypeReference* node, const std::optional<AstName>& prefix, AstLocal* local, const std::optional<Location>& location);

// Destructuring
void patternbinding(Builder& b, AstLocal* local, const std::optional<Location>& placeholder);
void destructurekind(Builder& b, bool positional, bool array);
// `"name"` for `name = v`, `"brackets"` for `[k] = v`, `"restructured"` for `.{ name }`, whose key and value are the same
// name at the same place
void tablepropertysyntax(Builder& b, const AstExprTable::Item* item);
void destructuretarget(Builder& b, const AstDestructurePattern* target);

// `do`, `match` and patterns
void giveop(Builder& b, AstStatComprehensionItem* item);
void matchsubject(Builder& b, const AstMatchSubject& subject);
void armpattern(Builder& b, AstMatchArm* arm, AstLocal* binding);
void armconditions(Builder& b, AstMatchArm* arm, AstExpr* condition, const AstArray<AstIfClause>& clauses);
void ispattern(Builder& b, AstExprMatchPattern* node, AstLocal* subject, const AstArray<AstPatternAlternative>& alternatives);
void implementedtraits(Builder& b, AstExprMatchPattern* node, const AstArray<AstPatternAlternative>& alternatives);
void clauses(Builder& b, AstExprTableComprehension* node, AstStat* loop, unsigned int count);

// A name before the last in a type's path, from the name to the `>` of its type arguments
Location typequalifierlocation(const AstTypeReferenceQualifier& qualifier);

// Classes, traits, enums and tags
void classbinding(Builder& b, AstStatClass* node, AstLocal* local);
void tagbindings(Builder& b, AstStatClass* node);
void tagtraits(Builder& b, AstStatClass* node);
void tagmembers(Builder& b, AstStatClass* node);
// The Param of the value `tag Name(value: T)` holds, or nil
void tagvalue(Builder& b, AstStatClass* node);
void classparams(Builder& b, AstClassPrimaryConstructor* constructor);
void constructoraccess(Builder& b, AstClassPrimaryConstructor* constructor);
void traitrefs(Builder& b, const AstArray<AstClassTraitRef>& refs);
void traitargs(Builder& b, const AstArray<AstExpr*>& args, bool hasArgs);
void members(
    Builder& b,
    AstStatClass* node,
    const AstArray<AstClassMember>& members,
    const AstArray<AstClassNestedDeclaration>& nestedDeclarations
);

// Node methods the shapes need: `DoExpr:exits()` and `Placement:has(word)`
int doexpr_exits(lua_State* L);
int placement_has(lua_State* L);

// Node methods that read the tree around a node (AstMethods.cpp)
int binding_initializer(lua_State* L);
int binding_uses(lua_State* L);
int node_assignments(lua_State* L);
int table_property(lua_State* L);
// The last property of `table` whose key is statically `name` (Table:property): a name, a string in brackets, or a
// `const` key. Pushes nothing.
const AstExprTable::Item* lastproperty(lua_State* L, DocumentState& state, AstExprTable* table, const char* name);
int expr_constant(lua_State* L);
int expr_module(lua_State* L);
int binding_declaration(lua_State* L);
int expr_path(lua_State* L);
int binding_path(lua_State* L);
// What an expression refers to statically: a module, a global or a local, then the names read from it in order.
// `thread.spawn`, `t.spawn` after `const t = require("@std/thread")`, and `spawn` from `.{ spawn } = require(...)` all
// give the module `@std/thread` and the step `spawn`.
struct PathValue
{
    enum Kind
    {
        None,
        Module,
        Global,
        Local,
    };

    Kind kind = None;
    // the module's `require` path or the global's name
    std::string name;
    const AstLocal* local = nullptr;
    std::vector<std::string> steps;

    bool operator==(const PathValue& other) const
    {
        return kind == other.kind && name == other.name && local == other.local && steps == other.steps;
    }
};

// What path resolution reads from one parse, indexed the first time it's needed: each local's declaration and the
// locals assigned after it
struct PathIndex
{
    AstStatBlock* root = nullptr;
    bool built = false;
    std::unordered_map<const AstLocal*, std::pair<AstStatLocal*, size_t>> declarations;
    std::unordered_set<const AstLocal*> reassigned;
    // the locals that hold another's value: a `match` arm's `case name` holds the match's subject
    std::unordered_map<const AstLocal*, const AstLocal*> aliases;
    // the locals declared outside a statement the index records, with the expression they hold: a `match`'s subject
    std::unordered_map<const AstLocal*, AstExpr*> values;

    struct LocalPath
    {
        bool known = false;
        PathValue path;
    };
    // The paths of locals already resolved, by local and depth. Without this cache, a chain of locals like
    // `local b = if x then a else a` takes twice as long to resolve with every local added.
    // The depth is part of the key because the depth limit can cut a path short.
    std::map<std::pair<const AstLocal*, int>, LocalPath> localpaths;
};

// The path `expr` or `local` refers to. False when the code doesn't say without running: an index by a key that isn't a
// constant, a call other than `require`, a destructured value read by position.
bool exprpath(PathIndex& index, const AstExpr* expr, PathValue& path);
bool localpath(PathIndex& index, const AstLocal* local, PathValue& path);
// Pushes an ast.Path object for `path` (AstLibrary.cpp)
void pushpath(Builder& b, const PathValue& path);

// Replaces the table of nodes on top of the stack with a Query that produces them (AstLibrary.cpp)
int pushquery(lua_State* L);

} // namespace AstLib
} // namespace Luau
