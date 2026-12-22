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

namespace {
constexpr int c_Moment = state::Config {}.ownCheckpoints; // how long the host has to come to a change of the guest's

// The first value of a key, equal in both games, and long enough ago that a change of this game's is its own.
void Joined(state::StateGuest& g, state::Key p_Key, int64_t p_Value) {
    g.Local(p_Key, Value::Int(p_Value));
    g.OnState({ { { p_Key, Value::Int(p_Value) } }, 0 });
    for (int c = 0; c < state::Config {}.hostMovedCheckpoints; ++c)
        g.OnCheckpoint({ 0 });
}

// Checkpoints that acknowledge p_Applied, until one makes the guest apply something or offer it; how many it took.
int Checkpoints(state::StateGuest& g, uint64_t p_Applied, std::vector<std::pair<state::Key, Value>>& p_Applies, std::vector<state::Offer>& p_Offers, int p_Most = 50) {
    for (int c = 1; c <= p_Most; ++c) {
        g.OnCheckpoint({ p_Applied });
        p_Applies = g.TakeApplies();
        p_Offers = g.TakeOffers();
        if (!p_Applies.empty() || !p_Offers.empty())
            return c;
    }
    return 0;
}
}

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

TEST(StateGuest_WhatAMessageChangedHereAndNotThereIsOfferedOnceApplied) {
    state::StateGuest g;
    Joined(g, 1, 0);
    g.Sent(3);
    g.Local(1, Value::Int(5));
    std::vector<std::pair<state::Key, Value>> a;
    std::vector<state::Offer> o;
    CHECK(Checkpoints(g, 2, a, o) == 0); // not before the host has applied message 3
    CHECK(Checkpoints(g, 3, a, o) == c_Moment && a.empty()); // it has, and its value is still 0
    REQUIRE(o.size() == 1);
    CHECK(o[0].key == 1 && o[0].value.i == 5 && o[0].base.i == 0);
}

// A change of this game's own that no message told of: the host has a moment to come to it, then it is offered.
TEST(StateGuest_WhatOnlyThisGameDidIsOffered) {
    for (const int s_How : { 0, 1, 2 }) { // the host takes it, does not take it, has moved on meanwhile
        state::StateGuest g;
        Joined(g, 1, 0);
        g.Local(1, Value::Int(7));
        std::vector<std::pair<state::Key, Value>> a;
        std::vector<state::Offer> o;
        CHECK(Checkpoints(g, 0, a, o) == c_Moment && a.empty());
        REQUIRE(o.size() == 1);
        CHECK(o[0].value.i == 7 && o[0].base.i == 0);
        g.Sent(1); // the offer is a message of its own
        CHECK(Checkpoints(g, 0, a, o) == 0); // nothing more until the host has answered
        if (s_How == 0) {
            g.OnState(One(1, Value::Int(7), 1));
            CHECK(Checkpoints(g, 1, a, o) == 0 && g.Report(1) == state::StateGuest::Compare::Equal);
            continue;
        }
        if (s_How == 2)
            g.OnState(One(1, Value::Int(3), 0));
        CHECK(Checkpoints(g, 1, a, o) == 1 && o.empty());
        CHECK(AppliedTo(a, 1)->i == (s_How == 2 ? 3 : 0));
    }
}

TEST(StateGuest_AHostThatComesToItByItselfIsOfferedNothing) {
    state::StateGuest g;
    g.Local(1, Value::Int(0));
    g.OnState(One(1, Value::Int(0), 0));
    g.Local(1, Value::Int(2)); // this game's copy of a scene is two stages ahead
    g.OnCheckpoint({ 0 });
    g.OnState(One(1, Value::Int(1), 0));
    CHECK(g.TakeApplies().empty()); // the host may be on its way
    g.OnCheckpoint({ 0 });
    g.OnState(One(1, Value::Int(2), 0));
    std::vector<std::pair<state::Key, Value>> a;
    std::vector<state::Offer> o;
    CHECK(Checkpoints(g, 0, a, o) == 0 && g.Repairs() == 0);
}

// The host went elsewhere while this game's change waited: the host decides.
TEST(StateGuest_AHostThatWentElsewhereMeanwhileStands) {
    state::StateGuest g;
    g.Local(1, Value::Int(0));
    g.OnState(One(1, Value::Int(0), 0));
    g.Local(1, Value::Int(2));
    g.OnState(One(1, Value::Int(5), 0));
    std::vector<std::pair<state::Key, Value>> a;
    std::vector<state::Offer> o;
    CHECK(Checkpoints(g, 0, a, o) == c_Moment && o.empty());
    CHECK(AppliedTo(a, 1)->i == 5);
}

// Both games may be doing the same thing, this one a little behind: what the host's game moved by itself a short
// while ago is its own business, whatever this game makes of it.
TEST(StateGuest_WhatTheHostMovedLatelyIsNotOffered) {
    for (const int s_To : { 0, 2 }) { // back to where the host was, or a step on from where it is
        state::StateGuest g;
        g.Local(1, Value::Int(0));
        g.OnState(One(1, Value::Int(0), 0));
        g.OnState(One(1, Value::Int(1), 0));
        REQUIRE(AppliedTo(g.TakeApplies(), 1));
        g.Applied(1, Value::Int(1));
        std::vector<std::pair<state::Key, Value>> a;
        std::vector<state::Offer> o;
        g.Local(1, Value::Int(s_To));
        CHECK(Checkpoints(g, 0, a, o) == c_Moment && o.empty() && AppliedTo(a, 1)->i == 1);
        g.Applied(1, Value::Int(1));
        CHECK(Checkpoints(g, 0, a, o, state::Config {}.hostMovedCheckpoints) == 0);
        g.Local(1, Value::Int(s_To)); // long after: something has happened here
        CHECK(Checkpoints(g, 0, a, o) == c_Moment && o.size() == 1);
    }
}

// What the snapshot changes here can start scenes the host has long behind it, and what it had moved before a
// guest came (back) is not known: for a while nothing is taken for this game's own news.
TEST(StateGuest_AtTheStartOfARunNothingIsOffered) {
    for (const int s_Host : { 0, 5 }) {
        state::StateGuest g;
        g.Local(1, Value::Int(0));
        g.OnState({ { { 1, Value::Int(s_Host) } }, 0, state::StateMsg::Snapshot::Last });
        g.TakeApplies();
        g.Local(1, Value::Int(3));
        std::vector<std::pair<state::Key, Value>> a;
        std::vector<state::Offer> o;
        CHECK(Checkpoints(g, 0, a, o) == c_Moment && o.empty() && AppliedTo(a, 1)->i == s_Host);
    }
}

// A change waits until it has come to rest, and one that never does gives way in the end.
TEST(StateGuest_AChangeIsOfferedOnceItRests) {
    for (const bool s_Rests : { true, false }) {
        state::StateGuest g;
        Joined(g, 1, 0);
        std::vector<std::pair<state::Key, Value>> a;
        std::vector<state::Offer> o;
        int s_At = 0;
        for (int c = 1; c <= 50 && !s_At; ++c) {
            if (c <= 3 || !s_Rests)
                g.Local(1, Value::Int(c));
            if (Checkpoints(g, 0, a, o, 1))
                s_At = c;
        }
        if (s_Rests)
            CHECK_MSG(s_At == 3 + c_Moment - 1 && a.empty() && o.size() == 1 && o[0].value.i == 3, "at %d", s_At);
        else
            CHECK_MSG(s_At == state::Config {}.ownCheckpointsMax && o.empty() && AppliedTo(a, 1)->i == 0, "at %d", s_At);
    }
}

// Undone before the answer: the host has taken it by then, so that is the next change, back to where it began.
TEST(StateGuest_AnOfferUndoneBeforeTheAnswerIsUndoneThereToo) {
    state::StateGuest g;
    Joined(g, 1, 0);
    g.Local(1, Value::Int(1));
    std::vector<std::pair<state::Key, Value>> a;
    std::vector<state::Offer> o;
    REQUIRE(Checkpoints(g, 0, a, o) && o.size() == 1);
    g.Sent(1);
    g.Local(1, Value::Int(0));
    g.OnState(One(1, Value::Int(1), 1)); // taken
    CHECK(Checkpoints(g, 1, a, o) == c_Moment && a.empty());
    REQUIRE(o.size() == 1);
    CHECK(o[0].value.i == 0 && o[0].base.i == 1);
}

// This game goes on while its offer is on the way: what it holds now is the next change, from what the host took.
TEST(StateGuest_AChangeAfterAnOfferIsOfferedInItsTurn) {
    state::StateGuest g;
    Joined(g, 1, 0);
    g.Local(1, Value::Int(1));
    std::vector<std::pair<state::Key, Value>> a;
    std::vector<state::Offer> o;
    REQUIRE(Checkpoints(g, 0, a, o) && o.size() == 1);
    g.Sent(1);
    g.Local(1, Value::Int(2));
    g.OnState(One(1, Value::Int(1), 1)); // taken
    CHECK(Checkpoints(g, 1, a, o) == c_Moment && a.empty());
    REQUIRE(o.size() == 1);
    CHECK(o[0].value.i == 2 && o[0].base.i == 1);
    g.Sent(2);
    g.Local(1, Value::Int(0)); // and back to where it began: the host left that for this game's sake only
    g.OnState(One(1, Value::Int(2), 2));
    CHECK(Checkpoints(g, 2, a, o) == c_Moment && a.empty() && o.size() == 1);
}

// A host that does not take what it is offered, or always goes back, is not asked for ever: each time runs its wiring.
TEST(StateGuest_AnOfferTakenBackAgainAndAgainIsMadeEverMoreRarely) {
    for (const bool s_Takes : { true, false }) {
        state::StateGuest g;
        Joined(g, 1, 0);
        uint64_t s_Sent = 0;
        int s_Offers = 0;
        for (int i = 0; i < 400; ++i) {
            if (g.Report(1) == state::StateGuest::Compare::Equal)
                g.Local(1, Value::Int(1)); // this game's own logic, every time
            g.OnCheckpoint({ s_Sent });
            for (const auto& [k, v] : g.TakeApplies())
                g.Applied(k, v);
            if (g.TakeOffers().empty())
                continue;
            ++s_Offers;
            g.Sent(++s_Sent);
            if (s_Takes) {
                g.OnState(One(1, Value::Int(1), s_Sent));
                g.OnState(One(1, Value::Int(0), s_Sent));
                for (const auto& [k, v] : g.TakeApplies())
                    g.Applied(k, v);
            }
        }
        const int s_Most = s_Takes ? 400 / state::Config {}.hostMovedCheckpoints + 1 : state::Config {}.repairsBeforeContested + 1;
        CHECK_MSG(s_Offers >= 1 && s_Offers <= s_Most, "taken %d: offered %d times", s_Takes, s_Offers);
    }
}

// Given up, and then equal for a while: what this game changes after that is offered like anything else.
TEST(StateGuest_AKeyGivenUpIsOfferedAgainOnceItHasSettled) {
    state::StateGuest g;
    Joined(g, 1, 0);
    std::vector<std::pair<state::Key, Value>> a;
    std::vector<state::Offer> o;
    for (uint64_t n = 1; !g.Contested(1) && n < 10; ++n) {
        g.Local(1, Value::Int(1));
        if (Checkpoints(g, n - 1, a, o, 20) && !o.empty()) {
            g.Sent(n);
            Checkpoints(g, n, a, o); // not taken
        }
        g.Applied(1, Value::Int(0));
        if (n == 4)
            g.Applied(1, Value::Int(1)), Checkpoints(g, 3, a, o, 3), g.Applied(1, Value::Int(0));
    }
    REQUIRE(g.Contested(1));
    CHECK(Checkpoints(g, 9, a, o, state::Config {}.settledCheckpoints) == 0 && !g.Contested(1));
    g.Local(1, Value::Int(1));
    CHECK(Checkpoints(g, 9, a, o) == c_Moment && o.size() == 1);
}

// Undone and done again, or gone on, while an offer is on its way: the answer is about what was offered.
TEST(StateGuest_AnOfferNotTakenSaysNothingAboutALaterChange) {
    for (const int s_Later : { 1, 2 }) {
        state::StateGuest g;
        Joined(g, 1, 0);
        g.Local(1, Value::Int(1));
        std::vector<std::pair<state::Key, Value>> a;
        std::vector<state::Offer> o;
        REQUIRE(Checkpoints(g, 0, a, o) && o.size() == 1);
        g.Sent(1);
        g.Local(1, Value::Int(0));
        g.Local(1, Value::Int(s_Later));
        CHECK(Checkpoints(g, 1, a, o) == c_Moment && a.empty());
        REQUIRE(o.size() == 1);
        CHECK(o[0].value.i == s_Later);
    }
}

// A counter is not offered: both games may count the same thing. What counted it here can be another change on
// offer, which counts it there once taken, so it keeps until that is settled; then the host's count stands.
TEST(StateGuest_WhatIsSteppedIsNeverOffered) {
    for (const bool s_Steps : { true, false }) { // whether taking key 2 counts up key 1 in the host's game
        state::StateGuest g;
        g.Steps(1);
        for (const state::Key k : { 1, 2 })
            Joined(g, k, 0);
        for (const state::Key k : { 1, 2 })
            g.Local(k, Value::Int(1));
        std::vector<std::pair<state::Key, Value>> a;
        std::vector<state::Offer> o;
        REQUIRE(Checkpoints(g, 0, a, o) == c_Moment && a.empty() && o.size() == 1);
        CHECK(o[0].key == 2);
        g.Sent(1);
        CHECK(Checkpoints(g, 0, a, o) == 0);
        g.OnState(One(2, Value::Int(1), 1));
        if (s_Steps)
            g.OnState(One(1, Value::Int(1), 1));
        const int s_At = Checkpoints(g, 1, a, o);
        CHECK(o.empty() && (s_Steps ? s_At == 0 : s_At == 1 && AppliedTo(a, 1)->i == 0));
    }
}

// Something noticed here that will only be told later counts as on its way.
TEST(StateGuest_WhatIsNotToldYetWaitsToo) {
    state::StateGuest g;
    g.Local(1, Value::Int(0));
    g.OnState(One(1, Value::Int(0), 0));
    g.Sent(0, true);
    g.Local(1, Value::Int(1));
    std::vector<std::pair<state::Key, Value>> a;
    std::vector<state::Offer> o;
    CHECK(Checkpoints(g, 0, a, o) == 0);
    g.Sent(1); // told
    CHECK(Checkpoints(g, 0, a, o) == 0);
    g.OnState(One(1, Value::Int(1), 1));
    CHECK(Checkpoints(g, 1, a, o) == 0);
}

// What applying the host's values changed here (their wiring; or the game did not take one) is no news to the host.
TEST(StateGuest_WhatApplyingChangedIsRepairedAtTheSecondCheckpoint) {
    state::StateGuest g;
    g.Local(1, Value::Int(0));
    g.OnState(One(1, Value::Int(0), 0));
    g.Applied(1, Value::Int(7));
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
    g.Applied(1, Value::Int(7));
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
        g.Applied(1, Value::Int(9)); // this game does not take it
        g.OnCheckpoint({ 0 });
        g.OnCheckpoint({ 0 });
        CHECK(AppliedTo(g.TakeApplies(), 1));
    }
    g.Applied(1, Value::Int(9));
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
    g.Applied(1, Value::Int(0)); // this game does not take it
    std::vector<int> s_At;     // the checkpoints it was tried at
    for (int c = 1; c <= 600; ++c) {
        g.OnCheckpoint({ 0 });
        if (AppliedTo(g.TakeApplies(), 1)) {
            s_At.push_back(c);
            g.Applied(1, Value::Int(0));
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
            g.Applied(k, v);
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
    g.Applied(1, Value::Int(0));
    for (int c = 0; c < 20 && !g.Contested(1); ++c) {
        g.OnCheckpoint({ 0 });
        if (!g.TakeApplies().empty())
            g.Applied(1, Value::Int(0));
    }
    REQUIRE(g.Contested(1));
    g.Sent(1);
    g.Local(1, Value::Int(2));
    for (int c = 0; c < 100; ++c)
        g.OnCheckpoint({ 0 });
    CHECK(g.TakeApplies().empty() && g.TakeOffers().empty());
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
    g.OnCheckpoint({ 1 }); // applied there, without this change: different, and offered in a moment
    CHECK(g.TakeApplies().empty());
    g.Sent(2);
    g.OnState(One(1, Value::Int(2), 1));
    std::vector<std::pair<state::Key, Value>> a;
    std::vector<state::Offer> o;
    CHECK(Checkpoints(g, 1, a, o) == 0);
    CHECK(Checkpoints(g, 2, a, o) == c_Moment - 1 && o.empty()); // the host went elsewhere meanwhile
    CHECK(AppliedTo(a, 1)->i == 2);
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
    std::vector<std::pair<state::Key, Value>> a;
    std::vector<state::Offer> o;
    CHECK(Checkpoints(g, 0, a, o) == 0);
    CHECK(Checkpoints(g, 1, a, o) == c_Moment && o.empty()); // caught up, and not on its way to ours: its value stands
    CHECK(AppliedTo(a, 1)->i == 5);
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

// A value that waited is over once a newer one is applied: what changes here afterwards is a new change.
TEST(StateGuest_AValueThatWaitedDoesNotUndoWhatChangesLater) {
    state::StateGuest g;
    g.Local(1, Value::Int(0));
    g.OnState(One(1, Value::Int(0), 0));
    g.Sent(1);
    g.Local(1, Value::Int(7));
    g.OnState(One(1, Value::Int(5), 0)); // waits
    g.OnState(One(1, Value::Int(6), 1)); // the host has caught up, and is still elsewhere
    std::vector<std::pair<state::Key, Value>> a;
    std::vector<state::Offer> o;
    CHECK(Checkpoints(g, 1, a, o) == c_Moment && o.empty());
    CHECK(AppliedTo(a, 1)->i == 6);
    g.Applied(1, Value::Int(6));
    CHECK(Checkpoints(g, 1, a, o, state::Config {}.hostMovedCheckpoints) == 0);
    g.Local(1, Value::Int(9));
    CHECK(Checkpoints(g, 1, a, o) == c_Moment && a.empty());
    REQUIRE(o.size() == 1);
    CHECK(o[0].value.i == 9 && o[0].base.i == 6);
}

TEST(StateGuest_ReportsWhetherThisGameHoldsTheHostsValue) {
    using Compare = state::StateGuest::Compare;
    state::StateGuest g;
    for (state::Key k = 1; k <= 3; ++k)
        g.Local(k, Value::Int(0));
    g.OnState(One(1, Value::Int(0), 0));
    g.OnState(One(2, Value::Int(5), 0));
    g.TakeApplies();
    g.Applied(2, Value::Int(0)); // the game did not take it
    CHECK(g.Report(1) == Compare::Equal && g.Report(2) == Compare::Different && g.Report(3) == Compare::NotReceived);
}
