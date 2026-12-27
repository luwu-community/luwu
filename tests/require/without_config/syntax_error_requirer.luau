local ok, err = pcall(require, "./syntax_error")

assert(not ok, "requiring a module that fails to compile should raise")
assert(string.find(err, "error while loading module:", 1, true), err)

return true
