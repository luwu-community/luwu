--[=[
    Proper tail calls (`DebugLuwuProperTailCalls` with `LuwuNoFenv`): a `return f(...)` reuses the caller's frame
    through `LOP_TAILCALL`.

    Turning the flags on makes every `return <call>` the other generators write a tail call too. The expressions here
    add the shapes those don't: tail recursion deep enough to overflow the stack without proper tail calls, mutual
    recursion, tail calls through `__call`, into C functions (`select`, `pcall`, `rawget`, `table.unpack`,
    `coroutine.yield`), method tail calls, tail calls from metamethods and coroutine bodies, vararg callees, and callers
    whose locals are captured by closures the callee runs.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr

const PRELUDE = [====[
local function tc_loop(n, acc, v)
    if n <= 0 then
        return acc
    end
    return tc_loop(n - 1, (acc + v) % 9973, v)
end

local tc_odd
local function tc_even(n, v)
    if n == 0 then
        return v
    end
    return tc_odd(n - 1, v)
end
function tc_odd(n, v)
    if n == 0 then
        return (v + 1) % 9973
    end
    return tc_even(n - 1, v)
end

local tc_callable = setmetatable({}, {
    __call = function(_, a, b)
        return F(a, b, 0)
    end,
})

local function tc_via_call(a, b)
    return tc_callable(a, b)
end

local function tc_vararg(...)
    return select(2, ...)
end

local function tc_forward(...)
    return tc_vararg(0, ...)
end

local function tc_missing(a, b, c, d)
    return (a + (b or 0) + (c or 0) + (if d == nil then 0 else 1)) % 9973
end

local function tc_fewer(a)
    return tc_missing(a)
end

local function tc_raise(v)
    return error({ v = v })
end

local function tc_pcall(v)
    return pcall(tc_raise, v)
end

local function tc_caught(v)
    local _, e = tc_pcall(v)
    return e.v
end

local tc_lookup = setmetatable({}, {
    __index = function(t, k)
        return rawget(t, "missing") or F(k, 1, 1)
    end,
})

local function tc_index(v)
    return tc_lookup[v]
end

local function tc_unpack(a, b)
    return table.unpack({ a, b })
end

local function tc_first(a, b)
    return (tc_unpack(a, b))
end

local function tc_yield_inner()
    return coroutine.yield()
end

local function tc_yield(v)
    if coroutine.isyieldable() then
        return (v + select("#", tc_yield_inner())) % 9973
    end
    return v
end

local function tc_wrap(v)
    return coroutine.wrap(function(x)
        return F(x, 2, 3)
    end)(v)
end

local function tc_closes(v)
    local fs = {}
    for i = 1, 3 do
        local x = (v + i) % 9973
        fs[i] = function()
            return x
        end
    end
    local y = v
    local g = function()
        return (fs[1]() + fs[3]() + y) % 9973
    end
    return (function(f)
        return f()
    end)(g)
end

local TC = { k = 3 }
function TC:step(n, v)
    if n <= 0 then
        return (v + self.k) % 9973
    end
    return self:step(n - 1, v)
end

local function tc_method(n, v)
    return TC:step(n, v)
end

local function tc_select(v)
    return (select("#", tc_vararg(v, v, v)) + v) % 9973
end

-- reads every frame below it, the ones tail calls replaced included, and gives back `v`
local function tc_probe(v)
    local _ = debug.traceback()
    for level = 1, 12 do
        local _ = debug.info(level, "slnaf")
    end
    return v
end

local function tc_probed(n, v)
    if n <= 0 then
        return tc_probe(v)
    end
    return tc_probed(n - 1, v)
end
]====]

local function call1(name: string, gen: Gen, depth: number, model: (number) -> number): Expr
    const a = gen:expr(depth + 1)
    return core.expr_of(`{name}({a.code})`, function(env)
        return model(a.eval(env))
    end)
end

local function loop(gen: Gen, depth: number): Expr
    const n = gen.rng:pick({ 0, 1, 7, 300, 20000 })
    const a = gen:expr(depth + 1)
    return core.expr_of(`tc_loop({n}, 0, {a.code})`, function(env)
        return (n * a.eval(env)) % 9973
    end)
end

local function mutual(gen: Gen, depth: number): Expr
    const n = gen.rng:pick({ 0, 1, 2, 9, 5001 })
    const a = gen:expr(depth + 1)
    return core.expr_of(`tc_even({n}, {a.code})`, function(env)
        const v = a.eval(env)
        return if n % 2 == 0 then v else (v + 1) % 9973
    end)
end

local function via_call(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    return core.expr_of(`tc_via_call({a.code}, {b.code})`, function(env)
        const x = a.eval(env)
        const y = b.eval(env)
        core.push(env, "F")
        return (x * 7 + y * 3) % 9973
    end)
end

local function forward(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    return core.expr_of(`(tc_forward({a.code}, 1, 2))`, function(env)
        return a.eval(env)
    end)
end

local function index_traced(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    return core.expr_of(`tc_index({a.code})`, function(env)
        const v = a.eval(env)
        core.push(env, "F")
        return (v * 7 + 4) % 9973
    end)
end

local function first(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    return core.expr_of(`tc_first({a.code}, {b.code})`, function(env)
        const x = a.eval(env)
        b.eval(env)
        return x
    end)
end

local function wrap(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    return core.expr_of(`tc_wrap({a.code})`, function(env)
        const v = a.eval(env)
        core.push(env, "F")
        return (v * 7 + 9) % 9973
    end)
end

local function method(gen: Gen, depth: number): Expr
    const n = gen.rng:pick({ 0, 3, 4000 })
    const a = gen:expr(depth + 1)
    return core.expr_of(`tc_method({n}, {a.code})`, function(env)
        return (a.eval(env) + 3) % 9973
    end)
end

local function probed(gen: Gen, depth: number): Expr
    const n = gen.rng:pick({ 0, 2, 50 })
    const a = gen:expr(depth + 1)
    return core.expr_of(`tc_probed({n}, {a.code})`, a.eval)
end

local function select_count(gen: Gen, depth: number): Expr
    return call1("tc_select", gen, depth, function(v)
        return (v + 2) % 9973
    end)
end

return {
    name = "tail_calls",
    fflags = { "DebugLuwuProperTailCalls", "LuwuNoFenv" },
    prelude = PRELUDE,
    expressions = {
        loop,
        mutual,
        via_call,
        forward,
        function(gen: Gen, depth: number): Expr
            return call1("tc_fewer", gen, depth, function(v)
                return v
            end)
        end,
        function(gen: Gen, depth: number): Expr
            return call1("tc_caught", gen, depth, function(v)
                return v
            end)
        end,
        index_traced,
        first,
        function(gen: Gen, depth: number): Expr
            return call1("tc_yield", gen, depth, function(v)
                return v
            end)
        end,
        wrap,
        function(gen: Gen, depth: number): Expr
            return call1("tc_closes", gen, depth, function(v)
                return ((v + 1) % 9973 + (v + 3) % 9973 + v) % 9973
            end)
        end,
        method,
        select_count,
        probed,
    },
}
