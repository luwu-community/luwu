-- This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
-- Luwu Unicode text handling: string.lowercase, uppercase, casefold, encoding, transcode, textlen and textsub, and
-- utf8.graphemes, normalize, sub, reverse and unicodeversion. GraphemeBreakTest.txt and NormalizationTest.txt run in
-- tests/Unicode.test.cpp.
print("testing unicode text")

local function raises(f: (...any) -> ...any, ...: any): boolean
    return not pcall(f, ...)
end

local function graphemes(s: string): { string }
    local result = {}
    for _, cluster in utf8.graphemes(s) do
        table.insert(result, cluster)
    end
    return result
end

local COMBINING_ACUTE = "\u{301}"
local E_ACUTE = "\u{E9}"
local FAMILY = "\u{1F468}\u{200D}\u{1F469}\u{200D}\u{1F467}"
local US_FLAG = "\u{1F1FA}\u{1F1F8}"

-- lowercase and uppercase map every cased letter, and the one-to-many mappings
assert(string.lowercase("ÉCOLE") == "école")
assert(string.lowercase("HELLO, World!") == "hello, world!")
assert(string.uppercase("straße") == "STRASSE")
assert(string.uppercase("ﬃ") == "FFI")
assert(string.lowercase("İ") == "i\u{307}")
assert(("ÉCOLE"):lowercase() == "école")
assert(("école"):uppercase() == "ÉCOLE")
assert(string.lowercase("") == "")

-- final sigma
assert(string.lowercase("ΟΔΟΣ") == "οδος")
assert(string.lowercase("ΣΑΣ.") == "σας.")
assert(string.lowercase("Σ") == "σ")
assert(string.lowercase("ΑΣ'Α") == "ασ'α")

-- Turkish and Azerbaijani dotted and dotless i
assert(string.lowercase("DİYARBAKIR", "tr") == "diyarbakır")
assert(string.lowercase("I\u{307}", "tr") == "i")
assert(string.uppercase("istanbul", "tr") == "İSTANBUL")
assert(string.uppercase("istanbul", "az") == "İSTANBUL")
assert(string.uppercase("istanbul") == "ISTANBUL")
assert(string.casefold("Iİ", "tr") == "ıi")

-- Lithuanian keeps the dot on i under an accent
assert(string.lowercase("Ì", "lt") == "i\u{307}\u{300}")
assert(string.lowercase("I\u{300}", "lt") == "i\u{307}\u{300}")
assert(string.uppercase("i\u{307}\u{300}", "lt") == "I\u{300}")

-- unknown locales raise
assert(raises(string.lowercase, "x", "fr"))
assert(raises(string.uppercase, "x", "TR"))

-- casefold is a comparison key
assert(string.casefold("Straße") == "strasse")
assert(string.casefold("STRASSE") == string.casefold("straße"))
assert(string.casefold("ΣΑΣ") == "σασ")
assert(string.casefold("ς") == string.casefold("σ"))
assert(("José"):casefold() == ("JOSÉ"):casefold())

-- bytes that aren't valid UTF-8 pass through unchanged
assert(string.uppercase("a\xFFb") == "A\xFFB")
assert(string.lowercase("\xE2\x82Z") == "\xE2\x82z")

-- encoding detection
local function encoding(s: string): string
    return (string.encoding(s))
end
assert(encoding("hello") == "utf8")
assert(encoding("") == "utf8")
assert(encoding("héllo") == "utf8")
assert(select(2, string.encoding("\xEF\xBB\xBFhi")) == true)
assert(select(2, string.encoding("hi")) == false)
assert(encoding("\xFF\xFEh\0i\0") == "utf16le")
assert(encoding("\xFE\xFF\0h\0i") == "utf16be")
assert(encoding("\xFF\xFE\0\0h\0\0\0") == "utf32le")
assert(encoding("\0\0\xFE\xFF\0\0\0h") == "utf32be")
assert(encoding("h\0e\0l\0l\0o\0") == "utf16le")
assert(encoding("\0h\0e\0l\0l\0o") == "utf16be")
assert(encoding("h\0\0\0i\0\0\0") == "utf32le")
assert(encoding("\xFF\xFF\xFF") == "unknown")

-- transcode
assert(string.transcode("h\0i\0", "utf8") == "hi")
assert(string.transcode("hé", "utf16be") == "\0h\0\xE9")
assert(string.transcode("a😀", "utf16le") == "a\0\x3D\xD8\x00\xDE")
assert(string.transcode("a\0\x3D\xD8\x00\xDE", "utf8", "utf16le") == "a😀")
assert(string.transcode("hé", "utf32be") == "\0\0\0h\0\0\0\xE9")
assert(string.transcode("\xEF\xBB\xBFhi", "utf8") == "hi")
assert(string.transcode("a\xFFb", "utf8") == "a\u{FFFD}b")
assert(string.transcode("a\xE2\x82z", "utf8", "utf8") == "a\u{FFFD}z")
assert(string.transcode("\0\xD8a\0", "utf8", "utf16le") == "\u{FFFD}a")
assert(string.transcode("\xFF\xFF\xFF", "utf8") == "\u{FFFD}\u{FFFD}\u{FFFD}")
assert(raises(string.transcode, "hi", "utf7"))
assert(raises(string.transcode, "hi", "unknown"))

-- graphemes
local accented = "cafe" .. COMBINING_ACUTE
local clusters = graphemes(accented .. " " .. US_FLAG .. FAMILY .. "!")
assert(#clusters == 8)
assert(clusters[4] == "e" .. COMBINING_ACUTE)
assert(clusters[6] == US_FLAG)
assert(clusters[7] == FAMILY)
assert(#graphemes("") == 0)
assert(#graphemes("\r\n") == 1)
assert(#graphemes("한국어") == 3)
assert(#graphemes("\u{1100}\u{1161}\u{11A8}") == 1)

local offsets = {}
for offset, cluster in utf8.graphemes("ae" .. COMBINING_ACUTE .. "b") do
    table.insert(offsets, offset)
end
assert(#offsets == 3 and offsets[1] == 1 and offsets[2] == 2 and offsets[3] == 5)
assert(raises(utf8.graphemes, "a\xFFb"))

-- textlen and textsub count grapheme clusters
local text = accented .. US_FLAG .. "!"
assert(string.textlen(text) == 6)
assert(text:textlen() == 6)
assert(string.textlen("") == 0)
assert(string.textsub(text, 4, 4) == "e" .. COMBINING_ACUTE)
assert(string.textsub(text, -2) == US_FLAG .. "!")
assert(string.textsub(text, 2) == "afe" .. COMBINING_ACUTE .. US_FLAG .. "!")
assert(string.textsub(text, 5, 100) == US_FLAG .. "!")
assert(string.textsub(text, 7) == "")
assert(string.textsub(text, 3, 2) == "")
assert(string.textsub(text, 0, 1) == "c")
assert(raises(string.textlen, "\xFF"))

-- utf8.sub counts codepoints
assert(utf8.sub("héllo", 2, 3) == "él")
assert(utf8.sub("héllo", -2) == "lo")
assert(utf8.sub("héllo", 1) == "héllo")
assert(utf8.sub("héllo", 6) == "")
assert(utf8.sub("héllo", 0, 2) == "hé")
assert(utf8.sub(accented, -1) == COMBINING_ACUTE)
assert(utf8.sub("a\xFFb", 2, 2) == "\xFF")

-- utf8.reverse keeps grapheme clusters whole
assert(utf8.reverse("abc") == "cba")
assert(utf8.reverse(accented) == "e" .. COMBINING_ACUTE .. "fac")
assert(utf8.reverse("a" .. US_FLAG .. FAMILY) == FAMILY .. US_FLAG .. "a")
assert(utf8.reverse("") == "")
assert(raises(utf8.reverse, "\xC3"))

-- normalization
assert(utf8.normalize(accented) == "caf" .. E_ACUTE)
assert(utf8.normalize("caf" .. E_ACUTE, "nfd") == accented)
assert(utf8.normalize("ﬁ", "nfkc") == "fi")
assert(utf8.normalize("ﬁ") == "ﬁ")
assert(utf8.normalize("\u{1100}\u{1161}") == "가")
assert(utf8.normalize("가", "nfd") == "\u{1100}\u{1161}")
assert(utf8.normalize("abc") == "abc")
assert(utf8.normalize("") == "")
assert(utf8.normalize("a\u{323}\u{307}") == utf8.normalize("a\u{307}\u{323}"))
-- a long run of marks out of order sorts in n log n time and keeps marks of one class in order
do
    const long_run = string.rep("\u{301}\u{316}\u{308}", 100000)
    const expected = "a" .. string.rep("\u{316}", 100000) .. string.rep("\u{301}\u{308}", 100000)
    assert(utf8.normalize("a" .. long_run, "nfd") == expected)
end
assert(raises(utf8.normalize, "abc", "NFC"))
assert(raises(utf8.normalize, "\xFF"))

assert(type(utf8.unicodeversion) == "string")

-- ASCII text takes byte paths once a string is known to be ASCII; each call below runs twice so the second one reads
-- the cached state
for _ = 1, 2 do
    assert(string.casefold("Hello World") == "hello world")
    assert(string.casefold("already lower") == "already lower")
    assert(string.uppercase("mixed Case 123") == "MIXED CASE 123")
    assert(string.lowercase("I", "tr") == "ı")
    assert(string.casefold("I", "tr") == "ı")
    assert(string.uppercase("i", "tr") == "İ")
    assert(string.lowercase(12) == "12")
    assert(string.casefold("") == "")

    -- "\r\n" is one grapheme cluster, so ASCII with a carriage return isn't one cluster per byte
    assert(string.textlen("a\r\nb") == 3)
    assert(string.textlen("a\rb\n\r") == 5)
    assert(string.textsub("a\r\nb", 2, 2) == "\r\n")
    assert(string.textsub("a\r\nb", -1) == "b")
    assert(string.textsub("hello", -3) == "llo")
    assert(string.textsub("hello", 2, 100) == "ello")
    assert(string.textsub("hello", 6) == "")
    assert(string.textsub("hello", 0, 2) == "he")
    assert(string.textsub("hello", 1) == "hello")
    assert(string.textsub("hello", 3, 2) == "")
    assert(table.concat(graphemes("a\r\nb\r"), "|") == "a|\r\n|b|\r")

    assert(utf8.sub("hello", -2) == "lo")
    assert(utf8.sub("hello", 2, 3) == "el")
    assert(utf8.sub("hello", 9) == "")
    assert(utf8.sub("hello", -9, 1) == "h")

    assert(utf8.normalize("plain ascii", "nfkd") == "plain ascii")
    assert(raises(string.textlen, "ok\xFF"))
end

return "OK"
