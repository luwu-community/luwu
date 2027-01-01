# `@noinline` attribute

Status: Implemented (Flagged)

FFlag: LuwuNoinlineAttribute

## Summary

Adds a `@noinline` attribute that stops the compiler from inlining a function. The function runs and typechecks the same way with or without it.

## Motivation

At `--!optimize 2`, the compiler replaces calls to small functions with the function's body. That is usually faster, but there is no way to turn it
off for one function:

- An inlined call isn't in stack traces or `debug.info`, and a bug in a hot path is harder to trace.
- A benchmark of a small function measures the loop that the function was inlined into.
- The compiler guesses which calls are worth inlining, and the guess can be wrong for a function with many callers.

Upstream Luau has `@debugnoinline` for this, behind a debug flag. We replace it with `@noinline`.

## Design

We allow `@noinline` on every kind of function that the compiler can inline:

```luwu
@noinline
const function double(x: number): number
    return x * 2
end

const triple = @noinline function(x: number): number
    return x * 3
end

class Cat
    @noinline
    function meow(self): string
        return "meow"
    end
end
```

- A call to a `@noinline` function is never inlined. This includes native code.
- `@noinline` on a global function, `function t.m()`, `function t:m()`, a `declare function`, or a function type is a syntax error, because the
  compiler never inlines those. The message is "Attribute '@noinline' can only be applied to a local function, a const function, a class method or a
  function expression".
- `@noinline` is allowed on a function that can't be inlined for another reason, such as a variadic function. It has no effect there.
- `@noinline` only has an effect at `--!optimize 2`, because nothing is inlined below that level.
- `@noinline` and `@native` can be used together.

## Compatibility

`@noinline` was a syntax error before, and no valid program changes meaning. The bytecode version doesn't change. `@debugnoinline` and its
`DebugLuauNoInline` flag are removed.

## Drawbacks

A `@noinline` that helps today can make code slower after the compiler gets better at choosing what to inline.

## Alternatives

**A lint instead of a syntax error** for functions that are never inlined. Every other attribute is already a syntax error in a position that it
doesn't allow.

**Specifying `@inline` here too.** Luwu has an experimental `@[inline(reason)]` behind the `DebugLuwuEncourageInline` flag, and this RFC doesn't cover
it. Upstream Luau [decided against user-controlled inlining](https://github.com/luau-lang/rfcs/blob/master/docs/function-inlining.md), mostly
because of problems with asking for more inlining. Turning inlining off is always possible.

## Prior art

GCC and Clang have `__attribute__((noinline))`, MSVC has `__declspec(noinline)`, Rust has `#[inline(never)]`, and .NET has
`MethodImplOptions.NoInlining`.
