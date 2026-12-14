--[=[
    Fuzzes Luwu: generates programs from every feature generator, runs each in every mode, and reports and reduces
    the ones that fail. `tests/fuzz/README.md` explains the design and how to add a generator.

    Usage: seal tests/fuzz/run.luau [options]

        --luwu <path>        the CLI to test (default: build-assert/luwu)
        --count <n>          how many programs (default: 100)
        --seed <n>           the first program's seed; program i uses seed + i (default: 1)
        --features <a,b>     only these feature generators, plus core (default: every file in features/)
        --cases <n>          the most cases a program has (default: 12)
        --out <dir>          where failing programs and their reductions go (default: fuzz_failures)
        --no-reduce          report failures without reducing them
        --keep               keep the programs that pass too
        --list               list the feature generators and exit
        --preset <name>      run every program with this fast flag preset on (fixes, recommended, new, workinprogress)
        --fflags <a,b>       turn these fast flags on for every program
        --seal               run with the preset and flags seal turns on, read from seal's src/main.rs. Use it whenever
                             a change could reach code seal or mluau runs: they turn on flags no generator asks for.
]=]

const fs = require("@std/fs")
const env = require("@std/env")
const process = require("@std/process")

const core = require("./core")
const program_module = require("./program")
const reduce_module = require("./reduce")
const runner = require("./runner")

type Feature = core.Feature
type Program = program_module.Program
type Run = runner.Run

type Options = {
    luwu: string,
    count: number,
    seed: number,
    features: { string }?,
    cases: number,
    out: string,
    reduce: boolean,
    keep: boolean,
    list: boolean,
    preset: string?,
    fflags: { string },
}

local function fail(message: string): never
    print(message)
    process.exit(2)
    error(message)
end

--- The checkouts seal is built from on the user's two machines
const SEAL_CHECKOUTS = {
    `{env.vars.get("HOME") or ""}/Repositories/seal`,
    `{env.vars.get("HOME") or ""}/Repositories/seal-classes`,
}

--- The preset and flags seal's `src/main.rs` turns on at startup
local function read_seal_flags(): runner.Embedder
    local source: string? = nil
    for _, checkout in SEAL_CHECKOUTS do
        const main = `{checkout}/src/main.rs`
        if fs.path.exists(main) then
            source = fs.readfile(main)
            break
        end
    end
    const text = source or fail("--seal needs a seal checkout at ~/Repositories/seal or ~/Repositories/seal-classes")

    const preset = string.match(text, 'set_fflag_preset%("([%w_]+)"%)')
    const list = string.match(text, "set_fflags%(%[(.-)%]%)") or fail("couldn't find set_fflags([...]) in seal's main.rs")
    const fflags = {}
    for name in string.gmatch(list, '"([%w_]+)"') do
        table.insert(fflags, name)
    end
    return {
        preset = preset,
        fflags = fflags,
    }
end

local function parse_options(): Options
    const options: Options = {
        luwu = "build-assert/luwu",
        count = 100,
        seed = 1,
        features = nil,
        cases = 12,
        out = "fuzz_failures",
        reduce = true,
        keep = false,
        list = false,
        preset = nil,
        fflags = {},
    }

    const args = env.args
    local i = 1
    while i <= #args do
        const flag = args[i]
        const value = args[i + 1]
        if flag == "--no-reduce" then
            options.reduce = false
            i += 1
            continue
        elseif flag == "--list" then
            options.list = true
            i += 1
            continue
        elseif flag == "--keep" then
            options.keep = true
            i += 1
            continue
        elseif flag == "--seal" then
            const seal_flags = read_seal_flags()
            options.preset = seal_flags.preset
            for _, name in seal_flags.fflags do
                table.insert(options.fflags, name)
            end
            i += 1
            continue
        end

        if value == nil then
            fail(`{flag} needs a value`)
        end
        if flag == "--luwu" then
            options.luwu = value
        elseif flag == "--count" then
            options.count = tonumber(value) or fail("--count takes a number")
        elseif flag == "--seed" then
            options.seed = tonumber(value) or fail("--seed takes a number")
        elseif flag == "--cases" then
            options.cases = tonumber(value) or fail("--cases takes a number")
        elseif flag == "--features" then
            options.features = string.split(value, ",")
        elseif flag == "--out" then
            options.out = value
        elseif flag == "--preset" then
            options.preset = value
        elseif flag == "--fflags" then
            for _, name in string.split(value, ",") do
                table.insert(options.fflags, name)
            end
        else
            fail(`unknown option {flag}`)
        end
        i += 2
    end
    return options
end

--- Every feature generator in `features/`, by file name.
local function discover_features(): { [string]: Feature }
    const dir = `{script:parent()}/features`
    const found = {}
    if not fs.path.exists(dir) then
        return found
    end
    -- only the files directly in features/: helpers are in features/support/
    for _, path in fs.listdir(dir) do
        const name = string.match(path, "([%w_]+)%.luau$")
        if name then
            const feature: Feature = require(`./features/{name}`)
            found[name] = feature
        end
    end
    return found
end

local function select_features(options: Options, available: { [string]: Feature }): { Feature }
    const selected = { core.CORE }
    if options.features == nil then
        const names = {}
        for name in available do
            table.insert(names, name)
        end
        table.sort(names)
        for _, name in names do
            table.insert(selected, available[name])
        end
        return selected
    end

    for _, name in options.features do
        const feature = available[name] or fail(`no feature generator named '{name}' in features/`)
        table.insert(selected, feature)
    end
    return selected
end

--- A mode whose run differs from the reference run: the first mode, the interpreter at -O0.
type Divergence = {
    run: Run,
    description: string,
}

local function describe(run: Run, reference: Run): string?
    const mode = runner.mode_name(run.mode)
    if run.outcome == "Crashed" then
        return `{mode}: crashed with exit code {run.exit_code} (check the core dump: coredumpctl list --no-pager | tail)`
    elseif run.outcome == "TimedOut" then
        return `{mode}: timed out`
    elseif run.outcome == "Errored" then
        const message = string.match(run.stderr, "[^\n]+") or string.match(run.stdout, "[^\n]+$") or ""
        return `{mode}: errored: {message}`
    elseif run.outcome == "Mismatch" then
        return `{mode}: mismatches in cases {table.concat(run.mismatches, ", ")}`
    elseif run.stdout ~= reference.stdout then
        return `{mode}: printed something else than {runner.mode_name(reference.mode)}`
    end
    return nil
end

local function divergences(runs: { Run }): { Divergence }
    const reference = runs[1]
    const found = {}
    for _, run in runs do
        const description = describe(run, reference)
        if description then
            table.insert(found, {
                run = run,
                description = description,
            })
        end
    end
    return found
end

local function extension(program: Program): string
    return if program.luwu then "luwu" else "luau"
end

local function main()
    const options = parse_options()
    runner.configure({
        preset = options.preset,
        fflags = options.fflags,
    })
    const available = discover_features()

    if options.list then
        for name, feature in available do
            print(`{name}: {feature.name}`)
        end
        return
    end

    const features = select_features(options, available)
    const names = {}
    for _, f in features do
        table.insert(names, f.name)
    end
    print(`features: {table.concat(names, ", ")}`)

    fs.makedir(options.out, {
        create_missing = true,
        error_if_exists = false,
    })

    local failing_programs = 0
    for i = 0, options.count - 1 do
        const seed = options.seed + i
        const program = program_module.generate(seed, features, math.max(1, options.cases // 2), options.cases)
        const path = `{options.out}/{seed}.{extension(program)}`
        fs.writefile(path, program_module.render(program))

        const runs = {}
        for _, mode in runner.DEFAULT_MODES do
            table.insert(runs, runner.run(options.luwu, mode, program.fflags, path))
        end

        const found = divergences(runs)
        if #found == 0 then
            if not options.keep then
                fs.removefile(path)
            end
            continue
        end

        failing_programs += 1
        print(`seed {seed} ({path}):`)
        for _, d in found do
            print(`  {d.description}`)
        end

        if options.reduce then
            const reduced, attempts = reduce_module.reduce(program, {
                reference = runner.DEFAULT_MODES[1],
                run = found[1].run,
            }, {
                luwu = options.luwu,
                scratch_path = `{options.out}/{seed}.candidate.{extension(program)}`,
            })
            const reduced_path = `{options.out}/{seed}.reduced.{extension(program)}`
            fs.writefile(reduced_path, program_module.render(reduced))
            fs.removefile(`{options.out}/{seed}.candidate.{extension(program)}`)
            print(`  reduced in {attempts} runs: {reduced_path}`)
        end
    end

    print(`{options.count} programs, {failing_programs} failing`)
    if failing_programs > 0 then
        process.exit(1)
    end
end

main()
