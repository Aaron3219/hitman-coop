#include "TestFramework.h"
#include "coop/SceneTable.h"

using namespace coop::scene;

// The rules of docs/sync-design.md, section 4.3, one at a time. The exhaustive check against two
// simulated games is in TestSceneTableModel.cpp.

namespace {
constexpr uint64_t c_A = 0xA;
constexpr uint64_t c_B = 0xB;
constexpr uint64_t c_Butler = 0x100;
constexpr uint64_t c_Maid = 0x200;

Table WithScenes(std::initializer_list<Info> p_Infos) {
    Table s;
    for (const auto& i : p_Infos)
        s.Add(i);
    return s;
}

Info Scene(uint64_t p_Key, std::vector<uint64_t> p_Cast = { c_Butler }) {
    Info i;
    i.key = p_Key;
    i.cast = std::move(p_Cast);
    return i;
}

int Count(const std::vector<Action>& p_Actions, Action::Kind p_Kind, uint64_t p_Key) {
    int n = 0;
    for (const auto& a : p_Actions)
        n += a.kind == p_Kind && a.key == p_Key;
    return n;
}

std::optional<Action> GrantOf(const std::vector<Action>& p_Actions, uint64_t p_Key) {
    for (const auto& a : p_Actions)
        if (a.kind == Action::Kind::Grant && a.key == p_Key)
            return a;
    return std::nullopt;
}
}

TEST(SceneTable_TheHostsOwnAskRunsOnTheHostOnce) {
    auto t = WithScenes({ Scene(c_A) });
    t.HostAsk(c_A, true, Peer::Host, 0.0);
    const auto g = GrantOf(t.Tick(0.0), c_A);
    REQUIRE(g);
    CHECK(g->peer == Peer::Host && g->revision == 1);
    CHECK(t.Find(c_A)->state == State::Granted);

    t.CopyStarted(c_A, Peer::Host, 1);
    CHECK(t.Find(c_A)->state == State::Running);
    CHECK(!t.Find(c_A)->edgePending);

    t.Release(c_A, Peer::Host, 1, ReleaseKind::Done);
    CHECK(t.Find(c_A)->state == State::Idle);
    // H is still true: the run used its edge, so nothing is granted again.
    CHECK(!GrantOf(t.Tick(0.5), c_A));
    CHECK(!GrantOf(t.Tick(1.0), c_A));

    // H falls and rises: a new edge, a new run.
    t.HostAsk(c_A, false, Peer::Host, 2.0);
    t.HostAsk(c_A, true, Peer::Host, 2.5);
    const auto g2 = GrantOf(t.Tick(2.5), c_A);
    REQUIRE(g2);
    CHECK(g2->revision == 2);
}

TEST(SceneTable_AGuestAskCountsOnlyOnceItsValuesMatchTheHosts) {
    auto t = WithScenes({ Scene(c_A) });
    t.GuestAsk(c_A, true, false); // asking on a prediction the host does not share
    CHECK(!t.Find(c_A)->guestAsk);
    CHECK(!GrantOf(t.Tick(0.0), c_A));
    CHECK(!GrantOf(t.Tick(0.1), c_A));

    t.GuestAsk(c_A, true, true); // the values now match
    CHECK(t.Find(c_A)->guestAsk);
    // A rise of G alone waits one tick, so an H rising with it wins.
    CHECK(!GrantOf(t.Tick(0.2), c_A));
    const auto g = GrantOf(t.Tick(0.3), c_A);
    REQUIRE(g);
    CHECK(g->peer == Peer::Guest);
}

// N1: once counted, later changes of the host's values do not switch G off and on again.
TEST(SceneTable_GuestAskStaysCountedWhenTheHostsValuesMoveOn) {
    auto t = WithScenes({ Scene(c_A) });
    t.GuestAsk(c_A, true, true);
    t.Tick(0.0);
    t.Tick(0.1);
    t.CopyStarted(c_A, Peer::Guest, 1);
    t.Release(c_A, Peer::Guest, 1, ReleaseKind::Done);

    t.GuestAsk(c_A, true, false); // the guest re-sends its values after the host's stage moved on
    CHECK(t.Find(c_A)->guestAsk);
    t.GuestAsk(c_A, true, true);
    CHECK(!GrantOf(t.Tick(0.5), c_A));
    CHECK(!GrantOf(t.Tick(0.6), c_A));
}

TEST(SceneTable_AnHRisingTheTickAfterGWinsForTheHost) {
    auto t = WithScenes({ Scene(c_A) });
    t.GuestAsk(c_A, true, true);
    CHECK(!GrantOf(t.Tick(0.0), c_A));
    t.HostAsk(c_A, true, Peer::Host, 0.05);
    const auto g = GrantOf(t.Tick(0.1), c_A);
    REQUIRE(g);
    CHECK(g->peer == Peer::Host);
}

TEST(SceneTable_AGuestOriginRiseOfHGoesToTheGuestWhenGFollowsWithinASecond) {
    auto t = WithScenes({ Scene(c_A) });
    t.HostAsk(c_A, true, Peer::Guest, 0.0);
    CHECK(!GrantOf(t.Tick(0.0), c_A)); // waits for G
    t.GuestAsk(c_A, true, true); // H is true too, so G does not wait a tick
    const auto g = GrantOf(t.Tick(0.4), c_A);
    REQUIRE(g);
    CHECK(g->peer == Peer::Guest);
}

TEST(SceneTable_AGuestOriginRiseOfHGoesToTheHostWhenGNeverComes) {
    auto t = WithScenes({ Scene(c_A) });
    t.HostAsk(c_A, true, Peer::Guest, 0.0);
    CHECK(!GrantOf(t.Tick(0.5), c_A));
    const auto g = GrantOf(t.Tick(1.1), c_A);
    REQUIRE(g);
    CHECK(g->peer == Peer::Host);
}

TEST(SceneTable_AnAskThatFallsDropsItsPendingEdge) {
    auto t = WithScenes({ Scene(c_A) });
    t.HostAsk(c_A, true, Peer::Guest, 0.0); // waiting for G (rule 2)
    t.Tick(0.2);
    t.HostAsk(c_A, false, Peer::Host, 0.3);
    CHECK(!t.Find(c_A)->edgePending);
    CHECK(!GrantOf(t.Tick(2.0), c_A));
}

// B1: a guest joining while the host's ask is true raises nothing for a scene the host has run.
TEST(SceneTable_ALateJoinRaisesNothing) {
    auto t = WithScenes({ Scene(c_A) });
    t.HostAsk(c_A, true, Peer::Host, 0.0);
    t.Tick(0.0);
    t.CopyStarted(c_A, Peer::Host, 1);
    t.Release(c_A, Peer::Host, 1, ReleaseKind::Done);

    t.GuestAsk(c_A, true, true);
    CHECK(!GrantOf(t.Tick(1.0), c_A));
    CHECK(!GrantOf(t.Tick(1.1), c_A));
}

// B2, N7 and break 3: a lapsed grant keeps its edge and is tried again after a change, or 30 s.
TEST(SceneTable_ALapsedGrantIsTriedAgainAfterAChange) {
    auto t = WithScenes({ Scene(c_A) });
    t.HostAsk(c_A, true, Peer::Host, 0.0);
    t.Tick(0.0);
    t.CopyNotStarted(c_A, Peer::Host, 1, 2.0);
    auto a = t.TakeActions();
    CHECK(Count(a, Action::Kind::End, c_A) == 1);
    CHECK(t.Find(c_A)->state == State::Idle);
    CHECK(t.Find(c_A)->edgePending);
    CHECK(!GrantOf(t.Tick(3.0), c_A));
    CHECK(!GrantOf(t.Tick(10.0), c_A));

    t.CastChanged(c_Butler); // the butler is free again
    const auto g = GrantOf(t.Tick(10.5), c_A);
    REQUIRE(g);
    CHECK(g->revision == 2);
}

TEST(SceneTable_ALapsedGrantIsTriedAgainAfterThirtySeconds) {
    auto t = WithScenes({ Scene(c_A) });
    t.HostAsk(c_A, true, Peer::Host, 0.0);
    t.Tick(0.0);
    t.CopyNotStarted(c_A, Peer::Host, 1, 2.0);
    CHECK(!GrantOf(t.Tick(31.0), c_A));
    CHECK(GrantOf(t.Tick(32.1), c_A));
}

TEST(SceneTable_ARunTheHostEndsIsGrantedAgain) {
    auto t = WithScenes({ Scene(c_A) });
    t.GuestAsk(c_A, true, true);
    t.Tick(0.0);
    t.Tick(0.1);
    t.CopyStarted(c_A, Peer::Guest, 1);

    t.CastLeft(c_Butler); // the host's 47 grabs the butler
    auto a = t.TakeActions();
    CHECK(Count(a, Action::Kind::End, c_A) == 1);
    CHECK(t.Find(c_A)->state == State::Ending);

    t.Release(c_A, Peer::Guest, 1, ReleaseKind::Stopped);
    CHECK(t.Find(c_A)->state == State::Idle);
    CHECK(t.Find(c_A)->interrupted);
    CHECK(t.Find(c_A)->edgePending);
    const auto g = GrantOf(t.Tick(1.0), c_A);
    REQUIRE(g);
    CHECK(g->peer == Peer::Guest && g->revision == 2);
}

// N2: no grant while a cast NPC is in contact with the other game's player.
TEST(SceneTable_NoGrantWhileACastNpcIsInContactWithTheOtherPlayer) {
    auto t = WithScenes({ Scene(c_A) });
    t.SetContact(c_Butler, Peer::Host);
    t.GuestAsk(c_A, true, true);
    CHECK(!GrantOf(t.Tick(0.0), c_A));
    CHECK(!GrantOf(t.Tick(0.1), c_A));
    t.SetContact(c_Butler, std::nullopt);
    CHECK(GrantOf(t.Tick(0.2), c_A));
}

TEST(SceneTable_AnInterruptedReleaseFromTheGuestEndsTheRun) {
    auto t = WithScenes({ Scene(c_A) });
    t.GuestAsk(c_A, true, true);
    t.Tick(0.0);
    t.Tick(0.1);
    t.CopyStarted(c_A, Peer::Guest, 1);
    t.Release(c_A, Peer::Guest, 1, ReleaseKind::LeaseLost); // its lease ran out on its side
    CHECK(t.Find(c_A)->state == State::Idle);
    CHECK(t.Find(c_A)->interrupted);
    CHECK(t.Find(c_A)->edgePending);
}

TEST(SceneTable_LosingTheGuestEndsItsRunsAndItsAsks) {
    auto t = WithScenes({ Scene(c_A) });
    t.HostAsk(c_A, true, Peer::Guest, 0.0);
    t.GuestAsk(c_A, true, true);
    t.Tick(0.0);
    t.Tick(0.1);
    REQUIRE(t.Find(c_A)->state == State::Granted && t.Find(c_A)->runner == Peer::Guest);
    t.CopyStarted(c_A, Peer::Guest, 1);

    t.GuestLost(5.0);
    CHECK(t.Find(c_A)->guestAsk); // a lost connection is not a withdraw
    CHECK(t.Find(c_A)->state == State::Idle);
    CHECK(t.Find(c_A)->interrupted);
    CHECK(Count(t.TakeActions(), Action::Kind::End, c_A) == 1);
    // H is still true, so the edge is pending and the host runs it; the guest is not granted.
    const auto g = GrantOf(t.Tick(5.5), c_A);
    REQUIRE(g);
    CHECK(g->peer == Peer::Host);

    // Reports under the old revision are refused.
    t.Release(c_A, Peer::Guest, 1, ReleaseKind::Done);
    CHECK(t.Find(c_A)->state == State::Granted && t.Find(c_A)->revision == 2);
}

TEST(SceneTable_AnAbsentGuestIsNeverGranted) {
    auto t = WithScenes({ Scene(c_A) });
    t.GuestLost(0.0);
    t.GuestAsk(c_A, true, true);
    CHECK(!GrantOf(t.Tick(0.1), c_A));
    CHECK(!GrantOf(t.Tick(0.2), c_A));
    t.GuestBack();
    t.GuestAsk(c_A, true, true);
    t.Tick(0.3);
    CHECK(GrantOf(t.Tick(0.4), c_A));
}

// Rule 4: another scene with a busy NPC goes to the same game, only while it asks.
TEST(SceneTable_AScenesNpcKeepsItsOtherScenesInTheSameGame) {
    auto t = WithScenes({ Scene(c_A), Scene(c_B, { c_Butler, c_Maid }) });
    t.GuestAsk(c_A, true, true);
    t.Tick(0.0);
    t.Tick(0.1);
    t.CopyStarted(c_A, Peer::Guest, 1);

    t.HostAsk(c_B, true, Peer::Host, 0.2);
    CHECK(!GrantOf(t.Tick(0.2), c_B)); // the host asks, but the butler is in the guest's scene
    t.GuestAsk(c_B, true, true);
    const auto g = GrantOf(t.Tick(0.3), c_B);
    REQUIRE(g);
    CHECK(g->peer == Peer::Guest);
}

TEST(SceneTable_AnUnknownCastRunsOnTheHost) {
    Info i = Scene(c_A, {});
    i.castKnown = false;
    auto t = WithScenes({ i });
    t.GuestAsk(c_A, true, true);
    t.Tick(0.0);
    const auto g = GrantOf(t.Tick(0.1), c_A);
    REQUIRE(g);
    CHECK(g->peer == Peer::Host);
}

TEST(SceneTable_OneTalkToAtATime) {
    Info a = Scene(c_A);
    a.talkTo = true;
    Info b = Scene(c_B, { c_Maid });
    b.talkTo = true;
    auto t = WithScenes({ a, b });
    t.HostAsk(c_A, true, Peer::Host, 0.0);
    t.Tick(0.0);
    t.GuestAsk(c_B, true, true);
    t.Tick(0.1);
    CHECK(!GrantOf(t.Tick(0.2), c_B));
    t.CopyStarted(c_A, Peer::Host, 1);
    CHECK(!GrantOf(t.Tick(0.3), c_B));
    t.Release(c_A, Peer::Host, 1, ReleaseKind::Done);
    CHECK(GrantOf(t.Tick(0.4), c_B));
}

TEST(SceneTable_AnEndedForGoodSceneNeverRunsAgain) {
    Info i = Scene(c_A);
    i.endsForGood = true;
    auto t = WithScenes({ i });
    t.HostAsk(c_A, true, Peer::Host, 0.0);
    t.Tick(0.0);
    t.CopyStarted(c_A, Peer::Host, 1);
    t.Release(c_A, Peer::Host, 1, ReleaseKind::Done);
    CHECK(t.Find(c_A)->endedForGood);
    t.HostAsk(c_A, false, Peer::Host, 1.0);
    t.HostAsk(c_A, true, Peer::Host, 2.0);
    CHECK(!GrantOf(t.Tick(2.0), c_A));
}

// A rise during a run is a new edge: the scene runs again after the run.
TEST(SceneTable_ARiseDuringARunRunsTheSceneOnceMore) {
    auto t = WithScenes({ Scene(c_A) });
    t.HostAsk(c_A, true, Peer::Host, 0.0);
    t.Tick(0.0);
    t.CopyStarted(c_A, Peer::Host, 1);
    t.HostAsk(c_A, false, Peer::Host, 1.0);
    t.HostAsk(c_A, true, Peer::Host, 1.5);
    CHECK(!GrantOf(t.Tick(1.5), c_A)); // busy
    t.Release(c_A, Peer::Host, 1, ReleaseKind::Done);
    CHECK(GrantOf(t.Tick(2.0), c_A));
    CHECK(!GrantOf(t.Tick(2.5), c_A));
}

TEST(SceneTable_AnEscapeOnTheHostIsAdoptedWhenTheHostWouldRunIt) {
    auto t = WithScenes({ Scene(c_A) });
    t.HostAsk(c_A, true, Peer::Host, 0.0);
    t.Escape(c_A, Peer::Host, 0.0);
    CHECK(t.Find(c_A)->state == State::Running && t.Find(c_A)->runner == Peer::Host);
    CHECK(!t.Find(c_A)->edgePending);
    CHECK(Count(t.TakeActions(), Action::Kind::Grant, c_A) == 1);
}

TEST(SceneTable_AnEscapeInTheGameThatShouldNotRunItIsStopped) {
    auto t = WithScenes({ Scene(c_A) });
    t.HostAsk(c_A, true, Peer::Host, 0.0);
    t.Escape(c_A, Peer::Guest, 0.0);
    CHECK(t.Find(c_A)->state == State::Idle);
    const auto a = t.TakeActions();
    REQUIRE(a.size() == 1);
    CHECK(a[0].kind == Action::Kind::StopEscape && a[0].peer == Peer::Guest);

    // Both copies escaped: the first adopted, the other stopped.
    auto u = WithScenes({ Scene(c_A) });
    u.HostAsk(c_A, true, Peer::Host, 0.0);
    u.Escape(c_A, Peer::Host, 0.0);
    u.Escape(c_A, Peer::Guest, 0.0);
    const auto b = u.TakeActions();
    CHECK(Count(b, Action::Kind::Grant, c_A) == 1);
    CHECK(Count(b, Action::Kind::StopEscape, c_A) == 1);
}

TEST(SceneTable_AFollowOnEscapeIsAdoptedByItsSourcesRunner) {
    Info b = Scene(c_B, { c_Maid });
    b.startedBy = { c_A };
    auto t = WithScenes({ Scene(c_A), b });
    t.GuestAsk(c_A, true, true);
    t.Tick(0.0);
    t.Tick(0.1);
    t.CopyStarted(c_A, Peer::Guest, 1);

    t.Escape(c_B, Peer::Host, 0.5, { { c_A, 1 } }); // the host's copy starts through the Start wire too
    t.Escape(c_B, Peer::Guest, 0.5, { { c_A, 1 } });
    const auto a = t.TakeActions();
    CHECK(t.Find(c_B)->state == State::Running && t.Find(c_B)->runner == Peer::Guest);
    REQUIRE(a.size() == 2);
    CHECK(a[0].kind == Action::Kind::StopEscape && a[0].peer == Peer::Host);
    CHECK(a[1].kind == Action::Kind::Grant && a[1].peer == Peer::Guest);
}

TEST(SceneTable_ReportsUnderAnOldRevisionAreIgnored) {
    auto t = WithScenes({ Scene(c_A) });
    t.HostAsk(c_A, true, Peer::Host, 0.0);
    t.Tick(0.0);
    t.CopyStarted(c_A, Peer::Guest, 1); // not the runner
    CHECK(t.Find(c_A)->state == State::Granted);
    t.CopyStarted(c_A, Peer::Host, 7); // not the revision
    CHECK(t.Find(c_A)->state == State::Granted);
    t.CopyNotStarted(c_A, Peer::Host, 7, 1.0);
    CHECK(t.Find(c_A)->state == State::Granted);
}

// Found by the exhaustive check: a copy that finished by itself while its SceneEnd was on the way
// completed its run; counting it as interrupted ran the scene twice.
TEST(SceneTable_ARunThatFinishedAsItWasEndedCounts) {
    auto t = WithScenes({ Scene(c_A) });
    t.GuestAsk(c_A, true, true);
    t.Tick(0.0);
    t.Tick(0.1);
    t.CopyStarted(c_A, Peer::Guest, 1);
    t.CastLeft(c_Butler);
    t.Release(c_A, Peer::Guest, 1, ReleaseKind::Done);
    CHECK(t.Find(c_A)->state == State::Idle);
    CHECK(!t.Find(c_A)->interrupted);
    CHECK(!t.Find(c_A)->edgePending);
    t.Release(c_A, Peer::Guest, 1, ReleaseKind::Stopped); // the answer to the SceneEnd
    CHECK(!GrantOf(t.Tick(1.0), c_A));
}

// Found by the exhaustive check: a runner that says its copy is not running ends the record in
// any state, or the record stays Ending (or Running, for an adopted escape) with no copy anywhere.
TEST(SceneTable_ANotStartedReportEndsAnEndingRecord) {
    auto t = WithScenes({ Scene(c_A) });
    t.GuestAsk(c_A, true, true);
    t.Tick(0.0);
    t.Tick(0.1);
    t.CastLeft(c_Butler); // while the guest's lapse report is on its way
    t.CopyNotStarted(c_A, Peer::Guest, 1, 0.5);
    CHECK(t.Find(c_A)->state == State::Idle);
    CHECK(t.Find(c_A)->edgePending);
}

// Found by the exhaustive check: a guest that ran a scene, was lost and came back still asking for
// it ran it again. A reconnect is not a rise.
TEST(SceneTable_AReconnectIsNotARise) {
    auto t = WithScenes({ Scene(c_A) });
    t.GuestAsk(c_A, true, true);
    t.Tick(0.0);
    t.Tick(0.1);
    t.CopyStarted(c_A, Peer::Guest, 1);
    t.Release(c_A, Peer::Guest, 1, ReleaseKind::Done);

    t.GuestLost(5.0);
    t.GuestBack();
    t.GuestAsk(c_A, true, true);
    CHECK(t.Find(c_A)->guestAsk);
    CHECK(!t.Find(c_A)->edgePending);
    CHECK(!GrantOf(t.Tick(6.0), c_A));
    CHECK(!GrantOf(t.Tick(6.5), c_A));
}

// ...but a run the loss interrupted is still owed, and goes to the guest once it is back.
TEST(SceneTable_ARunTheLossInterruptedIsOwedAfterTheReconnect) {
    auto t = WithScenes({ Scene(c_A) });
    t.GuestAsk(c_A, true, true);
    t.Tick(0.0);
    t.Tick(0.1);
    t.CopyStarted(c_A, Peer::Guest, 1);

    t.GuestLost(5.0);
    CHECK(!GrantOf(t.Tick(5.5), c_A)); // nobody asks while the guest is gone
    t.GuestBack();
    t.GuestAsk(c_A, true, true);
    const auto g = GrantOf(t.Tick(6.0), c_A);
    REQUIRE(g);
    CHECK(g->peer == Peer::Guest && g->revision == 2);
}

// Found by the exhaustive check: clearing the guest's ask while it was away made the host's own ask
// look like a new rise, and the scene ran twice.
TEST(SceneTable_AHostAskWhileTheGuestIsAwayIsNotANewRise) {
    auto t = WithScenes({ Scene(c_A) });
    t.HostAsk(c_A, true, Peer::Host, 0.0);
    t.GuestAsk(c_A, true, true);
    t.Tick(0.0);
    t.CopyStarted(c_A, Peer::Host, 1);
    t.HostAsk(c_A, false, Peer::Host, 1.0);
    t.GuestLost(2.0);
    t.HostAsk(c_A, true, Peer::Host, 3.0); // the guest's ask still holds the level
    t.Release(c_A, Peer::Host, 1, ReleaseKind::Done);
    CHECK(!GrantOf(t.Tick(4.0), c_A));
}

TEST(SceneTable_AGuestThatIsGoneForGoodEndsItsAsks) {
    auto t = WithScenes({ Scene(c_A) });
    t.GuestAsk(c_A, true, true);
    t.GuestLost(1.0);
    t.GuestGone();
    CHECK(!t.Find(c_A)->guestAsk);
    t.HostAsk(c_A, true, Peer::Host, 2.0);
    const auto g = GrantOf(t.Tick(2.0), c_A);
    REQUIRE(g);
    CHECK(g->peer == Peer::Host);
}

// Found by the exhaustive check: a follow-on's start that reached the other game late was adopted
// under a later run of its source, and the follow-on ran twice for one firing.
TEST(SceneTable_AFollowOnIsAdoptedOnlyUnderTheRunThatStartedIt) {
    Info b = Scene(c_B, { c_Maid });
    b.startedBy = { c_A };
    auto t = WithScenes({ Scene(c_A), b });
    t.GuestAsk(c_A, true, true);
    t.Tick(0.0);
    t.Tick(0.1);
    t.CopyStarted(c_A, Peer::Guest, 1);
    t.Release(c_A, Peer::Guest, 1, ReleaseKind::Done);
    t.GuestAsk(c_A, false, true);
    t.GuestAsk(c_A, true, true);
    t.Tick(0.5);
    t.Tick(0.6);
    t.CopyStarted(c_A, Peer::Guest, 2);

    t.Escape(c_B, Peer::Guest, 0.7, { { c_A, 1 } }); // fired by run 1, reported now
    CHECK(t.Find(c_B)->state == State::Idle);
    const auto a = t.TakeActions();
    REQUIRE(a.size() == 1);
    CHECK(a[0].kind == Action::Kind::StopEscape);
}
