--[=[
    Bundles (rfcs/classes/builtin-classes-and-traits.md): `.(a, b)` builds a bundle, `const .(x, y) = ...` takes one
    apart, and `is .(x, y)` matches one by size and binds its values.

    The model evaluates the bundle's values in order, binds them to fresh names, and evaluates the code that reads
    them. A `do` expression holds the destructuring, so nothing inside it is generated with a `give`.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr

--- `(do const .(x, y) = .(e1, e2) give <body>)`
local function destructure(gen: Gen, depth: number): Expr
    -- a `give` anywhere inside would leave this `do`, not the one the model is generating for
    const saved = gen:scope()
    gen.giveable = false
    const first = gen:expr(depth + 1)
    const second = gen:expr(depth + 1)
    const x = gen:fresh("bx")
    const y = gen:fresh("by")

    gen:bind(x)
    gen:bind(y)
    const body = gen:expr(depth + 1)
    gen:restore(saved)

    const code = `(do\n    const .({x}, {y}) = .({first.code}, {second.code})\n    give {core.indent(body.code, 1)})`
    return {
        code = code,
        eval = function(env)
            const a = first.eval(env)
            const b = second.eval(env)
            env.vars[x] = a
            env.vars[y] = b
            return body.eval(env)
        end,
    }
end

--- `(if .(e1, e2) is .(x, y) then <arm> else <other>)`, which always matches: the bundle has two values
local function bundle_pattern(gen: Gen, depth: number): Expr
    const first = gen:expr(depth + 1)
    const second = gen:expr(depth + 1)
    const x = gen:fresh("bx")
    const y = gen:fresh("by")

    const saved = gen:scope()
    gen:bind(x)
    gen:bind(y)
    const arm = gen:expr(depth + 1)
    gen:restore(saved)
    const other = gen:expr(depth + 1)

    const code = `(if .({first.code}, {second.code}) is .({x}, {y}) then {arm.code} else {other.code})`
    return {
        code = code,
        eval = function(env)
            env.vars[x] = first.eval(env)
            env.vars[y] = second.eval(env)
            return arm.eval(env)
        end,
    }
end

return {
    name = "bundles",
    luwu = true,
    fflags = { "DebugLuwuBundles", "LuwuDestructuring", "LuwuDoExpr", "DebugLuwuMatchExpressions", "LuwuClasses" },
    expressions = {
        destructure,
        bundle_pattern,
    },
}
