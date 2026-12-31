// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
// Luwu typewriter tests: typing syntax every Luwu build has. A feature adds its own cases next to its other tests.
#include "Typewriter.h"

#include "ClassesFixture.h"
#include "Fixture.h"

#include "doctest.h"

LUAU_FASTFLAG(LuauExportValueSyntax)
LUAU_FASTFLAG(LuauExportValueTypecheck)
LUAU_FASTFLAG(LuwuTableFunctionFields)

LUAU_FASTFLAG(DebugLuwuNegationTypes)

using namespace Luau;

namespace
{

// Code after the typed line. It uses nothing a typed line declares, so it stays clean whatever is typed above it.
const char* const kAfter = R"(
local unrelated = 1
print(unrelated + 1)
)";

// The same, declared with `const`: a value still being typed above it must not read the `const` as a global.
const char* const kAfterConst = R"(
const unrelated = 1
print(unrelated + 1)
)";

// Typed into a function body, above the rest of it: code at the same indentation that starts with names, calls,
// updates, blocks and a `return`, the way code below the cursor usually looks
const char* const kBodyBefore = R"(local function maybe(): number?
    return nil
end
local nums = {1, 2, 3}
local function body(s: string): number
    local total = 0
)";

const char* const kBodyAfter = R"(
    total += #s
    print(total)
    if total > 0 then
        total -= 1
    end
    for _, v in nums do
        total += v
    end
    local doubled = total * 2
    const halved = total // 2
    return doubled + halved
end
print(body("a"))
)";

} // namespace

TEST_SUITE_BEGIN("Typewriter");

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_tables_and_calls")
{
    const char* before = "local a, b = 1, 2\nlocal function wrap(t) return t end\n";
    checkTypewriting(*this, before, "local t = { a = a, b = { c = b } }", kAfter);
    checkTypewriting(*this, before, "local w = wrap({ a, b })", kAfter);
    checkTypewriting(*this, before, "print(string.format(\"%d\", a))", kAfter);
    checkTypewriting(*this, before, "local s = (\"abc\"):upper()", kAfter);
}

// Luwu: a function in a table or a call, typed before its `end`, stops at the closing bracket instead of taking it
TEST_CASE_FIXTURE(BuiltinsFixture, "typing_functions_in_tables_and_calls")
{
    ScopedFastFlag tableFunctionFields{FFlag::LuwuTableFunctionFields, true};

    const char* before = "local function wrap<T>(t: T, mt: {}): T return t end\n";
    checkTypewriting(
        *this,
        before,
        "local t = wrap({\n    join = function(s: string): string\n        if s == \"\" then\n            return s\n        end\n        return s\n    end,\n}, {})",
        kAfter
    );
    checkTypewriting(
        *this,
        before,
        "local t = wrap({\n    function join(s: string): string\n        if s == \"\" then\n            return s\n        end\n        return s\n    end,\n}, {})",
        kAfter
    );
    checkTypewriting(*this, before, "local w = wrap(function(s: string)\n    if s == \"\" then\n        print(s)\n    end\nend, {})", kAfter);
}

// Luwu: the DiscardedValues lint, on a call in an if-else branch
TEST_CASE_FIXTURE(BuiltinsFixture, "typing_a_call_in_an_if_else_branch")
{
    const char* before = "local a = 1\nlocal function two(): (number, number) return a, a end\n";
    checkTypewriting(*this, before, "local x = if a > 0 then two() else 0", kAfter);
}

// Luwu: the ExtraArguments lint, while a call's arguments are typed
TEST_CASE_FIXTURE(BuiltinsFixture, "typing_call_arguments")
{
    const char* before = "local a = 1\n"
                         "local function add(x: number, y: number): number return x + y end\n"
                         "local function show(items: number | { number }) print(items) end\n";
    checkTypewriting(*this, before, "local sum = add(a, a)", kAfter);
    checkTypewriting(*this, before, "show({ a, a })", kAfter);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_field_assignments_and_constants")
{
    const char* before = "local t = { x = 1 }\n";
    checkTypewriting(*this, before, "t.x = 2", kAfter);
    checkTypewriting(*this, before, "local n = t.x", kAfter);
    checkTypewriting(*this, before, "const n = t.x", kAfter);
    checkTypewriting(*this, before, "local function f()\n    t.x = 3\nend", kAfter);
    checkTypewriting(*this, before, "local n = t.x", kAfterConst);
    checkTypewriting(*this, before, "t.x = 2", kAfterConst);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_above_the_rest_of_a_function_body")
{
    for (const char* text : {
             "    local a = 1",
             "    const a = 1",
             "    local a = maybe() or 0",
             "    local a, b = 1, 2",
             "    local a: number = 1",
             "    print(s)",
             "    total = total + 1",
             "    if total > 1 then\n        print(total)\n    end",
             "    local a = if total > 1 then 1 else 2",
             "    for i = 1, 3 do\n        print(i)\n    end",
             "    local f = function(x: number): number\n        return x\n    end",
             "    local t = { a = 1, b = 2 }",
         })
    {
        INFO(text);
        checkTypewriting(*this, kBodyBefore, text, kBodyAfter);
    }
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_type_aliases")
{
    const char* before = "local a = 1\n";
    checkTypewriting(*this, before, "type Point = { x: number, y: number }", kAfter);
    checkTypewriting(*this, before, "export type Point = { x: number, y: number }", kAfter);
    checkTypewriting(*this, before, "type Pair<T> = { first: T, second: T }", kAfter);
    checkTypewriting(*this, before, "type Fn = (number, string) -> boolean", kAfter);
    checkTypewriting(*this, before, "type Thunk = () -> number", kAfter);
    checkTypewriting(*this, before, "local f: (number) -> string = tostring", kAfter);
    checkTypewriting(*this, before, "local n = a :: number", kAfter);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_blocks")
{
    const char* before = "local a = 1\n";
    checkTypewriting(*this, before, "local function f(x: number): number\n    return x + a\nend", kAfter);
    checkTypewriting(*this, before, "if a > 0 then\n    print(a)\nend", kAfter);
    checkTypewriting(*this, before, "for i = 1, a do\n    print(i)\nend", kAfter);
    checkTypewriting(*this, before, "local function f(t: { string })\n    if #t < a then\n        return nil\n    end\n    return t[a]\nend", kAfter);
    checkTypewriting(
        *this,
        before,
        "local function g(n: number)\n    if n == 1 then\n        return 1\n    elseif n == 2 then\n        return 2\n    elseif n == 3 then\n"
        "        return 3\n    end\n    return 4\nend",
        kAfter
    );
}

// Luwu: `export name = value`, which is `export const name = value`
TEST_CASE_FIXTURE(BuiltinsFixture, "typing_exports")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}, {FFlag::LuauExportValueTypecheck, true}};

    checkTypewriting(*this, "local a = 1\n", "export answer = a + 1", kAfter);

    // Luwu Export Values (rfcs/export-values.md): upstream's forms are one parse error each
    checkTypewriting(*this, "local a = 1\n", "export local answer = a + 1", kAfter);
    checkTypewriting(*this, "local a = 1\n", "export const answer = a + 1", kAfter);
    // A half-typed statement in the body reports its own error next to the one for 'local'
    checkTypewriting(*this, "", "export local function f()\n    print(1)\nend", kAfter, {"try removing 'local'"});
}

// Luwu Classes (rfcs/classes): declaring classes, and using them from the code below
TEST_CASE_FIXTURE(ClassesFixture, "typing_class_declarations")
{
    const char* before = "local a = 1\n";

    const char* pod = "class Point\n"
                      "    x: number\n"
                      "    y: number = 0\n"
                      "\n"
                      "    function length(self): number\n"
                      "        return self.x + self.y\n"
                      "    end\n"
                      "end";
    checkTypewriting(*this, before, pod, kAfter);

    const char* primaryConstructor = "class Cat(public name: string, private age: number)\n"
                                     "    public function greet(self): string\n"
                                     "        return self.name\n"
                                     "    end\n"
                                     "end";
    checkTypewriting(*this, before, primaryConstructor, kAfter);

    const char* spreadParameters = "class Dog(\n"
                                   "    name: string,\n"
                                   "    tricks: { string },\n"
                                   "    age: number\n"
                                   ")\n"
                                   "    id: number = 0\n"
                                   "end";
    checkTypewriting(*this, before, spreadParameters, kAfter);

    const char* constAndDefaults = "class Config\n"
                                   "    public const name: string = \"default\"\n"
                                   "    private retries: number = 3\n"
                                   "end";
    checkTypewriting(*this, before, constAndDefaults, kAfter);

    const char* strayLocal = "class Counter\n"
                             "    local count: number = 0\n"
                             "\n"
                             "    function next(self): number\n"
                             "        return self.count + 1\n"
                             "    end\n"
                             "end";
    checkTypewriting(*this, before, strayLocal, kAfter, {"Remove 'local'"});

    // Upstream Luau's `open` and `extends` report one error each, which stays up while the body is typed
    const char* extends = "class Foo extends Bar\n"
                          "    public x: string\n"
                          "    function fooer(self)\n"
                          "        print(\"x\")\n"
                          "    end\n"
                          "end";
    checkTypewriting(*this, before, extends, kAfter, {"can't extend"});
    checkTypewriting(*this, before, "open class Animal\n    public name: string\nend", kAfter, {"Remove 'open'"});
}

TEST_CASE_FIXTURE(ClassesFixture, "typing_class_uses")
{
    const char* before = R"(class Point
    x: number
    y: number

    function length(self): number
        return self.x + self.y
    end
end

class Cat(public name: string, public age: number) end

local value: unknown = nil
)";
    checkTypewriting(*this, before, "local p = Point { x = 1, y = 2 }", kAfter);
    checkTypewriting(*this, before, "local c = Cat(\"Taz\", 3)", kAfter);
    checkTypewriting(*this, before, "local n = Point { x = 1, y = 2 }:length()", kAfter);
    checkTypewriting(*this, before, "print(Cat(\"Taz\", 3).name)", kAfter);
    checkTypewriting(*this, before, "if class.isinstance(value, Cat) then\n    print(value.name)\nend", kAfter);
}

TEST_CASE_FIXTURE(Fixture, "typing_negation_types")
{
    ScopedFastFlag sff{FFlag::DebugLuwuNegationTypes, true};

    checkTypewriting(*this, "", "local x: ~string = 1\nreturn x", "");
    checkTypewriting(*this, "type Name = ", "~(string | nil) | ~\"a\"", "");
    checkTypewriting(*this, "local function f(x: ", "~nil & ~boolean", ")\n    return x\nend\n");
}

TEST_SUITE_END();
