// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/Lexer.h"
#include "Luau/ParseOptions.h"
#include "Luau/ParseResult.h"
#include "Luau/DenseHash.h"
#include "Luau/Common.h"
#include "Luau/Helpifier.h"
#include "Luau/GlobDestructure.h"
#include "Luau/Cst.h"

#include <initializer_list>
#include <functional>
#include <memory>
#include <optional>
#include <tuple>
#include <vector>

namespace Luau
{

// Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the help after "Not all cases ...", which names the
// two ways to catch the cases no arm matches
void appendMatchCatchAllHelp(std::string& message, const Helpifier& helpifier);

template<typename T>
class TempVector
{
public:
    explicit TempVector(std::vector<T>& storage);

    ~TempVector();

    const T& operator[](std::size_t index) const;

    const T& front() const;

    const T& back() const;

    bool empty() const;

    std::size_t size() const;

    void push_back(const T& item);

    typename std::vector<T>::const_iterator begin() const
    {
        return storage.begin() + offset;
    }
    typename std::vector<T>::const_iterator end() const
    {
        return storage.begin() + offset + size_;
    }

private:
    std::vector<T>& storage;
    size_t offset;
    size_t size_;
};

// Luwu: a piece of Luwu-only syntax, named the way error messages name it.
struct LuwuFeature
{
    // As it reads in the middle of a sentence: "classes", "'do' expressions"
    const char* name;
    // Whether `name` takes "are" rather than "is"
    bool plural;
    // The FFlag that turns it on
    const char* flag;
};

// Luwu Traits (rfcs/classes/traits.md): a class or trait member's modifier as written, ranked by where it goes
struct WrittenClassModifier
{
    enum Rank
    {
        Expect,
        Target,
        Access,
        // Luwu Enums (rfcs/nested-declarations.md): `variant` or `associated`
        Variant,
        Scoped,
        Placement,
        Final,
        Const,
        Position,
    };

    Rank rank;
    const char* text;
    Location location;
};

// Whether most of the module's local names with several words are camelCase rather than snake_case. Names the parser and
// quick fixes make up follow it.
bool prefersCamelCase(AstStatBlock* root);

class Parser
{
    template<typename Node, typename F>
    static ParseNodeResult<Node> runParse(
        const char* buffer,
        size_t bufferSize,
        AstNameTable& names,
        Allocator& allocator,
        ParseOptions options,
        F f
    );

public:
    static ParseResult parse(
        const char* buffer,
        std::size_t bufferSize,
        AstNameTable& names,
        Allocator& allocator,
        ParseOptions options = ParseOptions()
    );

    static ParseNodeResult<AstExpr> parseExpr(
        const char* buffer,
        std::size_t bufferSize,
        AstNameTable& names,
        Allocator& allocator,
        ParseOptions options = ParseOptions()
    );

    static ParseNodeResult<AstType> parseType(
        const char* buffer,
        std::size_t bufferSize,
        AstNameTable& names,
        Allocator& allocator,
        ParseOptions options = {}
    );

private:
    struct Name;
    struct TagBodyHeader;
    struct Binding;
    struct PatternName;
    struct PatternBinding;

    Parser(const char* buffer, std::size_t bufferSize, AstNameTable& names, Allocator& allocator, const ParseOptions& options);

    static ParseResult finishParse(Parser& p, AstStatBlock* root, const char* buffer, size_t bufferSize);

    static bool blockFollow(const Lexeme& l);
    // Luwu: extra `end` recovery (see Parser::parse)
    static ParseResult parseOnce(
        const char* buffer,
        std::size_t bufferSize,
        AstNameTable& names,
        Allocator& allocator,
        const ParseOptions& options,
        std::optional<Location> extraEnd,
        std::vector<Location>* extraEndSuspects
    );
    void noteEndClosing(const Position& openerBegin);
    void noteDedentedClassEnd(const Location& classStart, const Location& header, AstName name);
    bool reportDedentedClassEnd(const Location& outerStart, const char* outerKind, const Location& outerKeyword);
    void skipExtraEnd();
    bool blockEnds();
    bool classBodyEnds();

    AstStatBlock* parseChunk();

    // chunk ::= {stat [`;']} [laststat [`;']]
    // block ::= chunk
    AstStatBlock* parseBlock();

    AstStatBlock* parseBlockNoScope(bool doExprBody = false);

    // stat ::=
    // varlist `=' explist |
    // functioncall |
    // do block end |
    // while exp do block end |
    // repeat block until exp |
    // if exp then block {elseif exp then block} [else block] end |
    // for Name `=' exp `,' exp [`,' exp] do block end |
    // for namelist in explist do block end |
    // [attributes] function funcname funcbody |
    // [attributes] local function Name funcbody |
    // local namelist [`=' explist]
    // laststat ::= return [explist] | break
    AstStat* parseStat();

    // if exp then block {elseif exp then block} [else block] end
    AstStat* parseIf();

    // Luwu If Local (rfcs/control-flow/if-local.md)
    AstExpr* parseIfCondition(AstArray<AstIfClause>& clauses, const char* head = "if");
    AstExpr* parseIfConditionClauses(AstArray<AstIfClause>& clauses, const char* head, const Location& start);
    AstArray<AstIfClause> parseLoopWhenChain(Location& whenLocation, bool inComprehension = false);
    AstStatBlock* wrapInWhenGuard(const AstArray<AstIfClause>& when, const Location& whenLocation, AstStatBlock* body, AstStatIf*& guard);
    void parseIfBindingClause(std::vector<AstIfClause>& chain, const std::optional<Location>& whenLocation);
    bool ifBindingFollows();
    bool whenFollows();
    bool andStartsBinding();
    void reportAndBeforeBinding();

    // while exp do block end
    AstStat* parseWhile();

    // repeat block until exp
    AstStat* parseRepeat();

    // do block end
    AstStat* parseDo();

    // break
    AstStat* parseBreak();

    // continue
    AstStat* parseContinue(const Location& start);

    // for Name `=' exp `,' exp [`,' exp] do block end |
    // for namelist in explist do block end |
    AstStat* parseFor();

    // funcname ::= Name {`.' Name} [`:' Name]
    AstExpr* parseFunctionName(bool& hasself, AstName& debugname);

    // function funcname funcbody
    LUAU_FORCEINLINE AstStatFunction* parseFunctionStat(const AstArray<AstAttr*>& attributes, TempVector<CstAttrList*>* cstAttrLists = nullptr);

    std::optional<AstAttr::Type> validateAttribute(
        Location loc,
        const char* attributeName,
        const TempVector<AstAttr*>& attributes,
        const AstArray<AstExpr*>& args,
        AstAttr::Context context
    );

    Location getAttributeStartLocation(
        const AstArray<AstAttr*>& attributes,
        const TempVector<CstAttrList*>* cstAttrLists,
        const Location& defaultLocation
    );

    // attrlist = '@[' parattr {',' parattr} ']'
    void parseAttrList(TempVector<AstAttr*>& attributes, TempVector<CstAttrList*>* cstAttrLists, AstAttr::Context context);
    // Luwu user-defined refinements: `truthy(param, Type)` in an attribute list
    AstAttr* parseTruthyAttribute(const TempVector<AstAttr*>& attributes, const Name& name, AstAttr::Context context);

    // A bare `@name` cannot take arguments; `@[name ...]` is the form that does. When arguments
    // follow one anyway this reports precisely and parses them, so the attribute still means what was
    // intended and that is the only error. Returns false when nothing was misplaced.
    bool parseMisplacedBareAttributeArgs(const char* name, AstAttr::Context context, AstArray<AstExpr*>& args, Location& argsLocation);

    // attribute ::= '@' NAME | attrlist
    void parseAttribute_DEPRECATED(TempVector<AstAttr*>& attribute, AstAttr::Context context); // TODO: Clip with LuauCstAttr
    void parseAttribute(TempVector<AstAttr*>& attribute, AstAttr::Context context);

    // attributes ::= {attribute}
    // `context` is the syntactic position being parsed; an attribute that doesn't allow it is
    // reported here, so callers never have to check which attributes they can accept.
    AstArray<AstAttr*> parseAttributes(AstAttr::Context context, TempVector<CstAttrList*>* cstAttrLists = nullptr);

    // Re-checks already-parsed attributes against the position they turned out to be on. Used where
    // the position isn't known until after the attributes are consumed, i.e. statements.
    void validateAttributeContexts(const AstArray<AstAttr*>& attributes, AstAttr::Context context);

    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): for `--@[...]` comments over a statement
    // no attribute applies to.
    void reportStatementAttributes(const AstArray<AstAttr*>& attributes);

    // "Attribute '@x' can only be applied to ..." / "... cannot be applied to ...".
    void reportAttributeNotAllowed(const Location& location, const char* attributeName, const char* allowedPositionsHint, AstAttr::Context context);

    // Attribute arguments must be literals. Reports the first argument that isn't one, unless parsing them already
    // reported an error. Returns whether every argument is a literal.
    bool checkAttributeArgsAreLiterals(const AstArray<AstExpr*>& args, const Location& argsLocation, size_t errorsBeforeArgs);

    // `first` followed by `second`, for attributes written on both sides of an access specifier.
    AstArray<AstAttr*> concatAttributes(const AstArray<AstAttr*>& first, const AstArray<AstAttr*>& second);

    // True if an attribute begins at the current lexeme, i.e. a member/field/parameter is attributed. A
    // `--@[...]` comment right before the lexeme counts.
    bool attributesFollow() const;

    // True if the current lexeme is an `@name` or `@[`, not counting comments.
    bool attributeLexemeFollows() const;

    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): the attributes in the `--@[...]`
    // comments right before the current lexeme, parsed as if written there. Empty when there are none.
    AstArray<AstAttr*> takeCommentAttributes(AstAttr::Context context);

    // Reports an attribute written as `@...` in a Luau or Lua module on a position upstream can't parse attributes on.
    void checkAttributeLanguage(const Location& location, const char* attributeName, bool hasArguments, AstAttr::Context context);
    std::optional<ParseError::Fix> commentAttributeFix(const Location& location) const;

    // attributes local function Name funcbody
    // attributes function funcname funcbody
    // attributes `declare function' Name`(' [parlist] `)' [`:` Type]
    // declare Name '{' Name ':' attributes `(' [parlist] `)' [`:` Type] '}'
    AstStat* parseAttributeStat();

    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): an `if`, `match`, or `return` statement with
    // the attributes in front of it
    AstStat* parseAttributedIf(const AstArray<AstAttr*>& attributes);
    AstStat* parseAttributedMatch(const AstArray<AstAttr*>& attributes);
    AstStat* parseAttributedReturn(const AstArray<AstAttr*>& attributes);
    // Reports the current token as nothing the attributes before it can be written on
    AstStat* reportMissingAttributed();

    // local function Name funcbody |
    // local namelist [`=' explist]
    AstStat* parseLocal(
        const Location start,
        const Location& keywordLocation,
        const AstArray<AstAttr*>& attributes,
        bool isConst,
        TempVector<CstAttrList*>* cstAttrLists = nullptr,
        // Luwu Final Bindings (rfcs/final-bindings.md): the declaration starts with `final`; `isConst` is set too
        bool isFinal = false
    );

    // Luwu Destructuring (rfcs/destructuring.md):
    // destructuring ::= (`local' | `const') target `=' exp
    // pattern ::= `.' `{' fieldlist `}' | `.' `(' elementlist `)' | `.' `[' elementlist `]'
    // fieldlist ::= field {`,' field} [`,']
    // field ::= Name [pattern] [`:' Type] | Name `as' target | `[' exp `]' `as' target | Number `as' target
    // elementlist ::= target {`,' target} [`,']
    // target ::= Name [pattern] [`:' Type] | pattern [`:' Type]
    // An annotation follows the binding it types; after a pattern, it types the value the pattern destructures.
    struct DestructureTarget;

    bool destructuringFollows();
    bool destructurePatternFollows();
    bool positionalPatternFollows();
    bool arrayPatternFollows();
    bool dotTableFollows();
    void parseDestructureElements(DestructureTarget& target);
    void parseDestructureTarget(DestructureTarget& target);
    bool destructuringAssignmentFollows();
    bool dotTableMissingBraceFollows();
    bool destructuringAvailable();
    AstStat* parseDestructuring(
        const Location& start,
        const Location& keywordLocation,
        bool isConst,
        std::optional<Name> name = {},
        bool isFinal = false
    );
    void makeFinal(DestructureTarget& target);
    std::vector<AstStat*> declareDestructured(
        const DestructureTarget& target,
        AstExpr* value,
        const Location& location,
        const Location& keywordLocation,
        const Location& equalsLocation,
        bool isConst,
        AstExpr* source = nullptr
    );
    AstExpr* parseDestructuringDeclaration(const Location& start, DestructureTarget& target, Location& equalsLocation);
    void parseDestructurePattern(DestructureTarget& target);
    struct DestructureField;
    DestructureField parseDestructureField(bool inTablePattern);
    DestructureField parseDestructureKeyField(bool inTablePattern);
    void parseNestedPattern(DestructureTarget& target, const Location& key, bool inTablePattern);
    bool arrayElementFollows();
    void skipArrayElements();
    void parseTestWithEquals(const DestructureField& field);
    void requireTableKey(DestructureField& field);
    // The position `written` names, or 0 after reporting why it isn't one. `example` is a position written right.
    unsigned parsePositionNumber(const Location& location, const std::string& written, const char* example);
    void reportEmptyTablePattern(const Location& location);
    void reportDestructureKeyError(bool inTablePattern);
    void skipDestructureField();
    bool blockKeywordFollows() const;
    // `tested`: the condition of the table pattern the binding is in has its test already (testedByTable)
    AstDestructurePattern desugarDestructuring(
        const DestructureTarget& target,
        AstExpr* value,
        const Location& location,
        const Location& equalsLocation,
        bool isConst,
        std::vector<AstStat*>& out,
        bool tested = false
    );
    AstDestructurePattern desugarDestructureFields(const DestructureTarget& target, AstLocal* local, bool isConst, std::vector<AstStat*>& out);

    // Luwu Destructuring (rfcs/destructuring.md): what the error for a `.{ * }` quotes from the source
    std::string quotableSource(const Location& location, size_t limit) const;
    bool writesTable(const Location& location) const;
    std::string subjectSource(AstExpr* value, bool readFurther) const;
    std::string prefixFromValue(AstExpr* value) const;
    void describeGlobs(const AstDestructurePattern& pattern, const GlobSource& source, std::optional<Location> declaration);
    void addWrittenFields(const AstDestructurePattern& pattern, GlobSource& source) const;
    void addBoundNames(const AstDestructurePattern& pattern, std::set<std::string>& names) const;
    void describeDeclaredGlobs(const AstDestructurePattern& pattern, AstExpr* value, const Location& declaration);
    void useCamelCaseInGlobs(AstStatBlock* root);

    // Luwu Destructuring (rfcs/destructuring.md): patterns in a `for ... in` loop's bindings
    bool loopPatternFollows();
    AstStatBlock* prependLoopFields(const std::vector<AstStat*>& fields, AstStatBlock* body);
    Binding parseLoopPattern(std::vector<std::optional<DestructureTarget>>& patterns);
    void parseLoopBindings(
        TempVector<Binding>& names,
        std::vector<std::optional<DestructureTarget>>& patterns,
        AstArray<Position>* commaPositions,
        Position* initialCommaPosition
    );
    AstArray<AstLocal*> pushLoopLocals(
        const Location& header,
        const TempVector<AstExpr*>& values,
        const TempVector<Binding>& names,
        const std::vector<std::optional<DestructureTarget>>& patterns,
        std::vector<AstStat*>& fields,
        AstArray<AstDestructurePattern*>& destructure
    );

    // return [explist]
    AstStat* parseReturn();
    AstStatReturn* finishReturn(const Location& start, TempVector<AstExpr*>& list, TempVector<Position>& commaPositions);

    // Luwu Nested Declarations (rfcs/nested-declarations.md): `[export] type Slot = T` as a table type's entry
    bool typeEntryFollows();
    AstStatTypeAlias* parseTypeEntry();
    // Luwu Nested Declarations (rfcs/nested-declarations.md): `type Reason = T` where a type is expected, which is an error.
    // Called with the `type` keyword parsed; returns the declared type.
    bool misplacedTypeDeclarationFollows(const Location& typeKeywordLocation);
    AstType* parseMisplacedTypeDeclaration(const Location& typeKeywordLocation);
    void reportMisplacedTypeDeclaration(const AstStatTypeAlias* alias, const Location& typeKeywordLocation);
    void addMisplacedParameterTypeFixes();

    // Checks the attributes of a type declaration. The current token is the one after `type`.
    void validateTypeAttributes(const AstArray<AstAttr*>& attributes);

    // Parses `export type ...` from `type` on. `start` is where the statement or its first attribute begins.
    AstStat* parseExportedType(const Location& start, const Location& exportLocation, const AstArray<AstAttr*>& attributes);

    // type Name `=' Type
    AstStat* parseTypeAlias(
        const Location& start,
        bool exported,
        Position typeKeywordPosition,
        const Location& typeKeywordLocation,
        const AstArray<AstAttr*>& attributes = {nullptr, 0}
    );
    std::optional<Name> parseModulePath();
    AstStat* parseTypeDestructuring(const Location& start, bool exported, const Location& typeKeywordLocation);

    // `declared` parses the shape of a `declare class` (see AstStatDeclareClass) and returns the AstStatClass for it.
    // Luwu Traits (rfcs/classes/traits.md): `isTrait` parses `trait Name ... end`, which is a class with trait members.
    // Luwu Tags (rfcs/tags.md): `tagKind` parses the header of a tag (`tag Name` or `tag Name(value: T)`).
    AstStat* parseClassStat(
        const Location& start,
        bool exported,
        const Location& classKeywordLocation,
        const AstArray<AstAttr*>& classAttributes = {nullptr, 0},
        bool declared = false,
        bool isTrait = false,
        AstTagKind tagKind = AstTagKind::None,
        AstLocal* outerClassLocal = nullptr,
        const std::optional<Name>& memberName = std::nullopt,
        bool isEnum = false,
        const TagBodyHeader* tagBody = nullptr
    );

    // Luwu Tags (rfcs/tags.md): parses what follows `tag` in `tag Name`, `tag A, B`, or `tag Name(value: T)`.
    // An optional `with ... end` body ends each form
    AstStat* parseTagStat(const Location& start, bool exported, const Location& tagLocation, const AstArray<AstAttr*>& attributes);
    // Luwu Tags (rfcs/tags.md): gives every tag of `tag A, B implements C` the traits written after the last one
    void shareTagListTraits(const std::vector<AstStatClass*>& tags);
    AstExpr* copyTraitPath(AstExpr* path);
    AstArray<AstClassTraitRef> copyTraitRefs(const AstArray<AstClassTraitRef>& written);
    // Luwu Tags (rfcs/tags.md): the generic parameters of a tag as type arguments: `<T, U...>`
    AstArray<AstTypeOrPack> genericsAsArguments(const AstStatClass& tag);
    // Luwu Tags (rfcs/tags.md): whether the `with ... end` body of a tag starts here. No statement starts with `with` and one
    // of the tokens a body can start with.
    bool tagBodyFollows();
    // Luwu Tags (rfcs/tags.md): parses `with ... end` after `tags` into the trait they share, and adds it to their traits.
    // Returns nullptr when the body can't be used.
    // `missingWith` parses a body written without its `with`, after an error says so.
    AstStatClass* parseTagBody(
        const std::vector<AstStatClass*>& tags,
        bool missingWith,
        bool declared,
        AstLocal* outerClassLocal
    );
    // Luwu Tags (rfcs/tags.md): parses what follows the headers of the tags in one statement, and returns the trait made from
    // their body or nullptr. Reports the `class` of `tag class Name` at `classWord`, and a body without its `with`.
    AstStatClass* parseTagEnding(
        const Location& start,
        const std::vector<AstStatClass*>& tags,
        const std::optional<Location>& classWord,
        size_t errorsBefore,
        bool declared,
        AstLocal* outerClassLocal
    );
    // Luwu Tags (rfcs/tags.md): reports a function that a `with` body can't define. Returns whether it did.
    bool reportTagBodyFunction(const Name& name, const TagBodyHeader& tagBody);
    // Luwu Tags (rfcs/tags.md): reports the fields a `with` body can't declare: one named like the tag's field, or one
    // that every value would hold
    void reportTagBodyFields(const AstStatClass* body, const AstStatClass* tag);
    // Luwu Tags (rfcs/tags.md): checks `tag Name(value: T)` and what follows it. Returns whether a body without its `with`
    // comes next.
    bool checkOneValueTag(const Location& start, const AstStatClass* tag, bool hasBody, bool headerReported);
    // Luwu Tags (rfcs/tags.md): reports a tag with a field in a comma list
    void reportFieldInTagList(const std::vector<AstStatClass*>& tags);
    // Luwu Tags (rfcs/tags.md): which kind of tag the name and the token after it declare. Skips the `class` of `tag class
    // Name` and sets `classWord` to its location.
    AstTagKind parseTagKind(std::optional<Location>& classWord);
    // Luwu Tags (rfcs/tags.md): what comes after the `)` that ends `tag Name(value: T)`
    enum class OneValueTagTail
    {
        // code of the enclosing block or body
        Enclosing,
        // an `end` that closes nothing else
        ExtraEnd,
        // members indented under the tag, and an `end` in its column
        Body,
    };
    OneValueTagTail oneValueTagTail(const Location& start);
    // Whether the token after `end` is indented as part of the body around the declaration
    bool enclosingBodyContinuesAfter(const Location& end, const Lexeme& next) const;
    // Luwu Tags (rfcs/tags.md): reports the unmatched `end` the chunk stopped at when it follows a tag without a body and
    // functions. That `end` most likely meant to close a `with` body. Returns whether it reported one.
    bool reportEndAfterBodylessTag(AstStatBlock* chunk);

    // Luwu Traits (rfcs/classes/traits.md): the entries of an `implements` or `needs` list, after the keyword.
    AstArray<AstClassTraitRef> parseClassTraitRefs(bool allowArgs, AstClassPrimaryConstructor* primaryConstructor);

    // True when the class body is looking at something that reads as a statement rather than a class
    // member, which means the class was never closed. See its definition.
    // Given where the declaration of the class whose body is being parsed starts
    bool classBodyLooksLikeStatement(const Location& classStart);
    // Luwu Nested Declarations (rfcs/nested-declarations.md): whether a `type`, `class` or `trait` declaration starts here in a
    // class or trait body
    bool nestedClassDeclarationFollows();
    bool nestedClassKeywordFollowsEquals();
    // Luwu Enums (rfcs/nested-declarations.md): makes the variants declared in `cls`'s body implement or need it
    // (AstStatClass::variantOf), once `cls` is built
    void markVariants(AstStatClass* cls);
    // Luwu Enums (rfcs/nested-declarations.md): reports an `implements` or `needs` entry in `root`'s declaration that names
    // an enum declared there. Given a top-level class or trait.
    void reportEnumRefs(AstStatClass* root);

    // Luwu Traits (rfcs/classes/traits.md): whether a qualified field starts here, as in `A.b = v`
    bool assignsDottedName();

    // Luwu Traits (rfcs/classes/traits.md): reports a placement or `scoped`, written as `modifier`, on a constructor parameter or
    // on the class member that restates one
    void reportModifierOnParameter(const Location& location, const char* parameter, const std::string& modifier);

    // Luwu Traits (rfcs/classes/traits.md): reports a member's modifiers written out of order or twice
    void reportClassModifierOrder(const std::vector<WrittenClassModifier>& written);
    // Luwu Positional Fields (rfcs/classes/positional-fields-pattern-matching-destructuring.md)
    bool numericalFieldNameFollows(const Lexeme& lexeme);
    bool classPositionFollows();
    AstClassPositionModifier parseClassPositionModifier();
    Name parseClassNumericalFieldName(const std::optional<AstClassPositionModifier>& modifier);
    void reportClassPositions(const AstStatClass& cls);

    // Luwu Traits (rfcs/classes/traits.md): `inherit(own & classes)`, from `inherit`, which a `(` follows
    AstClassInheritPattern* parseClassInheritPattern(bool isTrait);
    void addListTraitFix(const Lexeme& name, const Location& start, bool parenthesized, const char* listKeyword);
    // Luwu Traits (rfcs/classes/traits.md): a pattern no keyword spells, which the runtime and Analysis can't run yet

    // Luwu Classes (rfcs/classes): parse a class's primary constructor parameter list, e.g. the
    // `(name: string, age = 0)` of `class Cat(name: string, age = 0)`.
    AstClassPrimaryConstructor* parseClassPrimaryConstructor(
        const std::optional<Location>& qualifierLocation,
        AstClassMemberVisibility visibility,
        bool declared,
        bool isTrait,
        const char* kind
    );

    // Luwu Classes (rfcs/classes): skips what follows a parameter that didn't end at a `,` or `)`, up to the one after it
    // on the same line
    void skipRestOfClassParameter();

    // Brings a primary constructor's parameters into scope; the caller takes a saveLocals() offset
    // first and passes it to restoreLocals once the expression that needed them has been parsed.
    void pushClassPrimaryConstructorParams(AstClassPrimaryConstructor* primaryConstructor);

    // type function Name ... end
    AstStat* parseTypeFunction(
        const Location& start,
        bool exported,
        Position typeKeywordPosition,
        const AstArray<AstAttr*>& attributes
    );

    AstDeclaredExternTypeProperty parseDeclaredExternTypeMethod(const AstArray<AstAttr*>& attributes);
    AstDeclaredExternTypeProperty parseDeclaredExternTypeMethod_DEPRECATED();


    // `declare global' Name: Type |
    // `declare function' Name`(' [parlist] `)' [`:` Type]
    AstStat* parseDeclaration(const Location& start, const AstArray<AstAttr*>& attributes, std::optional<Location> exportKeywordLocation = std::nullopt);
    bool declarationsAllowed() const;
    void checkDuplicateDeclaration(const Name& name);
    void checkTypeName(const Name& name, bool declared);
    bool declaresClass();
    bool declaresTrait();

    // Luwu Traits (rfcs/classes/traits.md): whether `trait` declarations parse.
    bool traitsEnabled() const;
    void declareClassValue(AstStatClass* shape, AstName valueType, const Location& declareLocation);
    bool startsClassType();
    bool classFollowsOpen(const Location& openLocation);
    AstStat* reportOpenClass(const Location& openLocation, AstStat* stat);
    AstExpr* parseClassRefExpr();
    AstStat* parseClassType(const Location& start, const Location& classKeywordLocation, bool exported, bool isTrait = false, bool isEnum = false);
    bool legacyDeclareClass();
    void skipClassOnlyExternTypeKeywords();
    AstType* untypedDeclarationType(const Location& location);
    Binding parseDeclaredClassBinding(std::optional<Location>& declaredDefaultLocation);
    void checkDeclaredClassMethod(AstExprFunction* function);

    // varlist `=' explist
    AstStat* parseAssignment(AstExpr* initial);

    void reportRedundantExportKeyword(
        const Location& keywordLocation,
        const char* keyword,
        AstStatLocal* stat,
        size_t errorsBeforeDeclaration
    );
    void reportValuelessExports(AstStatBlock* root);
    void reportExportedClassNames();
    void recordAssignment(AstExpr* target);
    void replaceForwardDeclaration(const AstName& name, const Location& location);
    bool reportExportedAgain(const Name& name, const AstExpr* value);
    AstStat* parseExportValue(
        const Location& start,
        const Location& keywordLocation,
        const AstArray<AstAttr*>& attributes,
        TempVector<CstAttrList*>* cstAttrLists = nullptr
    );

    // var [`+=' | `-=' | `*=' | `/=' | `%=' | `^=' | `..='] exp
    AstStat* parseCompoundAssignment(AstExpr* initial, AstExprBinary::Op op);

    // Luwu Push and Pop Operators (rfcs/push-pop-operators.md)
    // var `<+' explist
    AstStat* parsePush(AstExpr* target);
    // `<-` syntax: whether the current `<` and the `-` right after it start a pop.
    bool popFollows();
    // `<-' exp, the operand parsed like a unary operator's
    AstExpr* parsePop(unsigned int unaryPriority);
    // Whether `<<` (or `< <`) opening explicit type arguments follows.
    bool typeArgumentsFollow();
    // `<-` syntax: `x <- y` as a statement, which reads like a push with an arrow
    AstStat* parseMistakenPushArrow(AstExpr* target);

    std::tuple<AstLocal*, AstArray<AstLocal*>, AstArray<AstExpr*>> prepareFunctionArguments(const Location& start, bool hasself, const TempVector<Binding>& args);

    // funcbodyhead ::= `(' [namelist [`,' `...'] | `...'] `)' [`:` Type]
    // funcbody ::= funcbodyhead block end
    std::pair<AstExprFunction*, AstLocal*> parseFunctionBody(
        bool hasself,
        const Lexeme& matchFunction,
        const AstName& debugname,
        const Name* localName,
        const AstArray<AstAttr*>& attributes,
        const bool isConst = false,
        TempVector<CstAttrList*>* cstAttrLists = nullptr,
        // Used only for the closing 'end' indentation-mismatch diagnostic; defaults to
        // `matchFunction` itself. Callers that need that diagnostic to report a different column
        // than the true 'function' keyword (e.g. 'local function'/'const function' aligning it to
        // 'local'/'const' instead) pass a separate lexeme here rather than mutating `matchFunction`,
        // since `matchFunction.location` is also used as the real, unadjusted 'function' keyword
        // location for the resulting AstExprFunction and its CST node.
        const Lexeme* endMatchLexeme = nullptr,
        // Luwu Classes (rfcs/classes): set for a class function, whose first parameter, when named
        // `self`, is bound const.
        bool isClassFunction = false,
        // Luwu Declare Statements (rfcs/declare-statements.md): a declared class's method is a signature with no body
        // and no `end`.
        bool signatureOnly = false,
        // Luwu Final Bindings (rfcs/final-bindings.md): the function is a `final function`
        bool isFinal = false
    );

    // explist ::= {exp `,'} exp
    void parseExprList(TempVector<AstExpr*>& result, TempVector<Position>* commaPositions = nullptr);
    void parseExprListTail(TempVector<AstExpr*>& result, TempVector<Position>* commaPositions = nullptr);

    // binding ::= Name [`:` Type] [`=` Default]
    // `allowAttributes` is set for parameter lists only; a `local` or `for` binding cannot carry
    // attributes (an attribute on a local goes above the `local` keyword, on the statement).
    Binding parseBinding(bool isConst = false, bool allowDefault = false, bool allowAttributes = false);
    // the annotation and default after a binding's name
    Binding parseBindingAfterName(const Name& name, bool isConst, bool allowDefault, const AstArray<AstAttr*>& attributes);
    AstArray<Position> extractAnnotationColonPositions(const TempVector<Binding>& bindings);

    // bindinglist ::= (binding | `...') {`,' bindinglist}
    // Returns the location of the vararg ..., or std::nullopt if the function is not vararg.
    std::tuple<bool, Location, AstTypePack*> parseBindingList(
        TempVector<Binding>& result,
        bool allowDot3 = false,
        bool allowDefault = false,
        AstArray<Position>* commaPositions = nullptr,
        Position* initialCommaPosition = nullptr,
        Position* varargAnnotationColonPosition = nullptr,
        bool isConst = false,
        bool allowAttributes = false
    );

    // Parses the parameters of a declared function or method, up to the closing parenthesis.
    std::tuple<bool, Location, AstTypePack*> parseDeclaredParameters(TempVector<Binding>& result);

    AstType* parseOptionalType();

    // TypeList ::= Type [`,' TypeList]
    // ReturnType ::= Type | `(' TypeList `)'
    // TableProp ::= Name `:' Type
    // TableIndexer ::= `[' Type `]' `:' Type
    // PropList ::= (TableProp | TableIndexer) [`,' PropList]
    // Type
    //      ::= Name
    //      |   `nil`
    //      |   `{' [PropList] `}'
    //      |   `(' [TypeList] `)' `->` ReturnType

    // Returns the variadic annotation, if it exists. `resultAttributes` ends at the last parameter with attributes.
    AstTypePack* parseTypeList(
        TempVector<AstType*>& result,
        TempVector<std::optional<AstArgumentName>>& resultNames,
        std::vector<AstArray<AstAttr*>>& resultAttributes,
        TempVector<Position>* commaPositions = nullptr,
        TempVector<Position>* nameColonPositions = nullptr
    );

    AstArray<AstAttr*> parseTypeParameterAttributes();

    AstTypePack* parseOptionalReturnType(Position* returnSpecifierPosition = nullptr);
    AstTypePack* parseReturnType();
    // Luwu try expressions: `! E` after a return type, or nullptr
    AstType* parseOptionalErrorHint(Position* bangPosition = nullptr);

    struct TableIndexerResult
    {
        AstTableIndexer* node;
        Position indexerOpenPosition;
        Position indexerClosePosition;
        Position colonPosition;
    };

    TableIndexerResult parseTableIndexer(AstTableAccess access, std::optional<Location> accessLocation, Lexeme begin);

    AstTypeOrPack parseFunctionType(bool allowPack, const AstArray<AstAttr*>& attributes);
    AstType* parseFunctionTypeTail(
        const Lexeme& begin,
        const AstArray<AstAttr*>& attributes,
        AstArray<AstGenericType*> generics,
        AstArray<AstGenericTypePack*> genericPacks,
        AstArray<AstType*> params,
        AstArray<std::optional<AstArgumentName>> paramNames,
        AstTypePack* varargAnnotation,
        Position* errorHintPosition = nullptr
    );

    AstType* parseTableType(bool inDeclarationContext = false);
    AstTypeOrPack parseSimpleType(bool allowPack, bool inDeclarationContext = false);

    AstTypeOrPack parseSimpleTypeOrPack();
    AstType* parseType(bool inDeclarationContext = false);

    AstTypePack* parseTypePack();
    AstTypePack* parseVariadicArgumentTypePack();

    AstType* parseTypeSuffix(AstType* type, const Location& begin);

    static std::optional<AstExprUnary::Op> parseUnaryOp(const Lexeme& l);
    static std::optional<AstExprBinary::Op> parseBinaryOp(const Lexeme& l);
    static std::optional<AstExprBinary::Op> parseCompoundOp(const Lexeme& l);

public:
    struct BinaryOpPriority
    {
        unsigned char left, right;
    };

    // Luwu: how tightly `op` binds on each side, for printers that add the parentheses an edited tree needs
    static BinaryOpPriority binaryOpPriority(AstExprBinary::Op op);

private:
    AstExpr* parseBinaryTail(AstExpr* expr, const Location& start, unsigned int limit);
    bool onlyStartsValue(const Lexeme& l);
    AstStat* parseOrLeaveStatement(AstExpr* expr, size_t errorsBeforeStatement);
    AstStatError* reportIncompleteStatement(AstExpr* expr, size_t errorsBeforeStatement, const char* message);

    std::optional<AstExprUnary::Op> checkUnaryConfusables();
    std::optional<AstExprBinary::Op> checkBinaryConfusables(const BinaryOpPriority binaryPriority[], unsigned int limit);

    // subexpr -> (asexp | unop subexpr) { binop subexpr }
    // where `binop' is any binary operator with a priority higher than `limit'
    AstExpr* parseExpr(unsigned int limit = 0);

    // Luwu Comparison Chaining: the relational comparisons that start at the current lexeme, `firstOp`, with `first`
    // on their left. One comparison is an AstExprBinary; two or more are an AstExprCompareChain.
    // `equalityOpLocation` is set when `first` is an unparenthesized `==` or `~=` comparison, which can't start a chain.
    AstExpr* parseComparisonChain(
        const Position& start,
        AstExpr* first,
        AstExprBinary::Op firstOp,
        const std::optional<Location>& equalityOpLocation,
        unsigned int operandLimit
    );

    // NAME
    AstExpr* parseNameExpr(const char* context = nullptr);
    AstExpr* nameExpr(const Name& name);
    AstExpr* selfClassExpr(const Location& location);
    std::string printedQualifier(AstExpr* qualifier);

    // prefixexp -> NAME | '(' expr ')'
    AstExpr* parsePrefixExpr();
    AstExpr* parseParenthesizedValueList(Position start, AstExpr* first);

    // primaryexp -> prefixexp { `.' NAME | `[' exp `]' | TypeInstantiation | `:' NAME [TypeInstantiation] funcargs | funcargs }
    AstExpr* parsePrimaryExpr(bool asStatement);
    AstExpr* parseIndexExpr(Position start, AstExpr* expr);
    // Luwu Destructuring (rfcs/destructuring.md): `x.1`, a read of a position
    bool positionIndexFollows();
    AstExpr* parsePositionIndex(Position start, AstExpr* expr);
    AstExpr* parseMethodCall(Position start, AstExpr* expr);
    AstExpr* parseQualifiedTraitPath(Position start, AstExpr* object, AstExpr*& trait, bool& selfQualified);

    // Luwu ok operators: `x?.y`, `x?:m()` and `x?[k]` steps, `a ? b` and `x ?= v`
    bool okQuestionTouchesValue();
    bool okStepTokenFollows(bool touching);
    bool okStepFollows();
    bool spacedOkStepFollows();
    bool okTestFollows();
    bool okCoalesceFollows();
    bool okAssignFollows();
    AstExpr* parseOkStep(Position start, AstExpr* expr);
    AstExpr* parseOkTest(Position start, AstExpr* expr);
    void reportOkFallbackSpacing(const Location& question);
    AstExpr* parseOkCoalesce(const Location& start, AstExpr* left);
    // Luwu ok operators: what follows a `?`: a value, a leave (`? return v`, `? break`, `? continue`) or `case` arms
    bool okLeaveFollows();
    bool okArmFollows();
    AstExpr* parseOkRight(const Location& start, AstExpr* left, Position opPosition);
    AstStat* parseOkAssign(AstExpr* initial);

    // asexp -> simpleexp [`::' Type]
    AstExpr* parseAssertionExpr();

    // simpleexp -> NUMBER | STRING | NIL | true | false | ... | constructor | [attributes] FUNCTION body | primaryexp
    AstExpr* parseSimpleExpr();

    AstExpr* parseAttributedValue(const Location& start);

    std::tuple<AstArray<AstExpr*>, Location, Location> parseCallList(TempVector<Position>* commaPositions, Position* closeParenPosition = nullptr);
    // args ::=  `(' [explist] `)' | tableconstructor | String
    AstExpr* parseFunctionArgs(AstExpr* func, bool self);

    CstExprTable::Separator tableSeparator();

    // tableconstructor ::= `{' [fieldlist] `}'
    // fieldlist ::= field {fieldsep field} [fieldsep]
    // field ::= `[' exp `]' `=' exp | Name `=' exp | exp
    // fieldsep ::= `,' | `;'
    AstExpr* parseTableConstructor();

    // Luwu Destructuring (rfcs/destructuring.md):
    // dottable ::= `.' `{' [dotfield {fieldsep dotfield} [fieldsep]] `}'
    // dotfield ::= Name | Name `=' exp
    AstExpr* parseDotTableConstructor();
    AstExpr* parseDotPositional();
    AstType* parseDotPositionalType();

    // TODO: Add grammar rules here?
    // `guardCondition` is set for the `if` right after `return`: the condition of a `return if c` guard
    AstExpr* parseIfElseExpr(AstExpr** guardCondition = nullptr);

    // Luwu Guards (rfcs/control-flow/guards.md): `<leave> if <condition>`
    bool leaveGuardFollows(AstStat* stat);
    AstStat* parseLeaveGuard(AstStat* leave);
    AstStatIf* makeLeaveGuard(AstStat* leave, const Location& ifLocation, AstExpr* condition);

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): one alternative of a pattern after `is`, parsed
    // before anything is tested or bound, so a pattern nested in a field can be built once the field is bound
    struct PatternAlternative
    {
        Location location;
        // What the value is compared with (`nil`, `none`, a literal), the class it's an instance of, or the trait it
        // implements
        AstExpr* operand = nullptr;
        bool isClass = false;
        bool isTrait = false;
        // The name `type(value)` (or `typeof(value)` for a builtin class) gives
        std::optional<std::string> tag;
        // The name of a builtin type or `none`, when the alternative is only that name. It needs an `is` before it.
        AstName builtin;
        // What `builtin` needs before it after the `is`: `integer.` for `u8`
        const char* library = "";
        bool tagIsTypeof = false;
        // `{ kind is "Join" }`, whose keys are in `destructure`
        bool isTable = false;
        // The fields or elements a class pattern binds (`Cat(name)`, `Pod {x}`), or a bundle pattern's elements
        std::shared_ptr<DestructureTarget> destructure;
    };
    // `is <alternatives>`, `is not <alternatives>` or `implements <traits>`
    struct Pattern
    {
        Location location;
        // The `is` or `implements`, empty for a pattern written without one (`case Name(foo)`)
        Location keywordLocation;
        bool negated = false;
        bool implements = false;
        // Whether it tests an expression on its left (`x is Point`). No name can bind the tested value there.
        bool ofExpression = false;
        // The `is not nil` that a key without a test has in a table pattern (`{ player }`)
        bool implicit = false;
        std::vector<PatternAlternative> alternatives;
    };

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `match` and the `is` / `implements` operators
    bool matchExpressionsAvailable();
    bool patternFollows();
    bool inheritsPatternFollows();
    bool patternWithoutValueFollows();
    bool reportPatternBindingName(const Name& binding);
    void skipBindingAlternatives();
    bool testWithoutNameFollows();
    void parsePatternBindingName(DestructureTarget& target);
    AstExpr* parsePatternWithoutValue();
    AstExpr* parseMatchPatternExpr(
        AstExpr* value,
        AstLocal* subject,
        const Location& start,
        const std::string& written,
        const char* arm
    );
    Pattern parsePattern(const std::string& subject, bool ofExpression);
    void parsePatternAlternatives(Pattern& pattern, const std::string& subject);
    void reportBuiltinWithoutIs(const Pattern& pattern, const char* arm);
    PatternAlternative parsePatternAlternative(const std::optional<std::string>& subject);
    PatternAlternative parseTraitAlternative();
    bool patternAlternativeFollows(const Pattern& pattern, bool& implements);
    bool nameBeforePatternFollows();
    void skipNameAfterPipe(const Pattern& pattern, const Location& pipe);
    void skipKeywordAfterPipe(const Pattern& pattern, bool reported);
    void declareNamesAfterPipe(std::vector<AstIfClause>& chain, const std::vector<Name>& names);
    void appendSkippedAlternatives(std::vector<AstIfClause>& chain, AstLocal* subject);
    AstIfClause makeCaseBinding(
        const Name& name,
        AstExpr* value,
        bool isConst,
        bool hasKeyword
    );
    // Set while skipping the alternatives of a pattern that was already reported
    bool skippingAlternatives = false;
    void parsePatternFields(DestructureTarget& target);
    void parseBindingTest(DestructureTarget& target);
    void rejectPatternAnnotation(DestructureTarget& target);
    AstExpr* parsePatternClass(bool implements, const std::optional<std::string>& subject);
    void reportPatternTypeArguments(AstExpr* cls, const std::optional<std::string>& subject);
    AstStatClass* patternClassDeclaration(AstExpr* cls);
    std::optional<std::string> typeArgumentPattern(AstStatClass* declaration, const AstArray<AstTypeOrPack>& arguments, AstType* annotation);
    std::optional<std::string> fieldTestsForTypeArguments(AstExpr* cls, const AstArray<AstTypeOrPack>& arguments);
    void parseClassPatternFields(PatternAlternative& alternative);
    const PatternAlternative* bindingAlternative(const Pattern& pattern);
    AstExpr* buildMatchPattern(AstExpr* value, AstLocal* subject, const Pattern& pattern, const Location& start);
    AstExprMatchPattern* makeMatchPattern(AstExpr* value, AstLocal* subject, const Pattern& pattern, const Location& start);
    bool testsWithoutBinding(const Pattern& pattern);
    AstExprMatchPattern* makeFieldTestPattern(AstExpr* value, AstLocal* subject, const Pattern& pattern, const Location& start);
    AstArray<AstPatternAlternative> patternAlternatives(const Pattern& pattern);
    AstExpr* makePatternCheck(AstExpr* value, const Pattern& pattern, const Location& start);
    AstExpr* makeAlternativeTest(AstExpr* value, const PatternAlternative& alternative, bool negated, const Location& start);
    AstExpr* bindPattern(AstExpr* value, AstLocal* subject, const Pattern& pattern, const PatternAlternative& binding, const Location& location);
    AstExprMatchPattern* appendPatternTest(
        const Pattern& pattern,
        AstLocal* local,
        std::vector<AstStat*>& out,
        const Location& location,
        bool tested = false
    );
    AstExpr* makeBundleRest(AstExpr* bundle, size_t count, const Location& location);
    AstExpr* cloneOperand(AstExpr* operand);
    AstExpr* useOperand(AstExpr* operand);
    AstDestructurePattern sourceDestructurePattern(const DestructureTarget& target, const std::vector<AstLocal*>& bound);
    AstExprMatchPattern* sourcePattern(const Pattern& pattern, AstLocal* local, const std::vector<AstLocal*>& bound);
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): alternatives that bind (appendAlternativesTest)
    using FieldBody = std::function<AstExpr*(AstLocal*)>;
    // Which field tests go in a pattern's condition: all of them, or those that aren't separate clauses (testedByTable)
    enum class FieldTests
    {
        All,
        OfTableKeys,
    };

    AstExpr* readTableKey(AstExpr* value, const DestructureField& field);
    static bool isPatternRead(AstExpr* value);
    void addSourceFields(AstExprMatchPattern* node, const Pattern& pattern, const std::vector<AstLocal*>& bound);
    AstExpr* readAgain(AstExpr* value, const Location& location);
    template<typename IndexNode>
    IndexNode* markKeyRead(IndexNode* read, const DestructureField& field);
    // What the values of a pattern's names share. A copy per name would grow the tree with the number of names times the
    // number of tests.
    struct SharedReads
    {
        // The first if-else expression built for each alternative (AstExprIfElse::conditionOwner)
        DenseHashMap<const PatternAlternative*, AstExprIfElse*> conditions{nullptr};
        // The first `do` that reads each field into a hidden local (AstExprDo::declarationOwner)
        DenseHashMap<const DestructureField*, AstExprDo*> fields{nullptr};
    };
    AstExpr* withField(
        AstExpr* value,
        const DestructureTarget& target,
        size_t i,
        const Location& location,
        const FieldBody& body,
        SharedReads* shared = nullptr
    );
    AstExprDo* giveFromField(const std::vector<AstStat*>& declarations, AstExpr* result, const Location& location);
    AstExpr* patternCondition(AstExpr* value, const Pattern& pattern, const Location& location, FieldTests tests = FieldTests::All);
    AstExpr* alternativeCondition(AstExpr* value, const PatternAlternative& alternative, const Location& location, FieldTests tests);
    AstExpr* fieldsCondition(AstExpr* value, const DestructureTarget& target, const Location& location, FieldTests tests);
    static bool canRefineKey(const DestructureTarget& target, const DestructureField& field);
    bool testedByTable(const DestructureTarget& target, const DestructureField& field);
    bool fieldsHaveTests(const DestructureTarget& target);
    bool targetBinds(const DestructureTarget& target, AstName name);
    bool fieldBinds(const DestructureTarget& field, AstName name);
    bool patternBinds(const Pattern& pattern, AstName name);
    AstExpr* makeUnreachable(const Location& location);
    AstExpr* patternValue(AstExpr* value, const Pattern& pattern, AstName name, const Location& location, SharedReads& shared);
    AstExpr* targetValue(AstExpr* value, const DestructureTarget& target, AstName name, const Location& location, SharedReads& shared);
    AstExprMatchPattern* appendAlternativesTest(const Pattern& pattern, AstLocal* local, std::vector<AstStat*>& out, const Location& location);
    void collectBoundNames(const DestructureTarget& target, std::vector<PatternBinding>& names);
    void appendPatternKeys(const DestructureTarget& target, const std::vector<Name>& names, std::vector<AstStat*>& out);
    bool literalPatternFollows();
    std::optional<AstExpr*> parseNothingValue();
    struct PatternBindings;
    struct PatternBindingsFrame;
    void reportTryAroundPattern(AstExprTry* tryExpr, const PatternBindings& bindings);
    PatternBindingsFrame allowPatternBindings();
    void appendConditionClauses(
        std::vector<AstIfClause>& chain,
        AstExpr* condition,
        const std::optional<Location>& whenLocation,
        PatternBindingsFrame outer
    );
    bool matchExpressionFollows();
    struct TryBinding;
    AstExpr* parseMatchExpr(
        AstExprTry* tried = nullptr,
        AstExpr* okSubject = nullptr,
        std::optional<Position> okPosition = std::nullopt,
        const TryBinding* binding = nullptr,
        bool writtenAsMatch = false
    );
    // Luwu try expressions: the openBracketDepth a `match` subject is parsed at, so a `try` there leaves the `case` arms
    // to the `match`. A `try` inside brackets in the subject takes its own arms.
    std::optional<unsigned int> matchSubjectBracketDepth;
    bool inMatchSubject() const;
    // Luwu try expressions: the openBracketDepth of the condition, loop header, or arm head being parsed. A `when` after a
    // `try` at that depth is its next clause. A `try` inside brackets there takes the `when` as an arm.
    std::optional<unsigned int> whenClauseBracketDepth;

    // Sets one of the depths above and restores it at the end of the scope
    struct BracketDepthScope
    {
        BracketDepthScope(std::optional<unsigned int>& depth, std::optional<unsigned int> value)
            : depth(depth)
            , outer(depth)
        {
            depth = value;
        }

        ~BracketDepthScope()
        {
            depth = outer;
        }

        BracketDepthScope(const BracketDepthScope&) = delete;
        BracketDepthScope& operator=(const BracketDepthScope&) = delete;

        std::optional<unsigned int>& depth;
        std::optional<unsigned int> outer;
    };
    bool isUnfinished(const TryBinding& binding);
    AstStat* parseMatchStat(AstExprTry* tried = nullptr, const TryBinding* binding = nullptr, bool writtenAsMatch = false);
    bool matchStatementFollows();
    bool matchArmFollows();
    AstMatchSubject parseMatchSubject(const Location& start, AstExprTry* tried = nullptr, AstExpr* okSubject = nullptr);
    std::optional<size_t> reportMatchTry(const Location& start, const AstMatchSubject& subject, bool isStatement);
    AstMatchArm parseMatchArmHead(const AstMatchSubject& subject);
    void parseWhenClauses(std::vector<AstIfClause>& chain);
    void storeArmClauses(AstMatchArm& arm, const std::vector<AstIfClause>& chain, bool tried);
    AstExpr* parseMatchArmValue(const char* introducer, bool& isContinue);
    AstStatBlock* parseMatchArmBlock(bool isElse);
    bool skipArmBeingTyped(bool report, const char* message);
    void recordArmContinues(AstArray<AstMatchArm>& arms, const std::vector<size_t>& continues);
    bool parseCaseHead(AstLocal* subject, std::vector<AstIfClause>& chain, const char* arm);
    bool patternWithoutKeywordFollows();
    bool bareIntegerTypeFollows();
    bool patternBindingKeywordFollows();
    Name parsePatternBindingAfterKeyword();
    void reportAlternativesOfBinding(const Name& name, bool hasKeyword, const char* arm);
    void skipCaseAlternatives(AstLocal* subject);
    std::optional<std::string> nameTakenInPattern(AstName name);
    bool checkPatternName(const Name& name, const char* arm);
    void reportTakenPatternName(const PatternName& written, const std::string& kind);
    void reportPatternNamesOfLaterClasses();
    AstLocal* hideTestedValue(AstExpr* value, AstStatLocal*& declaration);
    AstExprLocal* readLocal(const Location& location, AstLocal* local);
    AstExpr* declareBefore(AstStatLocal* declaration, AstExpr* test, const Location& start);
    AstExpr* parseCasePattern(AstLocal* subject, const char* arm);
    AstExpr* parseCaseAlternative(AstLocal* subject, bool reportMissingIs, const char* arm = "case");
    AstExprCall* makeGlobalCall(AstName library, std::optional<AstName> function, const Location& location, std::initializer_list<AstExpr*> args);
    // Luwu: a missing `then`/`else` in an if-else expression is reported on its keyword (see parseIfElseExpr)
    enum class IfElseKeyword
    {
        Found,
        Recovered,
        Missing,
    };
    IfElseKeyword expectIfElseKeyword(Lexeme::Type type, const Location& keyword);
    void noteStrayEnd(const char* message, bool reported);
    void reportLeftoverAtEndOfChunk();
    AstExpr* missingIfElseArm();
    AstExpr* missingValueAfter(const char* keyword);
    AstExprError* missingValueHere();
    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md)
    AstExpr* parseDoExpr();
    AstStat* parseGive();
    AstExpr* parseGiveValue();
    void reportExtraGiveValues();
    bool orLeaveFollows();
    bool orContinueFollows();
    void resolveOrContinues();
    AstExpr* parseOrLeave(const char* introducer = "or");
    const char* leaveInValueFollows();
    AstExpr* parseLeaveInValue(const char* keyword);
    bool closesOpenBracket(const Lexeme& l);
    bool doExprBodyFollow(const Lexeme& l);
    bool valueEnds(const Lexeme& l);
    void checkDoExprKeywordAsName(const Name& name);

    // Luwu try expressions
    bool tryExpressionFollows();
    AstExpr* parseTryExpr();
    Location parseTryKeyword();
    AstExprTry* parseTried(const Location& tryLocation, bool startsStatement);
    AstStat* parseTryStat();
    bool armKeywordBeingTyped();
    bool catchArmFollows();

    TryBinding parseTryBinding(const Location& tryLocation);
    bool leaveNextDeclaration(const Location& tryLocation, const TryBinding& binding);
    AstIfClause testResult(AstLocal* result, AstName variant, const Location& location);
    AstExpr* readResult(AstLocal* result, AstName field, const Location& location);
    void bindTriedValue(const TryBinding& binding, AstLocal* result, std::vector<AstIfClause>& chain);
    void classifyTryArm(AstMatchArm& arm);
    void checkTryArm(const AstMatchArm& arm, const std::vector<AstMatchArm>& before, const TryBinding* binding);
    AstMatchArm parseTryThenHead(const TryBinding& binding, AstLocal* result, bool blockMayBeMissing);
    std::optional<AstMatchArm> parseTryElseHead(const AstMatchArm& then, AstLocal* result, bool isStatement);
    AstMatchArm makeTryOkArm(AstExprTry* tried, AstLocal* result);

    // stringinterp ::= <INTERP_BEGIN> exp {<INTERP_MID> exp} <INTERP_END>
    AstExpr* parseInterpString();
    AstExpr* parseInterpDoubleBrace(const Location& location);

    // TypeInstantiation ::= `<' `<' [TypeList] `>' `>'
    AstArray<AstTypeOrPack> parseTypeInstantiationExpr(CstTypeInstantiation* cstNodeOut = nullptr, Location* endLocationOut = nullptr);

    AstExpr* parseExplicitTypeInstantiationExpr(Position start, AstExpr& basedOnExpr);

    // Name
    std::optional<Name> parseNameOpt(const char* context = nullptr);
    std::optional<Name> parseNameBeforeDeclaration(const char* context);
    Name parseName(const char* context = nullptr);
    Name parseIndexName(const char* context, const Position& previous);

    // `<' namelist `>'
    std::pair<AstArray<AstGenericType*>, AstArray<AstGenericTypePack*>> parseGenericTypeList(
        bool withDefaultValues,
        Position* openPosition = nullptr,
        AstArray<Position>* commaPositions = nullptr,
        Position* closePosition = nullptr
    );

    // `<' Type[, ...] `>'
    AstArray<AstTypeOrPack> parseTypeParams(
        Position* openingPosition = nullptr,
        TempVector<Position>* commaPositions = nullptr,
        Position* closingPosition = nullptr
    );

    std::optional<AstArray<char>> parseCharArray(AstArray<char>* originalString = nullptr);
    AstExpr* parseString();
    AstExpr* parseNumber();

    // `classKind` is "class", "trait", "enum", or "tag" for the name of one
    AstLocal* pushLocal(const Binding& binding, bool isFinal = false, const char* classKind = nullptr);

    // Luwu Final Bindings (rfcs/final-bindings.md): see their definitions
    bool declaredInCurrentBlock(const AstLocal* local) const;
    bool hasErrorAt(const Location& location) const;
    void reportTagReadsInBody(const std::vector<AstStatClass*>& tags, size_t firstUse);
    void reportSharedName(const Name& name, const char* kind, const Location& other);
    void reportConflictingLocal(const Name& name, bool isFinal, const char* classKind);
    void reportClassConflicts(const AstStatClass* classStat);
    void hoistFinalLocal(AstLocal* local, const Position& declaredAt);
    void reportReadBeforeValue(const Location& location, const AstName& name, const Location& declaration, const char* classKind = nullptr);
    void reportSkippedFinalLocals(size_t firstContinue, size_t firstUse);

    unsigned int saveLocals();

    void restoreLocals(unsigned int offset);

    /// Returns string quote style and block depth
    std::pair<CstExprConstantString::QuoteStyle, unsigned int> extractStringDetails();

    // check that parser is at lexeme/symbol, move to next lexeme/symbol on success, report failure and continue on failure
    bool expectAndConsume(char value, const char* context = nullptr);
    bool expectAndConsume(Lexeme::Type type, const char* context = nullptr);
    bool consumeExpected(Lexeme::Type type, const char* context);
    AstTypeError* missingTypeHere();
    bool continuesOnSameLine();
    bool startsConstDeclaration();
    bool atFinalDeclaration();
    bool reportFinalBeforeClass(const Location& finalLocation);
    bool startsTypeAliasDeclaration();
    bool startsClassMember();
    bool nextLineStartsStatement(bool (*cantContinue)(const Lexeme& afterName));
    bool nextLineStartsUnpatternedStatement();
    bool statementReportedError();
    bool startsUnexportableStatement();
    bool expectAndConsumeFailWithLookahead(Lexeme::Type type, const char* context);
    void expectAndConsumeFail(Lexeme::Type type, const char* context);
    void reportExpected(const Location& location, Lexeme::Type type, const char* context);

    struct MatchLexeme
    {
        MatchLexeme(const Lexeme& l)
            : type(l.type)
            , position(l.location.begin)
        {
        }

        Lexeme::Type type;
        Position position;
    };

    AstExpr* parseTableComprehension(const Location& start, const MatchLexeme& matchBrace);

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): the parts of a `[key] = value` or `[key] op= value` item
    struct ComprehensionKeyedItem
    {
        AstExpr* key = nullptr;
        AstExpr* value = nullptr;
        std::optional<AstExprBinary::Op> accumulate;
    };

    // Starts at the `[`. A missing value isn't reported when `}` follows an error reported since `errorsBefore`.
    ComprehensionKeyedItem parseComprehensionKeyedItem(CstExprTable::Item& cst, size_t errorsBefore);

    // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): a comprehension's `do` item being parsed. A `give`
    // directly in it can write a key (`give [k] = v`), and either every such `give` writes one or none does.
    struct ComprehensionDoItem
    {
        // The `do` expression depth of the item's block
        unsigned int doExprDepth = 0;
        std::vector<AstStatComprehensionItem*> givenItems;
        // Whether the first `give` wrote a key, once there is one
        std::optional<bool> keyed;
    };

    AstStat* parseComprehensionGive(const Location& start);
    void noteComprehensionGive(AstStatGive* give);
    bool givesFromComprehensionItem();

    bool expectMatchAndConsume(char value, const MatchLexeme& begin, bool searchForMissing = false);
    void expectMatchAndConsumeFail(Lexeme::Type type, const MatchLexeme& begin, const char* extra = nullptr);
    bool expectMatchAndConsumeRecover(char value, const MatchLexeme& begin, bool searchForMissing);

    bool expectMatchEndAndConsume(Lexeme::Type type, const MatchLexeme& begin);
    bool expectMatchEndAndConsumeFailWithLookahead(Lexeme::Type type, const MatchLexeme& begin);

    template<typename T>
    AstArray<T> copy(const T* data, std::size_t size);

    template<typename T>
    AstArray<T> copy(const TempVector<T>& data);

    template<typename T>
    AstArray<T> copy(std::initializer_list<T> data);

    AstArray<char> copy(const std::string& data);

    void incrementRecursionCounter(const char* context);

    void checkTraitsDeclaredBeforeUse(AstStatBlock* block);

    void report(const Location& location, const char* format, va_list args);
    void report(const Location& location, const char* format, ...) LUAU_PRINTF_ATTR(3, 4);
    // Luwu: an error with a note at `noteLocation` (ParseError::Note)
    void reportWithNote(const Location& location, const Location& noteLocation, const std::string& noteMessage, const char* format, ...)
        LUAU_PRINTF_ATTR(5, 6);
    void addFixToReported(const Location& location, ParseError::Fix fix);
    // Luwu: attaches a fix that writes `replacement` over the code at `range`, titled "Replace 'x' with 'y'", "Insert 'y'" or
    // "Remove 'x'". Removed code takes the spaces around it, and words that would touch are kept apart.
    void addEditToReported(const Location& location, const Location& range, std::string replacement);
    // Luwu: the source code at `location`. It counts lines, so call it only for errors.
    std::string sourceAt(const Location& location) const;
    // Luwu: the spaces and tabs that `line` starts with
    std::string indentationOf(unsigned int line) const;
    // Luwu: `start`, or the start of the comments on the lines right above it, for a fix that inserts code before a declaration.
    // The parser only knows comments when options.captureComments is set.
    Position startWithComments(Position start) const;
    void addConfusableFix();
    void reportDestructuringNeedsKeyword(const Location& location);

    void reportNameError(const char* context);

    AstStatError* reportStatError(
        const Location& location,
        const AstArray<AstExpr*>& expressions,
        const AstArray<AstStat*>& statements,
        const char* format,
        ...
    ) LUAU_PRINTF_ATTR(5, 6);
    AstExprError* reportExprError(const Location& location, const AstArray<AstExpr*>& expressions, const char* format, ...) LUAU_PRINTF_ATTR(4, 5);

    // Luwu: reports `feature` where it can't be used, in a Luau module or with its FFlag off (`enabled`). Returns
    // whether it can be used. The syntax is parsed either way, so the rest of the module still checks.
    bool checkLuwuFeature(const Location& location, const LuwuFeature& feature, bool enabled);
    // Luwu: whether this is a Luau module whose classes follow upstream Luau's syntax (luauClassCompat)
    bool luauClassModule() const;
    // Luwu: the statement for a Luwu-only one that can't be used, after reporting why (see checkLuwuFeature).
    AstStatError* reportLuwuFeatureStat(const Location& location, const AstArray<AstExpr*>& expressions, const LuwuFeature& feature);
    AstStatClass* getMatchingClass(AstExpr* expr);
    bool isExprLValue(AstExpr* expr);
    // `expr` as the target of an assignment or `function name()`, or an error when it can't be one
    AstExpr* checkLValue(AstExpr* expr);
    AstExprError* reportLValueError(AstExpr* expr);
    AstTypeError* reportTypeError(const Location& location, const AstArray<AstType*>& types, const char* format, ...) LUAU_PRINTF_ATTR(4, 5);
    // `parseErrorLocation` is associated with the parser error
    // `astErrorLocation` is associated with the AstTypeError created
    // It can be useful to have different error locations so that the parse error can include the next lexeme, while the AstTypeError can precisely
    // define the location (possibly of zero size) where a type annotation is expected.
    AstTypeError* reportMissingTypeError(
        const Location& parseErrorLocation,
        const Location& astErrorLocation,
        const char* format,
        ...
    ) LUAU_PRINTF_ATTR(4, 5);

    AstExpr* reportFunctionArgsError(AstExpr* func, bool self);
    void reportAmbiguousCallError();

    void nextLexeme();

    struct Function
    {
        bool vararg;
        unsigned int loopDepth;
        // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): how many `do` expressions enclose the current position in
        // this function. Inside one, `give` and `continue` are hard keywords.
        unsigned int doExprDepth = 0;
        // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): this frame stands for a default value (a default argument,
        // a field default, a primary constructor parameter's default or a trait argument), which runs inside a
        // synthesized function or the callee's prologue. A `do` expression there can't `return`.
        bool defaultValue = false;
        // Luwu Table Comprehensions (rfcs/control-flow/table-comprehensions.md): the innermost comprehension's `do` item in this
        // function, while its block is being parsed
        ComprehensionDoItem* comprehensionDoItem = nullptr;

        Function()
            : vararg(false)
            , loopDepth(0)
        {
        }
    };

    struct Local
    {
        AstLocal* local;
        unsigned int offset;

        Local()
            : local(nullptr)
            , offset(0)
        {
        }
    };

    struct Name
    {
        AstName name;
        Location location;

        Name(const AstName& name, const Location& location)
            : name(name)
            , location(location)
        {
        }
    };

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a name a pattern binds without `const` or `local`
    struct PatternName
    {
        Name name;
        // The `case` or `catch` the name follows, or empty for a name in a pattern's fields
        const char* arm;
        // `name is <pattern>`
        bool tested;
        // What a test of the name needs before it: `integer.` for `u8`
        const char* library = "";
    };

    struct Binding
    {
        Name name;
        AstType* annotation;
        Position colonPosition;
        bool isConst;
        AstExpr* defaultValue;
        AstArray<AstAttr*> attributes;

        explicit Binding(
            const Name& name,
            AstType* annotation = nullptr,
            Position colonPosition = {0, 0},
            bool isConst = false,
            AstExpr* defaultValue = nullptr,
            AstArray<AstAttr*> attributes = {nullptr, 0}
        )
            : name(name)
            , annotation(annotation)
            , colonPosition(colonPosition)
            , isConst(isConst)
            , defaultValue(defaultValue)
            , attributes(attributes)
        {
        }
    };

    // Luwu Destructuring (rfcs/destructuring.md): a parsed `.{ ... }` pattern, see parseDestructuring.
    struct DestructureTarget
    {
        // The local the value is bound to. Unnamed, the value goes to a hidden local.
        std::optional<Name> name;
        // Where the `.{ ... }` is, when the value is destructured further.
        std::optional<Location> patternLocation;
        // `: Type` after the binding, typing the local it binds.
        AstType* annotation = nullptr;
        bool closed = true;
        // Luwu Final Bindings (rfcs/final-bindings.md): `final .{x} = t` and `export .{x} = t` (makeFinal)
        bool isFinal = false;
        // `.(a, b)`: `fields` are elements read by position, with empty keys
        bool positional = false;
        // `.[a, b]`: `fields` are elements read by index, `value[1]` on, with empty keys
        bool array = false;
        // Where the `*` of `.{ * }` or `.{ a, * }` is
        std::optional<Location> starLocation;
        std::vector<DestructureField> fields;
        // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `name is <pattern>` in a pattern after `is`,
        // which tests the bound value
        std::shared_ptr<Pattern> test;
        // The `_` written in place of the name (`_ is Some(x)`), which binds nothing
        std::optional<Location> placeholder;
        // `const name` or `local name` in a pattern. Only `local` makes the binding mutable.
        bool hasKeyword = false;
        bool isMutable = false;
        // `.(a, b)` after `is`, which tests for a bundle of that many values. `..` after the elements (`openEnded`)
        // allows more, and `.. as rest` binds them as a bundle.
        bool bundle = false;
        bool openEnded = false;
        // `{ kind is "Join", player }` after `is` or `case` matches a plain table. `dotted` when it's written `.{`
        // after the key it's nested in.
        bool table = false;
        bool dotted = false;
        std::optional<Name> rest;
        bool restHasKeyword = false;
        bool restIsMutable = false;
    };
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a name a pattern binds (collectBoundNames)
    struct PatternBinding
    {
        Name name;
        bool hasKeyword;
        bool isMutable;
    };
    struct DestructureField
    {
        // Empty for a key that isn't a name, whose location `key` still holds
        Name key;
        std::optional<Location> asLocation;
        DestructureTarget target;
        // `[key] as name` reads `value[key]`, and `5 as name` reads position 5 (keyIsPosition)
        AstExpr* keyExpr = nullptr;
        bool keyIsPosition = false;
        // Whether plain code that reads the key was built already (markKeyRead)
        mutable bool keyRead = false;
    };
    // Luwu try expressions: `try const target = e`, up to the end of `e`
    struct TryBinding
    {
        // `e` with the `try` around it. A NULL one stands for `local x` without a value, on the line after the `try`.
        AstExprTry* tried = nullptr;
        DestructureTarget target;
        // The names and values after the first of a declaration
        std::vector<Binding> otherNames;
        std::vector<AstExpr*> otherValues;
        // The `const` or `local`
        Location keywordLocation;
        Location equalsLocation;
        bool isConst = true;
        // Whether `e` is missing. That's reported already.
        bool withoutValue = false;
    };

    ParseOptions options;

    Lexer lexer;
    Allocator& allocator;
    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): for the parser over a `--@[...]` comment
    AstNameTable& names;

    std::vector<Comment> commentLocations;
    // Luwu: whether a `<<<<<<<` was skipped and its `>>>>>>>` wasn't yet, so the markers between them aren't reported again
    bool insideMergeConflict = false;
    std::vector<HotComment> hotcomments;

    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): the `--@[...]` comments between the
    // previous lexeme and the current one, for takeCommentAttributes.
    std::vector<Lexeme> pendingCommentAttributes;

    // True in the parser takeCommentAttributes runs over a comment's text. Its attributes skip checkAttributeLanguage.
    bool parsingCommentAttributes = false;

    bool hotcommentHeader = true;

    // Luwu: where the statement being parsed starts (see nextLineStartsStatement)
    Position statementStart{0, 0};

    // Luwu: where the statement or declaration whose body is being parsed starts, or nullopt at the top level
    std::optional<Position> enclosingBodyStart;

    unsigned int recursionCounter;
    // Luwu Nested Declarations (rfcs/nested-declarations.md): how many class bodies the declaration being parsed is in
    unsigned int nestedDeclarationDepth;

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): where the expression directly inside the innermost `(` being parsed
    // starts, so a `do` expression can tell it is parenthesized.
    std::optional<Position> parenthesizedExprStart;

    // Luwu: how many table constructors, call argument lists and parentheses enclose the position being parsed. While
    // one is open, a block ends at a closing bracket, so a function missing its `end` leaves the bracket to them.
    unsigned int openBracketDepth = 0;

    struct OpenBracket
    {
        explicit OpenBracket(unsigned int& depth)
            : depth(depth)
        {
            depth++;
        }

        ~OpenBracket()
        {
            depth--;
        }

        unsigned int& depth;
    };

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): the statement being parsed is directly in a `do` expression's block, not
    // in a block nested in it. A `give` there ends the expression, so a `,` after its value belongs to the list around it.
    bool doExprTopLevel = false;


    // Luwu If Local (rfcs/control-flow/if-local.md): an `if`/`elseif`/`while` condition is being parsed, where `and local x` and
    // `and const x` were meant as `when`. `andBeforeBinding` is that `and`, already reported and consumed.
    bool inIfCondition = false;
    std::optional<Location> andBeforeBinding;

    // Luwu: `end`s found right after an if-else or `do` expression (see noteStrayEnd)
    struct StrayEnd
    {
        Location location;
        const char* message;
        bool reported;
    };
    std::vector<StrayEnd> strayEnds;
    // The stray `end` reportLeftoverAtEndOfChunk blamed. Parser::parse parses the file again with it skipped (as
    // skippedStrayEnd), so the code after it isn't cut off at the block it closed early.
    std::optional<Location> blamedStrayEnd;
    std::optional<Location> skippedStrayEnd;

    // Luwu Do Expressions (rfcs/control-flow/do-expressions.md): `x or continue` is the continue shorthand only in a module that never
    // uses `continue` as a name. Name uses are counted as the module is parsed, and each shorthand keeps the slot it was
    // stored in, so resolveOrContinues can turn it back into a variable read if the count isn't zero at the end.
    // Whether one is a Luwu-only feature in this module is only known then too.
    struct OrContinue
    {
        AstExpr** slot;
        // `or`, `and`, `then` or `else`, for the feature error
        const char* introducer;
    };
    size_t continueNameUses = 0;
    std::vector<OrContinue> orContinues;
    void recordOrContinue(AstExpr** slot, const char* introducer);
    void keepOrContinueKeyword(AstExpr** slot);
    void checkLeaveShorthandFeature(const Location& keyword, const char* introducer);

    AstName nameSelf;
    AstName nameSelfClass;
    AstName nameOf;
    AstName nameIt;
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the globals and functions `is` / `implements`
    // call, and a `match` subject's hidden name
    AstName nameClass;
    AstName nameType;
    AstName nameIsinstance;
    AstName nameImplements;
    AstName nameMatched;
    // Luwu try expressions: the classes `Ok` and `Err` and the names of their fields `value` and `error`
    AstName nameOk;
    AstName nameErr;
    AstName nameValue;
    AstName nameErrorField;
    AstName nameNone;
    AstName nameNoneGlobal;

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the clauses a binding pattern (`x is Point {x, y}`)
    // adds to the condition it's in: a hidden local holding the tested value when it isn't a local already, the test,
    // then one untested binding per name, each followed by the test of a binding tested in turn. `test` is the expression
    // the condition must be for the bindings to apply.
    struct PatternBindings
    {
        AstExpr* test = nullptr;
        Location location;
        // `(...)`, `{...}` or `.(...)`, for messages
        const char* form = nullptr;
        std::vector<AstIfClause> clauses;
    };
    // Whether a type test here may bind (the condition being parsed is a whole `if`, `when` or `case` condition), and
    // the bindings it made. Saved and restored around each condition, so a nested one has its own.
    struct PatternBindingsFrame
    {
        bool allowed = false;
        std::optional<PatternBindings> bindings;
        // The names a pattern wrongly binds after a `|`. Each was reported when it was read.
        std::vector<Name> namesAfterPipe;
    };
    PatternBindingsFrame patternBindings;
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): set while parsing the fields or elements of a pattern
    // after `is`, where a binding can be tested (`age is number`) and a bundle pattern can end in `..`
    bool parsingPattern = false;
    AstName nameNumber;
    AstName nameAny;
    AstName nameError;
    // Luwu Destructuring (rfcs/destructuring.md): the hidden local an unnamed pattern binds its value to.
    AstName nameDestructured;
    AstName nameNil;
    AstName nameContinue;
    AstName nameTrait;
    // Luwu bundles: `.(a, b)` calls `bundle.pack`, and a `.(A, B)` type names the bundle class of its size
    static constexpr size_t kFixedBundleSizes = 7;
    AstName nameBundle;
    AstName nameBundleClasses[kFixedBundleSizes];
    AstName nameBigBundle;
    AstName nameBundlePack;
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): `.. as rest` in a bundle pattern reads `bundle.sub(value, n)`
    AstName nameBundleSub;
    // and is cast to `.(...unknown)`, which every bundle is
    AstName nameUnknown;
    // `error("unreachable")` ends the if-else expression a binding of alternatives reads (Parser::patternValue)
    AstName nameErrorFunction;
    // Luwu builtin classes: `is bundle` calls `typeof`
    AstName nameTypeof;

    MatchLexeme endMismatchSuspect;

    // Luwu: `end`s that may be extra, each indented past the opener it closes with the block's code continuing after it
    std::vector<Location> extraEndSuspects;

    // Luwu Nested Declarations (rfcs/nested-declarations.md): the last nested class closed by a dedented `end`
    struct DedentedClassEnd
    {
        Location header;
        AstName name;
        Position end;
    };
    std::optional<DedentedClassEnd> dedentedClassEnd;
    // Luwu: in a recovery parse, the `end` to report as extra and skip
    std::optional<Location> extraEnd;

    std::vector<Function> functionStack;
    DenseHashMap<AstName, AstLocal*> localMap;
    std::vector<AstLocal*> localStack;
    DenseHashMap<AstName, AstStatClass*> classesWithinModule{{}};
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the operands of patterns whose node a pattern's
    // plain-code meaning already uses (useOperand)
    DenseHashSet<AstExpr*> usedPatternOperands{nullptr};
    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the hidden local holding each computed key that
    // appendPatternKeys read once
    DenseHashMap<AstExpr*, AstLocal*> patternKeyLocals{nullptr};

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the names patterns have bound without `const` or
    // `local`, checked again once every class in the module is known
    std::vector<PatternName> patternNames;

    // Luwu Tags (rfcs/tags.md): what the tags before a `with` body give the trait made from it
    struct TagBodyHeader
    {
        // how messages name the tags: `Meters` for one and `Start, Finish` for a list
        Name name;
        // the name of the trait. No code can write it.
        AstName localName;
        // the traits the tags list. The body's functions override and call the ones of those traits.
        AstArray<AstClassTraitRef> needs{nullptr, 0};
        AstArray<AstGenericType*> generics{};
        AstArray<AstGenericTypePack*> genericPacks{};
        // the tag that `Self` names, or an empty name when several tags share the body
        AstName selfTag;
        // that tag's local when it's in a block (SelfClassContext::blockLocal)
        AstLocal* selfLocal = nullptr;
        bool holdsValue = false;
        // an error already says that the body has no `with`
        bool missingWith = false;
    };

    // Luwu Traits (rfcs/classes/traits.md): the class or trait whose body is being parsed, which `Self` refers to
    struct SelfClassContext
    {
        // The parts of a trait where `Self` is an error because no concrete class is known
        enum class NoClass
        {
            None,
            TraitParameters,
            ParameterDefault,
            ClassLevelField,
        };

        AstName name;
        // the class's local, when it's declared in a block
        AstLocal* blockLocal = nullptr;
        bool isTrait = false;
        // The class statement's function depth. A local named `Self` declared deeper, inside the body, shadows `Self`.
        size_t functionDepth = 0;
        // Set while parsing one of the body's functions, together with that function's `self` if it takes one.
        bool inFunction = false;
        AstLocal* self = nullptr;
        // A trait's AstStatClass::initSelf, made by the first `Self` in a field default
        AstLocal* initSelf = nullptr;
        // The part being parsed. Only a trait's `Self` depends on it.
        NoClass noClass = NoClass::None;
        // The field whose value is being parsed when noClass is ClassLevelField, for messages
        AstName classLevelField;
    };
    std::optional<SelfClassContext> selfClass;
    SelfClassContext::NoClass setNoClass(SelfClassContext::NoClass part);

    // Luwu Nested Declarations (rfcs/nested-declarations.md): a name written in a class or trait body. A declaration
    // nested in the body can come after the name, so names are matched to declarations when each body ends.
    struct BodyName
    {
        // an AstExprGlobal, an AstExprLocal for a local declared outside the body, or an AstTypeReference
        AstNode* node;
        AstName name;
        // The bodies whose declarations the name can mean, by depth. A local declared in a body is found before the
        // declarations of the bodies around it. A body's declarations can't be named in its `implements` or `needs` list.
        size_t minDepth;
        size_t maxDepth;
        size_t functionDepth;
        // the name is assigned to, which a class or trait can't be
        bool isAssigned = false;
    };
    std::vector<BodyName> bodyNames;
    // the size of localStack at the start of each body being parsed
    std::vector<size_t> bodyLocals;
    // each local's index in localStack, for the locals declared inside a body
    DenseHashMap<AstLocal*, size_t> bodyLocalIndices{nullptr};
    bool inTraitList = false;

    void pushLocalInScope(AstLocal* local);
    // Luwu Classes (rfcs/classes): classes, traits, and enums declared below the top level
    struct BlockClasses
    {
        // the class whose body is being parsed is one (AstStatClass::isBlockScoped)
        bool inBody = false;
        // the blocks that declare them, in source order (ParseResult::classBlocks)
        std::vector<AstStatBlock*> blocks;
    };
    BlockClasses blockClasses;

    size_t minBodyDepth(const AstLocal* local) const;
    void recordBodyName(AstNode* node, AstName name, AstLocal* local);
    void resolveBodyNames(const AstArray<AstClassNestedDeclaration>& declarations, AstName outerName, size_t namesBegin);

    // Luwu Nested Declarations (rfcs/nested-declarations.md): what the type being parsed is the type of, which says
    // where to move a `type X = T` written there instead (parseMisplacedTypeDeclaration)
    struct TypeDeclarationSite
    {
        enum class Kind
        {
            Statement,
            TableProperty,
            ConstructorParameter,
            ClassField,
        };
        Kind kind = Kind::Statement;
        // where the table property or class field starts. Attributes and modifiers are part of it.
        Position start = Position::missing();
        // "class", "trait", or "enum", for a parameter or a field
        const char* bodyKind = "";
        // the access specifier written on the parameter or field, or nothing
        const char* specifier = "";
        // what the type's `:` follows: the name of the property, parameter or field, or a table indexer's brackets
        std::optional<Location> name = std::nullopt;
    };

    // A type declared at a constructor parameter's type. The error is reported before the class body starts.
    // addMisplacedParameterTypeFixes adds the quick fix once the parser knows where the body is.
    struct MisplacedParameterType
    {
        size_t errorIndex;
        // from the `type` keyword to the end of the declared type
        Location declaration;
        std::string name;
        const char* specifier;
        const char* bodyKind;
    };

    struct MisplacedTypes
    {
        TypeDeclarationSite site;
        std::vector<MisplacedParameterType> atParameters;
    };
    MisplacedTypes misplacedTypes;

    struct TypeDeclarationSiteGuard
    {
        Parser& parser;
        TypeDeclarationSite enclosing;

        TypeDeclarationSiteGuard(Parser& parser, TypeDeclarationSite site)
            : parser(parser)
            , enclosing(parser.misplacedTypes.site)
        {
            parser.misplacedTypes.site = site;
        }

        ~TypeDeclarationSiteGuard()
        {
            parser.misplacedTypes.site = enclosing;
        }
    };

    // Luwu Final Bindings (rfcs/final-bindings.md): a place that declares, reads, or assigns a name
    struct NameUse
    {
        // The local declared here, or null for a read or an assignment
        AstLocal* declared;
        // The expression that names the variable, or null for a declaration and for a keyword such as `type` or `final`
        AstExpr* expr;
        // Where `NameUses::uses` has the name's use before this one
        std::optional<size_t> previous;
        size_t functionDepth;
        size_t typeFunctionDepth;
        bool isAssigned;
        // `typeof(...)` in a type never runs
        bool inTypeof;
        // The number of blocks around the trait list the name is in, or 0. checkTraitsDeclaredBeforeUse reports a trait
        // declared below a list in its block.
        size_t traitListDepth;
    };

    struct BlockScope
    {
        Position start;
        // Where the block's names start in `NameUses::uses`
        size_t firstUse;
    };

    struct ContinueStat
    {
        Position position;
        size_t functionDepth;
        unsigned int loopDepth;
    };

    // Luwu Final Bindings (rfcs/final-bindings.md): final bindings, classes, traits, enums, and tags are visible above their
    // declarations, but the code there parses first. Every use of a name is kept, and a declaration goes back over the ones
    // above it.
    struct NameUses
    {
        bool enabled;
        std::vector<NameUse> uses;
        DenseHashMap<AstName, size_t> last{{}};
        std::vector<BlockScope> blocks;
        std::vector<ContinueStat> continues;
        // The depth in functionStack of the type function being parsed, or 0
        size_t typeFunctionDepth = 0;
        unsigned int typeofDepth = 0;
        // The statements that declare a local as `local x`
        DenseHashMap<AstLocal*, AstStatLocal*> withoutValue{nullptr};
        // The `local f` that replaceForwardDeclaration reported last. The names that read it read the export instead.
        AstLocal* replaced = nullptr;
    };

    NameUses nameUses;

    void recordNameUse(const AstName& name, AstLocal* declared, AstExpr* expr);

    std::vector<ParseError> parseErrors;
    // Luwu: whether the last report was left out because the error before it is at the same location
    bool skippedReport = false;

    // Luwu Traits (rfcs/classes/traits.md): the class or trait whose body is being parsed, for errors about its members
    struct ClassBody
    {
        AstName name;
        // where its header ends: the name, the primary constructor, and the trait list
        Position headerEnd;
        // whether the header lists traits with `implements` or `needs`
        bool listsTraits = false;
        // Luwu Tags (rfcs/tags.md): the body after `with`
        bool isTagBody = false;
    };
    std::optional<ClassBody> classBody;

    std::vector<unsigned int> matchRecoveryStopOnToken;

    // Luwu: the line of the last "Incomplete statement" error. A word still being typed (`n o` on the way to `n or`)
    // splits into several statements on one line, and only the first is reported.
    std::optional<unsigned> incompleteStatementLine;
    // Luwu: how many incomplete statements became an AstStatError without an error in `parseErrors`
    size_t unreportedIncompleteStatements = 0;

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): a lexer at the bracket that closes each bracket a
    // `match` probe scanned, by the offset after the opening bracket. Later probes jump over the span, so nested `match`
    // subjects are scanned once.
    std::unordered_map<unsigned int, Lexer> probedBracketCloses;

    // Luwu: where the parentheses around a return statement's first value open, for the error on `return (a, b)`
    Position returnValueParen = Position::missing();

    DenseHashMap<AstName, Location> declaredExportBindings;
    // Luwu Export Values (rfcs/export-values.md): exports declared without a value, reported once the module is parsed
    struct ValuelessExport
    {
        Location location;
        AstStatLocal* stat;
        // Written `export local x`, which is how upstream forward declares an export
        bool writtenAsLocal;
    };
    std::vector<ValuelessExport> valuelessExports;
    // Luwu Export Values (rfcs/export-values.md): where each top-level local is assigned. An `export function` that
    // makes a local const reports the assignments parsed before it.
    struct LocalAssignment
    {
        Location location;
        // The assignment is in a block or function of the module, like the body of an `if`
        bool isNested;
    };
    DenseHashMap<AstLocal*, std::vector<LocalAssignment>> localAssignments{nullptr};
    // Luwu Export Values (rfcs/export-values.md): the names `export function` declared as new locals, checked against the
    // module's classes once every class is known
    std::vector<Name> exportedFunctionNames;
    // Set while parseLocal reads an export's declaration, which reports a missing value through valuelessExports
    bool parsingExport = false;
    bool hasModuleReturn = false;

    std::vector<AstAttr*> scratchAttr;
    std::vector<AstStat*> scratchStat;
    std::vector<AstArray<char>> scratchString;
    std::vector<AstArray<char>> scratchString2;
    std::vector<AstExpr*> scratchExpr;
    std::vector<AstExpr*> scratchExprAux;
    std::vector<AstName> scratchName;
    std::vector<AstName> scratchPackName;
    std::vector<Binding> scratchBinding;
    std::vector<AstLocal*> scratchLocal;
    std::vector<AstTableProp> scratchTableTypeProps;
    std::vector<CstTypeTable::Item> scratchCstTableTypeProps;
    std::vector<AstType*> scratchType;
    std::vector<AstTypeOrPack> scratchTypeOrPack;
    std::vector<AstDeclaredExternTypeProperty> scratchDeclaredClassProps;
    std::vector<AstClassMember> scratchClassDeclarations;
    std::vector<AstClassPrimaryConstructorParamQualifiers> scratchClassParamQualifiers;
    std::vector<AstExprTable::Item> scratchItem;
    std::vector<CstExprTable::Item> scratchCstItem;
    std::vector<AstArgumentName> scratchArgName;
    std::vector<AstQualifierName> scratchQualifierNames;
    std::vector<AstTypeReferenceQualifier> scratchTypeReferenceQualifiers;
    std::vector<AstStatTypeAlias*> scratchTypeDeclarations;
    std::vector<AstClassNestedDeclaration> scratchNestedDeclarations;
    std::vector<AstGenericType*> scratchGenericTypes;
    std::vector<AstGenericTypePack*> scratchGenericTypePacks;
    std::vector<std::optional<AstArgumentName>> scratchOptArgName;
    std::vector<Position> scratchPosition;
    std::vector<Position> scratchPosition2;
    std::vector<AstExprBinary::Op> scratchBinaryOp;
    std::vector<CstAttrList*> scratchCstAttrList;
    std::vector<AstDestructureField> scratchDestructureField;
    std::vector<AstTypeDestructureField> scratchTypeDestructureField;
    std::string scratchData;

    // Luwu Integers (rfcs/integers.md): where a unary minus right before a number literal starts. `-128i8` fits in an
    // i8, and `-5u8` is an error that points at the minus too.
    std::optional<Position> negatedNumberStart;

    CstNodeMap cstNodeMap;

    // Luwu Pattern Matching (rfcs/control-flow/pattern-matching.md): the next block is a `match` statement's arm, which ends where
    // the next arm starts (see parseMatchArmBlock)
    bool nextBlockIsMatchArm = false;
    // Whether that arm is the `else`
    bool nextBlockIsElseArm = false;
    // Whether the statements being parsed are directly in a `case` or `when` arm. A `case` after them is the next arm.
    bool inArmBeforeAnother = false;

    // Luwu Declare Statements (rfcs/declare-statements.md): whether the block being parsed may contain `declare`
    // (the top level, or a `do` block there), and what the next block parseBlockNoScope starts should allow.
    // fileDeclarations holds each global this file declares, so a second declaration of it is an error.
    bool blockAllowsDeclarations = false;
    bool nextBlockAllowsDeclarations = false;
    DenseHashMap<AstName, Location> fileDeclarations{AstName()};
    // The types this file declares, and the ones it defines (aliases, type functions, classes), for checkTypeName.
    DenseHashMap<AstName, Location> fileTypeDeclarations{AstName()};
    DenseHashMap<AstName, Location> fileTypeNames{AstName()};

    // Set while parsing the parameters of a declared function or method, where `name = T` is a parameter of type T that
    // may be left out: its type is `T?`. See DeclaredParameters.
    bool parsingDeclaredParameters = false;
    struct DeclaredParameters
    {
        explicit DeclaredParameters(Parser& parser);
        ~DeclaredParameters();

        Parser& parser;
        bool outer;
    };

    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): attributes a table entry parsed
    // in front of `function`, which belong to the function expression parseSimpleExpr parses next rather than to
    // the entry.
    struct PendingFunctionAttributes
    {
        AstArray<AstAttr*> attributes;
        TempVector<CstAttrList*>* cstAttrLists;
    };
    std::optional<PendingFunctionAttributes> pendingFunctionAttributes;

    // Luwu Declare Statements (rfcs/declare-statements.md) and Luwu Destructuring (rfcs/destructuring.md): a
    // declaration can desugar to several statements, as `declare class Name` does to the class and the global holding it,
    // and a destructuring to one `local` per name. parseStat returns the first, and parseBlockNoScope appends these right
    // after it.
    std::vector<AstStat*> pendingStatements;

    // Luwu Destructuring (rfcs/destructuring.md): parseModulePath is reading the module a type destructuring names
    bool parsingModulePath = false;

    // Luwu Destructuring (rfcs/destructuring.md): every `.{ * }` in the file
    std::vector<AstExprGlobDestructure*> globs;
};

} // namespace Luau
