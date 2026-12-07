// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "luaanalysis.h"

#include "Luau/AnalyzeResolvers.h"
#include "Luau/AstQuery.h"
#include "Luau/Autocomplete.h"
#include "Luau/BuiltinDefinitions.h"
#include "Luau/Config.h"
#include "Luau/Error.h"
#include "Luau/FileUtils.h"
#include "Luau/Flags.h"
#include "Luau/Frontend.h"
#include "Luau/LuauConfig.h"
#include "Luau/StringUtils.h"
#include "Luau/ToString.h"

#include "lua.h"
#include "luacode.h"

#include <algorithm>
#include <exception>
#include <map>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

LUAU_FASTFLAG(DebugLuwuRuntimeAnalysis)

// Why a host's Lua resolver couldn't resolve one require
struct ResolveFailure
{
    Luau::Location location;
    std::string message;
};

// The modules and configs an embedder registered, in front of the disk or, with `registeredOnly`, instead of it. The
// require navigator and the config reader read through this, so registered files follow the require-by-string rules.
struct RegisteredFiles : VfsFiles
{
    // By normalized absolute path. Ordered, so the paths under a directory are next to each other.
    std::map<std::string, std::string> registered;
    bool registeredOnly = false;

    bool isFile(const std::string& path) const override
    {
        if (registered.count(normalizePath(path)))
            return true;
        return !registeredOnly && VfsFiles::isFile(path);
    }

    bool isDirectory(const std::string& path) const override
    {
        std::string prefix = normalizePath(path) + "/";
        auto it = registered.lower_bound(prefix);
        bool holdsRegistered = it != registered.end() && it->first.compare(0, prefix.size(), prefix) == 0;
        if (holdsRegistered)
            return true;
        return !registeredOnly && VfsFiles::isDirectory(path);
    }

    std::optional<std::string> readFile(const std::string& path) const override
    {
        auto it = registered.find(normalizePath(path));
        if (it != registered.end())
            return it->second;
        if (registeredOnly)
            return std::nullopt;
        return VfsFiles::readFile(path);
    }
};

// The extensions of a module's file, which a registered module's path leaves out: `luwu_CompileOptions::language` says
// which one it has
static const char* const kModuleExtensions[] = {".luwu", ".luau", ".lua"}; // by lua_Language

static bool hasModuleExtension(std::string_view path)
{
    for (std::string_view extension : kModuleExtensions)
    {
        if (path.size() > extension.size() && path.substr(path.size() - extension.size()) == extension)
            return true;
    }
    return false;
}

// The module path of a module's file: its path without the extension
static std::string withoutModuleExtension(const std::string& name)
{
    for (std::string_view extension : kModuleExtensions)
    {
        if (name.size() > extension.size() && name.compare(name.size() - extension.size(), extension.size(), extension) == 0)
            return name.substr(0, name.size() - extension.size());
    }
    return name;
}

// A require that found no module
struct MissingRequire
{
    Luau::Location location;
    std::string require;
    // The module path the require names (absolute, no extension), or nullopt when it names none (an unknown alias)
    std::optional<std::string> path;
};

// Resolves requires through a host's Lua function when it has one, and by the Luau require-by-string rules otherwise
struct LuaFileResolver : CliFileResolver
{
    lua_State* L = nullptr;
    int ref = LUA_NOREF;

    const RegisteredFiles* registered = nullptr;
    const CliConfigResolver* configs = nullptr;

    // Each requirer's failed requires, kept across checks: a module checked once isn't traced again until it changes
    std::unordered_map<Luau::ModuleName, std::vector<ResolveFailure>> failures;

    // Each requirer's requires that found no module, kept across checks for the same reason
    std::unordered_map<Luau::ModuleName, std::vector<MissingRequire>> missing;

    std::optional<Luau::ModuleInfo> resolveModule(const Luau::ModuleInfo* context, Luau::AstExpr* node, const Luau::TypeCheckLimits& limits)
        override
    {
        std::optional<Luau::ModuleInfo> resolved;
        if (L && ref != LUA_NOREF)
            resolved = resolveWithLua(context, node);
        else
            resolved = CliFileResolver::resolveModule(context, node, limits);

        recordMissing(context, node, resolved);
        return resolved;
    }

    // A registered module is shown by the path it was registered under, without the extension its language gives it
    std::string getHumanReadableModuleName(const Luau::ModuleName& name) const override
    {
        std::string shown = CliFileResolver::getHumanReadableModuleName(name);
        if (registered && registered->registered.count(name))
            return withoutModuleExtension(shown);
        return shown;
    }

    void recordMissing(const Luau::ModuleInfo* context, Luau::AstExpr* node, const std::optional<Luau::ModuleInfo>& resolved)
    {
        Luau::AstExprConstantString* expr = node->as<Luau::AstExprConstantString>();
        if (!context || !expr)
            return;

        std::vector<MissingRequire>& entries = missing[context->name];
        entries.erase(
            std::remove_if(
                entries.begin(),
                entries.end(),
                [&](const MissingRequire& entry)
                {
                    return entry.location == expr->location;
                }
            ),
            entries.end()
        );

        bool found = resolved && files->isFile(resolved->name);
        if (found)
            return;

        std::string require(expr->value.data, expr->value.size);
        std::optional<std::string> path = resolved ? withoutModuleExtension(resolved->name) : expectedPath(context->name, require);
        entries.push_back({expr->location, std::move(require), std::move(path)});
    }

    // The absolute module path a require names by the require-by-string rules: relative to the requirer, or to an alias
    // from its config. nullopt when it names none.
    std::optional<std::string> expectedPath(const Luau::ModuleName& requirer, const std::string& require) const
    {
        std::optional<std::string> directory = getParentPath(requirer);
        if (!directory)
            return std::nullopt;

        // `init` modules stand for their directory, so their siblings are one level up
        std::string requirerModule = withoutModuleExtension(requirer);
        bool isInit = requirerModule.size() >= 5 && requirerModule.compare(requirerModule.size() - 5, 5, "/init") == 0;
        std::string self = isInit ? *directory : requirerModule;

        bool relative = require.rfind("./", 0) == 0 || require.rfind("../", 0) == 0;
        if (relative)
        {
            std::optional<std::string> base = isInit ? getParentPath(*directory) : directory;
            return base ? std::optional(normalizePath(joinPaths(*base, require))) : std::nullopt;
        }

        if (require.empty() || require[0] != '@' || !configs)
            return std::nullopt;

        size_t slash = require.find('/');
        std::string alias = require.substr(1, slash == std::string::npos ? std::string::npos : slash - 1);
        std::string rest = slash == std::string::npos ? "" : require.substr(slash + 1);
        for (char& c : alias)
            c = char(tolower(c));

        std::string target;
        if (alias == "self")
        {
            target = self;
        }
        else
        {
            const Luau::Config& config = configs->getConfig(requirer, Luau::TypeCheckLimits{});
            const Luau::Config::AliasInfo* info = config.aliases.find(alias);
            if (!info)
                return std::nullopt;

            std::optional<std::string> configDirectory = getParentPath(std::string(info->configLocation));
            bool absolute = isAbsolutePath(info->value);
            target = absolute || !configDirectory ? info->value : joinPaths(*configDirectory, info->value);
        }

        return normalizePath(rest.empty() ? target : joinPaths(target, rest));
    }

    std::optional<Luau::ModuleInfo> resolveWithLua(const Luau::ModuleInfo* context, Luau::AstExpr* node)
    {
        Luau::AstExprConstantString* expr = node->as<Luau::AstExprConstantString>();
        if (!context || !expr)
            return std::nullopt;

        // the resolver, its two arguments, then its two results
        if (!lua_checkstack(L, 3))
        {
            recordFailure(context->name, expr->location, "The require resolver has no Lua stack space left to run in");
            return std::nullopt;
        }

        int top = lua_gettop(L);
        lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
        lua_pushlstring(L, context->name.data(), context->name.size());
        lua_pushlstring(L, expr->value.data, expr->value.size);

        std::optional<Luau::ModuleInfo> resolved;
        std::string failure;
        if (lua_pcall(L, 2, 2, 0) != LUA_OK)
            failure = describeRaisedError(-1);
        else if (lua_type(L, -2) == LUA_TSTRING)
            resolved = Luau::ModuleInfo{moduleNameForPath(lua_tostring(L, -2))};
        else if (lua_type(L, -1) == LUA_TSTRING)
            failure = lua_tostring(L, -1);
        else
            failure = "The require resolver returned no path for this require";
        lua_settop(L, top);

        if (!resolved)
            recordFailure(context->name, expr->location, std::move(failure));
        return resolved;
    }

    std::string describeRaisedError(int index)
    {
        if (const char* message = lua_tostring(L, index))
            return Luau::format("The require resolver raised an error: %s", message);
        return "The require resolver raised an error";
    }

    void recordFailure(const Luau::ModuleName& requirer, const Luau::Location& location, std::string message)
    {
        std::vector<ResolveFailure>& moduleFailures = failures[requirer];
        for (ResolveFailure& existing : moduleFailures)
        {
            if (existing.location == location)
            {
                existing.message = std::move(message);
                return;
            }
        }
        moduleFailures.push_back({location, std::move(message)});
    }

    // The resolver's message for the unresolved require that `errorLocation` (the require call) holds
    const std::string* failureAt(const Luau::ModuleName& requirer, const Luau::Location& errorLocation) const
    {
        auto it = failures.find(requirer);
        if (it == failures.end())
            return nullptr;

        for (const ResolveFailure& failure : it->second)
        {
            if (errorLocation.encloses(failure.location))
                return &failure.message;
        }
        return nullptr;
    }
};

// A require of the last analysis that found no module, with the strings luwu_MissingModule points into
struct MissingModule
{
    std::string requirer;
    std::string require;
    std::optional<std::string> path;
    Luau::Location location;
};

// One autocomplete suggestion, with the strings luwu_Completion points into
struct Completion
{
    std::string label;
    luwu_CompletionKind kind;
    luwu_CompletionMatch match;
    bool deprecated;
    std::optional<std::string> type;
    std::optional<std::string> insertText;
};

static luwu_CompletionKind completionKind(Luau::AutocompleteEntryKind kind)
{
    switch (kind)
    {
    case Luau::AutocompleteEntryKind::Property:
        return LUWU_COMPLETION_PROPERTY;
    case Luau::AutocompleteEntryKind::Binding:
        return LUWU_COMPLETION_BINDING;
    case Luau::AutocompleteEntryKind::Keyword:
        return LUWU_COMPLETION_KEYWORD;
    case Luau::AutocompleteEntryKind::String:
        return LUWU_COMPLETION_STRING;
    case Luau::AutocompleteEntryKind::Type:
        return LUWU_COMPLETION_TYPE;
    case Luau::AutocompleteEntryKind::Module:
        return LUWU_COMPLETION_MODULE;
    case Luau::AutocompleteEntryKind::GeneratedFunction:
        return LUWU_COMPLETION_GENERATEDFUNCTION;
    case Luau::AutocompleteEntryKind::RequirePath:
        return LUWU_COMPLETION_REQUIREPATH;
    case Luau::AutocompleteEntryKind::HotComment:
        return LUWU_COMPLETION_HOTCOMMENT;
    }
    return LUWU_COMPLETION_PROPERTY;
}

static luwu_CompletionMatch completionMatch(Luau::TypeCorrectKind kind)
{
    switch (kind)
    {
    case Luau::TypeCorrectKind::None:
        return LUWU_COMPLETION_ANYTYPE;
    case Luau::TypeCorrectKind::Correct:
        return LUWU_COMPLETION_EXPECTEDTYPE;
    case Luau::TypeCorrectKind::CorrectFunctionResult:
        return LUWU_COMPLETION_EXPECTEDCALL;
    }
    return LUWU_COMPLETION_ANYTYPE;
}

// Suggestions matching the expected type first, then by label
static bool completionOrder(const Completion& a, const Completion& b)
{
    bool aMatches = a.match != LUWU_COMPLETION_ANYTYPE;
    bool bMatches = b.match != LUWU_COMPLETION_ANYTYPE;
    if (aMatches != bMatches)
        return aMatches;
    return a.label < b.label;
}

struct luwu_Analysis
{
    RegisteredFiles files;
    LuaFileResolver fileResolver;
    CliConfigResolver configResolver{Luau::Mode::Strict};
    Luau::Frontend frontend;

    // Builtin and loaded definitions are frozen at the first check; nothing can be loaded after it.
    bool globalsFrozen = false;

    std::vector<AnalyzeDiagnostic> diagnostics;
    std::string legend;
    std::vector<MissingModule> missingModules;

    // The modules whose last check kept their types, which queries read
    std::unordered_set<Luau::ModuleName> typedModules;
    std::string typeAtResult;
    std::vector<Completion> completions;
    std::string lastError;
    bool hasLastError = false;

    luwu_Analysis()
        : frontend(Luau::SolverMode::New, &fileResolver, &configResolver, frontendOptions())
    {
        fileResolver.files = &files;
        fileResolver.registered = &files;
        fileResolver.configs = &configResolver;
        configResolver.files = &files;
        Luau::registerBuiltinGlobals(frontend, frontend.globals);
    }

    static Luau::FrontendOptions frontendOptions()
    {
        Luau::FrontendOptions options;
        options.runLintChecks = true;
        return options;
    }

    int fail(std::string message)
    {
        lastError = std::move(message);
        hasLastError = true;
        return 1;
    }

    // A diagnostic about the file `path` as a whole or about a config file, which has no checked module
    void addFileDiagnostic(const std::string& path, const char* kind, std::string message, Luau::Location location = {})
    {
        AnalyzeDiagnostic diagnostic;
        diagnostic.moduleName = fileResolver.getHumanReadableModuleName(fileResolver.moduleNameForPath(path));
        diagnostic.location = location;
        diagnostic.severity = DiagnosticSeverity::Error;
        diagnostic.kind = kind;
        diagnostic.message = std::move(message);
        diagnostics.push_back(std::move(diagnostic));
    }

    int loadDefinitions(const std::string& path)
    {
        if (globalsFrozen)
            return fail(Luau::format("Load '%s' before the first check; definitions can't change after it", path.c_str()));

        diagnostics.clear();
        legend.clear();

        std::optional<std::string> source = readFile(path);
        if (!source)
            return fail(Luau::format("Can't read the definition file '%s'", path.c_str()));

        Luau::LoadDefinitionFileResult result =
            frontend.loadDefinitionFile(frontend.globals, frontend.globals.globalScope, *source, "@" + path, /* captureComments */ false);

        for (const Luau::ParseError& error : result.parseResult.errors)
            addFileDiagnostic(path, "SyntaxError", error.getMessage(), error.getLocation());

        if (result.module)
        {
            for (const Luau::TypeError& error : result.module->errors)
                addFileDiagnostic(path, "TypeError", Luau::toString(error, Luau::TypeErrorToStringOptions{&fileResolver}), error.location);
        }

        if (!result.success)
            return fail(Luau::format("The definition file '%s' has errors and didn't load", path.c_str()));
        return 0;
    }

    void freezeGlobals()
    {
        if (globalsFrozen)
            return;
        Luau::freeze(frontend.globals.globalTypes);
        globalsFrozen = true;
    }

    // Replaces "Unknown require: unsupported path" with the host resolver's reason, when it gave one.
    void explainUnresolvedRequire(const Luau::ModuleName& name, AnalyzeDiagnostic& diagnostic) const
    {
        if (!diagnostic.unresolvedRequire)
            return;

        if (const std::string* message = fileResolver.failureAt(name, diagnostic.location))
        {
            diagnostic.kind = "RequireError";
            diagnostic.message = *message;
        }
    }

    void collectDiagnostics(const Luau::ModuleName& name)
    {
        uint8_t notationUsed = 0;
        std::optional<Luau::CheckResult> result = frontend.getCheckResult(name, false);
        if (result && frontend.getSourceModule(name))
        {
            for (AnalyzeDiagnostic& diagnostic : collectModuleDiagnostics(frontend, name, *result, notationUsed))
            {
                explainUnresolvedRequire(name, diagnostic);
                diagnostics.push_back(std::move(diagnostic));
            }
        }
        else if (files.registeredOnly)
        {
            addFileDiagnostic(name, "ReadError", "No module is registered at this path");
        }
        else
        {
            addFileDiagnostic(name, "ReadError", "Can't read this file");
        }

        for (const auto& [path, message] : configResolver.configErrors)
            addFileDiagnostic(path, "ConfigError", message);
        configResolver.configErrors.clear();

        legend = Luau::mismatchNotationLegend(notationUsed, Luau::Helpifier{});
    }

    // Checks the module `path` names and every module it requires, replacing the diagnostics with the module's
    int analyzeModule(const std::string& path)
    {
        freezeGlobals();
        diagnostics.clear();
        legend.clear();
        missingModules.clear();

        Luau::ModuleName name = moduleNameOf(path);
        try
        {
            frontend.queueModuleCheck(name);
            frontend.checkQueuedModules();
        }
        catch (const Luau::InternalCompilerError& error)
        {
            addInternalError(name, error);
            return 0;
        }

        collectDiagnostics(name);
        collectMissingModules(name);
        return 0;
    }

    // The requires that found no module in `name` and the modules it requires
    void collectMissingModules(const Luau::ModuleName& name)
    {
        std::vector<Luau::ModuleName> pending{name};
        std::unordered_set<Luau::ModuleName> visited{name};
        while (!pending.empty())
        {
            Luau::ModuleName current = std::move(pending.back());
            pending.pop_back();
            addMissingModules(current);

            auto node = frontend.sourceNodes.find(current);
            if (node == frontend.sourceNodes.end())
                continue;

            for (const Luau::ModuleName& required : node->second->requireSet)
            {
                if (visited.insert(required).second)
                    pending.push_back(required);
            }
        }
    }

    void addMissingModules(const Luau::ModuleName& requirer)
    {
        auto it = fileResolver.missing.find(requirer);
        if (it == fileResolver.missing.end())
            return;

        // In the order they're written
        std::vector<MissingRequire> entries = it->second;
        std::sort(
            entries.begin(),
            entries.end(),
            [](const MissingRequire& a, const MissingRequire& b)
            {
                return a.location.begin < b.location.begin;
            }
        );

        for (const MissingRequire& entry : entries)
        {
            MissingModule module;
            module.requirer = fileResolver.getHumanReadableModuleName(requirer);
            module.require = entry.require;
            if (entry.path)
                module.path = fileResolver.CliFileResolver::getHumanReadableModuleName(*entry.path);
            module.location = entry.location;
            missingModules.push_back(std::move(module));
        }
    }

    int setRegisteredOnly(bool registeredOnly)
    {
        if (globalsFrozen)
            return fail("Choose whether only registered modules exist before the first check");

        files.registeredOnly = registeredOnly;
        return 0;
    }

    void registerFile(const std::string& name, const char* source, size_t length)
    {
        if (source)
            files.registered[name] = std::string(source, length);
        else
            files.registered.erase(name);
    }

    int registerModule(const std::string& path, const char* source, size_t length, const luwu_CompileOptions* options)
    {
        if (hasModuleExtension(path))
            return fail(Luau::format("Register '%s' by its module path, without the extension: its options give its language", path.c_str()));

        int language = options ? options->language : LUA_LANGUAGE_LUWU;
        bool knownLanguage = language == LUA_LANGUAGE_LUWU || language == LUA_LANGUAGE_LUAU || language == LUA_LANGUAGE_LUA;
        if (!knownLanguage)
            return fail(Luau::format("Register '%s' with a lua_Language, not %d", path.c_str(), language));

        missingModules.clear();

        // A module has one file: registering it again replaces the one registered before, whatever its language
        std::string modulePath = fileResolver.moduleNameForPath(path);
        for (const char* extension : kModuleExtensions)
        {
            Luau::ModuleName name = modulePath + extension;
            if (files.registered.erase(name))
                forgetModule(name);
        }

        std::optional<Luau::ModuleName> registeredName;
        if (source)
        {
            registeredName = modulePath + kModuleExtensions[language];
            registerFile(*registeredName, source, length);
            forgetModule(*registeredName);
        }

        // Modules whose requires found nothing at this path find it now
        for (const auto& [requirer, entries] : fileResolver.missing)
        {
            for (const MissingRequire& entry : entries)
            {
                if (entry.path == modulePath)
                    frontend.markDirty(requirer);
            }
        }

        // Tracing the module's requires finds the ones no registered module answers, for the embedder to register next
        if (registeredName)
        {
            frontend.parse(*registeredName);
            addMissingModules(*registeredName);
        }
        return 0;
    }

    // Marks `name` and its dependents for checking again, and drops what its requires found last time
    void forgetModule(const Luau::ModuleName& name)
    {
        frontend.markDirty(name);
        fileResolver.missing.erase(name);
        fileResolver.failures.erase(name);
    }

    // The module `path` names: a registered module's path has no extension, and a file's has one
    Luau::ModuleName moduleNameOf(const std::string& path) const
    {
        Luau::ModuleName name = fileResolver.moduleNameForPath(path);
        if (hasModuleExtension(name))
            return name;

        for (const char* extension : kModuleExtensions)
        {
            if (files.isFile(name + extension))
                return name + extension;
        }
        return name;
    }

    int registerConfig(const std::string& path, const char* source, size_t length)
    {
        std::string name = fileResolver.moduleNameForPath(path);
        std::optional<std::string> directory = getParentPath(name);
        std::string filename = directory ? name.substr(directory->size() + 1) : name;
        bool namesConfig = filename == Luau::kConfigName || filename == Luau::kLuauConfigName;
        if (!directory || !namesConfig)
            return fail(Luau::format("Name a config '%s' or '%s', not '%s'", Luau::kConfigName, Luau::kLuauConfigName, path.c_str()));

        registerFile(name, source, length);

        // The config applies to every module under its directory, and the config reader caches what it read
        configResolver.configCache.clear();
        configResolver.languageConfigCache.clear();

        std::string prefix = *directory + "/";
        std::vector<Luau::ModuleName> affected;
        for (const auto& [moduleName, node] : frontend.sourceNodes)
        {
            if (moduleName.compare(0, prefix.size(), prefix) == 0)
                affected.push_back(moduleName);
        }
        for (const Luau::ModuleName& moduleName : affected)
            frontend.markDirty(moduleName);
        return 0;
    }

    std::runtime_error unreadable(const Luau::ModuleName& name) const
    {
        std::string shown = fileResolver.getHumanReadableModuleName(name);
        if (files.registeredOnly)
            return std::runtime_error(Luau::format("No module is registered at '%s'", shown.c_str()));
        return std::runtime_error(Luau::format("Can't read '%s'", shown.c_str()));
    }

    // The checked module `name` with its types, checking it again when its last check didn't keep them
    Luau::ModulePtr typedModule(const Luau::ModuleName& name)
    {
        freezeGlobals();
        frontend.options.retainFullTypeGraphs = true;

        // Frontend::check asserts that it can read the module
        bool readable = frontend.getSourceModule(name) || fileResolver.readSource(name);
        if (!readable)
            throw unreadable(name);

        bool hasTypes = typedModules.count(name) > 0 && !frontend.isDirty(name);
        if (!hasTypes)
        {
            frontend.markDirty(name);
            frontend.check(name);
            typedModules.insert(name);
        }

        Luau::ModulePtr module = frontend.moduleResolver.getModule(name);
        if (!module || !frontend.getSourceModule(name))
            throw unreadable(name);
        return module;
    }

    // The type of the expression, declared local or type annotation at `position`
    static std::optional<Luau::TypeId> typeOfNodeAt(const Luau::Module& module, const Luau::SourceModule& source, Luau::Position position)
    {
        Luau::ExprOrLocal exprOrLocal = Luau::findExprOrLocalAtPosition(source, position);
        if (Luau::AstLocal* local = exprOrLocal.getLocal())
        {
            Luau::ScopePtr scope = Luau::findScopeAtPosition(module, position);
            return scope ? scope->lookup(local) : std::nullopt;
        }

        std::vector<Luau::AstNode*> ancestry = Luau::findAstAncestryOfPosition(source, position, /* includeTypes */ true);
        if (ancestry.empty())
            return std::nullopt;

        Luau::AstNode* node = ancestry.back();
        if (Luau::AstExpr* expr = node->asExpr())
        {
            const Luau::TypeId* type = module.astTypes.find(expr);
            return type ? std::optional(*type) : std::nullopt;
        }

        if (Luau::AstType* annotation = node->asType())
        {
            const Luau::TypeId* type = module.astResolvedTypes.find(annotation);
            return type ? std::optional(*type) : std::nullopt;
        }
        return std::nullopt;
    }

    const char* typeAt(const std::string& path, Luau::Position position)
    {
        Luau::ModuleName name = moduleNameOf(path);
        Luau::ModulePtr module = typedModule(name);
        const Luau::SourceModule& source = *frontend.getSourceModule(name);

        std::optional<Luau::TypeId> type = typeOfNodeAt(*module, source, position);
        if (!type)
            return nullptr;

        typeAtResult = Luau::toString(*type);
        return typeAtResult.c_str();
    }

    int complete(const std::string& path, Luau::Position position)
    {
        completions.clear();

        Luau::ModuleName name = moduleNameOf(path);
        typedModule(name);

        auto noStringCompletions = [](std::string, std::optional<const Luau::ExternType*>, std::optional<std::string>)
        {
            return std::optional<Luau::AutocompleteEntryMap>{};
        };
        Luau::AutocompleteResult result = Luau::autocomplete(frontend, name, position, noStringCompletions);

        for (const auto& [label, entry] : result.entryMap)
        {
            Completion completion;
            completion.label = label;
            completion.kind = completionKind(entry.kind);
            completion.match = completionMatch(entry.typeCorrect);
            completion.deprecated = entry.deprecated;
            if (entry.type)
                completion.type = Luau::toString(*entry.type);
            completion.insertText = entry.insertText;
            completions.push_back(std::move(completion));
        }

        std::sort(completions.begin(), completions.end(), completionOrder);
        return 0;
    }

    // Reports an internal compiler error where it happened: in `name` or in a module it requires
    void addInternalError(const Luau::ModuleName& name, const Luau::InternalCompilerError& error)
    {
        AnalyzeDiagnostic diagnostic;
        diagnostic.moduleName = fileResolver.getHumanReadableModuleName(error.moduleName.value_or(name));
        diagnostic.location = error.location.value_or(Luau::Location{});
        diagnostic.severity = DiagnosticSeverity::Error;
        diagnostic.kind = "InternalCompilerError";
        diagnostic.message = error.message;
        diagnostics.push_back(std::move(diagnostic));
    }
};

// Runs one API call, turning any exception it throws into a failing status. An exception must never reach the caller:
// it may be C or Rust, which can't unwind C++ frames.
template<typename F>
static int guarded(luwu_Analysis* analysis, F&& call)
{
    analysis->hasLastError = false;
    try
    {
        return call();
    }
    catch (const std::exception& error)
    {
        return analysis->fail(error.what());
    }
    catch (...)
    {
        return analysis->fail("Unknown error");
    }
}

void luwu_analysis_enabledefaultflags()
{
    setLuauFlagsDefault();
}

luwu_Analysis* luwu_analysis_new()
{
    if (!FFlag::DebugLuwuRuntimeAnalysis)
        return nullptr;

    try
    {
        return new luwu_Analysis();
    }
    catch (...)
    {
        return nullptr;
    }
}

void luwu_analysis_free(luwu_Analysis* analysis)
{
    try
    {
        delete analysis;
    }
    catch (...)
    {
    }
}

int luwu_analysis_loaddefinitions(luwu_Analysis* analysis, const char* path)
{
    return guarded(
        analysis,
        [&]
        {
            return analysis->loadDefinitions(path);
        }
    );
}

void luwu_analysis_setresolver(luwu_Analysis* analysis, lua_State* L, int ref)
{
    analysis->fileResolver.L = L;
    analysis->fileResolver.ref = ref;
}

int luwu_analysis_registeredonly(luwu_Analysis* analysis, int registeredonly)
{
    return guarded(
        analysis,
        [&]
        {
            return analysis->setRegisteredOnly(registeredonly != 0);
        }
    );
}

int luwu_analysis_registermodule(
    luwu_Analysis* analysis,
    const char* path,
    const char* source,
    size_t length,
    const luwu_CompileOptions* options
)
{
    return guarded(
        analysis,
        [&]
        {
            return analysis->registerModule(path, source, length, options);
        }
    );
}

int luwu_analysis_registerconfig(luwu_Analysis* analysis, const char* path, const char* source, size_t length)
{
    return guarded(
        analysis,
        [&]
        {
            return analysis->registerConfig(path, source, length);
        }
    );
}

int luwu_analysis_analyzemodule(luwu_Analysis* analysis, const char* path)
{
    return guarded(
        analysis,
        [&]
        {
            return analysis->analyzeModule(path);
        }
    );
}

size_t luwu_analysis_diagnosticcount(luwu_Analysis* analysis)
{
    return analysis->diagnostics.size();
}

int luwu_analysis_getdiagnostic(luwu_Analysis* analysis, size_t index, luwu_Diagnostic* out)
{
    if (index >= analysis->diagnostics.size())
        return 1;

    const AnalyzeDiagnostic& diagnostic = analysis->diagnostics[index];
    out->module = diagnostic.moduleName.c_str();
    out->kind = diagnostic.kind.c_str();
    out->message = diagnostic.message.c_str();
    out->beginline = int(diagnostic.location.begin.line);
    out->begincolumn = int(diagnostic.location.begin.column);
    out->endline = int(diagnostic.location.end.line);
    out->endcolumn = int(diagnostic.location.end.column);

    switch (diagnostic.severity)
    {
    case DiagnosticSeverity::Error:
        out->severity = LUWU_DIAGNOSTIC_ERROR;
        break;
    case DiagnosticSeverity::Warning:
        out->severity = LUWU_DIAGNOSTIC_WARNING;
        break;
    case DiagnosticSeverity::Note:
        out->severity = LUWU_DIAGNOSTIC_NOTE;
        break;
    }
    return 0;
}

const char* luwu_analysis_legend(luwu_Analysis* analysis)
{
    if (analysis->legend.empty())
        return nullptr;
    return analysis->legend.c_str();
}

const char* luwu_analysis_lasterror(luwu_Analysis* analysis)
{
    if (!analysis->hasLastError)
        return nullptr;
    return analysis->lastError.c_str();
}

const char* luwu_analysis_typeat(luwu_Analysis* analysis, const char* path, int line, int column)
{
    const char* result = nullptr;
    guarded(
        analysis,
        [&]
        {
            result = analysis->typeAt(path, Luau::Position(unsigned(line), unsigned(column)));
            return 0;
        }
    );
    return result;
}

int luwu_analysis_completemodule(luwu_Analysis* analysis, const char* path, int line, int column)
{
    return guarded(
        analysis,
        [&]
        {
            return analysis->complete(path, Luau::Position(unsigned(line), unsigned(column)));
        }
    );
}

size_t luwu_analysis_missingmodulecount(luwu_Analysis* analysis)
{
    return analysis->missingModules.size();
}

int luwu_analysis_getmissingmodule(luwu_Analysis* analysis, size_t index, luwu_MissingModule* out)
{
    if (index >= analysis->missingModules.size())
        return 1;

    const MissingModule& module = analysis->missingModules[index];
    out->requirer = module.requirer.c_str();
    out->require = module.require.c_str();
    out->path = module.path ? module.path->c_str() : nullptr;
    out->line = int(module.location.begin.line);
    out->column = int(module.location.begin.column);
    return 0;
}

size_t luwu_analysis_completioncount(luwu_Analysis* analysis)
{
    return analysis->completions.size();
}

int luwu_analysis_getcompletion(luwu_Analysis* analysis, size_t index, luwu_Completion* out)
{
    if (index >= analysis->completions.size())
        return 1;

    const Completion& completion = analysis->completions[index];
    out->label = completion.label.c_str();
    out->kind = completion.kind;
    out->match = completion.match;
    out->deprecated = completion.deprecated;
    out->type = completion.type ? completion.type->c_str() : nullptr;
    out->inserttext = completion.insertText ? completion.insertText->c_str() : nullptr;
    return 0;
}
