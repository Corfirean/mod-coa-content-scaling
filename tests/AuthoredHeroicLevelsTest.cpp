/*
 * CoA Universal Content Scaling
 * AuthoredHeroicLevelsTest: Classic five-player Heroic and Mythic dungeons stay level-60 content.
 */

#include "ProgressionRewardResolver.h"
#include "gtest/gtest.h"

TEST(AuthoredHeroicLevelsTest, ClassicDungeonHeroicAndMythicCreaturesKeepTheirLevels)
{
    EXPECT_TRUE(KeepsAuthoredCreatureLevel(ContentEra::Classic, true, 1));
    EXPECT_TRUE(KeepsAuthoredCreatureLevel(ContentEra::Classic, true, 2));
}

TEST(AuthoredHeroicLevelsTest, EverythingElseIsStillCompressed)
{
    EXPECT_FALSE(KeepsAuthoredCreatureLevel(ContentEra::Classic, true, 0));     // normal dungeon
    EXPECT_FALSE(KeepsAuthoredCreatureLevel(ContentEra::Classic, false, 1));    // raid or open world
    EXPECT_FALSE(KeepsAuthoredCreatureLevel(ContentEra::TBC, true, 1));
    EXPECT_FALSE(KeepsAuthoredCreatureLevel(ContentEra::WotLK, true, 1));
}

TEST(AuthoredHeroicLevelsTest, ClassicDungeonHeroicOpensAtItsCreatureLevel)
{
    ProgressionLayout const layout = ProgressionLayout::Create(60, true, true);
    // The access rows of the Heroic difficulties repeat the normal dungeon's minimum (Deadmines: 10).
    EXPECT_EQ(sProgressionRewardResolver->ResolveDungeonEntryMin(
        ContentEra::Classic, ContentTier::DUNGEON_HEROIC, 10, layout), 60);
}

TEST(AuthoredHeroicLevelsTest, OtherDungeonsAndRaidsKeepTheirCompressedEntryLevel)
{
    ProgressionLayout const layout = ProgressionLayout::Create(60, true, true);
    auto const expectUnchanged = [&](ContentEra era, ContentTier tier, uint8 authoredMin)
    {
        EXPECT_EQ(sProgressionRewardResolver->ResolveDungeonEntryMin(era, tier, authoredMin, layout),
            sProgressionRewardResolver->ResolveEffectiveAccessMin(era, tier, authoredMin, layout));
    };
    expectUnchanged(ContentEra::Classic, ContentTier::DUNGEON_NORMAL, 10);
    expectUnchanged(ContentEra::Classic, ContentTier::RAID_MID, 60);
    expectUnchanged(ContentEra::TBC, ContentTier::DUNGEON_HEROIC, 70);
    expectUnchanged(ContentEra::WotLK, ContentTier::DUNGEON_HEROIC, 80);
}

TEST(AuthoredHeroicLevelsTest, StockCap80KeepsAuthoredRequirements)
{
    ProgressionLayout const stock = ProgressionLayout::Create(80, true, true);
    EXPECT_EQ(sProgressionRewardResolver->ResolveDungeonEntryMin(
        ContentEra::Classic, ContentTier::DUNGEON_HEROIC, 10, stock), 10);
}
