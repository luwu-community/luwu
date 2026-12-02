--!strict
-- Nanoseconds per call of the Unicode text functions on the short strings real code passes them: names, tags, file
-- names and chat lines. Run it from this folder with DebugLuwuUnicodeText on:
--
--     luwu --fflags=true short.luau
--
-- `#s` and `string.lower` are there for scale. Benchmark with a release build: an assert-enabled one is slower.

local ascii: { string } = {
    "PlayerName123",
    "xX_Sniper_Xx",
    "admin",
    "Moderator",
    "john.smith@example.com",
    "README.md",
    "src/components/Button.tsx",
    "feature/login-page",
    "New York",
    "TODO",
    "Hello, how is everyone doing today?",
    "Can someone help me with the second boss? I keep dying at the same spot.",
    "Error: connection refused (ECONNREFUSED) while fetching https://api.example.com/v2/users",
    "The Quick Brown Fox",
    "item_sword_legendary_03",
    "OK",
}

local mixed: { string } = {
    "José",
    "Zoë_Müller",
    "ÉLODIE",
    "Ølstykke",
    "Straße 12, München",
    "İstanbul",
    "Владимир",
    "Αθήνα",
    "東京タワー",
    "김민준",
    "Résumé — Final (v2).pdf",
    "naïve café crème brûlée",
    "gg wp 😂😂 that was close",
    "Team 🇧🇷 vs 🇯🇵 starts at 18:00!",
    "Merci beaucoup pour votre aide, c'était très utile 👍🏽",
    "Ich möchte mein Passwort zurücksetzen, aber die E-Mail kommt nicht an.",
}

type Benchmark = {
    name: string,
    run: (strings: { string }) -> (),
}

local sink = 0

local benchmarks: { Benchmark } = {
    {
        name = "#s",
        run = function(strings)
            for _, s in strings do
                sink += #s
            end
        end,
    },
    {
        name = "string.lower",
        run = function(strings)
            for _, s in strings do
                sink += #string.lower(s)
            end
        end,
    },
    {
        name = "lowercase",
        run = function(strings)
            for _, s in strings do
                sink += #string.lowercase(s)
            end
        end,
    },
    {
        name = "casefold",
        run = function(strings)
            for _, s in strings do
                sink += #string.casefold(s)
            end
        end,
    },
    {
        name = "casefold(a) == casefold(b)",
        run = function(strings)
            local previous = strings[#strings]
            for _, s in strings do
                if string.casefold(s) == string.casefold(previous) then
                    sink += 1
                end
                previous = s
            end
        end,
    },
    {
        name = "casefold(a) == casefold(upper a)",
        run = function(strings)
            for _, s in strings do
                if string.casefold(s) == string.casefold(string.upper(s)) then
                    sink += 1
                end
            end
        end,
    },
    {
        name = "textlen",
        run = function(strings)
            for _, s in strings do
                sink += string.textlen(s)
            end
        end,
    },
    {
        name = "textsub(s, 1, 10)",
        run = function(strings)
            for _, s in strings do
                sink += #string.textsub(s, 1, 10)
            end
        end,
    },
    {
        name = "for utf8.graphemes",
        run = function(strings)
            for _, s in strings do
                for _ in utf8.graphemes(s) do
                    sink += 1
                end
            end
        end,
    },
    {
        name = "normalize",
        run = function(strings)
            for _, s in strings do
                sink += #utf8.normalize(s)
            end
        end,
    },
}

-- nanoseconds per string, from the fastest of several half-second runs
local function measure(benchmark: Benchmark, strings: { string }): number
    local best = math.huge
    for _ = 1, 5 do
        local rounds = 0
        local start = os.clock()
        repeat
            benchmark.run(strings)
            rounds += 1
        until os.clock() - start > 0.1
        best = math.min(best, (os.clock() - start) / rounds / #strings)
    end
    return best * 1e9
end

print(string.format("%-34s %8s %8s", "ns per call", "ascii", "mixed"))
for _, benchmark in benchmarks do
    print(string.format("%-34s %8.1f %8.1f", benchmark.name, measure(benchmark, ascii), measure(benchmark, mixed)))
end
assert(sink > 0)
