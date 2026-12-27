# Destructuring

> **WIP: agent-written draft.** While the Luwu community grows, `integration` temporarily accepts agent-written RFCs as specifications for
> experimental features ([AI policy](https://luwu.org/development/ai-policy.html)). This RFC must be redesigned and rewritten primarily by humans
> before it's accepted.

Status: "Proposed"

FFlag: LuwuDestructuring

## Summary

Adds table, userdata, object, vector etc. destructuring as syntactical sugar.

The chosen syntax is:

```luwu
const .{x, y, z} = v
const .{zip, tar as .{gz as targz}} = require("@std/archive")
const fs.{readfile as rf, writefile as wf, path} = require("@std/fs")
```

## Motivation

We've wanted table destructuring for years. You currently have to write out every local binding multiple times,
and doing so is not fun. It also crowds up a lot of lines in file headers. Most languages have destructuring.

## Design

You can now take things out of bindings when you declare bindings. If there's an identifier to the left of the
`.` glyph then that becomes the variable name. This allows you to import smth, and then later on add things you
want to destructure just by using familar dot syntax but on the LHS of the binding instead of the RHS of the binding.

```luwu
const items = getitems() -- { Item }
-- 2 days later this got refactored into { store: string, items: { Item }, manager: Manager, sales: number.... }
const store_info.{store as store_name, items} = getitems()
```

We support destructuring in `local`, `const`, and `type` bindings, as well as `export type`, `export local` and
`export const`, as well as in loop variables of `for ... in` loops. `export .{x, y} = v` means `export const .{x, y} = v`,
and exports every name it binds. Note that `type` bindings *should* destructure a runtime binding from a `require`
call that magically contains types visible to the type system. We report a TypeError if a user incorrectly destructures
a runtime binding that does not contain types. Supplying a top level variable in the destructure
(`type Smth.{Ta, Tb} = smth`) is a syntax error, since such a type cannot exist.

A `local` or `const` bound to a class a required module exports also brings in the class's type under the same name,
so `const geometry.{Point} = require("./geometry")`, `local Point = geometry.Point` and
`local Point = require("./geometry").Point` all make `Point` usable as a type without a separate
`type .{Point} = geometry`. A type already declared under that name in the same scope wins. An exported binding
(`export const .{Point} = require("./geometry")`) exports the type too.

A module exports a class's type whether it writes `export class Point`, `return { Point = Point }` or
`return .{Point}`: a class in the table a module returns is exported under the table's key.

A required module a module exports as a value (`export t = require("@self/t")`, or in the table it returns) still has its
types: `const .{Cat} = hub.t`, `hub.t.Cat(4)`, `const m = hub.t` then `m.Age`, and `type .{Age} = hub.t` all see
`t`'s types.

<!-- WIP: agent-written draft of `.{...}` construction. Audit the wording before it leaves WIP. -->

### Building tables with `.{...}`

`.{...}` also works on the right-hand side, where it builds a table instead of taking one apart. A bare name becomes a
field of the same name holding that name's value, and `key = value` works like in any table:

```luwu
local name, email = "ann", "ann@example.com"
local user = .{name, email, created = os.time()}
-- local user = { name = name, email = email, created = os.time() }

return .{new, parse, from_string} -- module exports without writing every name twice
```

There are no list items in `.{...}`: a bare name is always a field, so `.{x}` can never quietly become an array the way
`{x}` would. Use `{...}` for list items and `[key]` fields. `as` only renames when destructuring; to build a field
under another name, write `key = value`.

Like `{...}` and strings, `.{...}` can be a function's only argument without parentheses, so a POD class constructs
straight from locals named after its fields:

```luwu
class Color
    r: number
    g: number
    b: number
end

local r, g, b = 255, 128, 0
local orange = Color.{r, g, b} -- Color { r = r, g = g, b = b }
```

This compiles exactly like `Color { r = r, g = g, b = b }`. It's for classes without a primary constructor, which take
their fields as a table; a primary constructor takes positional arguments.

The same `.{x, y}` means the same fields on both sides: `local .{x, y} = p` takes them out of `p`, and `Point.{x, y}`
puts them into a new `Point`. Since `name.{...}` on the right-hand side is a call, `t.{x, y}` can't also mean "a new
table with `t`'s `x` and `y`".

<!-- /WIP -->

<!-- WIP: agent-written draft of positional patterns. Audit the wording before it leaves WIP. -->

### Positional patterns with `.(...)`

`.(a, b)` destructures by position instead of by name. An object of a class that can be made as `Cat(name, age)` can be
destructured in the same shape:

```luwu
class Cat(name: string, age: number) end

const .(taz_name, taz_age) = Cat("Taz", 12)
```

A positional pattern on an object reads the fields its class's primary constructor takes, in the constructor's order.
That holds even when the class body restates the parameters in another order. Fewer names than parameters is fine. A
class without a primary constructor (a POD class, or one with `__init`) can't be destructured positionally, and neither
can a position past the constructor's last parameter: both raise at runtime, the way reading a field an object doesn't
have does, and both are type errors. A private field is read with the same rules as reading it by name. A position that
holds `nil` (a bundle can) binds `nil`: the pattern checks the value's shape, not its values.

Each element reads the value's position the way `cat.1` does, and `cat.1` works outside patterns too:

```luwu
print(Cat("Nanuk", 2).1) -- Nanuk
const .{ 2 as age } = Cat("Nanuk", 2)
```

Tables don't have positions. `t.3` and `const .(a) = t` are type errors and raise at runtime, suggesting `t[3]`.

### Array patterns with `.[...]`

`.[a, b]` reads `value[1]` and `value[2]`. A missing element is `nil`, like any table read:

```luwu
const .[a, b, c] = { "Hi", "there" } -- a = "Hi", b = "there", c = nil
```

By-name patterns also take computed keys, which need `as`: `const .{ [1] as head, ["content-type"] as kind } = t`.

The three patterns read the way their access syntax does, and work wherever it works:

| pattern | reads | works on |
|---|---|---|
| `.{x, y}` | `v.x`, `v.y` | anything indexable by name |
| `.(a, b)` | `v.1`, `v.2` | bundles, classes with a primary constructor |
| `.[a, b]` | `v[1]`, `v[2]` | anything indexable by number |

Positional patterns go anywhere `.{...}` patterns do, nest in each other, and take a name and annotations the same way:
`local pair.(first: number, .(x, y), entry.{kind}) = t`, `const .{pos as .(x, y)} = u`,
`for _, .(key, value) in entries do`. An element is a binding already, so there's no `as`.

A type test can destructure the same way, without the dot after the class. The pattern binds the values for the branch
the test guards:

```luwu
if fs.read(p) is Ok(content) then
    print(content)
end

const data = match fs.read(p)
    case is Ok(content) then do
        print(content)
        give content
    case is Err(err) then error(err)
    else error("unreachable")
```

Every pattern in a type test comes after `is`, where `Ok(content)` can't be a call.

*See [Pattern Matching](control-flow/pattern-matching.md).*

#### Building bundles with `.(...)`

Where a value goes, `.(a, b)` builds a bundle of its values, the way `.{x, y}` builds a table. A bundle has any number
of values, and `b.1` reads its first.

```luwu
const .(name, age) = do
    -- ... a bunch of logic
    give .(got_name, got_age) -- a bundle of two values
```

A pair that's destructured right where it's built, like this one, is never created. The compiler keeps each value in a
register of its own, and it costs nothing at runtime.

<!-- /WIP -->

<!-- WIP: agent-written draft of glob destructuring. Audit the wording before it leaves WIP. -->

### Listing a value's names with `.{ * }`

You can write `.{ * }` to find out which names a value has. It never binds those names. Running it always raises
an error with the pattern to paste in its place:

```luwu
const chimera = { plain = 1, select = 2, ["content-type"] = 3, ["end"] = 4 }
const .{ * } = chimera
```

```text
glob destructure: paste this to bring all the values in 'chimera' into scope:
const .{ ["content-type"] as content_type, ["end"] as end_, plain, select as chimera_select } = chimera
```

The type checker reports the same error from the value's type, before the code runs. Because `.{ * }` already has an error, names
used after it in the same scope aren't reported as unknown variables.

`.{ * }` goes anywhere a `.{...}` pattern does, including loops and nested patterns. You can also use it to finish a
pattern you started. With `.{ plain, * }`, the error keeps `plain` and lists the rest in place of the `*`.

`.(*)` and `.[*]` give the same error for positions and array items. It writes the pattern that fits the value:
`.(*)` on a table gives a `.{...}` pattern. In these two patterns the `*` goes last, as in `.(name, *)`.

Names are sorted, and a key that can't be used as a variable is renamed with `as`:

| key | renamed to |
|---|---|
| not a name, like `content-type` | `content_type`, or `contentType` when most of the file's locals with several words are camelCase |
| a keyword, like `end` | `end_` |
| a builtin global, like `select` | `chimera_select`, after the variable, module, or key the value comes from |
| one whose new name is taken | the same name with a number, like `content_type_2` |

What the error lists depends on the value:

- An array gets an array pattern with up to five items, and the error says how many are left.
- An object gets the members this code can read. Private members are listed only inside the class. `.(*)` lists its
  positions up to the first private one, because a pattern can't skip a position.
- A table also gets the names in the tables behind its `__index`. An empty table whose `__index` is a function, or whose metatable is
  locked, gets an error saying that the names can't be listed.
- An opaque class, object, table, or userdata gets an error saying that the names can't be listed. Code inside the class gets
  the same error because its callers can catch it.
- `nil`, an empty table, or a number has nothing to list, and the error says so.
- A loop gets the names of the first item, and the error says that later items can have other names. A loop over nothing doesn't raise.
- A value with more than 64 names gets the first 64, and the error says how many are left.

When the value is written out as a table, like `const .{ * } = { a = 1 }`, the error has the pattern to put in place of `.{ * }` and
doesn't repeat the statement.

Reading the names never runs a metamethod.

<!-- /WIP -->

## Compatibility

This is not compatible with Luau 0.730, but may be partially compatible with upstream Luau because it's based on VIG's RFC.

One thing we've added that they haven't added yet: you can qualify the top value as the identifier to the left of the `.`

## Drawbacks

- It's symbol soup
- May be confusing to read left to right, especially `as` with their own patterns.

## Alternatives

Use any of the previous syntaxes proposed in Luwu and Luau: `const x, y, z from t` (which is really clean),
`local { .x, .y } = t` which was accepted and then later reverted by Luau, etc.

## Future work (optional)

Probably don't want to support in parameters because default values will be very wonky.
Also it would be very confusing.

## Prior art (required only for syntax and semantics changing RFCs)

JS, Zig, Rust, everyone except Lua.

## Implementation details (optional)

Parser only probably.
