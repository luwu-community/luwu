assert(not pcall(require, "./failing_cycle_a"))

-- The cached b still holds the exports table that a never filled.
local b = require("./failing_cycle_b")
local ok = pcall(function()
    return b.a.value
end)
assert(not ok, "read a field of a module that failed to load")

return true
