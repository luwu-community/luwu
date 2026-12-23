-- The runtime inliner drops the unreachable CLOSEUPVALS behind an endless loop, and the bytecode validator accepts that.
local function zero()
    return 0
end

local endless = coroutine.wrap(function(n)
    while true do
        local a = zero()
        local capture = function()
            return n
        end
        n = coroutine.yield(a + capture())
    end
end)

for i = 1, 700 do
    assert(endless(i) == i)
end

return 'OK'
