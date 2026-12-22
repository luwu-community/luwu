// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <stddef.h>

// Luwu Analysis C API: type checks and lints Luau and Luwu modules from C, or from any language with a C FFI. It reports
// what luwu-analyze reports. A checker reads no files: the embedder registers every module, config and definition file
// it should see, which makes them its virtual file system. Requires and configs follow the require-by-string rules over
// the registered modules.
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
// across analyses, so a second analysis of an unchanged project is cheap.
typedef struct luwu_Analysis luwu_Analysis;

// Stops an analysis from another thread (luwu_AnalyzeOptions)
typedef struct luwu_Cancellation luwu_Cancellation;

enum luwu_DiagnosticSeverity
{
    LUWU_DIAGNOSTIC_ERROR,
    LUWU_DIAGNOSTIC_WARNING,
    // Extra detail about the error reported just before it
    LUWU_DIAGNOSTIC_NOTE,
};

typedef struct luwu_Diagnostic
{
    // The module path of the module the diagnostic is in, relative to the current directory when it's under it
    const char* module;
    // "TypeError", "SyntaxError", "Typo", "Note", "RequireError", "ConfigError", "ReadError", "TimeLimit",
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

// A checker for the builtin globals, checking files strictly unless a file or config says otherwise. Returns NULL when
// the DebugLuwuRuntimeAnalysis fast flag is off. Every call on the checker turns on the flags of the "recommended" preset
// (luau_setfflagpreset), or the ones the last analysis asked for, on top of the flags the process has on. The process's
// flags are restored when the call returns, but flags are process-wide, so other threads see the change while it runs.
// The first call that needs types also checks the builtin definitions, which takes tens of milliseconds.
LUAANALYSIS_API luwu_Analysis* luwu_analysis_new(void);
LUAANALYSIS_API void luwu_analysis_free(luwu_Analysis* analysis);

// Sets the longest one module's check may take in every later call, in seconds, or 0 for no limit. Checking a module runs
// its type functions and the `.config.luau` files that apply to it. Without a limit, a loop in either one hangs the call.
// The limit also covers the configs a registration runs and the check of registered definitions.
//
// A checker from luwu_analysis_new starts with no limit. One from luwu_analysis_extendtypes starts with 10 seconds.
LUAANALYSIS_API void luwu_analysis_settimelimit(luwu_Analysis* analysis, double seconds);

// Registers definitions (`declare` statements) whose globals and types every checked module sees. `name` is the
// namespace users see them under: "seal" shows as `@seal`. `options->language` is the language they're written in, Luwu
// for NULL options. Their diagnostics replace the current ones. Returns 0 when they loaded, or nonzero when they don't
// parse or type check, or pass the time limit. Definitions must be registered before the first analysis.
LUAANALYSIS_API int luwu_analysis_registerdefinitions(
    luwu_Analysis* analysis,
    const char* name,
    const char* source,
    size_t length,
    const luwu_CompileOptions* options
);

// Resolves requires with a Lua function instead of the Luau require-by-string rules.
//
// The function at `ref` in L's registry (from lua_ref) is called as `resolve(requirer, path)`, where `requirer` is the
// absolute path of the requiring file and `path` is the string passed to require. It returns the absolute path of the
// required file, or nil and a message saying why it can't be required, which is reported where the require is.
// L must stay valid until the checker is freed or the resolver is unset with ref LUA_NOREF. The checker never frees the
// ref.
LUAANALYSIS_API void luwu_analysis_setresolver(luwu_Analysis* analysis, lua_State* L, int ref);

// Keeps requires and configs at or under the directory `path` (absolute, or relative to the current directory): require
// navigation doesn't climb above it, and configs above it don't apply. NULL lifts the limit, and then a config registered
// at the root (`/.config`) applies to every module.
LUAANALYSIS_API void luwu_analysis_setrequiretop(luwu_Analysis* analysis, const char* path);

// The syntax of a registered config (luwu_ModuleOptions::config)
enum luwu_ConfigFormat
{
    // A module, not a config
    LUWU_CONFIG_NONE,
    // JSON, like a `.luaurc`
    LUWU_CONFIG_LUAURC,
    // A Luau module returning the config, like a `.config.luau`
    LUWU_CONFIG_LUAU,
};

typedef struct luwu_ModuleOptions
{
    // The module's compile options. Only `language` matters to the checker: whether it's a Luwu, Luau or Lua module.
    // NULL means luwu_compile's defaults, which compile Luwu.
    const luwu_CompileOptions* compile;
    // For a config, its syntax (luwu_ConfigFormat). A config's module path is its directory's, then `.config`.
    int config;
} luwu_ModuleOptions;

// Registers `source` as the module at `path`, a module path like a require's, without the file's extension (`src/main`,
// or `src/util/init` for a folder's module). A NULL source removes the module. The module, every module that requires it
// and every module whose require found nothing at this path are checked again on their next analysis or query.
//
// The module path `src/.config` with `options->config` set registers the config of `src`, which applies to the modules
// under it as a `.luaurc` or `.config.luau` there would: their mode, lints and require aliases.
//
// Returns 0, or nonzero when `path` has an extension, the language is unknown, or a config has no format.
//
// Registering traces the module's requires: the missing modules (luwu_analysis_getmissingmodule) are then the ones it
// requires that no registered module answers. Registering each of those in turn, until none are missing, registers
// everything a program needs from its entry point.
LUAANALYSIS_API int luwu_analysis_registermodule(
    luwu_Analysis* analysis,
    const char* path,
    const char* source,
    size_t length,
    const luwu_ModuleOptions* options
);

// The module paths of the registered modules and configs, sorted. The strings are valid until the next call to
// luwu_analysis_modulecount, which lists them.
LUAANALYSIS_API size_t luwu_analysis_modulecount(luwu_Analysis* analysis);
LUAANALYSIS_API const char* luwu_analysis_getmodule(luwu_Analysis* analysis, size_t index);

// A fast flag an analysis checks with (luwu_AnalyzeOptions::fflags)
typedef struct luwu_FlagSetting
{
    const char* name;
    int value;
} luwu_FlagSetting;

typedef struct luwu_AnalyzeOptions
{
    // The longest one module's check may take, in seconds, or 0 for the checker's limit (luwu_analysis_settimelimit). The
    // checker's limit also applies when it's shorter than this one. A module past the limit gets a "TimeLimit" error, and
    // its other errors may be incomplete.
    double moduletimelimit;
    // Cancels the analysis when luwu_analysis_cancel is called on it from another thread, or NULL
    luwu_Cancellation* cancellation;
    // Boolean fast flags to set on top of `fflagpreset` while the analysis runs. Later calls on the checker (registration,
    // queries) use them too, until an analysis passes other ones. Modules checked with other settings are checked again.
    // The builtin definitions keep the flags the checker was created with.
    const luwu_FlagSetting* fflags;
    size_t fflagcount;
    // The preset whose flags the analysis turns on: "fixes", "recommended", "new" or "workinprogress". NULL means
    // "recommended". Flags the process has on stay on.
    const char* fflagpreset;
} luwu_AnalyzeOptions;

// Checks the module at the module path `path` and every module it requires. The module's diagnostics replace the last ones.
// NULL options mean the checker's time limit. Returns 0 when the check ran, whatever it found, or nonzero when it failed or was
// cancelled. An internal compiler error is reported as a diagnostic.
LUAANALYSIS_API int luwu_analysis_analyzemodule(luwu_Analysis* analysis, const char* path, const luwu_AnalyzeOptions* options);

LUAANALYSIS_API luwu_Cancellation* luwu_analysis_newcancellation(void);
// Safe to call from any thread, while an analysis using the cancellation runs
LUAANALYSIS_API void luwu_analysis_cancel(luwu_Cancellation* cancellation);
LUAANALYSIS_API void luwu_analysis_freecancellation(luwu_Cancellation* cancellation);

LUAANALYSIS_API size_t luwu_analysis_diagnosticcount(luwu_Analysis* analysis);

// Fills `out` with diagnostic `index` of the last analysis, in the order luwu-analyze prints them. Returns 0, or nonzero
// when the index is out of range. The strings are valid until the next analysis or registration of definitions.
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

// The type of what's at a zero-based position in the module at the module path `path`: the expression there, or the binding a declaration there
// introduces. The file is checked first unless its last check kept its types. Returns NULL when nothing there has a
// type or when the call failed. Only a failed call sets `luwu_analysis_lasterror`. Valid until the next query. Types are
// incomplete in a module whose check passed the time limit.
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

// Lists what can be written at a zero-based position in a module, checking it first like `luwu_analysis_typeat`. Returns
// 0, or nonzero when the call failed. The list puts the suggestions that match the expected type first, then sorts
// by label.
LUAANALYSIS_API int luwu_analysis_completemodule(luwu_Analysis* analysis, const char* path, int line, int column);

LUAANALYSIS_API size_t luwu_analysis_completioncount(luwu_Analysis* analysis);

// Fills `out` with suggestion `index` of the last autocomplete. Returns 0, or nonzero when the index is out of range.
// The strings are valid until the next query.
LUAANALYSIS_API int luwu_analysis_getcompletion(luwu_Analysis* analysis, size_t index, luwu_Completion* out);

// Luwu runtime types library: adds `types.register`, `types.definitions`, `types.analyze`, `types.at`,
// `types.completions`, and `types.modules` to L's `types` library, over a checker L owns and frees.
//
// Returns that checker, or NULL when the DebugLuwuRuntimeAnalysis fast flag is off or L has no `types` library
// (DebugLuwuRuntimeTypesLibrary). Use it to register definitions, set a resolver, or change the time limit (10 seconds for
// each module) before the first analysis.
LUAANALYSIS_API luwu_Analysis* luwu_analysis_extendtypes(lua_State* L);
