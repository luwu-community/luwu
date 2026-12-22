--[=[
    Nested declarations with every placement (rfcs/nested-declarations.md): each case declares its own trait and class
    holding public and private nested classes that are `static`, `shared`, per class or per object, and reads them
    through the trait, an implementing class and an object, from methods, closures and coroutines, in a loop long
    enough for the JIT inliner.
]=]

const core = require("../core")

type Gen = core.Gen

const LOOPS = { 3, 40, 700 }

const TEMPLATE = [====[
trait $t$
    public $own$class Pub(public v: number)
        public shared k = $k1$
        public function get(self) return self.v + self.k end
        public function make(n) return $t$.Pub(n) end
    end
    public static class Stat(public n: number) end
    $key_access$class Key(public n: number)
        public function add(self, b) return self.n + b end
    end
    public shared class Shr(public w: number)
        public function twice(self) return self.w * 2 end
    end
    public inherit(objects) class Per(public p: number)
        public function plus(self, b) return self.p + b end
    end
    public function per(self, i) return self.Per(i):plus($k3$) end
    public function same(self) return self.Per(1) is self.Per end
    public function hidden(self, i) return $t$.Key(i):add(i + $k2$) end
    public function closure(self, i)
        const key = $t$.Key(i)
        return function() return key:add($k2$) end
    end
    public function list(self, i)
        return { $t$.Key(i).n, $t$.Key(i):add($k2$), self.Shr(i).w }
    end
end
class $c$(public q: number = 1) implements $t$
    public class In(public a: number, public o: unknown)
        public function sum(self) return self.a + $t$.Pub(0):get() end
    end
    private class Hid(public h: number) end
    public function priv(i) return $c$.Hid(i).h + $k3$ end
end
class $d$(public q: number = 2) implements $t$ end
do
    $helper$
    local o, p = $c$(), $d$()
    for i = 1, $loops$ do
        $swap$
        $fresh$
        const got = step(o, p, i)
        const want = $want_sum$
        if got ~= want then
            failures += 1
            print(`MISMATCH case $id$: i={i} got {got} want {want}`)
            break
        end
    end
end
]====]

local function nested_case(gen: Gen, id: number): string
    const rng = gen.rng
    const t, c, d = `NmT{id}`, `NmC{id}`, `NmD{id}`
    const k1, k2, k3 = rng:int(1, 99), rng:int(1, 99), rng:int(1, 99)
    const own_default = rng:int(0, 1) == 1
    const loops = LOOPS[rng:int(1, #LOOPS)]
    const private_shared = rng:int(0, 1) == 1

    -- each entry is an expression reading a nested class and the function of `i` it must equal
    const reads = {
        { `{t}.Pub(i):get()`, `(i + {k1})` },
        { `{t}.Pub.make(i).v`, "i" },
        { `{c}.Stat(i).n`, "i" },
        { `{t}.Stat(i).n`, "i" },
        { "o.Per(i).p", "i" },
        { "o:per(i)", `(i + {k3})` },
        { "o:hidden(i)", `(i * 2 + {k2})` },
        { "p:hidden(i)", `(i * 2 + {k2})` },
        { "o:closure(i)()", `(i + {k2})` },
        { `{c}.In(i, o):sum()`, `(i + {k1})` },
        { `{c}.priv(i)`, `(i + {k3})` },
        { "p.Shr(i):twice()", "(i * 2)" },
        { "coroutine.wrap(o.hidden)(o, i)", `(i * 2 + {k2})` },
        { `coroutine.wrap(function(x) const y = coroutine.yield({t}.Pub(x)) return o:hidden(y) end)(i).v`, "i" },
        { `(o.Per == o.Per and o:same() and 1 or 0)`, "1" },
        { `(match {t}.Pub(i) case is {t}.Pub(z) then z + 1 else -1)`, "(i + 1)" },
        { `(match o.Per(i) case is {t}.Pub(z) then -1 else i)`, "i" },
        { `S(o:list(i))`, `((i * 3 + {k2}) % 9973)` },
        { `#class.children({t})`, tostring(if private_shared then 4 else 5) },
    }

    const got, want = {}, {}
    for _ = 1, rng:int(2, 7) do
        const read = reads[rng:int(1, #reads)]
        table.insert(got, read[1])
        table.insert(want, read[2])
    end

    -- the reads run as arguments of a helper, inside a method, or across a yield
    const total = table.concat(got, " + ")
    const shape = rng:int(1, 4)
    const helper = if shape == 1 then
        `const function step(o, p, i) return {total} end`
    elseif shape == 2 then
        `const function step(o, p, i)\n        const r = \{ {table.concat(got, ", ")} \}\n        local s = 0\n        for _, v in r do s += v end\n        return s\n    end`
    elseif shape == 3 then
        `const run = coroutine.wrap(function(o, p, i)\n        while true do\n            o, p, i = coroutine.yield({total})\n        end\n    end)\n    const function step(o, p, i) return run(o, p, i) end`
    else
        `const function step(o, p, i)\n        const ok, r = pcall(function() return {total} end)\n        return if ok then r else error(r, 0)\n    end`

    const swap = if rng:int(0, 1) == 1 then "if i % 5 == 0 then o, p = p, o end" else ""
    const fresh = if rng:int(0, 1) == 1 then `if i % 3 == 0 then o = {c}(i) end` else ""
    const values = {
        t = t,
        own = if own_default then "" else "own ",
        k1 = tostring(k1),
        key_access = if private_shared then "private " else "public ",
        k3 = tostring(k3),
        k2 = tostring(k2),
        c = c,
        d = d,
        helper = helper,
        loops = tostring(loops),
        swap = swap,
        fresh = fresh,
        want_sum = table.concat(want, " + "),
        id = tostring(id),
    }
    return (string.gsub(TEMPLATE, "%$([^%$]+)%$", values))
end

return {
    name = "nested_members",
    luwu = true,
    fflags = {
        "LuwuClasses",
        "LuwuTraits",
        "DebugLuwuNestedDeclarations",
        "DebugLuwuMatchExpressions",
        "LuwuDestructuring",
    },
    cases = { nested_case },
}
