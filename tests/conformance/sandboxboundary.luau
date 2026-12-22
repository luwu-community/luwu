-- This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
print "testing sandbox boundaries"

-- `bounded(f, ...)` comes from the test harness: it calls `f` with the sandbox boundary set above the frames that called it

local function host_only()
    return "host"
end

local function find_host(start: number)
    for level = start, 64 do
        local ok, f = pcall(debug.info, level + 1, "f")
        if not ok then
            return false
        end
        if f == host_only then
            return true
        end
    end
    return false
end

local function crosses_boundary(level: number): boolean
    -- the level is counted from the caller: this function and pcall add two frames
    local ok, message = pcall(debug.info, level + 2, "f")
    return not ok and string.find(message, "Attempt to access a function across a sandbox-protected boundary", 1, true) ~= nil
end

-- debug.info stops at the bounded function, and the "f" option raises past it
local function probe()
    assert(debug.info(1, "f") == probe)
    assert(crosses_boundary(2))
    assert(select("#", debug.info(2, "sl")) == 0)
    return "probed"
end

local function host_caller()
    local _ = host_only
    return bounded(probe)
end
assert(host_caller() == "probed")

-- without the boundary, the same walk reaches the caller
local function unbounded_probe()
    return debug.info(2, "f")
end
local function unbounded_caller()
    return unbounded_probe()
end
assert(unbounded_caller() == unbounded_caller)

-- frames above the boundary stay visible
local function inner()
    return debug.info(2, "f"), crosses_boundary(3)
end
local function outer()
    return inner()
end
local seen_outer, crossed = bounded(outer)
assert(seen_outer == outer)
assert(crossed)

-- no level reaches the host functions under the boundary
local function search()
    return find_host(1)
end
local function host_search()
    host_only()
    return bounded(search)
end
assert(host_search() == false)

-- debug.traceback leaves out the frames under the boundary
local function secret_host_frame()
    return bounded(function()
        return debug.traceback()
    end)
end
local trace = secret_host_frame()
assert(not trace:find("secret_host_frame"))

-- getfenv and setfenv refuse levels under the boundary
local function fenv_probe()
    assert(getfenv(1) ~= nil)
    assert(not pcall(getfenv, 3))
    assert(not pcall(setfenv, 3, {}))
    return "fenv"
end
assert(bounded(fenv_probe) == "fenv")

-- error positions under the boundary are left out
local ok, message = pcall(function()
    bounded(error, "boom", 2)
end)
assert(not ok)
assert(message == "boom")

local function passthrough(f, ...)
    return f(...)
end
local ok_unbounded, message_unbounded = pcall(function()
    passthrough(error, "boom", 2)
end)
assert(not ok_unbounded)
assert(message_unbounded:find("sandboxboundary.luau:%d+: boom"))

-- the boundary is restored after an error unwinds through the bounded call
assert(not pcall(bounded, function()
    error("unwind")
end))
assert(unbounded_caller() == unbounded_caller)

-- a pcall inside the bounded function keeps the boundary after catching an error
local function caught()
    assert(not pcall(error, "inner"))
    return crosses_boundary(2)
end
assert(bounded(caught))

-- nested bounded calls restore the outer boundary on return
local function nested()
    local inner_crossed = bounded(function()
        return crosses_boundary(2)
    end)
    return inner_crossed, debug.info(1, "f") == nested, crosses_boundary(2)
end
local nested_inner, nested_self, nested_past = bounded(nested)
assert(nested_inner)
assert(nested_self == true)
assert(nested_past)

-- a coroutine started inside the bounded function walks its own stack
local function coroutine_probe()
    local co = coroutine.create(function()
        return debug.info(1, "f") ~= nil, debug.info(2, "f")
    end)
    local _, has_self, past = coroutine.resume(co)
    return has_self, past
end
local co_self, co_past = bounded(coroutine_probe)
assert(co_self == true)
assert(co_past == nil)

return "OK"
