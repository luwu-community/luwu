--[=[
    Leave-first guards (rfcs/control-flow/guards.md): `return v if c`, `break if c`, `continue if c` and `give v if c`,
    and the condition-first forms `x or return v` as a statement and `const y = x or return v` as a binding.

    A guard's condition is `(e) % m == 0` over a generated expression, so it holds for some values and not others. The
    condition-first forms read `(if (e) % m == 0 then nil else f)`, which is nil exactly when the guard leaves. The model
    evaluates the condition first, then the leave's value only when it leaves, like the code does.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr
type Stmt = core.Stmt
type Env = core.Env

--- The leaves a guard can take where it's generated: `return` in a function, `break` and `continue` in a loop, `give`
--- in a `do` expression
local function leaves_here(gen: Gen): { core.SignalKind }
    const kinds: { core.SignalKind } = {}
    if gen.returnable then
        table.insert(kinds, "Return")
    end
    if gen.breakable then
        table.insert(kinds, "Break")
        table.insert(kinds, "Continue")
    end
    if gen.giveable then
        table.insert(kinds, "Give")
    end
    return kinds
end

--- The keyword a leave is written with
const LEAVE_WORDS: { [core.SignalKind]: string } = {
    Return = "return",
    Break = "break",
    Continue = "continue",
    Give = "give",
}

--- `return v if c`, `break if c`, `continue if c` or `give v if c`
local function leave_guard(gen: Gen, depth: number): Stmt?
    const kinds = leaves_here(gen)
    if #kinds == 0 then
        return nil
    end

    const kind = gen.rng:pick(kinds)
    const takes_value = kind == "Return" or kind == "Give"
    const value = if takes_value then gen:expr(depth + 1) else nil
    const condition = gen:expr(depth + 1)
    const modulus = gen.rng:int(2, 4)

    const word = LEAVE_WORDS[kind]
    const leave_code = if value then `{word} {value.code}` else word
    const code = `{leave_code} if ({condition.code}) % {modulus} == 0`

    return core.stmt_of(code, function(env)
        if condition.eval(env) % modulus == 0 then
            core.raise(env, kind, if value then value.eval(env) else 0)
        end
    end)
end

--- `guards_id(if (e) % m == 0 then nil else f) or return v`, a statement that leaves when the left side is nil. The
--- call starts the statement: one starting with `(` would read as a call of the statement before.
local function or_leave(gen: Gen, depth: number): Stmt?
    const kinds = leaves_here(gen)
    if #kinds == 0 then
        return nil
    end

    const kind = gen.rng:pick(kinds)
    const takes_value = kind == "Return" or kind == "Give"
    const test = gen:expr(depth + 1)
    const otherwise = gen:expr(depth + 1)
    const value = if takes_value then gen:expr(depth + 1) else nil
    const modulus = gen.rng:int(2, 4)

    const word = LEAVE_WORDS[kind]
    const leave_code = if value then `{word} {value.code}` else word
    const code = `guards_id(if ({test.code}) % {modulus} == 0 then nil else {otherwise.code}) or {leave_code}`

    return core.stmt_of(code, function(env)
        if test.eval(env) % modulus == 0 then
            core.raise(env, kind, if value then value.eval(env) else 0)
        end
        otherwise.eval(env)
    end)
end

--- `const y = (if (e) % m == 0 then nil else f) or return v`, which binds `y` for the statements after it
local function bind_or_leave(gen: Gen, depth: number): Stmt?
    const kinds = leaves_here(gen)
    if #kinds == 0 then
        return nil
    end

    const kind = gen.rng:pick(kinds)
    const takes_value = kind == "Return" or kind == "Give"
    const test = gen:expr(depth + 1)
    const otherwise = gen:expr(depth + 1)
    const value = if takes_value then gen:expr(depth + 1) else nil
    const modulus = gen.rng:int(2, 4)
    const name = gen:fresh("g")
    gen:bind(name)

    const word = LEAVE_WORDS[kind]
    const leave_code = if value then `{word} {value.code}` else word
    const code = `const {name} = (if ({test.code}) % {modulus} == 0 then nil else {otherwise.code}) or {leave_code}`

    return core.stmt_of(code, function(env)
        if test.eval(env) % modulus == 0 then
            core.raise(env, kind, if value then value.eval(env) else 0)
        end
        env.vars[name] = otherwise.eval(env)
    end)
end

return {
    name = "guards",
    luwu = true,
    fflags = { "LuwuIfLocal", "LuwuDoExpr" },
    prelude = "local function guards_id(v)\n    return v\nend\n",
    statements = {
        leave_guard,
        leave_guard,
        or_leave,
        bind_or_leave,
    },
}
