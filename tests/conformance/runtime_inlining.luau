-- This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details

const INLINING_THRESHOLD = 64

do
    local function positive(n)
        return n > 0
    end
    local function caller(n)
        return positive(n) and 7 or 11
    end
    for i = 1, INLINING_THRESHOLD do
        assert(caller(-i) == 11)
        assert(caller(i) == 7)
    end
end

do
    local function compute(a, b)
        local c = a + b
        local d = c * 4.0
        local e = d - 0.5
        local f = e / 2.0
        local g = f * 4.0
        local h = g + 1.0
        local i = h - 0.5
        local j = i + 8.5
        local k = j * 2.0
        return k
    end

    local function caller()
        return compute(2.0, 0.5)
    end

    for _ = 1, INLINING_THRESHOLD do
        assert(caller() == 56.0)
    end
end

do
    local function clamp(x, lo, hi)
        if x < lo then return lo
        elseif x > hi then return hi
        else return x end
    end

    local function selectPath(mode, a, b, c)
        if mode == 1 then return a + b
        elseif mode == 2 then return a * c
        else return 0 end
    end

    for i = 0, INLINING_THRESHOLD do
        local v = selectPath(2, i, 10, 3)
        local w = clamp(v, 0, 1000)
        assert(w == i * 3)
    end
end

do
    local function inlinee()
        local function inner() return 67 end
        return 42 + inner()
    end

    local function caller()
        inlinee()
    end

    for _ = 1, INLINING_THRESHOLD do
        caller()
    end
end

do
    -- select("#", ...) / select(i, ...) inside a vararg function (Immutable.Append pattern).
    -- select fuses to a FASTCALL with GETVARARGS between it and the paired CALL; inlining it would
    -- shift the CALL and break the FASTCALL skip offset. The inliner must refuse to inline `append`.
    local function append(list, ...)
        local new = {}
        local len = #list
        for key = 1, len do
            new[key] = list[key]
        end
        for i = 1, select("#", ...) do
            new[len + i] = select(i, ...)
        end
        return new
    end

    local function run()
        local r = append({ 1, 2 }, 7, 8, 9)
        return #r * 10000 + r[3] * 100 + r[5]
    end

    for _ = 1, INLINING_THRESHOLD do
        assert(run() == 50709, "vararg select must not be miscompiled by inlining")
    end
end

do
    -- check that feedback slots are correctly remapped
    function recursive(n)
        if n > 0 then
            return (recursive(n - 1))
        end
        return 0
    end

    function caller(n)
        return (recursive(n))
    end

    for _ = 1, INLINING_THRESHOLD do
        assert(caller(0) == 0)
    end

    assert(caller(1) == 0)
end

do
    local function rotate(first, second, ...)
        for _ in {...} do
            first, second = second, first
        end
        return first, second
    end

    local function caller(value)
        local first, second = rotate(value, "other", true, true, true)
        local missingFirst, missingSecond = rotate(value)
        return first, second, missingFirst, missingSecond
    end

    for i = 1, INLINING_THRESHOLD do
        local first, second, missingFirst, missingSecond = caller(i)
        assert(first == "other" and second == i)
        assert(missingFirst == i and missingSecond == nil)
    end
end

function fuzzfail_infinite1()
    local function foo(x)
        repeat
            x = nil
            (function(...) end)()
        until x

        -- unreachable SCC that closes upvalues
        repeat
            local y = {}
        until not function() y = nil end
    end

    for _ in foo do end
end

function fuzzfail_infinite2()
    local f = function(...) end
    local x = 1
    while true do
        f(1, function(...)
            x *= x
        end)
    end
end

function fuzzfail_infinite3()
    function _()
        (function(a)
            for k in _() do
            end
        end)()
        while 0 do
        end
    end
    _()
end

-- repeated inlining of a caller whose feedback vector held a stale call_target.pc, either from a sealed site or a block removed by constant folding,
-- tripped an assert reading insnsPC[stale_pc] in buildGraphFromProto
local stalePcCount = 0
function fuzzfail_stale_feedback_pc()
    do end
    repeat
        stalePcCount += 1
        function _(l0:boolean,...)
            function _():Part
                return `{_}`
            end
            repeat
                break
            until _(_ { },`{_({_=_,})}{nil}{_ { }}`)
            _ = _ { },_ { }
        end
    until stalePcCount > 35 or _()
end

-- test that native function counters refer to the correct Proto after promotion
function counters_proto_promotion()
    local function add(a, b) return a + b end

    local P
    P = function(t: {[string]: any}, depth: number)
        local x = t.len -- entry guard exits to VM when t isn't a table
        local s = 0
        for i = 1, 100 do
            s = add(s, i) -- interpreted frames record feedback, triggering inlining
        end
        if depth == 2 then
            P("not a table", 1)
        elseif depth == 1 then
            P({}, 0) -- promotes the closure to the optimized proto
        end
        for i = 1, 3 do s += i end
        return s
    end

    assert(P({}, 2) == 5056)
end

-- a method call site that got hot with one kind of receiver, then sees others
do
    local Counter = {}
    Counter.__index = Counter
    function Counter.get(self) return self.value end

    local function read(object)
        local result = object:get()
        return result
    end
    local functions = { read }
    for i = 1, 100 do
        assert(functions[1](setmetatable({ value = i }, Counter)) == i)
    end

    -- the method is looked up once, so `__index` runs once
    local lookups = 0
    local lazy = setmetatable({}, {
        __index = function()
            lookups += 1
            return function() return "lazy" end
        end,
    })
    assert(functions[1](lazy) == "lazy")
    assert(lookups == 1)

    -- a userdata may have `__namecall` and no `__index`
    local proxy = newproxy(true)
    getmetatable(proxy).__namecall = function() return "namecall" end
    assert(functions[1](proxy) == "namecall")

    local ok, message = pcall(functions[1], nil)
    assert(not ok and string.find(message, "attempt to index nil (local 'object') with 'get'", 1, true), message)
    assert(not string.find(message, ":0:", 1, true))
end

-- a loop with no exit and no branches jumps back into the middle of the block it ends
do
    const seen = {}
    const function record(value)
        table.insert(seen, value)
        if #seen == 4 then
            error("stop")
        end
    end
    const functions = {
        function(callback)
            local value = 0
            while true do
                callback(value)
                value = 5
            end
        end,
    }
    const function caller(index)
        const result = functions[index](record)
        return result
    end

    for _ = 1, 100 do
        table.clear(seen)
        assert(not pcall(caller, 1))
        assert(table.concat(seen, " ") == "0 5 5 5")
    end
end

-- a closure changes the variable it captured after the variable got a new constant value
do
    const functions = {
        function()
            local value = 1
            const function increment() value += 1 end
            value = 5
            increment()
            return value
        end,
        function(n)
            local value = 1.5
            const function get() return value end
            value = 5.5
            const sum = n + value
            return sum + get()
        end,
        function()
            local value = 1
            const function increment() value += 1 end
            value = 0
            increment()
            if value == 0 then
                return "stale"
            end
            return value
        end,
    }
    -- one caller per function: every call site sees one target
    const callers = {
        function(i, n) const r = functions[i](n) return r end,
        function(i, n) const r = functions[i](n) return r end,
        function(i, n) const r = functions[i](n) return r end,
    }
    for _ = 1, 100 do
        assert(callers[1](1, 1) == 6)
        assert(callers[2](2, 1) == 12)
        assert(callers[3](3, 1) == 1)
    end
end

-- arithmetic with a constant argument handles strings, NaN, metamethods, and the order of the operands
do
    const function describe(left, right)
        return `{type(left)} {type(right)}`
    end
    const object = setmetatable({}, {
        __add = describe,
        __sub = describe,
        __mul = describe,
        __pow = describe,
    })
    const negative_zero = -0

    const functions = {
        function(a, x) return x + a end,
        function(a, x) return x - a end,
        function(a, x) return x * a end,
        function(a, x) return x ^ a end,
        function(a, x) return a + x end,
        function(a, x) return a * x end,
        function(a, x) return x ^ a end,
    }
    -- one caller per function: every call site sees one target and one constant
    const callers = {
        function(i, x) const r = functions[i](-0, x) return r end,
        function(i, x) const r = functions[i](-0, x) return r end,
        function(i, x) const r = functions[i](-0, x) return r end,
        function(i, x) const r = functions[i](-0, x) return r end,
        function(i, x) const r = functions[i](5.5, x) return r end,
        function(i, x) const r = functions[i](5.5, x) return r end,
        function(i, x) const r = functions[i](0.5, x) return r end,
    }
    for i, caller in callers do
        for _ = 1, 100 do
            caller(i, 3)
        end
    end

    assert(type(callers[1](1, "5")) == "number" and callers[1](1, "5") == 5)
    assert(type(callers[2](2, "5")) == "number" and callers[2](2, "5") == 5)
    assert(1 / callers[3](3, 2) == 1 / negative_zero)
    const product = callers[3](3, math.huge)
    assert(product ~= product)
    for i = 1, 4 do
        assert(callers[i](i, object) == "table number")
        assert(not pcall(callers[i], i, nil))
    end
    assert(callers[5](5, object) == "number table")
    assert(callers[6](6, object) == "number table")
    assert(callers[7](7, -math.huge) == math.huge)
end

-- values kept in registers across inlined calls survive loops, joins, and calls that reuse registers
do
    local function spread(a)
        return a, a + 1, a + 2
    end
    local function total(rows, start)
        local sum = start
        for _, row in rows do
            for _, value in row do
                if value % 2 == 0 then
                    sum += value
                else
                    sum -= 1
                end
            end
        end
        return sum
    end
    local function caller(rows, seed)
        local kept = seed * 10
        local label = "kept"
        for round = 1, 3 do
            local x, y, z = spread(round)
            kept += x + y + z
            local only = spread(kept)
            if round == 2 then
                label = "changed"
            end
            kept += total(rows, only) - only
        end
        return kept, label
    end

    const rows = { { 1, 2, 3 }, { 4, 5 } }
    for i = 1, INLINING_THRESHOLD do
        const kept, label = caller(rows, i)
        assert(kept == i * 10 + 36 and label == "changed")
    end
end

-- a function that starts with a loop is entered once, however often the loop jumps back to its first instruction
do
    local function gcd(a, b)
        while b ~= 0 do
            a, b = b, a % b
        end
        return a
    end
    local function count(n, total)
        repeat
            total = (total or 0) + 1
            n -= 1
        until n <= 0
        return total
    end
    local function nested(n, inner, total)
        repeat
            repeat
                total = (total or 0) + n
                inner = (inner or 2) - 1
            until inner <= 0
            inner = nil
            n -= 1
        until n <= 0
        return total
    end
    local function constants()
        local result = gcd(12, 18)
        return result
    end
    local function missing(n)
        local result = count(n)
        return result
    end
    local function both()
        local result = nested(3)
        return result
    end
    -- the caller starts with a loop too, and the inlined call is inside it
    local function looping_caller(n, total)
        repeat
            total = (total or 0) + count(n)
            n -= 1
        until n <= 0
        return total
    end

    for _ = 1, INLINING_THRESHOLD do
        assert(constants() == 6)
        assert(missing(3) == 3)
        assert(both() == 12)
        assert(looping_caller(3) == 6)
    end
    assert(missing(1) == 1)
    assert(looping_caller(4) == 10)
end

return 'OK'
