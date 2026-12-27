-- freezes its exports table and then requires another module
local exports = ...
exports.name = "frozen"
table.freeze(exports)

local dependency = require("./dependency")
assert(table.isfrozen(exports), "require should leave the exports table frozen")

return exports
