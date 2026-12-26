--[=[
    Default arguments (rfcs/function-default-arguments.md): `function f(p, q = <default>)` evaluates the default when
    the call passes nil or nothing for `q`, after the call's own arguments and each time it's needed. Defaults read the
    enclosing scope, not other parameters. At -O2 the calls inline, so the defaults run inside inlined frames.

    The functions are local to a closure the case calls, so every call site sees the same declaration and the inliner
    can see it too.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr
type Env = core.Env

const wrap = core.wrap

--- How a call passes `q`: a value, an explicit nil, or nothing.
type Passing = "Value" | "Nil" | "Missing"

local function pick_passing(gen: Gen): Passing
    return gen.rng:pick({ "Value", "Nil", "Missing" } :: { Passing })
end

--[=[
    `f(p, q = D)` returns `(p * 3 + q) % 9973`, called three times with `q` given, nil or left out. `D` runs only for
    the calls that don't give `q`.
]=]
local function one_default(gen: Gen, depth: number): Expr
    local default: Expr
    local calls = {}
    core.in_function(gen, function()
        gen.returnable = false
        default = gen:expr(depth + 1)
        for i = 1, 3 do
            const passing = pick_passing(gen)
            table.insert(calls, {
                p = gen:expr(depth + 1),
                q = if passing == "Value" then gen:expr(depth + 1) else nil,
                passing = passing,
            })
        end
    end)
    const f = gen:fresh("df")
    const lines = {
        `(function()`,
        `    local function {f}(p, q = {default.code})`,
        `        return (p * 3 + q) % 9973`,
        `    end`,
    }
    const sums = {}
    for _, call in calls do
        local args = call.p.code
        if call.passing == "Value" then
            args ..= `, {call.q.code}`
        elseif call.passing == "Nil" then
            args ..= ", nil"
        end
        table.insert(sums, `{f}({args})`)
    end
    table.insert(lines, `    return ({table.concat(sums, " + ")}) % 9973`)
    table.insert(lines, `end)()`)
    return core.expr_of(table.concat(lines, "\n"), function(env: Env)
        local total = 0
        for _, call in calls do
            const p = call.p.eval(env)
            const q = if call.q then call.q.eval(env) else default.eval(env)
            total = wrap(total + wrap(p * 3 + q))
        end
        return total
    end)
end

--[=[
    `g(a = D1, b = D2, ...)`: two defaults and varargs, called with nothing, one value and three values. The defaults run
    left to right before the body, and a vararg count shows how many extra values arrived.
]=]
local function two_defaults(gen: Gen, depth: number): Expr
    local first: Expr
    local second: Expr
    local given: Expr
    local extra1: Expr
    local extra2: Expr
    local extra3: Expr
    core.in_function(gen, function()
        gen.returnable = false
        first = gen:expr(depth + 1)
        second = gen:expr(depth + 1)
        given = gen:expr(depth + 1)
        extra1 = gen:expr(depth + 1)
        extra2 = gen:expr(depth + 1)
        extra3 = gen:expr(depth + 1)
    end)
    const g = gen:fresh("dg")
    const lines = {
        `(function()`,
        `    local function {g}(a = {first.code}, b = {second.code}, ...)`,
        `        return (a * 7 + b * 5 + select("#", ...)) % 9973`,
        `    end`,
        `    local x = {g}()`,
        `    local y = {g}({given.code})`,
        `    local z = {g}({extra1.code}, {extra2.code}, {extra3.code})`,
        `    return (x + y * 3 + z) % 9973`,
        `end)()`,
    }
    return core.expr_of(table.concat(lines, "\n"), function(env: Env)
        local a = first.eval(env)
        local b = second.eval(env)
        const x = wrap(a * 7 + b * 5)
        a = given.eval(env)
        b = second.eval(env)
        const y = wrap(a * 7 + b * 5)
        a = extra1.eval(env)
        b = extra2.eval(env)
        extra3.eval(env)
        const z = wrap(a * 7 + b * 5 + 1)
        return wrap(x + y * 3 + z)
    end)
end

--[=[
    A default that reads a local the closure changes between calls: each call that leaves `q` out sees the local's value
    at that moment.
]=]
local function default_reads_local(gen: Gen, depth: number): Expr
    local start: Expr
    local step: Expr
    core.in_function(gen, function()
        gen.returnable = false
        start = gen:expr(depth + 1)
        step = gen:expr(depth + 1)
    end)
    const counter = gen:fresh("dc")
    const h = gen:fresh("dh")
    const count = gen.rng:int(2, 5)
    const lines = {
        `(function()`,
        `    local {counter} = {start.code}`,
        `    local function {h}(q = {counter})`,
        `        {counter} = ({counter} + {step.code}) % 9973`,
        `        return q`,
        `    end`,
        `    local total = 0`,
        `    for i = 1, {count} do`,
        `        total = (total + {h}(if i % 2 == 0 then i else nil)) % 9973`,
        `    end`,
        `    return total`,
        `end)()`,
    }
    return core.expr_of(table.concat(lines, "\n"), function(env: Env)
        local value = start.eval(env)
        local total = 0
        for i = 1, count do
            const q = if i % 2 == 0 then i else value
            value = wrap(value + step.eval(env))
            total = wrap(total + q)
        end
        return total
    end)
end

return {
    name = "default_args",
    luwu = true,
    fflags = { "LuwuDefaultArguments" },
    expressions = {
        one_default,
        two_defaults,
        default_reads_local,
    },
}
