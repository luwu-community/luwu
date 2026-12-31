// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Compiler.h"

#include "Facts.h"
#include "ValueTracking.h"

#include <memory>
#include <vector>

namespace Luau
{
namespace Compile
{

struct Constant
{
    enum Type
    {
        Type_Unknown,
        Type_Nil,
        Type_Boolean,
        Type_Number,
        Type_Integer,
        Type_Vectorf,
        Type_Vectord,
        Type_String,
        Type_Table,
    };

    Type type = Type_Unknown;
    uint8_t mode = 0;
    unsigned int stringLength = 0;

    union
    {
        bool valueBoolean;
        double valueNumber;
        int64_t valueInteger64;
        float valueVectorf[4];
        double valueVectord[4];
        size_t valueTable;                 // index pointing to constant table entry with table's constant properties
        const char* valueString = nullptr; // length stored in stringLength
    };

    bool isTruthful() const
    {
        LUAU_ASSERT(type != Type_Unknown);
        return type != Type_Nil && !(type == Type_Boolean && valueBoolean == false);
    }

    AstArray<const char> getString() const
    {
        LUAU_ASSERT(type == Type_String);
        return {valueString, stringLength};
    }
};

enum TableConstantKind
{
    ConstantTable,
    NotConstant
};

// Luwu unified AST walk: the locals whose table may be mutated or aliased, from the module walk
struct TableEscapes
{
    DenseHashSet<AstLocal*> escaped{nullptr};
    // Nodes of kinds the walk's fact doesn't know: every local in them escapes
    std::vector<AstNode*> unknownNodes;
};

std::unique_ptr<ErasedFact> makeTableEscapeFact(TableEscapes& escapes);

// Marks the locals that start as a table literal and never escape as constant tables
void buildTableConstantMap(
    DenseHashMap<AstLocal*, TableConstantKind>& result,
    const DenseHashMap<AstLocal*, Variable>& variables,
    TableEscapes& escapes,
    const NodeIndex& index
);

struct ExprConstantChange
{
    AstExpr* key = nullptr;
    Constant oldValue;
    bool wasAbsent = false;
};

struct LocalConstantChange
{
    AstLocal* key = nullptr;
    Constant oldValue;
    bool wasAbsent = false;

    // Luwu: set when the change is to Variable::constant instead of the local's value. Undoing a fold has to restore
    // the flag too, or a local the fold marked constant gets no register when the same code compiles again.
    DenseHashMap<AstLocal*, Variable>* variables = nullptr;
    bool wasConstant = false;
};

using ExprConstantChangeLog = std::vector<ExprConstantChange>;
using LocalConstantChangeLog = std::vector<LocalConstantChange>;

// Undoes the changes logged after `offset` and drops them from the log, keeping an enclosing fold's changes
void undoChanges(NodeMap<AstExpr, Constant>& constants, ExprConstantChangeLog& changes, size_t offset = 0);
void undoChanges(DenseHashMap<AstLocal*, Constant>& locals, LocalConstantChangeLog& changes, size_t offset = 0);

void foldConstants(
    const NodeIndex& index,
    NodeMap<AstExpr, Constant>& constants,
    DenseHashMap<AstLocal*, Variable>& variables,
    DenseHashMap<AstLocal*, Constant>& locals,
    const DenseHashMap<AstExprCall*, int>* builtins,
    bool foldLibraryK,
    bool vectorDoublePrecision,
    LibraryMemberConstantCallback libraryMemberConstantCb,
    AstNode* root,
    AstNameTable& stringTable,
    const DenseHashMap<AstLocal*, TableConstantKind>& tableConstants,
    const DenseHashMap<AstExprIndexName*, AstExpr*>& classConstants,
    ExprConstantChangeLog* exprChangeLog = nullptr,
    LocalConstantChangeLog* localChangeLog = nullptr
);

} // namespace Compile
} // namespace Luau
