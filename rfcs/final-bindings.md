# Final Bindings

> **WIP: agent-written draft.** While the Luwu community grows, `integration` temporarily accepts agent-written RFCs as specifications for
> experimental features ([AI policy](https://luwu.org/development/ai-policy.html)). This RFC must be redesigned and rewritten primarily by humans
> before it's accepted.

Status: Implemented (Flagged)

FFlag: DebugLuwuFinalBindings

## Summary

`final` declares a binding that can't be reassigned and whose name means one thing in its whole block. Functions above the declaration can already use
the name:

```luwu
final function is_even(n: number): boolean
    return n == 0 or is_odd(n - 1)
end

final function is_odd(n: number): boolean
    return n ~= 0 and is_even(n - 1)
end
```

Classes, traits, enums, and tags follow the same rules without writing `final`.

## Motivation

A `local` or `const` binding starts at its declaration. Code above the declaration that uses the name reads a global instead and usually gets nil.
Three common ways of organizing a module run into this.

### Functions that call each other

`is_even` and `is_odd` above call each other. With `local function`, one of the two has to be declared before either is defined:

```luwu
local is_odd

local function is_even(n: number): boolean
    return n == 0 or is_odd(n - 1)
end

function is_odd(n: number): boolean
    return n ~= 0 and is_even(n - 1)
end
```

The separate `local is_odd` can be reassigned anywhere in the module. The type checker, the compiler, and the reader all have to look for a second
assignment. A reader who only sees `function is_odd` also can't tell that the function isn't a global.

### The main function first

Many people like a script to start with what it does and put the helpers it uses below. Today they have to write the helpers first or make every
function a global. With `final function`, the order is up to the author:

```luwu
final function main()
    const config = default_config()
    start_server(config.port)
end

final function default_config()
    return { port = 8080 }
end

final function start_server(port: number)
    print(`listening on {port}`)
end

main()
```

The call to `main` goes at the bottom, once every helper has its function.

### Classes that refer to each other

Classes can already be used above their declarations so that they can refer to each other:

```luwu
class Order(customer: string, total: number)
    function refund(self)
        return Refund(self)
    end
end

class Refund(order: Order)
    function describe(self)
        return `{self.order.customer} gets {self.order.total} back`
    end
end

print(Order("Nanuk", 20):refund():describe())
```

Helper functions and constants in the same module can't do this today. Final bindings make it one rule for classes, functions, and values.

## Design

### Declaring a final binding

`final` goes where `local` or `const` would:

```luwu
final limit = 10
final width, height = 80, 24
final name: string = "Nanuk"
final function area(): number
    return width * height
end
```

A final binding needs a value: `final x` is a syntax error like `const x`. Attributes work on `final function` as they do on `local function`.

`final` is a contextual keyword. It starts a declaration only when a name or `function` comes after it. Code that uses `final` as a name still works:
`final = 1`, `final.x`, `final(x)`, `final "text"`, and `final { ... }`.

### Visible in the whole block

A final binding is visible from the start of its block to the end, including in the blocks and functions inside it. The binding holds nil until its
declaration runs. Each time the block runs, it makes a new binding. A function created in one iteration of a loop therefore reads that iteration's
value.

A function above the declaration can read the binding, and its type is the declaration's type. The type isn't optional, although a function that's
called too early does read nil. Classes already work this way.

Reading the name above its declaration outside a function is a syntax error because the value would always be nil:

```luwu
print(limit) -- Cannot use final binding 'limit' before it exists (defined on line 2)
final limit = 10
```

The same error covers `final x = x`. It also covers an `until` condition that reads a final binding when a `continue` in the loop can skip the
declaration. `typeof(limit)` in a type annotation only reads the type and is allowed above the declaration.

### One name per block

A final binding can't be assigned to, and no other `local`, `const`, `final`, function, or class in the same block can have its name. A second
declaration above or below the first is a syntax error in every block, including the top-level one:

```luwu
final limit = 10
local limit = 20 -- Rename 'limit'. A final binding can't share its name with another binding in the block ('limit' is also declared on line 1)
```

Blocks inside can shadow a final binding, and the `LocalShadow` lint reports it as for any local. A function's parameters are in a block around the
body, as they are for `local`. A final binding in the body can shadow a parameter.

### Classes, traits, enums, and tags

A class, trait, enum, or tag is a final binding of the block it's declared in: the top-level block, a `do` block, a function, or the body of a loop.
No other binding in that block can have its name, and code above the declaration can only read it inside a function:

```luwu
local function start()
    const function is_paused(state): boolean
        return state == Paused
    end

    print(Paused) -- Cannot use final binding 'Paused' before it exists (defined on line 7)
    tag Paused
    return is_paused(Paused)
end
```

A class, trait, enum, or tag can use declarations below it in the parts that run later:

- its functions, including the ones in a tag's `with` body
- field defaults, the defaults of constructor parameters, and the arguments given to a trait
- the traits a trait lists after `needs`

A class or tag has to be below the traits it implements because it reads them when it's declared. The value of a `static` field is also read then. It
can use the class itself but nothing declared below the class.

The `with` body of a tag is made before the tag. A `static` field in the body can't read the tag, and only the functions in the body can:

```luwu
tag Go with
    static me = Go -- The tag singleton 'Go' may not be used in its anonymous trait block. (...)

    function is_go(self): boolean
        return self == Go
    end
end
```

### `final` on a trait member

`final` has a separate meaning on a trait's member. There it means that a class implementing the trait can't override the member. On a binding it
means that the name can't be reassigned or declared again.

### Compared to `const`

| | `const` | `final` |
| --- | --- | --- |
| Can be reassigned | no | no |
| Visible | below its declaration | in its whole block |
| Name can be declared again in the block | yes | no |

`const` doesn't change. Use it for a value that's only used below its declaration, such as the steps of a calculation. Use `final` for a name the rest
of the module relies on.

### Exports

Every export is a final binding without writing `final`. Two exported functions can call each other:

```luwu
export function is_even(n: number): boolean
    return n == 0 or is_odd(n - 1)
end

export function is_odd(n: number): boolean
    return n ~= 0 and is_even(n - 1)
end
```

If exports weren't final, `is_even` could only call `is_odd` in a module that writes `local is_odd` first. That line declares the name twice when
exports are final. It is a syntax error that asks to remove the line.

A module that declares a local and later exports it under the same name, as in `local f = 1` and `export f = f`, also declares the name twice. Write
`export` on the declaration instead. The export can have a different name from the local.

The other rules apply to exports too. An export can't be assigned to or share its name with another top-level binding, and code above it can only read
it inside a function. `export final` is a syntax error because the keyword adds nothing.

An export with the name of a built-in replaces the built-in in the whole module. After `export function print`, a function above the export calls the
exported `print`. The `BuiltinGlobalWrite` lint reports this.

### Lints

Two lints suggest `final function` in Luwu modules:

- `FinalFunction` reports a top-level `function foo()` that nothing in the module reassigns. It also reports a function declared by hand with
  `local foo` and assigned once below.
- `MisplacedTraitFunction` reports a `final function` whose first parameter is `self` or `Self`. `final function` in a trait stops
  classes from overriding the function, and this one was probably meant for a trait. Move it into the trait or make it a `const function`.

When a function reads a `local` or `const` declared below it, the type error suggests `final`:

```txt
Can't use 'start_server' defined on line 5 before it exists

Help (Final bindings):
  • Use 'final function start_server' to call it from functions above
```

Global functions stay global. Hosts read and replace a module's global functions by name, and a compiler that turned them into locals would break
that.

## Implementation

The parser resolves names while it reads a block, before it has seen the declarations below. It records each use of a name, and a `final` declaration
goes back over the uses above it in its block. Those uses become reads of the binding or errors.

A final binding that nothing above it reads compiles to the same bytecode as `const`, including inlining and constant folding. When a
function above reads the binding, the block starts with a `LOADNIL` into the binding's register. Functions above the declaration capture it by
reference. Code below the declaration can still inline the function or fold the constant.

## Drawbacks

A function above the declaration can be called too early. The type checker doesn't report this, and the function reads nil at runtime.

`final` is a third way to declare a binding. The lints suggest it only where it replaces a global function or a `local` declared ahead of its
function.

## Alternatives

### A separate `hoisted` keyword

An earlier design had both `final`, for a name that can't be declared again, and `hoisted`, for a final binding that's also visible above its
declaration. `const` already covers names that are only used below their declarations. A non-hoisted `final` would only have added the rule against
declaring the name again. One keyword is enough.

### Hoisting `const`

Making `const` visible in its whole block would change what existing code means. `const print = print` is common. Its value would become the new
binding instead of the global function.

### Turning global functions into final bindings

The compiler could treat a global function that's never reassigned as a final binding. A host that calls the script's `update` function by name would
stop finding it.

## Future work

With destructuring, `final .{ Cat, Dog } = require("./animals")` declares each name in the pattern as a final binding.
