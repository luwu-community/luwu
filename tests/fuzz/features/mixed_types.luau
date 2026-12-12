--[=[
    Values whose type changes: the same local or register holds a number on one path or iteration and a string or a
    table on another. Native code specializes on the tags it has seen or inferred, so these check that every guard
    still runs where the type can differ, across branches, loop back edges and the blocks a fallback rejoins.

    Strings hold the decimal digits of a model value, so `tonumber` and arithmetic coercion give the value back.
    Tables are `{ v = value }`. Every result is still a model value in [0, 9973).
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr

const wrap = core.wrap

--- The ways a value is held: its code for an operand `x`, and how to get the number back from it.
const HOLDERS = {
    {
        make = function(x: string): string
            return x
        end,
        read = function(v: string): string
            return `tonumber({v})`
        end,
    },
    {
        make = function(x: string): string
            return `tostring({x})`
        end,
        read = function(v: string): string
            return `tonumber({v})`
        end,
    },
    {
        make = function(x: string): string
            return `\{ v = {x} }`
        end,
        read = function(v: string): string
            return `{v}.v`
        end,
    },
}

--- `(if c then x else tostring(x))` read back by concatenation and arithmetic coercion: the value is `x` either way.
local function either(gen: Gen, depth: number): Expr
    const condition = gen:expr(depth + 1)
    const value = gen:expr(depth + 1)
    const modulus = gen.rng:int(2, 3)
    const code = `(({value.code}) .. "") + 0 + (if ({condition.code}) % {modulus} == 0 then 0 else ("0" .. ""))`
    return core.expr_of(`({code}) % 9973`, function(env)
        const x = value.eval(env)
        condition.eval(env)
        return wrap(x)
    end)
end

--[=[
    A loop whose local holds a different type each iteration, read back each time. The value comes from a register
    that held another type in the previous iteration, so native code can't keep a tag from the loop's first pass.
]=]
local function alternating(gen: Gen, depth: number): Expr
    local value: Expr
    core.in_function(gen, function()
        gen.returnable = false
        value = gen:expr(depth + 1)
    end)

    const holders = {}
    for i = 1, 3 do
        holders[i] = HOLDERS[gen.rng:int(1, #HOLDERS)]
    end
    const iterations = gen.rng:int(2, 6)
    const x = gen:fresh("mx")
    const v = gen:fresh("mv")
    const acc = gen:fresh("ma")
    const i = gen:fresh("mi")

    const lines = {
        `(function()`,
        `    local {x} = {value.code}`,
        `    local {acc} = 0`,
        `    local {v}`,
        `    for {i} = 1, {iterations} do`,
        `        if {i} % 3 == 0 then`,
        `            {v} = {holders[1].make(x)}`,
        `            {acc} = ({acc} + ({holders[1].read(v)} .. "")) % 9973`,
        `        elseif {i} % 3 == 1 then`,
        `            {v} = {holders[2].make(x)}`,
        `            {acc} = ({acc} + {holders[2].read(v)}) % 9973`,
        `        else`,
        `            {v} = {holders[3].make(x)}`,
        `            {acc} = ({acc} + {holders[3].read(v)} * 2) % 9973`,
        `        end`,
        `    end`,
        `    return {acc}`,
        `end)()`,
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        const n = value.eval(env)
        local total = 0
        for k = 1, iterations do
            const weight = if k % 3 == 2 then 2 else 1
            total = wrap(total + n * weight)
        end
        return total
    end)
end

--- The same register concatenated twice, where the first concatenation's operand is a number or a string.
local function twice_concatenated(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    const stringy = gen.rng:int(1, 2) == 1
    const left = if stringy then `tostring({a.code})` else a.code
    const name = gen:fresh("mc")
    const code = `(function({name}) return tonumber({name} .. "") + #({name} .. "!") * 0 + tonumber({name} .. "0") // 10 end)({left})`
    return core.expr_of(`(({code}) + {b.code}) % 9973`, function(env)
        const x = a.eval(env)
        const y = b.eval(env)
        return wrap(x + x + y)
    end)
end

return {
    name = "mixed_types",
    expressions = {
        either,
        alternating,
        alternating,
        twice_concatenated,
    },
}
