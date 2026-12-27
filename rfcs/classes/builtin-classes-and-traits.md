# Builtin classes and traits

> **WIP: agent-written draft.** While the Luwu community grows, `integration` temporarily accepts agent-written RFCs as specifications for
> experimental features ([AI policy](https://luwu.org/development/ai-policy.html)). This RFC must be redesigned and rewritten primarily by humans
> before it's accepted.

Status: Implemented (Flagged)

FFlags:

- LuwuClasses
- LuwuTraits (the `collections` library declares static members)
- DebugLuwuBuiltinClasses (`collections`, method builtins, fast methods)
- DebugLuwuBundles (the `bundle` library and `.(a, b)` values)

Optional FFlags:

- DebugLuwuTryExpressions (`Ok`, `Err`, `Some` and the builtin error classes)
- DebugLuwuTags (`Some` and `Ok` without an allocation)

## Summary

Builtin classes are classes that ship with the language. They're written in C++ against the VM, but to Luwu code they're ordinary classes: you
construct them with a call, call their methods with `:`, test them with `is`, destructure them, and use them as element types and fields of your own
classes.

```luwu
const .{ Vec, OrderedMap } = collections

const scores = Vec.of(types.number)
scores:push(87)
scores:push(92)
print(scores:sum(), #scores) -- 179 2

const columns = OrderedMap()
columns:set("name", 1)
columns:set("id", 2)
columns:move("id", 1)

const origin = .(0, 0)
if origin is .(x, y) then
    print(x + y)
end

const loaded = try load_config(path)
if loaded is Ok(config) then
    apply(config)
end
```

A builtin trait is the same idea for traits: a trait the language declares that user classes, builtin classes and native classes can all implement
(`Opaque`, and the serialization traits `Codec`, `TreeParser` and `Writer`).

We propose builtin classes as the default way to add a new kind of value to Luwu. Before reaching for a new primitive (a new TValue tag), the
language should ask whether a builtin class can do the job. A builtin class gets every class feature without extra work, and it can still be made as
fast as a primitive where it matters.

## Motivation

Luau has two ways to add a value type to the language: a primitive, or a userdata with a metatable. Both have problems we keep running into.

A new primitive is expensive to add and expensive to keep. It takes a TValue tag, and every switch over tags has to learn about it: the GC,
equality, hashing, `tostring`, `type()`, the serializers, the debugger, native code's tag checks, the C API, and the type checker's primitive types.
Type tags are also scarce, and integers and tags already took several of the free ones. Then the primitive needs methods from somewhere, which in
practice means a metatable on the type (like `string`'s) and an `__index` lookup for every method call.

A userdata avoids the tag but is opaque to everything else. Every method call goes through `__namecall` or `__index` into C, a field read is an
`__index` call, the type checker needs a hand-written `declare extern type`, and user code can't implement a trait for it, destructure it or match
it with `is`. Luau libraries that model options, results and tuples as tables pay for a table per value and lose their types at module boundaries.

Classes already solve both problems for user code. An object has a fixed layout, its class never changes, methods are found by NAMECALL's slot
cache, and the type checker sees a nominal type. Builtin classes give the standard library the same deal:

- **They're as fast as user classes at worst.** Fields are read at a constant offset with no `__index` call, and methods resolve through the
  slot cache with no metatable lookup.
- **The type checker sees a nominal class.** Hover, completion, `class.isinstance`, `is` patterns, traits and reflection work the same as they do
  on a user's class.
- **They mix with user code without glue.** A user class can hold a `Vec` field, implement a builtin trait, or compare and destructure builtin
  objects, and none of that needs a wrapper.
- **They can be faster than user classes.** The language owns them, so it can give their hot methods a builtin path in the interpreter and an
  inline lowering in native code, which no user class or userdata gets. *See Optimizations.*

The other half of the motivation is internal. Luwu needs several new kinds of values: bundles, options and results, structured errors, text
buffers, and soon dates and durations. If each of them became a primitive, the VM and the type checker would grow a special case per value kind
forever. Making them builtin classes keeps one object model, and we add fast paths where measurements say they pay off.

## Design

### What a builtin class is

A builtin class is a `LuauClass` that the VM creates when it opens a library, using the same builder that turns a compiled class into a runtime
one (`luaR_newnativeclass`). It has member names, flags and offsets like any class, and its methods are C functions. The VM stores every builtin
class in `global_State::builtinclasses`, so C code checks a receiver with one pointer compare.

The standard library exposes builtin classes through the library they belong to. Containers are in `collections` (`Vec`, `VecDeque`,
`OrderedMap`), bundles are in the top-level `bundle` library behind `.(a, b)` syntax, and options and results are the globals `Ok`, `Err` and `Some`
with `None`. Dates and durations will get a separate library. Hosts never implement or register anything for them.

Builtin classes follow the rules user classes follow:

- **No `__index` or `__newindex`.** Indexing an object can't tell the type checker whether it reads a member or an entry, so containers expose
  entries through methods: `v:at(i)` raises out of range and is typed `T`, while `v:get(i)` gives `nil` there and is typed `T?`.
- **Names are PascalCase.** A capitalized name says the value is a class, so `collections.Vec()` reads as constructing an object, just like
  `Player()` in user code.
- **Their types are module exports, never global type names.** You write `collections.Vec<string>`, or bring the type in by destructuring:
  `const .{ Vec } = collections` gives you both the class and the type `Vec<T>`.
- **They're strict about what goes in.** A `Vec` takes its element type from its first value (or from `Vec.of`), and anything else raises
  "Vec:push: expected 'value' to be a number, but got string". `nil` never goes in.

### Builtin classes in place of primitives

To user code a bundle is basically a primitive that happens to act like an object. It's immutable, it compares and hashes by value so it works as a
table key, and `tostring` writes it back as `.(1, "x")`. None of that needed a new tag.

A builtin class can look like a primitive wherever user code asks what kind of value it has:

- `type(b)` is `"object"`, but `typeof(b)` is `"bundle"`. Every builtin class can carry a `typeof` name (`"vec"`, `"vecdeque"`, `"orderedmap"`,
  `"some"`, `"ok"`, `"err"`) the way a userdata sets `__type`, and the type checker narrows `typeof(x) == "bundle"` like it narrows
  `typeof(x) == "vector"`.
- `is` tags include builtin `typeof` names, so `x is bundle` and `x is vec` work in any module, even one that never imported `Vec`.
- Equality, hashing and ordering come from the class, so a builtin class decides whether it compares by identity (`Vec`) or by value (bundles).

Everywhere else, a builtin object looks like any other object to user code. `is` patterns destructure it, `class.of`, `class.member`,
`class.members` and `class.fields` reflect over it, and a trait can describe it, all through the paths user classes already take:

```luwu
const .{ Vec } = collections

const function describe(value: unknown): string
    if value is Ok(inner) then
        return `ok: {describe(inner)}`
    elseif value is .(x, y) then
        return `a pair of {x} and {y}`
    elseif value is Vec then
        return `a Vec of {#value}`
    end
    return tostring(value)
end

for _, member in class.members(Vec) do
    print(member.name)
end
```

A primitive gets none of this until each feature adds a case for it. `is` needs a pattern form for every primitive, reflection needs a branch that
makes up members for it, and destructuring needs a rule for which parts it has. Every later feature that works on objects has to remember the
primitive too, while a builtin class picks the feature up the day it lands for user classes.

When a value really needs to fit in a TValue, tags cover it. A tag class with its one const field stores that field in the TValue and
never allocates, so `Some(x)` and `Ok(x)` keep their class, methods and `is` patterns while costing what a primitive costs: 100,000 `Ok` values
allocate 0 KB as tags against 3.9 MB as objects.

We propose this rule for new value kinds: **a new kind of value is a builtin class unless it needs to be a primitive.** It needs to be a primitive
only when no allocation is acceptable *and* it doesn't fit in a tag (numbers, vectors and integers), or when Luau compatibility requires `type()`
to report it (strings and buffers).

### Using builtin classes inside the language

These are the places Luwu uses, or plans to use, a builtin class where a primitive or a table would otherwise go:

- **Bundles** replace tuple-shaped tables and the untyped multirets people capture with `table.pack`. `.(f())` captures every value `f` returned,
  `nil` included, with a type for each position.
- **The enums `Result<T, E>` and `Option<T>`** replace `nil`-or-error return pairs and the option and result tables every Luau library reinvents.
  Their variants `Ok`, `Err`, `Some`, and `None` are also globals: write `Ok(5)` or `Result.Ok(5)`. `None` is the primitive `none`, while the
  other variants are builtin classes. Since they're builtin, `try` and the `?` operators test them with a class compare and a field load instead of
  a call to `__ok`.
- **Builtin error classes** (`Runtime`, `MissingMember`, `OutOfRange`, `InvalidType` and the rest) replace the strings the VM and the standard
  library raise. A `try` that catches one gets a value it can match on instead of a message it has to parse.
- **`Text`** (a prototype in the glue between `full-unicode-support` and `integers`) replaces building strings out of tables of pieces. A `Text`
  owns a byte buffer, stays valid UTF-8, and appends in place, so `text ..= line` never makes a new `Text`.
- **`class.Member`** gives reflection a typed record instead of a table.
- **Dates and durations** will be builtin classes in a separate library, not a new primitive.
- **Internal iterator objects** like the one behind `v:groups(2)` are builtin classes that user code never constructs. The loop machinery
  recognizes them by class, and each loop costs one object instead of a closure and a table.

### Builtin traits

A builtin trait is a trait the language declares. User classes implement it with `implements`, and builtin and native classes implement it from C.

- **`Opaque`** marks a value that reflection and error records may not look inside. `class.fields` raises on an opaque class, and an error
  record shows a placeholder instead of the value.
- **`Codec`, `TreeParser` and `Writer`**, with the format traits `Json`, `Jsonc` and `Luwon`, describe what a serializer can do. A user's format
  and a builtin one are interchangeable wherever the library takes a `Codec`.
- **`Error`** (designed, not built) is the trait structured errors implement, with the builtin error classes as its variants.

Builtin containers take traits as element types too: `Vec.of(Shape)` accepts objects of any class that implements `Shape`.

### Type system

Builtin classes are declared with `declare class type` blocks in the builtin definitions, public members only, and each library loads as a
builtin module (`collections`, `bundle`). The conformance test `CollectionsDeclarationsMatchTheVm` compares every declared class's public members
with the VM class, so the declarations can't drift from the runtime.

A few builtin classes need more than a declaration can say, and those get a magic type function: `bundle.pack(n, s)` types as `.(number, string)`,
and a bundle's position reads (`b.1`) type exactly. Everything else (generics, method types, traits) goes through the same paths user classes use.

### Editor support

Builtin classes are nominal classes, so luwu-lsp gives them hover, completion and signature help with no special cases. A method whose `self` is
restricted (`concat` takes `self: Vec<string> | Vec<number>`) is ranked below the others when the receiver doesn't fit.

## Optimizations

This is the part a userdata or a user class can't match. Every number below is from a release build at `-O2` with `--codegen` unless it says
otherwise.

### Method builtins and fast methods

A call like `v:push(x)` with the method's exact argument count compiles to a FASTCALL that names the receiver's register, followed by the usual
NAMECALL and CALL as the fallback. The VM runs the method directly when the receiver's storage kind matches, with no call frame.

When the compiler can't tell which method a call site reaches (an untyped parameter from another module), NAMECALL's slot cache can hold a
**fast method**: a C function with the builtin calling convention that the interpreter runs without a frame and native code calls directly. Fast
methods stay internal because they run while the VM is inconsistent, with no saved pc and some values held only in machine registers. Embedders get
plain C methods instead. *See [Native Classes](native-classes-and-traits.md).*

With method builtins, reading a `Vec<number>` entry went from 5.8 ns to 3.5 ns. A table read is 2.8 ns.

### Inline lowerings

Native code lowers the hot methods to IR instead of calling C. `v:push(x)` becomes a class check, an element type check, a room check, a store and
a write barrier, all inline. An object's class never changes, so constant propagation keeps the class check's result across calls, while an
inlined Luwu method repeats `CHECKSELFCLASS` every time. `IrLowering.test.cpp` asserts that these calls lower with no `CALL`, no
`FALLBACK_NAMECALL` and no C frame, so a change that breaks a lowering fails CI instead of quietly getting slower.

A `for` loop over a `Vec` steps in IR too: 2.73 ns per element against 2.52 ns for a table.

### Unboxed storage

A `Vec` of numbers or strings stores 8-byte payloads and keeps a single type tag for the whole container, where a table stores a 16-byte TValue per
element. That halves memory (8.4 against 16 bytes per element) and lets C scan the payloads as plain arrays:

| 4M numbers | `Vec` method | Luwu loop or table |
| --- | --- | --- |
| `sum()` | 0.10-0.15 ns per element | 2.7 ns per element |
| `min()` and `max()` | 0.2 ns per element (SSE2) | |
| `count(value)` | 0.12 ns per element | |
| `concat(" ")` | 14.6 ns per element | 148 ns per element with `table.concat` |

A container's element type is also a promise a table can never make. Once the compiler can prove a container's element type (from
`Vec.of(types.number)`, `Vec.presized(n, 1.5)` or a trusted annotation), `v:at(i)` can become one guarded load into a register with a constant tag,
and the tag check and reload in the code that uses the value go away. This is planned, not built.

### Values that don't allocate

- **Bundle keys aren't built.** `t[.(a, b)]` hashes the values in registers and compares stored keys without allocating a bundle. Only a new key
  builds one. Hits on 512² keys went from 86 ns to 57 ns.
- **Results stay in registers.** A `try` result that never escapes its function is kept in registers, and `r:ok()` or `r is Ok(v)` reads them
  directly.
- **Tags** store `Some(x)` and `Ok(x)` in the TValue. *See Builtin classes in place of primitives.*
- **Allocation sinking** (designed, not built) generalizes the last two: an `Ok`, `Err`, `Some` or bundle that a function builds is allocated only
  on the paths where it escapes.

### Host access

The VM owns a builtin container's layout, so embedders can write into one directly. `lua_newvec(L, LUA_VECNUMBER, capacity)` pushes an empty `Vec`
and returns its item area: a host fills a million doubles at 0.36 ns each, against 9.0 ns each through `lua_pushnumber` and `lua_rawseti`.

## C API

```c
// pushes an empty Vec of `kind` with room for `capacity` entries and returns its item area
void* lua_newvec(lua_State* L, int kind, int capacity);
// gives a Vec or VecDeque's entries as one run from slot 0, grown to `capacity`, with the entry count in `count`
void* lua_vecdata(lua_State* L, int idx, int kind, int capacity, int* count);
// sets how many entries a container holds after the host wrote them through lua_newvec or lua_vecdata
void lua_setveccount(lua_State* L, int idx, int count);
// fills `view` with a read-only view of a container's entries that stays valid while Luwu code runs
int lua_vecview(lua_State* L, int idx, int kind, lua_VecView* view);
void lua_releasevecview(lua_State* L, lua_VecView* view);

// pops n values and pushes a bundle of them
void lua_packbundle(lua_State* L, int n);
// pushes a bundle's values and returns how many, or -1 for anything that isn't a bundle
int lua_unpackbundle(lua_State* L, int idx);

// marks a class (or an object's class) opaque; the mark can't be removed
void lua_setclassopaque(lua_State* L, int idx);
```

Builtin traits and an embedder's traits go through the same API as an embedder's classes. `lua_newtrait` builds a trait,
`lua_traitneeds` lists the traits it needs, `lua_implementtraits` makes a class implement traits (builtin ones included), and
`lua_classimplements` tests whether a class implements a trait. *See [Native Classes](native-classes-and-traits.md).*

## Compatibility

Builtin classes reserve no keywords. The libraries (`collections`, `bundle`) and globals (`Ok`, `Err`, `Some`, `None`) are new names, so code that
already uses one of them as a global keeps working: a local or an assignment shadows the builtin, and the compiler applies its fast paths only when
the module never assigns the name and doesn't use `getfenv` or `setfenv`. Every new name is on the `LuwuOnlyApi` lint's list, so a `.luau` file
that uses one gets a warning.

Values of builtin classes are objects, which Luau 0.730 doesn't have, so nothing changes for Luau code that never receives one. A Luau module that
receives a bundle sees `type(b) == "object"` and `typeof(b) == "bundle"`.

## Drawbacks

- **C++ is harder to read and review than Luwu.** We tried writing `collections` in Luwu and embedding its bytecode, but committed bytecode only
  loads in a VM with the same WIP bytecode format, so every merge could break it. A Luwu-written standard library can come back once classes ship
  with a fixed bytecode version.
- **Fast paths are per class.** Each method builtin, fast method and IR lowering is code we maintain, and a builtin class without them is only as
  fast as a user class.
- **`type()` says `"object"`.** Code that branches on `type()` can't tell a bundle from a user's object without `typeof` or `is`.
- **Strict containers surprise Lua programmers** who expect a table to take anything. The error message names the expected type to soften that.

## Alternatives

- **Primitives.** *See Motivation:* a tag each, a special case in every switch, and methods through a type metatable.
- **Userdata with a C++ bridge.** Opaque to the type checker, traits and patterns, and every member access is a C call through a metamethod.
- **Tables with a metatable, written in Luwu.** This is what Luau libraries do today. There's no nominal type, every value is a table, and the
  compiler has nothing to specialize.
- **Fast methods for embedders.** We rejected this because a fast method that allocates corrupts the heap only when a GC step lands inside it, and
  the crash shows up far from the mistake. Plain C methods already beat userdata.

## Future work

- **`__getitem` and `__setitem`**, so `v[i]` and `m["key"]` work on containers without bringing back `__index`.
- **Element type proofs** for typed loads in native code, and runtime feedback (`.type` slot caching) for call sites without a proof.
- **Dates and durations** as a builtin library.
- **`Text`** moving from glue to a branch, with a position cache for non-ASCII text.
- **Allocation sinking** for results, options and bundles.
- **Luwu-written builtin classes**, with hot members in Luwu and cold members `declare`d and implemented in C, once the bytecode format is stable.

## Prior art

- **Rust's standard library** is the model for `Vec`, `VecDeque`, `Option` and `Result`: library types written in the language's normal type system
  that the compiler optimizes heavily anyway.
- **Python's builtin types** (`list`, `tuple`, `dict`) are classes written in C that user code can inspect, subclass and use as keys. Bundles
  compare and hash by value like Python's tuples.
- **Swift** defines `Int`, `Array` and `Optional` as ordinary structs and enums in its standard library instead of compiler primitives.
- **LuaJIT's** allocation sinking is the model for keeping results and bundles in registers until they escape.

## Implementation details

- Builtin classes are built in `lcollectionslib.cpp` (containers and bundles), `lresultlib.cpp` (options, results and errors) and `lclasslib.cpp`
  (reflection) with `luaR_newnativeclass` (`lclass.cpp`).
- `luaR_collectionfastcall` runs method builtins in the interpreter, and `translateStorageMethod` (`IrTranslation.cpp`) lowers them in native
  code. The table from method names to builtin ids is `Common/include/Luau/CollectionMethods.h`.
- Unboxed storage is `LuauStorage`, whose `slotshift` chooses 16-byte TValue slots or 8-byte payload slots. `luaR_storageread` and
  `luaR_storagewrite` switch on it, and the GC marks string payloads.
- Bundles cache their hash and compare by value (`luaR_keyhash`, `luaR_keyequal`). `GETTABLEBUNDLE` and `SETTABLEBUNDLE` hash a literal key's
  registers without building the bundle.
