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
    struct Binding;

    Parser(const char* buffer, std::size_t bufferSize, AstNameTable& names, Allocator& allocator, const ParseOptions& options);

    bool blockFollow(const Lexeme& l);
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
        const AstArray<AstExpr*>& args
    );

    Location getAttributeStartLocation(
        const AstArray<AstAttr*>& attributes,
        const TempVector<CstAttrList*>* cstAttrLists,
        const Location& defaultLocation
    );

    // attrlist = '@[' parattr {',' parattr} ']'
    void parseAttrList(TempVector<AstAttr*>& attributes, TempVector<CstAttrList*>* cstAttrLists);

    // attribute ::= '@' NAME | attrlist
    void parseAttribute_DEPRECATED(TempVector<AstAttr*>& attribute); // TODO: Clip with LuauCstAttr
    void parseAttribute(TempVector<AstAttr*>& attribute);

    // attributes ::= {attribute}
    AstArray<AstAttr*> parseAttributes(TempVector<CstAttrList*>* cstAttrLists = nullptr);

    // `first` followed by `second`, for attributes written on both sides of an access specifier.
    AstArray<AstAttr*> concatAttributes(const AstArray<AstAttr*>& first, const AstArray<AstAttr*>& second);

    // attributes local function Name funcbody
    // attributes function funcname funcbody
    // attributes `declare function' Name`(' [parlist] `)' [`:` Type]
    // declare Name '{' Name ':' attributes `(' [parlist] `)' [`:` Type] '}'
    AstStat* parseAttributeStat();

    // local function Name funcbody |
    // local namelist [`=' explist]
    AstStat* parseLocal(
        const Location start,
        const Position keywordPosition,
        const AstArray<AstAttr*>& attributes,
        bool isConst,
        TempVector<CstAttrList*>* cstAttrLists = nullptr,
        // Luwu Final Bindings (rfcs/final-bindings.md): the declaration starts with `final`; `isConst` is set too
        bool isFinal = false
    );

    // return [explist]
    AstStat* parseReturn();

    // type Name `=' Type
    AstStat* parseTypeAlias(const Location& start, bool exported, Position typeKeywordPosition, const Location& typeKeywordLocation);

    AstStat* parseClassStat(const Location& start, bool exported, const Location& classKeywordLocation);

    // True when the class body is looking at something that reads as a statement rather than a class
    // member, which means the class was never closed. See its definition.
    bool classBodyLooksLikeStatement();

    // Luwu Classes (rfcs/classes): parse a class's primary constructor parameter list, e.g. the
    // `(name: string, age = 0)` of `class Cat(name: string, age = 0)`.
    AstClassPrimaryConstructor* parseClassPrimaryConstructor(const std::optional<Location>& qualifierLocation, AstClassMemberVisibility visibility);

    // Brings a primary constructor's parameters into scope; the caller takes a saveLocals() offset
    // first and passes it to restoreLocals once the expression that needed them has been parsed.
    void pushClassPrimaryConstructorParams(AstClassPrimaryConstructor* primaryConstructor);

    // type function Name ... end
    AstStat* parseTypeFunction(const Location& start, bool exported, Position typeKeywordPosition);

    AstDeclaredExternTypeProperty parseDeclaredExternTypeMethod(const AstArray<AstAttr*>& attributes);
    AstDeclaredExternTypeProperty parseDeclaredExternTypeMethod_DEPRECATED();


    // `declare global' Name: Type |
    // `declare function' Name`(' [parlist] `)' [`:` Type]
    AstStat* parseDeclaration(const Location& start, const AstArray<AstAttr*>& attributes);

    // varlist `=' explist
    AstStat* parseAssignment(AstExpr* initial);

    void replaceForwardDeclaration(const Lexeme& name);
    AstStat* parseExportValue(
        const Location& start,
        const Position keywordPosition,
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
        // Luwu Final Bindings (rfcs/final-bindings.md): `localName` is declared by `final function`
        bool isFinal = false
    );

    // explist ::= {exp `,'} exp
    void parseExprList(TempVector<AstExpr*>& result, TempVector<Position>* commaPositions = nullptr);

    // binding ::= Name [`:` Type] [`=` Default]
    Binding parseBinding(bool isConst = false, bool allowDefault = false);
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
        bool isConst = false
    );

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

    // Returns the variadic annotation, if it exists.
    AstTypePack* parseTypeList(
        TempVector<AstType*>& result,
        TempVector<std::optional<AstArgumentName>>& resultNames,
        TempVector<Position>* commaPositions = nullptr,
        TempVector<Position>* nameColonPositions = nullptr
    );

    AstTypePack* parseOptionalReturnType(Position* returnSpecifierPosition = nullptr);
    AstTypePack* parseReturnType();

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
        AstTypePack* varargAnnotation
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

    // prefixexp -> NAME | '(' expr ')'
    AstExpr* parsePrefixExpr();

    // primaryexp -> prefixexp { `.' NAME | `[' exp `]' | TypeInstantiation | `:' NAME [TypeInstantiation] funcargs | funcargs }
    AstExpr* parsePrimaryExpr(bool asStatement);
    AstExpr* parseIndexExpr(Position start, AstExpr* expr);
    AstExpr* parseMethodCall(Position start, AstExpr* expr);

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

    AstLocal* pushLocal(const Binding& binding, bool isFinal = false);
    void recordLocal(AstLocal* local);

    // Luwu Final Bindings (rfcs/final-bindings.md): see their definitions
    bool declaredInCurrentBlock(const AstLocal* local) const;
    bool hasErrorAt(const Location& location) const;
    void reportSharedName(const Name& name, const char* kind, const Location& other);
    void reportConflictingLocal(const Name& name, bool isFinal);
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
    bool nextLineStartsStatement(bool (*cantContinue)(const Lexeme& afterName));
    bool statementReportedError();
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

    void report(const Location& location, const char* format, va_list args);
    void report(const Location& location, const char* format, ...) LUAU_PRINTF_ATTR(3, 4);
    void addFixToReported(const Location& location, ParseError::Fix fix);
    // Luwu: attaches a fix that writes `replacement` over the code at `range`, titled "Replace 'x' with 'y'", "Insert 'y'" or
    // "Remove 'x'". Removed code takes the spaces around it, and words that would touch are kept apart.
    void addEditToReported(const Location& location, const Location& range, std::string replacement);
    // Luwu: the source code at `location`. It counts lines, so call it only for errors.
    std::string sourceAt(const Location& location) const;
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

        explicit Binding(
            const Name& name,
            AstType* annotation = nullptr,
            Position colonPosition = {0, 0},
            bool isConst = false,
            AstExpr* defaultValue = nullptr
        )
            : name(name)
            , annotation(annotation)
            , colonPosition(colonPosition)
            , isConst(isConst)
            , defaultValue(defaultValue)
        {
        }
    };

    ParseOptions options;

    Lexer lexer;
    Allocator& allocator;

    std::vector<Comment> commentLocations;
    std::vector<HotComment> hotcomments;

    bool hotcommentHeader = true;

    // Luwu: where the statement being parsed starts (see nextLineStartsStatement)
    Position statementStart{0, 0};

    unsigned int recursionCounter;

    AstName nameSelf;
    AstName nameNumber;
    AstName nameError;
    AstName nameNil;

    MatchLexeme endMismatchSuspect;

    // Luwu: `end`s that may be extra, each indented past the opener it closes with the block's code continuing after it
    std::vector<Location> extraEndSuspects;
    // Luwu: in a recovery parse, the `end` to report as extra and skip
    std::optional<Location> extraEnd;

    std::vector<Function> functionStack;
    DenseHashMap<AstName, AstLocal*> localMap;
    std::vector<AstLocal*> localStack;
    DenseHashMap<AstName, AstStatClass*> classesWithinModule{{}};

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

    // Luwu Final Bindings (rfcs/final-bindings.md): final bindings and classes are visible above their declarations, but the
    // code there parses first. Every use of a name is kept, and a declaration goes back over the ones above it.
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
        // Locals declared as `local x`
        DenseHashSet<AstLocal*> withoutValue{nullptr};
    };

    NameUses nameUses;

    void recordNameUse(const AstName& name, AstLocal* declared, AstExpr* expr);

    std::vector<ParseError> parseErrors;
    // Luwu: whether the last report was left out because the error before it is at the same location
    bool skippedReport = false;

    std::vector<unsigned int> matchRecoveryStopOnToken;

    // Luwu: the line of the last "Incomplete statement" error. A word still being typed (`n o` on the way to `n or`)
    // splits into several statements on one line, and only the first is reported.
    std::optional<unsigned> incompleteStatementLine;

    DenseHashMap<AstName, Location> declaredExportBindings;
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
    std::vector<AstGenericType*> scratchGenericTypes;
    std::vector<AstGenericTypePack*> scratchGenericTypePacks;
    std::vector<std::optional<AstArgumentName>> scratchOptArgName;
    std::vector<Position> scratchPosition;
    std::vector<Position> scratchPosition2;
    std::vector<CstAttrList*> scratchCstAttrList;
    std::string scratchData;

    CstNodeMap cstNodeMap;
};

} // namespace Luau
