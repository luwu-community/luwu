// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/DenseHash.h"

#include <string>
#include <vector>

namespace Luau
{

enum class Mode
{
    NoCheck,    // Do not perform any inference
    Nonstrict,  // Unannotated symbols are any
    Strict,     // Unannotated symbols are inferred
    Definition, // Type definition module, has special parsing rules
};

struct FragmentParseResumeSettings
{
    DenseHashMap<AstName, AstLocal*> localMap{AstName()};
    std::vector<AstLocal*> localStack;
    Position resumePosition;
};

// Luwu: the language a module is written in. Luwu code lives in `.luwu` files; Luau and Lua files are checked too. Luwu
// syntax is an error in Luau and Lua modules, and some diagnostics depend on the language (a Luwu-only API in a Luau
// module is a lint). The values match lua_Language in luacode.h.
enum class Language
{
    Luwu = 0,
    Luau = 1,
    Lua = 2,
};

// Luwu: lets an embedder stop parsing or compiling source that takes too long. The parser spends one unit of work per
// token it lexes (lookahead included), and the compiler spends one per statement, inlined call and unrolled loop
// iteration. Every `interval` units the parser or compiler calls `callback` with the work spent so far. A nonzero
// result stops parsing with a parse error or compiling with a compile error. The callback must return normally: a
// longjmp or a foreign exception (a Rust panic) through the parser's or compiler's frames is undefined behavior.
struct CompileBudget
{
    int (*callback)(void* context, unsigned long long work) = nullptr;
    void* context = nullptr;
    unsigned long long interval = 1024;

    unsigned long long work = 0;
    unsigned long long nextCheck = 0;
    bool stopped = false;

    // Returns true once the callback has asked to stop
    bool spend(unsigned long long units = 1)
    {
        work += units;
        if (work >= nextCheck && !stopped)
        {
            nextCheck = work + interval;
            stopped = callback && callback(context, work) != 0;
        }
        return stopped;
    }
};

struct ParseOptions
{
    bool allowDeclarationSyntax = false;
    bool captureComments = false;
    std::optional<FragmentParseResumeSettings> parseFragment = std::nullopt;
    bool storeCstData = false;
    bool noErrorLimit = false;

    // Luwu: the module's language. Luwu syntax in a Luau or Lua module is an error, even when its FFlag is on. Upstream
    // has no such option: every module is Luau.
    Language language = Language::Luwu;
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): globals a pattern can't bind over without `const` or
    // `local` (`case None`). The parser doesn't know which globals the host has. An embedder adds names after Luwu's.
    std::vector<std::string> reservedPatternNames = {"Some", "None", "Ok", "Err"};
    // Luwu: the errors are shown by static analysis (an editor, `luwu-analyze`), which has room for a 'Help' section,
    // rather than raised by a runtime compiling the module.
    bool analysisErrors = false;
    // Luwu object notation: everything outside the notation is a parse error in this `.luwon` data file.
    bool luwon = false;
    // Luwu: stops the parse when the embedder's callback asks; see CompileBudget
    CompileBudget* budget = nullptr;
};

} // namespace Luau
