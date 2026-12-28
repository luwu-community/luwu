--[=[
    `try` expressions (rfcs/error-handling): `try e` gives an `Ok` holding `e`'s value or an `Err` holding the error it
    raised, from `error`, from deep in a call chain or after a yield. Indexing `nil` is a bug, which passes a `try` and
    reaches the `pcall` around it.

    `fztry_or(try e, fallback)` reads the `Ok`'s value or gives `fallback`, which is an argument and so always runs. The
    model evaluates `e` up to where it raises, keeping the ticks before the error, then the fallback.

    Half the tried expressions can leave the `try` with `break`, `continue`, `give` or `return` (from a `do` expression
    or an early exit inside them). The model raises its signal through the `try` unchanged. With proper tail calls on, a
    `return f()` there is a plain call: the range has to catch what `f` raises.

    `catch` arms and `try const x = e then` are generated as expressions and statements. The tried
    call is `fztry_raise(v)`. It returns `v` or raises an error that holds it. An arm gets `v` back from the error with
    `fztry_code`.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr
type Stmt = core.Stmt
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

-- raises a string when `v % 5` is 0 and a table when it is 1
local function fztry_raise(v)
    if v % 5 == 0 then
        error("failed with " .. v, 0)
    elseif v % 5 == 1 then
        error({ code = v })
    end
    return v
end

-- the number `fztry_raise` was given, from the error it raised
local function fztry_code(e)
    if type(e) == "string" then
        return tonumber(string.match(e, "%d+$"))
    end
    return e.code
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

--- What `fztry_raise(v)` does with a value: raises a string or a table, or returns.
type Outcome = "Text" | "Table" | "Returned"

local function outcome_of(v: number): Outcome
    const remainder = v % 5
    if remainder == 0 then
        return "Text"
    elseif remainder == 1 then
        return "Table"
    end
    return "Returned"
end

--- A `catch` arm's pattern and guard: the code from `catch` to before `then`, and whether it takes a failure.
type Head = {
    code: string,
    takes: (env: Env, outcome: Outcome) -> boolean,
}

--- Writes `catch const e` for the last arm. Any other arm tests for a string or a table and can have a `when` guard.
local function catch_head(gen: Gen, depth: number, name: string, last: boolean): Head
    if last then
        return {
            code = `catch const {name}`,
            takes = function()
                return true
            end,
        }
    end

    const wanted: Outcome = if gen.rng:chance(0.5) then "Text" else "Table"
    const pattern = `catch {name} is {if wanted == "Text" then "string" else "table"}`
    if gen.rng:chance(0.5) then
        return {
            code = pattern,
            takes = function(_, outcome)
                return outcome == wanted
            end,
        }
    end

    const guard = gen:expr(depth + 1)
    const modulus = gen.rng:int(2, 3)
    return {
        code = `{pattern} when ({guard.code}) % {modulus} == 0`,
        takes = function(env, outcome)
            return outcome == wanted and guard.eval(env) % modulus == 0
        end,
    }
end

--- A `try` expression with `catch` arms. It gives the tried value itself, or what the arm that took the error gives.
local function catch_expr(gen: Gen, depth: number): Expr
    const tried_value = gen:expr(depth + 1)
    const heads: { Head } = {}
    const values: { Expr } = {}
    const codes = {}
    const count = gen.rng:int(1, 3)
    for i = 1, count do
        const name = gen:fresh("ce")
        const head = catch_head(gen, depth, name, i == count)
        const value = gen:expr(depth + 1)
        table.insert(heads, head)
        table.insert(values, value)
        table.insert(codes, ` {head.code} then (fztry_code({name}) + {value.code}) % 9973`)
    end

    const code = `fztry_id(try fztry_raise({tried_value.code}){table.concat(codes)})`
    return core.expr_of(code, function(env)
        const v = tried_value.eval(env)
        const outcome = outcome_of(v)
        if outcome == "Returned" then
            return v
        end
        for i, head in heads do
            if head.takes(env, outcome) then
                return (v + values[i].eval(env)) % 9973
            end
        end
        error("the last arm takes every failure")
    end)
end

--[=[
    `try const x = e when <guard> then ... else ... catch ... end`, or a `try` statement that only has `catch` arms. The
    blocks can leave the statement with `break`, `continue`, `give`, or `return`.
]=]
local function catch_stmt(gen: Gen, depth: number): Stmt
    const tried_value = gen:expr(depth + 1)
    const saved = gen:scope()

    const binds = gen.rng:chance(0.7)
    const x = gen:fresh("cx")
    const modulus = gen.rng:int(2, 3)
    const guarded = binds and gen.rng:chance(0.5)
    const lines = {}
    local yes: Stmt? = nil
    local no: Stmt? = nil
    if binds then
        gen:bind(x)
        const block = gen:block(depth + 1, 3)
        gen:restore(saved)
        yes = block
        const guard = if guarded then ` when {x} % {modulus} == 0` else ""
        table.insert(lines, `try const {x} = fztry_raise({tried_value.code}){guard} then\n    {core.indent(block.code, 1)}`)
    else
        table.insert(lines, `try fztry_raise({tried_value.code})`)
    end
    if guarded and gen.rng:chance(0.6) then
        const block = gen:block(depth + 1, 2)
        gen:restore(saved)
        no = block
        table.insert(lines, `else\n    {core.indent(block.code, 1)}`)
    end

    const heads: { Head } = {}
    const names: { string } = {}
    const blocks: { Stmt } = {}
    const count = gen.rng:int(1, 3)
    for i = 1, count do
        const name = gen:fresh("ce")
        const head = catch_head(gen, depth, name, i == count)
        const caught = gen:fresh("cv")
        gen:bind(caught)
        const block = gen:block(depth + 1, 2)
        gen:restore(saved)
        table.insert(heads, head)
        table.insert(names, caught)
        table.insert(blocks, block)
        table.insert(lines, `{head.code} then\n    local {caught} = fztry_code({name})\n    {core.indent(block.code, 1)}`)
    end
    table.insert(lines, "end")

    return core.stmt_of(table.concat(lines, "\n"), function(env)
        const v = tried_value.eval(env)
        const outcome = outcome_of(v)
        if outcome == "Returned" then
            env.vars[x] = v
            if yes and (not guarded or v % modulus == 0) then
                yes.exec(env)
            elseif no then
                no.exec(env)
            end
            return
        end
        for i, head in heads do
            if head.takes(env, outcome) then
                env.vars[names[i]] = v
                blocks[i].exec(env)
                return
            end
        end
    end)
end

return {
    name = "try",
    luwu = true,
    fflags = { "DebugLuwuTryExpressions", "DebugLuwuMatchExpressions" },
    prelude = PRELUDE,
    expressions = {
        try_or,
        try_pair,
        kept,
        unwrapped_alias,
        catch_expr,
        catch_expr,
    },
    statements = {
        catch_stmt,
        catch_stmt,
    },
}
