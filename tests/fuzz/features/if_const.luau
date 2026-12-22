--[=[
    `if const` with `when` guards, and `when` filters on `for` loops (rfcs/control-flow).

    `if const x = e when <guard> when const y = f when <guard> then` binds and tests left to right and stops at the
    first clause that fails, so the model evaluates the clauses in that order and only as far as they pass. A binding
    to a number is always truthy, and a binding to `nil` never is.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr
type Stmt = core.Stmt
type Env = core.Env

--- One clause after `if`: a binding or a guard, with the code it adds and its model.
type Clause = {
    code: string,
    passes: (env: Env) -> boolean,
}

local function binding_clause(gen: Gen, depth: number, first: boolean): Clause
    const name = gen:fresh("b")
    const keyword = if first then "if const" else "when const"
    if gen.rng:chance(0.2) then
        -- a nil binding fails the clause, and the value isn't evaluated past it
        gen:bind(name)
        return {
            code = `{keyword} {name} = nil`,
            passes = function()
                return false
            end,
        }
    end

    const value = gen:expr(depth + 1)
    gen:bind(name)
    return {
        code = `{keyword} {name} = {value.code}`,
        passes = function(env)
            env.vars[name] = value.eval(env)
            return true
        end,
    }
end

local function guard_clause(gen: Gen, depth: number): Clause
    const value = gen:expr(depth + 1)
    const modulus = gen.rng:int(2, 3)
    return {
        code = `when ({value.code}) % {modulus} == 0`,
        passes = function(env)
            return value.eval(env) % modulus == 0
        end,
    }
end

local function if_const(gen: Gen, depth: number): Stmt
    const saved = gen:scope()
    const clauses = { binding_clause(gen, depth, true) }
    for _ = 1, gen.rng:int(0, 3) do
        if gen.rng:chance(0.6) then
            table.insert(clauses, guard_clause(gen, depth))
        else
            table.insert(clauses, binding_clause(gen, depth, false))
        end
    end
    const yes = gen:block(depth + 1, 3)
    gen:restore(saved)
    const no = gen:block(depth + 1, 2)
    gen:restore(saved)

    const lines = {}
    for _, clause in clauses do
        table.insert(lines, clause.code)
    end
    const conditions = core.indent(table.concat(lines, "\n"), 1)
    const code = `{conditions}\nthen\n    {core.indent(yes.code, 1)}\nelse\n    {core.indent(no.code, 1)}\nend`

    return core.stmt_of(code, function(env)
        for _, clause in clauses do
            if not clause.passes(env) then
                no.exec(env)
                return
            end
        end
        yes.exec(env)
    end)
end

--- `for _, v in { a, b, c } when <guard on v> do ... end`
local function for_when(gen: Gen, depth: number): Stmt
    const items: { Expr } = {}
    for _ = 1, gen.rng:int(0, 4) do
        table.insert(items, gen:expr(depth + 1))
    end

    const name = gen:fresh("w")
    const modulus = gen.rng:int(2, 3)
    const saved = gen:scope()
    gen.breakable = true
    gen:bind(name)
    const body = gen:block(depth + 1, 3)
    gen:restore(saved)

    const codes = {}
    for _, item in items do
        table.insert(codes, item.code)
    end
    const source = core.indent(table.concat(codes, ", "), 1)
    const code = `for _, {name} in \{ {source} } when {name} % {modulus} == 0 do\n    {core.indent(body.code, 1)}\nend`

    return core.stmt_of(code, function(env)
        const values = {}
        for _, item in items do
            table.insert(values, item.eval(env))
        end
        for _, v in values do
            if v % modulus ~= 0 then
                continue
            end
            env.vars[name] = v
            const signal = core.catch(env, { Break = true, Continue = true }, function()
                body.exec(env)
            end)
            if signal and signal.kind == "Break" then
                break
            end
        end
    end)
end

--[=[
    `while const v = <value or nil> when v % m ~= 0 do ... end`: a `when` chain that fails ends the loop. A counter local
    gives the value at most `limit` times and nil after, so the loop always ends.
]=]
local function while_when(gen: Gen, depth: number): Stmt
    const counter = gen:fresh("n")
    const name = gen:fresh("w")
    const limit = gen.rng:int(1, 4)
    const modulus = gen.rng:int(2, 4)
    const value = gen:expr(depth + 1)

    const saved = gen:scope()
    gen.breakable = true
    gen:bind(name)
    const body = gen:block(depth + 1, 3)
    gen:restore(saved)

    const head = `while const {name} = if {counter} < {limit} then {value.code} else nil when {name} % {modulus} ~= 0 do`
    const code = `local {counter} = 0\n{head}\n    {counter} += 1\n    {core.indent(body.code, 1)}\nend`

    return core.stmt_of(code, function(env)
        local count = 0
        while true do
            if count >= limit then
                break
            end
            const v = value.eval(env)
            if v % modulus == 0 then
                break
            end
            count += 1
            env.vars[name] = v
            const signal = core.catch(env, { Break = true, Continue = true }, function()
                body.exec(env)
            end)
            if signal and signal.kind == "Break" then
                break
            end
        end
    end)
end

return {
    name = "if_const",
    luwu = true,
    fflags = { "LuwuIfLocal" },
    statements = {
        if_const,
        if_const,
        for_when,
        while_when,
    },
}
