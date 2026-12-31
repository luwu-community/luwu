local frozen = require("./frozen_exports")
assert(frozen.name == "frozen")
assert(table.isfrozen(frozen))
assert(getmetatable(frozen) == nil, "the metatable set while loading should be removed")

assert(require("./frozen_exports_replaced").replaced)

local a = require("./frozen_cycle_a")
assert(a.name == "a" and a.missing == nil)

return true
