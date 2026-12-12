--[=[
    Shrinks a failing program while it keeps failing the same way.

    It first keeps one failing case (or as few as it can), then deletes whole indented blocks of the kept cases, then
    lines, then replaces parenthesized code with `1`. A line or span whose removal breaks the program stops it failing the same way, so it
    stays. The prelude is never touched.

    What "the same way" means depends on the failure:

    - A crash or timeout: the failing mode still ends with the same exit code.
    - An error only some modes raise: the failing mode still errors and the reference mode doesn't.
    - An error every mode raises (a compile error, often): the same message, wherever it points.
    - A mismatch only some modes report: the failing mode's output still differs from the reference mode's. The model
      values in the case stop being right as soon as code is removed, so only the difference between modes counts.
    - A mismatch every mode reports: the bug is in the interpreter or the generator. Only cases are removed, since
      editing a case changes what its model expects.
]=]

const fs = require("@std/fs")
const program_module = require("./program")
const runner = require("./runner")

type Program = program_module.Program
type Case = program_module.Case
type Run = runner.Run

export type Failure = {
    reference: { string },
    run: Run,
}

export type ReduceOptions = {
    luwu: string,
    --- where candidate programs are written
    scratch_path: string,
}

--- How many candidates a reduction tries before it gives up and keeps what it has.
const MAX_ATTEMPTS = 2000

--- The first line of a run's error, without the `file:line:` before it.
local function error_message(run: Run): string
    const line = string.match(run.stderr, "[^\n]+") or ""
    return (string.gsub(line, "^.-:%d+: ", ""))
end

--- What a candidate must still do to count as the same failure.
local function same_failure(failure: Failure, original_reference: Run, reference: Run, failing: Run): boolean
    const original = failure.run
    if original.outcome == "Crashed" or original.outcome == "TimedOut" then
        return failing.outcome == original.outcome and failing.exit_code == original.exit_code
    elseif original.outcome == "Errored" and original_reference.outcome == "Errored" then
        return failing.outcome == "Errored" and error_message(failing) == error_message(original)
    elseif original.outcome == "Errored" then
        return failing.outcome == "Errored" and reference.outcome ~= "Errored"
    end

    const valid = failing.outcome ~= "Errored" and failing.outcome ~= "Crashed" and reference.outcome ~= "Errored"
    return valid and failing.stdout ~= reference.stdout
end

--- The cases every mode reports as mismatches need the model intact, so only whole cases may go.
local function edits_allowed(failure: Failure, reference_run: Run): boolean
    return not (failure.run.outcome == "Mismatch" and reference_run.outcome == "Mismatch")
end

local function lines_of(code: string): { string }
    const lines = {}
    for line in (code .. "\n"):gmatch("([^\n]*)\n") do
        table.insert(lines, line)
    end
    return lines
end

local function indentation(line: string): number
    return #(string.match(line, "^ *") :: string)
end

--[=[
    The block that starts at line `i`: the lines after it indented deeper, and the line that closes it (an `end`,
    `else` or `)` at `i`'s indentation) when there is one. Generated code is indented, so this is a statement with
    everything nested in it.
]=]
local function block_end(lines: { string }, i: number): number
    const depth = indentation(lines[i])
    local j = i + 1
    while j <= #lines and (lines[j] == "" or indentation(lines[j]) > depth) do
        j += 1
    end
    if j <= #lines and indentation(lines[j]) == depth and string.match(lines[j], "^%s*[e%)]") then
        return j
    end
    return j - 1
end

--- The spans of balanced parentheses in `code`, largest first.
local function paren_spans(code: string): { { number } }
    const spans = {}
    const open = {}
    for i = 1, #code do
        const c = string.sub(code, i, i)
        if c == "(" then
            table.insert(open, i)
        elseif c == ")" and #open > 0 then
            table.insert(spans, { table.remove(open) :: number, i })
        end
    end
    table.sort(spans, function(a, b)
        return a[2] - a[1] > b[2] - b[1]
    end)
    return spans
end

--[=[
    Reduces `program`, which fails as `failure` says. Returns the smallest failing program it found and how many
    candidates it ran.
]=]
local function reduce(program: Program, failure: Failure, options: ReduceOptions): (Program, number)
    local attempts = 0
    const reference_mode = failure.reference

    local function runs(candidate: Program): (Run, Run)
        fs.writefile(options.scratch_path, program_module.render(candidate))
        const reference = runner.run(options.luwu, reference_mode, candidate.fflags, options.scratch_path)
        const failing = runner.run(options.luwu, failure.run.mode, candidate.fflags, options.scratch_path)
        return reference, failing
    end

    const original_reference = runs(program)

    local function interesting(candidate: Program): boolean
        if attempts >= MAX_ATTEMPTS then
            return false
        end
        attempts += 1
        const reference, failing = runs(candidate)
        return same_failure(failure, original_reference, reference, failing)
    end

    local best = program

    -- one case alone, when one is enough
    for _, c in program.cases do
        const alone = program_module.with_cases(program, { c })
        if interesting(alone) then
            best = alone
            break
        end
    end

    if not edits_allowed(failure, original_reference) then
        return best, attempts
    end

    local function replace_case(index: number, code: string): Program
        const cases = table.clone(best.cases)
        cases[index] = {
            id = best.cases[index].id,
            code = code,
        }
        return program_module.with_cases(best, cases)
    end

    -- whole blocks of each kept case, top to bottom; after a deletion the next block has moved up to the same line
    for index in best.cases do
        local lines = lines_of(best.cases[index].code)
        local i = 1
        while i <= #lines and attempts < MAX_ATTEMPTS do
            const last = block_end(lines, i)
            const trial = {}
            for j, line in lines do
                if j < i or j > last then
                    table.insert(trial, line)
                end
            end
            const candidate = replace_case(index, table.concat(trial, "\n"))
            if interesting(candidate) then
                best = candidate
                lines = trial
            else
                i += 1
            end
        end
    end

    -- lines of each kept case, in halving chunks
    for index, c in best.cases do
        local lines = lines_of(c.code)
        local chunk = math.max(1, #lines // 2)
        while chunk >= 1 and attempts < MAX_ATTEMPTS do
            local i = 1
            local progress = false
            while i <= #lines do
                const trial = {}
                for j, line in lines do
                    if j < i or j >= i + chunk then
                        table.insert(trial, line)
                    end
                end
                const cases = table.clone(best.cases)
                cases[index] = {
                    id = c.id,
                    code = table.concat(trial, "\n"),
                }
                const candidate = program_module.with_cases(best, cases)
                if interesting(candidate) then
                    lines = trial
                    best = candidate
                    progress = true
                else
                    i += chunk
                end
            end
            if not progress then
                chunk //= 2
            end
        end
    end

    -- parenthesized code replaced by `1`, largest first, until nothing more goes
    for index in best.cases do
        local changed = true
        while changed and attempts < MAX_ATTEMPTS do
            changed = false
            const code = best.cases[index].code
            for _, span in paren_spans(code) do
                const trial = string.sub(code, 1, span[1] - 1) .. "1" .. string.sub(code, span[2] + 1)
                const cases = table.clone(best.cases)
                cases[index] = {
                    id = best.cases[index].id,
                    code = trial,
                }
                const candidate = program_module.with_cases(best, cases)
                if interesting(candidate) then
                    best = candidate
                    changed = true
                    break
                end
            end
        end
    end

    return best, attempts
end

return {
    reduce = reduce,
}
