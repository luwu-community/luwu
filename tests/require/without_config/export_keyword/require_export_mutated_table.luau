-- the binding of an exported table is const but its contents aren't, so the module must read the changed value
local m = require("./export_mutated_table")

m.config.mode = "slow"
assert(m.get_mode() == "slow", "the exporting module should see the changed contents")

return true
