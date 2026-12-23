--[=[
    Records the bytecode a `luwu-compile` build produces for a corpus of files and compares a later build against it.
    A compiler refactor that must not change output records a baseline once, then compares every commit against it.

    Run it with seal 0.8 or newer:

        seal tools/bytecode-snapshot.luau gather --branch B --worktree W [--extra DIR]... [--commit C] [--force]
        seal tools/bytecode-snapshot.luau record --branch B --compiler W/build-assert/luwu-compile [--commit C] [--force]
        seal tools/bytecode-snapshot.luau compare --branch B --against C --compiler NEW/luwu-compile [--max-dumps N]
        seal tools/bytecode-snapshot.luau accept B FILE CONFIG "REASON"

    Snapshots go in `~/.cache/luwu-bcsnap/<branch>/<commit>/`, where the commit defaults to `HEAD` of the worktree
    (`gather`) or of the repository holding the compiler (`record`), shortened to 12 characters.

    - `gather` copies the worktree's `tests/conformance` and `bench` sources (`.lua`, `.luau`, `.luaw`, `.luwu`) and
      every `--extra` directory into the snapshot's `corpus/`. Later runs compile these copies, so the corpus stays the
      same when the worktree's tests change.
    - `record` compiles every file in every config twice with `--binary` and stores the exit code and the sha256 of
      stdout and stderr in `results.tsv`. A file whose two runs differ is nondeterministic: compares only check its exit
      code. A file that fails to compile has to keep failing the same way. The compiler is copied into the snapshot so
      a compare can dump the baseline's bytecode.
    - `compare` compiles the snapshot's corpus with another compiler. For each mismatch it writes
      `--text --pretty --dump-constants` dumps from both compilers and a `diff -u` into a `compare-<time>/` folder in
      the baseline's snapshot, for the first 100 mismatches unless `--max-dumps` says otherwise. It exits with 1 when a
      mismatch isn't accepted.
    - `accept` appends an entry to the branch's `accepted.luwon`, and compares then skip that file and config. CONFIG
      is a config name from the list below, or `*` for every config.

    Every command that compiles takes `--jobs N` for the number of compiles that run at once (the core count, at most 16).

    Configs: `O0-t0`, `O0-t1`, `O1-t0`, `O1-t1`, `O2-t0`, `O2-t1` and `O2-g2`, each also with `+fflags`
    (`--fflags=true`).
]=]

local fs = require("@std/fs")
local process = require("@std/process")
local env = require("@std/env")
local vars = require("@std/env/vars")
local time = require("@std/time")
local thread = require("@std/thread")
local luau = require("@std/luau")
local output = require("@std/io/output")
local datetime = require("@std/time/datetime")

--- A compiler configuration: the name snapshots, reports and `accept` use, and the flags that select it.
type Config = {
    name: string,
    flags: { string },
}

--- What one compile of one file in one config produced.
type Outcome = {
    exit: number,
    stdout_sha: string,
    stderr_sha: string,
}

--- A row of `results.tsv`: the baseline outcome of one file in one config.
type BaselineRow = {
    file: string,
    config: string,
    outcome: Outcome,
    deterministic: boolean,
}

--- An entry in `accepted.luwon`.
type Acceptance = {
    file: string,
    config: string,
    reason: string,
}

--- A baseline row that the new compiler didn't reproduce.
type Mismatch = {
    row: BaselineRow,
    new: Outcome?,
    accepted: Acceptance?,
}

--- The command line after the subcommand: `--name value` or `--name=value` options, flags and positionals.
type Options = {
    named: { [string]: string },
    extras: { string },
    flags: { [string]: true },
    positional: { string },
}

--- A worker process: the bash script's arguments and the file its results go to.
type Job = {
    args: { string },
    result_path: string,
}

const SOURCE_EXTENSIONS = {
    lua = true,
    luau = true,
    luaw = true,
    luwu = true,
}

--- The directories `gather` takes from a worktree, relative to its root.
const WORKTREE_SOURCES = { "tests/conformance", "bench" }

--- Options that take a value. Anything else starting with `--` is a flag.
const VALUED_OPTIONS = {
    branch = true,
    worktree = true,
    compiler = true,
    against = true,
    commit = true,
    extra = true,
    jobs = true,
    ["max-dumps"] = true,
}

const FLAGGED_OPTIONS = {
    force = true,
}

--[=[
    Compiles one file in every config given after the fixed arguments, `runs` times each, and writes one line per
    compile: config, run, exit code, sha256 of stdout and sha256 of stderr, separated by tabs.

    Arguments: compiler, result file, source file, runs, then one `name=flag flag ...` per config.
]=]
const COMPILE_WORKER = [====[
compiler=$1
result=$2
file=$3
runs=$4
shift 4
scratch="$result.d"
mkdir -p "$scratch"
for spec in "$@"; do
    name=${spec%%=*}
    flags=${spec#*=}
    for ((run = 1; run <= runs; run++)); do
        "$compiler" --binary $flags "$file" >"$scratch/out" 2>"$scratch/err" </dev/null
        code=$?
        out_sha=$(sha256sum <"$scratch/out")
        err_sha=$(sha256sum <"$scratch/err")
        printf '%s\t%d\t%d\t%s\t%s\n' "$name" "$run" "$code" "${out_sha%% *}" "${err_sha%% *}"
    done
done >"$result"
rm -rf "$scratch"
]====]

--[=[
    Writes text dumps of one file in one config from the baseline and the new compiler, and a `diff -u` of them.

    Arguments: baseline compiler, new compiler, source file, report folder, then the config's flags.
]=]
const DUMP_WORKER = [====[
old=$1
new=$2
file=$3
folder=$4
shift 4
mkdir -p "$folder"
"$old" --text --pretty --dump-constants "$@" "$file" >"$folder/old.txt" 2>&1 </dev/null
echo "exit $?" >>"$folder/old.txt"
"$new" --text --pretty --dump-constants "$@" "$file" >"$folder/new.txt" 2>&1 </dev/null
echo "exit $?" >>"$folder/new.txt"
diff -u --label old --label new "$folder/old.txt" "$folder/new.txt" >"$folder/diff"
"$old" --binary "$@" "$file" 2>"$folder/old.stderr" >/dev/null </dev/null
"$new" --binary "$@" "$file" 2>"$folder/new.stderr" >/dev/null </dev/null
true
]====]

--- Every config, in the order results are written.
const CONFIGS: { Config } = (function(): { Config }
    const bases: { Config } = {
        { name = "O0-t0", flags = { "-O0", "-t0" } },
        { name = "O0-t1", flags = { "-O0", "-t1" } },
        { name = "O1-t0", flags = { "-O1", "-t0" } },
        { name = "O1-t1", flags = { "-O1", "-t1" } },
        { name = "O2-t0", flags = { "-O2", "-t0" } },
        { name = "O2-t1", flags = { "-O2", "-t1" } },
        { name = "O2-g2", flags = { "-O2", "-g2" } },
    }

    const configs: { Config } = {}
    for _, base in bases do
        table.insert(configs, base)
    end
    for _, base in bases do
        const flags = table.clone(base.flags)
        table.insert(flags, "--fflags=true")
        table.insert(configs, {
            name = `{base.name}+fflags`,
            flags = flags,
        })
    end
    return configs
end)()

const CONFIGS_BY_NAME: { [string]: Config } = {}
for _, config in CONFIGS do
    CONFIGS_BY_NAME[config.name] = config
end

const function fail(message: string): never
    output.ewriteln(`bytecode-snapshot: {message}`)
    return process.exit(1)
end

--- Seconds since the epoch with millisecond precision, for timing a run.
const function now_seconds(): number
    const moment = datetime.now()
    return moment.unix_timestamp + moment.millisecond / 1000
end

const function snapshot_root(): string
    const home = vars.get("HOME")
    if not home then
        return fail("HOME isn't set")
    end
    return fs.path.join(home, ".cache", "luwu-bcsnap")
end

const function branch_dir(branch: string): string
    return fs.path.join(snapshot_root(), branch)
end

const function split_lines(text: string): { string }
    const lines = string.split(text, "\n")
    if lines[#lines] == "" then
        table.remove(lines)
    end
    return lines
end

const function parse_options(argv: { string }, first: number): Options
    const options: Options = {
        named = {},
        extras = {},
        flags = {},
        positional = {},
    }

    local index = first
    while index <= #argv do
        const word = argv[index]
        index += 1

        const name, inline_value = string.match(word, "^%-%-([%w_%-]+)=(.*)$")
        const option = name or string.match(word, "^%-%-([%w_%-]+)$")
        if not option then
            table.insert(options.positional, word)
            continue
        end

        if FLAGGED_OPTIONS[option] then
            options.flags[option] = true
            continue
        end

        const known = VALUED_OPTIONS[option]
        if not known then
            return fail(`unknown option --{option}`)
        end

        local value = inline_value
        if not value then
            value = argv[index]
            index += 1
        end
        if not value then
            return fail(`--{option} needs a value`)
        end

        if option == "extra" then
            table.insert(options.extras, value)
        else
            options.named[option] = value
        end
    end
    return options
end

const function require_option(options: Options, name: string): string
    const value = options.named[name]
    if not value then
        return fail(`missing --{name}`)
    end
    return value
end

--- The short commit `HEAD` points at in the repository containing `dir`, or nil outside one.
const function head_commit(dir: string): string?
    const result = process.run({
        program = "git",
        args = { "-C", dir, "rev-parse", "--short=12", "HEAD" },
    })
    if not result.ok then
        return nil
    end
    return result:unwrap()
end

--- Whether the repository containing `dir` has uncommitted changes to tracked files.
const function is_dirty(dir: string): boolean
    const result = process.run({
        program = "git",
        args = { "-C", dir, "status", "--porcelain", "--untracked-files=no" },
    })
    return result.ok and result:unwrap() ~= ""
end

--- The commit a snapshot is named after: `--commit`, else `HEAD` of the repository holding `dir`.
const function resolve_commit(options: Options, dir: string): string
    const given = options.named.commit
    if given then
        return given
    end

    const commit = head_commit(dir)
    if not commit then
        return fail(`{dir} isn't in a git repository; pass --commit`)
    end

    if is_dirty(dir) then
        output.ewriteln(`warning: {dir} has uncommitted changes, which the snapshot for {commit} includes`)
    end
    return commit
end

--- The snapshot directory of `branch` whose commit starts with `prefix`.
const function find_snapshot(branch: string, prefix: string): string
    const root = branch_dir(branch)
    if not fs.path.exists(root) then
        return fail(`no snapshots for branch {branch} in {root}`)
    end

    const matches: { string } = {}
    for _, path in fs.listdir(root) do
        const name = fs.path.child(path)
        const is_match =
            name ~= nil
            and fs.is(path) == "Directory"
            and string.sub(name, 1, #prefix) == prefix
        if is_match then
            table.insert(matches, path)
        end
    end

    if #matches == 0 then
        return fail(`no snapshot of {branch} matches {prefix}`)
    end
    if #matches > 1 then
        return fail(`{prefix} matches {#matches} snapshots of {branch}; give more of the commit`)
    end
    return matches[1]
end

--- The canonical absolute form of an existing path, which is the form `fs.listdir` gives back.
const function absolute(path: string): string
    if not fs.path.exists(path) then
        return fail(`{path} doesn't exist`)
    end
    return fs.path.canonicalize(path)
end

--- Runs `jobs` through bash with `script`, `width` at a time, and fails when a worker exits with an error.
const function run_pool(script: string, jobs: { Job }, width: number)
    type Running = {
        child: process.ChildProcess,
        job: Job,
    }

    local next_job = 1
    local running: { Running } = {}
    while next_job <= #jobs or #running > 0 do
        while next_job <= #jobs and #running < width do
            const job = jobs[next_job]
            next_job += 1

            const args = { "-c", script, "bytecode-snapshot-worker" }
            table.move(job.args, 1, #job.args, #args + 1, args)
            const child = process.spawn({
                program = "bash",
                args = args,
            })
            table.insert(running, {
                child = child,
                job = job,
            })
        end

        time.wait(0.005)

        const still_running: { Running } = {}
        for _, entry in running do
            if entry.child:alive() then
                table.insert(still_running, entry)
                continue
            end

            const status = entry.child:status()
            const succeeded = status ~= nil and status.ok
            if not succeeded then
                fail(`worker for {entry.job.result_path} failed: {table.concat(entry.job.args, " ")}`)
            end
        end
        running = still_running
    end
end

const function pool_width(options: Options): number
    const given = options.named.jobs
    if given then
        const width = tonumber(given)
        if not width or width < 1 then
            return fail("--jobs needs a positive number")
        end
        return width
    end
    return math.min(thread.parallelism(), 16)
end

--- The `name=flags` arguments `COMPILE_WORKER` takes for every config.
const function config_specs(): { string }
    const specs: { string } = {}
    for _, config in CONFIGS do
        table.insert(specs, `{config.name}={table.concat(config.flags, " ")}`)
    end
    return specs
end

--- Outcomes read back from a `COMPILE_WORKER` result file: config name, then run number.
type FileOutcomes = { [string]: { [number]: Outcome } }

const function read_worker_results(path: string): FileOutcomes
    const outcomes: FileOutcomes = {}
    for _, line in split_lines(fs.readfile(path)) do
        const fields = string.split(line, "\t")
        const config, run, exit = fields[1], tonumber(fields[2]), tonumber(fields[3])
        if not run or not exit then
            return fail(`malformed worker result in {path}: {line}`)
        end

        const runs = outcomes[config] or {}
        outcomes[config] = runs
        runs[run] = {
            exit = exit,
            stdout_sha = fields[4],
            stderr_sha = fields[5],
        }
    end
    return outcomes
end

--- Compiles every corpus file in every config `runs` times with `compiler`, returning outcomes by file.
const function compile_corpus(
    compiler: string,
    snapshot: string,
    files: { string },
    runs: number,
    width: number
): { [string]: FileOutcomes }
    const work = fs.path.join(snapshot, `work-{datetime.now():format("%Y%m%d-%H%M%S")}`)
    fs.dir.ensure(work, true)

    const specs = config_specs()
    const jobs: { Job } = {}
    for index, file in files do
        const result_path = fs.path.join(work, `{index}.tsv`)
        const args = { compiler, result_path, fs.path.join(snapshot, "corpus", file), tostring(runs) }
        table.move(specs, 1, #specs, #args + 1, args)
        table.insert(jobs, {
            args = args,
            result_path = result_path,
        })
    end

    run_pool(COMPILE_WORKER, jobs, width)

    const by_file: { [string]: FileOutcomes } = {}
    for index, file in files do
        by_file[file] = read_worker_results(jobs[index].result_path)
    end
    fs.removetree(work)
    return by_file
end

const function read_file_list(snapshot: string): { string }
    const path = fs.path.join(snapshot, "files.txt")
    const text = fs.file.try_read(path)
    if not text then
        return fail(`{path} is missing; run gather first`)
    end
    return split_lines(text)
end

--- Adds every source file under `root` to `files`, copying it into `corpus` under `label`.
const function gather_dir(root: string, label: string, corpus: string, files: { string })
    if fs.is(root) ~= "Directory" then
        output.ewriteln(`warning: {root} isn't a directory, skipping it`)
        return
    end

    const prefix_length = #root + 2
    const found = fs.listdir(root, true, function(path: string): boolean
        const extension = string.match(path, "%.(%w+)$")
        return extension ~= nil and SOURCE_EXTENSIONS[extension] == true and fs.is(path) == "File"
    end)
    table.sort(found)

    for _, path in found do
        const relative = fs.path.join(label, string.sub(path, prefix_length))
        const destination = fs.path.join(corpus, relative)
        const parent = fs.path.parent(destination)
        if parent then
            fs.dir.ensure(parent, true)
        end
        fs.copy(path, destination)
        table.insert(files, relative)
    end
end

const function gather(options: Options): ()
    const branch = require_option(options, "branch")
    const worktree = absolute(require_option(options, "worktree"))
    const commit = resolve_commit(options, worktree)
    const snapshot = fs.path.join(branch_dir(branch), commit)

    const recorded = fs.path.exists(fs.path.join(snapshot, "results.tsv"))
    if recorded and not options.flags.force then
        fail(`{snapshot} already has a recorded baseline; pass --force to gather again`)
    end

    const corpus = fs.path.join(snapshot, "corpus")
    fs.dir.try_remove(corpus)
    fs.dir.ensure(corpus, true)

    const files: { string } = {}
    for _, source in WORKTREE_SOURCES do
        gather_dir(fs.path.join(worktree, source), source, corpus, files)
    end

    const used_labels: { [string]: true } = {}
    for _, extra in options.extras do
        const root = absolute(extra)
        local label = `extra/{fs.path.child(root) or "root"}`
        local suffix = 2
        while used_labels[label] do
            label = `extra/{fs.path.child(root) or "root"}-{suffix}`
            suffix += 1
        end
        used_labels[label] = true
        gather_dir(root, label, corpus, files)
    end

    fs.writefile(fs.path.join(snapshot, "files.txt"), table.concat(files, "\n") .. "\n")

    const sources = { `worktree {worktree}` }
    for _, extra in options.extras do
        table.insert(sources, `extra {absolute(extra)}`)
    end
    fs.writefile(fs.path.join(snapshot, "sources.txt"), table.concat(sources, "\n") .. "\n")

    print(`gathered {#files} files into {corpus}`)
end

const function record(options: Options): ()
    const branch = require_option(options, "branch")
    const compiler = absolute(require_option(options, "compiler"))
    const compiler_dir = fs.path.parent(compiler) or "."
    const commit = resolve_commit(options, compiler_dir)
    const snapshot = fs.path.join(branch_dir(branch), commit)
    const files = read_file_list(snapshot)

    const results_path = fs.path.join(snapshot, "results.tsv")
    if fs.path.exists(results_path) and not options.flags.force then
        fail(`{results_path} exists; pass --force to record again`)
    end

    -- Compile with the copy, so a rebuild of the original while this runs doesn't mix two compilers.
    const compiler_copy = fs.path.join(snapshot, "compiler", "luwu-compile")
    fs.dir.ensure(fs.path.join(snapshot, "compiler"), true)
    fs.file.try_remove(compiler_copy)
    fs.copy(compiler, compiler_copy)

    const started = now_seconds()
    const by_file = compile_corpus(compiler_copy, snapshot, files, 2, pool_width(options))
    const elapsed = now_seconds() - started

    const lines: { string } = {}
    const nondeterministic: { string } = {}
    local failures = 0
    for _, file in files do
        const outcomes = by_file[file]
        for _, config in CONFIGS do
            const runs = outcomes[config.name]
            const first, second = runs and runs[1], runs and runs[2]
            if not first or not second then
                fail(`missing results for {file} in {config.name}`)
            end

            const deterministic =
                first.exit == second.exit
                and first.stdout_sha == second.stdout_sha
                and first.stderr_sha == second.stderr_sha
            if not deterministic then
                table.insert(nondeterministic, `{file} {config.name}`)
            end
            if first.exit ~= 0 then
                failures += 1
            end

            table.insert(lines, table.concat({
                file,
                config.name,
                tostring(first.exit),
                first.stdout_sha,
                first.stderr_sha,
                if deterministic then "deterministic" else "nondeterministic",
            }, "\t"))
        end
    end
    fs.writefile(results_path, table.concat(lines, "\n") .. "\n")

    const meta = {
        `compiler {compiler}`,
        `commit {commit}`,
        `recorded {datetime.now():format("%Y-%m-%d %H:%M:%S")}`,
        `files {#files}`,
        `configs {#CONFIGS}`,
    }
    fs.writefile(fs.path.join(snapshot, "meta.txt"), table.concat(meta, "\n") .. "\n")

    const compiles = #files * #CONFIGS * 2
    print(`recorded {#files} files x {#CONFIGS} configs ({compiles} compiles) in {string.format("%.1f", elapsed)}s`)
    print(`{failures} file and config pairs fail to compile; they must keep failing the same way`)
    if #nondeterministic == 0 then
        print("no nondeterministic output")
    else
        print(`{#nondeterministic} nondeterministic file and config pairs, compared by exit code only:`)
        for _, entry in nondeterministic do
            print(`    {entry}`)
        end
    end
    print(`snapshot: {snapshot}`)
end

const function read_baseline(snapshot: string): { BaselineRow }
    const path = fs.path.join(snapshot, "results.tsv")
    const text = fs.file.try_read(path)
    if not text then
        return fail(`{path} is missing; run record first`)
    end

    const rows: { BaselineRow } = {}
    for _, line in split_lines(text) do
        const fields = string.split(line, "\t")
        const exit = tonumber(fields[3])
        if not exit or #fields ~= 6 then
            return fail(`malformed line in {path}: {line}`)
        end

        table.insert(rows, {
            file = fields[1],
            config = fields[2],
            outcome = {
                exit = exit,
                stdout_sha = fields[4],
                stderr_sha = fields[5],
            },
            deterministic = fields[6] == "deterministic",
        })
    end
    return rows
end

--- Acceptances keyed by file, then by config name or `*`.
type AcceptanceIndex = { [string]: { [string]: Acceptance } }

const function accepted_path(branch: string): string
    return fs.path.join(branch_dir(branch), "accepted.luwon")
end

const function read_acceptances(branch: string): AcceptanceIndex
    const path = accepted_path(branch)
    const index: AcceptanceIndex = {}
    const text = fs.file.try_read(path)
    if not text then
        return index
    end

    const value = luau.eval(text, { name = path })
    if typeof(value) ~= "table" then
        return fail(`{path} doesn't return a table: {tostring(value)}`)
    end

    for _, entry in value :: { unknown } do
        if typeof(entry) ~= "table" then
            return fail(`{path} has an entry that isn't a table`)
        end

        const fields = entry :: { [string]: unknown }
        const file, config, reason = fields.file, fields.config, fields.reason
        if typeof(file) ~= "string" or typeof(config) ~= "string" or typeof(reason) ~= "string" then
            return fail(`{path} has an entry without a string file, config and reason`)
        end

        const acceptance: Acceptance = {
            file = file,
            config = config,
            reason = reason,
        }
        const by_config = index[acceptance.file] or {}
        index[acceptance.file] = by_config
        by_config[acceptance.config] = acceptance
    end
    return index
end

const function find_acceptance(index: AcceptanceIndex, file: string, config: string): Acceptance?
    const by_config = index[file]
    if not by_config then
        return nil
    end
    return by_config[config] or by_config["*"]
end

--- What differs between a baseline outcome and a new one, for the summary.
const function describe_difference(mismatch: Mismatch): string
    const old = mismatch.row.outcome
    const new = mismatch.new
    if not new then
        return "no result from the new compiler"
    end

    const parts: { string } = {}
    if old.exit ~= new.exit then
        table.insert(parts, `exit {old.exit} -> {new.exit}`)
    end
    if mismatch.row.deterministic and old.stdout_sha ~= new.stdout_sha then
        table.insert(parts, "bytecode")
    end
    if mismatch.row.deterministic and old.stderr_sha ~= new.stderr_sha then
        table.insert(parts, "stderr")
    end
    return table.concat(parts, ", ")
end

const function matches_baseline(row: BaselineRow, new: Outcome): boolean
    if row.outcome.exit ~= new.exit then
        return false
    end
    if not row.deterministic then
        return true
    end
    return row.outcome.stdout_sha == new.stdout_sha and row.outcome.stderr_sha == new.stderr_sha
end

--[=[
    The mismatches that get dumps, at most `limit` of them. Each mismatched file's first config comes first, so a
    capped report still shows every file it can.
]=]
const function pick_dumps(mismatches: { Mismatch }, limit: number): { [Mismatch]: true }
    const picked: { [Mismatch]: true } = {}
    local count = 0
    const seen_files: { [string]: true } = {}
    for _, mismatch in mismatches do
        if count < limit and not seen_files[mismatch.row.file] then
            seen_files[mismatch.row.file] = true
            picked[mismatch] = true
            count += 1
        end
    end
    for _, mismatch in mismatches do
        if count < limit and not picked[mismatch] then
            picked[mismatch] = true
            count += 1
        end
    end
    return picked
end

--[=[
    Writes dumps and diffs for up to `limit` of `mismatches` into `report`, then `summary.tsv` listing every mismatch:
    file, config, what differed and the folder with its dumps (empty past the limit).
]=]
const function write_report(
    report: string,
    snapshot: string,
    old_compiler: string,
    new_compiler: string,
    mismatches: { Mismatch },
    limit: number,
    width: number
)
    fs.dir.ensure(report, true)
    const picked = pick_dumps(mismatches, limit)

    const jobs: { Job } = {}
    const summary: { string } = {}
    for _, mismatch in mismatches do
        const row = mismatch.row
        local folder = ""
        if picked[mismatch] then
            const slug = string.gsub(row.file, "/", "__")
            folder = fs.path.join(report, slug, row.config)

            const flags = CONFIGS_BY_NAME[row.config].flags
            const args = { old_compiler, new_compiler, fs.path.join(snapshot, "corpus", row.file), folder }
            table.move(flags, 1, #flags, #args + 1, args)
            table.insert(jobs, {
                args = args,
                result_path = folder,
            })
        end
        table.insert(summary, `{row.file}\t{row.config}\t{describe_difference(mismatch)}\t{folder}`)
    end

    run_pool(DUMP_WORKER, jobs, width)
    fs.writefile(fs.path.join(report, "summary.tsv"), table.concat(summary, "\n") .. "\n")
end

--- The configs a file mismatched in, or "every config".
const function describe_configs(configs: { string }): string
    if #configs == #CONFIGS then
        return "every config"
    end
    return table.concat(configs, " ")
end

const function compare(options: Options): ()
    const branch = require_option(options, "branch")
    const snapshot = find_snapshot(branch, require_option(options, "against"))
    const new_compiler = absolute(require_option(options, "compiler"))
    const old_compiler = fs.path.join(snapshot, "compiler", "luwu-compile")
    const width = pool_width(options)

    const dump_limit = tonumber(options.named["max-dumps"] or "100")
    if not dump_limit or dump_limit < 0 then
        fail("--max-dumps needs a number")
    end

    const rows = read_baseline(snapshot)
    const files = read_file_list(snapshot)
    const acceptances = read_acceptances(branch)

    const started = now_seconds()
    const by_file = compile_corpus(new_compiler, snapshot, files, 1, width)
    const elapsed = now_seconds() - started

    const unaccepted: { Mismatch } = {}
    const accepted: { Mismatch } = {}
    const nondeterministic_files: { [string]: true } = {}
    for _, row in rows do
        if not row.deterministic then
            nondeterministic_files[row.file] = true
        end

        const runs = by_file[row.file] and by_file[row.file][row.config]
        const new = runs and runs[1]
        if new and matches_baseline(row, new) then
            continue
        end

        const acceptance = find_acceptance(acceptances, row.file, row.config)
        const mismatch: Mismatch = {
            row = row,
            new = new,
            accepted = acceptance,
        }
        table.insert(if acceptance then accepted else unaccepted, mismatch)
    end

    print(`compared {#rows} file and config pairs against {snapshot} in {string.format("%.1f", elapsed)}s`)

    const nondeterministic_list: { string } = {}
    for file in nondeterministic_files do
        table.insert(nondeterministic_list, file)
    end
    table.sort(nondeterministic_list)
    if #nondeterministic_list > 0 then
        print(`{#nondeterministic_list} files have nondeterministic output and were compared by exit code only:`)
        for _, file in nondeterministic_list do
            print(`    {file}`)
        end
    end

    if #accepted > 0 then
        print(`{#accepted} accepted mismatches:`)
        for _, mismatch in accepted do
            const acceptance = mismatch.accepted :: Acceptance
            print(`    {mismatch.row.file} {mismatch.row.config}: {acceptance.reason}`)
        end
    end

    if #unaccepted == 0 then
        print("no unaccepted mismatches")
        return
    end

    const report = fs.path.join(snapshot, `compare-{datetime.now():format("%Y%m%d-%H%M%S")}`)
    write_report(report, snapshot, old_compiler, new_compiler, unaccepted, dump_limit, width)

    const by_file_count: { [string]: { string } } = {}
    const mismatched_files: { string } = {}
    for _, mismatch in unaccepted do
        const configs = by_file_count[mismatch.row.file]
        if configs then
            table.insert(configs, mismatch.row.config)
            continue
        end
        by_file_count[mismatch.row.file] = { mismatch.row.config }
        table.insert(mismatched_files, mismatch.row.file)
    end

    const listed = math.min(#mismatched_files, 40)
    print(`{#unaccepted} unaccepted mismatches in {#mismatched_files} files:`)
    for index = 1, listed do
        const file = mismatched_files[index]
        print(`    {file}: {describe_configs(by_file_count[file])}`)
    end
    if listed < #mismatched_files then
        print(`    and {#mismatched_files - listed} more files (see summary.tsv)`)
    end

    const dumped = math.min(#unaccepted, dump_limit)
    print(`report: {report}`)
    print(`    summary.tsv lists every mismatch; {dumped} have dumps in <file>/<config>/ (diff, old.txt, new.txt, *.stderr)`)
    process.exit(1)
end

--- Inserts an entry before the closing brace of `accepted.luwon`, keeping everything else in the file as written.
const function accept(options: Options): ()
    const branch, file, config, reason = table.unpack(options.positional, 1, 4)
    const complete = branch ~= nil and file ~= nil and config ~= nil and reason ~= nil
    if not complete then
        fail('usage: accept <branch> <file> <config> "<reason>"')
    end

    const known_config = config == "*" or CONFIGS_BY_NAME[config] ~= nil
    if not known_config then
        const names: { string } = {}
        for _, known in CONFIGS do
            table.insert(names, known.name)
        end
        fail(`unknown config {config}; use * or one of {table.concat(names, ", ")}`)
    end

    const path = accepted_path(branch)
    fs.dir.ensure(branch_dir(branch), true)
    const text = fs.file.try_read(path) or "return {\n}\n"

    const close = string.find(text, "}%s*$")
    if not close then
        fail(`{path} doesn't end with the closing brace of its table`)
    end

    const entry = table.concat({
        "    {",
        `        file = {string.format("%q", file)},`,
        `        config = {string.format("%q", config)},`,
        `        reason = {string.format("%q", reason)},`,
        `        accepted = {string.format("%q", datetime.now():format("%Y-%m-%d"))},`,
        "    },",
        "",
    }, "\n")
    fs.writefile(path, string.sub(text, 1, close - 1) .. entry .. string.sub(text, close))
    print(`accepted {file} {config} in {path}`)
end

const COMMANDS: { [string]: (Options) -> () } = {
    gather = gather,
    record = record,
    compare = compare,
    accept = accept,
}

const argv = env.args
const command = COMMANDS[argv[1] or ""]
if not command then
    fail("usage: bytecode-snapshot.luau <gather | record | compare | accept> ...; see the comment at the top of the script")
end
command(parse_options(argv, 2))
