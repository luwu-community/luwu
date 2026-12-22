--[=[
    Enums and traits whose variants are tags and classes mixed at random: comma lists of tags that share an
    `implements` list, shared fields declared above or below the variants that get them, variants of nested enums,
    classes outside the enum implementing a variant trait, and constructor parameters restated with a computed default.
    Each case declares its own and checks every variant in one polymorphic loop.
]=]

const core = require("../core")

type Gen = core.Gen

const LOOPS = { 6, 60, 900 }

--- A variant's code, the result of its `bonus` method and the number the case's `kind` function maps it to
type Value = {
    code: string,
    bonus: number,
    kind: number,
}

local function value(code: string, bonus: number, kind: number): Value
    return {
        code = code,
        bonus = bonus,
        kind = kind,
    }
end

local function shuffled(gen: Gen, items: { string }): { string }
    const result = table.clone(items)
    for i = #result, 2, -1 do
        const j = gen.rng:int(1, i)
        result[i], result[j] = result[j], result[i]
    end
    return result
end

local function variants_case(gen: Gen, id: number): string
    const rng = gen.rng
    const e = `NtE{id}`
    const w, b1, b2, m = rng:int(1, 50), rng:int(1, 50), rng:int(1, 50), rng:int(2, 9)

    const functions = {
        `    function weigh(self, i) return i * self.w + self:bonus(i) end`,
        `    function bonus(self, i) return self.base end`,
        `    function me(self) return self end`,
        `    function kept(self, i)\n        const c = function() return self end\n        coroutine.yield()\n        return c():weigh(i)\n    end`,
        `    function apply(self, f, i) local r = f(self, i) return r end`,
        `    function down(self, n) if n <= 0 then return self end return self:down(n - 1) end`,
    }
    const both = rng:int(0, 1) == 1
    const members = shuffled(gen, {
        `    shared w = {w}`,
        `    shared base = {b1}`,
        `    variant tag Ta, Tb, Tc`,
        `    variant class Ca(public n: number) end`,
        `    variant class Cr(n: number)\n        n = n * {m}\n    end`,
        `    variant enum Sub\n        tag Sa, Sb\n        class Sc(n: number, k = {b2}) end\n    end`,
        `    variant trait Open\n        function extra(self) return self.w + {b2} end\n    end`,
    })
    const order = if both then { functions, members } else { members, functions }
    const lines = { table.concat(order[1], "\n"), table.concat(order[2], "\n") }

    const values = {
        value(`{e}.Ta`, b1, 1),
        value(`{e}.Tb`, b1, 2),
        value(`{e}.Tc`, b1, 3),
        value(`{e}.Ca({b2})`, b1, 100 + b2),
        value(`{e}.Cr({b2})`, b1, 200 + b2 * m),
        value(`{e}.Sub.Sa`, b1, 4),
        value(`{e}.Sub.Sb`, b1, 5),
        value(`{e}.Sub.Sc({b1})`, b1, 300 + b1 + b2),
        value(`NtO{id}(3)`, b1, 400 + w + b2),
        value(`NtLa{id}`, b1 * m, 6),
        value(`NtLb{id}`, b1 * m, 7),
        value(`NtLc{id}({b2})`, b1 * m, 500 + b2),
    }
    local list, bonus, kinds = {}, {}, {}
    for _ = 1, rng:int(1, 9) do
        const picked = values[rng:int(1, #values)]
        table.insert(list, picked.code)
        table.insert(bonus, tostring(picked.bonus))
        table.insert(kinds, tostring(picked.kind))
    end

    const arms = shuffled(gen, {
        `            case is {e}.Ta then 1`,
        `            case is {e}.Tb then 2`,
        `            case is {e}.Tc then 3`,
        `            case is {e}.Ca(n) then 100 + n`,
        `            case is {e}.Cr(n) then 200 + n`,
        `            case is {e}.Sub.Sa then 4`,
        `            case is {e}.Sub.Sb then 5`,
        `            case is {e}.Sub.Sc(n, k) then 300 + n + k`,
        `            case is NtLa{id} then 6`,
        `            case is NtLb{id} then 7`,
        `            case is NtLc{id}(n) then 500 + n`,
    })

    const checks = shuffled(gen, {
        `chk(x:weigh(i), i * {w} + bonus[n], "weigh")`,
        `chk(kind(x), kinds[n], "kind")`,
        `chk(x:me() == x, true, "me")`,
        `chk(x:apply(function(s, j) return s:weigh(j) + kind(s) end, i), i * {w} + bonus[n] + kinds[n], "apply")`,
        `const co = coroutine.wrap(x.kept) co(x, i) chk(co(), i * {w} + bonus[n], "kept")`,
        `chk(x:down(i % 30) == x, true, "down")`,
        `const t = \{ [x] = i } chk(t[x], i, "key")`,
        `chk(class.implements(x, {e}), true, "implements")`,
        `chk(pcall(function() return (x :: any).nope(i) end), false, "nope")`,
        `const .(p, q) = .(x, i) chk(p:weigh(q), q * {w} + bonus[n], "pair")`,
    })
    const used = {}
    for i = 1, rng:int(2, #checks) do
        table.insert(used, "        do " .. checks[i] .. " end")
    end

    return table.concat({
        `trait {e}`,
        lines[1],
        lines[2],
        "end",
        `trait NtL{id} needs {e}.Open`,
        `    function bonus(self, i) return self.base * {m} end`,
        "end",
        `tag NtLa{id}, NtLb{id} implements NtL{id}`,
        `class NtLc{id}(n: number) implements NtL{id} end`,
        `class NtO{id}(n: number) implements {e}.Open end`,
        "do",
        "    const function kind(x)",
        "        return match x",
        table.concat(arms, "\n"),
        `            case implements {e}.Open then 400 + x:extra()`,
        "            else -1",
        "    end",
        `    const vals = \{ {table.concat(list, ", ")} }`,
        `    const bonus = \{ {table.concat(bonus, ", ")} }`,
        `    const kinds = \{ {table.concat(kinds, ", ")} }`,
        "    local bad = false",
        "    const function chk(got, want, what)",
        "        if got ~= want and not bad then",
        "            bad = true",
        "            failures += 1",
        `            print("MISMATCH case {id}: " .. what .. " got " .. tostring(got) .. " want " .. tostring(want))`,
        "        end",
        "    end",
        `    for i = 1, {LOOPS[rng:int(1, #LOOPS)]} do`,
        "        const n = i % #vals + 1",
        "        const x = vals[n]",
        table.concat(used, "\n"),
        "    end",
        "end",
        "",
    }, "\n")
end

return {
    name = "nested_tags",
    luwu = true,
    fflags = {
        "LuwuClasses",
        "LuwuTraits",
        "DebugLuwuNestedDeclarations",
        "DebugLuwuTags",
        "DebugLuwuMatchExpressions",
        "DebugLuwuBuiltinClasses",
        "DebugLuwuBundles",
        "LuwuDestructuring",
    },
    cases = { variants_case },
}
