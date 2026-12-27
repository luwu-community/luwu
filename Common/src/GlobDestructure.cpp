// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/GlobDestructure.h"

#include "Luau/Common.h"
#include "Luau/StringUtils.h"

#include <algorithm>
#include <iterator>
#include <math.h>

namespace Luau
{

// A longer string key isn't worth writing in a pattern
static const size_t kMaxKeyLength = 100;
static const size_t kMaxArrayElements = 5;
// Whole numbers past this aren't exact
static const double kMaxIndex = 9007199254740992.0;

static const char kInLoop = 'l';
static const char kCamelCase = 'c';

std::string encodeGlobSource(const GlobSource& source)
{
    std::string result;
    if (source.inLoop)
        result += kInLoop;
    if (source.camelCase)
        result += kCamelCase;

    for (const std::string* text : {&source.subject, &source.loopValue, &source.prefix, &source.before, &source.after})
    {
        LUAU_ASSERT(text->find('\0') == std::string::npos);
        result += '\0';
        result += *text;
    }

    return result;
}

GlobSource decodeGlobSource(const char* data, size_t size)
{
    std::string_view rest(data, size);
    auto takePart = [&rest]()
    {
        std::string_view part = rest.substr(0, rest.find('\0'));
        rest.remove_prefix(std::min(part.size() + 1, rest.size()));
        return part;
    };

    GlobSource source;
    std::string_view flags = takePart();
    source.inLoop = flags.find(kInLoop) != std::string_view::npos;
    source.camelCase = flags.find(kCamelCase) != std::string_view::npos;
    for (std::string* text : {&source.subject, &source.loopValue, &source.prefix, &source.before, &source.after})
        *text = takePart();
    return source;
}

// `as` isn't reserved, but in a pattern it renames a key
static bool isKeyword(const std::string& name)
{
    static const char* const kKeywords[] = {"and",   "as",  "break", "do", "else",   "elseif", "end",  "false", "for",   "function", "if",
                                            "in",    "local", "nil", "not", "or",     "repeat", "return", "then",  "true",  "until",    "while"};

    for (const char* keyword : kKeywords)
    {
        if (name == keyword)
            return true;
    }
    return false;
}

// The character tests are ASCII only: the C library's depend on the locale
static bool isDigit(char c)
{
    return c >= '0' && c <= '9';
}

static bool isUpper(char c)
{
    return c >= 'A' && c <= 'Z';
}

static bool isLower(char c)
{
    return c >= 'a' && c <= 'z';
}

static char toUpper(char c)
{
    return isLower(c) ? char(c - 'a' + 'A') : c;
}

static char toLower(char c)
{
    return isUpper(c) ? char(c - 'A' + 'a') : c;
}

static bool isName(const std::string& text)
{
    return !text.empty() && !isDigit(text[0]) && isIdentifier(text);
}

// `content-type` as `content_type` or `contentType`
static std::string nameFromKey(const std::string& key, bool camelCase)
{
    if (isName(key))
        return key;

    std::vector<std::string> words;
    bool inWord = false;
    for (char c : key)
    {
        if (!isUpper(c) && !isLower(c) && !isDigit(c))
        {
            inWord = false;
            continue;
        }
        if (!inWord)
            words.emplace_back();
        inWord = true;
        words.back() += c;
    }

    std::string name;
    for (std::string& word : words)
    {
        bool allCaps = true;
        for (char c : word)
            allCaps = allCaps && !isLower(c);

        if (allCaps)
        {
            for (char& c : word)
                c = toLower(c);
        }

        bool first = name.empty();
        word[0] = camelCase && !first ? toUpper(word[0]) : toLower(word[0]);
        if (!camelCase && !first)
            name += '_';
        name += word;
    }

    if (name.empty())
        return "value";
    return isDigit(name[0]) ? "_" + name : name;
}

static std::string joinName(const std::string& prefix, const std::string& name, bool camelCase)
{
    if (!camelCase)
        return prefix + "_" + name;
    return prefix + toUpper(name[0]) + name.substr(1);
}

GlobKeys::GlobKeys(size_t limit)
    : limit(limit)
{
}

void GlobKeys::add(const char* key, size_t size)
{
    if (size > kMaxKeyLength)
    {
        addUnlisted();
        return;
    }

    nameCount++;
    names.emplace(key, size);
    if (names.size() > limit)
        names.erase(std::prev(names.end()));
}

void GlobKeys::add(double key)
{
    bool writable = key >= 1 && key <= kMaxIndex && floor(key) == key;
    if (!writable)
    {
        addUnlisted();
        return;
    }

    indexCount++;
    largestIndex = std::max(largestIndex, key);
    indices.insert(key);
    if (indices.size() > limit)
        indices.erase(std::prev(indices.end()));
}

void GlobKeys::addUnlisted()
{
    unlisted++;
}

bool GlobKeys::empty() const
{
    return nameCount == 0 && indexCount == 0 && unlisted == 0;
}

GlobPattern GlobKeys::pattern(const GlobSource& source, const std::function<bool(const std::string&)>& isBuiltin) const
{
    GlobPattern pattern;
    pattern.total = nameCount + indexCount;
    pattern.unlisted = unlisted;

    // The keys are different whole numbers from 1 on: the largest is the count only when none is missing
    bool isArray = nameCount == 0 && indexCount > 0 && largestIndex == double(indexCount);
    if (isArray)
    {
        pattern.array = true;
        for (double index : indices)
        {
            if (pattern.bindings.size() == kMaxArrayElements)
                break;
            GlobBinding element;
            element.index = index;
            element.byIndex = true;
            element.name = std::string(1, char('a' + pattern.bindings.size()));
            pattern.bindings.push_back(element);
        }
        return pattern;
    }

    for (const std::string& key : names)
    {
        GlobBinding binding;
        binding.key = key;
        pattern.bindings.push_back(binding);
    }
    for (double index : indices)
    {
        if (pattern.bindings.size() >= limit)
            break;
        GlobBinding binding;
        binding.index = index;
        binding.byIndex = true;
        pattern.bindings.push_back(binding);
    }

    // Keys that are usable as names are taken before any other name is made up
    std::set<std::string> taken;
    for (GlobBinding& binding : pattern.bindings)
    {
        bool usable = !binding.byIndex && isName(binding.key) && !isKeyword(binding.key) && !isBuiltin(binding.key);
        if (!usable)
            continue;
        binding.name = binding.key;
        taken.insert(binding.name);
    }

    std::string prefix = nameFromKey(source.prefix, source.camelCase);
    for (GlobBinding& binding : pattern.bindings)
    {
        if (!binding.name.empty())
            continue;

        std::string name = binding.byIndex ? joinName("value", format("%.0f", binding.index), source.camelCase) : nameFromKey(binding.key, source.camelCase);
        if (isKeyword(name))
            name += "_";
        if (isBuiltin(name))
            name = joinName(prefix, name, source.camelCase);

        binding.name = name;
        for (int number = 2; taken.count(binding.name) || isBuiltin(binding.name); number++)
            binding.name = joinName(name, std::to_string(number), source.camelCase);
        taken.insert(binding.name);
    }

    return pattern;
}

static void appendBinding(std::string& result, const GlobBinding& binding)
{
    if (binding.byIndex)
        formatAppend(result, "[%.0f]", binding.index);
    else if (isName(binding.key) && !isKeyword(binding.key))
        result += binding.key;
    else
        result += "[\"" + escape(binding.key) + "\"]";

    if (binding.name != binding.key)
        result += " as " + binding.name;
}

static std::string patternText(const GlobPattern& pattern, size_t limit)
{
    std::string result = pattern.array ? ".[" : ".{ ";

    for (size_t i = 0; i < pattern.bindings.size() && i < limit; ++i)
    {
        if (i > 0)
            result += ", ";
        if (pattern.array)
            result += pattern.bindings[i].name;
        else
            appendBinding(result, pattern.bindings[i]);
    }

    result += pattern.array ? "]" : " }";
    return result;
}

std::string toString(const GlobPattern& pattern)
{
    return patternText(pattern, pattern.bindings.size());
}

// `'foo'`, `the first item of 'people'`, or `'address' in the first item of 'people'`. Empty for a value too long to quote.
static std::string describeSubject(const GlobSource& source, GlobReader reader)
{
    std::string value = source.subject.empty() ? "" : "'" + source.subject + "'";
    if (!source.inLoop)
        return value;

    std::string item = reader == GlobReader::Runtime ? "the first item" : "each item";
    if (!source.loopValue.empty())
        item += " of '" + source.loopValue + "'";
    return value.empty() ? item : value + " in " + item;
}

static std::string inSubject(const GlobSource& source, GlobReader reader)
{
    std::string subject = describeSubject(source, reader);
    return subject.empty() ? "" : " in " + subject;
}

static bool quotesStatement(const GlobSource& source)
{
    return !source.before.empty();
}

std::string globPatternMessage(const GlobSource& source, const GlobPattern& pattern, GlobReader reader)
{
    if (pattern.bindings.empty())
        return globUnlistableMessage(source, "none of its keys are short strings or whole numbers", reader);

    size_t shown = std::min(pattern.bindings.size(), kGlobNameLimit);
    size_t more = pattern.total - shown;

    std::string result = "glob destructure: ";
    result += quotesStatement(source) ? "paste this to bring " : "replace '.{ * }' with this to bring ";
    if (more > 0)
        formatAppend(result, "the first %zu values", shown);
    else
        result += "all the values";
    result += inSubject(source, reader) + " into scope:\n";
    result += source.before + patternText(pattern, shown) + source.after;

    if (more > 0)
        formatAppend(result, "\n%zu more %s left out", more, more == 1 ? "value is" : "values are");
    if (pattern.unlisted == 1)
        result += "\n1 value is left out because its key isn't a short string or a whole number";
    else if (pattern.unlisted > 1)
        formatAppend(result, "\n%zu values are left out because their keys aren't short strings or whole numbers", pattern.unlisted);
    if (source.inLoop && reader == GlobReader::Runtime)
        result += "\nlater items can have other names";

    return result;
}

std::string globNothingMessage(const GlobSource& source, const std::string& description, GlobReader reader)
{
    // `const .{ * } = nil`: the value as written already says what it is
    if (!source.inLoop && source.subject == description)
        return "glob destructure: " + description + " has no values to bring into scope";

    std::string subject = describeSubject(source, reader);
    if (subject.empty())
        subject = "this value";
    return "glob destructure: " + subject + " has no values to bring into scope because it's " + description;
}

std::string globUnlistableMessage(const GlobSource& source, const std::string& reason, GlobReader reader)
{
    std::string subject = describeSubject(source, reader);
    if (subject.empty())
        subject = "this value";
    std::string result = "glob destructure: the names in " + subject + " can't be listed because " + reason;
    return result + "; write the ones you need in place of the '*'";
}

std::string globArrayTypeMessage(const GlobSource& source)
{
    std::string subject = describeSubject(source, GlobReader::Checker);
    if (subject.empty())
        subject = "this value";
    std::string result = "glob destructure: " + subject + " is an array; ";
    result += quotesStatement(source) ? "paste this and name the items you need:\n" : "replace '.{ * }' with this and name the items you need:\n";
    return result + source.before + ".[a, b, c]" + source.after;
}

} // namespace Luau
