--[=[
    `is` patterns that take an object apart (rfcs/destructuring.md, rfcs/control-flow/pattern-matching.md): fields by
    name, `CpPair {a as x, b as y}`, and by position, `CpPair(x, y)`, in `if` expressions and `match` arms.

    The subject is a pair or a box, picked by a generated condition, so a pattern matches some of the time. The model
    builds the subject's fields from generated expressions in the order the constructor call runs them, binds the names
    a matching pattern takes, and evaluates the arm with them in scope.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr
type Env = core.Env

--- A subject's model: which class it is and its fields
type Subject = {
    kind: "Pair" | "Box",
    a: number,
    b: number,
}

--- `if (c) % 2 == 0 then CpPair(e1, e2) else CpBox(e3)`, and its model
local function subject(gen: Gen, depth: number): (string, (env: Env) -> Subject)
    const choice = gen:expr(depth + 1)
    const first = gen:expr(depth + 1)
    const second = gen:expr(depth + 1)
    const boxed = gen:expr(depth + 1)
    const code = `(if ({choice.code}) % 2 == 0 then CpPair({first.code}, {second.code}) else CpBox({boxed.code}))`
    return code, function(env)
        if choice.eval(env) % 2 == 0 then
            const a = first.eval(env)
            const b = second.eval(env)
            return {
                kind = "Pair",
                a = a,
                b = b,
            }
        end
        return {
            kind = "Box",
            a = boxed.eval(env),
            b = 0,
        }
    end
end

--- A pattern for a pair, by name or by position, binding two fresh names
local function pair_pattern(gen: Gen): (string, string, string)
    const x = gen:fresh("pa")
    const y = gen:fresh("pb")
    const code = if gen.rng:int(0, 1) == 0 then `CpPair \{a as {x}, b as {y}}` else `CpPair({x}, {y})`
    return code, x, y
end

--- `if <subject> is CpPair {a as x, b as y} then <arm> else <other>`
local function if_pattern(gen: Gen, depth: number): Expr
    const subject_code, subject_model = subject(gen, depth)
    const pattern, x, y = pair_pattern(gen)

    const saved = gen:scope()
    gen:bind(x)
    gen:bind(y)
    const arm = gen:expr(depth + 1)
    gen:restore(saved)
    const other = gen:expr(depth + 1)

    const code = `(if {subject_code} is {pattern} then {arm.code} else {other.code})`
    return {
        code = code,
        eval = function(env)
            const value = subject_model(env)
            if value.kind ~= "Pair" then
                return other.eval(env)
            end
            env.vars[x] = value.a
            env.vars[y] = value.b
            return arm.eval(env)
        end,
    }
end

--- `match <subject> case is CpPair(x, y) then <arm> case is CpBox(z) then <arm> else <other>`
local function match_pattern(gen: Gen, depth: number): Expr
    const subject_code, subject_model = subject(gen, depth)
    const pattern, x, y = pair_pattern(gen)
    const z = gen:fresh("pz")

    const saved = gen:scope()
    gen:bind(x)
    gen:bind(y)
    const pair_arm = gen:expr(depth + 1)
    gen:restore(saved)

    const saved_box = gen:scope()
    gen:bind(z)
    const box_arm = gen:expr(depth + 1)
    gen:restore(saved_box)

    const code = `(match {subject_code}\n    case is {pattern} then {core.indent(pair_arm.code, 1)}\n    case is CpBox({z}) then {core.indent(box_arm.code, 1)}\n    else 0)`
    return {
        code = code,
        eval = function(env)
            const value = subject_model(env)
            if value.kind == "Pair" then
                env.vars[x] = value.a
                env.vars[y] = value.b
                return pair_arm.eval(env)
            end
            env.vars[z] = value.a
            return box_arm.eval(env)
        end,
    }
end

return {
    name = "class_patterns",
    luwu = true,
    fflags = { "LuwuClasses", "DebugLuwuMatchExpressions", "LuwuDestructuring" },
    prelude = "class CpPair(public a: number, public b: number)\nend\n\nclass CpBox(public v: number)\nend\n",
    expressions = {
        if_pattern,
        match_pattern,
    },
}
