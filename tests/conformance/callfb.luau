-- This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
print("testing CALLFB with call feedback collection off")

-- CALLFB is two words whatever collects feedback: a call or method call through it continues after both
local obj = { v = 3 }

function obj:get(x)
  return self.v + x
end

local function twentyTwo()
  return 22
end

local function sum()
  local function inner(n)
    local a = obj:get(n)
    local b = twentyTwo()
    return a + b + obj:get(twentyTwo())
  end

  local s = 0
  for i = 1, 3 do
    s += inner(i)
  end
  return s
end

assert(sum() == 156)

return('OK')
