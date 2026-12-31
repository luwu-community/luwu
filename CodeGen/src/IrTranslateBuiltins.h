// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/IrData.h"

namespace Luau
{
namespace CodeGen
{

struct IrBuilder;

enum class BuiltinImplType
{
    None,
    UsesFallback, // Uses fallback for unsupported cases
    Full,         // Is either implemented in full, or exits to VM
};

struct BuiltinImplResult
{
    BuiltinImplType type;
    int actualResultCount;
    // Luwu collections: a fallback block for a receiver whose method isn't translated to IR. translateFastCallN fills it
    // with a call of the builtin's C function. It's None when there's no such receiver.
    IrOp callBlock = {};
};

BuiltinImplResult translateBuiltin(
    IrBuilder& build,
    int bfid,
    int ra,
    int arg,
    IrOp args,
    IrOp arg3,
    int nparams,
    int nresults,
    IrOp fallback,
    int pcpos
);

// The tag a builtin's first argument must have for its fast path to run, or -1 when it takes any first argument
int builtinFirstArgumentTag(int bfid);

// Luwu collections: a `Vec` or `VecDeque` method builtin (Luau/CollectionMethods.h), translated with the NAMECALL path's
// storage methods in IrTranslation.cpp
BuiltinImplResult translateCollectionBuiltin(
    IrBuilder& build,
    int bfid,
    int ra,
    int arg,
    IrOp args,
    IrOp arg3,
    int nresults,
    IrOp fallback,
    int pcpos
);

} // namespace CodeGen
} // namespace Luau
