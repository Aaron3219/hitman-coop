#include "TestFramework.h"
#include "coop/Catalogue.h"
#include "coop/StateStream.h"

using namespace coop;
using state::Value;

// The catalogue digest (docs/sync-design.md, 4.1) and the state stream's rules (4.6), one at a
// time. The exhaustive check against two simulated games is in TestStateStreamModel.cpp.

namespace {
std::optional<Value> AppliedTo(const std::vector<std::pair<state::Key, Value>>& p_Applies, state::Key p_Key) {
    std::optional<Value> s_Out;
    for (const auto& [k, v] : p_Applies)
        if (k == p_Key)
            s_Out = v;
    return s_Out;
}
}

// --- Catalogue ----------------------------------------------------------------------------------

TEST(Catalogue_TheDigestIgnoresOrderAndRepeats) {
    using catalogue::Entry;
    const uint64_t a = catalogue::Digest({ { 1, 0 }, { 2, 1 }, { 3, 2 } });
    CHECK(a == catalogue::Digest({ { 3, 2 }, { 1, 0 }, { 2, 1 } }));
    CHECK(a == catalogue::Digest({ { 3, 2 }, { 1, 0 }, { 2, 1 }, { 1, 0 } }));
    CHECK(a != catalogue::Digest({ { 1, 0 }, { 2, 1 }, { 3, 1 } })); // a kind differs
    CHECK(a != catalogue::Digest({ { 1, 0 }, { 2, 1 } }));           // an entry is missing
    CHECK(catalogue::Digest({}) != catalogue::Digest({ { 0, 0 } }));
}

TEST(Catalogue_ABrickIsSyncedOnlyWithTheSameDigestInBothGames) {
    const auto c = catalogue::Compare({ { 10, 1 }, { 20, 2 }, { 30, 3 } }, { { 20, 2 }, { 10, 9 }, { 40, 4 } });
    CHECK(c.synced == std::vector<uint64_t>{ 20 });
    CHECK(c.differing == std::vector<uint64_t>{ 10 });
    CHECK(c.onlyMine == std::vector<uint64_t>{ 30 });
    CHECK(c.onlyTheirs == std::vector<uint64_t>{ 40 });
    CHECK(c.twice.empty());
}

TEST(Catalogue_ABrickIdTwiceInEitherGameIsNotMatched) {
    const auto c = catalogue::Compare({ { 10, 1 }, { 10, 2 }, { 20, 2 }, { 30, 3 } }, { { 10, 1 }, { 20, 2 }, { 20, 2 }, { 30, 3 } });
    CHECK((c.twice == std::vector<uint64_t>{ 10, 20 }) && c.synced == std::vector<uint64_t>{ 30 });
}

namespace {
state::StateMsg One(state::Key p_Key, Value p_Value, uint64_t p_Applied) {
    return { { { p_Key, p_Value } }, p_Applied };
}
}

// --- The host's side ------------------------------------------------------------------------------

// A host past its first snapshot, which every run begins with.
namespace {
struct Host : state::StateHost {
    explicit Host(state::Config p_Config = {}) : StateHost(p_Config) { Tick(-1.0); }
};
}

TEST(StateHost_ChangesOfOneTickGoTogether) {
    Host h;
    h.Changed(1, Value::Bool(true));
    h.Changed(2, Value::Int(3));
    h.GuestApplied(7);
    const auto out = h.Tick(0.0);
    REQUIRE(out.states.size() == 1);
    CHECK(out.states[0].guestApplied == 7 && out.states[0].snapshot == state::StateMsg::Snapshot::No);
    REQUIRE(out.states[0].values.size() == 2);
    CHECK(out.states[0].values[0].first == 1 && out.states[0].values[1].first == 2);

    h.Changed(1, Value::Bool(true)); // unchanged
    CHECK(h.Tick(0.1).states.empty());
    h.Changed(1, Value::Bool(false));
    CHECK(h.Tick(0.2).states.size() == 1);
    h.Changed(1, Value::Bool(true));
    h.Changed(1, Value::Bool(false)); // and back before it was sent
    CHECK(h.Tick(0.3).states.empty());
}

TEST(StateHost_AMessageHoldsOnlySoManyValues) {
    state::Config c;
    c.valuesPerMsg = 2;
    Host h(c);
    for (state::Key k = 1; k <= 5; ++k)
        h.Changed(k, Value::Int(1));
    const auto out = h.Tick(0.0);
    REQUIRE(out.states.size() == 3);
    CHECK(out.states[0].values.size() == 2 && out.states[2].values.size() == 1);
}

TEST(StateHost_ACheckpointEveryHalfSecond) {
    Host h;
    h.GuestApplied(4);
    const auto a = h.Tick(0.0);
    REQUIRE(a.checkpoint);
    CHECK(a.checkpoint->guestApplied == 4);
    CHECK(!h.Tick(0.3).checkpoint);
    CHECK(h.Tick(0.5).checkpoint);
}

// A run begins with every value, in as many parts a tick as the connection has room for. What
// changes meanwhile goes after it, so no older value follows a newer one.
TEST(StateHost_TheSnapshotGoesFirstInParts) {
    state::Config c;
    c.valuesPerMsg = 2;
    state::StateHost h(c);
    for (state::Key k = 1; k <= 5; ++k)
        h.Changed(k, Value::Int(1));
    CHECK(h.Tick(0.0, 0).states.empty()); // no room
    auto out = h.Tick(0.1, 1);
    REQUIRE(out.states.size() == 1);
    CHECK(out.states[0].values.size() == 2 && out.states[0].snapshot == state::StateMsg::Snapshot::Part && !out.checkpoint);
    h.Changed(1, Value::Int(9)); // sent already
    h.Changed(5, Value::Int(9)); // still to come
    out = h.Tick(0.2, 8);
    REQUIRE(out.states.size() == 2);
    CHECK(out.states[1].snapshot == state::StateMsg::Snapshot::Last && !out.checkpoint);
    CHECK(out.states[1].values.back().first == 5 && out.states[1].values.back().second.i == 9);
    out = h.Tick(0.3);
    REQUIRE(out.states.size() == 1);
    CHECK(out.states[0].values.size() == 1 && out.states[0].values[0].first == 1 && out.checkpoint);

    h.StartSnapshot(); // for a guest that knows nothing
    CHECK(h.Tick(0.4).states.size() == 3);
}

TEST(StateHost_ASnapshotOfNothingIsStillSaidToBeDone) {
    state::StateHost h;
    const auto out = h.Tick(0.0);
    REQUIRE(out.states.size() == 1);
    CHECK(out.states[0].values.empty() && out.states[0].snapshot == state::StateMsg::Snapshot::Last);
}

// --- The guest's side -----------------------------------------------------------------------------

TEST(StateGuest_AppliesTheHostsValueWhenItDiffers) {
    state::StateGuest g;
    g.Local(1, Value::Int(0));
    g.OnState(One(1, Value::Int(0), 0));
    CHECK(g.TakeApplies().empty()); // the same already
    g.OnState(One(1, Value::Int(5), 0));
    CHECK(AppliedTo(g.TakeApplies(), 1)->i == 5);
}

TEST(StateGuest_WhatAMessageChangedHereIsKeptUntilTheHostHasAppliedIt) {
    state::StateGuest g;
    g.Local(1, Value::Int(0));
    g.Sent(3);
    g.Local(1, Value::Int(5));
    g.OnState(One(1, Value::Int(4), 2)); // the host's value before it applied our change
    CHECK(g.TakeApplies().empty());

    // The host applied it: its value now reflects ours.
    g.OnState(One(1, Value::Int(5), 3));
    CHECK(g.TakeApplies().empty());
}

TEST(StateGuest_WhatAMessageChangedHereAndNotThereIsTakenBackOnceApplied) {
    state::StateGuest g;
    g.Local(1, Value::Int(0));
    g.OnState(One(1, Value::Int(4), 0));
    g.TakeApplies();
    g.Local(1, Value::Int(4));

    g.Sent(3);
    g.Local(1, Value::Int(5));
    g.OnCheckpoint({ 2 });
    CHECK(g.TakeApplies().empty());
    g.OnCheckpoint({ 3 }); // the host applied message 3 and its value is still 4 (it refused it)
    CHECK(AppliedTo(g.TakeApplies(), 1)->i == 4);
}

TEST(StateGuest_APredictionIsRepairedAtTheSecondCheckpoint) {
    state::StateGuest g;
    g.Local(1, Value::Int(0));
    g.OnState(One(1, Value::Int(0), 0));
    g.Local(1, Value::Int(7)); // a timer of this game's own
    g.OnCheckpoint({ 0 });
    CHECK(g.TakeApplies().empty());
    g.OnCheckpoint({ 0 });
    CHECK(AppliedTo(g.TakeApplies(), 1)->i == 0);
    CHECK(g.Repairs() == 1);
}

TEST(StateGuest_RepairWaitsForTheHostToApplyEverythingSentBefore) {
    state::StateGuest g;
    g.Local(1, Value::Int(0));
    g.OnState(One(1, Value::Int(0), 0));
    g.Sent(1); // an ask the host has not applied yet
    g.Local(1, Value::Int(7));
    g.OnCheckpoint({ 0 });
    g.OnCheckpoint({ 0 });
    CHECK(g.TakeApplies().empty()); // the host may still be about to change it
    g.OnCheckpoint({ 1 });
    g.OnCheckpoint({ 1 });
    CHECK(AppliedTo(g.TakeApplies(), 1)->i == 0);
}

TEST(StateGuest_AKeyStillDifferentAfterThreeRepairsIsContested) {
    state::StateGuest g;
    g.OnState(One(1, Value::Int(0), 0));
    g.TakeApplies();
    for (int i = 0; i < 3; ++i) {
        g.Local(1, Value::Int(9)); // this game writes it again every time
        g.OnCheckpoint({ 0 });
        g.OnCheckpoint({ 0 });
        CHECK(AppliedTo(g.TakeApplies(), 1));
    }
    g.Local(1, Value::Int(9));
    g.OnCheckpoint({ 0 });
    g.OnCheckpoint({ 0 });
    CHECK(g.TakeApplies().empty());
    CHECK(g.Contested(1));
    CHECK(g.ContestedCount() == 1);

    g.Local(1, Value::Int(0)); // equal again: no longer contested once it has stayed so
    g.OnCheckpoint({ 0 });
    CHECK(g.Contested(1));
    for (int i = 0; i < 19; ++i)
        g.OnCheckpoint({ 0 });
    CHECK(!g.Contested(1));
}

// A story value usually changes once on the host. Whatever kept this game from taking it (a scene of its
// own, a machine disabled for a moment) may be over later, so a contested key is tried again, ever more rarely.
TEST(StateGuest_AContestedKeyIsTriedAgainLater) {
    state::StateGuest g;
    g.OnState(One(1, Value::Int(1), 0));
    g.TakeApplies();
    g.Local(1, Value::Int(0)); // this game does not take it
    std::vector<int> s_At;     // the checkpoints it was tried at
    for (int c = 1; c <= 600; ++c) {
        g.OnCheckpoint({ 0 });
        if (AppliedTo(g.TakeApplies(), 1)) {
            s_At.push_back(c);
            g.Local(1, Value::Int(0));
        }
    }
    REQUIRE(s_At.size() >= 7);
    CHECK(s_At[2] <= 6 && g.Contested(1));
    for (size_t i = 3; i < s_At.size(); ++i) {
        CHECK_MSG(s_At[i] - s_At[i - 1] >= 20 && s_At[i] - s_At[i - 1] <= 123, "tried at %d, then at %d", s_At[i - 1], s_At[i]);
        CHECK(i < 5 || s_At[i] - s_At[i - 1] >= s_At[i - 1] - s_At[i - 2]);
    }

    // The cause is gone: the next try holds, and once it has stayed so the dispute is over.
    for (int c = 0; c < 125 && g.Report(1) != state::StateGuest::Compare::Equal; ++c) {
        g.OnCheckpoint({ 0 });
        for (const auto& [k, v] : g.TakeApplies())
            g.Local(k, v);
    }
    CHECK(g.Report(1) == state::StateGuest::Compare::Equal);
    for (int c = 0; c < 20; ++c)
        g.OnCheckpoint({ 0 });
    CHECK(!g.Contested(1) && g.TakeApplies().empty());
}

// The late tries keep to the rule of the others: not over what the host has not caught up with.
TEST(StateGuest_AContestedKeyIsNotTriedOverAChangeOnItsWay) {
    state::StateGuest g;
    g.OnState(One(1, Value::Int(1), 0));
    g.TakeApplies();
    g.Local(1, Value::Int(0));
    while (!g.Contested(1)) {
        g.OnCheckpoint({ 0 });
        if (!g.TakeApplies().empty())
            g.Local(1, Value::Int(0));
    }
    g.Sent(1);
    g.Local(1, Value::Int(2));
    for (int c = 0; c < 100; ++c)
        g.OnCheckpoint({ 0 });
    CHECK(g.TakeApplies().empty());
    g.OnCheckpoint({ 1 });
    CHECK(AppliedTo(g.TakeApplies(), 1)->i == 1);
}

// A key left different by an earlier change of this game's waits like one just changed: what is on its
// way to the host may be about it.
TEST(StateGuest_AKeyStillDifferentFromAnEarlierChangeWaitsToo) {
    state::StateGuest g;
    g.Local(1, Value::Int(0));
    g.OnState(One(1, Value::Int(0), 0));
    g.Sent(1);
    g.Local(1, Value::Int(1));
    g.OnCheckpoint({ 1 }); // applied there, without this change: different, and repaired at the next
    CHECK(g.TakeApplies().empty());
    g.Sent(2);
    g.OnState(One(1, Value::Int(2), 1));
    CHECK(g.TakeApplies().empty());
    g.OnCheckpoint({ 2 });
    CHECK(AppliedTo(g.TakeApplies(), 1)->i == 2);
}

TEST(StateGuest_ASnapshotIsAppliedUnderTheSameRule) {
    state::StateGuest g;
    g.Local(1, Value::Int(0));
    g.Local(2, Value::Int(0));
    g.Sent(5);
    g.Local(2, Value::Int(8));
    g.OnState({ { { 1, Value::Int(1) }, { 2, Value::Int(2) } }, 4, state::StateMsg::Snapshot::Last });
    const auto a = g.TakeApplies();
    CHECK(AppliedTo(a, 1) && AppliedTo(a, 1)->i == 1);
    CHECK(!AppliedTo(a, 2)); // the host has not applied our change to it yet
}

// Found by the exhaustive check: a local change that is not an own output (the wiring of one, a
// timer) is replaced only once the host has applied what this game sent, which may change it.
TEST(StateGuest_APredictionWaitsForTheHostToApplyWhatWasSent) {
    state::StateGuest g;
    g.Local(1, Value::Int(0));
    g.OnState(One(1, Value::Int(0), 0));
    g.Sent(1);                 // an output on another key, whose wiring...
    g.Local(1, Value::Int(7)); // ...wrote this one here too
    g.OnState(One(1, Value::Int(5), 0)); // a change on the host before it applied message 1
    CHECK(g.TakeApplies().empty());
    g.OnCheckpoint({ 1 }); // caught up: the host's value stands at once
    CHECK(AppliedTo(g.TakeApplies(), 1)->i == 5);
}

// Found by the exhaustive check: done and undone at once, a key looks as the host last said, and still
// has two changes on their way. The host's own change from before them is not taken in between.
TEST(StateGuest_AChangeUndoneAtOnceIsStillAChange) {
    state::StateGuest g;
    g.Local(1, Value::Int(0));
    g.OnState(One(1, Value::Int(0), 0));
    g.Sent(1);
    g.Local(1, Value::Int(1));
    g.Sent(2);
    g.Local(1, Value::Int(0));
    g.OnState(One(1, Value::Int(1), 0)); // the host's own deed, before either
    CHECK(g.TakeApplies().empty());
    g.OnState(One(1, Value::Int(0), 2)); // it has done both
    CHECK(g.TakeApplies().empty());
    CHECK(g.Report(1) == state::StateGuest::Compare::Equal);
}

// A value that waited is over once a newer one is applied: what changes here afterwards is a new
// prediction, and repaired at the second checkpoint like any other.
TEST(StateGuest_AValueThatWaitedDoesNotUndoWhatChangesLater) {
    state::StateGuest g;
    g.Local(1, Value::Int(0));
    g.OnState(One(1, Value::Int(0), 0));
    g.Sent(1);
    g.Local(1, Value::Int(7));
    g.OnState(One(1, Value::Int(5), 0)); // waits
    g.OnState(One(1, Value::Int(6), 1)); // the host has caught up: applied
    CHECK(AppliedTo(g.TakeApplies(), 1)->i == 6);
    g.Local(1, Value::Int(9)); // a timer
    g.OnCheckpoint({ 1 });
    CHECK(g.TakeApplies().empty());
    g.OnCheckpoint({ 1 });
    CHECK(AppliedTo(g.TakeApplies(), 1)->i == 6);
}

TEST(StateGuest_ReportsWhetherThisGameHoldsTheHostsValue) {
    using Compare = state::StateGuest::Compare;
    state::StateGuest g;
    for (state::Key k = 1; k <= 3; ++k)
        g.Local(k, Value::Int(0));
    g.OnState(One(1, Value::Int(0), 0));
    g.OnState(One(2, Value::Int(5), 0));
    g.TakeApplies();
    g.Local(2, Value::Int(0)); // the game did not take it
    CHECK(g.Report(1) == Compare::Equal && g.Report(2) == Compare::Different && g.Report(3) == Compare::NotReceived);
}
