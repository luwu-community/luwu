# String Extensions

> **WIP: agent-written draft.** While the Luwu community grows, `integration` temporarily accepts agent-written RFCs as specifications for
> experimental features ([AI policy](https://luwu.org/development/ai-policy.html)). This RFC must be redesigned and rewritten primarily by humans
> before it's accepted.

Status: Implemented (Flagged)

FFlag: LuwuStringExtensions

## Summary

Add `string.trim`, `string.trimstart`, `string.trimend`, `string.startswith`, `string.endswith`, `string.contains` and
`string.replace` to the string library, and an optional `maxpieces` argument to `string.split`. None of them use patterns.
Nearly every Luau project writes these by hand with patterns that are often subtly wrong.

## Motivation

Luau's string library has no literal (non-pattern) way to do the most common text operations. Each one ends up as a
pattern or a `find`/`sub` pair:

```luau
local trimmed = string.match(s, "^%s*(.-)%s*$")
local starts = string.sub(s, 1, #prefix) == prefix
local has = string.find(s, needle, 1, true) ~= nil
local replaced = string.gsub(s, old, new)
```

Each of these has a trap:

- **`gsub` treats `old` as a pattern and `new` as a replacement template.** `string.gsub("a.b", ".", "")` returns an
  empty string. A `%` in `new` is special. User input has to be escaped by hand before it can be searched for or
  inserted. Because `gsub` also returns the count as a second value, `table.insert(t, s:gsub(a, b))` passes three
  arguments and raises.
- **`find` without its fourth argument is a pattern search.** `string.find(s, ".")` finds the first character, not the
  first dot.
- **`%s` only matches ASCII whitespace.** A no-break space (U+00A0), an ideographic space (U+3000) or a byte order mark
  at the start of a file survives the usual trim pattern. Text pasted from the web or read from a Windows file often
  has all three.
- **Removing a suffix or a repeated token takes a loop** of `sub` calls, with off-by-one errors waiting at each end.

Every mainstream language has these functions, and people coming to Luwu expect them.

String method calls need fixing too. People have avoided writing `s:sub(1, 3)` for years because it was twice as
slow as `string.sub(s, 1, 3)`.

## Design

All of these are byte-based and literal: arguments are never patterns. They are also methods, so `s:trim()` and
`s:startswith("x")` work.

### `string.startswith`, `string.endswith`, `string.contains`

```luau
string.startswith(s: string, prefix: string, ...: string): boolean
string.endswith(s: string, suffix: string, ...: string): boolean
string.contains(s: string, needle: string, ...: string): boolean
```

Each returns whether `s` starts with, ends with or contains any of the given strings. The first one is required, and any
more are alternatives:

```luau
if path:endswith(".luau", ".luwu") then
    -- ...
end

if not line:startswith("#") and line:contains("=") then
    -- ...
end
```

An empty string matches anything: `s:startswith("")` is `true`, as in Python, JavaScript, Rust and Go.

Comparing bytes is correct for UTF-8 text: a valid UTF-8 string can't match in the middle of a character.

### `string.trim`, `string.trimstart`, `string.trimend`

```luau
string.trim(s: string, ...: string): string
string.trimstart(s: string, ...: string): string
string.trimend(s: string, ...: string): string
```

`trim` removes from both ends of `s`, `trimstart` from the start only, and `trimend` from the end only.

**With no strings,** they remove whitespace: every character with the Unicode `White_Space` property, and U+FEFF (the
byte order mark). `White_Space` is tab, line feed, vertical tab, form feed, carriage return, space, U+0085, U+00A0,
U+1680, U+2000 to U+200A, U+2028, U+2029, U+202F, U+205F and U+3000. The byte order mark isn't whitespace, but it's
never wanted at either end of text.

```luau
print(("  hello  "):trim())          --> "hello"
print(("\u{FEFF}name,age\r\n"):trim()) --> "name,age"
print(("  hello  "):trimend())       --> "  hello"
```

**With strings,** they remove only those, as whole tokens, until none of them is left at the end being trimmed. At each
step the first given string that matches is removed:

```luau
print(("--title--"):trim("-"))          --> "title"
print(("/usr/local/"):trimend("/"))     --> "/usr/local"
print(("line\r\n\r\n"):trimend("\r\n")) --> "line"
print(("line\n"):trimend("\r\n"))       --> "line\n"
print(("line\r\n\n"):trimend("\r", "\n")) --> "line"
```

Giving strings replaces the default: `s:trim("-")` doesn't remove whitespace. Empty strings are ignored. Trailing `nil`
arguments count as absent: `s:trim(nil)` removes whitespace like `s:trim()`.

Each string is a whole token, not a set of characters. To remove any of several characters, pass each one:
`trimend(s, "\r", "\n")`.

### `string.replace`

```luau
string.replace(s: string, old: string, new: string, max: number?): string
```

Replaces at most `max` occurrences of `old` in `s` with `new` (every occurrence when `max` is `nil`). It works left
to right without overlapping matches. Both `old` and `new` are literal:

```luau
print(("a.b.c"):replace(".", "/"))          --> "a/b/c"
print(("100%"):replace("%", " percent"))    --> "100 percent"
print(("aaaa"):replace("a", "b", 2))        --> "bbaa"
print(("aaa"):replace("aa", "b"))           --> "ba"
```

Because it returns only the new string, unlike `gsub`, `table.insert(t, s:replace(a, b))` works. An empty `old` is an
error: inserting `new` between every byte would split UTF-8 characters and is never what's meant. A negative, fractional or
NaN `max` is an error. A `max` of `0` returns `s` unchanged, and a `max` no string can reach, like `math.huge`, replaces
every occurrence.

### `string.split`'s `maxpieces` argument

```luau
string.split(s: string, sep: string?, maxpieces: number?): { string }
```

With `maxpieces`, `split` returns at most that many pieces, and the last piece holds the rest of the string. Splitting once is
the common case:

```luau
const left, right = table.unpack(vals:split(" = ", 2))
```

Counting pieces matches the number of names the result is unpacked into. `maxpieces` must be a whole number of at least
`1`. A count no string can reach, like `math.huge`, is the same as no limit. Without `maxpieces`, `split` behaves as it
does today.

### Type system

The functions are typed as shown above. `s:startswith()` is a type error as well as a runtime error, because the first
needle of `startswith`, `endswith` and `contains` is a required parameter. The trims accept no strings, so
`s:trim()` typechecks.

## Compatibility

No new syntax or keywords. Luau code from <= 0.730 runs unchanged unless it passes `split` a third argument that
upstream ignores.

A polyfill that assigns its own `string.trim` (or similar) still replaces the builtin where the string table isn't
read-only. If its signature differs from the builtin's, it gets a type error.

These functions could be proposed upstream as they are.

## Drawbacks

- **Seven new names in the string library.** They appear in autocomplete and can't be used for something else later.
- **Token trimming differs from Python's `strip(chars)`.** `strip("\r\n")` in Python removes any `\r` or `\n`, while
  `trimend("\r\n")` removes only the pair. Someone coming from Python can get this wrong.
- **`split`'s `maxpieces` counts pieces, not splits.** Python's `split(sep, maxsplit)` and seal's `str.splitfront` count
  splits, so someone coming from either would write `split(" = ", 1)` to split once and get the whole string back as
  one piece.
- **Method calls stop honoring a replaced `string` function.** Code that assigns `string.sub = wrapper` at runtime
  (tracing, polyfills) no longer reaches the wrapper from `s:sub()`: a proven call uses the function imported at load,
  and an unproven builtin call tries the builtin first. `string.sub(s)` has always worked this way. A read-only string
  table, as in a sandbox, can't be affected.
- **Proofs trust other builtins.** `tostring(x)`, `type(x)` and `assert` are assumed to be the real ones. If an
  embedder replaces them with versions that break their contract, a "proven" receiver that isn't a string gets the
  `string` function's argument error instead of its own method.
- **Byte-based.** Because `contains` and the others compare bytes, equal-looking text in different Unicode encodings
  doesn't match. That belongs with Luwu's Unicode text handling work, not here.

## Alternatives

- **One `trim(s, mode)` function** with `"start"`, `"end"` and `"both"` instead of three functions. No mainstream
  language does this. It also can't combine with variadic trim strings, because a mode argument can't come after
  `...`.
- **`ltrim`/`rtrim` or `lstrip`/`rstrip`.** Short and Lua-like next to `gsub` and `gmatch`, but a one-letter difference
  is easy to miss when you're tired or quickly glancing over code. `trimstart`/`trimend` also match
  `startswith`/`endswith`.
- **`trimfront`/`trimback`** (seal's names). No language uses them for strings.
- **Trim strings as a set of characters** (Python, Go, C#, PHP). A set can't express multi-character tokens like
  `"\r\n"` or `"//"`. Tokens can express a set as one single-character token per character.
- **Trim strings in a table** (`trim(s, { "\r", "\n" })`). A table literal allocates every time it's evaluated unless
  the caller hoists it. Variadic arguments never allocate.
- **A single needle for `startswith` and friends.** Simpler, but checking several suffixes is common (`.luau` or
  `.luwu`). The variadic form costs nothing when a call passes one needle.
- **`split` counting splits** (Python's `maxsplit`, seal's `splitfront`), so `split(sep, 1)` splits once. It reads
  well for the common case, but every other mainstream language counts pieces (see Prior art). A piece count also
  matches the names the result is unpacked into, and counting splits has caused off-by-one bugs with seal's
  `splitfront` and `splitback` that a piece limit would have avoided.
- **Naming it `limit`** (Java, Ruby) or `length`. `limit` doesn't say what's counted, and `length` reads like the length of
  each piece. `maxpieces` says it's a maximum and that it counts pieces, and it's the counterpart of Python's
  `maxsplit`.
- **Not adding them.** Every project keeps writing the patterns in Motivation, with their traps.

## Future work

- **Native lowering of the fastcalls.** Native code calls the same fastcall functions as the interpreter. A call with
  one constant needle could instead compile to a length check and a compare (or a `memchr`) with no call at all.
- **Lints** suggesting these functions over the patterns they replace: `find(s, x, 1, true)` to `contains`,
  `gsub` with a literal pattern to `replace`, `match(s, "^%s*(.-)%s*$")` to `trim`.
- **Removing exactly one prefix or suffix** (Python's `removeprefix`).

## Prior art

| | trim | starts / ends / contains | literal replace |
|---|---|---|---|
| Python | `strip`, `lstrip`, `rstrip` (optional character set) | `startswith`, `endswith` (a string or a tuple), `in` | `replace(old, new, count)` |
| JavaScript | `trim`, `trimStart`, `trimEnd` | `startsWith`, `endsWith`, `includes` | `replaceAll` |
| Rust | `trim`, `trim_start`, `trim_end`, `trim_matches` (any pattern) | `starts_with`, `ends_with`, `contains` | `replace`, `replacen` |
| Go | `TrimSpace`, `Trim` (set of characters), `TrimPrefix`, `TrimSuffix` | `HasPrefix`, `HasSuffix`, `Contains` | `Replace(s, old, new, n)` |
| C# | `Trim`, `TrimStart`, `TrimEnd` (optional characters) | `StartsWith`, `EndsWith`, `Contains` | `Replace` |

Rust and JavaScript also use Unicode `White_Space` for their default trim. JavaScript also trims U+FEFF like this proposal.
`split`'s `maxpieces` counts pieces like Rust's `splitn`, Go's `SplitN`, Java's `split(regex, limit)`, C#'s
`Split(separator, count)`, Ruby's `split(pattern, limit)` and PHP's `explode`. Python's `maxsplit` counts splits
instead.

## Implementation details

- **`string.startswith`, `string.endswith` and `string.contains` are builtin fastcalls** (`LBF_STRING_STARTSWITH`,
  `LBF_STRING_ENDSWITH`, `LBF_STRING_CONTAINS`) when called through the `string` library. A needle that isn't a string
  falls back to the library function, which coerces numbers. Older runtimes without these builtins fall back to an
  ordinary call too, so the new builtin ids need no bytecode version.
- **Method calls are as fast as the function form.**
  - When the receiver is proven to be a string, `s:name(...)` compiles exactly as `string.name(s, ...)`, for every
    `string` function. Proven means a literal, an interpolated string, the result of a `string` function that returns
    a string, `tostring`/`type`/`typeof`/`table.concat`, a concatenation of those and number constants, an unwritten
    local holding one, or a local checked by `type(x) == "string"` in an `if` or `assert`. Under `--!trust`, a
    `string` annotation counts too.
  - Otherwise, a method call named after a builtin whose fast path takes only a string receiver (`byte`, `len`, `sub`,
    `startswith`, `endswith`, `contains`) compiles to that builtin's `FASTCALL1`, `FASTCALL2`, `FASTCALL2K` or
    `FASTCALL3` naming the receiver's register. The method call (`NAMECALL` and `CALL`) follows as the fallback, and a
    successful fastcall jumps over it. The generic `FASTCALL` doesn't work here: it reads its arguments from the
    `CALL`'s registers, and the receiver only lands there once `NAMECALL` has run.
  - A call with more than two arguments or a multret last argument stays a plain method call. `char` isn't on the list
    because its fast path takes a number.
  - A name the `string` library doesn't have stays a method call, so a typo still raises "missing method".
  - **A table or class method with one of these names costs almost nothing extra.** Its call tries the builtin first
    and misses. In native code the miss is one tag check in front of the builtin, so a class method named
    `startswith` or `len` runs within 0.2 to 0.5 ns of one with any other name (about 10 ns per call). Interpreted, the
    miss is a call into the builtin that returns at once, about 1 ns on a 15 ns call. A string receiver gets the
    function form's speed in exchange, so no name needs to be avoided.
  - One visible difference for proven receivers: a bad-argument error counts the receiver as argument 1, as the
    function form does, where a method call counted from the argument after it.
- Functions that change nothing return `s` itself without allocating.
- Whitespace is matched as exact UTF-8 byte sequences at either end. That needs no decoding and no lookbehind, because
  the lead bytes of the multi-byte whitespace characters (`C2`, `E1`, `E2`, `E3`, `EF`) are never continuation bytes.
  An invalid byte at an end stops trimming.
