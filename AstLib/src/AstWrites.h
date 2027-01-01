// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "AstLibrary.h"

#include "Luau/Cst.h"

#include <optional>

// Luwu ast library: the helpers the schema's `write` expressions call to find a field's token when the C++ tree keeps no
// Location for it. Each reads the source around a Location the tree does keep.

namespace Luau
{
namespace AstLib
{

// A class's primary constructor parameter, whose `access` and `isconst` printing writes
struct ClassParam
{
    AstLocal* local;
    const AstClassPrimaryConstructorParamQualifiers* qualifiers;
};

// The class member modifiers in the order they're written (Parser.cpp, kClassModifierOrder)
enum class ModifierRank
{
    Expect,
    Target,
    Access,
    Variant,
    Scoped,
    Placement,
    Final,
    Const,
};
constexpr int kModifierRanks = int(ModifierRank::Const) + 1;

// The CST node of `node`, or NULL
template<typename T>
const T* cstnode(const DocumentState& state, AstNode* node)
{
    CstNode* found = state.cst.find(node);
    return found ? found->as<T>() : nullptr;
}

// The position `member` of the CST node of `node` keeps, or nullopt when there's no CST node
template<typename T>
std::optional<Position> cstposition(const DocumentState& state, AstNode* node, Position T::* member)
{
    const T* cst = cstnode<T>(state, node);
    if (!cst)
        return std::nullopt;
    return cst->*member;
}

// The Position of byte `offset` of the source
Position positionof(const DocumentState& state, size_t offset);

// Where `name` ends when it starts at `start`
Position nameend(const Position& start, AstName name);

// The word `word` written right before `position`, with only whitespace between them, or nullopt
std::optional<Location> wordbefore(const DocumentState& state, const Position& position, const char* word);

// The `read` or `write` right before `position`, or nullopt
std::optional<Location> accessbefore(const DocumentState& state, const Position& position);

// The name of an attribute, after its `@`
std::optional<Location> attributename(const DocumentState& state, AstAttr* node);

// The keyword a declaration starts with: `export`, `const` or `local`
std::optional<Location> localkeyword(const DocumentState& state, AstStatLocal* node);

// The `export` before a class, trait, enum or tag, and where one goes: before its `declare`, `open` and keyword
std::optional<Location> classexport(const DocumentState& state, AstStatClass* node);
Position classexportinsert(const DocumentState& state, AstStatClass* node);

// The `type` of `type function`
Position typefunctionkeyword(const DocumentState& state, AstStatTypeFunction* node);

// A generic from its name to its `...` or its default
Location genericlocation(const DocumentState& state, AstGenericType* node);
Location genericlocation(const DocumentState& state, AstGenericTypePack* node);

// The `=` or `+=` after the `[key]` of `give [key] = value`
std::optional<Location> itemoperator(const DocumentState& state, AstStatComprehensionItem* item);

// A table property from its key, `[` included, to its value
std::optional<Location> tablepropertyspan(const DocumentState& state, AstExprTable::Item* item);

// A table type property's name, or its `["name"]`
std::optional<Location> tablepropertyname(const DocumentState& state, const AstTableProp& prop);

// The `?` of a union that ends with one
std::optional<Location> unionoptional(AstTypeUnion* node);

// The `?` after an expected function's name
std::optional<Location> functionoptional(const DocumentState& state, const AstClassMethod& method);

// Where a member modifier of rank `rank` goes when the member has none: before the first modifier written after it, or
// before the member's name or keyword
Position modifierinsert(const AstClassProperty& property, ModifierRank rank);
Position modifierinsert(const AstClassMethod& method, ModifierRank rank);
Position modifierinsert(const AstClassNestedDeclaration& nested, ModifierRank rank);

// Where a primary constructor parameter's access specifier (`access`) or its `const` goes when it has none
Position paraminsert(const ClassParam& param, bool access);

} // namespace AstLib
} // namespace Luau
