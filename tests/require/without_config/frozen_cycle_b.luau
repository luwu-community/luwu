local a = require("./frozen_cycle_a")

-- reading a missing field of the loading module a raises whether or not a is frozen
local ok, err = pcall(function()
    return a.missing
end)
assert(not ok and string.find(err, "cyclic dependency", 1, true), tostring(err))
assert(table.isfrozen(a))

return {}
