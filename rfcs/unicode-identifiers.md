# Unicode identifiers

> **WIP: agent-written draft.** While the Luwu community grows, `integration` temporarily accepts agent-written RFCs as specifications for
> experimental features ([AI policy](https://luwu.org/development/ai-policy.html)). This RFC must be redesigned and rewritten primarily by humans
> before it's accepted.

Status: Proposed

FFlag: DebugLuwuUnicodeIdentifiers

## Summary

Identifiers can use letters from every script, following the rules Rust adopted in RFC 2457. A name starts with a character
that has the Unicode `XID_Start` property or with `_`, and goes on with `XID_Continue` characters. The lexer normalizes
every name to NFC, so `café` typed with a precomposed `é` and `café` typed with `e` and a combining accent are the same
name. Lints catch names that are easy to confuse with each other or that mix scripts.

```luwu
const größe = 12
const 名前 = "Luwu"
local π = math.pi

const point = { x = 1, ÿ = 2 }
print(point.ÿ)
```

## Motivation

Luau only accepts ASCII letters, digits and `_` in names and reports a syntax error for any other character. People who
don't write in English can't name things in their language. Teaching material, game scripts
written by children and code for local businesses are where this matters most. Every mainstream language accepts
Unicode identifiers: Python 3, JavaScript, Java, C#, Go, Swift, Kotlin, Rust and C++23 all follow UAX #31.

Math-heavy code also reads better with the symbols people already use on paper (`θ`, `Δt`, `λ`).

## Design

### What a name is

A name is a character with `XID_Start` or `_`, followed by any number of characters with `XID_Continue`. These are the
properties UAX #31 (Unicode Identifiers and Syntax) defines for this. They're stable: a character that is an identifier
character in one Unicode version stays one in every later version. ASCII names are unchanged, and keywords stay ASCII.

`XID_Start` covers letters of every script, ideographs and letter numbers. `XID_Continue` adds digits of every script,
combining marks, connector punctuation such as `_`, and the zero-width joiner and non-joiner that some scripts need.
Emoji, symbols, punctuation and whitespace are never part of a name, so `const 🙂 = 1` stays an error.

### Normalization

The lexer converts every name with non-ASCII characters to NFC before it's used. Two spellings that are canonically
equivalent are the same local, the same global and the same table key:

```luwu
local café = 1   -- the é here is e followed by U+0301 in the source file
print(café)      -- this é is U+00E9, and it's the same local
```

Names are not converted with NFKC as Python does, because NFKC changes what the code says: Python reads `ﬁle` as `file`
and `ℌ` as `H`. Rust made the same choice. The `UncommonCodepoints` lint below reports the characters NFKC would change.

Normalization only applies to names. A string key (`t["cafe\u{301}"]`) stays exactly as written, so `t.café` and
`t["cafe\u{301}"]` are different keys. `utf8.normalize` turns strings into the same form as names when code needs that.

### Lints

The lints follow Rust's (`non_ascii_idents`, `uncommon_codepoints`, `confusable_idents`, `mixed_script_confusables`),
with the data from UTS #39 (Unicode Security Mechanisms):

- **`NonAsciiName`** (off by default): any name with a non-ASCII character. Projects that want ASCII-only names turn it on.
- **`UncommonCodepoints`**: a name with a character whose `Identifier_Status` isn't `Allowed`: obsolete scripts,
  technical symbols, characters NFKC would change (`ﬁ`, `ℌ`).
- **`ConfusableNames`**: two names in a module that look the same, such as `a` and the Cyrillic `а`, or `scope` and
  `ѕсоре`. Two names are confusable when their UTS #39 skeletons match.
- **`MixedScriptConfusables`**: a name written in a script that every name in the module uses only for characters that
  look like Latin ones, like a single Cyrillic `о` in an otherwise Latin module.

### Runtime

Names become strings in bytecode as they do today (globals, table fields, class members), already normalized. Nothing
changes for code that only uses ASCII names. `debug.info` and error messages print the normalized name.

### Luau files

`.luau` files keep upstream's rule: a non-ASCII name is a syntax error that says it's a Luwu-only feature, as default
arguments do. Luau 0.730 rejects these names, so no valid Luau code changes meaning.

### Editor support

Hover, rename and go-to-definition work on normalized names, so they find both spellings. Positions in luwu-lsp count
UTF-16 code units as LSP requires, which the server already converts for strings and comments.

## Compatibility

Upstream Luau rejects every name this RFC adds, so valid Luau code compiles and runs as before. Code that uses Unicode
names can't run on upstream Luau. The feature could be proposed upstream as written.

Bytecode doesn't change: names were always arbitrary strings there.

## Drawbacks

- Homoglyph attacks. A name can look like another one and be a different variable. The confusable lints catch the
  cases UTS #39 knows about, but they only look within one module.
- Tools that only handle ASCII names (some syntax highlighters, grep patterns like `\w+`) need updating.
- The lexer needs the `XID_Start`/`XID_Continue` table and the NFC tables. They're shared with `string` and `utf8`'s
  Unicode functions, so the extra cost in a build that has those is only the identifier table, about 9 KB.
- Keyboard layouts differ, so a project whose names use characters some contributors can't type locks them out. That
  is a project decision, and `NonAsciiName` lets a project enforce ASCII.

## Alternatives

- **Keep ASCII-only names.** Luau's choice. It excludes everyone who doesn't write in a Latin script.
- **Allow every non-ASCII byte**, as Lua 5.1 did with some locales and as LuaJIT does. Emoji, invisible characters and
  right-to-left overrides would become part of names, which makes code that looks right do something else.
- **NFKC normalization** (Python). Changes what the code says, as above.
- **No normalization.** Two names that look the same and are spelled differently by different editors would be
  different variables. macOS and some input methods produce decomposed text.

## Prior art

- **Rust** (RFC 2457, Rust 1.53): `XID_Start`/`XID_Continue`, NFC normalization and the four UTS #39 lints this RFC
  copies.
- **Python 3** (PEP 3131): UAX #31 with NFKC normalization. The `ﬁ`/`fi` surprises led Rust to choose NFC.
- **JavaScript**: `ID_Start`/`ID_Continue`, no normalization, so `café` can be two different variables.
- **Swift**: a hand-picked list of ranges that includes emoji, and no confusable checks.
- **Go**: Unicode letters and digits, no normalization.
- **C++23** (P1949): UAX #31 with NFC required, and ill-formed if the source isn't in NFC.

## Unresolved questions

- Whether the confusable lints need the UTS #39 data in the Analysis build (about 30 KB for `confusables.txt` reduced
  to skeleton mappings) or should only run in luwu-lsp.
- Whether `ZWJ` and `ZWNJ` are allowed anywhere in a name (UAX #31 allows them only in some contexts, which Rust ignores).
- Whether the parser should warn when a source file isn't NFC at all, as C++23 makes ill-formed.

## Implementation details

`Luau::Unicode::isIdentifierStart` and `isIdentifierContinue` in `Common/` read a table generated from
`DerivedCoreProperties.txt` by `tools/unicode/generate.luwu`. The lexer reads ASCII names as it does today and only
decodes UTF-8 at a byte with the high bit set. A name with a non-ASCII character is normalized with
`Luau::Unicode::normalize` before it's interned, and only when `isNormalized` says it isn't NFC already.
