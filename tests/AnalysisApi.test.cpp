// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "luaanalysis.h"

#include "lua.h"
#include "luacode.h"
#include "lualib.h"

#include "ScopedFlags.h"
#include "doctest.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;

LUAU_FASTFLAG(DebugLuwuRuntimeAnalysis)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuInLuwuDocs)
LUAU_FASTFLAG(DebugLuwuRuntimeTypesLibrary)
LUAU_FASTFLAG(DebugLuwuFFlagsReflection)

// A checker and the modules registered with it, under a directory that exists only as their module paths
struct AnalysisApiFixture
{
    ScopedFastFlag runtimeAnalysis{FFlag::DebugLuwuRuntimeAnalysis, true};
    fs::path root = fs::path("/virtual/project");
    std::unique_ptr<luwu_Analysis, void (*)(luwu_Analysis*)> analysis{luwu_analysis_new(), luwu_analysis_free};

    // Registers `source` as the file `name` under the root would be: a module with the language its extension gives, or
    // a config. Returns the module path.
    std::string write(const std::string& name, const std::string& source)
    {
        fs::path file = root / name;
        std::string filename = file.filename().string();
        if (filename == ".luaurc" || filename == ".config.luau")
        {
            int format = filename == ".luaurc" ? LUWU_CONFIG_LUAURC : LUWU_CONFIG_LUAU;
            std::string config = (file.parent_path() / ".config").string();
            registerConfig(config, source.c_str(), format);
            return config;
        }

        std::string extension = file.extension().string();
        lua_Language language = extension == ".luwu" ? LUA_LANGUAGE_LUWU : extension == ".lua" ? LUA_LANGUAGE_LUA : LUA_LANGUAGE_LUAU;
        std::string modulePath = file.replace_extension().string();
        registerModule(modulePath, source.c_str(), language);
        return modulePath;
    }

    void registerConfig(const std::string& modulePath, const char* source, int format)
    {
        luwu_ModuleOptions options{nullptr, format};
        REQUIRE(luwu_analysis_registermodule(analysis.get(), modulePath.c_str(), source, source ? strlen(source) : 0, &options) == 0);
    }

    // A diagnostic copied out of the checker, whose strings last only until its next analysis
    struct Diagnostic
    {
        std::string module;
        std::string kind;
        std::string message;
        int severity = 0;
        int beginline = 0;
        int begincolumn = 0;
    };

    // Analyzes each module in turn, collecting their diagnostics
    std::vector<Diagnostic> check(const std::vector<std::string>& paths)
    {
        std::vector<Diagnostic> result;
        for (const std::string& path : paths)
        {
            REQUIRE(luwu_analysis_analyzemodule(analysis.get(), path.c_str(), nullptr) == 0);
            for (Diagnostic& diagnostic : diagnostics())
                result.push_back(std::move(diagnostic));
        }
        return result;
    }

    std::vector<Diagnostic> diagnostics()
    {
        std::vector<Diagnostic> result;
        size_t count = luwu_analysis_diagnosticcount(analysis.get());
        for (size_t i = 0; i < count; ++i)
        {
            luwu_Diagnostic raw;
            REQUIRE(luwu_analysis_getdiagnostic(analysis.get(), i, &raw) == 0);
            result.push_back({raw.module, raw.kind, raw.message, raw.severity, raw.beginline, raw.begincolumn});
        }
        return result;
    }

    void registerModule(const std::string& modulePath, const char* source, lua_Language language = LUA_LANGUAGE_LUAU)
    {
        luwu_CompileOptions compile;
        luwu_init_compile_options(&compile);
        compile.language = language;
        luwu_ModuleOptions options{&compile, LUWU_CONFIG_NONE};
        REQUIRE(luwu_analysis_registermodule(analysis.get(), modulePath.c_str(), source, source ? strlen(source) : 0, &options) == 0);
    }

    std::vector<luwu_MissingModule> missingModules()
    {
        std::vector<luwu_MissingModule> result(luwu_analysis_missingmodulecount(analysis.get()));
        for (size_t i = 0; i < result.size(); ++i)
            REQUIRE(luwu_analysis_getmissingmodule(analysis.get(), i, &result[i]) == 0);
        return result;
    }

    // The type at a position as text, or "" when nothing there has one
    std::string typeAt(const std::string& path, int line, int column)
    {
        const char* type = luwu_analysis_typeat(analysis.get(), path.c_str(), line, column);
        REQUIRE(luwu_analysis_lasterror(analysis.get()) == nullptr);
        return type ? type : "";
    }

    std::vector<luwu_Completion> autocomplete(const std::string& path, int line, int column)
    {
        REQUIRE(luwu_analysis_completemodule(analysis.get(), path.c_str(), line, column) == 0);
        std::vector<luwu_Completion> result(luwu_analysis_completioncount(analysis.get()));
        for (size_t i = 0; i < result.size(); ++i)
            REQUIRE(luwu_analysis_getcompletion(analysis.get(), i, &result[i]) == 0);
        return result;
    }

    static const luwu_Completion* findCompletion(const std::vector<luwu_Completion>& completions, const char* label)
    {
        for (const luwu_Completion& completion : completions)
        {
            if (strcmp(completion.label, label) == 0)
                return &completion;
        }
        return nullptr;
    }
};

// Compiles `source`, which returns a function, and leaves a registry ref to that function
static int refLuaFunction(lua_State* L, const char* source)
{
    size_t bytecodeSize = 0;
    char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
    int loaded = luau_load(L, "resolver", bytecode, bytecodeSize, 0);
    free(bytecode);
    REQUIRE(loaded == 0);
    REQUIRE(lua_pcall(L, 0, 1, 0) == LUA_OK);
    int ref = lua_ref(L, -1);
    lua_pop(L, 1);
    return ref;
}

LUAU_FASTFLAG(DebugLuauMagicTypes)

TEST_SUITE_BEGIN("AnalysisApi");

TEST_CASE_FIXTURE(AnalysisApiFixture, "reports_type_errors_where_they_are")
{
    std::string main = write("main.luau", "local x: number = \"one\"\nreturn x\n");

    std::vector<Diagnostic> found = check({main});

    REQUIRE(found.size() == 1);
    CHECK(std::string(found[0].kind) == "TypeError");
    CHECK(found[0].severity == LUWU_DIAGNOSTIC_ERROR);
    CHECK(found[0].beginline == 0);
    CHECK(found[0].begincolumn == 18);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "reports_lints_as_warnings")
{
    std::string main = write("main.luau", "local unused = 1\nreturn nil\n");

    std::vector<Diagnostic> found = check({main});

    REQUIRE(found.size() == 1);
    CHECK(std::string(found[0].kind) == "LocalUnused");
    CHECK(found[0].severity == LUWU_DIAGNOSTIC_WARNING);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "reports_only_the_analyzed_module")
{
    write("dependency.luau", "local wrong: string = 1\nreturn { value = 1 }\n");
    std::string main = write("main.luau", "local dependency = require(\"./dependency\")\nlocal value: number = dependency.value\nreturn value\n");

    std::vector<Diagnostic> found = check({main});

    CHECK(found.empty());
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "resolves_requires_by_string_without_a_resolver")
{
    write("dependency.luau", "return { value = 1 }\n");
    std::string main = write("main.luau", "local dependency = require(\"./dependency\")\nlocal value: string = dependency.value\nreturn value\n");

    std::vector<Diagnostic> found = check({main});

    REQUIRE(found.size() == 1);
    CHECK(std::string(found[0].kind) == "TypeError");
    CHECK(found[0].beginline == 1);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "reads_aliases_from_a_config_luau")
{
    write(".config.luau", "return { luau = { aliases = { lib = \"./lib\" } } }\n");
    write("lib/dependency.luau", "return { value = 1 }\n");
    std::string main = write("main.luau", "local dependency = require(\"@lib/dependency\")\nlocal value: string = dependency.value\nreturn value\n");

    std::vector<Diagnostic> found = check({main});

    REQUIRE(found.size() == 1);
    CHECK(std::string(found[0].kind) == "TypeError");
    CHECK(found[0].beginline == 1);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "registers_definitions")
{
    const char* definitions = "declare function greet(name: string): string\n";
    std::string main = write("main.luau", "local greeting: number = greet(\"hi\")\nreturn greeting\n");

    REQUIRE(luwu_analysis_registerdefinitions(analysis.get(), "globals", definitions, strlen(definitions), nullptr) == 0);
    std::vector<Diagnostic> found = check({main});

    REQUIRE(found.size() == 1);
    CHECK(std::string(found[0].kind) == "TypeError");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "definitions_registered_after_a_module_use_the_builtins")
{
    std::string main = write("main.luau", "local size = measure({ 1 })\nlocal pi = math.pi\nreturn size + pi\n");
    const char* definitions = "declare function measure(items: typeof(table.pack(1))): number\n";
    REQUIRE(luwu_analysis_registerdefinitions(analysis.get(), "host", definitions, strlen(definitions), nullptr) == 0);

    CHECK(typeAt(main, 0, 6) == "number");
    CHECK(typeAt(main, 1, 6) == "number");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "refuses_definitions_after_the_first_analysis")
{
    const char* definitions = "declare function greet(name: string): string\n";
    std::string main = write("main.luau", "return nil\n");

    check({main});

    CHECK(luwu_analysis_registerdefinitions(analysis.get(), "globals", definitions, strlen(definitions), nullptr) != 0);
    CHECK(luwu_analysis_lasterror(analysis.get()) != nullptr);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "definitions_that_do_not_parse_fail_with_their_errors")
{
    const char* definitions = "declare function greet(\n";

    CHECK(luwu_analysis_registerdefinitions(analysis.get(), "globals", definitions, strlen(definitions), nullptr) != 0);
    std::vector<Diagnostic> found = diagnostics();
    REQUIRE(found.size() >= 1);
    CHECK(std::string(found[0].kind) == "SyntaxError");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "a_lua_resolver_decides_what_requires_mean")
{
    std::string dependency = write("lib/dependency.luau", "return { value = 1 }\n");
    std::string main = write("main.luau", "local dependency = require(\"@virtual\")\nlocal value: string = dependency.value\nreturn value\n");

    std::unique_ptr<lua_State, void (*)(lua_State*)> state(luaL_newstate(), lua_close);
    lua_State* L = state.get();
    lua_pushstring(L, dependency.c_str());
    lua_setglobal(L, "dependency_path");
    int ref = refLuaFunction(L, "return function(requirer, path) if path == '@virtual' then return dependency_path end return nil end");
    luwu_analysis_setresolver(analysis.get(), L, ref);

    std::vector<Diagnostic> found = check({main});

    REQUIRE(found.size() == 1);
    CHECK(std::string(found[0].kind) == "TypeError");
    CHECK(found[0].beginline == 1);
    CHECK(lua_gettop(L) == 0);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "a_lua_resolver_explains_why_a_require_fails")
{
    std::string main = write("main.luau", "local dependency = require(\"@missing/thing\")\nreturn dependency\n");

    std::unique_ptr<lua_State, void (*)(lua_State*)> state(luaL_newstate(), lua_close);
    lua_State* L = state.get();
    int ref = refLuaFunction(L, "return function(requirer, path) return nil, 'no alias named missing' end");
    luwu_analysis_setresolver(analysis.get(), L, ref);

    std::vector<Diagnostic> found = check({main});

    REQUIRE(found.size() == 2);
    CHECK(std::string(found[0].kind) == "RequireError");
    CHECK(std::string(found[0].message) == "no alias named missing");
    CHECK(found[1].severity == LUWU_DIAGNOSTIC_NOTE);
    CHECK(found[0].beginline == 0);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "a_lua_resolver_that_raises_is_reported_not_propagated")
{
    std::string main = write("main.luau", "local dependency = require(\"./thing\")\nreturn dependency\n");

    std::unique_ptr<lua_State, void (*)(lua_State*)> state(luaL_newstate(), lua_close);
    lua_State* L = state.get();
    luaL_openlibs(L);
    int ref = refLuaFunction(L, "return function(requirer, path) error('resolver broke') end");
    luwu_analysis_setresolver(analysis.get(), L, ref);

    std::vector<Diagnostic> found = check({main});

    REQUIRE(found.size() == 2);
    CHECK(std::string(found[0].kind) == "RequireError");
    CHECK(found[1].severity == LUWU_DIAGNOSTIC_NOTE);
    CHECK(std::string(found[0].message).find("resolver broke") != std::string::npos);
    CHECK(lua_gettop(L) == 0);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "an_internal_compiler_error_is_reported_and_the_other_files_still_checked")
{
    // The magic type `_luau_ice` raises an internal compiler error
    ScopedFastFlag magicTypes{FFlag::DebugLuauMagicTypes, true};
    std::string crashing = write("crashing.luau", "local x: _luau_ice = 1\nreturn x\n");
    std::string wrong = write("wrong.luau", "local x: number = \"one\"\nreturn x\n");

    std::vector<Diagnostic> found = check({crashing, wrong});

    REQUIRE(found.size() == 2);
    CHECK(std::string(found[0].kind) == "InternalCompilerError");
    CHECK(std::string(found[0].module).find("crashing") != std::string::npos);
    CHECK(std::string(found[1].kind) == "TypeError");
    CHECK(std::string(found[1].module).find("wrong") != std::string::npos);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "an_unregistered_module_is_a_read_error")
{
    std::vector<Diagnostic> found = check({(root / "missing").string()});

    REQUIRE(found.size() == 1);
    CHECK(std::string(found[0].kind) == "ReadError");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "typeat_gives_the_type_of_the_expression_at_a_position")
{
    std::string main = write("main.luau", "local function greet(name: string): string\n    return name\nend\nreturn greet(\"hi\")\n");

    CHECK(typeAt(main, 1, 12) == "string");
    CHECK(typeAt(main, 3, 8) == "(string) -> string");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "typeat_gives_the_type_of_a_declared_binding")
{
    std::string main = write("main.luau", "local count = 1\nreturn count\n");

    CHECK(typeAt(main, 0, 7) == "number");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "typeat_gives_the_refined_type_where_a_local_is_used")
{
    std::string main = write("main.luau", "local function f(x: string?)\n    if x then\n        return x\n    end\n    return \"\"\nend\nreturn f\n");

    CHECK(typeAt(main, 2, 15) == "string");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "typeat_finds_nothing_in_whitespace")
{
    std::string main = write("main.luau", "local count = 1\n\nlocal function f()\n\n    return count\nend\nreturn f\n");

    CHECK(typeAt(main, 1, 0) == "");
    CHECK(typeAt(main, 3, 0) == "");
    CHECK(typeAt(main, 4, 1) == "");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "typeat_gives_the_type_a_type_annotation_names")
{
    std::string main = write("main.luau", "type Point = { x: number }\nlocal origin: Point = { x = 0 }\nreturn origin\n");

    CHECK(typeAt(main, 1, 16) == "Point");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "typeat_after_a_check_reads_the_types_the_check_dropped")
{
    std::string main = write("main.luau", "local count = 1\nreturn count\n");

    check({main});

    CHECK(typeAt(main, 1, 7) == "number");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "typeat_on_a_missing_file_fails")
{
    std::string missing = (root / "missing").string();

    CHECK(luwu_analysis_typeat(analysis.get(), missing.c_str(), 0, 0) == nullptr);
    REQUIRE(luwu_analysis_lasterror(analysis.get()) != nullptr);
    CHECK(std::string(luwu_analysis_lasterror(analysis.get())).find("missing") != std::string::npos);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "autocomplete_lists_the_properties_of_a_table")
{
    std::string main = write("main.luau", "local point = { x = 1, label = \"origin\" }\nlocal _ = point.\n");

    std::vector<luwu_Completion> found = autocomplete(main, 1, 16);

    const luwu_Completion* x = findCompletion(found, "x");
    REQUIRE(x);
    CHECK(x->kind == LUWU_COMPLETION_PROPERTY);
    REQUIRE(x->type);
    CHECK(std::string(x->type) == "number");
    CHECK(findCompletion(found, "label"));
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "autocomplete_lists_bindings_and_keywords")
{
    std::string main = write("main.luau", "local count = 1\n\n");

    std::vector<luwu_Completion> found = autocomplete(main, 1, 0);

    const luwu_Completion* count = findCompletion(found, "count");
    REQUIRE(count);
    CHECK(count->kind == LUWU_COMPLETION_BINDING);
    const luwu_Completion* keyword = findCompletion(found, "local");
    REQUIRE(keyword);
    CHECK(keyword->kind == LUWU_COMPLETION_KEYWORD);
    CHECK(keyword->type == nullptr);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "autocomplete_puts_suggestions_of_the_expected_type_first")
{
    std::string main = write("main.luau", "local function double(n: number): number\n    return n * 2\nend\nlocal text = \"a\"\nlocal amount = 1\nreturn double(a\n");

    std::vector<luwu_Completion> found = autocomplete(main, 5, 15);

    REQUIRE(!found.empty());
    CHECK(found[0].match != LUWU_COMPLETION_ANYTYPE);
    const luwu_Completion* amount = findCompletion(found, "amount");
    REQUIRE(amount);
    CHECK(amount->match == LUWU_COMPLETION_EXPECTEDTYPE);
    const luwu_Completion* text = findCompletion(found, "text");
    REQUIRE(text);
    CHECK(text->match == LUWU_COMPLETION_ANYTYPE);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "registering_a_module_again_replaces_its_source")
{
    std::string main = write("main.luau", "local x: number = 1\nreturn x\n");
    const char* buffer = "local x: number = \"one\"\nreturn x\n";

    registerModule(main, buffer);
    std::vector<Diagnostic> found = check({main});

    REQUIRE(found.size() == 1);
    CHECK(std::string(found[0].kind) == "TypeError");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "registering_or_removing_a_module_after_an_analysis_checks_it_again")
{
    std::string main = write("main.luau", "local x: number = 1\nreturn x\n");
    CHECK(check({main}).empty());

    const char* buffer = "local x: number = \"one\"\nreturn x\n";
    registerModule(main, buffer);
    CHECK(check({main}).size() == 1);

    registerModule(main, nullptr);
    std::vector<Diagnostic> found = check({main});
    REQUIRE(found.size() == 1);
    CHECK(found[0].kind == "ReadError");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "registering_a_module_rechecks_the_modules_that_require_it")
{
    std::string dependency = write("dependency.luau", "return { value = 1 }\n");
    std::string main = write("main.luau", "local dependency = require(\"./dependency\")\nreturn dependency.value\n");
    CHECK(typeAt(main, 1, 19) == "number");

    const char* buffer = "return { value = \"one\" }\n";
    registerModule(dependency, buffer);

    CHECK(typeAt(main, 1, 19) == "string");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "autocomplete_reads_an_unsaved_buffer")
{
    std::string main = write("main.luau", "return nil\n");
    const char* buffer = "local point = { x = 1 }\nlocal _ = point.\n";

    registerModule(main, buffer);
    std::vector<luwu_Completion> found = autocomplete(main, 1, 16);

    CHECK(findCompletion(found, "x"));
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "registered_modules_require_each_other_by_relative_path")
{
    std::string util = (root / "lib" / "util").string();
    std::string main = (root / "main").string();
    registerModule(util, "return { count = 1 }\n", LUA_LANGUAGE_LUWU);
    registerModule(main, "local util = require(\"./lib/util\")\nlocal count: string = util.count\nreturn count\n");

    std::vector<Diagnostic> found = check({main});

    REQUIRE(found.size() == 1);
    CHECK(found[0].kind == "TypeError");
    CHECK(found[0].beginline == 1);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "a_require_of_an_unregistered_module_is_unresolved")
{
    std::string main = (root / "main").string();
    registerModule(main, "local util = require(\"./util\")\nreturn util\n");

    std::vector<Diagnostic> found = check({main});

    // The unknown require, then a note on the binding it leaves untyped
    REQUIRE(found.size() == 2);
    CHECK(found[0].kind == "TypeError");
    CHECK(found[0].beginline == 0);
    CHECK(found[1].severity == LUWU_DIAGNOSTIC_NOTE);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "a_registered_config_gives_its_aliases")
{
    registerConfig((root / ".config").string(), "{ \"aliases\": { \"lib\": \"./lib\" } }", LUWU_CONFIG_LUAURC);
    registerModule((root / "lib" / "util").string(), "return { count = 1 }\n");
    std::string main = (root / "src" / "main").string();
    registerModule(main, "local util = require(\"@lib/util\")\nlocal count: string = util.count\nreturn count\n");

    std::vector<Diagnostic> found = check({main});

    REQUIRE(found.size() == 1);
    CHECK(found[0].kind == "TypeError");
    CHECK(found[0].beginline == 1);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "registering_a_config_rechecks_the_modules_under_it")
{
    registerModule((root / "lib" / "util").string(), "return { count = 1 }\n");
    std::string main = (root / "main").string();
    registerModule(main, "local util = require(\"@lib/util\")\nreturn util\n");
    REQUIRE(!check({main}).empty());

    registerConfig((root / ".config").string(), "{ \"aliases\": { \"lib\": \"./lib\" } }", LUWU_CONFIG_LUAURC);

    CHECK(check({main}).empty());
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "a_config_is_registered_at_its_directory_s_config_path")
{
    luwu_ModuleOptions options{nullptr, LUWU_CONFIG_LUAURC};
    std::string elsewhere = (root / "settings").string();
    CHECK(luwu_analysis_registermodule(analysis.get(), elsewhere.c_str(), "{}", 2, &options) != 0);
    REQUIRE(luwu_analysis_lasterror(analysis.get()) != nullptr);
    CHECK(std::string(luwu_analysis_lasterror(analysis.get())).find(".config") != std::string::npos);

    std::string config = (root / ".config").string();
    CHECK(luwu_analysis_registermodule(analysis.get(), config.c_str(), "{}", 2, nullptr) != 0);
    REQUIRE(luwu_analysis_lasterror(analysis.get()) != nullptr);
    CHECK(std::string(luwu_analysis_lasterror(analysis.get())).find("config") != std::string::npos);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "a_config_luau_gives_its_aliases_too")
{
    registerConfig((root / ".config").string(), "return { luau = { aliases = { lib = \"./lib\" } } }", LUWU_CONFIG_LUAU);
    registerModule((root / "lib" / "util").string(), "return { count = 1 }\n");
    std::string main = (root / "main").string();
    registerModule(main, "local util = require(\"@lib/util\")\nlocal count: string = util.count\nreturn count\n");

    std::vector<Diagnostic> found = check({main});

    REQUIRE(found.size() == 1);
    CHECK(found[0].beginline == 1);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "a_config_at_the_root_applies_to_every_module")
{
    registerConfig("/.config", "{ \"aliases\": { \"lib\": \"/shared/lib\" } }", LUWU_CONFIG_LUAURC);
    registerModule("/shared/lib/util", "return { count = 1 }\n");
    std::string main = (root / "main").string();
    registerModule(main, "local util = require(\"@lib/util\")\nlocal count: string = util.count\nreturn count\n");

    std::vector<Diagnostic> found = check({main});

    REQUIRE(found.size() == 1);
    CHECK(found[0].beginline == 1);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "configs_above_the_require_top_do_not_apply")
{
    luwu_analysis_setrequiretop(analysis.get(), root.string().c_str());
    registerConfig("/.config", "{ \"aliases\": { \"lib\": \"/shared/lib\" } }", LUWU_CONFIG_LUAURC);
    registerModule("/shared/lib/util", "return { count = 1 }\n");
    std::string main = (root / "main").string();
    registerModule(main, "local util = require(\"@lib/util\")\nreturn util\n");

    std::vector<Diagnostic> found = check({main});

    REQUIRE(!found.empty());
    CHECK(found[0].kind == "TypeError");
    CHECK(found[0].beginline == 0);

    // Lifting the limit lets the root config apply
    luwu_analysis_setrequiretop(analysis.get(), nullptr);
    CHECK(check({main}).empty());
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "lists_the_registered_modules")
{
    write("main.luau", "return nil\n");
    write("lib/util.luwu", "return nil\n");
    write(".luaurc", "{}");

    size_t count = luwu_analysis_modulecount(analysis.get());
    REQUIRE(count == 3);
    std::vector<std::string> modules;
    for (size_t i = 0; i < count; ++i)
        modules.push_back(luwu_analysis_getmodule(analysis.get(), i));

    CHECK(modules[0] == "/virtual/project/.config");
    CHECK(modules[1] == "/virtual/project/lib/util");
    CHECK(modules[2] == "/virtual/project/main");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "a_module_past_its_time_limit_is_reported")
{
    // Every check takes longer than the smallest positive limit
    std::string main = write("main.luau", "local x: number = 1\nreturn x\n");
    luwu_AnalyzeOptions options{1e-12, nullptr};

    REQUIRE(luwu_analysis_analyzemodule(analysis.get(), main.c_str(), &options) == 0);
    std::vector<Diagnostic> found = diagnostics();

    bool timedOut = false;
    for (const Diagnostic& diagnostic : found)
        timedOut = timedOut || diagnostic.kind == "TimeLimit";
    CHECK(timedOut);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "an_analysis_checks_with_the_fast_flags_it_sets_and_restores_them")
{
    ScopedFastFlag classes{FFlag::LuwuClasses, true};
    std::string point = write("point.luwu", "class Point\nend\nreturn Point\n");
    luwu_FlagSetting off{"LuwuClasses", 0};
    luwu_AnalyzeOptions options{0, nullptr, &off, 1};

    REQUIRE(luwu_analysis_analyzemodule(analysis.get(), point.c_str(), &options) == 0);
    std::vector<Diagnostic> found = diagnostics();
    REQUIRE(!found.empty());
    CHECK(found[0].kind == "SyntaxError");
    CHECK(FFlag::LuwuClasses);

    // Other settings check the module again
    CHECK(check({point}).empty());
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "an_analysis_checks_with_the_preset_it_names_and_restores_the_process_flags")
{
    ScopedFastFlag classes{FFlag::LuwuClasses, false};
    std::string point = write("point.luwu", "class Point\nend\nreturn Point\n");
    luwu_AnalyzeOptions options{0, nullptr, nullptr, 0, "new"};

    REQUIRE(luwu_analysis_analyzemodule(analysis.get(), point.c_str(), &options) == 0);
    CHECK(diagnostics().empty());
    CHECK(!FFlag::LuwuClasses);

    // The "recommended" preset doesn't have classes
    std::vector<Diagnostic> found = check({point});
    REQUIRE(!found.empty());
    CHECK(found[0].kind == "SyntaxError");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "an_analysis_with_an_unknown_fast_flag_preset_fails")
{
    std::string main = write("main.luau", "return nil\n");
    luwu_AnalyzeOptions options{0, nullptr, nullptr, 0, "everything"};

    CHECK(luwu_analysis_analyzemodule(analysis.get(), main.c_str(), &options) != 0);
    REQUIRE(luwu_analysis_lasterror(analysis.get()) != nullptr);
    CHECK(std::string(luwu_analysis_lasterror(analysis.get())).find("everything") != std::string::npos);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "an_analysis_with_an_unknown_fast_flag_fails")
{
    std::string main = write("main.luau", "return nil\n");
    luwu_FlagSetting unknown{"NoSuchFlag", 1};
    luwu_AnalyzeOptions options{0, nullptr, &unknown, 1};

    CHECK(luwu_analysis_analyzemodule(analysis.get(), main.c_str(), &options) != 0);
    REQUIRE(luwu_analysis_lasterror(analysis.get()) != nullptr);
    CHECK(std::string(luwu_analysis_lasterror(analysis.get())).find("NoSuchFlag") != std::string::npos);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "a_cancelled_analysis_fails_and_checks_again_next_time")
{
    std::string main = write("main.luau", "local x: number = \"one\"\nreturn x\n");
    std::unique_ptr<luwu_Cancellation, void (*)(luwu_Cancellation*)> cancellation{
        luwu_analysis_newcancellation(), luwu_analysis_freecancellation
    };
    luwu_analysis_cancel(cancellation.get());
    luwu_AnalyzeOptions options{0, cancellation.get()};

    CHECK(luwu_analysis_analyzemodule(analysis.get(), main.c_str(), &options) != 0);
    REQUIRE(luwu_analysis_lasterror(analysis.get()) != nullptr);
    CHECK(std::string(luwu_analysis_lasterror(analysis.get())).find("cancelled") != std::string::npos);

    CHECK(check({main}).size() == 1);
}


TEST_CASE_FIXTURE(AnalysisApiFixture, "removing_a_registered_module_removes_it")
{
    std::string main = (root / "main").string();
    registerModule(main, "return nil\n");
    CHECK(check({main}).empty());

    registerModule(main, nullptr);

    std::vector<Diagnostic> found = check({main});
    REQUIRE(found.size() == 1);
    CHECK(found[0].kind == "ReadError");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "a_module_path_with_an_extension_is_refused")
{
    std::string path = (root / "main.luau").string();

    CHECK(luwu_analysis_registermodule(analysis.get(), path.c_str(), "return nil", 10, nullptr) != 0);
    REQUIRE(luwu_analysis_lasterror(analysis.get()) != nullptr);
    CHECK(std::string(luwu_analysis_lasterror(analysis.get())).find("without the extension") != std::string::npos);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "a_registered_module_has_the_language_its_options_give")
{
    ScopedFastFlag classes{FFlag::LuwuClasses, true};
    std::string point = (root / "point").string();
    const char* source = "class Point\nend\nreturn Point\n";

    registerModule(point, source, LUA_LANGUAGE_LUWU);
    CHECK(check({point}).empty());

    registerModule(point, source, LUA_LANGUAGE_LUAU);
    std::vector<Diagnostic> found = check({point});
    REQUIRE(!found.empty());
    CHECK(found[0].kind == "SyntaxError");
    CHECK(found[0].module.size() >= 5);
    CHECK(found[0].module.compare(found[0].module.size() - 5, 5, "point") == 0);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "an_analysis_lists_the_requires_that_found_no_module")
{
    std::string main = (root / "main").string();
    registerModule(main, "local util = require(\"./util\")\nlocal other = require(\"@nowhere/other\")\nreturn { util, other }\n");

    check({main});
    std::vector<luwu_MissingModule> missing = missingModules();

    REQUIRE(missing.size() == 2);
    CHECK(std::string(missing[0].require) == "./util");
    REQUIRE(missing[0].path);
    CHECK(std::string(missing[0].path).find("util") != std::string::npos);
    CHECK(missing[0].line == 0);
    CHECK(std::string(missing[1].require) == "@nowhere/other");
    CHECK(missing[1].path == nullptr);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "registering_a_missing_module_rechecks_the_modules_that_wanted_it")
{
    std::string main = (root / "main").string();
    registerModule(main, "local util = require(\"./lib/util\")\nlocal count: string = util.count\nreturn count\n");
    check({main});
    REQUIRE(missingModules().size() == 1);

    registerModule((root / "lib" / "util").string(), "return { count = 1 }\n");
    std::vector<Diagnostic> found = check({main});

    CHECK(missingModules().empty());
    REQUIRE(found.size() == 1);
    CHECK(found[0].kind == "TypeError");
    CHECK(found[0].beginline == 1);
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "registering_a_module_lists_the_modules_it_needs")
{
    std::string main = (root / "main").string();
    registerModule(main, "local util = require(\"./lib/util\")\nreturn util\n");

    std::vector<luwu_MissingModule> needed = missingModules();
    REQUIRE(needed.size() == 1);
    REQUIRE(needed[0].path);
    std::string util = needed[0].path;
    CHECK(util.size() >= 8);
    CHECK(util.compare(util.size() - 8, 8, "lib/util") == 0);

    registerModule(util, "local shared = require(\"./shared\")\nreturn { shared }\n");
    needed = missingModules();
    REQUIRE(needed.size() == 1);
    std::string shared = needed[0].path;

    registerModule(shared, "return {}\n");
    CHECK(missingModules().empty());
    CHECK(check({main}).empty());
}

// A Lua state with the runtime `types` library and the checker functions luwu_analysis_extendtypes adds
struct TypesLibraryFixture
{
    ScopedFastFlag runtimeAnalysis{FFlag::DebugLuwuRuntimeAnalysis, true};
    ScopedFastFlag runtimeTypes{FFlag::DebugLuwuRuntimeTypesLibrary, true};
    ScopedFastFlag fflagsReflection{FFlag::DebugLuwuFFlagsReflection, true};
    std::unique_ptr<lua_State, void (*)(lua_State*)> state{luaL_newstate(), lua_close};
    // The checker the state owns
    luwu_Analysis* analysis = nullptr;

    TypesLibraryFixture()
    {
        luaL_openlibs(state.get());
        analysis = luwu_analysis_extendtypes(state.get());
        REQUIRE(analysis);
    }

    // Runs `source` and gives the error it raised, or "" when it ran
    std::string run(const char* source)
    {
        lua_State* L = state.get();
        size_t bytecodeSize = 0;
        char* bytecode = luwu_compile(source, strlen(source), nullptr, &bytecodeSize);
        int loaded = luau_load(L, "test", bytecode, bytecodeSize, 0);
        free(bytecode);
        REQUIRE(loaded == 0);
        if (lua_pcall(L, 0, 0, 0) == LUA_OK)
            return "";
        std::string error = lua_tostring(L, -1);
        lua_pop(L, 1);
        return error;
    }
};

// The types library over a checker with a short time limit, for sources that run forever
struct LimitedTypesLibraryFixture : TypesLibraryFixture
{
    LimitedTypesLibraryFixture()
    {
        luwu_analysis_settimelimit(analysis, 0.2);
    }
};

TEST_CASE_FIXTURE(LimitedTypesLibraryFixture, "types_register_stops_a_config_that_runs_forever" * doctest::timeout(20))
{
    CHECK(run(R"(
        types.register({
            { kind = "Config", path = "/v/.config", src = "while true do end", schema = ".config.luau" },
            { kind = "Module", path = "/v/main", src = "return require('@lib/thing')\n" },
        })
        local ok, found = types.analyze("/v/main")
        assert(ok == false)
        local config_error = false
        for _, diagnostic in found do
            config_error = config_error or diagnostic.code == "ConfigError"
        end
        assert(config_error)
    )") == "");
}

TEST_CASE_FIXTURE(LimitedTypesLibraryFixture, "types_queries_stop_a_type_function_that_runs_forever" * doctest::timeout(20))
{
    CHECK(run(R"(
        types.register({
            { kind = "Module", path = "/v/main", src = "type function g(t) while true do end end\nlocal x: g<string> = 1\nreturn x\n" },
        })
        types.at("/v/main", 2, 7)
        assert(#types.completions("/v/main", 2, 7) >= 0)

        -- the analysis after a query that ran out of time reports the timeout, and so does the one after it
        for i = 1, 2 do
            local ok, found = types.analyze("/v/main")
            assert(ok == false)
            local timed_out = false
            for _, diagnostic in found do
                timed_out = timed_out or diagnostic.code == "TimeLimit"
            end
            assert(timed_out)
        end
    )") == "");
}

TEST_CASE_FIXTURE(LimitedTypesLibraryFixture, "types_register_stops_definitions_that_run_forever" * doctest::timeout(20))
{
    // The stopped type function is a type error. Whether definitions with a type error load isn't this test's concern.
    run(R"(
        types.register({
            { kind = "Definitions", namespace = "app", src = "type function g(t) while true do end end\ndeclare x: g<string>\n" },
        })
    )");

    REQUIRE(luwu_analysis_diagnosticcount(analysis) == 1);
    luwu_Diagnostic diagnostic;
    REQUIRE(luwu_analysis_getdiagnostic(analysis, 0, &diagnostic) == 0);
    CHECK(std::string(diagnostic.module) == "app");
    CHECK(std::string(diagnostic.message).find("allotted time") != std::string::npos);
}

TEST_CASE_FIXTURE(LimitedTypesLibraryFixture, "types_analyze_cannot_ask_for_more_time_than_the_host_gives" * doctest::timeout(20))
{
    CHECK(run(R"(
        types.register({
            { kind = "Module", path = "/v/main", src = "type function g(t) while true do end end\nlocal x: g<string> = 1\nreturn x\n" },
        })
        for _, limit in { 0, -1, 1000000, math.huge, 0 / 0 } do
            local ok = types.analyze("/v/main", { moduletimelimit = limit })
            assert(ok == false)
        end
    )") == "");
}

TEST_CASE_FIXTURE(TypesLibraryFixture, "types_register_gives_the_modules_still_needed")
{
    CHECK(run(R"(
        local needed = types.register({
            { kind = "Module", path = "/v/main", src = "local util = require('./util')\nreturn util\n", language = "luau" },
        })
        assert(needed and #needed == 1 and needed[1] == "/v/util")
        assert(types.register({ { kind = "Module", path = "/v/util", src = "return { count = 1 }\n", language = "luau" } }) == nil)
        local modules = types.modules()
        assert(#modules == 2 and modules[1] == "/v/main" and modules[2] == "/v/util")

        -- a module another record in the same call registers isn't needed, a folder's `init` included
        assert(types.register({
            { kind = "Module", path = "/v/a", src = "return require('./b') + require('./c')\n" },
            { kind = "Module", path = "/v/b", src = "return 1\n" },
            { kind = "Module", path = "/v/c/init", src = "return 2\n" },
        }) == nil)
    )") == "");
}

TEST_CASE_FIXTURE(TypesLibraryFixture, "types_analyze_gives_success_and_the_diagnostics")
{
    CHECK(run(R"(
        types.register({
            { kind = "Module", path = "/v/util", src = "return { count = 1 }\n", language = "luau" },
            { kind = "Module", path = "/v/main", src = "local util = require('./util')\nlocal n: string = util.count\nreturn n\n", language = "luau" },
        })
        local ok, found = types.analyze("/v/main")
        assert(ok == false)
        assert(#found == 1 and found[1].kind == "TypeError" and found[1].code == "TypeError")
        assert(found[1].module == "/v/main" and found[1].line == 2 and found[1].column == 19)

        types.register({ { kind = "Module", path = "/v/clean", src = "local unused = 1\nreturn nil\n", language = "luau" } })
        local clean, warnings = types.analyze("/v/clean")
        assert(clean == true and #warnings == 1 and warnings[1].kind == "Lint" and warnings[1].name == "LocalUnused")
    )") == "");
}

TEST_CASE_FIXTURE(TypesLibraryFixture, "types_at_and_types_completions_take_one_based_positions")
{
    CHECK(run(R"(
        types.register({
            { kind = "Module", path = "/v/main", src = "local count = 1\nlocal point = { x = 1 }\nlocal _ = point.\n", language = "luau" },
        })
        assert(types.at("/v/main", 1, 7) == "number")
        local labels = {}
        for _, completion in types.completions("/v/main", 3, 17) do
            labels[completion.label] = completion.kind
        end
        assert(labels.x == "property")
    )") == "");
}

TEST_CASE_FIXTURE(TypesLibraryFixture, "types_at_and_types_completions_refuse_positions_below_one")
{
    std::string error = run(R"(
        types.register({ { kind = "Module", path = "/v/main", src = "local count = 1\n", language = "luau" } })
        assert(not pcall(types.at, "/v/main", 0, 1))
        assert(not pcall(types.completions, "/v/main", 1, -2147483648))
        types.at("/v/main", -2147483648, 1)
    )");

    CHECK(error.find("lines start at 1") != std::string::npos);
}

TEST_CASE_FIXTURE(TypesLibraryFixture, "types_definitions_and_configs_register_too")
{
    CHECK(run(R"(
        -- the order in the list doesn't matter: definitions, then configs, then modules
        assert(types.register({
            { kind = "Module", path = "/v/main", src = "local util = require('@lib/util')\nlocal n: number = util.greeting\nreturn n\n" },
            { kind = "Module", path = "/v/lib/util", src = "return { greeting = greet('hi') }\n" },
            { kind = "Config", path = "/v/.config", src = '{ "aliases": { "lib": "./lib" } }', schema = ".luaurc" },
            { kind = "Definitions", namespace = "test", src = "declare function greet(name: string): string\n" },
        }) == nil)
        local ok, found = types.analyze("/v/main")
        assert(ok == false and #found == 1 and found[1].line == 2)
    )") == "");
}

TEST_CASE_FIXTURE(TypesLibraryFixture, "debug_fflags_lists_the_fast_flags")
{
    CHECK(run(R"(
        local all = debug.fflags("all")
        local enabled = debug.fflags("enabled")
        local disabled = debug.fflags("disabled")
        assert(#all == #enabled + #disabled)
        assert(#debug.fflags() == #enabled)
        assert(table.find(enabled, "DebugLuwuRuntimeAnalysis"))
        for i = 2, #all do
            assert(all[i - 1] < all[i])
        end
    )") == "");
}

TEST_CASE_FIXTURE(TypesLibraryFixture, "types_analyze_checks_with_the_fflags_it_is_given")
{
    ScopedFastFlag classes{FFlag::LuwuClasses, true};
    CHECK(run(R"(
        types.register({ { kind = "Module", path = "/v/point", src = "class Point\nend\nreturn Point\n" } })
        local ok, found = types.analyze("/v/point", { fflags = { LuwuClasses = false } })
        assert(ok == false and found[1].kind == "SyntaxError")
        assert(types.analyze("/v/point") == true)
    )") == "");
}

TEST_CASE_FIXTURE(TypesLibraryFixture, "types_analyze_refuses_fflags_outside_the_presets")
{
    std::string error = run(R"(
        types.register({ { kind = "Module", path = "/v/main", src = "local x: number = 1\nreturn x\n" } })
        types.analyze("/v/main", { fflags = { DebugLuauFreezeArena = true } })
    )");

    CHECK(error.find("Fast flag 'DebugLuauFreezeArena' isn't in a fast flag preset") != std::string::npos);
}

TEST_CASE_FIXTURE(TypesLibraryFixture, "types_analyze_checks_with_the_fflag_preset_it_is_given")
{
    ScopedFastFlag classes{FFlag::LuwuClasses, false};
    CHECK(run(R"(
        types.register({ { kind = "Module", path = "/v/point", src = "class Point\nend\nreturn Point\n" } })
        assert(types.analyze("/v/point", { fflagpreset = "new" }) == true)
        local ok, found = types.analyze("/v/point")
        assert(ok == false and found[1].kind == "SyntaxError")
    )") == "");
}

TEST_CASE_FIXTURE(TypesLibraryFixture, "types_register_refuses_a_record_of_an_unknown_kind")
{
    std::string error = run(R"(types.register({ { kind = "Script", path = "/v/main", src = "return nil" } }))");

    CHECK(error.find("record 1's kind") != std::string::npos);
}

// A record's fields can come from __index, which can run a GC step that frees the strings read before it
TEST_CASE_FIXTURE(TypesLibraryFixture, "types_register_copies_record_strings_before_reading_the_next_field")
{
    CHECK(run(R"(
        local function churn()
            local junk = {}
            for i = 1, 300 do
                junk[i] = string.rep("q", 100000 + i)
            end
            junk = nil
            for _ = 1, 2000 do
                local t = {}
                for j = 1, 100 do
                    t[j] = {}
                end
            end
        end

        local record = setmetatable({ kind = "Module" }, {
            __index = function(_, key)
                if key == "src" then
                    return "local n: string = 1 -- " .. string.rep("x", 8000) .. "\nreturn n\n"
                elseif key == "path" then
                    churn()
                    return "/v/" .. string.rep("m", 50)
                elseif key == "language" then
                    churn()
                end
                return nil
            end,
        })
        types.register({ record })
        local ok, found = types.analyze("/v/" .. string.rep("m", 50))
        assert(ok == false and #found == 1 and found[1].kind == "TypeError" and found[1].line == 1)
    )") == "");
}

TEST_CASE_FIXTURE(TypesLibraryFixture, "types_register_refuses_a_path_with_an_extension")
{
    std::string error = run(R"(types.register({ { kind = "Module", path = "/v/main.luau", src = "return nil\n" } }))");

    CHECK(error.find("types.register") != std::string::npos);
    CHECK(error.find("without the extension") != std::string::npos);
}

// The root has no parent directory, so it can't hold a config's path
TEST_CASE_FIXTURE(TypesLibraryFixture, "types_register_refuses_a_config_at_the_root")
{
    CHECK(run(R"(
        for i = 1, 20 do
            types.register({ { kind = "Module", path = "/" .. string.rep("z", 20 * i), src = "return nil" } })
            for _, path in { "/", "//../../" } do
                local ok, message = pcall(types.register, { { kind = "Config", path = path, schema = ".luaurc", src = "{}" } })
                assert(not ok)
                assert(string.find(tostring(message), "Register a config at '/.config'", 1, true))
            end
        end
    )") == "");
}

// An `init` module at the root stands for the root directory
TEST_CASE_FIXTURE(TypesLibraryFixture, "types_register_takes_an_init_module_at_the_root")
{
    CHECK(run(R"(
        types.register({
            { kind = "Module", path = "/init", src = "local x = require('../x')\nlocal y = require('./y')\nreturn nil\n" },
            { kind = "Module", path = "/y", src = "return 1\n" },
        })
        types.analyze("/init")
    )") == "");
}

TEST_CASE_FIXTURE(AnalysisApiFixture, "registering_a_module_lists_the_modules_its_doc_comments_require")
{
    ScopedFastFlag docs{FFlag::LuwuInLuwuDocs, true};
    std::string main = (root / "main").string();
    registerModule(main, "--- Formats with [require(\"./format\").pretty]\nlocal function show() end\nreturn show\n");

    std::vector<luwu_MissingModule> needed = missingModules();

    REQUIRE(needed.size() == 1);
    CHECK(std::string(needed[0].require) == "./format");
    REQUIRE(needed[0].path);
    CHECK(std::string(needed[0].path).find("format") != std::string::npos);
}

TEST_CASE("the_analysis_api_gives_no_checker_without_its_flag")
{
    ScopedFastFlag runtimeAnalysis{FFlag::DebugLuwuRuntimeAnalysis, false};

    CHECK(luwu_analysis_new() == nullptr);
}

TEST_SUITE_END();
