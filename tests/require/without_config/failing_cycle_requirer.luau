assert(not pcall(require, "./failing_cycle_a"))

-- b was cached while a was loading, so it still holds the exports table a never filled.
local b = require("./failing_cycle_b")
local ok = pcall(function()
    return b.a.value
end)
assert(not ok, "read a field of a module that failed to load")

return true
