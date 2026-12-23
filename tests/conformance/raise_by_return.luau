-- This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
-- allow-file(any): the tests pass values of the wrong type on purpose
-- allow-file(cast): the tests pass values of the wrong type on purpose
print("testing errors that C functions raise with lua_raise")

--- Runs a test case twice. pcall can yield in the second run because a coroutine runs it.
local function check(name: string, case: () -> ())
    case()
    local co = coroutine.create(case)
    local ok, message = coroutine.resume(co)
    assert(ok, `{name}: {message}`)
    assert(coroutine.status(co) == "dead", name)
end

local value = {}

check("pcall of the C function itself", function()
    local ok, err = pcall(raisevalue, value)
    assert(not ok and err == value)
    ok, err = pcall(error, value)
    assert(not ok and err == value)
    ok, err = pcall(raisevalue, nil)
    assert(not ok and err == nil)
end)

check("through frames", function()
    local function deep(n: number): number
        if n == 0 then
            raisevalue(value)
        end
        return deep(n - 1) + 1
    end
    for _ = 1, 100 do
        local ok, err = pcall(deep, 20)
        assert(not ok and err == value)
    end
end)

check("position and traceback", function()
    local function fail()
        error("message")
    end
    local ok, err = pcall(fail)
    assert(not ok and string.find(err, "raise_by_return.*:%d+: message$"))

    local trace
    ok, err = xpcall(fail, function(message)
        trace = debug.traceback()
        return "handled " .. message
    end)
    assert(not ok and string.find(err, "^handled "))
    assert(string.find(trace, "function fail", 1, true))
end)

check("error handler that raises", function()
    local ok = xpcall(raisevalue, function()
        raisevalue(value)
    end, 1)
    assert(not ok)
end)

check("through C functions that call back", function()
    local ok, err = pcall(table.sort, { 3, 2, 1 }, function()
        raisevalue(value)
        return true
    end)
    assert(not ok and err == value)

    ok, err = pcall(string.gsub, "abc", "%a", function()
        raisevalue(value)
        return ""
    end)
    assert(not ok and err == value)
end)

check("metamethods and iterators", function()
    local object = setmetatable({}, {
        __index = function()
            raisevalue(value)
        end,
        __add = raisevalue,
        __call = raisevalue,
        __iter = function()
            return raisevalue, value
        end,
    })
    local ok, err = pcall(function()
        return object.missing
    end)
    assert(not ok and err == value)
    ok, err = pcall(function()
        return object + 1
    end)
    assert(not ok and err == object)
    ok, err = pcall(function()
        return object()
    end)
    assert(not ok and err == object)

    -- the C function is the loop's iterator, then a function called by the iterator is
    ok, err = pcall(function()
        for _ in raisevalue, value do
        end
    end)
    assert(not ok and err == value)
    ok, err = pcall(function()
        for _ in object do
        end
    end)
    assert(not ok and err == value)
    ok, err = pcall(function()
        for _ in function() raisevalue(value) end do
        end
    end)
    assert(not ok and err == value)
end)

check("C functions as metamethods", function()
    local object, other = raisingobject()
    local key = "key"
    local cases: { () -> any } = {
        function() return object.field end,
        function() return object[key] end,
        function() return object[1] end,
        function() object.field = 1 return nil end,
        function() object[key] = 1 return nil end,
        function() return object:method() end,
        function() return object() end,
        function() return object + 1 end,
        function() return object - 1 end,
        function() return object * other end,
        function() return object / 2 end,
        function() return object // 2 end,
        function() return object % 2 end,
        function() return object ^ 2 end,
        function() return -object end,
        function() return #object end,
        function() return object .. "text" end,
        function() return object == other end,
        function() return object < other end,
        function() return object <= other end,
        function() for _ in object do end return nil end,
    }
    for i, case in cases do
        for _ = 1, 3 do
            local ok, err = pcall(case)
            assert(not ok and rawequal(err, object), i)
            -- the next call isn't affected
            assert(pcall(function() return i end))
        end
    end
end)

--- Errors that the VM and the library throw as C++ exceptions, next to the message each one gives
local thrown = {
    ["attempt to index nil"] = function()
        local nothing: any = nil
        return nothing.field
    end,
    ["attempt to perform arithmetic"] = function()
        return ({} :: any) + 1
    end,
    ["invalid argument #1 to 'rep'"] = function()
        string.rep({} :: any, 1)
    end,
    ["assertion failed!"] = function()
        assert(false)
    end,
    ["stack overflow"] = function()
        local function recurse(): number
            return recurse() + 1
        end
        recurse()
    end,
}

check("thrown errors inside raised ones", function()
    for message, throw in thrown do
        -- caught, then raised by return
        local ok, err = pcall(function()
            local inner_ok, inner_err = pcall(throw)
            assert(not inner_ok)
            error(inner_err, 0)
        end)
        assert(not ok and string.find(err, message, 1, true), message)

        -- raised by return, then thrown past the same frames
        ok, err = pcall(function()
            assert(not pcall(raisevalue, value))
            throw()
        end)
        assert(not ok and string.find(err, message, 1, true), message)

        -- the handler of one kind raises the other
        ok = xpcall(raisevalue, throw, value)
        assert(not ok)
        ok = xpcall(throw, function()
            raisevalue(value)
        end)
        assert(not ok)

        -- through a coroutine whose pcall yielded first
        local co = coroutine.create(function()
            local first_ok, first = pcall(function()
                coroutine.yield()
                throw()
            end)
            local second_ok, second = pcall(function()
                coroutine.yield()
                raisevalue(value)
            end)
            assert(not first_ok and not second_ok and second == value)
            return first
        end)
        assert(coroutine.resume(co))
        assert(coroutine.resume(co))
        ok, err = coroutine.resume(co)
        assert(ok and string.find(err, message, 1, true), message)
        assert(pcall(function() end))
    end
end)

check("captured locals are closed", function()
    local read
    pcall(function()
        local captured = 1
        read = function()
            captured += 1
            return captured
        end
        raisevalue(value)
    end)
    local a, b, c, d = 10, 20, 30, 40
    assert(read() == 2 and read() == 3)
    assert(a + b + c + d == 100)
end)

check("nested pcalls", function()
    local ok, inner, err = pcall(function()
        local inner_ok, inner_err = pcall(raisevalue, 1)
        assert(not inner_ok and inner_err == 1)
        return pcall(function()
            pcall(raisevalue, 2)
            raisevalue(3)
        end)
    end)
    assert(ok and inner == false and err == 3)
end)

check("coroutines", function()
    local co = coroutine.create(function()
        coroutine.yield(1)
        raisevalue(value)
    end)
    assert(coroutine.resume(co))
    local ok, err = coroutine.resume(co)
    assert(not ok and err == value and coroutine.status(co) == "dead")
    ok, err = coroutine.resume(co)
    assert(not ok and err == "cannot resume dead coroutine")

    ok, err = pcall(coroutine.wrap(function()
        raisevalue(value)
    end))
    assert(not ok and err == value)

    -- pcall catches an error raised after a yield
    local caught = coroutine.wrap(function()
        local inner_ok, inner_err = pcall(function()
            coroutine.yield("yielded")
            raisevalue(value)
        end)
        coroutine.yield(inner_ok)
        return inner_err
    end)
    assert(caught() == "yielded")
    assert(caught() == false)
    assert(caught() == value)

    -- a continuation raises
    local continued = coroutine.create(function()
        local inner_ok, inner_err = pcall(yieldthenraise)
        assert(not inner_ok)
        return inner_err
    end)
    assert(coroutine.resume(continued))
    ok, err = coroutine.resume(continued, value)
    assert(ok and err == value)
end)

check("the stack and the call count recover", function()
    local function recurse(): number
        return recurse() + 1
    end
    assert(not pcall(recurse))
    for _ = 1, 1000 do
        assert(not pcall(raisevalue, 1))
        assert(not pcall(table.sort, { 2, 1 }, function() raisevalue(1); return true end))
    end
    local ok, sum = pcall(function(...)
        local total = 0
        for i = 1, select("#", ...) do
            total += (select(i, ...))
        end
        return total
    end, 1, 2, 3)
    assert(ok and sum == 6)
    collectgarbage("collect")
end)

if callwithlocal then
    local before = destroyedcount()
    local ok, err = pcall(callwithlocal, function()
        raisevalue(value)
    end)
    assert(not ok and err == value)
    assert(destroyedcount() == before + 1)

    -- raisewithcleanup has a C++ destructor that calls cleanup after lua_raise. The errors cleanup catches must not replace `value`
    local cleaned = 0
    function cleanup()
        cleaned += 1
        assert(not pcall(raisevalue, 1))
        assert(not pcall(string.rep))
    end
    for i = 1, 3 do
        ok, err = pcall(raisewithcleanup, value)
        assert(not ok and err == value and cleaned == i)
    end

    -- lua_raise throws right away in builds that don't return errors
    ok, err = pcall(raisethenthrow, value)
    assert(not ok and (err == value or string.find(err, "thrown after lua_raise", 1, true)))
    assert(pcall(function() end))
end

return "OK"
