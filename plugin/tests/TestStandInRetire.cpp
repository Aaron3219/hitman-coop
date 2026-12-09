#include "StandInRetire.h"
#include "TestFramework.h"

#include <functional>
#include <string>
#include <vector>

// The game's clear deactivates the stand-in with every entity in its activation registry, then
// deletes the scene's entities in one step: the actor manager (whose destructor takes every actor
// off its lists) and the bricks with the NPCs. The stand-in is deleted right after that step,
// inside the game's clear, like the NPCs. Deleted before it, Deactivate had only queued its
// removal (+0x16dc48); deleted after the whole clear, the render thread crashed on its render
// nodes (2026-12-09 run).
TEST(StandInRetire_DeletesInsideTheGamesClearOnceTheSceneIsDeleted) {
    std::vector<std::string> s_Calls;

    const auto s_Result = StandInRetire::AroundClear(
        true,
        [&] { s_Calls.push_back("let go"); },
        [&](const std::function<void()>& p_SceneDeleted) {
            s_Calls.push_back("clear starts");
            s_Calls.push_back("scene deleted");
            p_SceneDeleted();
            s_Calls.push_back("clear ends");
        },
        [&] {
            s_Calls.push_back("lists");
            return std::string();
        },
        [&] { s_Calls.push_back("delete"); });

    CHECK(s_Result.outcome == StandInRetire::Outcome::Deleted);
    const std::vector<std::string> s_Expected = { "let go", "clear starts", "scene deleted", "lists", "delete", "clear ends" };
    CHECK(s_Calls == s_Expected);
}

// If the game's clear left it in a list, deleting would leave that list pointing at freed memory:
// it is kept, and why is told.
TEST(StandInRetire_KeepsAStandInTheClearLeftInAList) {
    bool s_Deleted = false;

    const auto s_Result = StandInRetire::AroundClear(
        true, [] {}, [](const std::function<void()>& p_SceneDeleted) { p_SceneDeleted(); }, [] { return std::string("enabled, alive"); },
        [&] { s_Deleted = true; });

    CHECK(!s_Deleted);
    CHECK(s_Result.outcome == StandInRetire::Outcome::Kept);
    CHECK(s_Result.lists == "enabled, alive");
}

// The step was never reached (its call site wasn't found in this game build): the stand-in is not
// deleted after the clear instead, which crashes the render thread; it is kept, as before.
TEST(StandInRetire_NeverDeletesAfterTheClear) {
    bool s_Deleted = false;

    const auto s_Result = StandInRetire::AroundClear(
        true, [] {}, [](const std::function<void()>&) {}, [] { return std::string(); }, [&] { s_Deleted = true; });

    CHECK(!s_Deleted);
    CHECK(s_Result.outcome == StandInRetire::Outcome::Kept);
    CHECK(!s_Result.lists.empty());
}

// Deleted once, however often the step is reached.
TEST(StandInRetire_DeletesOnce) {
    int s_Deletes = 0;

    const auto s_Result = StandInRetire::AroundClear(
        true, [] {},
        [](const std::function<void()>& p_SceneDeleted) {
            p_SceneDeleted();
            p_SceneDeleted();
        },
        [] { return std::string(); }, [&] { ++s_Deletes; });

    CHECK(s_Deletes == 1);
    CHECK(s_Result.outcome == StandInRetire::Outcome::Deleted);
}

// The game's clear runs exactly once, stand-in or not, and the mod lets go of the rest before it.
TEST(StandInRetire_WithoutAStandInOnlyTheClearRuns) {
    std::vector<std::string> s_Calls;

    const auto s_Result = StandInRetire::AroundClear(
        false,
        [&] { s_Calls.push_back("let go"); },
        [&](const std::function<void()>& p_SceneDeleted) {
            s_Calls.push_back("game clear");
            p_SceneDeleted();
        },
        [&] {
            s_Calls.push_back("lists");
            return std::string();
        },
        [&] { s_Calls.push_back("delete"); });

    CHECK(s_Result.outcome == StandInRetire::Outcome::None);
    const std::vector<std::string> s_Expected = { "let go", "game clear" };
    CHECK(s_Calls == s_Expected);
}
