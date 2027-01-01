// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details

#include "ClassesFixture.h"
#include "Typewriter.h"
#include "Fixture.h"
#include "Typewriter.h"

#include "Luau/BuiltinDefinitions.h"
#include "Luau/Error.h"
#include "Luau/StringUtils.h"
#include "ScopedFlags.h"
#include "Typewriter.h"
#include "doctest.h"

#include <algorithm>
#include <set>

using namespace Luau;

LUAU_FASTFLAG(DebugLuwuLuauClassCompat)
LUAU_FASTFLAG(LuauHigherOrderGenericInference)
LUAU_FASTFLAG(LuauSubtypingMissingPropertiesAsNil)
LUAU_FASTFLAG(DebugLuauForceOldSolver)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(DebugLuwuClassesInFunctions)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAG(LuwuTableComprehensions)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(LuwuDefaultArguments)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(LuauBidirectionalInferenceVariadics)
LUAU_FASTFLAG(LuauAllowGlobalDeclarationToBeCalledClass);
LUAU_FASTFLAG(LuauIntegerType2)
LUAU_FASTFLAG(LuauExportValueSyntax)
LUAU_FASTFLAG(LuauExportValueTypecheck)
LUAU_FASTFLAG(LuauRelaxConstraintOrderingForFunctionCheck)
LUAU_FASTFLAG(LuwuHelpfulSubtypingErrors)
LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(DebugLuwuNamelessFields)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTINT(LuauSolverConstraintLimit)
LUAU_FASTINT(LuauTarjanChildLimit)
LUAU_FASTFLAG(DebugLuwuUserDefinedRefinements)
LUAU_FASTFLAG(LuauCstAttr)
LUAU_FASTFLAG(DebugLuwuBuiltinClasses)
LUAU_FASTFLAG(DebugLuwuRuntimeTypesLibrary)
LUAU_FASTFLAG(DebugLuwuTryExpressions)
LUAU_FASTFLAG(DebugLuwuSerialization)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(DebugLuwuBundles)
LUAU_FASTFLAG(LuwuNonePrimitive)


TEST_SUITE_BEGIN("TypeInferClasses");

// Luwu Classes (rfcs/classes): upstream Luau's `open` and `extends` are parse errors, and the class is still checked
TEST_CASE_FIXTURE(ClassesFixture, "open_and_extends_are_only_parse_errors")
{
    CheckResult result = check(R"(
        open class Foo extends Bar
            public x: string
            public y: number
            function fooer(self)
                print(self.x)
            end
        end
        local foo = Foo { x = "a", y = 1 }
        foo:fooer()
        local n: number = foo.x
    )");

    // the two parse errors, then the mismatch on the last line, which shows the class was checked
    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK(get<SyntaxError>(result.errors[0]));
    CHECK(get<SyntaxError>(result.errors[1]));
    CHECK(get<TypeMismatch>(result.errors[2]));
    CHECK_EQ(result.errors[2].location.begin.line, 10);
}

TEST_CASE_FIXTURE(ClassesFixture, "Point_tostring")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    auto result = check(R"(
class Point
    x
    y
    function __tostring(self)
        return `Point(x={self.x}, y={self.y})`
    end
end

local p = Point { x = 1, y = 2 }
local _ = tostring(p)
    )");
    LUAU_REQUIRE_NO_ERRORS(result);
}


TEST_CASE_FIXTURE(ClassesFixture, "Point_eq_mm")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
class Point
    x
    y

    function __eq(self, other)
        return self.x == other.x and self.y == other.y
    end
    function zero()
        return Point { x = 0, y = 0 }
    end
end

local p1 = Point { x = 1, y = 2 }
local p2 = Point { x = 1, y = 2 }
local _ = p1 == p2
local _ = p1 ~= Point.zero()
)");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "Box_Point_no_eq")
{
    auto result = check(R"(
class Point
    public x
    public y
end


class Box
    public x
end

local p1 = Point { x = 1, y = 2 }
local p2 = Box { x = 1 }
local _ = p1 == p1
-- This one too
local _ = p1 ~= p2
local _ = Box == Box
-- This line should error...
local _ = Point ~= Box
)");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    auto e1 = get<CannotCompareUnrelatedTypes>(result.errors[0]);
    auto e2 = get<CannotCompareUnrelatedTypes>(result.errors[1]);
    REQUIRE(e1);
    REQUIRE(e2);

    CHECK(result.errors[0].location.begin.line == 15);
    CHECK(result.errors[1].location.begin.line == 18);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_mm")
{
    auto result = check(R"(
class Point
    function __add(self, other)
        return self
    end
end

local p = Point {}
p:__add()
)");
    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_structure")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
class Point
    x
    y

    function magnitude(self)
        return sqrt(self.x * self.x + self.y * self.y)
    end

    function zero()
        return Point { x = 0, y = 0 }
    end

    function __tostring(self)
        return `Point(x={self.x}, y={self.y})`
    end

end

local p = Point
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    auto t = requireType("p");
    auto et = get<ExternType>(t);
    REQUIRE(et);
    CHECK(et->parent == builtinTypes->classType);
    REQUIRE(et->metatable);

    CHECK(et->props().find("zero") != et->props().end());

    auto cobjmeta = get<TableType>(*et->metatable);
    REQUIRE(cobjmeta);
    auto& cobjMetaProps = cobjmeta->props;
    CHECK(cobjMetaProps.find("__call") != cobjmeta->props.end());
}

TEST_CASE_FIXTURE(ClassesFixture, "class_with_no_fields_can_be_constructed_with_no_arguments")
{
    auto result = check(R"(
class Empty
    function greet(self)
        return "hi"
    end
end

local e = Empty()
)");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_with_fields_still_requires_argument_table")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
class Person
    name
    age

    function greet(self)
        return self.name
    end
end

local p = Person()
)");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<CountMismatch>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_property_default_value_infers_type_from_default")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
class Cat
    name: string
    age = 0

    function __init(self, t: { name: string, age: number? })
        self.name = t.name
        self.age = t.age or self.age
    end
end

local cat = Cat { name = "Taz", age = 32 }
local a = cat.age
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("number", toString(requireType("a")));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_property_with_type_annotation_takes_priority_over_default_value_type")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // If the annotation were ignored in favor of inferring from the default value, `label`'s type
    // would be the narrower `string` (from `"unnamed"`) instead of the annotated `string?`.
    auto result = check(R"(
class Widget
    label: string? = "unnamed"

    function __init(self) end
end

local w = Widget()
local l = w.label
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("string?", toString(requireType("l")));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_property_default_value_incompatible_with_annotation_is_an_error")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
class Cat
    age: string = 4

    function __init(self) end
end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_default_value_expressions_are_typechecked")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    // field defaults and primary constructor parameter defaults are ordinary expressions, not just a
    // type to compare against an annotation
    auto result = check(R"(
--!strict
class Item(public name: string = make_name())
    private const id = next_id()
    public price: number = compute_price()

    public function describe(self) return self.id end
end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    const char* expectedNames[] = {"make_name", "next_id", "compute_price"};
    for (size_t i = 0; i < 3; ++i)
    {
        const UnknownSymbol* err = get<UnknownSymbol>(result.errors[i]);
        REQUIRE(err);
        CHECK_EQ(expectedNames[i], err->name);
    }
}

TEST_CASE_FIXTURE(ClassesFixture, "class_pod_constructor_argument_optional_when_all_properties_have_defaults")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
local last_id = 0
class Id
    const current = (function()
        local old = last_id
        last_id += 1
        return old
    end)()

    function __tostring(self)
        return `ID<{self.current}>`
    end
end

local a = Id()
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_pod_constructor_argument_still_required_when_any_property_lacks_a_default")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
class Mixed
    public a = 0
    public b: string

    public function greet(self)
        return self.b
    end
end

local m = Mixed()
)");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<CountMismatch>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_custom_init_constructor_signature")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
class Thingy
    public name: string
    public age: number

    public function __init(self, name: string, age: number)
        self.name = name
        self.age = age
    end
end

local p = Thingy
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    auto t = requireType("p");
    auto et = get<ExternType>(t);
    REQUIRE(et);
    REQUIRE(et->metatable);

    auto cobjmeta = get<TableType>(*et->metatable);
    REQUIRE(cobjmeta);
    auto callProp = cobjmeta->props.find("__call");
    REQUIRE(callProp != cobjmeta->props.end());
    REQUIRE(callProp->second.readTy);
    CHECK_EQ("(unknown, string, number) -> Thingy", toString(*callProp->second.readTy));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_custom_init_constructor_call_is_checked")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
class Thingy
    public name: string
    public age: number

    public function __init(self, name: string, age: number)
        self.name = name
        self.age = age
    end
end

local good = Thingy("hi", 5)
local missingArgs = Thingy()
local wrongTypes = Thingy(5, "hi")
local wrongShape = Thingy({ name = "hi", age = 5 })
    )");

    LUAU_REQUIRE_ERROR_COUNT(5, result);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_private_init_can_be_called_from_a_factory_function")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
class Thingy
    public const cat: string

    private function __init(self, cat: string)
        self.cat = cat
    end

    public function new(cat: string): Thingy
        return Thingy(cat)
    end
end

local thing = Thingy.new("meow")
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_private_init_cannot_be_called_directly_from_outside")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
class Thingy
    public const cat: string

    private function __init(self, cat: string)
        self.cat = cat
    end

    public function new(cat: string): Thingy
        return Thingy(cat)
    end
end

local thing = Thingy("meow")
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    auto err = get<PrivateConstructorAccess>(result.errors[0]);
    REQUIRE(err);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_public_init_can_be_called_from_outside")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
class Thingy
    public cat: string

    public function __init(self, cat: string)
        self.cat = cat
    end
end

local thing = Thingy("meow")
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_const_property_can_be_assigned_from_init")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
class Thingy
    public const name: string

    public function __init(self, name: string)
        self.name = name
    end
end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_const_property_cannot_be_assigned_from_other_methods")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
class Thingy
    public const name: string

    public function __init(self, name: string)
        self.name = name
    end

    public function rename(self, name: string)
        self.name = name
    end
end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    auto err = get<ConstPropertyAssignment>(result.errors[0]);
    REQUIRE(err);
    CHECK_EQ("name", err->key);
    CHECK_EQ(
        "Field 'name' of class 'Thingy' is constant; assigning to it outside of '__init' will raise a runtime error", toString(result.errors[0])
    );
}

TEST_CASE_FIXTURE(ClassesFixture, "class_const_property_cannot_be_assigned_from_outside_the_class")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
class Thingy
    public const name: string

    public function __init(self, name: string)
        self.name = name
    end
end

local t = Thingy("hi")
t.name = "bye"
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    auto err = get<ConstPropertyAssignment>(result.errors[0]);
    REQUIRE(err);
    CHECK_EQ("name", err->key);
    CHECK_EQ(
        "Field 'name' of class 'Thingy' is constant; assigning to it outside of '__init' will raise a runtime error", toString(result.errors[0])
    );
}

TEST_CASE_FIXTURE(ClassesFixture, "class_non_const_property_can_be_assigned_anywhere")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
class Thingy
    public name: string

    public function __init(self, name: string)
        self.name = name
    end

    public function rename(self, name: string)
        self.name = name
    end
end

local t = Thingy("hi")
t.name = "bye"
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// The union member naming the constructed class is the expected type, so `Ok(nil)` returned as `Ok<T?> | Err<E>` works
TEST_CASE_FIXTURE(ClassesFixture, "class_generic_parameter_takes_the_matching_union_member")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    auto result = check(R"(
class Box<T>(public const value: T)
end

type Thing = { path: string }

local function empty(): Box<Thing?> | string
    return Box(nil)
end

local function full(thing: Thing): Box<Thing?> | string
    return Box(thing)
end

local held: Box<number?> | string = Box(1)
local wrong: Box<number> | string = Box("x")
    )");

    // only `Box("x")`, whose argument doesn't fit `number`
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 15);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_generic_parameter_is_inferred_from_constructor")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    auto result = check(R"(
class Box<T>
    value: T

    function __init(self, value: T)
        self.value = value
    end

    function get(self): T
        return self.value
    end
end

local a = Box(5)
local b: number = a:get()

local c = Box("hi")
local d: string = c:get()

local e = Box(5)
local f: string = e:get()
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    auto tm = get<TypeMismatch>(result.errors[0]);
    REQUIRE(tm);
    CHECK_EQ("string", toString(tm->wantedType));
    CHECK_EQ("number", toString(tm->givenType));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_generic_parameter_default_is_used_when_omitted")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    auto result = check(R"(
class Box<T = string>
    value: T
end

local a: Box = Box { value = "hi" }
local b: Box<number> = Box { value = 1 }
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Box<string>", toString(requireType("a")));
    CHECK_EQ("Box<number>", toString(requireType("b")));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_generic_parameter_default_is_checked_against_annotation")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    auto result = check(R"(
class Box<T = string>
    value: T
end

local bad: Box = Box { value = 1 }
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    auto tm = get<TypeMismatch>(result.errors[0]);
    REQUIRE(tm);
    CHECK_EQ("string", toString(tm->wantedType));
    CHECK_EQ("number", toString(tm->givenType));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_generic_parameter_default_can_reference_earlier_parameter")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    auto result = check(R"(
class Pair<A, B = A>
    first: A
    second: B
end

local p: Pair<number> = Pair { first = 1, second = 2 }
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Pair<number, number>", toString(requireType("p")));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_generic_parameter_without_default_still_requires_an_argument")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    auto result = check(R"(
class Pair<A, B = A>
    first: A
    second: B
end

type Bad = Pair
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<IncorrectGenericParameterCount>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_generic_default_reports_unknown_type")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    auto result = check(R"(
class Box<T = ThisTypeDoesNotExist>
    value: T
end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<UnknownSymbol>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_duplicate_generic_parameter_is_reported")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    auto result = check(R"(
class Dup<T, T>
    value: T
end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<DuplicateGenericParameter>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "isinstance_refines_unknown_value")
{
    ScopedFastFlag sff{FFlag::LuauIntegerType2, true};
    CheckResult result = check(R"(
class Point
    public x
end

local function f(v: unknown)
    if class.isinstance(v, Point) then
        local s = v
    else
        local s = v
    end
end
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Point", toString(requireTypeAtPosition({7, 18})));
    CHECK_EQ("~Point", toString(requireTypeAtPosition({9, 18})));
}

TEST_CASE_FIXTURE(ClassesFixture, "isinstance_chain_on_unknown_leaves_out_each_class")
{
    ScopedFastFlag sff{FFlag::DebugLuauForceOldSolver, false};

    CheckResult result = check(R"(
class Point
    public x
end

class Line
    public length
end

class Circle
    public radius
end

local function f(v: unknown)
    if class.isinstance(v, Point) then
        return
    elseif class.isinstance(v, Line) then
        return
    elseif class.isinstance(v, Circle) then
        local s = v
    else
        local s = v
    end
end
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Circle", toString(requireTypeAtPosition({19, 18})));
    CHECK_EQ("~Circle & ~Line & ~Point", toString(requireTypeAtPosition({21, 18})));
}

TEST_CASE_FIXTURE(ClassesFixture, "isinstance_refines_union_value")
{
    CheckResult result = check(R"(
class Point
    public x
end

local function f(v: Point | string)
    if class.isinstance(v, Point) then
        local s = v
    else
        local s = v
    end
end
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Point", toString(requireTypeAtPosition({7, 18})));
    CHECK_EQ("string", toString(requireTypeAtPosition({9, 18})));
}

TEST_CASE_FIXTURE(ClassesFixture, "not_isinstance_refines_union")
{
    CheckResult result = check(R"(
class Point
    public x
end

local function f(v: Point | string)
    if not class.isinstance(v, Point) then
        local s = v
    else
        local s = v
    end
end
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("string", toString(requireTypeAtPosition({7, 18})));
    CHECK_EQ("Point", toString(requireTypeAtPosition({9, 18})));
}

TEST_CASE_FIXTURE(ClassesFixture, "typeof_object_refines_to_object_arm")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
class Cat
    name = "Taz"
    function __init(self)
    end
end

local cat = Cat()
local x = cat :: Cat | { [string]: string }

if typeof(x) == "object" then
    local a = x
else
    local b = x
end
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Cat", toString(requireTypeAtPosition({11, 14})));
    CHECK_EQ("{ [string]: string }", toString(requireTypeAtPosition({13, 14})));
}

TEST_CASE_FIXTURE(ClassesFixture, "userdata_is_namable_and_narrows_via_typeof")
{
    // `userdata` is a writable type annotation (like `object`/`class`), and `typeof(x) == "..."`
    // narrows it to the matching extern datatype (a direct child of the userdata root).
    CheckResult result = check(R"(
local function f(x: userdata)
    if typeof(x) == "Duration" then
        local a = x
    else
        local b = x
    end
end
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Duration", toString(requireTypeAtPosition({3, 18})));
    CHECK_EQ("userdata & ~Duration", toString(requireTypeAtPosition({5, 18})));
}

TEST_CASE_FIXTURE(ClassesFixture, "not_isinstance_refines_unknown")
{
    CheckResult result = check(R"(
class Point
    public x
end

local function f(v: unknown)
    if not class.isinstance(v, Point) then
        local s = v
    else
        local s = v
    end
end
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Point", toString(requireTypeAtPosition({9, 18})));
}

TEST_CASE_FIXTURE(ClassesFixture, "isinstance_refines_unknown_elseif_chain")
{
    CheckResult result = check(R"(
class Num
    public value
end

class Var
    public name
end

class Add
    public left
    public right
end

local function f(node: unknown)
    if class.isinstance(node, Num) then
        local a = node
    elseif class.isinstance(node, Var) then
        local b = node
    elseif class.isinstance(node, Add) then
        local c = node
    end
end
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Num", toString(requireTypeAtPosition({16, 18})));
    CHECK_EQ("Var", toString(requireTypeAtPosition({18, 18})));
    CHECK_EQ("Add", toString(requireTypeAtPosition({20, 18})));
}

TEST_CASE_FIXTURE(ClassesFixture, "isinstance_refines_union_elseif_chain")
{
    CheckResult result = check(R"(
class Num
    public value
end

class Var
    public name
end

class Add
    public left
    public right
end

local function f(node: Num | Var | Add)
    if class.isinstance(node, Num) then
        local a = node
    elseif class.isinstance(node, Var) then
        local b = node
    elseif class.isinstance(node, Add) then
        local c = node
    end
end
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Num", toString(requireTypeAtPosition({16, 18})));
    CHECK_EQ("Var", toString(requireTypeAtPosition({18, 18})));
    CHECK_EQ("Add", toString(requireTypeAtPosition({20, 18})));
}

TEST_CASE_FIXTURE(ClassesFixture, "isinstance_refines_optional_property")
{
    CheckResult result = check(R"(
class Point
    public x
end

local function f(t: { x: Point? })
    if t.x and class.isinstance(t.x, Point) then
        local s = t.x
    end
end
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Point", toString(requireTypeAtPosition({7, 20})));
}

TEST_CASE_FIXTURE(ClassesFixture, "isinstance_refines_property_already_typed")
{
    CheckResult result = check(R"(
class Point
    public x
end

local function f(t: { x: Point })
    if class.isinstance(t.x, Point) then
        local s = t.x
    end
end
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Point", toString(requireTypeAtPosition({7, 20})));
}

TEST_CASE_FIXTURE(ClassesFixture, "isinstance_refines_imported_class")
{
    ScopedFastFlag _[2]{{FFlag::LuauExportValueSyntax, true}, {FFlag::LuauExportValueTypecheck, true}};

    fileResolver.source["game/A"] = R"(
        export class Point
            public x: number
        end
    )";

    fileResolver.source["game/B"] = R"(
        local A = require(game.A)

        local x : unknown = A.Point({} :: any)
        if class.isinstance(x, A.Point) then
            local y = x
        end
    )";
    CheckResult modB = getFrontend().check("game/B");
    LUAU_REQUIRE_NO_ERRORS(modB);
    CHECK_EQ("Point", toString(requireTypeAtPosition("game/B", {5, 22})));
}

TEST_CASE_FIXTURE(ClassesFixture, "isinstance_refines_imported_class_but_not_a_class")
{
    ScopedFastFlag _[2]{{FFlag::LuauExportValueSyntax, true}, {FFlag::LuauExportValueTypecheck, true}};

    fileResolver.source["game/A"] = R"(
        export class Point
            public x: number
        end

        export notAPoint = nil
    )";

    fileResolver.source["game/B"] = R"(
        local A = require(game.A)

        local x : unknown = A.Point({} :: any)
        if class.isinstance(x, A.notAPoint) then
            local y = x
        end
    )";
    CheckResult modA = getFrontend().check("game/A");
    CheckResult modB = getFrontend().check("game/B");
    LUAU_REQUIRE_ERROR_COUNT(1, modB);
    // Theres an unknown property on A.foo, but
    LUAU_REQUIRE_ERROR(modB, TypeMismatch);
    auto err = get<TypeMismatch>(modB.errors[0]);
    CHECK_EQ("class", toString(err->wantedType));
    CHECK_EQ("nil", toString(err->givenType));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_fields_on_instance_reports_precise_field_types_and_complete_true")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
class Point
    x: number
    y: number

    function magnitude(self)
        return sqrt(self.x * self.x + self.y * self.y)
    end
end

local p = Point { x = 1, y = 2 }
local fields, complete = class.fields(p)
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("{ read x: number, read y: number }", toString(requireType("fields")));
    CHECK_EQ("true", toString(requireType("complete")));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_fields_omits_private_fields_from_the_type_and_reports_complete_false")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
class User
    public first_name: string
    private ssn: string?

    public function __init(self, first_name, ssn)
        self.first_name = first_name
        self.ssn = ssn
    end
end

local u = User("Taz", "126-222-1123")
local fields, complete = class.fields(u)
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("{ read first_name: string }", toString(requireType("fields")));
    CHECK_EQ("false", toString(requireType("complete")));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_fields_omits_methods_from_the_type")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
class Point
    x: number
    y: number

    function magnitude(self)
        return sqrt(self.x * self.x + self.y * self.y)
    end
end

local p = Point { x = 1, y = 2 }
local fields = class.fields(p)
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("{ read x: number, read y: number }", toString(requireType("fields")));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_fields_also_works_on_the_class_itself_not_just_an_instance")
{
    CheckResult result = check(R"(
class Point
    public x: number
    public y: number
end

local fields, complete = class.fields(Point)
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("{ read x: number, read y: number }", toString(requireType("fields")));
    CHECK_EQ("true", toString(requireType("complete")));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_name_of_a_class_or_object_is_its_name_as_a_singleton")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
class Cat
    name: string
end

local c = Cat { name = "Taz" }
local ofObject = class.name(c)
local ofClass = class.name(Cat)
local annotated: "Cat" = class.name(c)
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("\"Cat\"", toString(requireType("ofObject")));
    CHECK_EQ("\"Cat\"", toString(requireType("ofClass")));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_name_of_a_union_of_objects_is_a_union_of_singletons")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
class Cat end
class Dog end
class Walrus end

local function nameOf(pet: Cat | Dog | Walrus)
    return class.name(pet)
end

local n = nameOf(Dog())
local exhaustive: "Cat" | "Dog" | "Walrus" = n
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("\"Cat\" | \"Dog\" | \"Walrus\"", toString(requireType("n")));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_name_collapses_a_class_and_its_objects_to_one_singleton")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
class Cat end
class Dog end

local function nameOf(x: Cat | class<Cat> | Dog)
    return class.name(x)
end

local n = nameOf(Cat)
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("\"Cat\" | \"Dog\"", toString(requireType("n")));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_name_collapses_instantiations_of_a_generic_class")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
class Box<T>
    value: T
end

local function nameOf(b: Box<number> | Box<string>)
    return class.name(b)
end

local n = nameOf(Box { value = 1 })
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("\"Box\"", toString(requireType("n")));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_name_falls_back_to_string_when_the_class_is_not_known")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
class Cat end

local function ofAnyObject(o: object)
    return class.name(o)
end

local function ofAnyClass(c: class)
    return class.name(c)
end

local function ofOptional(c: Cat?)
    return class.name(c)
end

local a = ofAnyObject(Cat())
local b = ofAnyClass(Cat)
)");

    CHECK_EQ("string", toString(requireType("a")));
    CHECK_EQ("string", toString(requireType("b")));
    // `Cat?` is not a class or object, so the call is an error, but the magic function still leaves
    // the declared return type in place rather than claiming a singleton
    LUAU_REQUIRE_ERROR_COUNT(1, result);
}

TEST_CASE_FIXTURE(ClassesFixture, "typed_self_parameter_after_class_declaration")
{
    // Annotations on the self parameter are forbidden, but we still have to
    // parse this without crashing.
    CheckResult result = check(R"(
        class Q
            function f(self: number) end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    auto e0 = get<SyntaxError>(result.errors[0]);
    REQUIRE(e0);
    CHECK("The 'self' parameter cannot have a type annotation" == e0->message);

    auto e1 = get<TypeMismatch>(result.errors[1]);
    REQUIRE(e1);
    CHECK("number" == toString(e1->wantedType));
    CHECK("Q" == toString(e1->givenType));
}

TEST_CASE_FIXTURE(ClassesFixture, "typeof_class_prop_ice")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        local x = 1
        class Foo
            public bar: typeof(x)
        end
    )"));
}

TEST_CASE_FIXTURE(ClassesFixture, "typeof_indexing_ice_in_class_prop_typeof")
{
    CheckResult results = check(R"(
local A = ""
class B
    public C: { _: typeof(A.D) }
end
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, results);
    auto err = get<UnknownProperty>(results.errors[0]);
    REQUIRE(err);
    CHECK_EQ("D", err->key);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_refers_to_later_type_alias")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        class Foo
            public bar: BarType
        end

        type BarType = number | string

        local function getbar(f: Foo)
            return f.bar
        end
    )"));

    // BarType is a named type alias referenced (not expanded) in the return position.
    CHECK_EQ("(Foo) -> BarType", toString(requireType("getbar")));
}

TEST_CASE_FIXTURE(ClassesFixture, "accept_read_only_tables")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        class Foo
            public bar: number | string
        end

        local function ofnumbertbl(tbl: { bar: number })
            return Foo(tbl)
        end

        local function inference(tbl)
            return Foo(tbl)
        end
    )"));

    CHECK_EQ("({ bar: number }) -> Foo", toString(requireType("ofnumbertbl")));
    CHECK_EQ("({ read bar: number | string }) -> Foo", toString(requireType("inference")));
}


// Primary constructors (rfcs/classes): each parameter declares a public field, and the class is
// constructed positionally through the `__init` the parameter list implies.

TEST_CASE_FIXTURE(ClassesFixture, "primary_constructor_declares_a_field_per_parameter")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        class Cat(name: string, age: number)
            function describe(self)
                return self.name
            end
        end

        local cat = Cat("Taz", 14)
        local name = cat.name
        local age = cat.age
    )"));

    CHECK_EQ("string", toString(requireType("name")));
    CHECK_EQ("number", toString(requireType("age")));
    CHECK_EQ("Cat", toString(requireType("cat")));
}

TEST_CASE_FIXTURE(ClassesFixture, "primary_constructor_argument_types_are_checked")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    auto result = check(R"(
        class Cat(name: string, age: number)
        end

        local cat = Cat(12, 14)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "primary_constructor_arity_is_checked")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    auto result = check(R"(
        class Cat(name: string, age: number)
        end

        local cat = Cat("Taz")
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<CountMismatch>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "primary_constructor_parameter_defaults")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        class Percentage(current: number, total = 100)
            value = (current / total) * 100
        end

        local a = Percentage(27, 42)
        local b = Percentage(27)
        local total = a.total
        local value = a.value
    )"));

    // a parameter with a default may be omitted at the call site, but the field it declares is never
    // nil -- the default fills it in
    CHECK_EQ("number", toString(requireType("total")));
    CHECK_EQ("number", toString(requireType("value")));
}

TEST_CASE_FIXTURE(ClassesFixture, "primary_constructor_parameter_default_is_checked_against_its_annotation")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    auto result = check(R"(
        class Percentage(current: number, total: number = "one hundred")
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "primary_constructor_parameters_are_visible_to_field_initializers")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        class Frame(public name: string, public size: number)
            public doubled = size * 2
            private label = name
        end

        local f = Frame("main", 10)
        local doubled = f.doubled
    )"));

    CHECK_EQ("number", toString(requireType("doubled")));
}

TEST_CASE_FIXTURE(ClassesFixture, "primary_constructor_parameters_are_not_visible_to_methods")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    // methods read the field through `self`; the parameter itself isn't in scope there
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        class Symbol(public name: string)
            public function describe(self): string
                return self.name
            end
        end
    )"));
}

TEST_CASE_FIXTURE(ClassesFixture, "qualified_parameters_declare_their_fields_access_and_constness")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    // a parameter may carry its field's access specifier and `const` modifier directly, instead of
    // restating the field in the class body (rfcs/classes)
    auto result = check(R"(
        class SshKey(public const public_key: string, private const private_key: string)
            public function fingerprint(self): string
                return self.private_key
            end
        end

        local key = SshKey("pub", "priv")
        local leaked = key.private_key
        key.public_key = "other"
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<PrivatePropertyAccess>(result.errors[0]));
    CHECK(get<ConstPropertyAssignment>(result.errors[1]));
}

TEST_CASE_FIXTURE(ClassesFixture, "bare_restatement_takes_the_parameters_type")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    auto result = check(R"(
        class Card(public userid: number, hash: string)
            private const hash

            public function same(self, other: Card): boolean
                return self.hash == other.hash
            end
        end

        local card = Card(1, "abc")
        local leaked = card.hash
    )");

    // the field is private, so reading it from outside the class is the only error here
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<PrivatePropertyAccess>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "field_that_can_never_be_initialized")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    auto result = check(R"(
        class Bottle()
            brand = "Coke"
            top: string
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    auto err = get<UninitializableClassField>(result.errors[0]);
    REQUIRE(err);
    CHECK_EQ("top", err->key);
    CHECK_EQ(
        "Field 'top' will always be initialized to `nil` but its type doesn't allow `nil`. Give it a default value, add a class "
        "parameter of the same name, or add `?` to its type",
        toString(result.errors[0])
    );
}

TEST_CASE_FIXTURE(ClassesFixture, "class_with_only_private_fields_and_no_functions_is_unusable")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    auto result = check(R"(
        class UseMe
            private please: string
            private uses: number
        end

        class Secret(private key: string) end

        class Card(hash: string)
            private const hash
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    for (const TypeError& err : result.errors)
        CHECK(get<UnusableClass>(err));
    CHECK_EQ("This class cannot be used because it only has private fields", toString(result.errors[0]));
    CHECK_EQ(1, result.errors[0].location.begin.line);
    CHECK_EQ(6, result.errors[1].location.begin.line);
    CHECK_EQ(8, result.errors[2].location.begin.line);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_with_a_private_constructor_it_never_calls_is_uninstantiable")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    auto result = check(R"(
        class Primary private (public name: string)
            public function hi(self): string
                return self.name
            end
        end

        class Init
            public name: string
            private function __init(self, name: string)
                self.name = name
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    for (const TypeError& err : result.errors)
        CHECK(get<UninstantiableClass>(err));
    CHECK_EQ(
        "This class can never be instantiated because its constructor is private and is never called; did you mean to return an instance "
        "of this class from a `public function` instead? Call the constructor to silence",
        toString(result.errors[0])
    );
    CHECK_EQ(1, result.errors[0].location.begin.line);
    CHECK_EQ(7, result.errors[1].location.begin.line);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_with_a_private_constructor_called_from_its_body_is_instantiable")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        class Factory private (public name: string)
            public function make(): Factory
                return Factory("x")
            end
        end

        class Nested private (public name: string)
            public function maker(): () -> Nested
                return function()
                    return Nested("x")
                end
            end
        end

        class Pod
            public name: string = ""
            private function __init(self)
            end

            public function make(): Pod
                return Pod()
            end
        end
    )"));
}

TEST_CASE_FIXTURE(ClassesFixture, "primary_constructor_argument_count_excludes_the_class")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    // the constructor is the class's `__call`, which receives the class first; the count reports the call as written
    auto result = check(R"(
        class Point(public x: number, public y: number) end
        local _ = Point(1)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("Argument count mismatch. Function expects 2 arguments, but only 1 is specified", toString(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_with_private_fields_is_usable_through_a_function_or_a_public_field")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        class Empty end

        class WithFunction
            private please: string
            public function get(self): string
                return self.please
            end
        end

        class WithMetamethod
            private please: string
            public function __tostring(self): string
                return self.please
            end
        end

        class WithPublicField
            private please: string
            public uses: number
        end

        class WithPublicParam(public name: string, private key: string) end
    )"));
}

TEST_CASE_FIXTURE(ClassesFixture, "private_member_access_error_names_fields_and_functions")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    auto result = check(R"(
        class User
            private ssn: string
            public function new(ssn: string): User
                return User { ssn = ssn }
            end
            private function terminate(self) end
        end

        local user = User.new("126-222-1123")
        local leaked = user.ssn
        user:terminate()
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);

    auto field = get<PrivatePropertyAccess>(result.errors[0]);
    REQUIRE(field);
    CHECK_FALSE(field->isFunction);
    CHECK_EQ("Field 'ssn' of class 'User' is private; accessing it here will raise a runtime error", toString(result.errors[0]));

    auto function = get<PrivatePropertyAccess>(result.errors[1]);
    REQUIRE(function);
    CHECK(function->isFunction);
    CHECK_EQ("Function 'terminate' of class 'User' is private; calling it here will raise a runtime error", toString(result.errors[1]));
}

TEST_CASE_FIXTURE(ClassesFixture, "field_that_can_never_be_initialized_is_fine_when_optional")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    // ...and a field a parameter names, or one with a default, is initialized after all
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        class Bottle(size: number)
            brand = "Coke"
            top: string?
            size: number
        end
    )"));
}

TEST_CASE_FIXTURE(ClassesFixture, "a_class_with_a_table_constructor_may_leave_fields_uninitialized")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    // the rule is specific to primary constructors: a POD class's table constructor can still supply
    // the field
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        class Bottle
            top: string
        end

        local b = Bottle { top = "cap" }
    )"));
}

TEST_CASE_FIXTURE(ClassesFixture, "private_primary_constructor")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    auto result = check(R"(
        class Account private (public holder: string)
            public function open(h: string): Account
                return Account(h)
            end
        end

        local a = Account("taz")
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<PrivateConstructorAccess>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "primary_constructor_table_argument_is_positional")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    // a primary constructor takes away the table constructor: the table is just argument one
    auto result = check(R"(
        class Package(owner: string, contents: number)
        end

        local pkg = Package { owner = "x", contents = 1 }
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK(get<CountMismatch>(result.errors[1]));
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_class_with_a_primary_constructor")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuGenericNominals, true},
    };

    auto result = check(R"(
        class Box<T>(public inner: T)
            public function get(self): T
                return self.inner
            end
        end

        local box = Box(5)
        local unwrapped: number = box:get()
        local mistyped: string = box:get()
    )");

    // the class's generic is inferred from the constructor argument, so `get` returns a number here
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK_EQ("Box<number>", toString(requireType("box")));
}

TEST_CASE_FIXTURE(ClassesFixture, "bare_restatement_is_checked_against_the_parameters_type")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    // `private breed: number` still initializes the field from the parameter -- the `= breed` is
    // implicit, not absent -- so the parameter's type has to fit the annotation
    auto result = check(R"(
        type CatBreed = "Orange" | "AmericanShorthair" | "Void"

        class Cat(public name: string, breed: CatBreed = "AmericanShorthair")
            private breed: number

            public function describe(self): string
                return self.name
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "bare_restatement_with_a_compatible_annotation")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    // widening the annotation is fine; the parameter's type still fits
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        class Cat(name: string, age: number)
            private const name: string
            private age: number | string

            public function getName(self): string
                return self.name
            end
        end
    )"));
}

TEST_CASE_FIXTURE(ClassesFixture, "missing_key_error_names_the_class_or_object_not_an_external_type")
{
    CheckResult result = check(R"(
        class Dog
            public name: string
        end

        local d = Dog { name = "rex" }
        local a = d.age
        local b = Dog.age
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ("Member 'age' not found in object 'Dog'", toString(result.errors[0]));
    CHECK_EQ("Member 'age' not found in class 'Dog'", toString(result.errors[1]));
}

// A field read off its class instead of an object gets the runtime's explanation as help, under the short message
// A trait value against an object typed by that trait reads like the class version, in words
TEST_CASE_FIXTURE(ClassesFixture, "type_errors_tell_a_trait_value_from_its_objects")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag helpful{FFlag::LuwuHelpfulSubtypingErrors, true};

    CheckResult result = check(R"(
trait Colored
    function color(self): string
        return "default"
    end
end

class Paint implements Colored
end

local function paint(c: Colored, t: trait<Colored>)
    local shape: trait<Colored> = c
    local colored: Colored = t
end
)");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ("Expected 'c' to be the trait 'Colored', but got an object that implements 'Colored' instead", toString(result.errors[0]));
    CHECK_EQ("Expected 't' to be an object that implements 'Colored', but got the trait 'Colored' itself", toString(result.errors[1]));
}

// `object<C>` is the inverse of `class<T>`: an object type is its own `object<...>`, so the two round-trip
TEST_CASE_FIXTURE(ClassesFixture, "object_of_a_class_value_round_trips")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
trait Colored
    function color(self): string
        return "default"
    end
end

class Dog end
class Cat end

type RoundTrip = object<class<object<Dog>>>
type FromUnion = object<class<Cat> | class<Dog>>
type FromTrait = object<trait<Colored>>
type FromAnyClass = object<class>
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Dog", toString(requireTypeAlias("RoundTrip")));
    CHECK_EQ("Cat | Dog", toString(requireTypeAlias("FromUnion")));
    CHECK_EQ("Colored", toString(requireTypeAlias("FromTrait")));
    CHECK_EQ("object", toString(requireTypeAlias("FromAnyClass")));
}

// A generic over class values can name the objects they make
TEST_CASE_FIXTURE(ClassesFixture, "object_of_a_generic_class_value_types_a_factory")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag helpful{FFlag::LuwuHelpfulSubtypingErrors, true};

    CheckResult result = check(R"(
class Paint
    public gloss: number = 0
end

local function make<C>(cls: C): object<C>
    return (cls :: any)()
end

local made = make(Paint)
local wrong: string = made.gloss
)");

    // `made` is a `Paint`, so its `gloss` is a number
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("Expected 'made.gloss' to be 'string', but was given 'number'", toString(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "object_of_something_that_makes_no_objects_is_an_error")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
type Bad = object<number>
type Empty = object<>
)");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ("object<C> requires exactly one type argument, a class or trait value", toString(result.errors[0]));
    CHECK_EQ("Type function instance object<number> is uninhabited", toString(result.errors[1]));
}

TEST_CASE_FIXTURE(ClassesFixture, "field_read_off_its_class_has_help")
{
    const char* source = R"(
        class Paint
            public gloss: number = 0
        end

        local g = Paint.gloss
    )";

    CheckResult result = check(source);
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(
        "Member 'gloss' not found in class 'Paint'\n\n"
        "Help (object field):\n"
        "  • Field 'gloss' is a member of objects of class 'Paint'; did you mean to access it on an object of 'Paint' instead of "
        "the class?",
        toString(result.errors[0])
    );

    getFrontend().options.showHelp = false;
    result = check(source);
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("Member 'gloss' not found in class 'Paint'", toString(result.errors[0]));
}

// A compound assignment checks its target as a write and as a read; the typo is reported once.
TEST_CASE_FIXTURE(ClassesFixture, "misspelled_field_is_one_typo")
{
    ScopedFastFlag sff{FFlag::LuwuHelpfulSubtypingErrors, true};

    CheckResult result = check(R"(
        class Player(name: string, level: number)
            function promote(self)
                self.levle += 1
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    REQUIRE(get<Typo>(result.errors[0]));
    CHECK_EQ(toString(result.errors[0]), "Did you mean 'self.level' instead of 'self.levle'?");
}

// Luwu Traits (rfcs/classes/traits.md): a definition file's module is freed once its types are copied into the globals
TEST_CASE_FIXTURE(BuiltinsFixture, "declared_trait_keeps_no_types_of_its_definition_file")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuTraits, true},
    };

    loadDefinition(R"(
        trait type Codec
            inherit(traits) function encode(Self, value: unknown): string
            inherit(classes) function decode(text: string): unknown
            inherit(classes) function __len(Self): number
        end
    )");

    GlobalTypes& globals = getFrontend().globals;
    std::optional<TypeFun> codec = globals.globalScope->lookupType("Codec");
    REQUIRE(codec);

    const ExternType* trait = get<ExternType>(follow(codec->type));
    REQUIRE(trait);
    REQUIRE(trait->traitInfo);

    const ExternType::TraitInfo& info = *trait->traitInfo;
    REQUIRE(info.implementorTrait);
    CHECK(isInArena(*info.implementorTrait, globals.globalTypes));

    CHECK_EQ(info.members.size(), 3);
    for (const ExternType::Member& member : info.members)
    {
        INFO(member.name);
        REQUIRE(member.prop.readTy);
        CHECK(isInArena(*member.prop.readTy, globals.globalTypes));
    }
}

// Luwu Traits (rfcs/classes/traits.md): checking a module frees every type that wasn't copied into the module's interface.
// An exported trait's interface copy must only point to other interface copies.
TEST_CASE_FIXTURE(BuiltinsFixture, "exported_trait_keeps_no_types_of_its_module")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuauExportValueTypecheck, true},
    };

    fileResolver.source["game/A"] = R"(
        export trait Codec
            inherit(classes) function decode(x: { a: number }): { a: number } return x end
            inherit(classes) function __add(Self, b: { a: number }): { a: number } return b end
            inherit(traits) function encode(Self, x: { a: number }): { a: number } return x end
        end
        export trait Boxed<T>
            inherit(classes) function only(x: T): T return x end
            inherit(traits) function given(x: T): T return x end
        end
    )";
    fileResolver.source["game/B"] = R"(
        local A = require(game.A)
        class Json implements A.Codec, A.Boxed<number> end
        trait Text needs A.Codec, A.Boxed<string> end
        local decoded: { a: number } = Json.decode({ a = 1 })
        local added: { a: number } = Json + { a = 1 }
        local encoded: { a: number } = Text.encode(Text, { a = 1 })
        local only: string = Json.only(1)
        local given: number = Text.given("x")
    )";

    CheckResult result = getFrontend().check("game/B");

    ModulePtr module = getFrontend().moduleResolver.getModule("game/A");
    REQUIRE(module);
    for (const char* name : {"Codec", "Boxed"})
    {
        INFO(name);
        const ExternType* trait = get<ExternType>(follow(module->exportedTypeBindings.at(name).type));
        REQUIRE(trait);
        REQUIRE(trait->traitInfo);

        const ExternType::TraitInfo& info = *trait->traitInfo;
        REQUIRE(info.implementorTrait);
        CHECK(isInArena(*info.implementorTrait, module->interfaceTypes));
        CHECK(!info.members.empty());
        for (const ExternType::Member& member : info.members)
        {
            INFO(member.name);
            REQUIRE(member.prop.readTy);
            CHECK(isInArena(*member.prop.readTy, module->interfaceTypes));
        }
    }

    // `Boxed` gives each its own type argument
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 7);
    CHECK_EQ(result.errors[1].location.begin.line, 8);
}

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): the first read of a declared generic class's member reduces
// the type function in the member's type (`keyof<T>`) for that instantiation
TEST_CASE_FIXTURE(BuiltinsFixture, "declared_generic_class_member_typed_by_a_type_function_of_its_generics")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuGenericNominals, true},
    };

    LoadDefinitionFileResult loaded = loadDefinition(R"(
        class type Keyed<T>(public const inner: T)
            public const chosen: keyof<T>?
        end
        declare function makekeyed<T>(inner: T): Keyed<T>
    )");
    REQUIRE(loaded.success);

    CheckResult result = check(R"(
        local keyed = makekeyed({ name = "Nanuk", lives = 9 })
        local key = keyed.chosen
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("(\"lives\" | \"name\")?", toString(requireType("key")));
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_class_instantiated_from_inside_its_own_body")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    // `Box<number>` here is resolved while `Box`'s own members are still unsolved, so the
    // instantiation has to wait for them rather than sharing them uninstantiated.
    LUAU_REQUIRE_NO_ERRORS(check(R"(
class Box<T>
    public value: T
    public function makenum(v: number): Box<number>
        return Box { value = v }
    end
    public function get(self): T
        return self.value
    end
end

local b = Box.makenum(1)
local n: number = b:get()
    )"));
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_class_instantiated_by_a_forward_reference")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    // Same as above, but the unsolved class is a different one, declared further down the file.
    LUAU_REQUIRE_NO_ERRORS(check(R"(
class Box<T>
    public value: T
    public function mk(v: number): Other<number>
        return Other { v = v }
    end
end

class Other<U>
    public v: U
    public function get(self): U
        return self.v
    end
end

local o = Box.mk(1)
local n: number = o:get()
    )"));
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_class_instantiated_through_a_static_method_generic")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    // `Box<N>` is resolved inside the body and then instantiated again at the call site, so both
    // substitutions have to land on the members.
    LUAU_REQUIRE_NO_ERRORS(check(R"(
class Box<T>
    public value: T
    public function with<N>(v: N): Box<N>
        return Box { value = v }
    end
    public function get(self): T
        return self.value
    end
end

local b = Box.with<<number>>(1)
local n: number = b:get()
    )"));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_referenced_after_a_branch_that_also_references_it")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // Regression test. A class is referenced as a global, and the join at the end of the `if` produces a
    // phi def that nothing binds a type to. `prepopulateGlobalScope` maps every global reference's def onto
    // its binding up front, but it runs before the class prepass creates the class's binding. So every
    // reference to the class after the branch silently came back as *error-type*.
    //
    // *error-type* swallows real errors instead of reporting new ones. That is why the annotations here
    // are deliberately wrong: they are the errors the bug made disappear.
    auto result = check(R"(
class Prefix(prefix: string)
    function is_dot(self)
        return self.prefix == "."
    end
end

local function parse(s: string)
    if s == "./" then
        local inside: number = Prefix(".")
    end
    local after: number = Prefix("..")
    return after
end
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    for (size_t i = 0; i < 2; ++i)
    {
        const TypeMismatch* err = get<TypeMismatch>(result.errors[i]);
        REQUIRE(err);
        CHECK_EQ("Prefix", toString(err->givenType));
    }
}

TEST_CASE_FIXTURE(BuiltinsFixture, "type_function_calling_itself_in_a_loop_with_classes_enabled")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauForceOldSolver, false},
        {FFlag::LuwuClasses, true},
    };

    // Regression test for the class fallback exercised by the test above, which resolves a global read
    // through a phi def to the global's binding. A type function that calls itself in a loop reads its own
    // name through the loop's phi. The fallback handed back the type function's binding, so the call saw
    // the function's own, still unsolved type. Every call made with the result then failed with
    // "outstanding free or blocked type in function call". Definition files using this pattern
    // (PhoenixEngine's `phoenix.d.luau`) failed to load in luwu-lsp, which always enables classes.
    auto result = check(R"(
type function flatten(un: type): { type }
    local results = {}
    for _, inner in flatten(un) do
        table.insert(results, inner)
    end
    return results
end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "constructor_argument_that_is_itself_a_constructor_call")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // Construction dispatches through the class's `__call` metamethod. A final argument that is itself a
    // call contributes a type *pack*. A pack skips the per-argument check in TypeChecker2, so overload
    // resolution is the only thing that checks it.
    //
    // Regression test: the pack the resolver tests has the forwarded callee at the front, but its report
    // was indexed one slot short of that pack. For a one-argument constructor the report resolved against
    // nothing, and the mismatch went unreported. Every other spelling of the same wrong argument (a
    // literal, a local, a parenthesized call) was caught, which is why the bug stayed hidden.
    auto result = check(R"(
class Comp(x: string) end
class Other(y: string) end
class Path(inner: Comp) end

local viaCall = Path(Other("x"))
local viaLocal = Path((nil :: any) :: Other)
local viaParens = Path((Other("x")))
local fine = Path(Comp("x"))
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    for (size_t i = 0; i < 3; ++i)
    {
        const TypeMismatch* err = get<TypeMismatch>(result.errors[i]);
        REQUIRE(err);
        CHECK_EQ("Comp", toString(err->wantedType));
        CHECK_EQ("Other", toString(err->givenType));
    }
}

TEST_CASE_FIXTURE(ClassesFixture, "class_value_type_and_object_type_are_not_interchangeable")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    // A class declaration builds two extern types from the same AstStatClass, so they share name,
    // definition module and definition location; only their nominal root tells them apart. Without
    // that check the nominal comparison in Type.cpp treats them as the same type.
    CheckResult result = check(R"(
class Cat
    name: string
end

local inst = Cat { name = "a" }
local objIntoClass: class<Cat> = inst
local classIntoObj: Cat = Cat
)");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK(get<TypeMismatch>(result.errors[1]));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_type_function_names_the_class_value")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
class Cat
    name: string
    function make(n: string): Cat
        return Cat { name = n }
    end
end

local C: class<Cat> = Cat
local made = C.make("x")
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Cat", toString(requireType("made")));
}

TEST_CASE_FIXTURE(ClassesFixture, "bare_class_is_still_the_top_type_of_all_classes")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // Adding the applied form `class<T>` must not disturb the zero-parameter `class` binding.
    CheckResult result = check(R"(
class Cat end
class Dog end

local a: class = Cat
local b: class = Dog
local c: class<Cat> = Cat
local d: class = c
)");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_type_function_rejects_a_non_class_argument")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
type NotAClass = { x: number }
local a: class<number>
local b: class<NotAClass>
)");

    REQUIRE(!result.errors.empty());
    CHECK_EQ(
        "Type 'number' is not the object type of a class, so 'class<number>' is invalid",
        toString(result.errors[0])
    );
}

TEST_CASE_FIXTURE(ClassesFixture, "class_type_function_works_on_a_generic_class")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
class List<T>
    inner: { T }
end

local L: class<List<number>> = List
)");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "typeof_of_a_class_suggests_the_class_type_function")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
class Cat
    name: string
end

local c: typeof(Cat) = Cat
)");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    auto err = get<ClassTypeofSpelling>(result.errors[0]);
    REQUIRE(err);
    CHECK_EQ("Cat", err->className);
    CHECK_EQ("typeof(Cat)", err->written);
    CHECK(err->nameable);
}

TEST_CASE_FIXTURE(ClassesFixture, "typeof_of_a_trait_value_suggests_the_trait_type")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
trait Named
end

local t: typeof(Named) = Named
)");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    auto err = get<ClassTypeofSpelling>(result.errors[0]);
    REQUIRE(err);
    CHECK_EQ("Named", err->className);
    CHECK_EQ("typeof(Named)", err->written);
    CHECK(err->isTrait);
    CHECK(err->nameable);
}

TEST_CASE_FIXTURE(ClassesFixture, "typeof_of_an_object_is_still_allowed")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // Only a class value earns the suggestion; `typeof` of an instance is an ordinary object type.
    CheckResult result = check(R"(
class Cat
    name: string
end

local inst = Cat { name = "a" }
local same: typeof(inst) = inst
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Cat", toString(requireType("same")));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_of_the_object_top_type_is_the_class_top_type")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // `object` is the top of the object lattice, so the class that produced such a value could be
    // any class: the top of the class lattice.
    CheckResult result = check(R"(
class Cat end
class Dog end

local a: class<object> = Cat
local b: class<object> = Dog
)");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_of_the_object_top_type_still_rejects_an_object")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
class Cat
    name: string
end

local inst = Cat { name = "a" }
local a: class<object> = inst
)");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    auto err = get<TypeMismatch>(result.errors[0]);
    REQUIRE(err);
    CHECK_EQ("class", toString(err->wantedType));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_distributes_over_a_union")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
class Cat end
class Dog end
class Walrus end

local ok: class<Cat | Dog> = Cat
local bad: class<Cat | Dog> = Walrus
)");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    auto err = get<TypeMismatch>(result.errors[0]);
    REQUIRE(err);
    CHECK_EQ("Cat | Dog", toString(err->wantedType));
    CHECK_EQ("Walrus", toString(err->givenType));
}

// A class value and its objects' type both print as `Paint`. Type errors tell them apart: an object passed as its own
// class (or the reverse) is said in words, and any other mismatch prints a class value as `class<Paint>`.
TEST_CASE_FIXTURE(ClassesFixture, "type_errors_tell_a_class_value_from_its_objects")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag helpful{FFlag::LuwuHelpfulSubtypingErrors, true};

    CheckResult result = check(R"(
class Paint end
class Ink end

local paint = Paint
local wrongClass: class<Paint> = Ink
local objectForClass: class<Paint> = Ink()
local ownObject: class<Paint> = Paint()
local classForObject: Paint = Paint
)");

    CHECK_EQ("Paint", toString(requireType("paint")));

    LUAU_REQUIRE_ERROR_COUNT(4, result);
    CHECK_EQ("Expected 'wrongClass' to be 'class<Paint>', but got 'class<Ink>'", toString(result.errors[0]));
    CHECK_EQ("Expected 'objectForClass' to be 'class<Paint>', but got 'Ink'", toString(result.errors[1]));
    CHECK_EQ("Expected 'ownObject' to be the class 'Paint', but got an object of class 'Paint' instead", toString(result.errors[2]));
    CHECK_EQ("Expected 'classForObject' to be an object of class 'Paint', but got the class 'Paint' itself", toString(result.errors[3]));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_of_an_uninhabited_object_type_is_never")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
class Item end

local a: class<never> = nil :: any
local bad: class<never> = Item
)");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    auto err = get<TypeMismatch>(result.errors[0]);
    REQUIRE(err);
    CHECK_EQ("never", toString(err->wantedType));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_still_rejects_unknown")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // `unknown` is not an object type, so it stays a user error rather than reducing to the top.
    CheckResult result = check(R"(
local a: class<unknown>
)");

    REQUIRE(!result.errors.empty());
    CHECK_EQ(
        "Type 'unknown' is not the object type of a class, so 'class<unknown>' is invalid",
        toString(result.errors[0])
    );
}

TEST_CASE_FIXTURE(ClassesFixture, "class_object_mismatch_says_which_side_is_the_class")
{
    CHECKS_WORDING_WITHOUT_HELPFUL_SUBTYPING_ERRORS();
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // Both extern types stringify as the bare name, which used to produce the long-standing
    // "Expected this to be 'Item' from '<file>', but got 'Item' from '<file>'".
    CheckResult result = check(R"(
class Item
    name: string
end

local inst = Item { name = "a" }
local a: class<Item> = inst
)");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("Expected this to be the class 'Item', but got an object of class 'Item' instead", toString(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "object_class_mismatch_says_which_side_is_the_class")
{
    CHECKS_WORDING_WITHOUT_HELPFUL_SUBTYPING_ERRORS();
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
class Item
    name: string
end

local a: Item = Item
)");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("Expected this to be an object of class 'Item', but got the class 'Item' itself", toString(result.errors[0]));
}

// The class's lines in its own module say nothing about the same lines of another module.
TEST_CASE_FIXTURE(ClassesFixture, "private_checks_compare_modules_not_just_positions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuauExportValueTypecheck, true},
    };

    fileResolver.source["game/A"] = R"(
        export class Secret
            private key: string
            public const id: number
            private function __init(self, k: string)
                self.key = k
                self.id = 1
            end
            public function make(k: string): Secret return Secret(k) end
        end
    )";

    // Every access below sits inside `Secret`'s line range in game/A.
    fileResolver.source["game/B"] = R"(
        local A = require(game.A)
        local s = A.Secret.make("x")
        local k = s.key
        local t = A.Secret("y")
        s.id = 2
    )";

    CheckResult result = getFrontend().check("game/B");
    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK(get<PrivatePropertyAccess>(result.errors[0]));
    CHECK(get<PrivateConstructorAccess>(result.errors[1]));
    CHECK(get<ConstPropertyAssignment>(result.errors[2]));
}

TEST_CASE_FIXTURE(ClassesFixture, "const_fields_are_assigned_only_by_init_itself_on_its_own_self")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // The runtime authorizes the running closure, which must be `__init` itself, and only for the
    // object in its `self`.
    CheckResult result = check(R"(
        class K
            public const id: number
            public function __init(self, id: number)
                self.id = id
                local function later() self.id = 3 end
                later()
                local other = K(1)
                other.id = 4
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    REQUIRE(get<ConstPropertyAssignment>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 5);
    REQUIRE(get<ConstPropertyAssignment>(result.errors[1]));
    CHECK_EQ(result.errors[1].location.begin.line, 8);
}

TEST_CASE_FIXTURE(ClassesFixture, "const_field_written_through_an_alias_of_self_in_init")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // The runtime checks the object, not the register holding it, so `__init` may write a const field
    // through a local that always holds `self`. A local that is ever reassigned might not, so it is
    // still reported.
    CheckResult result = check(R"(
        class K
            public const id: number
            public const tag: string
            public function __init(self, id: number)
                local s = self
                local t = s
                s.id = id
                t.tag = "k"
                local u = self
                u.id = 2
                u = K(1)
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    REQUIRE(get<ConstPropertyAssignment>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 10);
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_class_referring_to_itself_with_a_wrapped_parameter_is_reported")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    // Each expansion of `A<{T}>` mentions a new instantiation, so it can't be expanded eagerly.
    CheckResult result = check(R"(
        class A<T>
            v: T
            nest: A<{T}>?
        end
        local a: A<number> = A { v = 1, nest = nil }
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    REQUIRE(get<RecursiveRestraintViolation>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 3);
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_class_referring_to_itself_with_other_arguments_expands")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    // Finitely many instantiations: another argument, or the parameters in another order.
    CheckResult result = check(R"(
        class List<T>
            inner: {T}
            other: List<string>?
        end
        class Pair<A, B>
            a: A
            b: B
            flipped: Pair<B, A>?
        end
        local l: List<number> = List { inner = {1}, other = nil }
        local o = l.other
        local p: Pair<number, string> = Pair { a = 1, b = "x", flipped = nil }
        local f = p.flipped
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("List<string>?", toString(requireType("o")));
    CHECK_EQ("Pair<string, number>?", toString(requireType("f")));
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_class_member_display_arguments_are_expanded")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    // `R` never uses its parameter, so `A<T>` survives only in `R<A<T>>`'s type arguments.
    CheckResult result = check(R"(
        type R<T> = { R<T> }
        class A<T>
            r: R<A<T>>
        end
        local a: A<string> = A { r = {} }
        local r = a.r
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("R<A<string>>", toString(requireType("r")));
}

TEST_CASE_FIXTURE(ClassesFixture, "reading_init_by_name_is_reported")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
        class Cat
            public name: string
            public function __init(self, name: string)
                self.name = name
            end
            public function reset(self)
                self:__init("x")
            end
        end
        class Dog
            public name: string
        end
        local c = Cat("a")
        local a = Cat.__init
        local b = c.__init
        local d = Cat["__init"]
        local e = Dog.__init
    )");

    LUAU_REQUIRE_ERROR_COUNT(5, result);
    const size_t lines[] = {7, 14, 15, 16, 17};
    for (size_t i = 0; i < 5; ++i)
    {
        const ConstructorReadByName* err = get<ConstructorReadByName>(result.errors[i]);
        REQUIRE(err);
        CHECK_EQ(result.errors[i].location.begin.line, lines[i]);
    }
    CHECK_EQ(
        "Cannot read '__init' of class 'Dog'; constructing the class with 'Dog(...)' is the only way to run it, and reading it here will raise "
        "a runtime error",
        toString(result.errors[4])
    );
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_class_instantiated_with_any_is_compatible")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        class A<T>
            v: T
        end
        class P<T, U>
            t: T
            u: U
        end
        local function f(x: A<any>, y: A<string>)
            local s: A<string> = x
            local t: A<any> = y
        end
        local a: A<string> = A { v = nil :: any }
        local function g(z: A<number>, p: P<any, number>)
            local w: A<string> = z
            local q: P<string, string> = p
        end
    )");

    // `any` suppresses only its own argument's mismatch.
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    REQUIRE(get<TypeMismatch>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 14);
    REQUIRE(get<TypeMismatch>(result.errors[1]));
    CHECK_EQ(result.errors[1].location.begin.line, 15);
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_class_value_against_its_object_is_said_in_words")
{
    CHECKS_WORDING_WITHOUT_HELPFUL_SUBTYPING_ERRORS();
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        class Box<T>
            v: T
        end
        local b = Box { v = 1 }
        local c: class<Box<number>> = b
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("Expected this to be the class 'Box', but got an object of class 'Box<number>' instead", toString(result.errors[0]));
}

// Luwu Traits (rfcs/classes/traits.md): `Self` is the receiver's class for a receiver from another module or from a call.
// Both get their type after constraint generation.
TEST_CASE_FIXTURE(ClassesFixture, "qualified_class_methods_of_an_unsolved_receiver_have_its_class_for_self")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuauExportValueTypecheck, true},
    };

    fileResolver.source["game/A"] = R"(
        export trait Json
            scoped function decode(Self, text: string): Self
                return Self:Json:decode(text)
            end

            function parse(Self, text: string): Self
                return Self:parse(text)
            end
        end

        export class Agent implements Json
            public id: string?
        end
    )";

    fileResolver.source["game/B"] = R"(
        local A = require(game.A)
        local function agent()
            return A.Agent
        end

        local decoded = A.Agent:A.Json:decode("{}")
        local parsed = A.Agent:A.Json:parse("{}")
        local called = agent():A.Json:decode("{}")
        local imported = A.Agent
        local aliased = imported:A.Json:parse("{}")
        local id = decoded.id
    )";

    CheckResult result = getFrontend().check("game/B");
    LUAU_REQUIRE_NO_ERRORS(result);

    ModulePtr b = getFrontend().moduleResolver.getModule("game/B");
    REQUIRE(b);
    for (const char* name : {"decoded", "parsed", "called", "aliased"})
    {
        std::optional<TypeId> ty = lookupName(b->getModuleScope(), name);
        REQUIRE(ty);
        CHECK_EQ(toString(*ty), "Agent");
    }
}

TEST_CASE_FIXTURE(ClassesFixture, "uninstantiable_class_is_not_constructed_by_another_class_of_the_same_name")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuauExportValueTypecheck, true},
    };

    fileResolver.source["game/A"] = R"(
        export class Node
            public v: number
        end
    )";

    fileResolver.source["game/B"] = R"(
        class Node
            public v: number
            private function __init(self, v: number)
                self.v = v
            end
            public function other(self)
                local Other = require(game.A).Node
                local Node = Other
                return Node { v = 1 }
            end
        end
        return Node
    )";

    CheckResult result = getFrontend().check("game/B");
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<UninstantiableClass>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "typeof_class_hint_only_names_a_type_that_resolves_here")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuauExportValueTypecheck, true},
    };

    fileResolver.source["game/A"] = R"(
        export class Node
            public v: number
        end
    )";

    fileResolver.source["game/B"] = R"(
        local A = require(game.A)
        local x: typeof(A.Node) = A.Node
        class Local
            public v: number
        end
        local L = Local
        local z: typeof(L) = L
    )";

    CheckResult result = getFrontend().check("game/B");
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ("Use 'class<T>', where T is the type of 'Node' objects, instead of 'typeof(A.Node)' to get the class of 'Node'", toString(result.errors[0]));
    CHECK_EQ("Use 'class<Local>' instead of 'typeof(L)' to get the class of 'Local'", toString(result.errors[1]));
}

TEST_CASE_FIXTURE(ClassesFixture, "annotate_writes_generic_class_type_arguments")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    std::string annotated = decorateWithTypes(R"(
class A<T>
    v: T
end
local a: A<number> = A { v = 1 }
local n = a
)");

    CHECK_MESSAGE(annotated.find("local n:A<number> =") != std::string::npos, annotated);
}

TEST_CASE_FIXTURE(ClassesFixture, "instance_method_through_the_class_value")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
        class Bag
            public n: number
            public function add(self, k: number): number return self.n + k end
            private function secret(self): number return self.n end
            public function peek(b: Bag): number return Bag.secret(b) end
        end
        class Dog
            public n: number
        end
        local b = Bag { n = 1 }
        local x = Bag.add(b, 2)
        local f = Bag.add
        local y: number = f(b, 3)
        local wrong = Bag.add(Dog { n = 1 }, 2)
        local hidden = Bag.secret(b)
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ("number", toString(requireType("x")));
    CHECK_EQ("(Bag, number) -> number", toString(requireType("f")));

    const TypeMismatch* tm = get<TypeMismatch>(result.errors[0]);
    REQUIRE(tm);
    CHECK_EQ(result.errors[0].location.begin.line, 14);
    CHECK_EQ("Bag", toString(tm->wantedType));
    CHECK_EQ("Dog", toString(tm->givenType));

    REQUIRE(get<PrivatePropertyAccess>(result.errors[1]));
    CHECK_EQ(result.errors[1].location.begin.line, 15);
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_instance_method_through_the_class_value")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    // Nothing instantiates the class's `T` when the method is read through the class value, so the
    // method is generic over it.
    CheckResult result = check(R"(
        class Box<T>
            public v: T
            public function get(self): T return self.v end
        end
        local b: Box<number> = Box { v = 1 }
        local s: Box<string> = Box { v = "x" }
        local n = Box.get(b)
        local str = Box.get(s)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("number", toString(requireType("n")));
    CHECK_EQ("string", toString(requireType("str")));
}

TEST_CASE_FIXTURE(ClassesFixture, "table_shape_intersected_with_nominal_types_provides_its_properties")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};

    // Each nominal part is checked for the property, but a table shape intersected with the parts gives it to all of them
    auto result = check(R"(
class Cat(public name: string) end
class Dog(public age: number) end

local function label(d: Duration & { label: string }): string
    return d.label
end

local function extra(p: (Cat | Dog) & { extra: number }): number
    return p.extra
end

local function name(p: Cat | Dog)
    return p.name
end
    )");

    // Only `name` reports: without a shape, every member of a union of objects needs the property
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    const MissingUnionProperty* missing = get<MissingUnionProperty>(result.errors[0]);
    REQUIRE(missing);
    CHECK_EQ(missing->key, "name");
    REQUIRE_EQ(missing->missing.size(), 1);
    CHECK_EQ(toString(missing->missing[0]), "Dog");
}

// Luwu Destructuring (rfcs/destructuring.md): a positional pattern on an object reads its primary constructor's fields
TEST_CASE_FIXTURE(ClassesFixture, "positional_destructuring_binds_the_primary_constructors_fields")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}, {FFlag::LuwuGenericNominals, true}};
    CheckResult result = check(R"(
class Cat(name: string, age: number) end
class Box<T>(item: T, count: number) end
class Dog(barks: boolean) end
class Frame(name, size)
    public size: number
    public name: string
end

const .(cat_name, cat_age) = Cat("Taz", 12)
const .(item) = Box("hello", 2)
const .(frame_name, frame_size) = Frame("f", 2)
const .[a, b] = { "hi", "there" }
local function first(v: Cat | Dog)
    const .(f) = v
    return f
end
local either = first(Dog(true))
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("cat_name")), "string");
    CHECK_EQ(toString(requireType("cat_age")), "number");
    CHECK_EQ(toString(requireType("item")), "string");
    CHECK_EQ(toString(requireType("frame_name")), "string");
    CHECK_EQ(toString(requireType("frame_size")), "number");
    CHECK_EQ(toString(requireType("a")), "string");
    CHECK_EQ(toString(requireType("either")), "boolean | string");
}

// Luwu Destructuring (rfcs/destructuring.md): code that reads a `never` can't run. Its positions aren't reported.
TEST_CASE_FIXTURE(ClassesFixture, "positions_of_never")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};
    LUAU_REQUIRE_NO_ERRORS(check(R"(
local function f(nothing: never)
    const .(first) = nothing
    return first, nothing.1
end
    )"));
}

// Luwu Destructuring (rfcs/destructuring.md): `x.1` reads a position, and only objects have positions
TEST_CASE_FIXTURE(ClassesFixture, "positions_are_read_from_objects_only")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};
    CheckResult result = check(R"(
class Cat(name: string, age: number) end
const cat = Cat("Nanuk", 2)
const name = cat.1
const age = cat.2
const list = { "a", "b" }
const wrong = list.1
const .(also) = list
const .[fine] = list
local function anything(x: any)
    return x.1
end
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(toString(requireType("name")), "string");
    CHECK_EQ(toString(requireType("age")), "number");
    CHECK_EQ(toString(requireType("fine")), "string");
    const PositionalDestructuring* read = get<PositionalDestructuring>(result.errors[0]);
    REQUIRE(read);
    CHECK(read->notObject);
    CHECK(!read->inPattern);
    CHECK_EQ(result.errors[0].location.begin.line, 6);
    const PositionalDestructuring* pattern = get<PositionalDestructuring>(result.errors[1]);
    REQUIRE(pattern);
    CHECK(pattern->notObject);
    CHECK(pattern->inPattern);
}

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a read past the last
// position lists the positions objects have, whether a primary constructor or `position(n)` gave them
TEST_CASE_FIXTURE(ClassesFixture, "missing_positions_list_the_positions_objects_have")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNamelessFields, true},
    };
    CheckResult result = check(R"(
class Cat(name: string, age: number) end
class C
    public position(1) a = 100
    public position(2) b = 200
end
local cat = Cat("Nanuk", 2)
local o = C {}
print(cat.3, o.3)
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    const PositionalDestructuring* fromConstructor = get<PositionalDestructuring>(result.errors[0]);
    REQUIRE(fromConstructor);
    CHECK(toString(result.errors[0]).find("its objects have positions .1 ('name') and .2 ('age')") != std::string::npos);
    const PositionalDestructuring* fromFields = get<PositionalDestructuring>(result.errors[1]);
    REQUIRE(fromFields);
    CHECK(toString(result.errors[1]).find("its objects have positions .1 ('a') and .2 ('b')") != std::string::npos);
}

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a class's positions are its
// primary constructor's parameters unless it says otherwise, and a refined object keeps them
TEST_CASE_FIXTURE(ClassesFixture, "declared_positions_type_reads_and_writes")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};
    CheckResult result = check(R"(
class FileNotFound(position(none) context: { value: string }, position(2) reason: string?)
    position(1) path: string = context.value
end
class Pos
    public position(1) name: string
    public position(2) age: number
    public function __init(self, name: string, age: number)
        self.name = name
        self.age = age
    end
end
const err = FileNotFound({ value = "/a" }, "gone")
const .(path, reason) = err
const pos = Pos("Taz", 12)
const name = pos.1
if pos.1 == "Taz" then pos.1 = "Nanuk" end
const age = pos.2
pos.2 = 13
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("path")), "string");
    CHECK_EQ(toString(requireType("reason")), "string?");
    CHECK_EQ(toString(requireType("name")), "string");
    CHECK_EQ(toString(requireType("age")), "number");
}

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a positional write is checked
// like a write to the field's name
TEST_CASE_FIXTURE(ClassesFixture, "positional_writes_check_the_value_and_const_fields")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};
    CheckResult result = check(R"(
class Cat(public const name: string, public age: number | string) end
const cat = Cat("Taz", 12)
cat.1 = "Nanuk"
cat.2 = true
cat.2 = "twelve"
function renumber(other: Cat)
    while other.2 ~= 12 do end
    other.2 = "thirteen"
    return other.2
end
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    const ConstPropertyAssignment* constant = get<ConstPropertyAssignment>(result.errors[0]);
    REQUIRE(constant);
    CHECK_EQ(constant->key, "name");
    CHECK_EQ(result.errors[0].location.begin.line, 3);
    CHECK(get<TypeMismatch>(result.errors[1]));
    CHECK_EQ(result.errors[1].location.begin.line, 4);
    // the write ends what the test on `other.2` refined
    CHECK(toString(requireType("renumber")).find("string") != std::string::npos);
}

// Luwu bundles: `b.1 = value` is reported like `b[1] = value`, once
TEST_CASE_FIXTURE(BuiltinsFixture, "positional_writes_to_bundles_are_errors")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };
    CheckResult result = check(R"(
        --!strict
        const b = bundle.pack(1, 2)
        b.1 = 2
        b[1] = 2
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    for (const TypeError& error : result.errors)
    {
        const PropertyAccessViolation* violation = get<PropertyAccessViolation>(error);
        REQUIRE(violation);
        CHECK_EQ(violation->context, PropertyAccessViolation::CannotWrite);
    }
}

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a class value's positions
// are its `static` fields', the positions a trait gives go where their placement puts them, and a POD constructor's table
// may give positions as array items
TEST_CASE_FIXTURE(ClassesFixture, "positions_on_class_values_traits_and_pod_tables")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNamelessFields, true},
    };
    CheckResult result = check(R"(
class Feline(name: string)
    static position(1) kind = "Feline"
    static position(2) legs = 4
end
const kind = Feline.1
const .(k, legs) = Feline
trait Furry
    final position(3) meow = true
    inherit(classes) position(1) family = "felid"
end
class Kitten implements Furry
    position(1) name: string
    position(2) color: string
end
const meow = Kitten { name = "Taz", color = "orange" }.3
const family = Kitten.1
class Edge
    1: string
    2: number
end
const edge = Edge { "a", 3 }
const first = edge.1
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("kind")), "string");
    CHECK_EQ(toString(requireType("legs")), "number");
    CHECK_EQ(toString(requireType("meow")), "boolean");
    CHECK_EQ(toString(requireType("family")), "string");
    CHECK_EQ(toString(requireType("first")), "string");
}

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): a class implementing a trait
// has each field the trait expects at a position at that position
TEST_CASE_FIXTURE(ClassesFixture, "trait_expected_positions_are_checked")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}, {FFlag::LuwuTraits, true}};
    CheckResult result = check(R"(
trait Row
    expect position(1) id: string
end
class CsvRow implements Row
    id: string
end
class Good(id: string) implements Row end
    )");

    // one on the trait in the `implements` list, one on the field
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 4);
    CHECK_EQ(result.errors[1].location.begin.line, 5);
    for (const TypeError& error : result.errors)
    {
        const GenericError* generic = get<GenericError>(error);
        REQUIRE(generic);
        CHECK(generic->message.find("'id'") != std::string::npos);
        CHECK(generic->message.find("position 1") != std::string::npos);
    }
}

// Luwu Destructuring (rfcs/destructuring.md): a position read is refined like a property, until a field of the object is
// written: the position reads one of its fields
TEST_CASE_FIXTURE(ClassesFixture, "position_tests_refine_until_a_field_write")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};
    CheckResult result = check(R"(
class Cat(public name: string?)
end
local function rename(c: Cat)
    if c.1 then
        local before: string = c.1
        c.name = nil
        local after: string = c.1
    end
end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 7);
}

// Luwu Destructuring (rfcs/destructuring.md): a test of a position narrows it in an if-else expression's branches and on the
// right side of `and`, which are checked in scopes the condition's reads aren't in
TEST_CASE_FIXTURE(ClassesFixture, "position_tests_refine_in_if_else_expressions_and_and_chains")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};
    CheckResult result = check(R"(
class Cat(public name: string?, public age: number?)
end
local function describe(c: Cat): string
    local name: string = if c.1 then c.1 else ""
    local fallback: string = if not c.1 then "" else c.1
    if c.2 and c.1 then
        local both: string = c.1
        local age: number = c.2
    end
    return name .. fallback
end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "positional_destructuring_needs_a_primary_constructor_with_that_position")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};
    CheckResult result = check(R"(
class Pod
    x: number = 0
end
class Custom
    x: number
    function __init(self, x: number)
        self.x = x
    end
end
class Cat(name: string, age: number) end

const .(p1, p2) = Pod()
const .(c1) = Custom(1)
const .(n, a, extra) = Cat("Taz", 12)
    )");

    // one error per pattern on a class without a primary constructor, at its first element
    LUAU_REQUIRE_ERROR_COUNT(3, result);
    for (const TypeError& error : result.errors)
        REQUIRE(get<PositionalDestructuring>(error));

    CHECK_EQ(result.errors[0].location.begin.line, 12);
    CHECK_FALSE(get<PositionalDestructuring>(result.errors[0])->positions);
    CHECK_EQ(result.errors[1].location.begin.line, 13);
    CHECK_EQ(result.errors[2].location.begin.line, 14);
    CHECK_EQ(get<PositionalDestructuring>(result.errors[2])->position, 2);
    CHECK_EQ(get<PositionalDestructuring>(result.errors[2])->positions->size(), 2);
}

// Luwu Destructuring (rfcs/destructuring.md): reading a position of `unknown`, or of a union where some options have
// positions, suggests narrowing the value instead of indexing it
TEST_CASE_FIXTURE(ClassesFixture, "positional_read_of_unknown_suggests_narrowing")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};
    CheckResult result = check(R"(
class Cat(name: string, age: number) end
local holder: { value: unknown } = { value = Cat("Taz", 12) }
local first = holder.value.1
local function pick(c: Cat | string)
    return c.1
end
local list = { 1, 2 }
local item = list.1
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    const PositionalDestructuring* unknownRead = get<PositionalDestructuring>(result.errors[0]);
    REQUIRE(unknownRead);
    CHECK(unknownRead->needsNarrowing);
    CHECK_EQ(unknownRead->valueName, "holder.value");

    const PositionalDestructuring* unionRead = get<PositionalDestructuring>(result.errors[1]);
    REQUIRE(unionRead);
    CHECK(unionRead->needsNarrowing);
    CHECK_EQ(unionRead->className, "string");

    const PositionalDestructuring* tableRead = get<PositionalDestructuring>(result.errors[2]);
    REQUIRE(tableRead);
    CHECK_FALSE(tableRead->needsNarrowing);
}

TEST_CASE_FIXTURE(ClassesFixture, "positional_destructuring_respects_private_fields")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};
    CheckResult result = check(R"(
class Key(public label: string, private secret: string)
    public function both(self): string
        const .(l, s) = self
        return l .. s
    end
end

const .(label, secret) = Key("a", "b")
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    REQUIRE(get<PrivatePropertyAccess>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 8);
}

TEST_CASE_FIXTURE(ClassesFixture, "glob_destructuring_lists_the_members_the_code_can_read")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};
    CheckResult result = check(R"(
class Key(public label: string, private secret: string)
    public function both(self)
        const .{ * } = self
    end
end

const .{ * } = Key("a", "b")
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    for (const TypeError& error : result.errors)
    {
        const GlobDestructure* glob = get<GlobDestructure>(error);
        REQUIRE(glob);
        bool insideClass = error.location.begin.line == 3;
        CHECK_EQ(glob->replacement(), insideClass ? ".{ both, label, secret }" : ".{ both, label }");
        CHECK_EQ(toString(error).find("secret") != std::string::npos, insideClass);
    }
}

TEST_CASE_FIXTURE(ClassesFixture, "glob_destructuring_by_position_lists_the_positions_the_code_can_read")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};

    auto replacement = [&](const std::string& pattern)
    {
        CheckResult result = check(
            "class Key(public name: string, public age: number, private secret: string)\nend\nconst " + pattern + " = Key(\"a\", 1, \"b\")\n"
        );
        LUAU_REQUIRE_ERROR_COUNT(1, result);
        const GlobDestructure* glob = get<GlobDestructure>(result.errors[0]);
        REQUIRE(glob);
        return glob->replacement();
    };

    CHECK_EQ(replacement(".(*)"), ".(name, age)");
    CHECK_EQ(replacement(".[*]"), ".(name, age)");
    CHECK_EQ(replacement(".(first, *)"), "age");
    CHECK_EQ(replacement(".{ * }"), ".{ age, name }");
}

TEST_CASE_FIXTURE(ClassesFixture, "typing_positional_destructuring")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};
    const char* before = "class Cat(name: string, age: number) end\nlocal cats = { Cat(\"Taz\", 12) }\n";
    const char* after = "\nlocal unrelated = 1\nprint(unrelated + 1)\n";

    checkTypewriting(*this, before, "const .(name, age) = Cat(\"Taz\", 12)", after);
    checkTypewriting(*this, before, "local cat.(name, age: number) = Cat(\"Taz\", 12)", after);
    checkTypewriting(*this, before, "for _, .(name, age) in cats do\n    print(name, age)\nend", after);
}

TEST_CASE_FIXTURE(ClassesFixture, "typing_positions_array_patterns_and_bracket_keys")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuDestructuring, true}};
    const char* before = "class Cat(name: string, age: number) end\nlocal cat = Cat(\"Taz\", 12)\nlocal list = { \"a\", \"b\" }\n";
    const char* after = "\nlocal unrelated = 1\nprint(unrelated + 1)\n";

    checkTypewriting(*this, before, "print(cat.1, cat.2)", after);
    checkTypewriting(*this, before, "const .[first, second] = list", after);
    checkTypewriting(*this, before, "const .{[1] as head} = list", after);
    checkTypewriting(*this, before, "const .{2 as age} = cat", after);
    checkTypewriting(*this, before, "for _, .[x, y] in { list } do\n    print(x, y)\nend", after);
}

// Luwu: a callee with one `__call` signature is called like a function type, so a call with a wrong argument reports
// that argument and still gives the signature's return type. Upstream resolves it like an overload set.
TEST_CASE_FIXTURE(ClassesFixture, "a_misargued_single_call_signature_keeps_its_return_type")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    auto result = check(R"(
class Cat
    name: string
    function __init(self, name: string)
        self.name = name
    end
end

local cat = Cat(1)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(Location{{8, 16}, {8, 17}}, result.errors[0].location);
    CHECK_EQ("Cat", toString(requireType("cat")));
}

// Luwu: the same for a table with a single `__call`
TEST_CASE_FIXTURE(BuiltinsFixture, "a_misargued_single_call_metamethod_keeps_its_return_type")
{
    auto result = check(R"(
type Dog = { name: string }
local Dogs = setmetatable({}, { __call = function(_, name: string): Dog return { name = name } end })
local dog = Dogs(2)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(Location{{3, 17}, {3, 18}}, result.errors[0].location);
    CHECK_EQ("Dog", toString(requireType("dog")));
}

TEST_CASE_FIXTURE(ClassesFixture, "declared_class_types")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    CheckResult result = check(R"(
        --!strict
        local function name(p: Path): string
            return p:join("x").raw
        end

        local Path = (nil :: any) :: class<Path>
        local p = Path("a")
        local q = Path("a", "/")
        local r = Path.cwd()
        local s: string = tostring(q)

        do
            class type Path(public raw: string, public sep = string)
                public function join(self, other: string): Path
                public function cwd(): Path
                public function __tostring(self): string
                public function parent(self, levels = number): Path
            end
        end

        local up = p:parent()
        local further = p:parent(2)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("p")), "Path");
    CHECK_EQ(toString(requireType("r")), "Path");
}

TEST_CASE_FIXTURE(ClassesFixture, "declare_class_declares_the_class_value")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    // `declare` declares a value: the class an embedder provides, along with its type
    CheckResult result = check(R"(
        --!strict
        declare class Semver(public const major: number, private minor: number)
            public function bump(self): Semver
        end

        local version = Semver(1, 2)
        local major: number = version.major
        local next: Semver = version:bump()
        version.major = 3
        local wrong = Semver("a", 2)
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(toString(result.errors[0]).find("constant") != std::string::npos);
    CHECK(result.errors[1].location.begin.line == 10);
}

TEST_CASE_FIXTURE(ClassesFixture, "declare_trait_declares_the_trait_value")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuTraits, true},
    };

    // `declare trait` is the trait and its type; `trait type` is the type alone
    CheckResult result = check(R"(
        --!strict
        declare trait Named
            expect name: string
        end

        trait type Titled
            expect title: string
        end

        local named: trait<Named> = Named
        local titled = Titled
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<UnknownSymbol>(result.errors[0]));
    CHECK(result.errors[0].location.begin.line == 11);
}

TEST_CASE_FIXTURE(ClassesFixture, "exported_trait_types_coexist_with_return")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuauExportValueTypecheck, true},
    };

    fileResolver.source["game/A"] = R"(
        --!strict
        export trait type Named
            expect name: string
        end

        declare Named: trait<Named>

        return { Named = Named }
    )";

    fileResolver.source["game/B"] = R"(
        --!strict
        local traits = require(game.A)
        local named: trait<traits.Named> = traits.Named
        local titled = traits.Titled
    )";

    CheckResult result = getFrontend().check("game/B");
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(result.errors[0].location.begin.line == 4);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_type_declares_no_value")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    // `class type` is the type alone: objects come from elsewhere, and there's no class to call
    CheckResult result = check(R"(
        --!strict
        class type Path(public raw: string)
        end

        local function name(p: Path): string
            return p.raw
        end

        local p = Path("a")
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<UnknownSymbol>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "declared_classes_say_what_typeof_gives")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    // Luwu Declare Statements (rfcs/declare-statements.md): `__type` is what `typeof` gives for the objects, written the way
    // an embedder names its class, and it isn't a field
    CheckResult result = check(R"(
        --!strict
        declare class Path
            __type = "@std/fs/path.Path"
            const raw: string
        end

        class type FileSize
            __type = "seal.FileSize"
            bytes: number
        end

        declare class Bad1
            __type = "Bad1"
        end

        declare class Bad2
            __type = "@std/fs/.Bad2"
        end

        declare class Bad3
            __type = "seal.Other"
        end

        declare class Bad4
            __type: string
        end

        local p = Path { raw = "a" }
        local t = p.__type
    )");

    LUAU_REQUIRE_ERROR_COUNT(5, result);
    CHECK_EQ(result.errors[0].location.begin.line, 13);
    CHECK(toString(result.errors[0]).find("namespace, '.' and the class's name") != std::string::npos);
    CHECK_EQ(result.errors[1].location.begin.line, 17);
    CHECK_EQ(result.errors[2].location.begin.line, 21);
    CHECK(toString(result.errors[2]).find("ends in 'Other', but the class is 'Bad3'") != std::string::npos);
    CHECK_EQ(result.errors[3].location.begin.line, 25);
    CHECK(toString(result.errors[3]).find("as a string") != std::string::npos);
    // `__type` isn't a field
    CHECK_EQ(result.errors[4].location.begin.line, 29);
}

TEST_CASE_FIXTURE(ClassesFixture, "classes_with_bodies_cant_set_typeof")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    CheckResult result = check(R"(
        class Path
            __type = "seal.Path"
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<SyntaxError>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "exported_class_types_coexist_with_return")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuauExportValueTypecheck, true},
    };

    fileResolver.source["game/A"] = R"(
        --!strict
        export class type Semver(public const major: number, public const minor: number)
        end

        export class type Versioned
            version: Semver
        end

        declare Semver: class<Semver>

        return { Semver = Semver }
    )";

    // Exported class types are types, so the module returns a value alongside them
    fileResolver.source["game/B"] = R"(
        --!strict
        local versions = require(game.A)
        local version: versions.Semver = versions.Semver(1, 2)
        local major: number = version.major
        local item: versions.Versioned? = nil
        local wrong = versions.Semver("a", 2)
        local missing = versions.Versioned
    )";

    CheckResult result = getFrontend().check("game/B");
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(result.errors[0].location.begin.line == 6);
    CHECK(result.errors[1].location.begin.line == 7);
}

TEST_CASE_FIXTURE(ClassesFixture, "declaring_classes_is_typed_without_cascades")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    const char* after = "\nlocal unrelated = 1\nprint(unrelated)\n";
    checkTypewriting(*this, "", "declare class Semver(public major: number)\n    public function bump(self): Semver\nend", after);
    checkTypewriting(*this, "", "class type Path(public raw: string)\nend", after);

    // Mixing `declare class` with `class type` reports one parse error that stays up while the body is typed
    checkTypewriting(*this, "", "declare class type Cat\n    name: string\nend", after, {"the type alone"});
    checkTypewriting(*this, "", "export declare class type Cat\n    name: string\nend", after, {"the type alone"});
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};
    checkTypewriting(*this, "", "export declare trait type Pet\n    name: string\nend", after, {"the type alone"});
}

TEST_CASE_FIXTURE(ClassesFixture, "declared_class_construction_and_access")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    CheckResult result = check(R"(
        --!strict
        class type Point
            x: number
            y = number
        end

        class type Counter
            private count: number
            public function __init(self, start: number)
            public function bump(self): number
        end

        local P = (nil :: any) :: class<Point>
        local a = P({ x = 1 })
        local b = P({ x = 1, y = 2 })

        local C = (nil :: any) :: class<Counter>
        local c = C(1)
        local n: number = c:bump()

        local missing = P({ y = 2 })
        local wrong = C("one")
        local hidden = c.count
    )");

    // `x` has no default, `start` is a number, and `count` is private
    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ(result.errors[0].location.begin.line, 21);
    CHECK_EQ(result.errors[1].location.begin.line, 22);
    CHECK_EQ(result.errors[2].location.begin.line, 23);
    CHECK(get<TypeMismatch>(result.errors[1]));
    CHECK_EQ(toString(result.errors[2]), "Field 'count' of class 'Counter' is private; accessing it here will raise a runtime error");
}

TEST_CASE_FIXTURE(ClassesFixture, "declared_class_has_no_value")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    CheckResult result = check(R"(
        --!strict
        class type Path
            raw: string
        end
        local p = Path({ raw = "a" })
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    UnknownSymbol* unknown = get<UnknownSymbol>(result.errors[0]);
    REQUIRE(unknown);
    CHECK_EQ(unknown->name, "Path");
}

TEST_CASE_FIXTURE(ClassesFixture, "declared_classes_are_scoped_like_types")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    fileResolver.source["game/A"] = R"(
        --!strict
        export class type Path(raw: string)
            function join(self, other: string): Path
        end
        class type Hidden
            name: string
        end
        return {} :: { Path: class<Path>, cwd: () -> Path }
    )";
    fileResolver.source["game/B"] = R"(
        --!strict
        local path = require(game.A)
        local p: path.Path = path.Path("a")
        local q: path.Path = path.cwd():join("b")
        type H = path.Hidden
    )";

    CheckResult result = getFrontend().check("game/B");
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    UnknownSymbol* hidden = get<UnknownSymbol>(result.errors[0]);
    REQUIRE(hidden);
    CHECK_EQ(hidden->name, "path.Hidden");

    LUAU_REQUIRE_NO_ERRORS(getFrontend().check("game/A"));
}TEST_CASE_FIXTURE(ClassesFixture, "declared_generic_class")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};
    ScopedFastFlag luwuGenericNominals{FFlag::LuwuGenericNominals, true};

    CheckResult result = check(R"(
        --!strict
        class type List<T>(items: { T })
            function get(self, index: number): T
            function push(self, value: T)
            function map<U>(self, f: (T) -> U): List<U>
            function empty<V>(): List<V>
        end

        local List = (nil :: any) :: class<List>
        local numbers = List({ 1, 2, 3 })
        local first = numbers:get(1)
        numbers:push(4)
        local strings = numbers:map(function(n) return tostring(n) end)
        local s = strings:get(1)
        local annotated: List<string> = strings
        local none = List.empty()

        numbers:push("five")
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 18);
    CHECK_EQ(toString(requireType("numbers")), "List<number>");
    CHECK_EQ(toString(requireType("first")), "number");
    CHECK_EQ(toString(requireType("strings")), "List<string>");
    CHECK_EQ(toString(requireType("s")), "string");
}

TEST_CASE_FIXTURE(ClassesFixture, "isinstance_refines_to_a_declared_class")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    CheckResult result = check(R"(
        --!strict
        class type Path
            raw: string
        end

        local Path = (nil :: any) :: class<Path>

        local function describe(x: Path | string): string
            if class.isinstance(x, Path) then
                return x.raw
            end
            return x
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "isinstance_refines_to_an_imported_declared_class")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};

    fileResolver.source["game/A"] = R"(
        --!strict
        export class type Path
            raw: string
        end
        return {} :: { Path: class<Path> }
    )";
    fileResolver.source["game/B"] = R"(
        --!strict
        local path = require(game.A)

        local function describe(x: path.Path | string): string
            if class.isinstance(x, path.Path) then
                return x.raw
            end
            return x
        end

        local function onlyPaths(x: unknown): string?
            if class.isinstance(x, path.Path) then
                return x.raw
            end
            return nil
        end
    )";

    LUAU_REQUIRE_NO_ERRORS(getFrontend().check("game/B"));
}

TEST_CASE_FIXTURE(ClassesFixture, "declared_trait_types")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        --!strict
        trait type Named
            expect public name: string
        end

        trait type Greeter needs Named
            expect public function speak?(self): string
            private secret: number
            public function greet(self): string
        end

        local function hello(g: Greeter): string
            local n: string = g.name
            local s = g.speak
            local hidden = g.secret
            return g:greet()
        end

        local Greeter = (nil :: any) :: trait<Greeter>
        local greet = Greeter.greet
    )");

    // `secret` is private
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 15);
    // an implementing class may leave `speak` out
    CHECK_EQ(toString(requireTypeAtPosition({14, 25})), "((Greeter) -> string)?");
}

TEST_CASE_FIXTURE(ClassesFixture, "optional_expected_functions_may_be_nil_through_the_trait")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        --!strict
        trait Greeter
            expect function speak?(self): string
            function greet(self): string
                if self.speak then
                    return self:speak()
                end
                return "..."
            end
            function shout(self): string
                return self:speak()
            end
        end

        class Cat implements Greeter
            function speak(self): string return "meow" end
        end
        class Rock implements Greeter end

        local function f(g: Greeter, c: Cat, r: Rock)
            local a = g.speak
            local b = c.speak
            local d = r.speak
        end
    )");

    // `shout` calls `speak` without checking that the class has it
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 11);
    CHECK_EQ(toString(requireTypeAtPosition({21, 25})), "((Greeter) -> string)?");
    CHECK_EQ(toString(requireTypeAtPosition({22, 25})), "(Cat) -> string");
    CHECK_EQ(toString(requireTypeAtPosition({23, 25})), "((Greeter) -> string)?");
}

TEST_CASE_FIXTURE(ClassesFixture, "classes_implement_declared_traits")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        --!strict
        trait type Greeter
            expect public name: string
            public function greet(self): string
        end

        class type Robot implements Greeter
            public name: string
            public serial: number
        end

        local Greeter = (nil :: any) :: trait<Greeter>

        class Cat implements Greeter
            public name = "c"
        end

        class Rock implements Greeter
            public weight = 1
        end

        local function robot(r: Robot): Greeter
            local s: string = r:greet()
            return r
        end

        local cat: Greeter = Cat()

        local function f(x: unknown)
            if class.implements(x, Greeter) then
                local refined = x
            end
        end

        -- the annotation names the trait, whatever the local is called
        const G: trait<Greeter> = Greeter
        class Dog implements G end
    )");

    // Rock doesn't have the `name` Greeter expects, and neither does Dog
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 18);
    CHECK_EQ(result.errors[1].location.begin.line, 37);
    CHECK_EQ(toString(requireTypeAtPosition({31, 32})), "Greeter");
}

TEST_CASE_FIXTURE(ClassesFixture, "declared_traits_are_scoped_like_types")
{
    ScopedFastFlag luwuDeclareStatements{FFlag::LuwuDeclareStatements, true};
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    fileResolver.source["game/A"] = R"(
        --!strict
        export trait type Greeter
            expect public name: string
            public function greet(self): string
        end
        trait type Hidden
            public function hide(self)
        end
        return {} :: { Greeter: trait<Greeter> }
    )";
    fileResolver.source["game/B"] = R"(
        --!strict
        local a = require(game.A)
        local function hello(g: a.Greeter): string
            return g:greet() .. g.name
        end
        class Cat implements a.Greeter
            public name = "c"
        end
        local g: a.Greeter = Cat()
        type H = a.Hidden
    )";

    CheckResult result = getFrontend().check("game/B");
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    UnknownSymbol* hidden = get<UnknownSymbol>(result.errors[0]);
    REQUIRE(hidden);
    CHECK_EQ(hidden->name, "a.Hidden");
}

TEST_CASE_FIXTURE(ClassesFixture, "class_of_a_generic_class_without_type_arguments")
{
    ScopedFastFlag luwuGenericNominals{FFlag::LuwuGenericNominals, true};

    CheckResult result = check(R"(
        --!strict
        class Box<T>(public value: T)
            public function get(self): T
                return self.value
            end
        end

        local B: class<Box> = Box
        local b = B("s")
        local s = b:get()
        local specific: class<Box<number>> = Box
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("b")), "Box<string>");
    CHECK_EQ(toString(requireType("s")), "string");
}

// Luwu Traits (rfcs/classes/traits.md)

// Luwu Traits (rfcs/classes/traits.md): a trait's value can be compared with a value of a class implementing it
TEST_CASE_FIXTURE(ClassesFixture, "a_trait_value_compares_with_an_implementing_class")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    CheckResult result = check(R"(
        trait Status
        end
        class Done implements Status
        end
        class Other
        end

        local status: Status = Done()
        local done = Done()
        local a = status == done
        local b = done ~= status
        local c = done == Other()
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 12);
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_members_are_the_implementing_class_members")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Greeter
            expect name: string
            greeting = "hello"
            function greet(self): string
                return self.greeting .. ", " .. self.name
            end
        end

        class Cat implements Greeter
            name = "whiskers"
        end

        local function welcome(g: Greeter): string
            return g:greet()
        end

        local c = Cat()
        local a = c:greet()
        local b = c.greeting
        local w = welcome(c)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("string", toString(requireType("a")));
    CHECK_EQ("string", toString(requireType("b")));
    CHECK_EQ("string", toString(requireType("w")));
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_needs_are_implied_and_private_members_stay_private")
{
    ScopedFastFlag _[2]{{FFlag::LuwuTraits, true}, {FFlag::LuwuDefaultArguments, true}};

    CheckResult result = check(R"(
        trait Item(category: string, count = 0)
            expect name: string
            function is_weapon(self): boolean
                return self.category == "Weapon"
            end
        end

        trait Tool needs Item
            expect private model: string
            expect public function equipped?(self)
            private is_equipped = false
            public function toggle(self): boolean
                self.is_equipped = not self.is_equipped
                if self.equipped then
                    self:equipped()
                end
                return self.is_equipped
            end
        end

        trait Gun needs Tool
            expect public const beamtype: "Las" | "Particle"
        end

        class Rifle implements Gun, Item("Weapon", 1)
            public name = "rifle"
            private model: string = "m"
            public const beamtype = "Particle"
            public function peek(self): boolean
                return self.is_equipped
            end
        end

        local r = Rifle()
        local w = r:is_weapon()
        local t = r:toggle()
        local e = r.equipped
        local hidden = r.is_equipped
    )");

    // the only error is reading the trait's private field from outside the class
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<PrivatePropertyAccess>(result.errors[0]));
    CHECK_EQ("boolean", toString(requireType("w")));
    CHECK_EQ("boolean", toString(requireType("t")));
    // an optional expected function keeps the trait's signature, `self` included
    CHECK_EQ("((Tool) -> ())?", toString(requireType("e")));
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_function_overrides_keep_their_access")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait T
            public function shown(self) end
            private function hidden(self) end
            public function make() end
            public function kept(self) end
        end

        class A implements T
            private function shown(self) end
            public function hidden(self) end
            private function make() end
            public function kept(self) end
        end
    )");

    // each on the trait in the `implements` list, then on the class's own function
    LUAU_REQUIRE_ERROR_COUNT(6, result);
    CHECK_EQ("'hidden' must be private for 'A' to implement 'T'", toString(result.errors[0]));
    CHECK_EQ("'hidden' must be private for 'A' to implement 'T'", toString(result.errors[1]));
    CHECK_EQ(result.errors[0].location.begin.line, 8);
    CHECK_EQ(result.errors[1].location.begin.line, 10);
    CHECK_EQ("'shown' must be public for 'A' to implement 'T'", toString(result.errors[2]));
    CHECK_EQ(result.errors[3].location.begin.line, 9);
    // a function without `self` is static, so its access is checked with the class value's members
    CHECK_EQ("'make' must be public for 'A' to implement 'T'", toString(result.errors[4]));
    CHECK_EQ(result.errors[5].location.begin.line, 11);
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_final_fields_are_never_assigned")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Tagged
            final tag = "tagged"
        end

        class Owned implements Tagged
            n: number
            function __init(self)
                self.n = 1
                self.tag = "mine"
            end
        end

        local o = Owned()
        local t: string = o.tag
        o.tag = "x"
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ("'tag' is a final field of 'Owned' and can't be assigned", toString(result.errors[0]));
    CHECK_EQ("'tag' is a final field of 'Owned' and can't be assigned", toString(result.errors[1]));
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_arguments_are_checked")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag defaultArguments{FFlag::LuwuDefaultArguments, true};

    CheckResult result = check(R"(
        trait Item(category: "Weapon" | "Tool" | "Currency", max = 10)
            expect name: string
        end

        class Package(contents: { Item }) implements Item
        end

        class TooMany implements Item("Tool", 1, 2)
            name = "many"
        end

        class WrongType implements Item("Food")
            name = "food"
        end

        class Fine(n: number) implements Item("Weapon", n)
            name = "fine"
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(4, result);
    CHECK_EQ("This trait must be called: 'Item(category, max)'", toString(result.errors[0]));
    CHECK_EQ("Trait 'Item' takes 1 to 2 arguments, but 3 were given", toString(result.errors[1]));
    CHECK_EQ("'Package' is missing a field to implement 'Item':\n  • 'name: string'", toString(result.errors[2]));
    CHECK(get<TypeMismatch>(result.errors[3]));
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_default_replaces_a_nil_argument")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag defaultArguments{FFlag::LuwuDefaultArguments, true};

    CheckResult result = check(R"(
        type MaybeStatus = "Waiting" | "Done" | nil

        trait Approval(status: "Waiting" | "Done" = "Waiting")
        end

        class Forwards(status: ("Waiting" | "Done")?) implements Approval(status)
        end

        class Aliased(status: MaybeStatus) implements Approval(status)
        end

        class Restates(status: ("Waiting" | "Done")?) implements Approval((status))
            const id = 1
            status
        end

        class Annotated(status: ("Waiting" | "Done")?) implements Approval(status)
            status: "Waiting" | "Done"
        end

        class Renamed(initial: ("Waiting" | "Done")?) implements Approval(initial)
        end

        local a: "Waiting" | "Done" = Forwards(nil).status
        local b: "Waiting" | "Done" = Aliased(nil).status
        local c: "Waiting" | "Done" = Restates("Done").status
        local d: "Waiting" | "Done" = Annotated(nil).status
        local e: "Waiting" | "Done" = Renamed(nil).status
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "a_nil_trait_argument_without_a_default_is_an_error")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag defaultArguments{FFlag::LuwuDefaultArguments, true};

    CheckResult result = check(R"(
        trait Required(status: string)
        end

        trait Defaulted(status: string = "waiting")
        end

        class NoDefault(status: string?) implements Required(status)
        end

        class NotForwarded(status: string?) implements Defaulted("done")
        end

        class WrongType(count: number?) implements Defaulted(count)
        end

        local count: number = WrongType(nil).count
    )");

    std::vector<unsigned> lines;
    for (const TypeError& error : result.errors)
        lines.push_back(error.location.begin.line);

    // the parameter's field and the argument, the field, the argument, and the field a differently named parameter declares
    CHECK_EQ(lines, std::vector<unsigned>{7, 7, 10, 13, 16});
}

TEST_CASE_FIXTURE(ClassesFixture, "class_parameters_take_their_types_from_traits")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};
    ScopedFastFlag defaultArguments{FFlag::LuwuDefaultArguments, true};

    CheckResult result = check(R"(
        trait Approval(status: "Waiting" | "Done" = "Waiting", count: number)
            expect owner: string
        end
        trait Box<T>(value: T)
        end

        class Task(status, count) implements Approval(status, count)
            owner = "me"
        end
        class Renamed(initial, n) implements Approval(initial, n)
            owner = "me"
        end
        class Owned(owner) implements Approval("Done", 1)
        end
        class Defaulted(status = "Done") implements Approval(status, 1)
            owner = "me"
        end
        class Boxed(value) implements Box<number>(value)
        end
        class BoxedAs(inner) implements Box<number>(inner)
        end
        class Restated(breed)
            breed: string
        end
        class Unknown(x)
        end

        local task = Task(nil, 1)
        local taskStatus, taskCount = task.status, task.count
        local renamed = Renamed(nil, 1)
        local initial, renamedStatus = renamed.initial, renamed.status
        local owner = Owned("me").owner
        local defaulted = Defaulted("Waiting").status
        local boxed = Boxed(1).value
        local inner = BoxedAs(1).inner
        local breed = Restated("tabby").breed
        local unknown = Unknown(1).x
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("taskStatus")), "\"Done\" | \"Waiting\"");
    CHECK_EQ(toString(requireType("taskCount")), "number");
    CHECK_EQ(toString(requireType("initial")), "(\"Done\" | \"Waiting\")?");
    CHECK_EQ(toString(requireType("renamedStatus")), "\"Done\" | \"Waiting\"");
    CHECK_EQ(toString(requireType("owner")), "string");
    CHECK_EQ(toString(requireType("defaulted")), "\"Done\" | \"Waiting\"");
    CHECK_EQ(toString(requireType("boxed")), "number");
    CHECK_EQ(toString(requireType("inner")), "number");
    CHECK_EQ(toString(requireType("breed")), "string");
    CHECK_EQ(toString(requireType("unknown")), "any");
}

TEST_CASE_FIXTURE(ClassesFixture, "class_parameters_typed_by_traits_are_checked")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag defaultArguments{FFlag::LuwuDefaultArguments, true};

    CheckResult result = check(R"(
        trait Approval(status: string = "waiting", count: number)
        end
        class Task(count, status) implements Approval(status, count)
        end
        class Restated(breed)
            breed: string
        end
        class BadDefault(status = 5) implements Approval(status, 1)
        end

        Task(1, 5)
        Task(nil, "done")
        Restated(5)
        Task(1)
    )");

    std::vector<unsigned> lines;
    for (const TypeError& error : result.errors)
        lines.push_back(error.location.begin.line);
    std::sort(lines.begin(), lines.end());

    CHECK_EQ(lines, std::vector<unsigned>{8, 11, 12, 13});
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_expectations_are_checked")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait T
            expect public x: number
            expect private y: number
            expect public function f(self): number
            public final function h(self) end
        end

        class A implements T
            public x = "no"
            public y = 1
            public function h(self) end
        end
    )");

    // a member-level error is on the trait in the `implements` list, and on the class's own member
    LUAU_REQUIRE_ERROR_COUNT(6, result);
    CHECK_EQ("'h' is final in trait 'T' and can't be overridden", toString(result.errors[0]));
    CHECK_EQ("'h' is final in trait 'T' and can't be overridden", toString(result.errors[1]));
    CHECK_EQ(result.errors[1].location.begin.line, 11);
    CHECK_EQ("'y' must be private for 'A' to implement 'T'", toString(result.errors[2]));
    CHECK_EQ(result.errors[3].location.begin.line, 10);
    CHECK(get<TypeMismatch>(result.errors[4]));
    CHECK_EQ("'A' is missing a function to implement 'T':\n  • 'public function f(self: T): number'", toString(result.errors[5]));
}

TEST_CASE_FIXTURE(ClassesFixture, "value_metamethods_meet_trait_expectations")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait OwnNegation
            expect own function __unm(Self): string
        end

        trait ForwardedConcat
            expect inherit(traits) function __concat(Self, other: string): string
        end

        trait Negation needs OwnNegation, ForwardedConcat
            own function __unm(Self): string return "unm" end
            own function __concat(Self, other: string): string return other end
        end

        trait Measures
            expect inherit(classes) function __len(Self): number
        end

        class K implements Negation, Measures
            static function __len(Self): number return 1 end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_value_metamethods_keep_trait_rules")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Sized
            static final function __len(Self): number return 1 end
        end

        trait Negates
            expect trait to implement inherit(classes) function __unm(Self): number
        end

        class Box implements Sized, Negates
            static function __len(Self): number return 2 end
            static function __unm(Self): number return 3 end
        end
    )");

    // each is reported on the trait in the `implements` list and on the class member
    LUAU_REQUIRE_ERROR_COUNT(4, result);
    CHECK_EQ("'__len' is final in trait 'Sized' and can't be overridden", toString(result.errors[0]));
    CHECK_EQ("Class 'Box' can't provide '__unm': only traits that need 'Negates' can", toString(result.errors[2]));
}

TEST_CASE_FIXTURE(ClassesFixture, "traits_may_expect_the_same_member")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait A
            expect name: string
            expect function speak(self): string
            function a(self): string return self:speak() end
        end

        trait B
            expect name: string
            expect function speak(self): string
            function b(self): string return self.name end
        end

        class C implements A, B
            name = "c"
            function speak(self): string return "hi" end
        end

        local c = C()
        local x = c:a() .. c:b()
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "traits_expecting_one_field_with_different_types")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait A
            expect x: number
        end

        trait B
            expect x: string
        end

        class C implements A, B
            x = 1
        end
    )");

    // no field is both a number and a string
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
}

// A class, or a trait that needs another, may override a non-final field a trait provides: the override keeps the field's
// type, access and constness, and a class's has to give the field a value.
TEST_CASE_FIXTURE(ClassesFixture, "trait_field_overrides")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Enemy
            name = "Enemy"
            final kind = "enemy"
            count: number = 0
        end

        class Bot implements Enemy
            name = "Bot"
        end

        trait Boss(name: string) needs Enemy
        end

        class Karmelita implements Boss("Karmelita")
        end

        local bot: string = Bot().name
        local boss: string = Karmelita().name

        class WrongType implements Enemy
            name = 10
        end

        class Final implements Enemy
            kind = "mine"
        end

        class NoValue implements Enemy
            count: number
        end

        trait WrongBoss(name: number) needs Enemy
        end
    )");

    // the class-level errors are reported on the `implements` entry and on the member, the type errors on the member
    LUAU_REQUIRE_ERROR_COUNT(6, result);
    CHECK_EQ("'kind' is final in trait 'Enemy' and can't be overridden", toString(result.errors[0]));
    CHECK_EQ("'kind' is final in trait 'Enemy' and can't be overridden", toString(result.errors[1]));
    CHECK_EQ("Class 'NoValue' overrides 'count' of trait 'Enemy', so it has to give 'count' a value", toString(result.errors[2]));
    CHECK_EQ("Class 'NoValue' overrides 'count' of trait 'Enemy', so it has to give 'count' a value", toString(result.errors[3]));
    CHECK(get<TypeMismatch>(result.errors[4]));
    CHECK_EQ(result.errors[4].location.begin.line, 21);
    CHECK(get<TypeMismatch>(result.errors[5]));
    CHECK_EQ(result.errors[5].location.begin.line, 32);
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_member_clashes")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait A
            shared = 1
            function f(self) end
        end

        trait B
            function f(self) end
        end

        class C implements A, B
            shared = 2
        end

        class D implements A, B
            function f(self) end
        end
    )");

    // C overrides A's `shared`, which a class may do; D settles the clash of `f` by defining it
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("Traits 'A' and 'B' both provide 'f' and neither needs the other; define 'f' in class 'C' to choose", toString(result.errors[0]));
}

// A trait's function overrides the function of a trait it needs: the provider that needs every other one wins, and
// the override is checked where it is written
TEST_CASE_FIXTURE(ClassesFixture, "a_trait_overrides_a_function_of_a_trait_it_needs")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Path
            function join(self, s: string): Path return self end
            final function locked(self) return 1 end
            function narrow(self): string return "" end
            y = 1
        end
        trait FilesystemPath needs Path
            function join(self, s: string): FilesystemPath return self end
            function exists(self): boolean return true end
            function locked(self) return 2 end
            function narrow(self): number return 0 end
            function y(self) end
        end
        class FilePath implements FilesystemPath end
        local exists: boolean = FilePath():join("x"):exists()

        trait Base function g(self) return 0 end end
        trait Left needs Base function g(self) return 1 end end
        trait Right needs Base function g(self) return 2 end end
        trait Both needs Left, Right function g(self) return 3 end end
        class Diamond implements Left, Right end
        class Settled implements Left, Right function g(self) return 4 end end
        class Resolved implements Both end
    )");

    // the clash comes from constraint generation, the trait-level checks after it; the narrowed signature is fine
    LUAU_REQUIRE_ERROR_COUNT(4, result);
    CHECK_EQ(
        "Traits 'Left' and 'Right' both provide 'g' and neither needs the other; define 'g' in class 'Diamond' to choose",
        toString(result.errors[0])
    );
    CHECK_EQ("'locked' is final in trait 'Path' and can't be overridden", toString(result.errors[1]));
    CHECK_EQ(result.errors[1].location.begin.line, 10);
    // `narrow` returns a number where Path's returns a string
    CHECK_EQ(result.errors[2].location.begin.line, 11);
    CHECK_EQ("Trait 'FilesystemPath' can't redefine 'y' as a function: it is a field in trait 'Path'", toString(result.errors[3]));
    CHECK_EQ(result.errors[3].location.begin.line, 12);
}

TEST_CASE_FIXTURE(ClassesFixture, "traits_that_need_each_other")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait A needs B end
        trait B needs A end
        trait Base end
        trait Left needs Base end
        trait Right needs Base end
        trait X needs Y end
        trait Y needs Z end
        trait Z needs X end
        trait Me needs Me end
    )");

    // the diamond through Base is fine; each trait in a cycle reports it from its own `needs` entry, starting with itself
    LUAU_REQUIRE_ERROR_COUNT(6, result);
    CHECK_EQ(
        "Traits 'A' and 'B' are codependent. This is an unhealthy relationship; consider merging these traits or factoring out "
        "common members into a new trait",
        toString(result.errors[0])
    );
    CHECK_EQ(
        "Traits 'B' and 'A' are codependent. This is an unhealthy relationship; consider merging these traits or factoring out "
        "common members into a new trait",
        toString(result.errors[1])
    );
    CHECK_EQ(
        "Traits 'X', 'Y' and 'Z' are codependent. This is an unhealthy relationship; consider merging these traits or factoring out "
        "common members into a new trait",
        toString(result.errors[2])
    );
    CHECK_EQ(
        "Traits 'Y', 'Z' and 'X' are codependent. This is an unhealthy relationship; consider merging these traits or factoring out "
        "common members into a new trait",
        toString(result.errors[3])
    );
    CHECK_EQ(
        "Traits 'Z', 'X' and 'Y' are codependent. This is an unhealthy relationship; consider merging these traits or factoring out "
        "common members into a new trait",
        toString(result.errors[4])
    );
    CHECK_EQ("Trait 'Me' needs itself", toString(result.errors[5]));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_implements_refines")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Greeter
            expect name: string
            function greet(self): string return "hi " .. self.name end
        end
        trait Other
            function other(self): number return 1 end
        end
        class Cat implements Greeter
            name = "c"
        end
        class Dog implements Other end

        local function f(x: unknown)
            if class.implements(x, Greeter) then
                local s = x:greet()
                local refined = x
            end
        end

        local function g(x: Cat | Dog)
            if class.implements(x, Greeter) then
                local yes = x
            else
                local no = x
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Greeter", toString(requireTypeAtPosition({16, 32})));
    CHECK_EQ("Cat", toString(requireTypeAtPosition({22, 28})));
    CHECK_EQ("Dog", toString(requireTypeAtPosition({24, 27})));
}

// Luwu Traits (rfcs/classes/traits.md): a trait whose members are all on implementing classes' values describes those
// values too, so `class.implements` refines to its objects or the class value of a class implementing it
TEST_CASE_FIXTURE(ClassesFixture, "class_implements_refines_to_class_values_of_class_level_traits")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Rule
            static kind = "rule"
            expect function matches(Self, value: unknown): boolean
        end
        trait NamedRule needs Rule
            static name = "named"
        end
        trait Counter
            count = 0
        end
        trait NeedsCounter needs Counter
            static name = "counting"
        end

        local function f(x: unknown)
            if class.implements(x, Rule) then
                local rule = x
            end
            if class.implements(x, NamedRule) then
                local named = x
            end
            if class.implements(x, Counter) then
                local counter = x
            end
            if class.implements(x, NeedsCounter) then
                local counting = x
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Rule | class<Rule>", toString(requireTypeAtPosition({17, 29})));
    CHECK_EQ("NamedRule | class<NamedRule>", toString(requireTypeAtPosition({20, 30})));
    CHECK_EQ("Counter", toString(requireTypeAtPosition({23, 32})));
    CHECK_EQ("NeedsCounter", toString(requireTypeAtPosition({26, 33})));
}

// Luwu Traits (rfcs/classes/traits.md): a parameter typed with a generic trait infers the trait's type argument from an
// argument that implements an instantiation of it: an object, an object of a generic class, and the value of a class
// whose trait describes class values
TEST_CASE_FIXTURE(ClassesFixture, "generic_trait_arguments_are_inferred_from_implementers")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        trait Rule<T>
        end
        trait Named<T> needs Rule<T>
        end
        class Call implements Rule<Call>
        end
        class Finder<T>() implements Rule<T>
        end
        class Label implements Named<Label>
        end
        trait Counter<T>
            count = 0
        end
        class Counted implements Counter<Counted>
        end

        local function find<T>(rule: Rule<T>, ...: Rule<T>): T
            return nil :: any
        end
        local function count<T>(counter: Counter<T>): T
            return nil :: any
        end

        local f: Finder<Call> = Finder()
        local byobject = find(Call())
        local bygeneric = find(f)
        local byclass = find(Call)
        local mixed = find(Call, f)
        local throughneeds = find(Label)
        local refused = count(Counted)

        trait Expr needs Rule<Expr>
        end
        trait Pet needs Counter<Pet>
        end
        local bytrait = find(Expr)
        local traitrefused = count(Pet)
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK(get<TypeMismatch>(result.errors[1]));
    CHECK_EQ("Expr", toString(requireType("bytrait")));
    CHECK_EQ("Call", toString(requireType("byobject")));
    CHECK_EQ("Call", toString(requireType("bygeneric")));
    CHECK_EQ("Call", toString(requireType("byclass")));
    CHECK_EQ("Call", toString(requireType("mixed")));
    CHECK_EQ("Label", toString(requireType("throughneeds")));
}

// Luwu Traits (rfcs/classes/traits.md): with no specific trait known, a value that passes `class.implements` is still
// what it was (an object), not an error type that silences everything after
TEST_CASE_FIXTURE(ClassesFixture, "class_implements_with_any_trait_keeps_the_value")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Expect
            private function expect_some(self, expected: trait)
                if class.implements(self, expected) then
                    local probe: number = self
                end
            end
        end
    )");

    // `self` is still `Expect` in the branch, so the probe is an error instead of silently passing
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 4);
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_functions_through_the_trait")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Greeter
            expect name: string
            expect function speak(self): string
            function greet(self): string return self.name end
            function make(): number return 1 end
        end
        class Cat implements Greeter
            name = "c"
            function speak(self): string return "meow" end
        end
        class Unrelated end
        local a: string = Greeter.greet(Cat())
        local b: number = Greeter.make()
        local c = Greeter.greet(Unrelated())
        local d = Greeter.speak
    )");

    // a method's `self` must implement the trait, and an expected function isn't part of the trait's value
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK(get<UnknownProperty>(result.errors[1]));
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_factory")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Path
            expect raw: string
            function __create(raw: string)
                if raw == "@" then
                    return RequirePath(raw)
                end
                return RelativePath(raw)
            end
        end

        class RelativePath private (public raw: string) implements Path end
        class RequirePath private (public raw: string) implements Path end

        trait Parsed
            function __create(n: number): string?
                return nil
            end
        end

        trait Plain end

        local p = Path("./x")
        local s = Parsed(1)
        local bad = Plain()
        local direct = RelativePath("y")
    )");

    // calling a trait without `__create`, and a private constructor outside the class and its traits
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(toString(result.errors[0]).find("Cannot call a value of type Plain") != std::string::npos);
    CHECK(get<PrivateConstructorAccess>(result.errors[1]));
    CHECK_EQ("Path", toString(requireType("p")));
    CHECK_EQ("string?", toString(requireType("s")));
}

TEST_CASE_FIXTURE(ClassesFixture, "unannotated_trait_factory_returns_the_trait")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait T
            function __create()
                return 1
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_expected_constructor_and_class_of_trait")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        type Props = { text: string }

        const registry: { [string]: class<Element> } = {}

        trait Element
            expect function __init(self, props: Props)
            expect function render(self): string
            function __create(kind: string, props: Props)
                return registry[kind](props)
            end
        end

        class Button private (private props: Props) implements Element
            public function render(self): string return self.props.text end
        end

        class Heading(props: Props, level: number?) implements Element
            function render(self): string return "" end
        end

        registry.button = Button
        registry.h1 = Heading

        local made = Element("button", { text = "ok" })
        local cls: class<Element> = Heading
        local fromCls = cls({ text = "x" })
        local traitValue: trait<Element> = Element
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Element", toString(requireType("made")));
    CHECK_EQ("Element", toString(requireType("fromCls")));
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_expected_constructor_errors")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        type Props = { text: string }
        trait Element
            expect function __init(self, props: Props)
        end
        class Pod implements Element end
        class WrongType(n: number) implements Element end
        class Extra(props: Props, required: number) implements Element end
        class NotAnElement end
        local a: class<Element> = NotAnElement
        local b: trait<NotAnElement> = nil :: any
    )");

    // Pod has no constructor; WrongType's takes a number; Extra needs an argument the trait doesn't pass;
    // NotAnElement is no class<Element>; trait<> needs a trait
    LUAU_REQUIRE_ERROR_COUNT(5, result);
}

TEST_CASE_FIXTURE(ClassesFixture, "intersection_of_traits_is_inhabited")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Mid function mid(self): string return "m" end end
        trait Other function other(self): number return 1 end end
        class A implements Mid, Other end
        class B implements Other end

        local z: Mid & Other = A()
        local m: string = z:mid()
        local o: number = z:other()
        local n: never = z
        local bad: Mid & Other = B()
    )");

    // `z` isn't never; B implements only Other
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK(get<TypeMismatch>(result.errors[1]));
}

TEST_CASE_FIXTURE(ClassesFixture, "a_failed_memberless_trait_check_leaves_the_type")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    // `x` is only `never` in `same_trait`
    CheckResult result = check(R"(
        trait Shape end
        trait Polygon needs Shape end
        class Dog(const name: string) end
        class Cat(const name: string) end

        const function object(x: Dog)
            if class.implements(x, Polygon) then return end
            const _wrong: never = x
        end
        const function other_roots(x: Dog | vector)
            if class.implements(x, Polygon) then return end
            const _wrong: never = x
        end
        const function class_value(x: Dog | class<Cat>)
            if class.implements(x, Polygon) then return end
            const _wrong: never = x
        end
        const function needed_trait(x: Shape)
            if class.implements(x, Polygon) then return end
            const _wrong: never = x
        end
        const function same_trait(x: Polygon)
            if class.implements(x, Polygon) then return end
            const _unreachable: never = x
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(4, result);
    CHECK_EQ(8, result.errors[0].location.begin.line);
    CHECK_EQ(12, result.errors[1].location.begin.line);
    CHECK_EQ(16, result.errors[2].location.begin.line);
    CHECK_EQ(20, result.errors[3].location.begin.line);
}

// `(A1 | B1) & (A2 | B2) & ...` has 2^20 members once it's written as one union
TEST_CASE_FIXTURE(ClassesFixture, "intersection_of_many_unions_of_traits_is_too_complex")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    std::string declarations;
    std::string type;
    for (int pair = 1; pair <= 20; ++pair)
    {
        const std::string a = "A" + std::to_string(pair);
        const std::string b = "B" + std::to_string(pair);
        declarations += "trait " + a + "\n    own a" + std::to_string(pair) + " = 1\nend\n";
        declarations += "trait " + b + "\n    own b" + std::to_string(pair) + " = 1\nend\n";
        type += (type.empty() ? "(" : " & (") + a + " | " + b + ")";
    }

    CheckResult result = check(declarations + "local function f(x: " + type + "): number return x end\n");
    CHECK(!result.errors.empty());
}

TEST_CASE_FIXTURE(ClassesFixture, "implements_refinements_intersect")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Mid function mid(self): string return "m" end end
        trait Other function other(self): number return 1 end end
        trait Base end
        trait Needy needs Base end
        class A implements Mid, Other end
        class B implements Other end

        local function f(x: unknown)
            if class.implements(x, Mid) and class.implements(x, Other) then
                local both = x
            end
            if class.implements(x, Mid) then
                if class.implements(x, Other) then
                    local nested = x
                end
            end
            if class.implements(x, Needy) and class.implements(x, Base) then
                local needy = x
            end
        end

        local function g(x: A | B)
            if class.implements(x, Mid) and class.implements(x, Other) then
                local a = x
            elseif class.implements(x, Other) then
                local b = x
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Mid & Other", toString(requireTypeAtPosition({10, 29})));
    CHECK_EQ("Mid & Other", toString(requireTypeAtPosition({14, 35})));
    CHECK_EQ("Needy", toString(requireTypeAtPosition({18, 30})));
    CHECK_EQ("A", toString(requireTypeAtPosition({24, 26})));
    CHECK_EQ("B", toString(requireTypeAtPosition({26, 26})));
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_values_have_their_needed_traits_members")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Base
            expect name: string
            function hello(self): string return "hi " .. self.name end
        end
        trait Needy needs Base
            function twice(self): string return self:hello() .. self:hello() end
        end
        class Good implements Needy
            name = "g"
        end
        class Missing implements Needy end
        local function f(n: Needy): string
            return n:hello() .. n.name .. n:twice()
        end
    )");

    // Base's expectation is still Base's: Missing is told, Good isn't accused of redeclaring `name`
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("'Missing' is missing a field to implement 'Needy':\n  • 'name: string' (from 'Base')", toString(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "missing_trait_members_are_listed_in_one_error")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait HelpInfo
            expect public const name: string
            expect private help: string
        end
        trait ArgInProgress needs HelpInfo
            expect phrase: string
            expect function parse(self, s: string): boolean
        end
        trait Other
            expect other: number
        end
        class Flag implements ArgInProgress, Other
        end
    )");

    // one error per `implements` entry; a member a needed trait expects says which trait that is
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(
        "'Flag' is missing 4 members to implement 'ArgInProgress':\n"
        "  • 'function parse(self: ArgInProgress, s: string): boolean'\n"
        "  • 'phrase: string'\n"
        "  • 'private help: string' (from 'HelpInfo')\n"
        "  • 'public const name: string' (from 'HelpInfo')",
        toString(result.errors[0])
    );
    CHECK_EQ(result.errors[0].location.begin.line, 12);
    CHECK_EQ("'Flag' is missing a field to implement 'Other':\n  • 'other: number'", toString(result.errors[1]));
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_needs_graph_is_walked_once")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    // 30 levels of diamonds, about 2^30 paths from the top to the bottom; each trait has to be visited once
    std::string source;
    constexpr int kLevels = 30;
    for (int i = 0; i < kLevels; ++i)
    {
        if (i + 1 < kLevels)
        {
            source += format("trait L%d needs L%d, R%d end\n", i, i + 1, i + 1);
            source += format("trait R%d needs L%d, R%d end\n", i, i + 1, i + 1);
        }
        else
        {
            source += format("trait L%d function bottom(self): string return '' end end\n", i);
            source += format("trait R%d end\n", i);
        }
    }
    source += "class Top implements L0 end\n";
    source += "local function f(v: L0): string return v:bottom() end\n";
    source += "local s: string = f(Top())\n";
    source += "local r: R29 = Top()\n";

    CheckResult result = check(source);
    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_from_another_module")
{
    ScopedFastFlag _[3]{{FFlag::LuauExportValueSyntax, true}, {FFlag::LuauExportValueTypecheck, true}, {FFlag::LuwuTraits, true}};

    fileResolver.source["game/A"] = R"(
        export trait Named
            expect name: string
            function hello(self): string
                return "hi " .. self.name
            end
        end
    )";

    fileResolver.source["game/B"] = R"(
        local A = require(game.A)

        class Dog(name: string) implements A.Named
        end

        local h = Dog("rex"):hello()
        local n: A.Named = Dog("rex")
    )";

    CheckResult modB = getFrontend().check("game/B");
    LUAU_REQUIRE_NO_ERRORS(modB);
    CHECK_EQ("string", toString(requireType("game/B", "h")));
}

// A trait needing one from another module is linked to it, so what that trait provides reaches the classes implementing
// it, and a trait implemented alongside that needs the same root sees it provided
TEST_CASE_FIXTURE(ClassesFixture, "trait_needing_a_trait_from_another_module")
{
    ScopedFastFlag _[3]{{FFlag::LuauExportValueSyntax, true}, {FFlag::LuauExportValueTypecheck, true}, {FFlag::LuwuTraits, true}};

    fileResolver.source["game/Core"] = R"(
        export trait Markup
            expect function render(self): string
            function child_count(self): number
                return 0
            end
        end

        export trait Child needs Markup end

        export trait Element needs Markup
            expect const tag: string
            function render(self): string
                return `<{self.tag}>`
            end
        end
    )";

    fileResolver.source["game/Lists"] = R"(
        local core = require(game.Core)

        trait List needs core.Element
            items: { string } = { "a", "b" }
            function child_count(self): number
                return #self.items
            end
        end

        class UnorderedList implements List, core.Child
            const tag = "ul"
        end

        local rendered = UnorderedList():render()
        local count = UnorderedList():child_count()
        local element: core.Element = UnorderedList()
    )";

    CheckResult result = getFrontend().check("game/Lists");
    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("string", toString(requireType("game/Lists", "rendered")));
    CHECK_EQ("number", toString(requireType("game/Lists", "count")));
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_values_are_traits_not_classes")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait T
            function f(self): number return 1 end
        end
        class C implements T end

        local o = C()
        local a = class.isinstance(o, T)
        local b = class.implements(o, C)
        local c = class.implements(o, T)
        local n = class.name(T)
        local t: trait = T
        local k: class = C
    )");

    // `class.isinstance` never matches a trait, and `class.implements` takes only traits
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 7);
    CHECK_EQ(result.errors[1].location.begin.line, 8);
    CHECK_EQ("\"T\"", toString(requireType("n")));
}

TEST_CASE_FIXTURE(ClassesFixture, "type_guards_refine_class_object_and_trait")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait T end
        class C end

        local function f(x: class | trait, o: object | number)
            if typeof(x) == "trait" then
                local _t: trait = x
            else
                local _c: class = x
            end

            -- parentheses around the call keep it a type guard
            if (typeof(x)) == "class" then
                local _c: class = x
            end

            if typeof(o) == "object" then
                local _o: object = o
            end
        end

        f(T, 1)
        f(C, C())
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "class_of_narrows_to_the_class")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait T
            function again(self): T
                local Cls = class.of(self)
                return Cls()
            end
            expect function __init(self)
        end
        class A() implements T end
        class B() end

        local cond: boolean = true
        local a = class.of(A())
        local ab = class.of(if cond then A() else B())
        local u = class.of(1 :: unknown)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    // a class value prints as its bare name
    CHECK_EQ(follow(requireType("a")), follow(requireType("A")));
    CHECK_EQ("A | B", toString(requireType("ab")));
    CHECK_EQ("class?", toString(requireType("u")));
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_values_have_their_needed_traits_metamethods")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Base
            function __div(self, other: string): Base return self end
        end
        trait Fs needs Base end
        class P implements Fs end

        local function f(p: Base)
            if class.implements(p, Fs) then
                local q = p / "x"
            end
        end
        f(P())
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// `trait<Rule>` for a generic trait `Rule` is the trait's own value, like `class<List>` for a generic class
TEST_CASE_FIXTURE(ClassesFixture, "a_generic_trait_value_is_named_without_type_arguments")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};
    ScopedFastFlag declareStatements{FFlag::LuwuDeclareStatements, true};

    CheckResult result = check(R"(
        trait Rule<T>
            expect function check(self, value: T): boolean
        end
        declare trait Declared<T>
            function check(self, value: T): boolean
        end
        class List<T>
            public items: { T } = {}
        end

        local rule: trait<Rule> = Rule
        local declared: trait<Declared> = Declared
        local wrong: trait<List> = Rule
    )");

    // only the last one, whose argument is a class
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 13);
}

TEST_CASE_FIXTURE(ClassesFixture, "implementing_a_generic_trait_with_type_arguments")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};
    ScopedFastFlag defaultArguments{FFlag::LuwuDefaultArguments, true};

    CheckResult result = check(R"(
        trait Listable<T>
            expect public inner: { T }
            public function last(self): T
                return self.inner[#self.inner]
            end
            public function push(self, item: T)
                self.inner[#self.inner + 1] = item
            end
        end

        class Names(inner: { string } = {}) implements Listable<string> end

        class Gen<T = string>(inner: { T } = {}) implements Listable<T> end

        local n = Names()
        n:push("x")
        local s = n:last()
        local l: Listable<string> = n

        local g = Gen()
        g:push("y")
        local gs = g:last()
        local gl: Listable<string> = g
        local gn: Listable<number> = Gen<<number>>({ 1 })

        n:push(1)
    )");

    // only the last push, of a number where the trait's `T` is a string
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 26);
    CHECK_EQ("string", toString(requireType("s")));
    CHECK_EQ("string", toString(requireType("gs")));
    CHECK_EQ("Gen<string>", toString(requireType("g")));
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_trait_needs_pass_their_type_arguments_on")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};

    CheckResult result = check(R"(
        trait Root<T>
            expect public inner: { T }
            public function root(self): T?
                return self.inner[1]
            end
        end
        trait Base<T> needs Root<T>
            public function first(self): T?
                return self.inner[1]
            end
        end
        trait Mut<T> needs Base<T>
            public function push(self, item: T)
                self.inner[#self.inner + 1] = item
            end
        end
        trait Wrapped<T> needs Root<{ T }> end
        trait Concrete needs Root<string> end

        class Strs(inner: { string }) implements Mut<string> public inner end
        class Gen<T>(inner: { T }) implements Mut<T> public inner end
        class W(inner: { { number } }) implements Wrapped<number> public inner end
        class C(inner: { string }) implements Concrete public inner end

        local s = Strs({ "a" })
        local r = s:root()
        local g = Gen({ 1 })
        local gf = g:first()
        local function viaTrait(m: Mut<string>)
            return m:root()
        end
        local m: Mut<string> = s
        local b: Base<string> = m
        local o: Root<string> = m

        s:push(1)
    )");

    // only the push of a number onto strings
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 36);
    CHECK_EQ("string?", toString(requireType("r")));
    CHECK_EQ("number?", toString(requireType("gf")));
    CHECK_EQ("(Mut<string>) -> string?", toString(requireType("viaTrait")));
}

TEST_CASE_FIXTURE(ClassesFixture, "needed_traits_with_parameters_have_to_be_listed")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};
    ScopedFastFlag defaultArguments{FFlag::LuwuDefaultArguments, true};

    CheckResult result = check(R"(
        trait Named(name: string)
        end
        trait Counted<T>(count = 0)
            expect item: T
        end
        trait Pet needs Named
        end
        trait Tame needs Pet, Counted<string>
        end

        class Dog implements Pet
        end
        class Hamster implements Tame
            item = "wheel"
        end
        class Cat implements Tame, Named("Taz"), Counted<string>(9)
            item = "yarn"
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);

    const UnlistedNeededTrait* dog = get<UnlistedNeededTrait>(result.errors[0]);
    REQUIRE(dog);
    CHECK_EQ(dog->className, "Dog");
    CHECK_EQ(dog->traitName, "Named");
    CHECK_EQ(dog->neededBy, "Pet");
    CHECK_EQ(result.errors[0].location, Location{{11, 29}, {11, 32}});

    std::set<std::string> missing;
    for (size_t i = 1; i < result.errors.size(); ++i)
    {
        const UnlistedNeededTrait* hamster = get<UnlistedNeededTrait>(result.errors[i]);
        REQUIRE(hamster);
        CHECK_EQ(hamster->className, "Hamster");
        CHECK_EQ(result.errors[i].location, Location{{13, 33}, {13, 37}});
        missing.insert(hamster->traitName);
    }
    CHECK_EQ(missing, std::set<std::string>{"Counted", "Named"});
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_trait_needs_must_agree_with_the_implemented_instantiation")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};

    CheckResult result = check(R"(
        trait Root<T>
            expect public inner: { T }
        end
        trait Base<T> needs Root<T> end
        trait Mut<T> needs Base<T> end

        class Listed(inner: { string }) implements Base<string>, Mut<number> public inner end
        class Transitive(inner: { string }) implements Root<string>, Mut<number> public inner end
        class Agrees(inner: { string }) implements Base<string>, Mut<string> public inner end
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ("'Listed' implements 'Base<string>', but 'Mut<number>' needs 'Base<number>'", toString(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 7);
    CHECK_EQ("'Transitive' implements 'Root<string>', but 'Base<number>' needs 'Root<number>'", toString(result.errors[1]));
    CHECK_EQ(result.errors[1].location.begin.line, 8);
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_trait_needs_chain_shares_its_instantiations")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};

    // Each trait wraps its argument in another table. Every pair of traits then has different type arguments.
    constexpr int kTraits = 40;
    std::string source = "trait T0<X> expect public value: X end\n";
    for (int i = 1; i < kTraits; ++i)
        source += format("trait T%d<X> needs T%d<{X}> end\n", i, i - 1);
    source += "local function near(v: T2<number>) return v.value end\n";

    CheckResult result = check(source);
    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("(T2<number>) -> {{number}}", toString(requireType("near")));

    // Copying the rest of the chain for every pair of traits makes over 25,000 types
    CHECK_LE(getMainModule()->internalTypes->types.size(), 10000);
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_trait_is_a_subtype_of_the_instantiations_it_needs")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};

    CheckResult result = check(R"(
        trait T1<X> end
        trait T2<X> needs T1<{X}> end
        trait T3<X> needs T2<{X}> end
        trait Pair<A, B> end
        trait Swapped<A, B> needs Pair<{B}, A> end
        trait Tree<X> end
        trait Forest<X> needs Tree<Forest<X>> end

        class Leaf implements T3<number> end

        local function deep(t: T3<number>, c: Leaf)
            local a: T1<{{number}}> = t
            local b: T2<{number}> = t
            local d: T1<{{number}}> = c
            local e: T2<{number}>? = c
        end

        local function pair(t: Swapped<number, string>)
            local a: Pair<{string}, number> = t
        end

        local function tree(t: Forest<number>)
            local a: Tree<Forest<number>> = t
        end

        local function take(t: T1<{number}>) end
        local function pass(t: T2<number>)
            take(t)
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_trait_needed_instantiation_checks_its_arguments")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};

    CheckResult result = check(R"(
        trait T1<X> end
        trait T2<X> needs T1<{X}> end
        trait Pair<A, B> end
        trait Swapped<A, B> needs Pair<{B}, A> end

        local function near(t: T2<number>)
            local a: T1<number> = t
            local b: T1<{string}> = t
        end

        local function pair(t: Swapped<number, string>)
            local a: Pair<{number}, string> = t
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ(result.errors[0].location.begin.line, 7);
    CHECK_EQ(result.errors[1].location.begin.line, 8);
    CHECK_EQ(result.errors[2].location.begin.line, 12);
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_entries_whose_type_arguments_grow_without_end_are_reported")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};

    CheckResult result = check(R"(
        trait U<Y> end
        trait Direct<X> needs U<Direct<{X}>> end
        trait Nested<X> needs U<{Nested<X?>}> end
        trait First<X> needs U<Second<{X}>> end
        trait Second<X> needs U<First<X>> end
        type Wrap<X> = Aliased<{X}>
        trait Aliased<X> needs U<Wrap<X>> end
        class Cell<X> implements U<Cell<{X}>> end

        local c: Cell<number>
    )");

    LUAU_REQUIRE_ERROR_COUNT(6, result);

    const std::vector<std::pair<std::string, unsigned int>> expected{
        {"Direct", 2}, {"Nested", 3}, {"First", 4}, {"Second", 5}, {"Aliased", 7}, {"Cell", 8}
    };
    for (size_t i = 0; i < expected.size(); ++i)
    {
        const ExpandingTraitEntry* error = get<ExpandingTraitEntry>(result.errors[i]);
        REQUIRE(error);
        CHECK_EQ(expected[i].first, error->name);
        CHECK_EQ("X", error->param);
        CHECK_EQ(expected[i].second, result.errors[i].location.begin.line);
    }
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_entries_that_reach_finitely_many_types_are_allowed")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};

    CheckResult result = check(R"(
        trait U<Y> end
        trait Same<X> needs U<Same<X>> end
        trait Fixed<X> needs U<Fixed<number>> end
        trait Swapped<A, B> needs U<Swapped<B, A>> end
        trait Wrapped<A, B> needs U<Wrapped<number, {A}>> end
        trait Outside<X> needs U<{Outside<X>}>, U<{X}> end
        class Own implements Same<number> end

        local same: Same<number> = Own()
        local above: U<Same<number>> = same
    )");

    for (const TypeError& error : result.errors)
        CHECK_MESSAGE(!get<ExpandingTraitEntry>(error), toString(error));
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_trait_needs_across_modules")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuauExportValueTypecheck, true},
    };

    fileResolver.source["game/A"] = R"(
        export trait Root<T>
            expect public inner: { T }
            public function root(self): T?
                return self.inner[1]
            end
        end
        export trait Base<T> needs Root<T> end
        export trait Mut<T> needs Base<T> end
    )";

    fileResolver.source["game/B"] = R"(
        local t = require(game.A)
        class Strs(inner: { string }) implements t.Mut<string> public inner end
        class Mismatch(inner: { string }) implements t.Root<string>, t.Mut<number> public inner end
        local r = Strs({ "a" }):root()
    )";

    CheckResult result = getFrontend().check("game/B");
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("'Mismatch' implements 'Root<string>', but 'Base<number>' needs 'Root<number>'", toString(result.errors[0]));

    ModulePtr module = getFrontend().moduleResolver.getModule("game/B");
    REQUIRE(module);
    std::optional<TypeId> r = lookupName(module->getModuleScope(), "r");
    REQUIRE(r);
    CHECK_EQ("string?", toString(*r));
}

TEST_CASE_FIXTURE(ClassesFixture, "class_type_argument_defaults_fill_unconstrained_arguments")
{
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};
    ScopedFastFlag defaultArguments{FFlag::LuwuDefaultArguments, true};

    CheckResult result = check(R"(
        class Box<T = string>(value: T? = nil) end

        local a = Box()
        local b = Box(1)
        local c: Box<boolean> = Box()
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Box<string>", toString(requireType("a")));
    CHECK_EQ("Box<number>", toString(requireType("b")));
}

TEST_CASE_FIXTURE(ClassesFixture, "explicit_type_arguments_on_a_class_or_trait_call")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};

    CheckResult result = check(R"(
        trait Shape
            function __create<T>(n: number): T
                return (nil :: any)
            end
        end
        class Box<T>(v: T) end

        local s = Shape<<number>>(1)
        local b = Box<<string>>("x")
        local bad = Box<<string>>(5)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 10);
    CHECK_EQ("number", toString(requireType("s")));
    CHECK_EQ("Box<string>", toString(requireType("b")));
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_expectation_mismatches_are_reported_on_the_member")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Named
            expect public name: string
            expect public function __init(self, n: string)
            expect public function greet(self, other: string): string
        end
        class A implements Named
            public name: number = 1
            public function __init(self, n: number)
            end
            public function greet(self, other: number): number
                return other
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    // `__init`, `greet` and `name`, each on its own declaration rather than on the class's name
    std::vector<unsigned> lines;
    for (const TypeError& error : result.errors)
    {
        CHECK(get<TypeMismatch>(error));
        lines.push_back(error.location.begin.line);
    }
    std::sort(lines.begin(), lines.end());
    CHECK_EQ(lines, std::vector<unsigned>{7, 8, 10});
}

TEST_CASE_FIXTURE(ClassesFixture, "expected_function_signatures_are_checked_where_they_are_written")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};

    CheckResult result = check(R"(
        trait Listable<T>
            expect public inner: { T }
            expect public function clone(self): Listable
        end

        class List<T>(inner: { T }) implements Listable<T>
            public inner
            public function clone(self): List<T>
                return List(self.inner)
            end
        end
    )");

    // only the missing type argument, where it is written: an implementation isn't compared with a broken signature
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 3);
    CHECK_EQ("Generic type 'Listable<T>' expects 1 type argument, but none are specified", toString(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "a_generic_trait_expected_field_is_compared_with_the_class_type_arguments")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};

    CheckResult result = check(R"(
        trait Holder<T>
            expect value: T?
            function get(self): T? return self.value end
        end
        class Box<T> implements Holder<T>
            value: T?
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "a_generic_alias_of_a_generic_class_passes_its_arguments_by_name")
{
    ScopedFastFlag genericNominals{FFlag::LuwuGenericNominals, true};

    CheckResult result = check(R"(
class Pair<A, B>
    public left: A
    public right: B
end

type Swapped<A, B> = Pair<B, A>
type Named<T> = Pair<string, T>
type Listed<T> = Pair<{ T }, T>
type NamedAgain<T> = Named<{ T }>

function f(swapped: Swapped<number, string>, named: Named<number>, listed: Listed<number>, again: NamedAgain<number>)
    local a: string = swapped.left
    local b: number = swapped.right
    local c: string = named.left
    local d: number = named.right
    local e: { number } = listed.left
    local g: { number } = again.right
    local whole: Pair<string, number> = named
    return a, b, c, d, e, g, whole
end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_classes_sharing_a_parameter_name_get_their_own_generics")
{
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};

    CheckResult result = check(R"(
        class A<T>
            public value: T?
        end
        class B<T>
            public value: T?
            public function f(self, x: T): T?
                local y: T? = x
                return y
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "a_missing_member_of_a_needed_trait_is_reported_on_the_implements_entry")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Named
            expect name: string
        end
        trait Greeter needs Named
            function greet(self): string return self.name end
        end
        class Cat implements Greeter
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location, Location{{7, 29}, {7, 36}});
}

TEST_CASE_FIXTURE(ClassesFixture, "implements_and_needs_entries_that_are_not_traits_are_reported")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Known
            function a(self) return 1 end
        end
        class Cls end
        trait T needs Nope, Known
        end
        trait V needs Cls
        end
        class C implements Nope2
        end
        class D implements Known, Cls
        end
        trait W needs none
        end
        class E implements none
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(6, result);
    CHECK_EQ("A trait named 'Nope' is not in scope here", toString(result.errors[0]));
    CHECK_EQ(result.errors[0].location, Location{{5, 22}, {5, 26}});
    CHECK_EQ("This is a class, traits are not allowed to depend on classes (only other traits)", toString(result.errors[1]));
    CHECK_EQ("A trait named 'Nope2' is not in scope here", toString(result.errors[2]));
    CHECK_EQ("This is a class, classes can only implement traits (not other classes)", toString(result.errors[3]));
    CHECK_EQ("Expected this to be a trait, but got 'None'", toString(result.errors[4]));
    CHECK_EQ("Expected this to be a trait, but got 'None'", toString(result.errors[5]));
}

// Every expression in an `implements` or `needs` entry needs a def in the data flow graph: the name, an expression in a
// type argument, and a trait argument
TEST_CASE_FIXTURE(ClassesFixture, "expressions_anywhere_in_trait_entries_are_checked")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};

    CheckResult result = check(R"(
        trait Box<T>
            function f(self) return 1 end
        end
        local v = 1
        class A implements Box<typeof(v)> end
        class B implements Box<typeof(sqrt)> end
        trait N needs Box(sqrt) end
    )");

    // `needs` takes no arguments; the parse error is the only one
    LUAU_REQUIRE_ERROR_COUNT(1, result);
}

TEST_CASE_FIXTURE(ClassesFixture, "a_trait_where_a_class_is_expected_and_the_other_way_round")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Walker end
        class Cat implements Walker end
        local c = Cat()
        local a = class.isinstance(c, Walker)
        local b = class.implements(c, Cat)
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ("Expected this to be a class, got trait 'Walker'", toString(result.errors[0]));
    CHECK_EQ("Expected this to be a trait, got class 'Cat'", toString(result.errors[1]));
}

// The checks refine by the callee's type, not its spelling (MagicClassInstanceCheck), so an alias refines like the
// original, as it compiles like it
TEST_CASE_FIXTURE(ClassesFixture, "aliased_class_checks_refine")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Named
            expect name: string
        end
        class Cat(public name: string, public lives: number) implements Named end

        const is = class.isinstance
        local implements = class.implements

        local function f(x: unknown, check: typeof(class.isinstance))
            if is(x, Cat) then
                local lives: number = x.lives
            end
            if implements(x, Named) then
                local name: string = x.name
            end
            if not is(x, Cat) then
                return
            end
            local afterGuard: number = x.lives
        end

        local function h(x: unknown, check: typeof(class.isinstance))
            -- a parameter typed as the function refines too: it's the same function type
            if check(x, Cat) then
                local viaParameter: number = x.lives
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// The same through the real builtin definitions, where registerBuiltinGlobals attaches the refinement
TEST_CASE_FIXTURE(BuiltinsFixture, "aliased_class_checks_refine_with_the_builtin_class_library")
{
    ScopedFastFlag classes{FFlag::LuwuClasses, true};
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag classGlobal{FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true};

    CheckResult result = check(R"(
        class Cat(public lives: number) end
        const is = class.isinstance

        local function g(x: unknown)
            assert(is(x, Cat))
            local asserted: number = x.lives
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu user-defined refinements

TEST_CASE_FIXTURE(ClassesFixture, "truthy_attribute_refines_its_parameter_when_the_call_is_truthy")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag refinements{FFlag::DebugLuwuUserDefinedRefinements, true};
    ScopedFastFlag cstAttr{FFlag::LuauCstAttr, true};

    CheckResult result = check(R"(
        trait Path
            expect public kind: string
            @[truthy(self, FilePath)]
            public function is_file(self): boolean
                return self.kind == "file"
            end
        end
        class FilePath(public kind: string) implements Path
            public function read(self): string return "" end
        end

        @[truthy(p, FilePath)]
        local function isFile(p: Path): boolean
            return p.kind == "file"
        end

        local function use(pathy: Path)
            if pathy:is_file() then
                local a: string = pathy:read()
            end
            if isFile(pathy) then
                local b: string = pathy:read()
            end
            if Path.is_file(pathy) then
                local c: string = pathy:read()
            end
            if not pathy:is_file() then
                local e: string = pathy:read()
                return
            end
            local d: string = pathy:read()
        end
    )");

    // a falsy result says nothing, so inside `if not ...` it is still a Path; past the guard it was truthy
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 28);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "truthy_attribute_targets_can_be_type_functions_of_the_argument")
{
    ScopedFastFlag classes{FFlag::LuwuClasses, true};
    ScopedFastFlag classGlobal{FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true};
    ScopedFastFlag refinements{FFlag::DebugLuwuUserDefinedRefinements, true};
    ScopedFastFlag cstAttr{FFlag::LuauCstAttr, true};

    CheckResult result = check(R"(
        class FilePath(public kind: string)
            public function read(self): string return "" end
        end
        class DirPath(public kind: string) end

        type function narrowTo(given, target)
            return types.intersectionof(given, target)
        end

        -- a generic that annotates a parameter is the argument's type at each call
        @[truthy(p, narrowTo<T, FilePath>)]
        local function isFile<T>(p: T): boolean
            return true
        end

        local function use(pathy: FilePath | DirPath)
            if isFile(pathy) then
                local s: string = pathy:read()
            end
            local either: FilePath | DirPath = pathy
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "truthy_attribute_errors")
{
    ScopedFastFlag refinements{FFlag::DebugLuwuUserDefinedRefinements, true};
    ScopedFastFlag cstAttr{FFlag::LuauCstAttr, true};

    CheckResult result = check(R"(
        class FilePath end
        @[truthy(q, FilePath)]
        local function isFile(p: unknown): boolean
            return true
        end
        @truthy
        local function bare(p: unknown): boolean
            return true
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ("'truthy' takes a parameter and a type: write it as @[truthy(param, Type)]", toString(result.errors[0]));
    CHECK_EQ("'q' is not a parameter of this function", toString(result.errors[1]));
}

TEST_CASE_FIXTURE(ClassesFixture, "exact_checks_still_refine_when_false_with_user_defined_refinements_on")
{
    ScopedFastFlag refinements{FFlag::DebugLuwuUserDefinedRefinements, true};
    ScopedFastFlag cstAttr{FFlag::LuauCstAttr, true};

    CheckResult result = check(R"(
        class Cat(public lives: number) end
        class Dog(public bark: string) end
        local function f(x: Cat | Dog)
            if not class.isinstance(x, Cat) then
                local d: string = x.bark
                return
            end
            local lives: number = x.lives
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "a_class_with_private_fields_is_usable_through_its_traits")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Shape
            expect private sides: number
            public function describe(self): string
                return `{self.sides} sides`
            end
        end
        class Tri implements Shape
            private sides: number = 3
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_members_are_named_after_the_trait_in_errors")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait P
            expect private secret: number
            expect public const k: number
        end
        class A implements P
            private secret: number = 1
            public const k: number = 2
        end
        local function f(p: P)
            local _ = p.secret
            p.k = 3
        end
        f(A())
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ("Field 'secret' of trait 'P' is private; accessing it here will raise a runtime error", toString(result.errors[0]));
    CHECK_EQ(
        "Field 'k' of trait 'P' is constant; assigning to it outside of '__init' will raise a runtime error", toString(result.errors[1])
    );
}


TEST_CASE_FIXTURE(ClassesFixture, "a_generic_trait_can_return_a_generic_class_declared_below_it")
{
    ScopedFastFlag _[4]{
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuauExportValueSyntax, true},
    };
    // A class implementing a generic trait copies every `List<...>` its members mention. Each copy used to take a
    // constraint of its own, and the user's 60-member list went past the default limit of 1000. This one needs well
    // under 100.
    ScopedFastInt constraintLimit{FInt::LuauSolverConstraintLimit, 100};

    // The trait's `List<T>` is written before `List` exists, so instantiating the trait's members into `List` copied it
    // unexpanded, and the copy escaped the module.
    CheckResult result = check(R"(
        export trait Listable<T>
            expect public inner: { T }
            public function derive<U>(self, inner: { U }): List<U>
                return List(inner)
            end
            public function map<U>(self, mapper: (T) -> U): List<U>
                const mapped = {}
                for index, value in self.inner do
                    mapped[index] = mapper(value)
                end
                return self:derive(mapped)
            end
            public function filter(self, predicate: (T) -> boolean): List<T>
                const kept = {}
                for _, value in self.inner do
                    if predicate(value) then
                        kept[#kept + 1] = value
                    end
                end
                return self:derive(kept)
            end
            public function first(self): T?
                return self.inner[1]
            end
        end

        export class List<T>(
            inner: { T } = {}
        ) implements Listable<T>
            public inner
        end

        local lengths = List({ "a", "bb" }):map(function(s: string) return #s end)
        local long = lengths:filter(function(n: number) return n > 1 end)
        local n = long:first()
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("number?", toString(requireType("n")));
}


TEST_CASE_FIXTURE(ClassesFixture, "implementing_a_trait_that_failed_to_export_is_reported_at_the_entry")
{
    ScopedFastFlag _[3]{{FFlag::LuwuTraits, true}, {FFlag::LuauExportValueSyntax, true}, {FFlag::LuauExportValueTypecheck, true}};
    // Loads the builtins first, which the limit below is too small for
    getFrontend();
    // Too small for the trait to be exported, so `A.Shown` is the error type in B
    ScopedFastInt childLimit{FInt::LuauTarjanChildLimit, 2};

    fileResolver.source["game/A"] = R"(
        export trait Shown
            public function show(self): string
                return "shown"
            end
        end
    )";

    fileResolver.source["game/B"] = R"(
        local A = require(game.A)
        class Thing implements A.Shown
        end
    )";

    getFrontend().check("game/A");
    CheckResult result = getFrontend().check("game/B");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(
        "This trait failed to typecheck, so class 'Thing' gets none of its members; check the errors where it is defined",
        toString(result.errors[0])
    );
}


TEST_CASE_FIXTURE(ClassesFixture, "a_generic_class_with_many_generic_methods_checks_in_linear_time")
{
    ScopedFastFlag _[3]{{FFlag::LuwuDefaultArguments, true}, {FFlag::LuwuGenericNominals, true}, {FFlag::LuauExportValueSyntax, true}};

    // Each `m<U>(): List<U>` names its own instantiation of `List`. Building every instantiation's members up front made
    // n instantiations of n members each, which reported "too complex" when the module was exported at about 70 methods,
    // and walking them took time n^4.
    std::string source = "export class List<T>(inner: { T } = {})\n    public inner\n";
    for (int i = 0; i < 300; ++i)
        source += format("    public function m%d<U>(self, f: (T) -> U): List<U>\n        return List({})\n    end\n", i);
    source += "end\nlocal lengths = List({ \"a\" }):m0(function(s: string) return #s end)\nlocal n = lengths.inner\n";

    CheckResult result = check(source);

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("{number}", toString(requireType("n")));
}

TEST_CASE_FIXTURE(ClassesFixture, "a_class_implements_a_large_generic_trait_from_another_module")
{
    ScopedFastFlag _[5]{
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuauExportValueTypecheck, true},
    };

    // The trait's module used to fail to export (see above), so `A.Listable` was the error type in B and `Components`
    // got none of its members
    std::string library = "export trait Listable<T>\n    expect public inner: { T }\n";
    for (int i = 0; i < 80; ++i)
        library += format("    public function m%d<U>(self, f: (T) -> U): List<U>\n        return List({})\n    end\n", i);
    library += R"(
    public function push_back(self, item: T)
        table.insert(self.inner, item)
        return self
    end
end

export class List<T>(inner: { T } = {}) implements Listable<T>
    public inner
end
)";
    fileResolver.source["game/A"] = library;

    fileResolver.source["game/B"] = R"(
        local A = require(game.A)
        class Components(inner: { string } = {}) implements A.Listable<string>
            public inner
        end
        local c = Components():push_back("a")
        local first = c.inner[1]
    )";

    getFrontend().check("game/A");
    CheckResult result = getFrontend().check("game/B");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("string", toString(requireType("game/B", "first")));
}


TEST_CASE_FIXTURE(ClassesFixture, "a_table_literal_argument_takes_the_expected_type_argument")
{
    ScopedFastFlag _[2]{{FFlag::LuwuDefaultArguments, true}, {FFlag::LuwuGenericNominals, true}};

    // The literal's own type is `{ kind: "NotFound", path: string }`, and type arguments are invariant, so `T` has to be
    // `Data` for the call to produce the annotated type. A literal that doesn't fit `Data` gets its own type.
    CheckResult result = check(R"(
        type Data = { kind: "NotFound" | "Denied", path: string }

        class Pod<T>
            public data: T
        end
        class WithInit<T>
            public data: T
            public function __init(self, data: T)
                self.data = data
            end
        end
        class Primary<T>(public data: T)
        end

        local a: Pod<Data> = Pod { data = { kind = "NotFound", path = "/a" } }
        local b: WithInit<Data> = WithInit({ kind = "Denied", path = "/b" })
        local c: Primary<Data> = Primary({ kind = "NotFound", path = "/c" })
        local function fail(): Primary<Data>
            return Primary({ kind = "Denied", path = "/d" })
        end
        local wrong: Primary<Data> = Primary({ kind = "Nope", path = "/e" })
    )");

    // the last line: "Nope" is not a kind
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    REQUIRE(get<TypeMismatch>(result.errors[0]));
    CHECK_EQ(21, result.errors[0].location.begin.line);
}


TEST_CASE_FIXTURE(ClassesFixture, "a_generic_class_static_is_generic_over_the_class_generics")
{
    ScopedFastFlag _[2]{{FFlag::LuwuDefaultArguments, true}, {FFlag::LuwuGenericNominals, true}};

    // Nothing instantiates `T` when a static is read through the class value, however the class value was reached
    CheckResult result = check(R"(
        class Box<T>(public value: T)
            public function make(v: T): Box<T>
                return Box(v)
            end
        end
        local direct = Box.make("str")
        local b: Box<number> = Box(5)
        local viaOf = class.of(b).make("str")
        local typed: class<Box<number>> = Box
        local viaAnnotation = typed.make("str")
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Box<string>", toString(requireType("direct")));
    CHECK_EQ("Box<string>", toString(requireType("viaOf")));
    CHECK_EQ("Box<string>", toString(requireType("viaAnnotation")));
}

TEST_CASE_FIXTURE(ClassesFixture, "an_alias_of_class_of_a_generic_class_is_not_an_unapplied_type_function")
{
    ScopedFastFlag _[2]{{FFlag::LuwuDefaultArguments, true}, {FFlag::LuwuGenericNominals, true}};

    CheckResult result = check(R"(
        class Box<T>(public value: T)
        end
        type BoxClass = class<Box<number>>
        local c: BoxClass = Box
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}


TEST_CASE_FIXTURE(BuiltinsFixture, "type_functions_take_classes_and_traits_as_types")
{
    ScopedFastFlag _[4]{
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuwuGenericNominals, true},
    };

    // A type function sees a class's members as code outside the class does: no private members, no constructor. A
    // generic class's `__init` is generic over the class's generics, so passing `List<number>` used to fail to read it
    // back ("Encountered unexpected generic").
    CheckResult result = check(R"(
        class Account(public owner: string, private balance: number)
            public function deposit(self, n: number)
                self.balance += n
            end
        end
        class List<T>(public inner: { T })
            public function map<U>(self, f: (T) -> U): List<U>
                return List({})
            end
        end
        trait Named
            expect public name: string
        end
        class Dog(public name: string) implements Named
        end

        type function keysOf(t)
            local names = {}
            for k in t:properties() do
                table.insert(names, k)
            end
            return types.unionof(table.unpack(names))
        end
        type function boxed(t)
            return types.newtable({ [types.singleton("item")] = { read = t, write = t } })
        end

        local deposit: keysOf<Account> = "deposit"
        local balance: keysOf<Account> = "balance"
        local map: keysOf<List<number>> = "map"
        local name: keysOf<Named> = "name"
        local item: boxed<List<string>> = { item = List({ "a" }) }
        local wrongItem: boxed<List<string>> = { item = List({ 1 }) }
        local named: boxed<Named> = { item = Dog("rex") }
    )");

    // `balance` is private, and a `List<number>` is not a `List<string>`
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(29, result.errors[0].location.begin.line);
    CHECK_EQ(33, result.errors[1].location.begin.line);
}

TEST_CASE_FIXTURE(ClassesFixture, "misspelled_field_write_reports_the_field_as_not_found")
{
    CheckResult result = check(R"(
        class Cat(name: string)
            function rename(self, n: string)
                self.nmae = n
            end
        end

        Cat.nmae = 1
    )");

    // not "Property nmae of type 'Cat' is read-only", which is what an extern type gets
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    // Luwu (helpful subtyping errors): the object's `nmae` is one typo from `name`; the class has no `name`
    if (FFlag::LuwuHelpfulSubtypingErrors)
        CHECK_EQ("Did you mean 'self.name' instead of 'self.nmae'?", toString(result.errors[0]));
    else
        CHECK_EQ("Member 'nmae' not found in object 'Cat'", toString(result.errors[0]));
    CHECK_EQ("Member 'nmae' not found in class 'Cat'", toString(result.errors[1]));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "type_of_an_object_class_or_trait_value_compared_with_another_kind")
{
    ScopedFastFlag classes{FFlag::LuwuClasses, true};
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    ScopedFastFlag classGlobal{FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true};

    CheckResult result = check(R"(
        trait Named end
        class Cat(name: string) end
        class Dog(name: string) implements Named end

        local function f(c: Cat, n: Named, u: Cat | Dog)
            local a = type(c) == "table"
            local b = typeof(c) ~= "Cat"
            local d = type(Cat) == "table"
            local e = typeof(n) == "Named"
            local g = type(u) == "table"

            -- the right kind, a plain table, and a local named `type` are all fine
            local ok1 = type(c) == "object"
            local ok2 = typeof(Cat) == "class"
            local ok3 = type({}) == "table"
            local type = function(_: Cat): string return "table" end
            local ok4 = type(c) == "table"
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(5, result);
    CHECK_EQ(
        "'type' of an object of class 'Cat' is always \"object\", so comparing it with \"table\" is always false; to check whether a value "
        "is an object of class 'Cat', use 'class.isinstance(value, Cat)'",
        toString(result.errors[0])
    );
    CHECK_EQ(
        "'typeof' of an object of class 'Cat' is always \"object\", so comparing it with \"Cat\" is always true; to check whether a value "
        "is an object of class 'Cat', use 'class.isinstance(value, Cat)'",
        toString(result.errors[1])
    );
    CHECK_EQ("'type' of class 'Cat' is always \"class\", so comparing it with \"table\" is always false", toString(result.errors[2]));
    CHECK_EQ(
        "'typeof' of an object implementing 'Named' is always \"object\", so comparing it with \"Named\" is always false; to check whether a "
        "value implements 'Named', use 'class.implements(value, Named)'",
        toString(result.errors[3])
    );
    CHECK_EQ("'type' of 'Cat | Dog' is always \"object\", so comparing it with \"table\" is always false", toString(result.errors[4]));
}

TEST_CASE_FIXTURE(ClassesFixture, "comparing_an_object_with_a_class_explains_and_suggests_narrowing")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Named end
        class Cat(name: string) implements Named end
        class Dog(name: string) end

        local function f(d: Dog, o: object, u: Cat | Dog, n: Named)
            local a = d == Cat
            local b = o == Cat
            local c = u == Cat
            local e = n == Named
            local g = d == Named
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(5, result);
    CHECK_EQ(
        "Cannot compare unrelated types 'Dog' and 'class<Cat>' with '=='\n\n"
        "Help (comparing class with object of class):\n"
        "  - the type annotation 'Dog' refers to an object of 'class<Dog>'\n"
        "  - 'class<Cat>' is a class itself (what you call to make 'Cat' objects)\n"
        "  - A 'Dog' cannot be a 'Cat'",
        toString(result.errors[0])
    );
    CHECK_EQ(
        "Cannot compare unrelated types 'object' and 'class<Cat>' with '=='\n\n"
        "Help (comparing class with object of class):\n"
        "  - An object cannot be a class\n"
        "  - To narrow 'o' into a 'Cat', use 'class.isinstance(o, Cat)'",
        toString(result.errors[1])
    );
    CHECK_EQ(
        "Cannot compare unrelated types 'Cat | Dog' and 'class<Cat>' with '=='\n\n"
        "Help (comparing class with object of class):\n"
        "  - the object 'u' could be a 'Cat', but you're comparing it with the class itself (did you mean to narrow it instead?)\n"
        "  - To narrow 'u' into a 'Cat', use 'class.isinstance(u, Cat)'",
        toString(result.errors[2])
    );
    CHECK_EQ(
        "Cannot compare unrelated types 'Named' and 'trait<Named>' with '=='\n\n"
        "Help (comparing trait with object):\n"
        "  - the object 'n' implements 'Named', but you're comparing it with the trait itself (did you mean to narrow it instead?)\n"
        "  - To narrow 'n' into a 'Named', use 'class.implements(n, Named)'",
        toString(result.errors[3])
    );
    CHECK_EQ(
        "Cannot compare unrelated types 'Dog' and 'trait<Named>' with '=='\n\n"
        "Help (comparing trait with object):\n"
        "  - the type annotation 'Dog' refers to an object of 'class<Dog>'\n"
        "  - 'trait<Named>' is a trait itself, not an object that implements it\n"
        "  - A 'Dog' doesn't implement 'Named'",
        toString(result.errors[4])
    );
}

TEST_CASE_FIXTURE(BuiltinsFixture, "objects_passed_where_the_table_library_wants_a_table")
{
    ScopedFastFlag classes{FFlag::LuwuClasses, true};
    ScopedFastFlag classGlobal{FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true};

    CheckResult result = check(R"(
        class Cat(name: string) end

        local function f(c: Cat)
            setmetatable(c, {})
            local a = table.clone(c)
            rawset(c, "name", "b")
            local b = next(c)
            local d = rawget(c, "name")
            table.freeze(c)
            return a, b, d
        end

        local function length(x: string | { number }): number
            return #x
        end
        local function h(c: Cat)
            return length(c)
        end

        -- generic code passing a `T` along is not affected
        local function g<T>(t: T): T
            return table.clone(t)
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(7, result);
    const std::string expected = "Expected this to be a table, but got an object of class 'Cat'; objects are not tables";
    // setmetatable, table.clone, rawset, next, rawget
    for (size_t i = 0; i < 5; ++i)
        CHECK_EQ(expected, toString(result.errors[i]));
    // table.freeze: `setmetatable(c, {})` above left `c` an object, not a metatable wrapped around one
    CHECK_EQ(expected, toString(result.errors[5]));
    CHECK_EQ("Expected this to be a string or a table, but got an object of class 'Cat'; objects are not tables", toString(result.errors[6]));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "getmetatable_of_an_object_or_class_is_nil")
{
    ScopedFastFlag classes{FFlag::LuwuClasses, true};
    ScopedFastFlag classGlobal{FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true};

    CheckResult result = check(R"(
        class Cat(name: string) end

        local function f(c: Cat)
            return getmetatable(c), getmetatable(Cat)
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("(Cat) -> (nil, nil)", toString(requireType("f")));
}

// Luwu Traits (rfcs/classes/traits.md): a class or trait value iterates and takes operators with its own metamethods
TEST_CASE_FIXTURE(BuiltinsFixture, "class_and_trait_values_use_their_metamethods")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    CheckResult result = check(R"(
        class Registry
            static names = { "a", "b" }
            static function __iter(Self)
                local i = 0
                return function()
                    i += 1
                    return Self.names[i]
                end
            end
            static function __len(Self): number
                return #Self.names
            end
            static function __add(Self, other: number): string
                return "added"
            end
        end
        trait Things
            own function __len(Self): number
                return 2
            end
        end
        trait Silent
        end
        for name in Registry do
            local _s: string = name
        end
        local count = #Registry
        local added = Registry + 1
        local things = #Things
        for _ in Silent do end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(toString(requireType("count")), "number");
    CHECK_EQ(toString(requireType("added")), "string");
    CHECK_EQ(toString(requireType("things")), "number");
    CHECK_EQ(result.errors[0].location.begin.line, 30);
    CHECK(toString(result.errors[0]).find("an own '__iter'") != std::string::npos);
}

// Luwu Traits (rfcs/classes/traits.md): a class value on the right of an operator takes its own reflected operator
TEST_CASE_FIXTURE(BuiltinsFixture, "class_values_use_their_reflected_operators")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    CheckResult result = check(R"(
        class Scale
            static function __rmul(Self, other: number): number
                return other * 10
            end
        end
        local scaled = 3 * Scale
        local wrong = 3 + Scale
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(toString(requireType("scaled")), "number");
    CHECK(toString(result.errors[0]).find("'__radd'") != std::string::npos);
}

// Luwu Traits (rfcs/classes/traits.md): a trait's metamethod goes to every value its placement names, and objects of two
// classes it gives one `__lt` compare through it
TEST_CASE_FIXTURE(BuiltinsFixture, "trait_metamethods_follow_their_placement")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuClasses, true}, {FFlag::LuwuTraits, true}};

    CheckResult result = check(R"(
        trait Ranked
            expect rank: number
            function __lt(self, other: Ranked): boolean
                return self.rank < other.rank
            end
            static function __le(Self, b): boolean
                return true
            end
            inherit(classes) function __len(Self): number
                return 1
            end
        end
        class Low(rank: number) implements Ranked end
        class High(rank: number) implements Ranked end
        class Other(rank: number)
            function __lt(self, other: Other): boolean
                return true
            end
        end
        local objects = Low(1) < High(2)
        local classes = Low <= High
        local trait = Ranked <= Ranked
        local length = #Low
        local _unrelated = Low(1) < Other(2)
        local _objectLength = #Low(1)
        local _traitLength = #Ranked
    )");

    CHECK_EQ(toString(requireType("objects")), "boolean");
    CHECK_EQ(toString(requireType("classes")), "boolean");
    CHECK_EQ(toString(requireType("trait")), "boolean");
    CHECK_EQ(toString(requireType("length")), "number");

    // `Other` has its own `__lt`, and `inherit(classes)` gives `__len` to neither objects nor the trait value
    std::vector<int> lines;
    for (const TypeError& error : result.errors)
        lines.push_back(error.location.begin.line);
    CHECK(std::find(lines.begin(), lines.end(), 24) != lines.end());
    CHECK(std::find(lines.begin(), lines.end(), 25) != lines.end());
    CHECK(std::find(lines.begin(), lines.end(), 26) != lines.end());
    for (int line : lines)
        CHECK(line >= 24);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "iterating_an_object_without_iter_names_the_missing_metamethod")
{
    ScopedFastFlag classes{FFlag::LuwuClasses, true};
    ScopedFastFlag classGlobal{FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true};
    ScopedFastFlag genericNominals{FFlag::LuwuGenericNominals, true};

    CheckResult result = check(R"(
        class Bag(items: { number }) end
        class Box<T>(item: T) end

        local function f(b: Bag, x: Box<number>)
            for k, v in b do end
            for k, v in x do end
            for k, v in Bag do end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ("Cannot iterate over an object of class 'Bag': its class doesn't define '__iter'", toString(result.errors[0]));
    CHECK_EQ("Cannot iterate over an object of class 'Box<number>': its class doesn't define '__iter'", toString(result.errors[1]));
    CHECK_EQ("Cannot iterate over class 'Bag' itself: it doesn't define a static '__iter'", toString(result.errors[2]));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "binding_too_many_loop_variables_over_an_object_names_its_class")
{
    ScopedFastFlag classes{FFlag::LuwuClasses, true};
    ScopedFastFlag classGlobal{FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true};

    CheckResult result = check(R"(
        class Lines(text: string)
            function __iter(self): () -> string?
                return nil :: any
            end
        end

        local function f(lines: Lines)
            for _, line in lines do end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(
        "Did you mean 'for line in lines' without the placeholder? Iterating over an object of class 'Lines' only produces one value",
        toString(result.errors[0])
    );
}

// Luwu Traits (rfcs/classes/traits.md): `Self` in a trait method is the class it is called on
TEST_CASE_FIXTURE(ClassesFixture, "trait_self_is_the_implementing_class")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}};

    CheckResult result = check(R"(
        trait Aliased
            private _aliases: { string } = {}
            public function aliases(self, alias: string): Self
                self._aliases[#self._aliases + 1] = alias
                return self
            end
        end

        trait Unprefixed needs Aliased
            public function aliases(self, alias: string): Self
                self._aliases[#self._aliases + 1] = alias
                return self
            end
        end

        class Command(public name: string) implements Unprefixed
            public function run(self): Self
                return self
            end
        end

        local c = Command("run"):aliases("r"):run()
        local viaTrait: Unprefixed = c
        local back = viaTrait:aliases("x")
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Command", toString(requireType("c")));
    CHECK_EQ("Unprefixed", toString(requireType("back")));
}

// Luwu Traits (rfcs/classes/traits.md): a trait field naming `Self` has each implementing class's own type in that class
TEST_CASE_FIXTURE(ClassesFixture, "trait_self_fields_are_the_implementing_class")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}};

    CheckResult result = check(R"(
        trait Linked
            public next: Self? = nil
            public children: { Self } = {}
        end

        class Node(public name: string) implements Linked
        end
        class Other() implements Linked
        end
        class Overrides() implements Linked
            public next: number? = nil
        end

        local n = Node("a")
        local next = n.next
        local kids = n.children
        local viaTrait: Linked = n
        local traitNext = viaTrait.next
        n.next = Other()
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    // the override has to fit `Self?` as Overrides has it
    CHECK_EQ(result.errors[0].location.begin.line, 11);
    // `next` is a `Node?` on a Node
    CHECK_EQ(result.errors[1].location.begin.line, 19);
    CHECK_EQ("Node?", toString(requireType("next")));
    CHECK_EQ("{Node}", toString(requireType("kids")));
    CHECK_EQ("Linked?", toString(requireType("traitNext")));
}

// Luwu Traits (rfcs/classes/traits.md): a trait field passing `Self` to a generic alias resolves in a scope the module owns,
// so the solver can still look the alias up (a freed scope crashed under ASan)
TEST_CASE_FIXTURE(ClassesFixture, "trait_self_fields_through_generic_aliases")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}};

    CheckResult result = check(R"(
        type Alias<T> = { T }
        type Pair<A, B> = { a: A, b: B }
        trait Listed
            public all: Alias<Self> = {}
            public pair: Pair<Self, number>? = nil
        end

        class Item() implements Listed
        end

        local all = Item().all
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Alias<Item>", toString(requireType("all")));
}

// Luwu Traits (rfcs/classes/traits.md): a parameter annotated `Self` has the trait's members like `self`
TEST_CASE_FIXTURE(ClassesFixture, "trait_self_annotated_values_have_the_traits_members")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}};

    CheckResult result = check(R"(
        --!strict
        trait Sized
            expect const value: number

            function __add(self, other: Self): number
                return self.value + other.value
            end

            function larger(self, other: Self): Self
                if other:size() > self.value then
                    return other
                end
                return self
            end

            function size(self): number
                return self.value
            end

            function total(self, last: Self?): number
                local sum = self.value
                if last then
                    sum += last.value
                end
                return sum
            end
        end

        class Meters(public const value: number) implements Sized
        end

        local sum = Meters(1) + Meters(2)
        local larger = Meters(1):larger(Meters(2))
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("number", toString(requireType("sum")));
    CHECK_EQ("Meters", toString(requireType("larger")));
}

// Luwu Traits (rfcs/classes/traits.md): a trait function returning only `self` or `class.of(self)(...)` returns `Self`, and an
// implementing class's copy has the class for `Self`
TEST_CASE_FIXTURE(ClassesFixture, "trait_self_returns_infer_self")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}};

    CheckResult result = check(R"(
        trait Aliased
            expect public function __init(self)
            public function chain(self)
                return self
            end
            public function copy(self)
                return class.of(self)()
            end
        end

        class Command() implements Aliased
            public function run(self) end
        end

        local c = Command():chain():copy()
        c:run()
        local viaTrait: Aliased = Command()
        local back = viaTrait:chain()
        local inClass = Command().chain
        local inTrait = viaTrait.chain
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Command", toString(requireType("c")));
    CHECK_EQ("Aliased", toString(requireType("back")));
    CHECK_EQ("(Command) -> Command", toString(requireType("inClass")));
    CHECK_EQ("(Self) -> Self", toString(requireType("inTrait")));
}

// Luwu Traits (rfcs/classes/traits.md): an override returning the trait where the overridden function returns `Self`
TEST_CASE_FIXTURE(ClassesFixture, "trait_self_mismatch_explains_self")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}};

    CheckResult result = check(R"(
        trait Aliased
            public function aliases(self, first: string): Self
                return self
            end
        end
        trait Unprefixed needs Aliased
            public function aliases(self, first: string): Unprefixed
                return self
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(
        toString(result.errors[0]),
        "Expected this function to return 'Self', but got 'Unprefixed'\n"
        "`Self` is the class this is called on, and a `Unprefixed` may be a different class, so this has to be `Self` too: "
        "`self`, or `class.of(self)(...)` for a new object of its class"
    );
}

// Luwu Traits (rfcs/classes/traits.md): an override takes the parameter and return types it leaves out from the function it
// overrides, in a trait that needs the overridden one's trait and in a class implementing it
TEST_CASE_FIXTURE(ClassesFixture, "trait_overrides_infer_their_signature")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}};

    CheckResult result = check(R"(
        trait Aliased
            public function aliases(self, first: string, ...: string): Self
                return self
            end
            public function describe(self, verbose: boolean): string
                return ""
            end
        end
        trait Unprefixed needs Aliased
            public function aliases(self, first, ...)
                return self
            end
        end
        class Command() implements Unprefixed
            public function describe(self, verbose)
                return "cmd"
            end
        end

        local inTrait = Unprefixed.aliases
        local inClass = Command().describe
        local c = Command():aliases("a", "b")
        c:describe(5)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 23);
    CHECK_EQ("(Self, string, ...string) -> Self", toString(requireType("inTrait")));
    CHECK_EQ("(Command, boolean) -> string", toString(requireType("inClass")));
    CHECK_EQ("Command", toString(requireType("c")));
}

// Luwu Traits (rfcs/classes/traits.md): `Self` in a class is the class, with its own generics
TEST_CASE_FIXTURE(ClassesFixture, "class_self_is_the_class")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}};

    CheckResult result = check(R"(
        class Box<T>(public value: T)
            public function with(self, value: T): Self
                self.value = value
                return self
            end
        end

        local b = Box(1):with(2)
        local wrong: Box<string> = Box(1):with(2)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 9);
    CHECK_EQ("Box<number>", toString(requireType("b")));
}

// Luwu Traits (rfcs/classes/traits.md): the value `Self` constructs the class in a class, and the receiver's class in a
// trait method (through the trait's expected constructor)
TEST_CASE_FIXTURE(ClassesFixture, "self_class_value_constructs")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}};

    CheckResult result = check(R"(
        trait Cloner
            expect value: number
            expect function __init(self, value: number)
            function clone(self)
                return Self(self.value)
            end
            function wrong(self)
                return Self("one")
            end
        end

        class Plain(value: number) implements Cloner
            function twin(self)
                return Self(self.value)
            end
        end

        local cloned = Plain(1):clone()
        local twin = Plain(1):twin()
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 8);
    CHECK_EQ("Plain", toString(requireType("cloned")));
    CHECK_EQ("Plain", toString(requireType("twin")));
}

// Luwu Traits (rfcs/classes/traits.md): a type the code names `Self` itself, like a trait parameter, isn't replaced
TEST_CASE_FIXTURE(ClassesFixture, "trait_parameter_named_self_wins")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}};

    CheckResult result = check(R"(
        trait Fluent<Self>
            public function again(self): Self
                return self :: any
            end
        end

        class Thing() implements Fluent<Thing>
        end

        local t = Thing():again()
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Thing", toString(requireType("t")));
}

// Luwu Traits (rfcs/classes/traits.md): typing traits, classes that implement them, and their uses
const char* const kTraitTypewriterAfter = R"(
local unrelated = 1
print(unrelated + 1)
)";

TEST_CASE_FIXTURE(ClassesFixture, "typing_trait_declarations")
{
    ScopedFastFlag _[2]{{FFlag::LuwuTraits, true}, {FFlag::LuwuDefaultArguments, true}};
    const char* before = "local a = 1\n";

    const char* members = "trait Greeter\n"
                          "    expect name: string\n"
                          "    greeting = \"hello\"\n"
                          "\n"
                          "    function greet(self): string\n"
                          "        return self.greeting .. \", \" .. self.name\n"
                          "    end\n"
                          "end";
    checkTypewriting(*this, before, members, kTraitTypewriterAfter);

    const char* parameters = "trait Item(category: string, count = 0)\n"
                             "    expect name: string\n"
                             "    final kind = \"item\"\n"
                             "    expect function used?(self)\n"
                             "end";
    checkTypewriting(*this, before, parameters, kTraitTypewriterAfter);

    const char* access = "trait Toggle\n"
                         "    expect private model: string\n"
                         "    private on = false\n"
                         "    public function toggle(self): boolean\n"
                         "        self.on = not self.on\n"
                         "        return self.on\n"
                         "    end\n"
                         "end";
    // `self.` with no name yet is also an incomplete statement, a plain-Luau cascade that fix-existing-cascades (#63)
    // removes
    checkTypewriting(*this, before, access, kTraitTypewriterAfter, {"Incomplete statement"});
}

// Luwu Traits (rfcs/classes/traits.md): `shared` members are read through objects and the class, `static` ones only
// through the class, and only the class value writes either
TEST_CASE_FIXTURE(ClassesFixture, "member_placements_are_typed")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        class Cat(name: string)
            shared species = "Felis catus"
            static count = 0
            static const MAX = 10

            function new(name: string): Cat
                Cat.count += 1
                return Cat(name)
            end

            shared function describe(): string
                return Cat.species
            end
        end

        local taz = Cat.new("taz")
        local a = taz.species
        local b = Cat.species
        local c = Cat.count
        local d = taz.describe()
        Cat.species = "cat"
        taz.species = "dog"
        local e = taz.count
        local f = taz.new
        Cat.MAX = 3
    )");

    LUAU_REQUIRE_ERROR_COUNT(4, result);
    CHECK_EQ("string", toString(requireType("a")));
    CHECK_EQ("string", toString(requireType("b")));
    CHECK_EQ("number", toString(requireType("c")));
    CHECK_EQ("string", toString(requireType("d")));

    CHECK_EQ(result.errors[0].location.begin.line, 22);
    CHECK_EQ(
        toString(result.errors[0]),
        "taz.species is shared between all objects of its class and cannot be mutated through this object; mutate it through class 'Cat' "
        "instead"
    );
    // a static member, a field or a function, isn't read through an object
    CHECK_EQ(result.errors[1].location.begin.line, 23);
    CHECK_EQ(result.errors[2].location.begin.line, 24);
    // not even `__init` writes a const field on the class value
    CHECK_EQ(result.errors[3].location.begin.line, 25);
    CHECK_EQ(toString(result.errors[3]), "'MAX' is a const field of class 'Cat' and can't be assigned");
}

// Luwu Traits (rfcs/classes/traits.md): an `inherit(...)` pattern no keyword spells gives each reader it names the member,
// and only those
TEST_CASE_FIXTURE(ClassesFixture, "inherit_patterns_are_typed")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Pokeable
            inherit(own & objects) able = true
            inherit(classes) made = 0
            inherit(classes & objects) kind = "poke"

            inherit(objects) function poke(self): string
                return "poked"
            end

            inherit(classes) function make(): string
                return "made"
            end
        end

        class Poker implements Pokeable
            inherit(objects) function jab(self): string
                return "jab"
            end
        end

        local poker = Poker()
        local a = poker.able
        local b = Pokeable.able
        local c = Poker.made
        local d = Poker.kind
        local e = poker.kind
        local f = poker:poke()
        local g = Poker.make()
        local h = poker:jab()
        local _ = Poker.jab
        local _ = Poker.poke
        local _ = Pokeable.made
        local _ = Pokeable.poke
        local _ = poker.made
    )");

    LUAU_REQUIRE_ERROR_COUNT(5, result);
    CHECK_EQ("boolean", toString(requireType("a")));
    CHECK_EQ("boolean", toString(requireType("b")));
    CHECK_EQ("number", toString(requireType("c")));
    CHECK_EQ("string", toString(requireType("d")));
    CHECK_EQ("string", toString(requireType("e")));
    CHECK_EQ("string", toString(requireType("f")));
    CHECK_EQ("string", toString(requireType("g")));
    CHECK_EQ("string", toString(requireType("h")));

    // the class value doesn't have a member only objects read, the trait's value one without `own`, and objects one without
    // `objects`
    for (size_t i = 0; i < 5; ++i)
    {
        CHECK_EQ(result.errors[i].location.begin.line, 30 + i);
        CHECK(get<UnknownProperty>(result.errors[i]));
    }
}

// Luwu Traits (rfcs/classes/traits.md): `inherit(traits)` gives every trait needing the declaring one, through any chain, the
// member on its value. A class method's `Self` there is `trait<Trait>`, which those traits' values are.
TEST_CASE_FIXTURE(ClassesFixture, "inherit_traits_expectations_are_met_by_the_traits_a_class_implements")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Codec
            expect trait to implement inherit(traits) function encode(Self, value: unknown): string
        end

        trait TreeParser needs Codec
            inherit(traits) function encode(Self, value: unknown): string
                return "tree"
            end
        end

        trait Json needs TreeParser
        end

        class Doc implements Json
        end

        trait Plain needs Codec
        end

        class Note implements Plain
        end

        local encoded = Json:encode(1)
    )");

    // Json has TreeParser's copy of `encode`, and Plain has none
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("string", toString(requireType("encoded")));
    CHECK_EQ(result.errors[0].location.begin.line, 20);
    CHECK(toString(result.errors[0]).find("Define 'own encode' in trait 'Plain'") != std::string::npos);
}

TEST_CASE_FIXTURE(ClassesFixture, "inherit_traits_members_reach_needing_traits")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait TreeParser
            inherit(traits) name = "tree"

            inherit(traits) function parse(Self, text: string): string
                return `{Self.name} {text}`
            end
        end

        trait Json needs TreeParser
        end

        trait Luwon needs Json
        end

        class Doc implements Json
        end

        local a = Json:parse("x")
        local b = Luwon.name
        local _ = TreeParser.name
        local _ = Doc.name

        trait A inherit(traits) x = 1 end
        trait B inherit(traits) x = 2 end
        trait C needs A, B end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ("string", toString(requireType("a")));
    CHECK_EQ("string", toString(requireType("b")));

    // two needed traits giving the same member leave the needing trait to choose, reported as the needs are resolved
    CHECK_EQ(result.errors[0].location.begin.line, 25);
    CHECK(toString(result.errors[0]).find("gets 'x' from both") != std::string::npos);

    // only the traits that need TreeParser have its members: not TreeParser itself, nor the classes implementing them
    CHECK_EQ(result.errors[1].location.begin.line, 20);
    CHECK(get<UnknownProperty>(result.errors[1]));
    CHECK_EQ(result.errors[2].location.begin.line, 21);
    CHECK(get<UnknownProperty>(result.errors[2]));
}

// Luwu Traits (rfcs/classes/traits.md): a trait's `static` and `shared` members land on implementing classes, and its
// `own` ones stay on the trait
// Luwu Traits (rfcs/classes/traits.md): a trait's `own` member and one that objects or class values get can share a name
TEST_CASE_FIXTURE(ClassesFixture, "traits_own_member_shares_its_name_with_an_inherited_one")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        trait Counter
            inherit(objects) count = "a"
            own count = 9
        end
        class Clicks implements Counter end

        const ofObject: string = Clicks().count
        const ofTrait: number = Counter.count
    )"));

    CheckResult onClass = check(R"(
        trait Counter
            inherit(objects) count = "a"
            own count = 9
        end
        class Clicks implements Counter end
        local count = Clicks.count
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, onClass);
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_member_placements_reach_implementing_classes")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Animal
            shared sound = "..."
            static registry: { string } = {}
            own hooks = 0
            own function count(): number
                return Animal.hooks
            end
        end

        class Dog implements Animal
            shared sound = "woof"
        end

        local a = Dog.registry
        local b = Dog().sound
        local c = Animal.hooks
        local d = Animal.count()
        local e = Dog.hooks
        local f = Dog().registry
        local function make(cls: class<Animal>)
            return cls.count
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ("{string}", toString(requireType("a")));
    CHECK_EQ("string", toString(requireType("b")));
    CHECK_EQ("number", toString(requireType("c")));
    CHECK_EQ("number", toString(requireType("d")));
    CHECK_EQ(result.errors[0].location.begin.line, 18);
    CHECK_EQ(result.errors[1].location.begin.line, 19);
    CHECK_EQ(result.errors[2].location.begin.line, 21);
}

// Luwu Traits (rfcs/classes/traits.md): a static member and an object field may share a name: the class value reads the
// static and objects the field, `__ok` included
TEST_CASE_FIXTURE(ClassesFixture, "static_members_and_object_fields_share_names")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        class Counter
            public static count = "total"
            public count = 5
            private static __ok = false
            private __ok = true

            public function bump(self): number
                self.count += 1
                return self.count
            end

            public function oks(self)
                return Counter.__ok, self.__ok
            end
        end

        trait Tally
            static tally = "all"
        end

        class Box implements Tally
            tally = 1
        end

        local c = Counter()
        local a = Counter.count
        local b = c.count
        local g, d = c:oks()
        local e = Box.tally
        local f = Box().tally
        Counter.count = "more"
        c.count = 6
        local h = c.__ok
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ("string", toString(requireType("a")));
    CHECK_EQ("number", toString(requireType("b")));
    CHECK_EQ("boolean", toString(requireType("d")));
    CHECK_EQ("string", toString(requireType("e")));
    CHECK_EQ("number", toString(requireType("f")));
    CHECK_EQ("boolean", toString(requireType("g")));
    // `__ok` is private
    CHECK_EQ(result.errors[0].location.begin.line, 33);

    const char* typed = "class Counter\n"
                        "    private static count = \"total\"\n"
                        "    private count = 5\n"
                        "    private __ok = true\n"
                        "end";
    checkTypewriting(*this, "local a = 1\n", typed, kTraitTypewriterAfter);
}

// Luwu Traits (rfcs/classes/traits.md): `own` in a class is `static`, so an `own` member shares an object field's name
// like `inherit(own)` does
TEST_CASE_FIXTURE(ClassesFixture, "own_members_and_object_fields_share_names")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        class Counter
            own count = 0
            count: string
        end

        class Patterned
            inherit(own) count = 0
            count: string
        end

        local a = Counter.count
        local b = Counter { count = "a" }.count
        local c = Patterned.count
        local d = Patterned { count = "a" }.count
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("number", toString(requireType("a")));
    CHECK_EQ("string", toString(requireType("b")));
    CHECK_EQ("number", toString(requireType("c")));
    CHECK_EQ("string", toString(requireType("d")));
}

// Luwu Traits (rfcs/classes/traits.md): a function only objects read and one only the class value reads share a name, in a
// class and through a trait
TEST_CASE_FIXTURE(ClassesFixture, "objects_only_and_class_only_functions_share_names")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Speaker
            inherit(objects) function speak(self): number return 1 end
            function speak(Self): string return "class" end
        end
        class Dog implements Speaker end

        class Cat
            inherit(objects) function meow(self): number return 1 end
            function meow(Self): string return "class" end
            count = 5
            function count(Self): string return "class" end
        end

        local a = Dog():speak()
        local b = Dog:speak()
        local c = Cat():meow()
        local d = Cat:meow()
        local e = Cat().count
        local f = Cat:count()
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("number", toString(requireType("a")));
    CHECK_EQ("string", toString(requireType("b")));
    CHECK_EQ("number", toString(requireType("c")));
    CHECK_EQ("string", toString(requireType("d")));
    CHECK_EQ("number", toString(requireType("e")));
    CHECK_EQ("string", toString(requireType("f")));
}

// Luwu Traits (rfcs/classes/traits.md): in a generic class, the class-value function's type belongs to that function, not
// to an objects-only function of the same name
TEST_CASE_FIXTURE(ClassesFixture, "generic_class_objects_only_and_class_only_functions_share_names")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        class Box<T>
            public inherit(objects) function get(self): number return 1 end
            public function get(Self): string return "class" end
        end

        local a = Box():get()
        local b = Box:get()
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("number", toString(requireType("a")));
    CHECK_EQ("string", toString(requireType("b")));
}

// Luwu Traits (rfcs/classes/traits.md): the member of an `inherit()` without words clashes with any other member of the
// same name. The type checker still sees one function per name.
TEST_CASE_FIXTURE(ClassesFixture, "empty_inherit_shares_a_name_with_another_member")
{
    ScopedFastFlag sff{FFlag::LuwuTraits, true};

    for (const char* members : {
             "function a(self) end\n    inherit() function a(self) end",
             "inherit() function a(self) end\n    function a(self) end",
             "inherit(objects) function a(self) end\n    inherit() function a(Self) end",
             "inherit() function a(self) end\n    inherit() function a(self) end",
             "a = 1\n    inherit() function a(self) end",
         })
    {
        for (const char* kind : {"trait", "class"})
        {
            CAPTURE(members);
            CAPTURE(kind);
            CheckResult result = check(std::string(kind) + " Moody\n    " + members + "\nend");
            REQUIRE(!result.errors.empty());
            for (const TypeError& error : result.errors)
            {
                CHECK(get<SyntaxError>(error));
                CHECK(toString(error).find("Duplicate") == std::string::npos);
            }
        }
    }
}

// Luwu Traits (rfcs/classes/traits.md): a shared metamethod next to one that takes `Self` is a syntax error, and the type
// checker still runs on the class or trait. A metamethod that only objects have can be next to it. The two have separate types.
TEST_CASE_FIXTURE(ClassesFixture, "shared_metamethod_next_to_the_values_metamethod")
{
    ScopedFastFlag sff{FFlag::LuwuTraits, true};

    std::string valueForm = "    own function __unm(Self): string return \"value\" end\n";
    for (const char* kind : {"class", "trait"})
    {
        for (const char* self : {"self", "Self"})
        {
            std::string sharedForm = std::string("    shared function __unm(") + self + "): number return 1 end\n";
            for (const std::string& members : {sharedForm + valueForm, valueForm + sharedForm})
            {
                CAPTURE(kind);
                CAPTURE(members);
                CheckResult refused = check(std::string(kind) + " Box\n" + members + "end\nlocal a = -Box");
                REQUIRE(!refused.errors.empty());
                CHECK(get<SyntaxError>(refused.errors[0]));
            }
        }
    }

    std::string objectForm = "    inherit(objects) function __unm(self): number return 1 end\n";
    for (const std::string& members : {objectForm + valueForm, valueForm + objectForm})
    {
        CAPTURE(members);
        LUAU_REQUIRE_NO_ERRORS(check("class Box\n" + members + "end\nlocal a = -Box\nlocal b = -Box()"));
        CHECK_EQ("string", toString(requireType("a")));
        CHECK_EQ("number", toString(requireType("b")));
    }
}

// Luwu Traits (rfcs/classes/traits.md): calling a trait has the generics `__create` ends up with. An unannotated parameter only
// adds a generic when something else depends on its type.
TEST_CASE_FIXTURE(ClassesFixture, "type_arguments_on_a_trait_with_create")
{
    ScopedFastFlag sff{FFlag::LuwuTraits, true};

    CheckResult unannotated = check(R"(
        trait Shape
            function __create(size): nil
                return nil
            end
        end
        local x = Shape<<number>>
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, unannotated);
    const TypeInstantiationCountMismatch* mismatch = get<TypeInstantiationCountMismatch>(unannotated.errors[0]);
    REQUIRE(mismatch);
    CHECK_EQ(mismatch->maximumTypes, 0);

    CheckResult generic = check(R"(
        trait Pick
            function __create<T>(value: T, other): T
                return value
            end
        end
        local picked = Pick<<number>>(1, 2)
        local tooMany = Pick<<number, string>>
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, generic);
    mismatch = get<TypeInstantiationCountMismatch>(generic.errors[0]);
    REQUIRE(mismatch);
    CHECK_EQ(mismatch->maximumTypes, 1);
    CHECK_EQ("number", toString(requireType("picked")));

    // inside `__create`, while its type is still being inferred
    CheckResult inside = check(R"(
        trait Nested
            function __create(first, second): nil
                local nested = Nested<<number, string, ...number, ...string>>
                first = second
                return nil
            end
        end
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, inside);
    CHECK(get<TypeInstantiationCountMismatch>(inside.errors[0]));
}

// Luwu Classes (rfcs/classes): checking a class whose name a type alias already has must not crash on its body's annotations
TEST_CASE_FIXTURE(ClassesFixture, "class_named_like_a_type_alias")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        type C = number
        class C<T>(public a: T)
            x: { T } = {}
            function f(self, p: (number) -> string): T
                local q: string = "a"
                return self.a
            end
        end
        type K = string
        trait K
            y: number
        end
    )");

    size_t duplicates = 0;
    for (const TypeError& error : result.errors)
    {
        if (get<DuplicateTypeDefinition>(error))
            ++duplicates;
    }

    CHECK_EQ(2, duplicates);
}

// Luwu Classes (rfcs/classes): the refused base stays in the syntax tree. Every pass that visits it has to know its defs.
TEST_CASE_FIXTURE(ClassesFixture, "class_that_extends_an_assigned_global")
{
    for (const char* base : {"m", "m.Base", "m[1]"})
    {
        CAPTURE(base);
        CheckResult result = check(std::string("m = {}\nclass A extends ") + base + "\nend");
        REQUIRE(!result.errors.empty());
        CHECK(get<SyntaxError>(result.errors[0]));
    }
}

// Luwu Traits (rfcs/classes/traits.md): one field implementing classes' values read and one objects read can share a name
TEST_CASE_FIXTURE(ClassesFixture, "two_annotated_trait_fields_of_one_name")
{
    ScopedFastFlag sff{FFlag::LuwuTraits, true};

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        trait A
            inherit(traits) x: number = 1
            x: string = "a"
        end
    )"));

    CheckResult unfinished = check("trait A\n    inherit(traits) x\n    x: =\nend");
    REQUIRE(!unfinished.errors.empty());
    CHECK(get<SyntaxError>(unfinished.errors[0]));
}

// Luwu Traits (rfcs/classes/traits.md): an `inherit(traits)` member and an object member of one name each keep their type
TEST_CASE_FIXTURE(ClassesFixture, "inherit_traits_member_shares_a_name_with_an_object_member")
{
    ScopedFastFlag sff{FFlag::LuwuTraits, true};

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        --!strict
        trait Named
            inherit(traits) label: number = 1
            label: string = "object"
            title: string = "object"
            inherit(traits) title: number = 1
            inherit(traits) function describe(): number return 1 end
            inherit(objects) function describe(self): string return "object" end
            inherit(objects) function kind(self): string return "object" end
            inherit(traits) function kind(): number return 1 end
        end

        trait NeedsNamed needs Named end
        trait Renamed needs Named
            label: string = "own object"
        end

        class Thing implements Named end
        class RenamedThing implements Renamed end
        const own: string = RenamedThing().label

        const thing = Thing()
        const strings: { string } = { thing.label, thing.title, thing:describe(), thing:kind() }
        const numbers: { number } = { NeedsNamed.label, NeedsNamed.title, NeedsNamed.describe(), NeedsNamed.kind() }
    )"));
}

// Luwu Classes (rfcs/classes): a syntax error can leave a class with two fields of one name. The second must not fill in the
// type alias that the first one's annotation names.
TEST_CASE_FIXTURE(ClassesFixture, "unfinished_class_with_a_repeated_field_before_a_type_alias")
{
    CheckResult result = check("class Agrees(inner inner:Shape\ntype Shape");

    REQUIRE(!result.errors.empty());
    CHECK(get<SyntaxError>(result.errors[0]));

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        class Agrees(inner: Shape)
            public inner: Shape
        end
        type Shape = { sides: number }
    )"));
}

// Luwu Declare Statements (rfcs/declare-statements.md): the duplicate extern type must not replace the type of the alias
TEST_CASE_FIXTURE(ClassesFixture, "generic_extern_type_named_like_a_type_alias")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        type List = number
        declare extern type List<T> with
            first: T
        end
        local size: List = 1
    )");

    size_t duplicates = 0;
    for (const TypeError& error : result.errors)
    {
        CHECK(!get<TypeMismatch>(error));
        if (get<DuplicateTypeDefinition>(error))
            duplicates++;
    }
    CHECK_EQ(1, duplicates);
}

// Luwu Classes (rfcs/classes): a private `__tostring` can't be read by name outside its class, like any private member
TEST_CASE_FIXTURE(ClassesFixture, "private_metamethods_are_private_members")
{
    CheckResult result = check(R"(
        class Locked
            private key = "hunter2"

            private function __tostring(self): string
                return self.key
            end

            public function describe(self): string
                return self:__tostring()
            end
        end

        local locked = Locked()
        local text = tostring(locked)
        local inside = locked:describe()
        local read = locked.__tostring
        local called = locked:__tostring()
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    for (const TypeError& error : result.errors)
        CHECK(get<PrivatePropertyAccess>(error));
    CHECK_EQ(result.errors[0].location.begin.line, 16);
    CHECK_EQ(result.errors[1].location.begin.line, 17);

    const char* typed = "class Locked\n"
                        "    private key = 1\n"
                        "    private __ok = false\n"
                        "    private function __tostring(self): string\n"
                        "        return \"locked\"\n"
                        "    end\n"
                        "end";
    checkTypewriting(*this, "local a = 1\n", typed, kTraitTypewriterAfter);
}

// Luwu opaque values: `class.Opaque` is a trait the `class` library exports, which a class implements to be opaque. Its
// mark is private.
TEST_CASE_FIXTURE(BuiltinsFixture, "classes_implement_the_builtin_opaque_trait")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
    };

    CheckResult result = check(R"(
        class Vault implements class.Opaque
            private secret = "hidden"
            public label = "front door"
        end

        local vault = Vault()
        local label = vault.label
        local implements = class.implements(vault, class.Opaque)
        local opaque: class.Opaque = vault
        local mark = vault.__opaque
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<PrivatePropertyAccess>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 10);
    CHECK_EQ("string", toString(requireType("label")));

    const char* typed = "class Vault implements class.Opaque\n"
                        "    private secret = 1\n"
                        "    public label = 2\n"
                        "end";
    checkTypewriting(*this, "local a = 1\n", typed, kTraitTypewriterAfter);
}

// Luwu Serialization (rfcs/serialization.md): `serialization` is a builtin module whose traits classes implement, and
// whose JSON functions are typed
TEST_CASE_FIXTURE(BuiltinsFixture, "serialization_tags_need_a_format")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuSerialization, true},
        {FFlag::LuwuGenericNominals, true},
    };

    // Luwu Serialization (rfcs/serialization.md): `static __tag` is for classes a format writes, and it's a class name or
    // a namespace, `.` and a class name
    CheckResult result = check(R"(
        class Pathy(public const raw: string) implements serialization.Luwon
            public static __tag = "my_cute_lib.Pathy"
        end

        class Plain(public const raw: string)
            public static __tag = "Plain"
        end

        class Bad(public const raw: string) implements serialization.Json
            public static __tag = "my lib.Bad"
        end

        declare class Declared implements serialization.Luwon
            static __tag = "my_cute_lib.Declared"
        end

        local tag: string = Pathy.__tag
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 6);
    CHECK(toString(result.errors[0]).find("Implement a serialization format") != std::string::npos);
    CHECK_EQ(result.errors[1].location.begin.line, 10);
    CHECK(toString(result.errors[1]).find("'my lib.Bad' isn't one") != std::string::npos);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "serialization_tags_are_static")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuSerialization, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        class Pathy implements serialization.Luwon
            __tag = "my_cute_lib.Pathy"
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(toString(result.errors[0]).find("Write 'static __tag'") != std::string::npos);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "serialization_library_is_typed")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuSerialization, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        class Settings(public const name: string) implements serialization.Json
        end

        local text = serialization.Json.encode(Settings("a"), { pretty = true })
        local back = serialization.Json.decode(text)
        local list = serialization.array({ 1, 2 })
        local codec: serialization.Codec = Settings("b")
        local wrong = serialization.Json.encode(1, { pretty = 1 })

        -- a local holding the trait resolves through its annotation
        local Json: trait<serialization.Json> = serialization.Json
        class Color(public const r: number) implements Json
            public function Json.serialize(self, options, out)
                out:map()
                out:entry("r", self.r)
                out:close()
                local pretty: boolean? = options.pretty
            end
        end
        class User(public const name: string) implements Json
            public function Json.config()
                return { rename = { name = "Name" } }
            end
        end
        local config: serialization.FieldConfig = User:Json.config()
        class Tagged(public const name: string) implements Json
            public function Json.config()
                return { tag = true }
            end

            public function Json.detect(input)
                return input:kind() == "map"
            end

            public function Json.deserialize(Self, options, input)
                for key in input:map() do
                    local name: string = input:string()
                end
                return Self("a")
            end
        end
        local decoded = serialization.Json.decode('{"name": "a"}', { classes = { User, Tagged } })
        local built = User:Json:decode('{"name": "a"}')

        local function write(out: serialization.Writer)
            Color(1):Json:serialize({}, out)
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 8);
    CHECK_EQ("string", toString(requireType("text")));
    CHECK_EQ("{number}", toString(requireType("list")));
}

// Luwu Classes (rfcs/classes): `?` reads a private `__ok` itself, so a class with nothing else is still a usable value
TEST_CASE_FIXTURE(ClassesFixture, "a_private_ok_field_makes_a_class_usable")
{
    CheckResult result = check(R"(
        class Timeout
            private __ok = false
        end

        local timeout = Timeout()
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu Traits (rfcs/classes/traits.md): a class gives a value to a scoped field of a trait it has only through `needs`
TEST_CASE_FIXTURE(ClassesFixture, "scoped_fields_of_needed_traits_take_the_class_value")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    const std::string before = "trait P\n"
                               "    scoped c = 0\n"
                               "end\n"
                               "trait Q needs P\n"
                               "end\n"
                               "class C implements Q\n";
    checkTypewriting(*this, before, "    P.c = 1", "\nend\n");
}

// Luwu Traits (rfcs/classes/traits.md): a trait's scoped fields are read through the trait, and a class gives one its value
// qualified with the trait's name
TEST_CASE_FIXTURE(ClassesFixture, "scoped_fields_are_read_through_their_trait")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Animal
            expect scoped species: string
            scoped legs = 4
        end

        trait Plant
            scoped shared species = 0
        end

        class Cat implements Animal, Plant
            Animal.species = "Felis Catus"
        end

        class Bird implements Animal
            Animal.species = 5
            Animal.wings = 2
        end

        class Fish implements Animal
        end

        local cat = Cat()
        local a = cat:Animal.species
        local b = Cat:Plant.species
        local c = cat:Animal.legs
        local d = cat.species
    )");

    CHECK_EQ("string", toString(requireType("a")));
    CHECK_EQ("number", toString(requireType("b")));
    CHECK_EQ("number", toString(requireType("c")));

    // Bird's value has the wrong type and sets no scoped field, Fish gives `species` none, and objects don't read it
    LUAU_REQUIRE_ERROR_COUNT(4, result);
    std::set<unsigned> lines;
    for (const TypeError& error : result.errors)
        lines.insert(error.location.begin.line);
    CHECK_EQ(lines, std::set<unsigned>{15, 16, 19, 26});

    const char* typed = "trait Animal\n"
                        "    expect scoped species: string\n"
                        "end\n"
                        "class Cat implements Animal\n"
                        "    Animal.species = \"Felis Catus\"\n"
                        "end";
    checkTypewriting(*this, "local a = 1\n", typed, kTraitTypewriterAfter);
}

// Luwu Traits (rfcs/classes/traits.md): a class spells the placement of the scoped field it gives a value, which has to be
// the field's
TEST_CASE_FIXTURE(ClassesFixture, "scoped_value_placements_are_checked")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Animal
            scoped items = {}
            scoped shared kind = "animal"
            scoped static registry = 0
        end

        class Cat implements Animal
            Animal.items = { "yarn" }
            shared Animal.kind = "cat"
            static Animal.registry = 1
        end

        class Dog implements Animal
            shared Animal.items = {}
            Animal.kind = "dog"
            shared Animal.registry = 2
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ(result.errors[0].location.begin.line, 14);
    CHECK(toString(result.errors[0]).find("'Animal.items' must be a field of each object") != std::string::npos);
    const ScopedFieldPlacement* items = get<ScopedFieldPlacement>(result.errors[0]);
    REQUIRE(items);
    CHECK(items->placement == PlacementWord::Objects);
    CHECK_EQ(result.errors[1].location.begin.line, 15);
    CHECK(toString(result.errors[1]).find("'Animal.kind' must be shared") != std::string::npos);
    const ScopedFieldPlacement* kind = get<ScopedFieldPlacement>(result.errors[1]);
    REQUIRE(kind);
    CHECK(kind->placement == kSharedPlacement);
    CHECK_EQ(result.errors[2].location.begin.line, 16);
    CHECK(toString(result.errors[2]).find("'Animal.registry' must be static") != std::string::npos);
    const ScopedFieldPlacement* registry = get<ScopedFieldPlacement>(result.errors[2]);
    REQUIRE(registry);
    CHECK(registry->placement == kStaticPlacement);

    const char* typed = "trait Animal\n"
                        "    scoped shared kind = \"animal\"\n"
                        "    scoped static registry = 0\n"
                        "end\n"
                        "class Cat implements Animal\n"
                        "    shared Animal.kind = \"cat\"\n"
                        "    static Animal.registry = 1\n"
                        "end";
    checkTypewriting(*this, "local a = 1\n", typed, kTraitTypewriterAfter);
}

// Luwu Traits (rfcs/classes/traits.md): a scoped member is where its `inherit(...)` pattern puts it, whether or not a keyword
// spells the pattern
TEST_CASE_FIXTURE(ClassesFixture, "scoped_members_follow_their_inherit_pattern")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Animal
            scoped inherit(classes) items = 0
            scoped inherit(classes & objects) label = "animal"
            scoped inherit(classes & objects) function twice(x: number): number return x * 2 end
        end

        class Cat implements Animal
            static Animal.items = 1
            shared Animal.label = "cat"
        end

        local cat = Cat()
        local a: number = Cat:Animal.items
        local b: string = Cat:Animal.label
        local c: string = cat:Animal.label
        local d: number = cat:Animal.twice(1)
        local e: number = Cat:Animal.twice(1)
    )");
    LUAU_REQUIRE_NO_ERRORS(result);

    CheckResult misplaced = check(R"(
        trait Animal
            scoped inherit(classes) items = 0
        end

        class Cat implements Animal end
        class Dog implements Animal
            Animal.items = 1
        end

        local a = Cat():Animal.items
    )");
    LUAU_REQUIRE_ERROR_COUNT(2, misplaced);

    const ScopedFieldPlacement* items = get<ScopedFieldPlacement>(misplaced.errors[0]);
    REQUIRE(items);
    CHECK(items->placement == kStaticPlacement);
    CHECK_EQ(misplaced.errors[1].location.begin.line, 10);
}

// Luwu Traits (rfcs/classes/traits.md): `final` is about one member, not every member with its name
TEST_CASE_FIXTURE(ClassesFixture, "final_member_leaves_other_members_of_its_name_overridable")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Named
            scoped final function hi(): number return 1 end
            function hi(self): number return 2 end
        end
        class Cat implements Named
            function hi(self): number return 3 end
        end

        trait Built
            inherit(traits) final function make() return 1 end
            inherit(objects) function make(self): number return 2 end
        end
        class House implements Built
            inherit(objects) function make(self): number return 3 end
        end

        trait Base
            final function run(self): number return 1 end
            inherit(objects) final function stop(self): number return 1 end
            final function hide(self): number return 1 end
        end
        trait Derived needs Base
            own function run(): string return "own" end
            static function stop(): string return "static" end
            scoped function hide(): string return "scoped" end
        end
        class Both implements Derived end

        local a: number = Cat():hi()
        local b: number = House():make()
        local c: number = Both():run()
        local d: string = Derived.run()
        local e: string = Both.stop()
        local f: number = Both():stop()
    )");
    LUAU_REQUIRE_NO_ERRORS(result);

    CheckResult overridden = check(R"(
        trait Built
            inherit(objects) final function make(self): number return 1 end
            static function make(): number return 2 end
        end
        class House implements Built
            static function make(): number return 3 end
            inherit(objects) function make(self): number return 4 end
        end
    )");
    // on the `implements` entry and on the member
    LUAU_REQUIRE_ERROR_COUNT(2, overridden);
    CHECK_EQ(overridden.errors[0].location.begin.line, 5);
    REQUIRE(get<GenericError>(overridden.errors[0]));
    CHECK(toString(overridden.errors[0]).find("final") != std::string::npos);
}

// Luwu Traits (rfcs/classes/traits.md): an expected member doesn't make another member of its name expected, and its type is
// its own
TEST_CASE_FIXTURE(ClassesFixture, "expected_member_leaves_other_members_of_its_name_provided")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Built
            expect static function make(): number
            inherit(objects) function make(self): string return "object" end
        end
        class House implements Built
            static function make(): number return 1 end
        end

        local a: number = House.make()
        local b: string = House():make()
    )");
    LUAU_REQUIRE_NO_ERRORS(result);

    CheckResult missing = check(R"(
        trait Built
            expect static function make(): number
            inherit(objects) function make(self): string return "object" end
        end
        class House implements Built end
        class Shed implements Built
            static function make(): string return "" end
        end
    )");
    LUAU_REQUIRE_ERROR_COUNT(2, missing);
    CHECK_EQ(missing.errors[0].location.begin.line, 5);
    CHECK(toString(missing.errors[0]).find("static function make") != std::string::npos);
    CHECK_EQ(missing.errors[1].location.begin.line, 7);
}

// Luwu Traits (rfcs/classes/traits.md): a function doesn't meet an expected field, nor a field an expected function, whatever
// their types are
TEST_CASE_FIXTURE(ClassesFixture, "expected_member_is_a_field_or_a_function")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Built
            expect static make: (number) -> number
            expect static function plan(n: number): number
        end
        class House implements Built
            static function make(n: number): number return n end
            static plan = function(n: number): number return n end
        end
    )");
    // each is reported on the trait and on the member
    LUAU_REQUIRE_ERROR_COUNT(4, result);
    std::string text;
    for (const TypeError& error : result.errors)
        text += toString(error) + "\n";
    CHECK(text.find("'make' must be a field") != std::string::npos);
    CHECK(text.find("'plan' must be a function") != std::string::npos);

    CheckResult met = check(R"(
        trait Built
            expect static make: (number) -> number
            expect static function plan(n: number): number
            inherit(objects) function make(self): string return "" end
        end
        trait Planned needs Built
            static function plan(n: number): number return n end
        end
        class House implements Planned
            static make = function(n: number): number return n end
        end
    )");
    LUAU_REQUIRE_NO_ERRORS(met);
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): a nested class meets an expected field and not an expected function
TEST_CASE_FIXTURE(ClassesFixture, "nested_class_provides_an_expected_field")
{
    ScopedFastFlag _[2]{{FFlag::LuwuTraits, true}, {FFlag::DebugLuwuNestedDeclarations, true}};

    CheckResult result = check(R"(
        trait Built
            expect static Kind: unknown
        end
        class House implements Built
            static class Kind end
        end
        trait Planned
            expect static function plan(): number
        end
        class Shed implements Planned
            static class plan end
        end
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(toString(result.errors[0]).find("'plan' must be a function") != std::string::npos);
}

// Luwu Traits (rfcs/classes/traits.md): `Self` in a trait's `own` function is the trait's value
TEST_CASE_FIXTURE(ClassesFixture, "own_function_takes_the_trait_as_Self")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Named
            own count = 1
            own function total(Self): number return Self.count end
            own function __len(Self): number return Self.count end
            own function isNamed(Self): boolean return Self == Named end
        end
        local total: number = Named:total()
        local length: number = #Named
        local same: boolean = Named:isNamed()
    )");
    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu Traits (rfcs/classes/traits.md): who may provide an expected member is about that member only
TEST_CASE_FIXTURE(ClassesFixture, "expect_target_applies_to_one_member_of_its_name")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Built
            expect trait to implement own function make(): number
            expect inherit(objects) function make(self): string
            expect class to implement static function plan(): number
        end
        trait Brick needs Built
            own function make(): number return 1 end
            inherit(objects) function plan(self): string return "object" end
        end
        class House implements Brick
            inherit(objects) function make(self): string return "object" end
            static function plan(): number return 2 end
        end

        local a: number = Brick.make()
        local b: string = House():make()
        local c: number = House.plan()
        local d: string = House():plan()
    )");
    LUAU_REQUIRE_NO_ERRORS(result);

    CheckResult provided = check(R"(
        trait Built
            expect trait to implement inherit(objects) function make(self): string
        end
        class House implements Built
            inherit(objects) function make(self): string return "object" end
        end
    )");
    LUAU_REQUIRE_ERROR_COUNT(2, provided);
    CHECK_EQ(provided.errors[0].location.begin.line, 4);
    CHECK_EQ(provided.errors[1].location.begin.line, 5);
}

// Luwu Traits (rfcs/classes/traits.md): an unannotated override takes its types from the function it overrides, not from
// another function of that name
TEST_CASE_FIXTURE(ClassesFixture, "override_takes_its_types_from_the_member_with_its_readers")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Built
            static function make(x: number): number return x end
            inherit(objects) function make(self, s: string): string return s end
        end
        class House implements Built
            static function make(x) return x + 1 end
            inherit(objects) function make(self, s) return s .. "!" end
        end

        local a = House.make(1)
        local b = House():make("a")
    )");
    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("a")), "number");
    CHECK_EQ(toString(requireType("b")), "string");
}

// Luwu Traits (rfcs/classes/traits.md): two traits clash over a name only when they give it to the same reader
TEST_CASE_FIXTURE(ClassesFixture, "traits_clash_over_a_name_only_for_the_same_readers")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Plan
            static function make(): number return 1 end
        end
        trait Brick
            inherit(objects) function make(self): string return "object" end
        end
        class House implements Plan, Brick end

        local a: number = House.make()
        local b: string = House():make()
    )");
    LUAU_REQUIRE_NO_ERRORS(result);

    CheckResult clash = check(R"(
        trait Plan
            static function make(): number return 1 end
        end
        trait Sketch
            static function make(): number return 2 end
        end
        class House implements Plan, Sketch end
        class Shed implements Plan, Sketch
            static function make(): number return 3 end
        end
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, clash);
    CHECK_EQ(clash.errors[0].location, Location{{7, 37}, {7, 43}});
}

// Luwu Traits (rfcs/classes/traits.md): a class value's own `__tostring` is checked like its objects' one, with `Self` the
// class, and the two don't clash
TEST_CASE_FIXTURE(ClassesFixture, "value_metamethods_are_typed")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        class Cat
            static count = 0
            name = "tom"

            function __tostring(Self)
                Self.count += 1
                return `{Self.count}`
            end

            function __tostring(self)
                return self.name
            end
        end

        class Bad
            function __tostring(Self)
                return Self.missing
            end
        end

        trait Json
            own function __tostring(Self)
                return "json"
            end
        end

        local a: string = tostring(Cat)
        local b: string = tostring(Cat())
    )");

    // Bad reads a member its class doesn't have, which also leaves its return type unknown to be a string
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 17);
    CHECK(get<UnknownProperty>(result.errors[0]));
    CHECK_EQ(result.errors[1].location.begin.line, 16);
    CHECK(toString(result.errors[1]).find("must return a string") != std::string::npos);

    const char* typed = "class Cat\n"
                        "    function __tostring(Self)\n"
                        "        return \"Cat\"\n"
                        "    end\n"
                        "    function __tostring(self)\n"
                        "        return \"cat\"\n"
                        "    end\n"
                        "end";
    checkTypewriting(*this, "local a = 1\n", typed, kTraitTypewriterAfter);
}

// Luwu Traits (rfcs/classes/traits.md): `expect class to implement` and `expect trait to implement` say who provides a member
TEST_CASE_FIXTURE(ClassesFixture, "trait_expectation_targets_are_checked")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Codec
            expect class to implement name: string
            expect trait to implement function encode(self): string
            expect function decode(self): string
        end

        trait Json needs Codec
            name = "json"
            function encode(self): string return "{}" end
            function decode(self): string return "" end
        end

        class Row implements Json
            name = "row"
        end

        class Bad implements Codec
            name = "bad"
            function encode(self): string return "" end
            function decode(self): string return "" end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    // a needing trait can't provide what only a class may
    CHECK_EQ(result.errors[0].location.begin.line, 8);
    CHECK_EQ(toString(result.errors[0]), "Trait 'Json' can't provide 'name': only classes implementing 'Codec' can");
    // a class can't provide what only a needing trait may, reported on the entry and on the member
    CHECK_EQ(result.errors[1].location.begin.line, 17);
    CHECK_EQ(result.errors[2].location.begin.line, 19);
    CHECK_EQ(toString(result.errors[2]), "Class 'Bad' can't provide 'encode': only traits that need 'Codec' can");
}

// Luwu Traits (rfcs/classes/traits.md): typing placement modifiers and expectation targets doesn't cascade
TEST_CASE_FIXTURE(ClassesFixture, "typing_member_placements")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};
    const char* before = "local a = 1\n";

    const char* inClass = "class Cat(name: string)\n"
                          "    shared species = \"Felis catus\"\n"
                          "    static count = 0\n"
                          "    static function make(name: string): Cat\n"
                          "        return Cat(name)\n"
                          "    end\n"
                          "end";
    checkTypewriting(*this, before, inClass, kTraitTypewriterAfter);

    const char* inTrait = "trait Codec\n"
                          "    expect class to implement name: string\n"
                          "    expect trait to implement scoped function encode(self): string\n"
                          "    own registry = {}\n"
                          "    shared final kind = \"codec\"\n"
                          "end";
    checkTypewriting(*this, before, inTrait, kTraitTypewriterAfter);

    const char* inherited = "trait Counter\n"
                            "    inherit(own & classes) count = 0\n"
                            "    inherit(own & classes & objects) function describe(self): string\n"
                            "        return \"counter\"\n"
                            "    end\n"
                            "    inherit = 1\n"
                            "end";
    checkTypewriting(*this, before, inherited, kTraitTypewriterAfter);

    // next to the parentheses of a primary constructor and a function
    const char* inheritedInClass = "class Cat(name: string)\n"
                                   "    inherit(own & objects) species = \"Felis catus\"\n"
                                   "    inherit(classes) function make(name: string): Cat\n"
                                   "        return Cat(name)\n"
                                   "    end\n"
                                   "end";
    checkTypewriting(*this, before, inheritedInClass, kTraitTypewriterAfter);
}

// Luwu Traits (rfcs/classes/traits.md): a scoped field is written qualified, each object's through an object and a
// `scoped shared` or `scoped static` one through the class, and never when it's const
TEST_CASE_FIXTURE(ClassesFixture, "scoped_field_writes_are_checked")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Keeper
            scoped count = 0
            scoped shared total = 0
            scoped static registry = "keeper"
            scoped const id = "k"

            function bump(self)
                self:Keeper.count += 1
                return self:Keeper.count
            end
        end

        class Tick implements Keeper
            function __init(self)
                self:Keeper.id = "tick"
            end
        end

        local tick = Tick()
        tick:Keeper.count = 2
        tick:Keeper.count += 1
        Tick:Keeper.total = 3
        Tick:Keeper.registry = "tick"
        local count = tick:Keeper.count
        local total = tick:Keeper.total

        tick:Keeper.count = "two"
        tick:Keeper.total = 1
        Tick:Keeper.count = 1
        local registry = tick:Keeper.registry
        tick:Keeper.id = "other"
        tick:Keeper.bump = nil
    )");

    CHECK_EQ("number", toString(requireType("count")));
    CHECK_EQ("number", toString(requireType("total")));

    // the last six statements are wrong; writing `bump` is also a type mismatch, since a function isn't nil
    LUAU_REQUIRE_ERROR_COUNT(7, result);
    std::vector<unsigned> lines;
    for (const TypeError& error : result.errors)
        lines.push_back(error.location.begin.line);
    std::sort(lines.begin(), lines.end());
    CHECK_EQ(lines, std::vector<unsigned>{27, 28, 29, 30, 31, 32, 32});

    std::set<std::string> messages;
    for (const TypeError& error : result.errors)
        messages.insert(toString(error));
    auto reports = [&](const std::string& text)
    {
        return std::any_of(
            messages.begin(),
            messages.end(),
            [&](const std::string& message)
            {
                return message.find(text) != std::string::npos;
            }
        );
    };
    CHECK(reports("tick:Keeper.total is shared between all objects of its class"));
    CHECK(reports("Tick:Keeper.count is a field of each object"));
    CHECK(reports("Tick:Keeper.registry is static"));
    CHECK(reports("'Keeper.id' is a const field of 'Tick'"));
    CHECK(reports("Trait 'Keeper' has no scoped field 'bump' to write"));
}

// Luwu Traits (rfcs/classes/traits.md): `obj:[expr]` is typed through `expr`'s type: a known trait's member, or `unknown`
TEST_CASE_FIXTURE(ClassesFixture, "dynamic_trait_qualifiers_are_typed")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Animal
            scoped species = "cat"

            function describe(self): string
                return "animal"
            end
        end

        class Cat implements Animal
        end

        local cat = Cat()
        local traits = { animal = Animal }
        local direct = cat:[Animal].species
        local held = cat:[traits.animal].species
        local described = cat:[traits.animal]:describe()
        local picked: any = Animal
        local unknownTrait = cat:[picked].species
        cat:[traits.animal].species = "dog"
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("string", toString(requireType("direct")));
    CHECK_EQ("string", toString(requireType("held")));
    CHECK_EQ("string", toString(requireType("described")));
    CHECK_EQ("unknown", toString(requireType("unknownTrait")));
}

// Luwu Traits (rfcs/classes/traits.md): a first parameter named `Self` makes a class method, whose `Self` is the class value
TEST_CASE_FIXTURE(ClassesFixture, "class_methods_take_their_class_as_Self")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        class Button
            static count = 0
            label = "button"

            function bump(Self): number
                Self.count += 1
                return Self.count
            end

            function make(Self)
                return Self()
            end
        end

        trait Registry
            static total = 0

            function register(Self): string
                Self.total += 1
                return class.name(Self)
            end
        end

        class Widget implements Registry
        end

        local bumped = Button:bump()
        local label = Button:make().label
        local name = Widget:register()

        Button.bump()
        Button():bump()
    )");

    CHECK_EQ("number", toString(requireType("bumped")));
    CHECK_EQ("string", toString(requireType("label")));
    CHECK_EQ("string", toString(requireType("name")));

    // the last two calls pass no class
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 31);
    CHECK_EQ(result.errors[1].location.begin.line, 32);
}

// Luwu Traits (rfcs/classes/traits.md): reading a trait the class implements as a member suggests the qualified read
TEST_CASE_FIXTURE(ClassesFixture, "trait_names_read_as_members_suggest_a_colon")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Animal
            scoped species = "cat"
        end

        trait Plant
        end

        class Cat implements Animal
        end

        local cat = Cat()
        local a = cat.Animal
        local b = cat[Animal]
        local c = cat.Plant
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    const std::string hint = "Did you mean to put a ':' here to use a trait-scoped member?";
    CHECK(toString(result.errors[0]).find(hint) != std::string::npos);
    CHECK(toString(result.errors[1]).find(hint) != std::string::npos);
    CHECK(toString(result.errors[2]).find(hint) == std::string::npos);
}

// Luwu Traits (rfcs/classes/traits.md): a trait qualifier that names no variable suggests the path to the trait the
// receiver implements under that name
TEST_CASE_FIXTURE(ClassesFixture, "unknown_trait_qualifiers_suggest_the_path_to_the_trait")
{
    ScopedFastFlag _[3]{{FFlag::LuwuTraits, true}, {FFlag::LuauExportValueSyntax, true}, {FFlag::LuauExportValueTypecheck, true}};

    fileResolver.source["game/A"] = R"(
        export trait Json
            scoped function encode(self): string
                return "{}"
            end
            scoped shared format = "json"
        end
    )";

    fileResolver.source["game/B"] = R"(
        local mod = require(game.A)

        class Cat() implements mod.Json
        end

        local cat = Cat()
        local a = cat:Json:encode()
        local b = Cat:Json.format
        local c: string = cat:mod.Json:encode()
    )";

    CheckResult result = getFrontend().check("game/B");
    LUAU_REQUIRE_ERROR_COUNT(2, result);

    const UnknownSymbol* call = get<UnknownSymbol>(result.errors[0]);
    REQUIRE(call);
    CHECK_EQ(result.errors[0].location, Location{{7, 22}, {7, 26}});
    REQUIRE(call->traitQualifier);
    CHECK_EQ(call->traitQualifier->receiver, "cat");
    CHECK(!call->traitQualifier->receiverIsClass);
    CHECK_EQ(call->traitQualifier->access, ":encode()");
    CHECK_EQ(call->traitQualifier->path, "mod.Json");

    const UnknownSymbol* read = get<UnknownSymbol>(result.errors[1]);
    REQUIRE(read);
    REQUIRE(read->traitQualifier);
    CHECK_EQ(read->traitQualifier->receiver, "Cat");
    CHECK(read->traitQualifier->receiverIsClass);
    CHECK_EQ(read->traitQualifier->access, ".format");
    CHECK_EQ(read->traitQualifier->path, "mod.Json");
}

// Luwu Traits (rfcs/classes/traits.md): a class implements traits named by a path through plain tables
TEST_CASE_FIXTURE(ClassesFixture, "traits_named_through_plain_tables_are_implemented")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Animal
            function speak(self): string
                return "..."
            end
            scoped function describe(self): string
                return "animal"
            end
        end
        trait Entity
            id = 0
        end

        local entities = { Animal = Animal, nested = { Entity = Entity } }

        class Cat() implements entities.Animal, entities.nested.Entity
        end

        local cat = Cat()
        local a: string = cat:speak()
        local b: number = cat.id
        local c: string = cat:entities.Animal:describe()
        local d: string = cat:Animal:describe()
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu Traits (rfcs/classes/traits.md): an unknown trait qualifier that no local leads to still gets the trait wording
TEST_CASE_FIXTURE(ClassesFixture, "unknown_trait_qualifiers_without_a_path")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        class Cat()
        end

        local cat = Cat()
        local a = cat:Json:encode()
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    const UnknownSymbol* error = get<UnknownSymbol>(result.errors[0]);
    REQUIRE(error);
    REQUIRE(error->traitQualifier);
    CHECK(error->traitQualifier->path.empty());
    CHECK(toString(result.errors[0]).find("Help (trait not in scope)") != std::string::npos);
}

// Luwu Traits (rfcs/classes/traits.md): typing scoped writes, `obj:[expr]` and class methods doesn't cascade
TEST_CASE_FIXTURE(ClassesFixture, "typing_scoped_writes_dynamic_traits_and_class_methods")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};
    const char* before = "trait Animal\n"
                         "    scoped species = \"cat\"\n"
                         "    scoped shared count = 0\n"
                         "end\n"
                         "class Cat implements Animal\n"
                         "end\n"
                         "local cat = Cat()\n"
                         "local traits = { animal = Animal }\n";

    checkTypewriting(*this, before, "cat:Animal.species = \"dog\"", kTraitTypewriterAfter);
    checkTypewriting(*this, before, "Cat:Animal.count = 1", kTraitTypewriterAfter);
    checkTypewriting(*this, before, "local species = cat:[traits.animal].species", kTraitTypewriterAfter);
    const char* inModule = "trait Animal\n"
                           "    scoped function describe(self): string\n"
                           "        return \"cat\"\n"
                           "    end\n"
                           "end\n"
                           "local mod = { Animal = Animal }\n"
                           "class Cat implements Animal\n"
                           "end\n"
                           "local cat = Cat()\n";
    checkTypewriting(*this, inModule, "local description = cat:mod.Animal:describe()", kTraitTypewriterAfter);

    const char* classMethod = "class Button\n"
                              "    static count = 0\n"
                              "    function bump(Self)\n"
                              "        Self.count = Self.count + 1\n"
                              "    end\n"
                              "end";
    checkTypewriting(*this, "local a = 1\n", classMethod, kTraitTypewriterAfter);
}

// Luwu Traits (rfcs/classes/traits.md): typing `Self` values doesn't cascade
TEST_CASE_FIXTURE(ClassesFixture, "typing_self_class_values")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}};
    const char* before = "local a = 1\n";

    const char* inTrait = "trait Cloner\n"
                          "    expect value: number\n"
                          "    expect function __init(self, value: number)\n"
                          "    function clone(self)\n"
                          "        return Self(self.value)\n"
                          "    end\n"
                          "end";
    checkTypewriting(*this, before, inTrait, kTraitTypewriterAfter);

    const char* inClass = "class Point(x: number)\n"
                          "    function copy(self): Point\n"
                          "        return Self(self.x)\n"
                          "    end\n"
                          "end";
    checkTypewriting(*this, before, inClass, kTraitTypewriterAfter);
}

// Luwu Traits (rfcs/classes/traits.md): an unannotated `__implemented` is given a `class<Trait>`, the hook isn't a member of
// the implementing class, and a needing trait's own hook doesn't override the needed trait's final one
TEST_CASE_FIXTURE(ClassesFixture, "implemented_hook_is_given_the_class")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Component
            expect function render(self): string
            final function __implemented(cls)
                local _n: number = cls
            end
        end

        trait Card needs Component
            final function __implemented(cls) end
        end

        class Button implements Component
            function render(self): string
                return "button"
            end
        end

        local _ = Button.__implemented
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 4);
    const TypeMismatch* tm = get<TypeMismatch>(result.errors[0]);
    REQUIRE(tm);
    CHECK_EQ(toString(tm->givenType), "class<Component>");
    CHECK_EQ(result.errors[1].location.begin.line, 18);
    CHECK(get<UnknownProperty>(result.errors[1]));
}

// Luwu bundles: the error for a `*` lists a bundle's values, not its methods
TEST_CASE_FIXTURE(BuiltinsFixture, "glob_destructuring_lists_the_values_of_a_bundle")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuDestructuring, true},
    };

    for (const char* pattern : {".{ * }", ".(*)"})
    {
        CheckResult result = check(std::string("local beans = bundle.pack(1, \"a\")\nlocal ") + pattern + " = beans");
        LUAU_REQUIRE_ERROR_COUNT(1, result);
        const GlobDestructure* glob = get<GlobDestructure>(result.errors[0]);
        REQUIRE(glob);
        CHECK_EQ(glob->replacement(), ".(a, b)");
    }
}

// Luwu class reflection (rfcs/classes): `class.member` with a literal name has the member's type, and reports a name the
// class doesn't have; `class.fields` lists `class.Member`s
TEST_CASE_FIXTURE(BuiltinsFixture, "class_member_has_the_members_type")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        class Point(public const x: number, public y: string)
        end

        local p = Point(1, "a")
        local x = class.member(Point, "x")
        local n = x:get(p)
        local name = class.fields(p)[1].name
        local nope = class.member(p, "nope")
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 8);
    CHECK(get<UnknownProperty>(result.errors[0]));
    CHECK_EQ(toString(requireType("x")), "Member<number>");
    CHECK_EQ(toString(requireType("n")), "number");
    CHECK_EQ(toString(requireType("name")), "string");
}

// Luwu class reflection (rfcs/classes): `class.members` takes a class, a trait or an object and lists `class.Member`s,
// whose `kind` tells fields from functions
TEST_CASE_FIXTURE(BuiltinsFixture, "class_members_lists_members_of_classes_traits_and_objects")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        trait Named
            public name = "named"
        end

        class Point(public const x: number) implements Named
        end

        local of_class = class.members(Point)
        local of_trait = class.members(Named)
        local kind = class.members(Point(1))[1].kind

        enum Shape
            variant class Circle(public const r: number) end
        end

        trait Made
            expect static function make(): boolean
            scoped tag = "made"
        end
        local trait_only = class.members(Made)

        local trait_fields = class.fields(Named)
        local enum_fields = class.fields(Shape)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("trait_fields")), "{Member<string>}");
    CHECK_EQ(toString(requireType("trait_only")), "{Member<(() -> boolean) | string>}");
    CHECK_EQ(toString(requireType("enum_fields")), "{Member<never>}");
    CHECK_EQ(toString(requireType("of_class")), "{Member<number | string>}");
    CHECK_EQ(toString(requireType("of_trait")), "{Member<string>}");
    CHECK_EQ(toString(requireType("kind")), "\"field\" | \"function\"");
}

// Luwu Tags (rfcs/tags.md): `class.fields` takes a tag, a constructor, and the tags it makes
TEST_CASE_FIXTURE(BuiltinsFixture, "class_fields_lists_the_field_of_a_tag")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::LuwuTableComprehensions, true},
    };

    CheckResult result = check(R"(
        --!strict
        tag Idle
        tag Moving(speed: number)

        local of_tag = class.fields(Idle)
        local of_constructor = class.fields(Moving)
        local of_value = class.fields(Moving(3))
        local listed = class.fields(Moving(3), true)

        enum Event
            class Message(public const author: string, public const text: string)
            end

            tag Join(player: string)
            tag Shutdown
        end

        const function log_line(event: object | tag): string
            const fields = {
                for _, field in class.fields(event)
                give `{field.name}={field:get(event)}`
            }
            return `{class.name(event)} {table.concat(fields, " ")}`
        end
        print(log_line(Event.Message("ada", "hello")), log_line(Event.Join("taz")), log_line(Event.Shutdown))
        local function of_any(t: tag)
            return class.fields(t)
        end
        local any_tag = of_any(Idle)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("of_tag")), "{Member<never>}");
    CHECK_EQ(toString(requireType("of_constructor")), "{Member<number>}");
    CHECK_EQ(toString(requireType("of_value")), "{Member<number>}");
    CHECK_EQ(toString(requireType("listed")), "{Member<number>}");
    CHECK_EQ(toString(requireType("any_tag")), "{Member<unknown>}");
}

// Luwu Tags (rfcs/tags.md): `class.member`, `class.members`, and `class.path` take tags too
TEST_CASE_FIXTURE(BuiltinsFixture, "class_member_and_path_take_tags")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTags, true},
    };

    CheckResult result = check(R"(
        enum Light
            tag Off
            tag Dim(level: number)
        end

        local through_value = class.member(Light.Dim(3), "level")
        local through_constructor = class.member(Light.Dim, "level")
        local listed = class.members(Light.Dim(3))
        local path = class.path(Light.Dim)
        local last = class.path(Light.Off).classes[2]

        local function anytag(t: tag, name: string)
            return class.member(t, name), class.members(t, true), class.path(t)
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("through_value")), "Member<number>");
    CHECK_EQ(toString(requireType("through_constructor")), "Member<number>");
    CHECK_EQ(toString(requireType("listed")), "{Member<number>}");
    CHECK_EQ(toString(requireType("path")), "Path");
    CHECK_EQ(toString(requireType("last")), "class | tag | trait");

    // a tag says which members it has, so a name that none has is an error
    result = check(R"(
        tag Moving(speed: number)
        local missing = class.member(Moving(3), "sped")
        local also = class.member(Moving, "sped")
    )");
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<UnknownProperty>(result.errors[0]));
    CHECK(get<UnknownProperty>(result.errors[1]));
}

// Luwu class reflection (rfcs/classes): the lists of `class.fields` and `class.members` have the union of the types of the
// members they list
TEST_CASE_FIXTURE(BuiltinsFixture, "class_member_lists_have_the_types_of_their_members")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        class Account(public const owner: string, private pin: boolean = true)
            public balance = 0
            public static limit: vector = vector.zero
            public function rename(self, name: string) end

            public function all(self): number
                local inside = class.fields(self, true)
                return #inside
            end
        end

        local ada = Account("Ada")
        local fields = class.fields(ada)
        local of_class = class.fields(Account)
        local without_private = class.fields(ada, false)
        local with_private = class.fields(ada, true)
        local members = class.members(ada)
        local class_members = class.members(Account)
        local function maybe_private(private: boolean)
            return class.fields(ada, private)
        end
        local maybe = maybe_private(true)
        local value = fields[1]:get(ada)

        class Sealed(private const key: string)
            public function open(self) return self.key end
        end
        local none = class.fields(Sealed("k"))

        class Holder(public a: string?, public b: string, public c: nil) end
        local nils = class.fields(Holder)

        class Defaults
            public a = 1
            public b = 2
            public c = "c"
        end
        local defaults = class.fields(Defaults())
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("fields")), "{Member<number | string>}");
    CHECK_EQ(toString(requireType("of_class")), "{Member<number | string>}");
    CHECK_EQ(toString(requireType("without_private")), "{Member<number | string>}");
    CHECK_EQ(toString(requireType("with_private")), "{Member<boolean | number | string>}");
    CHECK_EQ(toString(requireTypeAtPosition(Position{8, 25})), "{Member<boolean | number | string>}");
    CHECK_EQ(toString(requireType("maybe")), "{Member<boolean | number | string>}");
    CHECK_EQ(toString(requireType("value")), "number | string");
    CHECK_EQ(toString(requireType("members")), "{Member<((Account) -> number) | ((Account, string) -> ()) | number | string>}");
    CHECK_EQ(toString(requireType("class_members")), "{Member<((Account) -> number) | ((Account, string) -> ()) | number | string | vector>}");
    CHECK_EQ(toString(requireType("none")), "{Member<never>}");
    CHECK_EQ(toString(requireType("nils")), "{Member<string?>}");
    CHECK_EQ(toString(requireType("defaults")), "{Member<number | string>}");
}

// Luwu class reflection (rfcs/classes): a list has `unknown` members when the value can have members that its type doesn't say
TEST_CASE_FIXTURE(BuiltinsFixture, "class_member_lists_are_unknown_when_a_member_can_be_missing")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        trait Named
            public name = "named"
            public function names(self)
                return class.fields(self)
            end
        end
        trait Aged
            public age = 1
        end

        class Box<T>(public value: T)
        end

        local function lists(any_object: object, any_class: class, named: Named, both: Named & Aged, implementor: class<Named>, x: unknown)
            return class.fields(any_object), class.fields(any_class), class.members(named), class.fields(both), class.fields(implementor)
        end
        local any_object, any_class, named, both, implementor = lists(Box(1), Box, nil :: any, nil :: any, nil :: any, nil)
        local generic = class.fields(Box)
        local generic_member = class.member(Box, "value")
        local of_number = class.fields(Box(1))
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    for (const char* name : {"any_object", "any_class", "named", "both", "implementor", "generic"})
    {
        CAPTURE(name);
        CHECK_EQ(toString(requireType(name)), "{Member<unknown>}");
    }
    CHECK_EQ(toString(requireType("generic_member")), "Member<unknown>");
    CHECK_EQ(toString(requireType("of_number")), "{Member<number>}");
}

// Luwu class reflection (rfcs/classes): a method can return the list that it is in, and code after a loop over an empty list
// still runs
TEST_CASE_FIXTURE(BuiltinsFixture, "class_member_lists_in_their_own_methods_and_of_no_members")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        --!strict
        class Mirror(public label: string)
            public function everything(self)
                return class.members(self)
            end
            public function of_class(self)
                return class.members(Mirror)
            end
        end
        local count = #Mirror("m"):everything() + #Mirror("m"):of_class()

        class Empty
            private key = "k"
            public function open(self): string return self.key end
        end
        local function read(empty: Empty): number
            for _, field in class.fields(empty) do
                local value = field:get(empty)
                print(field.name, value)
            end
            return 1
        end
        local after = read(Empty())
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("count")), "number");
    CHECK_EQ(toString(requireType("after")), "number");
}

// Luwu class reflection (rfcs/classes): code that takes a member of any type takes one from a list, and `is` still
// checks its words on that member
TEST_CASE_FIXTURE(BuiltinsFixture, "class_member_of_an_unknown_class_can_have_any_name")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        --!strict
        trait Named
            public name = "named"
        end
        class Box<T>(public value: T)
        end

        local function members(any_object: object, any_class: class, any_trait: trait, named: Named, implementor: class<Named>)
            return class.member(any_object, "save"), class.member(any_class, "save"), class.member(any_trait, "save"),
                class.member(named, "save"), class.member(implementor, "save")
        end
        local any_object, any_class, any_trait, named, implementor = members(nil :: any, nil :: any, nil :: any, nil :: any, nil :: any)

        local function known(box: Box<number>)
            class.member(box, "save")
            class.member(Box, "save")
            class.member(Named, "save")
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    for (int i = 0; i < 3; i++)
    {
        CHECK(get<UnknownProperty>(result.errors[i]));
        CHECK_EQ(result.errors[i].location.begin.line, 15 + i);
    }
    for (const char* name : {"any_object", "any_class", "any_trait", "named", "implementor"})
    {
        CAPTURE(name);
        CHECK_EQ(toString(requireType(name)), "Member<unknown>");
    }
}

TEST_CASE_FIXTURE(BuiltinsFixture, "class_member_is_covariant")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        --!strict
        class Point(public const x: number, public y: string)
        end

        local function describe(member: class.Member<unknown>): string
            return member.name
        end
        local function count(members: { read class.Member<unknown> }): number
            return #members
        end
        local function first<T>(members: { class.Member<T> }): class.Member<T>
            return members[1]
        end

        for _, member in class.members(Point) do
            describe(member)
        end
        describe(class.member(Point, "x"))
        count(class.fields(Point))
        local one = first(class.fields(Point))

        local narrowed: class.Member<number> = class.member(Point, "y")
        for _, member in class.fields(Point) do
            member:is("public", "private")
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 22);
    CHECK(get<ContradictoryMemberWords>(result.errors[1]));
    CHECK_EQ(toString(requireType("one")), "Member<number | string>");
}

// Luwu class reflection (rfcs/classes): `member:is` takes only the words that describe a member
TEST_CASE_FIXTURE(BuiltinsFixture, "class_member_is_checks_its_words")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        class Point(public const x: number)
        end

        local x = class.member(Point, "x")
        local described = x:is("public", "static", "const") or x:is("nested", "variant") or x:is("associated", 'inherit(own & classes)')
        local placement = x.placement
        x:is("public", "statc")
        x:on("static")
        local expected = x:is("expect") or x:is("scoped", "class to implement") or x:on("objects", "traits")

        trait Runs
            expect function run(self)
        end
        local ofTrait = class.member(Runs, "run")
        class.member(Runs, "walk")
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ(result.errors[0].location.begin.line, 7);
    CHECK_EQ(result.errors[1].location.begin.line, 8);
    CHECK_EQ(result.errors[2].location.begin.line, 15);
    CHECK(get<UnknownProperty>(result.errors[2]));
    CHECK_EQ(toString(requireType("expected")), "boolean");
    CHECK_EQ(toString(requireType("described")), "boolean");
    CHECK_EQ(toString(requireType("placement")), "string");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "class_member_is_reports_words_no_member_has_together")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        class Point(public const x: number)
        end

        for _, member in class.members(Point) do
            member:is("associated", "function")
            member:is("field", "const", "function")
        end

        local x = class.member(Point, "x")
        local private: "private" = "private"
        x:is("public", private)
        x:is("shared", "static")
        x.is(x, "variant", "static")

        x:is("own", "static")
        x:is("static", 'inherit(own & classes)')
        x:is("public", "public", "field", "const")
        local function ask(word: "field" | "function")
            return x:is("field", word)
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(5, result);
    const std::tuple<unsigned int, const char*, const char*> expected[] = {
        {5, "associated", "function"},
        {6, "field", "function"},
        {11, "public", "private"},
        {12, "shared", "static"},
        {13, "variant", "static"},
    };
    for (size_t i = 0; i < std::size(expected); i++)
    {
        const auto& [line, first, second] = expected[i];
        CHECK_EQ(result.errors[i].location.begin.line, line);
        const ContradictoryMemberWords* err = get<ContradictoryMemberWords>(result.errors[i]);
        REQUIRE(err);
        CHECK_EQ(err->first, first);
        CHECK_EQ(err->second, second);
    }
}

// Luwu class reflection (rfcs/classes): `class.traits` takes a class, a trait, or an object and lists traits
TEST_CASE_FIXTURE(BuiltinsFixture, "class_traits_lists_traits_of_classes_traits_and_objects")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
        trait Named
            public name = "named"
        end

        class Point(public const x: number) implements Named
        end

        local of_class = class.traits(Point)
        local of_trait = class.traits(Named)
        local of_object = class.traits(Point(1))
        local found = table.find(of_class, Named)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("of_class")), "{trait}");
    CHECK_EQ(toString(requireType("of_trait")), "{trait}");
    CHECK_EQ(toString(requireType("of_object")), "{trait}");
}

// Luwu Traits (rfcs/classes/traits.md): a missing scoped member's error names the qualified spelling, and says when the
// class declared an unqualified member of the same name instead. A `scoped` member in a class is a syntax error that
// names the spelling, so it isn't reported missing again.
TEST_CASE_FIXTURE(ClassesFixture, "missing_scoped_members_name_the_qualified_spelling")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Animal
            expect scoped const species: string
            expect scoped function speak(self): string
        end

        class Cat implements Animal
            const species = "felis catus"
        end

        class Dog implements Animal
            scoped const species = "canis familiaris"
            scoped function speak(self): string
                return "woof"
            end
        end
    )");

    std::vector<std::string> messages;
    for (const TypeError& error : result.errors)
        if (const GenericError* generic = get<GenericError>(error))
            messages.push_back(generic->message);

    auto reported = [&](const char* text)
    {
        return std::any_of(
            messages.begin(),
            messages.end(),
            [&](const std::string& message)
            {
                return message.find(text) != std::string::npos;
            }
        );
    };

    // only Cat's two are missing: Dog's `scoped` members are syntax errors
    REQUIRE_EQ(messages.size(), 2);
    CHECK(reported("The 'species' in 'Cat' is a separate field: write 'Animal.species = value'"));
    CHECK(reported("Implement it with 'function Animal.speak(...)'"));
}

// Luwu Traits (rfcs/classes/traits.md): a scoped function is read through the trait, and a class implements it with
// `function Trait.name`; neither is a member of the class
TEST_CASE_FIXTURE(ClassesFixture, "trait_scoped_functions_and_qualified_implementations")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Json
            scoped function encode(value: unknown): string
                return "json"
            end

            scoped function serialize(self): string
                return "default"
            end

            expect scoped function tag(self): string
        end

        class Cat(public name: string) implements Json
            public function Json.serialize(self): string
                return self.name
            end

            public function Json.tag(self)
                return self.name
            end
        end

        local c = Cat("tom")
        local b = c:Json:serialize()
        local d = c:Json:tag()
        local e = Cat:Json.encode(2)
        local f: number = c:Json:tag()
        local g = c:serialize()
        local h = Json.encode(1)
    )");

    // a scoped member belongs to the class: neither the class's objects nor the trait read it unqualified
    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ(toString(requireType("b")), "string");
    CHECK_EQ(toString(requireType("d")), "string");
    CHECK_EQ(toString(requireType("e")), "string");
    CHECK_EQ(result.errors[0].location.begin.line, 27);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK_EQ(result.errors[1].location.begin.line, 28);
    CHECK(get<UnknownProperty>(result.errors[1]));
    CHECK_EQ(result.errors[2].location.begin.line, 29);
}

// Luwu Traits (rfcs/classes/traits.md): a trait's error about a class's member goes on the member, not on a qualified
// implementation of another trait's scoped function with the same name
TEST_CASE_FIXTURE(ClassesFixture, "trait_errors_skip_qualified_functions_of_the_same_name")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
trait Json
    scoped function label(self): string
        return "json"
    end
end

trait Labeled
    const label = "x"
end

class Box implements Labeled, Json
    function Json.label(self): string
        return "box"
    end
    label = "y"
end
)");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    // on the `implements` entry and on the field
    CHECK_EQ(Location{{11, 21}, {11, 28}}, result.errors[0].location);
    CHECK_EQ(Location{{15, 4}, {15, 9}}, result.errors[1].location);
}

// Luwu Traits (rfcs/classes/traits.md): a scoped member that shares its name with an unscoped one is only read qualified
TEST_CASE_FIXTURE(ClassesFixture, "scoped_members_share_names_with_unscoped_ones")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Json
            static function encode(value: unknown): string
                return "entry"
            end

            scoped function encode(self, indent: number): boolean
                return true
            end

            tag = 1
            scoped tag = "scoped"
        end

        class Cat(public name: string) implements Json
            public function Json.encode(self, indent: number): boolean
                return indent > 0
            end
        end

        local cat = Cat("tom")
        local entry = Json.encode(cat)
        local hook = cat:Json:encode(2)
        local field = cat.tag
        local scopedField = cat:Json.tag
        local wrong = cat:Json:encode("x")
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(toString(requireType("entry")), "string");
    CHECK_EQ(toString(requireType("hook")), "boolean");
    CHECK_EQ(toString(requireType("field")), "number");
    CHECK_EQ(toString(requireType("scopedField")), "string");
    CHECK_EQ(result.errors[0].location.begin.line, 25);
    CHECK(get<TypeMismatch>(result.errors[0]));

    const char* typed = "trait Json\n"
                        "    static function encode(value) end\n"
                        "    scoped function encode(self) end\n"
                        "end";
    checkTypewriting(*this, "local a = 1\n", typed, kTraitTypewriterAfter);
}

// Luwu Traits (rfcs/classes/traits.md): a trait gives a trait it needs its versions of that trait's scoped members, which
// are checked like a class's
TEST_CASE_FIXTURE(ClassesFixture, "traits_provide_scoped_members_of_traits_they_need")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Format
            expect scoped shared tag: string
            scoped function detect(value: unknown): boolean
                return false
            end
        end

        trait Unrelated
        end

        trait Pet needs Format
            shared Format.tag = "pet"
            function Format.detect(value: unknown): boolean
                return value == "pet"
            end
        end

        trait Wrong needs Format
            shared Format.tag = 1
            function Format.detect(value: unknown): string
                return ""
            end
            function Unrelated.x()
            end
        end

        class Hamster implements Pet
        end

        local tag = Hamster():Format.tag
        local detected = Hamster:Format.detect("pet")
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ(toString(requireType("tag")), "string");
    CHECK_EQ(toString(requireType("detected")), "boolean");
    // the trait's version has to fit the scoped member, and a trait implements only the traits it needs
    CHECK_EQ(result.errors[0].location.begin.line, 23);
    CHECK(toString(result.errors[0]).find("has to need 'Unrelated'") != std::string::npos);
    CHECK_EQ(result.errors[1].location.begin.line, 19);
    CHECK(get<TypeMismatch>(result.errors[1]));
    CHECK_EQ(result.errors[2].location.begin.line, 20);
}

// Luwu Traits (rfcs/classes/traits.md): a qualified call of a trait's class method through a class has that class for
// `Self`, scoped or not
TEST_CASE_FIXTURE(ClassesFixture, "qualified_class_methods_have_the_receivers_class_for_self")
{
    ScopedFastFlag flags[2]{{FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}};

    CheckResult result = check(R"(
        trait Maker
            scoped function make(Self, n: number): Self
                return Self:Maker:make(n)
            end

            function build(Self): Self
                return Self:build()
            end
        end

        class User(public n: number) implements Maker
        end

        class Strict(public n: number) implements Maker
            public function Maker.make(Self, n: string): Strict
                return Strict(1)
            end
        end

        local made = User:Maker:make(1)
        local built = User:Maker:build()
    )");

    // a class's own version is checked without its `Self` parameter, as an override is without `self`
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 15);
    CHECK_EQ(toString(requireType("made")), "User");
    CHECK_EQ(toString(requireType("built")), "User");
}

// Luwu Traits (rfcs/classes/traits.md): a class implements the scoped functions of a trait from another module, whose
// value doesn't have them
TEST_CASE_FIXTURE(ClassesFixture, "qualified_implementations_of_a_required_traits_scoped_functions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuTraits, true},
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::LuauExportValueTypecheck, true},
    };

    fileResolver.source["game/A"] = R"(
        export trait Json
            scoped function serialize(self, indent: number): string
                return ""
            end
        end
    )";

    fileResolver.source["game/B"] = R"(
        local A = require(game.A)
        class Cat implements A.Json
            function A.Json.serialize(self, indent: number): string
                return "cat"
            end
        end
        local text = Cat():A.Json:serialize(2)
    )";

    CheckResult result = getFrontend().check("game/B");
    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu Traits (rfcs/classes/traits.md): `Trait:Self.name` and `Trait:Trait.name` read the trait's own version of a scoped
// member
TEST_CASE_FIXTURE(ClassesFixture, "self_qualified_reads_get_the_traits_version")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Move
            scoped function up(self, height: number): string
                return "up"
            end

            scoped shared ceiling = 100
            scoped legs = 2

            expect scoped function down(self): string
        end

        trait Hover
        end

        class Boeing747(public name: string) implements Move
            public function Move.up(self, height: number): string
                return Move:Self.up(self, height)
            end

            public function Move.down(self): string
                return "landing"
            end
        end

        local plane = Boeing747("jumbo")
        local base = Move:Move.up(plane, 3)
        local ceiling = Move:Self.ceiling
        local other = Hover:Move.up
        local expected = Move:Self.down
        local each = Move:Self.legs
        Move:Self.ceiling = 1
        local wrong = Move:Self.up(plane, "high")
    )");

    LUAU_REQUIRE_ERROR_COUNT(5, result);
    CHECK_EQ(toString(requireType("base")), "string");
    CHECK_EQ(toString(requireType("ceiling")), "number");
    CHECK_EQ(result.errors[0].location.begin.line, 28);
    CHECK(toString(result.errors[0]).find("scoped members it declares") != std::string::npos);
    CHECK_EQ(result.errors[1].location.begin.line, 29);
    CHECK(toString(result.errors[1]).find("it only expects one from its classes") != std::string::npos);
    CHECK_EQ(result.errors[2].location.begin.line, 30);
    CHECK(toString(result.errors[2]).find("field of each object") != std::string::npos);
    CHECK_EQ(result.errors[3].location.begin.line, 31);
    CHECK(toString(result.errors[3]).find("can't be written") != std::string::npos);
    CHECK_EQ(result.errors[4].location.begin.line, 32);
    CHECK(get<TypeMismatch>(result.errors[4]));

    const char* before = "trait Move\n"
                         "    scoped function up(self): string return \"up\" end\n"
                         "end\n";
    checkTypewriting(*this, before, "local up = Move:Self.up", kTraitTypewriterAfter);
}

// Luwu Traits (rfcs/classes/traits.md): what a class's qualified implementations and a trait's `needs` have to agree with
TEST_CASE_FIXTURE(ClassesFixture, "trait_qualified_implementations_are_checked")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Json
            expect scoped function tag(self): string
        end

        trait Other
        end

        class Missing() implements Json
        end

        class Typo() implements Json
            function Json.tag(self): string return "" end
            function Json.nope(self) end
        end

        class Stray() implements Json
            function Json.tag(self): string return "" end
            function Other.x(self) end
        end

        trait Format needs Json
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(4, result);
    // a listed trait's scoped expectation, on the `implements` entry
    CHECK_EQ(result.errors[0].location.begin.line, 8);
    CHECK(toString(result.errors[0]).find("Json.tag") != std::string::npos);
    // a function the trait doesn't have, on its name
    CHECK_EQ(result.errors[1].location.begin.line, 13);
    CHECK(toString(result.errors[1]).find("nope") != std::string::npos);
    // a trait the class doesn't implement, on the qualifier
    CHECK_EQ(result.errors[2].location.begin.line, 18);
    CHECK(toString(result.errors[2]).find("Other") != std::string::npos);
    // a needing trait declares the scoped functions the trait it needs expects
    CHECK_EQ(result.errors[3].location.begin.line, 21);
    CHECK(toString(result.errors[3]).find("scoped function tag") != std::string::npos);
}

// Luwu Traits (rfcs/classes/traits.md): typing scoped functions, qualified implementations and qualified reads
TEST_CASE_FIXTURE(ClassesFixture, "typing_trait_scoped_functions")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};
    const char* before = "local a = 1\n";

    const char* scoped = "trait Json\n"
                         "    scoped function encode(value: unknown): string\n"
                         "        return \"json\"\n"
                         "    end\n"
                         "    expect scoped function tag(self): string\n"
                         "end\n"
                         "class Cat() implements Json\n"
                         "    function Json.tag(self): string\n"
                         "        return \"cat\"\n"
                         "    end\n"
                         "end\n"
                         "local tag = Cat():Json:tag()\n"
                         "local encode = Cat:Json.encode";
    checkTypewriting(*this, before, scoped, kTraitTypewriterAfter);
}

// Luwu Traits (rfcs/classes/traits.md): typing a trait's `__implemented` hook
TEST_CASE_FIXTURE(ClassesFixture, "typing_an_implemented_hook")
{
    ScopedFastFlag _{FFlag::LuwuTraits, true};
    const char* before = "local a = 1\n";
    const char* hook = "trait Component\n"
                       "    final function __implemented(cls)\n"
                       "        local registered = cls\n"
                       "        print(registered)\n"
                       "    end\n"
                       "end";
    checkTypewriting(*this, before, hook, kTraitTypewriterAfter);
}

TEST_CASE_FIXTURE(ClassesFixture, "typing_traits_that_need_and_classes_that_implement")
{
    ScopedFastFlag _[2]{{FFlag::LuwuTraits, true}, {FFlag::LuwuDefaultArguments, true}};
    const char* before = R"(trait Named
    expect name: string
end

trait Item(category: string, count = 0)
    function is_weapon(self): boolean
        return self.category == "Weapon"
    end
end
)";

    const char* needs = "trait Greeter needs Named\n"
                        "    function greet(self): string\n"
                        "        return \"hi \" .. self.name\n"
                        "    end\n"
                        "end";
    checkTypewriting(*this, before, needs, kTraitTypewriterAfter);

    const char* implements = "class Cat implements Named\n"
                             "    name = \"whiskers\"\n"
                             "end";
    checkTypewriting(*this, before, implements, kTraitTypewriterAfter);

    const char* withArguments = "class Rifle implements Named, Item(\"Weapon\", 1)\n"
                                "    name = \"rifle\"\n"
                                "end";
    checkTypewriting(*this, before, withArguments, kTraitTypewriterAfter);
}

TEST_CASE_FIXTURE(ClassesFixture, "typing_trait_uses")
{
    ScopedFastFlag traits{FFlag::LuwuTraits, true};
    const char* before = R"(trait Greeter
    expect name: string
    function greet(self): string
        return "hi " .. self.name
    end
end

class Cat implements Greeter
    name = "whiskers"
end

local value: unknown = nil
)";

    checkTypewriting(*this, before, "local s = Cat():greet()", kTraitTypewriterAfter);
    checkTypewriting(*this, before, "local function welcome(g: Greeter): string\n    return g:greet()\nend", kTraitTypewriterAfter);
    checkTypewriting(*this, before, "if class.implements(value, Greeter) then\n    print(value:greet())\nend", kTraitTypewriterAfter);
}

// Luwu Classes (rfcs/classes): a method calling itself on another instance is checked like a recursive local function,
// with the signature its body is checked with
TEST_CASE_FIXTURE(ClassesFixture, "methods_call_themselves_on_other_instances")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    CheckResult result = check(R"(
class Node
    children: { Node } = {}

    function all(self): { Node }
        local nodes: { Node } = { self }
        for _, child in self.children do
            for _, node in child:all() do
                nodes[#nodes + 1] = node
            end
        end
        return nodes
    end

    function count(self)
        local total = 1
        for _, child in self.children do
            total += Node.count(child)
        end
        return total
    end
end
local all = Node():all()
local count = Node():count()
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("all")), "{Node}");
    CHECK_EQ(toString(requireType("count")), "number");
}

// Luwu Traits (rfcs/classes/traits.md): a class's function in place of a trait's has to work as the trait's: code holding
// the trait calls it the trait's way
TEST_CASE_FIXTURE(ClassesFixture, "trait_function_overrides_fit_the_trait")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};
    // `Self` in a trait's signatures
    ScopedFastFlag luwuGenericNominals{FFlag::LuwuGenericNominals, true};
    CheckResult result = check(R"(
trait Layout
    function column(self): Self
        return self
    end
    function merge(self, other: Self): Self
        return self
    end
    function label(self, text: string, size: number?): string
        return text
    end
end

class Fine implements Layout
    function column(self, title: string?): Fine
        return self
    end
    function merge(self, other: Fine): Fine
        return self
    end
    function label(self, text: string, size: number?, bold: boolean?): string
        return text
    end
end

class Footer implements Layout
    function column(self, title: string, links: { string }): Footer
        return self
    end
    function label(self, text: number): string
        return ""
    end
end
    )");

    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(result.errors[0].location.begin.line, 26);
    CHECK_EQ(toString(result.errors[0]), "'column' requires 'title' but trait 'Layout' doesn't pass it when calling 'column'; let 'title' be nil or give it a default");
    CHECK_EQ(result.errors[1].location.begin.line, 29);
    CHECK(get<TypeMismatch>(result.errors[1]));
}

// Luwu Traits (rfcs/classes/traits.md): a class's version of a trait's function takes every parameter the trait's does.
// Luau's subtyping lets a function taking fewer stand in for it.
TEST_CASE_FIXTURE(ClassesFixture, "trait_functions_missing_a_parameter")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};
    ScopedFastFlag luwuGenericNominals{FFlag::LuwuGenericNominals, true};
    CheckResult result = check(R"(
trait Codec
    expect class to implement inherit(traits & classes) function encode<T>(Self, thing: T)
    expect function write(self, text: string, size: number?)
    function flush(self, force: boolean)
    end
end
trait Buffered needs Codec
    function flush(self)
    end
end

class Fine implements Codec
    static function encode<T>(Self, thing: T)
    end
    function write(self, ...)
    end
    function flush(self, force: boolean, wait: number?)
    end
end

class Json implements Codec
    static function encode<T>(Self)
    end
    function write(self, text: string)
    end
    function flush(self)
    end
end

class Csv implements Codec
    static function encode(Self, thing: number, header: string)
    end
    function write(self)
    end
    function flush(self, force: boolean)
    end
end
    )");

    REQUIRE_EQ(result.errors.size(), 6);
    CHECK_EQ(result.errors[0].location.begin.line, 8);
    CHECK_EQ(toString(result.errors[0]), "'flush' must take parameter 'force: boolean' that trait 'Codec' passes to it");
    CHECK_EQ(result.errors[1].location.begin.line, 22);
    CHECK_EQ(toString(result.errors[1]), "'encode' must take parameter 'thing: T' that trait 'Codec' passes to it");
    CHECK_EQ(result.errors[2].location.begin.line, 24);
    CHECK_EQ(toString(result.errors[2]), "'write' must take parameter 'size: number?' that trait 'Codec' passes to it");
    CHECK_EQ(result.errors[3].location.begin.line, 26);
    CHECK_EQ(toString(result.errors[3]), "'flush' must take parameter 'force: boolean' that trait 'Codec' passes to it");
    // an expected function is checked for a parameter it requires that the trait doesn't pass, and for its types
    CHECK_EQ(result.errors[4].location.begin.line, 31);
    CHECK(toString(result.errors[4]).find("requires 'header'") != std::string::npos);
    CHECK_EQ(result.errors[5].location.begin.line, 33);
    CHECK(toString(result.errors[5]).find("'write' must take parameter 'text: string'") != std::string::npos);
}

TEST_CASE_FIXTURE(ClassesFixture, "implementing_trait_functions_is_typed_without_cascades")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};

    const char* before = "trait Codec\n    function write(self, text: string, size: number)\n    end\nend\n";
    const char* after = "\nlocal unrelated = 1\nprint(unrelated)\n";
    checkTypewriting(*this, before, "class Json implements Codec\n    function write(self, text: string, size: number)\n    end\nend", after);
}

// Luwu Traits (rfcs/classes/traits.md): traits whose versions of a function can't be called each other's way conflict,
// which no function in the class can resolve
TEST_CASE_FIXTURE(ClassesFixture, "conflicting_trait_function_versions")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};
    CheckResult result = check(R"(
trait Named
    function label(self, text: string): string
        return text
    end
end
trait Numbered
    function label(self, index: number): number
        return index
    end
end
trait Titled
    function label(self, text: string): string
        return text
    end
end
class Item implements Named, Numbered
    function label(self, value: string): string
        return value
    end
end
class Same implements Named, Titled
    function label(self, value: number): string
        return ""
    end
end
    )");

    // `Same`'s traits agree, so it gets one ordinary mismatch rather than the conflict
    REQUIRE_EQ(result.errors.size(), 2);
    CHECK_EQ(result.errors[0].location.begin.line, 17);
    CHECK_EQ(
        toString(result.errors[0]),
        "Traits 'Named' and 'Numbered' conflict on function 'label'.\n- 'Named' has 'label: (string) -> string'\n- 'Numbered' has 'label: "
        "(number) -> number'\n\nHelp (conflicting trait functions):\n  - 'label' in class 'Item' can't be called as each of these at once\n"
        "  - Rename 'label' in one of the traits"
    );
    CHECK_EQ(result.errors[1].location.begin.line, 22);
    CHECK(get<TypeMismatch>(result.errors[1]));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "class_compat_gives_each_language_its_own_class_library")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::DebugLuwuLuauClassCompat, true},
    };

    const std::string source = R"(
class Point
    public x: number
end
local p = Point { x = 1 }
local a = class.classof(p)
local b = class.of(p)
local c = class.isinstance(p, Point)
)";
    fileResolver.source["game/luau"] = source;
    fileResolver.source["game/luwu"] = source;
    configResolver.configFiles["game/luau"].language = Language::Luau;

    // Luau modules see upstream's `classof`, and none of Luwu's `of`, `name` or `fields`
    CheckResult luau = getFrontend().check("game/luau");
    LUAU_REQUIRE_ERROR_COUNT(1, luau);
    UnknownProperty* luwuOnly = get<UnknownProperty>(luau.errors[0]);
    REQUIRE(luwuOnly);
    CHECK_EQ(luwuOnly->key, "of");

    // Luwu modules are the other way around
    CheckResult luwu = getFrontend().check("game/luwu");
    LUAU_REQUIRE_ERROR_COUNT(1, luwu);
    UnknownProperty* luauOnly = get<UnknownProperty>(luwu.errors[0]);
    REQUIRE(luauOnly);
    CHECK_EQ(luauOnly->key, "classof");
}

// Luwu Classes (rfcs/classes): a field holding `nil` shows up as `none` in `class.fields`, so `nil` in its type is `none`
TEST_CASE_FIXTURE(ClassesFixture, "class_fields_types_nil_as_none")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    CheckResult result = check(R"(
class Profile
    name = "Ada"
    nickname: string? = nil
    gone: nil = nil
end
local fields = class.fields(Profile())
local nickname = fields.nickname
local name = fields.name
local gone = fields.gone
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("nickname")), "None | string");
    CHECK_EQ(toString(requireType("name")), "string");
    CHECK_EQ(toString(requireType("gone")), "None");
}

// Luwu: a table in the union that the class can't fit (its `display` method against a `display` field) doesn't take the
// class out of the true branch
TEST_CASE_FIXTURE(ClassesFixture, "isinstance_keeps_the_class_beside_a_disjoint_table")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    CheckResult result = check(R"(
type Input = { padding: string?, display: ("flex" | "grid")? }
type Other = { margin: string? }
class Box
    names: { string } = {}
    function display(self): string
        return "box"
    end
end
local function merge(v: Box | Input)
    if class.isinstance(v, Box) then
        local x = v
    end
end
local function merge_many(v: Box | Input | Other)
    if class.isinstance(v, Box) then
        local y = v
    end
end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireTypeAtPosition({11, 18})), "Box");
    CHECK_EQ(toString(requireTypeAtPosition({16, 18})), "Box");
}

// Luwu: a default is checked like a local's value, so `{}` fits a table type whose fields are all optional
TEST_CASE_FIXTURE(ClassesFixture, "empty_table_default_for_an_all_optional_record")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag defaultArguments{FFlag::LuwuDefaultArguments, true};
    CheckResult result = check(R"(
type Input = { padding: string?, margin: string? }
local function plain(_x: Input = {}) end
class Box() end
local function either(_x: Box | Input = {}) end
class Rule(public selector: string, public style: Box | Input = {}) end
local function wrong(_x: Input = { padding = 1 }) end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 6);
}

TEST_CASE_FIXTURE(ClassesFixture, "classes_from_definition_files_keep_private_and_const_members")
{
    loadDefinition(R"(
        export class Counter(public const step: number)
            private count = 0
            public function bump(self)
                self.count += self.step
            end
        end
        declare counters: { Counter: class<Counter> }
    )");

    CheckResult result = check(R"(
        --!strict
        local counter = counters.Counter(1)
        local count = counter.count
        counter.step = 2
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<PrivatePropertyAccess>(result.errors[0]));
    CHECK(get<ConstPropertyAssignment>(result.errors[1]));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "collections_classes_are_typed_from_their_declarations")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
    };

    CheckResult result = check(R"(
        --!strict
        local map = collections.OrderedMap<<string, number>>()
        map:set("a", 1)
        local value = map:get("a")
        local range = bundle.pack(1, "x")
        local position = range[1]
        for key, entry in map do
            local k: string = key
            local v: number = entry
        end
        local queue = collections.VecDeque<<string>>()
        queue:pushback("a")
        local front = queue:popfront()
        local list = collections.Vec<<number>>()
        for position, item in list do
            local p: number = position
            local i: number = item
        end
        map:set(1, "a")
        list:push("a")
        local private = map.order
    )");

    LUAU_REQUIRE_ERROR_COUNT(4, result);
    // `map:set(1, "a")`: the key and the value both have the wrong type
    CHECK_EQ(result.errors[0].location.begin.line, 19);
    CHECK_EQ(result.errors[1].location.begin.line, 19);
    CHECK_EQ(result.errors[2].location.begin.line, 20);
    // the declarations leave out private fields, which only the VM's classes have
    CHECK_EQ(result.errors[3].location.begin.line, 21);
    CHECK_EQ(toString(requireType("map")), "OrderedMap<string, number>");
    CHECK_EQ(toString(requireType("value")), "number?");
    // `b[n]` can read any position
    CHECK_EQ(toString(requireType("position")), "number | string");
    CHECK_EQ(toString(requireType("front")), "string?");
}

// Luwu builtin classes: a builtin library whose flags are off names them instead of being an unknown variable
TEST_CASE_FIXTURE(BuiltinsFixture, "disabled_collections_library_names_its_flags")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, false},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local list = collections.Vec()
        local typed: collections.Vec<number>? = nil
    )");

    // the library as a value, then as the prefix of a type
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    for (const TypeError& typeError : result.errors)
    {
        const UnknownSymbol* error = get<UnknownSymbol>(typeError);
        REQUIRE(error);
        CHECK_EQ(error->disabledFlags, std::vector<std::string>{"DebugLuwuBuiltinClasses"});
        CHECK(toString(typeError).find("'collections' is currently disabled") != std::string::npos);
    }
}

// Luwu collections: `at` raises for a position out of range, so it gives the element type, and `get` gives nil there
TEST_CASE_FIXTURE(BuiltinsFixture, "collections_at_gives_the_element_and_get_an_optional")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
    };

    CheckResult result = check(R"(
        --!strict
        local list = collections.Vec<<number>>()
        local queue = collections.VecDeque<<string>>()
        local listat = list:at(1)
        local listget = list:get(1)
        local queueat = queue:at(1)
        local queueget = queue:get(1)
        local sum: number = list:at(1) + list:at(2)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("listat")), "number");
    CHECK_EQ(toString(requireType("listget")), "number?");
    CHECK_EQ(toString(requireType("queueat")), "string");
    CHECK_EQ(toString(requireType("queueget")), "string?");
}

// Luwu collections: `concat` and `buffer` take a container of strings or numbers, and calling them on any other
// element type is a type error. `v.type` and `types` are typed too.
TEST_CASE_FIXTURE(BuiltinsFixture, "collections_concat_and_buffer_need_strings_or_numbers")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
    };

    CheckResult result = check(R"(
        --!strict
        local words = collections.Vec<<string>>()
        local joined = words:concat(", ", 1, 2)
        local numbers = collections.VecDeque<<number>>()
        local bytes = numbers:buffer()
        local flags = collections.Vec<<boolean>>()
        flags:concat()
        flags:buffer()
        local isString = words.type == types.string
        local isFunction = words.type == types["function"]
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 7);
    CHECK_EQ(result.errors[1].location.begin.line, 8);
    CHECK_EQ(toString(requireType("joined")), "string");
    CHECK_EQ(toString(requireType("bytes")), "buffer");

    const char* after = "\nlocal unrelated = 1\nprint(unrelated)\n";
    checkTypewriting(*this, "local words = collections.Vec<<string>>()\n", "local joined = words:concat(\", \")\nprint(joined)", after);
}

// Luwu collections: `of` and `presized` are static functions whose element type comes from the values or an annotation,
// and `sub` and `find` keep the element type
TEST_CASE_FIXTURE(BuiltinsFixture, "collections_of_presized_sub_and_find_are_typed")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
    };

    CheckResult result = check(R"(
        --!strict
        local words: collections.Vec<string> = collections.Vec.of(types.string)
        local letters = collections.VecDeque.of(types.string, "a", "b")
        local zeros = collections.Vec.presized(4, 0)
        local part = letters:sub(1, 1)
        local position = letters:find("a", -1)
        local zero = zeros:at(1)
        local wrong: string = zeros:at(1)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 8);
    CHECK_EQ(toString(requireType("part")), "VecDeque<string>");

    CHECK_EQ(toString(requireType("position")), "number?");
    CHECK_EQ(toString(requireType("zero")), "number");
    CheckResult grouped = check(R"(
        --!strict
        local names = collections.Vec.of(types.string, "a", "b")
        for position, first, second in names:groups(2) do
            local p: number = position
            local f: string = first
            local s: string = second
        end
    )");
    LUAU_REQUIRE_NO_ERRORS(grouped);

    const char* after = "\nlocal unrelated = 1\nprint(unrelated)\n";
    checkTypewriting(*this, "", "local letters = collections.Vec.of(types.string, \"a\")\nprint(letters:sub(1, 1):find(\"a\"))", after);
}

// Luwu collections: what `groups(n)` gives loops like it always has, but user code can't name its class, as a type or as
// a value
TEST_CASE_FIXTURE(BuiltinsFixture, "collections_groups_class_is_not_nameable")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
    };

    CheckResult result = check(R"(
        --!strict
        local names = collections.VecDeque.of(types.string, "a", "b")
        const grouped = names:groups(2, true)
        for position, first, second in grouped do
            local p: number = position
            local f: string = first
            local s: string = second
        end
        local named: collections.Groups<string> = names:groups(2)
        local made = collections.Groups
    )");

    // the type annotation and the read of the library's member
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 9);
    CHECK(get<UnknownSymbol>(result.errors[0]));
    CHECK_EQ(result.errors[1].location.begin.line, 10);
}

// Luwu collections: `sum`, `min` and `max` take a container of numbers, `sub` needs its first position, and the other
// methods keep the element type
TEST_CASE_FIXTURE(BuiltinsFixture, "collections_number_methods_and_element_typed_methods")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuRuntimeTypesLibrary, true},
    };

    CheckResult result = check(R"(
        --!strict
        local numbers = collections.Vec.from({ 1, 2, 3 })
        local total = numbers:sum(1, 2) + numbers:min() + numbers:max()
        local words = collections.VecDeque.of(types.string, "a", "b")
        words:sum()
        words:sub()
        local copy = words:clone()
        local list = words:table()
        local first, second = words:unpack()
        local removed = words:swapremove(1)
        local back = numbers:back()
        local has = words:contains("a")
        local n = words:count("a", 1)
        words:fill("x")
        words:resize(4, "y")
        words:dedupe()
        words:swap(1, 2)
        local header = numbers:startswith(collections.Vec.of(types.number, 1, 2)) and numbers:endswith(numbers)
            and words:equals(collections.VecDeque.of(types.string, "a"))
        local at = numbers:find(collections.Vec.of(types.number, 2, 3))
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 5);
    CHECK_EQ(result.errors[1].location.begin.line, 6);
    CHECK_EQ(toString(requireType("numbers")), "Vec<number>");
    CHECK_EQ(toString(requireType("total")), "number");
    CHECK_EQ(toString(requireType("copy")), "VecDeque<string>");
    CHECK_EQ(toString(requireType("list")), "{string}");
    CHECK_EQ(toString(requireType("second")), "string");
    CHECK_EQ(toString(requireType("removed")), "string");
    CHECK_EQ(toString(requireType("back")), "number?");
    CHECK_EQ(toString(requireType("has")), "boolean");
    CHECK_EQ(toString(requireType("n")), "number");
    CHECK_EQ(toString(requireType("header")), "boolean");
    CHECK_EQ(toString(requireType("at")), "number?");

    // values go through `insert`, and needles and spliced items are containers of the receiver's class, never lists
    CheckResult exact = check(R"(
        --!strict
        local numbers = collections.Vec.of(types.number, 1, 2)
        numbers:insert(1, { 3 })
        numbers:splice(collections.Vec.of(types.number, 3), 1)
        numbers:splice(collections.VecDeque.of(types.number, 4), 1, 1)
        numbers:splice({ 3 }, 1)
        numbers:startswith({ 1 })
    )");
    LUAU_REQUIRE_ERROR_COUNT(4, exact);
    CHECK_EQ(exact.errors[0].location.begin.line, 3);
    CHECK_EQ(exact.errors[1].location.begin.line, 5);
    CHECK_EQ(exact.errors[2].location.begin.line, 6);
    CHECK_EQ(exact.errors[3].location.begin.line, 7);

    const char* after = "\nlocal unrelated = 1\nprint(unrelated)\n";
    checkTypewriting(*this, "local numbers = collections.Vec.from({ 1, 2 })\n", "print(numbers:sum(1, 2), numbers:clone():max())", after);
}

// The instantiations in the builtin definitions (`concat`'s `self: Vec<string> | Vec<number>`) build their members on
// first read, after the builtin arena is frozen
TEST_CASE_FIXTURE(BuiltinsFixture, "builtin_instantiations_build_their_members_after_the_arena_is_frozen")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    std::optional<TypeFun> declared = getFrontend().globals.globalScope->lookupImportedType("collections", "Vec");
    REQUIRE(declared);
    const ExternType* vec = get<ExternType>(follow(declared->type));
    REQUIRE(vec);
    auto concat = vec->props().find("concat");
    REQUIRE(concat != vec->props().end());
    REQUIRE(concat->second.readTy);
    const FunctionType* method = get<FunctionType>(follow(*concat->second.readTy));
    REQUIRE(method);
    std::optional<TypeId> self = first(method->argTypes);
    REQUIRE(self);
    const UnionType* selves = get<UnionType>(follow(*self));
    REQUIRE(selves);
    for (TypeId option : selves->options)
    {
        const ExternType* instantiation = get<ExternType>(follow(option));
        REQUIRE(instantiation);
        CHECK(instantiation->props().count("push"));
    }
}

// Loading definitions builds the members of every instantiation they reach, and each `H<{T}>` leads to a larger one
TEST_CASE_FIXTURE(BuiltinsFixture, "definitions_load_with_a_class_that_grows_its_type_argument")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    LoadDefinitionFileResult loaded = loadDefinition(R"(
        class H<T>()
            function f(self): H<{T}>
                return self
            end
        end
        return { H = H }
    )");
    CHECK(loaded.success);
}

// A declaration can annotate `self` to limit a method to some instantiations of a generic class
TEST_CASE_FIXTURE(BuiltinsFixture, "declared_methods_can_limit_self_to_some_instantiations")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        class type Box<T>
            function __init(self, value: T)
            function describe(self: Box<string> | Box<number>): string
            function get(self): T
        end
        declare text: Box<string>
        declare flag: Box<boolean>
        local described = text:describe()
        flag:describe()
        local value: boolean = flag:get()
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 10);
    CHECK_EQ(toString(requireType("described")), "string");

    const char* after = "\nlocal unrelated = 1\nprint(unrelated)\n";
    checkTypewriting(*this, "", "class type Box<T>\n    function describe(self: Box<string>): string\nend", after);
}

// Luwu collections: Vec and VecDeque take their values as arguments, OrderedMap takes `.(key, value)` bundles, and the
// element types come from them
TEST_CASE_FIXTURE(BuiltinsFixture, "collections_constructors_type_their_elements_from_their_arguments")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local list = collections.Vec(1, 2, 3)
        list:push(4, 5)
        list:absorb({ 6, 7 })
        local queue = collections.VecDeque("a", "b")
        queue:pushfront("y", "z")
        queue:absorb({ "c" })
        local map = collections.OrderedMap(bundle.pack("a", 1), bundle.pack("b", 2))
        local listed = collections.OrderedMap({ bundle.pack(true, "x") })
        local value = map:get("a")
        list:push(6, "seven")
        queue:prepend({ 1 })
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 11);
    CHECK_EQ(result.errors[1].location.begin.line, 12);
    CHECK_EQ(toString(requireType("list")), "Vec<number>");
    CHECK_EQ(toString(requireType("queue")), "VecDeque<string>");
    CHECK_EQ(toString(requireType("map")), "OrderedMap<string, number>");
    CHECK_EQ(toString(requireType("listed")), "OrderedMap<boolean, string>");
    CHECK_EQ(toString(requireType("value")), "number?");
}

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): an alias of a generic class instantiation prints as its name
// inside another type, and other uses of the same instantiation don't. At the root a type prints what it expands to, like
// a named union.
TEST_CASE_FIXTURE(BuiltinsFixture, "aliases_of_generic_class_instantiations_keep_their_names")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        type Nums = collections.Vec<number>
        type UDim = bundle.Bundle2<number, number>
        type Listed<T> = collections.Vec<T>
        type Again = Nums
        local nums: Nums = collections.Vec(1)
        local plain: collections.Vec<number> = collections.Vec(1)
        local udim: UDim = bundle.pack(0.5, 4)
        local queue = collections.VecDeque<<UDim>>()
        local lists = collections.VecDeque<<Nums>>()
        local plainLists = collections.VecDeque<<collections.Vec<number>>>()
        local again = collections.VecDeque<<Again>>()
        local listed: Listed<string> = collections.Vec("a")
        local wrong: UDim = bundle.pack(1, "x")
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 14);
    CHECK_EQ(toString(requireType("nums")), "Vec<number>");
    CHECK_EQ(toString(requireType("udim")), ".(number, number)");
    CHECK_EQ(toString(requireType("queue")), "VecDeque<UDim>");
    CHECK_EQ(toString(requireType("lists")), "VecDeque<Nums>");
    CHECK_EQ(toString(requireType("plainLists")), "VecDeque<Vec<number>>");
    // an alias of an alias is the other alias's type
    CHECK_EQ(toString(requireType("again")), "VecDeque<Nums>");
    CHECK_EQ(toString(requireType("listed")), "Vec<string>");
}

// Luwu bundles: a bundle literal takes its positions' expected types, so a string or boolean literal where a singleton
// goes stays one. Where a union is expected, the bundle member with as many positions decides them.
TEST_CASE_FIXTURE(BuiltinsFixture, "bundle_literals_take_their_positions_expected_types")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        type ItemId = "torch" | "stick" | "coal"
        type Ingredient = bundle.Bundle2<ItemId, number>
        local one: Ingredient = bundle.pack("torch", 1)
        local listed: { Ingredient } = { bundle.pack("torch", 1), bundle.pack("stick", 2) }
        local items: { [ItemId]: { ingredients: { Ingredient } } } = {
            torch = { ingredients = { bundle.pack("coal", 1), bundle.pack("stick", 1) } },
        }
        local function hasEnough(have: number, need: number): true | bundle.Bundle2<false, number>
            if have < need then
                return bundle.pack(false, need - have)
            end
            return true
        end
        local switch: bundle.Bundle2<true, "on"> = bundle.pack(true, "on")
        local wrong: Ingredient = bundle.pack("diamond", 1)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 16);
}

// Luwu bundles: a bundle literal takes its positions' expected types wherever an expected type reaches it: arguments
// (functions, methods, constructors, generics), properties, assignments, optionals, intersections and nested bundles
TEST_CASE_FIXTURE(BuiltinsFixture, "bundle_literals_take_expected_types_everywhere")
{
    ScopedFastFlag sffs[] = {
        // pushes expected types into variadic parameters, like the constructors' `...: T`
        {FFlag::LuauBidirectionalInferenceVariadics, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        type ItemId = "torch" | "coal"
        type Ingredient = bundle.Bundle2<ItemId, number>
        local function take(i: Ingredient) end
        take(bundle.pack("torch", 1))
        local record: { main: Ingredient, extra: Ingredient? } = { main = bundle.pack("torch", 1), extra = bundle.pack("coal", 2) }
        local later: Ingredient = bundle.pack("torch", 1)
        later = bundle.pack("coal", 3)
        local nested: bundle.Bundle2<Ingredient, number> = bundle.pack(bundle.pack("torch", 1), 2)
        local queue: collections.VecDeque<Ingredient> = collections.VecDeque()
        queue:pushback(bundle.pack("coal", 4))
        local list: collections.Vec<Ingredient> = collections.Vec(bundle.pack("torch", 1))
        local explicit = collections.Vec<<Ingredient>>(bundle.pack("torch", 1))
        local both: Ingredient & Ingredient = bundle.pack("torch", 1)
        local holder: { slot: Ingredient } = { slot = bundle.pack("torch", 1) }
        holder.slot = bundle.pack("coal", 9)
        class Recipe(public const input: Ingredient) end
        local recipe = Recipe(bundle.pack("coal", 1))
        local function identity<T>(x: T): T return x end
        local same = identity<<Ingredient>>(bundle.pack("torch", 1))
        take(bundle.pack("gold", 1))
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 21);
}

// Luwu bundles: `b[n]` reads any position, so it has the union of the positions' types, with each type once
TEST_CASE_FIXTURE(BuiltinsFixture, "bundle_index_reads_have_each_position_type_once")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local i = 1
        local nums = bundle.pack(1, 2)
        local nested = bundle.pack(bundle.pack(0.5, 2), bundle.pack(0.8, 4))
        local mixed = bundle.pack(1, "x", 2)
        local n = nums[i]
        local inner = nested[i]
        local either = mixed[i]
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("n")), "number");
    CHECK_EQ(toString(requireType("inner")), ".(number, number)");
    CHECK_EQ(toString(requireType("either")), "number | string");
}

// Luwu collections: an empty Vec or VecDeque takes its element type from its first push, as the runtime fixes it from
// the first value. A later push of another type is an error, and reads give the element type.
TEST_CASE_FIXTURE(BuiltinsFixture, "collections_empty_constructors_take_their_element_type_from_the_first_push")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local queue = collections.VecDeque()
        queue:pushback(bundle.pack(bundle.pack(0.5, 2), bundle.pack(0.8, 4)))
        queue:pushback(bundle.pack(0.5, 4))
        local names = collections.Vec()
        names:push("Ada")
        names:push("Grace")
        local last = names:pop()
        local inserted = collections.Vec()
        inserted:insert(1, true)
        local printed = collections.Vec()
        print(printed)
        printed:push(1)
        local function stack()
            return { push = function(self, value: number) end }
        end
        local s = stack()
        s:push(1)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 4);
    CHECK_EQ(toString(requireType("queue")), "VecDeque<.(.(number, number), .(number, number))>");
    CHECK_EQ(toString(requireType("names")), "Vec<string>");
    CHECK_EQ(toString(requireType("last")), "string?");
    CHECK_EQ(toString(requireType("inserted")), "Vec<boolean>");
    CHECK_EQ(toString(requireType("printed")), "Vec<unknown>");

    checkTypewriting(
        *this,
        "local VecDeque = collections.VecDeque\nlocal pack = bundle.pack\nlocal queue = VecDeque()\nqueue:pushback(pack(",
        "1, 2",
        "))\nlocal after = 1\nprint(after)\n"
    );
}

// Luwu collections: several empty constructors declared before any of them is used. Each one's first use decides,
// whichever order the uses come in.
TEST_CASE_FIXTURE(BuiltinsFixture, "collections_first_pushes_of_interleaved_empty_constructors")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local names = collections.Vec()
        local flags = collections.Vec()
        local inner = collections.Vec()
        local captured = collections.Vec()
        local function show()
            print(captured)
        end
        local nested = collections.Vec()
        flags:push(true)
        nested:push(inner)
        names:push("Ada")
        captured:push(1)
        inner:push(2)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("names")), "Vec<string>");
    CHECK_EQ(toString(requireType("flags")), "Vec<boolean>");
    CHECK_EQ(toString(requireType("captured")), "Vec<unknown>");
    CHECK_EQ(toString(requireType("inner")), "Vec<unknown>");
    CHECK_EQ(toString(requireType("nested")), "Vec<Vec<unknown>>");
}

// Luwu collections: Vec and VecDeque fix their element type to their first value's at runtime, so constructor arguments
// of another runtime type are reported where they're passed. Bundles of different sizes have different classes.
TEST_CASE_FIXTURE(BuiltinsFixture, "collections_constructors_report_values_of_another_type")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local bundles = collections.VecDeque(bundle.pack(1, 2, 3), bundle.pack(1, 2))
        local mixed = collections.Vec(1, "two")
        local maps = collections.Vec(collections.OrderedMap(), collections.Vec(1))
        local sized = collections.Vec(bundle.pack(1, 2), bundle.pack("a", true))
        local big = collections.Vec(bundle.pack(1, 2, 3, 4, 5, 6, 7), bundle.pack(1, 2, 3, 4, 5, 6, 7, 8))
        local function values(): (number, string) return 1, "x" end
        local spread = collections.Vec(1, values())
        local u: number | string = 1
        local unknownFirst = collections.Vec(u, "x")
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ(result.errors[0].location.begin.line, 2);
    CHECK_EQ(result.errors[0].location.begin.column, 67);
    CHECK(toString(result.errors[0]).find("bundles of 3 values") != std::string::npos);
    CHECK(toString(result.errors[0]).find("a bundle of 2 values") != std::string::npos);
    CHECK_EQ(result.errors[1].location.begin.line, 3);
    CHECK(toString(result.errors[1]).find("numbers") != std::string::npos);
    CHECK(toString(result.errors[1]).find("a string") != std::string::npos);
    CHECK_EQ(result.errors[2].location.begin.line, 4);
    CHECK(toString(result.errors[2]).find("'OrderedMap' objects") != std::string::npos);

    checkTypewriting(
        *this,
        "local VecDeque = collections.VecDeque\nlocal pack = bundle.pack\n",
        "local queue = VecDeque(pack(1, 2), pack(3, 4))",
        "\nlocal after = 1\nprint(after)\n"
    );
}

// Luwu collections: a bundle iterates over its slots, so the value is any of its element types
TEST_CASE_FIXTURE(BuiltinsFixture, "collections_bundles_iterate_over_their_elements")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        for position, value in bundle.pack(1, "x") do
            local p: number = position
            local v: number | string = value
        end
        local color = bundle.pack(255, true, "red")
        for _, channel in color do
            local c: number | boolean | string = channel
        end
        for _, side in bundle.pack(1, 2, 3, 4) do
            local s: number = side
        end
        for _, value in bundle.pack(1, "x") do
            local wrong: number = value
        end
    )");

    // only the last loop is wrong: its value can be a string
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 14);
}

// Luwu try expressions: a Vec or VecDeque of results takes both `Ok` and `Err`, and one of options takes `Some` and `none`,
// as the runtime does. Neither a constructor nor a first push makes one variant the element type.
TEST_CASE_FIXTURE(BuiltinsFixture, "collections_hold_every_variant_of_a_builtin_enum")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local results = collections.Vec(Ok(1), Err("no"))
        local pushed = collections.VecDeque()
        pushed:pushback(Ok(1))
        pushed:pushback(Err("no"))
        local options = collections.Vec()
        options:push(Some(1))
        options:push(none)
        local mixed = collections.Vec(Ok(1), Some(2))
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 9);
    CHECK(toString(result.errors[0]).find("can only accept results") != std::string::npos);
    CHECK(toString(result.errors[0]).find("but you passed an option") != std::string::npos);
}

// Luwu try expressions: with the result library, `v.type` is an option, `none` until the first value and then
// `Some(type)`, so `v.type.value` and `v.type:get()` read the element type
TEST_CASE_FIXTURE(BuiltinsFixture, "collections_type_is_an_option")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local list = collections.Vec(Some(1), none, Some(3))
        local queue = collections.VecDeque<<string>>()
        local listtype = list.type
        local queuetype = queue.type
        local element = if list.type ~= none then list.type.value else nil
        local got = queue.type:get()
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("listtype")), "Option<unknown>");
    CHECK_EQ(toString(requireType("queuetype")), "Option<unknown>");
}

// Luwu try expressions: options and results are global classes, and an empty option is `none`, which gets `get` and
// `expect` while the library exists
// Luwu try expressions: `Error` is a trait, so without traits there's no result library, and the builtin definitions still load
TEST_CASE_FIXTURE(BuiltinsFixture, "try_flags_without_traits_leave_out_the_result_library")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, false},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local n: number = 1
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK(!resultLibraryEnabled());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "option_and_result_types")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local empty = none:get()
        local function fail(): number
            return none:expect("no value")
        end
        local hit = Some(5)
        local value = hit:get()
        local good = Ok("x")
        local text = good:expect()
        local bad = Err(42)
        local code = bad:err()
        local missing = bad:ok()
        local typed: Option<number> = None
        local absent: None = None
        local either_empty: string | None = none
        local typedhit: Option<number> = hit
        local either: Result<string, number> = if value > 1 then good else bad
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("empty")), "None");
    CHECK_EQ(toString(requireType("value")), "number");
    CHECK_EQ(toString(requireType("text")), "string");
    CHECK_EQ(toString(requireType("code")), "number");
    CHECK_EQ(toString(requireType("missing")), "None");
}

// Luwu Enums (rfcs/nested-declarations.md): `Option` and `Result` are enums, and the primitive `None` is a variant of `Option`
TEST_CASE_FIXTURE(BuiltinsFixture, "option_and_result_are_enums")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function read(option: Option<number>, either: Result<string, number>)
            local some: Option<number> = Option.Some(5)
            local empty: Option<number> = Option.None
            local lower: Option<number> = none
            local ok: Result<string, number> = Result.Ok("x")
            local some_class: class<Option.Some> = Some
            local fallback = option or 3
            local inner = option:get()
            local present = if option then option else nil
            local absent = if option then nil else option
            local compared = if option ~= None then option else nil
            local value = either:ok()
            local problem = either:err()
            return some, empty, lower, ok, some_class, fallback, inner, present, absent, compared, value, problem
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    const FunctionType* read = get<FunctionType>(requireType("read"));
    REQUIRE(read);
    const std::vector<TypeId> returned = flatten(read->retTypes).first;
    REQUIRE_EQ(12, returned.size());
    CHECK_EQ("Some<number> | number", toString(returned[5]));
    CHECK_EQ("None | number", toString(returned[6]));
    CHECK_EQ("Some<number>?", toString(returned[7]));
    CHECK_EQ("None?", toString(returned[8]));
    CHECK_EQ("Some<number>?", toString(returned[9]));
    CHECK_EQ("None | string", toString(returned[10]));
    CHECK_EQ("None | number", toString(returned[11]));

    CheckResult wrong = check(R"(
        --!strict
        local function convert(option: Option<number>, either: Result<string, number>)
            local a: Option<string> = option
            local b: Result<number, number> = either
            local c: Option<number> = Ok(1)
            return a, b, c
        end
    )");
    LUAU_REQUIRE_ERROR_COUNT(3, wrong);
}

// Luwu structured runtime errors: `unreachable` and `todo` return `never`, so the branch that calls one adds nothing to
// an if-else expression's type. `unreachable` needs a reason.
TEST_CASE_FIXTURE(BuiltinsFixture, "unreachable_and_todo_return_never")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        // `Error.Context { value = ... }` leaves its optional fields out
        {FFlag::LuauSubtypingMissingPropertiesAsNil, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function pick(ok: boolean, v: number)
            local x = if ok then v else unreachable("ok is checked by the caller")
            local y = if ok then "done" else todo()
            return x, y
        end
        local a, b = pick(true, 1)
        local missing = Error.NotFound("a.txt")
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("a")), "number");
    CHECK_EQ(toString(requireType("b")), "string");

    CheckResult needsReason = check(R"(
        --!strict
        unreachable()
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, needsReason);
}

// Luwu structured runtime errors: `Error` is the type of every variant and gives them their blame. The methods that
// change the blame keep the variant's type, and `raise` never returns.
TEST_CASE_FIXTURE(BuiltinsFixture, "error_blame_and_raise")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuauSubtypingMissingPropertiesAsNil, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function missing(path: string): Error
            return Error.NotFound(path)
        end
        local function open(path: string?): string
            return path or missing("a.txt"):raise()
        end
        local kept = Error.NotFound("a.txt"):defect()
        local dropped = Error.Disconnected("example.com", "connection reset")
        local full, empty, unavailable = Error.Full("bag"), Error.Empty("deck"), Error.Unavailable("saves")
        local blame: Error.Blame = kept.blame
        local function check(n: number): number
            if n > 0 then
                return n
            end
            unreachable(missing("b.txt"), { n = n })
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("kept")), "NotFound<string>");
    CHECK_EQ(toString(requireType("dropped")), "Disconnected<string>");
    CHECK_EQ(toString(requireType("full")), "Full<string>");
    CHECK_EQ(toString(requireType("empty")), "Empty<string>");
    CHECK_EQ(toString(requireType("unavailable")), "Unavailable<string>");

    CheckResult wrongReason = check(R"(
        --!strict
        unreachable({})
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, wrongReason);

    // a program can declare a type with the same name
    CheckResult ownType = check(R"(
        --!strict
        type Error = { code: number }
        local e: Error = { code = 1 }
    )");
    LUAU_REQUIRE_NO_ERRORS(ownType);
}

// Luwu structured runtime errors: `Error` gives `blame` a value, and a class that implements it can leave the field out
TEST_CASE_FIXTURE(BuiltinsFixture, "a_class_that_implements_error_can_leave_out_blame")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuauSubtypingMissingPropertiesAsNil, true},
    };

    CheckResult result = check(R"(
        --!strict
        class Offline(host: string) implements Error end
        class Closed implements Error
            reason: string
        end
        class Misused implements Error
            blame: Error.Blame = Error.InvalidState().blame
        end
        class Custom(blame: Error.Blame) implements Error end

        local blame: Error.Blame = Offline("example.com").blame
        local errors: { Error } = { Offline("a"), Closed { reason = "done" }, Misused {}, Custom(blame) }
        local bug: Offline = Offline("example.com"):defect()
        local variant: Error.Blame = Error.NotFound("a.txt").blame
    )");
    LUAU_REQUIRE_NO_ERRORS(result);

    // a field of the same name still has to hold a blame
    CheckResult wrongType = check(R"(
        --!strict
        class Offline implements Error
            blame: string = "the network"
        end
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, wrongType);
    CHECK_EQ(wrongType.errors[0].location.begin.line, 3);
}

// Luwu structured runtime errors: a variant is generic over the value it's about, so `Error.NotFound(path)` is an
// `Error.NotFound<string>`, and its trailing positions can be left out
TEST_CASE_FIXTURE(BuiltinsFixture, "error_variants_are_generic_over_their_values")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        // `Error.Context { value = ... }` leaves its optional fields out
        {FFlag::LuauSubtypingMissingPropertiesAsNil, true},
    };

    CheckResult result = check(R"(
        --!strict
        local missing = Error.NotFound("a.txt")
        local anything = Error.NotFound()
        local overflow = Error.Overflow(300, "u8")
        local range = Error.OutOfRange(10, 1, 3)
        local typed: Error.NotFound<string> = missing
        local wrong: Error.NotFound<number> = missing
        local negative = Error.Negative("count", -3)
        local reason = Error.InvalidValue("count", "a count of bytes", 0 / 0, "NaN")
        local short = Error.InvalidValue("a count of bytes")
        local given = Error.NotFound.with(Error.Context { value = "a.txt" })
        local replaced = missing:message("no config")
        local subject = missing.subject
        local size: Error.Context<number> = Error.Context { value = 5 }
        local divided = Error.DivisionByZero.with(size)
        local early = Error.InvalidState.with(size, "called too early")
        size.value = Some(6)
        local tooLarge = Error.Overflow.with(size, "u8")
        local badValue = Error.InvalidValue.with(size, "a count of bytes", "too small")
        local wrapped = Error.Context { value = Some("meow") }
        local field = Error.Context { subject = "port", kind = "field", value = 80 }
    )");

    // the second error is `short`'s, which leaves out what it expected and what it got
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 7);
    CHECK_EQ(result.errors[1].location.begin.line, 10);
    CHECK_EQ(toString(requireType("missing")), "NotFound<string>");
    CHECK(toString(requireType("anything")).find("NotFound<") == 0);
    CHECK_EQ(toString(requireType("overflow")), "Overflow<number, string>");
    CHECK_EQ(toString(requireType("range")), "OutOfRange<number>");
    CHECK_EQ(toString(requireType("negative")), "Negative<number>");
    CHECK_EQ(toString(requireType("reason")), "InvalidValue<number>");
    CHECK_EQ(toString(requireType("given")), "NotFound<string>");
    CHECK_EQ(toString(requireType("replaced")), "NotFound<string>");
    CHECK_EQ(toString(requireType("subject")), "string");
    CHECK_EQ(toString(requireType("tooLarge")), "Overflow<number, string>");
    CHECK_EQ(toString(requireType("badValue")), "InvalidValue<number>");
    CHECK_EQ(toString(requireType("divided")), "DivisionByZero");
    CHECK_EQ(toString(requireType("early")), "InvalidState");
    // `Error.Context { value = x }` holds `Some(x)` even when `x` is already an option
    CHECK_EQ(toString(requireType("wrapped")), "Context<Some<string>>");
    CHECK_EQ(toString(requireType("field")), "Context<number>");

    CheckResult mistakes = check(R"(
        --!strict
        local size = Error.Context { value = 5 }
        size.value = 6
        local kind = Error.Context { kind = "Field" }
    )");
    LUAU_REQUIRE_ERROR_COUNT(2, mistakes);
    CHECK_EQ(mistakes.errors[0].location.begin.line, 3);
    CHECK_EQ(mistakes.errors[1].location.begin.line, 4);
}

// Luwu try expressions: `debug.rescue` gives a Result of the first result, and `rawpcall` gives values of unknown types
TEST_CASE_FIXTURE(BuiltinsFixture, "functions_that_catch_bugs")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function nothing() end
        local function measure(text: string): (number, string)
            return #text, text
        end
        local rescued = debug.rescue(measure, "x")
        local empty = debug.rescue(nothing)
        local ok, err, trace = rawpcall(measure, "x")
        local done = rawpcall(nothing)
        rawpcall(measure, 1)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 10);
    CHECK_EQ(toString(requireType("rescued")), "Result<number, unknown>");
    CHECK_EQ(toString(requireType("empty")), "Result<nil, unknown>");
    CHECK_EQ(toString(requireType("ok")), "boolean");
    CHECK_EQ(toString(requireType("err")), "unknown");
    CHECK_EQ(toString(requireType("trace")), "unknown");
    CHECK_EQ(toString(requireType("done")), "boolean");
}

// Luwu Destructuring (rfcs/destructuring.md): `.(a, b)` builds a bundle, which destructures by position and reads `b.1`
TEST_CASE_FIXTURE(BuiltinsFixture, "collections_destructure_by_position")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuDestructuring, true},
    };

    CheckResult result = check(R"(
        --!strict
        const .(name, age, alive) = .("Taz", 12, true)
        const .(first, second) = bundle.pack(1, "x")
        const record = .("AX1230", 1, 2, 3, 4, 5, true)
        const flight = record.1
        const seventh = record.7
        const .{2 as count} = .(1, 2)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("flight")), "string");
    CHECK_EQ(toString(requireType("seventh")), "boolean");
    CHECK_EQ(toString(requireType("count")), "number");
    CHECK_EQ(toString(requireType("name")), "string");
    CHECK_EQ(toString(requireType("age")), "number");
    CHECK_EQ(toString(requireType("alive")), "boolean");
    CHECK_EQ(toString(requireType("first")), "number");
    CHECK_EQ(toString(requireType("second")), "string");
}

// Luwu bundles: `.(A, B)` is the bundle type of those positions, and `.(...)` spreading a call takes that call's values
TEST_CASE_FIXTURE(BuiltinsFixture, "dot_positional_types_and_spread_values")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuDestructuring, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function two(): (number, string)
            return 1, "x"
        end
        local pair: .(number, string) = .(1, "x")
        local row: .(string, number, boolean, string, number, boolean) = .("a", 1, true, "b", 2, false)
        local big: .(string, number, boolean, string, number, boolean, number) = .("a", 1, true, "b", 2, false, 3)
        local spread: .(boolean, number, string) = .(true, two())
        local empty: .() = bundle.pack()
        local wrong: .(string, string) = pair
        return pair, row, big, spread, empty, wrong
    )");

    // only `wrong` is: the pair's first position is a number
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 10);
}

LUAU_FASTFLAG(DebugLuwuMatchExpressions)
LUAU_FASTFLAG(LuwuDoExpr)
LUAU_FASTFLAG(LuwuIfLocal)

// Luwu bundles: a position past a bundle's last value is an error, and `is bundle` narrows to a bundle
TEST_CASE_FIXTURE(BuiltinsFixture, "bundle_positions_and_tags")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
    };

    CheckResult result = check(R"(
        --!strict
        const pair = .(1, "x")
        const third = pair.3
        local function f(x: .(number, string) | string)
            if x is bundle then
                local b: .(number, string) = x
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    const PositionalDestructuring* error = get<PositionalDestructuring>(result.errors[0]);
    REQUIRE(error);
    REQUIRE(error->bundleSize);
    CHECK_EQ(*error->bundleSize, 2);
    CHECK_EQ(result.errors[0].location.begin.line, 3);
}

// The elements' annotations are the `.(...)` value's expected type, so a literal element keeps its singleton type
TEST_CASE_FIXTURE(BuiltinsFixture, "annotated_positional_pattern_checks_dot_positional_elements")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuDestructuring, true},
    };

    CheckResult result = check(R"(
        --!strict
        type Format = "TarGz" | "Zip"
        local is_unix = math.random() > 0.5
        const .(format: Format, extension: string) = if is_unix then .("TarGz", "tar.gz") else .("Zip", "zip")
        const .(level: Format, count: number, ok: boolean) = .("Zip", 1, true)
        const .(wrong: Format, other: string) = .("Rar", "rar")
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 6);
    CHECK_EQ(toString(requireType("format")), "\"TarGz\" | \"Zip\"");
    CHECK_EQ(toString(requireType("extension")), "string");
    CHECK_EQ(toString(requireType("level")), "\"TarGz\" | \"Zip\"");
}

// An element without an annotation expects nothing, and the expected types reach a `.(...)` given by a `do` expression
// and the `match` inside it
TEST_CASE_FIXTURE(BuiltinsFixture, "positional_pattern_annotations_reach_bundles_in_do_and_match")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuIfLocal, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function arg(): string? return nil end
        const .(mode: "Patch" | "Unpatch", path) = do
            const first = arg()
            give .(
                match first
                    case is "p" | "patch" then "Patch"
                    case is "u" | "unpatch" then "Unpatch"
                    case other then error(`expected patch or unpatch, got {other}`),
                "file.txt"
            )
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("mode")), "\"Patch\" | \"Unpatch\"");
    CHECK_EQ(toString(requireType("path")), "string");
}

// A bundle literal's expected positions reach the values a `do` expression in it gives and a `match`'s arms in it
TEST_CASE_FIXTURE(BuiltinsFixture, "bundle_positions_push_into_do_and_match")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuDestructuring, true},
        {FFlag::DebugLuwuMatchExpressions, true},
        {FFlag::LuwuDoExpr, true},
        {FFlag::LuwuIfLocal, true},
    };

    CheckResult result = check(R"(
        --!strict
        local x = math.random(1, 3)
        const given: .("A" | "B", string) = .(do give "A", "x")
        const matched: .("A" | "B", string) = .(match x
            case is 1 then "A"
            else "B", "x")
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_dot_positional_values")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuDestructuring, true},
    };
    const char* before = "local a, b = 1, \"x\"\n";
    const char* after = "\nlocal unrelated = 1\nprint(unrelated + 1)\n";

    checkTypewriting(*this, before, "local t = .(a, b)", after);
    checkTypewriting(*this, before, "const .(x, y) = .(a + 1, b)", after);
    checkTypewriting(*this, before, "const .(x: number, y: \"x\" | \"y\") = .(a, \"y\")", after);
    checkTypewriting(*this, before, "local p: .(number, string) = .(a, b)", after);
    checkTypewriting(*this, before, "type Row = .(number, string, boolean)", after);
    checkTypewriting(*this, before, "local s = .(table.unpack({ a }))", after);
}

// Luwu bundles: the flags every `.(...)` bundle test needs
#define BUNDLE_SYNTAX_FLAGS \
    {FFlag::LuwuClasses, true}, {FFlag::LuwuGenericNominals, true}, {FFlag::DebugLuwuBundles, true}, {FFlag::LuwuNonePrimitive, true}, \
        {FFlag::LuwuDeclareStatements, true}, {FFlag::LuwuDestructuring, true}

// Luwu bundles: testing a position narrows a union of bundles to the ones it can be, and the position itself
TEST_CASE_FIXTURE(BuiltinsFixture, "bundle_position_tests_narrow_unions_of_bundles")
{
    ScopedFastFlag sffs[] = {BUNDLE_SYNTAX_FLAGS};

    CheckResult result = check(R"(
        --!strict
        type Outcome = .(true, number) | .(false, string)
        local function outcome(): Outcome
            return .(true, 1)
        end
        local o = outcome()
        if o.1 then
            local n: number = o.2
        else
            local s: string = o.2
        end
        if not o.1 then
            local s: string = o.2
        end

        type Status = "ok" | "err"
        local function status(): (Status, number)
            return "ok", 1
        end
        local r = .(status())
        if r.1 == "ok" then
            local ok: "ok" = r.1
            local narrowed: .("ok", number) = r
        end
        local label: "bad" | "good" = if r.1 == "err" then "bad" else "good"
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu bundles: a class's position reads one of its fields, so writing a field forgets what tests of its positions found
TEST_CASE_FIXTURE(BuiltinsFixture, "position_tests_on_objects_end_at_a_field_write")
{
    ScopedFastFlag sffs[] = {BUNDLE_SYNTAX_FLAGS};

    CheckResult result = check(R"(
        --!strict
        class Cat(public name: string?)
        end
        local function rename(c: Cat)
            if c.1 then
                local before: string = c.1
                c.name = nil
                local after: string = c.1
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 8);
}

// Luwu bundles: a pack in a bundle type is the rest of its positions, which generics solve from the bundles passed in
TEST_CASE_FIXTURE(BuiltinsFixture, "bundle_types_take_type_packs")
{
    ScopedFastFlag sffs[] = {BUNDLE_SYNTAX_FLAGS};

    CheckResult result = check(R"(
        --!strict
        local function wrap<T...>(...: T...): .(T...)
            return .(...)
        end
        local wrapped = wrap(1, "x", true)

        local function head<H, T...>(b: .(H, T...)): H
            return b.1
        end
        local first = head(.(1, "a", true))
        local only = head(.("a"))

        local function rest<T...>(b: .(number, T...)): .(T...)
            return b:sub(2)
        end
        local tail = rest(.(1, "a", true))

        local function swap<A, B>(b: .(A, B)): .(B, A)
            return .(b.2, b.1)
        end
        local swapped = swap(.(1, "a"))

        local function size(b: .(...unknown)): number
            return #b
        end
        local sizes = size(.(1, 2)) + size(.()) + size(.(1, 2, 3, 4, 5, 6, 7, 8))
        local anything: .(...unknown) = .(1, "a")
        local position = anything.1
        local resized = anything :: .(number)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("wrapped")), ".(number, string, boolean)");
    CHECK_EQ(toString(requireType("first")), "number");
    CHECK_EQ(toString(requireType("only")), "string");
    CHECK_EQ(toString(requireType("tail")), ".(string, boolean)");
    CHECK_EQ(toString(requireType("swapped")), ".(string, number)");
    CHECK_EQ(toString(requireType("position")), "unknown");
}

// Luwu bundles: `.(R...)` captures what a function returns, which positions, destructuring and `bundle.unpack` give back
TEST_CASE_FIXTURE(BuiltinsFixture, "bundles_capture_generic_returns")
{
    ScopedFastFlag sffs[] = {BUNDLE_SYNTAX_FLAGS};

    CheckResult result = check(R"(
        --!strict
        local function capture<A..., R...>(f: (A...) -> R..., ...: A...): .(R...)
            return .(f(...))
        end
        local function divmod(a: number, b: number): (number, string)
            return a // b, tostring(a % b)
        end
        local captured = capture(divmod, 7, 2)
        const .(quotient, remainder) = captured
        local first: number = captured.1

        local function replay<R...>(b: .(R...)): R...
            return bundle.unpack(b)
        end
        local again, rest = replay(captured)

        local function enumerate<T>(list: { T }): { .(number, T) }
            local out = {}
            for i, v in list do
                table.insert(out, .(i, v))
            end
            return out
        end
        for _, .(i, name) in enumerate({ "a", "b" }) do
            local index: number = i
            local text: string = name
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("captured")), ".(number, string)");
    CHECK_EQ(toString(requireType("remainder")), "string");
    CHECK_EQ(toString(requireType("rest")), "string");
}

// Luwu bundles: an inferred bundle type is written back the way `.(A, B)` writes it
TEST_CASE_FIXTURE(BuiltinsFixture, "bundle_types_annotate_as_dot_positional")
{
    ScopedFastFlag sffs[] = {BUNDLE_SYNTAX_FLAGS};

    std::string decorated = decorateWithTypes(R"(
        local pair = .(1, "x")
        local big = .(1, 2, 3, 4, 5, 6, 7)
    )");

    CHECK(decorated.find("local pair:.(number,string)=") != std::string::npos);
    CHECK(decorated.find("local big:.(number,number,number,number,number,number,number)=") != std::string::npos);
}

// Luwu bundles: `#` and positions work on a generic narrowed to a bundle, on unions of bundles and on intersections
TEST_CASE_FIXTURE(BuiltinsFixture, "bundles_mixed_with_generics_unions_and_intersections")
{
    ScopedFastFlag sffs[] = {BUNDLE_SYNTAX_FLAGS};

    CheckResult result = check(R"(
        --!strict
        local function size<T>(x: T): number
            if typeof(x) == "bundle" then
                return #x
            end
            return 0
        end
        local function either<T>(x: T | .(number, string)): number
            if typeof(x) == "bundle" then
                return #x
            end
            return 0
        end
        local function sizes(x: .(number) | .(number, string)): number
            return #x
        end
        local function both(x: .(number, string) & .(number, "a"))
            local n: number = x.1
            local a: "a" = x.2
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu bundles: a pack is the rest of a bundle type, so a type after one is one error at the pack
TEST_CASE_FIXTURE(BuiltinsFixture, "bundle_type_packs_go_last")
{
    ScopedFastFlag sffs[] = {BUNDLE_SYNTAX_FLAGS};

    CheckResult result = check(R"(
        --!strict
        type Backwards<T...> = .(T..., number)
        local unknown: .(Nope, number) = .(1, 2)
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<SyntaxError>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 2);
    CHECK(get<UnknownSymbol>(result.errors[1]));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_bundle_types_and_position_tests")
{
    ScopedFastFlag sffs[] = {BUNDLE_SYNTAX_FLAGS};
    const char* before = "type Outcome = .(true, number) | .(false, string)\nlocal o: Outcome = .(true, 1)\n";
    const char* after = "\nlocal unrelated = 1\nprint(unrelated + 1)\n";

    checkTypewriting(*this, before, "type Rest<T...> = .(number, T...)", after);
    checkTypewriting(*this, before, "type Any = .(...unknown)", after);
    checkTypewriting(*this, before, "local function head<H, T...>(b: .(H, T...)): H\nreturn b.1\nend", after);
    checkTypewriting(*this, before, "if o.1 then\nlocal n: number = o.2\nend", after);
    checkTypewriting(*this, before, "local size = #o", after);
    checkTypewriting(*this, before, "local first = o:sub(1, 1)", after);
}

// Luwu try expressions: `try expr` is a Result of expr's type, with an unknown error
TEST_CASE_FIXTURE(BuiltinsFixture, "try_expression_is_a_result")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function read(path: string): string
            return path
        end
        local text = try read("x")
        local sum = try 1 + 2
        local typed: Result<string, unknown> = try read("y")
        local wrong: number = try 1
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 8);
    CHECK_EQ(toString(requireType("text")), toString(requireType("typed")));
    CHECK_EQ(toString(requireType("sum")), "Result<number, unknown>");
}

// Luwu try expressions: `try` gives a Result, which isn't declared without `none`
// Luwu builtin classes: `typeof` names options and results "some", "ok" and "err", and comparing with those narrows
TEST_CASE_FIXTURE(BuiltinsFixture, "typeof_of_options_and_results")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function isok(r: Result<number, string>): boolean
            return typeof(r) == "ok"
        end
        local function narrowed(r: unknown)
            if typeof(r) == "err" then
                local wrong: string = r
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    REQUIRE(get<TypeMismatch>(result.errors[0]));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "try_needs_the_result_types")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuNonePrimitive, false},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    CheckResult result = check(R"(
        local r = try tostring(1)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location, Location{{1, 18}, {1, 21}});
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_try_expressions")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };
    const char* before = "local function read(path: string): string\n    return path\nend\n";
    const char* after = "\nlocal unrelated = 1\nprint(unrelated + 1)\n";

    checkTypewriting(*this, before, "local text = try read(\"x\")", after);
    checkTypewriting(*this, before, "local sum = try #\"ab\" + 1", after);
}

// Luwu try expressions: the error of `try f()` is f's hints and weakunknown, printed `unknown`
// Luwu try expressions: a `! E` hint is the function's whole hint, and `error(v)` in its body is checked against it, a
// near miss as a typo. Without one, the body's errors are inferred, `error("a")` and `error("b")` as one `string`.
TEST_CASE_FIXTURE(BuiltinsFixture, "error_calls_are_checked_against_the_annotated_hint")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuHelpfulSubtypingErrors, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function count(n: number): true ! "NaN" | "negative"
            if n ~= n then
                error("NaN")
            end
            if n < 0 then
                error("negativ")
            end
            if n > 100 then
                error(5)
            end
            return true
        end
        local function plain(n: number)
            if n < 0 then
                error("a")
            end
            if n > 1 then
                error("b")
            end
            return n
        end
        local function message(n: number): string
            return `bad count {n}`
        end
        local function wrapped(n: number)
            if n < 0 then
                error(message(n))
            end
            return n
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    const Typo* typo = get<Typo>(result.errors[0]);
    REQUIRE(typo);
    CHECK_EQ(typo->written, "\"negativ\"");
    CHECK_EQ(typo->meant, "\"negative\"");
    CHECK_EQ(result.errors[0].location.begin, Position(7, 22));
    CHECK_EQ(result.errors[1].location.begin, Position(10, 22));
    CHECK_EQ(toString(requireType("count")), "(number) -> true ! \"NaN\" | \"negative\"");
    CHECK_EQ(toString(requireType("plain")), "(number) -> number ! string");
    // a call's first value, not `nil`
    CHECK_EQ(toString(requireType("wrapped")), "(number) -> number ! string");
}

// Luwu try expressions: a `typeof(...)` in an error hint is resolved like one in the return type
TEST_CASE_FIXTURE(BuiltinsFixture, "error_hints_may_name_the_type_of_a_value")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::DebugLuwuTryExpressions, true},
    };

    CheckResult result = check(R"(
        local reason = "NaN"
        local function count(n: number): number ! typeof(reason)
            return n
        end
        local unknown = function(): number ! typeof(missing)
            return 1
        end
        type Hinted = () -> number ! typeof(reason)
        type Alias = number ! typeof(reason)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<UnknownSymbol>(result.errors[0]));
    CHECK_EQ(toString(requireType("count")), "(number) -> number ! string");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "try_types_its_error_from_the_callees_hint")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    CheckResult result = check(R"(
        --!strict
        type NotFound = { kind: "NotFound" }
        local function read(path: string): string ! NotFound
            return path
        end
        local function meow(): ! string
            error("unreachable")
        end
        local function parse(s: string)
            if s == "" then
                error({ line = 1 })
            end
            assert(#s < 10)
            if s == "x" then
                error("meow" :: "meow")
            end
            return s
        end
        local r = try read("x")
        local m = try meow()
        local p = try parse("x")
        local s = try 1 + 1
        local function wrap(): string
            return "x"
        end
        local w = try wrap()
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("read")), "(string) -> string ! NotFound");
    CHECK_EQ(toString(requireType("wrap")), "() -> string");

    std::string meow = toString(requireType("meow"));
    CHECK_MESSAGE(meow.find("! string") != std::string::npos, meow);

    // `error(v)` raises v's type as a local would hold it. A failed `assert` is a bug, and a hint has only failures.
    std::string parse = toString(requireType("parse"));
    CHECK_MESSAGE(parse.find("{ line: number }") != std::string::npos, parse);
    CHECK_MESSAGE(parse.find("\"meow\"") != std::string::npos, parse);
    CHECK_MESSAGE(parse.find("| string") == std::string::npos, parse);

    CHECK_EQ(toString(requireType("r")), "Result<string, NotFound | unknown>");
    CHECK_EQ(toString(requireType("s")), "Result<number, unknown>");
    CHECK_EQ(toString(requireType("w")), "Result<string, unknown>");
}

// Luwu try expressions: an inferred hint has the failures that a body raises with `error`, and none of its bugs or interrupts
TEST_CASE_FIXTURE(BuiltinsFixture, "inferred_error_hints_have_only_failures")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function text()
            error("no")
        end
        local function asserted(x: number)
            assert(x > 1)
        end
        local function missing()
            error(Error.NotFound("a"))
        end
        local function misused()
            error(Error.InvalidState("closed"))
        end
        local function marked()
            error(Error.NotFound("a"):message("b"):defect())
        end
        local function expected()
            error(Error.InvalidState("closed"):failure())
        end
        local function stopped()
            error(Error.Interrupt())
        end
        local function cancelled()
            error(Error.NotFound("a"):interrupt())
        end
        local function hinted(): number ! "a"
            error(Error.InvalidState("closed"))
        end
        local function stops(): number ! "a"
            error(Error.Interrupt("closing"))
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    auto hintOf = [&](const char* name)
    {
        std::string type = toString(requireType(name));
        size_t hint = type.find(" ! ");
        return hint == std::string::npos ? std::string() : type.substr(hint + 3);
    };
    CHECK_EQ(hintOf("text"), "string");
    CHECK_EQ(hintOf("asserted"), "");
    CHECK(hintOf("missing").find("NotFound") != std::string::npos);
    CHECK_EQ(hintOf("misused"), "");
    CHECK_EQ(hintOf("marked"), "");
    CHECK_EQ(hintOf("stopped"), "");
    CHECK_EQ(hintOf("cancelled"), "");
    CHECK(hintOf("expected").find("InvalidState") != std::string::npos);
}

// Luwu try expressions: calling an object runs its `__call`, so `try` gets that method's hint
TEST_CASE_FIXTURE(BuiltinsFixture, "try_types_a_callable_objects_error_from_its_call_hint")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    CheckResult result = check(R"(
        --!strict
        class Parser
            function __call(self, text: string): number ! "Malformed"
                return #text
            end
        end
        local parse = Parser()
        local r = try parse("x")
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    std::string r = toString(requireType("r"));
    CHECK_MESSAGE(r.find("\"Malformed\"") != std::string::npos, r);
}

// Luwu try expressions: a hint that ends in `never`, as written, is closed: `try` gets exactly the errors it names
TEST_CASE_FIXTURE(BuiltinsFixture, "closed_error_hints_have_no_unknown_part")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    CheckResult result = check(R"(
        --!strict
        type NotFound = { kind: "NotFound" }
        type PermissionDenied = { kind: "PermissionDenied" }
        type IoErr = NotFound | never
        local function pure(x: number): number ! never
            return x
        end
        local function read(path: string): string ! NotFound | PermissionDenied | never
            return path
        end
        local function aliased(path: string): string ! IoErr
            return path
        end
        local function closedalias(path: string): string ! IoErr | never
            return path
        end
        declare function exit(code: number): never ! never
        local p = try pure(1)
        local r = try read("x")
        local a = try aliased("x")
        local c = try closedalias("x")
        local e = try exit(0)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("p")), "Result<number, never>");
    CHECK_EQ(toString(requireType("r")), "Result<string, NotFound | PermissionDenied>");
    // an alias holding `never` doesn't close the hint that names it
    std::string aliased = toString(requireType("a"));
    CHECK_MESSAGE(aliased.find("unknown") != std::string::npos, aliased);
    std::string closedalias = toString(requireType("c"));
    CHECK_MESSAGE(closedalias.find("unknown") == std::string::npos, closedalias);
    std::string exited = toString(requireType("e"));
    CHECK_MESSAGE(exited.find("never>") != std::string::npos, exited);
}

// Luwu try expressions: `raises<F>` and `types.raises(f)` give what `try f()` would hold as its error
TEST_CASE_FIXTURE(BuiltinsFixture, "raises_gives_a_functions_error_hints")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    CheckResult result = check(R"(
        --!strict
        type NotFound = { kind: "NotFound" }
        type Reader = (string) -> string ! NotFound
        type Plain = (string) -> string
        type function errorsof(fn)
            return types.raises(fn)
        end
        local a: raises<Reader> = { kind = "NotFound" }
        local b: raises<Plain> = 1
        local c: errorsof<Reader> = { kind = "NotFound" }
        local d: errorsof<Plain> = "x"
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("a")), "NotFound | unknown");
    CHECK_EQ(toString(requireType("b")), "unknown");
    std::string c = toString(requireType("c"));
    CHECK_MESSAGE(c.find("NotFound") != std::string::npos, c);
    CHECK_MESSAGE(c.find("unknown") != std::string::npos, c);
    CHECK_EQ(toString(requireType("d")), "unknown");
}

// Luwu try expressions: `X | unknown` keeps X's members. The unknown part is weakunknown, which accepts anything but
// doesn't absorb X.
TEST_CASE_FIXTURE(BuiltinsFixture, "weakunknown_keeps_the_rest_of_its_union")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    CheckResult result = check(R"(
        --!strict
        type NotFound = { kind: "NotFound", path: string }
        local function handle(e: NotFound | unknown)
            local kind = e.kind
            local path: string = e.path
            return kind
        end
        local anything: NotFound | unknown = 1
        local plain: unknown = 1
        local optional: unknown? = 1
        local k = handle(2)
        local function pick(c: boolean, e: NotFound | unknown)
            return if c then e else 1
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("handle")), "(NotFound | unknown) -> \"NotFound\"");
    CHECK_EQ(toString(requireType("k")), "\"NotFound\"");
    CHECK_EQ(toString(requireType("plain")), "unknown");

    // a join keeps NotFound
    std::string pick = toString(requireType("pick"));
    CHECK_MESSAGE(pick.find("-> NotFound | ") != std::string::npos, pick);
}

// Luwu try expressions: weakunknown is found inside a nested union. `protect` returns `(Failure | weakunknown) | Failure`,
// and joining it must finish instead of recursing until the simplifier's limit raises an internal compiler error.
TEST_CASE_FIXTURE(BuiltinsFixture, "weakunknown_in_a_nested_union_simplifies")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    CheckResult result = check(R"(
        --!strict
        type Failure = { message: string }
        local function protect<T>(f: () -> T): T | Failure
            return f()
        end
        local function g(): Failure | unknown
            return nil
        end
        local r = protect(g)
        local s = tostring(r)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("s")), "string");
}

// Luwu try expressions: a function whose return type is exactly an alias with a hint raises the hint, expanded with the
// alias's arguments and defaults
TEST_CASE_FIXTURE(BuiltinsFixture, "type_aliases_with_error_hints_are_return_types")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    CheckResult result = check(R"(
        --!strict
        type NotFound = { kind: "NotFound" }
        type Lookup = string ! NotFound
        type Result<T, E = string> = T ! E
        type Checked<T> = T ! { bad: T }
        local function read(path: string): Lookup
            return path
        end
        local function parse(s: string): Result<number>
            return #s
        end
        local function load(s: string): (Result<boolean, NotFound>)
            return s == ""
        end
        local function check(n: number): Checked<number>
            return n
        end
        local function both(s: string): Lookup ! number
            return s
        end
        type Reader = (string) -> Result<string, NotFound>
        local reader: Reader = read
        declare function open(path: string): Result<number, NotFound>
        local r = try read("x")
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("read")), "(string) -> string ! NotFound");
    CHECK_EQ(toString(requireType("parse")), "(string) -> number ! string");
    CHECK_EQ(toString(requireType("load")), "(string) -> boolean ! NotFound");
    CHECK_EQ(toString(requireType("check")), "(number) -> number ! { bad: number }");
    CHECK_EQ(toString(requireType("both")), "(string) -> string ! NotFound | number");
    CHECK_EQ(toString(requireType("reader")), "(string) -> string ! NotFound");
    CHECK_EQ(toString(requireType("open")), "(string) -> number ! NotFound");
    CHECK_EQ(toString(requireType("r")), "Result<string, NotFound | unknown>");
}

// Luwu try expressions: the hint would be lost anywhere but a function's whole return type, so any other use is an error
TEST_CASE_FIXTURE(BuiltinsFixture, "type_aliases_with_error_hints_are_only_return_types")
{
    ScopedFastFlag sff{FFlag::DebugLuwuTryExpressions, true};

    CheckResult result = check(R"(
        --!strict
        type Lookup = string ! number
        type Result<T, E = string> = T ! E
        local v: Lookup = "x"
        type Holder = { value: Lookup }
        local f: () -> (Lookup, number)
        local list: { Result<string> }
        type Alias = Lookup
        local function take(x: Lookup) end
        local function returns(): Result<string>?
            return nil
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(7, result);
    for (size_t i = 0; i < result.errors.size(); ++i)
    {
        INFO(i);
        CHECK(get<GenericError>(result.errors[i]));
        CHECK_EQ(result.errors[i].location.begin.line, i + 4);
    }
}

// Luwu try expressions: a generic in a function parameter's hint is inferred from the argument's hint, so a pcall-like
// function can say what its failure value holds. An argument without a hint can raise anything.
TEST_CASE_FIXTURE(BuiltinsFixture, "a_generic_error_hint_is_inferred_from_the_arguments_hint")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuauHigherOrderGenericInference, true},
    };

    CheckResult result = check(R"(
        --!strict
        type BadCat = { kind: "BadCat" }
        local function protect<R, E, A...>(f: (A...) -> R ! E, ...: A...): (boolean, R | E | unknown)
            return true, f(...)
        end
        local function rethrow<R, E, A...>(f: (A...) -> R ! E, ...: A...): R | E
            return f(...)
        end
        local function meow(name: string): string ! BadCat
            return name
        end
        local function purr<T>(name: T): T ! BadCat
            return name
        end
        local function plain(n: number): number
            return n
        end
        local cat_name = "Taz"
        local succ, response = protect(meow, cat_name)
        local ok, plain_response = protect(plain, 1)
        local purred = rethrow(purr, cat_name)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    std::string response = toString(requireType("response"));
    CHECK_MESSAGE(response.find("string") != std::string::npos, response);
    CHECK_MESSAGE(response.find("BadCat") != std::string::npos, response);
    CHECK_MESSAGE(response.find("unknown") != std::string::npos, response);
    std::string plainResponse = toString(requireType("plain_response"));
    CHECK_MESSAGE(plainResponse.find("number") != std::string::npos, plainResponse);
    CHECK_MESSAGE(plainResponse.find("BadCat") == std::string::npos, plainResponse);

    // a generic function's hint too
    CHECK_EQ(toString(requireType("purred")), "BadCat | string");
}

TEST_CASE_FIXTURE(BuiltinsFixture, "typing_error_hints")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };
    const char* before = "type NotFound = { kind: \"NotFound\" }\n";
    const char* after = "\nlocal unrelated = 1\nprint(unrelated + 1)\n";

    checkTypewriting(*this, before, "local function read(path: string): string ! NotFound | string\n    return path\nend", after);
    checkTypewriting(*this, before, "local function meow(): ! NotFound\n    return 1\nend", after);
    checkTypewriting(*this, before, "local function apply(read: (string) -> string ! NotFound)\n    return read(\"x\")\nend", after);
    checkTypewriting(*this, "type NotFound = { kind: \"NotFound\" }\ntype Lookup = string", " ! NotFound", after);
    const char* withLookup = "type NotFound = { kind: \"NotFound\" }\ntype Lookup = string ! NotFound\n";
    checkTypewriting(*this, withLookup, "local function read(path: string): Lookup\n    return path\nend", after);

    // an `error` in a function with a hint is checked against it while its value is typed
    const char* hinted = "local function count(n: number): true ! \"NaN\" | \"negative\"\n    if n < 0 then\n";
    checkTypewriting(*this, hinted, "        error(\"negative\")", "\n    end\n    return true\nend\nlocal unrelated = count(1)\nprint(unrelated)\n");
}

// Luwu try expressions: an `Err` can say where its error was raised, with optional fields after the error
// Luwu try expressions: a value that fits an expected `Ok<T>`'s or `Err<E>`'s value says to wrap it
TEST_CASE_FIXTURE(BuiltinsFixture, "result_mismatch_says_to_wrap_the_value")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
        {FFlag::LuwuHelpfulSubtypingErrors, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function value(): Ok<number?> | Err<string>
            return nil
        end
        local function problem(): Ok<number> | Err<string>
            return "bad"
        end
        local function either(): Ok<string> | Err<string>
            return "x"
        end
        local function neither(): Ok<number> | Err<string>
            return true
        end
        local function already(): Ok<number> | Err<string>
            return Ok("x")
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(5, result);
    auto has = [&](size_t i, const std::string& text)
    {
        return toString(result.errors[i]).find(text) != std::string::npos;
    };
    CHECK(has(0, "Wrap this in 'Ok(...)' to make it fit 'Ok<number?>'"));
    CHECK(has(1, "Wrap this in 'Err(...)' to make it fit 'Err<string>'"));
    CHECK(has(2, "Wrap this in 'Ok(...)' or 'Err(...)'"));
    // nothing to wrap: `true` fits neither, and an `Ok` is never wrapped again
    CHECK(!has(3, "Wrap this"));
    CHECK(!has(4, "Wrap this"));

    using Wraps = std::vector<std::pair<std::string, std::string>>;
    auto wraps = [&](size_t i)
    {
        const TypeMismatch* mismatch = get<TypeMismatch>(result.errors[i]);
        return mismatch && mismatch->explained ? mismatch->explained->wraps : Wraps{};
    };
    CHECK(wraps(0) == Wraps{{"Ok(", ")"}});
    CHECK(wraps(1) == Wraps{{"Err(", ")"}});
    CHECK(wraps(2) == Wraps{{"Ok(", ")"}, {"Err(", ")"}});
    CHECK(wraps(3).empty());
    CHECK(wraps(4).empty());
}

TEST_CASE_FIXTURE(BuiltinsFixture, "err_has_optional_position_fields")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local bare = Err("boom")
        local placed = Err("boom", "main.luau", 12, "trace")
        local module = placed.module
        local line = placed.line
        local traceback = placed.traceback
        local wrong = Err("boom", 12)
    )");

    // the module has to be a string
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 7);
    CHECK_EQ(toString(requireType("module")), "string?");
    CHECK_EQ(toString(requireType("line")), "number?");
    CHECK_EQ(toString(requireType("traceback")), "string?");
}

// Luwu try expressions: `none` has only the methods the result library gives it, so any other key is missing
TEST_CASE_FIXTURE(BuiltinsFixture, "indexing_none_by_an_unknown_key_is_an_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local empty = none:get()
        local a = none.foo
        local b = none["bar"]
        local function f(x: number | none)
            return x.baz
        end
        none.get = none.get
        local function g(s: string | none)
            return s.len
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(5, result);
    CHECK_EQ(result.errors[0].location.begin.line, 3);
    CHECK_EQ(result.errors[1].location.begin.line, 4);
    CHECK_EQ(result.errors[2].location.begin.line, 6);
    CHECK_EQ(result.errors[3].location.begin.line, 8);
    CHECK(get<PropertyAccessViolation>(result.errors[3]));
    // only `none` lacks `len`
    CHECK_EQ(toString(result.errors[4]), "this 'string' value may be 'None', use an if condition to check");
    CHECK_EQ(toString(requireType("empty")), "None");
}

// Luwu: without the result library `none` has no methods at all
TEST_CASE_FIXTURE(BuiltinsFixture, "none_has_no_keys_without_the_result_library")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuwuTryExpressions, false},
        {FFlag::LuwuNonePrimitive, true},
    };

    CheckResult result = check(R"(
        --!strict
        local a = none.foo
        local b = none:get()
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 2);
    CHECK_EQ(result.errors[1].location.begin.line, 3);
}

// Luwu bundles: `bundle.pack`, `unpack`, `concat`, `sub` and `with` keep each position's own type. A literal position
// picks out one; any other position of `with` could be any of them.
TEST_CASE_FIXTURE(BuiltinsFixture, "bundle_functions_keep_each_position_type")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    // an `unknown` would fail to assign to any of these annotations
    CheckResult result = check(R"(
        --!strict
        local function f(n: number, s: string, flag: boolean, i: number)
            local b: bundle.Bundle3<number, string, boolean> = bundle.pack(n, s, flag)
            local x: number, y: string, z: boolean = bundle.unpack(b)
            local middle: string = bundle.unpack(b, 2, 2)
            local tail: bundle.Bundle2<string, boolean> = b:sub(2, 3)
            local replaced: bundle.Bundle3<string, string, boolean> = b:with(1, "text")
            local anywhere: bundle.Bundle3<number | boolean, string | boolean, boolean> = b:with(i, true)
            local joined: bundle.Bundle5<number, string, boolean, number, string> = bundle.concat(b, bundle.pack(1, "x"))
            local last: number = bundle.unpack(bundle.pack(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, "12"), 11, 11)
            local empty: bundle.Bundle0 = bundle.pack()
            local wrong: bundle.Bundle2<number, string> = b:sub(2, 3)
            local tailFunction: bundle.Bundle2<string, boolean> = bundle.sub(b, 2, 3)
            local replacedFunction: bundle.Bundle3<string, string, boolean> = bundle.with(b, 1, "text")
            return x, y, z, middle, tail, replaced, anywhere, joined, last, empty, wrong, tailFunction, replacedFunction
        end
    )");

    // only `wrong` is: its positions are a string and a boolean
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 12);
}

// Luwu bundles: past six values a bundle is a `BigBundle`, whose type pack holds each position's type
TEST_CASE_FIXTURE(BuiltinsFixture, "big_bundles_keep_each_position_type")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local seven = bundle.pack(1, "two", 3, 4, 5, 6, true)
        local named: bundle.BigBundle<number, string, number, number, number, number, boolean> = seven
        local last: boolean = bundle.unpack(seven, 7, 7)
        local short = seven:sub(2, 3)
        local joined = bundle.concat(bundle.pack(1, 2, 3), bundle.pack("a", "b", "c", "d"))
        local wrong: bundle.BigBundle<number, number, number, number, number, number, boolean> = seven
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 7);
    CHECK_EQ(toString(requireType("seven")), ".(number, string, number, number, number, number, boolean)");
    CHECK_EQ(toString(requireType("short")), ".(string, number)");
    CHECK_EQ(toString(requireType("joined")), ".(number, number, number, string, string, string, string)");
}

// Luwu bundles: a bundle's type is its positions, so a `BigBundle` and a fixed size's class with the same positions are
// the same type
TEST_CASE_FIXTURE(BuiltinsFixture, "bundles_of_two_classes_compare_by_position")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local big: bundle.BigBundle<number, string> = bundle.pack(1, "a")
        local small: bundle.Bundle2<number, string> = big
        local literal: bundle.BigBundle<"a", number> = bundle.pack("a", 1)
        local widened: bundle.Bundle2<string, number> = literal
        local wrong: bundle.Bundle2<string, string> = big
        local shorter: bundle.Bundle1<number> = big
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 6);
    CHECK_EQ(result.errors[1].location.begin.line, 7);
}

// Luwu bundles: `typeof(x) == "bundle"` narrows a value nothing is known about to `.(...unknown)`, which every bundle is
TEST_CASE_FIXTURE(BuiltinsFixture, "typeof_narrows_unknown_to_any_bundle")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function size(b: unknown): number
            if typeof(b) == "bundle" then
                for _, value in b do
                    local _: unknown = value
                end
                return #b
            end
            return 0
        end
        local function narrowed(b: unknown, sized: bundle.Bundle2<number, string> | string)
            if typeof(b) == "bundle" then
                local wrong: string = b
            end
            if typeof(sized) == "bundle" then
                local kept: bundle.Bundle2<number, string> = sized
            end
        end
        local anything: bundle.BigBundle<...unknown> = bundle.pack(1, "a")
        local none: bundle.BigBundle<...unknown> = bundle.pack()
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    const TypeMismatch* mismatch = get<TypeMismatch>(result.errors[0]);
    REQUIRE(mismatch);
    CHECK_EQ(toString(mismatch->givenType), ".(...unknown)");
}

// Luwu builtin classes: a userdata may report a builtin class's `typeof` name. When the definitions declare an extern type
// by that name, `typeof` alone narrows to either, and `type(b) == "object"` picks the bundle.
TEST_CASE_FIXTURE(BuiltinsFixture, "typeof_shared_with_an_extern_type_narrows_to_both")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    loadDefinition(R"(
        declare extern type bundle with
            handle: number
        end
    )");

    CheckResult result = check(R"(
        --!strict
        local function size(b: unknown): number
            if typeof(b) == "bundle" then
                return #b
            end
            if type(b) == "object" and typeof(b) == "bundle" then
                return #b
            end
            return 0
        end
    )");

    // Only the first `#b`, which may be the extern type: `len<.(...unknown) | bundle>` is uninhabited, and the extern
    // type isn't a table. The `#b` after `type(b) == "object"` has no errors.
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<UninhabitedTypeFunction>(result.errors[0]));
    CHECK(get<NotATable>(result.errors[1]));
    CHECK_EQ(result.errors[0].location.begin.line, 4);
    CHECK_EQ(result.errors[1].location.begin.line, 4);
}

// Luwu bundles: `typeof` of a bundle gives "bundle", so comparing it with "bundle" isn't the always-false comparison
// `typeof` of another object would be
TEST_CASE_FIXTURE(BuiltinsFixture, "typeof_of_a_bundle_is_bundle")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function isbundle(b: bundle.Bundle2<number, string>): boolean
            return typeof(b) == "bundle"
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu bundles: the flags every bundle test needs
#define BUNDLE_FLAGS \
    {FFlag::LuwuClasses, true}, {FFlag::LuwuGenericNominals, true}, {FFlag::DebugLuwuBundles, true}, {FFlag::LuwuNonePrimitive, true}, \
        {FFlag::LuwuDeclareStatements, true}

// Luwu bundles: `bundle.pack` of a generic pack is a bundle of that pack, and generics solve it by position
TEST_CASE_FIXTURE(BuiltinsFixture, "bundles_of_generic_packs")
{
    ScopedFastFlag sffs[] = {BUNDLE_FLAGS};

    CheckResult result = check(R"(
        --!strict
        local function wrap<T...>(...: T...): bundle.BigBundle<T...>
            return bundle.pack(...)
        end
        local wrapped = wrap(1, "x", true)

        local function first<H, T...>(b: bundle.BigBundle<H, T...>): H
            return (bundle.unpack(b))
        end
        local head = first(bundle.pack(1, "a", true))

        local function rest<T...>(b: bundle.BigBundle<number, T...>): bundle.BigBundle<T...>
            return b:sub(2)
        end
        local tail = rest(bundle.pack(1, "a", true))

        local function size(b: bundle.BigBundle<...unknown>): number
            return #b
        end
        local sizes = size(bundle.pack(1, 2)) + size(bundle.pack()) + size(bundle.pack(1, 2, 3, 4, 5, 6, 7, 8))
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("wrapped")), ".(number, string, boolean)");
    CHECK_EQ(toString(requireType("head")), "number");
    CHECK_EQ(toString(requireType("tail")), ".(string, boolean)");
}

// Luwu bundles: a bundle with a rest (`.(...string)`) keeps its types through `bundle.concat`, `unpack`, `sub` and
// `with`. Positions after a rest join it, and a range that isn't literal can hold any position.
TEST_CASE_FIXTURE(BuiltinsFixture, "bundles_with_a_rest_keep_their_types")
{
    ScopedFastFlag sffs[] = {BUNDLE_FLAGS};

    CheckResult result = check(R"(
        --!strict
        type Strings = bundle.BigBundle<...string>
        local function of(...: string): Strings
            return bundle.pack(...)
        end
        local function join(a: Strings, ...: string): Strings
            return of(bundle.unpack(bundle.concat(a, bundle.pack(...))))
        end
        local strings = of("a", "b")
        local mixed: bundle.BigBundle<number, ...string> = bundle.pack(1, "a")
        local pair = bundle.pack(1, true)
        local doubled = bundle.concat(strings, strings)
        local before = bundle.concat(pair, strings)
        local after = bundle.concat(mixed, pair)
        local emptied = bundle.concat(strings, bundle.pack())
        local first = bundle.unpack(strings)
        local head, second = bundle.unpack(mixed, 1, 2)
        local fromTwo = strings:sub(2)
        local someStrings = strings:sub(2, 3)
        local fromThree = bundle.sub(mixed, 3)
        local i = math.random(3)
        local anyRange = mixed:sub(i)
        local anyPair = bundle.unpack(pair, i)
        local replaced = mixed:with(1, "x")
        local inRest = mixed:with(3, true)
        local anywhere = mixed:with(i, true)
        local read = mixed[1]
        for _, s in strings do
            local each: string = s
        end
        for _, s: number in strings do
        end
        local wrong: number = strings[1]
        return join
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 31);
    CHECK_EQ(result.errors[1].location.begin.line, 33);
    CHECK_EQ(toString(requireType("doubled")), ".(...string)");
    CHECK_EQ(toString(requireType("before")), ".(number, boolean, ...string)");
    CHECK_EQ(toString(requireType("after")), ".(number, ...boolean | number | string)");
    CHECK_EQ(toString(requireType("emptied")), ".(...string)");
    CHECK_EQ(toString(requireType("first")), "string");
    CHECK_EQ(toString(requireType("head")), "number");
    CHECK_EQ(toString(requireType("second")), "string");
    CHECK_EQ(toString(requireType("fromTwo")), ".(...string)");
    CHECK_EQ(toString(requireType("someStrings")), ".(string, string)");
    CHECK_EQ(toString(requireType("fromThree")), ".(...string)");
    CHECK_EQ(toString(requireType("anyRange")), ".(...number | string)");
    CHECK_EQ(toString(requireType("anyPair")), "boolean | number");
    CHECK_EQ(toString(requireType("replaced")), ".(string, ...string)");
    CHECK_EQ(toString(requireType("inRest")), ".(number, ...boolean | string)");
    CHECK_EQ(toString(requireType("anywhere")), ".(boolean | number, ...boolean | string)");
    CHECK_EQ(toString(requireType("read")), "number | string");
}

// Luwu bundles: a generic pack's positions are unknown, so positions after one join a rest of `unknown`, and a range with
// an end reads them as `unknown`
TEST_CASE_FIXTURE(BuiltinsFixture, "bundles_with_a_generic_rest")
{
    ScopedFastFlag sffs[] = {BUNDLE_FLAGS};

    CheckResult result = check(R"(
        --!strict
        local function f<T...>(g: bundle.BigBundle<number, T...>, ...: T...)
            local after: bundle.BigBundle<number, ...unknown> = bundle.concat(g, bundle.pack(true))
            local before: bundle.BigBundle<boolean, number, T...> = bundle.concat(bundle.pack(true), g)
            local slice: bundle.Bundle2<number, unknown> = g:sub(1, 2)
            local replaced: bundle.BigBundle<string, T...> = g:with(1, "x")
            for _, value in g do
                local each: unknown = value
            end
        end
        return f
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu bundles: `#` works on a generic narrowed to a bundle and on a union of bundles
TEST_CASE_FIXTURE(BuiltinsFixture, "bundles_have_a_length_through_generics_and_unions")
{
    ScopedFastFlag sffs[] = {BUNDLE_FLAGS};

    CheckResult result = check(R"(
        --!strict
        local function size<T>(x: T): number
            if typeof(x) == "bundle" then
                return #x
            end
            return 0
        end
        local function either<T>(x: T | bundle.Bundle2<number, string>): number
            if typeof(x) == "bundle" then
                return #x
            end
            return 0
        end
        local function sizes(x: bundle.Bundle1<number> | bundle.Bundle2<number, string>): number
            return #x
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu bundles: a literal's strings and booleans pick the bundles of an expected union it can be
TEST_CASE_FIXTURE(BuiltinsFixture, "bundle_literals_pick_union_members_by_their_literals")
{
    ScopedFastFlag sffs[] = {BUNDLE_FLAGS};

    CheckResult result = check(R"(
        --!strict
        type Outcome = bundle.Bundle2<true, number> | bundle.Bundle2<false, string>
        local function succeed(): Outcome
            return bundle.pack(true, 1)
        end
        local failed: Outcome = bundle.pack(false, "why")
        local widened = bundle.pack("on", true)
        local wrong: Outcome = bundle.pack(false, 1)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 8);
    CHECK_EQ(toString(requireType("widened")), ".(string, boolean)");
}

// Luwu bundles: a bundle of the wrong size says both sizes and how to fix it, and a wrong position names it
TEST_CASE_FIXTURE(BuiltinsFixture, "bundle_mismatches_say_sizes_and_positions")
{
    ScopedFastFlag sffs[] = {BUNDLE_FLAGS, {FFlag::LuwuHelpfulSubtypingErrors, true}};

    CheckResult result = check(R"(
        --!strict
        local short: bundle.Bundle2<number, string> = bundle.pack(1)
        local long: bundle.Bundle2<number, string> = bundle.pack(1, "a", 3)
        local function takes(p: bundle.Bundle2<number, string>) end
        takes(bundle.pack(1, "a", true))
        local p = bundle.pack(1, "a")
        local wrong: bundle.Bundle2<number, number> = p
        local down = p :: bundle.Bundle1<number>
        local up = p :: bundle.Bundle3<number, string, boolean>
        local unknown: bundle.Bundle1<Nope> = bundle.pack(1)
    )");

    LUAU_REQUIRE_ERROR_COUNT(7, result);
    CHECK(toString(result.errors[0]).find("A bundle of 1 value can't be a bundle of 2 values") != std::string::npos);
    CHECK(toString(result.errors[1]).find(":sub(1, 2)") != std::string::npos);
    CHECK(toString(result.errors[2]).find("A bundle of 3 values") != std::string::npos);
    CHECK(toString(result.errors[3]).find("p.2") != std::string::npos);
    REQUIRE(get<TypesAreUnrelated>(result.errors[4]));
    CHECK(toString(result.errors[4]).find(":sub(1, 1)") != std::string::npos);
    REQUIRE(get<TypesAreUnrelated>(result.errors[5]));
    CHECK(toString(result.errors[5]).find("bundle.concat") != std::string::npos);
    // only the unknown type, not a mismatch it causes
    CHECK(get<UnknownSymbol>(result.errors[6]));
}

// Luwu builtin classes: `typeof` names a bundle "bundle" and a container after its class, and narrows to them
TEST_CASE_FIXTURE(BuiltinsFixture, "typeof_narrows_to_builtin_classes")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function f(x: bundle.Bundle2<number, string> | string, y: collections.Vec<number> | number)
            if typeof(x) == "bundle" then
                local b: bundle.Bundle2<number, string> = x
            end
            if typeof(y) == "vec" then
                local v: collections.Vec<number> = y
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu bundles: two bundles of the same size compare with their metamethods, whatever their position types
TEST_CASE_FIXTURE(BuiltinsFixture, "bundles_compare_with_their_metamethods")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local a = bundle.pack(1, 2)
        local b = bundle.pack(1, 3)
        local less: boolean = a < b
        local atMost: boolean = a <= b
        local same: boolean = a == b
        local mixed: boolean = bundle.pack(1, "x") == bundle.pack(2, "y")
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu bundles: assigning a bundle's position names the `with` call that makes a changed copy
TEST_CASE_FIXTURE(BuiltinsFixture, "assigning_a_bundle_field_points_at_with")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local b = bundle.pack(1, 2)
        b[2] = 3
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    REQUIRE(get<PropertyAccessViolation>(result.errors[0]));
    CHECK(toString(result.errors[0]).find("b:with(") != std::string::npos);
}

// Luwu bundles: a bundle type prints the way `.(A, B)` writes it, whatever its class is called
TEST_CASE_FIXTURE(BuiltinsFixture, "bundle_types_print_as_dot_positional")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local pair = bundle.pack(1, "x")
        local nested = bundle.pack(bundle.pack(true), pair)
        local empty = bundle.pack()
        local big = bundle.pack(1, 2, 3, 4, 5, 6, "seven")
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("pair")), ".(number, string)");
    CHECK_EQ(toString(requireType("big")), ".(number, number, number, number, number, number, string)");
    CHECK_EQ(toString(requireType("nested")), ".(.(boolean), .(number, string))");
    CHECK_EQ(toString(requireType("empty")), ".()");
}

// Luwu: `none` has no keys, so indexing an optional `T | none` names its `none` as the problem
TEST_CASE_FIXTURE(BuiltinsFixture, "indexing_none_by_a_key_is_an_error")
{
    ScopedFastFlag sff{FFlag::LuwuNonePrimitive, true};

    CheckResult result = check(R"(
        --!strict
        local a = none.foo
        local b = none["bar"]
        local function f(x: number | none)
            return x.baz
        end
        local function g(s: string | none)
            return s.len
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(4, result);
    CHECK_EQ(result.errors[0].location.begin.line, 2);
    CHECK_EQ(result.errors[1].location.begin.line, 3);
    CHECK_EQ(result.errors[2].location.begin.line, 5);
    // only `none` lacks `len`
    CHECK_EQ(result.errors[3].location.begin.line, 8);
    CHECK(toString(result.errors[3]).find("may be 'None'") != std::string::npos);
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_function_naming_self_without_a_self_parameter")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};
    ScopedFastFlag luwuGenericNominals{FFlag::LuwuGenericNominals, true};

    // `__create` names `Self` but has no `self`, so a class's copy has no `self` type to replace. Copying the trait into
    // the module's interface for the error on it must handle that missing type.
    CheckResult result = check(R"(
trait Path
    function __create(p: Self): number
    end
end

class FilePath implements Path
end
)");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<FunctionExitsWithoutReturning>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_expecting_a_private_init_is_not_uninstantiable")
{
    ScopedFastFlag luwuClasses{FFlag::LuwuClasses, true};
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};

    // the trait's `__init` is the constructor its classes must have, not one of its own
    CheckResult result = check(R"(
trait Path
    expect private function __init(self, components: { string })
end
)");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "method_call_on_a_union_of_classes")
{
    CheckResult result = check(R"(
        --!strict
        class Cat(public name: string)
            public function speak(self): string
                return "meow"
            end
        end
        class Dog(public name: string)
            public function speak(self): string
                return "woof"
            end
        end

        local function talk(pet: Cat | Dog): string
            return pet:speak()
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// A class method takes extra arguments (`...any`) where a table's signature takes none; merged, the method takes none
TEST_CASE_FIXTURE(ClassesFixture, "method_call_on_a_union_of_a_class_and_a_table")
{
    CheckResult result = check(R"(
        --!strict
        type Named = { name: (self: Named) -> number }
        class Cat(public label: string)
            public function name(self): string
                return self.label
            end
        end

        local function adopt(): Cat | Named
            return Cat("tom")
        end
        local pet = adopt()
        local n = pet:name()
        pet:name("extra")
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 14);
    CHECK_EQ(toString(requireType("n")), "number | string");
}

TEST_CASE_FIXTURE(ClassesFixture, "reflected_operators_type_the_object_as_self")
{
    CheckResult result = check(R"(
class V(public x: number)
    public function __mul(self, other: number): V
        return V(self.x * other)
    end
    public function __rmul(self, other: number): V
        return V(other * self.x)
    end
    public function __rconcat(self, other: string): string
        return other
    end
end
local v = V(2)
local left = v * 3
local right = 3 * v
local label = "x" .. v
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("left")), "V");
    CHECK_EQ(toString(requireType("right")), "V");
    CHECK_EQ(toString(requireType("label")), "string");
}

TEST_CASE_FIXTURE(ClassesFixture, "an_object_on_the_right_without_a_reflected_operator_names_it")
{
    CheckResult result = check(R"(
class W(public x: number)
    public function __sub(self, other: number): W
        return W(self.x - other)
    end
end
local wrong = 3 - W(1)
)");

    // `W.__sub` would get `3` as `self`, which the VM refuses
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<UninhabitedTypeFunction>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 6);
    CHECK(toString(result.errors[0]).find("'__rsub'") != std::string::npos);
}

TEST_CASE_FIXTURE(BuiltinsFixture, "tables_have_no_reflected_operators")
{
    CheckResult result = check(R"(
local t = setmetatable({}, { __rmul = function(self, other: number) return 1 end })
local n = 3 * t
)");

    // The VM only calls `__rmul` on objects
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<UninhabitedTypeFunction>(result.errors[0]));
}

TEST_CASE_FIXTURE(ClassesFixture, "a_traits_reflected_operator_types_its_objects")
{
    ScopedFastFlag luwuTraits{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
trait Scalable
    expect x: number
    function __rmul(self, other: number): number
        return other * self.x
    end
end
class Scaled(public x: number) implements Scalable
end
local n = 3 * Scaled(4)
)");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("n")), "number");
}

TEST_CASE_FIXTURE(ClassesFixture, "reflected_operators_are_typed_without_cascades")
{
    const char* before = "class V(public x: number)\n    public function __rmul(self, other: number): V\n        return V(other * self.x)\n    end\nend\n";
    checkTypewriting(*this, before, "local scaled = 3 * V(2)", "\nlocal unrelated = 1\nprint(unrelated)\n");
}

// Luwu Tags (rfcs/tags.md): a tag is a class type, and a tag without a field names its one value
TEST_CASE_FIXTURE(ClassesFixture, "tags_are_class_types")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    CheckResult result = check(R"(
        tag Continue
        tag Wins(count: number)
        tag Meters(value: number) with
            function add(self, other: Meters): Meters
                return Meters(self.value + other.value)
            end
        end

        local c: Continue = Continue
        local w = Wins(4)
        local n: number = w.count
        local m = Meters(1):add(Meters(2))
        local same: boolean = c == Continue and w == Wins(4) and m == Meters(3)
        print(c, n, same)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Wins", toString(requireType("w")));
    CHECK_EQ("Meters", toString(requireType("m")));
}

// Luwu Tags (rfcs/tags.md): calling a tag with `__wrap` takes `__wrap`'s arguments, and `__wrap` returns the field
TEST_CASE_FIXTURE(ClassesFixture, "tags_construct_through_wrap")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    CheckResult result = check(R"(
        tag Celsius(value: number) with
            function __wrap(degrees: number): number
                return degrees
            end
        end

        local c = Celsius(21.47)
        local v: number = c.value
        local bad = Celsius("hot")

        tag Named(value: number) with
            function __wrap(text: string): string
                return text
            end
        end
        print(c, v, bad, Named)
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ("Celsius", toString(requireType("c")));
    // the argument `__wrap` doesn't take
    CHECK_EQ(result.errors[0].location.begin.line, 9);
    // the value `__wrap` returns doesn't fit the field
    CHECK_EQ(result.errors[1].location.begin.line, 12);
}

// Luwu Tags (rfcs/tags.md): `self` and `Self` in a `with` body are the tag. `__wrap` types the call on the tag.
TEST_CASE_FIXTURE(ClassesFixture, "tag_bodies_are_typed_as_their_tag")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}, {FFlag::DebugLuwuTags, true}};

    CheckResult result = check(R"(
        trait Length
            function describe(self): string
                return "a length"
            end
        end

        tag Meters(value: number) implements Length with
            function describe(self): string
                return `{self.value} meters, {Length.describe(self)}`
            end
            function double(self): Self
                return Self(self.value * 2)
            end
            static function zero(): Meters
                return Meters(0)
            end
        end

        tag Box<T>(value: T) with
            function get(self): T
                return self.value
            end
        end

        tag Color(rgb: number) with
            function __wrap(r: number, g: number): number
                return r * 256 + g
            end
        end

        tag Start, Finish with
            function name(self): string
                return "race"
            end
        end

        local doubled = Meters(4):double()
        local text: string = Meters.zero():describe()
        local n: number = Box(5):get()
        local color = Color(1, 2)
        local names: string = Start:name() .. Finish:name()
        local badWrap = Color("red", 1)
        local badBox: string = Box(5):get()
        print(doubled, text, n, color, names, badWrap, badBox)
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ("Meters", toString(requireType("doubled")));
    CHECK_EQ("Color", toString(requireType("color")));
    CHECK_EQ(result.errors[0].location.begin.line, 42);
    CHECK_EQ(result.errors[1].location.begin.line, 43);
}

// Luwu Tags (rfcs/tags.md): only the `with` body can use a private field or constructor of a tag
TEST_CASE_FIXTURE(ClassesFixture, "tag_bodies_have_private_access")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    CheckResult result = check(R"(
        tag Name(private inner: string) with
            function get(self): string
                return self.inner
            end
        end
        tag Token private (value: number) with
            static function make(): Token
                return Self(7)
            end
        end
        print(Name("a"):get(), Token.make())
        print(Name("a").inner)
        print(Token(1))
        tag Wrong(value: number) with
            function __wrap(): string
                return "no"
            end
        end
        print(Wrong())
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ(result.errors[0].location.begin.line, 12);
    CHECK(toString(result.errors[0]).find("'inner' of tag 'Name'") != std::string::npos);
    CHECK(get<PrivateConstructorAccess>(result.errors[1]));
    CHECK_EQ(result.errors[1].location.begin.line, 13);
    CHECK_EQ(result.errors[2].location.begin.line, 15);
}

TEST_CASE_FIXTURE(ClassesFixture, "errors_tell_classes_of_the_same_name_apart")
{
    ScopedFastFlag sffs[] = {{FFlag::DebugLuwuTags, true}, {FFlag::DebugLuwuClassesInFunctions, true}};

    CheckResult result = check(R"(
const function first()
    class Low
        public const rank: number = 1
    end
    return Low()
end
const function second()
    class Low
        public const rank: number = 2
    end
    const own = Low()
    const other = first()
    const same = own == other
    const both: Low = other
    const list: { Low? } = { other }
    const cast = other :: Low
    const missing: Low = 1
    return own, same, both, list, cast, missing
end
)");

    LUAU_REQUIRE_ERROR_COUNT(5, result);
    const std::string places = "is the class defined on line 3, not the one defined on line 9 (different classes with the same name)";
    for (size_t i = 0; i < 4; ++i)
        CHECK_MESSAGE(toString(result.errors[i]).find(places) != std::string::npos, toString(result.errors[i]));
    CHECK(toString(result.errors[4]).find("same name") == std::string::npos);
}

// Luwu Tags (rfcs/tags.md): a singleton tag declared in a function is a const local whose type is the tag
TEST_CASE_FIXTURE(ClassesFixture, "tags_declared_in_functions")
{
    ScopedFastFlag tags{FFlag::DebugLuwuTags, true};

    CheckResult result = check(R"(
        local function pick(flag: boolean)
            tag Yes, No
            local answer: Yes | No = if flag then Yes else No
            return answer
        end

        local picked = pick(true)
        local bad: number = picked
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 8);
}

// Luwu Tags (rfcs/tags.md): the `Some` of `tag Some(value: T)` makes tags. It's a tag itself instead of a class.
TEST_CASE_FIXTURE(BuiltinsFixture, "a_tag_with_one_value_is_not_a_class")
{
    ScopedFastFlag flags[] = {{FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true}, {FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}, {FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}};

    CheckResult result = check(R"(
        tag Some<T>(value: T)
        local constructor: tag = Some
        local made = Some(1)
        local back = class.of(made)

        local function pick(value: unknown)
            if class.isinstance(value, Some) then
                local some = value
            end
        end

        local bad: class = Some
        local swapped: Some<number> = Some
        local field = Some.value
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ("Some<number>", toString(requireType("made")));
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 12);
    CHECK(get<TypeMismatch>(result.errors[1]));
    CHECK_EQ(result.errors[1].location.begin.line, 13);
    CHECK(get<UnknownProperty>(result.errors[2]));
    CHECK_EQ(result.errors[2].location.begin.line, 14);
}

// Luwu Tags (rfcs/tags.md): `State` of `tag State(name: string)` isn't one of the tags it makes
TEST_CASE_FIXTURE(BuiltinsFixture, "a_tag_singleton_is_not_a_tag_it_makes")
{
    ScopedFastFlag flags[] = {{FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true}, {FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}, {FFlag::LuwuTraits, true}, {FFlag::LuwuGenericNominals, true}};

    CheckResult result = check(R"(
        tag State(name: string)
        tag Loading

        local function show(state: State): string
            return state.name
        end

        local made: State = State("idle")
        local alone: Loading = Loading
        local listed: { State } = { State("idle") }
        local either: State | Loading = Loading
        show(made)

        show(State)
        local swapped: State = State
        local mixed: { State } = { State("idle"), State }
        local neither: State | Loading = State
    )");

    LUAU_REQUIRE_ERROR_COUNT(4, result);
    for (size_t i = 0; i < 4; ++i)
        CHECK_EQ(result.errors[i].location.begin.line, 14 + i);
    std::string message = toString(result.errors[0]);
    CHECK(message.find("a tag value made by the tag singleton 'State'") != std::string::npos);
    CHECK(message.find("the singleton itself") != std::string::npos);
    std::string unionMessage = toString(result.errors[3]);
    CHECK(unionMessage.find("the tag singleton 'State' itself") != std::string::npos);
    CHECK(unionMessage.find("Call 'State(...)'") != std::string::npos);
}

// Luwu Tags (rfcs/tags.md): a tag declared in a function is new in each call. A value that isn't this call's tag can
// still be another call's.
TEST_CASE_FIXTURE(BuiltinsFixture, "a_failed_check_rules_out_only_tags_made_once")
{
    ScopedFastFlag flags[] = {{FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true}, {FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}, {FFlag::LuwuTraits, true}};

    CheckResult result = check(R"(
        tag Top(v: number)
        tag Other
        local function outside(value: Top | Other)
            if class.isinstance(value, Top) then
                local yes = value
            else
                local no = value
            end
        end
        local function inside()
            tag In(v: number)
            tag Rest
            return function(value: In | Rest)
                if class.isinstance(value, In) then
                    local yes = value
                else
                    local no = value
                end
            end
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Top", toString(requireTypeAtPosition({5, 28})));
    CHECK_EQ("Other", toString(requireTypeAtPosition({7, 27})));
    CHECK_EQ("In", toString(requireTypeAtPosition({15, 32})));
    CHECK_EQ("In | Rest", toString(requireTypeAtPosition({17, 31})));
}

// Luwu Tags (rfcs/tags.md): a `tag` can be any declaration. A value that fails the check can still have any of its types.
TEST_CASE_FIXTURE(BuiltinsFixture, "a_failed_check_for_an_unknown_tag_rules_out_nothing")
{
    ScopedFastFlag flags[] = {{FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true}, {FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}, {FFlag::LuwuTraits, true}};

    CheckResult result = check(R"(
        tag Top(v: number)
        tag Other
        local function f(value: Top | Other, kind: tag)
            if class.isinstance(value, Other) then
                return
            end
            local top = value
            if class.isinstance(value, kind) then
                return
            end
            local still = value
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Top", toString(requireTypeAtPosition({7, 26})));
    CHECK_EQ("Top", toString(requireTypeAtPosition({11, 28})));
}

// Luwu Tags (rfcs/tags.md): no error or help calls a tag an object
TEST_CASE_FIXTURE(BuiltinsFixture, "errors_call_a_tag_a_tag")
{
    ScopedFastFlag flags[] = {{FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true}, {FFlag::LuwuClasses, true}, {FFlag::DebugLuwuTags, true}, {FFlag::LuwuTraits, true}};

    CheckResult result = check(R"(
        tag Wins(count: number) with
            shared label = "l"
        end
        local wins = Wins(3)
        local field = Wins.count
        local swapped: Wins = Wins
        local function take(c: class<Wins>) end
        take(wins)
        local same = wins == Wins
        wins.label = "z"
    )");

    LUAU_REQUIRE_ERROR_COUNT(5, result);
    for (const TypeError& error : result.errors)
    {
        std::string message = toString(error, TypeErrorToStringOptions{getFrontend().fileResolver});
        CHECK_MESSAGE(message.find("tag") != std::string::npos, message);
        CHECK_MESSAGE(message.find("object") == std::string::npos, message);
    }

    CheckResult comparison = check(R"(
        tag Wins(count: number)
        local wins = Wins(3)
        local never = type(wins) == "object"
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, comparison);
    CHECK(toString(comparison.errors[0]).find("a tag made by 'Wins'") != std::string::npos);
}

// Luwu Tags (rfcs/tags.md): a default is typed where the tag is declared. It can read the parameters and the tag itself.
TEST_CASE_FIXTURE(ClassesFixture, "tag_defaults_see_the_function_around_them")
{
    ScopedFastFlag flags[] = {{FFlag::DebugLuwuTags, true}, {FFlag::LuwuDefaultArguments, true}};

    CheckResult result = check(R"(
        local function f(limit: number, name: string)
            tag Fits(value: number = limit + 1)
            tag Next(value: unknown = Next)
            tag Bad(value: number = name)
            return Fits(), Next(), Bad()
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 4);
}

// Luwu Tags (rfcs/tags.md): the error the compiler raises, in every mode that checks the module
TEST_CASE_FIXTURE(ClassesFixture, "comparing_with_another_calls_tag_is_an_error")
{
    ScopedFastFlag tags{FFlag::DebugLuwuTags, true};

    const std::string source = R"(
        local function walk(n: number): unknown
            tag Done
            if n == 0 then
                return Done
            end
            return walk(n - 1) == Done
        end
    )";

    for (Mode mode : {Mode::Strict, Mode::Nonstrict})
    {
        CheckResult result = check(mode, source);
        LUAU_REQUIRE_ERROR_COUNT(1, result);
        const UnsharedTagComparison* comparison = get<UnsharedTagComparison>(result.errors[0]);
        REQUIRE(comparison);
        CHECK_EQ(comparison->problem.tag, "Done");
        CHECK_EQ(comparison->problem.function, "walk");
        CHECK_EQ(result.errors[0].location.begin.line, 6);
    }
}

// Luwu Tags (rfcs/tags.md): `tag Wins(count: number)` types its one field, in a function too
TEST_CASE_FIXTURE(ClassesFixture, "tags_with_one_value_type_their_field")
{
    ScopedFastFlag flags[] = {
        {FFlag::DebugLuwuTags, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    CheckResult result = check(R"(
        tag Wins(count: number)
        class Status
            tag Start(date: number)
        end
        local w = Wins(4)
        local n: number = w.count
        local d: number = Status.Start(1).date

        local function pick(flag: boolean)
            tag Found(at: number = 0)
            tag Missing(why: string)
            local answer: Found | Missing = if flag then Found(1) else Missing("x")
            local again = Found()
            local at: number = again.at
            return answer, Found, at
        end

        local picked, Found = pick(true)
        local other = Found(2)
        local bad: number = picked
        local worse = Found("x")
        local worst = Wins("x")
        print(n, d, other, bad, worse, worst)
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ("Wins", toString(requireType("w")));
    CHECK_EQ("Found", toString(requireType("other")));
    for (size_t i = 0; i < 3; i++)
    {
        CHECK(get<TypeMismatch>(result.errors[i]));
        CHECK_EQ(result.errors[i].location.begin.line, 20 + i);
    }
}

TEST_CASE_FIXTURE(ClassesFixture, "tag_shorthand_is_typed_without_cascades")
{
    ScopedFastFlag flags[] = {
        {FFlag::DebugLuwuTags, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuDefaultArguments, true},
    };

    ScopedFastFlag traits{FFlag::LuwuTraits, true};

    const char* after = "\nlocal unrelated = 1\nprint(unrelated)\n";
    checkTypewriting(*this, "", "tag Wins(count: number)\nprint(Wins(4).count)", after);
    checkTypewriting(
        *this, "local function f()\n", "    tag Step(n: number = 1)\n    return Step(2)", "\nend\nprint(f())\nlocal unrelated = 1\nprint(unrelated)\n"
    );
    checkTypewriting(
        *this,
        "enum Status\n    tag Idle\n",
        "    tag Start(date: number)",
        "\n    tag Stop(date: number)\n    function show(self) return 1 end\nend\nprint(Status.Stop(1), Status.Idle)\n"
    );
}

TEST_CASE_FIXTURE(ClassesFixture, "tags_nest_in_class_bodies")
{
    ScopedFastFlag flags[] = {{FFlag::DebugLuwuTags, true}, {FFlag::DebugLuwuNestedDeclarations, true}, {FFlag::LuwuGenericNominals, true}};

    CheckResult result = check(R"(
        class Status
            tag Start(date: number)
            tag InProgress
        end

        local s: Status.Start = Status.Start(1)
        local p: Status.InProgress = Status.InProgress
        local d: number = s.date
        local bad: string = Status.Start(2).date
        print(s, p, d, bad)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 9);
}

// Luwu Tags (rfcs/tags.md): a tag's field is `.0` and an object's positions start at `.1`, so each written the
// other way is an error. A positional pattern's first element reads either.
TEST_CASE_FIXTURE(ClassesFixture, "tag_and_object_positions_are_reported_the_other_way_round")
{
    ScopedFastFlag flags[] = {{FFlag::DebugLuwuTags, true}, {FFlag::LuwuDestructuring, true}};

    CheckResult result = check(R"(
        tag Wins(count: number)
        class Pair(public first: number, public second: number) end

        local w = Wins(4)
        local field = w.0
        local first = w.1
        local p = Pair(1, 2)
        local left = p.1
        local zero = p.0
        const .(count) = w
        print(field, first, left, zero, count)
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    const PositionalDestructuring* onTag = get<PositionalDestructuring>(result.errors[0]);
    REQUIRE(onTag);
    CHECK(onTag->positionOnTag);
    CHECK_EQ(result.errors[0].location.begin.line, 6);

    const PositionalDestructuring* onObject = get<PositionalDestructuring>(result.errors[1]);
    REQUIRE(onObject);
    CHECK(onObject->zeroOnObject);
    CHECK_EQ(result.errors[1].location.begin.line, 9);
}

TEST_CASE_FIXTURE(ClassesFixture, "a_tag_field_with_a_wrap_is_its_position")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}, {FFlag::LuwuDestructuring, true}};

    CheckResult result = check(R"(
        tag Words(public inner: string) with
            public function __wrap(a: string, b: string)
                return a .. b
            end
        end

        tag Secret(private code: number) with
            public function __wrap(code: number)
                return code
            end
        end

        local words = Words("a", "b")
        local inner: string = words.0
        const .(text) = words
        local wrong: number = words.0
        local hidden = Secret(1).0
        print(inner, text, wrong, hidden)
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 16);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK_EQ(result.errors[1].location.begin.line, 17);
    CHECK(get<PrivatePropertyAccess>(result.errors[1]));
}

TEST_CASE_FIXTURE(ClassesFixture, "tags_are_constant_and_field_less_ones_are_not_callable")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    CheckResult result = check(R"(
        tag Continue
        tag Wins(count: number)
        tag Meters(value: number) with
            function grow(self)
                self.value += 1
            end
        end

        local bad = Continue()
        local w = Wins(4)
        w.count = 5
        print(bad)
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK(get<ConstPropertyAssignment>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 5);
    CHECK(get<CannotCallNonFunction>(result.errors[1]));
    CHECK_EQ(result.errors[1].location.begin.line, 9);
    CHECK(get<ConstPropertyAssignment>(result.errors[2]));
    CHECK_EQ(result.errors[2].location.begin.line, 11);
}

// Luwu Tags (rfcs/tags.md): every tag has the type `tag`, and `typeof` tells tags and objects apart
TEST_CASE_FIXTURE(ClassesFixture, "tags_have_the_tag_type")
{
    ScopedFastFlag tags{FFlag::DebugLuwuTags, true};

    CheckResult result = check(R"(
        tag Continue
        tag Wins(count: number)
        class Cat(public name: string) end

        local function describe(value: tag): string
            return tostring(value)
        end
        describe(Continue)
        describe(Wins(4))
        describe(Cat("Nanuk"))

        local function split(value: Wins | Cat | string)
            if typeof(value) == "tag" then
                local symbolic = value
            elseif typeof(value) == "object" then
                local cat = value
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 10);
    CHECK_EQ("Wins", toString(requireTypeAtPosition({14, 34})));
    CHECK_EQ("Cat", toString(requireTypeAtPosition({16, 29})));

    const char* before = "tag Wins(count: number)\n";
    checkTypewriting(*this, before, "local value: tag = Wins(4)\nprint(value)", "\nlocal unrelated = 1\nprint(unrelated)\n");
}

// Luwu Tags (rfcs/tags.md): a tag that holds a value implements traits, and
// `class.isinstance` and `class.of` narrow tags as they do objects
TEST_CASE_FIXTURE(BuiltinsFixture, "tags_get_what_classes_give_objects")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTags, true},
    };

    CheckResult result = check(R"(
        trait Scored
            expect function score(self): number
        end
        tag Wins(count: number) implements Scored with
            function score(self): number
                return self.count
            end
        end
        class Cat(public name: string) end

        local function total(value: Scored): number
            return value:score()
        end
        local points = total(Wins(3))

        local function pick(value: Wins | Cat)
            if class.isinstance(value, Wins) then
                local wins = value
            end
        end
        local made = class.of(Wins(1))
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("number", toString(requireType("points")));
    CHECK_EQ("Wins", toString(requireTypeAtPosition({18, 29})));
}

// Luwu Tags (rfcs/tags.md): a trait can have a member for objects next to one for tags with that name
TEST_CASE_FIXTURE(ClassesFixture, "trait_members_of_one_name_for_tags_and_objects")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    CheckResult result = check(R"(
        trait Kinds
            inherit(tags) function kind(self): number
                return 1
            end
            inherit(objects) function kind(self): string
                return "object"
            end
            inherit(objects) function __len(self): number
                return 1
            end
            inherit(tags) function __unm(self): number
                return 1
            end
            inherit(objects) function __unm(self): string
                return ""
            end
        end
        class Box(size: number) implements Kinds end
        tag None implements Kinds
        tag Meters(value: number) implements Kinds
        local onObject = Box(1):kind()
        local onTag = None:kind()
        local onValueTag = Meters(1):kind()
        local negatedObject = -Box(1)
        local negatedTag = -Meters(1)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("onObject")), "string");
    CHECK_EQ(toString(requireType("onTag")), "number");
    CHECK_EQ(toString(requireType("onValueTag")), "number");
    CHECK_EQ(toString(requireType("negatedObject")), "string");
    CHECK_EQ(toString(requireType("negatedTag")), "number");
}

// Luwu Tags (rfcs/tags.md): a function for tags in a `with` body is found on the tags and on their constructor
TEST_CASE_FIXTURE(ClassesFixture, "tag_body_functions_for_tags")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    CheckResult result = check(R"(
        tag Meters(value: number) with
            inherit(tags) function f(self): number
                return self.value
            end
            inherit(classes & tags) function g(self): string
                return ""
            end
        end
        local f = Meters(1):f()
        local g = Meters(1):g()
        local h = Meters.g(Meters(1))
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("f")), "number");
    CHECK_EQ(toString(requireType("g")), "string");
    CHECK_EQ(toString(requireType("h")), "string");
}

// Luwu Tags (rfcs/tags.md): `expect inherit(tags)` is only met by tags, and `expect inherit(objects)` by the other classes
TEST_CASE_FIXTURE(BuiltinsFixture, "tag_names_use_class_value_metamethods")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTags, true},
    };

    LUAU_REQUIRE_NO_ERRORS(check(R"(
        --!strict
        trait Counted
            public static function size(Self): number return 3 end
            public static function __len(Self): number return Self:size() end
            public static function __iter(Self): () -> number? return function(): number? return nil end end
            public static function __unm(Self): string return "neg" end
            public static function __add(Self, other: number): string return "add" end
            public static function __radd(Self, other: number): string return "radd" end
            public static function __concat(Self, other: string): string return "cat" end
            public static function __lt(Self, other: unknown): boolean return true end
            public inherit(own & tags) function unit(Self): string return "m" end
        end
        tag Tally(value: number) implements Counted with
            public function __unm(self): number return self.value end
        end
        tag Stop implements Counted

        const lengths: { number } = { #Tally, #Stop, Tally:size(), Stop:size() }
        const negated: number = -Tally(1)
        const texts: { string } = { -Tally, -Stop, Tally + 1, Stop + 1, 1 + Tally, 1 + Stop, Tally .. "", Stop .. "" }
        const orders: { boolean } = { Tally < Tally, Stop < Stop }
        const units: { string } = { Tally:unit(), Stop:unit(), Tally.unit(Tally) }
        for value in Tally do
            const _: number = value
        end
        for value in Stop do
            const _: number = value
        end
    )"));

    // `Self` in the body of one tag is the tag
    LUAU_REQUIRE_NO_ERRORS(check(R"(
        --!strict
        trait Sized
            public static function size(Self): number return 1 end
        end
        tag Tally(count: number) implements Sized with
            public static function size(Self): number return Self(2).count end
            public static function __add(Self, other: number) return Self(other) end
        end
        tag Stop with
            public function name(self): string return "stop" end
            public static function describe(Self): string return Self:name() end
        end
        const count: number = (Tally + 5).count + Tally:size()
        const text: string = Stop:describe()
    )"));

    // a value of the tag doesn't use the ones that take `Self`
    CheckResult result = check(R"(
        --!strict
        tag Tally(value: number) with
            public static function __len(Self): number return 1 end
            public inherit(own & tags) function unit(Self): string return "m" end
        end
        tag Plain
        const a = #Tally(1)
        const b = Tally(1):unit()
        const c = #Plain
    )");

    std::set<unsigned> lines;
    for (const TypeError& error : result.errors)
        lines.insert(error.location.begin.line);
    CHECK(lines == std::set<unsigned>{7, 8, 9});
}

TEST_CASE_FIXTURE(ClassesFixture, "trait_expectations_of_tags_or_objects")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    CheckResult result = check(R"(
        trait T
            expect inherit(tags) function ofTags(self): number
            expect inherit(objects) function ofObjects(self): string
        end
        tag Meters(value: number) implements T with
            inherit(tags) function ofTags(self): number
                return 1
            end
        end
        class Box implements T
            inherit(objects) function ofObjects(self): string
                return ""
            end
        end
        tag None implements T
        class Empty implements T end
        tag Wrong(value: number) implements T with
            inherit(tags) function ofTags(self): string
                return ""
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    const std::string onTag = toString(result.errors[0]);
    CHECK(onTag.find("None") != std::string::npos);
    CHECK(onTag.find("ofTags") != std::string::npos);
    CHECK(onTag.find("ofObjects") == std::string::npos);
    const std::string onClass = toString(result.errors[1]);
    CHECK(onClass.find("Empty") != std::string::npos);
    CHECK(onClass.find("ofObjects") != std::string::npos);
    CHECK(onClass.find("ofTags") == std::string::npos);
    CHECK_EQ(result.errors[2].location.begin.line, 18);
}

// Luwu Tags (rfcs/tags.md): a trait's `inherit(tags)` members go to tags only. Its `inherit(objects)` members go to classes
// only.
TEST_CASE_FIXTURE(ClassesFixture, "trait_members_for_tags_or_objects")
{
    ScopedFastFlag sffs[] = {{FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    CheckResult result = check(R"(
        trait Signs
            inherit(tags) function __unm(self): number
                return 1
            end
            inherit(objects) function __len(self): number
                return 1
            end
            inherit(tags) function tagonly(self): number
                return 1
            end
            inherit(objects) function objectonly(self): number
                return 1
            end
            function __add(self, other: number): number
                return other
            end
        end
        tag Meters(value: number) implements Signs
        class Box(size: number) implements Signs end
        local negated = -Meters(1)
        local length = #Box(1)
        local onTags = Meters(1):tagonly()
        local onObjects = Box(1):objectonly()
        local tagSum = Meters(1) + 2
        local objectSum = Box(1) + 2
        local _unnegated = -Box(1)
        local _unmeasured = #Meters(1)
        local _missingOnObjects = Box(1):tagonly()
        local _missingOnTags = Meters(1):objectonly()
    )");

    CHECK_EQ(toString(requireType("negated")), "number");
    CHECK_EQ(toString(requireType("length")), "number");
    CHECK_EQ(toString(requireType("onTags")), "number");
    CHECK_EQ(toString(requireType("onObjects")), "number");
    CHECK_EQ(toString(requireType("tagSum")), "number");
    CHECK_EQ(toString(requireType("objectSum")), "number");

    // each of the last four lines reports, and nothing before them does
    std::set<int> lines;
    for (const TypeError& error : result.errors)
        lines.insert(int(error.location.begin.line));
    CHECK_EQ(lines, std::set<int>{26, 27, 28, 29});
}

TEST_CASE_FIXTURE(ClassesFixture, "tags_in_functions_implement_traits")
{
    ScopedFastFlag flags[] = {{FFlag::LuwuTraits, true}, {FFlag::DebugLuwuTags, true}};

    CheckResult result = check(R"(
        trait Named
            function hi(self): string return "hi" end
        end
        trait Needy
            expect function need(self): number
        end
        const function step(n: number)
            tag Held(value: number) implements Named
            const fine: string = Held(n):hi()
            const wrong: number = Held(n):hi()
            const named: Named = Held(n)
            tag Bad implements Needy
            return fine, wrong, named, Bad
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 10);
    CHECK_EQ(result.errors[1].location.begin.line, 12);
}

TEST_CASE_FIXTURE(ClassesFixture, "bodyless_tags_implement_traits")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    CheckResult result = check(R"(
        trait Named
            function label(self): string
                return class.name(self)
            end
        end
        enum Status
            tag Working
            tag Done
            function finished(self): boolean
                return self == Status.Done
            end
        end
        tag Idle implements Named

        local status: Status = Status.Working
        local finished = Status.Working:finished()
        local named: Named = Idle
        local label = Idle:label()
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("boolean", toString(requireType("finished")));
    CHECK_EQ("string", toString(requireType("label")));
    // a value typed as a trait can be equal to any object or tag implementing it, and never to another one
    CheckResult compared = check(R"(
        trait Shape end
        class Square() implements Shape end
        class Unrelated() end
        local function same(shape: Shape, square: Square): boolean
            return shape == square
        end
        local function different(square: Square, unrelated: Unrelated): boolean
            return square == unrelated
        end
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, compared);
    CHECK_EQ(compared.errors[0].location.begin.line, 8);

    // a tag has no body to define what a trait expects, or to hold a trait's field
    CheckResult expects = check(R"(
        trait Scored
            expect function score(self): number
        end
        tag Idle implements Scored
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, expects);

    CheckResult unrelated = check(R"(
        enum Status
            variant tag Working
            associated tag Note
        end
        local status: Status = Status.Note
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, unrelated);

    const char* before = "trait Named\n    function label(self): string return \"\" end\nend\n";
    checkTypewriting(*this, before, "tag Idle implements Named\nprint(Idle:label())", "\nlocal unrelated = 1\nprint(unrelated)\n");
}

// Luwu Tags (rfcs/tags.md): a container's `type` is an option of what describes its elements at runtime: the class
// that makes them, a `types` value, or `class | trait | tag` when the element type isn't known
TEST_CASE_FIXTURE(BuiltinsFixture, "collections_type_is_typed_from_the_elements")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        class Cat(public name: string) end
        local cats = collections.Vec(Cat("Nanuk"))
        local cattype = cats.type
        local numbers = collections.Vec(1, 2)
        local numbertype = numbers.type
        local options = collections.Vec(Some(1), none)
        local optiontype = options.type
        local pushed = collections.VecDeque()
        pushed:pushback("a")
        local pushedtype = pushed.type
        local function unknownElements<T>(items: collections.Vec<T>)
            return items.type
        end
        local made = if cats.type ~= none then cats.type.value("Taz") else nil
        local anything = collections.Vec<<unknown>>()
        local anythingtype = anything.type
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("cattype")), "Option<Cat>");
    // `types.number` and the rest are typed by whichever `types` library is declared, the same type for every one
    std::string numberType = toString(requireType("numbertype"));
    CHECK(numberType.rfind("Option<", 0) == 0);
    CHECK_EQ(toString(requireType("optiontype")), "Option<Option>");
    CHECK_EQ(toString(requireType("pushedtype")), numberType);
    CHECK_EQ(toString(requireType("made")), "Cat?");
    CHECK_EQ(toString(requireType("anythingtype")), "Option<class | tag | trait>");
}

// Luwu Tags (rfcs/tags.md): `Some` and `Ok` values are tags, and `Err` values are objects
TEST_CASE_FIXTURE(BuiltinsFixture, "some_and_ok_are_tags")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        local some: tag = Some(1)
        local ok: tag = Ok("yes")
        local err: tag = Err("no")
        local option: Option<number> = Some(3)
        local throughAlias: tag? = if option ~= none then option else nil
        local maker: tag = Some
        local value: number = Some.get(Some(1))
        local notAClass: class = Ok
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 3);
    CHECK_EQ(result.errors[1].location.begin.line, 8);
}

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): a call that makes a generic tag value is given the
// expected type, as a call to any class is.
TEST_CASE_FIXTURE(BuiltinsFixture, "generic_tag_values_take_the_expected_type")
{
    ScopedFastFlag flags[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuTags, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        tag Tagged<T>(public const value: T)
        type Maybe<T> = Tagged<T?>
        local function run_tag(_make: () -> Tagged<string | number>) end
        local function run_option(_make: () -> Option<string | number>) end
        local function list<T>(item: T): Tagged<{ T }>
            return Tagged({ item })
        end

        run_tag(function()
            return Tagged("x")
        end)
        run_option(function()
            return Some("x")
        end)
        local _listed: Tagged<{ string | number }> = list("x")
        local _nested: Option<Option<string>> = Some(none)
        local _maybe: Maybe<string> = Tagged(nil)

        run_tag(function()
            return Tagged(true)
        end)
        run_option(function()
            return Some(true)
        end)
        local _wrong_list: Tagged<{ string | number }> = list(true)
        local _wrong_nested: Option<Option<string>> = Some(Some(1))
        local _wrong_maybe: Maybe<string> = Tagged(1)
    )");

    std::set<unsigned> lines;
    for (const TypeError& error : result.errors)
        lines.insert(error.location.begin.line);
    CHECK(lines == std::set<unsigned>{21, 24, 26, 27, 28});
}

TEST_CASE_FIXTURE(BuiltinsFixture, "some_or_none_prints_as_option")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuBuiltinClasses, true},
        {FFlag::DebugLuwuBundles, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        class Shelf<T>
            public item: Option<T>
        end
        local function read(shelf: Shelf<string>, flag: boolean, extra: Option<string> | number, two: Some<string> | Some<number> | none)
            local field = shelf.item
            local inferred = if flag then Some(1) else None
            return field, inferred, extra, two
        end
        local function maybe(value: Option<string>?)
            return value
        end
        local function only(value: Some<string>)
            return value
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);

    const FunctionType* read = get<FunctionType>(requireType("read"));
    REQUIRE(read);
    const std::vector<TypeId> returned = flatten(read->retTypes).first;
    REQUIRE_EQ(4, returned.size());
    CHECK_EQ("Option<string>", toString(returned[0]));
    CHECK_EQ("Option<number>", toString(returned[1]));
    CHECK_EQ("Option<string> | number", toString(returned[2]));
    // the `none` could belong to either `Some`
    CHECK_EQ("None | Some<number> | Some<string>", toString(returned[3]));

    CHECK_EQ("(Option<string>?) -> Option<string>?", toString(requireType("maybe")));
    CHECK_EQ("(Some<string>) -> Some<string>", toString(requireType("only")));
}

TEST_CASE_FIXTURE(ClassesFixture, "a_module_s_own_some_does_not_print_as_option")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuwuNonePrimitive, true},
    };

    CheckResult result = check(R"(
        class Some<T>
            public value: T
        end
        local function read(value: Some<string> | none)
            return value
        end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("(None | Some<string>) -> None | Some<string>", toString(requireType("read")));
}

// A missing argument or property is nil and never `None`
TEST_CASE_FIXTURE(BuiltinsFixture, "an_option_argument_or_property_is_required")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::DebugLuwuTryExpressions, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuNonePrimitive, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
        --!strict
        local function read(found: Option<string>)
            return found:get()
        end
        read()
        read(None)

        type Row = { id: number, name: Option<string> }
        local missing: Row = { id = 1 }
        local complete: Row = { id = 1, name = None }

        local function find(found: Option<string>?)
            return found
        end
        find()
    )");
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<CountMismatch>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 5);
    CHECK_EQ(result.errors[1].location.begin.line, 9);
}

// The parameter's type says what a constructor call passed as an argument makes
TEST_CASE_FIXTURE(ClassesFixture, "generic_constructor_argument_takes_the_parameter_type")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        // without it, the outer call waits for the types of its arguments and can no longer give those arguments an expected type
        {FFlag::LuauRelaxConstraintOrderingForFunctionCheck, true},
    };

    CheckResult result = check(R"(
class Box<T>(public const value: T)
end
type Maybe<T> = Box<T> | nil

local function take(b: Box<string | number>) end
local function take_second(count: number, b: Box<string | number>, last: boolean) end
local function take_maybe(b: Maybe<Maybe<string>>) end
local function take_record(options: { box: Box<number?> }) end
local flip: boolean = true

take(Box("x"))
take((Box("x")))
take(if flip then Box("x") else Box(1))
take_second(1, Box("x"), true)
take_maybe(Box(Box("x")))
take_maybe(Box(nil))
take_record({ box = Box(nil) })
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_constructor_argument_that_does_not_fit_the_parameter_is_reported")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
class Box<T>(public const value: T)
end

local function take(b: Box<string | number>) end
take(Box(true))
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 5);
    CHECK(get<TypeMismatch>(result.errors[0]));
}

// The call infers `T` in `unwrap`'s parameter from `Box(5)`
TEST_CASE_FIXTURE(ClassesFixture, "generic_constructor_argument_of_a_generic_function_keeps_its_own_type")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
class Box<T>(public const value: T)
end

local function unwrap<T>(b: Box<T>): T
    return b.value
end
local n = unwrap(Box(5))
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ(toString(requireType("n")), "number");
}

TEST_CASE_FIXTURE(ClassesFixture, "nested_generic_constructor_calls_take_the_expected_type")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
class Box<T>(public const value: T)
end
class Node<T>(public const value: T, public const next: Node<T>?)
end

local function boxes(): Box<Box<number?>>
    return Box(Box(nil))
end

local nodes: Node<number?> = Node(1, Node(nil, Node(2, nil)))
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// The expected type argument is an alias the solver has to expand before it can tell that `nothing` fits. A literal `nil`
// would wait for it anyway.
TEST_CASE_FIXTURE(ClassesFixture, "generic_constructor_call_waits_for_an_alias_in_the_expected_type")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
class Box<T>(public const value: T)
end
type Maybe<T> = Box<T> | nil

local nothing: nil = nil
local annotated: Box<Maybe<string>> = Box(nothing)
local nested: Maybe<Maybe<string>> = Box(nothing)
local function returned(): Maybe<Maybe<string>>
    return Box(nothing)
end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_constructor_calls_in_a_table_take_the_expected_type")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    CheckResult result = check(R"(
class Box<T>(public const value: T)
end

local function array(): { Box<number?> }
    return { Box(nil), Box(1) }
end

local function property(): { b: Box<number?> }
    return { b = Box(nil) }
end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "expected_type_fills_in_only_the_generics_of_the_called_function")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    // `holder` has already decided the `T` that `boxed` returns a `Box` of. `extra` has a generic that `Box` doesn't name.
    CheckResult result = check(R"(
class Box<T>
    public value: T
end

class Holder<T>
    public item: T
    public function boxed(self): Box<T>
        return Box { value = self.item }
    end
end

local function extra<T, U>(value: T, other: U): Box<T>
    return Box { value = value }
end

local holder: Holder<string> = Holder { item = "x" }
local right: Box<string> = holder:boxed()
local wide: Box<string | number> = extra("x", true)
local wrong: Box<number> = holder:boxed()
local mismatched: Box<number> = extra("x", true)
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);

    const TypeMismatch* method = get<TypeMismatch>(result.errors[0]);
    REQUIRE(method);
    CHECK_EQ("Box<number>", toString(method->wantedType));
    CHECK_EQ("Box<string>", toString(method->givenType));

    const TypeMismatch* argument = get<TypeMismatch>(result.errors[1]);
    REQUIRE(argument);
    CHECK_EQ("number", toString(argument->wantedType));
    CHECK_EQ("string", toString(argument->givenType));
}

// An expected type chooses `T` before the arguments are checked. The type checker has to reject each argument that
// doesn't fit it.
TEST_CASE_FIXTURE(ClassesFixture, "generic_constructor_checks_every_argument_against_the_expected_type")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuauRelaxConstraintOrderingForFunctionCheck, true},
    };

    const std::string declarations = R"(
class Same<T>(public const a: T, public const b: T)
end
class Holder<T>(public const first: T?, public const second: T)
end
local function take(_value: Same<number | string>) end
local function take_holder(_value: Holder<number | string>) end
local function flag(): boolean
    return true
end
)";

    const char* rejected[] = {
        "take(Same(1, true))",
        "take(Same(1, flag()))",
        "take_holder(Holder(true, 1))",
        "local _x: Same<number | string> = Same(1, true)",
        "local _x: Same<number?> = Same(nil, 'x')",
        "local _x: { item: Same<number | string> } = { item = Same(1, true) }",
        "local function _f(): Same<number | string> return Same(1, true) end",
    };
    for (const char* code : rejected)
    {
        CAPTURE(code);
        CheckResult result = check(declarations + code);
        LUAU_REQUIRE_ERROR_COUNT(1, result);
    }

    CheckResult accepted = check(declarations + R"(
take(Same(1, "x"))
take_holder(Holder(nil, 1))
local _x: Same<number?> = Same(nil, 1)
)");
    LUAU_REQUIRE_NO_ERRORS(accepted);
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_constructor_call_takes_the_type_it_is_assigned_to")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuauRelaxConstraintOrderingForFunctionCheck, true},
    };

    const std::string declarations = R"(
type Cat = { kind: "cat", lives: number }
type Dog = { kind: "dog", name: string }
type Pet = Cat | Dog

class Box<T>(public const value: T)
end
class Owner
    public pet: Box<Pet>
    public spare: Box<Pet>?
    public function adopt(self)
        self.pet = Box({ kind = "cat", lives = 9 })
        if not self.spare then
            self.spare = Box({ kind = "dog", name = "x" })
        end
    end
end
type Shelter = { pet: Box<Pet>, inner: { pet: Box<Pet> }, [number]: Box<Pet> }
)";

    const char* accepted[] = {
        "local function _f(b: Box<Pet>) b = Box({ kind = 'dog', name = 'x' }) return b end",
        "local function _f(b: Box<Pet>) b = (Box({ kind = 'dog', name = 'x' })) return b end",
        "local function _f(b: Box<Pet>, n: number) n, b = 1, Box({ kind = 'dog', name = 'x' }) return b, n end",
        "local function _f(b: Box<Box<Pet>>) b = Box(Box({ kind = 'dog', name = 'x' })) return b end",
        "local function _f(s: Shelter) s.pet = Box({ kind = 'dog', name = 'x' }) end",
        "local function _f(s: Shelter) s['pet'] = Box({ kind = 'dog', name = 'x' }) end",
        "local function _f(s: Shelter) s.inner.pet = Box({ kind = 'dog', name = 'x' }) end",
        "local function _f(s: Shelter) s[1] = Box({ kind = 'dog', name = 'x' }) end",
        "local function _f(pets: { Box<Pet> }) pets[#pets + 1] = Box({ kind = 'dog', name = 'x' }) end",
        "local function _f(pets: { [string]: Box<Pet> }) pets.rex = Box({ kind = 'dog', name = 'x' }) end",
        "local function _f(o: Owner) o.pet, o.spare = Box({ kind = 'cat', lives = 1 }), Box({ kind = 'dog', name = 'x' }) end",
    };
    for (const char* code : accepted)
    {
        CAPTURE(code);
        CheckResult result = check(declarations + code);
        LUAU_REQUIRE_NO_ERRORS(result);
    }

    const char* rejected[] = {
        "local function _f(b: Box<Pet>) b = Box({ kind = 'fish', lives = 9 }) return b end",
        "local function _f(s: Shelter) s.pet = Box({ kind = 'cat', lives = '9' }) end",
        "local function _f(s: Shelter) s[1] = Box({ kind = 'cat' }) end",
        "local function _f(o: Owner) o.pet = Box(true) end",
    };
    for (const char* code : rejected)
    {
        CAPTURE(code);
        CheckResult result = check(declarations + code);
        LUAU_REQUIRE_ERROR_COUNT(1, result);
    }
}

// The type on the left isn't declared in these assignments. The call has to infer `T` without waiting for a type that
// depends on the call.
TEST_CASE_FIXTURE(ClassesFixture, "generic_constructor_call_assigned_to_an_undeclared_type_infers_its_own")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
        {FFlag::LuauRelaxConstraintOrderingForFunctionCheck, true},
    };

    CheckResult result = check(R"(
class Box<T>(public const value: T)
end

local created = {}
created.box = Box("x")
local made = created.box

local function fill(target)
    target.box = Box(1)
    return target.box
end

local node = { next = nil :: any }
for _ = 1, 3 do
    node.next = Box(node)
    node = node.next.value
end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Box<string>", toString(requireType("made")));
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_constructor_call_picks_the_union_member_that_fits")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    auto result = check(R"(
class Box<T>(public const value: T)
end
class Pair<A, B>(public const first: A, public const second: B)
end

type Thing = { path: string }
type Cat = { kind: "cat", lives: number }
type Dog = { kind: "dog", name: string }

local function returned(): Box<Thing?> | Box<string>
    return Box(nil)
end

local function f(_box: Box<Cat> | Box<Dog>) end
f(Box({ kind = "cat", lives = 9 }))
f(Box({ kind = "dog", name = "Rex" }))

local _nested: Box<Box<Cat> | Box<Dog>> = Box(Box({ kind = "dog", name = "Rex" }))
local _outer: Box<Box<Cat>> | Box<Box<Dog>> = Box(Box({ kind = "dog", name = "Rex" }))
local _pair: Pair<number, string> | Pair<string, number> = Pair("a", 1)
local _constant: Box<number> | Box<string> = Box("a")
local _singleton: Box<"a"> | Box<"b"> = Box("b")
local _both_fit: Box<string?> | Box<string> = Box("a")
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_constructor_call_that_fits_no_union_member_is_an_error")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    // Each argument of `Pair(1, 2)` fits a member, but no member takes both.
    auto result = check(R"(
class Box<T>(public const value: T)
end
class Pair<A, B>(public const first: A, public const second: B)
end
type Cat = { kind: "cat", lives: number }
type Dog = { kind: "dog", name: string }

local _neither: Box<number> | Box<string> = Box(true)
local _mixed: Pair<number, string> | Pair<string, number> = Pair(1, 2)
local _record: Box<Cat> | Box<Dog> = Box({ kind = "cat", name = "Rex" })
    )");

    std::set<unsigned> lines;
    for (const TypeError& error : result.errors)
        lines.insert(error.location.begin.line);
    CHECK(lines == std::set<unsigned>{8, 9, 10});
}

TEST_CASE_FIXTURE(ClassesFixture, "callback_returns_take_the_expected_type")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    auto result = check(R"(
class Box<T>(public const value: T)
end
type Num = string | number

local function run(_cb: () -> Box<Num>) end
local flag: boolean = true
run(function()
    return Box("x")
end)
run(function()
    if flag then
        return Box("x")
    end
    return Box(1)
end)

local function nested(_cb: () -> () -> Box<Num>) end
nested(function()
    return function()
        return Box("x")
    end
end)

local function in_table(_cb: () -> { make: () -> Box<Num> }) end
in_table(function()
    return { make = function() return Box("x") end }
end)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "wrong_callback_returns_are_errors")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    auto result = check(R"(
class Box<T>(public const value: T)
end
type Num = string | number

local function run(_cb: () -> Box<Num>) end
run(function()
    return Box(true)
end)

local function nested(_cb: () -> () -> Box<Num>) end
nested(function()
    return function()
        return Box(true)
    end
end)
    )");

    std::set<unsigned> lines;
    for (const TypeError& error : result.errors)
        lines.insert(error.location.begin.line);
    CHECK(lines == std::set<unsigned>{7, 13});
}

TEST_CASE_FIXTURE(ClassesFixture, "expected_type_reaches_a_generic_nested_in_the_returned_type")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    auto result = check(R"(
class Box<T>(public const value: T)
end
class Pair<A, B>(public const first: A, public const second: B)
end
type Num = string | number
type Cat = { kind: "cat", lives: number }
type Dog = { kind: "dog", name: string }

local function list<T>(item: T): Box<{ T }>
    return Box({ item })
end
local function plain<T>(item: T): { T }
    return { item }
end
local function twice<T>(item: T): Box<Box<T>>
    return Box(Box(item))
end
local function pair<A, B>(first: A, second: B): Pair<{ A }, { [string]: B }>
    return Pair({ first }, { key = second })
end
local function maybe<T>(item: T): Box<T?>
    return Box(item)
end

local _list: Box<{ Num }> = list("x")
local _plain: { Num } = plain("x")
local _twice: Box<Box<Num>> = twice("x")
local _pair: Pair<{ Num }, { [string]: boolean | Num }> = pair("x", 1)
local _records: Box<{ Cat | Dog }> = list({ kind = "cat", lives = 9 })

-- `Box<T?>` is a `Box<string?>` when `T` is `string` and when it's `string?`
local _present: Box<string?> = maybe("x")
local _missing: Box<string?> = maybe(nil)
local _constant: Box<"a"?> = maybe("a")
local _record: Box<(Cat | Dog)?> = maybe({ kind = "cat", lives = 9 })
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(ClassesFixture, "wrong_arguments_for_a_generic_nested_in_the_returned_type_are_errors")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    auto result = check(R"(
class Box<T>(public const value: T)
end
type Num = string | number

local function list<T>(item: T): Box<{ T }>
    return Box({ item })
end
local function both<T>(first: T, second: T): Box<{ T }>
    return Box({ first, second })
end
local function maybe<T>(item: T): Box<T?>
    return Box(item)
end

local _list: Box<{ Num }> = list(true)
local _both: Box<{ Num }> = both("x", true)
local _explicit: Box<{ Num }> = list<<string>>("x")
local _maybe: Box<string?> = maybe(true)
    )");

    std::set<unsigned> lines;
    for (const TypeError& error : result.errors)
        lines.insert(error.location.begin.line);
    CHECK(lines == std::set<unsigned>{15, 16, 17, 18});
}

TEST_CASE_FIXTURE(ClassesFixture, "unannotated_parameter_does_not_pick_a_union_member")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    // Picking `Box<number>` would report the call and not the annotation
    auto result = check(R"(
class Box<T>(public const value: T)
end

local function wrap(x)
    local b: Box<number> | Box<string> = Box(x)
    return b
end
wrap("x")
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(5, result.errors[0].location.begin.line);
}

TEST_CASE_FIXTURE(ClassesFixture, "generic_trait_takes_its_arguments_from_the_expected_type")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
    };

    auto result = check(R"(
trait Rule<T>
    expect function check(self, value: T): boolean
end
class Finder<T>(public const wanted: T) implements Rule<T>
    public function check(self, value: T): boolean
        return self.wanted == value
    end
end
type Num = string | number

local function apply(_rule: Rule<Num>) end
apply(Finder("x"))
local _rule: Rule<Num> = Finder("x")
local _wrong: Rule<Num> = Finder(true)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(14, result.errors[0].location.begin.line);
}

// The type has 2^24 paths through it because each level names the one below it twice
TEST_CASE_FIXTURE(ClassesFixture, "expected_type_of_a_call_visits_a_shared_type_once")
{
    ScopedFastFlag declare{FFlag::LuwuDeclareStatements, true};
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};

    std::string source = "type Actual0<T> = { value: T }\ntype Expected0 = { value: string }\n";
    for (int level = 1; level <= 24; ++level)
    {
        const std::string name = std::to_string(level);
        const std::string below = std::to_string(level - 1);
        source += "type Actual" + name + "<T> = { a: Actual" + below + "<T>, b: Actual" + below + "<T> }\n";
        source += "type Expected" + name + " = { a: Expected" + below + ", b: Expected" + below + " }\n";
    }
    source += "declare function build<T>(value: T): Actual24<T>\n";
    source += "local _built: Expected24 = build('a')\n";

    LUAU_REQUIRE_NO_ERRORS(check(source));
}

// Every type names every other. An inner result is different on each path and only the visit limit ends the match.
TEST_CASE_FIXTURE(ClassesFixture, "expected_type_of_a_call_with_types_that_all_name_each_other")
{
    ScopedFastFlag generics{FFlag::LuwuGenericNominals, true};

    const int count = 14;
    std::string source;
    for (const std::string prefix : {"Actual", "Expected"})
    {
        for (int type = 0; type < count; ++type)
        {
            source += "type " + prefix + std::to_string(type) + "<T> = { value: T";
            for (int field = 0; field < count; ++field)
                source += ", f" + std::to_string(field) + ": " + prefix + std::to_string(field) + "<T>";
            source += " }\n";
        }
    }
    source += "local function build<T>(value: T): Actual0<T> return nil :: any end\n";
    source += "local _built: Expected0<string> = build('a')\n";

    LUAU_REQUIRE_NO_ERRORS(check(source));
}

TEST_CASE_FIXTURE(ClassesFixture, "alias_of_a_generic_class_keeps_its_type_arguments")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuGenericNominals, true},
    };

    auto result = check(R"(
class Box<T>(public const value: T)
end
class Pair<A, B>(public const first: A, public const second: B)
end
type Wrap<T> = Box<T?>
type OrNumber<T> = Box<T | number>
type Many<T> = Box<{ T }>
type Swap<A, B> = Pair<B, A>

local function read(wrap: Wrap<string>, either: OrNumber<string>, many: Many<string>, swapped: Swap<string, number>)
    return wrap.value, either.value, many.value, swapped.first
end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    const FunctionType* read = get<FunctionType>(requireType("read"));
    REQUIRE(read);
    CHECK_EQ("string?, number | string, {string}, number", toString(read->retTypes));
}

// Luwu Traits (rfcs/classes/traits.md): a trait's functions use its private members on any value implementing it
TEST_CASE_FIXTURE(ClassesFixture, "trait_code_reads_the_traits_private_members_on_other_classes")
{
    ScopedFastFlag sff{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Ranked
            private function rank(self): number
                return 1
            end
            public function outranks_custom(self, other: Custom): boolean
                return self:rank() > other:rank()
            end
            public function secret_of(self, other: Custom): number
                return other.secret
            end
        end
        class Custom(public level: number, private secret: number) implements Ranked
        end
        class Deadline(public level: number) implements Ranked
            public function steal(self, other: Custom): number
                return other:rank()
            end
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);

    const PrivatePropertyAccess* field = get<PrivatePropertyAccess>(result.errors[0]);
    REQUIRE(field);
    CHECK(field->key == "secret");
    CHECK(result.errors[0].location.begin.line == 9);

    const PrivatePropertyAccess* function = get<PrivatePropertyAccess>(result.errors[1]);
    REQUIRE(function);
    CHECK(function->key == "rank");
    CHECK(result.errors[1].location.begin.line == 16);
}

// Luwu Traits (rfcs/classes/traits.md): a trait's methods may be the only code that constructs a class
TEST_CASE_FIXTURE(ClassesFixture, "trait_method_calls_a_private_constructor")
{
    ScopedFastFlag sff{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        trait Connection
            public function connect(self, host: string): Connection
                return Open(host)
            end
        end
        class Closed implements Connection
            public function sneak(self): Connection
                return Open("sneaky")
            end
        end
        class Open private (public host: string) implements Connection
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<PrivateConstructorAccess>(result.errors[0]));
    CHECK(result.errors[0].location.begin.line == 8);
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): an enum's methods may be the only code that constructs a variant
TEST_CASE_FIXTURE(ClassesFixture, "enum_method_calls_a_variants_private_constructor")
{
    ScopedFastFlag sffs[]{
        {FFlag::LuwuTraits, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };

    CheckResult result = check(R"(
        enum Connection
            variant class Closed()
            end
            variant class Open private (public const host: string)
            end
            variant class Lost private (public const host: string)
            end
            function connect(self, host: string): Connection
                return Connection.Open(host)
            end
        end
        local opened = Connection.Open("outside")
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<UninstantiableClass>(result.errors[0]));
    CHECK(result.errors[0].location.begin.line == 6);
    CHECK(get<PrivateConstructorAccess>(result.errors[1]));
}

// Luwu Traits (rfcs/classes/traits.md): a field without an annotation takes the type its trait gives it, on objects and on
// the class's value
TEST_CASE_FIXTURE(ClassesFixture, "unannotated_shared_and_static_fields_take_the_type_of_the_trait")
{
    ScopedFastFlag sff{FFlag::LuwuTraits, true};

    CheckResult result = check(R"(
        type Mode = "Light" | "Dark"
        trait Theme
            expect const onobjects: Mode
            expect shared const onboth: Mode
            expect static const onclass: Mode
        end
        class Day implements Theme
            const onobjects = "Light"
            shared const onboth = "Light"
            static const onclass = "Light"
        end
        class Paint implements Theme
            const onobjects = "Blue"
            shared const onboth = "Blue"
            static const onclass = "Blue"
        end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    std::set<unsigned int> lines;
    for (const TypeError& error : result.errors)
        lines.insert(error.location.begin.line);
    CHECK(lines == std::set<unsigned int>{13, 14, 15});
}

TEST_CASE_FIXTURE(BuiltinsFixture, "a_declared_type_named_after_a_builtin_is_told_apart_from_it")
{
    ScopedFastFlag sff{FFlag::LuwuClasses, true};

    CheckResult result = check(R"(
        --!strict
        class string end
        const a: string = "x"
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    const std::string message = toString(result.errors[0]);
    CHECK_MESSAGE(message.find("the 'string' defined on line 3") != std::string::npos, message);
    CHECK_MESSAGE(message.find("the builtin 'string'") != std::string::npos, message);
}

TEST_SUITE_END();
