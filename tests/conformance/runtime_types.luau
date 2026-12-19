-- This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
print("testing the runtime types library")

-- each primitive type has one value, distinct from the others: a symbol named after it
assert(type(types.number) == "symbol" and tostring(types.number) == "types.number")
assert(tostring(types["nil"]) == "types.nil")
assert(types.number == types.number)
assert(types.number ~= types.string)
assert(types["function"] ~= types.userdata)
assert(types.class ~= nil)

-- `nil` is a keyword, so its type is read with brackets
assert(types["nil"] ~= nil and types["nil"] ~= types.boolean)

-- a name of the type function library raises and says where it works
local ok, message = pcall(function()
    return types.unionof
end)
assert(not ok)
assert(string.find(tostring(message), "'types.unionof' only exists in type functions", 1, true))

-- any other missing name is nil
assert(types.missing == nil)

-- the library can't be changed
assert(not pcall(function()
    types.number = 1
end))
assert(getmetatable(types) == "The metatable is locked")

return "OK"
