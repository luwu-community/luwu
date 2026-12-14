--[=[
    Symbols (rfcs/symbols.md): values that hold their payload in the TValue, compared by declaration and payload,
    usable as table keys, and printed as their constructor call. Payloads can be GC objects (boxed), symbol classes
    have methods and metamethods, and a Vec stores symbols.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr

const PRELUDE = [====[
symbol FzWins(count: number) end
symbol FzLosses(count: number) end
symbol FzDraw
symbol FzBoxed(inner: unknown) end

symbol FzMeters(value: number)
    function add(self, other: FzMeters): FzMeters
        return FzMeters((self.value + other.value) % 9973)
    end

    function __add(a: FzMeters, b: FzMeters): FzMeters
        return FzMeters((a.value * 2 + b.value) % 9973)
    end
end
]====]

--- The payload read back: `FzWins(a).count`.
local function payload(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    return core.expr_of(`FzWins({a.code}).count`, a.eval)
end

--- Equality by declaration and payload.
local function equality(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    const yes = gen:expr(depth + 1)
    const no = gen:expr(depth + 1)
    const other = gen.rng:pick({ "FzWins", "FzLosses" })
    const code = `(if FzWins({a.code}) == {other}({b.code}) then {yes.code} else {no.code})`
    return core.expr_of(code, function(env)
        const x = a.eval(env)
        const y = b.eval(env)
        const equal = other == "FzWins" and x == y
        return if equal then yes.eval(env) else no.eval(env)
    end)
end

--- A symbol as a table key, written and read with symbols built separately from the same payload.
local function table_key(gen: Gen, depth: number): Expr
    local key: Expr
    local value: Expr
    core.in_function(gen, function()
        -- the code runs in a closure whose result the model reads directly
        gen.returnable = false
        key = gen:expr(depth + 1)
        value = gen:expr(depth + 1)
    end)
    const k = gen:fresh("s")
    const t = gen:fresh("s")
    const code = `(function()\n    local {k} = {core.indent(key.code, 1)}\n    local {t} = \{ [FzDraw] = 1 }\n`
        .. `    {t}[FzWins({k})] = {core.indent(value.code, 1)}\n    return ({t}[FzWins({k})] + {t}[FzDraw]) % 9973\nend)()`
    return core.expr_of(code, function(env)
        key.eval(env)
        return core.wrap(value.eval(env) + 1)
    end)
end

--- `tostring` prints the constructor call, hashed back into a value.
local function printed(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    return core.expr_of(`H(tostring(FzLosses({a.code})))`, function(env)
        return core.hash(`FzLosses({a.eval(env)})`)
    end)
end

--- A boxed payload, a table or a string, read back after it was built
local function boxed(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    if gen.rng:chance(0.5) then
        return core.expr_of(`FzBoxed(\{ x = {a.code} }).inner.x`, a.eval)
    end
    return core.expr_of(`H(FzBoxed("s" .. {a.code}).inner)`, function(env)
        return core.hash(`s{a.eval(env)}`)
    end)
end

--- A symbol class's method and its `__add`
local function method(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    if gen.rng:chance(0.5) then
        return core.expr_of(`FzMeters({a.code}):add(FzMeters({b.code})).value`, function(env)
            const x = a.eval(env)
            return (x + b.eval(env)) % 9973
        end)
    end
    return core.expr_of(`(FzMeters({a.code}) + FzMeters({b.code})).value`, function(env)
        const x = a.eval(env)
        return (x * 2 + b.eval(env)) % 9973
    end)
end

--- Symbols pushed into a Vec and read back
local function stored(gen: Gen, depth: number): Expr
    local a: Expr
    local b: Expr
    core.in_function(gen, function()
        gen.returnable = false
        a = gen:expr(depth + 1)
        b = gen:expr(depth + 1)
    end)
    const v = gen:fresh("sv")
    const lines = {
        "(function()",
        `    local {v} = collections.Vec()`,
        `    {v}:push(FzWins({core.indent(a.code, 1)}))`,
        `    {v}:push(FzWins({core.indent(b.code, 1)}))`,
        `    return ({v}:at(1).count + {v}:at(2).count) % 9973`,
        "end)()",
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        const x = a.eval(env)
        return (x + b.eval(env)) % 9973
    end)
end

return {
    name = "symbols",
    luwu = true,
    fflags = { "DebugLuwuSymbols", "DebugLuwuBuiltinClasses" },
    prelude = PRELUDE,
    expressions = {
        payload,
        equality,
        table_key,
        printed,
        boxed,
        method,
        stored,
    },
}
