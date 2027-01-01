// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/ClassMemberNames.h"
#include "Luau/Common.h"
#include "Luau/Location.h"
#include "Luau/Variant.h"

#include <iterator>
#include <optional>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <string.h>
#include <stdint.h>

LUAU_FASTFLAG(LuwuClasses)
LUAU_FASTFLAG(LuwuTraits)

namespace Luau
{

template<typename T>
std::optional<T> fromString(std::string_view s);

struct AstName
{
    const char* value;

    AstName()
        : value(nullptr)
    {
    }

    explicit AstName(const char* value)
        : value(value)
    {
    }

    bool operator==(const AstName& rhs) const
    {
        return value == rhs.value;
    }

    bool operator!=(const AstName& rhs) const
    {
        return value != rhs.value;
    }

    bool operator==(const char* rhs) const
    {
        return value && strcmp(value, rhs) == 0;
    }

    bool operator!=(const char* rhs) const
    {
        return !value || strcmp(value, rhs) != 0;
    }

    bool operator<(const AstName& rhs) const
    {
        return (value && rhs.value) ? strcmp(value, rhs.value) < 0 : value < rhs.value;
    }
};

class AstType;
class AstVisitor;
class AstStat;
class AstStatBlock;
class AstExpr;
class AstTypePack;
class AstAttr;
class AstExprTable;

template<typename T>
struct AstArray
{
    T* data = nullptr;
    size_t size = 0;

    const T* begin() const
    {
        return data;
    }

    const T* end() const
    {
        return data + size;
    }

    std::reverse_iterator<const T*> rbegin() const
    {
        return std::make_reverse_iterator(end());
    }

    std::reverse_iterator<const T*> rend() const
    {
        return std::make_reverse_iterator(begin());
    }
};

// Luwu Destructuring (rfcs/destructuring.md): the name of the hidden local an unnamed pattern (`local .{x} = v`)
// binds its value to. Code can't spell it, so nothing can refer to it.
constexpr const char* kDestructuredLocalName = "(destructured)";

struct AstLocal
{
    AstName name;
    Location location;
    AstLocal* shadow;
    size_t functionDepth;
    size_t loopDepth;
    bool isConst;
    // exported is only a property set after construction
    bool isExported = false;
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): bound by `case name` in a `match` arm, which binds
    // the subject's value. A name there that's already taken was usually meant as a test (`case is Cat`).
    bool isCaseBinding = false;
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): bound in a pattern with its `const` or `local`
    // written (`case const name`). That binds the name even when it's taken.
    bool hasPatternKeyword = false;
    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): the `it` a table comprehension binds to the
    // table it builds. No statement declares it.
    bool isComprehensionTable = false;
    // Luwu Final Bindings (rfcs/final-bindings.md): declared with `final`, or the name of a class, trait, enum, or tag
    // declared in a block. `isConst` is set too.
    bool isFinal = false;
    // Luwu Final Bindings (rfcs/final-bindings.md): set when code above the declaration reads the binding, to the position
    // where the declaration has given the binding its value. For `final function` and `class` this is the start of the
    // declaration because the bodies only run after that.
    std::optional<Position> hoistedUntil;
    // The class, trait, enum, or tag that a local declared in a block names
    class AstStatClass* classStat = nullptr;

    AstType* annotation;

    // Attributes written above this binding, e.g. `function f(@deprecated a)`. Only a function
    // parameter can carry them today; every other binding leaves this empty.
    AstArray<AstAttr*> attributes{nullptr, 0};

    AstLocal(
        const AstName& name,
        const Location& location,
        AstLocal* shadow,
        size_t functionDepth,
        size_t loopDepth,
        AstType* annotation,
        bool isConst = false
    )
        : name(name)
        , location(location)
        , shadow(shadow)
        , functionDepth(functionDepth)
        , loopDepth(loopDepth)
        , isConst(isConst)
        , annotation(annotation)
    {
    }

    // The keyword that declares it
    const char* keyword() const
    {
        return isFinal ? "final" : isConst ? "const" : "local";
    }

    // Whether code at `use` can run before the binding has its value
    bool mayBeNilAt(const Location& use) const
    {
        return hoistedUntil && use.begin < *hoistedUntil;
    }
};

struct AstTypeList
{
    AstArray<AstType*> types;
    // Null indicates no tail, not an untyped tail.
    AstTypePack* tailType = nullptr;
};

// Don't have Luau::Variant available, it's a bit of an overhead, but a plain struct is nice to use
struct AstTypeOrPack
{
    AstType* type = nullptr;
    AstTypePack* typePack = nullptr;
};

using AstArgumentName = std::pair<AstName, Location>; // TODO: remove and replace when we get a common struct for this pair instead of AstName

// Luwu Nested Declarations (rfcs/nested-declarations.md): a qualifier in a dotted declaration, the `Response` of
// `type Response.Success = T`
struct AstQualifierName
{
    AstName name;
    Location location;
    // the `.` after the name
    Position dotPosition = Position::missing();
};

// Luwu Nested Declarations (rfcs/nested-declarations.md): a qualifier of a type reference written with type arguments
// or after another qualifier: each of `m`, `Response<number>` in `m.Response<number>.Success`
struct AstTypeReferenceQualifier
{
    AstName name;
    Location location;
    bool hasParameterList = false;
    AstArray<AstTypeOrPack> parameters{nullptr, 0};
    // the `<`, commas and `>` of the type arguments, and the `.` after the qualifier
    Position openParametersPosition = Position::missing();
    AstArray<Position> parametersCommaPositions{nullptr, 0};
    Position closeParametersPosition = Position::missing();
    Position dotPosition = Position::missing();
};

extern int gAstRttiIndex;

template<typename T>
struct AstRtti
{
    static const int value;
};

template<typename T>
const int AstRtti<T>::value = ++gAstRttiIndex;

#define LUAU_RTTI(Class) \
    static int ClassIndex() \
    { \
        return AstRtti<Class>::value; \
    }

class AstNode
{
public:
    explicit AstNode(int classIndex, const Location& location)
        : classIndex(classIndex)
        , location(location)
        , walkNumber(kNoWalkNumber)
    {
    }

    virtual void visit(AstVisitor* visitor) = 0;

    virtual AstExpr* asExpr()
    {
        return nullptr;
    }
    virtual AstStat* asStat()
    {
        return nullptr;
    }
    virtual AstType* asType()
    {
        return nullptr;
    }
    virtual AstAttr* asAttr()
    {
        return nullptr;
    }

    template<typename T>
    bool is() const
    {
        return classIndex == T::ClassIndex();
    }
    template<typename T>
    T* as()
    {
        return classIndex == T::ClassIndex() ? static_cast<T*>(this) : nullptr;
    }
    template<typename T>
    const T* as() const
    {
        return classIndex == T::ClassIndex() ? static_cast<const T*>(this) : nullptr;
    }

    const int classIndex;
    Location location;

    // Luwu: set on the smallest node whose own syntax only Luwu accepts, so tools and the parser can tell
    // Luwu-only syntax apart from Luau syntax. Upstream Luau has no such field.
    // Children of a Luwu-only node aren't marked unless their own syntax is Luwu-only.
    bool luwuOnly = false;

    // Luwu unified AST walk: the node's number in the compiler's walk of the module, so looking a node up costs no hash
    // map. The compiler checks it against its list of walked nodes before trusting it. The 24 bits fit in the padding
    // after `luwuOnly`, so nodes don't grow.
    uint32_t walkNumber : 24;
    static constexpr uint32_t kNoWalkNumber = (1u << 24) - 1;
};

class AstAttr : public AstNode
{
public:
    LUAU_RTTI(AstAttr)

    enum class Type
    {
        Checked,
        Native,
        Deprecated,
        // Luwu @noinline (rfcs/noinline-attribute.md): upstream's `DebugNoinline` (`@debugnoinline`), shipped as
        // `@noinline`.
        Noinline,
        // Luwu user-defined refinements: `@[truthy(param, Type)]`
        Truthy,
        // Luwu: `@[nolint(Name, ...)]` turns lints off inside the function, class or field it is written on, and
        // `@[lint(Name, ...)]` turns them back on. Without names, all of them.
        Nolint,
        Lint,
        // Luwu: `@nodiscard` or `@[nodiscard("reason")]` on a function: calling it without using its result is a mistake
        Nodiscard,
        // Luwu: `@[inline(reason)]`, which asks the compiler to inline every call it can (DebugLuwuEncourageInline)
        Inline,
        // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `@nonexhaustive` on an `if`/`elseif` chain or a
        // `match` that leaves members of its value's union out on purpose, for the NonExhaustive lint
        Nonexhaustive,
        Unknown
    };

    // The syntactic positions an attribute may be written on. These are bit flags so that an
    // attribute's registration can name the whole set it allows as one value, while parsing one
    // particular position passes a single flag. Adding an attribute is then a row in the parser's
    // registry table rather than a check written out at each position that has to be kept in sync.
    enum class Context : unsigned
    {
        None = 0,
        Function = 1 << 0,
        Local = 1 << 1,
        TypeAlias = 1 << 2,
        TableField = 1 << 3,
        TableTypeField = 1 << 4,
        TableIndexer = 1 << 5,
        Class = 1 << 6,
        ClassField = 1 << 7,
        Parameter = 1 << 8,
        Assignment = 1 << 9,
        // A function the compiler can resolve at a call site and therefore inline: a local or const
        // function, a class method, or a function expression bound to one of those. A global
        // `function f()` is not one -- a global is never resolved statically -- and neither is a
        // declared function or a function type, which have no body at all.
        InlinableFunction = 1 << 10,
        // An `if` or a `match`. Either is a statement or an expression.
        Chain = 1 << 11,
        Return = 1 << 12,
        TypeFunction = 1 << 13,

        AnyFunction = Function | InlinableFunction,

        // A class member's attributes are parsed before its `function` keyword or field name, so
        // they are checked against both and pinned down once the member kind is known.
        ClassMember = InlinableFunction | ClassField,

        // Likewise for a table type's entries: `{ @deprecated x: T }` and `{ @deprecated [K]: V }`
        // are told apart only after the attributes have been consumed.
        TableTypeMember = TableTypeField | TableIndexer,

        // A table constructor's entry: `{ @deprecated x = 1 }` attributes the entry, but in a list
        // entry `{ @native function() end }` they belong to the function.
        TableEntry = TableField | InlinableFunction,

        // The values that take attributes in front of them: `@native function() end`, `@nonexhaustive match k ...`
        Value = InlinableFunction | Chain,

        // Every position a statement-level attribute could still turn out to be. Attributes are
        // parsed before the statement that follows them is known, so they are checked against this
        // set first and against the exact position once the statement has been identified.
        Statement = AnyFunction | Local | TypeAlias | TypeFunction | Class | Assignment | Chain | Return,

        Any = AnyFunction | Local | TypeAlias | TypeFunction | TableField | TableTypeField | TableIndexer | Class | ClassField | Parameter | Assignment,
    };

    // Is `one` (a single position) a member of `set` (an attribute's allowed positions)?
    static constexpr bool contextAllows(Context set, Context one)
    {
        return (static_cast<unsigned>(set) & static_cast<unsigned>(one)) != 0;
    }

    // True for exactly one position, false for None and for a set like Statement. A set means the
    // position isn't settled yet, so it is checked where it gets pinned down rather than at parse
    // time -- otherwise the diagnostic has no single position to name, and would be reported twice.
    static constexpr bool isSingleContext(Context context)
    {
        unsigned bits = static_cast<unsigned>(context);
        return bits != 0 && (bits & (bits - 1)) == 0;
    }

    struct DeprecatedInfo
    {
        bool deprecated = false;
        std::optional<std::string> use;
        std::optional<std::string> reason;
    };

    AstAttr(const Location& location, Type type, AstArray<AstExpr*> args);
    AstAttr(const Location& location, Type type, AstArray<AstExpr*> args, AstName name);

    AstAttr* asAttr() override
    {
        return this;
    }

    void visit(AstVisitor* visitor) override;

    DeprecatedInfo deprecatedInfo() const;

    Type type;
    AstArray<AstExpr*> args;
    AstName name;

    // Luwu user-defined refinements: `@[truthy(param, Type)]` (behind DebugLuwuUserDefinedRefinements) says that when
    // the function returns a truthy value, the argument for its parameter `param` is a `Type`. Only a `Truthy`
    // attribute has them; its `args` stay empty, since `Type` is a type, not an expression.
    AstName refinedParam;
    Location refinedParamLocation;
    AstType* refinedType = nullptr;

    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): written as a `--@[...]` comment. It means
    // the same as an attribute in the code, but the pretty printer doesn't print it.
    bool comment = false;
    // Written as `@name` instead of in a `@[...]` list. Only the list form takes arguments.
    bool bare = false;

    // An edit that writes the attribute as a `--@[...]` comment, for a lint to offer as a quick fix.
    struct CommentFix
    {
        AstArray<char> title;
        Location range;
        AstArray<char> replacement;
    };
    // Null in a Luwu file, and where the attribute can't become a comment by itself.
    CommentFix* commentFix = nullptr;
};

// The `@deprecated` attribute's payload, or nullopt when the array has no `@deprecated`.
std::optional<AstAttr::DeprecatedInfo> findDeprecatedInfo(const AstArray<AstAttr*>& attributes);

// One attribute as the parser knows it. Defined next to the parser's registry, which is the single
// place an attribute is declared, so anything that needs to enumerate attributes -- autocomplete
// above all -- stays correct when one is added.
struct AttributeInfo
{
    const char* name;
    AstAttr::Type type;
    AstAttr::Context allowedContexts;
    // The record fields the attribute takes as `@[name { field = ... }]`, ending in nullptr; nullptr for an
    // attribute that takes no arguments.
    const char* const* argumentFields;
    // The arguments the attribute can't be written without, as an editor inserts them after its name
    // (`("reason")`); nullptr when it needs none.
    const char* requiredArguments;
    // True for an attribute that changes how a function compiles. It does nothing when it's written as a comment, such as
    // `--@[native]`.
    bool changesCompilation;
    // Upstream Luau has the attribute too. Otherwise only Luwu can parse it.
    bool inLuau;
};

// Every attribute this build accepts, including flag-gated ones whose flag is currently on.
std::vector<AttributeInfo> getKnownAttributes();

std::string toString(AstAttr::Type type);
template<>
std::optional<AstAttr::Type> fromString<AstAttr::Type>(std::string_view s);

class AstExpr : public AstNode
{
public:
    explicit AstExpr(int classIndex, const Location& location)
        : AstNode(classIndex, location)
    {
    }

    AstExpr* asExpr() override
    {
        return this;
    }
};

class AstStat : public AstNode
{
public:
    explicit AstStat(int classIndex, const Location& location)
        : AstNode(classIndex, location)
        , hasSemicolon(false)
    {
    }

    AstStat* asStat() override
    {
        return this;
    }

    bool hasSemicolon;
};

class AstGenericType : public AstNode
{
public:
    LUAU_RTTI(AstGenericType)

    explicit AstGenericType(const Location& location, AstName name, AstType* defaultValue = nullptr);

    void visit(AstVisitor* visitor) override;

    AstName name;
    AstType* defaultValue = nullptr;
};

class AstGenericTypePack : public AstNode
{
public:
    LUAU_RTTI(AstGenericTypePack)

    explicit AstGenericTypePack(const Location& location, AstName name, AstTypePack* defaultValue = nullptr);

    void visit(AstVisitor* visitor) override;

    AstName name;
    AstTypePack* defaultValue = nullptr;
};

class AstExprGroup : public AstExpr
{
public:
    LUAU_RTTI(AstExprGroup)

    explicit AstExprGroup(const Location& location, AstExpr* expr);

    void visit(AstVisitor* visitor) override;

    AstExpr* expr;
};

class AstExprConstantNil : public AstExpr
{
public:
    LUAU_RTTI(AstExprConstantNil)

    explicit AstExprConstantNil(const Location& location);

    void visit(AstVisitor* visitor) override;
};

class AstExprConstantBool : public AstExpr
{
public:
    LUAU_RTTI(AstExprConstantBool)

    AstExprConstantBool(const Location& location, bool value);

    void visit(AstVisitor* visitor) override;

    bool value;
};

enum class ConstantNumberParseResult
{
    Ok,
    Imprecise,
    Malformed,
    BinOverflow,
    HexOverflow,
    // Luwu Octal Literals (rfcs/octal-literals.md): an octal literal past 2^64
    OctOverflow,
    IntOverflow,
    HeapInteger,
};

class AstExprConstantNumber : public AstExpr
{
public:
    LUAU_RTTI(AstExprConstantNumber)

    AstExprConstantNumber(const Location& location, double value, ConstantNumberParseResult parseResult = ConstantNumberParseResult::Ok);

    void visit(AstVisitor* visitor) override;

    double value;
    ConstantNumberParseResult parseResult;
    uint8_t mode = 0; // IntegerMode
};

class AstExprConstantInteger : public AstExpr
{
public:
    LUAU_RTTI(AstExprConstantInteger)

    AstExprConstantInteger(const Location& location, int64_t value, ConstantNumberParseResult parseResult = ConstantNumberParseResult::Ok);
    AstExprConstantInteger(const Location& location, const char* stringValue, ConstantNumberParseResult parseResult = ConstantNumberParseResult::HeapInteger);

    void visit(AstVisitor* visitor) override;

    int64_t value;
    const char* stringValue; // Set when parseResult == HeapInteger
    ConstantNumberParseResult parseResult;
    uint8_t mode = 0; // IntegerMode
};
class AstExprConstantString : public AstExpr
{
public:
    LUAU_RTTI(AstExprConstantString)

    enum class QuoteStyle
    {
        // A string created using double quotes or an interpolated string,
        // as in:
        //
        //  "foo", `My name is {protagonist}! / And I'm {antagonist}!`
        //
        QuotedSimple,
        // A string created using single quotes, as in:
        //
        //  'bar'
        //
        QuotedSingle,
        // A string created using `[[ ... ]]` as in:
        //
        //   [[ Gee, this sure is a long string.
        //   it even has a new line in it! ]]
        //
        QuotedRaw,
        // A "string" in the context of a table literal, as in:
        //
        //  { foo = 42 } -- `foo` here is a "constant string"
        //
        Unquoted,
    };

    AstExprConstantString(const Location& location, const AstArray<char>& value, QuoteStyle quoteStyle);

    void visit(AstVisitor* visitor) override;
    bool isQuoted() const;

    AstArray<char> value;
    QuoteStyle quoteStyle;
};

std::string toString(AstExprConstantString::QuoteStyle style);
template<>
std::optional<AstExprConstantString::QuoteStyle> fromString<AstExprConstantString::QuoteStyle>(std::string_view s);

class AstExprLocal : public AstExpr
{
public:
    LUAU_RTTI(AstExprLocal)

    AstExprLocal(const Location& location, AstLocal* local, bool upvalue);

    void visit(AstVisitor* visitor) override;

    AstLocal* local;
    bool upvalue;
};

class AstExprGlobal : public AstExpr
{
public:
    LUAU_RTTI(AstExprGlobal)

    AstExprGlobal(const Location& location, const AstName& name);

    void visit(AstVisitor* visitor) override;

    AstName name;
    // Luwu Traits (rfcs/classes/traits.md): written `Self` in a class's body, or in a trait function without `self`.
    // `name` is the class or trait, so `Self` compiles and type checks exactly like its name.
    bool writtenAsSelf = false;
    // Luwu Nested Declarations (rfcs/nested-declarations.md): a class or trait nested in a body this expression is in, named
    // by scope. `name` is its qualified name (`Status.Markers`) and this is the name in the source (`Markers`). Unset for
    // every other global.
    AstName writtenName;

    AstName sourceName() const
    {
        return writtenName.value ? writtenName : name;
    }
};

class AstExprVarargs : public AstExpr
{
public:
    LUAU_RTTI(AstExprVarargs)

    AstExprVarargs(const Location& location);

    void visit(AstVisitor* visitor) override;
};

struct AstDestructurePattern;

class AstExprCall : public AstExpr
{
public:
    LUAU_RTTI(AstExprCall)

    AstExprCall(
        const Location& location,
        AstExpr* func,
        const AstArray<AstExpr*>& args,
        bool self,
        const AstArray<AstTypeOrPack>& explicitTypes,
        const Location& argLocation
    );

    void visit(AstVisitor* visitor) override;

    AstExpr* func;
    // These will only be filled in specifically `t:f<<A, B>>()`.
    // In `f<<A, B>>()`, this is parsed as `f<<A, B>>` as an expression,
    // which is then called.
    AstArray<AstTypeOrPack> typeArguments;
    AstArray<AstExpr*> args;
    bool self;
    Location argLocation;
    // Luwu bundles: `.(a, b)`, which the parser writes as `bundle.pack(a, b)` (Parser::parseDotPositional)
    bool fromDotPositional = false;
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a call the parser wrote for a pattern (`x is Point`
    // is `class.isinstance(x, Point)`), not one in the code. Editor features that show a call's parameters skip it.
    bool fromPattern = false;
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a read of a table pattern's key in the plain code the
// pattern means (AstExprMatchPattern::checked and the clauses after it). That code reads a key several times where the
// source names it once. Only the First read reports what's wrong with the key.
enum class AstPatternRead
{
    None,
    First,
    Again,
};

class AstExprIndexName : public AstExpr
{
public:
    LUAU_RTTI(AstExprIndexName)

    AstExprIndexName(
        const Location& location,
        AstExpr* expr,
        const AstName& index,
        const Location& indexLocation,
        const Position& opPosition,
        char op
    );

    void visit(AstVisitor* visitor) override;

    AstExpr* expr;
    AstName index;
    Location indexLocation;
    Position opPosition;
    char op = '.';
    AstPatternRead patternRead = AstPatternRead::None;
    // Luwu Traits (rfcs/classes/traits.md): the trait in a qualified read, `obj:Trait:name` or `Class:Trait.name`, which
    // reads the class's version of the trait's member `name`. `op` is the second operator. nullptr for a plain index.
    AstExpr* qualifiedTrait = nullptr;
    // Luwu Traits (rfcs/classes/traits.md): the trait was written in brackets, `obj:[expr]:name`, so it's whatever value
    // `expr` has at runtime rather than a binding in scope
    bool dynamicTrait = false;
    // Luwu Traits (rfcs/classes/traits.md): the trait was written `Self`, as in `Move:Self.up`: the receiver is the trait,
    // and the read gets the trait's own version of its scoped member. `qualifiedTrait` is the `Self` as written.
    bool selfQualified = false;

    // Luwu Traits (rfcs/classes/traits.md): the expression whose value is the trait of a qualified read: the receiver for
    // `Trait:Self.name`, and otherwise the trait as written
    AstExpr* traitExpr() const
    {
        return selfQualified ? expr : qualifiedTrait;
    }
};

class AstExprIndexExpr : public AstExpr
{
public:
    LUAU_RTTI(AstExprIndexExpr)

    AstExprIndexExpr(const Location& location, AstExpr* expr, AstExpr* index);

    void visit(AstVisitor* visitor) override;

    AstExpr* expr;
    AstExpr* index;

    // Luwu Destructuring (rfcs/destructuring.md): an element of a positional pattern `.(a, b)`, read from `expr` at the
    // constant position `index`. For an object, that's the member its class's primary constructor takes at that position
    // (LOP_GETPOSITIONAL); for anything else it's `expr[index]`.
    bool positional = false;
    AstPatternRead patternRead = AstPatternRead::None;
};

class AstExprFunction : public AstExpr
{
public:
    LUAU_RTTI(AstExprFunction)

    AstExprFunction(
        const Location& location,
        const AstArray<AstAttr*>& attributes,
        const AstArray<AstGenericType*>& generics,
        const AstArray<AstGenericTypePack*>& genericPacks,
        AstLocal* self,
        const AstArray<AstLocal*>& args,
        const AstArray<AstExpr*>& argsDefaults,
        bool vararg,
        const Location& varargLocation,
        AstStatBlock* body,
        size_t functionDepth,
        const AstName& debugname,
        AstTypePack* returnAnnotation,
        AstTypePack* varargAnnotation = nullptr,
        const std::optional<Location>& argLocation = std::nullopt
    );

    void visit(AstVisitor* visitor) override;

    bool hasNativeAttribute() const;
    bool hasAttribute(AstAttr::Type attributeType) const;
    AstAttr* getAttribute(AstAttr::Type attributeType) const;

    AstArray<AstAttr*> attributes;
    AstArray<AstGenericType*> generics;
    AstArray<AstGenericTypePack*> genericPacks;
    AstLocal* self;
    AstArray<AstLocal*> args;
    AstArray<AstExpr*> argsDefaults;
    AstTypePack* returnAnnotation = nullptr;
    // Luwu try expressions: the errors `! E` says the function raises, or nullptr
    AstType* errorHint = nullptr;
    bool vararg = false;
    Location varargLocation;
    AstTypePack* varargAnnotation;

    AstStatBlock* body;

    size_t functionDepth;

    AstName debugname;

    std::optional<Location> argLocation;
};

class AstExprTable : public AstExpr
{
public:
    LUAU_RTTI(AstExprTable)

    struct Item
    {
        enum class Kind
        {
            List,    // foo, in which case key is a nullptr
            Record,  // foo=bar, in which case key is a AstExprConstantString
            General, // [foo]=bar
        };

        Kind kind;

        AstExpr* key; // can be nullptr!
        AstExpr* value;

        // Attributes written above the entry, e.g. `{ @deprecated cat = "meow" }`.
        AstArray<AstAttr*> attributes{nullptr, 0};
    };

    AstExprTable(const Location& location, const AstArray<Item>& items);

    void visit(AstVisitor* visitor) override;

    std::optional<AstExpr*> getRecord(const char* key) const;

    AstArray<Item> items;
};

std::string toString(AstExprTable::Item::Kind kind);
template<>
std::optional<AstExprTable::Item::Kind> fromString<AstExprTable::Item::Kind>(std::string_view s);

class AstExprUnary : public AstExpr
{
public:
    LUAU_RTTI(AstExprUnary)

    enum class Op
    {
        Not,
        Minus,
        Len
    };

    AstExprUnary(const Location& location, Op op, AstExpr* expr);

    void visit(AstVisitor* visitor) override;

    Op op;
    AstExpr* expr;
};

std::string toString(AstExprUnary::Op op);
template<>
std::optional<AstExprUnary::Op> fromString<AstExprUnary::Op>(std::string_view s);

class AstExprBinary : public AstExpr
{
public:
    LUAU_RTTI(AstExprBinary)

    enum Op
    {
        Add,
        Sub,
        Mul,
        Div,
        FloorDiv,
        Mod,
        Pow,
        Concat,
        CompareNe,
        CompareEq,
        CompareLt,
        CompareLe,
        CompareGt,
        CompareGe,
        And,
        Or,

        Op__Count
    };

    AstExprBinary(const Location& location, Op op, AstExpr* left, AstExpr* right);

    void visit(AstVisitor* visitor) override;

    Op op;
    AstExpr* left;
    AstExpr* right;
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the size test of a bundle pattern (`#value == 2`),
    // which narrows `value` to the bundles of that size
    bool fromBundlePattern = false;
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the test of a table pattern, `type(value) == "table"`
    bool fromTablePattern = false;
};

std::string toString(AstExprBinary::Op op);
template<>
std::optional<AstExprBinary::Op> fromString<AstExprBinary::Op>(std::string_view s);

// Whether `op` is `==`, `~=`, `<`, `<=`, `>`, or `>=`
bool isComparison(AstExprBinary::Op op);

// Luwu: a chain of two or more relational comparisons in one direction, such as `a < b <= c` (LuwuComparisonChaining).
// Operands are evaluated once each, left to right, and evaluation stops at the first comparison that is false.
// `ops.data[i]` compares `operands.data[i]` with `operands.data[i + 1]`, so there is one more operand than op.
// Every op is CompareLt/CompareLe, or every op is CompareGt/CompareGe.
class AstExprCompareChain : public AstExpr
{
public:
    LUAU_RTTI(AstExprCompareChain)

    AstExprCompareChain(const Location& location, const AstArray<AstExpr*>& operands, const AstArray<AstExprBinary::Op>& ops);

    void visit(AstVisitor* visitor) override;

    // The location of the comparison `operands.data[i] ops.data[i] operands.data[i + 1]`.
    Location comparisonLocation(size_t i) const;

    AstArray<AstExpr*> operands;
    AstArray<AstExprBinary::Op> ops;
};

class AstExprTypeAssertion : public AstExpr
{
public:
    LUAU_RTTI(AstExprTypeAssertion)

    AstExprTypeAssertion(const Location& location, AstExpr* expr, AstType* annotation);

    void visit(AstVisitor* visitor) override;

    AstExpr* expr;
    AstType* annotation;
};

// Luwu If Local (rfcs/control-flow/if-local.md): one clause of an `if`/`elseif` condition written as a `when` chain, in a
// statement or an expression. The clauses run left to right, and the branch is taken only when every clause
// passes. A binding passes when the value it binds is truthy; a plain condition passes when it is truthy.
// A binding is visible to the clauses after it and to its branch, and nowhere else.
class AstStatLocal;
struct AstIfClause
{
    // A binding's declaration: a `local`/`const` statement with one name and one value, so passes that handle
    // `local` handle the binding the same way. Null for a plain condition. `local .{x, y} = v` desugars to
    // several clauses, one per declaration it desugars to (see Parser::desugarDestructuring).
    AstStatLocal* declaration = nullptr;
    // The declared local, or null for a plain condition.
    AstLocal* local = nullptr;
    // The binding's value, or the plain condition.
    AstExpr* expr = nullptr;
    // The `when` before this clause. Unset on the first clause.
    std::optional<Location> whenLocation;
    // False for a binding that holds its value whatever it is, with no truthiness test: a field a pattern binds after
    // a pattern (`x is Point {x, y}`), which has to bind even when the field is `false`.
    bool tested = true;
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): made by a pattern rather than written: a hidden local
    // holding the matched value, a name the pattern binds, or a `case` arm's name. The type checker and the compiler see
    // it like any clause. An AstVisitor skips it unless it asks for it (visitsPatternClauses): the AstExprMatchPattern or
    // AstMatchArm holds what was written.
    bool fromPattern = false;
};

class AstExprIfElse : public AstExpr
{
public:
    LUAU_RTTI(AstExprIfElse)

    AstExprIfElse(
        const Location& location,
        AstExpr* condition,
        bool hasThen,
        AstExpr* trueExpr,
        bool hasElse,
        AstExpr* falseExpr,
        const Location& ifLocation,
        const std::optional<Location>& thenLocation,
        const std::optional<Location>& elseLocation
    );

    void visit(AstVisitor* visitor) override;

    AstExpr* condition;
    bool hasThen;
    AstExpr* trueExpr;
    bool hasElse;
    AstExpr* falseExpr;

    // Location of the leading 'if' or 'elseif' keyword token only. An `elseif` clause is parsed as
    // a nested AstExprIfElse in the false branch, so a node whose ifLocation spans six columns is
    // an `elseif` rather than an `if`.
    Location ifLocation;

    std::optional<Location> thenLocation;

    // Only set for a literal `else` token: an `elseif` clause carries its own keyword as the
    // ifLocation of the nested AstExprIfElse it parses into, and leaves this unset.
    std::optional<Location> elseLocation;

    // Attributes written in front of it, like `@nonexhaustive`. Empty when there are none.
    AstArray<AstAttr*> attributes{nullptr, 0};

    // Luwu If Local (rfcs/control-flow/if-local.md): the condition's `when` chain. Empty for an ordinary condition. When
    // it is set, `condition` is the first clause's expression, and code that evaluates or checks the
    // condition has to go through the clauses instead.
    AstArray<AstIfClause> clauses{nullptr, 0};

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): set when several names of a pattern read their values
    // under the same `condition` node. It's the first if-else with that condition, which can be this one.
    AstExprIfElse* conditionOwner = nullptr;
    // Whether an if-else before this one has the same `condition` node. The condition is visited and checked there.
    bool repeatsCondition() const
    {
        return conditionOwner && conditionOwner != this;
    }

    // Visits the condition: `condition`, or every clause of the `when` chain (a binding's declaration, or a
    // plain condition). Visits nothing when an earlier if-else has the condition (repeatsCondition).
    void visitCondition(AstVisitor* visitor);
    // Where the condition is written: `condition`, or the whole `when` chain from its first keyword.
    Location conditionLocation() const;
};

class AstExprInterpString : public AstExpr
{
public:
    LUAU_RTTI(AstExprInterpString)

    AstExprInterpString(const Location& location, const AstArray<AstArray<char>>& strings, const AstArray<AstExpr*>& expressions);

    void visit(AstVisitor* visitor) override;

    /// An interpolated string such as `foo{bar}baz` is represented as
    /// an array of strings for "foo" and "bar", and an array of expressions for "baz".
    /// `strings` will always have one more element than `expressions`.
    AstArray<AstArray<char>> strings;
    AstArray<AstExpr*> expressions;
};

// Luwu Traits (rfcs/classes/traits.md): `Self` in a trait method or a trait's field default, the class of the
// object it's called on or initializes. `Self` everywhere else in a class or trait body is the class or trait itself
// (AstExprGlobal::writtenAsSelf).
class AstExprSelfClass : public AstExpr
{
public:
    LUAU_RTTI(AstExprSelfClass)

    AstExprSelfClass(const Location& location, AstExprCall* classOf);

    void visit(AstVisitor* visitor) override;

    // `class.of(self)`, with the method's `self` or the trait's AstStatClass::initSelf. Everything past the parser compiles
    // and type checks this call.
    AstExprCall* classOf;
};

// Luwu try expressions: `try expr`, an `Ok` holding expr's value, or an `Err` holding the error evaluating it raised
class AstExprTry : public AstExpr
{
public:
    LUAU_RTTI(AstExprTry)

    AstExprTry(const Location& location, const Location& tryLocation, AstExpr* expr);

    void visit(AstVisitor* visitor) override;

    // The `try` keyword
    Location tryLocation;
    AstExpr* expr;
    // Whether `case` or `catch` arms follow (AstMatchSubject::tried). Without arms, bugs pass the `try`. With arms, each
    // arm decides which errors it takes.
    bool hasArms = false;
};

// Luwu ok operators: `x?` before the `.`, `:` or `[` of a chain step (`x?.y`, `x?:m()`, `x?[k]`). The step runs only
// when x is ok (its `__ok`); otherwise the whole AstExprOkChain around it evaluates to x.
class AstExprOkStep : public AstExpr
{
public:
    LUAU_RTTI(AstExprOkStep)

    AstExprOkStep(const Location& location, AstExpr* expr);

    void visit(AstVisitor* visitor) override;

    AstExpr* expr;
};

// Luwu ok operators: `x?` written against x, which is true when x is ok (its `__ok`): `if not x? then return end`
class AstExprOkTest : public AstExpr
{
public:
    LUAU_RTTI(AstExprOkTest)

    AstExprOkTest(const Location& location, AstExpr* expr);

    void visit(AstVisitor* visitor) override;

    AstExpr* expr;
};

// Luwu ok operators: a chain with AstExprOkStep steps in it, `a?.b.c` or `a?:m()?.x`. A failed step skips the rest of
// the chain. Parentheses end a chain: `(a?.b).c` indexes whatever `a?.b` gave.
class AstExprOkChain : public AstExpr
{
public:
    LUAU_RTTI(AstExprOkChain)

    AstExprOkChain(const Location& location, AstExpr* expr);

    void visit(AstVisitor* visitor) override;

    AstExpr* expr;
};

// Luwu ok operators: `left ? right`, left when it's ok and right otherwise. right only runs when left isn't ok.
class AstExprOkCoalesce : public AstExpr
{
public:
    LUAU_RTTI(AstExprOkCoalesce)

    AstExprOkCoalesce(const Location& location, AstExpr* left, AstExpr* right, const Position& opPosition);

    void visit(AstVisitor* visitor) override;

    AstExpr* left;
    AstExpr* right;
    // where the `?` is
    Position opPosition;
};

// f<<T>>
class AstExprInstantiate : public AstExpr
{
public:
    LUAU_RTTI(AstExprInstantiate)

    AstExprInstantiate(const Location& location, AstExpr* expr, AstArray<AstTypeOrPack> types);

    void visit(AstVisitor* visitor) override;

    AstExpr* expr;
    AstArray<AstTypeOrPack> typeArguments;
};

// Luwu Destructuring (rfcs/destructuring.md): the `.{ * }` of a pattern. It binds nothing: running it raises an error that
// writes the pattern to use instead. The parser gives it to a hidden local where the pattern's bindings would be read.
class AstExprGlobDestructure : public AstExpr
{
public:
    LUAU_RTTI(AstExprGlobDestructure)

    AstExprGlobDestructure(const Location& location, const Location& starLocation, AstExpr* value, AstArray<char> source);

    void visit(AstVisitor* visitor) override;

    Location starLocation;
    // The value the pattern destructures
    AstExpr* value;
    // What the error quotes from the source, an encoded GlobSource
    AstArray<char> source;
};

class AstStatBlock : public AstStat
{
public:
    LUAU_RTTI(AstStatBlock)

    AstStatBlock(const Location& location, const AstArray<AstStat*>& body, bool hasEnd = true);

    void visit(AstVisitor* visitor) override;

    AstArray<AstStat*> body;

    /* Indicates whether or not this block has been terminated in a
     * syntactically valid way.
     *
     * This is usually but not always done with the 'end' keyword.  AstStatIf
     * and AstStatRepeat are the two main exceptions to this.
     *
     * The 'then' clause of an if statement can properly be closed by the
     * keywords 'else' or 'elseif'.  A 'repeat' loop's body is closed with the
     * 'until' keyword.
     */
    bool hasEnd = false;
};

class AstStatIf : public AstStat
{
public:
    LUAU_RTTI(AstStatIf)

    AstStatIf(
        const Location& location,
        AstExpr* condition,
        AstStatBlock* thenbody,
        AstStat* elsebody,
        const std::optional<Location>& thenLocation,
        const std::optional<Location>& elseLocation,
        const Location& ifLocation
    );

    void visit(AstVisitor* visitor) override;

    AstExpr* condition;
    AstStatBlock* thenbody;
    AstStat* elsebody;

    std::optional<Location> thenLocation;

    // Active for 'elseif' as well
    std::optional<Location> elseLocation;

    // Location of the leading 'if' or 'elseif' keyword token only (not the whole clause).
    Location ifLocation;

    // Attributes written in front of it, like `@nonexhaustive`. Empty when there are none.
    AstArray<AstAttr*> attributes{nullptr, 0};

    // Luwu If Local (rfcs/control-flow/if-local.md): the condition's `when` chain. Empty for an ordinary condition. When
    // it is set, `condition` is the first clause's expression, and code that evaluates or checks the
    // condition has to go through the clauses instead.
    AstArray<AstIfClause> clauses{nullptr, 0};

    // Luwu If Local (rfcs/control-flow/if-local.md): this `if` is a loop's `when` chain (AstStatFor::whenGuard), not one written
    // as an `if`. It has no `then`, no `else` and no `end` of its own.
    bool isWhenGuard = false;

    // Luwu Guards (rfcs/control-flow/guards.md): this `if` is a guard written leave-first, `continue if x`. Its
    // `thenbody` is the one leave statement (`continue`, `break`, `return` or `give`), and it has no `then`, `else` or
    // `end`.
    bool isLeaveGuard = false;

    // Visits the condition: `condition`, or every clause of the `when` chain (a binding's declaration, or a
    // plain condition).
    void visitCondition(AstVisitor* visitor);
    // Where the condition is written: `condition`, or the whole `when` chain from its first keyword.
    Location conditionLocation() const;
};

class AstStatWhile : public AstStat
{
public:
    LUAU_RTTI(AstStatWhile)

    AstStatWhile(
        const Location& location,
        AstExpr* condition,
        AstStatBlock* body,
        bool hasDo,
        const Location& doLocation,
        const Location& whileLocation
    );

    void visit(AstVisitor* visitor) override;

    AstExpr* condition;
    AstStatBlock* body;

    bool hasDo = false;
    Location doLocation;

    // Location of the leading 'while' keyword token only.
    Location whileLocation;

    // Luwu If Local (rfcs/control-flow/if-local.md): the condition's `when` chain (`while local x = f() when x.ok do`), checked
    // before every iteration; the loop ends when a clause fails. Empty for an ordinary condition. When it is set,
    // `condition` is the first clause's expression, as for AstStatIf::clauses.
    AstArray<AstIfClause> clauses{nullptr, 0};

    // Visits the condition: `condition`, or every clause of the `when` chain.
    void visitCondition(AstVisitor* visitor);
    // Where the condition is written: `condition`, or the whole `when` chain.
    Location conditionLocation() const;
};

class AstStatRepeat : public AstStat
{
public:
    LUAU_RTTI(AstStatRepeat)

    AstStatRepeat(
        const Location& location,
        AstExpr* condition,
        AstStatBlock* body,
        bool DEPRECATED_hasUntil,
        const Location& repeatLocation,
        const Location& untilLocation
    );

    void visit(AstVisitor* visitor) override;

    AstExpr* condition;
    AstStatBlock* body;

    bool DEPRECATED_hasUntil = false;

    // Location of the leading 'repeat' keyword token only.
    Location repeatLocation;
    // Location of the 'until' keyword token only.
    Location untilLocation;
};

class AstStatBreak : public AstStat
{
public:
    LUAU_RTTI(AstStatBreak)

    AstStatBreak(const Location& location);

    void visit(AstVisitor* visitor) override;
};

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `give exp`, which exits the innermost `do` expression with exp as
// its value.
class AstStatGive : public AstStat
{
public:
    LUAU_RTTI(AstStatGive)

    AstStatGive(const Location& location, AstExpr* value);

    void visit(AstVisitor* visitor) override;

    AstExpr* value;
    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): `give [key] = value` in a comprehension's `do` item, which
    // writes `key` like a `[key] = value` item instead of giving a value. Null for a plain `give`; `value` is the item's.
    class AstStatComprehensionItem* item = nullptr;
};

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): a comprehension's item, `value`, `[key] = value` or an
// accumulating `[key] op= value`, run once per iteration of the innermost clause. A nil value adds nothing.
class AstStatComprehensionItem : public AstStat
{
public:
    LUAU_RTTI(AstStatComprehensionItem)

    AstStatComprehensionItem(const Location& location, AstExpr* key, AstExpr* value);

    void visit(AstVisitor* visitor) override;

    // Null for an array comprehension.
    AstExpr* key;
    AstExpr* value;
    // `[key] += value` (or -=, *=, ..=): combines with what `key` already holds. An absent key takes the value as is
    // (negated for -=), which is what starting from 0, 1 or "" gives without assuming the value is a number.
    std::optional<AstExprBinary::Op> accumulate;
    // False when the item is a `do` block written in place of `give do`; `value` is then that AstExprDo.
    bool hasGive = true;
    // A `do` item whose `give`s write keys (`give [k] = v`): those gives' items, which make this a map comprehension.
    // `key` is then null and `value` is the AstExprDo, run only for what its gives write.
    AstArray<AstStatComprehensionItem*> givenItems{nullptr, 0};

    bool isMap() const
    {
        return key || givenItems.size != 0;
    }
};

class AstStatContinue : public AstStat
{
public:
    LUAU_RTTI(AstStatContinue)

    AstStatContinue(const Location& location);

    void visit(AstVisitor* visitor) override;
};

class AstStatReturn : public AstStat
{
public:
    LUAU_RTTI(AstStatReturn)

    AstStatReturn(const Location& location, const AstArray<AstExpr*>& list, const Location& returnLocation);

    void visit(AstVisitor* visitor) override;

    AstArray<AstExpr*> list;

    // Location of the leading 'return' keyword token only.
    Location returnLocation;

    // Attributes written in front of it, like `@nonexhaustive`. Empty when there are none.
    AstArray<AstAttr*> attributes{nullptr, 0};
};

class AstStatExpr : public AstStat
{
public:
    LUAU_RTTI(AstStatExpr)

    AstStatExpr(const Location& location, AstExpr* expr);

    void visit(AstVisitor* visitor) override;

    AstExpr* expr;
};

// Luwu Destructuring (rfcs/destructuring.md): the source form of a destructuring declaration, kept on the first
// statement it desugars to so tools can print it back. The desugared statements are what everything else reads.
struct AstDestructureField;
struct AstDestructurePattern
{
    // The local the value is bound to. Unnamed, it is a hidden local named kDestructuredLocalName.
    AstLocal* local = nullptr;
    // From the `.` to the `}`, when the value is destructured further; unset for a plain binding.
    std::optional<Location> location;
    // False when the `}` is missing, as it is while a pattern is being written: `location` then ends where the
    // pattern stopped, and a cursor there is still inside it.
    bool closed = true;
    // `.(a, b)`: the fields are elements read by position, in order, and have no keys.
    bool positional = false;
    // `.[a, b]`: the fields are elements read by index, `value[1]` on, and have no keys.
    bool array = false;
    // Set for `.{ * }` and `.{ a, * }`
    AstExprGlobDestructure* glob = nullptr;
    AstArray<AstDestructureField> fields{nullptr, 0};
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the pattern the bound value matches in a pattern that
    // tests its fields (`Cat(name is string)`), or null
    class AstExprMatchPattern* test = nullptr;
    // The `_` written in place of a name in a pattern (`_ is Some(x)`), which binds nothing. An element tested without
    // one (`Err(is NotFound)`) binds nothing either.
    std::optional<Location> placeholder;
};

struct AstDestructureField
{
    // Empty for an element of a positional or array pattern, whose `keyLocation` is where the element starts, and for a
    // key that isn't a name.
    AstName key;
    Location keyLocation;
    // The `as` keyword, when the field is bound under another name or only destructured.
    std::optional<Location> asLocation;
    AstDestructurePattern target;
    // `[key] as name` reads `value[key]`, and `5 as name` reads position 5 (keyIsPosition)
    AstExpr* keyExpr = nullptr;
    bool keyIsPosition = false;
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): in a pattern whose alternatives bind, the hidden
    // local a clause reads `keyExpr` into once. A visitor that sees the clauses doesn't visit `keyExpr` here, and the
    // compiler reads the key from the local.
    AstLocal* keyLocal = nullptr;
};

class AstStatLocal : public AstStat
{
public:
    LUAU_RTTI(AstStatLocal)

    AstStatLocal(
        const Location& location,
        const AstArray<AstLocal*>& vars,
        const AstArray<AstExpr*>& values,
        const std::optional<Location>& equalsSignLocation,
        bool isConst = false
    );

    void visit(AstVisitor* visitor) override;

    AstArray<AstLocal*> vars;
    AstArray<AstExpr*> values;

    bool isConst = false;
    bool isExported = false;

    // Location of the leading `const` or `local` keyword token only.
    // Luwu: none on an exported local without one, `export value = y`, which is const.
    std::optional<Location> keywordLocation;
    // The `export` keyword of an exported local. Attributes go before it.
    std::optional<Location> exportLocation;
    std::optional<Location> equalsSignLocation;

    // Attributes written above this declaration, e.g. `@deprecated`. Empty when there are none.
    AstArray<AstAttr*> attributes{nullptr, 0};

    // Luwu Destructuring (rfcs/destructuring.md): a destructuring declaration desugars to several `local`s (see
    // Parser::parseDestructuring). The first spans the whole declaration and holds its source form in
    // `destructure`; every one after it points to the first through `destructuredFrom`.
    AstDestructurePattern* destructure = nullptr;
    AstStatLocal* destructuredFrom = nullptr;
    // A field of a pattern in a `for` loop's bindings (`for _, p.{x, y} in ps`): the loop body starts with one of
    // these per bound name, and the loop holds the pattern (AstStatForIn::destructure).
    bool destructuredFromLoop = false;

    // One of several statements a single destructuring in the source desugars to, other than the one that holds
    // the pattern. Tools that work on the source skip these.
    bool isDesugaredField() const
    {
        return destructuredFrom || destructuredFromLoop;
    }

    // Luwu Export Values (rfcs/export-values.md): set for `export local x = v`, a parse error that still declares a const
    // export. `keywordLocation` is then the `local` keyword.
    bool exportWrittenAsLocal = false;
};

class AstStatFor : public AstStat
{
public:
    LUAU_RTTI(AstStatFor)

    AstStatFor(
        const Location& location,
        AstLocal* var,
        AstExpr* from,
        AstExpr* to,
        AstExpr* step,
        AstStatBlock* body,
        bool hasDo,
        const Location& doLocation,
        const Location& forLocation
    );

    void visit(AstVisitor* visitor) override;

    AstLocal* var;
    AstExpr* from;
    AstExpr* to;
    AstExpr* step;
    AstStatBlock* body;

    bool hasDo = false;
    Location doLocation;

    // Location of the leading 'for' keyword token only.
    Location forLocation;

    // Luwu If Local (rfcs/control-flow/if-local.md): the `if` holding the loop's `when` chain (`for i = 1, n when i % 2 == 0 do`),
    // or null. It is then the only statement of `body`, and the loop's block as written is its `thenbody`: a
    // failing chain skips the iteration. Table comprehensions store their `when`s the same way.
    AstStatIf* whenGuard = nullptr;
};

class AstStatForIn : public AstStat
{
public:
    LUAU_RTTI(AstStatForIn)

    AstStatForIn(
        const Location& location,
        const AstArray<AstLocal*>& vars,
        const AstArray<AstExpr*>& values,
        AstStatBlock* body,
        bool hasIn,
        const Location& inLocation,
        bool hasDo,
        const Location& doLocation,
        const Location& forLocation
    );

    void visit(AstVisitor* visitor) override;

    AstArray<AstLocal*> vars;
    AstArray<AstExpr*> values;
    AstStatBlock* body;

    bool hasIn = false;
    Location inLocation;

    bool hasDo = false;
    Location doLocation;

    // Location of the leading 'for' keyword token only.
    Location forLocation;

    // Luwu If Local (rfcs/control-flow/if-local.md): see AstStatFor::whenGuard. With destructured bindings, `body` starts with
    // their fields and the guard follows them.
    AstStatIf* whenGuard = nullptr;

    // Luwu Destructuring (rfcs/destructuring.md): the pattern of each binding written as one (`for _, p.{x, y} in ps`),
    // null for a plain name; empty when no binding is a pattern. The loop variable is the pattern's local (hidden for
    // `.{x, y}`), and `body` starts with one `local` per bound name (AstStatLocal::destructuredFromLoop).
    AstArray<AstDestructurePattern*> destructure{nullptr, 0};
};

class AstStatAssign : public AstStat
{
public:
    LUAU_RTTI(AstStatAssign)

    AstStatAssign(const Location& location, const AstArray<AstExpr*>& vars, const AstArray<AstExpr*>& values);

    void visit(AstVisitor* visitor) override;

    AstArray<AstExpr*> vars;
    AstArray<AstExpr*> values;

    // Attributes written above this declaration, e.g. `@deprecated`. Empty when there are none.
    AstArray<AstAttr*> attributes{nullptr, 0};
};

class AstStatCompoundAssign : public AstStat
{
public:
    LUAU_RTTI(AstStatCompoundAssign)

    AstStatCompoundAssign(const Location& location, AstExprBinary::Op op, AstExpr* var, AstExpr* value);

    void visit(AstVisitor* visitor) override;

    AstExprBinary::Op op;
    AstExpr* var;
    AstExpr* value;
};

// Luwu Push and Pop Operators (rfcs/push-pop-operators.md): `target <+ v1, v2, ...` appends every non-nil value to
// `target`, or hands them all to its `__push` in one call.
class AstStatPush : public AstStat
{
public:
    LUAU_RTTI(AstStatPush)

    AstStatPush(const Location& location, AstExpr* target, const Location& opLocation, const AstArray<AstExpr*>& values);

    void visit(AstVisitor* visitor) override;

    AstExpr* target;
    // The `<+`
    Location opLocation;
    // The last value may be a call or `...`, which pushes all of its values.
    AstArray<AstExpr*> values;
};

// Luwu ok operators: `var ?= value` assigns value to var when var isn't ok. var is evaluated once, and value only runs
// when it's assigned.
class AstStatOkAssign : public AstStat
{
public:
    LUAU_RTTI(AstStatOkAssign)

    AstStatOkAssign(const Location& location, AstExpr* var, AstExpr* read, AstExpr* value, const Position& opPosition);

    void visit(AstVisitor* visitor) override;

    AstExpr* var;
    // Analysis types this node as the read of var's old value and var as the write. It's a copy of var that shares var's
    // children. Visitors don't visit it, and the compiler ignores it.
    AstExpr* read;
    AstExpr* value;
    // where the `?=` is
    Position opPosition;
};

class AstStatFunction : public AstStat
{
public:
    LUAU_RTTI(AstStatFunction)

    AstStatFunction(const Location& location, AstExpr* name, AstExprFunction* func, const Location& functionLocation);

    void visit(AstVisitor* visitor) override;

    AstExpr* name;
    AstExprFunction* func;

    // Location of the leading 'function' keyword token only.
    Location functionLocation;
};

class AstStatLocalFunction : public AstStat
{
public:
    LUAU_RTTI(AstStatLocalFunction)

    AstStatLocalFunction(
        const Location& location,
        AstLocal* name,
        AstExprFunction* func,
        bool isConst,
        Position constKeywordBegin,
        const Location& keywordLocation,
        const Location& functionLocation
    );

    void visit(AstVisitor* visitor) override;

    AstLocal* name;
    AstExprFunction* func;
    bool isConst;
    // Position of the `const` keyword; Position::missing() when isConst is false.
    Position constKeywordBegin;

    // Location of the leading `local` or `const` keyword token only.
    Location keywordLocation;
    // Location of the `function` keyword token only.
    Location functionLocation;
};

// Luwu Destructuring (rfcs/destructuring.md): the source form of `type .{A, B as C} = module`, kept on the first
// alias it desugars to (Parser::parseTypeDestructuring) so tools can print it back.
struct AstTypeDestructureField
{
    // Declares the type: `type C = module.B`. Its name and reference hold the field's name and key.
    class AstStatTypeAlias* alias = nullptr;
    // The `as` keyword, when the type is declared under another name.
    std::optional<Location> asLocation;
};

struct AstTypeDestructure
{
    // From the `.` to the `}`.
    Location location;
    // False when the `}` is missing, as it is while a pattern is being written.
    bool closed = true;
    std::optional<Location> equalsLocation;
    // The module local the types are read from; kParseNameError when the value isn't a name.
    AstName module;
    Location moduleLocation;
    AstArray<AstTypeDestructureField> fields{nullptr, 0};
};

class AstStatTypeAlias : public AstStat
{
public:
    LUAU_RTTI(AstStatTypeAlias)

    AstStatTypeAlias(
        const Location& location,
        const AstName& name,
        const Location& nameLocation,
        const AstArray<AstGenericType*>& generics,
        const AstArray<AstGenericTypePack*>& genericPacks,
        AstType* type,
        bool exported,
        const Location& typeLocation
    );

    void visit(AstVisitor* visitor) override;

    AstName name;
    Location nameLocation;
    AstArray<AstGenericType*> generics;
    AstArray<AstGenericTypePack*> genericPacks;
    AstType* type;
    // Luwu try expressions: `type Result<T> = T ! IoError`. Only a function's return type may name an alias with a hint.
    AstType* errorHint = nullptr;
    bool exported;
    // The `export` keyword, when the parser recorded where it's written. Attributes go before it.
    std::optional<Location> exportLocation;

    // Location of the leading 'type' keyword token only.
    Location typeLocation;

    // Attributes written above this declaration, e.g. `@deprecated`. Empty when there are none.
    AstArray<AstAttr*> attributes{nullptr, 0};

    // Luwu Destructuring (rfcs/destructuring.md): `type .{A, B} = module` desugars to one alias per field (see
    // Parser::parseTypeDestructuring). The first spans the whole declaration and holds its source form in
    // `destructure`; every one after it points to the first through `destructuredFrom`.
    AstTypeDestructure* destructure = nullptr;
    AstStatTypeAlias* destructuredFrom = nullptr;

    // The `module.Name` a destructured alias reads, or null for any other alias.
    class AstTypeReference* destructuredReference() const;

    // Luwu Nested Declarations (rfcs/nested-declarations.md): the types that `type Response.Success = T` declares
    // `Success` in, outermost first. Empty for a plain alias.
    AstArray<AstQualifierName> qualifiers{nullptr, 0};
};

class AstStatTypeFunction : public AstStat
{
public:
    LUAU_RTTI(AstStatTypeFunction);

    AstStatTypeFunction(
        const Location& location,
        const AstName& name,
        const Location& nameLocation,
        AstExprFunction* body,
        bool exported,
        bool hasErrors
    );

    void visit(AstVisitor* visitor) override;

    AstName name;
    Location nameLocation;
    AstExprFunction* body = nullptr;
    bool exported = false;
    // The `export` keyword, when the parser recorded where it's written. Attributes go before it.
    std::optional<Location> exportLocation;
    bool hasErrors = false;

    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): attributes written above the type function.
    AstArray<AstAttr*> attributes{nullptr, 0};
};

class AstStatDeclareGlobal : public AstStat
{
public:
    LUAU_RTTI(AstStatDeclareGlobal)

    AstStatDeclareGlobal(
        const Location& location,
        const AstName& name,
        const Location& nameLocation,
        AstType* type,
        const Location& declareLocation
    );

    void visit(AstVisitor* visitor) override;

    AstName name;
    Location nameLocation;
    // Luwu Declare Statements (rfcs/declare-statements.md): null for `declare name`, which takes its type from the
    // environment. Upstream requires one.
    AstType* type;

    // Location of the leading 'declare' keyword token only.
    Location declareLocation;
};

class AstStatDeclareFunction : public AstStat
{
public:
    LUAU_RTTI(AstStatDeclareFunction)

    AstStatDeclareFunction(
        const Location& location,
        const AstName& name,
        const Location& nameLocation,
        const AstArray<AstGenericType*>& generics,
        const AstArray<AstGenericTypePack*>& genericPacks,
        const AstTypeList& params,
        const AstArray<AstArgumentName>& paramNames,
        bool vararg,
        const Location& varargLocation,
        AstTypePack* retTypes,
        const Location& declareLocation,
        const Location& functionLocation
    );

    AstStatDeclareFunction(
        const Location& location,
        const AstArray<AstAttr*>& attributes,
        const AstName& name,
        const Location& nameLocation,
        const AstArray<AstGenericType*>& generics,
        const AstArray<AstGenericTypePack*>& genericPacks,
        const AstTypeList& params,
        const AstArray<AstArgumentName>& paramNames,
        bool vararg,
        const Location& varargLocation,
        AstTypePack* retTypes,
        const Location& declareLocation,
        const Location& functionLocation
    );

    void visit(AstVisitor* visitor) override;

    bool isCheckedFunction() const;
    bool hasAttribute(AstAttr::Type attributeType) const;
    AstAttr* getAttribute(AstAttr::Type attributeType) const;

    AstArray<AstAttr*> attributes;
    AstName name;
    Location nameLocation;
    AstArray<AstGenericType*> generics;
    AstArray<AstGenericTypePack*> genericPacks;
    AstTypeList params;
    AstArray<AstArgumentName> paramNames;
    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): the attributes of each parameter, in order. Parameters
    // past the end of the array have none.
    AstArray<AstArray<AstAttr*>> paramAttributes{nullptr, 0};
    bool vararg = false;
    Location varargLocation;
    AstTypePack* retTypes;
    // Luwu try expressions: the errors `! E` says the function raises, or nullptr
    AstType* errorHint = nullptr;

    // Location of the leading 'declare' keyword token only.
    Location declareLocation;
    // Location of the 'function' keyword token only.
    Location functionLocation;
};

enum class AstTableAccess
{
    Read = 0b01,
    Write = 0b10,
    ReadWrite = 0b11,
};

std::string toString(AstTableAccess access);
template<>
std::optional<AstTableAccess> fromString<AstTableAccess>(std::string_view s);

struct AstDeclaredExternTypeProperty
{
    AstName name;
    Location nameLocation;
    AstType* ty = nullptr;
    bool isMethod = false;
    Location location;
    AstTableAccess access = AstTableAccess::ReadWrite;
};

enum class AstClassMemberVisibility
{
    Public,
    Private,
};

std::string toString(AstClassMemberVisibility visibility);

// Luwu Traits (rfcs/classes/traits.md): a word of `inherit(own & classes)` as written, for printing
struct AstClassInheritWordAt
{
    PlacementWord word;
    Location location;
    // the `&` before the word; nullopt for the first word
    std::optional<Location> ampersandLocation;
};

// Luwu Traits (rfcs/classes/traits.md): a placement written as the readers it has, `inherit(own & classes)`
struct AstClassInheritPattern
{
    // from `inherit` to its `)`, or to the last word when the `)` is missing
    Location location;
    // nullopt when `(` is missing, `inherit function f()`
    std::optional<Location> openParenLocation;
    std::optional<Location> closeParenLocation;
    AstArray<AstClassInheritWordAt> words;
    // the readers `words` name. In a class, the member's own placement has both `own` and `classes` for either one.
    Placement placement;
};

// Luwu Traits (rfcs/classes/traits.md): `pattern` as source text, like `inherit(own & classes)`. It keeps the order the user wrote and
// leaves out the words in `removed`.
std::string classInheritPatternText(const AstClassInheritPattern& pattern, Placement removed = Placement());

// Luwu Traits (rfcs/classes/traits.md): who may provide an expected member. `Any` is a bare `expect`.
enum class AstClassExpectTarget
{
    Any,
    // `expect class to implement`: only an implementing class
    Class,
    // `expect trait to implement`: only a trait that needs this one
    Trait,
};

template<>
std::optional<AstClassMemberVisibility> fromString<AstClassMemberVisibility>(std::string_view s);

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): `position(n)` or
// `position(none)` written on a field or a primary constructor parameter
struct AstClassPositionModifier
{
    // the whole modifier, `position(...)`
    Location location;
    // n, or nullopt for `position(none)`
    std::optional<unsigned> position;
};

// Luwu Classes (rfcs/classes): the modifiers a class's or trait's fields and functions both take. What only one of them takes,
// like a field's `const`, is on its own struct.
struct AstClassMemberModifiers
{
    // Location of `public` or `private`; nullopt when neither is written.
    std::optional<Location> qualifierLocation = std::nullopt;
    AstClassMemberVisibility visibility = AstClassMemberVisibility::Public;
    // Luwu Traits (rfcs/classes/traits.md): location of `expect` in a trait's `expect name: T` or `expect function name(self)`,
    // a member every implementing class must declare itself. An expected function's `function` is a signature with an empty
    // body. nullopt for a provided member, and always in a class.
    std::optional<Location> expectLocation = std::nullopt;
    // Luwu Traits (rfcs/classes/traits.md): who may provide an expected member, and the `class to implement` or
    // `trait to implement` phrase that says so
    AstClassExpectTarget expectTarget = AstClassExpectTarget::Any;
    std::optional<Location> expectTargetLocation = std::nullopt;
    // Luwu Traits (rfcs/classes/traits.md): location of `scoped` in a trait's `scoped species = value` or `scoped function
    // name`. A scoped member is in the trait's slot of each implementing class, and only `obj:Trait.name` and
    // `Class:Trait.name` reach it. Its placement says where a field is: on each object by default, or on the class when
    // `shared` or `static`.
    std::optional<Location> scopedLocation = std::nullopt;
    // Luwu Traits (rfcs/classes/traits.md): who reads the member, whether or not a modifier says so
    Placement placement;
    // Luwu Traits (rfcs/classes/traits.md): the `shared`, `static` or `own` it's written with. `None` for no modifier and for
    // an `inherit(...)` pattern.
    PlacementKeyword placementKeyword = PlacementKeyword::None;
    // Luwu Traits (rfcs/classes/traits.md): the placement written as `inherit(...)`, or nullptr
    AstClassInheritPattern* inheritPattern = nullptr;
    // Luwu Traits (rfcs/classes/traits.md): the keyword's or the pattern's location; nullopt without a placement modifier
    std::optional<Location> placementLocation = std::nullopt;
    // Luwu Traits (rfcs/classes/traits.md): location of `final` in a trait's `final function`, which no implementing class may
    // define itself, or `final name = value`: a const field only the trait sets, from its default; not even an implementing
    // class's `__init` can write it. nullopt in a class.
    std::optional<Location> finalLocation = std::nullopt;
    // Luwu Traits (rfcs/classes/traits.md): the trait in a class's `Animal.species = value`, which gives that trait's scoped
    // field `species` its value for the class, or in `function Json.name`, an implementation of that trait's `name`. Neither
    // is a member of the class. nullptr otherwise.
    AstExpr* qualifiedTrait = nullptr;
};

struct AstClassProperty : AstClassMemberModifiers
{
    AstName name;
    Location nameLocation;
    std::optional<Location> typeColonLocation = std::nullopt;
    AstType* ty = nullptr;
    bool hasSemicolon = false;
    bool isConst = false;
    // Location of the `const` keyword; nullopt when isConst is false.
    std::optional<Location> constLocation = std::nullopt;
    // Location of the `=` token; nullopt when defaultValue is nullptr, except in a declared class, where
    // `name = T` has one and no defaultValue (see AstStatDeclareClass).
    std::optional<Location> equalsLocation = std::nullopt;
    AstExpr* defaultValue = nullptr;
    // Attributes written above the field, e.g. `@deprecated`. A method's attributes live on its
    // AstExprFunction instead, since that is where a function's attributes already are.
    AstArray<AstAttr*> attributes{nullptr, 0};
    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the field's `position(n)`
    std::optional<AstClassPositionModifier> positionModifier = std::nullopt;
};

struct AstClassMethod : AstClassMemberModifiers
{
    Location keywordLocation;
    AstName functionName;
    Location nameLocation;
    AstExprFunction* function = nullptr;
    bool hasSemicolon = false;
    // Luwu Traits (rfcs/classes/traits.md): `expect function name?(self)`, an expected function a class may leave out; reading
    // it on such a class gives nil. Only set together with expectLocation.
    bool isOptional = false;
};

// Luwu Classes (rfcs/classes): a field or a function in a class's or trait's body
class AstClassMember : public Variant<AstClassProperty, AstClassMethod>
{
public:
    using Variant::Variant;

    const AstClassMemberModifiers& modifiers() const;
    AstName name() const;
    const Location& nameLocation() const;
};

// Luwu Traits (rfcs/classes/traits.md): where a function lives when it's written without a placement modifier: a name the
// language gives a meaning has its own placement (ClassMemberNames.h), a method (`self`) is shared, and any other function,
// a class method (`Self`) among them, is static
Placement defaultFunctionPlacement(AstName name, const AstExprFunction& function);

// Luwu Traits (rfcs/classes/traits.md): whether a field is each object's: objects read it, neither `own` nor `classes` does,
// and it isn't scoped to a trait or a class's value of a trait's scoped field
bool isObjectField(const AstClassProperty& prop);

// Luwu Traits (rfcs/classes/traits.md): whether each object has its own value of a trait's scoped field, or of the one a class
// gives a value (`Animal.species = value`): neither `own` nor `classes` reads it
bool isScopedPerObject(const AstClassProperty& prop);

// Luwu Traits (rfcs/classes/traits.md): whether a class's function takes `self` first, as a method does
bool hasSelfParameter(const AstExprFunction& fn);

// Luwu Tags (rfcs/tags.md): whether an `inherit(...)` pattern may have the word: `tags` needs DebugLuwuTags
bool isPlacementWordEnabled(PlacementWord word);

// Luwu Integers (rfcs/integers.md): whether an integer literal is a constant that fits inline. `negated` is for
// a literal after `-`. A bigint literal is built at load time. Negating an unsigned literal raises.
bool isInlineIntegerConstant(const AstExprConstantInteger* literal, bool negated);

// Luwu Classes (rfcs/classes): a field default that is a compile-time constant can be stored on
// the class itself and copied into every new instance without a `__defaults` closure. Anything else --
// a table literal, a call, a concatenation of locals -- needs the closure to evaluate it again on each
// construction (a `= {}` default must hand out a *fresh* table).
// Deliberately syntactic: the compiler asks in ClassMemberSynthesis, before constant folding, and only
// needs a subset of what folding will later recognize (see getConstantIndex).
bool isConstantClassDefault(AstExpr* expr);
// Luwu Traits (rfcs/classes/traits.md): whether a class's function takes `Self` first, as a class method does
bool hasClassParameter(const AstExprFunction& fn);

// Luwu Traits (rfcs/classes/traits.md): the values that use a metamethod as their own, `own` and `classes`. A written placement gives a metamethod to every value it names (`static function
// __lt(a, b)` in a trait gives it to the trait value and each implementing class's value), and so does a first parameter
// `Self`. Without either, a metamethod is only its objects'. ClassMemberName::onValues says which names can be.
Placement valueMetamethodPlacement(const AstClassMethod& method);

// Luwu Traits (rfcs/classes/traits.md): whether a metamethod is the declaring value's alone, which the compiler puts in
// that value's metatable without a member slot: `function __tostring(Self)` or `static function __tostring(Self)` in a
// class, `own function __tostring(trait)` in a trait.
bool isValueMetamethod(const AstClassMethod& method, bool inTrait);

// Luwu Classes (rfcs/classes): the access specifier and modifiers written directly on a primary
// constructor parameter, Kotlin-style: `class SshKey(public const public_key: string)`. A parameter
// that carries neither is described by a default-constructed instance of this.
struct AstClassPrimaryConstructorParamQualifiers
{
    // Location of the `public`/`private` keyword in front of the parameter; nullopt when absent.
    std::optional<Location> qualifierLocation = std::nullopt;
    AstClassMemberVisibility visibility = AstClassMemberVisibility::Public;
    // Location of the `const` modifier; nullopt when the parameter's field is not const.
    std::optional<Location> constLocation = std::nullopt;
    bool isConst = false;
    // Luwu Declare Statements (rfcs/declare-statements.md): the `=` of `name = T` in a declared class's primary
    // constructor, where the parameter's type is its annotation and it has a default.
    std::optional<Location> declaredDefaultLocation = std::nullopt;
    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the parameter's
    // `position(n)`, which replaces the position of its index
    std::optional<AstClassPositionModifier> positionModifier = std::nullopt;
};

// Luwu Classes (rfcs/classes): the primary constructor of a class, `class Cat(name: string, age = 0)`.
// A class using the default (POD) table constructor has none of these at all; a class written as
// `class Cat()` has one with zero parameters, which is what deliberately disables the table constructor.
//
// Parameters are ordinary function parameters -- annotations and default values both optional -- and
// each one implicitly declares a field of the same name, public and non-const unless the parameter
// says otherwise (see argsQualifiers) or the class body restates it. They are only in scope within
// the class body's field initializer expressions, never within its methods.
struct AstClassPrimaryConstructor
{
    // Location of the `public`/`private` keyword before the parameter list; nullopt when absent.
    std::optional<Location> qualifierLocation = std::nullopt;
    AstClassMemberVisibility visibility = AstClassMemberVisibility::Public;
    AstArray<AstLocal*> args;
    // Parallel to `args`; an entry is nullptr when that parameter has no default value.
    AstArray<AstExpr*> argsDefaults;
    // Parallel to `args`; the access specifier and modifiers written on each parameter, if any.
    AstArray<AstClassPrimaryConstructorParamQualifiers> argsQualifiers;
    // Location of the parameter list, parentheses included.
    Location argLocation;
};

// Luwu Traits (rfcs/classes/traits.md): one entry of a class's `implements` list or a trait's `needs` list:
// `Element("div")`, `Iterable<number>`, `mod.Trait`.
struct AstClassTraitRef
{
    // The trait value: a name, or a name indexed with `.` (`mod.Trait`).
    AstExpr* trait = nullptr;
    // The whole entry, generic and trait arguments included.
    Location location;
    AstArray<AstTypeOrPack> typeArguments{nullptr, 0};
    // Whether the entry has a trait argument list, even an empty one: `Element()` passes no arguments, but says so.
    bool hasArgs = false;
    // Trait arguments, parsed like a class field's default value: one function scope deeper than the class, with the
    // class's primary constructor parameters in scope.
    AstArray<AstExpr*> args{nullptr, 0};
    Location argsLocation;
    // Luwu Enums (rfcs/nested-declarations.md): the unwritten first entry a variant gets for the trait or enum it's declared
    // in. `location` is the `variant` word, or the declaration's keyword when it has none.
    bool isVariantOf = false;
    // Luwu Tags (rfcs/tags.md): the entry is a copy of another tag's in `tag A, B implements C<number>`. Both have the same
    // `typeArguments` nodes. Only the written entry visits those nodes.
    bool isCopy = false;
    // Luwu Tags (rfcs/tags.md): the unwritten last entry a tag gets for its `with` body. `location` is the `with`.
    bool isTagBody = false;
};

// Luwu Tags (rfcs/tags.md): which kind of tag an AstStatClass declares, if any. A tag has no class at runtime.
enum class AstTagKind
{
    None,
    // `tag Continue`: a tag that holds no value
    Bodyless,
    // `tag Wins(count: number)`: a tag that holds one value. `Wins` is a tag too, and calling it makes the tags that hold
    // a value.
    OneValue,
};

class AstStatClass;

// Luwu Nested Declarations (rfcs/nested-declarations.md): a type, class or trait declared in a class or trait body. One
// of `typeAlias` and `classDecl` is set.
// Its placement is `own` unless one is written. `expect`, `scoped` and `final` are errors on it and stay unset.
struct AstClassNestedDeclaration : AstClassMemberModifiers
{
    // A nested class or trait is `own const` by default. With a placement written it's const only when `const` is written
    // too: `own class Child` is a field the outer value can reassign.
    bool isConst = true;
    std::optional<Location> constLocation = std::nullopt;
    // Luwu Enums (rfcs/nested-declarations.md): the `variant` or `associated` written before the declaration. A class,
    // trait or enum declared in an enum is a variant unless it's written `associated`, and one declared in a trait is a
    // variant only when it's written `variant`.
    std::optional<Location> variantLocation = std::nullopt;
    std::optional<Location> associatedLocation = std::nullopt;
    AstStatTypeAlias* typeAlias = nullptr;
    AstStatClass* classDecl = nullptr;

    Location location() const;
};

// Luwu Nested Declarations (rfcs/nested-declarations.md): whether a type, class or trait declared in a trait is a member
// of the classes implementing it too (`static`, `shared` or an `inherit(...)` with `classes`)
bool reachesImplementingClasses(const AstClassNestedDeclaration& nested);

// Luwu Tags (rfcs/tags.md): the parts of a `tag` statement that other classes don't have
struct AstTagStatement
{
    // this bodyless tag follows the previous one after a comma (`tag Cats, Dogs` is two declarations)
    bool continuesList = false;
    // A tag declared in a function or block, whose name is a local like any other. Each run of the statement declares a new
    // tag. Its tagKind is Bodyless or OneValue.
    bool isLocal = false;
    // This trait is the `with ... end` body of a tag or of a comma list of tags. The parser puts it before the tags. Its
    // `keywordLocation` is the `with`, and its `name` can't be spelled in code.
    bool isBody = false;
    // the `with` body written after this tag. In a comma list, only the last tag has it.
    class AstStatClass* body = nullptr;
    // For the body of a single tag: that tag, and the type of `self` and `Self` (`Meters`, `Box<T>`). Null for a shared body.
    class AstStatClass* bodyOf = nullptr;
    class AstTypeReference* selfType = nullptr;
};

class AstStatClass : public AstStat
{
public:
    LUAU_RTTI(AstStatClass)

    AstLocal* name;
    AstArray<AstClassMember> members;
    bool exported;
    // The `export` keyword, when the parser recorded where it's written. Attributes go before it.
    std::optional<Location> exportLocation;
    AstArray<AstGenericType*> generics;
    AstArray<AstGenericTypePack*> genericPacks;
    // Null when the class has no primary constructor, i.e. it uses the default table constructor.
    AstClassPrimaryConstructor* primaryConstructor = nullptr;
    // Set once the class's closing `end` has actually been matched, as opposed to being
    // synthesized by error recovery. Mirrors AstStatBlock::hasEnd.
    bool hasEnd = false;

    AstStatClass(
        const Location& location,
        AstLocal* name,
        AstArray<AstClassMember> members,
        bool exported,
        const Location& keywordLocation,
        const AstArray<AstGenericType*>& generics = {},
        const AstArray<AstGenericTypePack*>& genericPacks = {},
        AstClassPrimaryConstructor* primaryConstructor = nullptr
    );

    void visit(AstVisitor* visitor) override;

    // Location of the leading 'class' keyword token only (not 'export').
    Location keywordLocation;

    // Attributes written above this declaration, e.g. `@deprecated`. Empty when there are none.
    AstArray<AstAttr*> attributes{nullptr, 0};

    // Luwu Traits (rfcs/classes/traits.md): `trait Name ... end` is parsed as a class with this set. A trait's primary
    // constructor holds its trait parameters (`trait Element(tag: string)`), and `keywordLocation` is its `trait`.
    bool isTrait = false;
    // Luwu Enums (rfcs/nested-declarations.md): `enum Name ... end` is a trait with this set too. Only the variants
    // declared in its body can implement or need it. Any class can implement a trait that is one of the variants.
    // `keywordLocation` is its `enum`.
    bool isEnum = false;
    // Luwu Traits (rfcs/classes/traits.md): the object a trait's field defaults initialize, when one of them uses `Self`
    // (the class of this object). The compiler's `__traitinit` takes it as its `self`.
    AstLocal* initSelf = nullptr;
    // Luwu Traits (rfcs/classes/traits.md): a class's `implements` list. Always empty on a trait.
    AstArray<AstClassTraitRef> implements{nullptr, 0};
    // Luwu Traits (rfcs/classes/traits.md): the `implements` and `needs` keywords; nullopt when the list is absent.
    // Luwu Tags (rfcs/tags.md): in `tag A, B implements C`, both tags have the list and only `B` has its location.
    std::optional<Location> implementsLocation = std::nullopt;
    std::optional<Location> needsLocation = std::nullopt;
    // Luwu Traits (rfcs/classes/traits.md): a trait's `needs` list; entries never have trait arguments. Always empty on a class.
    AstArray<AstClassTraitRef> needs{nullptr, 0};
    // Luwu Traits (rfcs/classes/traits.md): every `inherit(...)` written in the body, the ones whose member isn't typed yet
    // included, for editors to complete
    AstArray<AstClassInheritPattern*> inheritPatterns{nullptr, 0};
    // Luwu Classes (rfcs/classes): upstream Luau's `open class` and `extends Base`, which are parse errors since Luwu has
    // no inheritance. They're kept so tools can rewrite upstream classes. Null and nullopt when not written.
    std::optional<Location> openLocation = std::nullopt;
    std::optional<Location> extendsLocation = std::nullopt;
    AstExpr* extendsBase = nullptr;
    // Luwu Tags (rfcs/tags.md): a tag, whose `keywordLocation` is its `tag`
    AstTagKind tagKind = AstTagKind::None;
    // Luwu Tags (rfcs/tags.md): how the `tag` statement declares it
    AstTagStatement tagStatement;
    // Luwu Classes (rfcs/classes): where a class, trait, or enum is declared. Declarations nested in its body have
    // the same scope.
    enum class Scope : uint8_t
    {
        // a global of the module
        Module,
        // A local of the block it's in. It hoists to the start of that block.
        Block,
        // A local of a block in a function or loop. Each run of the statement creates another class.
        EachRun,
    };
    // allow(crowded-struct): no other field here says where the statement is
    Scope scope = Scope::Module;

    bool isBlockScoped() const
    {
        return scope != Scope::Module;
    }

    bool isNewEachRun() const
    {
        return scope == Scope::EachRun;
    }

    // Luwu Tags (rfcs/tags.md): whether this is a tag with a `with` body, the last trait it implements
    bool hasTagBody() const
    {
        return isTag() && implements.size > 0 && implements.data[implements.size - 1].isTagBody;
    }

    // whether code reads this declaration through the local `name`, not through a global of that name
    bool bindsLocal() const
    {
        return tagStatement.isLocal || isBlockScoped();
    }

    // Luwu Nested Declarations (rfcs/nested-declarations.md): the types, classes and traits declared in the body, in
    // declaration order
    AstArray<AstClassNestedDeclaration> nestedDeclarations{nullptr, 0};
    // Luwu Enums (rfcs/nested-declarations.md): every `variant` and `associated` written in the body. Autocomplete needs
    // the ones that have no declaration after them yet.
    AstArray<Location> variantWordLocations{nullptr, 0};
    // Luwu Nested Declarations (rfcs/nested-declarations.md): the class or trait this one is declared in, or nullptr. A
    // nested class's `name` is its qualified name, `List.Node`, which no expression can spell.
    AstStatClass* outerClass = nullptr;

    // Luwu Enums (rfcs/nested-declarations.md): the trait or enum this class, trait or enum is a variant of: its outer
    // class when it's written `variant`, or declared in an enum without `associated`. A variant class implements it, and a
    // variant trait or enum needs it, through the first entry of `implements` or `needs` (AstClassTraitRef::isVariantOf).
    AstStatClass* variantOf = nullptr;

    // Luwu Enums (rfcs/nested-declarations.md): the keyword that declares it: "class", "trait" or "enum"
    const char* kindName() const;

    // Luwu Tags (rfcs/tags.md): what the class makes, as the word of a placement that reaches it. It's `Tags` for a tag and
    // `Objects` for a class.
    PlacementWord instanceWord() const;

    // Luwu Nested Declarations (rfcs/nested-declarations.md): `own const Argument = class InvalidArgument ... end` declares
    // a nested class under another member name. `name`'s path ends in the member name (`Error.Argument`), and the class's
    // name is the one written after `class`. Both are nullopt without a member name.
    std::optional<Location> memberNameLocation = std::nullopt;
    std::optional<Location> equalsLocation = std::nullopt;
    AstName writtenName;

    // Luwu Nested Declarations (rfcs/nested-declarations.md): the class's name, as written after `class`: `Node` for
    // `List.Node`, `InvalidArgument` for `own const Argument = class InvalidArgument`
    const char* declaredName() const;
    // Luwu Nested Declarations (rfcs/nested-declarations.md): the member of the outer class that holds a nested class:
    // `Node` for `List.Node`, `Argument` for `own const Argument = class InvalidArgument`
    const char* memberName() const;
    // Luwu Tags (rfcs/tags.md): the `__wrap` of the `with` body that a call on this tag runs, or nullptr
    AstExprFunction* tagWrap() const;
    // Luwu Tags (rfcs/tags.md): whether only the `with` body may read this tag's field, or make its values
    bool hasPrivateTagField() const;
    bool hasPrivateTagConstructor() const;
    // Luwu Tags (rfcs/tags.md): whether this declares a tag (`tag None` or `tag Wins(count: number)`)
    bool isTag() const
    {
        return tagKind != AstTagKind::None;
    }
};

// Luwu Traits (rfcs/classes/traits.md): a class's or trait's members by name, from one pass over its body, for the checks
// that ask what it declares. A qualified member (`function Json.name`) gives another trait's member a value and isn't in
// the index.
class AstClassMemberIndex
{
public:
    struct Entry
    {
        // the first member with the name
        const AstClassMember* member = nullptr;
        // the first member with the name that isn't an expectation
        const AstClassMember* provided = nullptr;
        // whether an object field (isObjectField) has the name. Such a field restates the primary constructor parameter.
        bool objectField = false;
        // whether a field with the name has a default value
        bool fieldHasDefault = false;
        // the index of the primary constructor parameter with the name
        std::optional<size_t> parameter;
    };

    explicit AstClassMemberIndex(const AstStatClass& cls);

    const Entry* find(std::string_view name) const;
    // Where the class declares `name`: its member, the primary constructor for `__init`, or the primary constructor
    // parameter of that name
    std::optional<Location> location(std::string_view name) const;
    // Where the class declares a member `name` it provides rather than expects
    std::optional<Location> providedLocation(std::string_view name) const;

    // a method named `__init`, an expected one included, or a primary constructor
    bool hasConstructor = false;
    // a `__create` that isn't an expectation
    bool definesCreate = false;
    // an expected `__init`
    bool expectsInit = false;

private:
    const AstClassPrimaryConstructor* primaryConstructor;
    std::unordered_map<std::string_view, Entry> entries;
};

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the position a numerical
// field's name spells (`1: string`), or nullopt for any other name
std::optional<unsigned> classNumericalFieldPosition(AstName name);
// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): whether any primary
// constructor parameter has a `position(n)` or `position(none)` modifier. Then every one needs one, and a parameter
// without one has no position.
bool classParametersWritePositions(const AstClassPrimaryConstructor& ctor);

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the position a body field
// writes, with `position(n)` or its numerical name; nullopt for none or `position(none)`
std::optional<unsigned> classFieldWrittenPosition(const AstClassProperty& prop);

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the member at a position
struct AstClassPosition
{
    // the field's name; empty for a position nothing has
    AstName name;
    // where the position comes from: the `position(n)` modifier, a numerical name, or the parameter
    Location location;
    // whether a `position(n)` modifier gives the position
    bool fromModifier = false;
};

// Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md): the positions of a class or
// trait. A primary constructor parameter has the position of its index unless it's written `position(n)` or
// `position(none)`, and a body field that claims a position takes it from the parameter that had it implicitly.
struct AstClassPositions
{
    // two members that claim one position, which only the parser reports
    struct Overlap
    {
        AstClassPosition first;
        AstClassPosition second;
        unsigned position = 0;
    };

    // the positions objects read, position 1 first. Entries with an empty name are skipped positions.
    std::vector<AstClassPosition> objects;
    // the positions the class or trait value reads (`static`, `own`, `shared`), position 1 first
    std::vector<AstClassPosition> values;
    // a trait's: the positions it gives or expects on the class values of its classes (`static`, `shared`,
    // `inherit(classes)`, `expect own`)
    std::vector<AstClassPosition> classValues;
    std::vector<Overlap> overlaps;

    explicit AstClassPositions(const AstStatClass& cls);
};

// Luwu Declare Statements (rfcs/declare-statements.md): `[export] declare class`, a class that exists at runtime but
// whose implementation the type checker doesn't see (an embedder's class compiled into its binary, say), and
// `[export] class type`, the type alone. `declare class Name` is followed by the global holding it,
// `declare Name: class<Name>`. Its shape is
// parsed with the class grammar, minus implementations: methods are signatures and `name = T` is a field or primary
// constructor parameter of type T that has a default. The shape is never a statement of its own, and this node's
// visit only walks its type annotations, so nothing treats a declared class as a class it can compile or run.
class AstStatDeclareClass : public AstStat
{
public:
    LUAU_RTTI(AstStatDeclareClass)

    AstStatDeclareClass(const Location& location, AstStatClass* shape, std::optional<Location> declareLocation);

    void visit(AstVisitor* visitor) override;

    AstStatClass* shape;

    // Location of the leading 'declare' keyword token only. Unset for `class type Name`, which declares no value.
    std::optional<Location> declareLocation;
};

struct AstTableIndexer
{
    AstType* indexType;
    AstType* resultType;
    Location location;

    AstTableAccess access = AstTableAccess::ReadWrite;
    std::optional<Location> accessLocation;
    // Attributes written above the indexer, e.g. `{ @deprecated [string]: number }`. An array-like
    // table type `{T}` desugars to an indexer, so its attributes land here too.
    AstArray<AstAttr*> attributes{nullptr, 0};
};

class AstStatDeclareExternType : public AstStat
{
public:
    LUAU_RTTI(AstStatDeclareExternType)

    AstStatDeclareExternType(
        const Location& location,
        const AstName& name,
        std::optional<AstName> superName,
        const AstArray<AstDeclaredExternTypeProperty>& props,
        const Location& declareLocation,
        const Location& classLocation,
        const std::optional<Location>& extendsLocation,
        AstTableIndexer* indexer = nullptr,
        const AstArray<AstGenericType*>& generics = {},
        const AstArray<AstGenericTypePack*>& genericPacks = {}
    );

    void visit(AstVisitor* visitor) override;

    AstName name;
    std::optional<AstName> superName;

    AstArray<AstDeclaredExternTypeProperty> props;
    AstTableIndexer* indexer;

    AstArray<AstGenericType*> generics;
    AstArray<AstGenericTypePack*> genericPacks;

    // Location of the leading 'declare' keyword token only.
    Location declareLocation;
    // Location of the 'class' or 'type' keyword token only.
    Location classLocation;
    // Location of the 'extends' keyword token only; nullopt when there's no superclass clause.
    std::optional<Location> extendsLocation;

    // Luwu Declare Statements (rfcs/declare-statements.md): `export declare extern type`. Outside definition files
    // an extern type is scoped like a type alias, so only an exported one is visible to a module that requires this
    // one. The `export` and `with` keywords' locations; `with` is optional there.
    std::optional<Location> exportLocation;
    std::optional<Location> withLocation;
    // Luwu: the type's name, which the statement's location no longer starts at, and the supertype's name, which an
    // error about the supertype underlines instead of the whole declaration.
    Location nameLocation;
    std::optional<Location> superNameLocation;
};

class AstType : public AstNode
{
public:
    AstType(int classIndex, const Location& location)
        : AstNode(classIndex, location)
    {
    }

    AstType* asType() override
    {
        return this;
    }
};

class AstTypeReference : public AstType
{
public:
    LUAU_RTTI(AstTypeReference)

    AstTypeReference(
        const Location& location,
        std::optional<AstName> prefix,
        AstName name,
        std::optional<Location> prefixLocation,
        const Location& nameLocation,
        bool hasParameterList = false,
        const AstArray<AstTypeOrPack>& parameters = {},
        AstLocal* prefixLocal = nullptr
    );

    void visit(AstVisitor* visitor) override;

    bool hasParameterList;
    std::optional<AstName> prefix;
    std::optional<Location> prefixLocation;
    AstLocal* prefixLocal = nullptr;
    AstName name;
    Location nameLocation;
    AstArray<AstTypeOrPack> parameters;
    // Luwu bundles: `.(A, B)`, which the parser writes as `bundle.Bundle2<A, B>` (Parser::parseDotPositionalType)
    bool fromDotPositional = false;

    // Luwu Nested Declarations (rfcs/nested-declarations.md): every qualifier of `A.B.C` or `A<T>.B`, outermost first.
    // Empty for `name` and `prefix.name`; when it isn't, `prefix` is the first qualifier's name.
    AstArray<AstTypeReferenceQualifier> qualifiers{nullptr, 0};

    // Luwu Nested Declarations (rfcs/nested-declarations.md): when the reference's first name is a declaration nested in a
    // body the reference is in, that declaration's qualified name: `Status.Markers` for `Markers` and `Markers.Complete`
    AstName nestedName;

    // Luwu Nested Declarations (rfcs/nested-declarations.md): the key a type's scope binds this reference's prefix under
    // (Scope::importedTypeBindings), the qualifiers joined with `.`: `m.Response` for `m.Response.Success`. The first
    // is `nestedName` when that's set. Only for a reference with a prefix.
    std::string prefixKey() const;
    // Luwu Nested Declarations (rfcs/nested-declarations.md): the type arguments of every qualifier and then the
    // reference's, which is the order a member type's parameters are in (the outer type's come first). That's
    // `parameters` when there are no qualifiers, and otherwise a copy in `storage`.
    AstArray<AstTypeOrPack> allParameters(std::vector<AstTypeOrPack>& storage) const;
    // whether any qualifier or the name has a type argument list
    bool hasAnyParameterList() const;
};

struct AstTableProp
{
    AstName name;
    Location location;
    AstType* type;
    AstTableAccess access = AstTableAccess::ReadWrite;
    std::optional<Location> accessLocation;
    // Attributes written above the field, e.g. `{ @deprecated x: number }`. A raw allocation of
    // AstTableProp entries (TypeAttach makes one) must construct each entry in place.
    AstArray<AstAttr*> attributes{nullptr, 0};
};

class AstTypeTable : public AstType
{
public:
    LUAU_RTTI(AstTypeTable)

    AstTypeTable(const Location& location, const AstArray<AstTableProp>& props, AstTableIndexer* indexer = nullptr);

    void visit(AstVisitor* visitor) override;

    AstArray<AstTableProp> props;
    AstTableIndexer* indexer;

    // Luwu Nested Declarations (rfcs/nested-declarations.md): the `type Slot = T` entries in the braces, in order. Each is
    // a member type of the alias the table belongs to, and the entries in the braces name each other unqualified.
    AstArray<AstStatTypeAlias*> declarations{nullptr, 0};
};

class AstTypeFunction : public AstType
{
public:
    LUAU_RTTI(AstTypeFunction)

    AstTypeFunction(
        const Location& location,
        const AstArray<AstGenericType*>& generics,
        const AstArray<AstGenericTypePack*>& genericPacks,
        const AstTypeList& argTypes,
        const AstArray<std::optional<AstArgumentName>>& argNames,
        AstTypePack* returnTypes
    );

    AstTypeFunction(
        const Location& location,
        const AstArray<AstAttr*>& attributes,
        const AstArray<AstGenericType*>& generics,
        const AstArray<AstGenericTypePack*>& genericPacks,
        const AstTypeList& argTypes,
        const AstArray<std::optional<AstArgumentName>>& argNames,
        AstTypePack* returnTypes
    );

    void visit(AstVisitor* visitor) override;

    bool isCheckedFunction() const;
    bool hasAttribute(AstAttr::Type attributeType) const;
    AstAttr* getAttribute(AstAttr::Type attributeType) const;

    AstArray<AstAttr*> attributes;
    AstArray<AstGenericType*> generics;
    AstArray<AstGenericTypePack*> genericPacks;
    AstTypeList argTypes;
    AstArray<std::optional<AstArgumentName>> argNames;
    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): the attributes of each parameter, in order. Parameters
    // past the end of the array have none.
    AstArray<AstArray<AstAttr*>> argAttributes{nullptr, 0};
    AstTypePack* returnTypes;
    // Luwu try expressions: the errors `! E` says the function raises, or nullptr
    AstType* errorHint = nullptr;
};

class AstTypeTypeof : public AstType
{
public:
    LUAU_RTTI(AstTypeTypeof)

    AstTypeTypeof(const Location& location, AstExpr* expr);

    void visit(AstVisitor* visitor) override;

    AstExpr* expr;
};

class AstTypeOptional : public AstType
{
public:
    LUAU_RTTI(AstTypeOptional)

    AstTypeOptional(const Location& location);

    void visit(AstVisitor* visitor) override;
};

class AstTypeUnion : public AstType
{
public:
    LUAU_RTTI(AstTypeUnion)

    AstTypeUnion(const Location& location, const AstArray<AstType*>& types);

    void visit(AstVisitor* visitor) override;

    AstArray<AstType*> types;
};

class AstTypeIntersection : public AstType
{
public:
    LUAU_RTTI(AstTypeIntersection)

    AstTypeIntersection(const Location& location, const AstArray<AstType*>& types);

    void visit(AstVisitor* visitor) override;

    AstArray<AstType*> types;
};

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `do block`, an expression that runs a block and evaluates to
// what its `give` gives. The block ends in a `give`, `return`, `break` or `continue` (see Parser::parseDoExpr);
// a `give` in a nested block exits early. There is no closing `end`.
class AstExprDo : public AstExpr
{
public:
    LUAU_RTTI(AstExprDo)

    AstExprDo(const Location& location, AstStatBlock* body);

    void visit(AstVisitor* visitor) override;

    AstStatBlock* body;

    // Written as `x or return v`, `x or break` or `x or give v` rather than with `do`: the body is that one statement
    // (see Parser::parseOrLeave). It has no value of its own: a `give` in it gives from the enclosing `do` expression.
    bool shorthand = false;

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): made by `x is A | B` to read a value that isn't a
    // local once (see Parser::makePatternCheck). The body is that value's hidden `local` and a `give` of the test.
    bool fromPattern = false;

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): set when several names of a pattern are read from the
    // same hidden local. It's the first `do` that reads from it, which can be this one, and its body starts with the
    // local's declaration. The body of each later `do` is only its `give`.
    AstExprDo* declarationOwner = nullptr;
    // The declaration this `do` runs before its body, or nullptr when the body holds every statement
    class AstStat* repeatedDeclaration() const;

    // Does every path leave it with `return`, `break` or `continue`, so it never has a value? True for the shorthand,
    // and for a `do` expression with no `give` of its own.
    bool alwaysLeaves() const;

    // The `give`s that give this expression's value, the shorthand's included: not those of a nested `do` expression
    // or function
    std::vector<class AstStatGive*> gives() const;
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): one alternative of a pattern, the alternatives joined by
// `|` after `is` or `implements`
struct AstPatternAlternative
{
    enum Kind
    {
        // `nil`, `none` or a literal, compared with `==`
        Value,
        // A primitive tag (`string`, `integer`, `object`): what `type()` gives
        Tag,
        // A name or a dotted path: the value is an instance of it when it holds a class, and equal to it otherwise
        Class,
        // A trait after `implements`: the value's class implements it
        Trait,
        // Luwu bundles: `.(a, b)`, a bundle of exactly that many values (or at least that many, ending in `..`)
        Bundle,
        // `{ kind is "Join", player }`, a plain table whose keys match. Its keys are in `fields`.
        Table,
    };

    Kind kind = Value;
    Location location;
    // The literal, `nil` or `none` for a Value, the class or trait as written for a Class or Trait, null for a Tag
    AstExpr* operand = nullptr;
    // A Tag's name
    AstName tag;
    // Luwu builtin classes: the Tag is what `typeof` names an object of a builtin class (`bundle`, `vec`), not `type`
    bool tagIsTypeof = false;
    // Luwu Destructuring (rfcs/destructuring.md): what the alternative binds, as written (`Cat(name)`, `Pod {x}`,
    // `vector {x, y, z}`, `.(a, b)`), or null. It's kept with no fields yet too, so autocomplete can offer them.
    const AstDestructurePattern* fields = nullptr;
    // Luwu bundles: a Bundle ending in `..` matches a bundle of at least as many values as it has elements, and
    // `.. as rest` binds the values after them
    bool openEnded = false;
    AstLocal* rest = nullptr;
    // A Table written `.{x}` after the key it's nested in (`pos.{x}`), which means `pos is { x }`
    bool dotted = false;
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `value is <pattern>`, `value is not <pattern>` or
// `value implements <traits>`. A `case` arm's pattern has no value: it matches the `match`'s subject.
class AstExprMatchPattern : public AstExpr
{
public:
    LUAU_RTTI(AstExprMatchPattern)

    AstExprMatchPattern(
        const Location& location,
        AstExpr* value,
        AstLocal* subject,
        const Location& keywordLocation,
        bool negated,
        bool implements,
        const AstArray<AstPatternAlternative>& alternatives
    );

    // The value and each alternative's operand, or `checked` for a visitor that asks for it (visitsPatternChecks)
    void visit(AstVisitor* visitor) override;

    // The matched value as written, or null in a `case` arm
    AstExpr* value;
    // The local holding the matched value: a `case` arm's `match` subject, or a hidden local a pattern that binds reads its
    // value into. Null when `value` is read directly.
    AstLocal* subject;
    // The keyword that starts the pattern. Empty for a pattern written without one (`case Name(foo)`).
    Location keywordLocation;
    bool hasKeyword() const
    {
        return keywordLocation.begin != keywordLocation.end;
    }
    // `is not`
    bool negated;
    // `implements`: every alternative is a Trait
    bool implements;
    // The `is not nil` that the parser adds to a key without a test in a table pattern (`{ player }`)
    bool implicit = false;
    AstArray<AstPatternAlternative> alternatives;
    // Luwu Destructuring (rfcs/destructuring.md): the patterns nested in its fields (`Cat(name is string)`) are clauses of
    // their own after it, so matching it only tests each alternative itself. Otherwise matching it tests them too.
    bool nestedPatternsAreClauses = false;
    // The names bound by a pattern with several alternatives (`Cat {name} | Dog {name}`). The clauses after the pattern
    // declare the names in this order. For the type checker, a clause's value finds the alternative that matched and
    // reads the name from it. The compiler reads each field once, into the local of its name, while it tests the
    // alternatives.
    AstArray<AstLocal*> bound{nullptr, 0};

    // What the pattern means as plain code, which the type checker checks: `x is 1 | string` is
    // `x == 1 or type(x) == "string"`, and `x is Point` is `class.isinstance(x, Point)`. The value is read in it once for
    // each alternative, and those reads aren't in the source, so only the type checker's visitors visit it
    // (AstVisitor::visitsPatternChecks).
    AstExpr* checked = nullptr;
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the value a `match` tests, from its header
struct AstMatchSubject
{
    // The value as written after `match` (or after `=` in `match const name = value`)
    AstExpr* value = nullptr;
    // The local each arm tests: the header's name, a hidden local holding the value, or the value itself when it's a
    // local and the header doesn't name it (so each arm narrows that local)
    AstLocal* local = nullptr;
    // The declaration of `local` that runs before the arms, or null when `value` is a local tested as itself
    AstStatLocal* declaration = nullptr;
    // Luwu try expressions: `value` as the `try` of `try e case ...`, null for a `match`. `try` raises an error again after
    // the arms when none of them matches it.
    AstExprTry* tried = nullptr;
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): one arm of a `match`
struct AstMatchArm
{
    enum Kind
    {
        // `case [name] [is pattern] [when ...] then`
        Case,
        // `when condition [when ...] then`, an arm with no pattern
        When,
        // `else`
        Else,
        // Luwu try expressions: `catch err then`, the same as `case is Err(err) then`. The parser writes the first two clauses:
        // one tests for an `Err` and one declares a hidden local with the error. The pattern tests that local.
        Catch,
        // Luwu try expressions: `then` after `try const x = e`. The clauses are the test for an `Ok`, the binding, then the
        // `when`s.
        TryThen,
        // Luwu try expressions: `else` after that `then`, for an `Ok` that a `when` turned down
        TryElse,
        // Luwu try expressions: the last arm of an expression whose other arms don't take every `Ok`. It gives the value of the
        // `Ok` and isn't in the source.
        TryOk,
    };

    // Luwu try expressions: which errors an arm after a `try` takes when its pattern matches. No arm takes a bug.
    enum ErrorTest
    {
        // The arm never matches an error, or doesn't belong to a `try`
        NoErrors,
        // The pattern doesn't test the error (`catch err`, `case other`)
        Failures,
        // The pattern tests the error (`catch err is string`). An `Error.Uncatchable` that passes the test is raised again.
        TestedFailures,
        // The same for a pattern that names the class of every error object it matches (`catch Error.Interrupt`). No other arm
        // takes an interrupt.
        NamedErrors,
    };

    Kind kind = Case;
    ErrorTest errors = NoErrors;
    // How many of `clauses` come before the first `when`. The compiler asks whether the arm takes the error before that
    // `when` runs. Set for the arms of a `try`.
    size_t headClauses = 0;
    // Luwu try expressions: whether the arm of a `try` takes every `Ok`
    bool takesEveryOk = false;
    // Luwu try expressions: whether the arm of a `try` takes every failure, as `catch err` does
    bool takesEveryFailure = false;
    // The keyword that opens the arm: `case`, `when`, `catch`, or `else`
    Location keywordLocation;
    // The arm's test of the subject followed by its `when` chain, in AstStatIf's convention: `condition` is the first
    // clause's expression and `clauses` is the whole chain when it has more than one clause. Null for `else`.
    AstExpr* condition = nullptr;
    AstArray<AstIfClause> clauses{nullptr, 0};
    std::optional<Location> thenLocation;
    // `case name` with no pattern and no `when`, which matches every value like `else`
    bool catchAll = false;
    // The name in `case name ...`, which holds the subject for the arm, or null. Its declaration is a clause that
    // AstVisitor skips (AstIfClause::fromPattern).
    AstLocal* binding = nullptr;
    // The arm's value in an AstExprMatch, null in an AstStatMatch
    AstExpr* value = nullptr;
    // The arm's block in an AstStatMatch, null in an AstExprMatch
    AstStatBlock* body = nullptr;

    // Visits the condition (see AstExprIfElse::visitCondition); nothing for `else`
    void visitCondition(AstVisitor* visitor) const;

    // The `_` in `case _ is P` that `case is P` can do without, or nothing when the arm has no such `_`
    std::optional<Location> unneededPlaceholder() const;

    // The arm's pattern: the test after `case [name]` and all its alternatives (`is A | B`), or null
    AstExpr* pattern() const;
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): does an arm run for every value that reaches the code
// after `arms`? The last arm of a `match` has to be an `else`, or a `case name` with no `when`. The arms of a `try` only
// have to take every `Ok`. `try` raises an error again when none of them matches it.
bool matchesEveryValue(const AstMatchSubject& subject, const AstArray<AstMatchArm>& arms);

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `match subject case ... then value ... else value`. The
// arms are tested in order and the first that matches gives the value. The last arm is an `else` or a catch-all.
class AstExprMatch : public AstExpr
{
public:
    LUAU_RTTI(AstExprMatch)

    AstExprMatch(const Location& location, const AstMatchSubject& subject, const AstArray<AstMatchArm>& arms);

    void visit(AstVisitor* visitor) override;

    AstMatchSubject subject;
    AstArray<AstMatchArm> arms;

    // Location of the `match` keyword only. The location of the node starts at the attributes.
    Location matchLocation;

    // Attributes written in front of it, like `@nonexhaustive`. Empty when there are none.
    AstArray<AstAttr*> attributes{nullptr, 0};
    // Luwu ok operators: the `?` of `value ? case ...`, which matches on a value that isn't ok. An ok value skips the
    // arms and is the match's value.
    std::optional<Position> okPosition;

    // Luwu try expressions: `arms` without a last arm that isn't written (AstMatchArm::TryOk)
    AstArray<AstMatchArm> writtenArms() const;
};

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `match subject case ... then block ... end`. The first arm
// that matches runs its block; with no `else`, a subject no arm matches runs nothing.
class AstStatMatch : public AstStat
{
public:
    LUAU_RTTI(AstStatMatch)

    AstStatMatch(const Location& location, const AstMatchSubject& subject, const AstArray<AstMatchArm>& arms, bool hasEnd);

    void visit(AstVisitor* visitor) override;

    AstMatchSubject subject;
    AstArray<AstMatchArm> arms;
    bool hasEnd;
    // The `end` that closes arms indented under `match`, when a second `end` at the `match`'s column closes the statement
    std::optional<Location> armsEndLocation;

    // Location of the `match` keyword only. The location of the node starts at the attributes.
    Location matchLocation;

    // Attributes written in front of it, like `@nonexhaustive`. Empty when there are none.
    AstArray<AstAttr*> attributes{nullptr, 0};
};

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `expr` without the parentheses around it.
AstExpr* withoutGroups(AstExpr* expr);

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `operand` (parenthesized or not) as a `do` expression that always leaves
// (AstExprDo::alwaysLeaves), or null.
AstExprDo* asLeave(AstExpr* operand);

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `expr` as `x or <leave>` or `x and <leave>` (asLeave), or null. As a
// whole statement, or as a declaration's or assignment's value, `x or <leave>` only completes when `x` is truthy, and
// `x and <leave>` when it's falsy.
class AstExprBinary* asLeaveGuard(AstExpr* expr);

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `expr` as `x or <leave>` (asLeaveGuard), or null.
class AstExprBinary* asOrLeave(AstExpr* expr);

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the `x and <leave>` in `x and <leave> or <leave>`, or null. Such an `expr`
// never completes: its left side is never truthy, so the right side always runs.
class AstExprBinary* asLeaveEitherWay(AstExpr* expr);

// Luwu ok operators: `expr` as `x ? <leave>` (asLeave), or null. As a whole statement, or as a declaration's or
// assignment's value, it only completes when `x` is ok.
class AstExprOkCoalesce* asOkLeave(AstExpr* expr);

// Luwu Do Expressions (rfcs/control-flow/do-expressions.md): can `expr` be a statement? It can when it is a leave guard
// (asLeaveGuard or asOkLeave), or an `or` or `and` whose right operand can be one: `x or y and continue`.
bool isLeaveStatement(AstExpr* expr);

// Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): `{ for ... in ... when ... give item }`, a table built by
// a loop. It is stored as the loop it runs: `loop` is an ordinary AstStatFor or AstStatForIn, so every pass that
// handles loops and if-local chains handles a comprehension through that code. A clause's `when` chain is the
// loop's `whenGuard` (an ordinary condition for a single plain `when`, the chain's `clauses` otherwise), the last
// statement of its body; destructured bindings' fields come before it. A following `for` clause is the last statement
// of the previous clause's body (or the only one of its `when` if), and the innermost body ends with `item`, an
// AstStatComprehensionItem. The loops' `doLocation` is the `give`.
class AstExprTableComprehension : public AstExpr
{
public:
    LUAU_RTTI(AstExprTableComprehension)

    AstExprTableComprehension(const Location& location, AstStat* loop, class AstStatComprehensionItem* item, unsigned clauseCount);

    void visit(AstVisitor* visitor) override;

    // The outermost clause's AstStatFor or AstStatForIn.
    AstStat* loop;
    class AstStatComprehensionItem* item;
    // The number of `for` clauses, 1 unless the comprehension flattens nested loops.
    unsigned clauseCount;
    // `it`, the table being built. It's in scope from the first clause's loop variables on, so the first clause's
    // source still reads an enclosing `it`.
    AstLocal* it = nullptr;
};

// Luwu Push and Pop Operators (rfcs/push-pop-operators.md): `<-container` removes the last element of `container` (or
// calls its `__pop`) and evaluates to it.
class AstExprPop : public AstExpr
{
public:
    LUAU_RTTI(AstExprPop)

    AstExprPop(const Location& location, AstExpr* expr);

    void visit(AstVisitor* visitor) override;

    AstExpr* expr;
};

// Luwu Negation Types (https://github.com/luau-lang/rfcs/blob/master/docs/negation-types.md): `~T`
class AstTypeNegation : public AstType
{
public:
    LUAU_RTTI(AstTypeNegation)

    AstTypeNegation(const Location& location, AstType* inner);

    void visit(AstVisitor* visitor) override;

    AstType* inner;
};

class AstExprError : public AstExpr
{
public:
    LUAU_RTTI(AstExprError)

    AstExprError(const Location& location, const AstArray<AstExpr*>& expressions, unsigned messageIndex);

    void visit(AstVisitor* visitor) override;

    AstArray<AstExpr*> expressions;
    unsigned messageIndex;
};

class AstStatError : public AstStat
{
public:
    LUAU_RTTI(AstStatError)

    AstStatError(const Location& location, const AstArray<AstExpr*>& expressions, const AstArray<AstStat*>& statements, unsigned messageIndex);

    void visit(AstVisitor* visitor) override;

    AstArray<AstExpr*> expressions;
    AstArray<AstStat*> statements;
    unsigned messageIndex;
};

class AstTypeError : public AstType
{
public:
    LUAU_RTTI(AstTypeError)

    AstTypeError(const Location& location, const AstArray<AstType*>& types, bool isMissing, unsigned messageIndex);

    void visit(AstVisitor* visitor) override;

    AstArray<AstType*> types;
    bool isMissing;
    unsigned messageIndex;
};

class AstTypeSingletonBool : public AstType
{
public:
    LUAU_RTTI(AstTypeSingletonBool)

    AstTypeSingletonBool(const Location& location, bool value);

    void visit(AstVisitor* visitor) override;

    bool value;
};

class AstTypeSingletonString : public AstType
{
public:
    LUAU_RTTI(AstTypeSingletonString)

    AstTypeSingletonString(const Location& location, const AstArray<char>& value);

    void visit(AstVisitor* visitor) override;

    AstArray<char> value;
};

class AstTypeGroup : public AstType
{
public:
    LUAU_RTTI(AstTypeGroup)

    explicit AstTypeGroup(const Location& location, AstType* type);

    void visit(AstVisitor* visitor) override;

    AstType* type;
};

class AstTypePack : public AstNode
{
public:
    AstTypePack(int classIndex, const Location& location)
        : AstNode(classIndex, location)
    {
    }
};

class AstTypePackExplicit : public AstTypePack
{
public:
    LUAU_RTTI(AstTypePackExplicit)

    AstTypePackExplicit(const Location& location, AstTypeList typeList);

    void visit(AstVisitor* visitor) override;

    AstTypeList typeList;
};

class AstTypePackVariadic : public AstTypePack
{
public:
    LUAU_RTTI(AstTypePackVariadic)

    AstTypePackVariadic(const Location& location, AstType* variadicType);

    void visit(AstVisitor* visitor) override;

    AstType* variadicType;
};

class AstTypePackGeneric : public AstTypePack
{
public:
    LUAU_RTTI(AstTypePackGeneric)

    AstTypePackGeneric(const Location& location, AstName name);

    void visit(AstVisitor* visitor) override;

    AstName genericName;
};

class AstVisitor
{
public:
    virtual ~AstVisitor() {}

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): does this visitor visit what a pattern means as plain
    // code (AstExprMatchPattern::checked) instead of the pattern as written? The type checker's passes do, since that's
    // what they check. Tools that work on the source and the compiler, which compiles the pattern itself, don't.
    virtual bool visitsPatternChecks() const
    {
        return false;
    }

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): does this visitor visit the clauses a pattern makes
    // (AstIfClause::fromPattern)? With LuwuVisitPatternClauses every visitor does unless it overrides this to opt out,
    // so every local a visitor sees has its declaration. Tools that work on the source opt out.
    virtual bool visitsPatternClauses() const;

    // Luwu unified AST walk: runs after a node's children, for every node whose `visit` was called, including when it
    // returned false. A visitor that needs context ("inside class X") pushes it in `visit` and pops it here instead of
    // walking the children by hand. It also runs while an exception unwinds the walk, so it must not throw.
    virtual void endVisit(class AstNode*) {}

    virtual bool visit(class AstNode*)
    {
        return true;
    }

    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): upstream forwards to
    // visit(AstNode*), but never reaches here because nodes don't visit their attributes. Luwu's nodes do,
    // so this returns false: an attribute's arguments are data, not code, and a visitor that typechecks,
    // compiles or lints expressions must not see them. A visitor that looks for what is at a position
    // overrides this to return true.
    virtual bool visit(class AstAttr*)
    {
        return false;
    }

    virtual bool visit(class AstGenericType* node)
    {
        return visit(static_cast<AstNode*>(node));
    }

    virtual bool visit(class AstGenericTypePack* node)
    {
        return visit(static_cast<AstNode*>(node));
    }

    virtual bool visit(class AstExpr* node)
    {
        return visit(static_cast<AstNode*>(node));
    }

    virtual bool visit(class AstExprGroup* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprConstantNil* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprConstantBool* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprConstantNumber* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprConstantInteger* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprConstantString* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprLocal* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprGlobal* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprVarargs* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprCall* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprIndexName* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprIndexExpr* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprFunction* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprTable* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprUnary* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprBinary* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprCompareChain* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprTypeAssertion* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprIfElse* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprTableComprehension* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprPop* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprDo* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprMatch* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprMatchPattern* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprInterpString* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprSelfClass* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprInstantiate* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprTry* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprOkStep* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprOkTest* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprOkChain* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprOkCoalesce* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprGlobDestructure* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }
    virtual bool visit(class AstExprError* node)
    {
        return visit(static_cast<AstExpr*>(node));
    }

    virtual bool visit(class AstStat* node)
    {
        return visit(static_cast<AstNode*>(node));
    }

    virtual bool visit(class AstStatBlock* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatIf* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatMatch* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatWhile* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatRepeat* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatBreak* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatContinue* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatComprehensionItem* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatGive* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatReturn* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatExpr* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatLocal* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatFor* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatForIn* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatAssign* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatCompoundAssign* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatPush* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatOkAssign* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatFunction* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatLocalFunction* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatTypeAlias* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatTypeFunction* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatDeclareFunction* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatDeclareGlobal* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatClass* node)
    {
        LUAU_ASSERT(FFlag::LuwuClasses);
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatDeclareExternType* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatDeclareClass* node)
    {
        return visit(static_cast<AstStat*>(node));
    }
    virtual bool visit(class AstStatError* node)
    {
        return visit(static_cast<AstStat*>(node));
    }

    // By default visiting type annotations is disabled; override this in your visitor if you need to!
    virtual bool visit(class AstType* node)
    {
        return false;
    }

    virtual bool visit(class AstTypeReference* node)
    {
        return visit(static_cast<AstType*>(node));
    }
    virtual bool visit(class AstTypeTable* node)
    {
        return visit(static_cast<AstType*>(node));
    }
    virtual bool visit(class AstTypeFunction* node)
    {
        return visit(static_cast<AstType*>(node));
    }
    virtual bool visit(class AstTypeTypeof* node)
    {
        return visit(static_cast<AstType*>(node));
    }
    virtual bool visit(class AstTypeOptional* node)
    {
        return visit(static_cast<AstType*>(node));
    }
    virtual bool visit(class AstTypeUnion* node)
    {
        return visit(static_cast<AstType*>(node));
    }
    virtual bool visit(class AstTypeIntersection* node)
    {
        return visit(static_cast<AstType*>(node));
    }
    virtual bool visit(class AstTypeNegation* node)
    {
        return visit(static_cast<AstType*>(node));
    }
    virtual bool visit(class AstTypeSingletonBool* node)
    {
        return visit(static_cast<AstType*>(node));
    }
    virtual bool visit(class AstTypeSingletonString* node)
    {
        return visit(static_cast<AstType*>(node));
    }
    virtual bool visit(class AstTypeGroup* node)
    {
        return visit(static_cast<AstType*>(node));
    }
    virtual bool visit(class AstTypeError* node)
    {
        return visit(static_cast<AstType*>(node));
    }

    virtual bool visit(class AstTypePack* node)
    {
        return false;
    }
    virtual bool visit(class AstTypePackExplicit* node)
    {
        return visit(static_cast<AstTypePack*>(node));
    }
    virtual bool visit(class AstTypePackVariadic* node)
    {
        return visit(static_cast<AstTypePack*>(node));
    }
    virtual bool visit(class AstTypePackGeneric* node)
    {
        return visit(static_cast<AstTypePack*>(node));
    }
};

bool isLValue(const AstExpr*);
bool isConstantLiteral(const AstExpr*);
bool isLiteralTable(const AstExpr*);
AstName getIdentifier(const AstExpr*);
// Luwu: whether `type` is the name `name` alone, like `string`. `type` can be null.
bool isTypeNamed(const AstType* type, const char* name);

// `expr` without the parentheses around it
AstExpr* unwrapGroup(AstExpr* expr);

// `expr` as written, for a message to quote: a variable (`x`) or members read from one by name (`t.value`, `obj:method`).
// Nullopt for any other expression, and for one whose last name is still to be written (`t.`).
std::optional<std::string> spellMemberChain(const AstExpr* expr);
Location getLocation(const AstTypeList& typeList);

template<typename T> // AstNode, AstExpr, AstLocal, etc
Location getLocation(AstArray<T*> array)
{
    if (0 == array.size)
        return {};

    return Location{array.data[0]->location.begin, array.data[array.size - 1]->location.end};
}

#undef LUAU_RTTI

} // namespace Luau

namespace std
{

template<>
struct hash<Luau::AstName>
{
    size_t operator()(const Luau::AstName& value) const
    {
        // note: since operator== uses pointer identity, hashing function uses it as well
        // the hasher is the same as DenseHashPointer (DenseHash.h)
        return (uintptr_t(value.value) >> 4) ^ (uintptr_t(value.value) >> 9);
    }
};

} // namespace std
