--[=[
    Table patterns, `case { kind is "Join", n as x }` (rfcs/control-flow/pattern-matching.md).

    The subject is made by `tp_make` from a generated shape: a plain table, a frozen one, one whose `__index` ticks for
    every key it's asked for, one whose `pos` isn't a table, a number, or one holding `false`. The model walks the
    arms in order and records a tick for each key the pattern reads through `__index`, so a key read twice shows.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr
type Env = core.Env

--- What the trace records for a key read through `__index`
const INDEX_TICK = "7"

const PRELUDE = [[
local function tp_make(shape: number, n: number, m: number): unknown
    if shape == 0 then
        return { kind = "Join", n = n, pos = { x = m } }
    elseif shape == 1 then
        return table.freeze({ kind = "Leave", n = n })
    elseif shape == 2 then
        return setmetatable({ kind = "Join" }, {
            __index = function(_, key): unknown
                tick(7)
                return if key == "n" then n elseif key == "pos" then { x = m } else nil
            end,
        })
    elseif shape == 3 then
        return { kind = "Join", n = n, pos = m }
    elseif shape == 4 then
        return n
    end
    return { kind = "Leave", n = false, pos = { x = m } }
end
]]

--- Matches `tp_make((c) % 6, n, m)` with arms that bind both `n` and `pos.x`, bind only `n`, or bind nothing
local function match_shapes(gen: Gen, depth: number): Expr
    const shape = gen:expr(depth + 1)
    const first = gen:expr(depth + 1)
    const second = gen:expr(depth + 1)
    const n = gen:fresh("tn")
    const x = gen:fresh("tx")
    const left = gen:fresh("tl")
    const lone = gen:fresh("to")

    local function arm_with(names: { string }): Expr
        const saved = gen:scope()
        for _, name in names do
            gen:bind(name)
        end
        const arm = gen:expr(depth + 1)
        gen:restore(saved)
        return arm
    end

    const join_arm = arm_with({ n, x })
    const leave_arm = arm_with({ left })
    const lone_arm = arm_with({ lone })

    -- half of the programs write the key as a constant expression
    const pos_key = if gen.rng:chance(0.5) then "pos as" else `["pos"] as`
    const lines = {
        `(match tp_make(({shape.code}) % 6, {first.code}, {second.code})`,
        `    case \{ kind is "Join", n as {n}, {pos_key} .\{ x as {x} } } then {core.indent(join_arm.code, 1)}`,
        `    case \{ kind is "Leave", n as {left} is number } then {core.indent(leave_arm.code, 1)}`,
        `    case \{ n as {lone} is number, pos as _ is number | nil } then {core.indent(lone_arm.code, 1)}`,
        `    case \{ n as _, pos as _ } then 3`,
        `    else 4)`,
    }

    return core.expr_of(table.concat(lines, "\n"), function(env: Env): number
        const picked = shape.eval(env) % 6
        const n_value = first.eval(env)
        const m_value = second.eval(env)

        if picked == 0 or picked == 2 then
            if picked == 2 then
                -- `n` and `pos`, once each; `kind` is in the table itself
                table.insert(env.trace, INDEX_TICK)
                table.insert(env.trace, INDEX_TICK)
            end
            env.vars[n] = n_value
            env.vars[x] = m_value
            return join_arm.eval(env)
        elseif picked == 1 then
            env.vars[left] = n_value
            return leave_arm.eval(env)
        elseif picked == 3 then
            env.vars[lone] = n_value
            return lone_arm.eval(env)
        end
        return if picked == 4 then 4 else 3
    end)
end

return {
    name = "table_patterns",
    luwu = true,
    fflags = { "DebugLuwuMatchExpressions", "LuwuDestructuring" },
    prelude = PRELUDE,
    expressions = {
        match_shapes,
    },
}
