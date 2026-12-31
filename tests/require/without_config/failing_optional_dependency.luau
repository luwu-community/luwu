local exports = ...
pcall(require, "./failing_module")
exports.value = 5
return exports
