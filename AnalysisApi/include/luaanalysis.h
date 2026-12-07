// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <stddef.h>

// Luwu Analysis C API: type checks and lints Luau and Luwu files from C, or from any language with a C FFI. It reports
// what luwu-analyze reports, reading `.luaurc` and `.config.luau` files the same way.
//
// No call raises a C++ exception into its caller: a failure is returned as a status, and `luwu_analysis_lasterror`
// says what went wrong.

// can be used to reconfigure visibility/exports for public APIs
#ifndef LUAANALYSIS_API
#define LUAANALYSIS_API extern
#endif

typedef struct lua_State lua_State;
typedef struct luwu_CompileOptions luwu_CompileOptions;

// A checker: the globals it checks against, its require resolver and every module it has checked. Modules are cached
// across checks, so a second check of an unchanged project is cheap.
typedef struct luwu_Analysis luwu_Analysis;

enum luwu_DiagnosticSeverity
{
    LUWU_DIAGNOSTIC_ERROR,
    LUWU_DIAGNOSTIC_WARNING,
    // Extra detail about the error reported just before it
    LUWU_DIAGNOSTIC_NOTE,
};

typedef struct luwu_Diagnostic
{
    // The file the diagnostic is in, relative to the current directory when it's under it
    const char* module;
    // "TypeError", "SyntaxError", "Typo", "Note", "RequireError", "ConfigError", "ReadError",
    // "InternalCompilerError" or a lint's name ("LocalUnused")
    const char* kind;
    const char* message;
    int severity; // luwu_DiagnosticSeverity

    // Zero-based; the end column is exclusive
    int beginline;
    int begincolumn;
    int endline;
    int endcolumn;
} luwu_Diagnostic;

// Turns on every non-experimental `Luau*` and `Luwu*` fast flag: the language luwu-analyze and luwu-lsp check.
// Flags are process-wide, so this also changes the runtime of every Lua state in the process.
LUAANALYSIS_API void luwu_analysis_enabledefaultflags(void);

// A checker for the builtin globals, checking files strictly unless a file or config says otherwise. Returns NULL when
// the DebugLuwuRuntimeAnalysis fast flag is off.
LUAANALYSIS_API luwu_Analysis* luwu_analysis_new(void);
LUAANALYSIS_API void luwu_analysis_free(luwu_Analysis* analysis);

// Loads a definition file (`declare` statements) whose globals and types every checked module sees. Its errors replace
// the current diagnostics. Returns 0 when it loaded, or nonzero when it can't be read or doesn't parse. Definitions must be loaded
// before the first check.
LUAANALYSIS_API int luwu_analysis_loaddefinitions(luwu_Analysis* analysis, const char* path);

// Resolves requires with a Lua function instead of the Luau require-by-string rules.
//
// The function at `ref` in L's registry (from lua_ref) is called as `resolve(requirer, path)`, where `requirer` is the
// absolute path of the requiring file and `path` is the string passed to require. It returns the absolute path of the
// required file, or nil and a message saying why it can't be required, which is reported where the require is.
// L must stay valid until the checker is freed or the resolver is unset with ref LUA_NOREF. The checker never frees the
// ref.
LUAANALYSIS_API void luwu_analysis_setresolver(luwu_Analysis* analysis, lua_State* L, int ref);

// With `registeredonly` nonzero, the checker reads nothing from disk: the modules and configs registered with
// `luwu_analysis_registermodule` and `luwu_analysis_registerconfig` are the only files. Requires follow the
// require-by-string rules over them, aliases from registered configs included. Returns 0, or nonzero after the first
// check, when it can no longer change.
LUAANALYSIS_API int luwu_analysis_registeredonly(luwu_Analysis* analysis, int registeredonly);

// Registers `source` as the module at `path`, in place of any file there: an editor's unsaved buffer, or a module that
// exists only in memory. `path` is a module path like a require's, without the file's extension (`src/main`, or
// `src/util/init` for a folder's module). `options->language` says whether it's a Luwu, Luau or Lua module; NULL options
// mean Luwu, as in luwu_compile. A NULL source removes the module. The module, every module that requires it and every
// module whose require found nothing at this path are checked again on their next analysis or query. Returns 0, or
// nonzero when `path` has an extension or the language is unknown.
//
// Registering traces the module's requires: the missing modules (luwu_analysis_getmissingmodule) are then the ones it
// requires that no registered module answers. Registering each of those in turn, until none are missing, registers
// everything a program needs from its entry point.
LUAANALYSIS_API int luwu_analysis_registermodule(
    luwu_Analysis* analysis,
    const char* path,
    const char* source,
    size_t length,
    const luwu_CompileOptions* options
);

// Registers `source` as the config file at `path`, which names a `.luaurc` or `.config.luau`, in place of any file
// there. It applies to the modules under its directory as a file there would: their mode, lints and require aliases.
// A NULL source removes it. Returns 0, or nonzero when `path` names no config file.
LUAANALYSIS_API int luwu_analysis_registerconfig(luwu_Analysis* analysis, const char* path, const char* source, size_t length);

// Checks the module at `path` and every module it requires, replacing the diagnostics with the module's. Returns 0 when
// the check ran, whatever it found, or nonzero when it failed. An internal compiler error is reported as a diagnostic.
LUAANALYSIS_API int luwu_analysis_analyzemodule(luwu_Analysis* analysis, const char* path);

LUAANALYSIS_API size_t luwu_analysis_diagnosticcount(luwu_Analysis* analysis);

// Fills `out` with diagnostic `index` of the last analysis, in the order luwu-analyze prints them. Returns 0, or nonzero
// when the index is out of range. The strings are valid until the next analysis or load.
LUAANALYSIS_API int luwu_analysis_getdiagnostic(luwu_Analysis* analysis, size_t index, luwu_Diagnostic* out);

// A require that found no module: in the module the last registration registered, or in the last analysis's module
// and the modules it requires
typedef struct luwu_MissingModule
{
    // The module with the require
    const char* requirer;
    // The string passed to require
    const char* require;
    // The module path the require names, to register or create, or NULL when it names none (an unknown alias)
    const char* path;

    // Zero-based, of the require's string
    int line;
    int column;
} luwu_MissingModule;

LUAANALYSIS_API size_t luwu_analysis_missingmodulecount(luwu_Analysis* analysis);

// Fills `out` with missing module `index` of the last registration or analysis. Returns 0, or nonzero when the index
// is out of range. The strings are valid until the next registration or analysis.
LUAANALYSIS_API int luwu_analysis_getmissingmodule(luwu_Analysis* analysis, size_t index, luwu_MissingModule* out);

// The legend for the path notation the last analysis's type mismatches use, to print after them, or NULL when they
// use none. Valid until the next analysis.
LUAANALYSIS_API const char* luwu_analysis_legend(luwu_Analysis* analysis);

// Why the last failing call failed, or NULL. Valid until the next call.
LUAANALYSIS_API const char* luwu_analysis_lasterror(luwu_Analysis* analysis);

// The type of what's at a zero-based position in a file: the expression there, or the binding a declaration there
// introduces. The file is checked first unless its last check kept its types. Returns NULL when nothing there has a
// type, and also when the call failed, which `luwu_analysis_lasterror` tells apart. Valid until the next query.
//
// The first query makes the checker keep the types of every module it checks from then on, which costs memory.
LUAANALYSIS_API const char* luwu_analysis_typeat(luwu_Analysis* analysis, const char* path, int line, int column);

enum luwu_CompletionKind
{
    LUWU_COMPLETION_PROPERTY,
    LUWU_COMPLETION_BINDING,
    LUWU_COMPLETION_KEYWORD,
    LUWU_COMPLETION_STRING,
    LUWU_COMPLETION_TYPE,
    LUWU_COMPLETION_MODULE,
    // A function written out for the user to fill in, like a callback's signature
    LUWU_COMPLETION_GENERATEDFUNCTION,
    LUWU_COMPLETION_REQUIREPATH,
    LUWU_COMPLETION_HOTCOMMENT,
};

enum luwu_CompletionMatch
{
    LUWU_COMPLETION_ANYTYPE,
    // The suggestion has the type expected where it goes
    LUWU_COMPLETION_EXPECTEDTYPE,
    // Calling the suggestion gives the type expected where it goes
    LUWU_COMPLETION_EXPECTEDCALL,
};

typedef struct luwu_Completion
{
    const char* label;
    int kind;  // luwu_CompletionKind
    int match; // luwu_CompletionMatch
    int deprecated;
    // The suggestion's type, or NULL when it has none (a keyword)
    const char* type;
    // What to insert in place of the label, or NULL to insert the label
    const char* inserttext;
} luwu_Completion;

// Lists what can be written at a zero-based position in a file, checking it first like `luwu_analysis_typeat`. Returns
// 0, or nonzero when the call failed. The list puts the suggestions that match the expected type first, then sorts
// by label.
LUAANALYSIS_API int luwu_analysis_completemodule(luwu_Analysis* analysis, const char* path, int line, int column);

LUAANALYSIS_API size_t luwu_analysis_completioncount(luwu_Analysis* analysis);

// Fills `out` with suggestion `index` of the last autocomplete. Returns 0, or nonzero when the index is out of range.
// The strings are valid until the next query.
LUAANALYSIS_API int luwu_analysis_getcompletion(luwu_Analysis* analysis, size_t index, luwu_Completion* out);
