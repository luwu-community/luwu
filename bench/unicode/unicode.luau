--!strict
-- Luwu's side of the Unicode comparison with Python and Node. compare.luwu runs it with DebugLuwuUnicodeText on, from a
-- folder where `samples` returns the lines of samples.txt.
local samples: { string } = require("./samples")

local function hex(s: string): string
    return (string.gsub(s, ".", function(c: string): string
        return string.format("%02X", string.byte(c))
    end))
end

local function count_graphemes(s: string): number
    local count = 0
    for _ in utf8.graphemes(s) do
        count += 1
    end
    return count
end

type Operation = {
    name: string,
    run: (string) -> string,
}

local operations: { Operation } = {
    { name = "lower", run = function(s) return string.lowercase(s) end },
    { name = "upper", run = function(s) return string.uppercase(s) end },
    { name = "casefold", run = function(s) return string.casefold(s) end },
    { name = "lower_tr", run = function(s) return string.lowercase(s, "tr") end },
    { name = "upper_tr", run = function(s) return string.uppercase(s, "tr") end },
    { name = "nfc", run = function(s) return utf8.normalize(s, "nfc") end },
    { name = "nfd", run = function(s) return utf8.normalize(s, "nfd") end },
    { name = "nfkc", run = function(s) return utf8.normalize(s, "nfkc") end },
    { name = "nfkd", run = function(s) return utf8.normalize(s, "nfkd") end },
    { name = "graphemes", run = function(s) return tostring(count_graphemes(s)) end },
    { name = "utf16le", run = function(s) return string.transcode(s, "utf16le") end },
}

for _, operation in operations do
    for index, sample in samples do
        local result = operation.run(sample)
        if operation.name ~= "graphemes" then
            result = hex(result)
        end
        print(`result\t{operation.name}\t{index}\t{result}`)
    end
end

-- throughput over about 1 MB of mixed text and 1 MB of ASCII
local mixed = string.rep(table.concat(samples, "\n"), math.ceil(1000000 / #table.concat(samples, "\n")))
local ascii = string.rep(samples[1] .. "\n", math.ceil(1000000 / (#samples[1] + 1)))
local nfd_mixed = utf8.normalize(mixed, "nfd")

local timed: { Operation } = {
    operations[1],
    operations[2],
    operations[3],
    operations[6],
    operations[7],
    { name = "nfc_of_nfd", run = function(_) return utf8.normalize(nfd_mixed, "nfc") end },
    operations[10],
    operations[11],
}

for _, operation in timed do
    for _, corpus in { { name = "mixed", text = mixed }, { name = "ascii", text = ascii } } do
        local rounds = 0
        local start = os.clock()
        repeat
            operation.run(corpus.text)
            rounds += 1
        until os.clock() - start > 0.5
        local seconds = (os.clock() - start) / rounds
        print(`time\t{operation.name}\t{corpus.name}\t{string.format("%.1f", #corpus.text / seconds / 1e6)}`)
    end
end
