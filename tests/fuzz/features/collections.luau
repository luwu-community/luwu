--[=[
    Builtin collections (`collections.Vec`, `VecDeque`, `OrderedMap`): pushes, pops, removals, positional reads and
    `#`, through call sites that run several times so native code reaches the containers' fast methods.

    Each producer builds its container inside a closure from model values, and the model replays the same operations
    on a Lua table.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr

const wrap = core.wrap

--- Generates `count` operand expressions that can't leave the closure they're placed in.
local function operands(gen: Gen, depth: number, count: number): { Expr }
    const values = {}
    core.in_function(gen, function()
        gen.returnable = false
        for i = 1, count do
            values[i] = gen:expr(depth + 1)
        end
    end)
    return values
end

--- A Vec filled by a loop, shortened by `pop` and `remove`, overwritten by `set`, then read back.
local function vec(gen: Gen, depth: number): Expr
    const values = operands(gen, depth, 1)
    const count = gen.rng:int(3, 8)
    const pops = gen.rng:int(0, 1)
    const removed = gen.rng:int(0, 1)
    const set_at = gen.rng:int(1, 2)
    const read_at = gen.rng:int(1, 10)
    const v = gen:fresh("cv")
    const i = gen:fresh("ci")
    const x = gen:fresh("cx")

    const lines = {
        `(function()`,
        `    local {x} = {values[1].code}`,
        `    local {v} = collections.Vec()`,
        `    for {i} = 1, {count} do`,
        `        {v}:push(({x} + {i} * 7) % 9973)`,
        `    end`,
    }
    for _ = 1, pops do
        table.insert(lines, `    {v}:pop()`)
    end
    for _ = 1, removed do
        table.insert(lines, `    {v}:remove(1)`)
    end
    table.insert(lines, `    if #{v} >= {set_at} then {v}:set({set_at}, 5) end`)
    table.insert(lines, `    return (#{v} * 3 + ({v}:get({read_at}) or 1) + {v}:at(#{v})) % 9973`)
    table.insert(lines, `end)()`)

    return core.expr_of(table.concat(lines, "\n"), function(env)
        const x = values[1].eval(env)
        const list = {}
        for k = 1, count do
            table.insert(list, wrap(x + k * 7))
        end
        for _ = 1, pops do
            table.remove(list)
        end
        for _ = 1, removed do
            table.remove(list, 1)
        end
        if #list >= set_at then
            list[set_at] = 5
        end
        return wrap(#list * 3 + (list[read_at] or 1) + list[#list])
    end)
end

--- A VecDeque pushed at both ends in a loop, then popped from both.
local function deque(gen: Gen, depth: number): Expr
    const values = operands(gen, depth, 1)
    const count = gen.rng:int(2, 6)
    const q = gen:fresh("cq")
    const i = gen:fresh("ci")
    const x = gen:fresh("cx")
    const lines = {
        `(function()`,
        `    local {x} = {values[1].code}`,
        `    local {q} = collections.VecDeque()`,
        `    for {i} = 1, {count} do`,
        `        if {i} % 2 == 0 then {q}:pushfront(({x} + {i}) % 9973) else {q}:pushback({i}) end`,
        `    end`,
        `    local front = {q}:popfront()`,
        `    local back = {q}:popback()`,
        `    return (front * 3 + back + #{q}) % 9973`,
        `end)()`,
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        const x = values[1].eval(env)
        const list = {}
        for k = 1, count do
            if k % 2 == 0 then
                table.insert(list, 1, wrap(x + k))
            else
                table.insert(list, k)
            end
        end
        const front = table.remove(list, 1)
        const back = table.remove(list)
        return wrap(front * 3 + back + #list)
    end)
end

--- An OrderedMap whose keys repeat, so `set` both adds and overwrites, then a removal and reads.
local function ordered_map(gen: Gen, depth: number): Expr
    const values = operands(gen, depth, 1)
    const count = gen.rng:int(2, 8)
    const keys = gen.rng:int(1, 4)
    const removed = gen.rng:int(0, keys)
    const m = gen:fresh("cm")
    const i = gen:fresh("ci")
    const x = gen:fresh("cx")
    const lines = {
        `(function()`,
        `    local {x} = {values[1].code}`,
        `    local {m} = collections.OrderedMap()`,
        `    for {i} = 1, {count} do`,
        `        {m}:set("k" .. ({i} % {keys}), ({x} + {i}) % 9973)`,
        `    end`,
        `    {m}:remove("k{removed}")`,
        `    return (#{m} * 5 + ({m}:get("k0") or 2) + ({m}:get("k1") or 3)) % 9973`,
        `end)()`,
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        const x = values[1].eval(env)
        const map: { [string]: number } = {}
        for k = 1, count do
            map[`k{k % keys}`] = wrap(x + k)
        end
        map[`k{removed}`] = nil
        local size = 0
        for _ in map do
            size += 1
        end
        return wrap(size * 5 + (map.k0 or 2) + (map.k1 or 3))
    end)
end

return {
    name = "collections",
    luwu = true,
    fflags = { "DebugLuwuBuiltinClasses" },
    expressions = {
        vec,
        deque,
        ordered_map,
    },
}
