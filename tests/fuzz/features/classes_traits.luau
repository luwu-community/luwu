--[=[
    Classes and traits (rfcs/classes): construction, field reads, methods, metamethods, a field written by a method,
    and a trait's default methods reached through a class that implements it. Also primary constructors with default
    and private parameters, a custom `__init`, a class with more fields than an 8-bit operand holds, objects that
    loops and closures write after a garbage collection, and traits with parameters whose fields a class's `implements`
    list computes from its own parameters.

    The classes are declared once in the prelude. Every method wraps its arithmetic with `% 9973`, so the model computes
    the same values from the arguments it evaluated, in the order the code evaluates them.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr

const wrap = core.wrap

const PRELUDE = [====[
trait FzTrParams(public const p: number, public q: number = 10)
    public r = (p * 2 + q) % 9973
end

trait FzTrCounted(private start: number)
    public count = (start + 1) % 9973
end

class FzTrUser(public x: number) implements FzTrParams(x, 3), FzTrCounted(x * 2)
end

class FzTrOther(public x: number, public y: number) implements FzTrParams(y)
end

class FzPoint
    x
    y

    function sum(self)
        return (self.x + self.y) % 9973
    end

    function scaled(self, k)
        return FzPoint { x = (self.x * k) % 9973, y = (self.y * k) % 9973 }
    end

    function __add(self, other)
        return FzPoint { x = (self.x + other.x) % 9973, y = (self.y + other.y) % 9973 }
    end
end

class FzCell
    value

    function bumped(self, n)
        self.value = (self.value + n) % 9973
        return self
    end
end

trait FzShape
    expect side: number

    function area(self)
        return (self.side * self.side) % 9973
    end

    function grown(self, n)
        return (self:area() + n) % 9973
    end
end

class FzSquare(public side: number) implements FzShape
end

class FzCellPadded
    pad
    value
end

class FzAcc(public total: number, private step: number = 3)
    public function add(self, n)
        self.total = (self.total + n * self.step) % 9973
        return self
    end
end

class FzInit
    public a
    public b
    private hidden

    public function __init(self, x, y)
        self.a = x
        self.b = (x + y) % 9973
        self.hidden = y
    end

    public function get(self)
        return (self.a * 3 + self.b + self.hidden) % 9973
    end
end
]====]

--- How many fields `FzWide` has: past 255, so member indices don't fit an 8-bit operand.
const WIDE_FIELDS = 300

--- A POD class with `WIDE_FIELDS` fields named `f1` up.
local function wide_class(): string
    const lines = { "class FzWide" }
    for i = 1, WIDE_FIELDS do
        table.insert(lines, `    f{i}`)
    end
    table.insert(lines, "end")
    return table.concat(lines, "\n") .. "\n"
end

local function point_sum(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    return core.expr_of(`(FzPoint \{ x = {a.code}, y = {b.code} }):sum()`, function(env)
        const x = a.eval(env)
        return wrap(x + b.eval(env))
    end)
end

local function point_add(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    const c = gen:expr(depth + 1)
    const d = gen:expr(depth + 1)
    const field = gen.rng:pick({ "x", "y" })
    const code = `(FzPoint \{ x = {a.code}, y = {b.code} } + FzPoint \{ x = {c.code}, y = {d.code} }).{field}`
    return core.expr_of(code, function(env)
        const ax, ay = a.eval(env), b.eval(env)
        const cx, cy = c.eval(env), d.eval(env)
        return if field == "x" then wrap(ax + cx) else wrap(ay + cy)
    end)
end

local function point_scaled(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    const k = gen:expr(depth + 1)
    return core.expr_of(`(FzPoint \{ x = {a.code}, y = {b.code} }):scaled({k.code}).x`, function(env)
        const x = a.eval(env)
        b.eval(env)
        return wrap(x * k.eval(env))
    end)
end

--- A method that writes a field and returns its object, called twice in a chain.
local function cell_chain(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    const c = gen:expr(depth + 1)
    return core.expr_of(`(FzCell \{ value = {a.code} }):bumped({b.code}):bumped({c.code}).value`, function(env)
        local v = a.eval(env)
        v = wrap(v + b.eval(env))
        return wrap(v + c.eval(env))
    end)
end

--- A trait's default method calling another default method.
local function square_grown(gen: Gen, depth: number): Expr
    const side = gen:expr(depth + 1)
    const n = gen:expr(depth + 1)
    return core.expr_of(`FzSquare({side.code}):grown({n.code})`, function(env)
        const s = side.eval(env)
        return wrap(wrap(s * s) + n.eval(env))
    end)
end

local function implements_test(gen: Gen, depth: number): Expr
    const side = gen:expr(depth + 1)
    const yes = gen:expr(depth + 1)
    const no = gen:expr(depth + 1)
    const code = `(if class.implements(FzSquare({side.code}), FzShape) then {yes.code} else {no.code})`
    return core.expr_of(code, function(env)
        side.eval(env)
        return yes.eval(env)
    end)
end

--- A primary constructor's default parameter, or one given, read through a private field in a method chain.
local function acc_chain(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const step = if gen.rng:int(1, 2) == 1 then nil else gen.rng:int(1, 5)
    const b = gen:expr(depth + 1)
    const c = gen:expr(depth + 1)
    const constructed = if step then `FzAcc({a.code}, {step})` else `FzAcc({a.code})`
    return core.expr_of(`{constructed}:add({b.code}):add({c.code}).total`, function(env)
        const k = step or 3
        local total = a.eval(env)
        total = wrap(total + b.eval(env) * k)
        return wrap(total + c.eval(env) * k)
    end)
end

local function init_get(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    return core.expr_of(`FzInit({a.code}, {b.code}):get()`, function(env)
        const x = a.eval(env)
        const y = b.eval(env)
        return wrap(x * 3 + wrap(x + y) + y)
    end)
end

--- Fields past the 255th, set by the POD constructor and by an assignment, then read back.
local function wide_fields(gen: Gen, depth: number): Expr
    -- the values are built inside the closure, so nothing in them may leave it
    local a: Expr
    local b: Expr
    local c: Expr
    core.in_function(gen, function()
        gen.returnable = false
        a = gen:expr(depth + 1)
        b = gen:expr(depth + 1)
        c = gen:expr(depth + 1)
    end)
    const low = gen.rng:int(1, 200)
    const high = gen.rng:int(256, WIDE_FIELDS)
    const written = gen.rng:int(250, WIDE_FIELDS)
    const object = gen:fresh("w")
    const code = `(function()\n`
        .. `    local {object} = FzWide \{ f{low} = {a.code}, f{high} = {b.code} }\n`
        .. `    {object}.f{written} = {c.code}\n`
        .. `    return ({object}.f{low} + {object}.f{high} * 3 + {object}.f{written} * 7) % 9973\n`
        .. `end)()`
    return core.expr_of(code, function(env)
        const values = { [low] = a.eval(env) }
        values[high] = b.eval(env)
        values[written] = c.eval(env)
        return wrap(values[low] + values[high] * 3 + values[written] * 7)
    end)
end

--- An object a loop writes and a closure keeps, with a garbage collection between the closure's calls.
local function mutated_object(gen: Gen, depth: number): Expr
    local a: Expr
    local b: Expr
    local c: Expr
    core.in_function(gen, function()
        gen.returnable = false
        a = gen:expr(depth + 1)
        b = gen:expr(depth + 1)
        c = gen:expr(depth + 1)
    end)
    const count = gen.rng:int(1, 3)
    const object = gen:fresh("o")
    const adder = gen:fresh("g")
    const code = `(function()\n`
        .. `    local {object} = FzAcc({a.code})\n`
        .. `    for _ = 1, {count} do\n`
        .. `        {object}.total = ({object}.total + 1) % 9973\n`
        .. `    end\n`
        .. `    local {adder} = function(n) return {object}:add(n).total end\n`
        .. `    {adder}({b.code})\n`
        .. `    GC(0)\n`
        .. `    return {adder}({c.code})\n`
        .. `end)()`
    return core.expr_of(code, function(env)
        local total = wrap(a.eval(env) + count)
        total = wrap(total + b.eval(env) * 3)
        return wrap(total + c.eval(env) * 3)
    end)
end

--[=[
    A loop whose local holds an `FzCell`, an `FzCellPadded` (whose `value` is at another offset) or a table, in turn,
    and reads and writes `.value` through it. Native code that keeps the first iteration's class reads the wrong slot.
]=]
local function alternating_layouts(gen: Gen, depth: number): Expr
    local a: Expr
    core.in_function(gen, function()
        gen.returnable = false
        a = gen:expr(depth + 1)
    end)
    const order = { "FzCell \{ value = %s }", "FzCellPadded \{ pad = 1, value = %s }", "\{ value = %s }" }
    const first = gen.rng:int(1, 3)
    const iterations = gen.rng:int(2, 6)
    const x = gen:fresh("lx")
    const v = gen:fresh("lv")
    const acc = gen:fresh("la")
    const i = gen:fresh("li")
    const function make(k: number): string
        return string.format(order[(first + k - 1) % 3 + 1], x)
    end
    const lines = {
        `(function()`,
        `    local {x} = {a.code}`,
        `    local {acc} = 0`,
        `    for {i} = 1, {iterations} do`,
        `        local {v} = if {i} % 3 == 1 then {make(0)} elseif {i} % 3 == 2 then {make(1)} else {make(2)}`,
        `        {v}.value = ({v}.value + {i}) % 9973`,
        `        {acc} = ({acc} + {v}.value) % 9973`,
        `    end`,
        `    return {acc}`,
        `end)()`,
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        const n = a.eval(env)
        local total = 0
        for k = 1, iterations do
            total = wrap(total + wrap(n + k))
        end
        return total
    end)
end

--- Fields of traits with parameters, which the class's `implements` list passes from its own parameters
local function trait_params(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    const form = gen.rng:int(1, 4)
    if form == 1 then
        return core.expr_of(`FzTrUser({a.code}).r`, function(env)
            return (a.eval(env) * 2 + 3) % 9973
        end)
    elseif form == 2 then
        return core.expr_of(`FzTrUser({a.code}).count`, function(env)
            return (a.eval(env) * 2 + 1) % 9973
        end)
    elseif form == 3 then
        return core.expr_of(`FzTrOther({a.code}, {b.code}).r`, function(env)
            a.eval(env)
            return (b.eval(env) * 2 + 10) % 9973
        end)
    end
    return core.expr_of(`(FzTrOther({a.code}, {b.code}).q + FzTrUser({b.code}).p) % 9973`, function(env)
        a.eval(env)
        b.eval(env)
        return (10 + b.eval(env)) % 9973
    end)
end

return {
    name = "classes_traits",
    luwu = true,
    fflags = { "LuwuClasses", "LuwuTraits" },
    prelude = PRELUDE .. wide_class(),
    expressions = {
        point_sum,
        point_add,
        point_scaled,
        cell_chain,
        square_grown,
        implements_test,
        acc_chain,
        init_get,
        wide_fields,
        mutated_object,
        alternating_layouts,
        alternating_layouts,
        trait_params,
    },
}
