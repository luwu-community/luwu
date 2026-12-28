--[=[
    `match` expressions and statements, and the `is` operator (rfcs/control-flow/pattern-matching.md).

    The subject is a model value, so the model knows which arm runs: the first whose pattern matches and whose guard
    passes. Patterns are literal alternatives (`is 3 | 7`), type tests that always pass or always fail on a number
    (`is number`, `is string`), and `when` arms with no `case`. Guards read the subject through its `const` binding and
    can hold any generated expression, so they tick only when the model says they run.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr
type Stmt = core.Stmt
type Env = core.Env

--- One arm's test: its code between `case`/`when` and `then`, and whether it passes for the subject.
type Test = {
    code: string,
    passes: (env: Env, subject: number) -> boolean,
}

--- A guard on the subject's binding: `when (<binding> + <expr>) % m == r`.
local function guard(gen: Gen, depth: number, binding: string): (string, (env: Env) -> boolean)
    const modulus = gen.rng:int(2, 3)
    const remainder = gen.rng:int(0, modulus - 1)
    const extra = gen:expr(depth + 1)
    return `when ({binding} + {extra.code}) % {modulus} == {remainder}`, function(env)
        return (assert(env.vars[binding]) + extra.eval(env)) % modulus == remainder
    end
end

--- The test of one arm. The binding is in scope, so guards can read it.
local function arm_test(gen: Gen, depth: number, binding: string): Test
    const kind = gen.rng:int(1, 4)
    if kind == 1 then
        -- literal alternatives, picked near the subject's usual values so some match
        const a, b = gen.rng:int(0, 99), gen.rng:int(0, 99)
        return {
            code = `case is {a} | {b}`,
            passes = function(_, subject)
                return subject == a or subject == b
            end,
        }
    elseif kind == 2 then
        const guard_code, guard_passes = guard(gen, depth, binding)
        return {
            code = `case is number {guard_code}`,
            passes = function(env)
                return guard_passes(env)
            end,
        }
    elseif kind == 3 then
        return {
            code = "case is string",
            passes = function()
                return false
            end,
        }
    end

    const guard_code, guard_passes = guard(gen, depth, binding)
    return {
        code = guard_code,
        passes = function(env)
            return guard_passes(env)
        end,
    }
end

type Arm = {
    test: Test,
    expr: Expr,
}

local function match_expression(gen: Gen, depth: number): Expr
    const subject = gen:expr(depth + 1)
    const binding = gen:fresh("m")
    const saved = gen:scope()
    gen:bind(binding)

    const arms: { Arm } = {}
    for _ = 1, gen.rng:int(1, 3) do
        table.insert(arms, {
            test = arm_test(gen, depth, binding),
            expr = gen:expr(depth + 1),
        })
    end
    const fallback = gen:expr(depth + 1)
    gen:restore(saved)

    -- arms one level in, and everything inside the subject and the arms two levels in, so no `end` inside them sits
    -- at the arms' indentation
    const lines = { `(match const {binding} = {core.indent(subject.code, 2)}` }
    for _, arm in arms do
        table.insert(lines, `    {core.indent(arm.test.code, 2)} then {core.indent(arm.expr.code, 2)}`)
    end
    table.insert(lines, `    else {core.indent(fallback.code, 2)})`)

    return core.expr_of(table.concat(lines, "\n"), function(env)
        const value = subject.eval(env)
        env.vars[binding] = value
        for _, arm in arms do
            if arm.test.passes(env, value) then
                return arm.expr.eval(env)
            end
        end
        return fallback.eval(env)
    end)
end

--[=[
    How many `match` statement arms enclose the code being generated. A `match` statement nested in an arm that
    another `case` follows doesn't parse ("Put this 'case' before the preceding 'end'"), so statements aren't nested
    in arms until the parser takes it.
]=]
local arm_depth = 0

type StmtArm = {
    test: Test,
    body: Stmt,
}

--- The statement form: arms are blocks, and `else` is optional.
local function match_statement(gen: Gen, depth: number): Stmt?
    if arm_depth > 0 then
        return nil
    end

    const subject = gen:expr(depth + 1)
    const binding = gen:fresh("m")
    const saved = gen:scope()
    gen:bind(binding)

    const arms: { StmtArm } = {}
    for _ = 1, gen.rng:int(1, 3) do
        const test = arm_test(gen, depth, binding)
        const inner = gen:scope()
        arm_depth += 1
        const body = gen:block(depth + 1, 2)
        arm_depth -= 1
        gen:restore(inner)
        table.insert(arms, {
            test = test,
            body = body,
        })
    end

    local fallback: Stmt? = nil
    if gen.rng:chance(0.5) then
        arm_depth += 1
        fallback = gen:block(depth + 1, 2)
        arm_depth -= 1
    end
    gen:restore(saved)

    -- arm bodies one level in, so their `end`s don't sit at the arms' indentation
    const lines = { `match const {binding} = {core.indent(subject.code, 1)}` }
    for _, arm in arms do
        table.insert(lines, `{core.indent(arm.test.code, 1)} then\n    {core.indent(arm.body.code, 1)}`)
    end
    if fallback then
        table.insert(lines, `else\n    {core.indent(fallback.code, 1)}`)
    end
    table.insert(lines, "end")

    return core.stmt_of(table.concat(lines, "\n"), function(env)
        const value = subject.eval(env)
        env.vars[binding] = value
        for _, arm in arms do
            if arm.test.passes(env, value) then
                arm.body.exec(env)
                return
            end
        end
        if fallback then
            fallback.exec(env)
        end
    end)
end

--- `is` and `is not` as operators, on a value that's always a number.
local function is_operator(gen: Gen, depth: number): Expr
    const value = gen:expr(depth + 1)
    const yes = gen:expr(depth + 1)
    const no = gen:expr(depth + 1)
    const test = gen.rng:pick({ "is number", "is not string", "is string", "is not number" })
    const holds = test == "is number" or test == "is not string"
    return core.expr_of(`(if ({value.code}) {test} then {yes.code} else {no.code})`, function(env)
        value.eval(env)
        return if holds then yes.eval(env) else no.eval(env)
    end)
end

--[=[
    A table a binding pattern changes through its name, read back through the table's local:
    `(function() local t = { v = a } match t case u then u.v = b end return t.v end)()`. The binding aliases the table,
    so constant folding must not read `t.v` from its initializer.
]=]
local function binding_alias(gen: Gen, depth: number): Expr
    -- the values are generated inside a function, where nothing can leave the enclosing loop or `do` expression
    gen.breakable = false
    gen.giveable = false
    gen.returnable = false
    const initial = gen:expr(depth + 1)
    const written = gen:expr(depth + 1)
    const t = gen:fresh("t")
    const u = gen:fresh("m")
    const code = `(function() local {t} = \{ v = {initial.code} } match {t} case {u} then {u}.v = {written.code} end return {t}.v end)()`
    return core.expr_of(code, function(env)
        initial.eval(env)
        return written.eval(env)
    end)
end

return {
    name = "match",
    luwu = true,
    fflags = { "DebugLuwuMatchExpressions" },
    expressions = {
        match_expression,
        match_expression,
        is_operator,
        binding_alias,
    },
    statements = {
        match_statement,
    },
}
