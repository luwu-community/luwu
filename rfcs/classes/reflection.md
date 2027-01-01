# Class Reflection

> **WIP: agent-written draft.** While the Luwu community grows, `integration` temporarily accepts agent-written RFCs as specifications for
> experimental features ([AI policy](https://luwu.org/development/ai-policy.html)). This RFC must be redesigned and rewritten primarily by humans
> before it's accepted.

Status: Implemented (Flagged)

FFlags:

- LuwuClasses (the `class` library)
- LuwuTraits (reflection of traits, `class.Opaque`, and the types of the reflection functions)
- LuwuNonePrimitive and DebugLuwuTryExpressions (`Option`, `None`, and the `Error` variants that reflection raises)
- DebugLuwuNestedDeclarations and LuwuDeclareStatements (`class.path`)

Interactions with other features:

- DebugLuwuTags (reflection of tags)
- DebugLuwuBundles (reflection of bundles)

## Summary

Class reflection lets a program inspect the members of a class, trait, tag, or object at runtime.

This program generates an API reference page in Markdown with the traits, public fields, and public functions of any class:

```luwu
--- Generates the API reference page of a class in Markdown
const function document(documented: class): string
    const lines = { `# {class.path(documented)}` }

    for _, implemented in class.traits(documented) do
        table.insert(lines, `Implements {class.name(implemented)}.`)
    end

    table.insert(lines, "## Fields")
    for _, field in class.fields(documented) do
        const note = if field:is("const") then " (read-only)" else ""
        table.insert(lines, `- {field.name}{note}`)
    end

    table.insert(lines, "## Functions")
    for _, member in class.members(documented) when member:is("function") do
        const separator = if member:on("objects") then ":" else "."
        table.insert(lines, `- {class.name(documented)}{separator}{member.name}()`)
    end

    return table.concat(lines, "\n")
end

trait Priced
    expect price: number
end

class Shop
    class Item(
        public const name: string,
        public price: number,
        private supplier: string
    ) implements Priced
        public function discount(self, percent: number)
            self.price *= 1 - percent / 100
        end

        public function free(name: string): Item
            return Item(name, 0, "none")
        end
    end
end

print(document(Shop.Item))
-- # Shop.Item
-- Implements Priced.
-- ## Fields
-- - name (read-only)
-- - price
-- ## Functions
-- - Item:discount()
-- - Item.free()
```

We extend the `class` library with these functions:

- `class.members`, `class.fields`, and `class.member` return members as `class.Member` objects.
- `class.traits` returns the traits that a class or tag implements, or that a trait needs.
- `class.path` returns the canonical path to a class, trait, or tag as a `class.Path`.

## Motivation

We think introspection and reflection are very important to a dynamic language. One of our guiding principles is that anything that can be written in
Luwu should be reflectable to Luwu. A program should be able to read everything that a class declares.

Without reflection, every class needs handwritten code to be printed or serialized. That code breaks when someone adds a field and forgets to update
it.

Code that needs to interoperate with other code is often limited by source-code-only approaches. With this RFC, you can write these programs in Luwu
for classes that they don't know in advance:

- A serializer that writes the fields of an object in declaration order and passes them to the constructor to rebuild the object.
- A debug printer that shows the value, visibility, and modifiers of each field.
- A documentation generator that lists the functions, static members, and nested classes of a class.
- A test tool that checks which members a trait expects.

## Design

This function prints the public fields of any object:

```luwu
const function dump(value: object)
    print(class.name(value))
    for _, field in class.fields(value) do
        print(`  {field}`)
    end
end

class Account(
    public const owner: string,
    private pin: number = 0
)
    public balance = 0

    public function deposit(self, amount: number)
        self.balance += amount
    end
end

dump(Account("Ada"))
-- Account
--   public const owner = "Ada"
--   public balance = 0
```

The private field `pin` isn't listed.

We add these functions to the `class` library and change what `class.fields` returns:

```luwu
type Declaration = class | trait | tag
type Nominal = Declaration | object
type Member = class.Member<magic>

declare class: {
    member: (x: Nominal, name: string) -> Member,
    members: (x: Nominal, private: boolean?) -> { read Member },
    fields: (x: Nominal, private: boolean?) -> { read Member },
    traits: (x: Nominal) -> { read trait },
    path: (x: Declaration) -> class.Path,
}
```

The library also has `class.children` and `class.parent` for [nested declarations](../nested-declarations.md).

[Upstream's classes RFC](https://github.com/luau-lang/rfcs/blob/master/docs/syntax-classes.md) doesn't let scripts read the name of a class because
a class could impersonate another type. We don't think impersonation is a problem because we provide ample APIs of opportunities to validate a class
is who it says it is. To check the class or traits of an object, code can use `is`,
`implements`, or `class.isinstance` instead of comparing names.

### Private members

We choose to omit listing private members in the reflection API by default, even when the reflection APIs are called within the owning nominal. This
is because most times, functions call these APIs to immediately return the members to an external caller, and we want them to make it intentional to
leak private access by passing `true` for `private`.

- **`class.members` and `class.fields`:** only code of the nominal can pass `true` for `private`. We raise an `Error.PermissionDenied` with `Failure`
  blame when any other code does.
- **`class.member`:** code of the nominal can look up each of its private members by name. Code of a trait can look up the private members that the
  trait declares. We raise an `Error.PermissionDenied` with `Failure` blame when any other code passes the name of a private member.

```luwu
class Vault(
    private code: number
)
    public function field_count(self): number
        return #class.fields(self, true)
    end
end

const vault = Vault(1234)
print(#class.fields(vault), vault:field_count()) -- 0 1
class.fields(vault, true) -- Error.PermissionDenied: only code inside 'Vault' can list its private fields
class.member(vault, "code") -- Error.PermissionDenied: 'code' is private to class 'Vault'
```

### Opaque classes

A user or embedder can choose to make a class opaque to reflection by implementing the `class.Opaque` trait. We raise an
`Error.PermissionDenied` with `Failure` blame when code reads the members or traits of the class or its objects, even from inside the class.
The name and path of the class can still be read.

We chose `Failure` because most callers don't know that a class can be opaque. `try` can catch a `Failure`, but a `Misuse` or a `Defect` would stop
the user's program.

### Classes that haven't implemented their traits

We raise an `Error.InvalidState` with `Misuse` blame when code passes a class to `class.member`, `class.members`, `class.fields`, or `class.traits`
before the class has implemented its traits. The class doesn't have the members from those traits yet.

### Canonical paths

Code can reach the same class through a variable, an object, or a field of another class. Its canonical path only goes through the declarations that
it's nested in, and `class.path` always returns that path:

```luwu
class Shop
    class Item end
end

class Inventory
    own const Stored = Shop.Item
end

const Product = Shop.Item
const sword = Shop.Item()

print(class.path(Shop.Item)) -- Shop.Item
print(class.path(Inventory.Stored)) -- Shop.Item
print(class.path(Product)) -- Shop.Item
print(class.path(class.of(sword))) -- Shop.Item
```

`Inventory.Stored` isn't the canonical path because `Item` is declared in `Shop`. `Inventory` only has a field that holds the class.

### `class.fields`

Returns an array with the fields of each object. Primary constructor parameters come first, and the other fields follow in declaration order.

- For a trait, the array has the fields that the trait declares or expects. It doesn't have the variants of an enum.
- The positions of a bundle are `const` fields named `"1"`, `"2"`, and so on.
- The array is frozen. Listing a class again returns the same array.

### `class.members`

Returns an array with every member, including functions and static members. The fields from `class.fields` come first. Functions and static fields are
last.

You can pass any nominal to `class.members`:

- Pass a class to list every member that the class declares or gets from a trait.
- Pass an object to list the members that the object can read and their values. Static members aren't in this array.
- Pass a trait to list the members that the trait declares or expects.
- Pass a tag to list the field of the tag and the members of its `with` body. Functions that the tag gets from a trait aren't in this array, but
  `class.member` finds them by name.

Pass an enum to `class.members` to list its variants along with its other members. A variant can be a class or a tag, and `class.fields` reads the
fields of both. In this example, `log_line` can describe an event without knowing which variant of `Event` it is:

```luwu
enum Event
    class Message(const author: string, const text: string)
        function preview(self): string
            return self.text:sub(1, 20)
        end
    end

    tag Join(player: string)
    tag Shutdown
end

--- Writes any event as one line of a log
const function log_line(event: object | tag): string
    const fields = {
        for _, field in class.fields(event)
        give `{field.name}={field:get(event)}`
    }
    return `{class.name(event)} {table.concat(fields, " ")}`
end

print(log_line(Event.Message("ada", "hello"))) -- Message author=ada text=hello
print(log_line(Event.Join("taz"))) -- Join player=taz

for _, variant in class.members(Event) when variant:is("variant") do
    print(variant.name) -- Message, then Join, then Shutdown
end
```

The array is frozen. Listing a class again returns the same array unless the class has a static field that can be reassigned.

### `class.member`

Returns the member with the name that you pass. We raise an `Error.MissingMember` with `Failure` blame when there's no member with that name So that
cajjers can use `dry` expressions or escapements to check if a member exists.

Use `try` with `class.member` to check whether an object of any class has a certain member. This function looks for a `save` method:

```luwu
const function is_saveable(value: object): boolean
    const found = try class.member(value, "save")
    return if found is Ok(save) then save:is("shared", "function") else false
end

class Player(id: string)
    function save(self)
        print(`saving {self.id}`)
    end
end

class Item(id: string) end

print(is_saveable(Player("ada"))) -- true
print(is_saveable(Item("sword"))) -- false
```

### `class.traits`

Returns an array of all the traits that a class or tag implements or a trait needs:

```luwu
trait Named
    name = "Oreo"
end
trait Pet needs Named end
class Cat implements Pet end

for _, found in class.traits(Cat) do
    print(class.name(found)) -- Pet, then Named
end

print(class.implements(Cat(), Named)) -- true
print(class.implements(Cat, Named)) -- false
```

- `Cat` gets `Named` because `Pet` needs it.
- The traits in the `implements` or `needs` list come first.
- For an object, `class.traits` returns the array of its class.
- A trait is never listed twice.

`class.implements(Cat, Named)` returns `false` because only the objects of `Cat` have the field `name`. Use `table.find(class.traits(Cat), Named)` to
check what the objects implement.

### `class.path`

Returns the [canonical path](#canonical-paths) as a `class.Path`. `class.name(C)` only returns the name from the declaration:

```luwu
class Menu
    own const Entry = class MenuEntry end

    class Item end
end

print(class.path(Menu.Item)) -- Menu.Item
print(class.path(Menu.Entry), class.name(Menu.Entry)) -- Menu.Entry MenuEntry
```

Use `class.path` to tell apart two classes with the same name, such as the two `Item` classes in this example:

```luwu
class Shop
    class Item end
end

class Inventory
    class Item end
end

const function log_created(created: class)
    print(`created {class.name(created)}, which is {class.path(created)}`)
end

log_created(Shop.Item) -- created Item, which is Shop.Item
log_created(Inventory.Item) -- created Item, which is Inventory.Item
```

To get the path of a tag, pass the constructor of the tag. We raise an `Error.InvalidValue` with `Misuse` blame when code passes a tag that holds a
value, such as `Event.Join("taz")`.

### `class.Member`

A `class.Member` represents the declaration of a single field or function in a nominal and is the primary reflection surface for our API. It tells you
the name, visibility, and modifiers of the member.

In `class.Member<T>`, `T` is the type of the member.

Only the VM constructs `class.Member` objects for now. We plan to let users construct them for [`class.create`](#future-work).

#### `public const name: string`

The name that the member was declared with. Use it to label a value when you print or save an object. You can also pass it to `class.member` to find
the same member again.

#### `public const value: Option<T>`

Exposes the value of the member in a `Some`, or `None` when there's nothing to read:

- a field of each object that you look up through the class
- a member that a trait expects

We chose an `Option` because a field can hold `nil`. If `value` were the plain value, `nil` could mean that the field holds `nil` or that there's
nothing to read. With an `Option`, a field that holds `nil` gives `Some(nil)`.

```luwu
print(class.member(Account("Ada"), "owner").value) -- Some("Ada")
print(class.member(Account, "owner").value) -- None
```

#### `public const visibility: "public" | "private"`

The access specifier of the member. Use it to tell public and private members apart when you list both by passing `true` for `private`.

#### `public const placement: string`

Tells you where the member exists. You can read some members from objects, some from the class, and some from both:

```luwu
class Counter
    static made = 0
    count = 0

    function reset(self)
        self.count = 0
    end
end

for _, member in class.members(Counter) do
    print(member.name, member.placement)
end
-- count inherit(objects)
-- reset shared
-- made static
```

- `"inherit(objects)"`: you can only read the member from objects. Fields have this placement by default.
- `"static"`: you can only read the member from the class, like `Counter.made`.
- `"shared"`: you can read the member from objects and from the class. Methods have this placement by default.
- `"own"`: you can only read the member from the trait that declares it.

`static` and `shared` are sugar for more than one [placement](./traits.md#member-placements): `inherit(own & classes)` and
`inherit(own & classes & objects)`. Combinations without a keyword are written as a pattern, such as `"inherit(own & objects)"`.

#### `public const position: number?`

The position of a [positional field](./positional-fields-pattern-matching-destructuring.md#positional-fields), or `nil` for any other member.
Positions decide which fields you get from destructuring and from access by number, like `point.1`.

In this class, `x` and `y` have positions and `label` doesn't:

```luwu
class Point(x: number, y: number)
    label = "start"
end

for _, field in class.fields(Point) do
    print(field.name, field.position) -- x 1, then y 2, then label nil
end

const .(x, y) = Point(3, 4)
print(x, y) -- 3, 4
```

#### `public const kind: "field" | "function"`

Whether the member is a field or a function. Methods have the kind `"function"`. Nested classes have the kind `"field"` because they are in
`own const` fields of the same name.

#### `public function get(self, object: unknown): T`

Reads the member from any object of the class. For the field of a tag, `get` takes a value of that tag. We raise an `Error.InvalidType` with `Misuse`
blame when code passes any other value.

```luwu
print(class.member(Account, "owner"):get(Account("Ada"))) -- Ada
```

#### `public function __tostring(self): string`

Returns the declaration of the member as a string. The string doesn't include the type of the member because types are erased at runtime.

```luwu
print(class.member(Account("Ada"), "owner")) -- public const owner = "Ada"
print(class.member(Account, "owner")) -- public const owner
print(class.member(Account, "deposit")) -- public shared function deposit
```

#### `public function is(self, ...: string): boolean`

Checks if the member was declared with certain modifiers. Returns `true` when every word that you pass describes the member. This loop prints the
fields that can change:

```luwu
class Settings(const version: number)
    volume = 5
    muted = false
end

for _, field in class.fields(Settings) when not field:is("const") do
    print(field.name) -- volume, then muted
end
```

`is` accepts these words:

| words | what they describe |
|---|---|
| `public`, `private` | the visibility |
| `field`, `function` | the kind |
| `const`, `final`, `scoped` | the modifiers |
| `own`, `static`, `shared`, `inherit(...)` | the placement |
| `nested`, `variant`, `associated` | a class, trait, enum, or tag declared in the body |
| `expect`, `class to implement`, `trait to implement` | a member that a trait expects |

This trait has two nested classes:

```luwu
trait Event
    expect function describe(self): string

    static const MAX_LISTENERS = 100

    variant class Join(player: string)
        function describe(self): string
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

- A placement can be written as its keyword or as its canonical `inherit(...)` pattern. `"static"` and `"inherit(own & classes)"` describe the same
  members. The names inside a pattern can be in any order.
- `own` and `static` mean the same in a class. They're different placements in a trait.
- A field that holds a class declared somewhere else, as in `own const Alias = Other`, isn't `nested`.

We raise an `Error.InvalidValue` with `Misuse` blame when code passes:

- A word that `is` doesn't know, such as `"statci"`. Returning `false` would hide the typo.
- Two words that can't describe the same member, such as `"field"` and `"function"`. We raise for every member, whatever its kind.
- Several words in one string, such as `"public static"`.

#### `public function on(self, ...: "objects" | "classes" | "traits"): boolean`

Checks if a member exists on all of the given placements:

- `"objects"`: the objects of the class
- `"classes"`: the class, or the classes that implement a trait
- `"traits"`: the traits that need a trait

`on` and `is` can give different answers. For a `shared` member, `member:on("classes")` returns `true` because you can read the member from the class.
`member:is("static")` returns `false` because the member wasn't declared `static`.

This class has one member of each kind:

```luwu
class Counter
    static made = 0
    count = 0

    function reset(self)
        self.count = 0
    end
end

for _, member in class.members(Counter) do
    print(member.name, member:on("classes"), member:on("objects"))
end
-- count false true
-- reset true true
-- made true false
```

`on` doesn't accept `static` and `shared` because each of these words is sugar for several placements. We raise an `Error.InvalidValue` with `Misuse`
blame when code passes `"static"`, `"shared"`, or `"own"` to `on`, or passes `"objects"`, `"classes"`, or `"traits"` to `is`. The message names the
method to use instead.

### `class.Path`

A `class.Path` holds the declarations on a canonical path, because a string such as `"Shop.Item"` could mean a different class in each module:

```luwu
class Shop
    class Item end
end

const function is_nested_in(inner: class, outer: class): boolean
    return table.find(class.path(inner).classes, outer) ~= nil
end

print(is_nested_in(Shop.Item, Shop)) -- true
print(class.path(Shop.Item)) -- Shop.Item
```

Only the VM constructs `class.Path` objects.

#### `public const classes: { read Declaration }`

The declarations in the path. The outermost one is first, and the declaration that you passed to `class.path` is last. Use `classes` to find out what
a class is nested in:

```luwu
class Game
    class Player
        class Inventory end
    end
end

const path = class.path(Game.Player.Inventory)
print(path.classes[1] == Game) -- true
print(path.classes[#path.classes - 1] == Game.Player) -- true
```

For a class that isn't nested, the array only has the class itself. The array is frozen.

#### `public const names: { read string }`

The names in the path. The name of the outermost declaration is first, and the name of the declaration that you passed to `class.path` is last. Use
`names` to write the path in another format, such as a file path:

```luwu
class Menu
    own const Entry = class MenuEntry end
end

const names = class.path(Menu.Entry).names
print(table.concat(names, "/")) -- Menu/Entry
```

Each name is the one that code uses to reach the declaration. The last name here is `Entry` because code writes `Menu.Entry`. `class.name(Menu.Entry)`
returns `MenuEntry`, the name from the declaration. The array is frozen.

#### `public function __tostring(self): string`

Returns the names joined with dots, as you write the path in code. Luwu calls it when you print a path or put it in an interpolated string. Call
`tostring` on the path when you need a string, such as for the key of a table.

### Type system

When the type checker knows the class and the name of a member, it also knows the type of the member. An array from `class.fields` or `class.members`
has the union of the types of its members:

```luwu
const ada = Account("Ada")
const owner = class.member(ada, "owner") -- class.Member<string>
const fields = class.fields(ada) -- { read class.Member<string | number> }

const function find(value: object, name: string)
    return class.member(value, name) -- class.Member<unknown>
end
```

In `find`, the type is `unknown` because `value` can be an object of any class and `name` isn't a literal.

A function that works with the members of any class takes a `{ read class.Member<unknown> }`. Without `read`, the type checker rejects an array with
more precise types, such as `fields`:

```luwu
const function print_names(members: { read class.Member<unknown> })
    for _, member in members do
        print(member.name)
    end
end

print_names(fields) -- owner, then balance
```

The types of `is` and `on` list the words that each of them accepts, and editors can complete the words. In `--!strict` modules, we report a TypeError
for a misspelled word, and for two words that can't describe the same member:

```luwu
owner:is("cosnt") -- TypeError
owner:is("field", "function") -- TypeError
```

We don't report a variable whose type is a union of words because the call can still be correct. At runtime, we raise the `Error.InvalidValue` in
every mode.

## C API

An embedder can [create classes and traits from C](./native-classes-and-traits.md). We add functions that read the same information back from a class
or trait. They work on classes written in Luwu too:

```c
LUA_API int lua_getmembercount(lua_State* L, int idx);
LUA_API int lua_getmemberinfo(lua_State* L, int idx, int member);
LUA_API int lua_getmembervalue(lua_State* L, int idx, int member);
LUA_API int lua_getmemberdefault(lua_State* L, int idx, int member);
LUA_API int lua_gettraitcount(lua_State* L, int idx);
LUA_API int lua_gettrait(lua_State* L, int idx, int trait);
```

This code prints the name of every public function of the class at `idx`:

```c
for (int member = 1; member <= lua_getmembercount(L, idx); member++)
{
    int flags = lua_getmemberinfo(L, idx, member);
    if (flags == -1)
        continue; // the VM uses this number itself

    bool isfunction = flags & (LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_CLASSMETHOD);
    if (isfunction && !(flags & LUA_CLASSMEMBER_PRIVATE))
        printf("%s\n", lua_tostring(L, -1));
    lua_pop(L, 1);
}
```

The reflection functions in C ignore `private`, like every C function that reads a class. They also work on opaque classes and builtin classes. For a
tag, use `lua_gettagname`, `lua_gettagfield`, and `lua_gettagpayload` instead.

An embedder can build a native class from the fields, constant defaults, and C functions of another class. The functions of a class written in Luwu
can't be copied because they're compiled for that class. `lua_newclass`, `lua_newtrait`, and `lua_setqualified` raise an error when code passes one.

### `lua_getmembercount`

Returns the highest member number of the class, trait, or object at `idx`, or 0 for any other value. Members are numbered from 1. They include private
members and members from traits. The VM keeps some of the numbers for itself. Skip a number when `lua_getmemberinfo` returns -1 for it.

The numbers of a class change when it implements a trait. Implement the traits before you store a number.

### `lua_getmemberinfo`

Pushes the name of a member. Returns the `LUA_CLASSMEMBER_*` flags that `lua_newclass` and `lua_newtrait` accept. Returns -1 and pushes nothing when
there's no member with that number.

- The number of an object's field is also its slot in `lua_getfieldslot`.
- The constructor is a member with the name `__init`. `class.members` doesn't list it.
- A function that a Luwu trait expects always has the flag `LUA_CLASSMEMBER_FUNCTION`. The trait doesn't store whether the function takes `self`.

### `lua_getmembervalue`

Pushes the value of a member and returns 1. The value of a function member is the function. Returns 0 and pushes nothing when there's nothing to read,
in the same cases where `value` is `None` in Luwu.

### `lua_getmemberdefault`

Pushes the default of a field and returns 1. This is the value that `lua_setmemberdefault` sets. Returns 0 and pushes nothing when the field has no
default.

A class written in Luwu can compute the default of a field for each object, as in `items = {}`. `lua_getmemberdefault` returns 0 for every object
field of such a class, including fields with a constant default.

### `lua_gettraitcount` and `lua_gettrait`

`lua_gettraitcount` returns the number of traits that a class implements or a trait needs. `lua_gettrait` pushes one of them and returns 1. Traits are
numbered from 1. It returns 0 and pushes nothing when there's no trait with that number.

Call `lua_traitneeds` on a trait before you read its traits with these functions.

## Compatibility

This RFC changes what `class.fields` returns. It [used to return](./classes.md) a map of names to values and a boolean `complete`. With the flags
of this RFC enabled, it returns an array of `class.Member` objects and no second value. This isn't a compatibility break because Luwu hasn't reached
version 0.1.0 yet.

This RFC adds no keywords and no syntax.

## Drawbacks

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

- **`class.create`.** We plan to expose a function that creates a class at runtime from `class.Member` objects that users construct.
- **Filters.** `class.members` and `class.fields` could take a `class.MemberFilter` instead of the `private` boolean. We haven't settled its
  design.
- **Errors in `--!nonstrict` modules** for misspelled and contradicting words.

## Prior art

- **Java** and **C#** also describe each member with an object: `java.lang.reflect.Field` and `System.Reflection.FieldInfo`.
- **Python** returns the attributes of most objects as a dictionary, `__dict__`, much like the map that `class.fields` used to return.
- **Ruby** lists the names of an object's instance variables with `instance_variables`.
