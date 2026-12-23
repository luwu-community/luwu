--[=[
    `do` expressions (rfcs/control-flow/do-expressions.md): `do <block> give <value>`, with `give` from anywhere in the
    block, and `break`, `continue` and `return` leaving the `do` and the code around it.

    The model producers nest `do` expressions in every other generator's code, so a `give` can leave a loop inside a
    `do` inside a call's arguments, and the case checks the value and every side effect. The differential cases
    (`support/do_expressions_differential.luau`) compare whole functions with a plain-Luau translation.
]=]

const core = require("../core")
const differential = require("./support/do_expressions_differential")

type Gen = core.Gen
type Expr = core.Expr
type Stmt = core.Stmt
type Env = core.Env

--- How a `do` block ends: the statement that leaves it, and its model.
type Terminator = {
    code: string,
    exec: (env: Env) -> (),
}

--- The statement a `do` body ends with. `give` mostly, and `break`, `continue` or `return` where they can leave.
local function terminator(gen: Gen, depth: number): Terminator
    const options = { "give", "give", "give" }
    if gen.returnable then
        table.insert(options, "return")
    end
    if gen.breakable then
        table.insert(options, "break")
        table.insert(options, "continue")
    end

    const kind = gen.rng:pick(options)
    if kind == "break" or kind == "continue" then
        const signal: core.SignalKind = if kind == "break" then "Break" else "Continue"
        return {
            code = kind,
            exec = function(env)
                core.raise(env, signal, 0)
            end,
        }
    end

    const value = gen:expr(depth + 1)
    const signal: core.SignalKind = if kind == "give" then "Give" else "Return"
    return {
        code = `{kind} {value.code}`,
        exec = function(env)
            core.raise(env, signal, value.eval(env))
        end,
    }
end

--- The body of a `do` expression and its terminator, generated where `give` leaves to that `do`.
local function do_body(gen: Gen, depth: number): (Stmt, Terminator)
    const saved = gen:scope()
    gen.giveable = true
    const body = gen:block(depth + 1, 3)
    const ending = terminator(gen, depth)
    gen:restore(saved)
    return body, ending
end

--- The model of a `do` expression: the value its `give` gives. Other signals leave it.
local function eval_do(env: Env, body: Stmt, ending: Terminator): number
    const signal = core.catch(env, { Give = true }, function()
        body.exec(env)
        ending.exec(env)
    end)
    return assert(signal, "a do expression's body ended without leaving it").value
end

local function do_expression(gen: Gen, depth: number): Expr
    const body, ending = do_body(gen, depth)
    return core.expr_of(`(do\n    {core.indent(body.code, 1)}\n    {core.indent(ending.code, 1)})`, function(env)
        return eval_do(env, body, ending)
    end)
end

--- `local x = do ... give e`, without parentheses: the `do` ends at its terminator.
local function do_local(gen: Gen, depth: number): Stmt
    const body, ending = do_body(gen, depth)
    const name = gen:fresh("d")
    gen:bind(name)
    return core.stmt_of(`local {name} = do\n    {core.indent(body.code, 1)}\n    {core.indent(ending.code, 1)}`, function(env)
        env.vars[name] = eval_do(env, body, ending)
    end)
end

--- `if c then give e end` in a `do` body.
local function early_give(gen: Gen, depth: number): Stmt?
    if not gen.giveable then
        return nil
    end

    const condition = gen:expr(depth + 1)
    const modulus = gen.rng:int(2, 4)
    const value = gen:expr(depth + 1)
    return core.stmt_of(`if ({condition.code}) % {modulus} == 0 then\n    give {core.indent(value.code, 1)}\nend`, function(env)
        if condition.eval(env) % modulus == 0 then
            core.raise(env, "Give", value.eval(env))
        end
    end)
end

return {
    name = "do_expressions",
    luwu = true,
    fflags = { "LuwuDoExpr" },
    expressions = {
        do_expression,
        do_expression,
    },
    statements = {
        do_local,
        early_give,
        early_give,
    },
    cases = {
        differential.differential_case,
    },
}
