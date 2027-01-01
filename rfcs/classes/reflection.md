# Class Reflection

> **WIP: agent-written draft.** While the Luwu community grows, `integration` temporarily accepts agent-written RFCs as specifications for
> experimental features ([AI policy](https://luwu.org/development/ai-policy.html)). This RFC must be redesigned and rewritten primarily by humans
> before it's accepted.

Status: Implemented (Flagged)

FFlags:

- LuwuClasses
- LuwuTraits
- LuwuNonePrimitive and DebugLuwuTryExpressions (`Option`, `None`, and the `Error` variants that reflection raises)
- DebugLuwuBundles (enables the `class.Member` functions)
- DebugLuwuNestedDeclarations and LuwuDeclareStatements (`class.path`)

## Summary

Class reflection lets a program inspect the members of a class, trait, or object at runtime. We extend the `class` library with functions that return
members as `class.Member` objects. A member object holds the name, value, and visibility of the member and can be asked how it was declared, as in
`member:is("public", "const")`. We also add `class.traits` to list the traits of a class and `class.path` to find the full name of a nested class.

## Motivation

Serializers, debug printers, and test tools need to read objects whose classes they don't know. [Classes](./classes.md) added `class.fields` for this.
It returns a map of field names to values, and the map leaves out information that these tools need:

- A map has no order. A serializer can't write the fields in declaration order.
- A map can't store `nil`, and `class.fields` puts `none` there instead. A field that really holds `none` looks the same.
- A serializer that rebuilds an object has to know which fields are primary constructor parameters and what their positions are.
- Functions, `static` members, nested classes, and the members that a trait expects aren't listed at all.

## Design

We add these functions to the `class` library and change what `class.fields` returns:

```luwu
declare class: {
    member: (x: class | object | trait, name: string) -> class.Member<unknown>,
    members: (x: class | object | trait, include_private: boolean?) -> { class.Member<unknown> },
    fields: (x: class | object | trait, include_private: boolean?) -> { class.Member<unknown> },
    traits: (x: class | object | trait) -> { trait },
    path: (c: class | trait) -> class.Path,
}
```

`class.children` and `class.parent` are specified in [Nested Declarations](../nested-declarations.md).

### `class.Member`

```luwu
class ClassMember<T>(
    public const name: string,
    public const value: Option<T>,
    public const visibility: "public" | "private",
    public const placement: string,
    public const position: number?,
    public const kind: "field" | "function"
)
    function get(self, object: unknown): T
    function is(self, ...: string): boolean
    function on(self, ...: "objects" | "classes" | "traits"): boolean
end
```

- `value` is `Some` with the value of the member. It's `None` when a field of each object is read through the class, and for a member that a trait
  only expects. A field that holds `nil` has the value `Some(nil)`.
- `placement` is `"own"`, `"static"`, or `"shared"`. Any other placement is an `inherit(...)` pattern. A field of each object has the placement
  `"inherit(objects)"`.
- `position` is the position of a primary constructor parameter and starts at 1. It's `nil` for every other member.
- `kind` is `"function"` for functions and methods. It's `"field"` for everything else, including a nested class, because a nested class is stored in
  an `own const` field.
- `get(object)` reads the member from any object of the class. Any other value raises an error.
- Only the VM constructs `class.Member` objects.

`tostring(member)` returns the declaration of the member without its type:

```luwu
class Account(
    public const owner: string,
    private pin: number = 0
)
    public balance = 0

    public function deposit(self, amount: number)
        self.balance += amount
    end
end

const ada = Account("Ada")
print(class.member(ada, "owner")) -- public const owner = "Ada"
print(class.member(Account, "owner")) -- public const owner
print(class.member(Account, "owner"):get(ada)) -- Ada
print(class.member(Account, "deposit")) -- public shared function deposit
```

### `member:is`

`member:is(...)` returns `true` when every word passed to it describes the member. The words match the keywords of a declaration:

| words | what they describe |
|---|---|
| `public`, `private` | the visibility |
| `field`, `function` | the kind |
| `const`, `final`, `scoped` | the modifiers |
| `own`, `static`, `shared`, `inherit(...)` | the placement |
| `nested`, `variant`, `associated` | a class, trait, enum, or tag declared in the body |
| `expect`, `class to implement`, `trait to implement` | a member that a trait expects |

```luwu
trait Event
    static const MAX_LISTENERS = 100
    expect function describe(self): string
    variant class Join(public player: string)
        public function describe(self): string
            return `{self.player} joined`
        end
    end
    associated class Listener end
end

for _, member in class.members(Event) when member:is("nested") do
    print(member.name, member:is("variant")) -- Join true, then Listener false
end

print(class.member(Event, "MAX_LISTENERS"):is("public", "static", "const")) -- true
print(class.member(Event, "describe"):is("expect", "function")) -- true
```

- A placement can be written as its keyword or as its `inherit(...)` pattern. `"static"` and `"inherit(own & classes)"` describe the same members. The
  names inside a pattern can be in any order.
- `own` and `static` both put a member of a class on the class value. Both words describe such a member, whichever one declared it. In a trait they're
  different placements.
- Every nested declaration is either `variant` or `associated`. A class nested in another class is `associated`. A trait that isn't an enum can have
  variants too, such as `Error.NotFound`.
- A field that holds a class declared somewhere else, as in `own const Alias = Other`, isn't `nested`.

The following calls raise `Error.InvalidValue` with `Misuse` blame:

- A call with a word that `is` doesn't know, such as `"statci"`. We raise here because returning `false` would hide the typo.
- A call with two words that can't describe the same member, such as `"field"` and `"function"`. The error doesn't depend on which member is asked.
- A call that puts several words in one string, such as `"public static"`.

### `member:on`

`member:on(...)` returns `true` when every reader passed to it can read the member. The readers are `"objects"`, `"classes"` for class values, and
`"traits"` for the traits that need the trait. `member:on("classes")` is true for `shared` members
too, because class values can read `shared` members. `member:is("static")` is false for a `shared` member.

`on` raises an error for a placement keyword and names `is` in the message. `is` does the same for a reader.

### Finding and listing members

`class.member(x, name)` returns one member and raises an error when `x` has no member with that name.

`class.members(x)` lists different members depending on `x`:

| `x` | members |
|---|---|
| an object | what the object can read, including the values |
| a class | what the class value and its objects can read |
| a trait | what the trait declares, including the members it expects |

- The parameters of the primary constructor come first, and then the other fields of each object. Functions and the fields on the class value
  follow.
- `class.fields(x)` lists only the fields of each object.
- For a trait, `class.fields` lists the fields that the trait declares or expects. An enum is a trait, and its variants aren't in the list.
- `class.fields` also takes a tag, a tag's constructor, and the values the constructor makes. The list holds the field that the tag is declared
  with, or nothing when the tag has no field.
- The positions of a bundle are `const` fields named `"1"`, `"2"`, and so on.
- The lists are frozen. Listing the same class again returns the same list, unless the class value has a field that can be reassigned.

### Private members

We don't let the result of a listing depend on who asks for it. `class.members(x)` and `class.fields(x)` leave out private members even inside the
class. Code of the class can pass `true` for `include_private` to list private members too. The same call raises an error anywhere else:

```luwu
class Vault(private code: number)
    public function field_count(self): number
        return #class.fields(self, true)
    end
end

const vault = Vault(1234)
print(#class.fields(vault), vault:field_count()) -- 0 1
class.fields(vault, true) -- error: only code inside 'Vault' can list its private fields
```

- `class.member` raises an error when code outside the class names a private member.
- Code of a trait can use `class.member` to read a private member that the trait declares, on any object that implements the trait.
- `class.member`, `class.members`, `class.fields`, and `class.traits` raise an error for a class that implements `class.Opaque` and for its objects.
  Code of the class gets the same error.

### `class.traits`

`class.traits(x)` lists the traits in the `implements` list as written, and then the traits that those need. Each trait appears once. When `x` is a
trait, the list starts from its `needs` list. The list is frozen, and a class and its objects share it.

```luwu
trait Named
    public name = "Oreo"
end
trait Pet needs Named end
class Cat implements Pet end

for _, found in class.traits(Cat) do
    print(class.name(found)) -- Pet, then Named
end

print(class.implements(Cat(), Named)) -- true
print(class.implements(Cat, Named)) -- false
```

The class value `Cat` has no `name`, because only the objects of `Cat` get that field. `class.implements` is false for `Cat` for this reason, while
`class.traits` lists what the objects implement. Use `table.find(class.traits(C), T)` to check whether the objects of `C` implement `T`.

### `class.path`

`class.name` returns the name a class was declared with and leaves out the classes around it. `class.path(C)` returns a `class.Path` with two frozen
lists: `classes` goes from the outermost class to `C`, and `names` has the name that reaches each class. `tostring(path)` joins the names with dots.

```luwu
class Menu
    class Item end
    own const Entry = class MenuEntry end
end

print(class.path(Menu.Item)) -- Menu.Item
print(class.path(Menu.Entry), class.name(Menu.Entry)) -- Menu.Entry MenuEntry
```

### Type system

- `class.member` with a literal name returns a `class.Member` of the type of that member. The listings return `class.Member<unknown>`.
- The parameters of `is` and `on` are unions of the accepted words. Editors can complete the words, and the type checker reports a misspelled one.
- The type checker reports two words in an `is` call that can't describe the same member. It shares the rules with the VM. It doesn't report a
  variable whose type is a union of words, because the call can still be correct.
- The type checker reports wrong words in `--!strict` modules only. A call with wrong words raises at runtime in every mode.

## C API

This RFC adds no C functions. An embedder can call the functions of the `class` library. `lua_getfieldcount` and `lua_getfieldinfo` from
[Native classes and traits](./native-classes-and-traits.md) read the fields of a class without it.

## Compatibility

`class.fields` changes in a breaking way. In [Classes](./classes.md) it returns a map of names to values and a boolean `complete`. With the flags of
this RFC enabled, it returns a list of `class.Member` objects and no second value.

This RFC adds no keywords and no syntax.

## Drawbacks

- Any code that holds an object can list its public members unless the class implements `class.Opaque`.
- Listing the members of an object creates a `class.Member` for each one. Reading the same field from many objects is cheaper with one
  `class.member(C, name)` and a `get` for each object.
- Typos in `is` are only found at runtime outside `--!strict` modules.

## Alternatives

- **A property for each modifier**, such as `isconst` and `isfinal`. We built this first. Each modifier needed another property, and one `is` method
  replaces the whole set.
- **A property for nested declarations**, such as `role: "variant" | "associated" | nil`. We found no name that made sense for all three values, and
  the property overlapped with `kind`.
- **`class.variants(E)`**. It overlaps with `class.members` and `member:is("variant")`.
- **Several words in one string**, as in `is("public static field")`. The type would have to be `string`, and the type checker couldn't check the
  words. `"inherit(own & classes)"` also has spaces already.
- **`trait.classes(T)`** to list every class that implements a trait. The result would depend on which modules have loaded.

## Future work

- **Filters.** `class.members` and `class.fields` could take a `class.MemberFilter` instead of the `include_private` boolean. We haven't settled its
  design.
- **Errors in `--!nonstrict` modules** for misspelled and contradicting words.

## Prior art

- **Java** and **C#** describe each member with an object (`java.lang.reflect.Field`, `System.Reflection.FieldInfo`), as `class.Member` does.
- **Python** returns the attributes of most objects as a dictionary, `__dict__`, much like the map that `class.fields` used to return.
- **Ruby** lists the names of an object's instance variables with `instance_variables`.
