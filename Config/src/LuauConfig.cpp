// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/LuauConfig.h"

#include "Luau/Compiler.h"
#include "Luau/Config.h"

#include "lua.h"
#include "lualib.h"

#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#define RETURN_WITH_ERROR(msg) \
    do \
    { \
        if (error) \
            *error = msg; \
        return std::nullopt; \
    } while (false)

namespace Luau
{

struct ThreadPopper
{
    explicit ThreadPopper(lua_State* L)
        : L(L)
    {
        LUAU_ASSERT(L);
    }

    ThreadPopper(const ThreadPopper&) = delete;
    ThreadPopper& operator=(const ThreadPopper&) = delete;

    ~ThreadPopper()
    {
        lua_pop(L, 1);
    }

    lua_State* L = nullptr;
};

// Luwu: the deepest a configuration's tables may nest. A table that holds itself nests forever.
constexpr int kMaxConfigTableDepth = 100;

// The stack slots serializeTable uses for one table: the table, a key, and a value
constexpr int kStackSlotsPerConfigTable = 3;

// Luwu: how much of a configuration's table is left to copy. The copy repeats every table and string that the script uses
// in several places. A small script can return a table whose copy is huge.
struct ConfigCopyBudget
{
    size_t bytes;

    bool spend(size_t size)
    {
        if (size > bytes)
            return false;
        bytes -= size;
        return true;
    }
};

// The memory one slot of a ConfigTable takes
constexpr size_t kConfigSlotSize = sizeof(ConfigTableKey) + sizeof(ConfigValue);

// A ConfigTable starts with 16 slots and doubles them when three quarters are full. It holds the old and the new slots
// while it grows. That's at most 4 slots for each entry.
constexpr size_t kMinConfigTableSize = 16 * kConfigSlotSize;
constexpr size_t kMaxConfigEntrySize = 4 * kConfigSlotSize;

// The length of the string at `index`, or 0 for any other value
static size_t stringSize(lua_State* L, int index)
{
    return lua_type(L, index) == LUA_TSTRING ? size_t(lua_objlen(L, index)) : 0;
}

static std::optional<ConfigTable> serializeTable(lua_State* L, std::string* error, ConfigCopyBudget& budget, int depth = 1)
{
    ThreadPopper popper(L); // Remove table from stack after processing
    ConfigTable table;

    if (depth > kMaxConfigTableDepth)
        RETURN_WITH_ERROR("configuration tables can't nest more than " + std::to_string(kMaxConfigTableDepth) + " levels deep");

    if (!budget.spend(kMinConfigTableSize))
        RETURN_WITH_ERROR("configuration table is too large");

    lua_pushnil(L);
    while (lua_next(L, -2) != 0)
    {
        ThreadPopper popper(L); // Remove value from stack after processing

        size_t entrySize = kMaxConfigEntrySize + stringSize(L, -2) + stringSize(L, -1);
        if (!budget.spend(entrySize))
            RETURN_WITH_ERROR("configuration table is too large");

        // Process key
        ConfigTableKey key;
        switch (lua_type(L, -2))
        {
        case LUA_TNUMBER:
            key = lua_tonumber(L, -2);
            break;
        case LUA_TSTRING:
            key = std::string{lua_tostring(L, -2)};
            break;
        default:
            RETURN_WITH_ERROR("configuration table keys must be strings or numbers");
        }

        // Luwu: ConfigTable marks its unused slots with the empty string, so it can't store that key
        if (key == ConfigTableKey{})
            continue;

        // Process value
        switch (lua_type(L, -1))
        {
        case LUA_TNUMBER:
            table[key] = lua_tonumber(L, -1);
            break;
        case LUA_TSTRING:
            table[key] = std::string{lua_tostring(L, -1)};
            break;
        case LUA_TBOOLEAN:
            table[key] = static_cast<bool>(lua_toboolean(L, -1));
            break;
        case LUA_TTABLE:
        {
            lua_pushvalue(L, -1); // Copy table for recursive call
            if (std::optional<ConfigTable> nested = serializeTable(L, error, budget, depth + 1))
                table[key] = std::move(*nested);
            else
                return std::nullopt; // Error already set in recursive call
            break;
        }
        default:
            std::string msg = "configuration value for key \"" + key.toString() + "\" must be a string, number, boolean, or nested table";
            RETURN_WITH_ERROR(std::move(msg));
        }
    }

    return table;
}

static std::optional<std::string> load(lua_State* L, const std::string& source)
{
    std::string bytecode = compile(source);
    if (luau_load(L, "=config", bytecode.data(), bytecode.size(), 0) != 0)
        return lua_tostring(L, -1);

    return std::nullopt;
}

// Luwu: the memory a configuration's Lua state uses, and the most it may use
struct ConfigMemory
{
    size_t limit;
    size_t used = 0;
};

// A lua_Alloc that fails past the limit of the ConfigMemory in `ud`. The configuration then fails with "not enough memory".
static void* configAlloc(void* ud, void* ptr, size_t osize, size_t nsize)
{
    ConfigMemory* memory = static_cast<ConfigMemory*>(ud);
    if (nsize == 0)
    {
        free(ptr);
        memory->used -= osize;
        return nullptr;
    }

    if (nsize > osize && nsize - osize > memory->limit - memory->used)
        return nullptr;

    void* result = realloc(ptr, nsize);
    if (result)
        memory->used = memory->used - osize + nsize;
    return result;
}

static int openSandboxedLibraries(lua_State* L)
{
    luaL_openlibs(L);
    luaL_sandbox(L);
    return 0;
}

// Luwu: gives each coroutine the thread data of the thread that made it. A host's interrupt reads its data from the running
// thread. Upstream leaves a coroutine's thread data null, which the interrupts of luau-analyze and Require dereference.
static void inheritThreadData(lua_State* parent, lua_State* L)
{
    if (parent)
        lua_setthreaddata(L, lua_getthreaddata(parent));
}

// The message of the error on top of the stack
static std::string describeError(lua_State* L)
{
    // Luwu: upstream calls lua_tostring on every error. It returns a null pointer for a table.
    if (lua_type(L, -1) != LUA_TSTRING)
        return "configuration raised an error that isn't a string";
    return lua_tostring(L, -1);
}

std::optional<ConfigTable> extractConfig(const std::string& source, const InterruptCallbacks& callbacks, std::string* error)
{
    // Initialize Luau VM
    ConfigMemory memory{callbacks.memoryLimit};
    std::unique_ptr<lua_State, void (*)(lua_State*)> state{lua_newstate(configAlloc, &memory), lua_close};
    lua_State* L = state.get();
    // Luwu: reserves the stack slots for copying the returned table before the configuration can use up the memory
    bool initialized = L && lua_checkstack(L, (kMaxConfigTableDepth + 1) * kStackSlotsPerConfigTable) &&
                       lua_cpcall(L, openSandboxedLibraries, nullptr) == LUA_OK;
    if (!initialized)
        RETURN_WITH_ERROR("not enough memory to run the configuration");
    lua_callbacks(L)->userthread = inheritThreadData;

    if (std::optional<std::string> loadError = load(L, source))
        RETURN_WITH_ERROR(*loadError);

    // Execute configuration
    if (callbacks.initCallback)
        callbacks.initCallback(L);
    lua_callbacks(L)->interrupt = callbacks.interruptCallback;
    switch (lua_resume(L, nullptr, 0))
    {
    case LUA_OK:
        break;
    case LUA_BREAK: // debugging not supported, at least for now
    case LUA_YIELD:
        RETURN_WITH_ERROR("configuration execution cannot yield");
    default:
        RETURN_WITH_ERROR(describeError(L));
    }

    // Extract returned table
    if (lua_gettop(L) != 1)
        RETURN_WITH_ERROR("configuration must return exactly one value");

    if (lua_type(L, -1) != LUA_TTABLE)
        RETURN_WITH_ERROR("configuration did not return a table");

    ConfigCopyBudget budget{callbacks.memoryLimit};
    return serializeTable(L, error, budget);
}

static std::optional<std::string> createLuauConfigFromLuauTable(
    Config& config,
    const ConfigTable& luauTable,
    std::optional<ConfigOptions::AliasOptions> aliasOptions
)
{
    for (const auto& [k, v] : luauTable)
    {
        const std::string* key = k.get_if<std::string>();
        if (!key)
            return "configuration keys in \"luau\" table must be strings";

        if (*key == "languagemode")
        {
            const std::string* value = v.get_if<std::string>();
            if (!value)
                return "configuration value for key \"languagemode\" must be a string";

            if (std::optional<std::string> errorMessage = parseModeString(config.mode, *value))
                return errorMessage;
        }

        if (*key == "lint")
        {
            const ConfigTable* lint = v.get_if<ConfigTable>();
            if (!lint)
                return "configuration value for key \"lint\" must be a table";

            // Handle wildcard first to ensure overrides work as expected.
            if (const ConfigValue* value = lint->find("*"))
            {
                const bool* enabled = value->get_if<bool>();
                if (!enabled)
                    return "configuration values in \"lint\" table must be booleans";

                if (std::optional<std::string> errorMessage =
                        parseLintRuleString(config.enabledLint, config.fatalLint, "*", *enabled ? "true" : "false"))
                    return errorMessage;
            }

            for (const auto& [k, v] : *lint)
            {
                const std::string* warningName = k.get_if<std::string>();
                if (!warningName)
                    return "configuration keys in \"lint\" table must be strings";

                if (*warningName == "*")
                    continue; // Handled above

                const bool* enabled = v.get_if<bool>();
                if (!enabled)
                    return "configuration values in \"lint\" table must be booleans";

                if (std::optional<std::string> errorMessage =
                        parseLintRuleString(config.enabledLint, config.fatalLint, *warningName, *enabled ? "true" : "false"))
                    return errorMessage;
            }
        }

        if (*key == "linterrors")
        {
            const bool* value = v.get_if<bool>();
            if (!value)
                return "configuration value for key \"linterrors\" must be a boolean";

            config.lintErrors = *value;
        }

        if (*key == "typeerrors")
        {
            const bool* value = v.get_if<bool>();
            if (!value)
                return "configuration value for key \"typeerrors\" must be a boolean";

            config.typeErrors = *value;
        }

        if (*key == "globals")
        {
            const ConfigTable* globalsTable = v.get_if<ConfigTable>();
            if (!globalsTable)
                return "configuration value for key \"globals\" must be an array of strings";

            std::vector<std::string> globals;
            globals.resize(globalsTable->size());

            for (const auto& [k, v] : *globalsTable)
            {
                const double* key = k.get_if<double>();
                if (!key)
                    return "configuration array \"globals\" must only have numeric keys";

                // Luwu: compares before the cast because casting a number outside size_t's range is undefined behavior
                bool inRange = *key >= 1 && *key <= double(globalsTable->size());
                if (!inRange)
                    return "configuration array \"globals\" contains invalid numeric key";
                const size_t index = static_cast<size_t>(*key);

                const std::string* global = v.get_if<std::string>();
                if (!global)
                    return "configuration value in \"globals\" table must be a string";

                LUAU_ASSERT(0 <= index - 1 && index - 1 < globalsTable->size());
                globals[index - 1] = *global;
            }

            config.globals = std::move(globals);
        }

        if (*key == "aliases")
        {
            const ConfigTable* aliases = v.get_if<ConfigTable>();
            if (!aliases)
                return "configuration value for key \"aliases\" must be a table";

            for (const auto& [k, v] : *aliases)
            {
                const std::string* aliasKey = k.get_if<std::string>();
                if (!aliasKey)
                    return "configuration keys in \"aliases\" table must be strings";

                const std::string* aliasValue = v.get_if<std::string>();
                if (!aliasValue)
                    return "configuration values in \"aliases\" table must be strings";

                if (std::optional<std::string> errorMessage = parseAlias(config, *aliasKey, *aliasValue, aliasOptions))
                    return errorMessage;
            }
        }
    }

    return std::nullopt;
}

std::optional<std::string> extractLuauConfig(
    const std::string& source,
    Config& config,
    std::optional<ConfigOptions::AliasOptions> aliasOptions,
    InterruptCallbacks callbacks
)
{
    std::string error;
    std::optional<ConfigTable> configTable = extractConfig(source, callbacks, &error);
    if (!configTable)
        return error;

    if (!configTable->contains("luau"))
        return std::nullopt;

    ConfigTable* luauTable = (*configTable)["luau"].get_if<ConfigTable>();
    if (!luauTable)
        return "configuration value for key \"luau\" must be a table";

    return createLuauConfigFromLuauTable(config, *luauTable, aliasOptions);
}

} // namespace Luau
