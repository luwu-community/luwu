# Native Classes

> **WIP: agent-written draft.** While the Luwu community grows, `integration` temporarily accepts agent-written RFCs as specifications for
> experimental features ([AI policy](https://luwu.org/development/ai-policy.html)). This RFC must be redesigned and rewritten primarily by humans
> before it's accepted.

Status: Proposed

FFlag: DebugLuwuBuiltinClasses (the builtin classes this builds on)

## Summary

Embedders can define real Luwu classes from C, and from Rust through mluau, instead of exposing their types as userdata. A native class is a class
like any other at runtime: its objects have fixed member slots, methods are found by NAMECALL's slot cache, public fields are read without an
`__index` call, and `class.is`, `class.of`, traits and destructuring work on it. Its methods are C functions, and an object can carry native data
that the embedder frees when the object is collected.

## Motivation

Embedders expose most of their API as userdata today. A userdata is opaque: every method call goes through `__namecall` or `__index` into C, a field
read is a function call, and the type checker sees an extern type that can't implement a trait or be destructured. That cost is right for a handle
to something Luwu shouldn't see, like a socket or a child process. It's the wrong cost for plain data, like a file size, a duration, a path or the
result of running a process.

seal shows the problem. A directory listing builds a table per entry and allocates around fifteen closures for each one. `FileSize` and `Duration`
are userdata around a single number, so `size.bytes` calls into Rust. None of these types can implement a Luwu trait, and the editor can't tell a
`FileSize` from any other extern type.

Luwu already builds its own library types this way. `Vec`, `VecDeque`, `OrderedMap` and bundles are classes written in C++ through an internal
builder (`luaR_newnativeclass`), and they run at the speed of user classes. This RFC gives embedders the same builder through the public C API.

## Design

### Defining a class

An embedder describes the members and calls `lua_newclass`, which leaves the class on the stack. A member with `LUA_CLASSMEMBER_METHOD`
(`function f(self)`), `LUA_CLASSMEMBER_FUNCTION` (`function f()`) or `LUA_CLASSMEMBER_CLASSMETHOD` (`function f(Self)`) is a function, and any other
member is a field. The functions are on the stack in member order and are popped, so closures with upvalues and continuations work the same as for
`lua_pushcclosurek`:

```c
static const lua_ClassMember fileSizeMembers[] = {
    {"bytes", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_CONST},
    {"kilobytes", LUA_CLASSMEMBER_METHOD},
    {"fromKilobytes", LUA_CLASSMEMBER_FUNCTION},
    {"__tostring", LUA_CLASSMEMBER_METHOD},
};

lua_pushcfunction(L, fileSizeKilobytes, "kilobytes");
lua_pushcfunction(L, fileSizeFromKilobytes, "fromKilobytes");
lua_pushcfunction(L, fileSizeToString, "__tostring");
lua_newclass(L, "@std/fs", "FileSize", fileSizeMembers, 4, sizeof(FileSize));
```

The members can be listed in any order. The class is a value like any other: the embedder stores it in a library table, returns it from `require`
or keeps a reference to it with `lua_ref`.

A `FUNCTION` has no `self` and is called as `FileSize.fromKilobytes(4)`. Metamethods are members with their usual names, under the same rules as
user classes (`Luau/ClassMemberNames.h`): `__index` and `__newindex` aren't allowed, operators can't be private, and `__ok` must be.
`lua_setmemberdefault(L, idx, name)` pops a value into a field: the default of a field each object holds, or the one value of a field on the class.

The placement flags are the words of `inherit(...)`, joined with `|`: `LUA_CLASSMEMBER_OWN`, `LUA_CLASSMEMBER_CLASSES`, `LUA_CLASSMEMBER_OBJECTS`
and `LUA_CLASSMEMBER_TRAITS`. `LUA_CLASSMEMBER_STATIC` and `LUA_CLASSMEMBER_SHARED` are the keyword spellings, so every placement a class or trait
body can write has a flag combination. A member without any gets the language's default: a field is `OBJECTS`, a `METHOD` is `SHARED`, and any other
function is `STATIC`:

```c
static const lua_ClassMember counterMembers[] = {
    {"count", LUA_CLASSMEMBER_FIELD},                             // inherit(objects): each object's
    {"total", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_SHARED},    // shared: one value objects read
    {"registry", LUA_CLASSMEMBER_FIELD | LUA_CLASSMEMBER_STATIC}, // static: on the class value only
    {"bump", LUA_CLASSMEMBER_METHOD | LUA_CLASSMEMBER_OBJECTS},   // inherit(objects): `counter:bump()`, not `Counter.bump`
};
```

### `typeof` ids

Every native class has a name and a namespace, and `typeof` of its objects is the namespace and the name joined with a `.`, so it reads like the
path the class is imported from. The class above gives `typeof(size) == "@std/fs.FileSize"`, and Zune's `File` would be `zune.fs.File`.
`class.name` returns the name alone.

- The name must be a valid Luwu identifier that isn't a keyword (`FileSize`, not `"cats. meow"`), the same as a class declared in Luwu.
- The namespace is written like a require-by-string path: an optional `@alias` first, then `/`-separated components of ASCII letters, digits,
  `_`, `-` and `.` (`@std/fs/path`, `@seal/std/fs`, `zune.fs`). It has no whitespace and can't be empty.
- There's no runtime prefix (`seal@std/fs`): a library a runtime loads uses the alias it's required by.
- A joined id is unique within a VM. Registering one a second time raises.
- An embedder can't set `__type` on a native class or its objects. The `typeof` id is the only name it reports.
- An invalid name, namespace or member raises from `lua_newclass`.

Builtin classes have no namespace. They act like primitives and choose their own `typeof` names (`"vecdeque"`, `"bundle"`). A native `typeof` id
always contains a `.`, so a new builtin class can never take a name an embedder already uses.

`typeof` isn't how code tells classes apart. Use `x is FileSize`, or a pattern on wherever the embedder exposes the class value. seal's userdata are
narrowed by `typeof` today only because userdata have nothing better.

### Construction

A class constructs through its `__init` member, which the embedder writes as a C function taking the new object and the call's arguments. Calling
the class from Luwu runs it. `lua_newobject` constructs one from C. A class without `__init` takes the POD constructor's table argument, as a user
class does.

A class's registered `__init` may assign its `const` fields. Today `luaR_checkconstassign` trusts no C code with `const`, which would leave a native
class with no way to set one. The check would accept the C function the class registered as `__init`, the way it accepts a Luwu `__init`.

### Native data

An object can carry bytes the embedder owns. `lua_newclass` takes their size, and every object of the class has that many bytes after its members,
zeroed when the object is made. `lua_tonativeobject` returns a pointer to them, which the embedder writes through as it does a userdata's, and
`NULL` for any other value, objects of builtin classes and of classes written in Luwu included:

```c
typedef struct FileSize
{
    uint64_t bytes;
} FileSize;

if (lua_isnativeobject(L, 1, "@std/fs", "FileSize"))
{
    FileSize* size = (FileSize*)lua_tonativeobject(L, 1);
}
```

`lua_isnativeobject(L, idx, namespace, name)` checks that a value is an object of a native class, and of that namespace and that class name when
they aren't `NULL`. There are no tags. An embedder that wants its data elsewhere declares `sizeof(void*)` bytes and stores a pointer in them.

`lua_setnativeobjectdtor(L, classidx, dtor)` sets the function that runs when an object of the class is freed. Each object copies it at
construction, since the collector can free a class before its objects. The destructor runs once for every object, when the collector frees it or
the state is closed. It also runs for an object whose construction raised, which is why the data starts zeroed. Like a userdata destructor, it runs
during a sweep and must not call into Luwu.

### Fields by slot

Formats and other code that serializes a class it doesn't know read an object's fields by slot. `lua_getfieldcount` gives the number of field
slots of a class or object, and `lua_getfieldinfo(L, idx, slot)` pushes a slot's name and returns its flags (`CONST`, `PRIVATE`, `FINAL`), or
`-1` for a slot without a name. `lua_getfieldslot` and `lua_setfieldslot` read and write an object's field by slot. Like every C access, they
ignore `private` and `const`, so a format checks `lua_isopaque` first and refuses an opaque value.

### Checking `self`

A method checks its receiver with `luaL_checknativeobject(L, 1, namespace, name)`. It raises Luwu's usual argument error when the value isn't an
object of that class, and returns the native data otherwise.

### Traits

Anything a user's class or trait can do, an embedder can do from C and Rust. `lua_newtrait` builds a trait the way `lua_newclass` builds a class:

- Its members go where their placements say, as in a trait body: a `SHARED` or `STATIC` function becomes a function of every class that
  implements it, written in Luwu or C, and a `TRAITS` member goes to every trait that needs it. A class shares the trait's C function,
  so a method that does low-level work in Rust runs at full speed in every implementing class, and `Trait.method(obj)` reaches it after an override.
- `LUA_CLASSMEMBER_EXPECTED` members are ones implementing classes define, `LUA_CLASSMEMBER_OPTIONAL` ones they may leave out, and
  `LUA_CLASSMEMBER_FINAL` ones they can't override.
- `__implemented`, a `LUA_CLASSMEMBER_FUNCTION | LUA_CLASSMEMBER_OWN` function, runs with each class that implements the trait once the class
  is built.
- `lua_traitneeds(L, traitidx, n)` pops `n` traits and makes the trait need them, as a trait's `needs` list does.
- `LUA_CLASSMEMBER_CLASSMETHOD` is a function called on the class value, like `function f(Self)`: `Cls:f()`, or `Trait.f(Cls)` for an override.
- `LUA_CLASSMEMBER_SCOPED` makes a function scoped to the trait, like `scoped function encode(self)`: implementing classes don't get it as a
  member, and code calls it as `obj:Trait:encode()` or, for a class method, `Cls:Trait:decode(text)`.
- A field's default or value comes from `lua_setmemberdefault`.
- A trait has no native data. A trait that needs native state per object keeps a userdata in a private field.

A native class implements traits, Luwu ones or native ones, through `lua_implementtraits(L, classidx, n)`, which pops the traits and implements them
as a class statement's `implements` list does. A trait that takes parameters or computes a field's value can't be implemented from C yet. Before
that, `lua_setqualified(L, classidx, traitidx, name)` pops a function and makes it the class's `function Trait.name`, and C code reads one back
with `lua_getqualified(L, idx, traitidx, name)`, which pushes what `obj:Trait:name` reads.

Call both functions before anything constructs an object of the class. They raise for a class that has already constructed one because an existing
object has no room for the fields a trait adds.

The language builds its own traits through the same builder: `class.Opaque` is a native trait.

### Types

The checker learns a native class from the embedder's definition file, which declares it as a class:

```luwu
declare class FileSize
    __type = "seal.FileSize"
    const bytes: number
    function kilobytes(self): number
end
```

`declare class type` takes the same `__type` line, for a class whose value the embedder doesn't expose.

Definition files already read classes with `private` and `const` members. A declaration can drift from the class the embedder builds, so the
Analysis C API gets a check that compares a declared class with a live one. It reports any member that's missing, added, or declared with other
flags. seal would run it in its own tests.

### mluau

mluau gets a `LuwuClass` builder next to `UserData`. A Rust type implements a trait that lists its fields and methods, and the builder stores the
Rust value in the object's native data. It reuses mluau's method closures, its `TypeId` checks and its borrow tracking, and Rust's `Drop` runs from
the destructor. A Rust field getter has no class equivalent: it becomes a stored field set at construction, or a method.
`Lua::new_native_class(namespace, name)` builds a class, as in `lua.new_native_class("@std/time", "Duration")`, and `Lua::new_native_trait` a trait
whose methods and `__implemented` hook are Rust closures.

## C API

```c
typedef struct lua_ClassMember
{
    const char* name;
    int flags; // LUA_CLASSMEMBER_*
} lua_ClassMember;

// what a member is
#define LUA_CLASSMEMBER_FIELD 0
#define LUA_CLASSMEMBER_METHOD (1 << 0)
#define LUA_CLASSMEMBER_FUNCTION (1 << 1)
#define LUA_CLASSMEMBER_CLASSMETHOD (1 << 8)
// how it behaves
#define LUA_CLASSMEMBER_CONST (1 << 2)
#define LUA_CLASSMEMBER_PRIVATE (1 << 3)
#define LUA_CLASSMEMBER_FINAL (1 << 4)     // traits
#define LUA_CLASSMEMBER_EXPECTED (1 << 5)  // traits
#define LUA_CLASSMEMBER_OPTIONAL (1 << 6)  // traits, with EXPECTED
#define LUA_CLASSMEMBER_SCOPED (1 << 9)    // traits, on functions
// where it goes: the words of `inherit(...)`
#define LUA_CLASSMEMBER_OWN (1 << 7)
#define LUA_CLASSMEMBER_CLASSES (1 << 10)
#define LUA_CLASSMEMBER_OBJECTS (1 << 11)
#define LUA_CLASSMEMBER_TRAITS (1 << 12)   // traits
#define LUA_CLASSMEMBER_STATIC (LUA_CLASSMEMBER_OWN | LUA_CLASSMEMBER_CLASSES)
#define LUA_CLASSMEMBER_SHARED (LUA_CLASSMEMBER_OWN | LUA_CLASSMEMBER_CLASSES | LUA_CLASSMEMBER_OBJECTS)

LUA_API void lua_newclass(
    lua_State* L,
    const char* namespacename,
    const char* name,
    const lua_ClassMember* members,
    int count,
    size_t nativesize
);
LUA_API void lua_newtrait(lua_State* L, const char* namespacename, const char* name, const lua_ClassMember* members, int count);
LUA_API void lua_setmemberdefault(lua_State* L, int idx, const char* name);
LUA_API void lua_implementtraits(lua_State* L, int idx, int n);
LUA_API void lua_setqualified(lua_State* L, int idx, int traitidx, const char* name);
LUA_API void lua_getqualified(lua_State* L, int idx, int traitidx, const char* name);
LUA_API int lua_getfieldcount(lua_State* L, int idx);
LUA_API int lua_getfieldinfo(lua_State* L, int idx, int slot);
LUA_API int lua_getfieldslot(lua_State* L, int idx, int slot);
LUA_API void lua_setfieldslot(lua_State* L, int idx, int slot);
LUA_API int lua_isopaque(lua_State* L, int idx);
LUA_API void lua_setnativeobjectdtor(lua_State* L, int idx, lua_Destructor dtor);
LUA_API void* lua_tonativeobject(lua_State* L, int idx);
LUA_API int lua_isnativeobject(lua_State* L, int idx, const char* namespacename, const char* name);
LUALIB_API void* luaL_checknativeobject(lua_State* L, int narg, const char* namespacename, const char* name);
```

The public flags are separate from the bytecode's `LBC_CLASSMEMBER_*` bits, which stay free to change. Fast methods, which the builtin classes use
to run without a call frame, stay internal.

## Compatibility

This only adds C API. Luau code can't tell a native class from a user class, and nothing changes for userdata. Upstream Luau has no equivalent.

## Drawbacks

- C code bypasses `private` today, so every embedder's C code can read every class's private fields. Two embedders sharing a state aren't isolated
  from each other.
- A class belongs to one `lua_State` and its threads. An embedder with several states, like seal's thread library, builds the class once per state,
  and an object from one state fails `luaL_checknativeobject` in another.
- An object points at its class for life. A host that reloads its classes leaves older objects on the older class.
- APIs that read like fields today through getters, like seal's `DateTime`, change shape when they move to a class.

## Alternatives

- **A private userdata field** holding the embedder's data works today with no VM change. It costs a second allocation and an indirection per object.
- **Keep userdata, and make `__namecall` faster.** It keeps every type opaque to the checker and to traits.
- **Hybrid classes**, a Luwu class whose heavy methods are declared in Luwu and implemented in Rust, would put the class's shape in Luwu source. It
  could build on this RFC later.

## Unresolved questions

- Whether the registered C `__init` may assign `const` fields, which the VM refuses for C code today.
- Static values, like `Duration.ZERO`: today a class's static members can only be functions.
- How `implements` arguments reach `lua_implementtraits`, and how a native class computes a trait's computed fields.
- Scoped and shared fields of a native trait, and `traitonly` functions besides `__implemented` and `__needs`.
- Constructing an object from C without running its `__init`, for formats that fill one field by field.
