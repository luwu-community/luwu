// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Core/Ast.h"

#include <stdexcept>
#include <string>

namespace Luwu::Dsl
{

class CompileError : public std::runtime_error
{
public:
    CompileError(const SourceLocation& loc, const std::string& message)
        : std::runtime_error(formatError(loc, message)), loc_(loc), rawMessage_(message)
    {
    }

    CompileError(const SExpr& expr, const std::string& message)
        : CompileError(expr.loc, message)
    {
    }

    const SourceLocation& loc() const { return loc_; }
    const std::string& rawMessage() const { return rawMessage_; }

    // Whether Luna has raised this error already: an error from a builtin or the machine is raised to the Luna
    // handlers (raise, with-exception-handler) by the run it happens in, once; the error escaping every handler is
    // marked from the start, and so is one leaving a run, which has had its chance
    bool raised() const { return raised_; }
    void markRaised() { raised_ = true; }

private:
    static std::string formatError(const SourceLocation& loc, const std::string& message)
    {
        std::string s = loc.toString();
        if (!s.empty())
            s += ": ";
        s += "error: " + message;
        return s;
    }

    SourceLocation loc_;
    std::string rawMessage_;
    bool raised_ = false;
};

} // namespace Luwu::Dsl
