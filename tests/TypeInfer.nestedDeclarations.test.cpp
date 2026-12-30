// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details

// Luwu Nested Declarations (rfcs/nested-declarations.md): member types declared as table type entries, with dotted
// names and in class and trait bodies, and classes and traits declared in class and trait bodies

#include "ClassesFixture.h"
#include "Fixture.h"
#include "Typewriter.h"

#include "Luau/Error.h"
#include "Luau/Normalize.h"
#include "Luau/TypeUtils.h"
#include "Luau/UnifierSharedState.h"
#include "ScopedFlags.h"
#include "doctest.h"

#include <set>

using namespace Luau;

LUAU_FASTFLAG(LuwuDeclareStatements)
LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuTraits)
LUAU_FASTFLAG(LuwuDestructuring)
LUAU_FASTFLAG(LuwuGenericNominals)
LUAU_FASTFLAG(LuwuDefaultArguments)
LUAU_FASTFLAG(LuauAllowGlobalDeclarationToBeCalledClass)
LUAU_FASTFLAG(DebugLuwuNestedDeclarations)
LUAU_FASTFLAG(DebugLuwuTags)
LUAU_FASTFLAG(DebugLuwuClassesInFunctions)
LUAU_FASTFLAG(LuauExportValueSyntax)
LUAU_FASTFLAG(LuauExportValueTypecheck)

namespace
{

struct NestedDeclarationsFixture : ClassesFixture
{
    ScopedFastFlag flags[5]{
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuwuGenericNominals, true},
        // primary constructor parameter defaults
        {FFlag::LuwuDefaultArguments, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
    };
};

const char* const kTypewriterAfter = R"(
local unrelated = 1
print(unrelated + 1)
)";

} // namespace

TEST_SUITE_BEGIN("TypeInferNestedDeclarations");

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "dotted_members_and_entries")
{
    CheckResult result = check(R"(
export type Response =
    | Response.Success
    | Response.Failure

export type Response.Success = {
    type Animal = {
        name: string,
        age: number,
    },
    ok: true,
    content: { Animal },
}

export type Response.Failure = {
    type Reason =
        | "TooManyRequests"
        | "BraincellsAreMisaligned",
    ok: false,
    err: Reason,
}

local success: Response = { ok = true, content = { { name = "Nanuk", age = 3 } } }
local failure: Response = { ok = false, err = "TooManyRequests" }
local animal: Response.Success.Animal = { name = "Chimera", age = 2 }
local reason: Response.Failure.Reason = "Nope"
print(success, failure, animal, reason)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 25);
    CHECK(get<TypeMismatch>(result.errors[0]));
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "members_use_the_outer_types_generics")
{
    CheckResult result = check(R"(
type Result<T> = {
    type Ok = { ok: true, value: T },
    type Err = { ok: false, message: string },
    result: Ok | Err,
}

type Result.Pair<U> = { first: T, second: U }

local ok: Result<number>.Ok = { ok = true, value = 1 }
local pair: Result<string>.Pair<number> = { first = "a", second = 2 }
local wrong: Result<number>.Ok = { ok = true, value = "one" }
print(ok, pair, wrong)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 11);
    CHECK(get<TypeMismatch>(result.errors[0]));
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "entries_outside_an_alias_name_each_other")
{
    CheckResult result = check(R"(
local function f(point: { type Coordinate = number, x: Coordinate, y: Coordinate }): number
    return point.x + point.y
end
print(f({ x = 1, y = 2 }))
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "member_type_errors")
{
    CheckResult result = check(R"(
type Local = { type Entry = number, entry: Entry }
export type Local.Child = string
type Missing.Child = number
type Local.Entry = string
local nope: Local.Nope = 1
local entry: Local.Entry = 1
print(nope, entry)
    )");

    LUAU_REQUIRE_ERROR_COUNT(4, result);
    CHECK_EQ(toString(result.errors[0]), "Export 'Local' too: an exported member type's outer type has to be exported");
    CHECK_EQ(toString(result.errors[1]), "Declare 'Missing' in this module to add 'Child' to it");
    CHECK(get<DuplicateTypeDefinition>(result.errors[2]));
    const UnknownSymbol* unknown = get<UnknownSymbol>(result.errors[3]);
    REQUIRE(unknown);
    CHECK(unknown->qualifier == UnknownSymbol::Qualifier::NoMemberType);
    CHECK_EQ(unknown->name, "Local.Nope");
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "a_module_exports_member_types_by_their_qualified_names")
{
    // `export class` exports the class value, so the module needs no `return`
    ScopedFastFlag exportValues[2]{{FFlag::LuauExportValueSyntax, true}, {FFlag::LuauExportValueTypecheck, true}};

    fileResolver.source["game/A"] = R"(
export type Response = { export type Animal = { name: string }, content: { Animal } }
export type Response.Failure = { err: string }
type Response.Hidden = number
export class Player
    public type UserId = number
    private type Gold = number
    public class Node
        public type Id = string
    end
end
    )";

    fileResolver.source["game/B"] = R"(
local A = require(game.A)
local animal: A.Response.Animal = { name = "Nanuk" }
local failure: A.Response.Failure = { err = "x" }
local id: A.Player.UserId = 1
local nodeId: A.Player.Node.Id = "n"
local hidden: A.Response.Hidden = 1
local gold: A.Player.Gold = 1
print(animal, failure, id, nodeId, hidden, gold)
    )";

    CheckResult result = getFrontend().check("game/B");
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 6);
    CHECK_EQ(result.errors[1].location.begin.line, 7);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "class_member_types")
{
    CheckResult result = check(R"(
class Player(
    public const id: Self.UserId,
    private gold: Self.Gold = 0
)
    public type UserId = number
    private type Gold = number
    public type Inventory = {
        type Slot = {
            item: string,
            count: number,
        },
        slots: { Slot },
    }

    public inventory: Self.Inventory = { slots = {} }

    public function rich(self): Self.Gold
        local gold: Self.Gold = self.gold
        return gold
    end

    public function bare(self): Gold
        return "gold"
    end
end

local players_by_id: { [Player.UserId]: Player } = {}
local slot: Player.Inventory.Slot = { item = "sword", count = 1 }
local gold: Player.Gold = 1
print(players_by_id, slot, gold)
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    // `Gold` alone is the member type in the body
    CHECK(get<TypeMismatch>(result.errors[0]));
    const UnknownSymbol* privateGold = get<UnknownSymbol>(result.errors[1]);
    REQUIRE(privateGold);
    CHECK(privateGold->qualifier == UnknownSymbol::Qualifier::PrivateMemberType);
    CHECK_EQ(toString(result.errors[1]), "Type 'Player.Gold' is private to 'Player'; only code in 'Player' can name it");
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "generic_class_member_types")
{
    CheckResult result = check(R"(
class Box<T>
    public type Item = { inner: T }
    public item: Self.Item? = nil
end

local item: Box<number>.Item = { inner = 1 }
local wrong: Box<number>.Item = { inner = "no" }
print(item, wrong)
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 7);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "trait_member_types_by_placement")
{
    CheckResult result = check(R"(
trait Health
    type Points = number
    static type Max = number
    shared type Regen = number
    function heal(self, points: Self.Points) end
end

class Npc implements Health
    hp: Npc.Max = 100
    function regen(self): Self.Regen
        return 1
    end
end

local points: Health.Points = 1
local max: Npc.Max = 1
local regen: Npc.Regen = 1
local own: Npc.Points = 1
print(points, max, regen, own)
    )");

    // `own` keeps `Points` on the trait
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 18);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "nested_classes")
{
    CheckResult result = check(R"(
class List
    public class Node
        public value: number
        public next: List.Node?
    end

    private class Cache(private size: number)
        public function sizeof(list: List): number
            return list.count
        end
    end

    private count = 0
    public head: List.Node? = nil

    public function push(self, value: number)
        self.head = List.Node { value = value, next = self.head }
        self.count += 1
    end

    public function cached(n: number): number
        return List.Cache(n).size
    end
end

local node: List.Node = List.Node { value = 1, next = nil }
local value: number = node.value
local cache = List.Cache
local fromObject = List().Node
print(value, cache, fromObject)
    )");

    // private means private: neither the nested class nor the outer one reads the other's private fields
    LUAU_REQUIRE_ERROR_COUNT(4, result);
    CHECK_EQ(toString(result.errors[0]), "Field 'count' of class 'List' is private; accessing it here will raise a runtime error");
    CHECK_EQ(toString(result.errors[1]), "Field 'size' of class 'Cache' is private; accessing it here will raise a runtime error");
    CHECK_EQ(toString(result.errors[2]), "Class 'Cache' of class 'List' is private; using it here will raise a runtime error");
    CHECK_EQ(result.errors[3].location.begin.line, 29);
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): a nested class's type prints its name without the path, and the
// path is kept for code written for it
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "nested_classes_print_their_name_without_the_path")
{
    CheckResult result = check(R"(
class List
    class Node(public value: number)
    end
end

local node = List.Node(5)
local s: string = node
local k: string = List.Node
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    for (const TypeError& error : result.errors)
    {
        CHECK(get<TypeMismatch>(error));
        const std::string message = toString(error);
        CHECK(message.find("Node") != std::string::npos);
        CHECK(message.find("List.Node") == std::string::npos);
    }

    TypeId nodeType = requireType("node");
    const ExternType* node = get<ExternType>(follow(nodeType));
    REQUIRE(node);
    CHECK_EQ(node->name, "Node");
    CHECK_EQ(nominalPath(*node), "List.Node");
    CHECK(luwuNominalCheckSuggestion(*node, /* isTrait= */ false).find("class.isinstance(value, List.Node)") != std::string::npos);
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): `own const Name = class GroupName` only names the member that holds
// a nested class. The class's name is the one written after `class`.
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "nested_classes_under_another_member_name")
{
    CheckResult result = check(R"(
trait Group
    own const Name = class GroupName(public value: number)
    end
end

local named: Group.Name = Group.Name(5)
local value: number = named.value
local s: string = named
local unknown = Group.GroupName
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK(toString(result.errors[0]).find("GroupName") != std::string::npos);
    CHECK_EQ(result.errors[1].location.begin.line, 9);

    const ExternType* named = get<ExternType>(follow(requireType("named")));
    REQUIRE(named);
    CHECK_EQ(named->name, "GroupName");
    CHECK_EQ(nominalPath(*named), "Group.Name");
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): a nested class with a written placement and no `const` can be
// reassigned, with a value of its type
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "nested_classes_with_a_placement_are_mutable")
{
    CheckResult result = check(R"(
trait Dad
    own class Child(name) end
    class Pinned end
end

Dad.Child = Dad.Child
Dad.Pinned = Dad.Pinned
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 7);
    CHECK_EQ(result.errors[1].location.begin.line, 7);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "nested_classes_by_placement")
{
    CheckResult result = check(R"(
trait Health
    class Owned end
    static class Points(public n: number) end
    shared class Regen end
    inherit(classes) class ForClasses end
    inherit(traits) class ForTraits end
end

trait Armor needs Health end

class Npc implements Health, Armor
    function make(): Self.Points
        return Self.Points(1)
    end
end

class Box
    static class Lid end
    inherit(objects) class Seen end
end

local points: Npc.Points = Npc.Points(3)
local n: number = points.n
local regen = Npc().Regen
local forClasses = Npc.ForClasses
local forTraits = Armor.ForTraits
local lid = Box.Lid
local seen = Box().Seen
print(n, regen, forClasses, forTraits, lid, seen)

local _ = Npc.Owned
local _ = Npc().Points
local _ = Health.ForClasses
local _ = Health.ForTraits
local _ = Box().Lid
local _ = Box.Seen
    )");

    // each placement is read where a const field with it is: `own` stays on the trait
    LUAU_REQUIRE_ERROR_COUNT(6, result);
    for (size_t i = 0; i < 6; ++i)
        CHECK_EQ(result.errors[i].location.begin.line, 31 + i);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "a_class_overrides_a_traits_nested_class")
{
    CheckResult result = check(R"(
trait Health
    static class Points(public n: number) end
end

class Elite implements Health
    static class Points(public label: string) end
end

local points: Elite.Points = Elite.Points("gold")
local label: string = points.label
print(label)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "nested_classes_use_the_outer_classes_generics")
{
    CheckResult result = check(R"(
class List<T>
    public class Node(public value: T, public next: List<T>.Node?)
        public function get(self): T
            return self.value
        end
    end

    -- its own `T` shadows the list's
    public class Shadow<T>(public other: T)
    end

    public head: Self.Node? = nil

    public function push(self, value: T)
        self.head = List.Node(value, self.head)
    end
end

local node: List<number>.Node = List.Node(5, nil)
local value: number = node:get()
local wrongNode: List<number>.Node = List.Node("x", nil)
local shadow: List<number>.Shadow<string> = List.Shadow("str")
local wrongShadow: List<number>.Shadow<string> = List.Shadow(1)
local unapplied: List.Node = node
print(value, wrongNode, shadow, wrongShadow, unapplied)
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ(result.errors[0].location.begin.line, 21);
    CHECK_EQ(result.errors[1].location.begin.line, 23);
    CHECK(get<IncorrectGenericParameterCount>(result.errors[2]));
}

TEST_CASE_FIXTURE(BuiltinsFixture, "class_parent_and_children_are_declared")
{
    ScopedFastFlag flags[5]{
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuDeclareStatements, true},
    };

    CheckResult result = check(R"(
class List
    class Node end
end
local parent: (class | trait)? = class.parent(List.Node)
local children: { class | trait } = class.children(List, true)
local path: class.Path = class.path(List.Node)
local classes: { class | trait } = path.classes
local names: { string } = path.names
print(parent, children, tostring(path), classes, names)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): `class.Path` is written with `class type`, so without declare
// statements the library leaves out `path` and still loads
TEST_CASE_FIXTURE(BuiltinsFixture, "class_parent_is_declared_without_declare_statements")
{
    ScopedFastFlag flags[5]{
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::LuwuDeclareStatements, false},
    };

    CheckResult result = check(R"(
class List
    class Node end
end
local parent: (class | trait)? = class.parent(List.Node)
local children: { class | trait } = class.children(List, true)
print(parent, children)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu Tags (rfcs/tags.md): a bodyless tag has a parent and a name, like a class
TEST_CASE_FIXTURE(BuiltinsFixture, "class_parent_and_name_take_tags")
{
    ScopedFastFlag flags[]{
        {FFlag::LuwuClasses, true},
        {FFlag::LuwuTraits, true},
        {FFlag::LuauAllowGlobalDeclarationToBeCalledClass, true},
        {FFlag::DebugLuwuNestedDeclarations, true},
        {FFlag::DebugLuwuTags, true},
    };

    CheckResult result = check(R"(
enum Status
    tag Working
end
local parent: (class | trait)? = class.parent(Status.Working)
local name: string = class.name(Status.Working)
local children: { class | trait | tag } = class.children(Status)
print(parent, name, children)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu Tags (rfcs/tags.md)
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "tags_are_named_by_scope")
{
    ScopedFastFlag tags{FFlag::DebugLuwuTags, true};

    LUAU_REQUIRE_NO_ERRORS(check(R"(
trait Status
    associated enum Markers
        trait Blocked end
        trait Complete end
    end
    variant enum WaitingOn needs Markers.Blocked
        associated tag Manager, Director
        type Whom = Manager | Director
        variant tag Approval(who: Whom)
    end
    variant tag Finished, WasAlreadyDone implements Markers.Complete

    function next(self): WaitingOn
        return WaitingOn.Approval(WaitingOn.Director)
    end
end
const complete: Status.Markers.Complete = Status.Finished
const alsoComplete: Status.Markers.Complete = Status.WasAlreadyDone
const blocked: Status.Markers.Blocked = Status.Finished:next()
    )"));
}

// Luwu Tags (rfcs/tags.md): one error per trait whose fields a tag without a class would need, given or expected
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "a_tag_cannot_implement_a_trait_with_fields")
{
    ScopedFastFlag tags{FFlag::DebugLuwuTags, true};

    CheckResult result = check(R"(
trait Correspondence
    expect id: string
    expect sender: string
end
trait Counted
    count = 0
end
trait Named
    shared label = "name"
end
tag InstantMessage implements Correspondence
tag One implements Counted
tag Two implements Named
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 11);
    CHECK_EQ(result.errors[1].location.begin.line, 12);
    CHECK(toString(result.errors[0]).find("it cannot have fields") != std::string::npos);
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): a declared trait in a definition file holds nested classes, which
// are its members and member types
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "declared_traits_hold_nested_classes")
{
    ScopedFastFlag declareStatements{FFlag::LuwuDeclareStatements, true};

    LoadDefinitionFileResult loaded = loadDefinition(R"(
declare trait Failure
    class Context<T = unknown>
        public const value: T?
    end
    class NotFound<T = unknown>(public const context = Failure.Context<T>?, public const message = string?)
        public function __tostring(self): string
    end
end
    )");
    REQUIRE(loaded.success);

    CheckResult result = check(R"(
local missing: Failure.NotFound<number> = Failure.NotFound(Failure.Context { value = 5 }, "gone")
local value: number? = missing.context and missing.context.value
local s: string = missing
    )");

    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK(get<TypeMismatch>(result.errors[0]));
    CHECK_EQ(result.errors[0].location.begin.line, 3);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "typing_nested_declarations")
{
    checkTypewriting(*this, "", "type Response = {\n    type Animal = { name: string },\n    content: { Animal },\n}", kTypewriterAfter);
    checkTypewriting(*this, "type Response = { ok: boolean }\n", "type Response.Success = { ok: true }", kTypewriterAfter);
    checkTypewriting(*this, "type Response = { type Item = number, value: Item }\n", "local r: Response.Item = 1", kTypewriterAfter);
    // a block's `end` is stepped over only after a line of its body (Typewriter.cpp), so each nested class has one
    checkTypewriting(
        *this,
        "",
        "class List\n    public type Value = number\n    public class Node(public value: List.Value)\n        public label = \"\"\n    end\nend",
        kTypewriterAfter
    );
    checkTypewriting(
        *this, "", "trait Shape\n    static type Area = number\n    class Point(x: number)\n        label = \"\"\n    end\nend", kTypewriterAfter
    );
    checkTypewriting(
        *this, "", "trait Shape\n    inherit(classes) class Point(x: number)\n        label = \"\"\n    end\nend", kTypewriterAfter
    );
    checkTypewriting(
        *this, "", "trait Shape\n    own const Point = class ShapePoint(x: number)\n        label = \"\"\n    end\nend", kTypewriterAfter
    );
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): a class implementing a nested trait gets the members of the
// traits it needs
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "nested_traits_need_their_outer_trait")
{
    CheckResult result = check(R"(
trait Shape
    function describe(self): string
        return "shape"
    end

    trait Polygon needs Shape
        class Triangle implements Shape.Polygon end
    end
end

local label: string = Shape.Polygon.Triangle():describe()
print(label)
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu Enums (rfcs/nested-declarations.md): an enum is a trait its variants implement, and a variant enum or trait
// needs it
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "variants_implement_their_enum")
{
    CheckResult result = check(R"(
enum Shape
    expect name: string

    function describe(self): string
        return `shape {self.name}`
    end

    variant class Circle(radius: number)
        name = "circle"
    end

    variant enum Polygon
        class Triangle
            name = "triangle"
        end
    end

    associated class Helper end
end

trait Error
    associated enum Blame end
    variant class NotFound(path: string) end
end

local shapes: { Shape } = { Shape.Circle(1), Shape.Polygon.Triangle() }
local label: string = shapes[1]:describe()
local error: Error = Error.NotFound("a.txt")
print(label, error, Shape.Helper())
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

// Luwu Enums (rfcs/nested-declarations.md): a check that rules out variants of an enum leaves the union of the others
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "a_failed_check_leaves_the_other_variants")
{
    ScopedFastFlag exportFlags[]{{FFlag::LuauExportValueSyntax, true}, {FFlag::LuauExportValueTypecheck, true}};

    const std::string shape = R"(
export enum Shape
    function describe(self): string
        return "shape"
    end

    class Circle
        radius: number
    end

    class Square
        side: number
    end

    enum Polygon
        class Triangle
            base: number
        end

        class Hexagon
            side: number
        end
    end
end
)";

    const std::string uses = R"(
function left_over(shape: Shape): number
    if class.isinstance(shape, Shape.Circle) then
        return shape.radius
    elseif class.isinstance(shape, Shape.Polygon.Triangle) then
        return shape.base
    end

    print(shape:describe())
    local rest: Shape.Square | Shape.Polygon.Hexagon = shape
    return rest.side + shape.side
end

function every_variant(shape: Shape): number
    if class.isinstance(shape, Shape.Circle) then
        return 1
    elseif class.isinstance(shape, Shape.Square) then
        return 2
    elseif class.implements(shape, Shape.Polygon) then
        return 3
    end

    local none_left: never = shape
    return none_left
end

function in_a_field(holder: { shape: Shape? }): number
    if not holder.shape or class.implements(holder.shape, Shape.Polygon) or class.isinstance(holder.shape, Shape.Circle) then
        return 0
    end
    return holder.shape.side
end

function joined(shape: Shape): { Shape }
    if class.isinstance(shape, Shape.Circle) then
        print(shape.radius)
    end
    return { shape }
end

function as_union(shapes: { Shape }): { Shape.Circle | Shape.Square | Shape.Polygon }
    return shapes
end
)";

    LUAU_REQUIRE_NO_ERRORS(check(shape + uses));

    // the variants of an enum from another module
    fileResolver.source["game/Shape"] = shape;
    fileResolver.source["game/Uses"] = "local shapes = require(game.Shape)\nlocal Shape = shapes.Shape\ntype Shape = shapes.Shape\n" + std::string(R"(
function left_over(shape: Shape): number
    if class.isinstance(shape, Shape.Circle) then
        return shape.radius
    elseif class.implements(shape, Shape.Polygon) then
        return 0
    end
    return shape.side
end
)");
    LUAU_REQUIRE_NO_ERRORS(getFrontend().check("game/Uses"));
}

// Luwu Enums (rfcs/nested-declarations.md): a variant of a generic enum takes the parameters it uses, and is the enum for
// every argument of the others
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "variants_of_a_generic_enum_take_the_parameters_they_use")
{
    ScopedFastFlag exportFlags[]{{FFlag::LuauExportValueSyntax, true}, {FFlag::LuauExportValueTypecheck, true}};

    const std::string outcome = R"(
export enum Outcome<T, E>
    function label(self): string
        return "outcome"
    end

    class Good(value: T) end
    class Bad(reason: E) end
    class Pending end
end
)";

    const std::string uses = R"(
local good = Outcome.Good(5)
local value: number = good.value
local annotated: Outcome.Good<number> = good
local by_path: Outcome<number, string>.Good = good
local bad_by_path: Outcome<number, string>.Bad = Outcome.Bad("offline")

local first: Outcome<number, string> = good
local second: Outcome<number, boolean> = good
local third: Outcome<number, string> = Outcome.Bad("offline")
local fourth: Outcome<number, string> = Outcome.Pending()

local function load(ready: boolean, broken: boolean): Outcome<number, string>
    if broken then
        return Outcome.Bad("broken")
    elseif not ready then
        return Outcome.Pending()
    end
    return Outcome.Good(1)
end

local function value_or<T, E>(outcome: Outcome<T, E>, default: T): T
    if class.isinstance(outcome, Outcome.Good) then
        return outcome.value
    end
    return default
end

local taken: number = value_or(load(true, false), 2)
local from_variant: number = value_or(good, 2)

local function left_over(outcome: Outcome<number, string>): string
    if class.isinstance(outcome, Outcome.Good) then
        local inner: number = outcome.value
        return tostring(inner)
    elseif class.isinstance(outcome, Outcome.Pending) then
        return outcome:label()
    end
    return outcome.reason
end

local function as_union(outcome: Outcome<number, string>): Outcome.Good<number> | Outcome.Bad<string> | Outcome.Pending
    return outcome
end
)";

    LUAU_REQUIRE_NO_ERRORS(check(outcome + uses));

    // the enum from another module
    fileResolver.source["game/Outcome"] = outcome;
    fileResolver.source["game/Uses"] = "local outcomes = require(game.Outcome)\nlocal Outcome = outcomes.Outcome\ntype Outcome<T, E> = outcomes.Outcome<T, E>\n" + std::string(R"(
local by_path: outcomes.Outcome<number, string>.Good = Outcome.Good(5)
local first: Outcome<number, string> = Outcome.Good(5)
local second: Outcome<number, string> = Outcome.Bad("offline")
local third: Outcome<number, string> = Outcome.Pending()

local function left_over(outcome: Outcome<number, string>): string
    if class.isinstance(outcome, Outcome.Good) then
        return tostring(outcome.value + 1)
    elseif class.isinstance(outcome, Outcome.Pending) then
        return outcome:label()
    end
    return outcome.reason
end
)");
    LUAU_REQUIRE_NO_ERRORS(getFrontend().check("game/Uses"));
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "an_enum_destructures_by_the_positions_of_its_variants")
{
    ScopedFastFlag destructuring{FFlag::LuwuDestructuring, true};

    CheckResult result = check(R"(
enum Outcome<T, E>
    class Good(public const value: T) end
    class Bad(public const reason: E, public const code: number) end
end

function read(outcome: Outcome<number, string>)
    const .(payload) = outcome
    const .(_, code) = outcome
    return payload
end
    )");

    // `Good` has no second position
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 8);
    CHECK(get<PositionalDestructuring>(result.errors[0]));
    CHECK_EQ(toString(requireType("read")), "(Outcome<number, string>) -> number | string");
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "a_generic_enum_can_be_a_variant_of_a_generic_enum")
{
    CheckResult result = check(R"(
enum Outcome<T, E>
    class Good(value: T) end

    enum Failure
        class Refused(reason: E) end
        class TimedOut end
    end
end

local refused: Outcome<number, string> = Outcome.Failure.Refused("no")
local timed_out: Outcome<number, string> = Outcome.Failure.TimedOut()
local failure: Outcome<number, string>.Failure = Outcome.Failure.Refused("no")

function reason_of(outcome: Outcome<number, string>): string
    if class.isinstance(outcome, Outcome.Failure.Refused) then
        return outcome.reason
    elseif class.implements(outcome, Outcome.Failure) then
        return "timed out"
    end
    return tostring(outcome.value + 1)
end

function value_of(outcome: Outcome<number, string>): number
    if class.isinstance(outcome, Outcome.Good) then
        return outcome.value
    elseif class.isinstance(outcome, Outcome.Failure.TimedOut) then
        return 0
    end
    return #outcome.reason
end
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "a_generic_enum_overlaps_its_variants")
{
    CheckResult result = check(R"(
enum Outcome<T, E>
    class Good(public const value: T) end
    enum Failure
        class Refused(public const reason: E) end
        class TimedOut end
    end
end

type Whole = Outcome<number, string>
type NumberGood = Outcome.Good<number>
type TextRefused = Outcome.Failure.Refused<string>
type TextGood = Outcome.Good<string>
    )");
    LUAU_REQUIRE_NO_ERRORS(result);

    TypeArena arena;
    UnifierSharedState state{&ice};
    Normalizer normalizer{&arena, getBuiltins(), NotNull{&state}, SolverMode::New};
    CHECK(normalizer.isIntersectionInhabited(requireTypeAlias("Whole"), requireTypeAlias("NumberGood")) == NormalizationResult::True);

    // `Outcome.Good` without type arguments, the type a class check tests for
    for (const char* name : {"NumberGood", "TextRefused"})
    {
        const ExternType* variant = get<ExternType>(follow(requireTypeAlias(name)));
        REQUIRE(variant);
        REQUIRE(variant->genericTemplate);
        CHECK(normalizer.isIntersectionInhabited(requireTypeAlias("Whole"), *variant->genericTemplate) == NormalizationResult::True);
        CHECK(normalizer.isIntersectionInhabited(*variant->genericTemplate, requireTypeAlias("Whole")) == NormalizationResult::True);
    }
    CHECK(normalizer.isIntersectionInhabited(requireTypeAlias("Whole"), requireTypeAlias("TextGood")) == NormalizationResult::False);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "a_variant_of_a_generic_enum_keeps_the_arguments_it_uses")
{
    CheckResult result = check(R"(
enum Outcome<T, E>
    class Good(value: T) end
    class Bad(reason: E) end
end

local good: Outcome.Good<number> = Outcome.Good(5)
local wrong_value: Outcome<string, string> = good
local bad: Outcome.Bad<string> = Outcome.Bad("offline")
local wrong_reason: Outcome<number, number> = bad
local too_many: Outcome.Good<number, string> = good
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK(result.errors[0].location.begin.line == 7);
    CHECK(result.errors[1].location.begin.line == 9);
    CHECK(get<IncorrectGenericParameterCount>(result.errors[2]));
}

// Luwu Enums (rfcs/nested-declarations.md): `Polygon` declares only variants. A failed check for it leaves the variants
// that nothing has checked yet.
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "a_missed_variant_is_left_after_an_enum_without_members")
{
    CheckResult result = check(R"(
enum Shape
    class Circle
        radius: number
    end

    class Square
        side: number
    end

    enum Polygon
        class Triangle
            base: number
        end
    end
end

function missed_square(shape: Shape): number
    if class.isinstance(shape, Shape.Circle) then
        return shape.radius
    elseif class.implements(shape, Shape.Polygon) then
        return 0
    end

    local none_left: never = shape
    return none_left
end

function after_or(shape: Shape): Shape.Circle?
    if class.isinstance(shape, Shape.Square) or class.implements(shape, Shape.Polygon) then
        return nil
    end

    local none_left: never = shape
    return shape
end

function every_variant(shape: Shape): number
    if class.isinstance(shape, Shape.Circle) or class.isinstance(shape, Shape.Square) then
        return 1
    elseif class.implements(shape, Shape.Polygon) then
        return 0
    end

    local none_left: never = shape
    return none_left
end
    )");

    // `none_left` is wrong in `missed_square` and `after_or`
    LUAU_REQUIRE_ERROR_COUNT(2, result);
    CHECK_EQ(result.errors[0].location.begin.line, 24);
    CHECK_EQ(result.errors[1].location.begin.line, 33);
}

// Luwu Enums (rfcs/nested-declarations.md): a type alias can name some of an enum's variants. It refuses the others.
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "an_alias_of_some_variants_refuses_the_others")
{
    CheckResult result = check(R"(
enum Shape
    class Circle
        radius: number
    end

    class Square
        side: number
    end

    class Dot
        size: number
    end
end

type Round = Shape.Circle | Shape.Dot

function area(round: Round): number
    if class.isinstance(round, Shape.Circle) then
        return round.radius
    elseif class.isinstance(round, Shape.Dot) then
        return round.size
    end

    local none_left: never = round
    return none_left
end

function missed_dot(round: Round): number
    if class.isinstance(round, Shape.Circle) then
        return round.radius
    end

    local none_left: never = round
    return none_left
end

function only_round(circle: Shape.Circle, square: Shape.Square, shape: Shape)
    area(circle)
    area(square)
    area(shape)
    if not class.isinstance(shape, Shape.Square) then
        area(shape)
    end
end
    )");

    // `none_left` in `missed_dot`, then `area(square)` and the first `area(shape)`
    std::set<unsigned> lines;
    for (const TypeError& error : result.errors)
        lines.insert(error.location.begin.line);
    CHECK_EQ(lines, std::set<unsigned>{33, 39, 40});
}

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): the expected type of a constructor call can be an alias of some of
// an enum's variants. The call takes those variants and refuses the others.
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "generic_constructor_call_takes_an_alias_of_some_variants")
{
    CheckResult result = check(R"(
enum Shape
    class Circle(public const radius: number) end
    class Square(public const side: number) end
    class Dot(public const size: number) end
end

type Round = Shape.Circle | Shape.Dot
class Box<T>(public const value: T) end
class Two<T>(public const first: T, public const second: T) end
type Holder = { round: Box<Round> }

local function take(_box: Box<Round>) end
local function take_two(_two: Two<Round>) end

local function allowed(holder: Holder): Box<Round>
    take(Box(Shape.Circle(1)))
    take_two(Two(Shape.Circle(1), Shape.Dot(1)))
    holder.round = Box(Shape.Dot(1))
    local _nested: Box<Box<Round>> = Box(Box(Shape.Circle(1)))
    return Box(Shape.Circle(1))
end

local function refused(holder: Holder, shape: Shape, any_shape: Box<Shape>): Box<Round>
    take(Box(Shape.Square(1)))
    take(Box(shape))
    take(any_shape)
    take_two(Two(Shape.Circle(1), Shape.Square(1)))
    holder.round = Box(Shape.Square(1))
    local _nested: Box<Box<Round>> = Box(Box(Shape.Square(1)))
    return Box(Shape.Square(1))
end
    )");

    // every line of `refused` is wrong
    std::set<unsigned> lines;
    for (const TypeError& error : result.errors)
        lines.insert(error.location.begin.line);
    CHECK(lines == std::set<unsigned>{24, 25, 26, 27, 28, 29, 30});
}

// Luwu Generic Nominals (rfcs/generics-on-extern-types.md): an enum's variants take their type arguments from the expected
// type in a callback's return and inside the type a function returns.
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "generic_enum_variants_take_the_expected_type")
{
    CheckResult result = check(R"(
enum Tree<T>
    class Leaf(public const value: T) end
    class Pair(public const left: T, public const right: T) end
end

local function run(_make: () -> Tree.Leaf<string | number>) end
local function list<T>(item: T): Tree.Leaf<{ T }>
    return Tree.Leaf({ item })
end

run(function()
    return Tree.Leaf("x")
end)
local _listed: Tree.Leaf<{ string | number }> = list("x")
local _pair: Tree.Pair<string | number> = Tree.Pair("x", 1)

run(function()
    return Tree.Leaf(true)
end)
local _wrong_list: Tree.Leaf<{ string | number }> = list(true)
local _wrong_pair: Tree.Pair<string | number> = Tree.Pair("x", true)
    )");

    std::set<unsigned> lines;
    for (const TypeError& error : result.errors)
        lines.insert(error.location.begin.line);
    CHECK(lines == std::set<unsigned>{18, 20, 21});
}

// Luwu Enums (rfcs/nested-declarations.md): any class can implement a variant trait. A check for one of those classes doesn't
// rule the trait out.
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "a_failed_check_keeps_an_open_variant")
{
    CheckResult result = check(R"(
enum Shape
    class Circle
        radius: number
    end

    trait Custom
        expect size: number
    end
end

class Blob implements Shape.Custom
    size: number
end

function check_blob(shape: Shape): number
    if class.isinstance(shape, Shape.Circle) or class.isinstance(shape, Blob) then
        return 0
    end

    local none_left: never = shape
    return shape.size
end
    )");

    // only `none_left` is wrong
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 20);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "a_variants_class_and_associated_declarations_are_not_the_enum")
{
    CheckResult result = check(R"(
enum Shape
    variant class Circle end
    variant enum Polygon
        class Triangle end
    end
    associated class Helper end
    associated trait Extra end
    associated enum Kind
        class Small end
    end
end

trait Marker end
class Tagged implements Marker end

local function draw(shape: Shape) return shape end
local function mark(marker: Marker) return marker end

draw(Shape.Circle())
draw(Shape.Polygon.Triangle())
mark(Tagged)

draw(Shape.Circle)
draw(Shape.Polygon)
draw(Shape.Polygon.Triangle)
draw(Shape.Helper())
draw(Shape.Helper)
draw(Shape.Extra)
draw(Shape.Kind)
draw(Shape.Kind.Small())
draw(Shape)
    )");

    LUAU_REQUIRE_ERROR_COUNT(9, result);
    for (size_t i = 0; i < 9; ++i)
        CHECK_EQ(result.errors[i].location.begin.line, 23 + i);
}

// `Shape` in a type is one of the variants. The enum itself is a `trait<Shape>`.
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "trait_of_an_enum_is_the_enum_itself")
{
    CheckResult result = check(R"(
enum Shape
    variant class Circle end
    variant enum Polygon
        class Triangle end
    end
    associated class Helper end
    associated enum Kind
        class Small end
    end
end

local function pick(which: trait<Shape>): trait<Shape> return which end

local itself: trait<Shape> = Shape
local polygon: trait<Shape.Polygon> = Shape.Polygon
local kind: trait<Shape.Kind> = Shape.Kind
local made: Shape = pick(Shape).Circle()

pick(Shape.Circle())
pick(Shape.Circle)
pick(Shape.Polygon)
pick(Shape.Helper)
pick(Shape.Kind)
local shape: Shape = Shape
local class_of: class<Shape> = Shape
    )");

    LUAU_REQUIRE_ERROR_COUNT(7, result);
    for (size_t i = 0; i < 7; ++i)
        CHECK_EQ(result.errors[i].location.begin.line, 19 + i);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "only_variants_implement_an_enum")
{
    CheckResult result = check(R"(
enum Shape
    expect name: string

    class Circle
        name = "circle"
    end

    class Square end
end

class Outside implements Shape
    name = "outside"
end

trait Reshaped needs Shape end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);

    // the variant that doesn't provide what the enum expects
    CHECK_EQ(result.errors[0].location.begin.line, 8);

    const EnumImplemented* outside = get<EnumImplemented>(result.errors[1]);
    REQUIRE(outside);
    CHECK_EQ(outside->user, "Outside");
    CHECK_EQ(outside->enumName, "Shape");
    CHECK_EQ(result.errors[1].location.begin.line, 11);

    const EnumImplemented* reshaped = get<EnumImplemented>(result.errors[2]);
    REQUIRE(reshaped);
    CHECK(reshaped->userIsTrait);
    CHECK_EQ(result.errors[2].location.begin.line, 15);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "a_variants_tag_singleton_and_associated_tags_are_not_the_enum")
{
    ScopedFastFlag tags{FFlag::DebugLuwuTags, true};

    CheckResult result = check(R"(
enum Job
    variant tag Idle
    variant tag Running(name: string)
    associated tag Note
    associated tag Memo(text: string)
end

local function show(job: Job) return job end

show(Job.Idle)
show(Job.Running("x"))

show(Job.Running)
show(Job.Note)
show(Job.Memo("x"))
show(Job.Memo)
    )");

    LUAU_REQUIRE_ERROR_COUNT(4, result);
    for (size_t i = 0; i < 4; ++i)
        CHECK_EQ(result.errors[i].location.begin.line, 13 + i);
    CHECK(toString(result.errors[0]).find("Call 'Running(...)'") != std::string::npos);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "trait_of_an_enum_refuses_its_tags")
{
    ScopedFastFlag tags{FFlag::DebugLuwuTags, true};

    CheckResult result = check(R"(
enum Job
    variant tag Idle
    variant tag Running(name: string)
end

local function pick(which: trait<Job>): trait<Job> return which end

local itself: trait<Job> = Job
local idle: Job = pick(Job).Idle

pick(Job.Idle)
pick(Job.Running("x"))
pick(Job.Running)
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    for (size_t i = 0; i < 3; ++i)
        CHECK_EQ(result.errors[i].location.begin.line, 11 + i);
}

// Luwu Tags (rfcs/tags.md): a tag as a default gives its enum too, and a comma list's tags all get its traits
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "a_default_that_is_a_tag_gives_its_enum")
{
    ScopedFastFlag tags{FFlag::DebugLuwuTags, true};

    CheckResult result = check(R"(
enum Status
    associated trait Complete end
    variant tag Todo
    variant tag Finished, Dropped implements Status.Complete

    function describe(self): string
        return "status"
    end
end

class Task(name: string, status = Status.Todo)
    function describe(self): string
        return self.status:describe()
    end
end

tag Boxed(status = Status.Todo)
local function update(status = Status.Todo)
    return status
end

local complete: { Status.Complete } = { Status.Finished, Status.Dropped }
local status = update(Status.Dropped)
print(complete, Task("a", Status.Finished), Boxed(Status.Dropped))
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Status", toString(requireType("status")));
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): a private nested class is for all code in the body it's declared
// in. The nested classes' private fields are still only for their own code.
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "private_nested_classes_are_readable_in_the_enclosing_body")
{
    CheckResult inside = check(R"(
trait Status
    private associated trait Ready end
    private associated class Key(public n: number, private secret: number) end
    public variant class Idle() implements Status.Ready
        public function key(): Status.Key
            return Status.Key(1, 2)
        end
    end
    public variant class Busy(public key = Status.Key(1, 2)) end
    public variant enum Waiting
        class Deep(key: Status.Key, count: Status.Count) end
    end
    private type Count = number
end
    )");
    LUAU_REQUIRE_NO_ERRORS(inside);

    CheckResult type = check(R"(
trait Status
    private associated class Key(public n: number) end
    public variant class Idle() end
end
class Outsider(key: Status.Key) implements Status end
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, type);
    CHECK(get<UnknownSymbol>(type.errors[0]));

    CheckResult outside = check(R"(
trait Status
    private associated class Key(public n: number, private secret: number) end
    private hidden: number = 1
    public variant class Idle()
        public function secret(): number
            return Status.Key(1, 2).secret
        end
        public function hidden_of(status: Status): number
            return status.hidden
        end
    end
    public function shown(self): number
        return self.hidden
    end
end
class Outsider() implements Status
    public function reach(): unknown
        return Status.Key
    end
end
print(Status.Key)
    )");
    LUAU_REQUIRE_ERROR_COUNT(4, outside);
    for (const TypeError& error : outside.errors)
        CHECK(get<PrivatePropertyAccess>(error));
}

// Luwu Enums (rfcs/nested-declarations.md): a field or parameter whose default is a variant can hold every variant
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "a_default_that_is_a_variant_gives_its_enum")
{
    CheckResult result = check(R"(
enum Status
    class Idle end
    class Failed(reason: string) end

    enum Waiting
        class Queued end
    end

    function describe(self): string
        return "status"
    end
end

class Task(name: string, status = Status.Idle())
    before = Status.Idle()
    shared latest = Status.Idle()
    shared const fixed = Status.Failed("fixed")

    function describe(self): string
        return self.status:describe()
    end
end

local ready: boolean = true
local function update(status = Status.Idle(), either = if ready then Status.Idle() else nil)
    return status, either
end

local task = Task("a", Status.Failed("b"))
task.before = Status.Failed("c")
Task.latest = Status.Waiting.Queued()
local reason: string = Task.fixed.reason
local status, either = update(Status.Failed("d"), Status.Failed("e"))

class Wait(state = Status.Waiting.Queued()) end
local waiting = Wait()
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
    CHECK_EQ("Status", toString(requireType("status")));
    CHECK_EQ("Status?", toString(requireType("either")));

    // a variant of a nested enum gives the nested one, and nothing else fits
    CheckResult wrong = check(R"(
enum Status
    class Idle end
    enum Waiting
        class Queued end
    end
end

class Wait(state = Status.Waiting.Queued()) end
class Task(status = Status.Idle()) end
local wait = Wait(Status.Idle())
local task = Task(1)
    )");

    LUAU_REQUIRE_ERROR_COUNT(2, wrong);
    CHECK_EQ(wrong.errors[0].location.begin.line, 10);
    CHECK_EQ(wrong.errors[1].location.begin.line, 11);
}

// Luwu Enums (rfcs/nested-declarations.md): `declare enum` gives the enum and its type, `enum type` the type alone
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "declared_enums_have_variants")
{
    ScopedFastFlag declareStatements{FFlag::LuwuDeclareStatements, true};

    CheckResult result = check(R"(
declare enum Shape
    function area(self): number
    class Circle(radius: number) end
    class Square(side: number) end
end
local shape: Shape = Shape.Circle(2)
local area: number = shape:area()
local value: trait<Shape> = Shape
    )");
    LUAU_REQUIRE_NO_ERRORS(result);

    // a name that isn't a variant, a wrong argument, and a class outside the enum
    CheckResult mistakes = check(R"(
declare enum Shape
    class Circle(radius: number) end
end
local missing = Shape.Circel(2)
local wrong = Shape.Circle("2")
class Blob implements Shape end
    )");
    LUAU_REQUIRE_ERROR_COUNT(3, mistakes);
    CHECK_EQ(mistakes.errors[0].location.begin.line, 4);
    CHECK_EQ(mistakes.errors[1].location.begin.line, 5);
    CHECK_EQ(mistakes.errors[2].location.begin.line, 6);

    CheckResult typeAlone = check(R"(
enum type Door
    class Open end
end
local function close(door: Door): Door.Open? return nil end
local door = Door
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, typeAlone);
    CHECK(get<UnknownSymbol>(typeAlone.errors[0]));
    CHECK_EQ(typeAlone.errors[0].location.begin.line, 5);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "typing_declared_enums")
{
    ScopedFastFlag declareStatements{FFlag::LuwuDeclareStatements, true};

    checkTypewriting(*this, "", "declare enum Shape\n    class Circle(radius: number)\n        label: string\n    end\nend", kTypewriterAfter);
    checkTypewriting(*this, "", "enum type Shape\n    class Circle(radius: number)\n        label: string\n    end\nend", kTypewriterAfter);
    checkTypewriting(*this, "", "export enum type Shape\n    class Circle(radius: number)\n        label: string\n    end\nend", kTypewriterAfter);
    checkTypewriting(*this, "", "declare enum type Shape\n    name: string\nend", kTypewriterAfter, {"the type alone"});
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "typing_enums")
{
    checkTypewriting(*this, "", "enum Shape\n    class Circle(radius: number)\n        label = \"\"\n    end\nend", kTypewriterAfter);
    checkTypewriting(
        *this, "", "trait Error\n    variant class NotFound(path: string)\n        label = \"\"\n    end\n    associated class Context end\nend", kTypewriterAfter
    );
    checkTypewriting(
        *this, "", "enum Shape\n    associated enum Kind\n        class Round\n            label = \"\"\n        end\n    end\n    variant class Circle end\nend", kTypewriterAfter
    );
}

// Luwu Nested Declarations (rfcs/nested-declarations.md): classes nested past the constraint generator's recursion limit
// are too complex to check, instead of overflowing the stack
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "deeply_nested_classes_are_too_complex")
{
    std::string source;
    const int depth = 400;
    for (int i = 1; i <= depth; ++i)
        source += format("%sclass C%d<X%d>\n    public type V%d = { number }\n", i == 1 ? "" : "public ", i, i, i);
    for (int i = 1; i <= depth; ++i)
        source += "end\n";

    CheckResult result = check(source);

    bool tooComplex = false;
    for (const TypeError& error : result.errors)
        tooComplex = tooComplex || get<CodeTooComplex>(error) != nullptr;
    CHECK(tooComplex);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "restated_constructor_field_is_inferred_from_a_call")
{
    // the field's type is still blocked on the call when the constructor's parameters become fields
    CheckResult result = check(R"(
        const function clamp(x: number): string
            return tostring(x)
        end

        class Size(scale: number)
            scale = clamp(scale)
        end

        const scale: string = Size(1).scale
    )");

    LUAU_REQUIRE_NO_ERRORS(result);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "objects_read_a_nested_class_that_shares_its_name_with_an_own_field")
{
    LUAU_REQUIRE_NO_ERRORS(check(R"(
trait T
    inherit(objects) class Inner(value: string) end
    own Inner = 9
end
class S implements T end
const value: string = S().Inner("a").value
const own: number = T.Inner
    )"));
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "declarations_are_named_by_scope_in_their_body")
{
    CheckResult result = check(R"(
trait Status
    associated enum Markers
        trait Complete end
        trait Blocked end
    end
    variant enum WaitingOn needs Markers.Blocked
        associated class Boss(name: string) end
        type Whom = Boss
        variant class Administration(who: Whom) end
    end
    variant class Finished implements Markers.Complete end

    function boss(self): WaitingOn.Boss
        return WaitingOn.Boss("vp")
    end
end

const complete: Status.Markers.Complete = Status.Finished {}
const blocked: Status.Markers.Blocked = Status.WaitingOn.Administration(Status.WaitingOn.Boss("a"))
const done = Status.Finished {}
const name: string = done:boss().name
    )");
    LUAU_REQUIRE_NO_ERRORS(result);

    CheckResult outside = check(R"(
trait Status
    associated trait Complete end
end
class Task implements Complete end
    )");
    LUAU_REQUIRE_ERROR_COUNT(1, outside);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "a_declaration_named_by_scope_hides_the_modules")
{
    CheckResult result = check(R"(
type Item = string
class Node(public n: number) end
class List<T>(public head: Node? = nil)
    public class Node(public value: T, public next: Node?) end
    public type Item = { value: T }

    public function push(self, value: T): Item
        self.head = Node(value, self.head)
        return { value = value }
    end
end

const list: List<boolean> = List()
const item: { value: boolean } = list:push(true)
const outer: Item = "text"
const n: number = Node(1).n
    )");
    LUAU_REQUIRE_NO_ERRORS(result);

    // a declaration with the class's name
    LUAU_REQUIRE_NO_ERRORS(check(R"(
trait Status
    associated class Status(n: number) end
    function make(self): Status
        return Status(3)
    end
end
class Task implements Status end
const n: number = Task():make().n
    )"));
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "misspelled_paths_in_trait_lists_are_reported")
{
    CheckResult result = check(R"(
trait Status
    associated enum Markers
        trait Complete end
    end
    associated class A implements Markers.Compleet end
    associated class B implements Markerz.Complete end
end
class C implements Status.Markers.Compleet end
    )");

    LUAU_REQUIRE_ERROR_COUNT(3, result);
    const UnknownSymbol* member = get<UnknownSymbol>(result.errors[0]);
    REQUIRE(member);
    CHECK(member->qualifier == UnknownSymbol::Qualifier::NoMemberType);
    CHECK_EQ(member->module, "Status.Markers");
    CHECK_EQ(member->member, "Compleet");
    const UnknownSymbol* root = get<UnknownSymbol>(result.errors[1]);
    REQUIRE(root);
    CHECK_EQ(root->name, "Markerz");
    CHECK(get<UnknownSymbol>(result.errors[2]));
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "typing_names_by_scope")
{
    checkTypewriting(
        *this,
        "",
        "trait Status\n    associated enum Markers\n        trait Complete end\n    end\n    variant class Done implements Markers.Complete end\n"
        "    function done(self): Done\n        return Done {}\n    end\nend",
        kTypewriterAfter
    );
    checkTypewriting(
        *this,
        "",
        "trait Status\n    associated enum Waiting\n        class Manager end\n    end\n    function who(self): Status.Waiting.Manager\n"
        "        return Waiting.Manager {}\n    end\nend",
        kTypewriterAfter
    );
}

// Luwu Classes (rfcs/classes): each class gets the member types and trait functions of the trait its block declares
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "same_named_traits_in_blocks_are_told_apart")
{
    ScopedFastFlag _{FFlag::DebugLuwuClassesInFunctions, true};

    CheckResult memberTypes = check(R"(
do
    trait Shape
        static type Id = number
    end
    class Box implements Shape
    end
    const id: Box.Id = 4
    print(id)
end
do
    trait Shape
        static type Id = string
    end
    class Box implements Shape
    end
    const id: Box.Id = "four"
    const wrong: Box.Id = 4
    print(id, wrong)
end
)");
    LUAU_REQUIRE_ERROR_COUNT(1, memberTypes);
    CHECK_EQ(memberTypes.errors[0].location.begin.line, 17);

    CheckResult generics = check(R"(
do
    trait Holds<T>
        expect function get(self): T
        function read(self): T return self:get() end
    end
    class Num implements Holds<number>
        function get(self) return 1 end
    end
    const right: number = Num():read()
    const wrong: string = Num():read()
    print(right, wrong)
end
)");
    LUAU_REQUIRE_ERROR_COUNT(1, generics);
    CHECK_EQ(generics.errors[0].location.begin.line, 10);
}

TEST_CASE_FIXTURE(NestedDeclarationsFixture, "a_block_traits_function_can_construct_a_class")
{
    ScopedFastFlag _{FFlag::DebugLuwuClassesInFunctions, true};

    // only the second class's trait constructs nothing
    CheckResult result = check(R"(
do
    class Hidden private ()
        public name: string = "x"
        public static function make(): Hidden return Hidden() end
    end
    print(Hidden.make())
end
do
    trait Makes
        public function another(self) return Hidden() end
    end
    class Hidden private () implements Makes
        public name: string = "x"
    end
    print(Hidden)
end
do
    trait Makes
        public function another(self) return 1 end
    end
    class Hidden private () implements Makes
        public name: string = "x"
    end
    print(Hidden)
end
)");
    size_t uninstantiable = 0;
    for (const TypeError& error : result.errors)
    {
        if (!get<UninstantiableClass>(error))
            continue;
        ++uninstantiable;
        CHECK_EQ(error.location.begin.line, 21);
    }
    CHECK_EQ(uninstantiable, 1);
}

/// Code above a plain tag in its block sees the tag's type, in functions, class members, and annotations.
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "plain_tags_are_in_scope_in_their_whole_block")
{
    ScopedFastFlag flags[] = {{FFlag::DebugLuwuTags, true}, {FFlag::DebugLuwuClassesInFunctions, true}};

    CheckResult result = check(R"(--!strict
do
    const function f() return Stop end
    const function hold(value: Held): Held return Held(value.value) end
    class Machine
        state: Stop | Go = Stop
        function go(self) self.state = Go end
        function wrong(self): number return Go end
    end
    tag Stop, Go
    tag Held(value: number)
    const right: Stop = f()
    const wrong: number = f()
    print(right, wrong, hold(Held(1)), Machine())
end
const outside = Stop
return outside
)");
    LUAU_REQUIRE_ERROR_COUNT(3, result);
    CHECK_EQ(result.errors[0].location.begin.line, 7);
    CHECK_EQ(result.errors[1].location.begin.line, 12);
    CHECK_EQ(result.errors[2].location.begin.line, 15);
}

// Luwu Tags (rfcs/tags.md)
TEST_CASE_FIXTURE(NestedDeclarationsFixture, "tags_with_bodies_in_functions")
{
    ScopedFastFlag flags[] = {{FFlag::DebugLuwuTags, true}, {FFlag::DebugLuwuClassesInFunctions, true}};

    CheckResult result = check(R"(
const function make(greeting: string)
    tag Greet with
        function text(self) return greeting end
        static function shout() return greeting .. "!" end
    end
    tag Level private (private value: number) with
        public static function from(n: number) return Level(n) end
        public function get(self) return self.value end
    end
    return Greet, Level
end
const Greet, Level = make("hi")
const text: string = Greet:text()
const shout: string = Greet.shout()
const value: number = Level.from(1):get()
const wrong: number = Greet:text()
print(text, shout, value, wrong)
)");
    LUAU_REQUIRE_ERROR_COUNT(1, result);
    CHECK_EQ(result.errors[0].location.begin.line, 16);

    CheckResult twice = check(R"(
do
    tag Pip with
    end
    tag Pip with
    end
end
)");
    // the parser reports the second 'Pip' too
    LUAU_REQUIRE_ERROR_COUNT(2, twice);
    CHECK(get<SyntaxError>(twice.errors[0]));
    CHECK(get<DuplicateTypeDefinition>(twice.errors[1]));
}

TEST_SUITE_END();
