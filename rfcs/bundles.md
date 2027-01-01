# Bundles

> **WIP: agent-written draft.** While the Luwu community grows, `integration` temporarily accepts agent-written RFCs as specifications for
> experimental features ([AI policy](https://luwu.org/development/ai-policy.html)). This RFC must be redesigned and rewritten primarily by humans
> before it's accepted.

Status: Implemented (Flagged)

FFlags:

- DebugLuwuBundles

Interactions with other features:

- LuwuClasses and DebugLuwuBuiltinClasses (bundles are [builtin classes](./classes/builtin-classes-and-traits.md))
- LuwuDestructuring (the `.(a, b)` syntax and taking bundles apart)
- DebugLuwuMatchExpressions (testing for a bundle with `is` and `match`)

## Summary

Adds bundles, immutable values that hold a fixed number of other values in order. The type of a bundle says what each position holds. You can compare
bundles and use them as table keys, because both go by the values inside.

```luwu
const cat = bundle.pack("Taz", 12)

print(cat.1, cat.2)                     -- Taz 12
print(cat == bundle.pack("Taz", 12))    -- true
```

[Destructuring](./destructuring.md) adds `.(a, b)` as syntax for `bundle.pack(a, b)`. The rest of this RFC uses it.

## Motivation

People use tables like `{ "Taz", 12 }` for small groups of values, and tables are a poor fit for that:

- The type checker sees an array of `string | number`, and forgets which position holds which type.
- Two tables with the same values aren't equal, and can't find the same table key.
- Any code can change the table or add to it.

Capturing every value that a function returns has the same problem. `table.pack` puts them in a table with an extra field `n`, because a table can't
hold `nil`.

## Design

### Building a bundle

```luwu
const size = .(1920, 1080)
const empty = .()
const found = .(string.find("hello world", "wor"))   -- .(7, 9)
const start = .((string.find("hello world", "wor"))) -- .(7)
```

- A call or `...` in the last place adds every value it returns. Parentheses around it keep only the first.
- A bundle keeps `nil` like any other value. `.(nil, "missing")` holds two values.
- A bundle holds up to 1024 values. Packing more raises `Error.Overflow` with the blame `Defect`.

### Reading positions

```luwu
const line = .(.(0, 0), .(30, 40))

print(line.2)       -- .(30, 40)
print(line.2.1)     -- 30
print(line[index])  -- a position chosen at runtime
print(#line)        -- 2

for position, value in line do
    print(position, value)
end
```

- Positions start at 1. There can't be a space before the `.` in `line.2`, and `line.02` is a syntax error.
- Reading a position that the bundle doesn't have raises `Error.OutOfRange` with the blame `Defect`. It doesn't give `nil`, because `nil` can be
  one of the bundle's values.
- `#` and loops count every position, including the ones that hold `nil`.

### Changing a bundle

A bundle can't change after it's built. Assigning to a position raises `Error.ReadOnly` with the blame `Defect`. Use these functions to build a new
bundle from an old one:

```luwu
const version = .(1, 4, 2)

print(version:with(3, 5))                -- .(1, 4, 5)
print(version:sub(1, 2))                 -- .(1, 4)
print(bundle.concat(version, .("beta"))) -- .(1, 4, 2, "beta")
print(bundle.unpack(version))            -- 1 4 2
```

- `with` and `sub` are also library functions: `bundle.with(version, 3, 5)`.
- Write `bundle.unpack(version, 2, 3)` to get only some of the values. There is no `version:unpack()`.
- A position or range outside the bundle raises `Error.OutOfRange` with the blame `Defect`.

### Comparing bundles

```luwu
const scores = { .(2, "Grace"), .(1, "Linus"), .(1, "Ada") }
table.sort(scores) -- .(1, "Ada"), .(1, "Linus"), .(2, "Grace")
```

- Two bundles are equal when they have the same size and equal values in every position. `rawequal` still tells them apart.
- `<` and `<=` compare the first position where the bundles differ.
- Ordering bundles of different sizes raises `Error.InvalidOperation` with the blame `Defect`.

### Bundles as table keys

```luwu
const explored: { [.(number, number)]: boolean } = {}
explored[.(2, 3)] = true
print(explored[.(2, 3)]) -- true
```

- A bundle inside a bundle also counts by its values. Tables and other objects inside a bundle count by identity.
- A lookup never calls `__eq`.
- A bundle that holds NaN only finds the entry that was stored with that same bundle.

### Testing for a bundle

```luwu
if value is bundle then ... end           -- a bundle of any size
if value is .(x, y) then ... end          -- a bundle of exactly two values
if value is .(x, .. as rest) then ... end -- at least one value, with the others in a bundle
```

In Luau code, test for a bundle with `typeof(value) == "bundle"`. `type` gives `"object"` for every object.

`tostring` writes a bundle the way it looks in code, such as `.(1, "x")`.

### Type system

```luwu
type Ingredient = .(string, number)
type Scores = .(string, ...number)                -- a name, then any number of scores
type Reply = .("Ok", number) | .("Error", string)

const function capture<T...>(...: T...): .(T...)
    return .(...)
end
```

- Bundle types are structural. Any `.(string, number)` is an `Ingredient`.
- `b.1` has the exact type of that position, and a position that doesn't exist is a type error. `b[n]` has the union of all the positions' types.
- Testing a position narrows a union. After `if reply.1 == "Ok" then`, `reply.2` is a number.
- Comparing bundles of different sizes with `<` is a type error.
- Assigning to a position, as in `b.1 = 2`, is a type error.

## C API

```c
// pops n values and pushes a bundle of them
void lua_packbundle(lua_State* L, int n);
// pushes a bundle's values and returns how many, or -1 for anything that isn't a bundle
int lua_unpackbundle(lua_State* L, int idx);
```

`lua_packbundle` raises an error when `n` is over 1024 or when the `bundle` library isn't open.

## Compatibility

The only new name is the global `bundle`. Code that already has a variable named `bundle` keeps working. Reading a
position can't change what existing code does, because `b.1` is a syntax error in Luau.

A Luau module that receives a bundle sees an object, because `type` gives `"object"`.

## Drawbacks

- A position has no name, and `cat.2` doesn't say that it's an age. A record or a class is clearer for data that's used in many places.
- Building a bundle that the compiler can't skip allocates memory. A function that returns several values should return them directly.

## Alternatives

### Frozen tables

`table.freeze` stops code from changing a table. The table still isn't equal to another one with the same values, and its type still doesn't say what
each position holds.

### `(a, b)` without the dot

Parentheses already mean something else in an expression: `(f())` keeps only the first value that `f` returns, while `.(f())` keeps
every value. `(a, b)` also looks like a type pack.

### `(| a, b |)`

We considered `(| a, b |)` before we chose the dot. In many fonts, the `|` is so thin next to the parenthesis that `(|x, y|)` looks like `(x, y)`.
It also looks like a closure in Rust.

### Other symbols

- `#(a, b)` is already the length of a value in parentheses.
- `@(a, b)` collides with attributes.
- `!(a, b)` reads as `not`.
- `[a, b]` at the start of a line is an index into the line above.
- `$(a, b)` looks like a shell command.

### Only `bundle.pack(a, b)`

People already complain about writing `vector.create`, and bundles are more common than vectors.

## Future work

- Skip the allocation for a bundle in a local variable when the code only reads positions from it.
- Types for a bundle with a limited number of values, such as up to 256 numbers.

## Prior art

- **Python:** tuples are immutable, compare and hash by value, and work as dictionary keys.
- **Rust:** `pair.0` reads a position of a tuple. Our positions start at 1, like arrays in Luau.
- **Zig:** `.{ 1, 2 }` builds an anonymous tuple, also with a dot in front.

## Implementation details

- There is one class for each size from 0 to 6 values. Larger bundles share the class `BigBundle`.
- The VM computes a bundle's hash once, when it builds the bundle. A table lookup reuses that hash.
- `t[.(a, b)]` looks up the key without building the bundle, for up to 6 values. Only storing a new key builds it.
- Destructuring a bundle right where it's built doesn't allocate it, for up to 12 values. See [Restructuring](./destructuring.md#restructuring).
- A bundle nested more than 32 levels deep, or one with more than 65,536 values counting every nested bundle, compares by identity. Without the limit,
  a few bundles that share the same nested bundles could take almost forever to compare.
