--[=[
    Classes and traits (rfcs/classes): construction, field reads, methods, metamethods, a field written by a method,
    and a trait's default methods reached through a class that implements it.

    The classes are declared once in the prelude. Every method wraps its arithmetic with `% 9973`, so the model computes
    the same values from the arguments it evaluated, in the order the code evaluates them.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr

const wrap = core.wrap

const PRELUDE = [====[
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
]====]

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

return {
    name = "classes_traits",
    luwu = true,
    fflags = { "LuwuClasses", "LuwuTraits" },
    prelude = PRELUDE,
    expressions = {
        point_sum,
        point_add,
        point_scaled,
        cell_chain,
        square_grown,
        implements_test,
    },
}
