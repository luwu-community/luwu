--!nocheck
--[=[
    A differential test of `do` expressions: each case runs a function full of nested `do` expressions next to a
    plain-Luau translation of it, and compares their results and side effects.

    The translation turns `do <body> give e` into `repeat <body> T.d = e; esc = "give"; break until true` and hands a
    `break` or `continue` that leaves the `do` to the loop around it through `esc`. Every operand is stored in `T`
    before the next one runs, so evaluation order is explicit. Side effects go through `tick`, a table field written
    in the middle of an expression (`G.acc`), closures that capture locals of a `do` body, yields, garbage collection
    and deep recursion.

    The generator is a scratch fuzzer from the session that found the native code bugs it was written for; it's
    untyped and keeps its own context table instead of the shared `Gen`.
]=]

--- the case's own helpers, declared inside the case's block
const HELPERS = [==[
local trace = {}
local G = { acc = 0 }
local captured = {}
local function tick(n) table.insert(trace, n) return n end
local function H(s) local h = #s for i = 1, #s do h = (h * 31 + string.byte(s, i)) % 9973 end return h end
local function F(a, b, c) table.insert(trace, "F") return ((a or 0) * 7 + (b or 0) * 3 + (c or 0)) % 9973 end
local function S(t) local s = 0 for _, v in t do s = (s + v) % 9973 end return s end
local function Y() if coroutine.isyieldable() then coroutine.yield() end return 1 end
local function D(n) local a, b, c = n, n + 1, n + 2 if n <= 0 then return 1 end return (D(n - 1) + a + b - c + 1) % 9973 end
local function GCS() for i = 1, 300 do local _ = { i, tostring(i) } end end
local function capture(f) table.insert(captured, f) end
local function run(main)
    trace, G.acc, captured = {}, 0, {}
    local co = coroutine.create(main)
    local results
    local steps = 0
    while true do
        local r = table.pack(coroutine.resume(co))
        assert(r[1], r[2])
        steps += 1
        if steps % 3 == 0 then GCS() end
        if coroutine.status(co) == "dead" then results = r break end
    end
    for _, f in captured do table.insert(trace, "c" .. tostring(f())) end
    table.insert(trace, "acc" .. G.acc)
    for i = 2, results.n do table.insert(trace, "r" .. tostring(results[i])) end
    return table.concat(trace, ",")
end
]==]

local rng
local function chance(p) return rng:number() < p end
local function pick(t) return rng:pick(t) end
local ids = 0
local function fresh(p) ids += 1 return p .. ids end

-- ctx: vars (visible locals), owned (assignable locals), dodepth (dos in this function), innermost ("fn"|"do"|"loop"),
-- loop_outside_do (a loop encloses the innermost do within this function), in_loop_in_do (a loop inside the innermost do)
local function child(ctx, patch)
    local c = table.clone(ctx)
    for k, v in patch do c[k] = v end
    c.vars = table.clone(ctx.vars)
    c.owned = table.clone(ctx.owned)
    return c
end


local gen_expr, gen_block

-- E = { lw = string, pre = {string}, rf = string }
local function leaf(ctx)
    local r = rng:int(1, 6)
    if r == 1 and #ctx.vars > 0 then
        local v = pick(ctx.vars)
        return { lw = v, pre = {}, rf = v }
    elseif r == 2 then
        local n = rng:int(0, 50)
        return { lw = `tick({n})`, pre = { `tick({n})` }, rf = tostring(n), effect = true }
    elseif r == 3 then
        return { lw = "G.acc", pre = {}, rf = "G.acc", reads_g = true }
    elseif r == 4 and chance(0.3) then
        local n = pick({ 1, 5, 60, 300 })
        return { lw = `D({n})`, pre = {}, rf = `D({n})` }
    end
    local n = tostring(rng:int(0, 99))
    return { lw = n, pre = {}, rf = n }
end

-- materialize an operand into a temp so later siblings' side effects can't change it
local function mat(e, out_pre)
    for _, s in e.pre do table.insert(out_pre, s) end
    local t = fresh("T.t")
    table.insert(out_pre, `{t} = {e.rf}`)
    return t
end

local function gen_do(depth, ctx)
    local k = fresh("")
    local res = `T.d{k}`
    local inner = child(ctx, { dodepth = ctx.dodepth + 1, innermost = "do", do_res = res, in_loop_in_do = false })
    inner.owned = {}
    if ctx.innermost == "loop" then
        inner.loop_outside_do = true
    end
    local lw, rf = gen_block(depth + 1, inner, true)
    local pre = { `{res} = nil`, "repeat", rf, "until true", "if esc == 'give' then esc = nil end" }
    -- a break/continue escaping the do continues outward
    if ctx.innermost == "do" then
        table.insert(pre, "if esc then break end")
    elseif ctx.innermost == "loop" then
        table.insert(pre, "if esc == 'break' then esc = nil break elseif esc == 'continue' then esc = nil continue end")
    end
    return { lw = `(do\n{lw})`, pre = pre, rf = res, effect = true }
end

function gen_expr(depth, ctx)
    if depth > 6 or chance(0.25) then
        return leaf(ctx)
    end
    local r = rng:int(1, 9)
    if r <= 3 and ctx.dodepth < 6 then
        return gen_do(depth, ctx)
    elseif r == 4 then
        local a, b = gen_expr(depth + 1, ctx), gen_expr(depth + 1, ctx)
        local op = pick({ "+", "-", "*" })
        local pre = {}
        local ta = mat(a, pre)
        local tb = mat(b, pre)
        return { lw = `(({a.lw} {op} {b.lw}) % 9973)`, pre = pre, rf = `(({ta} {op} {tb}) % 9973)` }
    elseif r == 5 then
        local a, b = gen_expr(depth + 1, ctx), gen_expr(depth + 1, ctx)
        local pre = {}
        local ta = mat(a, pre)
        local tb = mat(b, pre)
        return { lw = `H({a.lw} .. ":" .. {b.lw})`, pre = pre, rf = `H({ta} .. ":" .. {tb})` }
    elseif r == 6 then
        local a, b, c = gen_expr(depth + 1, ctx), gen_expr(depth + 1, ctx), gen_expr(depth + 1, ctx)
        local pre = {}
        local ta, tb, tc = mat(a, pre), mat(b, pre), mat(c, pre)
        return { lw = `F({a.lw}, {b.lw}, {c.lw})`, pre = pre, rf = `F({ta}, {tb}, {tc})` }
    elseif r == 7 then
        local a, b = gen_expr(depth + 1, ctx), gen_expr(depth + 1, ctx)
        local pre = {}
        local ta, tb = mat(a, pre), mat(b, pre)
        return { lw = `S(\{{a.lw}, {b.lw}})`, pre = pre, rf = `S(\{{ta}, {tb}})` }
    elseif r == 8 then
        -- a closure: dos inside it are in a new function
        local fctx = child(ctx, { do_res = false, dodepth = 0, innermost = "fn", loop_outside_do = false, in_loop_in_do = false })
        fctx.owned = {}
        local a = gen_expr(depth + 1, fctx)
        local wrap = chance(0.3)
        local lw = `(function() return {a.lw} end)()`
        local rf = `(function() {table.concat(a.pre, "\n")} return {a.rf} end)()`
        if wrap then
            lw = `select(2, pcall(function() return {a.lw} end))`
            rf = `select(2, pcall(function() {table.concat(a.pre, "\n")} return {a.rf} end))`
        end
        local t = fresh("T.t")
        return { lw = lw, pre = { `{t} = {rf}` }, rf = t }
    else
        return leaf(ctx)
    end
end


local function emit_stmt_expr(e, lines_lw, lines_rf, fmt_lw, fmt_rf)
    table.insert(lines_lw, fmt_lw(e.lw))
    for _, s in e.pre do table.insert(lines_rf, s) end
    table.insert(lines_rf, fmt_rf(e.rf))
end

-- returns lw, rf strings for a block; is_do: the block is a do body and must end with a terminator
function gen_block(depth, ctx, is_do)
    local lw, rf = {}, {}
    local n = rng:int(0, if depth > 4 then 2 else 4)
    for _ = 1, n do
        local r = rng:int(1, 11)
        if r <= 2 then
            local v = fresh("v")
            local e = gen_expr(depth, ctx)
            emit_stmt_expr(e, lw, rf, function(x) return `local {v} = {x}` end, function(x) return `local {v} = {x}` end)
            table.insert(ctx.vars, v)
            table.insert(ctx.owned, v)
        elseif r == 3 and #ctx.owned > 0 then
            local v = pick(ctx.owned)
            local e = gen_expr(depth, ctx)
            local pre = {}
            local te = mat(e, pre)
            table.insert(lw, `{v} = ({v} + {e.lw}) % 9973`)
            for _, s in pre do table.insert(rf, s) end
            table.insert(rf, `{v} = ({v} + {te}) % 9973`)
        elseif r == 4 then
            local e = gen_expr(depth, ctx)
            -- G.acc is read before the right side runs in both
            local tg = fresh("T.g")
            local pre = { `{tg} = G.acc` }
            local te = mat(e, pre)
            table.insert(lw, `G.acc = (G.acc + {e.lw}) % 9973`)
            for _, s in pre do table.insert(rf, s) end
            table.insert(rf, `G.acc = ({tg} + {te}) % 9973`)
        elseif r == 5 then
            local s = pick({ "collectgarbage()", "Y()", "GCS()", "tick('y' .. Y())" })
            table.insert(lw, s)
            table.insert(rf, s)
        elseif r == 6 and #ctx.vars > 0 then
            local v = pick(ctx.vars)
            table.insert(lw, `capture(function() return {v} end)`)
            table.insert(rf, `capture(function() return {v} end)`)
        elseif r <= 8 and depth < 7 then
            -- if with an early terminator inside
            local c = gen_expr(depth + 1, ctx)
            local pre = {}
            local tc = mat(c, pre)
            local m = rng:int(2, 4)
            local inner = child(ctx, {})
            inner.owned = table.clone(ctx.owned)
            local blw, brf = gen_block(depth + 1, inner, false)
            table.insert(lw, `if ({c.lw}) % {m} == 0 then\n{blw}\nend`)
            for _, s in pre do table.insert(rf, s) end
            table.insert(rf, `if ({tc}) % {m} == 0 then\n{brf}\nend`)
        elseif r <= 10 and depth < 7 then
            local i = fresh("i")
            local inner = child(ctx, {
                innermost = "loop",
                in_loop_in_do = ctx.dodepth > 0,
            })
            inner.owned = table.clone(ctx.owned)
            table.insert(inner.vars, i)
            local blw, brf = gen_block(depth + 1, inner, false)
            local hi = rng:int(1, 4)
            table.insert(lw, `for {i} = 1, {hi} do\n{blw}\nend`)
            table.insert(rf, `for {i} = 1, {hi} do\n{brf}\nend`)
            if ctx.dodepth > 0 then
                table.insert(rf, "if esc then break end")
            end
        else
            local n = rng:int(100, 999)
            table.insert(lw, `tick({n})`)
            table.insert(rf, `tick({n})`)
        end
    end

    -- terminators: inside ifs (not is_do) optional, do bodies mandatory
    local term = is_do or chance(0.35)
    if term then
        local options = {}
        if ctx.do_res and ctx.innermost ~= "fn" then
            table.insert(options, "give")
            table.insert(options, "give")
            table.insert(options, "give")
        end
        if ctx.innermost == "loop" or ctx.in_loop_in_do then
            -- a loop inside the innermost do: plain break/continue
            table.insert(options, "lbreak")
            table.insert(options, "lcontinue")
        elseif ctx.loop_outside_do then
            table.insert(options, "ebreak")
            table.insert(options, "econtinue")
        end
        if chance(0.1) then
            table.insert(options, "return")
        end
        if #options == 0 then
            return table.concat(lw, "\n"), table.concat(rf, "\n")
        end
        local t = pick(options)
        if t == "give" then
            local e = gen_expr(depth + 1, ctx)
            table.insert(lw, `give {e.lw}`)
            for _, s in e.pre do table.insert(rf, s) end
            table.insert(rf, `{ctx.do_res} = {e.rf}`)
            table.insert(rf, "esc = 'give'")
            table.insert(rf, "break")
        elseif t == "lbreak" then
            table.insert(lw, "break")
            table.insert(rf, "break")
        elseif t == "lcontinue" then
            table.insert(lw, "continue")
            table.insert(rf, "continue")
        elseif t == "ebreak" then
            table.insert(lw, "break")
            table.insert(rf, "esc = 'break'")
            table.insert(rf, "break")
        elseif t == "econtinue" then
            table.insert(lw, "continue")
            table.insert(rf, "esc = 'continue'")
            table.insert(rf, "break")
        else
            local e = gen_expr(depth + 1, ctx)
            table.insert(lw, `return {e.lw}`)
            for _, s in e.pre do table.insert(rf, s) end
            table.insert(rf, `return {e.rf}`)
        end
    end
    return table.concat(lw, "\n"), table.concat(rf, "\n")
end


--- One differential case with id `id`.
local function differential_case(gen, id: number): string
    rng = gen.rng
    local ctx = { vars = {}, owned = {}, dodepth = 0, innermost = "fn", loop_outside_do = false, in_loop_in_do = false }
    local lw, rf = gen_block(0, ctx, false)
    return `do\n{HELPERS}local function main_lw()\n{lw}\nend\n`
        .. `local T = \{}\nlocal function main_rf()\nlocal esc = nil\n{rf}\nend\n`
        .. `local a, b = run(main_lw), run(main_rf)\n`
        .. `if a ~= b then print("MISMATCH case {id}: " .. a .. " vs reference " .. b) end\nend`
end

return {
    differential_case = differential_case,
}
