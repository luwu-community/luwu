// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "luaanalysis.h"

#include "Luau/AnalyzeResolvers.h"
#include "Luau/AstQuery.h"
#include "Luau/Autocomplete.h"
#include "Luau/BuiltinDefinitions.h"
#include "Luau/Cancellation.h"
#include "Luau/Config.h"
#include "Luau/DocRefs.h"
#include "Luau/Error.h"
#include "Luau/FileUtils.h"
#include "Luau/FlagPresets.h"
#include "Luau/Frontend.h"
#include "Luau/LinterConfig.h"
#include "Luau/LuauConfig.h"
#include "Luau/StringUtils.h"
#include "Luau/TimeTrace.h"
#include "Luau/ToString.h"

#include "lua.h"
#include "lualib.h"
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

// The API's internal types have internal linkage. A global type of the same name in an embedder's code, or in a test
// linked with this file, would otherwise break the one-definition rule.
namespace
{

// Why a host's Lua resolver couldn't resolve one require
struct ResolveFailure
{
    Luau::Location location;
    std::string message;
};

// The modules and configs an embedder registered: the only files a checker reads. The require navigator and the config
// reader read through this, so registered files follow the require-by-string rules.
struct RegisteredFiles : VfsFiles
{
    // By normalized absolute path. Ordered, so the paths under a directory are next to each other.
    std::map<std::string, std::string> registered;

    bool isFile(const std::string& path) const override
    {
        return registered.count(normalizePath(path)) > 0;
    }

    bool isDirectory(const std::string& path) const override
    {
        std::string normalized = normalizePath(path);
        std::string prefix = !normalized.empty() && normalized.back() == '/' ? normalized : normalized + "/";
        auto it = registered.lower_bound(prefix);
        return it != registered.end() && it->first.compare(0, prefix.size(), prefix) == 0;
    }

    // The embedder's tree is all there is, so a config at its root applies to every module
    bool reachesRoot() const override
    {
        return true;
    }

    std::optional<std::string> readFile(const std::string& path) const override
    {
        auto it = registered.find(normalizePath(path));
        if (it == registered.end())
            return std::nullopt;
        return it->second;
    }
};

// The last component of `path`: its file or directory name
static std::string_view lastComponent(std::string_view path)
{
    size_t slash = path.find_last_of('/');
    return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

// `directory` with a trailing slash, which the root already has
static std::string withTrailingSlash(const std::string& directory)
{
    return !directory.empty() && directory.back() == '/' ? directory : directory + "/";
}

// A module path's last component that names its directory's config instead of a module: `.config.luau` is the config
// file, so no module is named `.config`
static const char kConfigModuleName[] = ".config";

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

        recordMissing(context, node, resolved, limits);
        return resolved;
    }

    // The registered module a resolver's path names: a module path, which has no extension, or a file's path
    Luau::ModuleName registeredName(const std::string& path) const
    {
        Luau::ModuleName name = moduleNameForPath(path);
        if (hasModuleExtension(name) || !registered)
            return name;

        for (const char* extension : kModuleExtensions)
        {
            if (registered->isFile(name + extension))
                return name + extension;
        }
        return name;
    }

    // A registered module is shown by the path it was registered under, without the extension its language gives it
    std::string getHumanReadableModuleName(const Luau::ModuleName& name) const override
    {
        std::string shown = CliFileResolver::getHumanReadableModuleName(name);
        if (registered && registered->registered.count(name))
            return withoutModuleExtension(shown);
        return shown;
    }

    void recordMissing(
        const Luau::ModuleInfo* context,
        Luau::AstExpr* node,
        const std::optional<Luau::ModuleInfo>& resolved,
        const Luau::TypeCheckLimits& limits
    )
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
        std::optional<std::string> path = resolved ? withoutModuleExtension(resolved->name) : expectedPath(context->name, require, limits);
        entries.push_back({expr->location, std::move(require), std::move(path)});
    }

    // The absolute module path a require names by the require-by-string rules: relative to the requirer, or to an alias
    // from its config. nullopt when it names none.
    std::optional<std::string> expectedPath(
        const Luau::ModuleName& requirer,
        const std::string& require,
        const Luau::TypeCheckLimits& limits
    ) const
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
            const Luau::Config& config = configs->getConfig(requirer, limits);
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
            resolved = Luau::ModuleInfo{registeredName(lua_tostring(L, -2))};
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

} // namespace

struct luwu_Cancellation
{
    std::shared_ptr<Luau::FrontendCancellationToken> token;
};

namespace
{

// The time limit, in seconds, that luwu_analysis_extendtypes gives its checker. It stops configs and type functions that
// loop forever in the sources a script registers.
constexpr double kDefaultLibraryTimeLimit = 10;

// The shorter of the checker's time limit and the one `options` asks for. Either is 0 for none.
static std::optional<double> moduleTimeLimit(double checkerLimit, const luwu_AnalyzeOptions* options)
{
    double asked = options ? options->moduletimelimit : 0;
    bool hasCheckerLimit = checkerLimit > 0;
    bool hasAsked = asked > 0;
    if (hasAsked && hasCheckerLimit)
        return std::min(asked, checkerLimit);
    if (hasAsked)
        return asked;
    if (hasCheckerLimit)
        return checkerLimit;
    return std::nullopt;
}

// Applies a call's time limit and cancellation to the frontend's options while it runs, and restores them after
struct AnalyzeLimits
{
    Luau::Frontend& frontend;
    std::optional<double> moduleTimeLimitSec;
    std::shared_ptr<Luau::FrontendCancellationToken> cancellationToken;

    AnalyzeLimits(Luau::Frontend& frontend, double checkerLimit, const luwu_AnalyzeOptions* options)
        : frontend(frontend)
        , moduleTimeLimitSec(frontend.options.moduleTimeLimitSec)
        , cancellationToken(frontend.options.cancellationToken)
    {
        frontend.options.moduleTimeLimitSec = moduleTimeLimit(checkerLimit, options);
        if (options && options->cancellation)
            frontend.options.cancellationToken = options->cancellation->token;
    }

    ~AnalyzeLimits()
    {
        frontend.options.moduleTimeLimitSec = moduleTimeLimitSec;
        frontend.options.cancellationToken = cancellationToken;
    }
};

static Luau::FValue<bool>* findFlag(const char* name)
{
    for (Luau::FValue<bool>* flag = Luau::FValue<bool>::list; flag; flag = flag->next)
    {
        if (strcmp(flag->name, name) == 0)
            return flag;
    }
    return nullptr;
}

// The fast flags an analysis checks with on top of the process's: a preset's, then single settings
struct AnalysisFlags
{
    Luau::FlagPreset preset = Luau::FlagPreset::Recommended;
    std::map<std::string, bool> settings;

    bool operator==(const AnalysisFlags& other) const
    {
        return preset == other.preset && settings == other.settings;
    }
};

// Whether a fast flag preset names `name`. Only those flags can be set for an analysis: the others are for testing Luau and
// Luwu, and some of them crash the checker or free memory it still uses.
static bool isPresetFlag(const char* name)
{
    size_t count = 0;
    const Luau::FlagPresetEntry* entries = Luau::flagPresetEntries(&count);
    for (size_t i = 0; i < count; ++i)
    {
        if (strcmp(entries[i].name, name) == 0)
            return true;
    }
    return false;
}

// Every fast flag's value at one moment
using FlagValues = std::vector<std::pair<Luau::FValue<bool>*, bool>>;

static FlagValues currentFlagValues()
{
    FlagValues values;
    for (Luau::FValue<bool>* flag = Luau::FValue<bool>::list; flag; flag = flag->next)
        values.push_back({flag, flag->value});
    return values;
}

// Sets an analysis's fast flags while an API call runs, and restores the process's after it
struct FlagOverrides
{
    FlagValues saved;

    explicit FlagOverrides(const AnalysisFlags& flags)
    {
        size_t count = 0;
        const Luau::FlagPresetEntry* entries = Luau::flagPresetEntries(&count);
        for (size_t i = 0; i < count; ++i)
        {
            Luau::FValue<bool>* flag = findFlag(entries[i].name);
            bool inPreset = int(entries[i].preset) <= int(flags.preset);
            if (flag && inPreset)
                set(flag, true);
        }

        for (const auto& [name, value] : flags.settings)
        {
            if (Luau::FValue<bool>* flag = findFlag(name.c_str()))
                set(flag, value);
        }
    }

    explicit FlagOverrides(const FlagValues& values)
    {
        for (const auto& [flag, value] : values)
        {
            if (flag->value != value)
                set(flag, value);
        }
    }

    void set(Luau::FValue<bool>* flag, bool value)
    {
        saved.push_back({flag, flag->value});
        flag->value = value;
    }

    ~FlagOverrides()
    {
        restore();
    }

    void restore()
    {
        for (auto it = saved.rbegin(); it != saved.rend(); ++it)
            it->first->value = it->second;
        saved.clear();
    }
};

} // namespace

struct luwu_Analysis
{
    RegisteredFiles files;
    LuaFileResolver fileResolver;
    CliConfigResolver configResolver{Luau::Mode::Strict};
    Luau::Frontend frontend;

    // Checking the builtin definitions takes most of a checker's startup time. `loadBuiltins` does it on first use, since
    // a state with the `types` library has a checker even if its code never calls it.
    bool builtinsLoaded = false;
    // The fast flags the checker was made with, which the builtins are checked with
    FlagValues builtinFlags = currentFlagValues();

    // Builtin and loaded definitions are frozen at the first check; nothing can be loaded after it.
    bool globalsFrozen = false;

    std::vector<AnalyzeDiagnostic> diagnostics;
    std::string legend;
    std::vector<MissingModule> missingModules;
    std::vector<std::string> modulePaths;

    // The fast flags of the last analysis. Its cached modules were checked with them, and every other call runs with them.
    AnalysisFlags analyzedFlags;

    // The longest one module's check may take, in seconds, or 0 for no limit
    double timeLimit = 0;

    // The modules whose last check passed its time limit. The next analysis checks them again to report the timeout.
    std::unordered_set<Luau::ModuleName> timedOutModules;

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
    }

    // Loads the builtin definitions if they aren't loaded. Call it before reading or adding globals.
    void loadBuiltins()
    {
        if (builtinsLoaded)
            return;
        FlagOverrides flags{builtinFlags};
        Luau::registerBuiltinGlobals(frontend, frontend.globals);
        builtinsLoaded = true;
    }

    static Luau::FrontendOptions frontendOptions()
    {
        Luau::FrontendOptions options;
        options.runLintChecks = true;
        return options;
    }

    // Limits for a check or parse that starts now
    Luau::TypeCheckLimits limitsFromNow() const
    {
        Luau::TypeCheckLimits limits;
        if (timeLimit > 0)
            limits.finishTime = Luau::TimeTrace::getClock() + timeLimit;
        return limits;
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

    int registerDefinitions(const std::string& name, const char* source, size_t length, const luwu_CompileOptions* options)
    {
        int language = options ? options->language : LUA_LANGUAGE_LUWU;
        bool knownLanguage = language == LUA_LANGUAGE_LUWU || language == LUA_LANGUAGE_LUAU || language == LUA_LANGUAGE_LUA;
        if (!knownLanguage)
            return fail(Luau::format("Register the definitions '%s' with a lua_Language, not %d", name.c_str(), language));

        if (globalsFrozen)
            return fail(Luau::format("Register the definitions '%s' before the first analysis; definitions can't change after it", name.c_str()));

        loadBuiltins();
        diagnostics.clear();
        legend.clear();

        std::string text(source, length);
        Luau::LoadDefinitionFileResult result =
            frontend.loadDefinitionFile(
                frontend.globals,
                frontend.globals.globalScope,
                text,
                "@" + name,
                /* captureComments */ false,
                /* typeCheckForAutocomplete */ false,
                Luau::Language(language),
                limitsFromNow()
            );

        for (const Luau::ParseError& error : result.parseResult.errors)
            addFileDiagnostic(name, "SyntaxError", error.getMessage(), error.getLocation());

        if (result.module)
        {
            for (const Luau::TypeError& error : result.module->errors)
                addFileDiagnostic(name, "TypeError", Luau::toString(error, Luau::TypeErrorToStringOptions{&fileResolver}), error.location);
        }

        if (result.module && result.module->timeout)
            return fail(Luau::format("The definitions '%s' didn't load in %g seconds", name.c_str(), timeLimit));
        if (!result.success)
            return fail(Luau::format("The definitions '%s' have errors and didn't load", name.c_str()));
        return 0;
    }

    void freezeGlobals()
    {
        if (globalsFrozen)
            return;
        loadBuiltins();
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
        else
        {
            addFileDiagnostic(name, "ReadError", "No module is registered at this path");
        }

        for (const auto& [path, message] : configResolver.configErrors)
            addFileDiagnostic(path, "ConfigError", message);
        configResolver.configErrors.clear();

        legend = Luau::mismatchNotationLegend(notationUsed, Luau::Helpifier{});
    }

    // Checks the module `path` names and every module it requires, replacing the diagnostics with the module's
    int analyzeModule(const std::string& path, const luwu_AnalyzeOptions* options)
    {
        freezeGlobals();
        diagnostics.clear();
        legend.clear();
        missingModules.clear();

        Luau::ModuleName name = moduleNameOf(path);
        recheckForFlags(options);
        FlagOverrides flags{analyzedFlags};
        AnalyzeLimits limits{frontend, timeLimit, options};
        for (const Luau::ModuleName& module : timedOutModules)
            frontend.markDirty(module);
        timedOutModules.clear();

        std::vector<Luau::ModuleName> checked;
        try
        {
            frontend.queueModuleCheck(name);
            checked = frontend.checkQueuedModules();
        }
        catch (const Luau::InternalCompilerError& error)
        {
            addInternalError(name, error);
            return 0;
        }

        bool cancelled = options && options->cancellation && options->cancellation->token->requested();
        if (cancelled)
        {
            // A cancelled check leaves its modules unchecked, so the next analysis checks them again
            for (const Luau::ModuleName& module : checked)
                frontend.markDirty(module);
            return fail("The analysis was cancelled");
        }

        collectDiagnostics(name);
        addTimeouts(checked);
        collectMissingModules(name);
        return 0;
    }

    // Modules checked with other fast flag settings are stale: everything is checked again when the settings change
    void recheckForFlags(const luwu_AnalyzeOptions* options)
    {
        AnalysisFlags flags;
        const char* preset = options ? options->fflagpreset : nullptr;
        if (preset && !Luau::flagPresetFromName(preset, flags.preset))
            throw std::runtime_error(Luau::format("Unknown fast flag preset '%s'", preset));

        for (size_t i = 0; options && i < options->fflagcount; ++i)
        {
            const luwu_FlagSetting& setting = options->fflags[i];
            if (!findFlag(setting.name))
                throw std::runtime_error(Luau::format("Unknown fast flag '%s'", setting.name));
            if (!isPresetFlag(setting.name))
                throw std::runtime_error(Luau::format("Fast flag '%s' isn't in a fast flag preset, so an analysis can't set it", setting.name));
            flags.settings[setting.name] = setting.value != 0;
        }
        if (flags == analyzedFlags)
            return;

        analyzedFlags = std::move(flags);
        std::vector<Luau::ModuleName> modules;
        for (const auto& [module, node] : frontend.sourceNodes)
            modules.push_back(module);
        for (const Luau::ModuleName& module : modules)
            frontend.markDirty(module);
    }

    // An error on each checked module that ran out of time, whose other errors may be incomplete
    void addTimeouts(const std::vector<Luau::ModuleName>& checked)
    {
        double seconds = frontend.options.moduleTimeLimitSec.value_or(0);
        for (const Luau::ModuleName& module : checked)
        {
            Luau::ModulePtr result = frontend.moduleResolver.getModule(module);
            if (!result || !result->timeout)
                continue;

            timedOutModules.insert(module);
            AnalyzeDiagnostic diagnostic;
            diagnostic.moduleName = fileResolver.getHumanReadableModuleName(module);
            diagnostic.severity = DiagnosticSeverity::Error;
            diagnostic.kind = "TimeLimit";
            diagnostic.message =
                Luau::format("Checking this module took longer than %g seconds, so its errors may be incomplete", seconds);
            diagnostics.push_back(std::move(diagnostic));
        }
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

    void registerFile(const std::string& name, const char* source, size_t length)
    {
        if (source)
            files.registered[name] = std::string(source, length);
        else
            files.registered.erase(name);
    }

    int registerModule(const std::string& path, const char* source, size_t length, const luwu_ModuleOptions* options)
    {
        if (hasModuleExtension(path))
            return fail(Luau::format("Register '%s' by its module path, without the extension: its options give its language", path.c_str()));

        std::string modulePath = fileResolver.moduleNameForPath(path);
        std::optional<std::string> directory = getParentPath(modulePath);
        bool namesConfig = directory && lastComponent(modulePath) == kConfigModuleName;
        int config = options ? options->config : LUWU_CONFIG_NONE;
        // The root has no parent directory and names no config. registerConfig refuses it and names the root as the directory.
        if (namesConfig || config != LUWU_CONFIG_NONE)
            return registerConfig(path, directory.value_or(modulePath), namesConfig, source, length, config);

        int language = options && options->compile ? options->compile->language : LUA_LANGUAGE_LUWU;
        bool knownLanguage = language == LUA_LANGUAGE_LUWU || language == LUA_LANGUAGE_LUAU || language == LUA_LANGUAGE_LUA;
        if (!knownLanguage)
            return fail(Luau::format("Register '%s' with a lua_Language, not %d", path.c_str(), language));

        missingModules.clear();

        // A module has one file: registering it again replaces the one registered before, whatever its language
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
            const Luau::TypeCheckLimits limits = limitsFromNow();
            frontend.parse(*registeredName, limits);
            traceDocRequires(*registeredName, limits);
            addMissingModules(*registeredName);
        }
        return 0;
    }

    // Luwu doc references: resolves the requires in `name`'s doc comments (`[require("./x").y]`, `[x = require("./x")]`)
    // like its code's, so the ones no registered module answers are missing modules too. Parsing doesn't trace them: a
    // doc comment's require isn't a dependency of the module.
    void traceDocRequires(const Luau::ModuleName& name, const Luau::TypeCheckLimits& limits)
    {
        const Luau::SourceModule* source = frontend.getSourceModule(name);
        if (!source)
            return;

        Luau::ModuleInfo context{name};
        for (const Luau::DocComment& comment : source->docComments)
        {
            for (const Luau::DocRef& ref : comment.refs)
                traceDocRequire(context, ref.expr, limits);
            for (const Luau::DocBinding& binding : comment.bindings)
                traceDocRequire(context, binding.value, limits);
        }
    }

    // The require at the root of a doc comment's expression (`require("./x")` in `require("./x").a.b`), if it has one
    void traceDocRequire(const Luau::ModuleInfo& context, Luau::AstExpr* expr, const Luau::TypeCheckLimits& limits)
    {
        while (Luau::AstExprIndexName* index = expr ? expr->as<Luau::AstExprIndexName>() : nullptr)
            expr = index->expr;

        Luau::AstExprCall* call = expr ? expr->as<Luau::AstExprCall>() : nullptr;
        if (!call || call->args.size != 1)
            return;
        fileResolver.resolveModule(&context, call->args.data[0], limits);
    }

    // Marks `name` and its dependents for checking again, and drops what its requires found last time
    void forgetModule(const Luau::ModuleName& name)
    {
        frontend.markDirty(name);
        fileResolver.missing.erase(name);
        fileResolver.failures.erase(name);
    }

    // A different resolver resolves every module's requires differently, so every module is traced and checked again
    void setResolver(lua_State* L, int ref)
    {
        fileResolver.L = L;
        fileResolver.ref = ref;
        retraceEverything();
    }

    // Requires and configs stop at `path` (absolute or relative to the current directory), or with NULL, at the root
    void setRequireTop(const char* path)
    {
        if (path)
            files.top = fileResolver.moduleNameForPath(path);
        else
            files.top.reset();
        configResolver.configCache.clear();
        configResolver.languageConfigCache.clear();
        retraceEverything();
    }

    // Drops what every module's requires found and marks every module for checking again
    void retraceEverything()
    {
        fileResolver.failures.clear();
        fileResolver.missing.clear();

        std::vector<Luau::ModuleName> modules;
        for (const auto& [name, node] : frontend.sourceNodes)
            modules.push_back(name);
        for (const Luau::ModuleName& name : modules)
            frontend.markDirty(name);
    }

    // Whether a registered module answers a require of the module path `name`: a module there, or a folder's `init`
    bool answersModulePath(const std::string& name) const
    {
        for (const char* extension : kModuleExtensions)
        {
            if (files.isFile(name + extension) || files.isFile(name + "/init" + extension))
                return true;
        }
        return false;
    }

    // The registered module at the module path `path`, which has no extension
    Luau::ModuleName moduleNameOf(const std::string& path) const
    {
        if (hasModuleExtension(path))
            throw std::runtime_error(Luau::format("Name the module '%s' by its module path, without the extension", path.c_str()));

        Luau::ModuleName name = fileResolver.moduleNameForPath(path);
        for (const char* extension : kModuleExtensions)
        {
            if (files.isFile(name + extension))
                return name + extension;
        }
        return name;
    }

    // Registers the config of `directory`, which the module path `path` (`directory/.config`) names
    int registerConfig(const std::string& path, const std::string& directory, bool namesConfig, const char* source, size_t length, int format)
    {
        if (!namesConfig)
            return fail(Luau::format("Register a config at '%s.config', not '%s'", withTrailingSlash(directory).c_str(), path.c_str()));

        // A NULL source removes the config, whichever syntax it had
        std::string luaurc = joinPaths(directory, Luau::kConfigName);
        std::string luauConfig = joinPaths(directory, Luau::kLuauConfigName);
        if (!source)
        {
            files.registered.erase(luaurc);
            files.registered.erase(luauConfig);
        }
        else if (format == LUWU_CONFIG_LUAURC)
        {
            files.registered.erase(luauConfig);
            registerFile(luaurc, source, length);
        }
        else if (format == LUWU_CONFIG_LUAU)
        {
            files.registered.erase(luaurc);
            registerFile(luauConfig, source, length);
        }
        else
        {
            return fail(Luau::format("Register '%s' with the `config` option saying its syntax: a .luaurc's or a .config.luau's", path.c_str()));
        }

        missingModules.clear();

        // The config applies to every module under its directory, and the config reader caches what it read
        configResolver.configCache.clear();
        configResolver.languageConfigCache.clear();

        std::string prefix = withTrailingSlash(directory);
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
        return std::runtime_error(Luau::format("No module is registered at '%s'", shown.c_str()));
    }

    // The module paths of the registered modules and configs, sorted
    void listModules()
    {
        modulePaths.clear();
        for (const auto& [name, source] : files.registered)
        {
            std::optional<std::string> directory = getParentPath(name);
            std::string_view filename = lastComponent(name);
            bool config = directory && (filename == Luau::kConfigName || filename == Luau::kLuauConfigName);
            std::string modulePath = config ? joinPaths(*directory, kConfigModuleName) : withoutModuleExtension(name);
            modulePaths.push_back(fileResolver.CliFileResolver::getHumanReadableModuleName(modulePath));
        }
        std::sort(modulePaths.begin(), modulePaths.end());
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
            AnalyzeLimits limits{frontend, timeLimit, nullptr};
            frontend.markDirty(name);
            Luau::CheckResult result = frontend.check(name);
            timedOutModules.insert(result.timeoutHits.begin(), result.timeoutHits.end());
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
static int guardedWithoutFlags(luwu_Analysis* analysis, F&& call)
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

// Runs one API call with the fast flags of the checker's last analysis
template<typename F>
static int guarded(luwu_Analysis* analysis, F&& call)
{
    return guardedWithoutFlags(
        analysis,
        [&]
        {
            FlagOverrides flags{analysis->analyzedFlags};
            return call();
        }
    );
}

luwu_Analysis* luwu_analysis_new()
{
    if (!FFlag::DebugLuwuRuntimeAnalysis)
        return nullptr;

    try
    {
        FlagOverrides flags{AnalysisFlags{}};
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

void luwu_analysis_settimelimit(luwu_Analysis* analysis, double seconds)
{
    analysis->timeLimit = seconds;
}

int luwu_analysis_registerdefinitions(
    luwu_Analysis* analysis,
    const char* name,
    const char* source,
    size_t length,
    const luwu_CompileOptions* options
)
{
    return guarded(
        analysis,
        [&]
        {
            return analysis->registerDefinitions(name, source, length, options);
        }
    );
}

void luwu_analysis_setresolver(luwu_Analysis* analysis, lua_State* L, int ref)
{
    guarded(
        analysis,
        [&]
        {
            analysis->setResolver(L, ref);
            return 0;
        }
    );
}

void luwu_analysis_setrequiretop(luwu_Analysis* analysis, const char* path)
{
    guarded(
        analysis,
        [&]
        {
            analysis->setRequireTop(path);
            return 0;
        }
    );
}

int luwu_analysis_registermodule(
    luwu_Analysis* analysis,
    const char* path,
    const char* source,
    size_t length,
    const luwu_ModuleOptions* options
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

int luwu_analysis_analyzemodule(luwu_Analysis* analysis, const char* path, const luwu_AnalyzeOptions* options)
{
    // The analysis sets the fast flags its options ask for
    return guardedWithoutFlags(
        analysis,
        [&]
        {
            return analysis->analyzeModule(path, options);
        }
    );
}

size_t luwu_analysis_modulecount(luwu_Analysis* analysis)
{
    guarded(
        analysis,
        [&]
        {
            analysis->listModules();
            return 0;
        }
    );
    return analysis->modulePaths.size();
}

const char* luwu_analysis_getmodule(luwu_Analysis* analysis, size_t index)
{
    if (index >= analysis->modulePaths.size())
        return nullptr;
    return analysis->modulePaths[index].c_str();
}

luwu_Cancellation* luwu_analysis_newcancellation()
{
    try
    {
        return new luwu_Cancellation{std::make_shared<Luau::FrontendCancellationToken>()};
    }
    catch (...)
    {
        return nullptr;
    }
}

void luwu_analysis_cancel(luwu_Cancellation* cancellation)
{
    cancellation->token->cancel();
}

void luwu_analysis_freecancellation(luwu_Cancellation* cancellation)
{
    delete cancellation;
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

/*
** Luwu runtime types library: `types.register`, `types.analyze` and the queries, over a checker the Lua state owns
*/

static luwu_Analysis* typesAnalysis(lua_State* L)
{
    return *static_cast<luwu_Analysis**>(lua_touserdata(L, lua_upvalueindex(1)));
}

// Raises the checker's last error as the error of the library function `name`
[[noreturn]] static void raiseLastError(lua_State* L, const char* name)
{
    const char* error = luwu_analysis_lasterror(typesAnalysis(L));
    luaL_error(L, "types.%s: %s", name, error ? error : "failed");
    LUAU_UNREACHABLE();
}

// Pushes a one-based position as `line` and `column` fields, and the end as `endline` and `endcolumn`
static void setLocationFields(lua_State* L, const Luau::Location& location)
{
    lua_pushinteger(L, int(location.begin.line) + 1);
    lua_setfield(L, -2, "line");
    lua_pushinteger(L, int(location.begin.column) + 1);
    lua_setfield(L, -2, "column");
    lua_pushinteger(L, int(location.end.line) + 1);
    lua_setfield(L, -2, "endline");
    lua_pushinteger(L, int(location.end.column) + 1);
    lua_setfield(L, -2, "endcolumn");
}

static void setStringField(lua_State* L, const char* field, const std::string& value)
{
    lua_pushlstring(L, value.data(), value.size());
    lua_setfield(L, -2, field);
}

// Pushes `diagnostic` as a SyntaxError, TypeError or Lint table, with an empty `notes` list
static void pushDiagnostic(lua_State* L, const AnalyzeDiagnostic& diagnostic)
{
    bool syntax = diagnostic.kind == "SyntaxError" || diagnostic.kind == "DocSyntaxError";
    bool lint = Luau::LintWarning::parseName(diagnostic.kind.c_str()) != Luau::LintWarning::Code_Unknown;

    lua_createtable(L, 0, 10);
    if (syntax)
    {
        setStringField(L, "kind", "SyntaxError");
    }
    else if (lint)
    {
        setStringField(L, "kind", "Lint");
        setStringField(L, "name", diagnostic.kind);
        setStringField(L, "severity", diagnostic.severity == DiagnosticSeverity::Error ? "error" : "warning");
    }
    else
    {
        setStringField(L, "kind", "TypeError");
        setStringField(L, "code", diagnostic.kind);
    }
    setStringField(L, "module", diagnostic.moduleName);
    setStringField(L, "message", diagnostic.message);
    setLocationFields(L, diagnostic.location);
    lua_newtable(L);
    lua_setfield(L, -2, "notes");
}

// Pushes the diagnostics as a list, each note in the `notes` of the diagnostic before it. Returns whether any is an error.
static bool pushDiagnostics(lua_State* L, const std::vector<AnalyzeDiagnostic>& diagnostics)
{
    bool hasErrors = false;
    int count = 0;
    lua_createtable(L, int(diagnostics.size()), 0);
    for (const AnalyzeDiagnostic& diagnostic : diagnostics)
    {
        if (diagnostic.severity == DiagnosticSeverity::Note && count > 0)
        {
            lua_rawgeti(L, -1, count);
            lua_getfield(L, -1, "notes");
            lua_createtable(L, 0, 6);
            setStringField(L, "module", diagnostic.moduleName);
            setStringField(L, "message", diagnostic.message);
            setLocationFields(L, diagnostic.location);
            lua_rawseti(L, -2, lua_objlen(L, -2) + 1);
            lua_pop(L, 2);
            continue;
        }

        hasErrors = hasErrors || diagnostic.severity == DiagnosticSeverity::Error;
        pushDiagnostic(L, diagnostic);
        lua_rawseti(L, -2, ++count);
    }
    return hasErrors;
}

// Returns `(success, diagnostics)`: success is false when any diagnostic is an error, and the list is nil when empty
static int returnDiagnostics(lua_State* L, const std::vector<AnalyzeDiagnostic>& diagnostics)
{
    bool hasErrors = pushDiagnostics(L, diagnostics);
    if (diagnostics.empty())
    {
        lua_pop(L, 1);
        lua_pushnil(L);
    }
    lua_pushboolean(L, !hasErrors);
    lua_insert(L, -2);
    return 2;
}

// A copy of a string field of the record at the top of the stack, or nullopt when it's nil. The record's next read can
// run its __index and free the string, so it's copied before the pop.
static std::optional<std::string> recordString(lua_State* L, int index, const char* field)
{
    lua_getfield(L, -1, field);
    std::optional<std::string> value;
    size_t length = 0;
    if (lua_type(L, -1) == LUA_TSTRING)
        value.emplace(lua_tolstring(L, -1, &length), length);
    else if (!lua_isnil(L, -1))
        luaL_error(L, "types.register: expected record %d's %s to be a string", index, field);
    lua_pop(L, 1);
    return value;
}

// The `lua_Language` the record at the top of the stack names in `language`, Luwu by default
static int recordLanguage(lua_State* L, int index)
{
    std::string language = recordString(L, index, "language").value_or("luwu");
    if (language == "luwu")
        return LUA_LANGUAGE_LUWU;
    if (language == "luau")
        return LUA_LANGUAGE_LUAU;
    if (language == "lua")
        return LUA_LANGUAGE_LUA;
    luaL_error(L, "types.register: expected record %d's language to be \"luwu\", \"luau\" or \"lua\"", index);
    LUAU_UNREACHABLE();
}

// The luwu_ConfigFormat the Config record at the top of the stack names in `schema`
static int recordSchema(lua_State* L, int index)
{
    std::string schema = recordString(L, index, "schema").value_or("");
    if (schema == Luau::kConfigName)
        return LUWU_CONFIG_LUAURC;
    if (schema == Luau::kLuauConfigName)
        return LUWU_CONFIG_LUAU;
    luaL_error(L, "types.register: expected record %d's schema to be \".luaurc\" or \".config.luau\"", index);
    LUAU_UNREACHABLE();
}

namespace
{

// The kinds of records `types.register` takes, in the order it registers them: definitions before the configs, and
// configs before the modules whose requires they resolve
enum class RecordKind
{
    Definitions,
    Config,
    Module,
};

} // namespace

static RecordKind recordKind(lua_State* L, int index)
{
    std::string kind = recordString(L, index, "kind").value_or("");
    if (kind == "Definitions")
        return RecordKind::Definitions;
    if (kind == "Config")
        return RecordKind::Config;
    if (kind == "Module")
        return RecordKind::Module;
    luaL_error(L, "types.register: expected record %d's kind to be \"Module\", \"Config\" or \"Definitions\"", index);
    LUAU_UNREACHABLE();
}

// Registers the record at the top of the stack, `index` in the list
static void registerRecord(lua_State* L, luwu_Analysis* analysis, int index, RecordKind kind)
{
    std::optional<std::string> source = recordString(L, index, "src");
    const char* sourceText = source ? source->data() : nullptr;
    size_t length = source ? source->size() : 0;

    // The checker reads only `language`, whose zero is LUA_LANGUAGE_LUWU
    luwu_CompileOptions compile = {};
    if (kind != RecordKind::Config)
        compile.language = recordLanguage(L, index);

    if (kind == RecordKind::Definitions)
    {
        std::optional<std::string> name = recordString(L, index, "namespace");
        if (!name)
            luaL_error(L, "types.register: expected record %d's namespace to be a string", index);
        if (!source)
            luaL_error(L, "types.register: expected record %d's src to be a string", index);
        if (luwu_analysis_registerdefinitions(analysis, name->c_str(), sourceText, length, &compile) != 0)
        {
            std::string first = analysis->diagnostics.empty() ? "" : ": " + analysis->diagnostics[0].message;
            luaL_error(L, "types.register: %s%s", luwu_analysis_lasterror(analysis), first.c_str());
        }
        return;
    }

    std::optional<std::string> path = recordString(L, index, "path");
    if (!path)
        luaL_error(L, "types.register: expected record %d's path to be a string", index);

    luwu_ModuleOptions options{&compile, kind == RecordKind::Config ? recordSchema(L, index) : LUWU_CONFIG_NONE};
    if (luwu_analysis_registermodule(analysis, path->c_str(), sourceText, length, &options) != 0)
        raiseLastError(L, "register");
}

// `types.register(records)`: registers each Module, Config and Definitions record, then gives the module paths the
// registered modules require that nothing registers, or nil when there are none
static int typesRegister(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    luwu_Analysis* analysis = typesAnalysis(L);
    int count = lua_objlen(L, 1);

    std::vector<std::string> needed;
    for (RecordKind pass : {RecordKind::Definitions, RecordKind::Config, RecordKind::Module})
    {
        for (int index = 1; index <= count; ++index)
        {
            lua_rawgeti(L, 1, index);
            if (!lua_istable(L, -1))
                luaL_error(L, "types.register: expected record %d to be a table", index);

            if (recordKind(L, index) == pass)
            {
                registerRecord(L, analysis, index, pass);
                for (const MissingModule& module : analysis->missingModules)
                {
                    if (module.path)
                        needed.push_back(*module.path);
                }
            }
            lua_pop(L, 1);
        }
    }

    // A module required by one record and registered by a later one isn't needed
    std::vector<std::string> remaining;
    std::unordered_set<std::string> seen;
    for (const std::string& path : needed)
    {
        std::string name = analysis->fileResolver.moduleNameForPath(path);
        if (!analysis->answersModulePath(name) && seen.insert(name).second)
            remaining.push_back(path);
    }
    if (remaining.empty())
        return 0;

    lua_createtable(L, int(remaining.size()), 0);
    for (size_t i = 0; i < remaining.size(); ++i)
    {
        lua_pushlstring(L, remaining[i].data(), remaining[i].size());
        lua_rawseti(L, -2, int(i) + 1);
    }
    return 1;
}

// The `fflags` map of the options table at index 2, as names and settings
static void readFlagSettings(lua_State* L, std::vector<std::string>& names, std::vector<luwu_FlagSetting>& settings)
{
    lua_getfield(L, 2, "fflags");
    if (lua_isnil(L, -1))
    {
        lua_pop(L, 1);
        return;
    }
    if (!lua_istable(L, -1))
        luaL_error(L, "types.analyze: expected options.fflags to be a table of flag names and booleans");

    lua_pushnil(L);
    while (lua_next(L, -2) != 0)
    {
        if (lua_type(L, -2) != LUA_TSTRING || lua_type(L, -1) != LUA_TBOOLEAN)
            luaL_error(L, "types.analyze: expected options.fflags to be a table of flag names and booleans");
        names.push_back(lua_tostring(L, -2));
        settings.push_back({nullptr, lua_toboolean(L, -1)});
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
}

// `types.analyze(path, options)`: checks the module at `path` against the registered modules, giving
// `(success, diagnostics)`
static int typesAnalyze(lua_State* L)
{
    const char* path = luaL_checkstring(L, 1);
    luwu_AnalyzeOptions options{0, nullptr, nullptr, 0, nullptr};
    std::string preset;
    std::vector<std::string> flagNames;
    std::vector<luwu_FlagSetting> flags;
    if (!lua_isnoneornil(L, 2))
    {
        luaL_checktype(L, 2, LUA_TTABLE);
        lua_getfield(L, 2, "moduletimelimit");
        options.moduletimelimit = luaL_optnumber(L, -1, 0);
        lua_pop(L, 1);
        lua_getfield(L, 2, "fflagpreset");
        if (!lua_isnil(L, -1) && lua_type(L, -1) != LUA_TSTRING)
            luaL_error(L, "types.analyze: expected options.fflagpreset to be a preset's name");
        if (!lua_isnil(L, -1))
            preset = lua_tostring(L, -1);
        lua_pop(L, 1);
        readFlagSettings(L, flagNames, flags);
    }
    for (size_t i = 0; i < flags.size(); ++i)
        flags[i].name = flagNames[i].c_str();
    options.fflags = flags.data();
    options.fflagcount = flags.size();
    options.fflagpreset = preset.empty() ? nullptr : preset.c_str();

    luwu_Analysis* analysis = typesAnalysis(L);
    if (luwu_analysis_analyzemodule(analysis, path, &options) != 0)
        raiseLastError(L, "analyze");
    return returnDiagnostics(L, analysis->diagnostics);
}

// The one-based line or column argument at `arg`, made zero-based
static int checkPositionPart(lua_State* L, int arg, const char* problem)
{
    int value = luaL_checkinteger(L, arg);
    if (value < 1)
        luaL_argerrorL(L, arg, problem);
    return value - 1;
}

// `types.at(path, line, column)`: the type at a one-based position as text, or nil
static int typesAt(lua_State* L)
{
    const char* path = luaL_checkstring(L, 1);
    int line = checkPositionPart(L, 2, "lines start at 1");
    int column = checkPositionPart(L, 3, "columns start at 1");

    luwu_Analysis* analysis = typesAnalysis(L);
    const char* type = luwu_analysis_typeat(analysis, path, line, column);
    if (!type && luwu_analysis_lasterror(analysis))
        raiseLastError(L, "at");
    if (!type)
        return 0;
    lua_pushstring(L, type);
    return 1;
}

static const char* completionKindName(luwu_CompletionKind kind)
{
    switch (kind)
    {
    case LUWU_COMPLETION_PROPERTY:
        return "property";
    case LUWU_COMPLETION_BINDING:
        return "binding";
    case LUWU_COMPLETION_KEYWORD:
        return "keyword";
    case LUWU_COMPLETION_STRING:
        return "string";
    case LUWU_COMPLETION_TYPE:
        return "type";
    case LUWU_COMPLETION_MODULE:
        return "module";
    case LUWU_COMPLETION_GENERATEDFUNCTION:
        return "generatedfunction";
    case LUWU_COMPLETION_REQUIREPATH:
        return "requirepath";
    case LUWU_COMPLETION_HOTCOMMENT:
        return "hotcomment";
    }
    return "property";
}

static const char* completionMatchName(luwu_CompletionMatch match)
{
    switch (match)
    {
    case LUWU_COMPLETION_ANYTYPE:
        return "anytype";
    case LUWU_COMPLETION_EXPECTEDTYPE:
        return "expectedtype";
    case LUWU_COMPLETION_EXPECTEDCALL:
        return "expectedcall";
    }
    return "anytype";
}

// `types.completions(path, line, column)`: what can be written at a one-based position
static int typesCompletions(lua_State* L)
{
    const char* path = luaL_checkstring(L, 1);
    int line = checkPositionPart(L, 2, "lines start at 1");
    int column = checkPositionPart(L, 3, "columns start at 1");

    luwu_Analysis* analysis = typesAnalysis(L);
    if (luwu_analysis_completemodule(analysis, path, line, column) != 0)
        raiseLastError(L, "completions");

    lua_createtable(L, int(analysis->completions.size()), 0);
    for (size_t i = 0; i < analysis->completions.size(); ++i)
    {
        const Completion& completion = analysis->completions[i];
        lua_createtable(L, 0, 6);
        setStringField(L, "label", completion.label);
        setStringField(L, "kind", completionKindName(completion.kind));
        setStringField(L, "match", completionMatchName(completion.match));
        lua_pushboolean(L, completion.deprecated);
        lua_setfield(L, -2, "deprecated");
        if (completion.type)
            setStringField(L, "type", *completion.type);
        if (completion.insertText)
            setStringField(L, "inserttext", *completion.insertText);
        lua_rawseti(L, -2, int(i) + 1);
    }
    return 1;
}

// `types.modules()`: the module paths of the registered modules and configs, sorted
static int typesModules(lua_State* L)
{
    luwu_Analysis* analysis = typesAnalysis(L);
    size_t count = luwu_analysis_modulecount(analysis);
    lua_createtable(L, int(count), 0);
    for (size_t i = 0; i < count; ++i)
    {
        lua_pushstring(L, luwu_analysis_getmodule(analysis, i));
        lua_rawseti(L, -2, int(i) + 1);
    }
    return 1;
}

static void freeTypesAnalysis(lua_State*, void* data)
{
    luwu_analysis_free(*static_cast<luwu_Analysis**>(data));
}

luwu_Analysis* luwu_analysis_extendtypes(lua_State* L)
{
    if (!FFlag::DebugLuwuRuntimeAnalysis)
        return nullptr;

    lua_getglobal(L, LUA_TYPESLIBNAME);
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        return nullptr;
    }

    luwu_Analysis* analysis = luwu_analysis_new();
    if (!analysis)
    {
        lua_pop(L, 1);
        return nullptr;
    }

    analysis->timeLimit = kDefaultLibraryTimeLimit;

    // The state owns the checker: the functions hold it as an upvalue, and it's freed with them
    luwu_Analysis** slot = static_cast<luwu_Analysis**>(lua_newuserdatadtor(L, sizeof(luwu_Analysis*), freeTypesAnalysis));
    *slot = analysis;

    const luaL_Reg functions[] = {
        {"register", typesRegister},
        {"analyze", typesAnalyze},
        {"at", typesAt},
        {"completions", typesCompletions},
        {"modules", typesModules},
    };

    lua_setreadonly(L, -2, false);
    for (const luaL_Reg& function : functions)
    {
        lua_pushvalue(L, -1);
        lua_pushcclosure(L, function.func, function.name, 1);
        lua_setfield(L, -3, function.name);
    }
    lua_setreadonly(L, -2, true);
    lua_pop(L, 2);
    return analysis;
}
