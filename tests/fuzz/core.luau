--[=[
    The model every generator builds programs with, and the plain-Luau generator every program starts from.

    A generated expression is code plus a model of what that code does: `eval` computes the value the code must give
    and records the side effects (`tick` calls) it must make, in order. A program checks every case's value and trace
    against the model, so a feature generator can nest any other generator's expressions inside its own and the result
    is still checked exactly.

    Values are integers in [0, MODULUS): arithmetic wraps with `%`, so no value overflows, loses precision or turns into
    NaN, and every value prints the same way through `tostring` in the program and in the model.

    Control flow that leaves an expression (`give`, `break`, `continue`, `return`) is modeled with signals: the model
    of a `break` raises a `break` signal that the model of the enclosing loop catches. seal can't raise a table as an
    error, so the signal's kind and value go in `env.pending` and the raised error is only a marker.
]=]

const rng_module = require("./rng")

type Rng = rng_module.Rng

--- The modulus every value is reduced by.
const MODULUS = 9973

--- The deepest an expression nests before the generator only makes leaves.
const MAX_DEPTH = 6

--- What the model knows while running: the value of each local in scope, and the side effects so far.
export type Env = {
    vars: { [string]: number },
    trace: { string },
    --- the signal being raised, while a `give`, `break`, `continue` or `return` leaves the code that raised it
    pending: Signal?,
}

export type SignalKind = "Give" | "Break" | "Continue" | "Return"

export type Signal = {
    kind: SignalKind,
    value: number,
}

--- An expression's code and its model.
export type Expr = {
    code: string,
    eval: (env: Env) -> number,
}

--- A statement's code and its model. A statement that leaves its block raises a signal from `exec`.
export type Stmt = {
    code: string,
    exec: (env: Env) -> (),
}

export type Producer = (gen: Gen, depth: number) -> Expr?
export type StmtProducer = (gen: Gen, depth: number) -> Stmt?
--[=[
    A standalone case that checks itself: a block of code that prints `MISMATCH case <id>: ...` when it finds a bug.
    It runs at the top of the program, so it must declare its locals inside its block.
]=]
export type CaseProducer = (gen: Gen, id: number) -> string

--[=[
    What a feature generator module (`features/<name>.luau`) returns.

    - `fflags`: fast flags the CLI needs on to run the feature's code (passed as `--fflags=...=true`).
    - `luwu`: the feature's code is Luwu-only syntax, so programs using it are written as `.luwu` files.
    - `prelude`: top-level declarations the feature's code uses (classes, traits, helper functions). Names must not
      clash with the core prelude's or another feature's.
    - `expressions`, `statements`: producers the generator mixes with every other enabled feature's.
    - `cases`: self-checking cases that don't fit the model, such as a differential test against a reference
      translation.
]=]
export type Feature = {
    name: string,
    fflags: { string }?,
    luwu: boolean?,
    prelude: string?,
    expressions: { Producer }?,
    statements: { StmtProducer }?,
    cases: { CaseProducer }?,
}

export type Gen = {
    rng: Rng,
    --- the names of the locals in scope that hold a model value
    vars: { string },
    --- a loop encloses the code being generated, with no function in between
    breakable: boolean,
    --- a `do` expression encloses the code being generated, with no function or loop in between that would change
    --- what `give` leaves (loops don't)
    giveable: boolean,
    --- a `return` can leave the code being generated: false where the enclosing function's result is used as
    --- something other than the value being generated
    returnable: boolean,
    expressions: { Producer },
    statements: { StmtProducer },
    next_id: number,

    expr: (self: Gen, depth: number) -> Expr,
    leaf: (self: Gen) -> Expr,
    stmt: (self: Gen, depth: number) -> Stmt,
    block: (self: Gen, depth: number, max_statements: number) -> Stmt,
    fresh: (self: Gen, prefix: string) -> string,
    scope: (self: Gen) -> GenScope,
    restore: (self: Gen, saved: GenScope) -> (),
    bind: (self: Gen, name: string) -> (),
}

--- What `Gen:scope` saves and `Gen:restore` puts back around generated code that changes it.
export type GenScope = {
    var_count: number,
    breakable: boolean,
    giveable: boolean,
    returnable: boolean,
}

--- The marker error a signal raises.
const SIGNAL_MARKER = "fuzz model signal"

--- Raises a signal from model code.
local function raise(env: Env, kind: SignalKind, value: number): never
    env.pending = {
        kind = kind,
        value = value,
    }
    error(SIGNAL_MARKER, 0)
end

--[=[
    Runs model code and catches the signals of the given kinds. Returns the caught signal, or nil when `f` finished.
    Any other signal or error goes on up.
]=]
local function catch(env: Env, kinds: { [SignalKind]: boolean }, f: () -> ()): Signal?
    const ok, err = pcall(f)
    if ok then
        return nil
    end

    const signal = env.pending
    if signal == nil then
        error(err, 0)
    end

    if not kinds[signal.kind] then
        error(SIGNAL_MARKER, 0)
    end

    env.pending = nil
    return signal
end

--- Reduces a model value the way generated code does with `% MODULUS`.
local function wrap(n: number): number
    return n % MODULUS
end

--- The model of the prelude's `H`: a hash of a string's bytes, in [0, MODULUS).
local function hash(s: string): number
    local h = #s
    for i = 1, #s do
        h = (h * 31 + string.byte(s, i)) % MODULUS
    end
    return h
end

--- The model of the prelude's `F`, which records `F` in the trace.
local function mix(a: number, b: number, c: number): number
    return (a * 7 + b * 3 + c) % MODULUS
end

--[=[
    The helpers every program starts with. `tick` records a side effect, `check` compares a case's result and trace
    with the model's, and `run_case` runs a case in a coroutine so `Y` can yield it.
]=]
const PRELUDE = [====[
local trace = {}
local failures = 0
local checksum = 0

local function tick(n)
    trace[#trace + 1] = n
    return n
end

local function F(a, b, c)
    trace[#trace + 1] = "F"
    return (a * 7 + b * 3 + c) % 9973
end

local function S(t)
    local s = 0
    for _, v in t do
        s = (s + v) % 9973
    end
    return s
end

local function H(s)
    local h = #s
    for i = 1, #s do
        h = (h * 31 + string.byte(s, i)) % 9973
    end
    return h
end

local function Y(v)
    if coroutine.isyieldable() then
        coroutine.yield()
    end
    return v
end

local function GC(v)
    local garbage = {}
    for i = 1, 64 do
        garbage[i] = { i, tostring(i) }
    end
    return v
end

local function D(n, v)
    local a, b, c = n, n + 1, n + 2
    if n <= 0 then
        return v
    end
    -- a + b - c is n - 1, so every level returns v
    return D(n - 1, v) + (a + b - c) - (n - 1)
end

local OBJ = { k = 5 }
function OBJ:add(x)
    return (self.k + x) % 9973
end

local function run_case(f)
    trace = {}
    local co = coroutine.create(f)
    while true do
        local ok, v = coroutine.resume(co)
        if not ok then
            return false, v
        end
        if coroutine.status(co) == "dead" then
            return true, v
        end
    end
end

local function check(id, ok, got, want, want_trace)
    local got_trace = table.concat(trace, ",")
    if not ok or got ~= want or got_trace ~= want_trace then
        failures += 1
        print(`MISMATCH case {id}: got {tostring(got)} want {want}; trace '{got_trace}' want '{want_trace}'`)
    end
    checksum = (checksum * 31 + (tonumber(got) or 0)) % 1000000007
end
]====]

--- The end of every program: the summary every mode must print the same.
const EPILOGUE = [====[
print(`FUZZ OK failures={failures} checksum={checksum}`)
]====]

--[=[
    `code` with every line but the first moved right by `levels` levels of four spaces. Generated code is otherwise
    unindented, which the parser reads the same, except where indentation means something: a `match` statement's arms
    end at the first `end` at the arms' indentation.
]=]
local function indent(code: string, levels: number): string
    const pad = string.rep("    ", levels)
    return (string.gsub(code, "\n", "\n" .. pad))
end

local function expr_of(code: string, eval: (env: Env) -> number): Expr
    return {
        code = code,
        eval = eval,
    }
end

local function push(env: Env, item: string)
    table.insert(env.trace, item)
end

-- Core expressions --------------------------------------------------------------------------------------------------

local function literal(gen: Gen): Expr
    const n = gen.rng:int(0, 99)
    return expr_of(tostring(n), function()
        return n
    end)
end

local function ticked(gen: Gen): Expr
    const n = gen.rng:int(0, 999)
    return expr_of(`tick({n})`, function(env)
        push(env, tostring(n))
        return n
    end)
end

local function variable(gen: Gen): Expr?
    if #gen.vars == 0 then
        return nil
    end
    const name = gen.rng:pick(gen.vars)
    return expr_of(name, function(env)
        -- one value: `assert` also returns its message
        return (assert(env.vars[name], name))
    end)
end

const BINARY_OPERATORS = { "+", "-", "*" }

local function binary(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    const op = gen.rng:pick(BINARY_OPERATORS)
    return expr_of(`(({a.code}) {op} ({b.code})) % 9973`, function(env)
        const x = a.eval(env)
        const y = b.eval(env)
        if op == "+" then
            return wrap(x + y)
        elseif op == "-" then
            return wrap(x - y)
        end
        return wrap(x * y)
    end)
end

local function call(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    const c = gen:expr(depth + 1)
    return expr_of(`F({a.code}, {b.code}, {c.code})`, function(env)
        const x = a.eval(env)
        const y = b.eval(env)
        const z = c.eval(env)
        push(env, "F")
        return mix(x, y, z)
    end)
end

local function table_sum(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    return expr_of(`S(\{ {a.code}, {b.code} })`, function(env)
        const x = a.eval(env)
        const y = b.eval(env)
        return wrap(x + y)
    end)
end

local function concatenation(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    if gen.rng:chance(0.5) then
        return expr_of(`H({a.code} .. ":" .. {b.code})`, function(env)
            const x = a.eval(env)
            const y = b.eval(env)
            return hash(`{x}:{y}`)
        end)
    end
    return expr_of(`H(\`\{{a.code}}-\{{b.code}}\`)`, function(env)
        const x = a.eval(env)
        const y = b.eval(env)
        return hash(`{x}-{y}`)
    end)
end

local function method(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    return expr_of(`OBJ:add({a.code})`, function(env)
        return wrap(5 + a.eval(env))
    end)
end

--- A field read from a table built on the spot, and from the prelude's `OBJ`, around a call.
local function field(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    if gen.rng:chance(0.5) then
        return expr_of(`(\{ f = {a.code}, g = {b.code} }).f`, function(env)
            const x = a.eval(env)
            b.eval(env)
            return x
        end)
    end
    return expr_of(`(OBJ.k + F(OBJ.k, {a.code}, {b.code})) % 9973`, function(env)
        const x = a.eval(env)
        const y = b.eval(env)
        push(env, "F")
        return wrap(5 + mix(5, x, y))
    end)
end

--[=[
    The same local concatenated twice with a call between: the second concatenation reads the local in a block where
    the first one's checks already ran.
]=]
local function twin_concatenation(gen: Gen, depth: number): Expr?
    if #gen.vars == 0 then
        return nil
    end

    const name = gen.rng:pick(gen.vars)
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    return expr_of(`F(H({name} .. ":" .. {a.code}), H({name} .. ":" .. {b.code}), 0)`, function(env)
        const v = assert(env.vars[name])
        const x = hash(`{v}:{a.eval(env)}`)
        const y = hash(`{v}:{b.eval(env)}`)
        push(env, "F")
        return mix(x, y, 0)
    end)
end

--- Code that runs in a new function: `break`, `continue` and `give` can't leave it, and `return` returns from it.
local function in_function(gen: Gen, f: () -> ())
    const saved = gen:scope()
    gen.breakable = false
    gen.giveable = false
    gen.returnable = true
    f()
    gen:restore(saved)
end

local function catch_return(env: Env, f: () -> ()): number?
    const signal = catch(env, { Return = true }, f)
    return if signal then signal.value else nil
end

local function closure(gen: Gen, depth: number): Expr
    local body: Stmt
    local result: Expr
    in_function(gen, function()
        body = gen:block(depth + 1, 2)
        result = gen:expr(depth + 1)
    end)

    const pcalled = gen.rng:chance(0.3)
    const inner = `function()\n    {indent(body.code, 1)}\n    return {indent(result.code, 1)}\nend`
    const code = if pcalled then `select(2, pcall({inner}))` else `({inner})()`
    return expr_of(code, function(env)
        local value = 0
        const returned = catch_return(env, function()
            body.exec(env)
            value = result.eval(env)
        end)
        return returned or value
    end)
end

local function captured(gen: Gen, depth: number): Expr
    local a: Expr
    in_function(gen, function()
        -- the function's result is called, so it can't return early
        gen.returnable = false
        a = gen:expr(depth + 1)
    end)
    const name = gen:fresh("c")
    return expr_of(`(function() local {name} = {a.code} return function() return {name} end end)()()`, function(env)
        return a.eval(env)
    end)
end

local function conditional(gen: Gen, depth: number): Expr
    const c = gen:expr(depth + 1)
    const a = gen:expr(depth + 1)
    const b = gen:expr(depth + 1)
    if gen.rng:chance(0.5) then
        return expr_of(`(if ({c.code}) % 2 == 0 then {a.code} else {b.code})`, function(env)
            return if c.eval(env) % 2 == 0 then a.eval(env) else b.eval(env)
        end)
    end
    -- `a` is a number, so it's never false and `and`/`or` picks like an if-else
    return expr_of(`(({c.code}) % 2 == 0 and {a.code} or {b.code})`, function(env)
        return if c.eval(env) % 2 == 0 then a.eval(env) else b.eval(env)
    end)
end

local function interrupted(gen: Gen, depth: number): Expr
    const a = gen:expr(depth + 1)
    const kind = gen.rng:int(1, 3)
    if kind == 1 then
        return expr_of(`Y({a.code})`, a.eval)
    elseif kind == 2 then
        return expr_of(`GC({a.code})`, a.eval)
    end
    -- deep enough to reallocate the stack while the caller's registers hold live values
    const levels = gen.rng:pick({ 1, 30, 300 })
    return expr_of(`D({levels}, {a.code})`, a.eval)
end

-- Core statements ---------------------------------------------------------------------------------------------------

local function stmt_of(code: string, exec: (env: Env) -> ()): Stmt
    return {
        code = code,
        exec = exec,
    }
end

local function local_binding(gen: Gen, depth: number): Stmt
    const value = gen:expr(depth + 1)
    const name = gen:fresh("v")
    gen:bind(name)
    return stmt_of(`local {name} = {value.code}`, function(env)
        env.vars[name] = value.eval(env)
    end)
end

local function side_effect(gen: Gen, depth: number): Stmt
    const value = gen:expr(depth + 1)
    return stmt_of(`tick({value.code})`, function(env)
        push(env, tostring(value.eval(env)))
    end)
end

local function if_statement(gen: Gen, depth: number): Stmt
    const condition = gen:expr(depth + 1)
    const modulus = gen.rng:int(2, 3)
    const saved = gen:scope()
    const yes = gen:block(depth + 1, 3)
    gen:restore(saved)
    const no = gen:block(depth + 1, 2)
    gen:restore(saved)
    return stmt_of(
        `if ({condition.code}) % {modulus} == 0 then\n    {indent(yes.code, 1)}\nelse\n    {indent(no.code, 1)}\nend`,
        function(env)
            if condition.eval(env) % modulus == 0 then
                yes.exec(env)
            else
                no.exec(env)
            end
        end
    )
end

local function for_loop(gen: Gen, depth: number): Stmt
    const index = gen:fresh("i")
    const last = gen.rng:int(0, 4)
    const saved = gen:scope()
    gen.breakable = true
    gen:bind(index)
    const body = gen:block(depth + 1, 3)
    gen:restore(saved)

    return stmt_of(`for {index} = 1, {last} do\n    {indent(body.code, 1)}\nend`, function(env)
        for i = 1, last do
            env.vars[index] = i
            const signal = catch(env, { Break = true, Continue = true }, function()
                body.exec(env)
            end)
            if signal and signal.kind == "Break" then
                break
            end
        end
    end)
end

--- `break`, `continue` or `return` under a condition, wherever they can leave.
local function early_exit(gen: Gen, depth: number): Stmt?
    const condition = gen:expr(depth + 1)
    const modulus = gen.rng:int(2, 4)
    const options: { SignalKind } = {}
    if gen.returnable then
        table.insert(options, "Return")
    end
    if gen.breakable then
        table.insert(options, "Break")
        table.insert(options, "Continue")
    end

    if #options == 0 then
        return nil
    end

    const kind = gen.rng:pick(options)
    if kind == "Return" then
        const value = gen:expr(depth + 1)
        return stmt_of(
            `if ({condition.code}) % {modulus} == 0 then\n    return {indent(value.code, 1)}\nend`,
            function(env)
                if condition.eval(env) % modulus == 0 then
                    raise(env, "Return", value.eval(env))
                end
            end
        )
    end

    const word = if kind == "Break" then "break" else "continue"
    return stmt_of(`if ({condition.code}) % {modulus} == 0 then\n    {word}\nend`, function(env)
        if condition.eval(env) % modulus == 0 then
            raise(env, kind, 0)
        end
    end)
end

-- The generator -----------------------------------------------------------------------------------------------------

const Gen = {}
Gen.__index = Gen

function Gen.fresh(self: Gen, prefix: string): string
    self.next_id += 1
    return `{prefix}{self.next_id}`
end

function Gen.scope(self: Gen): GenScope
    return {
        var_count = #self.vars,
        breakable = self.breakable,
        giveable = self.giveable,
        returnable = self.returnable,
    }
end

function Gen.restore(self: Gen, saved: GenScope)
    while #self.vars > saved.var_count do
        table.remove(self.vars)
    end
    self.breakable = saved.breakable
    self.giveable = saved.giveable
    self.returnable = saved.returnable
end

function Gen.bind(self: Gen, name: string)
    table.insert(self.vars, name)
end

function Gen.leaf(self: Gen): Expr
    const kind = self.rng:int(1, 4)
    if kind <= 2 then
        const v = variable(self)
        if v then
            return v
        end
    elseif kind == 3 then
        return ticked(self)
    end
    return literal(self)
end

--- An expression from any enabled generator. Deep ones are leaves, so programs stay inside register limits.
function Gen.expr(self: Gen, depth: number): Expr
    const too_deep = depth >= MAX_DEPTH
    if too_deep or self.rng:chance(0.3) then
        return self:leaf()
    end

    for _ = 1, 4 do
        const producer = self.rng:pick(self.expressions)
        const produced = producer(self, depth)
        if produced then
            return produced
        end
    end
    return self:leaf()
end

function Gen.stmt(self: Gen, depth: number): Stmt
    for _ = 1, 4 do
        const producer = self.rng:pick(self.statements)
        const produced = producer(self, depth)
        if produced then
            return produced
        end
    end
    return side_effect(self, depth)
end

--- Up to `max_statements` statements, fewer the deeper they are.
function Gen.block(self: Gen, depth: number, max_statements: number): Stmt
    const count = if depth >= MAX_DEPTH - 1 then 0 else self.rng:int(0, max_statements)
    const statements: { Stmt } = {}
    for _ = 1, count do
        table.insert(statements, self:stmt(depth))
    end

    const lines: { string } = {}
    for _, s in statements do
        table.insert(lines, s.code)
    end
    return stmt_of(table.concat(lines, "\n"), function(env)
        for _, s in statements do
            s.exec(env)
        end
    end)
end

local function new_gen(rng: Rng, features: { Feature }): Gen
    const gen = setmetatable({
        rng = rng,
        vars = {},
        breakable = false,
        giveable = false,
        returnable = true,
        expressions = {},
        statements = {},
        next_id = 0,
    }, Gen) :: Gen

    for _, feature in features do
        for _, p in feature.expressions or {} do
            table.insert(gen.expressions, p)
        end
        for _, p in feature.statements or {} do
            table.insert(gen.statements, p)
        end
    end
    if #gen.expressions == 0 then
        table.insert(gen.expressions, literal)
    end
    return gen
end

--- One checked case: statements, then a returned expression, run in a coroutine and compared with the model.
local function model_case(gen: Gen, id: number): string
    const saved = gen:scope()
    local body: Stmt
    local result: Expr
    in_function(gen, function()
        body = gen:block(0, 4)
        result = gen:expr(0)
    end)
    gen:restore(saved)

    const env: Env = {
        vars = {},
        trace = {},
    }
    local value = 0
    const returned = catch_return(env, function()
        body.exec(env)
        value = result.eval(env)
    end)
    const expected = returned or value

    return `do\n    local ok, got = run_case(function()\n        {indent(body.code, 2)}\n        return {indent(result.code, 2)}\n    end)\n    `
        .. `check({id}, ok, got, {expected}, "{table.concat(env.trace, ",")}")\nend`
end

--- The plain-Luau generator: arithmetic, calls, closures, conditionals, loops and interruptions.
const CORE: Feature = {
    name = "core",
    expressions = {
        binary,
        call,
        table_sum,
        concatenation,
        method,
        closure,
        captured,
        conditional,
        interrupted,
        field,
        twin_concatenation,
    },
    statements = {
        local_binding,
        local_binding,
        side_effect,
        if_statement,
        for_loop,
        early_exit,
    },
}

return {
    MODULUS = MODULUS,
    PRELUDE = PRELUDE,
    EPILOGUE = EPILOGUE,
    CORE = CORE,
    raise = raise,
    catch = catch,
    catch_return = catch_return,
    in_function = in_function,
    wrap = wrap,
    hash = hash,
    mix = mix,
    expr_of = expr_of,
    indent = indent,
    stmt_of = stmt_of,
    push = push,
    new_gen = new_gen,
    model_case = model_case,
}
