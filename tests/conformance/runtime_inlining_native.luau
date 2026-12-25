-- This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
-- Runtime inlining between functions that have native code. The test compiles every function natively.

--- Calls `f` through a table because the compiler would inline a direct call.
local function warm_up(f, count: number, ...)
    local functions = { f }
    for i = 1, count do
        functions[1](...)
    end
end

-- a native caller still runs natively after it gets the inlined body
do
    local function native(): boolean
        local result = is_native()
        return result
    end
    local function caller(f)
        local result = f()
        return result
    end

    warm_up(caller, 100, native)
    assert(has_native_inlined_version(caller))
    assert(caller(native) == true)
end

-- the new version is specialized on the argument types and still accepts a wrong type
do
    local function add(a: number, b: number): number
        return a + b
    end
    local function sum(f, count: number, step: number): number
        local total = 0
        for i = 1, count do
            local next_total = f(total, step)
            total = next_total
        end
        return total
    end

    warm_up(sum, 40, add, 10, 2)
    assert(has_native_inlined_version(sum))
    assert(sum(add, 10, 2) == 20)
    assert(sum(add, 3, 0.5) == 1.5)

    local ok, message = pcall(sum, add, 1, {})
    assert(not ok and string.find(message, "attempt to perform arithmetic (add) on number and table", 1, true))
end

-- the caller is replaced while older calls of it are still running
do
    local function increment(n: number): number
        return n + 1
    end
    local function nested(f, depth: number): number
        local result = 0
        for i = 1, 20 do
            local next_result = f(result)
            result = next_result
        end
        if depth > 0 then
            local inner = nested(f, depth - 1)
            result += inner
        end
        for i = 1, 20 do
            local next_result = f(result)
            result = next_result
        end
        return result
    end

    assert(nested(increment, 5) == 240)
    assert(nested(increment, 5) == 240)
    assert(has_native_inlined_version(nested))
end

-- a coroutine yields out of a native function that has an inlined call
do
    local function double(n: number): number
        return n * 2
    end
    local function worker(f, count: number)
        for i = 1, count do
            local doubled = f(i)
            coroutine.yield(doubled)
        end
        return "done"
    end

    for _ = 1, 3 do
        local thread = coroutine.create(worker)
        for i = 1, 50 do
            local _, value = coroutine.resume(thread, double, 50)
            assert(value == i * 2)
        end
        local _, value = coroutine.resume(thread)
        assert(value == "done")
    end
    assert(has_native_inlined_version(worker))
end

-- Native code hands a method call on a `vector` to the host's hook. This call gets hot on tables first. The table's method and its
-- guard then sit between the method lookup and the call.
do
    local Pair = {}
    Pair.__index = Pair
    function Pair.Dot(self, other)
        return "pair"
    end

    local function dot(a: vector, b: vector)
        local result = a:Dot(b)
        return result
    end

    warm_up(dot, 100, setmetatable({}, Pair), vector.create(1, 2, 3))
    assert(has_native_inlined_version(dot))
    assert(dot(vector.create(1, 2, 3), vector.create(4, 5, 6)) == 32)
    assert(dot(setmetatable({}, Pair), 1) == "pair")
end

-- Inlining removes the end of a loop that always breaks. The loop around it must still advance by the step in its header.
do
    local function count(stop)
        local rounds = 0
        for i = 0.5, 2, 0.5 do
            for _ = 1, 3 do
                if stop then
                    break
                end
            end
            rounds += i
        end
        return rounds
    end

    local function caller(f)
        const rounds = f(true)
        return rounds
    end

    warm_up(caller, 100, count)
    assert(has_native_inlined_version(caller))
    assert(caller(count) == 5)
end

return 'OK'
