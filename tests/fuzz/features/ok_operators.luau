--[=[
    The `?` operators: `a ? b` gives `b` when `a` isn't ok, `? case` arms bind the value that failed, `x?.k` skips the
    rest of a chain, `x?` tests okness, `x ?= v` assigns only when `x` isn't ok, and `a ? break`, `a ? continue`,
    `a ? return v` and `a ? give v` leave the code around them when `a` isn't ok.

    `fzok_maybe(v, m)` gives `nil` when `v` is a multiple of `m`, so every operand is ok or not depending on values the
    model knows. `fzok_box` gives a class object whose private `__ok` field decides instead, which takes the object
    path of the ok test. The right side runs only when the left isn't ok, and the model checks that through the ticks.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr
type Stmt = core.Stmt
type Env = core.Env

const PRELUDE = [====[
local function fzok_maybe(v, m)
    if v % m == 0 then
        return nil
    end
    return v
end

local function fzok_table(v, m)
    if v % m == 0 then
        return nil
    end
    return { k = v }
end

class FzokBox
    public value
    private __ok
end

local function fzok_box(v, m)
    return FzokBox { value = v, __ok = v % m ~= 0 }
end
]====]

--- An operand that's ok or not: its code, and its model giving the value or nil when it isn't ok.
type Operand = {
    code: string,
    eval: (env: Env) -> number?,
}

local function maybe(gen: Gen, depth: number): Operand
    const value = gen:expr(depth + 1)
    const modulus = gen.rng:int(2, 4)
    return {
        code = `fzok_maybe({value.code}, {modulus})`,
        eval = function(env)
            const v = value.eval(env)
            return if v % modulus == 0 then nil else v
        end,
    }
end

--- `a ? b`
local function coalesce(gen: Gen, depth: number): Expr
    const left = maybe(gen, depth)
    const right = gen:expr(depth + 1)
    return core.expr_of(`({left.code} ? {right.code})`, function(env)
        return left.eval(env) or right.eval(env)
    end)
end

--- `a ? case e then b`, or with a guard and an `else`
local function case_arms(gen: Gen, depth: number): Expr
    const left = maybe(gen, depth)
    const name = gen:fresh("e")
    const first = gen:expr(depth + 1)
    if gen.rng:int(1, 2) == 1 then
        return core.expr_of(`({left.code} ? case {name} then {first.code})`, function(env)
            return left.eval(env) or first.eval(env)
        end)
    end

    const guard = gen:expr(depth + 1)
    const modulus = gen.rng:int(2, 3)
    const second = gen:expr(depth + 1)
    const code = `({left.code} ? case {name} when ({guard.code}) % {modulus} == 0 then {first.code} else {second.code})`
    return core.expr_of(code, function(env)
        const v = left.eval(env)
        if v then
            return v
        end
        return if guard.eval(env) % modulus == 0 then first.eval(env) else second.eval(env)
    end)
end

--- `t?.k ? b`: the chain gives nil when `t` isn't ok
local function chain(gen: Gen, depth: number): Expr
    const value = gen:expr(depth + 1)
    const modulus = gen.rng:int(2, 4)
    const right = gen:expr(depth + 1)
    return core.expr_of(`(fzok_table({value.code}, {modulus})?.k ? {right.code})`, function(env)
        const v = value.eval(env)
        if v % modulus ~= 0 then
            return v
        end
        return right.eval(env)
    end)
end

--- `if a? then b else c`: postfix `?` is true when `a` is ok
local function postfix(gen: Gen, depth: number): Expr
    const left = maybe(gen, depth)
    const yes = gen:expr(depth + 1)
    const no = gen:expr(depth + 1)
    return core.expr_of(`(if {left.code}? then {yes.code} else {no.code})`, function(env)
        return if left.eval(env) then yes.eval(env) else no.eval(env)
    end)
end

--- an object whose private `__ok` decides
local function boxed(gen: Gen, depth: number): Expr
    const value = gen:expr(depth + 1)
    const modulus = gen.rng:int(2, 4)
    const right = gen:expr(depth + 1)
    const code = `(fzok_box({value.code}, {modulus}) ? FzokBox \{ value = {right.code}, __ok = true }).value`
    return core.expr_of(code, function(env)
        const v = value.eval(env)
        if v % modulus ~= 0 then
            return v
        end
        return right.eval(env)
    end)
end

--- `a ? break`, `a ? continue`, `a ? return b` or `a ? give b`, wherever they can leave
local function leave(gen: Gen, depth: number): Expr?
    const options: { core.SignalKind } = {}
    if gen.returnable then
        table.insert(options, "Return")
    end
    if gen.breakable then
        table.insert(options, "Break")
        table.insert(options, "Continue")
    end
    if gen.giveable then
        table.insert(options, "Give")
    end

    if #options == 0 then
        return nil
    end

    const left = maybe(gen, depth)
    const kind = gen.rng:pick(options)
    if kind == "Break" or kind == "Continue" then
        const word = if kind == "Break" then "break" else "continue"
        return core.expr_of(`({left.code} ? {word})`, function(env)
            return left.eval(env) or core.raise(env, kind, 0)
        end)
    end

    const word = if kind == "Return" then "return" else "give"
    const value = gen:expr(depth + 1)
    return core.expr_of(`({left.code} ? {word} {value.code})`, function(env)
        return left.eval(env) or core.raise(env, kind, value.eval(env))
    end)
end

--- `local q = a` then `q ?= b`
local function assign_if_not_ok(gen: Gen, depth: number): Stmt
    const left = maybe(gen, depth)
    const right = gen:expr(depth + 1)
    const name = gen:fresh("q")
    gen:bind(name)
    return core.stmt_of(`local {name} = {left.code}\n{name} ?= {right.code}`, function(env)
        env.vars[name] = left.eval(env) or right.eval(env)
    end)
end

return {
    name = "ok_operators",
    luwu = true,
    fflags = { "DebugLuwuOkOperators", "DebugLuwuTryExpressions", "DebugLuwuMatchExpressions", "LuwuClasses" },
    prelude = PRELUDE,
    expressions = {
        coalesce,
        case_arms,
        chain,
        postfix,
        boxed,
        leave,
        leave,
    },
    statements = {
        assign_if_not_ok,
    },
}
