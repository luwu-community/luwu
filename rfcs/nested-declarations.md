# Nested Declarations

> **Preliminary, written by an agent.** Claude (an AI agent) wrote this RFC from the design notes while implementing the
> `nested-declarations` branch. The user hasn't reviewed it yet. Where it and the user's decisions disagree, the decisions win.

Status: Implemented (Flagged)

FFlag: DebugLuwuNestedDeclarations

## Summary

Related types and classes can be grouped under one name. A table type declares member types as entries in its braces
(`type Slot = { ... },`), a dotted declaration adds a member to a type declared elsewhere in the module
(`type Response.Success = { ... }`), and a class or trait body declares member types, classes and traits (`Player.UserId`,
`List.Node`). A module that exports such a type exports the members it marks `export`, and another module names them through
the module (`m.Response.Success`).

## Motivation

A type that describes JSON-like data is made of smaller types that only make sense as parts of it. Today each part needs a
top-level alias with a made-up prefix (`ResponseSuccess`, `ResponseSuccessAnimal`), the way Python dataclasses are declared
one by one. Grouping the parts under the outer type keeps the names short where they're declared and qualified everywhere
else.

Classes have the same need at runtime. `Error.Overflow`, `Error.NotFound` and the other error kinds belong to `Error`, and a
list's node class belongs to the list. A module can already group values and types under its name (`m.Type`), and a class
or trait value can now do the same.

## Design

### Entries in table types

A `type Name = T` entry inside a table type's braces declares a member type of the type alias the table belongs to. Entries
are separated from fields and other entries by `,` or `;`, like fields. A union or intersection value ends at the entry's
separator or the closing `}`:

```luwu
export type Response.Failure = {
    type Reason =
        | "TooManyRequests"
        | "BraincellsAreMisaligned",
    ok: false,
    err: Reason,
}
```

Entries in the same braces name each other without a qualifier, and so does the rest of the type they're declared in.
Everywhere else a member type is named through its outer type: `Response.Failure.Reason`. An entry of an entry is a member of
that entry, nested to any depth.

A table type outside a type alias (a local's annotation, a parameter's type) can have entries too. Only its braces can name
them.

A declaration is never written at a field's type or at a parameter's type. `err: type Reason = ...` and
`class Player(gold: type Gold = number)` are syntax errors that say where to move the declaration.

### Dotted declarations

`type Response.Success = T` adds `Success` to `Response`. Use it for the qualified parts of a union:

```luwu
export type Response =
    | Response.Success
    | Response.Failure

export type Response.Success = {
    type Animal = {
        name: string,
        age: number,
    },
    ok: true,
    content: { Animal },
}
```

Only the module that declares `Response` can add members to it, and `Response` has to be declared in the same block, before or
after the dotted declaration. A type's members can't share a name.

### Exports

Nothing is exported implicitly: each member that another module can name is marked `export`, an entry in braces included
(`export type Animal = { ... },`). Exporting a member whose outer type isn't exported is an error.

Another module names an exported member type through the module:

```luwu
local api = require("./api")

local animal: api.Response.Success.Animal = { name = "Nanuk", age = 3 }
```

### Generic outer types

A member type uses the generic parameters of the types it's declared in through lexical scope, and declares more after them.
From outside, the outer type's arguments go on the outer type's name:

```luwu
type Result<T> = {
    type Ok = { ok: true, value: T },
    type Err = { ok: false, message: string },
    result: Ok | Err,
}

type Result.Pair<U> = { first: T, second: U }

local ok: Result<number>.Ok = { ok = true, value = 1 }
local pair: Result<string>.Pair<number> = { first = "a", second = 2 }
```

### Member types of classes and traits

A `type Name = T` line in a class or trait body declares a member type. It takes `public` or `private` under the class's
all-or-none rule for access specifiers, and a `private` member type can only be named inside the class. In the body, a member
type is written `Self.Name`, the way runtime members are always qualified: a bare `Name` is an error that suggests `Self.Name`.
Outside the class it's `Player.Name`.

```luwu
class Player(
    public const id: Self.UserId,
    private gold: Self.Gold = 0
)
    public type UserId = number
    private type Gold = number

    public function rich(self): Self.Gold
        return self.gold
    end
end

const players_by_id: { [Player.UserId]: Player } = {}
```

`const type` is a syntax error: types are always immutable. A member type's placement is `own` unless it says otherwise. In a
class every placement means the class. In a trait an `own` member type stays on the trait (`Health.Points`), and a `static` or
`shared` one is also a member type of each class that implements the trait (`Npc.Max`), the same classes a runtime member
with that placement reaches.

A generic class's member types use the class's generic parameters: a `type Item = { inner: T }` in `Box<T>` is
`Box<number>.Item` outside the class.

### Classes and traits in classes and traits

A `class` or `trait` declared in a class or trait body is an `own const` member of the outer class value. `List.Node` reads it
from the class value, and reading it through an object (`list.Node`) raises like any other missing field. In a trait it stays
on the trait, and the classes implementing the trait don't get it. A nested class belongs to no object of the outer class.

```luwu
class List
    private head: List.Node? = nil

    public class Node(public value: number)
    end

    private class Cache(private size: number)
    end

    public function push(self, value: number)
        self.head = List.Node(value)
    end
end
```

A nested class takes an access specifier and counts as a member for the all-or-none rule. `class.name` and error messages give
its qualified name: `class.name(List.Node)` is `"List.Node"`. A nested class can only be declared in a class body at the top
level of a module, never in a function or a control-flow block, like every class.

**Private access works in both directions between classes declared in one top-level class.** A nested class counts as its outer
class's, so `List`'s code reads `List.Cache`'s private fields, `List.Cache`'s code reads `List`'s, and two classes nested in
`List` read each other's. This gives classes friends the way Java's nested classes do. To give a class that is a member of
another no access, declare it outside the class and assign it to an `own const` member:

```luwu
class Stranger(private secret: number)
end

class Host
    own const Guest = Stranger -- Host's code can't read a Guest's `secret`
end
```

A nested class uses the outer class's generic parameters through lexical scope, like a member type does, unless it declares
a parameter with the same name, which shadows the outer one. Its type takes the outer class's type arguments first:
`List<number>.Node`. Generics are erased, so every instantiation shares the one class value, and a call like `List.Node(5)`
infers the outer class's parameters from its arguments.

```luwu
class List<T>
    public class Node(public value: T, public next: List<T>.Node?)
    end

    public head: Self.Node? = nil

    public function push(self, value: T)
        self.head = List.Node(value, self.head)
    end
end

local node: List<number>.Node = List.Node(5, nil)
```

### The class library

Two functions are added to the `class` library:

- `class.parent(C)` returns the class or trait `C` is declared in, or `nil` for a class declared at the top level.
- `class.children(C, include_private: boolean?)` returns the classes and traits declared in `C`'s body, in declaration order.
  Private ones are left out unless `include_private` is `true`.

### Type system

Every member type resolves through the table that module types already use (`Scope::importedTypeBindings`). A member is
bound under its outer type's qualified name (`Response.Success`), a module's exports keep their qualified names, and a
requiring module binds them under the module's name (`m.Response`). `AstTypeReference` has a chain of qualifiers, each of
which can carry type arguments.

## C API

Nothing yet. An embedder that wants to walk nested classes reads `class.parent` and `class.children` through the library.

## Compatibility

`type`, `class` and `trait` were already contextual keywords. `type Name` in a class body or a table type was a syntax error
before: a field named `type` is followed by `:` or `=`. Upstream Luau has none of this syntax, and a `.luau` file reports
it as a Luwu feature.

## Drawbacks

- Friends come with nesting: a user who nests a class for naming alone also gives it private access.
- A member type's qualified name can get long (`api.Response.Success.Animal`). Destructuring a type
  (`type .{Animal} = Response.Success`) is the planned way to name it shorter.

## Alternatives

- **Declarations standing for themselves inside a type** (`| type Success = { ... }` as a union arm, `err: type Reason = ...`).
  They read badly once nested, and Luwu doesn't use declarations as values elsewhere.
- **Labeled union arms** (`| Success: { ... }`). This is a declaration used as itself without even the `type` keyword, and the `:`
  makes it look like a field.
- **TypeScript-style namespaces merged with a type.** Two declarations for one name, and nothing ties the namespace's contents
  to the type's shape.

## Future work

- Destructuring member types and nested classes on the `destructuring` branch: `type .{Success, Failure} = Response` and
  `const .{Node} = List`.
- `class.children` takes a builtin `class.MemberFilter` instead of the boolean on `native-and-builtin-classes`.
- Member types of a trait from another module, and of a generic trait, reaching the classes that implement it.
- Editor support in luwu-lsp: completion after `Response.`, hover, go to definition and highlighting.

## Prior art

- **Protocol Buffers** declares nested messages inside a message's braces, next to its fields (`Response.Animal`).
- **Zig** treats a struct type as a namespace: `const Animal = struct { ... };` inside a struct, used as `Response.Animal`.
- **Swift, C#, Java and Kotlin** declare nested types in class bodies. Luwu follows Java's rule that the classes nested in
  one class read each other's private members.
- **TypeScript** can't name a type inside a type alias without merging in a namespace.
