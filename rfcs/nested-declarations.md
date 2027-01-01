# Nested Declarations

> **WIP: agent-written draft.** While the Luwu community grows, `integration` temporarily accepts agent-written RFCs as specifications for
> experimental features ([AI policy](https://luwu.org/development/ai-policy.html)). This RFC must be redesigned and rewritten primarily by humans
> before it's accepted.

Status: Implemented (Flagged)

FFlag: DebugLuwuNestedDeclarations

## Summary

Related types and classes can be grouped under one name. A table type declares member types as entries in its braces
(`type Slot = { ... },`), a dotted declaration adds a member to a type declared elsewhere in the module
(`type Response.Success = { ... }`), and a class or trait body declares member types, classes and traits (`Player.UserId`,
`List.Node`). A module that exports such a type exports the members it marks `export`, and another module names them through
the module (`m.Response.Success`). An `enum` is a trait that only the classes, traits and enums declared in its body implement.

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

We allow a table type to declare other types inside its braces, next to its properties. Each of these declarations is an entry, written
`type Name = T`. When the table type belongs to a type alias, the entry declares a member type of that alias. Here, `Reason` is a member type of
`Response.Failure`:

```luwu
export type Response.Failure = {
    type Reason =
        | "TooManyRequests"
        | "BraincellsAreMisaligned",
    ok: false,
    err: Reason,
}
```

Syntax:

- An entry is the contextual keyword `type`, a name, optional generic parameters (`type Pair<T> = { first: T, second: T }`), `=`, and a type.
- Entries are separated from properties and from other entries by `,` or `;`, the same separators that properties use.
- A union or intersection after the `=` ends at the entry's separator or at the closing `}`. In the example, the `,` after
  `"BraincellsAreMisaligned"` ends `Reason`.
- An entry's type can be a table type with entries too, nested to any depth.

We chose to keep names short where they're declared and qualified everywhere else, because each part would otherwise need a top-level alias with a
made-up prefix like `ResponseFailureReason`:

- Entries in the same braces name each other without a qualifier.
- The rest of the type that the entries are declared in also names them without a qualifier, as `err: Reason` does.
- Everywhere else, a member type is named through its outer type: `Response.Failure.Reason`.
- An entry of an entry is a member of that entry. If `Reason` were a table type with an entry `Code`, the full name of `Code` would be
  `Response.Failure.Reason.Code`.
- A table type outside a type alias, such as a local's annotation or a parameter's type, can have entries too. They can only be named inside that
  table type's braces.

We don't allow a declaration in the place of a property's type, a field's type, or a parameter's type. These are syntax errors, and the error message
says where to move the declaration:

- `err: type Reason = ...` in a table type
- `public gold: type Gold = number` in a class body
- `class Player(gold: type Gold = number)` in a parameter list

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
type is written `Name` or `Self.Name` (see [Names in a body](#names-in-a-body)). Outside the class it's `Player.Name`.

```luwu
class Player(
    public const id: UserId,
    private gold: Gold = 0
)
    public type UserId = number
    private type Gold = number

    public function rich(self): Gold
        return self.gold
    end
end

const players_by_id: { [Player.UserId]: Player } = {}
```

`const type` is a syntax error: types are always immutable. A member type's placement is `own` unless it says otherwise. In a
class every placement means the class. In a trait an `own` member type stays on the trait (`Health.Points`), and a `static` or
`shared` one is also a member type of each class that implements the trait (`Npc.Max`), the same classes a runtime member
with that placement reaches. The implementing class's code writes it as `Self.Max`.

A generic class's member types use the class's generic parameters: a `type Item = { inner: T }` in `Box<T>` is
`Box<number>.Item` outside the class.

### Names in a body

Code in a class, trait or enum body can name the types, classes, traits and enums declared in that body without the path to
them. That includes the code of the classes nested in it, trait lists, type annotations and default values:

```luwu
trait Status
    associated enum Markers
        trait Blocked end
        trait Complete end
    end

    variant enum WaitingOn needs Markers.Blocked
        associated class Manager end
        associated class Director end
        type Whom = Manager | Director
        variant class Approval(who: Whom) end
    end

    variant class Finished implements Markers.Complete end

    function is_complete(self): boolean
        return self implements Markers.Complete
    end
end
```

A name means the closest declaration around the code that uses it. A local declared inside the body comes first, then the
body's declarations, then those of each body around it, and then the module's names. The order of declarations in a body
doesn't matter, except that a trait has to be declared above the classes that implement it.

The names stop at the end of the body. A class that implements `Status` somewhere else writes `Status.Markers.Complete`.

**Only declarations can be named this way.** Fields and functions still need `self.`, `Self.` or the class's name, and
`static` functions do too. Adding a `static function find` to a class can't change what a call to `find(x)` in the class does.

A class's `implements` or `needs` list can't use the declarations in the class's body, because the class needs its traits
before its body runs. `Self` is an error in those lists for the same reason.

The `NestedShadow` lint warns about a nested declaration that hides a class, type or variable declared around it. You can turn
it off with `--!nolint NestedShadow` when that's intentional.

### Classes and traits in classes and traits

A `class` or `trait` declared in a class or trait body is an `own const` member of the outer class value by default. `List.Node`
reads it from the class value, and reading it through an object (`list.Node`) raises like any other missing field. In a trait an
`own` nested class stays on the trait, and the classes implementing the trait don't get it. A placement modifier overrides the
default and puts the nested class where a const field with that placement goes: `static class Points` in `trait Health` gives
each class implementing `Health` a `Points` member (`Npc.Points`), and a `shared class` is read through objects too. A nested
class belongs to no object of the outer class.

```luwu
class List
    private head: Node? = nil

    public class Node(public value: number)
    end

    private class Cache(private size: number)
    end

    public function push(self, value: number)
        self.head = Node(value)
    end
end
```

A nested class takes an access specifier and counts as a member for the all-or-none rule. Its name is the one written after
`class`: `class.name(List.Node)` is `"Node"`, and `class.parent(List.Node)` gives `List`. `typeof` gives `"class"`, as for
every class a module declares. A nested class can only be declared in a class body at the top level of a module, never in a
function or a control-flow block, like every class.

You can declare a nested class or trait under another member name by writing the member like a field whose value is the
declaration. The member name is all that changes: the class's name is still the one written after `class`, so
`class.name` and hovers say `InvalidArgument`, while code reaches the class as `Error.Argument`:

```luwu
trait Error
    own const Argument = class InvalidArgument(public value: unknown)
    end
end

local wrong = Error.Argument(5)
```

The placement has to be written: without it, `Argument = class ...` would read like a field in each object. This is the
only place a class declaration can follow `=`.

A class's name never includes the classes it's nested in: error messages and hovers print `Node`, not `List.Node`.

**A `private` nested class can be used by all code in the body it's declared in.** `private class Cache` in `List` hides
`List.Cache` from code outside `List`. `List`'s functions and field values can use it, and so can the other classes nested in
`List`, in their code and in their `implements` lists. A trait's functions can use the trait's private nested classes in every
class that implements the trait, but the code of an implementing class outside the trait can't.

**Nesting gives no access to private fields and functions.** `List`'s code can't read `List.Cache`'s private fields,
`List.Cache`'s code can't read `List`'s, and two classes nested in `List` can't read each other's. An `internal` access
specifier for members shared across a class and the classes nested in it is planned, but not designed yet.

A nested class uses the outer class's generic parameters through lexical scope, like a member type does, unless it declares
a parameter with the same name, which shadows the outer one. Its type takes the outer class's type arguments first:
`List<number>.Node`. Generics are erased, so every instantiation shares the one class value, and a call like `List.Node(5)`
infers the outer class's parameters from its arguments.

```luwu
class List<T>
    public class Node(public value: T, public next: Node?)
    end

    public head: Node? = nil

    public function push(self, value: T)
        self.head = Node(value, self.head)
    end
end

local node: List<number>.Node = List.Node(5, nil)
```

### Enums and variants

An `enum` is a trait that only its variants implement. A variant is a class, trait or enum declared in the enum's body. A
variant class implements the enum, and a variant trait or enum needs it: every class implementing the variant implements
the enum too. Everything a trait has works on an enum, including fields, functions, `expect`, `needs`, `own` members and
`__create`. Like a trait, an enum can't be constructed, and `typeof` gives `"trait"`.

```luwu
enum Shape
    expect name: string

    function describe(self)
        return `{self.name} {class.name(class.of(self))}`
    end

    variant class Circle(radius: number)
        name = "round"
    end

    variant enum Polygon
        class Triangle
            name = "pointy"
        end
    end

    associated class Helper end
end

print(Shape.Polygon.Triangle():describe()) -- pointy Triangle
print(Shape.Circle(2) implements Shape) -- true
print(class.parent(Shape.Circle) == Shape) -- true
```

A tag declared in an enum's body is a variant too. `tag Working` is a value rather than a class: it implements the enum, and you can call the
enum's functions on it without creating an object.

```luwu
enum Status
    tag Working
    tag Done
    tag Failed(reason: string)

    function finished(self): boolean
        return self ~= Status.Working
    end
end

print(Status.Done:finished()) -- true
print(Status.Done implements Status) -- true
print(class.parent(Status.Done) == Status) -- true
```

A tag has nowhere to store a field for each value. An enum whose fields are stored in each value therefore can't have tags as variants. Outside an
enum, write `tag Idle implements Named` at the top level of a file to give a tag a trait's functions. Every tag in a comma list gets the traits
written after the last name: in `tag Idle, Busy implements Named`, both tags implement `Named`.

Write `associated` before a class, trait or enum in an enum's body to make it a namespace member instead of a variant.
In a trait's body it's the other way round: a nested declaration is a namespace member unless it's written `variant`.
Once any declaration in a body is written `variant` or `associated`, every class, trait and enum declared there has to say
which it is. A reader then knows which declarations are variants without checking whether the body is an enum's or a
trait's. Types, fields and functions are never variants and take neither word.

```luwu
trait Error
    type Kind = string

    associated enum Blame
        class Misuse end
        class Failure end
    end

    expect blame: Error.Blame

    variant class NotFound(path: string)
        blame = Error.Blame.Misuse()
    end
end
```

Writing a placement other than `own const` on a variant is an error: a variant is always an `own const` member of the
trait it's declared in. A variant isn't public by default, and the all-or-none access rule counts it like any other nested
declaration. Either word followed by a member is a modifier. A field named `variant` or `associated` is therefore written
with a type or another modifier: `variant: Kind`, `const associated = 1`.

**Nothing outside an enum can implement it.** A class that writes `implements Shape` and a trait that writes `needs Shape`
are errors in the parser when the enum is in the same declaration, in the type checker, and at runtime when the class
statement runs. That covers a class nested in an associated class of the enum too: only the enum's direct variants
implement it. A trait that is a variant of the enum stays open: any class can implement it, and implements the enum through
it. You can use that to group marker traits in an enum. You can check membership with `implements` or `class.parent`:
`x implements Shape` is true for every variant's objects, and `class.parent(Shape.Circle) == Shape`.

**A variant class has to be constructed before it's a `Shape`.** Only objects like `Shape.Circle(2)` implement `Shape`.
Passing the class `Shape.Circle` where a `Shape` is expected is a type error, even when the enum has no members.
Declarations marked `associated` never implement the enum.

**`trait<Shape>` is the type of the enum itself.** Write it for a parameter or variable that holds `Shape` rather than one
of its variants. It accepts neither the variants nor a variant enum like `Shape.Polygon`, whose own type is
`trait<Shape.Polygon>`.

**A failed check leaves the other variants.** The type checker treats an enum as the union of its variants. After
`if class.isinstance(shape, Shape.Circle) then return end`, `shape` has the type `Shape.Square | Shape.Polygon`. A nested
enum splits into variants the same way. A variant trait stays whole, because any class can implement it. An
enum isn't split when one of its variants declares more generic parameters.

**A variant of a generic enum takes the parameters it uses.** You can write a type for one variant without naming the
parameters that only other variants use. A variant that doesn't use a parameter belongs to the enum for every type argument
there:

```luwu
enum Outcome<T, E>
    class Good(value: T) end
    class Bad(reason: E) end
    class Pending end
end

const good: Outcome.Good<number> = Outcome.Good(5)
const first: Outcome<number, string> = good
const second: Outcome<number, boolean> = good
const pending: Outcome<number, string> = Outcome.Pending()
```

A check for a variant gives it the enum's type arguments. In an `Outcome<number, string>`, `Outcome.Bad` is
`Outcome.Bad<string>`. A class nested with `associated` isn't a variant and takes all of the enum's parameters.

The parser puts the enum first in a variant's `implements` list, or in its `needs` list for a variant trait or enum.
Writing the enum there too is an error. For a nested enum the entry is the enum's path (`Shape.Polygon`), and the compiler
reads a path naming an enclosing class from that class's binding. The member holding the class only gets its value once
the enclosing class is built, after its variants.

You can use `declare enum Shape` for an enum your environment provides as a global. It declares the enum and its type. Use
`enum type Shape` when you only need the type. You can put `export` before `enum type` to export that type. Declare the variants
in the body and leave out the function bodies:

```luwu
declare enum Shape
    function area(self): number

    class Circle(radius: number) end
    class Square(side: number) end
end

const shape: Shape = Shape.Circle(2)
```

A field or parameter without a type annotation can hold every variant when its default is one. In
`class Task(status = Status.Idle())`, `status` has type `Status`, so you can write `Task(Status.Failed("offline"))`. A variant of
a nested enum gives the nested enum's type. A class's `shared const` field always holds its default, and its type is the
variant's.

### The class library

Two functions are added to the `class` library:

- `class.parent(C)` returns the class or trait that the class, trait or tag `C` is declared in, or `nil` for one declared at the top level.
- `class.children(C, private: boolean?)` returns the classes, traits and tags declared in `C`'s body, in declaration order.
  Private ones are left out unless `private` is `true`, which only code inside `C` may pass: anywhere else
  the call raises, so a private class is as hidden from reflection as a private field.

### Type system

Every member type resolves through the table that module types already use (`Scope::importedTypeBindings`). A member is
bound under its outer type's qualified name (`Response.Success`), a module's exports keep their qualified names, and a
requiring module binds them under the module's name (`m.Response`). `AstTypeReference` has a chain of qualifiers, each of
which can carry type arguments.

The parser works out what a name in a body means when the body ends (`Parser::resolveBodyNames`). It gives an expression the
qualified name (`AstExprGlobal::name`) next to the written one (`writtenName`), and a type the qualified name of its first part
(`AstTypeReference::nestedName`), so the compiler and the type checker agree on every name.

## C API

Nothing yet. An embedder that wants to walk nested classes reads `class.parent` and `class.children` through the library.

## Compatibility

`type`, `class` and `trait` were already contextual keywords. `type Name` in a class body or a table type was a syntax error
before: a field or property named `type` is followed by `:` or `=`. Upstream Luau has none of this syntax, and a `.luau` file reports
it as a Luwu feature.

`enum` is a keyword only where a statement starts with `enum` and a name, which no valid statement did before, so a
variable named `enum` keeps working. `variant` and `associated` are modifiers only in class and trait bodies and only
before a member.

## Drawbacks

- Until `internal` exists, a nested class that needs an outer class's state reads it through public members.
- A member type's qualified name can get long (`api.Response.Success.Animal`). Destructuring a type
  (`type .{Animal} = Response.Success`) is the planned way to name it shorter.

## Alternatives

- **Naming members through `Self` only.** This was the first design. Paths like `Status.WaitingOn.Manager` repeated in every trait
  list and annotation made nested enums hard to read, and `Self` can't name a declaration of a body further out.

- **Declarations standing for themselves inside a type** (`| type Success = { ... }` as a union arm, `err: type Reason = ...`).
  They read badly once nested, and Luwu doesn't use declarations as values elsewhere.
- **Labeled union arms** (`| Success: { ... }`). This is a declaration used as itself without even the `type` keyword, and the `:`
  makes it look like a property.
- **TypeScript-style namespaces merged with a type.** Two declarations for one name, and nothing ties the namespace's contents
  to the type's shape.

## Future work

- `class.children` takes a builtin `class.MemberFilter` instead of the boolean on `native-and-builtin-classes`.
- Member types of a trait from another module, and of a generic trait, reaching the classes that implement it.
- Editor support in luwu-lsp: completion after `Response.`, hover, go to definition and highlighting.
- An `internal` access specifier for members shared with the classes nested in a class.
- A lint for a `match` that misses one of an enum's variants.

## Prior art

- **Protocol Buffers** declares nested messages inside a message's braces, next to its fields (`Response.Animal`).
- **Zig** treats a struct type as a namespace: `const Animal = struct { ... };` inside a struct, used as `Response.Animal`.
- **Swift, C#, Java and Kotlin** declare nested types in class bodies. Java's nested classes read each other's private
  members, and Luwu's don't.
- **TypeScript** can't name a type inside a type alias without merging in a namespace.
