--[=[
    Destructuring (rfcs/destructuring.md): record patterns `.{a, b as c, d.{e}}`, array patterns `.[a, b]`, nesting,
    patterns in `for` loops, and restructuring `.{a, b}` in expressions.

    Each pattern comes with a table constructor of the same shape, built from generated expressions. The constructor
    runs its expressions in source order, then the pattern binds names, so the model evaluates the leaves in that order
    and gives each bound name its leaf's value.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr
type Stmt = core.Stmt
type Env = core.Env

--[=[
    A pattern and the value it reads, built together. A leaf binds one name to one generated expression; a record or
    an array holds sub-patterns under keys or positions.
]=]
type Shape = {
    kind: "Leaf" | "Record" | "Array",
    --- for a leaf: the generated expression it reads, and the name it binds
    expr: Expr?,
    name: string?,
    --- for a record or an array: the parts, in order
    parts: { Part },
}

--- One part of a record or array: its key (records only), the pattern under it, and whether the key is also bound.
type Part = {
    key: string,
    shape: Shape,
    --- `key.{...}`: a nested record that binds `key` to the whole record too
    binds_key: boolean,
}

--- The deepest a pattern nests.
const MAX_PATTERN_DEPTH = 2

local function leaf_shape(gen: Gen, depth: number): Shape
    return {
        kind = "Leaf",
        expr = gen:expr(depth + 1),
        name = gen:fresh("p"),
        parts = {},
    }
end

local function shape(gen: Gen, depth: number, nesting: number): Shape
    const kind = if gen.rng:chance(0.75) then "Record" else "Array"
    const parts: { Part } = {}
    for _ = 1, gen.rng:int(1, 3) do
        const nested = nesting < MAX_PATTERN_DEPTH and gen.rng:chance(0.3)
        const sub = if nested then shape(gen, depth, nesting + 1) else leaf_shape(gen, depth)
        table.insert(parts, {
            key = gen:fresh("k"),
            shape = sub,
            binds_key = kind == "Record" and sub.kind == "Record" and gen.rng:chance(0.5),
        })
    end
    return {
        kind = kind,
        parts = parts,
    }
end

--- The pattern's code. A leaf under a record binds its own name with `as` when it differs from the key.
local function pattern_code(s: Shape): string
    const pieces = {}
    for _, part in s.parts do
        const sub = part.shape
        local piece: string
        if sub.kind == "Leaf" then
            piece = if s.kind == "Record" then `{part.key} as {sub.name}` else assert(sub.name)
        elseif s.kind == "Record" and part.binds_key then
            piece = `{part.key}{pattern_code(sub)}`
        elseif s.kind == "Record" then
            piece = `{part.key} as {pattern_code(sub)}`
        else
            piece = pattern_code(sub)
        end
        table.insert(pieces, piece)
    end
    const joined = table.concat(pieces, ", ")
    return if s.kind == "Record" then `.\{{joined}}` else `.[{joined}]`
end

--- The table constructor the pattern reads.
local function value_code(s: Shape): string
    if s.kind == "Leaf" then
        return assert(s.expr).code
    end
    const pieces = {}
    for _, part in s.parts do
        const inner = value_code(part.shape)
        table.insert(pieces, if s.kind == "Record" then `{part.key} = {inner}` else inner)
    end
    return "{ " .. table.concat(pieces, ", ") .. " }"
end

--- Every name the pattern binds, in order.
local function bound_names(s: Shape, into: { string })
    for _, part in s.parts do
        if part.binds_key then
            table.insert(into, part.key)
        end
        if part.shape.kind == "Leaf" then
            table.insert(into, assert(part.shape.name))
        else
            bound_names(part.shape, into)
        end
    end
end

--- The model: evaluates the leaves in source order and records each leaf name's value.
local function evaluate(env: Env, s: Shape, values: { [string]: number })
    for _, part in s.parts do
        if part.shape.kind == "Leaf" then
            values[assert(part.shape.name)] = assert(part.shape.expr).eval(env)
        else
            evaluate(env, part.shape, values)
        end
    end
end

--- Binds a pattern in the generator's scope. Keys bound to whole records aren't model values, so they stay out.
local function bind_leaves(gen: Gen, s: Shape)
    const names = {}
    bound_names(s, names)
    for _, name in names do
        if string.sub(name, 1, 1) == "p" then
            gen:bind(name)
        end
    end
end

--- `local <pattern> = <constructor>` or `const`.
local function destructure(gen: Gen, depth: number): Stmt
    const s = shape(gen, depth, 1)
    bind_leaves(gen, s)
    const keyword = if gen.rng:chance(0.5) then "local" else "const"
    return core.stmt_of(`{keyword} {pattern_code(s)} = {value_code(s)}`, function(env)
        const values = {}
        evaluate(env, s, values)
        for name, v in values do
            env.vars[name] = v
        end
    end)
end

--- `for _, <pattern> in { <constructor>, <constructor> } do ... end`, with `break` and `continue` in the body.
local function destructure_loop(gen: Gen, depth: number): Stmt
    -- every item has the same pattern, so build one shape and a fresh set of leaves per item
    const template = shape(gen, depth, 1)
    const items: { Shape } = {}
    for _ = 1, gen.rng:int(0, 3) do
        local function refill(s: Shape): Shape
            if s.kind == "Leaf" then
                return {
                    kind = "Leaf",
                    expr = gen:expr(depth + 1),
                    name = s.name,
                    parts = {},
                }
            end
            const parts = {}
            for _, part in s.parts do
                table.insert(parts, {
                    key = part.key,
                    shape = refill(part.shape),
                    binds_key = part.binds_key,
                })
            end
            return {
                kind = s.kind,
                parts = parts,
            }
        end
        table.insert(items, refill(template))
    end

    const saved = gen:scope()
    gen.breakable = true
    bind_leaves(gen, template)
    const body = gen:block(depth + 1, 3)
    gen:restore(saved)

    const values_code = {}
    for _, item in items do
        table.insert(values_code, value_code(item))
    end
    const source = core.indent(table.concat(values_code, ", "), 1)
    const code = `for _, {pattern_code(template)} in \{ {source} } do\n    {core.indent(body.code, 1)}\nend`

    return core.stmt_of(code, function(env)
        const all_values = {}
        for _, item in items do
            const values = {}
            evaluate(env, item, values)
            table.insert(all_values, values)
        end
        for _, values in all_values do
            for name, v in values do
                env.vars[name] = v
            end
            const signal = core.catch(env, { Break = true, Continue = true }, function()
                body.exec(env)
            end)
            if signal and signal.kind == "Break" then
                break
            end
        end
    end)
end

--- `(.{a, b}).b`: restructuring builds a table with a field for each local.
local function restructure(gen: Gen, depth: number): Expr?
    if #gen.vars < 1 then
        return nil
    end
    const names = {}
    const seen = {}
    for _ = 1, gen.rng:int(1, 3) do
        const name = gen.rng:pick(gen.vars)
        if not seen[name] then
            seen[name] = true
            table.insert(names, name)
        end
    end
    const read = gen.rng:pick(names)
    return core.expr_of(`(.\{{table.concat(names, ", ")}}).{read}`, function(env)
        return (assert(env.vars[read]))
    end)
end

return {
    name = "destructuring",
    luwu = true,
    fflags = { "LuwuDestructuring" },
    expressions = {
        restructure,
    },
    statements = {
        destructure,
        destructure,
        destructure_loop,
    },
}
