// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Unicode.h"

#include "Luau/Common.h"

#include "UnicodeTables.h"

#include <algorithm>
#include <vector>

#include <string.h>

namespace Luau
{
namespace Unicode
{

const char* version()
{
    return LUWU_UNICODE_VERSION;
}

// decodeUtf8's body, inline so findInvalidUtf8's loop doesn't make a call per codepoint.
static inline int32_t decodeUtf8Inline(const char* data, size_t size, size_t& pos)
{
    const unsigned char* s = reinterpret_cast<const unsigned char*>(data);
    unsigned char lead = s[pos];
    if (lead < 0x80)
    {
        pos++;
        return lead;
    }

    // The ranges of well-formed sequences are Table 3-7 of the Unicode standard. The second byte's range depends on
    // the lead byte, which rules out overlong forms, surrogates and codepoints past U+10FFFF.
    int continuations = 0;
    unsigned char secondMin = 0x80;
    unsigned char secondMax = 0xBF;
    int32_t codepoint = 0;
    if (lead >= 0xC2 && lead <= 0xDF)
    {
        continuations = 1;
        codepoint = lead & 0x1F;
    }
    else if (lead >= 0xE0 && lead <= 0xEF)
    {
        continuations = 2;
        codepoint = lead & 0x0F;
        if (lead == 0xE0)
            secondMin = 0xA0;
        else if (lead == 0xED)
            secondMax = 0x9F;
    }
    else if (lead >= 0xF0 && lead <= 0xF4)
    {
        continuations = 3;
        codepoint = lead & 0x07;
        if (lead == 0xF0)
            secondMin = 0x90;
        else if (lead == 0xF4)
            secondMax = 0x8F;
    }
    else
    {
        pos++;
        return -1;
    }

    // An invalid sequence skips its longest valid prefix (its maximal subpart), so each one becomes one U+FFFD.
    size_t next = pos + 1;
    for (int i = 0; i < continuations; i++, next++)
    {
        unsigned char min = i == 0 ? secondMin : 0x80;
        unsigned char max = i == 0 ? secondMax : 0xBF;
        if (next >= size || s[next] < min || s[next] > max)
        {
            pos = next;
            return -1;
        }
        codepoint = (codepoint << 6) | (s[next] & 0x3F);
    }

    pos = next;
    return codepoint;
}

int32_t decodeUtf8(const char* data, size_t size, size_t& pos)
{
    return decodeUtf8Inline(data, size, pos);
}

void appendUtf8(std::string& out, int32_t codepoint)
{
    char buffer[4];
    size_t size = 0;
    if (codepoint < 0x80)
    {
        buffer[size++] = char(codepoint);
    }
    else if (codepoint < 0x800)
    {
        buffer[size++] = char(0xC0 | (codepoint >> 6));
        buffer[size++] = char(0x80 | (codepoint & 0x3F));
    }
    else if (codepoint < 0x10000)
    {
        buffer[size++] = char(0xE0 | (codepoint >> 12));
        buffer[size++] = char(0x80 | ((codepoint >> 6) & 0x3F));
        buffer[size++] = char(0x80 | (codepoint & 0x3F));
    }
    else
    {
        buffer[size++] = char(0xF0 | (codepoint >> 18));
        buffer[size++] = char(0x80 | ((codepoint >> 12) & 0x3F));
        buffer[size++] = char(0x80 | ((codepoint >> 6) & 0x3F));
        buffer[size++] = char(0x80 | (codepoint & 0x3F));
    }
    out.append(buffer, size);
}

size_t findNonAscii(const char* data, size_t size)
{
    size_t pos = 0;
    // eight bytes at a time
    while (pos + 8 <= size)
    {
        uint64_t word;
        memcpy(&word, data + pos, 8);
        if ((word & 0x8080808080808080ull) != 0)
            break;
        pos += 8;
    }
    while (pos < size && static_cast<unsigned char>(data[pos]) < 0x80)
        pos++;
    return pos;
}

size_t findInvalidUtf8(const char* data, size_t size)
{
    size_t pos = 0;
    while (pos < size)
    {
        if (static_cast<unsigned char>(data[pos]) < 0x80)
        {
            pos += findNonAscii(data + pos, size - pos);
            continue;
        }

        size_t start = pos;
        if (decodeUtf8Inline(data, size, pos) < 0)
            return start;
    }
    return size;
}

#ifndef LUWU_NO_FULL_UNICODE

// The codepoint ending at data[pos - 1], moving pos to its start. An invalid byte gives -1 and moves pos back one.
static int32_t decodeUtf8Before(const char* data, size_t& pos)
{
    size_t start = pos - 1;
    for (int i = 0; i < 3 && start > 0 && (static_cast<unsigned char>(data[start]) & 0xC0) == 0x80; i++)
        start--;

    size_t end = start;
    int32_t codepoint = decodeUtf8(data, pos, end);
    if (codepoint < 0 || end != pos)
    {
        pos--;
        return -1;
    }

    pos = start;
    return codepoint;
}

static void appendSequence(std::string& out, uint16_t offset)
{
    uint32_t length = kSequences[offset];
    for (uint32_t i = 1; i <= length; i++)
        appendUtf8(out, int32_t(kSequences[offset + i]));
}

static const CaseRecord& caseRecord(int32_t codepoint)
{
    return kCaseRecords[caseRecordIndex(codepoint)];
}

static bool hasCaseFlag(int32_t codepoint, uint8_t flag)
{
    return codepoint >= 0 && (caseRecord(codepoint).flags & flag) != 0;
}

const int32_t kLatinCapitalI = 0x49;
const int32_t kLatinSmallI = 0x69;
const int32_t kLatinCapitalJ = 0x4A;
const int32_t kCapitalIWithDotAbove = 0x130;
const int32_t kSmallDotlessI = 0x131;
const int32_t kCapitalIWithOgonek = 0x12E;
const int32_t kCombiningDotAbove = 0x307;
const int32_t kCombiningGraveAccent = 0x300;
const int32_t kCombiningAcuteAccent = 0x301;
const int32_t kCombiningTilde = 0x303;
const int32_t kCapitalSigma = 0x3A3;
const int32_t kSmallSigma = 0x3C3;
const int32_t kSmallFinalSigma = 0x3C2;

const uint8_t kCombiningClassAbove = 230;

// SpecialCasing's Final_Sigma: a cased letter and any case-ignorable characters come before the sigma, and no
// case-ignorable characters followed by a cased letter come after it.
static bool isFinalSigma(const char* data, size_t size, size_t start, size_t end)
{
    size_t before = start;
    int32_t previous = -1;
    while (before > 0)
    {
        previous = decodeUtf8Before(data, before);
        if (!hasCaseFlag(previous, kCaseFlagCaseIgnorable))
            break;
        previous = -1;
    }
    if (!hasCaseFlag(previous, kCaseFlagCased))
        return false;

    size_t after = end;
    while (after < size)
    {
        int32_t next = decodeUtf8(data, size, after);
        if (!hasCaseFlag(next, kCaseFlagCaseIgnorable))
            return !hasCaseFlag(next, kCaseFlagCased);
    }
    return true;
}

// Whether a character with combining class 0 or 230 stops the search for SpecialCasing's context conditions.
static bool blocksCaseContext(int32_t codepoint)
{
    uint8_t combining = codepoint < 0 ? 0 : combiningClass(codepoint);
    return combining == 0 || combining == kCombiningClassAbove;
}

// SpecialCasing's After_I: a capital I comes before, with no combining class 0 or 230 character in between.
static bool isAfterCapitalI(const char* data, size_t start)
{
    size_t before = start;
    while (before > 0)
    {
        int32_t previous = decodeUtf8Before(data, before);
        if (previous == kLatinCapitalI)
            return true;
        if (blocksCaseContext(previous))
            return false;
    }
    return false;
}

// SpecialCasing's After_Soft_Dotted: a soft-dotted letter (i, j, ...) comes before, with no combining class 0 or 230
// character in between.
static bool isAfterSoftDotted(const char* data, size_t start)
{
    size_t before = start;
    while (before > 0)
    {
        int32_t previous = decodeUtf8Before(data, before);
        if (hasCaseFlag(previous, kCaseFlagSoftDotted))
            return true;
        if (blocksCaseContext(previous))
            return false;
    }
    return false;
}

// SpecialCasing's Before_Dot: U+0307 comes after, with no combining class 0 or 230 character in between.
static bool isBeforeDot(const char* data, size_t size, size_t end)
{
    size_t after = end;
    while (after < size)
    {
        int32_t next = decodeUtf8(data, size, after);
        if (next == kCombiningDotAbove)
            return true;
        if (blocksCaseContext(next))
            return false;
    }
    return false;
}

// SpecialCasing's More_Above: a combining class 230 character comes after, with no combining class 0 character in
// between.
static bool isMoreAbove(const char* data, size_t size, size_t end)
{
    size_t after = end;
    while (after < size)
    {
        int32_t next = decodeUtf8(data, size, after);
        uint8_t combining = next < 0 ? 0 : combiningClass(next);
        if (combining == kCombiningClassAbove)
            return true;
        if (combining == 0)
            return false;
    }
    return false;
}

enum class CaseMapping
{
    Lower,
    Upper,
    Fold,
};

// Appends the mapping of a codepoint that no language-specific rule applies to.
static void appendDefaultMapping(std::string& out, int32_t codepoint, CaseMapping mapping)
{
    const CaseRecord& record = caseRecord(codepoint);
    uint16_t full = 0;
    int32_t delta = 0;
    switch (mapping)
    {
    case CaseMapping::Lower:
        full = record.fullLower;
        delta = record.lower;
        break;
    case CaseMapping::Upper:
        full = record.fullUpper;
        delta = record.upper;
        break;
    case CaseMapping::Fold:
        full = record.fullFold;
        delta = record.fold;
        break;
    }

    if (full != 0)
        appendSequence(out, full);
    else
        appendUtf8(out, codepoint + delta);
}

// The accent of Ì, Í or Ĩ, which Lithuanian lowercases to i, U+0307 and the accent so the i keeps its dot. 0 for
// anything else.
static int32_t lithuanianAccentOfCapitalI(int32_t codepoint)
{
    switch (codepoint)
    {
    case 0xCC:
        return kCombiningGraveAccent;
    case 0xCD:
        return kCombiningAcuteAccent;
    case 0x128:
        return kCombiningTilde;
    default:
        return 0;
    }
}

// Appends the lowercase mapping of the codepoint at data[start, end), applying SpecialCasing's conditions.
static void appendLowercase(
    std::string& out,
    const char* data,
    size_t size,
    size_t start,
    size_t end,
    int32_t codepoint,
    CaseLocale locale
)
{
    if (codepoint == kCapitalSigma)
    {
        appendUtf8(out, isFinalSigma(data, size, start, end) ? kSmallFinalSigma : kSmallSigma);
        return;
    }

    if (locale == CaseLocale::Turkic)
    {
        if (codepoint == kCapitalIWithDotAbove)
        {
            appendUtf8(out, kLatinSmallI);
            return;
        }
        if (codepoint == kCombiningDotAbove && isAfterCapitalI(data, start))
            return;
        if (codepoint == kLatinCapitalI)
        {
            appendUtf8(out, isBeforeDot(data, size, end) ? kLatinSmallI : kSmallDotlessI);
            return;
        }
    }
    else if (locale == CaseLocale::Lithuanian)
    {
        bool takesDot = codepoint == kLatinCapitalI || codepoint == kLatinCapitalJ || codepoint == kCapitalIWithOgonek;
        if (takesDot && isMoreAbove(data, size, end))
        {
            appendDefaultMapping(out, codepoint, CaseMapping::Lower);
            appendUtf8(out, kCombiningDotAbove);
            return;
        }

        if (int32_t accent = lithuanianAccentOfCapitalI(codepoint))
        {
            appendUtf8(out, kLatinSmallI);
            appendUtf8(out, kCombiningDotAbove);
            appendUtf8(out, accent);
            return;
        }
    }

    appendDefaultMapping(out, codepoint, CaseMapping::Lower);
}

// Appends the uppercase mapping of the codepoint starting at data[start], applying SpecialCasing's conditions.
static void appendUppercase(std::string& out, const char* data, size_t start, int32_t codepoint, CaseLocale locale)
{
    if (locale == CaseLocale::Turkic && codepoint == kLatinSmallI)
    {
        appendUtf8(out, kCapitalIWithDotAbove);
        return;
    }

    if (locale == CaseLocale::Lithuanian && codepoint == kCombiningDotAbove && isAfterSoftDotted(data, start))
        return;

    appendDefaultMapping(out, codepoint, CaseMapping::Upper);
}

// Appends the case folding of a codepoint. Turkic folding keeps dotted and dotless i apart.
static void appendCasefold(std::string& out, int32_t codepoint, CaseLocale locale)
{
    if (locale == CaseLocale::Turkic && codepoint == kLatinCapitalI)
    {
        appendUtf8(out, kSmallDotlessI);
        return;
    }
    if (locale == CaseLocale::Turkic && codepoint == kCapitalIWithDotAbove)
    {
        appendUtf8(out, kLatinSmallI);
        return;
    }

    appendDefaultMapping(out, codepoint, CaseMapping::Fold);
}

// Whether an ASCII letter needs a language-specific rule, which the byte loop can't apply.
static bool asciiNeedsLocale(char ch, CaseLocale locale)
{
    switch (locale)
    {
    case CaseLocale::Default:
        return false;
    case CaseLocale::Turkic:
        return ch == 'I' || ch == 'i';
    case CaseLocale::Lithuanian:
        return ch == 'I' || ch == 'J';
    }
    return false;
}

// Appends a run of ASCII text with A to Z or a to z changed.
static void appendAsciiCase(std::string& out, const char* data, size_t size, bool upper)
{
    // append copies, which is cheaper than resize's zero fill, and the letters change in place
    size_t start = out.size();
    out.append(data, size);
    char* written = &out[start];

    char first = upper ? 'a' : 'A';
    for (size_t i = 0; i < size; i++)
    {
        char ch = written[i];
        bool changes = unsigned(ch - first) < 26;
        written[i] = changes ? char(ch ^ 0x20) : ch;
    }
}

static void mapCase(std::string& out, const char* data, size_t size, CaseLocale locale, CaseMapping mapping)
{
    out.reserve(out.size() + size);

    size_t pos = 0;
    while (pos < size)
    {
        size_t asciiEnd = pos;
        while (asciiEnd < size && static_cast<unsigned char>(data[asciiEnd]) < 0x80 && !asciiNeedsLocale(data[asciiEnd], locale))
            asciiEnd++;

        if (asciiEnd != pos)
        {
            appendAsciiCase(out, data + pos, asciiEnd - pos, mapping == CaseMapping::Upper);
            pos = asciiEnd;
            continue;
        }

        size_t start = pos;
        int32_t codepoint = decodeUtf8(data, size, pos);
        if (codepoint < 0)
        {
            out.append(data + start, pos - start);
            continue;
        }

        switch (mapping)
        {
        case CaseMapping::Lower:
            appendLowercase(out, data, size, start, pos, codepoint, locale);
            break;
        case CaseMapping::Upper:
            appendUppercase(out, data, start, codepoint, locale);
            break;
        case CaseMapping::Fold:
            appendCasefold(out, codepoint, locale);
            break;
        }
    }
}

void lowercase(std::string& out, const char* data, size_t size, CaseLocale locale)
{
    mapCase(out, data, size, locale, CaseMapping::Lower);
}

void uppercase(std::string& out, const char* data, size_t size, CaseLocale locale)
{
    mapCase(out, data, size, locale, CaseMapping::Upper);
}

void casefold(std::string& out, const char* data, size_t size, CaseLocale locale)
{
    mapCase(out, data, size, locale, CaseMapping::Fold);
}

#else

// A build without full Unicode has no case tables. Callers check kFullUnicode first, so these only keep the build linking.
void lowercase(std::string& out, const char* data, size_t size, CaseLocale locale)
{
    out.append(data, size);
}

void uppercase(std::string& out, const char* data, size_t size, CaseLocale locale)
{
    out.append(data, size);
}

void casefold(std::string& out, const char* data, size_t size, CaseLocale locale)
{
    out.append(data, size);
}

#endif

// The values of the low four bits of graphemeProperties, in the order generate.luwu writes them.
enum GraphemeBreak : uint8_t
{
    GraphemeOther,
    GraphemeCR,
    GraphemeLF,
    GraphemeControl,
    GraphemeExtend,
    GraphemeZWJ,
    GraphemeRegionalIndicator,
    GraphemePrepend,
    GraphemeSpacingMark,
    GraphemeL,
    GraphemeV,
    GraphemeT,
    GraphemeLV,
    GraphemeLVT,
};

const uint8_t kGraphemeBreakMask = 15;
const uint8_t kExtendedPictographic = 16;

// Indic_Conjunct_Break, in bits 5 and 6 of graphemeProperties.
enum ConjunctBreak : uint8_t
{
    ConjunctNone,
    ConjunctLinker,
    ConjunctConsonant,
    ConjunctExtend,
};

static GraphemeBreak graphemeBreakOf(uint8_t properties)
{
    return GraphemeBreak(properties & kGraphemeBreakMask);
}

static ConjunctBreak conjunctBreakOf(uint8_t properties)
{
    return ConjunctBreak(properties >> 5);
}

static bool isControlBreak(GraphemeBreak value)
{
    return value == GraphemeCR || value == GraphemeLF || value == GraphemeControl;
}

// What the rules that look further back than one codepoint need to know about the cluster so far.
struct GraphemeState
{
    // GB11: an Extended_Pictographic character followed by Extend characters, and 2 once a ZWJ follows them.
    int pictographic = 0;
    // GB9c: an InCB Linker followed by InCB Extend characters.
    bool linker = false;
    // GB12 and GB13: how many regional indicators in a row end the cluster.
    int regionalIndicators = 0;

    void advance(uint8_t properties)
    {
        GraphemeBreak value = graphemeBreakOf(properties);
        if (properties & kExtendedPictographic)
            pictographic = 1;
        else if (pictographic == 1 && value == GraphemeExtend)
            pictographic = 1;
        else if (pictographic == 1 && value == GraphemeZWJ)
            pictographic = 2;
        else
            pictographic = 0;

        ConjunctBreak conjunct = conjunctBreakOf(properties);
        if (conjunct == ConjunctLinker)
            linker = true;
        else if (conjunct != ConjunctExtend)
            linker = false;

        regionalIndicators = value == GraphemeRegionalIndicator ? regionalIndicators + 1 : 0;
    }
};

// Whether UAX #29's rules put a boundary between a character with `before`'s properties and one with `after`'s.
static bool isGraphemeBoundary(uint8_t before, uint8_t after, const GraphemeState& state)
{
    GraphemeBreak left = graphemeBreakOf(before);
    GraphemeBreak right = graphemeBreakOf(after);

    if (left == GraphemeCR && right == GraphemeLF) // GB3
        return false;
    if (isControlBreak(left) || isControlBreak(right)) // GB4, GB5
        return true;
    if (left == GraphemeL && (right == GraphemeL || right == GraphemeV || right == GraphemeLV || right == GraphemeLVT)) // GB6
        return false;
    if ((left == GraphemeLV || left == GraphemeV) && (right == GraphemeV || right == GraphemeT)) // GB7
        return false;
    if ((left == GraphemeLVT || left == GraphemeT) && right == GraphemeT) // GB8
        return false;
    if (right == GraphemeExtend || right == GraphemeZWJ || right == GraphemeSpacingMark || left == GraphemePrepend) // GB9, GB9a, GB9b
        return false;
    if (state.linker && conjunctBreakOf(after) == ConjunctConsonant) // GB9c
        return false;
    if (state.pictographic == 2 && (after & kExtendedPictographic)) // GB11
        return false;
    if (right == GraphemeRegionalIndicator && state.regionalIndicators % 2 == 1) // GB12, GB13
        return false;
    return true; // GB999
}

size_t nextGraphemeBoundary(const char* data, size_t size, size_t pos)
{
    if (pos >= size)
        return size;

    // ASCII followed by ASCII always breaks, except for CR LF
    const unsigned char* bytes = reinterpret_cast<const unsigned char*>(data);
    bool asciiPair = bytes[pos] < 0x80 && (pos + 1 == size || (bytes[pos + 1] < 0x80 && !(bytes[pos] == '\r' && bytes[pos + 1] == '\n')));
    if (asciiPair)
        return pos + 1;

    int32_t codepoint = decodeUtf8(data, size, pos);
    uint8_t before = codepoint < 0 ? 0 : graphemeProperties(codepoint);
    GraphemeState state;
    state.advance(before);

    while (pos < size)
    {
        size_t next = pos;
        int32_t following = decodeUtf8(data, size, next);
        uint8_t after = following < 0 ? 0 : graphemeProperties(following);
        if (isGraphemeBoundary(before, after, state))
            break;

        state.advance(after);
        before = after;
        pos = next;
    }
    return pos;
}

#ifndef LUWU_NO_FULL_UNICODE

// The values of the low five bits of wordProperties, in the order generate.luwu writes them.
enum WordBreak : uint8_t
{
    WordOther,
    WordCR,
    WordLF,
    WordNewline,
    WordExtend,
    WordZWJ,
    WordRegionalIndicator,
    WordFormat,
    WordKatakana,
    WordHebrewLetter,
    WordALetter,
    WordSingleQuote,
    WordDoubleQuote,
    WordMidNumLet,
    WordMidLetter,
    WordMidNum,
    WordNumeric,
    WordExtendNumLet,
    WordWSegSpace,
};

const uint8_t kWordBreakMask = 31;
const uint8_t kWordLetterOrNumber = 32;

static WordBreak wordBreakAt(const char* data, size_t size, size_t& pos)
{
    int32_t codepoint = decodeUtf8(data, size, pos);
    return codepoint < 0 ? WordOther : WordBreak(wordProperties(codepoint) & kWordBreakMask);
}

static bool isNewlineBreak(WordBreak value)
{
    return value == WordNewline || value == WordCR || value == WordLF;
}

// WB4: characters that join the one before them, so the rules after WB4 skip them
static bool isWordIgnored(WordBreak value)
{
    return value == WordExtend || value == WordFormat || value == WordZWJ;
}

// AHLetter in UAX #29
static bool isWordLetter(WordBreak value)
{
    return value == WordALetter || value == WordHebrewLetter;
}

// MidLetter or MidNumLetQ, which WB6 and WB7 allow between letters
static bool isMidLetter(WordBreak value)
{
    return value == WordMidLetter || value == WordMidNumLet || value == WordSingleQuote;
}

// MidNum or MidNumLetQ, which WB11 and WB12 allow between numbers
static bool isMidNumber(WordBreak value)
{
    return value == WordMidNum || value == WordMidNumLet || value == WordSingleQuote;
}

// The word break property of the first character from byte `pos` on that WB4 doesn't skip, or WordOther at the end
static WordBreak nextUnignoredWordBreak(const char* data, size_t size, size_t pos)
{
    while (pos < size)
    {
        WordBreak value = wordBreakAt(data, size, pos);
        if (!isWordIgnored(value))
            return value;
    }
    return WordOther;
}

// Whether the rules from WB5 on put a boundary between `left` and `right`. `beforeLeft` is the character before `left`
// and `afterRight` the one after `right`, both skipping what WB4 skips, and `regionalIndicators` counts the regional
// indicators in a row that end with `left`.
static bool isWordBoundary(WordBreak beforeLeft, WordBreak left, WordBreak right, WordBreak afterRight, int regionalIndicators)
{
    if (isWordLetter(left) && isWordLetter(right)) // WB5
        return false;
    if (isWordLetter(left) && isMidLetter(right) && isWordLetter(afterRight)) // WB6
        return false;
    if (isWordLetter(beforeLeft) && isMidLetter(left) && isWordLetter(right)) // WB7
        return false;
    if (left == WordHebrewLetter && right == WordSingleQuote) // WB7a
        return false;
    if (left == WordHebrewLetter && right == WordDoubleQuote && afterRight == WordHebrewLetter) // WB7b
        return false;
    if (beforeLeft == WordHebrewLetter && left == WordDoubleQuote && right == WordHebrewLetter) // WB7c
        return false;

    bool leftAlphanumeric = isWordLetter(left) || left == WordNumeric;
    bool rightAlphanumeric = isWordLetter(right) || right == WordNumeric;
    if (leftAlphanumeric && rightAlphanumeric) // WB8, WB9, WB10
        return false;
    if (beforeLeft == WordNumeric && isMidNumber(left) && right == WordNumeric) // WB11
        return false;
    if (left == WordNumeric && isMidNumber(right) && afterRight == WordNumeric) // WB12
        return false;
    if (left == WordKatakana && right == WordKatakana) // WB13
        return false;
    if ((leftAlphanumeric || left == WordKatakana || left == WordExtendNumLet) && right == WordExtendNumLet) // WB13a
        return false;
    if (left == WordExtendNumLet && (rightAlphanumeric || right == WordKatakana)) // WB13b
        return false;
    if (left == WordRegionalIndicator && right == WordRegionalIndicator && regionalIndicators % 2 == 1) // WB15, WB16
        return false;
    return true; // WB999
}

size_t nextWordBoundary(const char* data, size_t size, size_t pos)
{
    if (pos >= size)
        return size;

    WordBreak previous = wordBreakAt(data, size, pos);
    WordBreak left = previous;
    WordBreak beforeLeft = WordOther;
    int regionalIndicators = previous == WordRegionalIndicator ? 1 : 0;

    while (pos < size)
    {
        size_t next = pos;
        int32_t codepoint = decodeUtf8(data, size, next);
        WordBreak right = codepoint < 0 ? WordOther : WordBreak(wordProperties(codepoint) & kWordBreakMask);

        bool joins = false;
        if (previous == WordCR && right == WordLF) // WB3
            joins = true;
        else if (isNewlineBreak(previous) || isNewlineBreak(right)) // WB3a, WB3b
            joins = false;
        else if (previous == WordZWJ && codepoint >= 0 && (graphemeProperties(codepoint) & kExtendedPictographic)) // WB3c
            joins = true;
        else if (previous == WordWSegSpace && right == WordWSegSpace) // WB3d
            joins = true;
        else if (isWordIgnored(right)) // WB4
            joins = true;
        else
            joins = !isWordBoundary(beforeLeft, left, right, nextUnignoredWordBreak(data, size, next), regionalIndicators);

        if (!joins)
            break;

        if (!isWordIgnored(right))
        {
            regionalIndicators = right == WordRegionalIndicator ? regionalIndicators + 1 : 0;
            beforeLeft = left;
            left = right;
        }
        previous = right;
        pos = next;
    }
    return pos;
}

bool isWordLike(const char* data, size_t size)
{
    for (size_t pos = 0; pos < size;)
    {
        int32_t codepoint = decodeUtf8(data, size, pos);
        if (codepoint >= 0 && (wordProperties(codepoint) & kWordLetterOrNumber))
            return true;
    }
    return false;
}

const int32_t kHangulSyllableBase = 0xAC00;
const int32_t kHangulLeadingBase = 0x1100;
const int32_t kHangulVowelBase = 0x1161;
const int32_t kHangulTrailingBase = 0x11A7;
const int32_t kHangulLeadingCount = 19;
const int32_t kHangulVowelCount = 21;
const int32_t kHangulTrailingCount = 28;
const int32_t kHangulVowelTrailingCount = kHangulVowelCount * kHangulTrailingCount;
const int32_t kHangulSyllableCount = kHangulLeadingCount * kHangulVowelTrailingCount;

static bool isCompatibilityForm(NormalizationForm form)
{
    return form == NormalizationForm::Nfkc || form == NormalizationForm::Nfkd;
}

static bool isComposedForm(NormalizationForm form)
{
    return form == NormalizationForm::Nfc || form == NormalizationForm::Nfkc;
}

static void appendDecomposition(std::vector<int32_t>& out, int32_t codepoint, bool compatibility)
{
    int32_t syllable = codepoint - kHangulSyllableBase;
    if (syllable >= 0 && syllable < kHangulSyllableCount)
    {
        out.push_back(kHangulLeadingBase + syllable / kHangulVowelTrailingCount);
        out.push_back(kHangulVowelBase + (syllable % kHangulVowelTrailingCount) / kHangulTrailingCount);
        if (int32_t trailing = syllable % kHangulTrailingCount)
            out.push_back(kHangulTrailingBase + trailing);
        return;
    }

    uint16_t offset = compatibility ? compatibilityDecomposition(codepoint) : 0;
    if (offset == 0)
        offset = canonicalDecomposition(codepoint);
    if (offset == 0)
    {
        out.push_back(codepoint);
        return;
    }

    uint32_t length = kSequences[offset];
    for (uint32_t i = 1; i <= length; i++)
        out.push_back(int32_t(kSequences[offset + i]));
}

// The longest run of non-starters orderCanonically sorts with an insertion sort
static const size_t kMaxInsertionSortRun = 32;

// Sorts each run of non-starters by combining class, keeping the order of equal classes (the Canonical Ordering
// Algorithm).
static void orderCanonically(std::vector<int32_t>& codepoints)
{
    size_t start = 0;
    while (start < codepoints.size())
    {
        if (combiningClass(codepoints[start]) == 0)
        {
            start++;
            continue;
        }

        size_t end = start;
        while (end < codepoints.size() && combiningClass(codepoints[end]) != 0)
            end++;

        // A script controls the run's length, and the insertion sort below is quadratic in it
        if (end - start > kMaxInsertionSortRun)
        {
            std::stable_sort(
                codepoints.begin() + start,
                codepoints.begin() + end,
                [](int32_t a, int32_t b)
                {
                    return combiningClass(a) < combiningClass(b);
                }
            );
            start = end;
            continue;
        }

        // real runs are short, so an insertion sort beats std::stable_sort, and it keeps equal classes in order too
        for (size_t i = start + 1; i < end; i++)
        {
            int32_t codepoint = codepoints[i];
            uint8_t combining = combiningClass(codepoint);
            size_t j = i;
            while (j > start && combiningClass(codepoints[j - 1]) > combining)
            {
                codepoints[j] = codepoints[j - 1];
                j--;
            }
            codepoints[j] = codepoint;
        }
        start = end;
    }
}

// The primary composite of two codepoints, or -1 when they don't compose.
static int32_t compose(int32_t first, int32_t second)
{
    int32_t leading = first - kHangulLeadingBase;
    int32_t vowel = second - kHangulVowelBase;
    if (leading >= 0 && leading < kHangulLeadingCount && vowel >= 0 && vowel < kHangulVowelCount)
        return kHangulSyllableBase + (leading * kHangulVowelCount + vowel) * kHangulTrailingCount;

    int32_t syllable = first - kHangulSyllableBase;
    int32_t trailing = second - kHangulTrailingBase;
    bool leadingVowelSyllable = syllable >= 0 && syllable < kHangulSyllableCount && syllable % kHangulTrailingCount == 0;
    if (leadingVowelSyllable && trailing > 0 && trailing < kHangulTrailingCount)
        return first + trailing;

    const Composition* end = kCompositions + kCompositionCount;
    const Composition* found = std::lower_bound(
        kCompositions,
        end,
        std::make_pair(uint32_t(first), uint32_t(second)),
        [](const Composition& composition, const std::pair<uint32_t, uint32_t>& key)
        {
            return composition.first < key.first || (composition.first == key.first && composition.second < key.second);
        }
    );
    if (found != end && found->first == uint32_t(first) && found->second == uint32_t(second))
        return int32_t(found->composite);
    return -1;
}

// The Canonical Composition Algorithm, in place.
static void composeCanonically(std::vector<int32_t>& codepoints)
{
    if (codepoints.empty())
        return;

    size_t starterIndex = 0;
    // a leading non-starter can't compose with anything, so it counts as blocked
    int lastClass = combiningClass(codepoints[0]) == 0 ? 0 : 256;
    size_t written = 1;
    for (size_t i = 1; i < codepoints.size(); i++)
    {
        int32_t codepoint = codepoints[i];
        int combining = combiningClass(codepoint);
        int32_t composite = lastClass == 256 ? -1 : compose(codepoints[starterIndex], codepoint);
        bool unblocked = lastClass < combining || lastClass == 0;
        if (composite >= 0 && unblocked)
        {
            codepoints[starterIndex] = composite;
            continue;
        }

        if (combining == 0)
            starterIndex = written;
        lastClass = combining;
        codepoints[written++] = codepoint;
    }
    codepoints.resize(written);
}

// The quickCheck bits that say a codepoint is not in the form, and those that say it may not be.
static uint8_t quickCheckNo(NormalizationForm form)
{
    switch (form)
    {
    case NormalizationForm::Nfd:
        return 1;
    case NormalizationForm::Nfkd:
        return 2;
    case NormalizationForm::Nfc:
        return 4;
    case NormalizationForm::Nfkc:
        return 16;
    }
    return 0;
}

static uint8_t quickCheckMaybe(NormalizationForm form)
{
    switch (form)
    {
    case NormalizationForm::Nfc:
        return 8;
    case NormalizationForm::Nfkc:
        return 32;
    default:
        return 0;
    }
}

// Decodes the codepoint at s[pos] and moves pos past it, without the checks decodeUtf8 makes. The text must be valid
// UTF-8.
static inline int32_t decodeValidUtf8(const unsigned char* s, size_t& pos)
{
    unsigned char lead = s[pos];
    if (lead < 0x80)
    {
        pos++;
        return lead;
    }
    if (lead < 0xE0)
    {
        int32_t codepoint = ((lead & 0x1F) << 6) | (s[pos + 1] & 0x3F);
        pos += 2;
        return codepoint;
    }
    if (lead < 0xF0)
    {
        int32_t codepoint = ((lead & 0x0F) << 12) | ((s[pos + 1] & 0x3F) << 6) | (s[pos + 2] & 0x3F);
        pos += 3;
        return codepoint;
    }
    int32_t codepoint = ((lead & 0x07) << 18) | ((s[pos + 1] & 0x3F) << 12) | ((s[pos + 2] & 0x3F) << 6) | (s[pos + 3] & 0x3F);
    pos += 4;
    return codepoint;
}

// Bytes below this can be skipped by the quick check: they're ASCII, continuation bytes, or the lead bytes of
// codepoints that are in the form and have combining class 0. It's at least 0xC2, above every continuation byte, so a
// skipped run never ends inside a codepoint.
static unsigned char firstNotYesLead(NormalizationForm form)
{
    int32_t first = kFirstNotYes[int(form)];
    LUAU_ASSERT(first >= 0x80);
    return first < 0x800 ? (unsigned char)(0xC0 | (first >> 6)) : 0xE0;
}

// Skips the bytes below `notYesLead`, eight at a time while it can. When it skips any, `last` becomes the start of the
// last codepoint skipped.
static inline size_t skipQuickCheckYes(
    const unsigned char* s,
    size_t pos,
    size_t size,
    unsigned char notYesLead,
    size_t& last
)
{
    // A byte stops the skip when its high bit is set and its low seven bits plus `bias` reach 0x80. The low bits are at
    // most 0x7F and `bias` at most 0x3E, so the sums never carry into the next byte.
    const uint64_t ones = 0x0101010101010101ull;
    const uint64_t high = ones * 0x80;
    const uint64_t bias = ones * (0x100 - notYesLead);

    size_t start = pos;
    while (pos + 8 <= size)
    {
        uint64_t word;
        memcpy(&word, s + pos, 8);
        uint64_t stops = word & high & ((word & ~high) + bias);
        if (stops != 0)
            break;
        pos += 8;
    }
    while (pos < size && s[pos] < notYesLead)
        pos++;

    if (pos != start)
    {
        size_t lastSkipped = pos - 1;
        // a two-byte codepoint ends with a continuation byte
        if ((s[lastSkipped] & 0xC0) == 0x80)
            lastSkipped--;
        last = lastSkipped;
    }
    return pos;
}

// The quick check bits of normalizationProperties, which keeps them above the combining class.
static uint16_t quickCheckProperties(uint8_t bits)
{
    return uint16_t(bits << 8);
}

bool isNormalized(const char* data, size_t size, NormalizationForm form)
{
    const unsigned char* s = reinterpret_cast<const unsigned char*>(data);
    unsigned char notYesLead = firstNotYesLead(form);
    uint16_t no = quickCheckProperties(quickCheckNo(form));
    uint16_t maybe = quickCheckProperties(quickCheckMaybe(form));
    bool uncertain = false;
    uint8_t lastClass = 0;

    size_t pos = 0;
    while (pos < size)
    {
        if (s[pos] < notYesLead)
        {
            size_t unused = pos;
            pos = skipQuickCheckYes(s, pos, size, notYesLead, unused);
            lastClass = 0;
            continue;
        }

        uint16_t properties = normalizationProperties(decodeValidUtf8(s, pos));
        uint8_t combining = uint8_t(properties);
        if (combining != 0 && lastClass > combining)
            return false;
        if (properties & no)
            return false;
        if (properties & maybe)
            uncertain = true;
        lastClass = combining;
    }

    if (!uncertain)
        return true;

    std::string normalized;
    normalize(normalized, data, size, form);
    return normalized.size() == size && normalized.compare(0, size, data, size) == 0;
}

// Appends a segment of text in the normalization form by decomposing, reordering and, for NFC and NFKC, composing it.
static void normalizeSegment(std::string& out, std::vector<int32_t>& codepoints, const char* data, size_t size, NormalizationForm form)
{
    codepoints.clear();

    bool compatibility = isCompatibilityForm(form);
    size_t pos = 0;
    while (pos < size)
    {
        int32_t codepoint = decodeUtf8(data, size, pos);
        LUAU_ASSERT(codepoint >= 0);
        appendDecomposition(codepoints, codepoint, compatibility);
    }

    orderCanonically(codepoints);
    if (isComposedForm(form))
        composeCanonically(codepoints);

    for (int32_t codepoint : codepoints)
        appendUtf8(out, codepoint);
}

// Whether text can be cut before the codepoint without changing how either side normalizes: it's a starter that the
// quick check says is in the form, so nothing before it reorders or composes with it.
static bool isNormalizationBoundary(int32_t codepoint, uint16_t notYes)
{
    uint16_t properties = normalizationProperties(codepoint);
    return uint8_t(properties) == 0 && (properties & notYes) == 0;
}

void normalize(std::string& out, const char* data, size_t size, NormalizationForm form)
{
    const unsigned char* s = reinterpret_cast<const unsigned char*>(data);
    unsigned char notYesLead = firstNotYesLead(form);
    uint16_t notYes = quickCheckProperties(quickCheckNo(form) | quickCheckMaybe(form));
    std::vector<int32_t> codepoints;
    out.reserve(out.size() + size);

    // Text up to `copied` is in the output. Text from `copied` to `boundary` passed the quick check, and `boundary` is
    // the last place before `pos` where a segment can start.
    size_t copied = 0;
    size_t boundary = 0;
    uint8_t lastClass = 0;
    size_t pos = 0;
    while (pos < size)
    {
        if (s[pos] < notYesLead)
        {
            pos = skipQuickCheckYes(s, pos, size, notYesLead, boundary);
            lastClass = 0;
            continue;
        }

        size_t start = pos;
        uint16_t properties = normalizationProperties(decodeValidUtf8(s, pos));
        uint8_t combining = uint8_t(properties);
        bool passes = (properties & notYes) == 0 && (combining == 0 || lastClass <= combining);
        if (passes)
        {
            if (combining == 0)
                boundary = start;
            lastClass = combining;
            continue;
        }

        // the segment runs from the last boundary to the next one
        size_t end = pos;
        while (end < size)
        {
            size_t next = end;
            int32_t following = decodeValidUtf8(s, next);
            if (isNormalizationBoundary(following, notYes))
                break;
            end = next;
        }

        out.append(data + copied, boundary - copied);
        normalizeSegment(out, codepoints, data + boundary, end - boundary, form);
        copied = end;
        boundary = end;
        lastClass = 0;
        pos = end;
    }

    out.append(data + copied, size - copied);
}

#else

// A build without full Unicode has no word break or normalization tables. Callers check kFullUnicode first, so these
// only keep the build linking.
size_t nextWordBoundary(const char* data, size_t size, size_t pos)
{
    return size;
}

bool isWordLike(const char* data, size_t size)
{
    return false;
}

bool isNormalized(const char* data, size_t size, NormalizationForm form)
{
    return true;
}

void normalize(std::string& out, const char* data, size_t size, NormalizationForm form)
{
    out.append(data, size);
}

#endif

// The length of the encoding's byte order mark when the text starts with it, and 0 otherwise.
static size_t bomSize(const char* data, size_t size, Encoding encoding)
{
    const char* bom = "";
    size_t length = 0;
    switch (encoding)
    {
    case Encoding::Utf8:
        bom = "\xEF\xBB\xBF";
        length = 3;
        break;
    case Encoding::Utf16Le:
        bom = "\xFF\xFE";
        length = 2;
        break;
    case Encoding::Utf16Be:
        bom = "\xFE\xFF";
        length = 2;
        break;
    case Encoding::Utf32Le:
        bom = "\xFF\xFE\0\0";
        length = 4;
        break;
    case Encoding::Utf32Be:
        bom = "\0\0\xFE\xFF";
        length = 4;
        break;
    case Encoding::Unknown:
        break;
    }

    bool startsWithBom = length != 0 && size >= length && memcmp(data, bom, length) == 0;
    return startsWithBom ? length : 0;
}

DetectedEncoding detectEncoding(const char* data, size_t size)
{
    // UTF-32 LE's byte order mark starts with UTF-16 LE's, so it's checked first
    const Encoding withBom[] = {Encoding::Utf8, Encoding::Utf32Le, Encoding::Utf32Be, Encoding::Utf16Le, Encoding::Utf16Be};
    for (Encoding encoding : withBom)
    {
        if (size_t length = bomSize(data, size, encoding))
            return {encoding, length};
    }

    const unsigned char* bytes = reinterpret_cast<const unsigned char*>(data);
    // UTF-16 and UTF-32 text without a byte order mark can also be valid UTF-8, since a null byte is. Text with no
    // null bytes is UTF-8 when it's valid.
    bool validUtf8 = findInvalidUtf8(data, size) == size;
    if (validUtf8 && memchr(data, 0, size) == NULL)
        return {Encoding::Utf8, 0};

    // UTF-32 without a byte order mark: every unit has a zero high byte and a plane number no higher than 0x10
    if (size % 4 == 0)
    {
        bool little = true;
        bool big = true;
        for (size_t i = 0; i < size; i += 4)
        {
            little = little && bytes[i + 3] == 0 && bytes[i + 2] <= 0x10;
            big = big && bytes[i] == 0 && bytes[i + 1] <= 0x10;
        }
        if (little)
            return {Encoding::Utf32Le, 0};
        if (big)
            return {Encoding::Utf32Be, 0};
    }

    // UTF-16 without a byte order mark: at least 40% of the units have a zero high byte, and more than have a zero
    // low byte. Latin-script text has one in nearly every unit.
    if (size % 2 == 0)
    {
        size_t units = size / 2;
        size_t zeroHigh[2] = {0, 0};
        for (size_t i = 0; i < size; i += 2)
        {
            zeroHigh[0] += bytes[i + 1] == 0;
            zeroHigh[1] += bytes[i] == 0;
        }
        if (zeroHigh[0] * 10 >= units * 4 && zeroHigh[0] > zeroHigh[1])
            return {Encoding::Utf16Le, 0};
        if (zeroHigh[1] * 10 >= units * 4 && zeroHigh[1] > zeroHigh[0])
            return {Encoding::Utf16Be, 0};
    }

    if (validUtf8)
        return {Encoding::Utf8, 0};
    return {Encoding::Unknown, 0};
}

const int32_t kReplacementCharacter = 0xFFFD;

static uint32_t readUnit(const unsigned char* bytes, size_t width, bool bigEndian)
{
    uint32_t unit = 0;
    for (size_t i = 0; i < width; i++)
    {
        size_t index = bigEndian ? i : width - 1 - i;
        unit = (unit << 8) | bytes[index];
    }
    return unit;
}

static void appendUnit(std::string& out, uint32_t unit, size_t width, bool bigEndian)
{
    for (size_t i = 0; i < width; i++)
    {
        size_t shift = bigEndian ? (width - 1 - i) * 8 : i * 8;
        out.push_back(char((unit >> shift) & 0xFF));
    }
}

static void appendEncoded(std::string& out, int32_t codepoint, Encoding to)
{
    switch (to)
    {
    case Encoding::Utf8:
    case Encoding::Unknown:
        appendUtf8(out, codepoint);
        break;
    case Encoding::Utf16Le:
    case Encoding::Utf16Be:
    {
        bool bigEndian = to == Encoding::Utf16Be;
        if (codepoint < 0x10000)
        {
            appendUnit(out, uint32_t(codepoint), 2, bigEndian);
            break;
        }
        int32_t offset = codepoint - 0x10000;
        appendUnit(out, uint32_t(0xD800 + (offset >> 10)), 2, bigEndian);
        appendUnit(out, uint32_t(0xDC00 + (offset & 0x3FF)), 2, bigEndian);
        break;
    }
    case Encoding::Utf32Le:
    case Encoding::Utf32Be:
        appendUnit(out, uint32_t(codepoint), 4, to == Encoding::Utf32Be);
        break;
    }
}

// Decodes the codepoint at data[pos] in a UTF-16 or UTF-32 encoding, moving pos past it. Invalid units give U+FFFD.
static int32_t decodeWide(const char* data, size_t size, size_t& pos, Encoding from)
{
    const unsigned char* bytes = reinterpret_cast<const unsigned char*>(data);
    bool utf32 = from == Encoding::Utf32Le || from == Encoding::Utf32Be;
    bool bigEndian = from == Encoding::Utf16Be || from == Encoding::Utf32Be;
    size_t width = utf32 ? 4 : 2;

    if (size - pos < width)
    {
        pos = size;
        return kReplacementCharacter;
    }

    uint32_t unit = readUnit(bytes + pos, width, bigEndian);
    pos += width;

    bool surrogate = unit >= 0xD800 && unit <= 0xDFFF;
    if (utf32)
        return unit > uint32_t(kMaxCodepoint) || surrogate ? kReplacementCharacter : int32_t(unit);
    if (!surrogate)
        return int32_t(unit);

    bool highSurrogate = unit <= 0xDBFF;
    if (!highSurrogate || size - pos < 2)
        return kReplacementCharacter;

    uint32_t low = readUnit(bytes + pos, 2, bigEndian);
    if (low < 0xDC00 || low > 0xDFFF)
        return kReplacementCharacter;

    pos += 2;
    return int32_t(0x10000 + ((unit - 0xD800) << 10) + (low - 0xDC00));
}

// Appends a run of ASCII text in the encoding, where each character is one unit with zero high bytes.
static void appendAsciiEncoded(std::string& out, const char* data, size_t size, Encoding to)
{
    size_t width = 1;
    bool bigEndian = to == Encoding::Utf16Be || to == Encoding::Utf32Be;
    if (to == Encoding::Utf16Le || to == Encoding::Utf16Be)
        width = 2;
    else if (to == Encoding::Utf32Le || to == Encoding::Utf32Be)
        width = 4;

    size_t start = out.size();
    out.resize(start + size * width, '\0');
    char* written = &out[start];
    size_t byteInUnit = bigEndian ? width - 1 : 0;
    for (size_t i = 0; i < size; i++)
        written[i * width + byteInUnit] = data[i];
}

void transcode(std::string& out, const char* data, size_t size, Encoding from, Encoding to)
{
    out.reserve(out.size() + size);

    size_t pos = bomSize(data, size, from);
    bool fromUtf8 = from == Encoding::Utf8 || from == Encoding::Unknown;
    while (pos < size)
    {
        if (fromUtf8 && static_cast<unsigned char>(data[pos]) < 0x80)
        {
            size_t asciiEnd = pos;
            while (asciiEnd < size && static_cast<unsigned char>(data[asciiEnd]) < 0x80)
                asciiEnd++;
            appendAsciiEncoded(out, data + pos, asciiEnd - pos, to);
            pos = asciiEnd;
            continue;
        }

        int32_t codepoint = 0;
        if (fromUtf8)
        {
            codepoint = decodeUtf8(data, size, pos);
            if (codepoint < 0)
                codepoint = kReplacementCharacter;
        }
        else
        {
            codepoint = decodeWide(data, size, pos, from);
        }
        appendEncoded(out, codepoint, to);
    }
}

bool isIdentifierStart(int32_t codepoint)
{
    return (identifierProperties(codepoint) & 1) != 0;
}

bool isIdentifierContinue(int32_t codepoint)
{
    return (identifierProperties(codepoint) & 2) != 0;
}

} // namespace Unicode
} // namespace Luau
