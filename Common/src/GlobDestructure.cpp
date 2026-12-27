// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/GlobDestructure.h"

#include "Luau/Common.h"
#include "Luau/StringUtils.h"

#include <algorithm>
#include <iterator>
#include <utility>
#include <math.h>
#include <stdlib.h>

namespace Luau
{

// A longer string key isn't worth writing in a pattern
static const size_t kMaxKeyLength = 100;
static const size_t kMaxArrayElements = 5;
// Whole numbers past this aren't exact
static const double kMaxIndex = 9007199254740992.0;

static const char kInLoop = 'l';
static const char kCamelCase = 'c';
static const char kHasFields = 'f';
static const char kPositional = 'p';
static const char kArray = 'a';

// What starts each part about the fields next to a `*`
static const char kWrittenKey = 'k';
static const char kWrittenIndex = 'i';
static const char kWrittenName = 'n';
static const char kWrittenElements = 'e';

std::string encodeGlobSource(const GlobSource& source)
{
    std::string result;
    if (source.inLoop)
        result += kInLoop;
    if (source.camelCase)
        result += kCamelCase;
    if (source.hasFields)
        result += kHasFields;
    if (source.form == GlobForm::Positional)
        result += kPositional;
    if (source.form == GlobForm::Array)
        result += kArray;

    for (const std::string* text : {&source.subject, &source.loopValue, &source.prefix, &source.before, &source.after})
    {
        LUAU_ASSERT(text->find('\0') == std::string::npos);
        result += '\0';
        result += *text;
    }

    auto addWritten = [&result](char kind, const std::string& text)
    {
        // Such a key can't be told apart from two parts. The error lists it again.
        if (text.find('\0') != std::string::npos)
            return;
        result += '\0';
        result += kind;
        result += text;
    };
    for (const std::string& key : source.writtenKeys)
        addWritten(kWrittenKey, key);
    for (double index : source.writtenIndices)
        addWritten(kWrittenIndex, format("%.17g", index));
    for (const std::string& name : source.writtenNames)
        addWritten(kWrittenName, name);
    if (source.writtenElements > 0)
        addWritten(kWrittenElements, std::to_string(source.writtenElements));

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

    source.hasFields = flags.find(kHasFields) != std::string_view::npos;
    if (flags.find(kPositional) != std::string_view::npos)
        source.form = GlobForm::Positional;
    else if (flags.find(kArray) != std::string_view::npos)
        source.form = GlobForm::Array;

    while (!rest.empty())
    {
        std::string_view part = takePart();
        LUAU_ASSERT(!part.empty());
        std::string text(part.substr(1));
        if (part[0] == kWrittenKey)
            source.writtenKeys.insert(text);
        else if (part[0] == kWrittenIndex)
            source.writtenIndices.insert(strtod(text.c_str(), nullptr));
        else if (part[0] == kWrittenElements)
            source.writtenElements = size_t(strtoul(text.c_str(), nullptr, 10));
        else
            source.writtenNames.insert(text);
    }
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

// Names a local for every binding without one. `taken` holds the names that can't be used.
static void nameBindings(
    GlobPattern& pattern,
    std::set<std::string> taken,
    const GlobSource& source,
    const std::function<bool(const std::string&)>& isBuiltin
)
{
    // Keys that are usable as names are taken before any other name is made up
    for (GlobBinding& binding : pattern.bindings)
    {
        bool usable = binding.name.empty() && !binding.byIndex && isName(binding.key) && !isKeyword(binding.key) && !isBuiltin(binding.key) && !taken.count(binding.key);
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
}

GlobKeys::GlobKeys(size_t limit, GlobSource source)
    : limit(limit)
    , source(std::move(source))
{
}

void GlobKeys::add(const char* key, size_t size)
{
    if (size > kMaxKeyLength)
    {
        addUnlisted();
        return;
    }

    if (source.writtenKeys.count(std::string(key, size)))
    {
        foundWritten = true;
        return;
    }

    nameCount++;
    names.emplace(key, size);
    if (names.size() > limit)
        names.erase(std::prev(names.end()));
}

void GlobKeys::add(double key)
{
    if (source.writtenIndices.count(key))
    {
        foundWritten = true;
        return;
    }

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

void GlobKeys::addPosition(const std::string& name)
{
    positionCount++;
    if (positions.size() < limit)
        positions.push_back(name);
}

void GlobKeys::addUnlisted()
{
    unlisted++;
}

bool GlobKeys::empty() const
{
    return nameCount == 0 && indexCount == 0 && unlisted == 0 && positionCount == 0 && !foundWritten;
}

GlobPattern GlobKeys::pattern(const std::function<bool(const std::string&)>& isBuiltin) const
{
    GlobPattern pattern;
    pattern.positional = positionCount > 0;

    // The keys are different whole numbers from 1 on: the largest is the count only when none is missing
    bool isSequence = nameCount == 0 && indexCount > 0 && largestIndex == double(indexCount);
    bool readsKeys = source.hasFields && source.form == GlobForm::Fields;
    pattern.array = !pattern.positional && isSequence && !readsKeys;

    GlobForm form = pattern.positional ? GlobForm::Positional : pattern.array ? GlobForm::Array : GlobForm::Fields;
    pattern.inPlaceOfStar = source.hasFields && source.form == form;

    std::set<std::string> taken;
    if (pattern.inPlaceOfStar)
        taken = source.writtenNames;

    if (pattern.positional || pattern.array)
    {
        size_t count = pattern.positional ? positionCount : indexCount;
        size_t first = pattern.inPlaceOfStar ? std::min(source.writtenElements, count) : 0;
        pattern.total = count - first;

        size_t most = pattern.positional ? limit : kMaxArrayElements;
        size_t letter = first;
        for (size_t i = first; i < count && pattern.bindings.size() < most; ++i)
        {
            GlobBinding element;
            element.index = double(i + 1);
            element.byIndex = pattern.array;
            if (pattern.positional && i >= positions.size())
                break;
            if (pattern.positional)
                element.key = positions[i];

            while (element.key.empty() && (element.name.empty() || taken.count(element.name)))
            {
                element.name = letter < 26 ? std::string(1, char('a' + letter)) : joinName("value", std::to_string(letter + 1), source.camelCase);
                letter++;
            }
            pattern.bindings.push_back(element);
        }

        if (pattern.array)
            return pattern;
        nameBindings(pattern, std::move(taken), source, isBuiltin);
        return pattern;
    }

    pattern.total = nameCount + indexCount;
    pattern.unlisted = unlisted;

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

    nameBindings(pattern, std::move(taken), source, isBuiltin);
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
    std::string result;
    if (!pattern.inPlaceOfStar)
        result = pattern.positional ? ".(" : pattern.array ? ".[" : ".{ ";

    for (size_t i = 0; i < pattern.bindings.size() && i < limit; ++i)
    {
        if (i > 0)
            result += ", ";
        if (pattern.array || pattern.positional)
            result += pattern.bindings[i].name;
        else
            appendBinding(result, pattern.bindings[i]);
    }

    if (!pattern.inPlaceOfStar)
        result += pattern.positional ? ")" : pattern.array ? "]" : " }";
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

// The pattern as written when it's only a `*`
static const char* starPattern(const GlobSource& source)
{
    switch (source.form)
    {
    case GlobForm::Positional:
        return ".(*)";
    case GlobForm::Array:
        return ".[*]";
    case GlobForm::Fields:
        break;
    }
    return ".{ * }";
}

static bool quotesStatement(const GlobSource& source)
{
    return !source.before.empty();
}

std::string globPatternMessage(const GlobSource& source, const GlobPattern& pattern, GlobReader reader)
{
    if (pattern.bindings.empty() && pattern.unlisted == 0)
        return "glob destructure: the pattern already has all the values" + inSubject(source, reader) + "; remove the '*'";
    if (pattern.bindings.empty())
        return globUnlistableMessage(
            source, std::string("none of its ") + (source.hasFields ? "other " : "") + "keys are short strings or whole numbers", reader
        );

    size_t shown = std::min(pattern.bindings.size(), kGlobNameLimit);
    size_t more = pattern.total - shown;

    // The source around the `*` can't be quoted when the fields next to it have to go
    bool replacesFields = source.hasFields && !pattern.inPlaceOfStar;

    std::string result = "glob destructure: ";
    if (replacesFields)
        result += "replace the whole pattern with this to bring ";
    else if (quotesStatement(source))
        result += "paste this to bring ";
    else
        result += std::string("replace '") + (source.hasFields ? "*" : starPattern(source)) + "' with this to bring ";
    if (more > 0)
        formatAppend(result, pattern.inPlaceOfStar ? "%zu more values" : "the first %zu values", shown);
    else
        result += pattern.inPlaceOfStar ? "the rest of the values" : "all the values";
    result += inSubject(source, reader) + " into scope:\n";
    result += replacesFields ? patternText(pattern, shown) : source.before + patternText(pattern, shown) + source.after;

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

// Whether `text` is a variable or a path of names from one, like `foo.bar`
static bool isNamePath(const std::string& text)
{
    size_t start = 0;
    while (true)
    {
        size_t dot = text.find('.', start);
        if (!isName(text.substr(start, dot == std::string::npos ? dot : dot - start)))
            return false;
        if (dot == std::string::npos)
            return true;
        start = dot + 1;
    }
}

std::string globNothingMessage(const GlobSource& source, const std::string& description, GlobReader reader)
{
    // `const .{ * } = nil`: the value as written already says what it is
    if (!source.inLoop && source.subject == description)
        return "glob destructure: " + description + " has no values to bring into scope";

    std::string subject = describeSubject(source, reader);
    if (subject.empty())
        subject = "this value";
    std::string result = "glob destructure: " + subject + " has no values to bring into scope because it's " + description;

    // `for _, .{ * } in foo` reads each item of `foo`, which is easy to mistake for reading `foo`
    bool readsItem = source.inLoop && source.subject.empty() && isNamePath(source.loopValue);
    if (readsItem)
        result += "\nto read '" + source.loopValue + "' itself, write 'const .{ * } = " + source.loopValue + "' outside the loop";
    return result;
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
    if (source.hasFields && source.form == GlobForm::Fields)
        return result + "name the items you need in place of the '*', like '[1] as first'";
    if (source.hasFields && source.form == GlobForm::Array)
        return result + "name the items you need in place of the '*'";
    if (source.hasFields)
        return result + "replace the whole pattern with '.[a, b, c]' and name the items you need";
    if (quotesStatement(source))
        result += "paste this and name the items you need:\n";
    else
        result += std::string("replace '") + starPattern(source) + "' with this and name the items you need:\n";
    return result + source.before + ".[a, b, c]" + source.after;
}

} // namespace Luau
