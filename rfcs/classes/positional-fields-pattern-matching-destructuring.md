# Positional fields and interaction between classes/traits and `is` pattern matching

Status: Proposed

FFlags:

- LuwuClasses
- LuwuTraits
- DebugLuwuBuiltinClasses
- DebugLuwuSymbols
- DebugLuwuNamelessFields

## Summary

Positional members are now a first class feature that allows classes to specify *what fields are important* for priority (easy) access
in pattern matching and destructuring. A positional member is accessed with new syntax `obj.<number>` like `obj.1` or `obj.5`.

Introduce positional members implicitly with primary constructors:

```luwu
class Cat(name: string, age: number) end
const taz = Cat("Taz", 14)
const .(name, age) = taz
assert(
    taz.1 == taz.name
    and taz.2 == taz.age
    and taz.1 == name
    and taz.2 == age,
    "a primary constructor (name, age) gives object member .name the position 1 and age position 2"
)
```

Use the `position(n)` modifier to give or override a primary constructor position:

```luwu
class FileNotFound<P>(
    position(none) context: Error.Context<P> | P,
    position(2) reason: string?
) implements Error
    -- context: Error.Context<P> = ... see Design
    position(1) path: P = if context is Error.Context { value } then value else context
end
```

This allows `FileNotFound` to be constructed with value of type `P` or a structured `Error.Context` but always give back
the value the context wraps (which is what users usually want).

The error classes `MagicHeaderNotFound` and `FileNotFound` are used here, and positionals make it a lot less annoying
to get the field users want out of `FileNotFound` compared to `MagicHeaderNotFound`:

```luwu
class HeaderLocation(path: Path, position: number) end
class MagicHeaderNotFound(
    context: Error.Context,
    reason: string?
) implements Error
end
const function magic_header_location(path: Path): Result<HeaderLocation, FileNotFound<Path> | MagicHeaderNotFound>
    -- see RFC Design section
end

for index, header_location in header_locations_to_check do
    if header_location is Ok(loc is HeaderLocation(path)) then
        table.insert(good_paths, path)
        locations:push(loc)
        continue
    end
    if header_location is Err(err is FileNotFound(wrong_path)) then
        -- we only care about the wrong path; explicit positional modifier gives that to us in 2 `is` patterns
        warn(`You passed an invalid path for file {index}: {wrong_path}`)
        errs:push(err)
    elseif
        -- needs 4 nested `is` patterns to extract `wrong_path` here.
        header_location is Err(err is MagicHeaderNotFound(is Error.Context { value as wrong_path }))
        when wrong_path is Path
    then
        warn(`Passed file {wrong_path} doesn't have the magic header`)
        errs:push(err)
    end
end
```

## Motivation

This is a cross-cutting specification that applies to multiple in-progress RFCs and features.

Classes with primary constructors can be destructured via `.(x, y)` syntax and in patterns with `is Class(x, y)` syntax,
which between multiple Luwu feature branches has somewhat formalized into a feature called "positional members" that
ties primary constructor positions with destructuring and pattern matching syntax.

The problem is that positional syntax is only exposed in reflection, is not overrideable, and is not specified well
(including in docs, RFCs, website).

This is what also allowes user defined classes to get similar rules as the otherwise completely bespoke bundle field
access syntax `.n` (`bun.4`).

This RFC is a specification that fixes the ambiguity and codifies how destructuring, field access, and pattern matching syntax
works across different Luwu feature branches.

## Design

<!-- This is the bulk of the proposal. Explain the design in enough detail for somebody familiar with the language to understand,
and include examples of
how the feature is used.

Although design should be specific, it shouldn't be so technical or theoretic that a moderately experienced Luwu user could not readily understand it.

If this is a user-facing feature that needs type system (`Analysis`) and/or editor (`luwu-lsp`) support, also describe the relevant type system and
editor design in subsections named `### Type system` and/or `### Editor support` or similar. -->

We expect explicit position-only fields and `position(n)` modifiers to be a relatively advanced feature like `inherit(pattern)`.
It primarily exists to streamline an underspecified part of the language and to eliminate special cases.

Thanks to this RFC, builtin classes no longer expose magic syntax that users cannot specify themselves.

### Positional fields

A positional field is a named or unnamed (anonymous/positional-only) field of a class, trait, or any future ooplike that may be accessed
by destructuring and pattern matching using parentheses and by positional field access (`obj.4`) syntax.

Positional fields allow classes to prioritize fields they consider important (to allow easier access in pattern matching/destructuring),
and allow parity between object construction and destructuring syntax.

Positional fields are made implicitly via primary constructor syntax:

```luwu
class Person(public name, public occupation, private ssn, private salary)
    function allowed_to_work(self)
        return self.3 is not nil
    end
end
const dev = Person("deviaze", Occupation.Technology("Cybersecurity Engineer"), "1234", 0int)
const .(name, occ) = dev
const .(name, occ, ssn) = dev -- runtime error on attempt to access private field via destructuring
```

Allowing user code to override and explicitly define positional members is more helpful when your class
has custom initialization logic and/or composes objects of other classes.

In this `Employee` example, an employee composes `Employment` that determines if the employee
is either a fulltime employee or a vendor.

This class doesn't have a primary constructor because it's meant to be constructed via its `fulltime` or `vendor`
static constructor functions. Explicit `positional(n)` modifiers allow the `Employee` class to easily expose
its most important/high-traffic fields `id`, `name`, and `company` without having a primary constructor.

```luwu
class Employee
    public trait Employment -- TODO: make this an enum
        expect company: Company
        expect role: Role
        expect osv: boolean

        class Fulltime implements Employee.Employment
            public position(1) role: Role
            public position(2) department: Company.Department
            public position(3) opco: Company

            private salary: Money
            public osv = false
            public years_of_service: number

            public function __init(self, role, opco, dept, salary, years)
                const company = Company.ours(opco)
                self.company = company
                self.opco = company
                self.role = Role.from(role)
                self.department = Company.Department.from(dept)
                self.salary = salary
                self.years_of_service = years or 0
            end
        end

        class Parttime implements Employee.Employment
            public position(1) role: Role
            public position(2) department: Company.Department
            public position(3) opco: Company

            private hourly: Money
            public osv = false

            public function __init(self, role, opco, dept, hourly)
                -- ...
            end
        end

        class Vendor(
            company: Company | string,
            role: Role | string,
            offsite: boolean?
        ) implements Employee.Employment
            company = Company.from(company)
            role = Role.from(role)
            osv = offsite ? true
        end
    end

    public position(1) id: Id?
    public position(2) name: Name
    public position(3) company: Company

    public employment: Self.Employment
    public manager: Self?
    private ssn: string?

    public function fulltime(id, name, manager, role, opco, dept, salary, years): Self
        -- ...
        return Self .{
            id = id ? Id.next(),
            company = opco,
            manager,
            name,
            employment = Self.Employment.Fulltime(role, opco, dept, salary, years)
        }
    end
    public function parttime(id, name, manager, role, opco, dept, hourly): Self
        -- ...
    end
    public function vendor(name, company, role, id): Self
        -- ...
    end
    public function is_vendor(self)
        return self.employment is Self.Employment.Vendor
    end
end

for _, employee in employees do
    const .(id, name, company) = employee
    if not employee:is_vendor() and id == nil then
        error(`missing id for our employee {name} in opco {company}`)
    end
end
```

### Positional-only fields

For user-level parity with bundles (which have nameless positional fields), users are now allowed
to define classes and traits with their own nameless positional fields.

To ensure this is intentional (and isn't the user forgetting to put a name after a `position(n)` modifier),
we allow making the entire field name a valid, positive whole number literal:

```luwu
class Edge implements Node
    1: string
    2: number
end
```

To instantiate `Edge`, pass an array-like table or a map with stringly typed positions:

```luwu
const edgy = Edge { "a", 3 }
const edgier = Edge {
    ["1"] = "a",
    ["2"] = 3
}
```

A class with a primary constructor may define a positional-only field as long as doing so doesn't skip any positions:

```luwu
class Cat(name, age)
    3 = "orange"
end
```

To use a positional-only field in primary constructor, please give it an access specifier:

```luwu
class Row(
    public 1: unknown,
    public 2: number,
    public 3: Cat
)
end
const row = Row("Taz", 12, taz)
```

A class is allowed to mix named and positional-only fields. If so, we recommend giving it a primary constructor
or an `__init`, otherwise users must pass a mixed table or a map of stringly keyed positions to construct it:

```luwu
class Connection -- annoying to init
    1: Node
    2: Node
    description: string
end

const conn2 = Connection {
    Node("Foo"), -- [1] = Node("Foo") works too
    Node("Bar"),
    description = "Connection between Foo and Bar")
}
```

Since positional-only fields are just fields named after numbers 1, 2, 3, etc., you can pass
a map of strings to prevent needing to pass in mixed tables:

```luwu
const conn3 = Connection {
    ["1"] = Node("First"),
    ["2"] = Node("Last"),
    description = "Connection between First and Last nodes in the array"
}
```

A class is allowed to mix positional-only and named `positional(n)` fields as long as there are no skips and no overlaps.

```luwu
class Name
    position(1) first
    2
    position(3) middle
end
const first_middle_last = Name {
    first = "John", -- [1] = "John" works as well
    [2] = "T",
    ["3"] = "Smith"
}
```

Either of these invalid field members give a syntax error:

```luwu
class MissingEdge
    position(1): string -- SyntaxError: Did you forget this field's name? To define a nameless field, use '1: string' syntax instead
    position(1) 1: string -- SyntaxError: Remove this 'position' modifier, the name of a positional-only field is just its position '1'
end
```

Like any other field, numerical fields can have access specifiers and modifiers:

```luwu
class Edge implements Node
    public const 1: unknown
    public const 2: unknown
end
```

Trying to override the `position` of a positional-only field is nonsense and therefore a syntax error:

```luwu
class Confused
    position(3) 1: string -- SyntaxError: a numerical field's name is its position and may not be overriden by the 'position' modifier
end
```

Importantly, note that positional-only fields *do not make numbers identifiers*.

```luwu
const 1 = obj.1 -- obviously still syntax errors
```

A field name that starts with a digit but contains other graphemes is still a syntax error:

```luwu
class Tasks
    1_laundry: boolean -- SyntaxError: Expected identifier or valid numerical position when parsing class field name, got '1_laundry'
    2_feed_the_cats: boolean
end
```

This is now a valid class:

```luwu
class Ugly 1 2 3 4 5 6: string 7 8 9 10: number end
```

### The `position(n)` modifier

Class and trait definitions may define a new field-only modifier `position(n)`:

- `position(n)` is passed parameters in parentheses like `inherit(inherit pattern)`
  - On classes, `n` must be a positive, whole number greater than 0 (the position 0 is reserved for symbols), or `none`.
  - On symbols, the position of the sole field is always `0` and therefore `position(n)` may not be defined.
  - Classes may not skip positions.
- The `position(n)` modifier goes right in front of the name, therefore after modifiers like `const`.
- A `position(n)` modifier *may* override a position from a primary constructor.
- Numerical fields and the `position(n)` modifier are mutually exclusive (see below)
- Only field members may have positions; function members may not have positions.
- Nested classes/traits/symbols are fields and therefore their members may have positions.

```luwu
class Cat
    public position(1) name: string
    public position(2) age: number
    public function __init(self, name, age)
        self.name = name
        self.age = age
    end
end
const cat = Cat("Taz", 12)
-- uses positional pattern matching without a primary constructor:
if cat is Cat(name, age) then
    print(name, age)
end
```

Class/trait/symbol definitions may define two members with the same position when the members' storage modifiers do not overlap.

*See [Interaction with traits and inheritance](#interaction-with-traits-and-inheritance).*

This is a syntax error because the shared field `class_name` overlaps an object field `cat_name` because
shared fields live on objects as well as classes:

```luwu
class Cat
    shared position(1) class_name: string
    position(1) cat_name: string
end
```

### Skipping not allowed

Classes/traits/etc. may not skip positions:

```luwu
class Skipper -- SyntaxError: This class skips position 2
    position(1) first: string
    position(3) last: number -- SyntaxError: This field 'last' with 'position(3)' skips position 2
end
class SkippingMore -- SyntaxError: this class skips positions 3 to 9
    1: string
    2 = "hi"
    10: number -- SyntaxError: This field '10' skips positions 3 to 9
end
```

### Primary constructors

User-defined positions require changes to primary constructor semantics.

Positional fields defined in the class body may replace the position of fields from the primary constructor.

```luwu
class NextNumber(previous: number)
    1 = previous + 1
    -- field previous is now position(none)
end
if NextNumber(120) is NextNumber(n) then
    assert(n == 121)
end
```

We now allow modifiers to override primary constructor positions, including setting them to `none`.
This is because sometimes you want to create objects with fields that aren't important but destructure with fields that are.

You could write an `__init` to do it, but position overrides allow you do so without `self.min = min` boilerplate.

```luwu
class Progress(
    const position(none) f: (progress: Progress) -> Self.Increment | Self.Done,
    const position(none) min = 0,
    const position(none) max = 100,
    position(1) current: number?
)
    class Increment(n: number) end
    class Done end

    function __iter(self)
        match self.f()
        case is Self.Increment(progress) then
            self.current = math.clamp(self.1 + progress, self.min, self.max)
            return nil if self.current == self.max
            return self.current
        case is Self.Done then
            return nil
        case other then
            const ctx = Error.Context {
                functionname = "ProgressBar: passed step function",
                argument = "f",
                value = other
            }
            error(Error.UnexpectedType(ctx, "returned invalid result of invalid type"))
        end
    end
end
const progress = Progress(function(_prog)
    return Progress.Increment(upload_to_server(files))
end, 0, #files)
for current in progress do
    print(`Files uploaded: {current}/{progress.max}`)
end
print(`Finished uploading {#files}!`)
```

This means that `class Cat(name: string, age: number) end` is basically now sugar for:

```luwu
class Cat(name, age)
    position(1) name: string
    position(2) age: number
end
```

Note that even though `Edge` here can be destructured via `.(x, y)` syntax it can't be constructed via the
same syntax because it's missing a primary constructor:

```luwu
class Edge
    1: Node
    2: Node
end
const edgy = Edge { Node("A"), Node("B") }
if edge is Edge(first, second) then -- this works because 1, 2 are positions
    print(first, second)
end
```

Instead, make a primary constructor and prefix the name with an access specifier so the parser knows
you intended to make a primary constructor parameter list with fields named '1' or '2':

```luwu
class Edge(
    public const 1: Node,
    public const 2: Node
)
end
const edgy = Edge(Node("A"), Node("B"))
```

### Positional access syntax

Users may use positional/numerical field access syntax (like `obj.1`, `obj.5`, etc.) on symbols and objects with positional members,
including bundles.

```luwu
class Row(name, age, city, country)
end
const r = Row("dev", 26, "somewhere", Country("United States"))
r.1 = "foo"
print(r.name) -- "foo"
```

Object positional access syntax should not be confused with indexing:
indexing is a possible hashmap lookup that can invoke metamethods
whereas positional field access is a fast slot offset read just like a named field read.

We are looking into exposing new metamethods `__getitem` and `__setitem` for people
who want to use indexing read and write syntax on classes but it's not available
at the moment.

### Interaction with traits and inheritance

Traits may `expect` fields to be at a position. The implementing class must specify
the field's position and placement to count as implementing the trait. Failing to do so
results in a runtime error similar to the one that occurs when a class implements a field
with the wrong placement.

```luwu
trait Row
    expect position(1) id: string
end
class CsvRow implements Row -- TypeError: field 'id' must be at position 1 to implement Row
    id: string -- Info: Add position(1) here to implement Row
end
```

Unlike classes, traits that provide/expect classes to implement fields with
certain storage locations and positions *can* skip positions for those members as long
as a class that implements the trait fills in the skipped positions:

```luwu
trait PartialRow
    expect position(1) id: string
    expect position(4) company: Company
end
class VendorRow(
    id: string, -- this has position 1 thanks to its primary constructor so you don't need the modifier here
    name: string,
    role: string,
    company: Company -- same here
) implements PartialRow
end

trait MustHave12Fields
    final position(13) meow = true
end
-- to pass a class into anything that accepts MustHave12Fields you have to do something like
class Ugh implements MustHave12Fields
    1 2 3 4 5 6 7 8 9 10 11 12
end
```

A trait is allowed to have its `own` positions and these do not affect positions it provides to or expects
of objects.

```luwu
trait Animal
    own position(1) typ = "Animal"
    expect position(1) name: string -- perfectly valid
end
```

A trait may not skip its `own` positions:

```luwu
trait Animal -- SyntaxError: This trait skips its own position 2
    own 1 = "Cat"
    2 = "Walrus" -- this is an object field, not an own field!!
    own 3 = "Dog"
end
```

This is a valid trait that requires `nickname` across itself, traits, classes, and objects of classes that
implement it.

```luwu
trait Nickname
    own position(1) name = "the Nickname trait"
    own position(2) nickname = "Nickname :3"

    -- covers both traits and classes
    expect own position(1) name: string
    expect own position(2) nickname: string

    expect position(1) name: string
    expect position(2) nickname: string
end
trait Named needs Nickname
    own position(1) name = "Named ..."
    own position(2) nickname = "Nicknames for Named"
end
class Cat(
    name: string, -- covers the object side of Nickname
    nickname: string -- again, positions here are implicit
) implements Nickname
    -- static works as 'own' here
    static position(1) name = "Cat"
    static position(2) nickname = "kitty cat"
end
```

### Type system

Analysis is extended to keep track of user-defined positional fields and the distinction between construction
and destruction on classes where it may differ.

### Editor features

Luwu LSP shows the name of a positional member and the position of a named member on hover.

LSP has quick fixes for cases like trait expects field at position but you haven't specified the position.

### Example

Full summary example with usage of positional members and why use them over only implicit positional parameters
from primary constructors:

```luwu
class MagicHeaderNotFound(
    context: Error.Context,
    reason: string?
) implements Error
end
class FileNotFound<P>(
    position(none) context: Error.Context<P> | P,
    position(2) reason: string?
) implements Error
    context: Error.Context<P> = match context
        case is Error.Context then context
        case value then Error.Context .{ value }
    position(1) path: P =
        if context is Error.Context { value } then
            value
        else
            context
end

class HeaderLocation(path: Path, position: number) end

const function magic_header_location(path: Path): Result<HeaderLocation, FileNotFound<Path> | MagicHeaderNotFound>
    const function_name = "magic_header_location(path: Path): Result"
    const bytes = try fs.readbytes(path)
        case is Ok(bytes is buffer) then Vec.from(bytes)
        case is Err(err is userdata | string) then do
            const stringified = tostring(err)
            if stringified:contains("not found") then
                const ctx = Error.Context {
                    functionname = function_name,
                    argument = "path",
                    value = path,
                }
                return Err(FileNotFound(ctx, "file is missing"))
            end
            give error(`got unstructured error from runtime: {stringified}`)
        case other then unreachable(`should only return ok or err, got {other}`)
    const header = Vec(44u8, 2u8, 4u8, 74u8)
    const start, _ = bytes:find(header)
    return Ok(HeaderLocation(path, start)) if start
    const ctx = Error.Context {
        functionname = function_name,
        argument = "path",
        value = path,
    }
    return Err(MagicHeaderNotFound(ctx, `file at {path} doesn't contain the magic header`))
end

for index, header_location in header_locations_to_check do
    if header_location is Ok(loc is HeaderLocation(path)) then
        table.insert(good_paths, path)
        locations:push(loc)
        continue
    end
    if header_location is Err(err is FileNotFound(wrong_path)) then
        -- we only care about the wrong path; explicit positional modifier gives that to us in 2 `is` patterns
        warn(`You passed an invalid path for file {index}: {wrong_path}`)
        errs:push(err)
    elseif
        -- needs 4 nested patterns to extract `wrong_path` here.
        header_location is Err(err is MagicHeaderNotFound(is Error.Context { value as wrong_path }))
        when wrong_path is Path
    then
        warn(`Passed file {wrong_path} doesn't have the magic header`)
        errs:push(err)
    end
end
```

## C API

**TODO** figure out serialization interactions that need c api fixed

<!-- C API currently assumes positional = parameter which breaks `serialization` lib once this RFC is implemented -->

Adds a new `position` field to this struct:

```c
typedef struct lua_ClassMember
{
    const char* name;
    int flags;    // LUA_CLASSMEMBER_*
    int position; // the member's position, read only when `flags` has LUA_CLASSMEMBER_POSITIONAL
} lua_ClassMember;

// the member has the position in `position`: 1 and up on classes and traits, 0 for a symbol's field
#define LUA_CLASSMEMBER_POSITIONAL (1 << 13)
```

```c
// The number of positions of the class or object at `idx`: 0 for a class without positions, -1 for any other value.
// A symbol has 1, its field at position 0.
LUA_API int lua_getpositionalcount(lua_State* L, int idx);
// Pushes the name of the field at position `position` of the class or object at `idx` ("1" for a positional-only field)
// and returns 1, or pushes nothing and returns 0 when it has no such position
LUA_API int lua_getpositionalname(lua_State* L, int idx, int position);
// Pushes the value at position `position` of the object at `idx`, like `obj.1`, and returns its type, or pushes nothing
// and returns LUA_TNONE when it has no such position
LUA_API int lua_getposition(lua_State* L, int idx, int position);

// The number of parameters of the primary constructor of the class or object at `idx`; -1 without a primary constructor
LUA_API int lua_getconstructorcount(lua_State* L, int idx);
// Pushes the name of the field that parameter `param` of the primary constructor fills and returns 1, or pushes nothing
// and returns 0 when there's no such parameter
LUA_API int lua_getconstructorname(lua_State* L, int idx, int param);
```

## Compatibility

This is an additive change that affects primarily `Debug` fflagged Luwu-only features under our WIP bytecode version
and does not affect Luau 0.730 compatibility.

## Drawbacks

- It makes creating an object and destructuring an object different and subject to separate rules.
- Performance considerations of always needing to check user defined positional fields. Positional members are already known and handled
  directly in VM with positions defined at class definition time so shouldn't be a problem.
- Language complexity

## Alternatives

- Get rid of user-defined positions or make them bespoke to bundles
- Get rid of positions and parenthesized destructuring/matching syntax
- Get rid of positions, parenthesized destructuring/matching syntax, and get rid of positional field access on bundles
- Use a `@[position(n)]` attribute instead of adding a keyword

## Future work (optional)

A way to define classes with positions in bulk:

```luwu
class Header
    1: string
    2-7: integer.u8
end
```

## Prior art (required only for syntax and semantics changing RFCs)

How has this feature been influenced by other programming languages, theory, and practical use?

The new `.<number>` syntax is inspired by Rust which uses `a.0` and `b.2` syntax to access fields on tuples. This inspired bundle access syntax which
resulted in positional members needing to be specified.

## Implementation details (optional)

Any relevant implementation details the team should know about the proposed implementation, including optimizations, edge cases, and drawbacks. If the
implementation details are all very important and need to be mentioned, consider putting the RFC specification in its own directory in `rfcs/` with an
`implementation.md`.
