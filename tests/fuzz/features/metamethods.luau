--[=[
    Metamethods on objects, class values and trait values (rfcs/classes): arithmetic, `..`, unary minus, comparisons,
    `#`, calls and `for` loops over objects, reflected operators (`3 + v`) on objects and class values, metamethods a
    class gets from a trait, compound assignments, and loops whose operand is a number on most iterations and an object
    on others, so native code that speculated on numbers has to leave its fast path.

    Every metamethod reduces its result with `% 9973`. An operator's result is an `FzmV` object, and `fzm_n` reads its
    value back, so the model only tracks numbers. `__sub` records `s` in the trace, so the model checks how many times
    and in which order the VM calls it.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr
type Env = core.Env

const wrap = core.wrap

const PRELUDE = [====[
local function fzm_n(x)
    if type(x) == "number" then
        return x
    end
    return x.v
end

class FzmV(v: number)
    function __add(self, b) return FzmV((fzm_n(self) + fzm_n(b)) % 9973) end
    function __sub(self, b) return FzmV((fzm_n(self) - fzm_n(tick("s") and b)) % 9973) end
    function __mul(self, b) return FzmV((fzm_n(self) * fzm_n(GC(b))) % 9973) end
    function __mod(self, b) return FzmV(fzm_n(self) % (fzm_n(b) % 97 + 1)) end
    function __idiv(self, b) return FzmV(fzm_n(self) // (fzm_n(b) % 97 + 1)) end
    function __concat(self, b) return FzmV((fzm_n(self) * 31 + fzm_n(b)) % 9973) end
    function __radd(self, a) return FzmV((fzm_n(a) + self.v) % 9973) end
    function __rsub(self, a) return FzmV((fzm_n(a) - fzm_n(tick("s") and self)) % 9973) end
    function __rmul(self, a) return FzmV((fzm_n(a) * fzm_n(GC(self))) % 9973) end
    function __rmod(self, a) return FzmV(fzm_n(a) % (self.v % 97 + 1)) end
    function __ridiv(self, a) return FzmV(fzm_n(a) // (self.v % 97 + 1)) end
    function __rconcat(self, a) return FzmV((fzm_n(a) * 31 + self.v) % 9973) end
    function __unm(self) return FzmV((9973 - self.v) % 9973) end
    function __eq(self, b) return self.v == b.v end
    function __lt(self, b) return self.v < b.v end
    function __le(self, b) return self.v <= b.v end
    function __len(self) return self.v end
    function __call(self, x) return (self.v + x) % 9973 end
    function __iter(self)
        local i = 0
        local n = self.v % 5
        return function()
            i += 1
            if i > n then
                return nil
            end
            return i, (self.v + i) % 9973
        end
    end
end

trait FzmArith
    expect v: number

    function __add(self, b) return FzmV((fzm_n(self) + fzm_n(b)) % 9973) end
    function __radd(self, other) return FzmV((fzm_n(other) + self.v) % 9973) end
    function __len(self) return (self.v * 2) % 9973 end
end

class FzmW(v: number) implements FzmArith
end

class FzmK
    static k = 7

    static function __add(Self, o) return (Self.k + fzm_n(o)) % 9973 end
    static function __radd(Self, o) return (fzm_n(o) + Self.k) % 9973 end
    static function __mul(Self, o) return (Self.k * fzm_n(o)) % 9973 end
    static function __rmul(Self, o) return (fzm_n(o) * Self.k) % 9973 end
    static function __len(Self) return Self.k end
    static function __iter(Self)
        local i = 0
        return function()
            i += 1
            if i > 3 then
                return nil
            end
            return i, (Self.k * i) % 9973
        end
    end
end

trait FzmT
    own function __add(trait, o) return (fzm_n(o) + 40) % 9973 end
    own function __radd(trait, o) return (fzm_n(o) + 40) % 9973 end
    own function __len(trait) return 2 end
end
]====]

type Op = "+" | "-" | "*" | "%" | "//" | ".."

--- The model of an `FzmV` operator applied to two values
local function apply(op: Op, a: number, b: number): number
    if op == "+" then
        return wrap(a + b)
    elseif op == "-" then
        return wrap(a - b)
    elseif op == "*" then
        return wrap(a * b)
    elseif op == "%" then
        return a % (b % 97 + 1)
    elseif op == "//" then
        return a // (b % 97 + 1)
    end
    return wrap(a * 31 + b)
end

--- An operand of an operator: a number, or an object whose value the model knows. `FzmW` objects only have `+`.
type Operand = {
    code: string,
    eval: (env: Env) -> number,
    object: boolean,
    --- the operand is an `FzmW`, which only has `+`
    plus_only: boolean,
}

local function number_operand(gen: Gen, depth: number): Operand
    const e = gen:expr(depth + 1)
    return {
        code = `({e.code})`,
        eval = e.eval,
        object = false,
        plus_only = false,
    }
end

local object_operand: (gen: Gen, depth: number) -> Operand

--- An `FzmV` built from an operand pair with at least one object
local function operator_result(gen: Gen, depth: number): Operand
    const op: Op = gen.rng:pick({ "+", "-", "*", "%", "//", ".." } :: { Op })
    local left = if gen.rng:chance(0.6) then object_operand(gen, depth + 1) else number_operand(gen, depth)
    local right = if left.object and gen.rng:chance(0.5) then number_operand(gen, depth) else object_operand(gen, depth + 1)
    if op ~= "+" and (left.plus_only or right.plus_only) then
        left = if left.object then { code = `FzmV({left.code}.v)`, eval = left.eval, object = true, plus_only = false } else left
        right = if right.object then { code = `FzmV({right.code}.v)`, eval = right.eval, object = true, plus_only = false } else right
    end

    const ticks = op == "-"
    return {
        code = `({left.code} {op} {right.code})`,
        eval = function(env)
            const a = left.eval(env)
            const b = right.eval(env)
            if ticks then
                table.insert(env.trace, "s")
            end
            return apply(op, a, b)
        end,
        object = true,
        plus_only = false,
    }
end

object_operand = function(gen: Gen, depth: number): Operand
    const deep = depth >= 4
    const form = if deep then gen.rng:int(1, 2) else gen.rng:int(1, 4)
    if form == 1 or form == 2 then
        const e = gen:expr(depth + 1)
        const plus_only = form == 2
        return {
            code = `{if plus_only then "FzmW" else "FzmV"}({e.code})`,
            eval = e.eval,
            object = true,
            plus_only = plus_only,
        }
    elseif form == 3 then
        const inner = object_operand(gen, depth + 1)
        const code = if inner.plus_only then `(-FzmV({inner.code}.v))` else `(-{inner.code})`
        return {
            code = code,
            eval = function(env)
                return wrap(9973 - inner.eval(env))
            end,
            object = true,
            plus_only = false,
        }
    end
    return operator_result(gen, depth)
end

local function arithmetic(gen: Gen, depth: number): Expr
    const result = operator_result(gen, depth)
    return core.expr_of(`fzm_n{result.code}`, result.eval)
end

type Comparison = "<" | "<=" | ">" | ">=" | "==" | "~="

local function comparison(gen: Gen, depth: number): Expr
    const a = object_operand(gen, depth)
    const b = object_operand(gen, depth)
    const yes = gen:expr(depth + 1)
    const no = gen:expr(depth + 1)
    const op: Comparison = gen.rng:pick({ "<", "<=", ">", ">=", "==", "~=" } :: { Comparison })
    -- `FzmW` has no comparisons, so compare plain `FzmV`s of the same values
    const left = if a.plus_only then `FzmV({a.code}.v)` else a.code
    const right = if b.plus_only then `FzmV({b.code}.v)` else b.code
    const code = `(if {left} {op} {right} then {yes.code} else {no.code})`
    return core.expr_of(code, function(env)
        const x = a.eval(env)
        const y = b.eval(env)
        const holds =
            if op == "<" then
                x < y
            elseif op == "<=" then
                x <= y
            elseif op == ">" then
                x > y
            elseif op == ">=" then
                x >= y
            elseif op == "==" then
                x == y
            else
                x ~= y
        return if holds then yes.eval(env) else no.eval(env)
    end)
end

local function length(gen: Gen, depth: number): Expr
    const form = gen.rng:int(1, 4)
    if form == 3 then
        return core.expr_of("#FzmK", function()
            return 7
        end)
    elseif form == 4 then
        return core.expr_of("#FzmT", function()
            return 2
        end)
    end

    const o = object_operand(gen, depth)
    return core.expr_of(`#{o.code}`, function(env)
        const n = o.eval(env)
        return if o.plus_only then wrap(n * 2) else n
    end)
end

local function object_call(gen: Gen, depth: number): Expr
    const o = object_operand(gen, depth)
    const x = gen:expr(depth + 1)
    const callee = if o.plus_only then `FzmV({o.code}.v)` else o.code
    return core.expr_of(`{callee}({x.code})`, function(env)
        const n = o.eval(env)
        return wrap(n + x.eval(env))
    end)
end

--- Class and trait values with operators, either side of the value
local function class_value(gen: Gen, depth: number): Expr
    const x = gen:expr(depth + 1)
    const form = gen.rng:int(1, 6)
    const codes = {
        `(FzmK + {x.code})`,
        `({x.code} + FzmK)`,
        `(FzmK * {x.code})`,
        `({x.code} * FzmK)`,
        `(FzmT + {x.code})`,
        `({x.code} + FzmT)`,
    }
    return core.expr_of(codes[form], function(env)
        const n = x.eval(env)
        if form <= 2 then
            return wrap(n + 7)
        elseif form <= 4 then
            return wrap(n * 7)
        end
        return wrap(n + 40)
    end)
end

--- A generic `for` over an object or a class value, which runs its `__iter`
local function iteration(gen: Gen, depth: number): Expr
    local o: Operand
    core.in_function(gen, function()
        gen.returnable = false
        o = object_operand(gen, depth)
    end)
    const over_class = gen.rng:chance(0.25)
    const subject = if over_class then "FzmK" elseif o.plus_only then `FzmV({o.code}.v)` else o.code
    const s = gen:fresh("ms")
    const x = gen:fresh("mx")
    const lines = {
        `(function()`,
        `    local {s} = 0`,
        `    for _, {x} in {subject} do`,
        `        {s} = ({s} + {x}) % 9973`,
        `    end`,
        `    return {s}`,
        `end)()`,
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        if over_class then
            return 42
        end
        const n = o.eval(env)
        local total = 0
        for i = 1, n % 5 do
            total = wrap(total + wrap(n + i))
        end
        return total
    end)
end

--[=[
    A loop whose operand is a number on most iterations and an object on others. With `switch` past a few iterations,
    native code has run the loop on numbers before the object reaches it.
]=]
local function alternating(gen: Gen, depth: number): Expr
    local a: Expr
    core.in_function(gen, function()
        gen.returnable = false
        a = gen:expr(depth + 1)
    end)
    const iterations = gen.rng:int(2, 40)
    const switch = gen.rng:int(1, iterations)
    const every = gen.rng:chance(0.5)
    -- only operators whose number form can't divide by zero
    const op: Op = gen.rng:pick({ "+", "-", "*" } :: { Op })
    const acc = gen:fresh("ma")
    const i = gen:fresh("mi")
    const x = gen:fresh("mx")
    const condition = if every then `{i} % {switch} == 0` else `{i} == {switch}`
    const left_object = gen.rng:chance(0.5)
    const update =
        if left_object then
            `        {acc} = fzm_n({x} {op} {acc}) % 9973`
        else
            `        {acc} = fzm_n({acc} {op} {x}) % 9973`
    const lines = {
        `(function()`,
        `    local {acc} = {a.code}`,
        `    for {i} = 1, {iterations} do`,
        `        local {x} = if {condition} then FzmV({i}) else {i}`,
        update,
        `    end`,
        `    return {acc}`,
        `end)()`,
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        local total = a.eval(env)
        for k = 1, iterations do
            const object = if every then k % switch == 0 else k == switch
            const left = if left_object then k else total
            const right = if left_object then total else k
            if object then
                if op == "-" then
                    table.insert(env.trace, "s")
                end
                total = apply(op, left, right)
            else
                total = apply(op, left, right)
            end
        end
        return total
    end)
end

--- Compound assignments whose right side is an object turn the local into an object
local function compound(gen: Gen, depth: number): Expr
    local a: Expr
    local b: Expr
    local c: Expr
    core.in_function(gen, function()
        gen.returnable = false
        a = gen:expr(depth + 1)
        b = gen:expr(depth + 1)
        c = gen:expr(depth + 1)
    end)
    const t = gen:fresh("mt")
    const first: Op = gen.rng:pick({ "+", "-", "*" } :: { Op })
    const second: Op = gen.rng:pick({ "+", "-", "*" } :: { Op })
    const lines = {
        `(function()`,
        `    local {t} = {a.code}`,
        `    {t} {first}= FzmV({b.code})`,
        `    {t} {second}= {c.code}`,
        `    return fzm_n({t})`,
        `end)()`,
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        local v = a.eval(env)
        const y = b.eval(env)
        if first == "-" then
            table.insert(env.trace, "s")
        end
        v = apply(first, v, y)
        const z = c.eval(env)
        if second == "-" then
            table.insert(env.trace, "s")
        end
        return apply(second, v, z)
    end)
end

return {
    name = "metamethods",
    luwu = true,
    fflags = { "LuwuClasses", "LuwuTraits" },
    prelude = PRELUDE,
    expressions = {
        arithmetic,
        arithmetic,
        comparison,
        length,
        object_call,
        class_value,
        iteration,
        alternating,
        alternating,
        compound,
    },
}
