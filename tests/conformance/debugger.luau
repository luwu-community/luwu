-- This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
print "testing debugger" -- note, this file can't run in isolation from C tests

local a = 5

function foo(b, ...)
	print("in foo", b)
	a = 6
end

breakpoint(8)

foo(50, 42)

breakpoint(16) -- next line
print("here")

function coro(arg)
	print("before coro break")
	a = arg
	print("after coro break")
	return 42
end

breakpoint(20) -- break inside coro()

a = 7

local co = coroutine.create(coro)
local _, res = coroutine.resume(co, 8) -- this breaks and resumes!
assert(res == 42)

local cof = coroutine.wrap(coro)
assert(cof(9) == 42) -- this breaks and resumes!

function corobad()
	print("before coro break")
	error("oops")
end

assert(a == 9)

breakpoint(38) -- break inside corobad()

local co = coroutine.create(corobad)
assert(coroutine.resume(co) == false) -- this breaks, resumes and dies!

function bar()
	print("in bar")
end

breakpoint(49)
breakpoint(49, false) -- validate that disabling breakpoints works

bar()

local function breakpointSetFromMetamethod()
	local a = setmetatable({}, {
		__index = function()
			breakpoint(67)
			return 2
		end
	})

	local b = a.x

	assert(b == 2)
end

breakpointSetFromMetamethod()

-- break inside function with non-monotonic line info
local function cond(a)
	if a then
		print('a')
	else
		print('not a')
	end
end

breakpoint(77)

pcall(cond, nil) -- prevent inlining

local function continueLocals()
	repeat
		local x = tostring(game)
		do continue end
		local a1, a2, a3, a4, a5, a6
	until pcall(
		function()
			print("1")
			print("2")
		end, nil
	) or true
end

breakpoint(93)

pcall(continueLocals, nil) -- prevent inlining

--- Checks pcall and xpcall while the host's debugprotectederror callback breaks on each error or raises one.
local function protected_errors()
    errexchange(0) -- reset recorded error count

    do
        local calls = 0
        local ok, result = coroutine.wrap(function()
            return xpcall(error, function(err)
                calls += 1
                return "handled; " .. err
            end, "original", 0)
        end)()
        assert(not ok)
        assert(result == "handled; original")
        assert(calls == 1)
        assert(errexchange(0) == 1)
    end

    do
        local calls = 0
        local ok, result = xpcall(function()
            error("original", 0)
        end, function()
            calls += 1
            error()
        end)
        assert(not ok)
        assert(result == "error in error handling")
        assert(calls == 1)
        assert(errexchange(0) == 1)
    end

    do
        local ok, result = xpcall(table.create, function(err)
            return err
        end, 1e6)
        assert(not ok)
        assert(result == "not enough memory")
        assert(errexchange(0) == 1)
    end

    do
        local calls = 0
        failnextdebugerror()
        local ok, result = xpcall(error, function()
            calls += 1
            return "handled"
        end, "original", 0)
        assert(not ok)
        assert(result == "error in error handling")
        assert(calls == 0)
        assert(errexchange(0) == 1)
    end

    do
        local calls = 0
        failnextdebugerror()
        local ok, result = xpcall(function()
            error("original", 0)
        end, function()
            calls += 1
            return "handled"
        end)
        assert(not ok)
        assert(result == "error in error handling")
        assert(calls == 0)
        assert(errexchange(0) == 1)
    end

    do
        failnextdebugerror()
        local ok, result = pcall(error, "original", 0)
        assert(not ok)
        assert(result == "error in error handling")
        assert(errexchange(0) == 1)
    end
end

protected_errors()
setfenv(protected_errors, getfenv())
protected_errors()

return 'OK'
