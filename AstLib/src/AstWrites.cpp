// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "AstWrites.h"

#include "AstShapes.h"

#include <algorithm>
#include <ctype.h>
#include <string.h>

namespace Luau
{
namespace AstLib
{

static bool isgap(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool iswordchar(char c)
{
    return isalnum(static_cast<unsigned char>(c)) || c == '_' || static_cast<unsigned char>(c) >= 0x80;
}

Position positionof(const DocumentState& state, size_t offset)
{
    auto after = std::upper_bound(state.lineoffsets.begin(), state.lineoffsets.end(), offset);
    size_t line = after == state.lineoffsets.begin() ? 0 : size_t(after - state.lineoffsets.begin()) - 1;
    size_t start = line < state.lineoffsets.size() ? state.lineoffsets[line] : 0;
    return Position(unsigned(line), unsigned(offset - start));
}

Position nameend(const Position& start, AstName name)
{
    return Position(start.line, start.column + unsigned(name.value ? strlen(name.value) : 0));
}

std::optional<Location> wordbefore(const DocumentState& state, const Position& position, const char* word)
{
    size_t end = byteoffset(state, position);
    while (end > 0 && isgap(state.source[end - 1]))
        --end;

    size_t length = strlen(word);
    if (end < length || state.source.compare(end - length, length, word) != 0)
        return std::nullopt;

    size_t begin = end - length;
    if (begin > 0 && iswordchar(state.source[begin - 1]))
        return std::nullopt;
    return Location(positionof(state, begin), positionof(state, end));
}

std::optional<Location> accessbefore(const DocumentState& state, const Position& position)
{
    if (std::optional<Location> read = wordbefore(state, position, "read"))
        return read;
    return wordbefore(state, position, "write");
}

std::optional<Location> attributename(const DocumentState& state, AstAttr* node)
{
    size_t begin = byteoffset(state, node->location.begin);
    if (begin < state.source.size() && state.source[begin] == '@')
        ++begin;

    size_t end = begin;
    while (end < state.source.size() && iswordchar(state.source[end]))
        ++end;
    if (end == begin)
        return std::nullopt;
    return Location(positionof(state, begin), positionof(state, end));
}

std::optional<Location> localkeyword(const DocumentState& state, AstStatLocal* node)
{
    if (!node->isExported)
        return node->keywordLocation;

    // `export name = value` has no keyword of its own, so `export` comes right before the first name or pattern
    Position first = node->location.begin;
    if (node->keywordLocation)
        first = node->keywordLocation->begin;
    else if (node->destructure && node->destructure->local && !ishiddenlocal(node->destructure->local))
        first = node->destructure->local->location.begin;
    else if (node->destructure && node->destructure->location)
        first = node->destructure->location->begin;
    else if (node->vars.size > 0)
        first = node->vars.data[0]->location.begin;
    return wordbefore(state, first, "export");
}

// The keyword a class's `export` goes before: `declare` in `declare class`, `open` in upstream's `open class`
static Position classstart(const DocumentState& state, AstStatClass* node)
{
    Position start = node->keywordLocation.begin;
    if (std::optional<Location> open = wordbefore(state, start, "open"))
        start = open->begin;
    if (std::optional<Location> declare = wordbefore(state, start, "declare"))
        start = declare->begin;
    return start;
}

std::optional<Location> classexport(const DocumentState& state, AstStatClass* node)
{
    return wordbefore(state, classstart(state, node), "export");
}

Position classexportinsert(const DocumentState& state, AstStatClass* node)
{
    return classstart(state, node);
}

Position typefunctionkeyword(const DocumentState& state, AstStatTypeFunction* node)
{
    std::optional<Position> keyword = cstposition(state, node, &CstStatTypeFunction::typeKeywordPosition);
    if (keyword && *keyword != Position::missing())
        return *keyword;
    return node->location.begin;
}

Location genericlocation(const DocumentState&, AstGenericType* node)
{
    return node->defaultValue ? Location(node->location, node->defaultValue->location) : node->location;
}

Location genericlocation(const DocumentState& state, AstGenericTypePack* node)
{
    if (node->defaultValue)
        return Location(node->location, node->defaultValue->location);

    std::optional<Position> ellipsis = cstposition(state, node, &CstGenericTypePack::ellipsisPosition);
    if (!ellipsis || *ellipsis == Position::missing())
        return node->location;
    return Location(node->location.begin, Position(ellipsis->line, ellipsis->column + 3));
}

std::optional<Location> itemoperator(const DocumentState& state, AstStatComprehensionItem* item)
{
    if (!item || !item->key || !item->value)
        return std::nullopt;

    // the key is written in brackets: the operator follows its `]`
    size_t at = byteoffset(state, item->key->location.end);
    size_t stop = byteoffset(state, item->value->location.begin);
    while (at < stop && (isgap(state.source[at]) || state.source[at] == ')'))
        ++at;
    if (at >= stop || state.source[at] != ']')
        return std::nullopt;
    ++at;
    while (at < stop && isgap(state.source[at]))
        ++at;

    size_t equals = state.source.find('=', at);
    if (equals == std::string::npos || equals >= stop)
        return std::nullopt;
    return Location(positionof(state, at), positionof(state, equals + 1));
}

std::optional<Location> tablepropertyspan(const DocumentState& state, AstExprTable::Item* item)
{
    if (!item->key || !item->value)
        return std::nullopt;

    size_t begin = byteoffset(state, item->key->location.begin);
    if (item->kind == AstExprTable::Item::Kind::General)
    {
        while (begin > 0 && isgap(state.source[begin - 1]))
            --begin;
        if (begin == 0 || state.source[begin - 1] != '[')
            return std::nullopt;
        --begin;
    }
    return Location(positionof(state, begin), item->value->location.end);
}

std::optional<Location> tablepropertyname(const DocumentState& state, const AstTableProp& prop)
{
    size_t begin = byteoffset(state, prop.location.begin);
    if (begin >= state.source.size() || state.source[begin] != '[')
        return Location(prop.location.begin, nameend(prop.location.begin, prop.name));

    // `["name"]: T`: the whole key, which a name replaces
    size_t close = state.source.find(']', begin);
    if (close == std::string::npos)
        return std::nullopt;
    return Location(prop.location.begin, positionof(state, close + 1));
}

std::optional<Location> unionoptional(AstTypeUnion* node)
{
    for (AstType* type : node->types)
    {
        if (type->is<AstTypeOptional>())
            return type->location;
    }
    return std::nullopt;
}

std::optional<Location> functionoptional(const DocumentState& state, const AstClassMethod& method)
{
    size_t at = byteoffset(state, method.nameLocation.end);
    while (at < state.source.size() && isgap(state.source[at]))
        ++at;
    if (at >= state.source.size() || state.source[at] != '?')
        return std::nullopt;
    return Location(positionof(state, at), positionof(state, at + 1));
}

// Where a modifier of rank `rank` goes among `written`, the member's modifiers by rank, or `fallback` when none of them
// is written after it
static Position modifierbefore(const std::optional<Location> (&written)[kModifierRanks], ModifierRank rank, const Position& fallback)
{
    std::optional<Position> found;
    for (int i = int(rank) + 1; i < kModifierRanks; ++i)
    {
        if (written[i] && (!found || written[i]->begin < *found))
            found = written[i]->begin;
    }
    return found.value_or(fallback);
}

// Where a member's placement is written: its keyword or its `inherit(...)`
template<typename Member>
static std::optional<Location> placementof(const Member& member)
{
    if (member.inheritPattern)
        return member.inheritPattern->location;
    return member.placementLocation;
}

Position modifierinsert(const AstClassProperty& property, ModifierRank rank)
{
    const std::optional<Location> written[kModifierRanks] = {
        property.expectLocation,
        property.expectTargetLocation,
        property.qualifierLocation,
        std::nullopt,
        property.scopedLocation,
        placementof(property),
        property.finalLocation,
        property.constLocation,
    };
    Position name = property.qualifiedTrait ? property.qualifiedTrait->location.begin : property.nameLocation.begin;
    return modifierbefore(written, rank, name);
}

Position modifierinsert(const AstClassMethod& method, ModifierRank rank)
{
    const std::optional<Location> written[kModifierRanks] = {
        method.expectLocation,
        method.expectTargetLocation,
        method.qualifierLocation,
        std::nullopt,
        method.scopedLocation,
        placementof(method),
        method.finalLocation,
        std::nullopt,
    };
    return modifierbefore(written, rank, method.keywordLocation.begin);
}

Position modifierinsert(const AstClassNestedDeclaration& nested, ModifierRank rank)
{
    const std::optional<Location> written[kModifierRanks] = {
        std::nullopt,
        std::nullopt,
        nested.qualifierLocation,
        nested.variantLocation ? nested.variantLocation : nested.associatedLocation,
        std::nullopt,
        placementof(nested),
        std::nullopt,
        nested.constLocation,
    };
    if (nested.typeAlias)
        return modifierbefore(written, rank, nested.typeAlias->typeLocation.begin);

    const std::optional<Location>& membername = nested.classDecl->memberNameLocation;
    return modifierbefore(written, rank, membername ? membername->begin : nested.classDecl->keywordLocation.begin);
}

Position paraminsert(const ClassParam& param, bool access)
{
    if (access && param.qualifiers->constLocation)
        return param.qualifiers->constLocation->begin;
    return param.local->location.begin;
}

} // namespace AstLib
} // namespace Luau
