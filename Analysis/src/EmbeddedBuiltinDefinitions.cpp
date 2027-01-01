// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/BuiltinDefinitions.h"
#include "Luau/LuwuFlags.h"

#include <algorithm>

LUAU_FASTFLAG(DebugLuwuIntegers)
LUAU_FASTFLAG(LuauIntegerType2)
LUAU_FASTFLAG(LuauAllowGlobalDeclarationToBeCalledClass)
LUAU_FASTFLAG(DebugLuwuUnicodeText)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(LuwuBufferIsFrozen)
LUAU_FASTFLAG(DebugLuwuBufferBatched)
LUAU_FASTFLAG(LuwuTableDiscard)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
LUAU_FASTFLAG(DebugLuwuAstLibrary)
LUAU_FASTFLAG(DebugLuwuBundles)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(LuwuNonePrimitive)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(DebugLuwuSerialization)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(DebugLuwuBufferComparison)
LUAU_FASTFLAG(DebugLuwuRuntimeAnalysis)
LUAU_FASTFLAG(DebugLuwuFFlagsReflection)
LUAU_FASTFLAG(LuwuMathExtensions)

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

static constexpr const char* kBuiltinDefinitionMathSrcCore = R"BUILTIN_SRC(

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
)BUILTIN_SRC";

// Luwu Math Extensions (rfcs/math-extensions.md)
static constexpr const char* kBuiltinDefinitionMathSrcExtensions = R"BUILTIN_SRC(
    inf: number,
    epsilon: number,
    exactlimit: number,
    isclose: @checked (a: number, b: number, rel: number?, abs: number?) -> boolean,
    ulp: @checked (x: number) -> number,
)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionMathSrcClose = R"BUILTIN_SRC(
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
    close: @checked (co: thread) -> (boolean, any),
    finally: (co: thread, callback: (status: "finished" | "error" | "cancelled", ...any) -> ()) -> ()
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

static constexpr const char* kBuiltinDefinitionUtf8SrcCore = R"BUILTIN_SRC(

declare utf8: {
    char: @checked (...number) -> string,
    charpattern: string,
    codes: @checked (str: string) -> ((string, number) -> (number, number), string, number),
    codepoint: @checked (str: string, i: number?, j: number?) -> ...number,
    len: @checked (s: string, i: number?, j: number?) -> (number?, number?),
    offset: @checked (s: string, n: number?, i: number?) -> number,
)BUILTIN_SRC";

// Luwu Unicode text handling: grapheme clusters, normalization and codepoint slicing.
static constexpr const char* kBuiltinDefinitionUtf8SrcUnicode = R"BUILTIN_SRC(
    graphemes: @checked (s: string) -> () -> (number, string),
    normalize: @checked (s: string, form: ("nfc" | "nfd" | "nfkc" | "nfkd")?) -> string,
    sub: @checked (s: string, i: number, j: number?) -> string,
    reverse: @checked (s: string) -> string,
    unicodeversion: string,
)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionUtf8SrcClose = R"BUILTIN_SRC(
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



static constexpr const char* kBuiltinDefinitionBufferSrcIsFrozen = R"BUILTIN_SRC(
    isfrozen: @checked (b: buffer) -> boolean,
)BUILTIN_SRC";

// Luwu Batched Buffer Read/Write (rfcs/buffer-batched.md): `unpack*` returns `...number`, `pack*` takes the batch as
// trailing `...number` arguments. The declared open pack is what a variable batch size gets; when the size is a
// number literal, MagicUnpack (BuiltinDefinitions.cpp) narrows the return to exactly that many numbers.
static constexpr const char* kBuiltinDefinitionBufferSrcBatched = R"BUILTIN_SRC(
    unpacki8: @checked (b: buffer, offset: number, count: number) -> ...number,
    unpacku8: @checked (b: buffer, offset: number, count: number) -> ...number,
    unpacki16: @checked (b: buffer, offset: number, count: number) -> ...number,
    unpacku16: @checked (b: buffer, offset: number, count: number) -> ...number,
    unpacki32: @checked (b: buffer, offset: number, count: number) -> ...number,
    unpacku32: @checked (b: buffer, offset: number, count: number) -> ...number,
    unpackf32: @checked (b: buffer, offset: number, count: number) -> ...number,
    unpackf64: @checked (b: buffer, offset: number, count: number) -> ...number,
    packi8: @checked (b: buffer, offset: number, ...number) -> (),
    packu8: @checked (b: buffer, offset: number, ...number) -> (),
    packi16: @checked (b: buffer, offset: number, ...number) -> (),
    packu16: @checked (b: buffer, offset: number, ...number) -> (),
    packi32: @checked (b: buffer, offset: number, ...number) -> (),
    packu32: @checked (b: buffer, offset: number, ...number) -> (),
    packf32: @checked (b: buffer, offset: number, ...number) -> (),
    packf64: @checked (b: buffer, offset: number, ...number) -> (),
)BUILTIN_SRC";

// Luwu buffer.order buffer.equals (rfcs/buffer-comparison.md):
static constexpr const char* kBuiltinDefinitionBufferSrcComparison = R"BUILTIN_SRC(
    order: @checked (b1: buffer, b2: buffer, offset1: number?, offset2: number?, count: number?) -> "less" | "same" | "greater",
    equals: @checked (b1: buffer, b2: buffer, offset1: number?, offset2: number?, count: number?) -> boolean,
)BUILTIN_SRC";

// Luwu Integers (rfcs/integers.md): `mode` is an `integer.Mode`, which the `integer` library's own definitions declare
static constexpr const char* kBuiltinDefinitionBufferSrcIntegers = R"BUILTIN_SRC(
    readinteger: @checked (b: buffer, offset: number, mode: unknown) -> integer,
    writeinteger: @checked (b: buffer, offset: number, value: integer) -> (),
)BUILTIN_SRC";

static constexpr const char* kBuiltinDefinitionBufferSrcClose = R"BUILTIN_SRC(
}

)BUILTIN_SRC";

static const char* const kBuiltinDefinitionVectorSrcCore = R"BUILTIN_SRC(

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
)BUILTIN_SRC";

// Luwu Math Extensions (rfcs/math-extensions.md)
static const char* const kBuiltinDefinitionVectorSrcExtensions = R"BUILTIN_SRC(
    ulp: @checked (vec: vector) -> vector,
)BUILTIN_SRC";

static const char* const kBuiltinDefinitionVectorSrcClose = R"BUILTIN_SRC(
}

)BUILTIN_SRC";

// Luwu Integers (rfcs/integers.md): the `integer` library (lintegerlib.cpp), a definition file of its own (see
// registerBuiltinGlobals) whose types are `integer.Mode` and each mode's type, `integer.u8` for `integer<"u8">`. `Mode`'s
// parameter is the mode's name. Bare `integer.Mode` is any mode, since its parameter is covariant (isIntegerModeClass).
static const char* const kBuiltinDefinitionIntegerSrc = R"BUILTIN_SRC(
class type Mode<T = "int" | "i8" | "u8" | "i16" | "u16" | "i32" | "u32" | "i64" | "u64">
    public const min: integer<T>
    public const max: integer<T>
    public function __call(self, from: unknown): integer<T> ! Error.Overflow<unknown> | Error.Underflow<unknown> | Error.CannotBeParsed | Error.Fractional | Error.NaN
    public function __tostring(self): string
end

export type dynamic = integer<"int">
export type i8 = integer<"i8">
export type u8 = integer<"u8">
export type i16 = integer<"i16">
export type u16 = integer<"u16">
export type i32 = integer<"i32">
export type u32 = integer<"u32">
export type i64 = integer<"i64">
export type u64 = integer<"u64">

declare integer: {
    Mode: class<Mode>,
    dynamic: Mode<"int">,
    i8: Mode<"i8">,
    u8: Mode<"u8">,
    i16: Mode<"i16">,
    u16: Mode<"u16">,
    i32: Mode<"i32">,
    u32: Mode<"u32">,
    i64: Mode<"i64">,
    u64: Mode<"u64">,
    suffixes: unknown,

    cast: <T>(from: unknown, to: Mode<T>?) -> integer<T> ! Error.Overflow<unknown> | Error.Underflow<unknown> | Error.CannotBeParsed | Error.Fractional | Error.NaN,
    tonumber: @checked (i: integer) -> Result<number, number>,
    mode: <T>(i: integer<T>) -> Mode<T>,
    isbig: @checked (i: int) -> boolean,

    min: <T>(first: integer<T>, ...integer<T>) -> integer<T>,
    max: <T>(first: integer<T>, ...integer<T>) -> integer<T>,
    clamp: <T>(i: integer<T>, min: integer<T>, max: integer<T>) -> integer<T>,
    abs: <T>(i: integer<T>) -> integer<T> ! Error.Overflow<unknown>,
    signum: <T>(i: integer<T>) -> integer<T>,

    sadd: <T>(a: integer<T>, b: integer<T>) -> integer<T>,
    ssub: <T>(a: integer<T>, b: integer<T>) -> integer<T>,
    smul: <T>(a: integer<T>, b: integer<T>) -> integer<T>,
    cadd: <T>(a: integer<T>, b: integer<T>) -> integer<T> ! Error.Overflow<unknown> | Error.Underflow<unknown>,
    csub: <T>(a: integer<T>, b: integer<T>) -> integer<T> ! Error.Overflow<unknown> | Error.Underflow<unknown>,
    cmul: <T>(a: integer<T>, b: integer<T>) -> integer<T> ! Error.Overflow<unknown> | Error.Underflow<unknown>,
    cdiv: <T>(a: integer<T>, b: integer<T>) -> integer<T> ! Error.Overflow<unknown> | Error.DivisionByZero,

    pow: <T>(i: integer<T>, exp: integer) -> integer<T> ! Error.InvalidValue,
    spow: <T>(i: integer<T>, exp: integer) -> integer<T> ! Error.InvalidValue,
    cpow: <T>(i: integer<T>, exp: integer) -> integer<T> ! Error.Overflow<unknown> | Error.Underflow<unknown> | Error.InvalidValue,
    sqrt: <T>(i: integer<T>) -> integer<T> ! Error.InvalidValue,
    log2: <T>(i: integer<T>) -> integer<T> ! Error.InvalidValue,
    log10: <T>(i: integer<T>) -> integer<T> ! Error.InvalidValue,

    band: <T>(first: integer<T>, ...integer<T>) -> integer<T>,
    bor: <T>(first: integer<T>, ...integer<T>) -> integer<T>,
    bxor: <T>(first: integer<T>, ...integer<T>) -> integer<T>,
    bnot: <T>(i: integer<T>) -> integer<T>,

    lshift: <T>(i: integer<T>, by: integer) -> integer<T> ! Error.InvalidValue,
    rshift: <T>(i: integer<T>, by: integer) -> integer<T> ! Error.InvalidValue,
    lrotate: <T>(i: integer<T>, by: integer) -> integer<T> ! Error.InvalidValue,
    rrotate: <T>(i: integer<T>, by: integer) -> integer<T> ! Error.InvalidValue,

    countlz: <T>(i: integer<T>) -> integer<T> ! Error.InvalidValue,
    countrz: <T>(i: integer<T>) -> integer<T> ! Error.InvalidValue,
    popcount: <T>(i: integer<T>) -> integer<T> ! Error.InvalidValue,

    extract: <T>(i: integer<T>, field: integer, width: integer?) -> integer<T> ! Error.InvalidValue,
    replace: <T>(i: integer<T>, value: integer<T>, field: integer, width: integer?) -> integer<T> ! Error.InvalidValue,
    btest: <T>(first: integer<T>, ...integer<T>) -> boolean,
    bswap: <T>(i: integer<T>) -> integer<T>,
}
)BUILTIN_SRC";

static const char* kBuiltinDefinitionClassSrc = R"CLASS_SRC(
declare class: {
    isinstance: @checked (o: unknown, c: class) -> boolean,
    of: @checked (o: unknown) -> class?,
    name: @checked (o: class | object) -> string,
    fields: @checked (o: class | object) -> ({ [string]: unknown }, boolean),
)CLASS_SRC";

// Luwu: upstream Luau's name for `class.of`, for Luau modules with class compat (TypeChecker2 keeps each module to its
// own language's members)
static const char* kBuiltinDefinitionClassSrcClassof = R"CLASS_SRC(
    classof: @checked (o: unknown) -> class?,
)CLASS_SRC";

static const char* kBuiltinDefinitionClassSrcClose = R"CLASS_SRC(
}
)CLASS_SRC";

// Luwu Traits (rfcs/classes/traits.md): a trait's value is a `trait`. `class.isinstance` never matches one, so it
// doesn't take one either. The library's closing brace is separate, so that the builtin module (getClassDefinitionSource)
// can add `Opaque`.
static const char* kBuiltinDefinitionClassTraitsSrc = R"CLASS_SRC(
declare class: {
    implements: @checked (o: unknown, t: trait) -> boolean,
    of: @checked (o: unknown) -> class?,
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

    // Luwu Tags (rfcs/tags.md): a bodyless tag is declared in a class or trait too
    const std::string declared = FFlag::DebugLuwuTags ? "class | trait | tag" : "class | trait";
    std::string entries = "    parent: @checked (c: " + declared + ") -> (class | trait)?,\n" +
                          "    children: @checked (c: class | trait, private: boolean?) -> { " + declared + " },\n";
    if (classPathEnabled())
        entries += "    path: @checked (c: " + declared + ") -> Path,\n"
                   "    Path: class<Path>,\n";
    return entries;
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): `class.Path`, which `class.path` gives (lclasslib.cpp). The VM
// makes them, and its constructor is private. Empty without the feature.
static std::string nestedDeclarationTypes()
{
    if (!classPathEnabled())
        return "";

    // Luwu Tags (rfcs/tags.md): the last item is a tag when the path leads to one
    const std::string classes = FFlag::DebugLuwuTags ? "{ class | trait | tag }" : "{ class | trait }";
    return "\nclass type Path(\n    public const classes: " + classes + R"CLASS_SRC(,
    public const names: { string }
)
    public function __tostring(self): string
end
)CLASS_SRC";
}

// The `class` library's entries that take tags when the feature is on
static std::string classTagEntries()
{
    // Luwu Tags (rfcs/tags.md): a tag is named by its declaration
    const char* name = FFlag::DebugLuwuTags ? "    name: @checked (o: class | object | trait | tag) -> string,\n"
                                            : "    name: @checked (o: class | object | trait) -> string,\n";
    // Luwu Tags (rfcs/tags.md): `class.isinstance` checks for tags with and without a field
    const char* isinstance = FFlag::DebugLuwuTags ? "    isinstance: @checked (o: unknown, c: class | tag) -> boolean,\n"
                                                  : "    isinstance: @checked (o: unknown, c: class) -> boolean,\n";
    return std::string(isinstance) + name;
}

// The reflection library's functions that find and list the members and traits of a value, under the current flags
static std::string classListEntries()
{
    // Luwu Tags (rfcs/tags.md): a tag has the field it's declared with, the functions of its `with` body, and its traits
    const std::string reflected = FFlag::DebugLuwuTags ? "class | object | trait | tag" : "class | object | trait";
    return "    member: @checked (o: " + reflected + ", name: string) -> Member<unknown>,\n" +
           "    fields: @checked (o: " + reflected + ", private: boolean?) -> { Member<unknown> },\n" +
           "    members: @checked (o: " + reflected + ", private: boolean?) -> { Member<unknown> },\n" +
           "    traits: @checked (o: " + reflected + ") -> { trait },\n";
}

// The `class` library's entries with traits, without its closing brace
static std::string classTraitsEntries()
{
    return nestedDeclarationTypes() + kBuiltinDefinitionClassTraitsSrc + classTagEntries() + nestedDeclarationEntries();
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
    implements: @checked (o: unknown, t: trait) -> boolean,
    of: @checked (o: unknown) -> class?,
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
    public function tostring(self): string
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
    public function tostring(self): string
end

declare collections: {
    OrderedMap: class<OrderedMap>,
    Vec: class<Vec>,
    VecDeque: class<VecDeque>,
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

    -- `Some(value)` makes a tag, not an object (rfcs/tags.md)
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

    -- `Ok(value)` makes a tag, not an object (rfcs/tags.md)
    class Ok(public const value: T)
        public function ok(self): T
        public function expect(self, message: string?): T
        public function err(self): None
        public function __eq(self, other: Ok<T>): boolean
        public function __tostring(self): string
    end

    -- `Err(error)` makes an object. `module`, `line`, and `traceback` say where the error was raised. A `try` expression fills them in.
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
        -- Luwu ok operators: an `Err` isn't ok
        private const __ok: false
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
    public associated enum Blame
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
    public associated trait Uncatchable(private const why: string) needs Error
    end

    -- Whose fault this error is. It's `Error.Blame.Failure` unless the class gives it another value.
    public blame: Error.Blame
    -- Luwu ok operators: an error isn't ok
    private final __ok: false
    @nodiscard public function failure(self): Self
    @nodiscard public function misuse(self): Self
    @nodiscard public function defect(self): Self
    @nodiscard public function interrupt(self): Self
    public function raise(self, level: number?): never

    -- Where the error was first raised, or nil before that. Raising it again doesn't change either field. They're read as
    -- `err:Error.line` since a class that implements `Error` can also declare a `line`.
    public scoped const module: string?
    public scoped const line: number?

    -- What an error is about. Every field is optional.
    public associated class Context<T = unknown>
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

    public variant class Runtime(public const kind: "library", public const message: string)
        public const context: Error.Context<unknown>?
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, kind: "library", message: string): Error.Runtime
    end

    public variant class NotIndexable(public const name: string?, public const kind: ("local" | "global" | "field" | "upvalue" | "method" | "result")?, public const indexed: unknown, public const index: unknown)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.NotIndexable
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, name: string?, kind: ("local" | "global" | "field" | "upvalue" | "method" | "result")?, indexed: unknown, index: unknown): Error.NotIndexable
    end

    public variant class InvalidKey(public const indexed: unknown, public const key: unknown)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.InvalidKey
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, indexed: unknown, key: unknown): Error.InvalidKey
    end

    public variant class NotCallable(public const name: string?, public const kind: ("local" | "global" | "field" | "upvalue" | "method" | "result")?, public const called: unknown)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.NotCallable
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, name: string?, kind: ("local" | "global" | "field" | "upvalue" | "method" | "result")?, called: unknown): Error.NotCallable
    end

    public variant class InvalidOperation(public const operator: string, public const left: unknown, public const right: unknown)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.InvalidOperation
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, operator: string, left: unknown, right: unknown): Error.InvalidOperation
    end

    public variant class MissingMember(public const object: unknown, public const name: string)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.MissingMember
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, object: unknown, name: string): Error.MissingMember
    end

    public variant class ReadOnly(public const target: unknown, public const name: string?)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.ReadOnly
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, target: unknown, name: string?): Error.ReadOnly
    end

    public variant class DivisionByZero
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.DivisionByZero
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>): Error.DivisionByZero
    end

    public variant class NotYieldable
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.NotYieldable
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>): Error.NotYieldable
    end

    public variant class StackOverflow
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.StackOverflow
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>): Error.StackOverflow
    end

    public variant class InvalidValue<T = unknown>(public const subject: bundle.Bundle2<string, number> | string | number, public const expected: string, public const got: T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.InvalidValue<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, expected: string, reason: string?): Error.InvalidValue<U>
    end

    public variant class InvalidType<T = unknown>(public const subject: bundle.Bundle2<string, number> | string | number, public const expected: string, public const got: T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.InvalidType<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, expected: string, reason: string?): Error.InvalidType<U>
    end

    public variant class AssertionFailed(public const err = unknown, public const reason = string?)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.AssertionFailed
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, err: unknown, reason: string?): Error.AssertionFailed
    end

    public variant class Overflow<T, Info = nil>(public const value: T, public const info = Info, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Overflow<T, Info>
        public function __tostring(self): string
        public static function with<U, I>(context: Error.Context<U>, info: I?, reason: string?): Error.Overflow<U, I>
    end

    public variant class Underflow<T, Info = nil>(public const value: T, public const info = Info, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Underflow<T, Info>
        public function __tostring(self): string
        public static function with<U, I>(context: Error.Context<U>, info: I?, reason: string?): Error.Underflow<U, I>
    end

    public variant class CannotBeParsed<T = unknown>(public const text: T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.CannotBeParsed<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.CannotBeParsed<U>
    end

    public variant class Fractional<T = number>(public const subject: bundle.Bundle2<string, number> | string | number, public const got: T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Fractional<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Fractional<U>
    end

    public variant class NaN<T = number>(public const subject: bundle.Bundle2<string, number> | string | number, public const got: T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.NaN<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.NaN<U>
    end

    public variant class Infinite<T = number>(public const subject: bundle.Bundle2<string, number> | string | number, public const got: T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Infinite<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Infinite<U>
    end

    public variant class Negative<T = number>(public const subject: bundle.Bundle2<string, number> | string | number, public const got: T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Negative<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Negative<U>
    end

    public variant class Positive<T = number>(public const subject: bundle.Bundle2<string, number> | string | number, public const got: T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Positive<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Positive<U>
    end

    public variant class Unreachable(
        public const reason: string | Error,
        public const invariants = unknown
    ) implements Error.Uncatchable("Report it to the maintainer")
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.Unreachable
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string | Error, invariants: unknown): Error.Unreachable
    end

    public variant class Unimplemented(public const reason = string?)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.Unimplemented
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Unimplemented
    end

    public variant class Unsupported(public const reason = string?)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.Unsupported
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Unsupported
    end

    public variant class NotFound<T = unknown>(public const subject = T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.NotFound<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.NotFound<U>
    end

    public variant class AlreadyExists<T = unknown>(public const subject = T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.AlreadyExists<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.AlreadyExists<U>
    end

    public variant class PermissionDenied<T = unknown>(public const subject = T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.PermissionDenied<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.PermissionDenied<U>
    end

    public variant class OutOfRange<T>(public const value: T, public const min = T?, public const max = T?, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.OutOfRange<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, min: U?, max: U?, reason: string?): Error.OutOfRange<U>
    end

    public variant class InvalidState(public const reason = string?)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.InvalidState
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.InvalidState
    end

    public variant class TimedOut(public const reason = string?)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.TimedOut
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.TimedOut
    end

    -- Raised when something that was connected goes away while it's in use, like a socket, a child process, or a player.
    public variant class Disconnected<T = unknown>(public const subject = T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Disconnected<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Disconnected<U>
    end

    -- Raised when something has no room for more, like an inventory, a queue, or a disk.
    public variant class Full<T = unknown>(public const subject = T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Full<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Full<U>
    end

    -- Raised when something has run out, like a deck of cards or a shop's stock.
    public variant class Empty<T = unknown>(public const subject = T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Empty<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Empty<U>
    end

    -- Raised when something can't be used right now but may work later, like a locked file or a server that limits requests.
    public variant class Unavailable<T = unknown>(public const subject = T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.Unavailable<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Unavailable<U>
    end

    -- Raised when something doesn't meet requirements that take more to check than its type or its value: a class without a function
    -- that a trait needs, or a function that has to give the same answer each time and doesn't.
    public variant class ContractBroken<T = unknown>(public const subject = T, public const reason = string?)
        public const context: Error.Context<T>?
        @nodiscard public function message(self, text: string): Error.ContractBroken<T>
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.ContractBroken<U>
    end

    -- Raised to stop a program from outside, like when you press Ctrl+C in the REPL. `catch Error.Interrupt` and `pcall` catch
    -- it, and `catch err` doesn't.
    public variant class Interrupt(public const reason = string?)
        public const context: Error.Context<unknown>?
        @nodiscard public function message(self, text: string): Error.Interrupt
        public function __tostring(self): string
        public static function with<U>(context: Error.Context<U>, reason: string?): Error.Interrupt
    end

end

-- Raises `Error.Unreachable` at the caller. The reason can be an error, and its blame doesn't change.
declare function unreachable(reason: string | Error, invariants: { [unknown]: unknown }?): never
)BUILTIN_SRC";


// Luwu runtime types library: `types` at runtime, loaded as the library's own scope (getTypesLibraryDefinitionSource), so
// its types are `types.PrimitiveType` and the like instead of globals. Type functions get the other `types`
// (kBuiltinDefinitionTypesLibSrc).
static constexpr const char* kBuiltinDefinitionRuntimeTypesSrc = R"BUILTIN_SRC(

declare extern type PrimitiveType with
end

declare types: {
    read ["nil"]: PrimitiveType,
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

// Luwu runtime types library: the types of `types.register`, `types.analyze` and the queries, which a host with Analysis
// adds (luwu_analysis_extendtypes), named as `types.Diagnostic` and the like. Positions are one-based.
static constexpr const char* kBuiltinDefinitionRuntimeAnalysisSrc = R"BUILTIN_SRC(

export type Note = {
    module: string,
    message: string,
    line: number,
    column: number,
    endline: number,
    endcolumn: number,
}

export type SyntaxError = {
    kind: "SyntaxError",
    module: string,
    message: string,
    line: number,
    column: number,
    endline: number,
    endcolumn: number,
    notes: { Note },
}

export type TypeError = {
    kind: "TypeError",
    --- "TypeError", "RequireError", "ReadError", "ConfigError", "TimeLimit", "InternalCompilerError" and the like
    code: string,
    module: string,
    message: string,
    line: number,
    column: number,
    endline: number,
    endcolumn: number,
    notes: { Note },
}

export type Lint = {
    kind: "Lint",
    --- The lint's name ("LocalUnused")
    name: string,
    severity: "warning" | "error",
    module: string,
    message: string,
    line: number,
    column: number,
    endline: number,
    endcolumn: number,
    notes: { Note },
}

export type Diagnostic = SyntaxError | TypeError | Lint

--- A module to register: its module path has no extension, and `language` defaults to "luwu". A nil `src` removes it.
export type Module = {
    kind: "Module",
    path: string,
    src: string?,
    language: ("luwu" | "luau" | "lua")?,
}

--- A config to register at its directory's module path, then `.config` (`src/.config`). A nil `src` removes it.
export type Config = {
    kind: "Config",
    path: string,
    src: string?,
    schema: ".luaurc" | ".config.luau",
}

--- Definitions (`declare` statements) every module sees, shown under `@namespace`. `language` defaults to "luwu".
export type Definitions = {
    kind: "Definitions",
    namespace: string,
    src: string,
    language: ("luwu" | "luau" | "lua")?,
}

export type Registration = Module | Config | Definitions

export type AnalyzeOptions = {
    --- The longest one module's check may take, in seconds. The host's limit applies when it's shorter or this is left out.
    moduletimelimit: number?,
    --- Fast flags to check with, by name (`debug.fflags("all")` lists them). They're set only while the analysis runs.
    fflags: { [string]: boolean }?,
    --- The preset whose flags the analysis turns on, `"recommended"` when left out. Flags the runtime has on stay on.
    fflagpreset: ("fixes" | "recommended" | "new" | "workinprogress")?,
}

export type Completion = {
    label: string,
    kind: "property" | "binding" | "keyword" | "string" | "type" | "module" | "generatedfunction" | "requirepath" | "hotcomment",
    match: "anytype" | "expectedtype" | "expectedcall",
    deprecated: boolean,
    type: string?,
    inserttext: string?,
}
)BUILTIN_SRC";

// Adds `fields` to the table a `declare` statement's source declares, before its closing brace
static void addDeclaredFields(std::string& declaration, const char* fields)
{
    size_t end = declaration.rfind("}");
    LUAU_ASSERT(end != std::string::npos);
    declaration.insert(end, fields);
}

// The fields of `types` that luwu_analysis_extendtypes adds
static constexpr const char* kBuiltinDefinitionRuntimeAnalysisFields = R"BUILTIN_SRC(    register: (records: { Registration }) -> { string }?,
    analyze: (path: string, options: AnalyzeOptions?) -> (boolean, { Diagnostic }?),
    at: (path: string, line: number, column: number) -> string?,
    completions: (path: string, line: number, column: number) -> { Completion },
    modules: () -> { string },
)BUILTIN_SRC";

std::string getBuiltinDefinitionSource(bool classLibraryModule)
{
    std::string result = kBuiltinDefinitionBaseSrc;

    result += kBuiltinDefinitionBit32Src;
    result += kBuiltinDefinitionMathSrcCore;
    if (FFlag::LuwuMathExtensions)
        result += kBuiltinDefinitionMathSrcExtensions;
    result += kBuiltinDefinitionMathSrcClose;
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

    result += kBuiltinDefinitionUtf8SrcCore;
    if (FFlag::DebugLuwuUnicodeText)
        result += kBuiltinDefinitionUtf8SrcUnicode;
    result += kBuiltinDefinitionUtf8SrcClose;
    result += kBuiltinDefinitionBufferSrcCore;
    if (FFlag::LuwuBufferIsFrozen)
        result += kBuiltinDefinitionBufferSrcIsFrozen;
    if (FFlag::DebugLuwuBufferBatched)
        result += kBuiltinDefinitionBufferSrcBatched;
    if (FFlag::DebugLuwuBufferComparison)
        result += kBuiltinDefinitionBufferSrcComparison;
    if (integerLibraryEnabled())
        result += kBuiltinDefinitionBufferSrcIntegers;
    result += kBuiltinDefinitionBufferSrcClose;

    result += kBuiltinDefinitionVectorSrcCore;
    if (FFlag::LuwuMathExtensions)
        result += kBuiltinDefinitionVectorSrcExtensions;
    result += kBuiltinDefinitionVectorSrcClose;


    bool classes = FFlag::LuwuClasses && FFlag::LuauAllowGlobalDeclarationToBeCalledClass;
    if (classes && !classReflectionEnabled())
    {
        if (!classLibraryModule)
        {
            result += FFlag::LuwuTraits ? classTraitsEntries() : std::string(kBuiltinDefinitionClassSrc);
            if (luauClassCompat())
                result += kBuiltinDefinitionClassSrcClassof;
            result += kBuiltinDefinitionClassSrcClose;
        }
    }

    if (resultLibraryEnabled())
        result += kBuiltinDefinitionResultSrc;

    // Luwu class reflection (rfcs/classes): `Member` holds an `Option`, so it and the class library come after it
    if (classes && classReflectionEnabled() && !classLibraryModule)
    {
        result += std::string(kBuiltinDefinitionClassMemberSrc) + nestedDeclarationTypes() + kBuiltinDefinitionClassReflectionSrc +
                  classTagEntries() + classListEntries() + nestedDeclarationEntries();
        if (luauClassCompat())
            result += kBuiltinDefinitionClassSrcClassof;
        result += kBuiltinDefinitionClassTraitsEnd;
    }

    // Luwu try expressions: it's declared after `Result`. `Ok` has the first result of the function, and nil when it returns nothing
    std::string debugSrc = kBuiltinDefinitionDebugSrc;
    // Luwu: the fast flags, which `types.analyze`'s `fflags` option takes
    if (FFlag::DebugLuwuFFlagsReflection)
        addDeclaredFields(debugSrc, "    fflags: (which: (\"all\" | \"enabled\" | \"disabled\")?) -> { string },\n");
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

std::string getTypesLibraryDefinitionSource()
{
    std::string result;
    std::string runtimeTypes = kBuiltinDefinitionRuntimeTypesSrc;
    if (FFlag::DebugLuwuRuntimeAnalysis)
    {
        result += kBuiltinDefinitionRuntimeAnalysisSrc;
        addDeclaredFields(runtimeTypes, kBuiltinDefinitionRuntimeAnalysisFields);
    }
    return result + runtimeTypes;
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
    return FFlag::LuwuTraits && resultLibraryEnabled();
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

std::string getIntegerDefinitionSource()
{
    // `integer.tonumber` gives a `Result` and the error hints name `Error` variants, which only the try expressions'
    // result library declares
    std::string source = kBuiltinDefinitionIntegerSrc;
    if (resultLibraryEnabled())
        return source;

    const std::string result = "Result<number, number>";
    size_t at = source.find(result);
    LUAU_ASSERT(at != std::string::npos);
    source.replace(at, result.size(), "unknown");

    // a hint runs to the end of its line, or to the `,` ending a table field
    const std::string hint = " ! Error.";
    for (size_t start = source.find(hint); start != std::string::npos; start = source.find(hint, start))
    {
        size_t end = source.find('\n', start);
        LUAU_ASSERT(end != std::string::npos);
        if (source[end - 1] == ',')
            end--;
        source.erase(start, end - start);
    }
    return source;
}

std::string getErrorDefinitionSource()
{
    // what an error is about can be `.(name, position)` only when the `bundle` library is there to name its type
    std::string source = kBuiltinDefinitionErrorSrc;
    // Luwu Tags (rfcs/tags.md): each blame is a tag, or a class without tags
    if (FFlag::DebugLuwuTags)
    {
        for (const char* blame : {"Failure", "Misuse", "Defect"})
        {
            const std::string declared = std::string("class ") + blame + " end";
            source.replace(source.find(declared), declared.size(), std::string("tag ") + blame);
        }
    }
    if (!bundleLibraryEnabled())
    {
        const std::string bundleArgument = "bundle.Bundle2<string, number> | ";
        for (size_t at = source.find(bundleArgument); at != std::string::npos; at = source.find(bundleArgument, at))
            source.erase(at, bundleArgument.size());
    }
    return source;
}

std::string getBundleDefinitionSource()
{
    return kBuiltinDefinitionBundleSrc;
}

// Luwu builtin classes: the flags each gated builtin turns on with
using BuiltinGate = std::initializer_list<const FValue<bool>*>;
static const BuiltinGate kCollectionsGate = {&FFlag::LuwuClasses, &FFlag::LuwuTraits, &FFlag::DebugLuwuBuiltinClasses, &FFlag::LuwuDeclareStatements};
static const BuiltinGate kBundleGate = {&FFlag::LuwuClasses, &FFlag::DebugLuwuBundles, &FFlag::LuwuDeclareStatements};
// Luwu Integers (rfcs/integers.md)
static const BuiltinGate kIntegerGate =
    {&FFlag::LuauIntegerType2, &FFlag::DebugLuwuIntegers, &FFlag::LuwuClasses, &FFlag::LuwuGenericNominals, &FFlag::LuwuDeclareStatements};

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
    else if (name == "integer")
        appendOff(off, kIntegerGate);
    else if (name == "collections.Text")
    {
        // Luwu Text: `Text` is built on the `u8` integers and Unicode text
        appendOff(off, kCollectionsGate);
        appendOff(off, kIntegerGate);
        appendOff(off, {&FFlag::DebugLuwuUnicodeText});
    }
    return off;
}

bool collectionsLibraryEnabled()
{
    return allOn(kCollectionsGate);
}

// Generated from Ast/schema (AstDefinitions.gen.cpp)
extern const char* const kBuiltinDefinitionAstSrc;

bool astLibraryEnabled()
{
    return collectionsLibraryEnabled() && resultLibraryEnabled() && FFlag::DebugLuwuAstLibrary;
}

std::string getAstDefinitionSource()
{
    return kBuiltinDefinitionAstSrc;
}

bool bundleLibraryEnabled()
{
    return allOn(kBundleGate);
}

bool integerLibraryEnabled()
{
    return allOn(kIntegerGate);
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
        source += std::string(kBuiltinDefinitionClassMemberSrc) + nestedDeclarationTypes() + kBuiltinDefinitionClassReflectionSrc + classTagEntries() +
                  classListEntries() + nestedDeclarationEntries();
    else
        source += classTraitsEntries();

    if (luauClassCompat())
        source += kBuiltinDefinitionClassSrcClassof;
    return source + "    Opaque: trait<Opaque>,\n" + kBuiltinDefinitionClassTraitsEnd;
}

// Luwu Text: `collections.Text`, mutable UTF-8 text whose positions count grapheme clusters
static const char* const kBuiltinDefinitionTextSrc = R"BUILTIN_SRC(
class type Text
    public function __init(self, ...: string | Text | number)
    public function push(self, ...: string | Text | number): Text
    public function insert(self, position: number, ...: string | Text | number): Text
    public function remove(self, first: number, last: number?): string
    public function replace(self, old: string | Text, new: string | Text, max: number?): number
    public function clear(self): Text
    public function shrink(self): Text
    public function len(self): number
    public function sub(self, first: number?, last: number?): Text
    public function at(self, position: number): string
    public function codepoint(self, first: number?, last: number?): ...number
    public function find(self, needle: string | Text, init: number?): (number?, number?)
    public function contains(self, needle: string | Text): boolean
    public function startswith(self, prefix: string | Text): boolean
    public function endswith(self, suffix: string | Text): boolean
    public function equals(self, other: string | Text): boolean
    public function split(self, separator: (string | Text)?): {Text}
    public function uppercase(self, locale: string?): Text
    public function lowercase(self, locale: string?): Text
    public function casefold(self, locale: string?): string
    public function normalize(self, form: ("nfc" | "nfd" | "nfkc" | "nfkd")?): Text
    public function reverse(self): Text
    public function graphemes(self): () -> (number?, string)
    public function words(self, first: number?, last: number?, mode: ("uax29" | "name" | "ascii")?): () -> (number?, Text)
    public function bytes(self): Vec<integer<"u8">>
    public function clone(self): Text
    public function pop(self): string?
    public function front(self): string?
    public function back(self): string?
    public function get(self, position: number): string?
    public function set(self, position: number, value: string | Text | number): Text
    public function splice(self, value: string | Text | number, first: number, last: number?): Text
    public function drain(self, first: number?, last: number?): Text
    public function count(self, needle: string | Text, first: number?, last: number?): number
    public function extend(self, ...: string | Text | number): Text
    public function buffer(self, first: number?, last: number?): buffer
    public function unpack(self, first: number?, last: number?): ...string
    public function tostring(self): string
    public function __len(self): number
    public function __iter(self): ((Text, number?) -> (number?, string), Text, nil)
    public function __tostring(self): string
    public function __concat(self, other: string | Text | number): Text
    public function __rconcat(self, other: string | Text | number): Text
    public static function from(bytes: string | buffer | Vec<integer<"u8">>): Text
    public static function presized(bytes: number): Text
end

)BUILTIN_SRC";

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

    // Luwu Integers (rfcs/integers.md): `concat` takes containers of integers too, and `buffer`, `sum`, `min` and `max`
    // containers of sized ones (an `int` can be a bigint, so its slots aren't raw). The `integer` type is there only with
    // the library. A container's type parameter is invariant, so each mode is listed.
    if (integerLibraryEnabled())
    {
        for (const char* container : {"Vec", "VecDeque"})
        {
            // `from` gives a string's or a buffer's bytes as `u8` integers. Since class declarations can't overload
            // methods, `from` is a static field whose intersection type holds both signatures.
            std::string from = std::string("public static function from<U>(items: {U} | Vec<U> | VecDeque<U>, type: unknown?): ") + container + "<U>";
            std::string overloads = std::string("public static from: ((items: string | buffer, type: unknown?) -> ") + container +
                                    "<integer<\"u8\">>) & (<U>(items: {U} | Vec<U> | VecDeque<U>, type: unknown?) -> " + container + "<U>)";
            size_t at = source.find(from);
            LUAU_ASSERT(at != std::string::npos);
            source.replace(at, from.size(), overloads);

            // `extend` and a VecDeque's `prepend` take a buffer's bytes too, on a container of `u8` integers
            for (const char* method : {"extend", "prepend"})
            {
                std::string takes = std::string("public function ") + method + "(self, items: " + container + "<T>)";
                size_t found = source.find(takes);
                if (found == std::string::npos)
                    continue;
                source.replace(found, takes.size(), std::string("public function ") + method + "(self, items: " + container + "<T> | buffer)");
            }

            for (const char* method : {"concat", "buffer", "sum", "min", "max"})
            {
                bool takesStrings = strcmp(method, "concat") == 0 || strcmp(method, "buffer") == 0;
                std::string self = std::string(method) + "(self: ";
                if (takesStrings)
                    self += std::string(container) + "<string> | ";
                self += std::string(container) + "<number>";
                std::string withIntegers = self;
                for (int mode = strcmp(method, "concat") == 0 ? 0 : 1; mode < kIntegerModeCount; mode++)
                    withIntegers += std::string(" | ") + container + "<integer<\"" + integerModeSuffix(IntegerMode(mode)) + "\">>";

                size_t at = source.find(self);
                LUAU_ASSERT(at != std::string::npos);
                source.replace(at, self.size(), withIntegers);
            }
        }
    }

    // Luwu Text needs `u8` integers for its bytes and the Unicode text functions for its case and grapheme methods
    if (integerLibraryEnabled() && FFlag::DebugLuwuUnicodeText)
    {
        const std::string library = "declare collections: {\n";
        size_t at = source.find(library);
        LUAU_ASSERT(at != std::string::npos);
        source.insert(at + library.size(), "    Text: class<Text>,\n");
        source.insert(at, kBuiltinDefinitionTextSrc);
    }

    // Luwu try expressions: with the result library, `v.type` is `none` until the first value and then `Some(type)`
    // (initstorage in lcollectionslib.cpp). Without it, `v.type` is nil until then. Luwu Tags (rfcs/tags.md):
    // `typevalue<T>` is the type that describes T.
    const char* described = FFlag::LuwuClasses && FFlag::DebugLuwuTags ? "typevalue<T>" : "unknown";
    const std::string typeMember = "public const type: unknown";
    std::string declared = "public const type: unknown";
    if (resultLibraryEnabled())
        declared = std::string("public const type: Option<") + described + ">";
    else if (FFlag::LuwuClasses && FFlag::DebugLuwuTags)
        declared = std::string("public const type: ") + described + "?";
    for (size_t at = source.find(typeMember); at != std::string::npos; at = source.find(typeMember, at + declared.size()))
        source.replace(at, typeMember.size(), declared);

    return source;
}

// Luwu: the type function API's typedefs. Upstream's `type` is one table with every kind's methods, so calling one on
// the wrong kind type checks and fails when it runs. Here `type` is a union with one member per kind, each with a
// singleton `tag` and only the methods that work on it, and `t.tag == "table"` or `t:is("table")` narrows to the kind
// (MagicTypeFunctionIs). The runtime is the same. The tables the API only reads are `read`-only, so a table of
// narrower kinds can be passed.
std::string getTypeFunctionDefinitionSource()
{
    std::string common = R"(
    is: (self: type, tag: Tag) -> boolean,
    issubtypeof: (self: type, arg: type) -> boolean,
    metadata: (self: type) -> Metadata,
    setmetadata: (self: type, metadata: Metadata?) -> (),
)";

    // properties, indexers and metatables, which tables and extern types both have
    const char* members = R"(
    properties: (self: type) -> { [Singleton]: { read: type?, write: type?, comments: { Comment }? } },
    indexer: (self: type) -> { index: type, readresult: type, writeresult: type }?,
    readindexer: (self: type) -> { index: type, result: type }?,
    writeindexer: (self: type) -> { index: type, result: type }?,
    metatable: (self: type) -> type?,
)";

    auto variant = [&](const char* name, const std::string& tag, const std::string& own)
    {
        return std::string("export type ") + name + " = {\n    tag: " + tag + ",\n" + common + own + "}\n\n";
    };

    std::string primitiveTags = R"("nil" | "unknown" | "never" | "any" | "boolean" | "number" | "string" | "buffer" | "thread" | "none" | "error")";
    if (FFlag::LuauIntegerType2)
        primitiveTags += R"( | "integer")";

    std::string result = R"(
export type type = Primitive | Singleton | Negation | Union | Intersection | Table | Function | Extern | Object | Class | Trait | Generic

-- every kind's `tag`, what `type:is` takes
export type Tag = )" + primitiveTags + R"( | "singleton" | "negation" | "union" | "intersection" | "table" | "function" | "extern" | "object" | "class" | "trait" | "generic"

-- any type's metadata (`type:metadata()`, `type:setmetadata`): whatever a type function stores, plus doc comments.
-- `comments` holds the comments above and to the right of where the type was declared; a type function can replace
-- them, and only `---` and block comments (`--[=[`) count as docs.
export type Comment = { prefix: string, message: string, location: ("above" | "side")? }
export type Metadata = { comments: { Comment }?, [any]: any }

-- a field or function of an object, class or trait; `final`, `expected` and `optional` are only ever true in traits
export type Field = { type: type, private: boolean, const: boolean, final: boolean, expected: boolean }
export type FunctionMember = { type: type, private: boolean, final: boolean, expected: boolean, optional: boolean }

-- what `types.newclass` and `types.newtrait` take: a member is its type, or a table with the type and its flags. A
-- function with `method = true` takes the new object as `self`, put in front of its parameters.
export type FieldDefinition = type | { type: type, private: boolean?, const: boolean?, final: boolean?, expected: boolean? }
export type FunctionDefinition = type | { type: type, method: boolean?, private: boolean?, final: boolean?, expected: boolean?, optional: boolean? }
export type ClassDefinition = {
    fields: { [string]: FieldDefinition }?,
    functions: { [string]: FunctionDefinition }?,
    implements: { Trait }?,
    constructor: (type | { type: type, private: boolean? })?,
}
-- how `types.format` prints a type; `tostring(type)` uses the defaults
export type TypeFormatOptions = {
    -- "root" (the default): the type itself as its structure, the aliases inside it by name; "none": an alias as its
    -- name even at the top; "all": every alias as its structure
    expand: ("none" | "root" | "all")?,
    -- one table property per line, long unions and signatures broken up (default false)
    multiline: boolean?,
    -- spaces per indentation level when multiline (default 4)
    indent: number?,
    -- `(path: string) -> ()` rather than `(string) -> ()` (default true)
    parameternames: boolean?,
    -- when multiline, the first line of each property's doc comment above it, cut to this many characters (true is 80;
    -- default false)
    comments: (boolean | number)?,
    -- cut the type short past this many characters (default: the usual limit)
    maxlength: number?,
}
export type TraitDefinition = {
    fields: { [string]: FieldDefinition }?,
    functions: { [string]: FunctionDefinition }?,
    needs: { Trait }?,
}

)";
    result += variant("Primitive", primitiveTags, "");
    result += variant("Singleton", R"("singleton")", "    value: (self: type) -> (string | boolean | nil),\n");
    result += variant("Negation", R"("negation")", "    inner: (self: type) -> type,\n");
    result += variant("Union", R"("union")", "    components: (self: type) -> {type},\n");
    result += variant("Intersection", R"("intersection")", "    components: (self: type) -> {type},\n");
    result += variant("Table", R"("table")", std::string(members) + R"(
    setproperty: (self: type, key: type, value: type?) -> (),
    setpropertycomments: (self: type, key: type, comments: { Comment }?) -> (),
    setreadproperty: (self: type, key: type, value: type?) -> (),
    setwriteproperty: (self: type, key: type, value: type?) -> (),
    readproperty: (self: type, key: type) -> type?,
    writeproperty: (self: type, key: type) -> type?,
    setindexer: (self: type, index: type, result: type) -> (),
    setreadindexer: (self: type, index: type, result: type) -> (),
    setwriteindexer: (self: type, index: type, result: type) -> (),
    setmetatable: (self: type, arg: type) -> (),
)");
    result += variant("Function", R"("function")", R"(
    setparameters: (self: type, head: { read [number]: type }?, tail: type?) -> (),
    parameters: (self: type) -> { head: {type}?, tail: type? },
    setreturns: (self: type, head: { read [number]: type }?, tail: type?) -> (),
    returns: (self: type) -> { head: {type}?, tail: type? },
    setgenerics: (self: type, generics: { read [number]: type }?) -> (),
    generics: (self: type) -> {type},
    getparameternames: (self: type) -> { [number]: string },
    setparametername: (self: type, index: number, name: string?) -> (),
)");
    result += variant("Extern", R"("extern")", std::string(members) + R"(
    name: (self: type) -> string,
    readparent: (self: type) -> type?,
    writeparent: (self: type) -> type?,
)");
    // what `Cat` or `Greeter` means in an annotation: an object of a class, or of any class implementing a trait
    result += variant("Object", R"("object")", R"(
    name: (self: type) -> string,
    class: (self: type) -> Class?,
    traits: (self: type) -> { Trait },
    typearguments: (self: type) -> { type },
    fields: (self: type) -> { [string]: Field },
    functions: (self: type) -> { [string]: FunctionMember },
)");
    // `class<Cat>`
    result += variant("Class", R"("class")", R"(
    name: (self: type) -> string,
    object: (self: type) -> Object,
    traits: (self: type) -> { Trait },
    functions: (self: type) -> { [string]: FunctionMember },
    constructor: (self: type) -> { type: type, private: boolean }?,
)");
    // `trait<Greeter>`
    result += variant("Trait", R"("trait")", R"(
    name: (self: type) -> string,
    object: (self: type) -> Object,
    needs: (self: type) -> { Trait },
    fields: (self: type) -> { [string]: Field },
    functions: (self: type) -> { [string]: FunctionMember },
)");
    result += variant("Generic", R"("generic")", R"(
    name: (self: type) -> string?,
    ispack: (self: type) -> boolean,
)");

    // what each constructor makes is known, so a new table can be filled in without narrowing it first. `unionof` and
    // `intersectionof` of one type return that type, so they stay `type`. `newtable` reads its tables' keys as types at
    // run time; they're `any` here because a key table is never read by an arbitrary `type`, only iterated, and a
    // read-only indexer's key is still invariant, so `{ [Singleton]: ... }` from a local wouldn't be a `type`-keyed
    // table.
    result += R"(
declare types: {
    unknown: Primitive,
    never: Primitive,
    any: Primitive,
    boolean: Primitive,
    number: Primitive,
    string: Primitive,
    thread: Primitive,
    buffer: Primitive,
    none: Primitive,
)";
    if (FFlag::LuauIntegerType2)
        result += "    integer: Primitive,\n";
    result += R"(
    -- `types.singleton(nil)` is the `nil` primitive
    singleton: @checked (arg: string | boolean | nil) -> Singleton | Primitive,
    error: @checked (message: string) -> Primitive,
    optional: @checked (arg: type) -> Union,
    generic: @checked (name: string, ispack: boolean?) -> Generic,
    negationof: @checked (arg: type) -> Negation,
    unionof: @checked (...type) -> type,
    intersectionof: @checked (...type) -> type,
    raises: @checked (fn: type) -> type,
    newtable: @checked (
        props: { read [any]: type } | { read [any]: { read read: type?, read write: type? } }?,
        indexer: { read index: type, read readresult: type, read writeresult: type }?,
        metatable: type?
    ) -> Table,
    newfunction: @checked (
        parameters: { read head: { read [number]: type }?, read tail: type? }?,
        returns: { read head: { read [number]: type }?, read tail: type? }?,
        generics: { read [number]: type }?
    ) -> Function,
    copy: @checked <T>(arg: T) -> T,
    -- a class or trait that's only a type, like `class type`; two with the same name, members and traits are the
    -- same type
    newclass: @checked (name: string, definition: ClassDefinition?) -> Class,
    newtrait: @checked (name: string, definition: TraitDefinition?) -> Trait,
    -- `arg` as text, the way a hover shows it
    format: @checked (arg: type, options: TypeFormatOptions?) -> string,
}
)";

    return result;
}

} // namespace Luau
