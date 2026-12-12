--[=[
    Integers (rfcs/integers.md): arithmetic on dynamically sized `int`s, wrapping on sized ones, the growth of an
    `int` past 64 bits and back, and conversions both ways.

    Operands come from generated expressions through `integer.cast`, so they are only known at runtime, and results go
    back through `tonumber`. The model computes the same arithmetic on numbers: every intermediate stays below 2^53,
    and a sized result is wrapped into its mode's range.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr

const wrap = core.wrap

--- `(a * b + c) % 9973` on dynamically sized integers.
local function dynamic_arith(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    const c = gen:expr(depth + 1)
    const code =
        `tonumber((integer.cast({a.code}) * integer.cast({b.code}) + integer.cast({c.code})) % 9973int)`
    return core.expr_of(code, function(env)
        const x = a.eval(env)
        const y = b.eval(env)
        const z = c.eval(env)
        return (x * y + z) % 9973
    end)
end

--- Growth past 64 bits and back: `a * 10^24 // 10^24` is `a`.
local function big_round_trip(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const code = `tonumber(integer.cast({a.code}) * 1000000000000int * 1000000000000int // 1000000000000000000000000int)`
    return core.expr_of(code, a.eval)
end

--- The range of each sized mode: its name, the number of values, and the smallest.
type Mode = {
    name: string,
    size: number,
    min: number,
}

const MODES: { Mode } = {
    {
        name = "u8",
        size = 256,
        min = 0,
    },
    {
        name = "i8",
        size = 256,
        min = -128,
    },
    {
        name = "u16",
        size = 65536,
        min = 0,
    },
    {
        name = "i16",
        size = 65536,
        min = -32768,
    },
}

--- Wraps `n` into a mode's range, the way sized arithmetic does.
local function wrap_mode(n: number, mode: Mode): number
    return (n - mode.min) % mode.size + mode.min
end

--- `a op b` in a sized mode, wrapping, then reduced into [0, 9973) as a number.
local function sized_arith(gen: Gen, depth: number): Expr
    const mode = gen.rng:pick(MODES)
    const op = gen.rng:pick({ "+", "-", "*" })
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    -- operands are cast from values reduced into the mode's range first
    const cast = function(code: string): string
        return `integer.cast(({code}) % {mode.size} + {mode.min}, integer.{mode.name})`
    end
    const code = `(tonumber({cast(a.code)} {op} {cast(b.code)}) % 9973)`
    return core.expr_of(code, function(env)
        const x = a.eval(env) % mode.size + mode.min
        const y = b.eval(env) % mode.size + mode.min
        local r: number
        if op == "+" then
            r = x + y
        elseif op == "-" then
            r = x - y
        else
            r = x * y
        end
        return wrap(wrap_mode(r, mode))
    end)
end

--- Floor division and modulo of integers with a negative divisor: `a == (a // b) * b + a % b`, and `a % b`'s sign.
local function division(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const divisor = -gen.rng:int(1, 9)
    const code = `(tonumber(integer.cast({a.code}) // {divisor}int * 7int + integer.cast({a.code}) % {divisor}int) % 9973)`
    return core.expr_of(code, function(env)
        const x = a.eval(env)
        const y = a.eval(env)
        return wrap(math.floor(x / divisor) * 7 + y % divisor)
    end)
end

return {
    name = "integers",
    luwu = true,
    fflags = { "DebugLuwuIntegers" },
    expressions = {
        dynamic_arith,
        big_round_trip,
        sized_arith,
        division,
    },
}
