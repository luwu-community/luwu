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

--[=[
    `S({ for i = 1, n when i ~= k for j = 1, m give item })`, a numeric range with an optional filter and second clause.

    A long range (up to 70 items, past the compiler's limit of 64) whose filter skips an item makes -O2 try to fold the
    comprehension into constants item by item, and give up part way when an item reads something that isn't constant.
    A `picked` item skips the first index and adds the index to the generated item at one later index: the fold sees a
    node that's unknown for the first item and constant for the next ones, then gives up at that later index.
]=]
local function over_range(gen: Gen, depth: number): Expr
    const outer = gen:fresh("r")
    const inner = gen:fresh("r")
    const long = gen.rng:chance(0.3)
    const outer_last = if long then gen.rng:int(4, 70) else gen.rng:int(0, 3)
    const filtered = gen.rng:chance(0.4)
    const picked = filtered and long and gen.rng:chance(0.6)
    const skipped = if picked then 1 else gen.rng:int(1, 3)
    const also = if picked then gen.rng:int(2, outer_last) else 0
    const nested = not long and gen.rng:chance(0.4)
    const inner_last = gen.rng:int(0, 2)

    const saved = gen:scope()
    gen:bind(outer)
    if nested then
        gen:bind(inner)
    end
    const item = item_expr(gen, depth)
    gen:restore(saved)

    const filter = if filtered then ` when {outer} ~= {skipped}` else ""
    const second = if nested then ` for {inner} = 1, {inner_last}` else ""
    const item_code =
        if picked then
            `(if {outer} == 1 then {item.code} else {outer}) + (if {outer} == {also} then {item.code} else 0)`
        else
            item.code
    const code = `S(\{ for {outer} = 1, {outer_last}{filter}{second} give {item_code} })`
    const item_value = function(env: Env, i: number): number
        if picked then
            return if i == also then core.wrap(i + item.eval(env)) else i
        end
        return item.eval(env)
    end

    return core.expr_of(code, function(env)
        local sum = 0
        for i = 1, outer_last do
            if filtered and i == skipped then
                continue
            end
            env.vars[outer] = i
            if nested then
                for j = 1, inner_last do
                    env.vars[inner] = j
                    sum = core.wrap(sum + item_value(env, i))
                end
            else
                sum = core.wrap(sum + item_value(env, i))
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
