// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/DenseHash.h"
#include "Luau/IntegerBuiltins.h"

#include "ConstantFolding.h"
#include "Facts.h"
#include "ValueTracking.h"

#include <optional>
#include <vector>

namespace Luau
{
namespace Compile
{

// Luwu Integers (rfcs/integers.md): proves which expressions give an integer. The compiler runs bit methods on them as
// builtins, and the `UnprovenInteger` lint reports calls it can't prove. Only -O2 code relies on a proof, because it
// assumes that the libraries aren't replaced, like builtin folding.
class IntegerProofs
{
public:
    // The module's facts must outlive this. `builtins` and `constants` can be filled in later.
    IntegerProofs(
        const NodeIndex& index,
        const DenseHashMap<AstName, Global>& globals,
        const DenseHashMap<AstLocal*, Variable>& variables,
        const DenseHashMap<AstExprCall*, int>& builtins,
        const NodeMap<AstExpr, Constant>& constants
    );

    // Finds the locals in `root` that hold an integer from their declaration on
    void findLocals(AstNode* root);

    // Whether `node` gives one integer whenever it gives a value. Integer constants do, and so do locals that hold integers,
    // arithmetic on two integers, `integer.cast`, and every bit function of `integer` but `btest`. Arithmetic that mixes an
    // integer with anything else raises.
    bool isInteger(AstExpr* node) const;

    // The bit method `call` runs when its receiver is an integer, or null. An integer's methods are the `integer` library's
    // functions and return one value.
    const IntegerBitBuiltin* bitMethod(AstExprCall* call) const;

    // The mode `expr` names when it's one of the `integer` library's modes: `integer.u8`, or an unwritten local holding it
    // (`const .{u8} = integer`)
    std::optional<IntegerMode> modeNamedBy(AstExpr* expr) const;

    // The local that `if type(x) == "integer" then` proves for its then-branch, or null
    AstLocal* provenByCondition(AstExpr* condition, AstStat* thenBody);

    // The local that `stat`, the statement of `body` at `index`, proves for the rest of the block when it's
    // `assert(type(x) == "integer")`, or null
    AstLocal* provenByAssert(AstStat* stat, const AstArray<AstStat*>& body, size_t index);

    // Starts or ends the part of the code where `local` is proven, and returns whether it was proven before
    bool setProven(AstLocal* local, bool proven);

private:
    // A write to a local. `value` is null for a write this analysis can't follow: a target past the last value,
    // `function x() end`, or a local inside a target that isn't a plain local or an index.
    struct Write
    {
        AstLocal* local = nullptr;
        AstExpr* value = nullptr;
        // the operator of `x op= value`
        AstExprBinary::Op op = AstExprBinary::Add;
        bool compound = false;
    };

    void gatherWrites(AstNode* root, std::vector<Write>& writes) const;
    bool isIntegerWrite(const Write& write) const;
    AstExpr* initialValueOf(AstExpr* expr) const;
    AstExpr* patternValue(AstExprMatchPattern* pattern) const;
    AstExpr* testedValue(AstExpr* expr) const;
    AstLocal* testedLocal(AstExpr* expr) const;
    bool writesKeepInteger(AstStat* const* statements, size_t count, AstLocal* local);

    const NodeIndex& index;
    const DenseHashMap<AstName, Global>& globals;
    const DenseHashMap<AstLocal*, Variable>& variables;
    const DenseHashMap<AstExprCall*, int>& builtins;
    const NodeMap<AstExpr, Constant>& constants;

    // Locals that hold an integer from their declaration on (findLocals). False means "not known to".
    DenseHashMap<AstLocal*, bool> integerLocals{nullptr};
    // Locals an `if` or `assert` proves in the code being looked at. False means "not proven".
    DenseHashMap<AstLocal*, bool> provenLocals{nullptr};
};

} // namespace Compile
} // namespace Luau
