-- This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
-- Runtime inlining of functions that read upvalues.

--- Calls `f` through a table because the compiler would inline a direct call.
local function warm_up(f, ...)
    local functions = { f }
    for i = 1, 100 do
        functions[1](...)
    end
end

-- closures of one function share the inlined body and keep their own upvalues
do
    local function make_scale(factor)
        return function(n)
            return n * factor
        end
    end
    local function apply(f, n)
        local result = f(n)
        return result
    end

    warm_up(apply, make_scale(2), 1)
    assert(has_inlined_version(apply))
    assert(apply(make_scale(2), 10) == 20)
    assert(apply(make_scale(3), 10) == 30)
    assert(apply(function(n) return n end, 10) == 10)
end

-- an upvalue that changes between calls, and during one
do
    local current = 1
    local function set_current(value)
        current = value
    end
    local function read_twice(change)
        local before = current
        change(before + 1)
        return before * 1000 + current
    end
    local function caller(f, change)
        local result = f(change)
        return result
    end

    warm_up(caller, read_twice, set_current)
    assert(has_inlined_version(caller))
    current = 7
    assert(caller(read_twice, set_current) == 7008)
    assert(current == 8)
end

-- upvalues of the caller and of the inlined function are told apart
do
    local base = 100
    local offset = 5
    local label = "caller"
    local function shifted(n)
        return base + offset + n
    end
    local function caller(f, n)
        local result = f(n)
        return label, result
    end

    warm_up(caller, shifted, 1)
    assert(has_inlined_version(caller))
    local name, result = caller(shifted, 1)
    assert(name == "caller" and result == 106)
end

-- several results, the first of which replaces the closure's register
do
    local first, second, third = "a", "b", "c"
    local function three()
        return first, second, third
    end
    local function caller(f)
        local a, b, c, d = f()
        return a, b, c, d
    end

    warm_up(caller, three)
    assert(has_inlined_version(caller))
    local a, b, c, d = caller(three)
    assert(a == "a" and b == "b" and c == "c" and d == nil)
end

-- an upvalue read in a loop, with a garbage collection while the closure is only reachable from the call
do
    local function make_sum(items)
        return function(count)
            local total = 0
            for i = 1, count do
                if i == 2 then
                    collectgarbage()
                end
                total += items[i].value
            end
            return total
        end
    end
    local function caller(make)
        local result = make({ { value = 1 }, { value = 2 }, { value = 3 } })(3)
        return result
    end

    warm_up(caller, make_sum)
    assert(has_inlined_version(caller))
    assert(caller(make_sum) == 6)
end

-- a function that assigns an upvalue, or gives it to a new closure, still works
do
    local count = 0
    local function increment()
        count += 1
        return count
    end
    local function share()
        return function()
            count += 10
            return count
        end
    end
    local function caller(f)
        local result = f()
        return result
    end
    local function share_caller(f)
        local result = f()
        return result
    end

    warm_up(caller, increment)
    assert(caller(increment) == 101)
    warm_up(share_caller, share)
    assert(share_caller(share)() == 111)
    assert(caller(increment) == 112)
end

-- an inlined function that calls another function it captured, which is then inlined too
do
    local bias = 3
    local function inner(n)
        return n + bias
    end
    local functions = { inner }
    local function outer(n)
        local result = functions[1](n)
        return result * 2
    end
    local function caller(f, n)
        local result = f(n)
        return result
    end

    warm_up(outer, 1)
    warm_up(caller, outer, 1)
    assert(has_inlined_version(caller))
    warm_up(caller, outer, 1)
    assert(caller(outer, 4) == 14)
    bias = 10
    assert(caller(outer, 4) == 28)
end

-- the inlined function reads a local of its caller, which changes the local between calls
do
    local function accumulate(count: number): number
        local step = 0
        local function read_step()
            local current = step
            return current
        end

        local sum = 0
        for i = 1, count do
            step = 1
            local first = read_step()
            step = i
            local second = read_step()
            sum += first * 1000 + second
        end
        step = 7
        local last = read_step()
        return sum + last
    end

    for _ = 1, 100 do
        assert(accumulate(10) == 10062)
    end
end

return "OK"
