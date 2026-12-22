--[=[
    Nested declarations (rfcs/nested-declarations.md): a class declared in a class's body, constructed and matched
    through the outer class's name.

    `NdOuter.Inner(e)` holds `e`, and `match` takes it apart by position. The model is the value the inner class
    holds.
]=]

const core = require("../core")

type Gen = core.Gen
type Expr = core.Expr

--- `NdOuter.Inner(e).v`, or `NdOuter.Inner(e):twice()` through a method of the nested class
local function construct(gen: Gen, depth: number): Expr
    const value = gen:expr(depth + 1)
    if gen.rng:int(0, 1) == 0 then
        return {
            code = `NdOuter.Inner({value.code}).v`,
            eval = function(env)
                return value.eval(env)
            end,
        }
    end
    return {
        code = `NdOuter.Inner({value.code}):twice()`,
        eval = function(env)
            return value.eval(env) * 2 % core.MODULUS
        end,
    }
end

--- `match NdOuter.Inner(e) case is NdOuter.Inner(z) then <arm> else 0`
local function match_inner(gen: Gen, depth: number): Expr
    const value = gen:expr(depth + 1)
    const z = gen:fresh("nz")

    const saved = gen:scope()
    gen:bind(z)
    const arm = gen:expr(depth + 1)
    gen:restore(saved)

    const code = `(match NdOuter.Inner({value.code})\n    case is NdOuter.Inner({z}) then {core.indent(arm.code, 1)}\n    else 0)`
    return {
        code = code,
        eval = function(env)
            env.vars[z] = value.eval(env)
            return arm.eval(env)
        end,
    }
end

return {
    name = "nested_declarations",
    luwu = true,
    fflags = { "LuwuClasses", "DebugLuwuNestedDeclarations", "DebugLuwuMatchExpressions", "LuwuDestructuring" },
    prelude = "class NdOuter\n    public class Inner(public v: number)\n        public function twice(self): number\n            return self.v * 2 % 9973\n        end\n    end\nend\n",
    expressions = {
        construct,
        match_inner,
    },
}
