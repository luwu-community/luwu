--[=[
    Local functions with parameters, called directly, so `-O2` inlines them. Arguments are sometimes constants, which
    the compiler folds into the inlined body (a parameter given a constant has no register), and the body holds any
    generated code, so every feature's code gets inlined with constant and computed parameters. Each function is
    called twice with different arguments, and sometimes once more through a local alias that blocks inlining.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr
type Stmt = core.Stmt
type Env = core.Env

--- An argument: a constant the compiler can fold, or any generated expression
local function argument(gen: Gen, depth: number): Expr
    if gen.rng:chance(0.4) then
        const value = gen.rng:int(0, 99)
        return core.expr_of(tostring(value), function()
            return value
        end)
    end
    return gen:expr(depth + 1)
end

local function inlined(gen: Gen, depth: number): Expr
    const f = gen:fresh("fi")
    const p = gen:fresh("ip")
    const q = gen:fresh("iq")

    local body: Stmt
    local result: Expr
    core.in_function(gen, function()
        gen:bind(p)
        gen:bind(q)
        body = gen:block(depth + 1, 2)
        result = gen:expr(depth + 1)
    end)

    -- the calls run inside a function of their own, so nothing in the arguments may leave it
    const args: { Expr } = {}
    core.in_function(gen, function()
        gen.returnable = false
        for i = 1, 4 do
            args[i] = argument(gen, depth)
        end
    end)

    const aliased = gen.rng:chance(0.3)
    const alias = gen:fresh("fa")
    const third = if aliased then ` + {alias}({args[2].code}, {args[1].code})` else ""
    const lines = {
        "(function()",
        `    local function {f}({p}, {q})`,
        `        {core.indent(body.code, 2)}`,
        `        return {core.indent(result.code, 2)}`,
        "    end",
    }
    if aliased then
        table.insert(lines, `    local {alias} = if tick(0) == nil then {f} else {f}`)
    end
    table.insert(lines, `    return ({f}({args[1].code}, {args[2].code}) + {f}({args[3].code}, {args[4].code}){third}) % 9973`)
    table.insert(lines, "end)()")

    --- the model of one call: the body's `return` or the result
    local function call(env: Env, a: number, b: number): number
        env.vars[p] = a
        env.vars[q] = b
        local value = 0
        const returned = core.catch_return(env, function()
            body.exec(env)
            value = result.eval(env)
        end)
        return returned or value
    end

    return core.expr_of(table.concat(lines, "\n"), function(env)
        local total = 0
        if aliased then
            core.push(env, "0")
        end
        const a1 = args[1].eval(env)
        const a2 = args[2].eval(env)
        total += call(env, a1, a2)
        const a3 = args[3].eval(env)
        const a4 = args[4].eval(env)
        total += call(env, a3, a4)
        if aliased then
            const b2 = args[2].eval(env)
            const b1 = args[1].eval(env)
            total += call(env, b2, b1)
        end
        return total % 9973
    end)
end

return {
    name = "inlining",
    fflags = {},
    expressions = {
        inlined,
    },
}
