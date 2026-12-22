--[=[
    Type annotations that the values don't always match. The compiler turns annotations on parameters and locals into
    type info, and native code specializes on it, so a number annotation that receives a digit string, or a table
    annotation that receives a number, has to fall back instead of reading the value as the annotated type.

    Strings hold the digits of a model value, so `tonumber` and arithmetic coercion give the value back either way.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr

const wrap = core.wrap

--- An operand as a number or as its digit string, whatever the annotation says.
local function loosely(gen: Gen, code: string): string
    return if gen.rng:int(1, 2) == 1 then code else `tostring({code})`
end

--- A closure with annotated parameters, called with values that may not match them.
local function parameters(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    const c = gen:expr(depth + 1)
    const p = gen:fresh("ap")
    const q = gen:fresh("aq")
    const t = gen:fresh("at")
    const tabled = gen.rng:int(1, 2) == 1
    const third = if tabled then `\{ v = {c.code} }` else c.code
    const read = if tabled then `{t}.v` else `{t}`
    const body = `return ({p} + {q} * 2 + {read} * 3) % 9973`
    const code = `(function({p}: number, {q}: string, {t}: \{ v: number }) {body} end)({loosely(gen, a.code)}, {loosely(gen, b.code)}, {third})`
    return core.expr_of(code, function(env)
        const x = a.eval(env)
        const y = b.eval(env)
        const z = c.eval(env)
        return wrap(x + y * 2 + z * 3)
    end)
end

--- Annotated locals and vector math: `local v: vector` holding a number until it's assigned a vector.
local function locals(gen: Gen, depth: number): Expr
    local a: Expr
    local b: Expr
    core.in_function(gen, function()
        gen.returnable = false
        a = gen:expr(depth + 1)
        b = gen:expr(depth + 1)
    end)
    const x = gen:fresh("ax")
    const y = gen:fresh("ay")
    const v = gen:fresh("av")
    const i = gen:fresh("ai")
    const lines = {
        `(function()`,
        `    local {x}: number = {loosely(gen, a.code)}`,
        `    local {y}: string = {loosely(gen, b.code)}`,
        `    local {v}: vector = {x} :: any`,
        `    for {i} = 1, 2 do`,
        `        {v} = if {i} == 2 then vector.create(tonumber({x}), tonumber({y}), 0) else {v}`,
        `    end`,
        `    return ({x} + {y} + {v}.x + {v}.y) % 9973`,
        `end)()`,
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        const m = a.eval(env)
        const n = b.eval(env)
        return wrap(m + n + m + n)
    end)
end

return {
    name = "annotated",
    expressions = {
        parameters,
        parameters,
        locals,
    },
}
