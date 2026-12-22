--[=[
    Assembles a program from the enabled features: the core prelude, each feature's prelude, then the cases, each
    between `-- fuzz:case <id>` and `-- fuzz:end <id>` lines so the reducer can find them.
]=]

const core = require("./core")
const rng_module = require("./rng")

type Feature = core.Feature

export type Case = {
    id: number,
    code: string,
}

export type Program = {
    --- everything before the first case
    head: string,
    cases: { Case },
    --- everything after the last case
    tail: string,
    --- at least one feature uses Luwu-only syntax, so the file must be a `.luwu`
    luwu: boolean,
    fflags: { string },
}

--- How often a case is a feature's standalone case instead of a model case, when the features have any.
const STANDALONE_CASE_CHANCE = 0.25

local function case_markers(id: number): (string, string)
    return `-- fuzz:case {id}`, `-- fuzz:end {id}`
end

--- The program's source.
local function render(program: Program): string
    const parts = { program.head }
    for _, c in program.cases do
        const open, close = case_markers(c.id)
        table.insert(parts, `{open}\n{c.code}\n{close}\n`)
    end
    table.insert(parts, program.tail)
    return table.concat(parts)
end

--- `program` with only the cases `keep` says to keep.
local function with_cases(program: Program, cases: { Case }): Program
    return {
        head = program.head,
        cases = cases,
        tail = program.tail,
        luwu = program.luwu,
        fflags = program.fflags,
    }
end

--- A program for `seed` with between `min_cases` and `max_cases` cases.
local function generate(seed: number, features: { Feature }, min_cases: number, max_cases: number): Program
    const rng = rng_module.new(seed)
    const gen = core.new_gen(rng, features)

    const head = { core.PRELUDE }
    const fflags = {}
    const seen_flags = {}
    local luwu = false
    const standalone = {}
    for _, feature in features do
        if feature.prelude then
            table.insert(head, `-- {feature.name}\n{feature.prelude}\n`)
        end
        for _, flag in feature.fflags or {} do
            if not seen_flags[flag] then
                seen_flags[flag] = true
                table.insert(fflags, flag)
            end
        end
        luwu = luwu or feature.luwu == true
        for _, producer in feature.cases or {} do
            table.insert(standalone, producer)
        end
    end

    const cases = {}
    for id = 1, rng:int(min_cases, max_cases) do
        const use_standalone = #standalone > 0 and rng:chance(STANDALONE_CASE_CHANCE)
        const code = if use_standalone then rng:pick(standalone)(gen, id) else core.model_case(gen, id)
        table.insert(cases, {
            id = id,
            code = code,
        })
    end

    return {
        head = table.concat(head),
        cases = cases,
        tail = core.EPILOGUE,
        luwu = luwu,
        fflags = fflags,
    }
end

return {
    generate = generate,
    render = render,
    with_cases = with_cases,
}
