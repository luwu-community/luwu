--[=[
    Trait member placement and qualified calls (rfcs/classes/traits.md): `shared` and `static` members, a trait that
    needs another and overrides its method, `scoped` functions with a class's qualified implementation
    (`function FzTpMid.enc`), two traits with the same scoped name, scoped statics (`FzTpA:FzTpMid.mk`), and qualified
    calls on receivers whose class changes between iterations or arrives as a parameter.

    The traits and classes are declared once in the prelude. Every member wraps its arithmetic with `% 9973`.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr

const wrap = core.wrap

const PRELUDE = [====[
trait FzTpBase
    public shared const tpk = 7
    public static tps = 11

    public function base_m(self, n)
        return (n + self.tpv) % 9973
    end

    public function over(self, n)
        return (n + 1) % 9973
    end

    public function sbase(n)
        return (n * 2) % 9973
    end
end

trait FzTpMid needs FzTpBase
    public function over(self, n)
        return (n + 2) % 9973
    end

    public scoped function enc(self, n)
        return (n * 3 + self.tpv) % 9973
    end

    public scoped function mk(n)
        return (n + 5) % 9973
    end
end

trait FzTpOther
    public scoped function enc(self, n)
        return (n * 5) % 9973
    end
end

class FzTpA(public tpv: number) implements FzTpMid, FzTpOther
    public shared count_k = 3

    public static function twice(n)
        return (n * 2) % 9973
    end

    public function FzTpMid.enc(self, n)
        return (n * 7 + self.tpv) % 9973
    end

    public function via(self, n)
        return (self:FzTpMid:enc(n) + self:FzTpOther:enc(n)) % 9973
    end
end

class FzTpB(public tpv: number) implements FzTpMid
end

local function FzTpCall(o, n)
    return o:FzTpMid:enc(n)
end
]====]

--- Which class a case constructs: `FzTpA` gives `FzTpMid.enc` its own version, `FzTpB` keeps the trait's.
type TpClass = "A" | "B"

local function pick_class(gen: Gen): TpClass
    return if gen.rng:int(1, 2) == 1 then "A" else "B"
end

--- `FzTpMid.enc` as the class `which` implements it.
local function enc_of(which: TpClass, tpv: number, n: number): number
    return if which == "A" then wrap(n * 7 + tpv) else wrap(n * 3 + tpv)
end

--- A `shared` field of a trait the class implements through `needs`, read through an object or the class.
local function shared_field(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    const which = pick_class(gen)
    const through_class = gen.rng:int(1, 3) == 1
    const read = if through_class then `FzTp{which}.tpk` else `FzTp{which}({a.code}).tpk`
    return core.expr_of(`(({read}) + {b.code}) % 9973`, function(env)
        if not through_class then
            a.eval(env)
        end
        return wrap(7 + b.eval(env))
    end)
end

--- A method the needed trait defines, and one the needing trait overrides.
local function needed_methods(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    const which = pick_class(gen)
    if gen.rng:int(1, 2) == 1 then
        return core.expr_of(`FzTp{which}({a.code}):base_m({b.code})`, function(env)
            const tpv = a.eval(env)
            return wrap(b.eval(env) + tpv)
        end)
    end
    return core.expr_of(`FzTp{which}({a.code}):over({b.code})`, function(env)
        a.eval(env)
        return wrap(b.eval(env) + 2)
    end)
end

--- A qualified call of a scoped method: the class's version, the trait's, or another trait's with the same name.
local function scoped_call(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    if gen.rng:int(1, 3) == 1 then
        return core.expr_of(`FzTpA({a.code}):FzTpOther:enc({b.code})`, function(env)
            a.eval(env)
            return wrap(b.eval(env) * 5)
        end)
    end
    const which = pick_class(gen)
    return core.expr_of(`FzTp{which}({a.code}):FzTpMid:enc({b.code})`, function(env)
        const tpv = a.eval(env)
        return enc_of(which, tpv, b.eval(env))
    end)
end

--- A scoped static read through the class, and statics on the class and on the trait.
local function statics(gen: Gen, depth: number): Expr
    const b = gen:expr(depth + 1)
    const form = gen.rng:int(1, 3)
    if form == 1 then
        const which = pick_class(gen)
        return core.expr_of(`FzTp{which}:FzTpMid.mk({b.code})`, function(env)
            return wrap(b.eval(env) + 5)
        end)
    end
    const call = if form == 2 then "FzTpA.twice" else "FzTpBase.sbase"
    return core.expr_of(`{call}({b.code})`, function(env)
        return wrap(b.eval(env) * 2)
    end)
end

--- A method that makes two qualified calls on `self`.
local function qualified_on_self(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    return core.expr_of(`FzTpA({a.code}):via({b.code})`, function(env)
        const tpv = a.eval(env)
        const n = b.eval(env)
        return wrap(enc_of("A", tpv, n) + wrap(n * 5))
    end)
end

--- Qualified and plain calls on a local whose class alternates between iterations, directly or through a parameter.
local function alternating_receivers(gen: Gen, depth: number): Expr
    local a: Expr
    core.in_function(gen, function()
        gen.returnable = false
        a = gen:expr(depth + 1)
    end)
    const first: TpClass = pick_class(gen)
    const second: TpClass = if first == "A" then "B" else "A"
    const iterations = gen.rng:int(2, 7)
    const through_parameter = gen.rng:int(1, 2) == 1
    const x = gen:fresh("tx")
    const o = gen:fresh("to")
    const acc = gen:fresh("ta")
    const i = gen:fresh("ti")
    const call = if through_parameter then `FzTpCall({o}, {i})` else `{o}:FzTpMid:enc({i})`
    const lines = {
        `(function()`,
        `    local {x} = {a.code}`,
        `    local {acc} = 0`,
        `    for {i} = 1, {iterations} do`,
        `        local {o} = if {i} % 2 == 1 then FzTp{first}({x}) else FzTp{second}({x})`,
        `        {acc} = ({acc} + {call} + {o}:over({i}) + {o}.tpk) % 9973`,
        `    end`,
        `    return {acc}`,
        `end)()`,
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        const tpv = a.eval(env)
        local total = 0
        for k = 1, iterations do
            const which = if k % 2 == 1 then first else second
            total = wrap(total + enc_of(which, tpv, k) + (k + 2) + 7)
        end
        return total
    end)
end

return {
    name = "traits_placement",
    luwu = true,
    fflags = { "LuwuClasses", "LuwuTraits" },
    prelude = PRELUDE,
    expressions = {
        shared_field,
        needed_methods,
        scoped_call,
        statics,
        qualified_on_self,
        alternating_receivers,
        alternating_receivers,
    },
}
