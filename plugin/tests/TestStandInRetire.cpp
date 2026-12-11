#include "StandInRetire.h"
#include "TestFramework.h"

#include <vector>

// The game's clear deactivates the stand-in with every entity in its activation registry, then
// deletes the scene's entities in one step, including the bricks with the NPCs. The stand-in is
// deleted right after that step, inside the game's clear, like the NPCs. Deleted before it,
// Deactivate had only queued its removal (+0x16dc48); deleted after the whole clear, the render
// thread crashed on its render
// nodes (2026-12-09 run).
TEST(StandInRetire_DeletesInsideTheGamesClearOnceTheSceneIsDeleted) {
    std::vector<std::string> s_Calls;
    StandInRetire::Clear s_Clear(true);

    s_Clear.SceneDeleted([&] {
        s_Calls.push_back("delete");
        return true;
    });

    const std::vector<std::string> s_Expected = { "delete" };
    CHECK(s_Calls == s_Expected);
    CHECK(s_Clear.Finish().outcome == StandInRetire::Outcome::Deleted);
}

// A stand-in kept through a scene clear crashed the next load of its mission (RC-E), and nothing
// after the clear can delete it safely. So one the mod could not delete inside the clear is never
// spawned: the partner is then shown by marker and radar dot only.
TEST(StandInRetire_AStandInThatCouldNotBeDeletedIsNotSpawned) {
    CHECK(StandInRetire::SpawnBlocker(true, true).empty());

    const std::string s_NoHook = StandInRetire::SpawnBlocker(false, true);
    const std::string s_NoDelete = StandInRetire::SpawnBlocker(true, false);
    CHECK(!s_NoHook.empty());
    CHECK(!s_NoDelete.empty());
    CHECK(s_NoHook != s_NoDelete);

    // Both missing: the hook is named, since without it the delete is never reached.
    CHECK(StandInRetire::SpawnBlocker(false, false) == s_NoHook);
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

// Deleted once, however often the step is reached.
TEST(StandInRetire_DeletesOnce) {
    int s_Deletes = 0;
    StandInRetire::Clear s_Clear(true);

    for (int i = 0; i < 2; ++i)
        s_Clear.SceneDeleted([&] {
            ++s_Deletes;
            return true;
        });

    CHECK(s_Deletes == 1);
    CHECK(s_Clear.Finish().outcome == StandInRetire::Outcome::Deleted);
}

// Without a stand-in nothing is deleted, and there is nothing to report.
TEST(StandInRetire_WithoutAStandInNothingIsDeleted) {
    bool s_Called = false;
    StandInRetire::Clear s_Clear(false);

    s_Clear.SceneDeleted([&] { return s_Called = true; });

    CHECK(!s_Called);
    CHECK(s_Clear.Finish().outcome == StandInRetire::Outcome::None);
    CHECK(StandInRetire::Clear(false).Finish().outcome == StandInRetire::Outcome::None);
}

TEST(StandInRetire_ReportsFailedDeletionAsKept) {
    StandInRetire::Clear s_Unavailable(true);
    s_Unavailable.SceneDeleted([] { return false; });
    CHECK(s_Unavailable.Finish().outcome == StandInRetire::Outcome::Kept);

    StandInRetire::Clear s_Throwing(true);
    try {
        s_Throwing.SceneDeleted([]() -> bool { throw 1; });
    }
    catch (int) {}
    CHECK(s_Throwing.Finish().outcome == StandInRetire::Outcome::Kept);
}
