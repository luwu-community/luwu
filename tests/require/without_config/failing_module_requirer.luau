for attempt = 1, 3 do
    local ok, message = pcall(require, "./failing_module")
    assert(not ok, "require " .. attempt .. " returned " .. tostring(message))
    assert(string.find(message, "not ready") ~= nil, "require " .. attempt .. " raised " .. message)
end

return true
