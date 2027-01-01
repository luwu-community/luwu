# Allow attributes to be used on types, variables, fields, and classes

Status: Implemented (Flagged)

FFlag: LuwuAttributesEverywhere

Adapted from [luau-lang/rfcs#147](https://github.com/luau-lang/rfcs/pull/147) by [@gaymeowing](https://github.com/gaymeowing) (quaywinn) and used with
her permission. Luwu's version differs from the proposal in these ways:

- Attributes with arguments are written in brackets.
- Deprecated variables only warn in other modules when exported. We warn once at the import instead of at every use,
  because the warning is a signal to stop using the export.
- Parameters, exports, and the indexers of table types can have attributes.
- Each attribute lists the positions that it can be written in.
- Luau and Lua files write the new attributes as comments.

## Summary

Allows [attributes](https://github.com/luau-lang/rfcs/blob/master/docs/syntax-attributes-functions.md) on types, variables, table properties, classes,
class fields, and parameters. Before this RFC, only functions could have attributes.

## Motivation

A library can mark a function as [`@deprecated`](https://github.com/luau-lang/rfcs/blob/master/docs/syntax-attribute-functions-deprecated.md), but it
can't do the same for a type, a constant, a class, or a single property or field. Its users only find out that one of those is going away if they read
the library's documentation.

## Design

We allow attributes in front of the declarations below. The examples use `@deprecated` because it's the only attribute in this RFC that can be written
in every position. The `DeprecatedApi` lint reports uses of whatever it marks.

### Attribute arguments

Attributes with arguments use the bracketed form from
[Function Attribute Parameters](https://github.com/luau-lang/rfcs/blob/master/docs/syntax-attributes-functions-parameters.md) in every new position:

```luwu
@[deprecated { use = "dog" }]
const puppy = "whimper"
```

The original proposal has no brackets (`@deprecated { use = "dog" }`), which is ambiguous in several of the new positions
(see [Alternatives](#alternatives)). Arguments without brackets are a syntax error that shows the bracketed form:

```
Attribute arguments must be written as '@[deprecated ...]'; a bare '@deprecated' cannot take arguments
```

### Variables

Attributes go in front of `local` or `const`:

```luwu
@[deprecated { use = "dog" }]
const puppy = "whimper"

return table.freeze({
    -- DeprecatedApi: Variable 'puppy' is deprecated, use 'dog' instead
    puppy = puppy,
    dog = "woof",
})
```

- A deprecated variable that isn't exported is reported everywhere its name is used in its module, including the `return` above.
- A deprecated `local` or `const` is never reported in a module that imports the value. Reading `puppy` from the table above gives no warning there.
  To warn importing modules, put the attribute on the [property of the returned table](#table-properties) or on an [export](#exports).
- A deprecated function is different: calling it through the table that a module returns is reported in the importing module too.
- An attribute on a declaration with several names, such as `@deprecated const a, b = 1, 2`, applies to every name.
- An attribute on a destructuring declaration is a syntax error: "Attributes can't be applied to a destructuring declaration".

### Exports

Attributes go in front of `export`:

```luwu
@deprecated
export type Puppy = "whimper"

@[deprecated { use = "Dog" }]
export class OldDog
    public sound: string
end

@deprecated
export puppy_sound = "whimper"
```

- `export function` could already have attributes. We now allow them on `export type`, `export class`, and exported values too.
- An exported value has no `const` in front of its name, because every export is final. `export const` is a syntax error with or without an attribute.

If a binding is exported, we only warn once at its import location (when imported by another module) and not in code within the same module. This is
to allow `@deprecated` to be a signal to stop using the export without adding too much annoyance at every use. If the module above is `sounds.luwu`:

```luwu
-- Reported: imports the deprecated binding
const .{ puppy_sound } = require("./sounds")

-- Not reported: the import above already was
print(puppy_sound)
```

Reading a deprecated export from the module's table is reported at every use, as in `sounds.puppy_sound` or the type `sounds.Puppy`.

### Tables

#### Table properties

We allow attributes on the properties of a table constructor:

```luwu
const pet_sounds = table.freeze({
    @[deprecated { use = "cat" }] kitten = "mew",
    cat = "meow",
})

-- DeprecatedApi: Member 'kitten' is deprecated, use 'cat' instead
print(pet_sounds.kitten)
```

A deprecated property is reported wherever code uses it, including in modules that import the table.

The value of a property can have attributes as well. We merge the two sets. If both have the same attribute, the property's replaces the value's:

```luwu
@[deprecated { reason = "cat is a more modern API" }]
const function get_cat_sound()
    return "meow"
end

const without_attribute = table.freeze({
    -- DeprecatedApi: Function 'get_cat_sound' is deprecated. cat is a more modern API
    get_cat_sound = get_cat_sound,
})

const with_attribute = table.freeze({
    -- No warning here, because the property's @deprecated replaces the function's
    @[deprecated { use = "cat" }] get_cat_sound = get_cat_sound,
    cat = "meow",
})

-- DeprecatedApi: Member 'get_cat_sound' is deprecated. cat is a more modern API
without_attribute.get_cat_sound()

-- DeprecatedApi: Member 'get_cat_sound' is deprecated, use 'cat' instead
with_attribute.get_cat_sound()
```

Attributes in front of a function in an array belong to the function, because an array element has no name. For example, `{ @native function() end }`
compiles the function natively.

#### Assignments

We also allow attributes on an assignment:

```luwu
const module = {}

@deprecated
module.dog = "woof"

-- DeprecatedApi: Member 'dog' is deprecated
print(module.dog)
```

The attribute applies to the property. A deprecated property is reported wherever code uses it after the assignment. The property stays
deprecated when a later assignment has no attribute.

### Types

```luwu
@deprecated
type Puppy = "whimper"

type CanineSounds = {
    -- DeprecatedApi: Type 'Puppy' is deprecated
    puppy: Puppy,
    dog: "woof",
}

type PetSounds = {
    -- No warning here, because the property is deprecated too
    @[deprecated { use = "dog" }] puppy: Puppy,
    dog: "bark",
}
```

A deprecated type is reported wherever its name is written in the scope that declares it. The exceptions are:

- An exported type is only reported where another module [imports it](#exports).
- A generic parameter or a nearer type with the same name shadows the deprecated type and isn't reported.
- A type's definition can refer to itself without a warning, as in `@deprecated type Node = { next: Node? }`.
- The type of a deprecated property or field isn't reported.

A deprecated property of a table type is reported where code uses the property on a value of that type. A library can deprecate one of its functions
this way:

```luwu
type FsLib = {
    @[deprecated { use = "readfile" }] read: (path: string) -> string,
    readfile: (path: string) -> string,
}

const function load_config(fs: FsLib): string
    -- DeprecatedApi: Member 'FsLib.read' is deprecated, use 'readfile' instead
    return fs.read("config.toml")
end
```

The rest of the grammar for types:

- Attributes go in front of a `read` or `write` modifier: `@deprecated read name: string`.
- An indexer can have attributes: `@deprecated [string]: number`. In an array type such as `{ @deprecated number }`, the attribute applies to the
  `[number]` indexer. A deprecated indexer is reported wherever code uses it to read or assign a value.
- In a definitions file, an attribute after a property's colon belongs to the function type that follows it: `band: @checked (...number) -> number`.
- A `type function` can have attributes: `@deprecated type function f(t) ... end`. A deprecated type function is reported wherever a type uses it.
- A named parameter of a function type can have attributes: `(@deprecated a: number) -> ()`. A call through that type is reported when it passes an
  argument for the parameter.
- An unnamed parameter of a function type can't have an attribute. `(@deprecated number) -> ()` is a syntax error.

### Classes

```luwu
@[deprecated { use = "Dog" }]
class Puppy
    public sound: string
end

class Dog
    @[deprecated { use = "sound" }]
    public noise: string
    public sound: string
end

-- DeprecatedApi: Class 'Puppy' is deprecated, use 'Dog' instead
const puppy = Puppy { sound = "whimper" }

const dog = Dog { noise = "woof", sound = "woof" }

-- DeprecatedApi: Member 'Dog.noise' is deprecated, use 'sound' instead
print(dog.noise)
```

A class can use its name in its body without a warning. A deprecated field is reported where code reads or assigns it on an object.

Attributes usually go on the line above a field. On the same line, fields and methods both allow attributes on either side of the access specifier:

- `@deprecated private const name: string` and `private @deprecated const name: string` are both allowed.
- `private const @deprecated name: string` is a syntax error: "Attributes on a class field must be written before 'const'".
- Attributes on both sides of the access specifier are a syntax error: "Attributes on a class member must all be written on the same side of the
  access specifier".

### Parameters

Attributes go in front of a parameter's name:

```luwu
const function speak(@[deprecated { use = "sound" }] noise: string?, sound: string): string
    return noise or sound
end
```

A deprecated function parameter is reported at every call that passes an argument for it. Passing `nil` gives no warning, because it is the only way
to skip a parameter that comes before others. Code in the function can use the parameter without a warning.

A parameter with an access specifier in a class's [primary constructor](./classes/classes.md) also declares a field, and its attributes apply to that
field. Here, code that reads `alg` from an `SshKey` object is reported:

```luwu
class SshKey(
    public const key: string,
    @deprecated public const alg: string
)
end
```

Unlike a field in the class body, a constructor parameter can also have its attributes after `const`: `public const @deprecated alg: string`.

### Where each attribute is allowed

Each attribute lists the positions that it can be written in:

| Attribute | Allowed on |
| --- | --- |
| `@checked`, `@native` | functions |
| [`@noinline`](./noinline-attribute.md) | functions the compiler can inline: local and const functions, class methods, and function expressions |
| `@deprecated` | functions and every position in this RFC |
| [`@nonexhaustive`](./control-flow/pattern-matching.md#missing-cases) | `if`, `match`, and a local, assignment, table property, or `return` of one |

An attribute in any other position is a syntax error that says where the attribute is allowed:

```luwu
-- Attribute '@native' can only be applied to functions
@native type X = number
```

A new attribute only has to list its positions. The parser and autocomplete read the same list, and autocomplete only offers the attributes that are
allowed at the cursor.

### Luau and Lua files

Luwu's linter also checks Luau modules, and regular Luau has no way to turn a lint on or off for a single declaration. We allow attributes
for the linter and the type system as `--@[...]` comments on the line above the declaration. The file still runs on upstream Luau:

```luau
--@[nolint(LocalUnused)]
local unused = 1
```

A Luau module can deprecate a type or a property the same way:

```luau
type Fs = {
    --- Reads a file
    --@[deprecated { use = "readfile" }]
    read: (path: string) -> string,
    readfile: (path: string) -> string,
}
```

- The linter and the type system read the comment as the attribute written at the start of the next line. It works in Luwu files too.
- Attributes for the compiler can't be written as comments. `--@[native]` and `--@[noinline]` are ordinary comments. People comment out those
  attributes to turn them off, and a commented-out attribute must stay off.
- Only `--@[` starts an attribute. `-- @[deprecated]` and `---@deprecated` are ordinary comments.
- Text after the closing `]` is ignored.
- The compiler ignores every `--@[...]` comment.
- Static analysis reports the same errors for one of these comments as for the attribute it stands for.
- `@noinline`, `@inline`, and other attributes that upstream Luau does not have get a lint on functions in these files. It says that the attribute is
  only allowed in Luwu modules. The comments `--@[noinline]` and `--@[inline]` get the same lint.
- An attribute in a new position that isn't written as a comment is a syntax error in these files: "Attributes on a local variable are Luwu-only; in a
  Luau file, write it as the comment '--@[deprecated]' on the line above".

## Compatibility

No valid Luau 0.730 program changes meaning, because an attribute in any of the new positions is a syntax error there. Parsing and diagnostics are
unchanged when `LuwuAttributesEverywhere` is off.

A `--@[...]` comment in existing Luau code can change which lints and type errors are reported. It never changes how the file compiles or
runs.

Attributes in the new positions aren't stored in bytecode, and the bytecode version doesn't change.

## Drawbacks

- The language gets more complex, because attributes can appear in many more places.
- Luau and Lua files need a second way to write the same attribute.

## Alternatives

**Attribute arguments without brackets** (`@deprecated { use = "dog" }`), as in the original proposal. Upstream chose `@[]` for arguments "to
facilitate syntax evolution without introducing parsing ambiguity", and the new positions have that ambiguity:

| Without brackets | Could also mean |
| --- | --- |
| `@checked (number) -> number` | a function type's parameter list |
| `{ @deprecated {1, 2} }` | an array element `{1, 2}` with an attribute |
| `{ @deprecated {string} }` | an array type `{string}` with an attribute |
| `{ @deprecated "hi" }` | an array element `"hi"` with an attribute |

**Deprecation in doc comments** (`---@deprecated`). Some Lua tools read this comment, but the parser doesn't check doc comments. It would also be a
second way to write `@deprecated`.

## Future work

- Checking an argument's type at runtime when the parameter has `@checked`.
- An attribute like `@mut` for a parameter that the function mutates. It would remind the caller that the argument changes.
- Attributes right after the `=` of a type alias. The original proposal mentions this position but doesn't describe it.

## Prior art

- Rust's `#[deprecated]` applies to functions, types, fields, variants, and constants.
- C# attributes and Java annotations apply to most declarations, and each one lists the targets it allows (`AttributeUsage` in C#, `@Target` in Java).
- TypeScript's `@deprecated` is a JSDoc tag. Editors show it, but the compiler doesn't report it.

## Implementation details

- The new type solver marks deprecated table type properties, table constructor properties, and class fields in the type. The old solver only marks
  table type properties.
- The pretty printer has to print attributes in every new position. Otherwise formatting a file would delete the attributes.
