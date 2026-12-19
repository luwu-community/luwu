# Fuzzing Luwu

`tests/fuzz` generates random programs that use every feature of the language, runs each one in every mode of the CLI,
and reports the programs that fail, reduced to the code that still fails. Run it with seal from the repository root:

```sh
seal tests/fuzz/run.luau --luwu build-assert/luwu --count 200
seal tests/fuzz/run.luau --features do_expressions,match --seed 4000 --count 50
seal tests/fuzz/run.luau --list
```

Use an assert-enabled build (`build-assert`): many bugs only show as a failed `LUAU_ASSERT`.
Run with `--seal` whenever a change can reach code seal or mluau runs. seal turns on a fast flag preset and flags that no
feature generator asks for, proper tail calls among them, and `--seal` gives every program the same ones (it reads them
from seal's `src/main.rs` and needs a CLI with `--fflag-preset`). Without it, a bug that only two features together show
can pass every run: in V138, a `do` expression's `return` inside a tail call's arguments dropped the function's last
`RETURN`, and only proper tail calls compiled the call as `TAILCALL`. The options are listed at
the top of `run.luau`. Failing programs and their reductions go to `fuzz_failures/` (`--out` changes it).

## What a program checks

A program is a prelude followed by cases, and each case checks itself. Most cases are **model cases**: a function body
whose value and side effects the generator worked out while it wrote the code. Every expression comes with a model, a
function in the generator that computes the value the code must give and records each `tick(n)` call it must make, in
order. The case compares both with what the code really did and prints `MISMATCH case <id>` when they differ.

Because every expression carries its model, generators nest each other's code freely: a `match` arm can hold a `do`
expression whose body loops over a table comprehension, and the case still knows the exact answer. Control flow that
leaves an expression is modeled too. The model of `give`, `break`, `continue` or `return` raises a signal, and the model
of the enclosing `do`, loop or function catches it, so early exits from deep inside expressions are checked exactly.

Some features are easier to check another way. A generator can also produce **standalone cases**, code that checks
itself however it likes. The `do` expression generator, for one, runs each case next to a plain-Luau translation of it
and compares the two.

Every program then runs in six modes: the interpreter and native code (`--codegen`, `--codegen-cold`) at `-O0`, `-O1`
and `-O2`. The interpreter at `-O0` is the reference. A mode fails when it crashes, times out, errors, reports a
mismatch, or prints anything other than the reference does, which catches miscompiles that the model can't see, such
as a different checksum.

## Values

Every value in a model case is an integer in [0, 9973), and arithmetic wraps with `% 9973`. No value overflows, loses
precision or prints differently through `tostring` in the program and in the generator. The prelude's helpers are the
same functions in both: `F` mixes three values and records `F`, `S` sums a table, `H` hashes a string (so `..` and
string interpolation are checked), `Y` yields the case's coroutine, `GC` allocates garbage, `D` recurses deep enough to
grow the stack, and `OBJ:add` is a method call.

## Reduction

The reducer keeps one failing case, deletes whole indented blocks of it, then lines in halving chunks, then replaces
parenthesized code with `1`, keeping every edit after which the program still fails the same way. A crash must keep its exit code. A mismatch only
some modes report must keep those modes' output different from the reference's, since the model's expected values stop
being right as soon as code changes. A mismatch every mode reports is a bug in the interpreter or in a generator: the
reducer only drops cases then, and the case needs reading by hand.

After a crash, look at the core dump first: `coredumpctl list --no-pager | tail`, then `coredumpctl debug <pid>`.

## Adding a feature generator

A feature's branch adds `tests/fuzz/features/<feature>.luau`, which returns a `Feature` (`core.luau` defines the type).
The driver finds every file in `features/`, so no other file changes, and a branch can ship its generator before the
driver lands: `integration` runs them all together.

A `Feature` has:

- `name`, and `fflags`: the flags the CLI needs on for the feature's code. `luwu = true` makes programs `.luwu` files.
- `prelude`: top-level code the feature's expressions use, such as class and trait declarations. Its names must not
  clash with the core prelude's (`tick`, `F`, `S`, `H`, `Y`, `GC`, `D`, `OBJ`, `run_case`, `check`).
- `expressions` and `statements`: producers `(gen, depth) -> Expr?` and `(gen, depth) -> Stmt?`. A producer returns
  `nil` when it doesn't fit where it's asked (a `break` outside a loop).
- `cases`: standalone case producers `(gen, id) -> string`.

Helper modules a generator requires go in `features/support/`, named after the feature, so the driver doesn't load
them as generators.

An `Expr` is `{ code, eval }`. `eval(env)` returns the value the code gives and appends to `env.trace` what it ticks,
in evaluation order. Build sub-expressions with `gen:expr(depth + 1)` and blocks with `gen:block(depth + 1, n)`, and
evaluate them in the order the code does. `gen.breakable` and `gen.giveable` say whether a `break` or a `give` can
leave the code being generated. `gen:scope()` and `gen:restore(saved)` save and restore them and the locals in scope
around code that changes them, and `gen:bind(name)` puts a new local in scope. `core.raise` and `core.catch` raise and
catch the model's signals.

Keep values in [0, 9973) and the code deterministic. A generator's prelude names start with the feature's name, so two
generators never clash.
