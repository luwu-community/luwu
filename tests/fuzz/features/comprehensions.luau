--[=[
    Table comprehensions (`{ for ... when ... give ... }`), summed with the prelude's `S` so the result is a value.

    The model builds the same table: the source items are evaluated first, in order, then each kept item's `give`
    expression, so a tick in an item shows when the item ran. Items are expressions only: what `break`, `return` or a
    `give` of an enclosing `do` would mean inside an item isn't generated, so the producer turns those off while it
    generates the item.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr
type Env = core.Env

--- The item expression, generated where nothing can leave the comprehension.
local function item_expr(gen: Gen, depth: number): Expr
    gen.breakable = false
    gen.giveable = false
    gen.returnable = false
    return gen:expr(depth + 1)
end

--- `S({ for _, v in { a, b, c } when v % m == 0 give item })`
local function over_items(gen: Gen, depth: number): Expr
    const sources: { Expr } = {}
    for _ = 1, gen.rng:int(0, 4) do
        table.insert(sources, gen:expr(depth + 1))
    end

    const name = gen:fresh("x")
    const filtered = gen.rng:chance(0.5)
    const modulus = gen.rng:int(2, 3)
    const saved = gen:scope()
    gen:bind(name)
    const item = item_expr(gen, depth)
    gen:restore(saved)

    const codes = {}
    for _, source in sources do
        table.insert(codes, source.code)
    end
    const filter = if filtered then ` when {name} % {modulus} == 0` else ""
    const code = `S(\{ for _, {name} in \{ {table.concat(codes, ", ")} }{filter} give {item.code} })`

    return core.expr_of(code, function(env)
        const values = {}
        for _, source in sources do
            table.insert(values, source.eval(env))
        end
        local sum = 0
        for _, v in values do
            if filtered and v % modulus ~= 0 then
                continue
            end
            env.vars[name] = v
            sum = core.wrap(sum + item.eval(env))
        end
        return sum
    end)
end

--- `S({ for i = 1, n for j = 1, m give item })`, a numeric range with an optional second clause.
local function over_range(gen: Gen, depth: number): Expr
    const outer = gen:fresh("r")
    const inner = gen:fresh("r")
    const outer_last = gen.rng:int(0, 3)
    const nested = gen.rng:chance(0.4)
    const inner_last = gen.rng:int(0, 2)

    const saved = gen:scope()
    gen:bind(outer)
    if nested then
        gen:bind(inner)
    end
    const item = item_expr(gen, depth)
    gen:restore(saved)

    const second = if nested then ` for {inner} = 1, {inner_last}` else ""
    const code = `S(\{ for {outer} = 1, {outer_last}{second} give {item.code} })`

    return core.expr_of(code, function(env)
        local sum = 0
        for i = 1, outer_last do
            env.vars[outer] = i
            if nested then
                for j = 1, inner_last do
                    env.vars[inner] = j
                    sum = core.wrap(sum + item.eval(env))
                end
            else
                sum = core.wrap(sum + item.eval(env))
            end
        end
        return sum
    end)
end

return {
    name = "comprehensions",
    luwu = true,
    fflags = { "LuwuTableComprehensions" },
    expressions = {
        over_items,
        over_range,
    },
}
