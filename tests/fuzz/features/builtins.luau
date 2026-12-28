--[=[
    Library builtins that native code translates inline (math, bit32, buffer, vector, string) and the plain operators
    and loops the other generators never write: `not`, unary minus, `ipairs` and `pairs` loops, globals, constant table
    indices and comparisons with constants. The model computes each builtin with the same library in seal, so results
    that aren't small integers (square roots, vector components) are checked exactly too.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr
type Env = core.Env

--- Folds any number back into a model value: an integer in [0, MODULUS)
local function fold(n: number): number
    if n ~= n or n == math.huge or n == -math.huge then
        return 0
    end
    return math.floor(n) % 9973
end

--- The code wrapping `inner` in the same fold as [fold]: NaN and infinities give 0
local function fold_code(inner: string): string
    return `FzFold({inner})`
end

const PRELUDE = [====[
local function FzFold(n)
    if n ~= n or n == math.huge or n == -math.huge then
        return 0
    end
    return math.floor(n) % 9973
end
]====]

--- An operand: any expression, or a constant the compiler can fold into the builtin
local function operand(gen: Gen, depth: number): Expr
    if gen.rng:chance(0.25) then
        const value = gen.rng:pick({ 0, 1, 2, 31, 32, 33, 255, 9972 })
        return core.expr_of(tostring(value), function()
            return value
        end)
    end
    return gen:expr(depth + 1)
end

type Unary = {
    code: (a: string) -> string,
    eval: (a: number) -> number,
}

type Binary = {
    code: (a: string, b: string) -> string,
    eval: (a: number, b: number) -> number,
}

const UNARY: { Unary } = {
    { code = function(a) return `math.sqrt({a}) * 100` end, eval = function(a) return math.sqrt(a) * 100 end },
    { code = function(a) return `math.abs({a} - 5000)` end, eval = function(a) return math.abs(a - 5000) end },
    { code = function(a) return `math.floor({a} / 7)` end, eval = function(a) return math.floor(a / 7) end },
    { code = function(a) return `math.ceil({a} / 7)` end, eval = function(a) return math.ceil(a / 7) end },
    { code = function(a) return `math.round({a} / 3)` end, eval = function(a) return math.round(a / 3) end },
    { code = function(a) return `math.sign({a} - 4000) + 1` end, eval = function(a) return math.sign(a - 4000) + 1 end },
    { code = function(a) return `math.log({a} + 1) * 1000` end, eval = function(a) return math.log(a + 1) * 1000 end },
    { code = function(a) return `math.exp({a} % 20)` end, eval = function(a) return math.exp(a % 20) end },
    { code = function(a) return `bit32.bnot({a})` end, eval = function(a) return bit32.bnot(a) end },
    { code = function(a) return `bit32.countlz({a})` end, eval = function(a) return bit32.countlz(a) end },
    { code = function(a) return `bit32.countrz({a})` end, eval = function(a) return bit32.countrz(a) end },
    { code = function(a) return `bit32.byteswap({a})` end, eval = function(a) return bit32.byteswap(a) end },
    { code = function(a) return `bit32.extract({a}, 3, 7)` end, eval = function(a) return bit32.extract(a, 3, 7) end },
    { code = function(a) return `bit32.arshift({a} - 5000, 3)` end, eval = function(a) return bit32.arshift(a - 5000, 3) end },
    { code = function(a) return `-{a}` end, eval = function(a) return -a end },
    { code = function(a) return `string.len(tostring({a}))` end, eval = function(a) return string.len(tostring(a)) end },
    { code = function(a) return `string.byte(tostring({a}), 1)` end, eval = function(a) return string.byte(tostring(a), 1) end },
    { code = function(a) return `vector.create({a}, 1, 2).x * 3` end, eval = function(a) return vector.create(a, 1, 2).x * 3 end },
    {
        code = function(a) return `vector.magnitude(vector.create({a}, 3, 4)) * 10` end,
        eval = function(a) return vector.magnitude(vector.create(a, 3, 4)) * 10 end,
    },
    {
        code = function(a) return `vector.normalize(vector.create({a} + 1, 2, 0)).y * 1000` end,
        eval = function(a) return vector.normalize(vector.create(a + 1, 2, 0)).y * 1000 end,
    },
    {
        code = function(a) return `vector.floor(vector.create({a} / 3, 0, 0)).x` end,
        eval = function(a) return vector.floor(vector.create(a / 3, 0, 0)).x end,
    },
}

const BINARY: { Binary } = {
    { code = function(a, b) return `math.max({a}, {b})` end, eval = function(a, b) return math.max(a, b) end },
    { code = function(a, b) return `math.min({a}, {b})` end, eval = function(a, b) return math.min(a, b) end },
    { code = function(a, b) return `math.clamp({a}, 100, 100 + {b})` end, eval = function(a, b) return math.clamp(a, 100, 100 + b) end },
    { code = function(a, b) return `math.fmod({a}, 7 + {b})` end, eval = function(a, b) return math.fmod(a, 7 + b) end },
    { code = function(a, b) return `math.lerp({a}, {b}, 0.25)` end, eval = function(a, b) return math.lerp(a, b, 0.25) end },
    { code = function(a, b) return `bit32.band({a}, {b})` end, eval = function(a, b) return bit32.band(a, b) end },
    { code = function(a, b) return `bit32.bor({a}, {b}, 3)` end, eval = function(a, b) return bit32.bor(a, b, 3) end },
    { code = function(a, b) return `bit32.bxor({a}, {b})` end, eval = function(a, b) return bit32.bxor(a, b) end },
    { code = function(a, b) return `bit32.lshift({a}, {b} % 40)` end, eval = function(a, b) return bit32.lshift(a, b % 40) end },
    { code = function(a, b) return `bit32.rshift({a}, {b} % 40)` end, eval = function(a, b) return bit32.rshift(a, b % 40) end },
    { code = function(a, b) return `bit32.arshift({a} - 5000, {b} % 40)` end, eval = function(a, b) return bit32.arshift(a - 5000, b % 40) end },
    { code = function(a, b) return `bit32.lrotate({a}, {b})` end, eval = function(a, b) return bit32.lrotate(a, b) end },
    { code = function(a, b) return `bit32.rrotate({a}, {b})` end, eval = function(a, b) return bit32.rrotate(a, b) end },
    { code = function(a, b) return `bit32.extract({a}, {b} % 28, 4)` end, eval = function(a, b) return bit32.extract(a, b % 28, 4) end },
    { code = function(a, b) return `bit32.replace({a}, {b}, 5, 6)` end, eval = function(a, b) return bit32.replace(a, b, 5, 6) end },
    {
        code = function(a, b) return `(if bit32.btest({a}, {b}) then 1 else 2)` end,
        eval = function(a, b) return if bit32.btest(a, b) then 1 else 2 end,
    },
    {
        code = function(a, b) return `vector.dot(vector.create({a}, {b}, 1), vector.create(1, 2, 3))` end,
        eval = function(a, b) return vector.dot(vector.create(a, b, 1), vector.create(1, 2, 3)) end,
    },
    {
        code = function(a, b) return `vector.cross(vector.create({a}, 1, 0), vector.create(0, {b}, 1)).z` end,
        eval = function(a, b) return vector.cross(vector.create(a, 1, 0), vector.create(0, b, 1)).z end,
    },
    {
        code = function(a, b) return `(vector.create({a}, {b}, 0) * 2 + vector.create(1, 1, 1)).y` end,
        eval = function(a, b) return (vector.create(a, b, 0) * 2 + vector.create(1, 1, 1)).y end,
    },
    {
        code = function(a, b) return `vector.max(vector.create({a}, 0, 0), vector.create({b}, 0, 0)).x` end,
        eval = function(a, b) return vector.max(vector.create(a, 0, 0), vector.create(b, 0, 0)).x end,
    },
    {
        code = function(a, b) return `#string.sub(tostring({a}), 2, 1 + {b} % 4)` end,
        eval = function(a, b) return #string.sub(tostring(a), 2, 1 + b % 4) end,
    },
}

--- One math, bit32, vector or string builtin over one operand
local function unary(gen: Gen, depth: number): Expr
    const op = gen.rng:pick(UNARY)
    const a = operand(gen, depth)
    return core.expr_of(fold_code(op.code(a.code)), function(env)
        return fold(op.eval(a.eval(env)))
    end)
end

--- One builtin over two operands, evaluated left to right
local function binary(gen: Gen, depth: number): Expr
    const op = gen.rng:pick(BINARY)
    const a = operand(gen, depth)
    const b = operand(gen, depth)
    return core.expr_of(fold_code(op.code(a.code, b.code)), function(env)
        const x = a.eval(env)
        return fold(op.eval(x, b.eval(env)))
    end)
end

--- A pair of buffer functions by name, and the same functions for the model
type BufferOp = {
    write: string,
    read: string,
    size: number,
    write_fn: (b: buffer, offset: number, value: number) -> (),
    read_fn: (b: buffer, offset: number) -> number,
}

const BUFFER_OPS: { BufferOp } = {
    { write = "writeu8", read = "readu8", size = 1, write_fn = buffer.writeu8, read_fn = buffer.readu8 },
    { write = "writei8", read = "readi8", size = 1, write_fn = buffer.writei8, read_fn = buffer.readi8 },
    { write = "writeu16", read = "readu16", size = 2, write_fn = buffer.writeu16, read_fn = buffer.readu16 },
    { write = "writei16", read = "readi16", size = 2, write_fn = buffer.writei16, read_fn = buffer.readi16 },
    { write = "writeu32", read = "readu32", size = 4, write_fn = buffer.writeu32, read_fn = buffer.readu32 },
    { write = "writei32", read = "readi32", size = 4, write_fn = buffer.writei32, read_fn = buffer.readi32 },
    { write = "writef32", read = "readf32", size = 4, write_fn = buffer.writef32, read_fn = buffer.readf32 },
    { write = "writef64", read = "readf64", size = 8, write_fn = buffer.writef64, read_fn = buffer.readf64 },
}

--- A buffer write and read at a computed offset; an offset past the end raises in both
local function buffered(gen: Gen, depth: number): Expr
    local a: Expr
    local offset: Expr
    core.in_function(gen, function()
        gen.returnable = false
        a = gen:expr(depth + 1)
        offset = operand(gen, depth)
    end)
    const op = gen.rng:pick(BUFFER_OPS)
    const length = gen.rng:pick({ 8, 16, 17 })
    const b = gen:fresh("bf")
    const o = gen:fresh("bo")
    const lines = {
        "(function()",
        `    local {b} = buffer.create({length})`,
        `    local {o} = ({core.indent(offset.code, 1)}) % {length + 2}`,
        `    local ok = pcall(buffer.{op.write}, {b}, {o}, {core.indent(a.code, 1)})`,
        `    if not ok then return 7 end`,
        `    return FzFold(buffer.{op.read}({b}, {o}) + buffer.readu8({b}, 0))`,
        "end)()",
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        const o = offset.eval(env) % (length + 2)
        const n = a.eval(env)
        const buf = buffer.create(length)
        const fits = o + op.size <= length
        if not fits then
            return 7
        end

        op.write_fn(buf, o, n)
        return fold(op.read_fn(buf, o) + buffer.readu8(buf, 0))
    end)
end

--- `not`, comparisons with boolean and string constants, and `x and K or L`
local function logic(gen: Gen, depth: number): Expr
    const c = gen:expr(depth + 1)
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    const form = gen.rng:int(1, 3)
    if form == 1 then
        return core.expr_of(`(if not (({c.code}) % 2 == 0) then {a.code} else {b.code})`, function(env)
            return if not (c.eval(env) % 2 == 0) then a.eval(env) else b.eval(env)
        end)
    elseif form == 2 then
        return core.expr_of(`(if (({c.code}) % 2 == 0) == true then {a.code} else {b.code})`, function(env)
            return if c.eval(env) % 2 == 0 then a.eval(env) else b.eval(env)
        end)
    end
    return core.expr_of(`(if tostring(({c.code}) % 2) == "1" then {a.code} else {b.code})`, function(env)
        return if c.eval(env) % 2 == 1 then a.eval(env) else b.eval(env)
    end)
end

--- An `ipairs` or `pairs` loop over a table with a constant index written into it
local function looped(gen: Gen, depth: number): Expr
    local items: { Expr } = {}
    core.in_function(gen, function()
        gen.returnable = false
        for i = 1, 3 do
            items[i] = gen:expr(depth + 1)
        end
    end)
    const iterator = gen.rng:pick({ "ipairs", "pairs" })
    const t = gen:fresh("lt")
    const s = gen:fresh("ls")
    const lines = {
        "(function()",
        `    local {t} = \{ {core.indent(items[1].code, 1)}, {core.indent(items[2].code, 1)} }`,
        `    {t}[3] = {core.indent(items[3].code, 1)}`,
        `    local {s} = 0`,
        `    for k, v in {iterator}({t}) do`,
        `        {s} = ({s} + k * v) % 9973`,
        "    end",
        `    return {s}`,
        "end)()",
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        local sum = 0
        for k = 1, 3 do
            sum = (sum + k * items[k].eval(env)) % 9973
        end
        return sum
    end)
end

--- A global written and read back
local function global(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const name = gen:fresh("FzGlobal")
    return core.expr_of(`(function(v) {name} = v return {name} end)({a.code})`, a.eval)
end

return {
    name = "builtins",
    fflags = {},
    prelude = PRELUDE,
    expressions = {
        unary,
        binary,
        unary,
        binary,
        buffered,
        logic,
        looped,
        global,
    },
}
