# Try and Catch

> **WIP: agent-written draft.** While the Luwu community grows, `integration` temporarily accepts agent-written RFCs as specifications for
> experimental features ([AI policy](https://luwu.org/development/ai-policy.html)). This RFC must be redesigned and rewritten primarily by humans
> before it's accepted.

Status: Implemented (Flagged)

FFlags:

- DebugLuwuTryExpressions (`try`, error hints, and the globals `Ok`, `Err`, and `Error`)
- LuwuClasses, LuwuNonePrimitive (the classes behind those globals)
- LuwuTraits, LuwuGenericNominals, LuwuDeclareStatements, DebugLuwuNestedDeclarations (the types of `Result`, `Error`, and its variants)

Interactions with other features:

- DebugLuwuMatchExpressions (`catch` arms, `case` arms, and `try const`)
- LuwuDestructuring (patterns that bind parts of an error, and `try const .{ a, b } = e`)
- LuwuDoExpr (protecting several statements with `try do`)
- DebugLuwuOkOperators (testing whether `e` succeeded with `(try e)?`)

## Summary

Use `try` to run an expression that might fail, and write a `catch` arm after it for each failure that the code can handle. The arms are pattern
matching: they have the syntax of `match` arms with a few differences.

```luwu
const config = try load_config(path)
    catch Error.NotFound then default_config()
    catch Error.PermissionDenied then return nil
```

If `load_config` succeeds, `config` is the value it returned. If it raises an error that no arm matches, `try` raises the error again for the caller.
Bugs always reach the caller: if `load_config` indexes `nil` because of a typo, no `catch` arm can hide it.

## Motivation

`pcall` catches everything. Code that only wants to handle a missing file also hides a typo three calls deeper, unless its author checks which error
it got and raises the rest again. Raising a string again with `error(err)` loses the original line and traceback.

`pcall` also needs a function to call, and the type checker can't tell which errors that function raises. We want handling one error to take less code
than handling all of them, and we want the type checker to know what was caught.

## Design

### Storing the outcome

`try` without arms turns a failure into a value that code can store, return, or pass on. It gives a `Result`, which is either an `Ok` or an `Err`:

```luwu
const loaded = try load_config(path)
if loaded is Ok(config) then
    apply(config)
elseif loaded is Err(err) then
    print(`using the old config: {err}`)
end
```

An `Err` has the raised value in `error`. It also says where the error was raised in `module`, `line`, and `traceback`.

- `try` protects the whole expression after it: `try a + b` is `try (a + b)`.
- `Ok` holds one value. When a call returns several, `try` takes the first.
- `try e` alone is a syntax error as a statement. Store the `Result` or add arms.

### Failures, bugs, and interrupts

We chose to have `try` and `catch` take failures only, because a `try` around a call would otherwise hide a typo inside it.

Every `Error` has a `blame` that says whose fault it is. An `Error` is an object of a class that implements the builtin trait `Error`, like the
builtin variant `Error.NotFound`. A *failure*, such as a missing file, can happen to correct code. A *misuse* or a *defect* is a bug: some code called
a function the wrong way or broke a rule that it should keep. An *interrupt* asks the program to stop, such as Ctrl+C.

| Blame | Raised when |
| --- | --- |
| Failure | Code raises an `Error.NotFound` or an `Error.TimedOut`, or any value that isn't an `Error`, such as a string |
| Misuse | We raise an `Error.InvalidType` with Misuse blame when code passes `nil` to `string.rep` |
| Defect | We raise an `Error.NotIndexable` with Defect blame when code indexes `nil`, and an `Error.AssertionFailed` when an `assert` fails |
| Interrupt | The REPL raises an `Error.Interrupt` with Interrupt blame when the user presses Ctrl+C |

The blame of an error and the way an arm is written decide whether the arm takes the error:

| Written as | Failure | Interrupt | Misuse or Defect |
| --- | --- | --- | --- |
| `try e` without arms | yes | no | no |
| An arm that doesn't name a class: `catch err then`, `catch err implements Error then`, `case other then` | yes | no | no |
| An arm that names the error's class: `catch Error.Interrupt then` | yes | yes | no |

We require an arm to name the class of an interrupt, because a loop that tries again after every failure would otherwise ignore Ctrl+C. Naming a class
doesn't make an arm take a bug. Only the pattern names a class: an arm with `when err is Error.Interrupt` doesn't, and neither does a pattern with
`not` or `implements`.

The code that raises an error can change the blame when the usual one doesn't fit. An `Error.InvalidValue` is a misuse by default, but text that a
player typed can be wrong without a mistake in the code. The part after `!` is the function's [error hint](#type-system).

```luwu
const function parse_volume(text: string): number ! Error.CannotBeParsed<string> | Error.InvalidValue<number>
    const volume = tonumber(text) or error(Error.CannotBeParsed(text))
    if volume > 100 then
        error(Error.InvalidValue("volume", "at most 100", volume):failure())
    end
    return volume
end
```

`:misuse()`, `:defect()`, and `:interrupt()` set the other three. All four methods change the error and return it.

### `catch` and `case` arms

Arms handle an error where it happens. They're `match` arms whose subject is the `Result` of the tried expression. A `catch` arm matches the error
that was raised, and a `case` arm matches the whole `Ok` or `Err`. We test the arms in order and run the first one that takes the outcome:

```luwu
const users = try fetch_users(url)
    case Ok(response) then response.users
    catch Error.TimedOut then {}
    case failed is Err then use_cached_users(url, failed.traceback)
```

`catch P` means the same as `case Err(P)`. Both take every pattern and `when` guard that a `match` arm takes, as described in
[Pattern Matching](pattern-matching.md):

```luwu
catch Error.NotFound then                       -- an error of this class
catch Error.NotFound(path) then                 -- the same, and binds its first positional field
catch err is Error.NotFound then                -- the same, and binds the whole error
catch Error.NotFound | Error.TimedOut then      -- either class
catch err is string then                        -- a raised string
catch err implements Error then                 -- any failure that is an `Error`
catch err when attempts < 3 then                -- any failure, while the guard holds
catch err then                                  -- any failure
```

- A binding can't reuse a name that's taken. If `NotFound` is already a local, `catch NotFound then` is a syntax error that suggests
  `catch is NotFound`.
- After an arm that takes every failure, another `catch` is a syntax error unless it names a class. That one can still take an interrupt.
- `match try e` is a syntax error, because the arms can follow `try e` directly. `match (try e)` matches the `Result` like any other value.
- An arm can leave with `return`, `break`, or `continue`.
- An error raised inside an arm leaves the `try`. The other arms don't see it.

### Differences from `match`

The arms of a `try` have the syntax of `match` arms with these differences:

| | `match` | `try` |
| --- | --- | --- |
| Arms | `case`, and `when` without a pattern | the same, and `catch` |
| No arm matches | an expression needs an arm that matches everything | an error is raised again, and a success is the value |
| `else` | allowed | not allowed after the arms |
| Errors that are bugs | a pattern matches any value | no arm takes a misuse or a defect |
| Naming the value | `match const x = e` names the subject for every arm | `try const x = e then` names the value of a success for the `then` part |
| Literal and table patterns | `case "closed" then` | the same after `case`, but `catch` needs `is`: `catch is "closed" then` |

In a condition, a loop header, or the `case` line of a `match` arm, a `when` right after the tried expression belongs to the code around the
`try`. Put parentheses around the `try` to make it an arm:

```luwu
if const loaded = try load_config(path) when is_ready then           -- a clause of the `if`
if const loaded = (try load_config(path) when is_offline then nil) then    -- an arm of the `try`
```

### When no arm takes the outcome

Code only has to mention the errors it handles, because we raise every other error again. Code around the `try` sees what it would have seen without
the `try`: the same value or message under `pcall`, and the same position under another `try`.

A success that no `case` arm matches is the value of the `try`. With only `catch` arms, a `try` expression gives the value of the tried expression.

We don't allow an `else` after the arms, because it would hide unexpected errors. Write `catch err then` for the failures that are left or
`case other then` to take a success too. In an expression, an `else` after the arms belongs to the `if` or `match` around the `try`:

```luwu
const text = if cached then try read_cache(key) catch Error.NotFound then "" else download(key)
```

### Running code only on success

Use `try const` to work with the value of a success without protecting that work:

```luwu
const config = try const loaded = load_config(path) then parse(loaded)
    catch Error.NotFound then default_config()
```

- Only the expression after `=` is protected. An error raised by `parse(loaded)` isn't caught here.
- `loaded` can be `nil` or `false`. Unlike `if const`, this form only tests whether the expression raised.
- The arms can't use `loaded`, which has no value when the expression raised.
- `try local` makes a binding that can be assigned. Either form can destructure the value, and both bind one value.
- At least one arm has to follow. An arm that matches `Ok` is a syntax error, because `then` handles the successes.

Add `when` clauses to test the value, and an `else` before the arms for a value that they turn down:

```luwu
const name = try const user = find_user(id) when user then user.name
    else "nobody"
    catch Error.TimedOut then "unknown"
```

- An expression with a `when` needs the `else`. A statement can leave it out.
- Without a `when`, an `else` is a syntax error.
- The arms don't catch an error raised in a `when` or in the `else`.

### Statements

A `try` that starts a statement has blocks in place of values and ends with `end`:

```luwu
try const loaded = load_config(path) then
    apply(loaded)
catch Error.NotFound then
    apply(default_config())
case failed is Err then
    warn(failed.line, failed.error)
end
```

Leave out the binding when a success needs no code:

```luwu
try save(document)
catch Error.PermissionDenied(path) then
    show_dialog(`You can't write to {path}.`)
end
```

The `then` block after `try const` is optional too. A statement needs at least one arm.

### Protecting several statements

`try` takes an expression and never a bare block of statements. Blocks like that tend to grow until nobody can tell which line the `catch` was written
for. Move the statements into a function and try the call. The function gets a name and an error hint that types the arms.

For a few statements that don't deserve a function, use a `do` expression:

```luwu
const total = try do
        const saved = load_gold(path)
        const bonus = load_gold(bonus_path)
        give saved + bonus
    catch Error.NotFound then 0
```

We require the `give` even when the block has no result. A `do` expression has no `end`, and the `catch` would be part of the block without the
`give`. The extra line also nudges people to write a function.

### Raising the error again from an arm

Call `:raise()` in an arm that has to do something before the error continues:

```luwu
try save_game(slot)
case failed is Err then
    log(`saving slot {slot} failed: {failed.error}`)
    failed:raise()
end
```

The error keeps the line and traceback of the place that first raised it. You can call `:raise()` on two kinds of values:

- **An `Err` from a `case` arm.** This works for every failure, including a raised string.
- **An `Error` from a `catch` arm**, as in `catch err is Error.NotFound then err:raise()`.

Use a `case` arm when the code might raise strings. A string has no `:raise()` method, and `error(text)` gives it a new line and traceback.

To raise a failure again as a bug, change its blame first. This program can't start without a file that it's installed with:

```luwu
const schema = try read_file("schema.json")
    catch err is Error.NotFound then error(err:defect())
```

`error(err)` keeps the original position of an `Error`, because the error remembers where it was first raised.

### Which `try` an arm belongs to

An arm belongs to the closest `try` before it:

```luwu
const value = try read_cache(key)
    catch Error.NotFound then try download(key)
    catch Error.TimedOut then nil           -- belongs to `try download(key)`
```

Put parentheses around the inner `try` to end it. The `MisleadingIndentation` lint reports a `try` inside a `match` arm that takes the `case` or
`when` arms written after it.

### Errors that can't be caught

A class can implement `Error.Uncatchable(why)` when continuing after its errors would be wrong. No arm takes such an error, whatever its blame is:

```luwu
class Corrupted(path: string)
    implements Error, Error.Uncatchable("Restore the save from a backup")
end
```

When an arm tests for the error and matches it, neither the `when` of the arm nor its body runs. We raise the error again and add `why` to its message
once. An arm that doesn't test the error, like `catch err then`, skips it without changing the message.

`Error.Unreachable` implements the trait. We raise it with Defect blame when code calls `unreachable(reason)`, and `:failure()` doesn't make it
catchable. `pcall` catches these errors like any other.

### Tracebacks

The traceback says why a `try` didn't stop an error. We add a note to the line of each `try` that the error passed:

```
config.luwu:2 function read_port
config.luwu:5 function start (try bypass: 'catch err' only catches failures; this is a defect)
```

| Case | Note |
| --- | --- |
| No arm takes a failure | `catch arms skip this failure` |
| A misuse passes, and no arm matches it | `try skips misuse bugs by default` |
| A defect passes, and no arm matches it | `try skips bugs by default; this is a defect` |
| An interrupt passes, and no arm matches it | `try skips interrupts by default` |
| An arm matches the error but doesn't take its blame | `try bypass: '<arm>' only catches failures; this is a <blame>` |
| An `Error.Unreachable` passes | `try bypass: code entered an unreachable state` |
| An arm tests for an uncatchable error | `catch reraise: attempt to catch an uncatchable error` |
| Code raises an error again after `pcall` caught it | `reraise: failure caught by pcall` |

The last note names the blame and the function that caught the error: `pcall`, `xpcall`, `coroutine.resume`, `debug.rescue`, or `rawpcall`. A raised
string can't store its first traceback. It gets no such note.

### Catching bugs

A test runner or a server has to continue when one task has a bug. Use `pcall` or `xpcall` there, because both catch every blame. `pcall` gives the
message of an error that the language raises, such as the one for indexing `nil`, as a string. A value that code raises with `error` comes back
unchanged.

Two experimental functions catch the same errors and always give the `Error` and its traceback. We expect to accept only one of these functions:

```luwu
const result = debug.rescue(run_task, task)            -- an `Ok` or an `Err`
const ok, err, traceback = rawpcall(run_task, task)    -- `true` and the results when it succeeds
```

Both are functions so that Luau modules can use them too.

### Type system

An error hint tells the type checker which failures a function is expected to raise. Write it after the return type and a `!`:

```luwu
type LoadError = Error.NotFound<string> | Error.PermissionDenied<string>

const function load_config(path: string): Config ! LoadError
    return parse(read_file(path))
end

const loaded = try load_config(path)    -- Result<Config, LoadError | unknown>

-- Config?
const config = try load_config(path)
    catch Error.NotFound then nil
```

Hints aren't checked exceptions. The `unknown` stays in the type because any function can raise something that its hint leaves out. End a hint with
`| never` to say that the function raises nothing else, or write `! never` for a function that never raises. An arm for an error that such a hint
rules out is a type error, like any pattern that no value can match.

We infer the hint of a function that has none from its `error` calls and from the calls it makes. Only failures are part of a hint. A `try` removes
the errors that its arms take:

```luwu
-- inferred: ! Error.PermissionDenied<string>
const function load_or_default(path: string): Config
    return try load_config(path)
        catch Error.NotFound then default_config()
end
```

An arm with a `when` removes nothing, because it can turn the error down.

The type of a `try` expression joins the type of the tried expression with the types of the arms. An arm that takes every `Ok` replaces the first
part. When the tried expression assigns a variable, the arms see the type from before the assignment joined with the type from after it. The error can
come on either side.

### Lints

| Lint | Reports |
| --- | --- |
| `BroadCatch` | `catch err then`, and asks for the errors that the code expects. It's quiet after `catch err implements Error then`. |
| `CatchNotExhaustive` | `catch err implements Error then` without a `catch err then`. The first arm doesn't take raised strings. |
| `CatchBug` | An arm for an error that is nearly always a bug, such as `catch Error.NotIndexable then` |
| `CatchUncatchable` | An arm for a class that implements `Error.Uncatchable` |
| `TryTruthiness` | `if try f() then`, which is always true. `if (try f())? then` tests whether the call succeeded. |
| `UncaughtErrors` | A call outside a `try` to a function that has an error hint. It's off by default. |

### Editor support

luwu-lsp colors `try` and `catch` as keywords only where the parser reads them as keywords.

- `BroadCatch` has a quick fix for each of up to four errors that the hint names. Another one adds `catch err implements Error then` above the arm.
- `CatchNotExhaustive` has quick fixes that add a `catch err then` arm or convert the `try` to a `pcall`.

## C API

Use these functions to raise an error from C that Luwu code can catch by its class:

```c
int lua_raise(lua_State* L);
void lua_pusherror(lua_State* L, lua_ErrorVariant variant, int nargs);
void lua_seterrorblame(lua_State* L, int idx, lua_ErrorBlame blame);
void lua_seterrorcontext(lua_State* L, int idx, lua_ErrorContext field);
```

- `lua_raise` raises the value on top of the stack. Return its result right away.
- `lua_pusherror` pops `nargs` constructor arguments and pushes an error of a builtin variant.
- `lua_seterrorblame` sets the blame of an error.
- `lua_seterrorcontext` pops a value into one field of the error's context, such as the name of the operation that failed.

```c
// Error.NotFound(path)
lua_pushstring(L, path);
lua_pusherror(L, LUA_ERROR_NOTFOUND, 1);
return lua_raise(L);
```

We raise an error when C code passes the wrong arguments:

- an `Error.InvalidValue` with Misuse blame when `nargs` is larger than the number of parameters of the variant's constructor
- an `Error.InvalidType` with Misuse blame when the value at `idx` isn't an `Error`, or isn't a builtin variant for `lua_seterrorcontext`
- an `Error.InvalidState` with Misuse blame when `lua_pusherror` runs before `luaopen_result`

`try` doesn't catch an error from `luaL_error`, because that function gives the error Defect blame. A string raised with `lua_error` or `lua_raise` is
a failure.

## Compatibility

`try` and `catch` are contextual keywords in Luwu files. In Luau files they are ordinary names, and existing code doesn't change.

- **`try`** starts an expression before a token that can't continue a use of a variable named `try`. In `try(x)`, `try "x"`, `try { x }`, `try.x`, and
  `try - x` it's a name. Use `try do give (x)` to protect an expression that starts with a parenthesis.
- **`catch`** starts an arm only after a tried expression or another arm, and only before a name, `local`, or a pattern keyword like `is`. You can
  still use a variable named `catch` in `catch(x)`, `catch "x"`, `catch.x`, and `catch = x`.

Line breaks never change how these parse. End the line with `;` to read a variable named `try` before a line that starts with a name:
`local x = try;`.

Upstream has a draft for the same keywords ([luau-lang/rfcs#275](https://github.com/luau-lang/rfcs/pull/275)). `try f() catch err then g()` parses in
both languages, but upstream's `catch` also takes bugs.

## Drawbacks

- An error that no arm takes goes past the `try`. People who expect `try` to stop every error have to learn to use `pcall`.
- An arm that names a class misses an error of that class when the code that raised it blamed it as a bug.
- `try (x)` calls a function named `try`.
- A nested `try` takes the arms after it, and only a lint tells the author.
- A misspelled name like `catch NotFuond then` binds the error and takes every failure.
- `case` and `catch` are two ways to match an `Err`.

## Alternatives

- **Upstream's `try` and `catch`.** Upstream's draft also protects a block of statements. Its `catch` takes every error as `unknown`. Code that
  handles one error has to test for it and remember to raise the rest again:

  ```luau
  try
      local text = read_file(path)
      profile = parse_profile(text)
  catch err then
      if typeof(err) == "table" and err.kind == "NotFound" then
          profile = new_profile()
      else
          error(err)
      end
  end
  ```

  This catches a typo like an expected failure, as the draft's Drawbacks section says. We chose arms that name errors because forgetting one raises
  the error instead of hiding it. We left out the block form because it encourages people to wrap large blocks of code. A function gives the protected
  code a name and a hint.
- **A `rescue` arm that takes bugs.** We chose a function instead. Catching everything should look unusual, and a Luau module can call a function.
- **Arms that take a bug when they name it.** An earlier design let `catch Error.AssertionFailed then` catch a failed `assert`. A test library can get
  the same object from `debug.rescue` or `rawpcall`.
- **Required arms for every error**, as `match` requires a last arm. People would write `else "default"` to satisfy the rule and hide errors.
- **An `else raise` arm** to raise the rest again. It would be one more thing to remember on every `try`.
- **A `raise` keyword** that raises the caught error again. `:raise()` already keeps the original line and traceback, and a method can't
  conflict with a variable named `raise`. The keyword would only help with a raised string that a `catch` arm binds. Raising an
  `Error` again doesn't change where it was first raised, but a string has no methods and nowhere to store that.
- **`finally`.** We don't add one. [`coroutine.finally`](../coroutine-finally.md) registers a callback that runs when a coroutine returns, raises an
  error, or is closed.

## Future work

- Turning a raised string into an `Error`, because code can't mark a string as a bug before raising it again.
- Raising an error again without a second C++ exception. When the next `try` is in the same function or in a caller that the same `luau_execute` call
  runs, the VM could jump there directly.
- Storing the frames of an error that no arm takes in one reusable struct instead of an `Err`. Keeping an `Err` copies the frames into it because the
  next raise overwrites the struct.
- Testing the arms before unwinding, like C# exception filters. A debugger could then stop where an unhandled error was raised.

## Prior art

- **Errors that no clause names continue:** Swift's `do`/`catch`, OCaml's `try ... with`, Erlang's `try ... of ... catch`, and Raku's `CATCH`.
- **Bugs kept apart from failures:** Midori's abandonment, Nim's `Defect`, Dart's `Error`, and Ruby's bare `rescue`.
- **A success part outside the protection:** Python's `try ... else` and Erlang's `of` section.
- **Raising again without losing the traceback:** Dart's `rethrow`, C#'s bare `throw`, and Python's bare `raise`. Dart has a lint that
  reports `throw e` for resetting the traceback.
- **Catching everything:** upstream's draft and JavaScript's `try` operator proposal. PEP 760 proposed banning Python's bare `except:` and was
  withdrawn.

## Implementation details

### Protected ranges

A `try` costs nothing until an error is raised. The compiler writes the tried expression inline, and each function stores a table of the instruction
ranges that are protected. When an error is raised, the VM searches the running functions for the innermost range and continues at its handler.

- `try` without arms is marked in the table as taking failures only. A bug passes it without being caught.
- With arms, the handler asks the VM whether an arm takes the error. When none does, the compiler's last arm calls `Err.raise`.
- `try` doesn't catch running out of memory. That error continues to the next `pcall`.
- An `Ok` that stays in the function is kept in registers and allocates nothing.

### Tracebacks on demand

Few handlers read the traceback. The `Err` stores the function and line of each frame, and the VM writes the text when something reads `traceback`.
The traceback includes every caller up to the `try` that handles the error. An error has at most 10 notes.

### Raising without a C++ exception

Most of the time of an `error` call that is caught goes to the C++ exception. An embedder can build Luwu with `LUA_USE_RAISE_BY_RETURN` to avoid it.
`lua_raise` then marks the thread as raising and returns to the VM like a yield does, and the library's `error` uses it. The option is off by default,
and the same C function works with either setting.

| `luwu -O2`, interpreted | C++ exception | `LUA_USE_RAISE_BY_RETURN` |
| --- | --- | --- |
| `pcall` of a function that succeeds | 52 ns | 51 ns |
| `pcall` of a function that calls `error(object)` | 1257 ns | 68 ns |
| the same under 10 calls | 1424 ns | 227 ns |
| `coroutine.wrap` of a function that raises | 2643 ns | 211 ns |

With the option on, `pcall` and a coroutine's resume catch the error without a throw. The C++ exception stays for four kinds of errors:

- errors from `luaL_error`, `luaL_checkinteger`, and the other C API functions that don't return
- errors inside VM instructions, such as indexing `nil`
- errors that have to cross a C function such as `table.sort`
- running out of memory
