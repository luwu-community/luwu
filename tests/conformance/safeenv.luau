-- This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
print("safeenv reset")

local function envChangeInMetamethod()
	-- declare constant so that at O2 this test doesn't interfere with constant folding which we can't deoptimize
	local ten
	ten = 10

	local a = setmetatable({}, {
		__index = function()
			getfenv().math = { abs = function(n) return n*n end }
			return 2
		end
	})

	local b = a.x

	assert(math.abs(ten) == 100)
end

envChangeInMetamethod()

--- a function that replaces a builtin gets the arguments that the builtin ignores
local function replaced_builtin_arguments(x, extra)
	local result
	for i = 1, 1 do
		result = math.sqrt(x, "argument " .. i, extra or missingglobal)
	end
	return result
end

setfenv(replaced_builtin_arguments, { math = { sqrt = function(x, second) return second end } })
assert(replaced_builtin_arguments(4) == "argument 1")

return"OK"
