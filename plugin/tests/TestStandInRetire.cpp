#include "StandInRetire.h"
#include "TestFramework.h"

#include <string>
#include <vector>

using ActorLists::Held;

namespace {
    ActorLists::Check Verdict(Held p_Held, std::string p_Detail = {}) { return { p_Held, std::move(p_Detail) }; }
}

// The game's clear deactivates the stand-in with every entity in its activation registry, then
// deletes the scene's entities in one step: the actor manager (whose destructor takes every actor
// off its lists) and the bricks with the NPCs. The stand-in is deleted right after that step,
// inside the game's clear, like the NPCs. Deleted before it, Deactivate had only queued its
// removal (+0x16dc48); deleted after the whole clear, the render thread crashed on its render
// nodes (2026-12-09 run).
TEST(StandInRetire_DeletesInsideTheGamesClearOnceTheSceneIsDeleted) {
    std::vector<std::string> s_Calls;
    StandInRetire::Clear s_Clear(true);

    s_Clear.SceneDeleted(
        [&] {
            s_Calls.push_back("lists");
            return Verdict(Held::No);
        },
        [&] {
            s_Calls.push_back("delete");
            return true;
        });

    const std::vector<std::string> s_Expected = { "lists", "delete" };
    CHECK(s_Calls == s_Expected);
    CHECK(s_Clear.Finish().outcome == StandInRetire::Outcome::Deleted);
}

// If a list still holds it, deleting would leave that list pointing at freed memory: it is kept,
// and why is told.
TEST(StandInRetire_KeepsAStandInAListStillHolds) {
    bool s_Deleted = false;
    StandInRetire::Clear s_Clear(true);

    s_Clear.SceneDeleted([] { return Verdict(Held::Yes, "enabled, alive"); }, [&] { return s_Deleted = true; });

    const auto s_Result = s_Clear.Finish();
    CHECK(!s_Deleted);
    CHECK(s_Result.outcome == StandInRetire::Outcome::Kept);
    CHECK(s_Result.why == "enabled, alive");
}

// A list that couldn't be read may hold it: deleting on a guess risks the same freed pointer, so
// "can't tell" keeps it (no actor manager, the legacy SDK, an unreadable list).
TEST(StandInRetire_KeepsAStandInItCouldNotCheck) {
    bool s_Deleted = false;
    StandInRetire::Clear s_Clear(true);

    s_Clear.SceneDeleted([] { return Verdict(Held::Unknown, "(couldn't read: spawned)"); }, [&] { return s_Deleted = true; });

    const auto s_Result = s_Clear.Finish();
    CHECK(!s_Deleted);
    CHECK(s_Result.outcome == StandInRetire::Outcome::Kept);
    CHECK(s_Result.why == "(couldn't read: spawned)");
}

// The step was never reached (its call site wasn't found in this game build, or another detour
// skipped the clear): the stand-in is not deleted after the clear instead, which crashes the
// render thread; it is kept, as before.
TEST(StandInRetire_NeverDeletesAfterTheClear) {
    StandInRetire::Clear s_Clear(true);

    const auto s_Result = s_Clear.Finish();
    CHECK(s_Result.outcome == StandInRetire::Outcome::Kept);
    CHECK(!s_Result.why.empty());
}

// Checked and deleted once, however often the step is reached.
TEST(StandInRetire_DeletesOnce) {
    int s_Checks = 0;
    int s_Deletes = 0;
    StandInRetire::Clear s_Clear(true);

    for (int i = 0; i < 2; ++i)
        s_Clear.SceneDeleted(
            [&] {
                ++s_Checks;
                return Verdict(Held::No);
            },
            [&] {
                ++s_Deletes;
                return true;
            });

    CHECK(s_Checks == 1);
    CHECK(s_Deletes == 1);
    CHECK(s_Clear.Finish().outcome == StandInRetire::Outcome::Deleted);
}

// Without a stand-in nothing is checked or deleted, and there is nothing to report.
TEST(StandInRetire_WithoutAStandInNothingIsChecked) {
    bool s_Called = false;
    StandInRetire::Clear s_Clear(false);

    s_Clear.SceneDeleted(
        [&] {
            s_Called = true;
            return Verdict(Held::No);
        },
        [&] { return s_Called = true; });

    CHECK(!s_Called);
    CHECK(s_Clear.Finish().outcome == StandInRetire::Outcome::None);
    CHECK(StandInRetire::Clear(false).Finish().outcome == StandInRetire::Outcome::None);
}

TEST(StandInRetire_ReportsFailedDeletionAsKept) {
    StandInRetire::Clear s_Unavailable(true);
    s_Unavailable.SceneDeleted([] { return Verdict(Held::No); }, [] { return false; });
    CHECK(s_Unavailable.Finish().outcome == StandInRetire::Outcome::Kept);

    StandInRetire::Clear s_Throwing(true);
    try {
        s_Throwing.SceneDeleted([] { return Verdict(Held::No); }, []() -> bool { throw 1; });
    }
    catch (int) {}
    CHECK(s_Throwing.Finish().outcome == StandInRetire::Outcome::Kept);
}
