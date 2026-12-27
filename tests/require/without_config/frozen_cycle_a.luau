local exports = ...
exports.name = "a"
table.freeze(exports)

require("./frozen_cycle_b")

return exports
