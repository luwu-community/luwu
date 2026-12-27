// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"

#include <string>
#include <vector>

namespace Luau
{

// Luwu Tags (rfcs/tags.md): a tag declared in a function or block is new each time the statement runs. Code in a recursive
// function or a loop can compare that tag with one from an earlier run. The two never match.
struct TagIdentityProblem
{
    enum class Kind
    {
        // A comparison that can't match: the other value comes from another call of the function that declares the tag
        ComparesAcrossCalls,
        // A comparison that can't match: the other value comes from an earlier pass of the loop that declares the tag
        ComparesAcrossPasses,
        // The function calls itself and its tag leaves the call. Another call may compare it with a tag that call made. This
        // can be fine.
        LeavesRecursiveCall,
    };

    Kind kind;
    // The comparison, or the tag's name for LeavesRecursiveCall
    Location location;
    std::string tag;
    // The function that declares the tag. Empty for ComparesAcrossPasses and when the function has no name.
    std::string function;
    // The function it calls itself through, or empty when it calls itself directly or the other function has no name
    std::string through;

    // The tag's name in its declaration
    Location declaration;

    bool operator==(const TagIdentityProblem& rhs) const;

    // Whether the code can't work. Only a certain problem is an error.
    bool isCertain() const
    {
        return kind != Kind::LeavesRecursiveCall;
    }
};

// The error or warning for the problem. It starts with the fix.
std::string toString(const TagIdentityProblem& problem);

// Finds the problems in a module and returns them in source order. It follows calls to the functions a module names: local
// and global functions, functions of a table (`M.walk`), and methods of a class. The time grows with the size of the module.
// A local that's both assigned and compared many times costs assignments times comparisons.
std::vector<TagIdentityProblem> findTagIdentityProblems(AstStatBlock* root);

} // namespace Luau
