// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Placement.h"

#include "doctest.h"

using namespace Luau;

TEST_SUITE_BEGIN("Placement");

TEST_CASE("keywords_are_short_for_patterns")
{
    CHECK_EQ(toString(placementOf(PlacementKeyword::Own)), "inherit(own)");
    CHECK_EQ(toString(placementOf(PlacementKeyword::Static)), "inherit(own & classes)");
    CHECK_EQ(toString(placementOf(PlacementKeyword::Shared)), "inherit(own & classes & objects & tags)");
    CHECK(placementOf(PlacementKeyword::None).empty());

    for (PlacementKeyword keyword : {PlacementKeyword::Own, PlacementKeyword::Static, PlacementKeyword::Shared})
    {
        CHECK(keywordOf(placementOf(keyword)) == keyword);
        CHECK(findPlacementKeyword(toString(keyword)) == keyword);
        CHECK(parsePlacement(toString(keyword)) == placementOf(keyword));
    }

    CHECK(keywordOf(PlacementWord::Objects) == PlacementKeyword::None);
    CHECK(keywordOf(PlacementWord::Classes) == PlacementKeyword::None);
}

TEST_CASE("patterns_parse_in_any_order")
{
    CHECK(parsePlacement("inherit(own & classes)") == kStaticPlacement);
    CHECK(parsePlacement("inherit(objects & own & tags & classes)") == kSharedPlacement);
    CHECK(parsePlacement("inherit(traits)") == PlacementWord::Traits);

    for (const char* text : {"", "inherit", "inherit(", "inherit()", "inherit(own", "inherit(own & )", "inherit(own & own)", "inherit(own,classes)", "public"})
        CHECK(parsePlacement(text).empty());
}

TEST_CASE("every_word_round_trips")
{
    Placement all;
    for (PlacementWord word : kPlacementWords)
    {
        const PlacementWord* found = findPlacementWord(toString(word));
        REQUIRE(found);
        CHECK(*found == word);
        CHECK(parsePlacement(toString(Placement(word)).c_str()) == word);
        CHECK(!all.isPlacedOn(word));
        all = all | word;
    }

    CHECK(parsePlacement(toString(all).c_str()) == all);
    CHECK(Placement::fromMemberFlags(all.memberFlags() | LBC_CLASSMEMBER_PRIVATE) == all);
}

// In a class, `own` and `classes` are one place, and in a trait they aren't
TEST_CASE("own_and_classes_are_one_place_in_a_class")
{
    for (Placement written : {Placement(PlacementWord::Own), Placement(PlacementWord::Classes), kStaticPlacement})
    {
        CHECK(written.in(/* inTrait= */ false) == kStaticPlacement);
        CHECK(written.in(/* inTrait= */ true) == written);
        CHECK(written.isValueOnly());
    }

    CHECK(Placement(PlacementWord::Objects).in(/* inTrait= */ false) == PlacementWord::Objects);
    CHECK((PlacementWord::Classes | PlacementWord::Objects).in(/* inTrait= */ false) == kSharedPlacement);
    CHECK((PlacementWord::Classes | PlacementWord::Objects).in(/* inTrait= */ true) != kSharedPlacement);
    CHECK(!Placement(PlacementWord::Classes).isOnDeclaringValue(/* inTrait= */ true));
    CHECK(Placement(PlacementWord::Classes).isOnDeclaringValue(/* inTrait= */ false));
}

TEST_CASE("implementing_classes_get_their_side_of_a_placement")
{
    CHECK(kSharedPlacement.copiedToClass(PlacementWord::Objects) == kSharedPlacement);
    CHECK(Placement(PlacementWord::Classes).copiedToClass(PlacementWord::Objects) == kStaticPlacement);
    CHECK((PlacementWord::Own | PlacementWord::Objects).copiedToClass(PlacementWord::Objects) == PlacementWord::Objects);
    CHECK(kOwnPlacement.copiedToClass(PlacementWord::Objects).empty());
    CHECK(kSharedPlacement.copiedToClass(PlacementWord::Tags) == kSharedPlacement);
    CHECK((PlacementWord::Own | PlacementWord::Tags).copiedToClass(PlacementWord::Tags) == PlacementWord::Tags);
    CHECK(Placement(PlacementWord::Tags).copiedToClass(PlacementWord::Objects).empty());
    CHECK(Placement(PlacementWord::Objects).copiedToClass(PlacementWord::Tags).empty());

    CHECK(kOwnPlacement.isTraitAlone());
    CHECK(Placement(PlacementWord::Traits).isTraitAlone());
    CHECK(!kStaticPlacement.isTraitAlone());

    CHECK(Placement(PlacementWord::Objects).ofScopedField() == PlacementWord::Objects);
    CHECK(Placement(PlacementWord::Classes).ofScopedField() == kStaticPlacement);
    CHECK((PlacementWord::Classes | PlacementWord::Objects).ofScopedField() == kSharedPlacement);
    CHECK(kOwnPlacement.ofScopedField() == kOwnPlacement);
}

TEST_SUITE_END();
