-- returns a new table after freezing its exports table and requiring another module
local exports = ...
table.freeze(exports)

require("./dependency")

return { replaced = true }
