-- This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
print("testing the stack level of a function that a tail call replaced")

--- `marktailcall`, a C++ function from the test, records this as the function that a tail call replaced.
local function replaced()
    return 1
end

local function callee()
    marktailcall(replaced)

    local levels = {}
    for level = 1, 3 do
        local f, name, line, istailcall, iselided = debug.info(level, "fnlte")
        levels[level] = {
            f = f,
            name = name,
            line = line,
            istailcall = istailcall,
            iselided = iselided,
        }
    end

    local found, message = pcall(getfenv, 3)
    assert(not found and string.find(message, "no function environment for tail call at level 3"), message)

    return levels, debug.traceback()
end

local function caller()
    local levels, trace = callee()
    return levels, trace
end

local levels, trace = caller()

assert(levels[1].f == callee and levels[1].name == "callee")
assert(levels[1].istailcall and not levels[1].iselided)

assert(levels[2].f == nil and levels[2].name == "replaced" and levels[2].line == 6)
assert(levels[2].iselided and not levels[2].istailcall)

assert(levels[3].f == caller and levels[3].name == "caller" and levels[3].line == 31)
assert(not levels[3].iselided and not levels[3].istailcall)

assert(string.find(trace, "function callee\n%(%.%.%.tail calls%.%.%.%)\n[^\n]*:6 function replaced\n[^\n]*:31 function caller\n"), trace)

return 'OK'
