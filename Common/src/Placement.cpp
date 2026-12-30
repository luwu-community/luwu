// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Placement.h"

#include <string.h>

namespace Luau
{

#define X(word, text, bit) | (bit)
static_assert((0 LUWU_PLACEMENT_WORDS(X)) == LBC_CLASSMEMBER_PLACEMENT, "LBC_CLASSMEMBER_PLACEMENT has the bit of every placement word");
#undef X

Placement Placement::copiedToClass(PlacementWord instances) const
{
    const Placement everyReader = Placement(PlacementWord::Classes) | instances;
    const Placement readers = among(everyReader);
    return readers == everyReader ? kSharedPlacement : readers.in(/* inTrait= */ false);
}

Placement Placement::ofScopedField() const
{
    if (!isOnValue())
        return PlacementWord::Objects;
    if (!isValueOnly())
        return kSharedPlacement;

    return isTraitAlone() ? kOwnPlacement : kStaticPlacement;
}

const char* toString(PlacementWord word)
{
    switch (word)
    {
#define X(word, text, bit) \
    case PlacementWord::word: \
        return text;
        LUWU_PLACEMENT_WORDS(X)
#undef X
    }

    return nullptr;
}

const char* toString(PlacementKeyword keyword)
{
    switch (keyword)
    {
    case PlacementKeyword::Shared:
        return "shared";
    case PlacementKeyword::Static:
        return "static";
    case PlacementKeyword::Own:
        return "own";
    case PlacementKeyword::None:
        break;
    }

    return nullptr;
}

Placement placementOf(PlacementKeyword keyword)
{
    switch (keyword)
    {
    case PlacementKeyword::Shared:
        return kSharedPlacement;
    case PlacementKeyword::Static:
        return kStaticPlacement;
    case PlacementKeyword::Own:
        return kOwnPlacement;
    case PlacementKeyword::None:
        break;
    }

    return Placement();
}

static const PlacementKeyword kPlacementKeywords[] = {PlacementKeyword::Shared, PlacementKeyword::Static, PlacementKeyword::Own};

PlacementKeyword keywordOf(Placement placement)
{
    for (PlacementKeyword keyword : kPlacementKeywords)
        if (placementOf(keyword) == placement)
            return keyword;

    return PlacementKeyword::None;
}

PlacementKeyword findPlacementKeyword(const char* text)
{
    for (PlacementKeyword keyword : kPlacementKeywords)
        if (strcmp(toString(keyword), text) == 0)
            return keyword;

    return PlacementKeyword::None;
}

const PlacementWord* findPlacementWord(const char* text)
{
    for (const PlacementWord& word : kPlacementWords)
        if (strcmp(toString(word), text) == 0)
            return &word;

    return nullptr;
}

std::string toString(Placement placement)
{
    std::string words;
    for (PlacementWord word : kPlacementWords)
    {
        if (!placement.isPlacedOn(word))
            continue;

        words += words.empty() ? "" : " & ";
        words += toString(word);
    }

    return "inherit(" + words + ")";
}

Placement parsePlacement(const char* text)
{
    PlacementKeyword keyword = findPlacementKeyword(text);
    if (keyword != PlacementKeyword::None)
        return placementOf(keyword);

    const std::string prefix = "inherit(";
    const std::string separator = " & ";
    std::string rest = text;
    if (rest.compare(0, prefix.size(), prefix) != 0 || rest.back() != ')')
        return Placement();

    rest = rest.substr(prefix.size(), rest.size() - prefix.size() - 1) + separator;

    Placement placement;
    for (size_t start = 0, end; start < rest.size(); start = end + separator.size())
    {
        end = rest.find(separator, start);
        const PlacementWord* word = end == std::string::npos ? nullptr : findPlacementWord(rest.substr(start, end - start).c_str());
        if (!word || placement.isPlacedOn(*word))
            return Placement();

        placement = placement | *word;
    }

    return placement;
}

} // namespace Luau
