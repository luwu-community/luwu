--[=[
    The push and pop operators (`t <+ a, b` and `<-t`).

    Each expression builds an array in a closure: pushes of one or several values, with `nil`s that push nothing, then
    pops that sum the values back from the end. The model keeps the same array. One index is read before and after the
    pops, so native code has to forget the element it loaded once a pop clears that slot.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr
type Env = core.Env

--- One push statement: its values, with `false` where the code pushes `nil`.
type Push = {
    values: { Expr | false },
}

local function push_pop(gen: Gen, depth: number): Expr
    const pushes: { Push } = {}
    local pushed = 0
    core.in_function(gen, function()
        -- a `return` would leave the closure that builds the array, which the model doesn't follow
        gen.returnable = false
        for _ = 1, gen.rng:int(1, 3) do
            const values: { Expr | false } = {}
            for _ = 1, gen.rng:int(1, 3) do
                if gen.rng:chance(0.2) then
                    table.insert(values, false)
                else
                    table.insert(values, gen:expr(depth + 1))
                    pushed += 1
                end
            end
            table.insert(pushes, {
                values = values,
            })
        end
    end)

    const pops = gen.rng:int(0, pushed)
    const index = gen.rng:int(1, math.max(pushed, 1))
    const name = gen:fresh("q")
    const lines = { `(function()`, `    local {name} = \{}` }
    for _, p in pushes do
        const codes = {}
        for _, v in p.values do
            table.insert(codes, if v then core.indent(v.code, 1) else "nil")
        end
        table.insert(lines, `    {name} <+ {table.concat(codes, ", ")}`)
    end
    table.insert(lines, `    local before = {name}[{index}] or 0`)
    const popped = {}
    for _ = 1, pops do
        table.insert(popped, `<-{name}`)
    end
    -- the pops add left to right, so the last value pushed comes first
    const total = if pops == 0 then "0" else table.concat(popped, " + ")
    table.insert(lines, `    local sum = {total}`)
    table.insert(lines, `    return (sum + #{name} + before + ({name}[{index}] or 0)) % 9973`)
    table.insert(lines, "end)()")

    return core.expr_of(table.concat(lines, "\n"), function(env)
        const stack = {}
        for _, p in pushes do
            for _, v in p.values do
                if v then
                    table.insert(stack, v.eval(env))
                end
            end
        end
        const before = stack[index] or 0
        local sum = 0
        for _ = 1, pops do
            sum += table.remove(stack) :: number
        end
        return core.wrap(sum + #stack + before + (stack[index] or 0))
    end)
end

return {
    name = "push_pop",
    luwu = true,
    fflags = { "DebugLuwuPoperators" },
    expressions = {
        push_pop,
    },
}
