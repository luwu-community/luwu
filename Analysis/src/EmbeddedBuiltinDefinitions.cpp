// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/BuiltinDefinitions.h"

#include <algorithm>

LUAU_FASTFLAG(LuauIntegerLibrary)
LUAU_FASTFLAG(LuauIntegerType2)
LUAU_FASTFLAG(LuauAllowGlobalDeclarationToBeCalledClass)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(LuwuBufferIsFrozen)
LUAU_FASTFLAG(LuwuTableDiscard)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
LUAU_FASTFLAG(DebugLuwuBundles)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(DebugLuwuSerialization)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)

namespace Luau
{

static constexpr const char* kBuiltinDefinitionBaseSrc = R"BUILTIN_SRC(

@checked declare function require(target: any): any

@checked declare function getfenv(target: any): { [string]: any }

declare _G: any
declare _VERSION: string
-- Write `None`. The global `none` is the same value.
export type None = none
declare None: None
declare none: None

declare function gcinfo(): number

declare function print<T...>(...: T...)

declare function type<T>(value: T): string
declare function typeof<T>(value: T): string

-- `assert` has a magic function attached that will give more detailed type information
declare function assert<T>(value: T, errorMessage: string?): T
declare function error<T>(message: T, level: number?): never

declare function tostring<T>(value: T): string
declare function tonumber<T>(value: T, radix: number?): number?

declare function rawequal<T1, T2>(a: T1, b: T2): boolean
declare function rawget<K, V>(tab: {[K]: V}, k: K): V?
declare function rawset<K, V>(tab: {[K]: V}, k: K, v: V): {[K]: V}
declare function rawlen<K, V>(obj: {[K]: V} | string): number

declare function setfenv<T..., R...>(target: number | (T...) -> R..., env: {[string]: any}): ((T...) -> R...)?

declare function ipairs<V>(tab: {V}): (({V}, number) -> (number?, V), {V}, number)

declare function pcall<A..., R...>(f: (A...) -> R..., ...: A...): (boolean, R...)

-- FIXME: The actual type of `xpcall` is:
-- <E, A..., R1..., R2...>(f: (A...) -> R1..., err: (E) -> R2..., A...) -> (true, R1...) | (false, R2...)
-- Since we can't represent the return value, we use (boolean, R1...).
declare function xpcall<E, A..., R1..., R2...>(f: (A...) -> R1..., err: (E) -> R2..., ...: A...): (boolean, R1...)

-- `select` has a magic function attached to provide more detailed type information
declare function select<A...>(i: string | number, ...: A...): ...any

-- FIXME: This type is not entirely correct - `loadstring` returns a function or
-- (nil, string).
declare function loadstring<A...>(src: string, chunkname: string?): (((A...) -> any)?, string?)

@checked declare function newproxy(mt: boolean?): any

-- Cannot use `typeof` here because it will produce a polytype when we expect a monotype.
declare function unpack<V>(tab: {V}, i: number?, j: number?): ...V

)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionBit32Src = R"BUILTIN_SRC(

declare bit32: {
    band: @checked (...number) -> number,
    bor: @checked (...number) -> number,
    bxor: @checked (...number) -> number,
    btest: @checked (number, ...number) -> boolean,
    rrotate: @checked (x: number, disp: number) -> number,
    lrotate: @checked (x: number, disp: number) -> number,
    lshift: @checked (x: number, disp: number) -> number,
    arshift: @checked (x: number, disp: number) -> number,
    rshift: @checked (x: number, disp: number) -> number,
    bnot: @checked (x: number) -> number,
    extract: @checked (n: number, field: number, width: number?) -> number,
    replace: @checked (n: number, v: number, field: number, width: number?) -> number,
    countlz: @checked (n: number) -> number,
    countrz: @checked (n: number) -> number,
    byteswap: @checked (n: number) -> number,
}

)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionMathSrc = R"BUILTIN_SRC(

declare math: {
    frexp: @checked (n: number) -> (number, number),
    ldexp: @checked (s: number, e: number) -> number,
    fmod: @checked (x: number, y: number) -> number,
    modf: @checked (n: number) -> (number, number),
    pow: @checked (x: number, y: number) -> number,
    exp: @checked (n: number) -> number,

    ceil: @checked (n: number) -> number,
    floor: @checked (n: number) -> number,
    abs: @checked (n: number) -> number,
    sqrt: @checked (n: number) -> number,

    log: @checked (n: number, base: number?) -> number,
    log10: @checked (n: number) -> number,

    rad: @checked (n: number) -> number,
    deg: @checked (n: number) -> number,

    sin: @checked (n: number) -> number,
    cos: @checked (n: number) -> number,
    tan: @checked (n: number) -> number,
    sinh: @checked (n: number) -> number,
    cosh: @checked (n: number) -> number,
    tanh: @checked (n: number) -> number,
    atan: @checked (n: number) -> number,
    acos: @checked (n: number) -> number,
    asin: @checked (n: number) -> number,
    atan2: @checked (y: number, x: number) -> number,

    min: @checked (number, ...number) -> number,
    max: @checked (number, ...number) -> number,

    pi: number,
    huge: number,
    nan: number,
    e: number,
    phi: number,
    sqrt2: number,
    tau: number,

    randomseed: @checked (seed: number) -> (),
    random: @checked (number?, number?) -> number,

    sign: @checked (n: number) -> number,
    clamp: @checked (n: number, min: number, max: number) -> number,
    noise: @checked (x: number, y: number?, z: number?) -> number,
    round: @checked (n: number) -> number,
    map: @checked (x: number, inmin: number, inmax: number, outmin: number, outmax: number) -> number,
    lerp: @checked (a: number, b: number, t: number) -> number,

    isnan: @checked (x: number) -> boolean,
    isinf: @checked (x: number) -> boolean,
    isfinite: @checked (x: number) -> boolean,
}

)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionOsSrc = R"BUILTIN_SRC(

type DateTypeArg = {
    year: number,
    month: number,
    day: number,
    hour: number?,
    min: number?,
    sec: number?,
    isdst: boolean?,
}

type DateTypeResult = {
    year: number,
    month: number,
    wday: number,
    yday: number,
    day: number,
    hour: number,
    min: number,
    sec: number,
    isdst: boolean,
}

declare os: {
    time: (time: DateTypeArg?) -> number,
    date: ((formatString: "*t" | "!*t", time: number?) -> DateTypeResult) & ((formatString: string?, time: number?) -> string),
    difftime: (t2: number, t1: number?) -> number,
    clock: () -> number,
}

)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionCoroutineSrc = R"BUILTIN_SRC(

declare coroutine: {
    create: <A..., R...>(f: (A...) -> R...) -> thread,
    resume: <A..., R...>(co: thread, A...) -> (boolean, R...),
    running: () -> thread,
    status: @checked (co: thread) -> "dead" | "running" | "normal" | "suspended",
    wrap: <A..., R...>(f: (A...) -> R...) -> ((A...) -> R...),
    yield: <A..., R...>(A...) -> R...,
    isyieldable: () -> boolean,
    close: @checked (co: thread) -> (boolean, any)
}

)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionTableSrc = R"BUILTIN_SRC(

declare table: {
    concat: <V>(t: {V}, sep: string?, i: number?, j: number?) -> string,
    insert: (<V>(t: {V}, value: V) -> ()) & (<V>(t: {V}, pos: number, value: V) -> ()),
    maxn: <V>(t: {V}) -> number,
    remove: <V>(t: {V}, number?) -> V?,
    sort: <V>(t: {V}, comp: ((V, V) -> boolean)?) -> (),
    create: <V>(count: number, value: V?) -> {V},
    find: <V>(haystack: {V}, needle: V, init: number?) -> number?,
    discard: <V>(t: {V}, value: V, count: number?) -> number,

    unpack: <V>(list: {V}, i: number?, j: number?) -> ...V,
    pack: <V>(...V) -> { n: number, [number]: V },

    getn: <V>(t: {V}) -> number,
    foreach: <K, V>(t: {[K]: V}, f: (K, V) -> ()) -> (),
    foreachi: <V>({V}, (number, V) -> ()) -> (),

    move: <V>(src: {V}, a: number, b: number, t: number, dst: {V}?) -> {V},
    clear: (table: {}) -> (),
    isfrozen: (t: {}) -> boolean,
}

)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionDebugSrc = R"BUILTIN_SRC(

declare debug: {
    info: ((thread: thread, level: number, options: string) -> ...any) & ((level: number, options: string) -> ...any) & (<A..., R1...>(func: (A...) -> R1..., options: string) -> ...any),
    traceback: ((message: string?, level: number?) -> string) & ((thread: thread, message: string?, level: number?) -> string),
}

)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionUtf8Src = R"BUILTIN_SRC(

declare utf8: {
    char: @checked (...number) -> string,
    charpattern: string,
    codes: @checked (str: string) -> ((string, number) -> (number, number), string, number),
    codepoint: @checked (str: string, i: number?, j: number?) -> ...number,
    len: @checked (s: string, i: number?, j: number?) -> (number?, number?),
    offset: @checked (s: string, n: number?, i: number?) -> number,
}

)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionBufferSrcCore = R"BUILTIN_SRC(
--- Buffer API
declare buffer: {
    create: @checked (size: number) -> buffer,
    fromstring: @checked (str: string) -> buffer,
    tostring: @checked (b: buffer) -> string,
    len: @checked (b: buffer) -> number,
    copy: @checked (target: buffer, targetOffset: number, source: buffer, sourceOffset: number?, count: number?) -> (),
    fill: @checked (b: buffer, offset: number, value: number, count: number?) -> (),
    readi8: @checked (b: buffer, offset: number) -> number,
    readu8: @checked (b: buffer, offset: number) -> number,
    readi16: @checked (b: buffer, offset: number) -> number,
    readu16: @checked (b: buffer, offset: number) -> number,
    readi32: @checked (b: buffer, offset: number) -> number,
    readu32: @checked (b: buffer, offset: number) -> number,
    readf32: @checked (b: buffer, offset: number) -> number,
    readf64: @checked (b: buffer, offset: number) -> number,
    writei8: @checked (b: buffer, offset: number, value: number) -> (),
    writeu8: @checked (b: buffer, offset: number, value: number) -> (),
    writei16: @checked (b: buffer, offset: number, value: number) -> (),
    writeu16: @checked (b: buffer, offset: number, value: number) -> (),
    writei32: @checked (b: buffer, offset: number, value: number) -> (),
    writeu32: @checked (b: buffer, offset: number, value: number) -> (),
    writef32: @checked (b: buffer, offset: number, value: number) -> (),
    writef64: @checked (b: buffer, offset: number, value: number) -> (),
    readstring: @checked (b: buffer, offset: number, count: number) -> string,
    writestring: @checked (b: buffer, offset: number, value: string, count: number?) -> (),
    readbits: @checked (b: buffer, bitOffset: number, bitCount: number) -> number,
    writebits: @checked (b: buffer, bitOffset: number, bitCount: number, value: number) -> (),
)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionBufferSrcInteger = R"BUILTIN_SRC(
    readinteger: @checked (b: buffer, offset: number) -> integer,
    writeinteger: @checked (b: buffer, offset: number, value: integer) -> (),
)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionBufferSrcIsFrozen = R"BUILTIN_SRC(
    isfrozen: @checked (b: buffer) -> boolean,
)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionBufferSrcClose = R"BUILTIN_SRC(
}

)BUILTIN_SRC";

static const char* const kBuiltinDefinitionVectorSrc = R"BUILTIN_SRC(

-- `vector` is a language primitive that reuses the ExternType representation; its type (a nominal
-- root with read x/y/z fields + operator metatable) is created in C++ as `builtinTypes->vectorType`
-- and bound to the name `vector` in GlobalTypes (see makeVectorMetatable). Only the library value
-- is declared here.

declare vector: {
    create: @checked (x: number, y: number, z: number?) -> vector,
    magnitude: @checked (vec: vector) -> number,
    normalize: @checked (vec: vector) -> vector,
    cross: @checked (vec1: vector, vec2: vector) -> vector,
    dot: @checked (vec1: vector, vec2: vector) -> number,
    angle: @checked (vec1: vector, vec2: vector, axis: vector?) -> number,
    floor: @checked (vec: vector) -> vector,
    ceil: @checked (vec: vector) -> vector,
    abs: @checked (vec: vector) -> vector,
    sign: @checked (vec: vector) -> vector,
    clamp: @checked (vec: vector, min: vector, max: vector) -> vector,
    max: @checked (vector, ...vector) -> vector,
    min: @checked (vector, ...vector) -> vector,
    lerp: @checked (vec1: vector, vec2: vector, t: number) -> vector,

    zero: vector,
    one: vector,
}

)BUILTIN_SRC";

static const char* const kBuiltinDefinitionIntegerSrc = R"BUILTIN_SRC(

declare integer: {
    create: @checked (x: number) -> integer,
    tonumber: @checked (x: integer) -> number,
    neg: @checked (value: integer) -> integer,
    add: @checked (x: integer, y: integer) -> integer,
    sub: @checked (x: integer, y: integer) -> integer,
    mul: @checked (x: integer, y: integer) -> integer,
    div: @checked (x: integer, y: integer) -> integer,
    rem: @checked (x: integer, y: integer) -> integer,
    idiv: @checked (x: integer, y: integer) -> integer,
    mod: @checked (x: integer, y: integer) -> integer,
    udiv: @checked (x: integer, y: integer) -> integer,
    urem: @checked (x: integer, y: integer) -> integer,
    min: @checked (integer, ...integer) -> integer,
    max: @checked (integer, ...integer) -> integer,
    band: @checked (...integer) -> integer,
    bor: @checked (...integer) -> integer,
    bnot: @checked (x: integer) -> integer,
    bxor: @checked (...integer) -> integer,
    lt: @checked (x: integer, y: integer) -> boolean,
    le: @checked (x: integer, y: integer) -> boolean,
    ult: @checked (x: integer, y: integer) -> boolean,
    ule: @checked (x: integer, y: integer) -> boolean,
    gt: @checked (x: integer, y: integer) -> boolean,
    ge: @checked (x: integer, y: integer) -> boolean,
    ugt: @checked (x: integer, y: integer) -> boolean,
    uge: @checked (x: integer, y: integer) -> boolean,
    lshift: @checked (x: integer, numBitPositions: integer) -> integer,
    rshift: @checked (x: integer, numBitPositions: integer) -> integer,
    arshift: @checked (x: integer, numBitPositions: integer) -> integer,
    lrotate: @checked (x: integer, numBitPositions: integer) -> integer,
    rrotate: @checked (x: integer, numBitPositions: integer) -> integer,
    extract: @checked (value: integer, bitPosition: integer, numBits: integer?) -> integer,
    replace: @checked (value: integer, replacement: integer, bitPosition: integer, numBits: integer?) -> integer,
    clamp: @checked (value: integer, min: integer, max: integer) -> integer,
    btest: @checked (...integer) -> boolean,
    countrz: @checked (x: integer) -> integer,
    countlz: @checked (x: integer) -> integer,
    bswap: @checked (x: integer) -> integer,
    fromstring: @checked (str: string, base: number?) -> integer,
    minsigned: integer,
    maxsigned: integer
}

)BUILTIN_SRC";

static const char* kBuiltinDefinitionClassSrc = R"CLASS_SRC(
declare class: {
    isinstance: @checked (o: unknown, c: class) -> boolean,
    of: @checked (o: unknown) -> class?,
    name: @checked (o: class | object) -> string,
    fields: @checked (o: class | object) -> ({ [string]: unknown }, boolean)
}
)CLASS_SRC";

// Luwu Traits (rfcs/classes/traits.md): a trait's value is a `trait`. `class.isinstance` never matches one, so it
// doesn't take one either. The library's closing brace is separate, so that the builtin module (getClassDefinitionSource)
// can add `Opaque`.
static const char* kBuiltinDefinitionClassTraitsSrc = R"CLASS_SRC(
declare class: {
    isinstance: @checked (o: unknown, c: class) -> boolean,
    implements: @checked (o: unknown, t: trait) -> boolean,
    of: @checked (o: unknown) -> class?,
    name: @checked (o: class | object | trait) -> string,
    fields: @checked (o: class | object | trait) -> ({ [string]: unknown }, boolean),
)CLASS_SRC";

static const char* kBuiltinDefinitionClassTraitsEnd = "}\n";

// Luwu Nested Declarations (rfcs/nested-declarations.md): `class.Path` is declared with `class type`, which needs declare
// statements
static bool classPathEnabled()
{
    return FFlag::DebugLuwuNestedDeclarations && FFlag::LuwuDeclareStatements;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): the `class` library's `parent`, `children` and `path`, which read
// the classes and traits declared in one another. Empty without the feature.
static std::string nestedDeclarationEntries()
{
    if (!FFlag::DebugLuwuNestedDeclarations)
        return "";

    std::string entries = "    parent: @checked (c: class | trait) -> (class | trait)?,\n"
                          "    children: @checked (c: class | trait, include_private: boolean?) -> { class | trait },\n";
    if (classPathEnabled())
        entries += "    path: @checked (c: class | trait) -> Path,\n"
                   "    Path: class<Path>,\n";
    return entries;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): `class.Path`, which `class.path` gives (lclasslib.cpp). The VM
// makes them, and its constructor is private. Empty without the feature.
static std::string nestedDeclarationTypes()
{
    if (!classPathEnabled())
        return "";

    return R"CLASS_SRC(
class type Path(
    public const classes: { class | trait },
    public const names: { string }
)
    public function __tostring(self): string
end
)CLASS_SRC";
}

// The `class` library's entries with traits, without its closing brace
static std::string classTraitsEntries()
{
    return nestedDeclarationTypes() + kBuiltinDefinitionClassTraitsSrc + nestedDeclarationEntries();
}

// Luwu opaque values: the trait the VM builds in luaopen_class, which the `class` module exports
static const char* kBuiltinDefinitionOpaqueSrc = R"CLASS_SRC(
trait type Opaque
    private final __opaque: true
end
)CLASS_SRC";

// Luwu class reflection (rfcs/classes): `class.Member`, which `class.member` gives and `class.members` and `class.fields`
// list (lclasslib.cpp).
// The VM makes them, and its constructor is private. It's an export of the `class` module, and a global type only where the
// library can't be a module (classLibraryIsModule).
static const char* kBuiltinDefinitionClassMemberSrc = R"CLASS_SRC(
class type Member<T>(
    public const name: string,
    public const value: Option<T>,
    public const visibility: "public" | "private",
    public const placement: string,
    public const position: number?,
    public const kind: "field" | "function"
)
    public function get(self, object: unknown): T
    public function is(
        self,
        ...: "public" | "private" | "own" | "static" | "shared" | "field" | "function" | "const" | "final"
            | "nested" | "variant" | "associated" | "scoped"
            | "expect" | "class to implement" | "trait to implement"
            | "inherit(own)" | "inherit(classes)" | "inherit(objects)" | "inherit(traits)"
            | "inherit(own & classes)" | "inherit(own & objects)" | "inherit(own & traits)"
            | "inherit(classes & objects)" | "inherit(classes & traits)" | "inherit(objects & traits)"
            | "inherit(own & classes & objects)" | "inherit(own & classes & traits)"
            | "inherit(own & objects & traits)" | "inherit(classes & objects & traits)"
            | "inherit(own & classes & objects & traits)"
    ): boolean
    public function on(self, ...: "objects" | "classes" | "traits"): boolean
    public function __tostring(self): string
end
)CLASS_SRC";

// Luwu class reflection (rfcs/classes): the class library with `class.member`. Its closing brace is
// kBuiltinDefinitionClassTraitsEnd, like the library without reflection.
static const char* kBuiltinDefinitionClassReflectionSrc = R"CLASS_SRC(
declare class: {
    isinstance: @checked (o: unknown, c: class) -> boolean,
    implements: @checked (o: unknown, t: trait) -> boolean,
    of: @checked (o: unknown) -> class?,
    name: @checked (o: class | object | trait) -> string,
    member: @checked (o: class | object | trait, name: string) -> Member<unknown>,
    fields: @checked (o: class | object, include_private: boolean?) -> { Member<unknown> },
    members: @checked (o: class | object | trait, include_private: boolean?) -> { Member<unknown> },
    traits: @checked (o: class | object | trait) -> { trait },
    Member: class<Member>,
)CLASS_SRC";

// Luwu collections: the `collections` library's classes. The VM builds them in C++ (lcollectionslib.cpp); these are
// their public members, which the Conformance test `BuiltinClassDeclarationsMatchTheVm` checks against the VM's
// classes. The types are the library's exports, not globals (registerBuiltinGlobals).
static const char* kBuiltinDefinitionCollectionsSrc = R"BUILTIN_SRC(
class type OrderedMap<K, V>
    public function __init(self, ...: bundle.Bundle2<K, V> | {bundle.Bundle2<K, V>})
    public function get(self, key: K): V?
    public function set(self, key: K, value: V)
    public function has(self, key: K): boolean
    public function remove(self, key: K): V?
    public function insert(self, position: number, key: K, value: V)
    public function move(self, key: K, position: number)
    public function movebefore(self, key: K, other: K)
    public function moveafter(self, key: K, other: K)
    public function swap(self, a: K, b: K)
    public function sort(self, comesbefore: (K, K) -> boolean)
    public function index(self, key: K): number?
    public function at(self, position: number): (K?, V?)
    public function __len(self): number
    public function __iter(self): ((OrderedMap<K, V>, K?) -> (K?, V), OrderedMap<K, V>, nil)
end

class type Groups<T>
    public function __iter(self): ((Groups<T>, number?) -> (number?, ...T), Groups<T>, nil)
end

class type Vec<T>
    public const type: unknown
    public function __init(self, ...: T)
    public function push(self, value: T, ...: T)
    public function extend(self, items: Vec<T>)
    public function pop(self): T?
    public function front(self): T?
    public function back(self): T?
    public function at(self, position: number): T
    public function get(self, position: number): T?
    public function set(self, position: number, value: T)
    public function insert(self, position: number, value: T, ...: T)
    public function remove(self, first: number, last: number?): T
    public function clear(self)
    public function shrink(self)
    public function concat(self: Vec<string> | Vec<number>, separator: string?, first: number?, last: number?): string
    public function buffer(self: Vec<string> | Vec<number>, first: number?, last: number?): buffer
    public function sub(self, first: number, last: number?): Vec<T>
    public function find(self, value: T | Vec<T>, init: number?): number?
    public function drain(self, first: number?, last: number?): Vec<T>
    public function sort(self, comesbefore: ((T, T) -> boolean)?)
    public function groups(self, size: number, fill: boolean?): Groups<T>
    public function sum(self: Vec<number> | Vec<vector>, first: number?, last: number?): T
    public function min(self: Vec<number> | Vec<vector>, first: number?, last: number?): T
    public function max(self: Vec<number> | Vec<vector>, first: number?, last: number?): T
    public function count(self, value: T | Vec<T>, first: number?, last: number?): number
    public function contains(self, value: T | Vec<T>): boolean
    public function startswith(self, items: Vec<T>): boolean
    public function endswith(self, items: Vec<T>): boolean
    public function equals(self, items: Vec<T>): boolean
    public function fill(self, value: T, first: number?, last: number?)
    public function resize(self, size: number, fill: T?)
    public function clone(self): Vec<T>
    public function table(self): {T}
    public function unpack(self, first: number?, last: number?): ...T
    public function dedupe(self)
    public function swap(self, a: number, b: number)
    public function swapremove(self, position: number): T
    public function splice(self, items: Vec<T>, first: number, last: number?)
    public function absorb(self, items: {T} | Vec<T>, position: number?)
    public static function of<U>(type: unknown, ...: U): Vec<U>
    public static function presized<U>(size: number, initial: U?, type: unknown?): Vec<U>
    public static function from<U>(items: {U} | Vec<U> | VecDeque<U>, type: unknown?): Vec<U>
    public function __len(self): number
    public function __iter(self): ((Vec<T>, number?) -> (number?, T), Vec<T>, nil)
    public function __tostring(self): string
end

class type VecDeque<T>
    public const type: unknown
    public function __init(self, ...: T)
    public function pushfront(self, value: T, ...: T)
    public function pushback(self, value: T, ...: T)
    public function extend(self, items: VecDeque<T>)
    public function prepend(self, items: VecDeque<T>)
    public function popfront(self): T?
    public function popback(self): T?
    public function front(self): T?
    public function back(self): T?
    public function at(self, position: number): T
    public function get(self, position: number): T?
    public function set(self, position: number, value: T)
    public function clear(self)
    public function shrink(self)
    public function concat(self: VecDeque<string> | VecDeque<number>, separator: string?, first: number?, last: number?): string
    public function buffer(self: VecDeque<string> | VecDeque<number>, first: number?, last: number?): buffer
    public function sub(self, first: number, last: number?): VecDeque<T>
    public function find(self, value: T | VecDeque<T>, init: number?): number?
    public function insert(self, position: number, value: T, ...: T)
    public function remove(self, first: number, last: number?): T
    public function drain(self, first: number?, last: number?): VecDeque<T>
    public function sort(self, comesbefore: ((T, T) -> boolean)?)
    public function groups(self, size: number, fill: boolean?): Groups<T>
    public function sum(self: VecDeque<number> | VecDeque<vector>, first: number?, last: number?): T
    public function min(self: VecDeque<number> | VecDeque<vector>, first: number?, last: number?): T
    public function max(self: VecDeque<number> | VecDeque<vector>, first: number?, last: number?): T
    public function count(self, value: T | VecDeque<T>, first: number?, last: number?): number
    public function contains(self, value: T | VecDeque<T>): boolean
    public function startswith(self, items: VecDeque<T>): boolean
    public function endswith(self, items: VecDeque<T>): boolean
    public function equals(self, items: VecDeque<T>): boolean
    public function fill(self, value: T, first: number?, last: number?)
    public function resize(self, size: number, fill: T?)
    public function clone(self): VecDeque<T>
    public function table(self): {T}
    public function unpack(self, first: number?, last: number?): ...T
    public function dedupe(self)
    public function swap(self, a: number, b: number)
    public function swapremove(self, position: number): T
    public function splice(self, items: VecDeque<T>, first: number, last: number?)
    public function absorb(self, items: {T} | VecDeque<T>, position: number?)
    public static function of<U>(type: unknown, ...: U): VecDeque<U>
    public static function presized<U>(size: number, initial: U?, type: unknown?): VecDeque<U>
    public static function from<U>(items: {U} | Vec<U> | VecDeque<U>, type: unknown?): VecDeque<U>
    public function __len(self): number
    public function __iter(self): ((VecDeque<T>, number?) -> (number?, T), VecDeque<T>, nil)
    public function __tostring(self): string
end

declare collections: {
    OrderedMap: class<OrderedMap>,
    Vec: class<Vec>,
    VecDeque: class<VecDeque>,
}

declare extern type PrimitiveType with
end

declare types: {
    read boolean: PrimitiveType,
    read lightuserdata: PrimitiveType,
    read number: PrimitiveType,
    read vector: PrimitiveType,
    read string: PrimitiveType,
    read table: PrimitiveType,
    read ["function"]: PrimitiveType,
    read userdata: PrimitiveType,
    read thread: PrimitiveType,
    read buffer: PrimitiveType,
    read ["class"]: PrimitiveType,
}
)BUILTIN_SRC";

// Luwu try expressions: options and results, global classes the VM builds in C++ (lresultlib.cpp). These are their
// public members, which the Conformance test `BuiltinClassDeclarationsMatchTheVm` checks against the VM's classes.
// Capitalized names read as classes, and leave the common names `option`, `result`, `ok` and `err` to locals.
static const char* kBuiltinDefinitionResultSrc = R"BUILTIN_SRC(
-- addNoneVariant adds the primitive `None` as a variant. Its members come from makeNoneMetatable.
declare enum Option<T>
    expect function get(self): T | None
    expect function expect(self, message: string?): T

    class Some(public const value: T)
        public function get(self): T
        public function expect(self, message: string?): T
        public function __eq(self, other: Some<T>): boolean
        public function __tostring(self): string
    end
end

declare enum Result<T, E>
    expect function ok(self): T | None
    expect function err(self): E | None
    expect function expect(self, message: string?): T

    class Ok(public const value: T)
        public function ok(self): T
        public function expect(self, message: string?): T
        public function err(self): None
        public function __eq(self, other: Ok<T>): boolean
        public function __tostring(self): string
    end

    -- `module`, `line`, and `traceback` say where the error was raised. A `try` expression fills them in.
    class Err(
        public const error: E,
        public const module: string?,
        public const line: number?,
        public const traceback: string?
    )
        public function ok(self): None
        public function expect(self, message: string?): never
        -- Raises the error again with the module, line, and traceback of its first raise.
        public function raise(self): never

        public function err(self): E
        public function __eq(self, other: Err<E>): boolean
        public function __tostring(self): string
    end
end

-- Their types are global too (exportEnumVariants)
declare Some: class<Option.Some>
declare Ok: class<Result.Ok>
declare Err: class<Result.Err>

-- Luwu structured runtime errors: raises `Error.Unimplemented` at the caller. The declaration of `unreachable` is next to
-- the trait `Error` because it takes one.
declare function todo(reason: string?): never
)BUILTIN_SRC";

// Luwu structured runtime errors: the builtin error classes in the global `Error` (lresultlib.cpp), a definition file
// of its own whose types are `Error.NotIndexable` and the others. The Conformance test
// `BuiltinClassDeclarationsMatchTheVm` checks them against the VM's classes.
static const char* const kBuiltinDefinitionErrorSrc = R"BUILTIN_SRC(
declare trait Error
    -- Whose fault an error is
    associated enum Blame
        -- An expected failure, like a missing file. This is the default for most errors.
        class Failure end
        -- The caller's bug: it passed a wrong argument, or called the function too early
        class Misuse end
        -- A bug in the code that raises the error
        class Defect end
        -- Something outside the program asked it to stop, like Ctrl+C. An arm of a `try` only catches one by the name of its
        -- class, like `catch Error.Interrupt`.
        class Interrupt end
    end

    -- An error that no arm of a `try` can catch. An arm that takes one raises it again with `why` at the end of its message.
    -- A class that implements it writes `Error.Uncatchable("...")` after `implements`.
    associated trait Uncatchable(private const why: string) needs Error
    end

    -- Whose fault this error is. It's `Error.Blame.Failure` unless the class gives it another value.
    blame: Error.Blame
    @nodiscard function failure(self): Self
    @nodiscard function misuse(self): Self
    @nodiscard function defect(self): Self
    @nodiscard function interrupt(self): Self
    function raise(self, level: number?): never

    -- Where the error was first raised, or nil before that. Raising it again doesn't change either field. They're read as
    -- `err:Error.line` since a class that implements `Error` can also declare a `line`.
    scoped const module: string?
    scoped const line: number?

    -- What an error is about. Every field is optional.
    associated class Context<T = unknown>
        -- What failed, printed before the rest of the message. This is usually the name of a function, like "fs.size", but it
        -- can be any text, like "DiskSize + DiskSize". When it's nil, `error` sets it to the name of the function that failed.
        public operation: string?
        -- The part of the operation that was wrong, usually an argument: a name, a position, or both as `.(name, position)`
        public subject: (bundle.Bundle2<string, number> | string | number)?
        -- What `subject` is. The message puts it in front of the subject: "field 'port'". When it's nil, a misuse calls a
        -- single name or a position an argument, and a name with dots, like "config.port", a field.
        public kind: ("argument" | "field" | "value")?
        -- The value that caused the error. The constructor takes the plain value and wraps it in `Some`.
        public value: Option<T>
        -- Text printed after the value, like "bytes"
        public label: string?
        public function __init(self, fields: {
            read operation: string?,
            read subject: (bundle.Bundle2<string, number> | string | number)?,
            read kind: ("argument" | "field" | "value")?,
            read value: T?,
            read label: string?,
        }?)
    end

    variant class Runtime(public const kind: "library", public const message: string)
        public const context: Error.Context<unknown>?
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, kind: "library", message: string): Error.Runtime
    end

    variant class NotIndexable(public const name: string?, public const kind: ("local" | "global" | "field" | "upvalue" | "method" | "result")?, public const indexed: unknown, public const index: unknown)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.NotIndexable
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, name: string?, kind: ("local" | "global" | "field" | "upvalue" | "method" | "result")?, indexed: unknown, index: unknown): Error.NotIndexable
    end

    variant class InvalidKey(public const indexed: unknown, public const key: unknown)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.InvalidKey
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, indexed: unknown, key: unknown): Error.InvalidKey
    end

    variant class NotCallable(public const name: string?, public const kind: ("local" | "global" | "field" | "upvalue" | "method" | "result")?, public const called: unknown)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.NotCallable
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, name: string?, kind: ("local" | "global" | "field" | "upvalue" | "method" | "result")?, called: unknown): Error.NotCallable
    end

    variant class InvalidOperation(public const operator: string, public const left: unknown, public const right: unknown)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.InvalidOperation
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, operator: string, left: unknown, right: unknown): Error.InvalidOperation
    end

    variant class MissingMember(public const object: unknown, public const name: string)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.MissingMember
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, object: unknown, name: string): Error.MissingMember
    end

    variant class ReadOnly(public const target: unknown, public const name: string?)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.ReadOnly
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, target: unknown, name: string?): Error.ReadOnly
    end

    variant class DivisionByZero
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.DivisionByZero
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>): Error.DivisionByZero
    end

    variant class NotYieldable
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.NotYieldable
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>): Error.NotYieldable
    end

    variant class StackOverflow
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.StackOverflow
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>): Error.StackOverflow
    end

    variant class InvalidValue<T = unknown>(public const subject: bundle.Bundle2<string, number> | string | number, public const expected: string, public const got: T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.InvalidValue<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, expected: string, reason: string?): Error.InvalidValue<U>
    end

    variant class InvalidType<T = unknown>(public const subject: bundle.Bundle2<string, number> | string | number, public const expected: string, public const got: T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.InvalidType<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, expected: string, reason: string?): Error.InvalidType<U>
    end

    variant class AssertionFailed(public const err = unknown, public const reason = string?)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.AssertionFailed
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, err: unknown, reason: string?): Error.AssertionFailed
    end

    variant class Overflow<T, Info = nil>(public const value: T, public const info = Info, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Overflow<T, Info>
        public function __tostring(self): string
        public static function with<U, I>(context: Error.Context<U>, info: I?, reason: string?): Error.Overflow<U, I>
    end

    variant class Underflow<T, Info = nil>(public const value: T, public const info = Info, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Underflow<T, Info>
        public function __tostring(self): string
        public static function with<U, I>(context: Error.Context<U>, info: I?, reason: string?): Error.Underflow<U, I>
    end

    variant class CannotBeParsed<T = unknown>(public const text: T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.CannotBeParsed<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.CannotBeParsed<U>
    end

    variant class Fractional<T = number>(public const subject: bundle.Bundle2<string, number> | string | number, public const got: T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Fractional<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Fractional<U>
    end

    variant class NaN<T = number>(public const subject: bundle.Bundle2<string, number> | string | number, public const got: T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.NaN<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.NaN<U>
    end

    variant class Infinite<T = number>(public const subject: bundle.Bundle2<string, number> | string | number, public const got: T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Infinite<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Infinite<U>
    end

    variant class Negative<T = number>(public const subject: bundle.Bundle2<string, number> | string | number, public const got: T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Negative<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Negative<U>
    end

    variant class Positive<T = number>(public const subject: bundle.Bundle2<string, number> | string | number, public const got: T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Positive<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Positive<U>
    end

    variant class Unreachable(
        public const reason: string | Error,
        public const invariants = unknown
    ) implements Error.Uncatchable("Report it to the maintainer")
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.Unreachable
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string | Error, invariants: unknown): Error.Unreachable
    end

    variant class Unimplemented(public const reason = string?)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.Unimplemented
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Unimplemented
    end

    variant class Unsupported(public const reason = string?)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.Unsupported
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Unsupported
    end

    variant class NotFound<T = unknown>(public const subject = T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.NotFound<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.NotFound<U>
    end

    variant class AlreadyExists<T = unknown>(public const subject = T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.AlreadyExists<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.AlreadyExists<U>
    end

    variant class PermissionDenied<T = unknown>(public const subject = T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.PermissionDenied<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.PermissionDenied<U>
    end

    variant class OutOfRange<T>(public const value: T, public const min = T?, public const max = T?, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.OutOfRange<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, min: U?, max: U?, reason: string?): Error.OutOfRange<U>
    end

    variant class InvalidState(public const reason = string?)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.InvalidState
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.InvalidState
    end

    variant class TimedOut(public const reason = string?)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.TimedOut
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.TimedOut
    end

    -- Raised when something that was connected goes away while it's in use, like a socket, a child process, or a player.
    variant class Disconnected<T = unknown>(public const subject = T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Disconnected<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Disconnected<U>
    end

    -- Raised when something has no room for more, like an inventory, a queue, or a disk.
    variant class Full<T = unknown>(public const subject = T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Full<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Full<U>
    end

    -- Raised when something has run out, like a deck of cards or a shop's stock.
    variant class Empty<T = unknown>(public const subject = T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Empty<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Empty<U>
    end

    -- Raised when something can't be used right now but may work later, like a locked file or a server that limits requests.
    variant class Unavailable<T = unknown>(public const subject = T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Unavailable<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Unavailable<U>
    end

    -- Raised when something doesn't meet requirements that take more to check than its type or its value: a class without a function
    -- that a trait needs, or a function that has to give the same answer each time and doesn't.
    variant class ContractBroken<T = unknown>(public const subject = T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.ContractBroken<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.ContractBroken<U>
    end

    -- Raised to stop a program from outside, like when you press Ctrl+C in the REPL. `catch Error.Interrupt` and `pcall` catch
    -- it, and `catch err` doesn't.
    variant class Interrupt(public const reason = string?)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.Interrupt
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Interrupt
    end

end

-- Raises `Error.Unreachable` at the caller. The reason can be an error, and its blame doesn't change.
declare function unreachable(reason: string | Error, invariants: { [unknown]: unknown }?): never
)BUILTIN_SRC";


std::string getBuiltinDefinitionSource(bool classLibraryModule)
{
    std::string result = kBuiltinDefinitionBaseSrc;

    result += kBuiltinDefinitionBit32Src;
    result += kBuiltinDefinitionMathSrc;
    result += kBuiltinDefinitionOsSrc;
    result += kBuiltinDefinitionCoroutineSrc;

    std::string tableSrc = kBuiltinDefinitionTableSrc;
    if (!FFlag::LuwuTableDiscard)
    {
        std::string discardEntry = "    discard: <V>(t: {V}, value: V, count: number?) -> number,\n";
        size_t discardPos = tableSrc.find(discardEntry);
        if (discardPos != std::string::npos)
            tableSrc.erase(discardPos, discardEntry.size());
    }
    result += tableSrc;

    result += kBuiltinDefinitionUtf8Src;
    result += kBuiltinDefinitionBufferSrcCore;
    if (FFlag::LuauIntegerType2 && FFlag::LuauIntegerLibrary)
        result += kBuiltinDefinitionBufferSrcInteger;
    if (FFlag::LuwuBufferIsFrozen)
        result += kBuiltinDefinitionBufferSrcIsFrozen;
    result += kBuiltinDefinitionBufferSrcClose;

    result += kBuiltinDefinitionVectorSrc;
    if (FFlag::LuauIntegerType2 && FFlag::LuauIntegerLibrary)
    {
        result += kBuiltinDefinitionIntegerSrc;
    }

    bool classes = FFlag::LuwuClasses && FFlag::LuauAllowGlobalDeclarationToBeCalledClass;
    if (classes && !classReflectionEnabled())
    {
        // with traits, the library is a builtin module (getClassDefinitionSource)
        if (!classLibraryModule && FFlag::LuwuTraits)
            result += classTraitsEntries() + kBuiltinDefinitionClassTraitsEnd;
        else if (!classLibraryModule)
            result += kBuiltinDefinitionClassSrc;
    }

    if (resultLibraryEnabled())
        result += kBuiltinDefinitionResultSrc;

    // Luwu class reflection (rfcs/classes): `Member` holds an `Option`, so it and the class library come after it
    if (classes && classReflectionEnabled() && !classLibraryModule)
        result += std::string(kBuiltinDefinitionClassMemberSrc) + nestedDeclarationTypes() + kBuiltinDefinitionClassReflectionSrc +
                  nestedDeclarationEntries() + kBuiltinDefinitionClassTraitsEnd;

    // Luwu try expressions: it's declared after `Result`. `Ok` has the first result of the function, and nil when it returns nothing
    std::string debugSrc = kBuiltinDefinitionDebugSrc;
    if (resultLibraryEnabled())
        debugSrc.insert(
            debugSrc.rfind("}"),
            "    rescue: (<T, A...>(f: (A...) -> (T, ...unknown), A...) -> Result<T, unknown>)\n"
            "        & (<A...>(f: (A...) -> (), A...) -> Result<nil, unknown>),\n"
        );
    result += debugSrc;

    // Luwu try expressions: the results of the function when the first value is true, else the error and its traceback
    if (resultLibraryEnabled())
        result += "declare function rawpcall<A...>(f: (A...) -> ...unknown, ...: A...): (boolean, ...unknown)\n";

    return result;
}

// Luwu Serialization (rfcs/serialization.md): the `serialization` library (Serialization/src/Serialization.cpp). Its traits
// are native ones the library builds, and their types are the module's exports.
static const char* kBuiltinDefinitionSerializationSrc = R"BUILTIN_SRC(
export type JsonWrite = {
    --- One entry per line, indented four spaces
    pretty: boolean?,
    --- Objects' keys in byte order instead of the table's
    sorted: boolean?,
    --- Write what decoding needs to build every value back: classes' tags and `collections`' data structures as
    --- themselves. A class's `serialize` sees it too. Off by default.
    lossless: boolean?,
}

--- How a format writes a class's fields
export type FieldConfig = {
    --- Field names mapped to the keys written instead
    rename: { [string]: string }?,
    --- Fields that aren't written
    skip: { string }?,
}

export type JsonRead = {
    --- The classes the decode builds from the maps they recognize, and the traits a container's element type can name
    classes: { read class | trait }?,
}

export type LuwonWrite = {
    --- false writes a table or object the value holds in several places in full in each place, instead of once as a const
    consts: boolean?,
    --- false writes classes and `collections`' data structures as the plain data they hold, for a reader that doesn't
    --- need them back. A class's `serialize` sees it too. On by default.
    lossless: boolean?,
}

export type LuwonRead = {
    --- The classes the decode builds from the calls that name their tags and from the maps they recognize, and the traits a
    --- container's element type can name
    classes: { read class | trait }?,
}

--- The comments on an item of a table: the lines right above it, and the comment after it on its last line. Each keeps the
--- delimiters its text wrote it with; a format writes one from another format, or one without delimiters, in its own syntax.
export type ItemComments = {
    above: { string },
    after: string?,
}

--- A call in Luwon text that no class was given for, which writes back as the same call
class type Tagged(public name: string, public args: { unknown })
    public function __tostring(self): string
end

trait type Codec
end

--- Nested text formats, whose engine walks the text inside out and hands a cursor to each class's `detect` and
--- `deserialize`
trait type TreeParser needs Codec
end

--- Nested text formats that keep comments. Decoding gives each table whose items have comments a metatable holding them,
--- and encoding writes them back, from any format that keeps them.
trait type Commented needs TreeParser
    --- The comments of `t[key]`, or nil when it has none
    inherit(traits) function comments(t: {}, key: string | number | boolean): ItemComments?
    --- Replaces the comments of `t[key]`. A text without `--`, `//` or a block comment's delimiters becomes a line comment.
    inherit(traits) function setcomments(t: {}, key: string | number | boolean, comments: { above: { string }?, after: string? })
end

--- A view of a decoded value, which the objects inside it are built in already. A `detect` or `deserialize` function
--- reads through it while its decode runs.
class type Cursor
    --- "map", "array", "string", "number", "boolean", "null" or "object"
    public function kind(self): string
    --- The current value as decoded
    public function value(self): unknown
    public function string(self): string
    public function number(self): number
    public function boolean(self): boolean
    --- The keys of the current map; inside the loop the current value is each key's value
    public function map(self): () -> string?
    --- The indices of the current array; inside the loop the current value is each item
    public function array(self): () -> number?
    --- The current value as an object of `cls`, built through its `deserialize` when it isn't one yet
    public function object(self, cls: class): unknown
    --- Raises `Error.CannotBeParsed` at the value being recognized
    public function fail(self, message: string): never
end

--- What a class's `serialize` writes its value with. Each call writes one value, which `map` or `array` and `close` hold
--- several of.
trait type Writer
    --- Any value: a plain value, a table, or an object through its class's `serialize`
    expect function value(self, value: unknown)
    --- Opens a map, whose entries `key` or `entry` write
    expect function map(self)
    --- Opens an array, whose items `value` writes
    expect function array(self)
    --- The next key of the open map
    expect function key(self, key: string | number)
    --- `key(key)` then `value(value)`
    expect function entry(self, key: string | number, value: unknown)
    --- Closes the innermost open map or array
    expect function close(self)
end

$JSON_FORMATS
--- Luwu's data notation: a static subset of Luwu, read without running it
trait type Luwon needs Commented
    --- A data file returning `value`, with the comments its tables carry. A table or object the value holds in several
    --- places is written once, as a const, and a table decoded from a file keeps its consts and declarations.
    own function encode(value: unknown, options: LuwonWrite?): string
    --- The value a data file returns. A call builds the class in `options.classes` whose tag it names, or a `Tagged`.
    --- Tables that have comments carry them.
    own function decode(text: string | buffer, options: LuwonRead?): unknown
    --- How an object is written. The default writes a call to its tag: its primary constructor's arguments, or a table of
    --- its fields, private ones included.
    scoped function serialize(self, options: LuwonWrite, out: Writer)
    --- How an object is built from the value `input` is at: a call's one argument, an array of its arguments, or a map
    scoped function deserialize(Self, options: LuwonRead?, input: Cursor): Self
    --- The object the text returns
    scoped function decode(Self, text: string | buffer, options: LuwonRead?): Self
    --- Whether the value `input` is at is one of the class's objects, for a map no call names
    scoped static function detect(input: Cursor): boolean
    --- How the default `serialize` writes the class's fields. Called once per class.
    scoped static function config(): FieldConfig
end

declare serialization: {
    Codec: trait<Codec>,
    TreeParser: trait<TreeParser>,
    Commented: trait<Commented>,
    Cursor: class<Cursor>,
    Json: trait<Json>,
    Jsonc: trait<Jsonc>,
    Luwon: trait<Luwon>,
    Tagged: class<Tagged>,
    Writer: trait<Writer>,
    array: <T>(t: { T }?) -> { T },
}
)BUILTIN_SRC";


// Luwu Serialization (rfcs/serialization.md): `Json` and `Jsonc`, which share a codec. $NAME is the trait, and $READS says
// what its decode reads.
static const char* kBuiltinDefinitionJsonFormatSrc = R"BUILTIN_SRC(
trait type $NAME needs $NEEDS
    --- The JSON text of `value`. An empty table is an object unless `serialization.array` marked it.
    own function encode(value: unknown, options: JsonWrite?): string
    --- $READS `null` is `None`, and an empty array remembers it's an array.
    own function decode(text: string | buffer, options: JsonRead?): unknown
    --- How an object is written. The default writes its fields, private ones included, as an object.
    scoped function serialize(self, options: JsonWrite, out: Writer)
    --- How an object is built from the value `input` is at. The default calls the primary constructor with the map's values.
    scoped function deserialize(Self, options: JsonRead?, input: Cursor): Self
    --- The object the text holds at its top
    scoped function decode(Self, text: string | buffer, options: JsonRead?): Self
    --- Whether the value `input` is at is one of the class's objects, for a class without a tag
    scoped static function detect(input: Cursor): boolean
    --- How the default `serialize` writes the class's fields. Called once per class.
    scoped static function config(): FieldConfig
end
)BUILTIN_SRC";

// `text` with each `$key` replaced by `value`
static std::string replaceAll(std::string text, const std::string& key, const std::string& value)
{
    for (size_t at = text.find(key); at != std::string::npos; at = text.find(key, at + value.size()))
        text.replace(at, key.size(), value);
    return text;
}

std::string getSerializationDefinitionSource()
{
    std::string json = replaceAll(replaceAll(kBuiltinDefinitionJsonFormatSrc, "$NAME", "Json"), "$READS", "The value JSON text holds. Comments and trailing commas are errors; `Jsonc` reads them.");
    json = replaceAll(json, "$NEEDS", "TreeParser");
    std::string jsonc = replaceAll(replaceAll(kBuiltinDefinitionJsonFormatSrc, "$NAME", "Jsonc"), "$READS", "The value JSONC text holds: JSON with comments and trailing commas. Tables that have comments carry them.");
    jsonc = replaceAll(jsonc, "$NEEDS", "Commented");
    return replaceAll(kBuiltinDefinitionSerializationSrc, "$JSON_FORMATS", json + jsonc);
}

bool serializationLibraryEnabled(SolverMode solver)
{
    // LuwuGenericNominals types `Self` in its traits' class methods
    bool flags = FFlag::LuwuClasses && FFlag::LuwuTraits && FFlag::LuwuGenericNominals && FFlag::LuwuDeclareStatements &&
                 FFlag::DebugLuwuSerialization;
    return flags && solver == SolverMode::New;
}

bool classReflectionEnabled()
{
    return FFlag::LuwuTraits && FFlag::DebugLuwuBundles && resultLibraryEnabled();
}

std::string getErrorDefinitionSource()
{
    // what an error is about can be `.(name, position)` only when the `bundle` library is there to name its type
    std::string source = kBuiltinDefinitionErrorSrc;
    if (!bundleLibraryEnabled())
    {
        const std::string bundleArgument = "bundle.Bundle2<string, number> | ";
        for (size_t at = source.find(bundleArgument); at != std::string::npos; at = source.find(bundleArgument, at))
            source.erase(at, bundleArgument.size());
    }
    return source;
}

// `Error` is a trait that declares its variants as nested classes, so the library needs traits and nested declarations
bool resultLibraryEnabled()
{
    return FFlag::LuwuClasses && FFlag::LuwuTraits && FFlag::LuwuGenericNominals && FFlag::LuwuNonePrimitive &&
           FFlag::LuwuDeclareStatements && FFlag::DebugLuwuTryExpressions && FFlag::DebugLuwuNestedDeclarations;
}

// Luwu bundles: the `bundle` library's functions, and its classes (lcollectionslib.cpp): one per size up to 6, then
// `BigBundle`, whose type pack holds the type of each position. The classes are types the library exports, for `.(A, B)`
// to name; code builds bundles with `.(...)` and `bundle.pack`. A bundle's values aren't fields: they're read by
// position, typed from the class's type arguments (prepareBundleTypes).
static const char* kBuiltinDefinitionBundleSrc = R"BUILTIN_SRC(
class type Bundle0
    public function sub(self, first: number?, last: number?): unknown
    public function with(self, position: number, value: unknown): unknown
    public function __eq(self, other: Bundle0): boolean
    public function __lt(self, other: Bundle0): boolean
    public function __le(self, other: Bundle0): boolean
    public function __len(self): number
    public function __iter(self): ((Bundle0, number?) -> (number?, never), Bundle0, nil)
    public function __tostring(self): string
end

class type Bundle1<A>
    public function sub(self, first: number?, last: number?): unknown
    public function with(self, position: number, value: unknown): unknown
    public function __eq(self, other: Bundle1<A>): boolean
    public function __lt(self, other: Bundle1<A>): boolean
    public function __le(self, other: Bundle1<A>): boolean
    public function __len(self): number
    public function __iter(self): ((Bundle1<A>, number?) -> (number?, A), Bundle1<A>, nil)
    public function __tostring(self): string
end

class type Bundle2<A, B>
    public function sub(self, first: number?, last: number?): unknown
    public function with(self, position: number, value: unknown): unknown
    public function __eq(self, other: Bundle2<A, B>): boolean
    public function __lt(self, other: Bundle2<A, B>): boolean
    public function __le(self, other: Bundle2<A, B>): boolean
    public function __len(self): number
    public function __iter(self): ((Bundle2<A, B>, number?) -> (number?, A | B), Bundle2<A, B>, nil)
    public function __tostring(self): string
end

class type Bundle3<A, B, C>
    public function sub(self, first: number?, last: number?): unknown
    public function with(self, position: number, value: unknown): unknown
    public function __eq(self, other: Bundle3<A, B, C>): boolean
    public function __lt(self, other: Bundle3<A, B, C>): boolean
    public function __le(self, other: Bundle3<A, B, C>): boolean
    public function __len(self): number
    public function __iter(self): ((Bundle3<A, B, C>, number?) -> (number?, A | B | C), Bundle3<A, B, C>, nil)
    public function __tostring(self): string
end

class type Bundle4<A, B, C, D>
    public function sub(self, first: number?, last: number?): unknown
    public function with(self, position: number, value: unknown): unknown
    public function __eq(self, other: Bundle4<A, B, C, D>): boolean
    public function __lt(self, other: Bundle4<A, B, C, D>): boolean
    public function __le(self, other: Bundle4<A, B, C, D>): boolean
    public function __len(self): number
    public function __iter(self): ((Bundle4<A, B, C, D>, number?) -> (number?, A | B | C | D), Bundle4<A, B, C, D>, nil)
    public function __tostring(self): string
end

class type Bundle5<A, B, C, D, E>
    public function sub(self, first: number?, last: number?): unknown
    public function with(self, position: number, value: unknown): unknown
    public function __eq(self, other: Bundle5<A, B, C, D, E>): boolean
    public function __lt(self, other: Bundle5<A, B, C, D, E>): boolean
    public function __le(self, other: Bundle5<A, B, C, D, E>): boolean
    public function __len(self): number
    public function __iter(self): ((Bundle5<A, B, C, D, E>, number?) -> (number?, A | B | C | D | E), Bundle5<A, B, C, D, E>, nil)
    public function __tostring(self): string
end

class type Bundle6<A, B, C, D, E, F>
    public function sub(self, first: number?, last: number?): unknown
    public function with(self, position: number, value: unknown): unknown
    public function __eq(self, other: Bundle6<A, B, C, D, E, F>): boolean
    public function __lt(self, other: Bundle6<A, B, C, D, E, F>): boolean
    public function __le(self, other: Bundle6<A, B, C, D, E, F>): boolean
    public function __len(self): number
    public function __iter(self): ((Bundle6<A, B, C, D, E, F>, number?) -> (number?, A | B | C | D | E | F), Bundle6<A, B, C, D, E, F>, nil)
    public function __tostring(self): string
end

class type BigBundle<T...>
    public function sub(self, first: number?, last: number?): unknown
    public function with(self, position: number, value: unknown): unknown
    public function __eq(self, other: BigBundle<T...>): boolean
    public function __lt(self, other: BigBundle<T...>): boolean
    public function __le(self, other: BigBundle<T...>): boolean
    public function __len(self): number
    public function __iter(self): ((BigBundle<T...>, number?) -> (number?, unknown), BigBundle<T...>, nil)
    public function __tostring(self): string
end

declare bundle: {
    pack: (...unknown) -> unknown,
    unpack: (b: unknown, first: number?, last: number?) -> ...unknown,
    concat: (...unknown) -> unknown,
    sub: (b: unknown, first: number?, last: number?) -> unknown,
    with: (b: unknown, position: number, value: unknown) -> unknown,
}
)BUILTIN_SRC";

std::string getBundleDefinitionSource()
{
    return kBuiltinDefinitionBundleSrc;
}

// Luwu builtin classes: the flags each gated builtin turns on with
using BuiltinGate = std::initializer_list<const FValue<bool>*>;
static const BuiltinGate kCollectionsGate = {&FFlag::LuwuClasses, &FFlag::LuwuTraits, &FFlag::DebugLuwuBuiltinClasses, &FFlag::LuwuDeclareStatements};
static const BuiltinGate kBundleGate = {&FFlag::LuwuClasses, &FFlag::DebugLuwuBundles, &FFlag::LuwuDeclareStatements};

static bool allOn(BuiltinGate gate)
{
    return std::all_of(gate.begin(), gate.end(), [](const FValue<bool>* flag) { return flag->value; });
}

static void appendOff(std::vector<const char*>& off, BuiltinGate gate)
{
    for (const FValue<bool>* flag : gate)
    {
        bool listed = std::find(off.begin(), off.end(), flag->name) != off.end();
        if (!flag->value && !listed)
            off.push_back(flag->name);
    }
}

std::vector<const char*> disabledBuiltinFlags(std::string_view name)
{
    std::vector<const char*> off;
    if (name == "collections")
        appendOff(off, kCollectionsGate);
    else if (name == "bundle")
        appendOff(off, kBundleGate);
    return off;
}

bool collectionsLibraryEnabled()
{
    return allOn(kCollectionsGate);
}

bool bundleLibraryEnabled()
{
    return allOn(kBundleGate);
}

bool classLibraryIsModule(SolverMode solver)
{
    bool flags = FFlag::LuwuClasses && FFlag::LuauAllowGlobalDeclarationToBeCalledClass && FFlag::LuwuTraits && FFlag::LuwuDeclareStatements;
    return flags && solver == SolverMode::New;
}

std::string getClassDefinitionSource()
{
    std::string source = kBuiltinDefinitionOpaqueSrc;
    if (classReflectionEnabled())
        source += std::string(kBuiltinDefinitionClassMemberSrc) + nestedDeclarationTypes() + kBuiltinDefinitionClassReflectionSrc + nestedDeclarationEntries();
    else
        source += classTraitsEntries();

    return source + "    Opaque: trait<Opaque>,\n" + kBuiltinDefinitionClassTraitsEnd;
}

std::string getCollectionsDefinitionSource()
{
    // `OrderedMap(.(k, v), ...)` takes bundles only when the `bundle` library is there to name their type
    std::string source = kBuiltinDefinitionCollectionsSrc;
    if (!bundleLibraryEnabled())
    {
        const std::string bundleInit = "public function __init(self, ...: bundle.Bundle2<K, V> | {bundle.Bundle2<K, V>})";
        size_t at = source.find(bundleInit);
        LUAU_ASSERT(at != std::string::npos);
        source.replace(at, bundleInit.size(), "public function __init(self)");
    }

    // Luwu try expressions: with the result library, `v.type` is `none` until the first value and then `Some(type)`
    // (initstorage in lcollectionslib.cpp)
    if (resultLibraryEnabled())
    {
        const std::string typeMember = "public const type: unknown";
        for (size_t at = source.find(typeMember); at != std::string::npos; at = source.find(typeMember, at))
            source.replace(at, typeMember.size(), "public const type: Option<unknown>");
    }

    return source;
}

// TODO: split into separate tagged unions when the new solver can appropriately handle that.
static constexpr const char* kBuiltinDefinitionTypeMethodSrc = R"BUILTIN_SRC(

export type type = {
    tag: "nil" | "unknown" | "never" | "any" | "boolean" | "number" | "integer" | "string" | "buffer" | "thread" |
         "singleton" | "negation" | "union" | "intersection" | "table" | "function" | "extern" | "generic",

    is: (self: type, arg: string) -> boolean,
    issubtypeof: (self: type, arg: type) -> boolean,

    -- for singleton type
    value: (self: type) -> (string | boolean | nil),

    -- for negation type
    inner: (self: type) -> type,

    -- for union and intersection types
    components: (self: type) -> {type},

    -- for table type
    setproperty: (self: type, key: type, value: type?) -> (),
    setreadproperty: (self: type, key: type, value: type?) -> (),
    setwriteproperty: (self: type, key: type, value: type?) -> (),
    readproperty: (self: type, key: type) -> type?,
    writeproperty: (self: type, key: type) -> type?,
    properties: (self: type) -> { [type]: { read: type?, write: type? } },
    setindexer: (self: type, index: type, result: type) -> (),
    setreadindexer: (self: type, index: type, result: type) -> (),
    setwriteindexer: (self: type, index: type, result: type) -> (),
    indexer: (self: type) -> { index: type, readresult: type, writeresult: type }?,
    readindexer: (self: type) -> { index: type, result: type }?,
    writeindexer: (self: type) -> { index: type, result: type }?,
    setmetatable: (self: type, arg: type) -> (),
    metatable: (self: type) -> type?,

    -- for function type
    setparameters: (self: type, head: {type}?, tail: type?) -> (),
    parameters: (self: type) -> { head: {type}?, tail: type? },
    setreturns: (self: type, head: {type}?, tail: type? ) -> (),
    returns: (self: type) -> { head: {type}?, tail: type? },
    setgenerics: (self: type, {type}?) -> (),
    generics: (self: type) -> {type},

    -- for class type
    -- 'properties', 'metatable', 'indexer', 'readindexer' and 'writeindexer' are shared with table type
    readparent: (self: type) -> type?,
    writeparent: (self: type) -> type?,

    -- for generic type
    name: (self: type) -> string?,
    ispack: (self: type) -> boolean,
}

)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionTypeMethodSrc_NOINTEGER = R"BUILTIN_SRC(

export type type = {
    tag: "nil" | "unknown" | "never" | "any" | "boolean" | "number" | "string" | "buffer" | "thread" |
         "singleton" | "negation" | "union" | "intersection" | "table" | "function" | "extern" | "generic",

    is: (self: type, arg: string) -> boolean,
    issubtypeof: (self: type, arg: type) -> boolean,

    -- for singleton type
    value: (self: type) -> (string | boolean | nil),

    -- for negation type
    inner: (self: type) -> type,

    -- for union and intersection types
    components: (self: type) -> {type},

    -- for table type
    setproperty: (self: type, key: type, value: type?) -> (),
    setreadproperty: (self: type, key: type, value: type?) -> (),
    setwriteproperty: (self: type, key: type, value: type?) -> (),
    readproperty: (self: type, key: type) -> type?,
    writeproperty: (self: type, key: type) -> type?,
    properties: (self: type) -> { [type]: { read: type?, write: type? } },
    setindexer: (self: type, index: type, result: type) -> (),
    setreadindexer: (self: type, index: type, result: type) -> (),
    setwriteindexer: (self: type, index: type, result: type) -> (),
    indexer: (self: type) -> { index: type, readresult: type, writeresult: type }?,
    readindexer: (self: type) -> { index: type, result: type }?,
    writeindexer: (self: type) -> { index: type, result: type }?,
    setmetatable: (self: type, arg: type) -> (),
    metatable: (self: type) -> type?,

    -- for function type
    setparameters: (self: type, head: {type}?, tail: type?) -> (),
    parameters: (self: type) -> { head: {type}?, tail: type? },
    setreturns: (self: type, head: {type}?, tail: type? ) -> (),
    returns: (self: type) -> { head: {type}?, tail: type? },
    setgenerics: (self: type, {type}?) -> (),
    generics: (self: type) -> {type},

    -- for class type
    -- 'properties', 'metatable', 'indexer', 'readindexer' and 'writeindexer' are shared with table type
    readparent: (self: type) -> type?,
    writeparent: (self: type) -> type?,

    -- for generic type
    name: (self: type) -> string?,
    ispack: (self: type) -> boolean,
}

)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionTypesLibSrc = R"BUILTIN_SRC(

declare types: {
    unknown: type,
    never: type,
    any: type,
    boolean: type,
    number: type,
    string: type,
    thread: type,
    buffer: type,
    none: type,
    integer: type,

    singleton: @checked (arg: string | boolean | nil) -> type,
    optional: @checked (arg: type) -> type,
    generic: @checked (name: string, ispack: boolean?) -> type,
    negationof: @checked (arg: type) -> type,
    unionof: @checked (...type) -> type,
    intersectionof: @checked (...type) -> type,
    raises: @checked (fn: type) -> type,
    newtable: @checked (props: {[type]: type} | {[type]: { read: type?, write: type? } }?, indexer: { index: type, readresult: type, writeresult: type }?, metatable: type?) -> type,
    newfunction: @checked (parameters: { head: {type}?, tail: type? }?, returns: { head: {type}?, tail: type? }?, generics: {type}?) -> type,
    copy: @checked (arg: type) -> type,
}
)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionTypesLibSrc_NOINTEGER = R"BUILTIN_SRC(

declare types: {
    unknown: type,
    never: type,
    any: type,
    boolean: type,
    number: type,
    string: type,
    thread: type,
    buffer: type,
    none: type,

    singleton: @checked (arg: string | boolean | nil) -> type,
    optional: @checked (arg: type) -> type,
    generic: @checked (name: string, ispack: boolean?) -> type,
    negationof: @checked (arg: type) -> type,
    unionof: @checked (...type) -> type,
    intersectionof: @checked (...type) -> type,
    raises: @checked (fn: type) -> type,
    newtable: @checked (props: {[type]: type} | {[type]: { read: type?, write: type? } }?, indexer: { index: type, readresult: type, writeresult: type }?, metatable: type?) -> type,
    newfunction: @checked (parameters: { head: {type}?, tail: type? }?, returns: { head: {type}?, tail: type? }?, generics: {type}?) -> type,
    copy: @checked (arg: type) -> type,
}
)BUILTIN_SRC";

std::string getTypeFunctionDefinitionSource()
{
    std::string result;

    if (FFlag::LuauIntegerType2)
        result += kBuiltinDefinitionTypeMethodSrc;
    else
        result += kBuiltinDefinitionTypeMethodSrc_NOINTEGER;

    if (FFlag::LuauIntegerType2)
        result += kBuiltinDefinitionTypesLibSrc;
    else
        result += kBuiltinDefinitionTypesLibSrc_NOINTEGER;

    return result;
}

} // namespace Luau
