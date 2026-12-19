// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Location.h"
#include "Luau/ParseOptions.h"
#include "Luau/ParseResult.h"

#include <string>

namespace Luau
{
class AstNode;
class AstStatBlock;
struct AstMatchArm;
struct AstDestructurePattern;

struct PrettyPrintResult
{
    std::string code;
    Location errorLocation;
    std::string parseError; // Nonempty if the transpile failed
};

std::string toString(AstNode* node);
void dump(AstNode* node);

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a `case` arm's head up to its first `when` or `then`,
// without the `_` placeholders it doesn't need (`case _ is Cat` prints as `case is Cat`). The arm must have a pattern.
std::string toStringCaseHead(const AstMatchArm& arm);
// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `node` without the `_` placeholders its patterns don't
// need (`x is Cat(_ is string)` prints as `x is Cat(is string)`)
std::string toStringWithoutPlaceholders(AstNode* node);

// Never fails on a well-formed AST
std::string prettyPrint(AstStatBlock& block);
std::string prettyPrint(AstStatBlock& block, const CstNodeMap& cstNodeMap);
std::string prettyPrintWithTypes(AstStatBlock& block);
std::string prettyPrintWithTypes(AstStatBlock& block, const CstNodeMap& cstNodeMap);

// Luwu Destructuring (rfcs/destructuring.md): a pattern as written, with its name if it has one, without type annotations
std::string toString(const AstDestructurePattern& pattern);

// Only fails when parsing fails and we're not ignoring parse errors.
PrettyPrintResult prettyPrint(std::string_view source, ParseOptions options = ParseOptions{}, bool withTypes = false, bool ignoreParseErrors = false);

} // namespace Luau
