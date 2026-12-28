local exports = ...

for _, path in { "./failing_module", "./syntax_error" } do
    local first_ok, first_error = pcall(require, path)
    assert(not first_ok, "the first require should raise")

    local second_ok, second_error = pcall(require, path)
    assert(not second_ok, "the second require should load the module again and raise")
    assert(second_error == first_error, tostring(second_error))
end

-- after the failed requires, a field this module lacks reads as nil again
assert(exports.missing == nil)
assert(getmetatable(exports) == nil)

return exports
