#include "GlowSettings.h"
#include "TestFramework.h"

#include <algorithm>
#include <vector>

namespace {
    int s_Objects[16];
    const void* Entity(int p_Index) { return &s_Objects[p_Index]; }

    const GlowSettings::Part c_A { Entity(0), 0xA1 };
    const GlowSettings::Part c_B { Entity(1), 0xB1 };
    const GlowSettings::Part c_C { Entity(2), 0xC1 };

    bool Searches(const GlowSettings::Plan& p_Plan, const GlowSettings::Part& p_Part) {
        return std::ranges::find(p_Plan.search, p_Part) != p_Plan.search.end();
    }

    // A scene with parts A and B, its first check done and one render settings entity found in A.
    GlowSettings::Cache Settled(double p_Now) {
        GlowSettings::Cache s_Cache;
        s_Cache.Update(p_Now, { c_A, c_B });
        s_Cache.Add({ Entity(10), 0x10, c_A, false });
        return s_Cache;
    }
}

TEST(GlowSettings_FirstCheckSearchesTheWholeScene) {
    GlowSettings::Cache s_Cache;
    CHECK(s_Cache.Due(0.0));
    const GlowSettings::Plan s_Plan = s_Cache.Update(5.0, { c_A, c_B });
    CHECK(s_Plan.search.size() == 2);
    CHECK(Searches(s_Plan, c_A) && Searches(s_Plan, c_B));
    CHECK(s_Plan.searchManager);
    CHECK(s_Plan.apply);
    CHECK(!s_Cache.Due(5.5));
}

TEST(GlowSettings_SteadyStateNeverSearchesAndRecoloursEvery20Seconds) {
    // The hitch: the whole scene was searched again every 20 s. Once found, nothing is searched
    // while the scene's parts stay the same; the ones found are recoloured every 20 s.
    GlowSettings::Cache s_Cache = Settled(10.0);
    int s_Searches = 0, s_Applies = 0;

    for (double s_Now = 10.0; s_Now <= 400.0; s_Now += 1.0 / 60.0) {
        if (!s_Cache.Due(s_Now))
            continue;

        const GlowSettings::Plan s_Plan = s_Cache.Update(s_Now, { c_A, c_B });
        s_Searches += s_Plan.Searches();
        s_Applies += s_Plan.apply;
    }

    CHECK_MSG(s_Searches == 0, "%d searches", s_Searches);
    CHECK_MSG(s_Applies >= 19 && s_Applies <= 20, "%d recolours", s_Applies);
    CHECK(s_Cache.Entries().size() == 1);
}

TEST(GlowSettings_APartLoadedLaterIsSearchedAlone) {
    GlowSettings::Cache s_Cache = Settled(10.0);
    const GlowSettings::Plan s_Plan = s_Cache.Update(30.0, { c_A, c_B, c_C });
    CHECK(s_Plan.search.size() == 1 && Searches(s_Plan, c_C));
    CHECK(s_Plan.searchManager); // its entities may be listed by the entity manager too
    CHECK(s_Plan.apply);
    CHECK(s_Plan.removed == 0);
    CHECK(s_Cache.Entries().size() == 1);
    CHECK(!s_Cache.Update(31.0, { c_A, c_B, c_C }).Searches());
}

TEST(GlowSettings_APartUnloadedTakesItsEntitiesAndTheManagersWithIt) {
    GlowSettings::Cache s_Cache = Settled(10.0);
    s_Cache.Add({ Entity(11), 0x11, c_B, false });
    s_Cache.Add({ Entity(12), 0x1234, {}, true });
    const GlowSettings::Plan s_Plan = s_Cache.Update(11.0, { c_A });
    CHECK(s_Plan.removed == 1);
    CHECK(s_Plan.search.empty());
    CHECK(s_Plan.searchManager); // listed again, without what went with the part
    CHECK(s_Plan.apply);
    REQUIRE(s_Cache.Entries().size() == 1);
    CHECK(s_Cache.Entries()[0].entity == Entity(10));
}

TEST(GlowSettings_APartLoadedAgainElsewhereIsSearchedAgain) {
    GlowSettings::Cache s_Cache = Settled(10.0);
    const GlowSettings::Part s_Moved { Entity(3), c_A.key };
    const GlowSettings::Plan s_Plan = s_Cache.Update(11.0, { s_Moved, c_B });
    CHECK(s_Plan.removed == 1);
    CHECK(s_Plan.search.size() == 1 && Searches(s_Plan, s_Moved));
    CHECK(s_Cache.Entries().empty());
}

TEST(GlowSettings_NothingFoundIsRetriedAFewTimesThenLeft) {
    GlowSettings::Cache s_Cache;
    std::vector<double> s_Full;

    for (double s_Now = 0.0; s_Now <= 600.0; s_Now += 1.0 / 60.0) {
        if (!s_Cache.Due(s_Now))
            continue;

        const GlowSettings::Plan s_Plan = s_Cache.Update(s_Now, { c_A, c_B });

        if (s_Plan.search.size() == 2)
            s_Full.push_back(s_Now);
    }

    CHECK_MSG(s_Full.size() == 1 + GlowSettings::Cache::c_Retries, "%zu searches", s_Full.size());
    REQUIRE(!s_Full.empty());
    CHECK_MSG(s_Full.back() < 120.0, "the last at %.0f s", s_Full.back());

    // A part loaded later is still searched, retries or not.
    const GlowSettings::Plan s_Plan = s_Cache.Update(601.0, { c_A, c_B, c_C });
    CHECK(s_Plan.search.size() == 1 && Searches(s_Plan, c_C));
}

TEST(GlowSettings_FoundOnARetryStopsTheRetries) {
    GlowSettings::Cache s_Cache;
    s_Cache.Update(0.0, { c_A });
    CHECK(!s_Cache.Update(1.0, { c_A }).Searches());
    CHECK(s_Cache.Update(GlowSettings::Cache::c_FirstRetry, { c_A }).Searches());
    s_Cache.Add({ Entity(10), 0x10, c_A, false });
    int s_Searches = 0;

    for (double s_Now = 4.0; s_Now <= 300.0; s_Now += 1.0)
        s_Searches += s_Cache.Update(s_Now, { c_A }).Searches();

    CHECK_MSG(s_Searches == 0, "%d searches", s_Searches);
}

TEST(GlowSettings_ASearchOfTheEntityListFindsItsEntriesAgain) {
    // That search may find the list can't be looked up by id (after Update): none found in it
    // before may be left, unchecked, to be recoloured (one may have been deleted since).
    GlowSettings::Cache s_Cache = Settled(10.0);
    s_Cache.Add({ Entity(12), 0x1234, {}, true });
    CHECK(!s_Cache.Update(11.0, { c_A, c_B }).searchManager);
    CHECK(s_Cache.Entries().size() == 2); // kept while the list isn't searched

    const GlowSettings::Plan s_Plan = s_Cache.Update(12.0, { c_A, c_B, c_C }); // a part loaded
    CHECK(s_Plan.searchManager);
    REQUIRE(s_Cache.Entries().size() == 1);
    CHECK(!s_Cache.Entries()[0].fromManager);

    s_Cache.Add({ Entity(12), 0x1234, {}, true });
    s_Cache.SearchAll();
    CHECK(s_Cache.Update(13.0, { c_A, c_B, c_C }).searchManager);
    CHECK(s_Cache.Entries().size() == 1);
}

TEST(GlowSettings_ReplacingAManagerEntryTriggersOnlyAManagerSearch) {
    GlowSettings::Cache s_Cache = Settled(10.0);
    s_Cache.Add({ Entity(12), 0x1234, {}, true });
    s_Cache.Drop(Entity(12));

    const auto s_Plan = s_Cache.Update(11.0, { c_A, c_B }, 100);
    CHECK(s_Plan.search.empty() && s_Plan.searchManager && s_Plan.apply);
    s_Cache.Add({ Entity(13), 0x1234, {}, true });
    CHECK(!s_Cache.Update(12.0, { c_A, c_B }, 100).Searches());
}

TEST(GlowSettings_LateManagerChangesCanFillAnEmptyCache) {
    GlowSettings::Cache s_Cache;
    for (double s_Now = 0.0; s_Now <= 200.0; ++s_Now)
        s_Cache.Update(s_Now, { c_A }, 100);

    const auto s_Plan = s_Cache.Update(201.0, { c_A }, 101);
    CHECK(s_Plan.search.empty() && s_Plan.searchManager && s_Plan.apply);
    CHECK(!s_Cache.Update(202.0, { c_A }, 102).Searches());
}

TEST(GlowSettings_LateManagerChangesAreFoundAlongsideAPartEntry) {
    GlowSettings::Cache s_Cache;
    s_Cache.Update(0.0, { c_A }, 100);
    s_Cache.Add({ Entity(10), 0x10, c_A, false });

    CHECK(!s_Cache.Update(19.0, { c_A }, 101).Searches());
    const auto s_Plan = s_Cache.Update(20.0, { c_A }, 101);
    CHECK(s_Plan.search.empty() && s_Plan.searchManager && s_Plan.apply);
    REQUIRE(s_Cache.Entries().size() == 1);
    CHECK(s_Cache.Entries()[0].entity == Entity(10));

    s_Cache.Add({ Entity(12), 0x1012, {}, true });
    CHECK(!s_Cache.Update(21.0, { c_A }, 102).Searches());
}

TEST(GlowSettings_OneEntryPerEntity) {
    GlowSettings::Cache s_Cache = Settled(10.0);
    CHECK(!s_Cache.Add({ Entity(10), 0x9999, {}, true }));
    CHECK(s_Cache.Add({ Entity(11), 0x11, c_B, false }));
    CHECK(s_Cache.Entries().size() == 2);
    CHECK(!s_Cache.Add({ nullptr, 0, c_B, false }));
    CHECK(s_Cache.Entries().size() == 2);
}

TEST(GlowSettings_DropForgetsAnEntity) {
    GlowSettings::Cache s_Cache = Settled(10.0);
    s_Cache.Add({ Entity(11), 0x11, c_B, false });
    s_Cache.Drop(Entity(10));
    REQUIRE(s_Cache.Entries().size() == 1);
    CHECK(s_Cache.Entries()[0].entity == Entity(11));
}

TEST(GlowSettings_ANewColourIsAppliedOnTheNextFrameWithoutASearch) {
    GlowSettings::Cache s_Cache = Settled(10.0);
    CHECK(!s_Cache.Update(11.0, { c_A, c_B }).apply);
    s_Cache.ApplyNow();
    CHECK(s_Cache.Due(11.1));
    const GlowSettings::Plan s_Plan = s_Cache.Update(11.1, { c_A, c_B });
    CHECK(s_Plan.apply);
    CHECK(!s_Plan.Searches());
    CHECK(!s_Cache.Update(12.1, { c_A, c_B }).apply);
}

TEST(GlowSettings_AWholeSceneSearchOnRequestFirstForgetsWhatUnloaded) {
    // The test channel's search goes through Update like any check: nothing from a part unloaded
    // since the last check is left to be recoloured (its entities are freed).
    GlowSettings::Cache s_Cache = Settled(10.0);
    s_Cache.Add({ Entity(11), 0x11, c_B, false });
    s_Cache.Add({ Entity(12), 0x1234, {}, true });
    s_Cache.SearchAll();
    CHECK(s_Cache.Due(10.5));
    const GlowSettings::Plan s_Plan = s_Cache.Update(10.5, { c_A });
    CHECK(s_Plan.removed == 1);
    CHECK(s_Plan.search.size() == 1 && Searches(s_Plan, c_A));
    CHECK(s_Plan.searchManager);
    CHECK(s_Plan.apply);
    REQUIRE(s_Cache.Entries().size() == 1);
    CHECK(s_Cache.Entries()[0].entity == Entity(10));
    CHECK(!s_Cache.Update(11.5, { c_A }).Searches()); // asked for once
}

TEST(GlowSettings_ASearchOnRequestLeavesTheRetriesAlone) {
    GlowSettings::Cache s_Cache;
    s_Cache.Update(0.0, { c_A });
    s_Cache.SearchAll();
    CHECK(s_Cache.Update(1.0, { c_A }).search.size() == 1);
    CHECK(!s_Cache.Update(2.0, { c_A }).Searches());
    CHECK(s_Cache.Update(GlowSettings::Cache::c_FirstRetry, { c_A }).search.size() == 1);
}

TEST(GlowSettings_ANewSceneStartsOver) {
    GlowSettings::Cache s_Cache = Settled(10.0);
    s_Cache.Clear();
    CHECK(s_Cache.Entries().empty());
    CHECK(s_Cache.Due(0.0));
    const GlowSettings::Plan s_Plan = s_Cache.Update(1.0, { c_A, c_B });
    CHECK(s_Plan.search.size() == 2 && s_Plan.searchManager);
}

TEST(GlowSettings_ManagerEntriesThatCantBeLookedUpAreListedAgainBeforeEachRecolour) {
    GlowSettings::Cache s_Cache = Settled(10.0);
    s_Cache.Add({ Entity(12), 0x1234, {}, true });
    s_Cache.ManagerUncheckable();
    int s_ManagerSearches = 0, s_Applies = 0;

    for (double s_Now = 11.0; s_Now <= 100.0; s_Now += 1.0) {
        const GlowSettings::Plan s_Plan = s_Cache.Update(s_Now, { c_A, c_B });
        CHECK(s_Plan.search.empty());
        CHECK(s_Plan.searchManager == s_Plan.apply);

        if (s_Plan.apply) {
            ++s_Applies;
            CHECK(s_Cache.Entries().size() == 1); // only the part's: the manager's are found again
            s_Cache.Add({ Entity(12), 0x1234, {}, true });
        }

        s_ManagerSearches += s_Plan.searchManager;
    }

    CHECK(s_Applies == 4);
    CHECK(s_ManagerSearches == 4);
}

TEST(GlowSettings_UncheckableManagerCostsNothingWithoutManagerEntries) {
    GlowSettings::Cache s_Cache = Settled(10.0);
    s_Cache.ManagerUncheckable();
    int s_Searches = 0;

    for (double s_Now = 11.0; s_Now <= 100.0; s_Now += 1.0)
        s_Searches += s_Cache.Update(s_Now, { c_A, c_B }).Searches();

    CHECK(s_Searches == 0);
}

TEST(GlowSettings_TypeMemoAsksOncePerType) {
    GlowSettings::TypeMemo s_Memo;
    int s_Asked = 0;
    auto s_Ask = [&](bool p_Answer) {
        return [&s_Asked, p_Answer] {
            ++s_Asked;
            return p_Answer;
        };
    };

    CHECK(s_Memo.Carries(Entity(0), s_Ask(true)));
    CHECK(s_Memo.Carries(Entity(0), s_Ask(false))); // the first answer stands
    CHECK(!s_Memo.Carries(Entity(1), s_Ask(false)));
    CHECK(!s_Memo.Carries(Entity(1), s_Ask(true)));
    CHECK(s_Asked == 2);
    CHECK(!s_Memo.Carries(nullptr, s_Ask(true))); // no type, nothing asked
    CHECK(s_Asked == 2);
    CHECK(s_Memo.Types() == 2);
}
