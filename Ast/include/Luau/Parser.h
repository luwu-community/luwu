// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Ast.h"
#include "Luau/Lexer.h"
#include "Luau/ParseOptions.h"
#include "Luau/ParseResult.h"
#include "Luau/DenseHash.h"
#include "Luau/Common.h"
#include "Luau/Cst.h"

#include <initializer_list>
#include <optional>
#include <tuple>
#include <vector>

namespace Luau
{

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
    };

    Rank rank;
    const char* text;
    Location location;
};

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

    Parser(const char* buffer, std::size_t bufferSize, AstNameTable& names, Allocator& allocator, const ParseOptions& options);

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

    AstStatBlock* parseBlockNoScope();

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

    // return [explist]
    AstStat* parseReturn();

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

    // binding ::= Name [`:` Type] [`=` Default]
    // `allowAttributes` is set for parameter lists only; a `local` or `for` binding cannot carry
    // attributes (an attribute on a local goes above the `local` keyword, on the statement).
    Binding parseBinding(bool isConst = false, bool allowDefault = false, bool allowAttributes = false);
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

    struct BinaryOpPriority
    {
        unsigned char left, right;
    };

    std::optional<AstExprUnary::Op> checkUnaryConfusables();
    std::optional<AstExprBinary::Op> checkBinaryConfusables(const BinaryOpPriority binaryPriority[], unsigned int limit);

    // subexpr -> (asexp | unop subexpr) { binop subexpr }
    // where `binop' is any binary operator with a priority higher than `limit'
    AstExpr* parseExpr(unsigned int limit = 0);

    // NAME
    AstExpr* parseNameExpr(const char* context = nullptr);
    AstExpr* nameExpr(const Name& name);
    AstExpr* selfClassExpr(const Location& location);
    std::string printedQualifier(AstExpr* qualifier);

    // prefixexp -> NAME | '(' expr ')'
    AstExpr* parsePrefixExpr();

    // primaryexp -> prefixexp { `.' NAME | `[' exp `]' | TypeInstantiation | `:' NAME [TypeInstantiation] funcargs | funcargs }
    AstExpr* parsePrimaryExpr(bool asStatement);
    AstExpr* parseIndexExpr(Position start, AstExpr* expr);
    AstExpr* parseMethodCall(Position start, AstExpr* expr);
    AstExpr* parseQualifiedTraitPath(Position start, AstExpr* object, AstExpr*& trait, bool& selfQualified);

    // asexp -> simpleexp [`::' Type]
    AstExpr* parseAssertionExpr();

    // simpleexp -> NUMBER | STRING | NIL | true | false | ... | constructor | [attributes] FUNCTION body | primaryexp
    AstExpr* parseSimpleExpr();

    AstExpr* parseAttributedFunction(const Location& start);

    std::tuple<AstArray<AstExpr*>, Location, Location> parseCallList(TempVector<Position>* commaPositions, Position* closeParenPosition = nullptr);
    // args ::=  `(' [explist] `)' | tableconstructor | String
    AstExpr* parseFunctionArgs(AstExpr* func, bool self);

    CstExprTable::Separator tableSeparator();

    // tableconstructor ::= `{' [fieldlist] `}'
    // fieldlist ::= field {fieldsep field} [fieldsep]
    // field ::= `[' exp `]' `=' exp | Name `=' exp | exp
    // fieldsep ::= `,' | `;'
    AstExpr* parseTableConstructor();

    // TODO: Add grammar rules here?
    AstExpr* parseIfElseExpr();

    // Luwu try expressions
    bool tryExpressionFollows();
    AstExpr* parseTryExpr();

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
    bool statementReportedError();
    bool startsUnexportableStatement();
    AstExpr* unfinishedIfElseExpr(
        const Location& start,
        AstExpr* condition,
        size_t errorsBefore,
        const char* keyword,
        bool hasThen,
        AstExpr* trueExpr = nullptr,
        std::optional<Location> thenLocation = std::nullopt
    );
    bool expectAndConsumeFailWithLookahead(Lexeme::Type type, const char* context);
    void expectAndConsumeFail(Lexeme::Type type, const char* context);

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

    ParseOptions options;

    Lexer lexer;
    Allocator& allocator;
    // Luwu Attributes (rfcs/attributes-for-types-variables-fields-classes.md): for the parser over a `--@[...]` comment
    AstNameTable& names;

    std::vector<Comment> commentLocations;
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

    AstName nameSelf;
    AstName nameSelfClass;
    AstName nameOf;
    AstName nameNumber;
    AstName nameAny;
    AstName nameError;
    AstName nameNil;
    AstName nameClass;
    AstName nameTrait;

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
    std::vector<CstAttrList*> scratchCstAttrList;
    std::string scratchData;

    // Luwu Integers (rfcs/integers.md): where a unary minus right before a number literal starts. `-128i8` fits in an
    // i8, and `-5u8` is an error that points at the minus too.
    std::optional<Position> negatedNumberStart;

    CstNodeMap cstNodeMap;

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

    // Luwu Declare Statements (rfcs/declare-statements.md): a declaration can desugar to several statements, as
    // `declare Name: class type Name(...)` does to the class and the global holding it. parseStat returns the first, and
    // parseBlockNoScope appends these right after it.
    std::vector<AstStat*> pendingStatements;

};

} // namespace Luau
