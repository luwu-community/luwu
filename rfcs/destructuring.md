# Destructuring and Restructuring

> **WIP: agent-written draft.** While the Luwu community grows, `integration` temporarily accepts agent-written RFCs as specifications for
> experimental features ([AI policy](https://luwu.org/development/ai-policy.html)). This RFC must be redesigned and rewritten primarily by humans
> before it's accepted.

Status: Implemented (Flagged)

FFlags:

- LuwuDestructuring

Interactions with other features:

- LuauExportValueSyntax (exporting the bindings of a pattern)
- DebugLuwuFinalBindings (exported bindings are final)
- LuwuClasses (destructuring and restructuring objects, and re-exporting classes with their types)
- DebugLuwuBundles (destructuring bundles, and building them with `.(a, b)` instead of `bundle.pack`)
- DebugLuwuMatchExpressions (destructuring in `is` and `match`)

## Summary

Adds destructuring to take values out of any type that can be indexed by key or by field, such as tables, objects, bundles, vectors, and userdata. It
works in declarations, exports, loops, and pattern matching:

```luwu
const .{ x, y, z } = v
const .{ zip, tar as .{ gz as targz } } = require("@std/archive")
const fs.{ readfile as rf, writefile as wf, path } = require("@std/fs")
```

Also adds restructuring. The same syntax on the right of the `=` builds tables, objects, and [bundles](./bundles.md) out of
bindings:

```luwu
const user = .{ name, email }
const orange = Color.{ r, g, b }
const size = .(width, height)
```

## Motivation

We've wanted table destructuring for years. You currently have to write out every local binding multiple times,
and doing so is not fun. It also crowds up a lot of lines in file headers. Most languages have destructuring.

## Design

Destructuring takes a value apart and gives each part you name a binding, all in one declaration. Restructuring is the reverse, and builds a value out
of bindings. Both use the same syntax.

### Destructuring

We allow destructuring to take values out of any type that can be indexed by key or by field:

```luwu
const .{ x, y } = v                       -- const x, y = v.x, v.y
const .(width, height) = size             -- const width, height = size.1, size.2
const .[first, second] = items            -- const first, second = items[1], items[2]

const .{ x: number, y: number } = v       -- const x: number, y: number = v.x, v.y
```

We chose this syntax because users already know the dot as the way to access things, and destructuring reuses it in a slightly different form. We find
it more readable than JavaScript's `const { x, y } = v`, which can be very confusing the first time you see it.

The whole value can have a name too. Code that already uses the value stays the same when a declaration starts to destructure it:

```luwu
const items = getitems() -- { Item }
-- 2 days later this got refactored into { store: string, items: { Item }, manager: Manager, sales: number, ... }
const store_info.{ store as store_name, items } = getitems()
```

Loops can destructure each item:

```luwu
for _, .{ name, price } in items do
    print(`{name} costs {price}`)
end
```

- A missing key or array element binds `nil`, like indexing the table does. It is a type error when the type checker knows that the key is missing.
- `.(a, b)` works on bundles and on objects of classes with a primary constructor. A position past the last one raises an error.
- A declaration with a pattern has one pattern and one value.
- Function parameters can't be patterns.

#### Renaming with `as`

`as` replaces the name on its left with what is on its right. The right side can be a new name, or a pattern that takes the value apart:

```luwu
const .{ readfile as rf } = fs                -- binds rf
const .{ ["max hp"] as hp } = stats           -- binds hp

const .{ position.{ x, y } } = player         -- binds position, x, and y
const .{ position as .{ x, y } } = player     -- binds x and y
const .{ position as pos.{ x, y } } = player  -- binds pos, x, and y
```

- The left side is a key and never a binding. `readfile` and `position` aren't bound after an `as`.
- A key in brackets needs an `as`, because it has no name to bind.
- `position as .{ x, y }` can look like it's missing a name. The name is left out on purpose, because nothing is bound to the whole `position`.

A name in front of a pattern always binds the whole value. `position.{ x, y }` binds `position` just like `const fs.{ readfile }` binds `fs`. The `as`
form is for code that doesn't need the whole value. We didn't use JavaScript's `position: { x, y }` for it because `:` is for type annotations in
Luwu. `position = .{ x, y }` would assign to the right side, and everywhere else, `=` assigns to the left side.

### Importing types

Destructuring a required module also imports the types that have the same names as the values:

```luwu
-- shapes.luwu
export class Point
    x: number = 0
    y: number = 0
end

export type Config = { debug: boolean }
export Config = { debug = false }

export type Size = number
```

```luwu
const shapes.{ Point, Config as Settings } = require("./shapes")
type .{ Size } = shapes

const origin: Point = Point {}
const settings: Settings = { debug = true }
const width: Size = 20
```

- This works for every exported type, including classes and traits. `as` renames the type together with the value.
- The value on the right can be a `require` call or a binding that holds the module.
- A type that the scope already declares with the same name is kept, and the module's type isn't imported.
- `type .{...}` imports types that have no value with the same name, such as `Size`. The module has to be in a binding or a field first.
- `type Smth.{ Size } = shapes` is a syntax error, because there is no type for `Smth` to name.

### Exports and re-exports

A module can re-export values straight out of a module that it requires. Chimera's `components` module collects the components from its files this
way:

```luwu
export .{
    Row,
    Column,
    Grid,
} = require("@self/layout")

const code = require("@self/code")
export .{ CodeBlock, Code } = code
export type .{ Language } = code
```

Users of Chimera only need to require one module:

```luwu
const .{ Row, CodeBlock } = require("@chimera/components")
```

- Each name in the pattern is exported, and so is the name of the whole value if it has one.
- Because exported bindings are final, the bindings exported from destructuring are also final. Functions above a re-export can use its names, and no
  other top-level binding can have the same name.
- Types with the same names are exported too. `Row` and `CodeBlock` are classes, and other modules can use both as types.
- `export type .{...}` exports the types that have no value with the same name.

### Restructuring

Restructuring builds a value out of bindings with the syntax that takes it apart:

```luwu
class Color
    r: number
    g: number
    b: number
end

const user = .{ name, email, created = os.time() } -- { name = name, email = email, created = os.time() }
const orange = Color.{ r, g, b }                   -- Color { r = r, g = g, b = b }
const size = .(width, height)                      -- a bundle of two values
```

Write `key = value` to give a field a different name or value, because `as` only works when taking a value apart. `.{...}` only builds named fields.
Use a normal table for array elements and `[key]` entries.

The [bundles RFC](./bundles.md) adds bundles and the function `bundle.pack`. We add `.(a, b)` as syntax for calling it. A bundle carries several
values through a place that takes one value. Here, each branch gives another size for an image that has to fit in a frame:

```luwu
const .(width, height) = do
    if image.width <= frame.width and image.height <= frame.height then
        give .(image.width, image.height)         -- keep the size
    end

    const ratio = image.width / image.height
    if ratio > frame.width / frame.height then
        give .(frame.width, frame.width / ratio)  -- fill the width
    end
    give .(frame.height * ratio, frame.height)    -- fill the height
```

We encourage this because it doesn't allocate a bundle. At `-O1` and above, the compiler writes both values straight into `width` and
`height`. It can do this for up to 12 values, as long as every `give` has the same number of values.

Put parentheses around a call to one of your functions when it's the last value, as in `.(width, (find_height(width)))`. Without them, the bundle
takes every value that the function returns, and the compiler may have to build it.

### Pattern matching

We also allow destructuring in [pattern matching](./control-flow/pattern-matching.md). The bindings only exist in the branch that the test guards:

```luwu
const area = match shape
    case Circle(radius) then math.pi * radius ^ 2
    case Rectangle { width, height } then width * height
    case .(width, height) then width * height
    else 0
```

- `match` doesn't need `is` before a pattern. An `if` does: `if shape is Circle(radius) then`.
- There is no `.` between a class and its pattern.
- A field can be destructured further: `case Player { position.{ x, y } }`.
- A test is stricter than a declaration. `case .(a, b)` only matches a bundle of exactly two values, and `case { name }` only matches a table
  that has a `name`.
- `.[a, b]` can't be used in a test.

### We do not support glob destructuring

In other languages, a glob destructure typically imports all bindings in a module. We don't support this for a few reasons:

- The compiler can't see other files yet, and any glob import that works at compile time depends on that. We're working on it for multi-file modules
  (MFM). Until then, the compiler would have to look for names that the file uses but never defines, and guess that they come from the glob.
- A glob would likely clobber the globals that an embedder provides, because the file doesn't define those either.
- A misspelled name would look like one more name from the glob.
- Someone who reads `area(square)` in the example below can't tell where either name comes from.

```luwu
const .{ * } = require("./shapes") -- not allowed

print(area(square)) -- from the glob, or misspelled?
print(workspace)    -- from the glob, or a global from the embedder?
```

This would be pretty cursed. [Globs in other languages](#globs-in-other-languages) have replaced variables that the code already had, hidden where a
name comes from, and made code slower. Dynamic languages have had the worst of it:

- **JavaScript:** a new array method called `values` broke websites that used `with` and had a variable named `values`.
- **PHP:** `extract` overwrites existing variables by default.
- **Python:** `from module import *` confuses readers and tools, because neither can tell which names it brings in.

Well actually, `.{ * }` does parse. It always raises an error, and the error writes the pattern for you:

```luwu
const chimera = { plain = 1, select = 2, ["content-type"] = 3, ["end"] = 4 }
const .{ * } = chimera
```

```text
glob destructure: paste this to bring all the values in 'chimera' into scope:
const .{ ["content-type"] as content_type, ["end"] as end_, plain, select as chimera_select } = chimera
```

This gives you the convenience of a glob while you write the code, and every name is still visible to the next person who reads it.

- The type checker reports the same error before the code runs when it knows the value's type.
- `.{ plain, * }` keeps the names you remembered and writes the rest.
- `.(*)` lists the positions of a bundle or object. `.[*]` lists the first five elements of an array.
- A key that isn't a name, such as `content-type` or the keyword `end`, is renamed with `as`. So is a key that would hide a builtin, such as `select`.
- An object only lists the members that the code can access.
- An opaque class, object, table, or userdata gets an error saying that the names can't be listed. Code inside the class gets
  the same error because its callers can catch it.
- In a loop, the error lists the names of the first item.
- The error lists at most 64 names and says how many are left out.

## Compatibility

The patterns were syntax errors before, and no valid program changes meaning. Luau can't run code that uses the patterns.
[Upstream's destructuring RFC](https://github.com/luau-lang/rfcs/pull/260) is still open and uses a different syntax.

## Drawbacks

- It's symbol soup.
- Patterns may be confusing to read left to right, especially `as` with a pattern after it.
- The names come before the value. While you type them, the editor doesn't know what they come from and can't suggest any. luwu-lsp works around this
  with a snippet: `const .` completes to `const .{} = `, you type the value first, and Tab goes back into the braces.
- If upstream accepts a different syntax, code that destructures can't be shared between Luwu and Luau.

## Alternatives

### `const x, y from t`

The Luwu community discussed this syntax first. MoonScript has a similar `import a, b from t`, and it's really clean:

```luwu
const x, y, z from v
const readfile as rf, writefile as wf from fs
```

- `from` only works in a statement. Loops would need a different syntax.
- A pattern can't go inside another pattern.
- The syntax doesn't show whether a name reads `v.x`, `v.1`, or `v[1]`.

### A dot on every key

Luau [accepted `local { .a, .b } = t`](https://github.com/luau-lang/rfcs/pull/24) in 2024, then removed the RFC the next month without
implementing it:

```luau
local { .name, .age as cat_age } = cat
```

A [later RFC](https://github.com/luau-lang/rfcs/pull/130) in 2025 put another dot in front of the braces. A name without a dot was an
array element:

```luau
local .{ .name, first, ["@bar"] as bar } = t -- t.name, t[1], t["@bar"]
```

Taking values out by name is the most common use, and both syntaxes need an extra dot for every name. In the second one, `.{ cats }` and `.{ .cats }`
are both allowed and mean different things. We write the dot once.

### Braces without a dot

`local { a, b } = t` was proposed for Luau in [2022](https://github.com/luau-lang/luau/pull/629) and
[2026](https://github.com/luau-lang/rfcs/pull/223). It looks like JavaScript's destructuring, and nothing in it shows that
values are being accessed.

- `{ a, b }` builds an array everywhere else in the language. A reader can't tell whether the pattern reads `t.a` or `t[1]`.
- `const { a, b }` is already a call to a function named `const`.

### A name after the pattern

We considered `const .{ file, dir } as fs = require("@std/fs")` for naming the whole value. Every other binding starts with its name, and `as` would
have two jobs: renaming a key and naming the whole value. We put the name in front instead.

### The value before the pattern

Rust's `use std::fs::{read, write as w};` puts the names after the path that they come from. We could do the same:

```luwu
const require("@std/fs").{ readfile, writefile as wf }
const player.position.{ x, y }

use require("@std/fs").{ readfile, writefile as wf } -- with a new keyword
```

Autocomplete would work without a snippet that jumps backwards, because the editor already knows the value when you start typing the names.

We still chose to put the pattern first:

- `const fs.{ readfile }` could mean "take `readfile` out of `fs`" or "name the whole value `fs`". Only one of them can have this syntax.
- A loop has no value to put before the pattern: `for _, .{ name, price } in items do`.
- Every other declaration has its names on the left of the `=` and its value on the right.

### Upstream's open RFC

The current version of [upstream's RFC](https://github.com/luau-lang/rfcs/pull/260) uses table constructors as patterns:

```luau
const { fieldA = bing, fieldB = bong } = t
const { buf = buf, cursor = cursor } = state
const { x, y, z } = array
```

We chose `.{...}` instead:

- Upstream's pattern writes a name twice to keep it, as in `buf = buf`. Not having to repeat names is the main reason we want destructuring.
- `const { x = x }` also reads as a call to a function named `const`. The parser has to look ahead to the matching `}` and the `=` after it to tell
  them apart. Upstream lists this as the main drawback of its RFC. The `.` tells our parser right away.
- `fieldA = bing` assigns to the name on the right. Everywhere else, `=` assigns to the name on the left.
- Upstream chose its syntax because tables are taken apart the way they are built. Restructuring gives us the same symmetry with `.{ x, y }`.
- Our patterns look like the syntax that reads the value. `.{ x }` reads `v.x`, `.(a)` reads `v.1`, and `.[a]` reads `v[1]`.
- Upstream's pattern can't name the whole value or take types out of a module.

Upstream's RFC lists `.{...}` as its alternative.

## Future work

We probably don't want to support this in parameters because default values will be very wonky.
Also, it would be very confusing.

## Prior art

Our syntax was inspired by [the original version of upstream's RFC](https://github.com/luau-lang/rfcs/blob/0de1bca1bc/docs/destructuring.md) by
Vighnesh Vijay. That version already had `.{...}`, `as`, and nested patterns.

The `.` in front of the braces goes back to [a 2025 RFC](https://github.com/luau-lang/rfcs/pull/130) by cameronpcampbell. It had a second dot on each
name, and deviaze [suggested](https://github.com/luau-lang/rfcs/pull/130#issuecomment-3114472419) writing `.{ name, age }` without the extra dots.

### Globs in other languages

We looked at other languages that can bring all the names of a value or module into scope, and found problems in every one. JavaScript, Python, and
Zig have since removed or restricted the feature. The manuals and guides of the others warn about it.

Dynamic languages:

- **JavaScript:** `with (obj)` looks up every name in the object first. A new array method, `values`,
  [broke websites](https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Symbol/unscopables) that had a variable named
  `values`. JavaScript had to add `Symbol.unscopables` to hide such methods from `with`. `with` also
  [makes optimization impossible](https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Statements/with), and strict mode
  doesn't allow it.
- **PHP:** `extract($array)` makes a variable for each key, and overwrites existing variables by default. The manual
  [warns against using it on untrusted data](https://www.php.net/manual/en/function.extract.php), such as user input.
- **Python:** `from module import *` was allowed in functions until Python 3 [removed that](https://docs.python.org/3/whatsnew/3.0.html).
  [PEP 8](https://peps.python.org/pep-0008/) says to avoid it at the top of a file too, because it confuses readers and tools.
- **R:** `attach(data)` copies a value's names into the search path. The manual says that this
  [can lead to confusion](https://stat.ethz.ch/R-manual/R-devel/library/base/html/attach.html) and that people often forget to detach.
- **Nix:** `with value;` at the top of a file is [advised against](https://nix.dev/guides/best-practices), because tools can't tell which names are in
  scope. With more than one `with`, readers can't either.

Static languages know the names at compile time and still have problems:

- **C++:** `using namespace` causes name clashes. The C++ Core Guidelines
  [don't allow it at global scope in a header](https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines#Rs-using-directive), because every file
  that includes the header gets the names.
- **Zig:** `usingnamespace` was [removed](https://ziglang.org/download/0.15.1/release-notes.html). People and tools can now trace every name to its
  import.
