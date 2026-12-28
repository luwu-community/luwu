--[=[
    `try` expressions (rfcs/error-handling): `try e` gives an `Ok` holding `e`'s value or an `Err` holding the error it
    raised, from `error`, from deep in a call chain or after a yield. Indexing `nil` is a bug, which passes a `try` and
    reaches the `pcall` around it.

    `fztry_or(try e, fallback)` reads the `Ok`'s value or gives `fallback`, which is an argument and so always runs. The
    model evaluates `e` up to where it raises, keeping the ticks before the error, then the fallback.

    Half the tried expressions can leave the `try` with `break`, `continue`, `give` or `return` (from a `do` expression
    or an early exit inside them). The model raises its signal through the `try` unchanged. With proper tail calls on, a
    `return f()` there is a plain call: the range has to catch what `f` raises.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr
type Env = core.Env

const PRELUDE = [====[
local function fztry_or(result, fallback)
    if class.isinstance(result, Ok) then
        return result.value
    end
    return fallback
end

local function fztry_fail_if(v, m)
    if v % m == 0 then
        error("fuzz failure")
    end
    return v
end

local fztry_missing = nil

-- gives `v` if the `try` catches the bug, and raises a failure otherwise
local function fztry_index(v)
    local caught, message = pcall(function()
        return try fztry_missing[v]
    end)
    if caught then
        return v
    end
    error(message, 0)
end

-- `try (e)` would call a global named `try`, so tried code goes in a call
local function fztry_id(v)
    return v
end
]====]

--- What a tried expression does in the model: its value, or nil when it raised.
type Attempt = (env: Env) -> number?

--- An operand that raises sometimes. Half of them are built where nothing can leave them.
local function tried(gen: Gen, depth: number): (string, Attempt)
    const saved = gen:scope()
    if gen.rng:chance(0.5) then
        gen.breakable = false
        gen.giveable = false
        gen.returnable = false
    end
    const value = gen:expr(depth + 1)
    gen:restore(saved)

    const kind = gen.rng:int(1, 4)
    if kind == 1 then
        return value.code, function(env)
            return value.eval(env)
        end
    elseif kind == 2 then
        const modulus = gen.rng:int(2, 3)
        return `fztry_fail_if({value.code}, {modulus})`, function(env)
            const v = value.eval(env)
            return if v % modulus == 0 then nil else v
        end
    elseif kind == 3 then
        -- the VM raises: `nil` is indexed after the key is evaluated
        return `fztry_index({value.code})`, function(env)
            value.eval(env)
            return nil
        end
    end

    -- raised from deep in a call chain, so the stack has grown when the error unwinds it
    const modulus = gen.rng:int(2, 3)
    return `D(200, fztry_fail_if({value.code}, {modulus}))`, function(env)
        const v = value.eval(env)
        return if v % modulus == 0 then nil else v
    end
end

local function try_or(gen: Gen, depth: number): Expr
    const code, attempt = tried(gen, depth)
    const fallback = gen:expr(depth + 1)
    return core.expr_of(`fztry_or(try fztry_id({code}), {fallback.code})`, function(env)
        const value = attempt(env)
        const other = fallback.eval(env)
        return value or other
    end)
end

--- Two `try`s in one expression: an error inside the first must not disturb the second's registers.
local function try_pair(gen: Gen, depth: number): Expr
    const first_code, first = tried(gen, depth)
    const second_code, second = tried(gen, depth)
    const code = `((fztry_or(try fztry_id({first_code}), 1)) + (fztry_or(try fztry_id({second_code}), 2))) % 9973`
    return core.expr_of(code, function(env)
        const a = first(env) or 1
        const b = second(env) or 2
        return core.wrap(a + b)
    end)
end

--[=[
    A result kept in a local, which the compiler keeps in registers when the local is only read through `ok`, `err` and
    `expect`. `ok` and `err` give `none` for the other variant. The closure keeps `return` in the tried code from
    leaving it.
]=]
local function kept(gen: Gen, depth: number): Expr
    local code: string
    local attempt: Attempt
    local add: Expr
    local fallback: Expr
    core.in_function(gen, function()
        gen.returnable = false
        code, attempt = tried(gen, depth)
        add = gen:expr(depth + 1)
        fallback = gen:expr(depth + 1)
    end)
    const r = gen:fresh("tr")
    const v = gen:fresh("tv")
    const forms = {
        `local {v} = {r}:ok()\n    if {v} ~= none then\n        return ({v} + {add.code}) % 9973\n    end\n    return {fallback.code}`,
        `return if {r}:err() ~= none then {fallback.code} else ({r}:expect("kept") + {add.code}) % 9973`,
    }
    const form = gen.rng:pick(forms)
    const lines = {
        "(function()",
        `    local {r} = try fztry_id({core.indent(code, 1)})`,
        `    {core.indent(form, 0)}`,
        "end)()",
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        const value = attempt(env)
        if value == nil then
            return fallback.eval(env)
        end
        return (value + add.eval(env)) % 9973
    end)
end

--[=[
    A table taken back out of the `Ok` that `try` wraps it in, changed through that name and read back through its local:
    `(function() local t = { v = a } local u = (try t).value u.v = b return t.v end)()`. Constant folding must not
    read `t.v` from its initializer.
]=]
local function unwrapped_alias(gen: Gen, depth: number): Expr
    -- the values are generated inside a function, where nothing can leave the enclosing loop or `do` expression
    gen.breakable = false
    gen.giveable = false
    gen.returnable = false
    const initial = gen:expr(depth + 1)
    const written = gen:expr(depth + 1)
    const t = gen:fresh("t")
    const u = gen:fresh("u")
    const code = `(function() local {t} = \{ v = {initial.code} } local {u} = (try {t}).value {u}.v = {written.code} return {t}.v end)()`
    return core.expr_of(code, function(env)
        initial.eval(env)
        return written.eval(env)
    end)
end

return {
    name = "try",
    luwu = true,
    fflags = { "DebugLuwuTryExpressions" },
    prelude = PRELUDE,
    expressions = {
        try_or,
        try_pair,
        kept,
        unwrapped_alias,
    },
}
