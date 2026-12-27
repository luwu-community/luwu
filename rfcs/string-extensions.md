# String Extensions

> **Agent-written, reviewed by a human.** While the Luwu community grows, `integration` temporarily accepts agent-written RFCs as specifications
> for experimental features ([AI policy](https://luwu.org/development/ai-policy.html)). This RFC still has to be redesigned and rewritten primarily by
> humans before it's accepted.

Status: Implemented (Flagged)

FFlag: LuwuStringExtensions

## Summary

Add these functions to the string library:

- `string.trim`
- `string.trimstart`
- `string.trimend`
- `string.startswith`
- `string.endswith`
- `string.contains`
- `string.replace`
- `string.cutstart`
- `string.cutend`

Also add an optional `maxpieces` argument to `string.split`. None of these use patterns.

## Motivation

In Luau, it's really annoying to check how a string starts or ends, search it, trim it, or replace part of it. The
string library has no function for most of these jobs. You have to work out each one from `sub`, `find`, `match`, and
`gsub`:

```luau
local starts = string.sub(s, 1, #prefix) == prefix
local ends = string.sub(s, -#suffix) == suffix -- false for an empty suffix, unless s is empty too
local has = string.find(s, needle, 1, true) ~= nil
local trimmed = string.match(s, "^%s*(.-)%s*$")
local replaced = string.gsub(s, old, new)
```

You could wrap these in helper functions, but people mostly don't. They write the expression out by hand where they
need it, or give up and use whatever is close enough: a plain `find`, a `gsub`, or a `match` pattern. Those shortcuts
have traps:

- **`gsub` and `match` take patterns.** Users often forget to escape dots, percent signs, and other magic characters in
  strings that represent file paths or user input.
- **`find` takes a pattern too** unless you pass `true` as its fourth argument.
- **`%s` only matches ASCII whitespace.** A no-break space or a byte order mark survives the usual trim pattern.
- **Removing a repeated suffix takes a loop** that's easy to get off by one.

Every mainstream language has these functions, and people coming to Luwu expect them.

String method calls need fixing too. People have avoided writing `s:sub(1, 3)` for years because it was twice as
slow as `string.sub(s, 1, 3)`.

## Design

We are adding nine new functions to the `string` standard library alongside reducing the method call overhead of
string library functions called through the string metatable.

All of these are byte-based and literal: arguments are never patterns. You can also call each one as a method, as in `s:trim()`
or `s:startswith("x")`. Luwu's `Text` class, a UTF-8 string buffer, will also have all of these functions.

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

For parity with the same functions in other languages such as Python, JavaScript, Rust, and Go, an empty string matches
anything: `s:startswith("")` is `true`.

Comparing bytes is correct for UTF-8 text: a valid UTF-8 string can't match in the middle of a character.

### `string.trim`, `string.trimstart`, `string.trimend`

```luau
string.trim(s: string, ...: string): string
string.trimstart(s: string, ...: string): string
string.trimend(s: string, ...: string): string
```

`trim` removes from both ends of `s`, `trimstart` from the start only, and `trimend` from the end only.

To remove a single prefix or suffix, use [`cutstart` or `cutend`](#stringcutstart-stringcutend) instead.

With one or more needles, they:

- remove only those needles, until none of them is left at the end being trimmed;
- remove the first given needle that matches at each step;
- treat each needle as a whole token and not a set of characters (pass `"\r", "\n"` to remove either one);
- leave whitespace alone unless a needle names it;
- ignore empty needles.

```luau
print(("--title--"):trim("-"))          --> "title"
print(("/usr/local/"):trimend("/"))     --> "/usr/local"
print(("line\r\n\r\n"):trimend("\r\n")) --> "line"
print(("line\n"):trimend("\r\n"))       --> "line\n"
print(("line\r\n\n"):trimend("\r", "\n")) --> "line"
```

With zero needles, they remove:

- every character with the Unicode [`White_Space` property](https://en.wikipedia.org/wiki/Whitespace_character#Unicode);
- U+FEFF, the byte order mark (it isn't whitespace, but it's never wanted at either end of text).

Trailing `nil` arguments don't count as needles: `s:trim(nil)` removes whitespace like `s:trim()`.

```luau
print(("  hello  "):trim())          --> "hello"
print(("\u{FEFF}name,age\r\n"):trim()) --> "name,age"
print(("  hello  "):trimend())       --> "  hello"
```

### `string.cutstart`, `string.cutend`

```luau
string.cutstart(s: string, prefix: string, ...: string): string
string.cutend(s: string, suffix: string, ...: string): string
```

Use these to remove exactly one prefix or suffix. Each one:

- removes one copy of the first given needle that matches;
- returns `s` unchanged when no needle matches;
- requires at least one needle;
- ignores empty needles.

```luau
print(("backup.tar.gz.gz"):cutend(".gz"))   --> "backup.tar.gz"
print(("--flag"):cutstart("-"))             --> "-flag"
print(("init.luau"):cutend(".luwu", ".luau")) --> "init"
```

### `string.replace`

```luau
string.replace(s: string, old: string, new: string, max: number?): string
```

Replaces at most `max` instances of `old` in `s` with the plain replacement string `new` (every instance when `max` is
`nil`). It works left to right without overlapping matches. `old` is literal too:

```luau
print(("a.b.c"):replace(".", "/"))          --> "a/b/c"
print(("100%"):replace("%", " percent"))    --> "100 percent"
print(("aaaa"):replace("a", "b", 2))        --> "bbaa"
print(("aaa"):replace("aa", "b"))           --> "ba"
```

Because it returns only the new string, unlike `gsub`, `table.insert(t, s:replace(a, b))` works. It raises an error on an
empty `old`: inserting `new` between every byte would split UTF-8 characters and is never what's meant. It also raises an
error on a negative, fractional, or NaN `max`. A `max` of `0` returns `s` unchanged, and a `max` no string can reach, like
`math.huge`, replaces every occurrence.

### `string.split`'s `maxpieces` argument

```luau
string.split(s: string, sep: string?, maxpieces: number?): { string }
```

With `maxpieces`, `split` returns an array of at most that many elements. The last element holds the rest of the string,
separators included. For example, pass `2` to split a string once:

```luau
const left, right = table.unpack(vals:split(" = ", 2))
```

`maxpieces` counts the elements in the resulting array and not the number of splits. We went back and forth between the two
and picked elements because that's what most other languages do: Rust, Go, Java, C#, Ruby, and PHP all count elements. The
exception is Python, whose `maxsplit` counts splits. A count of elements also matches the number of names you unpack the
array into, like `left` and `right` above. Counting splits has caused off-by-one bugs with seal's `splitfront` and
`splitback`.

`maxpieces` must be a whole number of at least `1`. Passing `math.huge` or another count that no string can reach is the
same as passing no limit. `split` without `maxpieces` behaves as it does today.

### Type system

The functions are typed as shown above. The `prefix`, `suffix`, and `needle` parameters are intentionally required to make you
pass at least one string to `startswith`, `endswith`, and `contains`. Calling `s:startswith` with zero arguments is both a
type error and a runtime error. You can call `s:trim()` with zero needles.

## Compatibility

No new syntax or keywords. Luau code from <= 0.730 runs unchanged unless it passes `split` a third argument that
upstream ignores.

A polyfill that assigns its own `string.trim` (or similar) still replaces the builtin where the string table isn't
read-only. If its signature differs from the builtin's, it gets a type error.

These functions could be proposed upstream as they are.

## Drawbacks

- **Nine new names in the string library.** They appear in autocomplete and can't be used for something else later.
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
- **A `max` argument on the trims** instead of `cutstart` and `cutend`. The needles are variadic and nothing can follow `...`.
  Putting `max` before them would let the second argument be a number or a string.
- **`removeprefix`/`removesuffix`** (Python) for `cutstart` and `cutend`. The names are long, and `cutstart`/`cutend` match
  `trimstart`/`trimend`.
- **A single needle for `startswith` and friends.** Simpler, but checking several suffixes is common (`.luau` or
  `.luwu`). The variadic form costs nothing when a call passes one needle.
- **`split` counting splits** (Python's `maxsplit`, seal's `splitfront`). Writing `split(sep, 1)` to split once reads well
  for the common case. The `string.split` section under Design says why we count elements.
- **Naming it `limit`** (Java, Ruby) or `length`. `limit` doesn't say what's counted, and `length` reads like the length of
  each piece. `maxpieces` says it's a maximum and that it counts pieces, and it's the counterpart of Python's
  `maxsplit`.
- **Leaving the functions out.** Code would still write out the expressions in Motivation and hit the same traps.

## Prior art

| | trim | remove one prefix / suffix | starts / ends / contains | literal replace |
|---|---|---|---|---|
| Python | `strip`, `lstrip`, `rstrip` (optional character set) | `removeprefix`, `removesuffix` | `startswith`, `endswith` (a string or a tuple), `in` | `replace(old, new, count)` |
| JavaScript | `trim`, `trimStart`, `trimEnd` | none | `startsWith`, `endsWith`, `includes` | `replaceAll` |
| Rust | `trim`, `trim_start`, `trim_end`, `trim_matches` (any pattern) | `strip_prefix`, `strip_suffix` | `starts_with`, `ends_with`, `contains` | `replace`, `replacen` |
| Go | `TrimSpace`, `Trim` (set of characters) | `CutPrefix`, `CutSuffix`, `TrimPrefix`, `TrimSuffix` | `HasPrefix`, `HasSuffix`, `Contains` | `Replace(s, old, new, n)` |
| C# | `Trim`, `TrimStart`, `TrimEnd` (optional characters) | none | `StartsWith`, `EndsWith`, `Contains` | `Replace` |

Several behaviors in this proposal match or borrow from what other languages already do:

- **Default trim:** Rust and JavaScript also trim the Unicode `White_Space` property. JavaScript trims U+FEFF too.
- **`cutstart` and `cutend`:** the names come from Go's single-removal functions `CutPrefix` and `CutSuffix`.
- **`maxpieces`:** Rust's `splitn`, Go's `SplitN`, Java's `split(regex, limit)`, C#'s `Split(separator, count)`,
  Ruby's `split(pattern, limit)`, and PHP's `explode` also count pieces. Python's `maxsplit` counts splits.

## Implementation details

- **`string.startswith`, `string.endswith` and `string.contains` are builtin fastcalls** (`LBF_STRING_STARTSWITH`,
  `LBF_STRING_ENDSWITH`, `LBF_STRING_CONTAINS`) when called through the `string` library. A needle that isn't a string
  falls back to the library function, which coerces numbers. Older runtimes without these builtins fall back to an
  ordinary call too, so the new builtin ids need no bytecode version.
- **Method calls are as fast as the function form.**
  - When the receiver is proven to be a string, `s:name(...)` compiles exactly as `string.name(s, ...)`, for every
    `string` function. Proven means a literal, an interpolated string, the result of a `string` function that returns
    a string, `tostring`/`type`/`typeof`/`table.concat`, a concatenation of those with number constants, an unwritten
    local holding one, or a local checked by `type(x) == "string"` in an `if` or `assert`. Under
    [`--!trust`](trust-performance-directive.md), a `string` annotation counts too.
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
