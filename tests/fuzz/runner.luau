--[=[
    Runs a program under the CLI in one mode and says what happened.

    A mode is a list of CLI arguments (`{ "-O2", "--codegen-cold" }`), passed as a list so each one reaches the CLI as
    one argument. seal's `process.run` doesn't report exit codes, so the program runs under `sh`, which prints `$?` on
    stderr after it. A run that takes longer than `TIMEOUT_SECONDS` is killed by `timeout`, which exits with 124.
]=]

const process = require("@std/process")

const TIMEOUT_SECONDS = 60
const EXIT_MARKER = "__fuzz_exit="

--[=[
    The fast flags every run gets on top of its program's: a preset and single flags, the way an embedder sets them.
    seal and mluau turn on a preset and flags that no feature generator asks for, such as proper tail calls, and bugs
    from those flags only show with them on.
]=]
export type Embedder = {
    preset: string?,
    fflags: { string },
}

local embedder: Embedder = {
    preset = nil,
    fflags = {},
}

--- Gives every later run `settings`'s preset and flags.
local function configure(settings: Embedder)
    embedder = settings
end

--- How a run ended.
export type Outcome =
    | "Passed"
    --- the program printed a mismatch with the model or the reference
    | "Mismatch"
    --- the program raised an error, or a compile error stopped it
    | "Errored"
    --- killed by a signal: a crash, a failed assertion, a stack overflow in C
    | "Crashed"
    | "TimedOut"

export type Run = {
    mode: { string },
    outcome: Outcome,
    exit_code: number,
    stdout: string,
    stderr: string,
    --- the ids of the cases that printed `MISMATCH`
    mismatches: { number },
}

--- The standard modes: every optimization level, interpreted and native.
const DEFAULT_MODES: { { string } } = {
    { "-O0" },
    { "-O1" },
    { "-O2" },
    { "-O0", "--codegen-cold" },
    { "-O1", "--codegen" },
    { "-O2", "--codegen-cold" },
}

local function mode_name(mode: { string }): string
    return table.concat(mode, " ")
end

local function exit_code_of(stderr: string): number
    local code = -1
    for found in string.gmatch(stderr, EXIT_MARKER .. "(%d+)") do
        code = assert(tonumber(found))
    end
    return code
end

local function outcome_of(exit_code: number, stdout: string): Outcome
    if exit_code == 124 then
        return "TimedOut"
    elseif exit_code >= 128 then
        return "Crashed"
    elseif string.find(stdout, "MISMATCH", 1, true) then
        return "Mismatch"
    elseif exit_code ~= 0 or not string.find(stdout, "FUZZ OK", 1, true) then
        return "Errored"
    end
    return "Passed"
end

--- Runs `path` with `luwu` in `mode`, with `fflags` turned on.
local function run(luwu: string, mode: { string }, fflags: { string }, path: string): Run
    const args = { "-c", `timeout {TIMEOUT_SECONDS} "$@"; echo "{EXIT_MARKER}$?" >&2`, "sh", luwu }
    for _, arg in mode do
        table.insert(args, arg)
    end
    -- the preset comes first, so --fflags can change single flags after it
    if embedder.preset then
        table.insert(args, `--fflag-preset={embedder.preset}`)
    end

    const settings = {}
    for _, flag in embedder.fflags do
        table.insert(settings, `{flag}=true`)
    end
    for _, flag in fflags do
        if not table.find(embedder.fflags, flag) then
            table.insert(settings, `{flag}=true`)
        end
    end
    if #settings > 0 then
        table.insert(args, `--fflags={table.concat(settings, ",")}`)
    end
    table.insert(args, path)

    const result = process.run({
        program = "sh",
        args = args,
    })
    const exit_code = exit_code_of(result.stderr)

    const mismatches = {}
    for id in string.gmatch(result.stdout, "MISMATCH case (%d+)") do
        table.insert(mismatches, assert(tonumber(id)))
    end

    return {
        mode = mode,
        outcome = outcome_of(exit_code, result.stdout),
        exit_code = exit_code,
        stdout = result.stdout,
        stderr = string.gsub(result.stderr, EXIT_MARKER .. "%d+%s*$", ""),
        mismatches = mismatches,
    }
end

return {
    DEFAULT_MODES = DEFAULT_MODES,
    mode_name = mode_name,
    configure = configure,
    run = run,
}
