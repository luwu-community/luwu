// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Config.h"

#include "Luau/JsoncReader.h"
#include "Luau/StringUtils.h"
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace Luau
{

using Error = std::optional<std::string>;

Config::Config()
{
    enabledLint.setDefaults();
}

Config::Config(const Config& other)
    : mode(other.mode)
    , language(other.language)
    , parseOptions(other.parseOptions)
    , enabledLint(other.enabledLint)
    , fatalLint(other.fatalLint)
    , lintErrors(other.lintErrors)
    , typeErrors(other.typeErrors)
    , globals(other.globals)
{
    for (const auto& [_, aliasInfo] : other.aliases)
    {
        if (aliasInfo.configLocation.empty())
            setAlias(aliasInfo.originalCase, aliasInfo.value);
        else
            setAlias(aliasInfo.originalCase, aliasInfo.value, std::string(aliasInfo.configLocation));
    }
}

Config& Config::operator=(const Config& other)
{
    if (this != &other)
    {
        Config copy(other);
        std::swap(*this, copy);
    }
    return *this;
}

static std::string toLower(const std::string& s)
{
    std::string result = s;
    std::transform(
        result.begin(),
        result.end(),
        result.begin(),
        [](unsigned char c)
        {
            return ('A' <= c && c <= 'Z') ? (c + ('a' - 'A')) : c;
        }
    );
    return result;
}

void Config::setAlias(std::string alias, std::string value)
{
    AliasInfo& info = aliases[toLower(alias)];
    info.value = std::move(value);
    info.originalCase = std::move(alias);
    info.configLocation = {};
}

void Config::setAlias(std::string alias, std::string value, const std::string& configLocation)
{
    std::string lowercasedAlias = toLower(alias);
    setAlias(std::move(alias), std::move(value));

    if (!configLocationCache.contains(configLocation))
        configLocationCache[configLocation] = std::make_unique<std::string>(configLocation);

    aliases[lowercasedAlias].configLocation = *configLocationCache[configLocation];
}

static Error parseBoolean(bool& result, const std::string& value)
{
    if (value == "true")
        result = true;
    else if (value == "false")
        result = false;
    else
        return Error{"Bad setting '" + value + "'.  Valid options are true and false"};

    return std::nullopt;
}

Error parseModeString(Mode& mode, const std::string& modeString, bool compat)
{
    if (modeString == "nocheck")
        mode = Mode::NoCheck;
    else if (modeString == "strict")
        mode = Mode::Strict;
    else if (modeString == "nonstrict")
        mode = Mode::Nonstrict;
    else if (modeString == "noinfer" && compat)
        mode = Mode::NoCheck;
    else
        return Error{"Bad mode \"" + modeString + "\".  Valid options are nocheck, nonstrict, and strict"};

    return std::nullopt;
}

static Error parseLintRuleStringForCode(
    LintOptions& enabledLints,
    LintOptions& fatalLints,
    LintWarning::Code code,
    const std::string& value,
    bool compat
)
{
    // Luwu: a group whose parts don't depend on it being on sets them too (LintWarning::withGroupParts)
    LintMask parts = LintWarning::withGroupParts(LintMask().set(code)).reset(code);
    for (int part = 0; part < LintWarning::Code__Count; ++part)
    {
        if (parts.test(part))
        {
            if (Error error = parseLintRuleStringForCode(enabledLints, fatalLints, LintWarning::Code(part), value, compat))
                return error;
        }
    }

    if (value == "true")
    {
        enabledLints.enableWarning(code);
    }
    else if (value == "false")
    {
        enabledLints.disableWarning(code);
    }
    else if (compat)
    {
        if (value == "enabled")
        {
            enabledLints.enableWarning(code);
            fatalLints.disableWarning(code);
        }
        else if (value == "disabled")
        {
            enabledLints.disableWarning(code);
            fatalLints.disableWarning(code);
        }
        else if (value == "fatal")
        {
            enabledLints.enableWarning(code);
            fatalLints.enableWarning(code);
        }
        else
        {
            return Error{"Bad setting '" + value + "'.  Valid options are enabled, disabled, and fatal"};
        }
    }
    else
    {
        return Error{"Bad setting '" + value + "'.  Valid options are true and false"};
    }

    return std::nullopt;
}

Error parseLintRuleString(LintOptions& enabledLints, LintOptions& fatalLints, const std::string& warningName, const std::string& value, bool compat)
{
    if (warningName == "*")
    {
        for (int code = LintWarning::Code_Unknown; code < LintWarning::Code__Count; ++code)
        {
            if (auto err = parseLintRuleStringForCode(enabledLints, fatalLints, LintWarning::Code(code), value, compat))
                return Error{"In key " + warningName + ": " + *err};
        }
    }
    else
    {
        LintWarning::Code code = LintWarning::parseName(warningName.c_str());

        if (code == LintWarning::Code_Unknown)
            return Error{"Unknown lint " + warningName};

        if (auto err = parseLintRuleStringForCode(enabledLints, fatalLints, code, value, compat))
            return Error{"In key " + warningName + ": " + *err};
    }

    return std::nullopt;
}

bool isValidAlias(const std::string& alias)
{
    if (alias.empty())
        return false;

    bool aliasIsNotAPath = alias != "." && alias != ".." && alias.find_first_of("\\/") == std::string::npos;

    if (!aliasIsNotAPath)
        return false;

    for (size_t i = 0; i < alias.size(); i++)
    {
        char ch = alias[i];
        if (i == 0 && ch == '@')
            continue;

        bool isupper = 'A' <= ch && ch <= 'Z';
        bool islower = 'a' <= ch && ch <= 'z';
        bool isdigit = '0' <= ch && ch <= '9';
        if (!isupper && !islower && !isdigit && ch != '-' && ch != '_' && ch != '.')
            return false;
    }

    return true;
}

Error parseAlias(
    Config& config,
    const std::string& aliasKey,
    const std::string& aliasValue,
    const std::optional<ConfigOptions::AliasOptions>& aliasOptions
)
{
    if (!isValidAlias(aliasKey))
        return Error{"Invalid alias " + aliasKey};

    if (!aliasOptions)
        return Error("Cannot parse aliases without alias options");

    if (aliasOptions->overwriteAliases || !config.aliases.contains(aliasKey))
    {
        if (aliasOptions->configLocation)
            config.setAlias(aliasKey, aliasValue, *aliasOptions->configLocation);
        else
            config.setAlias(aliasKey, aliasValue);
    }

    return std::nullopt;
}

// Luwu Serialization (rfcs/serialization.md): reads a `.luaurc` with serialization's JSONC reader, calling `action` with
// the keys that lead to each string or boolean and the value. Upstream reads the file with the Luau lexer, which
// accepted Lua-style strings and `--` comments and left escapes in strings as written. Luwu refuses both forms and
// says what to write instead (luaFormInConfig).
template<typename Action>
class ConfigJsonHandler
{
public:
    explicit ConfigJsonHandler(Action& action)
        : action(action)
    {
    }

    // The error `action` returned, which is reported as it is
    Error actionError;

    const char* problem()
    {
        return actionError ? actionError->c_str() : stopped;
    }

    bool beginObject()
    {
        if (!containers.empty() && containers.back() == Array)
            return fail("expected a string in this array");
        containers.push_back(Object);
        return true;
    }

    bool beginArray()
    {
        if (containers.empty())
            return fail("expected an object");
        if (containers.back() == Array)
            return fail("expected a string in this array");
        containers.push_back(Array);
        return true;
    }

    bool key(std::string_view key)
    {
        keys.emplace_back(key);
        return true;
    }

    bool endObject()
    {
        containers.pop_back();
        return endValue();
    }

    bool endArray()
    {
        containers.pop_back();
        return endValue();
    }

    bool string(std::string_view value)
    {
        if (containers.empty())
            return fail("expected an object");
        return setting(std::string(value));
    }

    bool boolean(bool value)
    {
        if (containers.empty())
            return fail("expected an object");
        return setting(value ? "true" : "false");
    }

    bool number(double)
    {
        return fail("expected a string or a boolean");
    }

    // Comments in a `.luaurc` are skipped
    bool comment(std::string_view, bool)
    {
        return true;
    }

    bool null()
    {
        return fail("expected a string or a boolean");
    }

private:
    enum Container
    {
        Object,
        Array,
    };

    Action& action;
    std::vector<std::string> keys;
    std::vector<Container> containers;
    const char* stopped = nullptr;

    bool fail(const char* message)
    {
        stopped = message;
        return false;
    }

    bool setting(const std::string& value)
    {
        actionError = action(keys, value);
        if (actionError)
            return false;
        // an array's strings all go under the array's key
        return containers.back() == Array || endValue();
    }

    // Leaves the key of the value that just ended
    bool endValue()
    {
        if (!keys.empty() && !containers.empty() && containers.back() == Object)
            keys.pop_back();
        return true;
    }
};

// Luwu Serialization (rfcs/serialization.md): what to write instead of a Lua form the Luau lexer accepted in `.luaurc`, at
// `at` (moved back to the form's start), or null when the text there isn't one
static const char* luaFormInConfig(const std::string& contents, const char*& at)
{
    const char* begin = contents.data();
    const char* end = begin + contents.size();
    if (at > begin && at < end && at[-1] == '-' && *at == '-')
        at--;

    if (end - at >= 2 && at[0] == '-' && at[1] == '-')
        return "'--' comments aren't JSONC; write // or /* */ instead";
    if (at < end && *at == '\'')
        return "strings in .luaurc use double quotes; write \"...\" instead of '...'";
    return nullptr;
}

template<typename Action>
static Error parseJson(const std::string& contents, Action action)
{
    ConfigJsonHandler<Action> handler(action);
    Serialization::JsoncReader<ConfigJsonHandler<Action>> reader(handler, contents.data(), contents.size());
    if (reader.read())
        return std::nullopt;

    if (handler.actionError)
        return handler.actionError;

    if (const char* instead = luaFormInConfig(contents, reader.problemAt))
        reader.problem = instead;

    int line = 0;
    int column = 0;
    reader.problemPosition(line, column);
    return format("line %d, column %d: %s", line, column, reader.problem);
}

Error parseConfig(const std::string& contents, Config& config, const ConfigOptions& options)
{
    return parseJson(
        contents,
        [&](const std::vector<std::string>& keys, const std::string& value) -> Error
        {
            if (keys.size() == 1 && keys[0] == "languageMode")
                return parseModeString(config.mode, value, options.compat);
            else if (keys.size() == 2 && keys[0] == "lint")
                return parseLintRuleString(config.enabledLint, config.fatalLint, keys[1], value, options.compat);
            else if (keys.size() == 1 && keys[0] == "lintErrors")
                return parseBoolean(config.lintErrors, value);
            else if (keys.size() == 1 && keys[0] == "typeErrors")
                return parseBoolean(config.typeErrors, value);
            else if (keys.size() == 1 && keys[0] == "globals")
            {
                config.globals.push_back(value);
                return std::nullopt;
            }
            else if (keys.size() == 2 && keys[0] == "aliases")
                return parseAlias(config, keys[1], value, options.aliasOptions);
            else if (options.compat && keys.size() == 2 && keys[0] == "language" && keys[1] == "mode")
                return parseModeString(config.mode, value, options.compat);
            else
            {
                std::vector<std::string_view> keysv(keys.begin(), keys.end());
                return "Unknown key " + join(keysv, "/");
            }
        }
    );
}

} // namespace Luau
