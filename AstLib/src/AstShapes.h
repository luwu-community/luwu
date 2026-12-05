// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "AstLibrary.h"

#include "Luau/Cst.h"

// Luwu ast library: the helpers the schema names with `@` (Ast/schema), which build nodes whose shape differs from the
// C++ tree: lists zipped from parallel arrays, `elseif` chains, condition chains, patterns and class members. Each pushes
// one value for the field the generated builder sets next.

namespace Luau
{
namespace AstLib
{

// Whether `local` is one the parser made rather than one the source names: a destructured value or a matched value
bool ishiddenlocal(const AstLocal* local);

// The key a statement of `body` is built under, or NULL for one the parser wrote that blocks leave out (the locals a
// destructuring declaration desugars to). A `do ... end` statement is keyed by its slot: its block is the DoStat's body.
const void* statementkey(const AstArray<AstStat*>& body, size_t index);

// Where a class or trait member is in the source
Location memberlocation(const AstClassMember& member);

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
void destructuretarget(Builder& b, const AstDestructurePattern* target);

// `do`, `match` and patterns
void giveop(Builder& b, AstStatComprehensionItem* item);
void matchsubject(Builder& b, const AstMatchSubject& subject);
void armpattern(Builder& b, AstMatchArm* arm, AstLocal* binding);
void armconditions(Builder& b, AstMatchArm* arm, AstExpr* condition, const AstArray<AstIfClause>& clauses);
void ispattern(Builder& b, AstExprMatchPattern* node, AstLocal* subject, const AstArray<AstPatternAlternative>& alternatives);
void implementedtraits(Builder& b, AstExprMatchPattern* node, const AstArray<AstPatternAlternative>& alternatives);
void clauses(Builder& b, AstExprTableComprehension* node, AstStat* loop, unsigned int count);

// Classes and traits
void classparams(Builder& b, AstClassPrimaryConstructor* constructor);
void constructoraccess(Builder& b, AstClassPrimaryConstructor* constructor);
void traitrefs(Builder& b, const AstArray<AstClassTraitRef>& refs);
void traitargs(Builder& b, const AstArray<AstExpr*>& args, bool hasArgs);
void members(Builder& b, AstStatClass* node, const AstArray<AstClassMember>& members);

// Node methods the shapes need: `DoExpr:exits()` and `Placement:has(word)`
int doexpr_exits(lua_State* L);
int placement_has(lua_State* L);

// Node methods that read the tree around a node (AstMethods.cpp)
int binding_initializer(lua_State* L);
int binding_uses(lua_State* L);
int node_assignments(lua_State* L);
int table_field(lua_State* L);
int expr_constant(lua_State* L);
int expr_module(lua_State* L);
int binding_declaration(lua_State* L);
// Replaces the table of nodes on top of the stack with a Query that produces them (AstLibrary.cpp)
int pushquery(lua_State* L);
// Pushes a table of the never-reassigned locals declared as `require(path)` in the document `b` reads
void pushrequires(Builder& b, const char* path);

} // namespace AstLib
} // namespace Luau
