--[=[
    Statement forms of expressive control flow (rfcs/control-flow): `x or return v`, `x and break` and `x or continue`
    as statements, `while const x = e when <guard> do` loops, and comprehension items that accumulate into a key
    (`give [k] += v`). The compiler lowers each of these through code of its own rather than through the expression forms
    the other generators write.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr
type Stmt = core.Stmt
type Env = core.Env

-- A statement starting with `(` would continue the call on the line before it, so leave statements start with a call
const PRELUDE = [====[
local function FzIs(b)
    return b
end
]====]

--- `(c % m == 0) or return v`, `... and break` or `... or continue`, wherever the exit can leave
local function leave_statement(gen: Gen, depth: number): Stmt?
    const options: { core.SignalKind } = {}
    if gen.returnable then
        table.insert(options, "Return")
    end
    if gen.breakable then
        table.insert(options, "Break")
        table.insert(options, "Continue")
    end
    if #options == 0 then
        return nil
    end

    const condition = gen:expr(depth + 1)
    const modulus = gen.rng:int(2, 4)
    const kind = gen.rng:pick(options)
    if kind == "Return" then
        const value = gen:expr(depth + 1)
        -- `x or return v` leaves when x is false
        return core.stmt_of(`FzIs(({condition.code}) % {modulus} == 0) or return {value.code}`, function(env)
            if condition.eval(env) % modulus ~= 0 then
                core.raise(env, "Return", value.eval(env))
            end
        end)
    end

    -- `x and break` leaves when x is true, `x or continue` when it's false
    const leaves_when_true = kind == "Break"
    const word = if kind == "Break" then "and break" else "or continue"
    return core.stmt_of(`FzIs(({condition.code}) % {modulus} == 0) {word}`, function(env)
        const holds = condition.eval(env) % modulus == 0
        if holds == leaves_when_true then
            core.raise(env, kind, 0)
        end
    end)
end

--- `while const x = <next or nil> when (x + g) % 3 ~= 0 do` summing the values it binds, in a closure
local function while_const(gen: Gen, depth: number): Expr
    local start: Expr
    local guard: Expr
    core.in_function(gen, function()
        gen.returnable = false
        start = gen:expr(depth + 1)
        guard = gen:expr(depth + 1)
    end)
    const limit = gen.rng:int(0, 5)
    const n = gen:fresh("wn")
    const x = gen:fresh("wx")
    const acc = gen:fresh("wa")
    const lines = {
        "(function()",
        `    local {n} = 0`,
        `    local {acc} = 0`,
        `    while const {x} = if {n} < {limit} then {n} + {core.indent(start.code, 2)} else nil`,
        `        when ({x} + {core.indent(guard.code, 2)}) % 3 ~= 0`,
        "    do",
        `        {n} += 1`,
        `        {acc} = ({acc} + {x}) % 9973`,
        "    end",
        `    return ({acc} + {n}) % 9973`,
        "end)()",
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        local count = 0
        local sum = 0
        while count < limit do
            const value = count + start.eval(env)
            if (value + guard.eval(env)) % 3 == 0 then
                break
            end
            count += 1
            sum = (sum + value) % 9973
        end
        return (sum + count) % 9973
    end)
end

--- `{ for i = 1, k give [i % 3] += v }`, or `-=`, read back from three keys
local function accumulated(gen: Gen, depth: number): Expr
    local item: Expr
    core.in_function(gen, function()
        gen.returnable = false
        item = gen:expr(depth + 1)
    end)
    const count = gen.rng:int(0, 5)
    const op = gen.rng:pick({ "+=", "-=" })
    const t = gen:fresh("ct")
    const i = gen:fresh("ci")
    const lines = {
        "(function()",
        `    local {t} = \{ for {i} = 1, {count} give [{i} % 3] {op} {core.indent(item.code, 2)} }`,
        `    return (({t}[0] or 0) + ({t}[1] or 0) * 2 + ({t}[2] or 0) * 3) % 9973`,
        "end)()",
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        const totals: { [number]: number } = {}
        for k = 1, count do
            const v = item.eval(env)
            const key = k % 3
            const current = totals[key]
            -- an absent key stores the value itself, negated for -=
            if current == nil then
                totals[key] = if op == "+=" then v else -v
            else
                totals[key] = if op == "+=" then current + v else current - v
            end
        end
        return ((totals[0] or 0) + (totals[1] or 0) * 2 + (totals[2] or 0) * 3) % 9973
    end)
end

return {
    name = "leaves",
    luwu = true,
    fflags = { "LuwuDoExpr", "LuwuIfLocal", "LuwuTableComprehensions" },
    prelude = PRELUDE,
    expressions = {
        while_const,
        accumulated,
    },
    statements = {
        leave_statement,
        leave_statement,
    },
}
