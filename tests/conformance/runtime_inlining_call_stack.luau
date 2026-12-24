-- This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details

--- Calls `caller` until runtime inlining has replaced its calls, and checks that it reports the same thing before and after. Names of locals are left out because an inlined function doesn't keep them.
local function check_same(caller, ...)
    local expected

    for i = 1, 100 do
        const actual = string.gsub(select(2, xpcall(caller, debug.traceback, ...)), " %(local '[%w_]+'%)", "")
        if i == 1 then
            expected = actual
            assert(not has_inlined_version(caller))
        end
        assert(actual == expected, `expected:\n{expected}\ngot:\n{actual}`)
    end

    assert(has_inlined_version(caller))
    return expected
end

-- an error the VM raises names the line in the inlined function
do
    local function read_field(value)
        const field = value.field
        return field
    end

    local function caller(value)
        const field = read_field(value)
        return field
    end

    const trace = check_same(caller, nil)
    assert(string.find(trace, "^[^\n]*:23: attempt to index nil with 'field'\n"))
    assert(string.find(trace, ":23 function read_field\n[^\n]*:28 function caller\n"))
end

-- the levels of `error` count the inlined function
do
    local function fail(level)
        error("failed", level)
        return nil
    end

    local function caller(level)
        const result = fail(level)
        return result
    end

    local function outer(level)
        const result = caller(level)
        return result
    end

    assert(string.find(check_same(outer, 1), "^[^\n]*:40: failed\n"))
    for level, line in { 40, 45, 50 } do
        const ok, message = pcall(outer, level)
        assert(not ok and string.find(message, `:{line}: failed$`), message)
    end
end

-- a function from another module is reported with that module's name
do
    const assert_positive = load_module("other_module", [[
local function assert_positive(value)
    if value <= 0 then
        error("not positive", 2)
    end
    return value + nil
end
return assert_positive
]])

    local function caller(value)
        const result = assert_positive(value)
        return result
    end

    check_same(caller, 1)
    const _, own = pcall(caller, 1)
    assert(string.find(own, "other_module", 1, true) and string.find(own, ":5: attempt to perform arithmetic", 1, true), own)
    const _, blamed = pcall(caller, 0)
    assert(string.find(blamed, "runtime_inlining_call_stack", 1, true) and string.find(blamed, ":74: not positive", 1, true), blamed)
end

-- a suspended thread shows the inlined function it yielded from
do
    local function pause(value)
        coroutine.yield(value)
        return value
    end

    local function caller(value)
        const result = pause(value)
        return result
    end

    local function trace_of()
        const thread = coroutine.create(caller)
        coroutine.resume(thread, 1)
        const trace = debug.traceback(thread)
        const line = debug.info(thread, 2, "l")
        const name = debug.info(thread, 1, "n")
        coroutine.close(thread)
        return `{trace}{line} {name}`
    end

    const expected = trace_of()
    assert(string.find(expected, "function pause\n[^\n]*function caller\n"))
    for _ = 1, 100 do
        assert(trace_of() == expected)
    end
    assert(has_inlined_version(caller))
end

-- the closure of an inlined function isn't kept, and debug.info gives nil for it instead of the function it was inlined into
do
    local function pause(value)
        coroutine.yield(value)
        return value
    end

    local function caller(value)
        const result = pause(value)
        return result
    end

    local function caller_only()
        coroutine.resume(coroutine.create(caller), 1)
    end

    local function functions_of()
        const thread = coroutine.create(caller)
        coroutine.resume(thread, 1)
        const inner, inner_name = debug.info(thread, 1, "fn")
        const outer, outer_name = debug.info(thread, 2, "fn")
        coroutine.close(thread)
        assert(inner_name == "pause" and outer_name == "caller")
        return inner, outer
    end

    for _ = 1, 100 do
        caller_only()
    end
    assert(has_inlined_version(caller))

    const inlined, inlined_into = functions_of()
    assert(inlined == nil and inlined_into == caller)
end

-- a function that debug.info was asked for is never inlined afterwards, so asking again gives the same function
do
    const seen = {}

    local function who()
        const asked = debug.info(2, "f")
        seen[asked or "none"] = true
        return nil
    end

    local function asker()
        const result = who()
        return result
    end

    local function caller()
        const result = asker()
        return result
    end

    for _ = 1, 100 do
        caller()
    end
    assert(not has_inlined_version(caller))
    assert(seen[asker] and next(seen, asker) == nil)
end

-- getfenv(level) still finds an environment when an inlined function runs at that level. The call is in another module
-- because a file that names getfenv is never inlined.
do
    const caller_env = load_module("getfenv_module", [[
local function caller_env()
    if not getfenv then
        return nil
    end
    local env = getfenv(2)
    return env
end
return caller_env
]])

    local function env_of(read_env)
        local env = nil
        if read_env then
            env = caller_env()
        end
        return env
    end

    local function caller(read_env)
        const env = env_of(read_env)
        return env
    end

    -- calling getfenv stops inlining: the first calls leave it out until env_of is inlined
    for _ = 1, 100 do
        caller(false)
    end
    assert(has_inlined_version(caller))
    assert(caller(true) == caller_env())
end

return 'OK'
