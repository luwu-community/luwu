--[=[
    String extension method calls (rfcs/string-extensions.md): `s:len()`, `s:sub(i, j)`, `s:byte(i)`, `s:startswith(p)`,
    `s:endswith(p)` and `s:contains(a, b)` compile to a fastcall of the string builtin with the method call as its
    fallback. The receiver and the operands come from temporaries, locals and constants, and some call sites see a table
    with its own methods of those names, so the fastcall fails there and the NAMECALL runs. A `return s:sub(i, j)` is a
    tail call.

    Every result is a model value: lengths, bytes and `H` of the substrings, or a branch on a test.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr

const wrap = core.wrap
const hash = core.hash

const PRELUDE = [====[
local FzStrObj = {}
function FzStrObj:len()
    return 42
end
function FzStrObj:sub(i, j)
    return "obj"
end
function FzStrObj:byte(i)
    return 7
end
function FzStrObj:startswith(a, b)
    return true
end
function FzStrObj:endswith(a, b)
    return false
end
function FzStrObj:contains(a, b)
    return true
end

local function FzStrSub(s, i, j)
    return s:sub(i, j)
end

local function FzStrLen(s)
    return s:len()
end
]====]

--- The strings receivers and needles come from. Bytes past ASCII check that the builtins count bytes.
const POOL = { "", "a", "ab", "abc", "hello world", "xyzxyz", "\u{3b1}\u{3b2}\u{3b3}", "aaaa" }
const NEEDLES = { "", "a", "ab", "z", "world", "xyz", "\u{3b3}", "abcd" }

--- How the table methods in the prelude answer, by name.
const OBJ_RESULTS = {
    len = 42,
    byte = 7,
}

--- A Luau string literal for `s`.
local function quote(s: string): string
    return string.format("%q", s)
end

local function starts(s: string, p: string): boolean
    return #p <= #s and string.sub(s, 1, #p) == p
end

local function ends(s: string, p: string): boolean
    return #p <= #s and string.sub(s, #s - #p + 1, #s) == p
end

local function contains(s: string, p: string): boolean
    return p == "" or string.find(s, p, 1, true) ~= nil
end

--- A string operand: a literal from the pool, or the digits of a model value, maybe with a prefix.
type StringExpr = {
    code: string,
    eval: (env: core.Env) -> string,
}

local function string_expr(gen: Gen, depth: number): StringExpr
    const form = gen.rng:int(1, 3)
    if form == 1 then
        const s = gen.rng:pick(POOL)
        return {
            code = `({quote(s)})`,
            eval = function(_env)
                return s
            end,
        }
    end
    const a = gen:expr(depth + 1)
    const prefix = if form == 2 then "" else gen.rng:pick(POOL)
    return {
        code = `({quote(prefix)} .. tostring({a.code}))`,
        eval = function(env)
            return prefix .. tostring(a.eval(env))
        end,
    }
end

--- An index operand in [-3, 3] from a model value, so substrings start before, at and past the ends.
local function index_of(gen: Gen, depth: number, spread: number): (string, (env: core.Env) -> number)
    const a = gen:expr(depth + 1)
    return `({a.code} % {spread} - {spread // 2})`, function(env)
        return a.eval(env) % spread - spread // 2
    end
end

local function method_len(gen: Gen, depth: number): Expr
    const s = string_expr(gen, depth)
    return core.expr_of(`{s.code}:len()`, function(env)
        return #s.eval(env)
    end)
end

local function method_sub(gen: Gen, depth: number): Expr
    const s = string_expr(gen, depth)
    const i_code, i_eval = index_of(gen, depth, 7)
    if gen.rng:int(1, 3) == 1 then
        return core.expr_of(`H({s.code}:sub({i_code}))`, function(env)
            const value = s.eval(env)
            return hash(string.sub(value, i_eval(env)))
        end)
    end
    const j_code, j_eval = index_of(gen, depth, 9)
    return core.expr_of(`H({s.code}:sub({i_code}, {j_code}))`, function(env)
        const value = s.eval(env)
        const i = i_eval(env)
        return hash(string.sub(value, i, j_eval(env)))
    end)
end

local function method_byte(gen: Gen, depth: number): Expr
    const s = string_expr(gen, depth)
    if gen.rng:int(1, 3) == 1 then
        return core.expr_of(`({s.code}:byte() or 0)`, function(env)
            return string.byte(s.eval(env)) or 0
        end)
    end
    const i_code, i_eval = index_of(gen, depth, 9)
    return core.expr_of(`({s.code}:byte({i_code}) or 0)`, function(env)
        const value = s.eval(env)
        return string.byte(value, i_eval(env)) or 0
    end)
end

local function method_test(gen: Gen, depth: number): Expr
    const s = string_expr(gen, depth)
    const yes = gen:expr(depth + 1)
    const no = gen:expr(depth + 1)
    const p = gen.rng:pick(NEEDLES)
    const kind = gen.rng:pick({ "startswith", "endswith", "contains", "contains2" })
    const second = gen.rng:pick(NEEDLES)
    const call =
        if kind == "contains2" then
            `{s.code}:contains({quote(p)}, {quote(second)})`
        else
            `{s.code}:{kind}({quote(p)})`
    return core.expr_of(`(if {call} then {yes.code} else {no.code})`, function(env)
        const value = s.eval(env)
        local result
        if kind == "startswith" then
            result = starts(value, p)
        elseif kind == "endswith" then
            result = ends(value, p)
        elseif kind == "contains" then
            result = contains(value, p)
        else
            result = contains(value, p) or contains(value, second)
        end
        return if result then yes.eval(env) else no.eval(env)
    end)
end

--- Method calls on locals: the receiver and the operands are registers the fastcall reads directly.
local function local_operands(gen: Gen, depth: number): Expr
    local s: StringExpr
    local a: Expr
    core.in_function(gen, function()
        gen.returnable = false
        s = string_expr(gen, depth)
        a = gen:expr(depth + 1)
    end)
    const sv = gen:fresh("ss")
    const iv = gen:fresh("si")
    const jv = gen:fresh("sj")
    const p = gen.rng:pick(NEEDLES)
    const lines = {
        `(function()`,
        `    local {sv} = {s.code}`,
        `    local {iv} = {a.code} % 5 - 1`,
        `    local {jv} = {iv} + 2`,
        `    local hit = if {sv}:contains({quote(p)}) then 1 else 0`,
        `    return (H({sv}:sub({iv}, {jv})) + ({sv}:byte({iv}) or 0) + {sv}:len() + hit) % 9973`,
        `end)()`,
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        const value = s.eval(env)
        const i = a.eval(env) % 5 - 1
        const hit = if contains(value, p) then 1 else 0
        return wrap(hash(string.sub(value, i, i + 2)) + (string.byte(value, i) or 0) + #value + hit)
    end)
end

--[=[
    A call site that sees strings and the prelude's table in turn: the fastcall fails for the table and its methods run
    through the NAMECALL. Then the same through `FzStrSub` and `FzStrLen`, which tail call the method.
]=]
local function mixed_receivers(gen: Gen, depth: number): Expr
    local s: StringExpr
    local t: StringExpr
    core.in_function(gen, function()
        gen.returnable = false
        s = string_expr(gen, depth)
        t = string_expr(gen, depth)
    end)
    const table_at = gen.rng:int(1, 3)
    const p = gen.rng:pick(NEEDLES)
    const through_helpers = gen.rng:int(1, 2) == 1
    const objs = gen:fresh("so")
    const k = gen:fresh("sk")
    const r = gen:fresh("sr")
    const acc = gen:fresh("sa")
    const items = { s.code, t.code }
    table.insert(items, table_at, "FzStrObj")
    const len_call = if through_helpers then `FzStrLen({r})` else `{r}:len()`
    const sub_call = if through_helpers then `FzStrSub({r}, 1, 2)` else `{r}:sub(1, 2)`
    const lines = {
        `(function()`,
        `    local {objs} = \{ {table.concat(items, ", ")} }`,
        `    local {acc} = 0`,
        `    for {k} = 1, 3 do`,
        `        local {r} = {objs}[{k}]`,
        `        {acc} = ({acc} + {len_call} + H({sub_call}) + (if {r}:startswith({quote(p)}) then 1 else 0)) % 9973`,
        `    end`,
        `    return {acc}`,
        `end)()`,
    }
    return core.expr_of(table.concat(lines, "\n"), function(env)
        const strings = { s.eval(env), t.eval(env) }
        local total = 0
        local next_string = 1
        for index = 1, 3 do
            if index == table_at then
                total = wrap(total + OBJ_RESULTS.len + hash("obj") + 1)
            else
                const value = strings[next_string]
                next_string += 1
                const hit = if starts(value, p) then 1 else 0
                total = wrap(total + #value + hash(string.sub(value, 1, 2)) + hit)
            end
        end
        return total
    end)
end

return {
    name = "string_methods",
    luwu = true,
    fflags = { "LuwuStringExtensions" },
    prelude = PRELUDE,
    expressions = {
        method_len,
        method_sub,
        method_byte,
        method_test,
        local_operands,
        mixed_receivers,
        mixed_receivers,
    },
}
