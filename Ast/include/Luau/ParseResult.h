// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#pragma once

#include "Luau/Common.h"
#include "Luau/Location.h"
#include "Luau/Lexer.h"
#include "Luau/StringUtils.h"

#include <optional>

namespace Luau
{

class AstStatBlock;
class CstNode;

class ParseError : public std::exception
{
public:
    ParseError(const Location& location, std::string message);

    const char* what() const throw() override;

    const Location& getLocation() const;
    const std::string& getMessage() const;

    // Luwu: a remark on other code the error is about, such as the declaration to move. Analysis reports it as a
    // DiagnosticNote.
    struct Note
    {
        Location location;
        std::string message;
    };

    const std::optional<Note>& getNote() const;
    void setNote(const Location& noteLocation, std::string noteMessage);

    // Luwu: an edit the error's "Did you mean" suggests, for tools to offer as a quick fix. Analysis passes it on in
    // SyntaxError.
    struct Fix
    {
        // What the fix does, leading with the action: "Prefix with 'is'"
        std::string title;
        // The code the fix replaces: empty for an insertion
        Location range;
        std::string replacement;

        bool operator==(const Fix& rhs) const;
    };

    const std::vector<Fix>& getFixes() const;
    void addFix(Fix fix);

    static LUAU_NORETURN void raise(const Location& location, const char* format, ...) LUAU_PRINTF_ATTR(2, 3);

private:
    Location location;
    std::string message;
    std::optional<Note> note;
    std::vector<Fix> fixes;
};

class ParseErrors : public std::exception
{
public:
    ParseErrors(std::vector<ParseError> errors);

    const char* what() const throw() override;

    const std::vector<ParseError>& getErrors() const;

private:
    std::vector<ParseError> errors;
    std::string message;
};

struct HotComment
{
    bool header;
    Location location;
    std::string content;
    // Luwu: a `--@[nolint(...)]` or `--@[lint(...)]` comment, whose content includes its '@'. It turns lints off or on for
    // the statement after it, where Luau and Lua files can't write the attribute.
    bool attribute = false;
};

struct Comment
{
    Lexeme::Type type; // Comment, BlockComment, or BrokenComment
    Location location;
};

using CstNodeMap = DenseHashMap<AstNode*, CstNode*>;

struct ParseResult
{
    AstStatBlock* root;
    size_t lines = 0;

    std::vector<HotComment> hotcomments;
    std::vector<ParseError> errors;

    std::vector<Comment> commentLocations;

    CstNodeMap cstNodeMap{nullptr};

    // Luwu Classes (rfcs/classes): the blocks below the top level that declare classes, traits or enums, in source order
    std::vector<AstStatBlock*> classBlocks;
};

template<typename Node>
struct ParseNodeResult
{
    Node* root;
    size_t lines = 0;

    std::vector<HotComment> hotcomments;
    std::vector<ParseError> errors;

    std::vector<Comment> commentLocations;

    CstNodeMap cstNodeMap{nullptr};
};

inline constexpr const char* kParseNameError = "%error-id%";

} // namespace Luau
