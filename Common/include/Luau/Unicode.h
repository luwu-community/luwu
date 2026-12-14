// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include <string>

#include <stddef.h>
#include <stdint.h>

// Luwu Unicode text handling: case mapping, casefolding, grapheme clusters, normalization and encoding detection.
// The VM's string and utf8 libraries and the lexer share these. The header is C++11 because the VM is.
namespace Luau
{
namespace Unicode
{

const int32_t kMaxCodepoint = 0x10FFFF;

// The Unicode version the tables come from, such as "18.0.0".
const char* version();

// Decodes the UTF-8 sequence at data[pos] and moves pos past it. An invalid sequence gives -1 and moves pos one byte.
// Overlong forms, surrogates and codepoints past U+10FFFF are invalid.
int32_t decodeUtf8(const char* data, size_t size, size_t& pos);

// Appends the UTF-8 encoding of a valid codepoint.
void appendUtf8(std::string& out, int32_t codepoint);

// The offset of the first byte that isn't part of a valid UTF-8 sequence, or size when the text is valid.
size_t findInvalidUtf8(const char* data, size_t size);

// The offset of the first byte that isn't ASCII, or size when the text is all ASCII.
size_t findNonAscii(const char* data, size_t size);

// SpecialCasing's language-specific rules. Lithuanian keeps the dot on i and j when an accent goes above them.
enum class CaseLocale
{
    Default,
    Turkic,
    Lithuanian,
};

// Full Unicode case mapping and default case folding. Bytes that aren't valid UTF-8 are copied unchanged.
void lowercase(std::string& out, const char* data, size_t size, CaseLocale locale);
void uppercase(std::string& out, const char* data, size_t size, CaseLocale locale);
void casefold(std::string& out, const char* data, size_t size, CaseLocale locale);

// Whether this build has the case mapping, normalization and word break tables. An embedder that builds with
// LUWU_NO_FULL_UNICODE leaves them out to save about 120 KB: the functions that need them then copy their input and the
// libraries raise instead of calling them. Graphemes, identifiers, UTF-8 and encodings work in every build.
#ifdef LUWU_NO_FULL_UNICODE
constexpr bool kFullUnicode = false;
#else
constexpr bool kFullUnicode = true;
#endif

// The end of the extended grapheme cluster starting at data[pos], following UAX #29. The text must be valid UTF-8.
size_t nextGraphemeBoundary(const char* data, size_t size, size_t pos);

// The end of the word segment starting at data[pos], following UAX #29's word boundaries. Spaces and punctuation are
// segments too. The text must be valid UTF-8.
size_t nextWordBoundary(const char* data, size_t size, size_t pos);
// Whether a word segment holds a letter or a number, which makes it a word rather than spaces or punctuation
bool isWordLike(const char* data, size_t size);

enum class NormalizationForm
{
    Nfc,
    Nfd,
    Nfkc,
    Nfkd,
};

// Whether the text is in the form, answered from the quick check properties when they can. The text must be valid
// UTF-8.
bool isNormalized(const char* data, size_t size, NormalizationForm form);

// Appends the text in the normalization form. The text must be valid UTF-8.
void normalize(std::string& out, const char* data, size_t size, NormalizationForm form);

enum class Encoding
{
    Utf8,
    Utf16Le,
    Utf16Be,
    Utf32Le,
    Utf32Be,
    Unknown,
};

struct DetectedEncoding
{
    Encoding encoding;
    // The length of the byte order mark the text starts with, 0 when it has none.
    size_t bomSize;
};

// Detects the encoding from a byte order mark first. Without one, valid UTF-8 with no null bytes is UTF-8, and where null
// bytes fall picks UTF-16 or UTF-32. That part is a guess and can be wrong for short text. Valid UTF-8 that doesn't
// look like UTF-16 or UTF-32 is UTF-8.
DetectedEncoding detectEncoding(const char* data, size_t size);

// Converts text between Unicode encodings, replacing invalid sequences with U+FFFD. A byte order mark at the start of
// the input is skipped, and none is written.
void transcode(std::string& out, const char* data, size_t size, Encoding from, Encoding to);

// XID_Start and XID_Continue from UAX #31, for identifiers.
bool isIdentifierStart(int32_t codepoint);
bool isIdentifierContinue(int32_t codepoint);

} // namespace Unicode
} // namespace Luau
