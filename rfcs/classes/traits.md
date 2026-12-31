# Traits

Status: Implemented (Flagged)

FFlag: LuwuTraits, LuwuClasses

## Summary

Adds new `trait` syntax and semantics for classes.

```luwu
trait Entity
    expect name: string
    parent: GameObject? = nil
    id = next_id()

    function __tostring(self)
        return `Entity {class.name(self)}(name = {self.name})`
    end
end
trait Health
    expect hp: Hp
    expect function died?(self, dealer: DamageDealer?)
    function heal(self, amount: number)
        self.hp += amount
    end
    final function is_alive(self)
        return self.hp.current ~= 0
    end
    function take_damage(self, amount: number, dealer: DamageDealer?)
        self.hp -= amount
        if dealer and self.died and not self:is_alive() then
            self:died(dealer)
        end
    end
end
trait DamageDealer needs Entity end
class Npc(name: string) implements Entity end
class Enemy(name: string, hp: Hp) implements DamageDealer, Health end
class Player(name: string, user_id: Id) implements DamageDealer, Health
    hp = Hp(100)
    function died(self, dealer: DamageDealer?)
        if dealer then
            print(`Killed by {dealer}`)
        end
    end
end

trait Json needs serialization.Codec<JsonReadConfig, JsonWriteConfig>
    scoped function encode<T>(value: JsonSerializable<T>, config: JsonWriteConfig?)
    end
    -- ...
    expect function detect?(value: string | buffer, position: number): boolean
end
class Row(
    index: number,
    name: Name,
    company_id: string,
    is_contractor: boolean
) implements Json, CsvRow
    -- ...
    function Json.detect(value: string | buffer, position: number): boolean
        -- ....
    end
end
const row = Row(1, Name("John", "Doe"), "12312", false)
-- as json
const jsonified = row:Json:encode()
-- as csv
const writeablerow = row:CsvRow:encode()
```

## Motivation

<!-- Why are we doing this? What use cases does it support? What is the expected outcome? -->

Many nontrivial usecases for classes demand that classes can be related to one another, share functionality, and be substituted
for one another. The ability to define shared code and and shared behavior is integral to abstraction and code reusability in OOP.

Usually, this sort of feature takes shape as classical inheritance and/or some forms of interfaces/mixins/trait system. If we went with classical
inheritance, we would have to figure out how constructors would work, how `private` access could be locked to specific layers,
how to allow multiple 'layers' of classes with their own `private` fields to even exist (that can shadow private fields from base classes they
inherit from), a `protected` modifier, etc.

This seems like quite a lot of trouble for a feature that's primarily meant to allow code reuse and polymorphism, and implementing classical
inheritance in this way would negatively affect implementation complexity, semantic complexity, and performance.

Traits are a form of behavioral inheritance that allows reusable functionality without mixing behavior with identity. Crucially, our implementation of
traits is single-level, which means traits don't actually carry their own data nor functionality. This means that all functionality is resolved by the
class, with any conflicts between implemented traits also resolved by the class. Additionally, traits incentivize users to break up their classes into
smaller, reuseable pieces of functionality instead of making huge base classes they inherit from.

## Design

<!-- This is the bulk of the proposal. Explain the design in enough detail for somebody familiar with the language to understand, and include examples
of how the feature is used.

Although design should be specific, it shouldn't be so technical or theoretic that a moderately experienced Luwu user could not readily understand it.

If this is a user-facing feature that needs type system (`Analysis`) and/or editor (`luwu-lsp`) support, also describe the relevant type system and
editor design in subsections named `### Type system` and/or `### Editor support` or similar. -->

Traits are very similar to classes; in fact, they're classes internally. The main difference between traits and classes is that traits cannot be
constructed and traits can define members that don't exist yet.

### Trait definition syntax

Traits are introduced with a new trait syntax very similar to classes:

```luwu
trait Foo end
trait Animal
    expect species: string
    final function is_living_being(self)
        return true
    end
end
trait Healthed(
    hp = 100
)
    max_hp = hp
    function is_alive(self)
        return self.hp > 0
    end
    function full_heal(self)
        self.hp = self.max_hp
    end
end
trait Iterable<T>
    expect public function __len(self): number
    expect public function __iter(self): () -> (number, T)
end
trait Listable<T> needs Iterable<T>
    expect private inner: Container<T> | { T }
    expect public function front?(self): T?
    expect public function back?(self): T?
end
```

Specifically:

- A trait definition contains the trait header and trait body.
- The trait header starts with the contextual keyword `trait`,
- is followed by the trait's name, which must be a valid identifier unrelated to contextual keywords related to classes and traits,
- may be followed by an optional generic parameters list, just like classes,
- may be followed by a trait primary parameters list, which can contain defaults.
  - Unlike the class primary constructor parameter list, the trait primary parameters list may not be preceded by an access specifier.
  - The trait primary parameters list follows the same syntax as the class primary constructor parameters list.
- The `needs` keyword may follow the optional parameters list, followed by a comma separated list of the traits that this trait requires.
  Trailing commas are not permitted.
  - The list may be surrounded by parentheses (`needs (A, B)`), so a long list can be written one trait per line; the same goes for a class's
    `implements` list.
- After the trait header starts the trait body.
- The trait body can more-or-less contain the same elements the class body can contain, with some exceptions:
  - Fields and functions without defaults are not allowed.
  - The trait body may `expect` members, which are fields or functions the implementing class must specify to implement the trait.
    - Fields may be expected via `expect fieldname: type` syntax. The type annotation is optional.
    - If a function is optional for the class to implement, its identifier should be followed by a `?` before the function parameter list.
  - A real `function __init` may not be defined by traits, but traits may `expect` a `function __init` of a certain shape.
  - Traits may define a real `function __create`, which allows them to be factories of concrete classes.
  - Traits may define a `final function __implemented(cls)`, which runs once for each class that implements the trait.
  - The `final` modifier may precede any real field or function in the trait.
  - Fields or functions of traits may be marked `scoped` to indicate they are trait-qualified and not class-qualified.
- The trait body and trait definition ends with the `end` keyword.

Like classes, traits definitions are block constructs and do not evaluate to an expression, and may only be defined at the top level of a module.
Like class definitions, trait values introduced by trait definitions are `const`. All trait values are frozen.

Defining a trait with the same name as a class, or a class with the same name as a trait, or more than one trait with the same name,
is a syntax error.

### The trait value

A trait value defines reusable functionality for a class (or another trait).

A trait value behaves mostly the same as a class value. Even though traits are classes internally, we treat them differently semantically:
`type(t) == "trait"` and `typeof(t) == "trait"`.

All real functions on a trait may be called via the trait value; note that calling them this way (instead of through an object whose class
implements the trait) always resolves to that trait's version of the function and not an overriden version from the class or another trait.
To prevent a real function from being overriden by a class or another trait, prefix it with the `final` modifier.

### Implementing traits and resolution

A class can implement any trait as long as it doesn't conflict with other traits the class implements.

A class must define all fields and functions that the trait expects:

```luwu
trait Named
    expect name: string
    function __tostring(self)
        return `{class.name(self)}(name: {self.name})`
    end
end
trait Meowable
    expect function meow(self): string
end

class Cat implements Named, Meowable
    name: string
    function meow(self)
        return "meow"
    end
end

const cat = Cat {
    name = "Taz"
}
```

An implementing class gets any real functions defined by the trait (or any traits that trait `needs`) without any additional work.

A needed trait that has parameters is the exception. The class has to write it after `implements` too and pass the arguments, even when every
parameter has a default. Leaving it out is a type error, and creating the class raises an error:

```luwu
trait Named(name: string) end
trait Pet needs Named end

class Dog implements Pet end -- error: 'Dog' has to write 'Named(...)' after 'implements'
class Cat implements Pet, Named("Taz") end
```

### Traits are factories

Traits can be factories for concrete classes with `__create`.

```luwu
type function SpecificHtmlComponent(t: type) ... end
const component_classes_by_tag: { [string]: class<HtmlComponent> } = {}
trait HtmlComponent<Data>
    expect function __init(self)
    expect function __call(self, data: Data)
    function __create<T>(tag: T | ""): SpecificHtmlComponent<T>
        const class_of_tag = component_classes_by_tag[tag]
        if class_of_tag then
            return class_of_tag() :: SpecificHtmlComponent<T>
        end
        error(`Unknown tag {tag}`)
    end
    final function register(cls: class<HtmlComponent>, tag: string)
        component_classes_by_tag[tag] = cls
    end
end
```

Here every implementer has to call `HtmlComponent.register` itself, and forgetting to fails silently: `__create` just doesn't
find the class. A trait can register its implementers itself with `__implemented`, which is described below:

```luwu
const components: { [string]: class<Component>? } = {}

trait Component
    expect function __init(self)
    expect function render(self): string

    function __create(name: string): Component
        const cls = components[name] or error(`no component called {name}`, 2)
        return cls()
    end

    final function __implemented(cls: class<Component>)
        components[class.name(cls)] = cls
    end
end

class Button() implements Component
    function render(self): string
        return "<button>Save</button>"
    end
end

print(Component("Button"):render())
```

### The `__implemented` hook

When traits operate as factories, they often need to keep track of classes that implement the trait. This could be to run setup code, to register that
class in an upvalue for the trait's `__create` factory, or something else.

Our solution for this is an `__implemented` hook accessible to user code as well as embedders who define their own traits.

A trait's `__implemented` function is a `final` function that gets called by the language when upon evaluating a class definition that implements
the trait. This function *must* be `final` so an implementing class or needing trait cannot override or disable trait registration.
We raise a syntax error if `__implemented` is defined and is not `final`.

```luwu
trait Component
    final function __implemented(cls: class<Trait>)
    end
end
```

- The `__implemented` hook runs once for each class that implements the trait, after the class is fully defined and frozen.
When called, `cls` is a finished `class<Trait>`; this way `class.name(cls)` and `cls()` work.
- The hook also runs for classes that implement the trait indirectly: a class implementing `Card` where `Card needs Component` calls `Component`'s
`__implemented`. Each trait's hook runs once per class, after the hooks of the traits it needs, even when the class reaches a trait through several
paths.
- It only runs for classes. A trait that needs `Component` doesn't call it.
- An error raised inside `__implemented` is reported at the class definition.
- Like with `__create`, `class.fields` and `class.member` within `__implemented` *are allowed to see private fields*.

### Overriding

A class (or another trait!) may override any non-final field or function provided by a trait:

```luwu
trait Enemy
    name = "Enemy"
    health = Hp(100)
    function is_hostile(self)
        return true
    end
end

class Bot(health: Hp) implements Enemy
    name = "Bot"
    hostile = true
    function is_hostile(self)
        return self.hostile
    end
    function pacify(self)
        self.hostile = false
    end
    function enrage(self)
        self.hostile = true
    end
end

trait Boss(name: string, health: Hp) needs Enemy
    expect attacks: { Attack }
end

class Karmelita implements Boss("Karmelita", Hp(12_000))
    attacks = create_attacks_for("BOSS: Karmelita")
end
```

A trait listed in an `implements` list is resolved once, during the implementing class's initialization. Primary constructor parameters are
evaluated on every object construction and can be forwarded to trait constructor parameters. This means a class implementing
`shapes.Rectangle` can pass a parameter named `shapes` to `Rectangle`'s trait parameters:

```luwu
-- shapes.luwu
export trait Rectangle(width: number, height: number)
    function area(self): number
        return self.width * self.height
    end
end
```

```luwu
-- main.luwu
local shapes = require("./shapes")

class Row(shapes: number) implements shapes.Rectangle(shapes, 1)
end

print(Row(4):area()) --> 4
```

#### Forwarding a parameter that can be nil

A trait parameter's default replaces a `nil` argument, as a function parameter's default does. A class can therefore take a
constructor parameter that can be `nil` and forward it to the trait, and the trait supplies the value when the caller leaves it out:

```luwu
trait NeedsApproval(status: string = "waiting")
end

class Purchase(item: string, status: string?) implements NeedsApproval(status)
end

print(Purchase("chair").status) --> waiting
print(Purchase("chair", "approved").status) --> approved
```

`Purchase`'s `status` parameter and `NeedsApproval`'s `status` parameter both declare the field `status`. A class's fields are set after its
traits' fields, and storing the class's `nil` there would erase the default the trait had just applied. When a class parameter is passed directly
as a trait argument and is `nil`, the class doesn't store it, and the field keeps the value the trait gave it.

The type checker follows the same rule. A trait parameter of type `T` with a default accepts a `T?` argument. If the class parameter has the same
name as the trait parameter it is forwarded to, the constructor still takes `T?`, but the field has type `T`. In the example,
`Purchase("chair").status` is a `string`. Forwarding `string?` to a trait parameter without a default is still a type error.

The class doesn't have to repeat the trait's types either. A constructor parameter without an annotation takes the type of the trait's field of the
same name, and accepts `nil` when it is forwarded to a trait parameter with a default:

```luwu
class Purchase(item: string, status) implements NeedsApproval(status)
end
```

Here the constructor's `status` is a `string?` and the field is a `string`, as in the first example. A parameter forwarded under another name takes the
type of the trait parameter that receives it. An annotation in the class body, as in `status: string`, takes precedence over the trait's type. A
parameter that has none of these and no default is `any`.

This keeps the default in one place. Without it, every class that lets the caller choose a status would have to repeat `"waiting"`,
and changing the trait's default would leave those classes with the old one.

A trait that `needs` another trait is allowed to override any non-`final` fields and functions of the trait it `needs`.
This allows for specialization.

```luwu
trait Animal
    expect species: string
    function __tostring(self)
        return "Animal"
    end
end
trait Cat needs Animal
    expect name: string
    species = "Felis catus"
    function __tostring(self)
        return `Cat({self.name})`
    end
end
class MaineCoon(name: string) implements Cat
    function __tostring(self)
        return `MaineCoon({self.name})`
    end
end
```

If a class implements traits with conflicting field or function types, a TypeError is raised:

```luwu
class Name(first: string, last: string) end
trait Identity
    expect public name: Name
    expect private govt_id: string
    public nickname: string? = nil
end
trait Named
    expect name: string
end

class Person(
    public name: string
) implements Named, Identity --[[
TypeError: Traits 'Named' and 'Identity' conflict on field 'name'.
- 'Named' expects 'name: string'
- 'Identity' expects 'name: Name'

Help (conflicting trait members):
  - These traits cannot be implemented at the same time on class 'Person'.
  - Consider removing one or more of the implementations if a trait is redundant
  - Or factor out the functionality you need into a new trait
  - Or allow one of the traits to override the other via 'needs'
]]
    private govt_id = ""
end
```

In the future, we want to allow for classes to override functions to resolve conflicts, but allowing so raises questions around how to resolve method
arity differences when an object that implements the trait is narrowed via `class.implements` and the concrete class is not known.

Instead, for now, we allow traits to introduce *trait-qualified* members. A trait qualified member is defined with the `scoped` modifier, and may only
be called on an object by specifying its trait explicitly: `payment:Json:encode()` vs `payment:Csv:encode()`,  `cat:Screaming:meow()` vs
`cat:Whispers:meow()`. You can also name the trait by a dotted path like a class after `is`: `payment:formats.Json:encode()`.

The advantage of standardized, trait-qualified syntax is so traits that expect users to implement multiple specializations of the trait on a concrete
class, especially but not limited to serialization frameworks, can `expect` a single member signature but still allow users to access specific
specializations without conflicts or needing a delegation function whose arity cannot be checked. Otherwise `Json` would either implement `encode` and
then the user can't implement any other serialization codec that also wants to define a method `encode`. Even though this doesn't allow classes
themselves to override and/or pick a default for each name, it does solve a very common usecase that wants classes to implement many traits that share
a name.

Static analysis flags any fields or functions overridden with the wrong type signature. In the example above, redefining the parameter or return types
of `is_hostile` in `Bot` or setting `name = 10` would raise a TypeError.

### `Self` is special

In classes and traits `Self` is now a `const` upvalue that refers to the concrete class the running code was reached through: the class itself
in a class, and the class of `self` in a trait method. A trait function without `self` has no concrete class, so `Self` there is a syntax error.
Like `self` in methods, `Self` may not be reassigned within the lexical scope of a class or trait definition block. `Self` can't name a class
or a trait.

`scoped` marks trait-qualified members:

```luwu
trait Animal
    expect scoped species: string
    scoped function describe(self)
    end
end
class Cat implements Animal
    Animal.species = "Felis Catus"
    function Animal.describe(self)
        return "This animal is a Cat"
    end
end
```

A scoped field has a value in each object unless it's `scoped shared`, one value on the class that objects can read, or `scoped static`, one value on
the class value only. `scoped own` is a syntax error. You can write a scoped field qualified, the same way you read it:

```luwu
trait Counted
    scoped count = 0
    scoped shared total = 0
end
class Tick implements Counted
end
local tick = Tick()
tick:Counted.count += 1
Tick:Counted.total = 5
```

Writing a `const` scoped field raises, and so does writing a `scoped shared` field through an object.

To pick the trait at runtime, put an expression in brackets: `row:[formats[format]]:encode()` or `row:[Json].tag`. The expression's value has to be
a trait, which is checked when the read or write runs.

A scoped member belongs to the classes that implement the trait, so the trait's value doesn't have it: `Json.encode` never reads a scoped `encode`.
That lets a trait declare a scoped member and an unscoped one with the same name, with different implementations and signatures. Here
`Priced.price(cents)` is the function callers use, and each class's scoped `price` is the version a class can replace:

```luwu
trait Priced
    static function price(cents: number): string
        return `${cents / 100}`
    end
    scoped function price(self): string
        return "free"
    end
end
```

Use `Trait:Self.name`, or `Trait:Trait.name`, to read the trait's own version of a scoped function or of a `scoped shared` or `scoped static`
field. A class's version reaches the default it replaces this way:

```luwu
trait Move
    scoped function up(self)
        self.altitude += 100
    end
end
class Boeing747 implements Move
    altitude = 0
    function Move.up(self)
        print("climbing")
        Move:Self.up(self)
    end
end
```

`Trait:Self.name` can't be written, and reading it raises for a per-object scoped field, an expected member, or another trait than the receiver.
A trait can give a trait it needs its versions of that trait's scoped members, and every class that implements it gets them. A class's own version
still wins, and a class that gets one member from two traits has to write its own to choose:

```luwu
trait Format
    expect scoped shared tag: string
    scoped function detect(value): boolean
        return false
    end
end
trait Pet needs Format
    shared Format.tag = "pet"
    function Format.detect(value): boolean
        return value == "pet"
    end
end
class Hamster implements Pet
end

print(Hamster:Format.tag) -- pet
```

A trait gives a scoped field one value on its classes, with `shared` or `static`. A value in each object is only the class's to give.

### Class methods

A function whose first parameter is named `Self` is a class method, and `Self` is the class the method is called on:

```luwu
class Button
    static count = 0
    function bump(Self)
        Self.count += 1
        return Self.count
    end
end
Button:bump()
```

`Self` must be the first parameter, can't be annotated and is `const`. The class is checked when the method is called, so `Button.bump()` raises. In
a trait, `Self` is the implementing class the method is called on, and calling it on the trait itself raises.

### Member placements

A placement modifier says which values have a member. Write it after the member's access specifier and `scoped`, and give a member one placement
at most. `inherit(...)` lists the values that read the member, joined with `&`:

- `own`: the class or trait value that declares the member.
- `classes`: the class values of the classes that implement the trait.
- `objects`: the objects of those classes, or in a class, the class's objects.
- `traits`: every trait that needs the declaring trait, directly or through other traits.

`static`, `shared` and `own` are the same as `inherit(own & classes)`, `inherit(own & classes & objects)` and `inherit(own)`. A member without a
placement gets the default for its kind: a field is `inherit(objects)`, a method (`function f(self)`) is `shared`, and any other function is
`static`. In a class, `own` and `classes` both name the class value, so `own` means the same as `static` there.

```luwu
trait Theme
    static function contrast(a: string, b: string): number
        return 4.5
    end
    inherit(objects) function render(self): string
        return "themed"
    end
    own registry = {}
end
class Button implements Theme
end

Button.contrast("#000", "#fff") -- `static` reaches the class value
Button():render() -- `inherit(objects)` reaches objects
Theme.registry -- `own` stays on the trait
```

Reading a member through a value its placement leaves out raises, and Analysis reports it as a type error: `Button.render(button)` raises
"Function 'render' is a member of objects of 'Button' but not the 'Button' class itself".

A field's placement also decides where its value is stored. With `objects` alone, each object gets its own copy of the default. With `own` or
`classes` as well, objects read one value instead: the class's when `classes` is in the pattern, and otherwise the declaring trait's.

Use `traits` to give each needing trait a member of its own. On the needing trait the member is `own`, so its classes don't get it; write
`inherit(classes & traits)` to give it to the classes too. A function is copied for each needing trait, so a class method's `Self` is the trait it
was called on, and any other value is shared:

```luwu
trait Pokeable
    inherit(traits) function poke(Self): string
        return `poked {class.name(Self)}`
    end
    inherit(own & traits) sounds = {}
end
trait Sleepy needs Pokeable
end

print(Sleepy:poke()) -- poked Sleepy
print(Sleepy.sounds == Pokeable.sounds) -- true
```

A word written twice and an empty `inherit()` are syntax errors. So are a method with `classes` but without `objects`, since a class value can't
pass `self`, and a class method with `objects`, since an object would arrive as `Self`. Only a trait can use `traits`.

A trait can say who provides an expected member: `expect class to implement` asks an implementing class for it, and `expect trait to implement` a
trait that needs this one. Without a target, either can. `expect own x` asks for an `own` member of the class or trait that provides it, and
`expect trait to implement own x` asks a needing trait for its own `x`.

An expected member with `traits` asks every trait that needs the declaring one for it. It's checked for each trait a class implements, which
has to have the member as its own or as a copy from a trait between them, so a trait in between can provide it for the traits that need it:

```luwu
trait Codec
    expect trait to implement inherit(traits) function encode(Self, value: unknown): string
end
trait TreeParser needs Codec
    inherit(traits) function encode(Self, value: unknown): string
        return `{class.name(Self)} encoded {value}`
    end
end
trait Json needs TreeParser
end
class Doc implements Json
end

print(Json:encode(1)) -- Json encoded 1
```

### Class library

A new function is added: `class.implements(object, trait)`. It returns `true` if the object implements `trait` or false if it doesn't.

A class value implements a trait too when the class implements it and every member the trait and the traits it needs give implementing classes is
on the class value. Such a trait describes what the class value does rather than its objects, so the class value is what has the trait: a rule
or a factory can then be a class. A trait with a field of each object, a member only objects read or a method taking `self` describes objects alone:

```luwu
trait Rule
    expect function matches(Self, value: unknown): boolean
end

class Everything implements Rule
    function matches(Self, value: unknown): boolean
        return true
    end
end

assert(class.implements(Everything, Rule))
assert(class.implements(Everything(), Rule))
```

A trait's value implements a trait it needs in the same way: when every member that trait and the traits it needs give is
copied onto needing traits' values (`inherit(traits)`), or when they give nothing. The trait's value then has everything the
needed trait promises:

```luwu
trait Codec
    inherit(traits) function encode(value: unknown): string
        return tostring(value)
    end
end

trait Json needs Codec
end

assert(class.implements(Json, Codec))
```

### Type system

The standard library function `class.implements` participates in refinement. A value that passes is an object of the trait, or `Trait | class<Trait>`
when class values can implement it.

The class value of such a class is a `Trait` to the type checker too. A parameter typed with a generic trait infers its type argument from whatever
implements an instantiation of it: `find(Call)` and `find(Finder<Call>())` both give `T = Call` for `find<T>(rule: Rule<T>): T` when `Call`
implements `Rule<Call>` and `Finder<T>` implements `Rule<T>`.

The magic type function `class<Trait>` refers to the class value of any class that implements `Trait`. This is useful for factory functions
(and `__create`) that live on traits and need to create objects of a concrete class.

In a trait or class, the type `Self` is the class of the object a function is called on (in a class, that class), so a trait function returning `self`
can be annotated `: Self` and keep the caller's class.

### Editor support

`luwu-lsp` has refactoring actions for traits, allowing one or more functions/methods to be extracted into a trait, converting classes into
traits, etc.

## C API

<!-- If your feature includes new embedder-exposed APIs, document them here with function signatures and a short explanation of each. -->

### `int lua_istrait(lua_State* L, int idx);`

Returns 1 if the value at stack index `idx` is a trait or 0 otherwise.

### `int lua_classimplements(lua_State* L, int idx, int traitidx);`

The C API's `class.implements`. Returns 1 if the value at stack index `idx` is an object whose class implements the trait at `traitidx`, directly or
through `needs`, or a class value that implements it (see `class.implements`), and 0 otherwise. Raises an error if the value at `traitidx` is
not a trait.

### `int lua_ismemberfinal(lua_State* L, int idx, const char* membername);`

Returns 1 if `membername` on the `trait` or `class` or `object` at `idx` is `final`, including a member a class gets from a trait that declares it
`final`. Returns 0 if the member does not exist or is not `final`. Raises an error if the value at `idx` is neither a trait nor a class nor an object.
Use `lua_getmemberaccess` to check if a member exists.

## Compatibility

We introduce 3 new contextual keywords: `trait`, `implements`, and `needs`. Like with classes, adding traits to the language does not break
any existing Luau 0.730 code. It is not compatible with current upstream Luau and will not be compatible with upstream Luau going forward. Upstream
is interested in classical inheritance with `open class` and `extends`.

## Drawbacks

<!-- Why should we *not* do this? These should note the drawbacks of the current design/implementation, and not overlap with Alternatives. -->

- There's currently no way to resolve conflicts without changing a trait.
- Since all fields/functions are resolved and copied into the class at class initialization time, there is no way to specify fields/functions that
  are only visible inside their traits. There's no way for a trait to have internal implementation details that a class that implements it cannot
  see or access (final fields and functions just prevent overriding).
- `__implemented` runs when the module defining the class loads, so a class in a module nobody requires is never registered, the
  same as with an explicit `register` call.
- There's no opt-out: test doubles and internal base classes that implement the trait are registered too.
- A registry keyed by class name, like the one above, collides when two libraries define classes with the same name.
- The hook is only useful with state outside the trait, such as a module-level registry table, since traits hold no state of their own.

## Alternatives

- Do classical inheritance
- Do traits with only functions (no fields)
- Instead of `__implemented`, a pull-based `class.implementers(Trait)`, where the VM tracks implementers weakly and `__create` searches
  them. It has no side effects at definition time, but also no point at which a trait can validate an implementer. We prefer
  `__implemented` because it composes with `__create`.

<!-- What other designs have been considered? What is the impact of not doing this? -->

## Future work

- An `implements` keyword operator alongside the `is` keyword operator.
- Method delegation via composition as an alternative for inheritance that allows preservation of internal implementation details.
- Enums as a sealed version of traits. Any class in any module can implement a trait, but an enum's declaration lists every variant it
  will ever have. Code matching on an enum can then check that it handles every variant.

## Prior art (required only for syntax and semantics changing RFCs)

<!-- How has this feature been influenced by other programming languages, theory, and practical use? -->

This feature is heavily influenced by Rust, Scala 3, PHP traits, etc.

`__implemented` follows Python's `__init_subclass__` and Ruby's `inherited` and `included` hooks.

## Implementation details (optional)
