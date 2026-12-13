#include "TestFramework.h"
#include <string>
#include "coop/VictimPair.h"

using namespace coop;

namespace {
using Kind = VictimPairSender::Event::Kind;

constexpr uint8_t c_Up = NpcFlag_Alive;
constexpr uint8_t c_Out = NpcFlag_Alive | NpcFlag_Pacified;
constexpr uint8_t c_Dead = 0;
constexpr double c_Tick = 1.0 / 30.0;

// Steps a sender at 30 Hz with the same move and flags until an event, or for p_Seconds.
VictimPairSender::Event Run(VictimPairSender& p_Sender, double& p_Now, double p_Seconds, const PairMove& p_Move,
    std::optional<uint8_t> p_Flags) {
    const double s_End = p_Now + p_Seconds;
    while (p_Now < s_End) {
        p_Now += c_Tick;
        const auto s_Event = p_Sender.Update(p_Now, p_Move, p_Flags);
        if (s_Event.kind != Kind::None)
            return s_Event;
    }
    return {};
}
}

TEST(VictimPair_BeginsOnTheMovesVictim) {
    VictimPairSender s;
    CHECK(s.Update(0.0, {}, std::nullopt).kind == Kind::None);
    const auto e = s.Update(0.1, { 7, true }, std::nullopt);
    CHECK(e.kind == Kind::Begin && e.id == 7 && e.pair == 1);
    CHECK(s.Id() == 7);
}

// The cause of the victim standing up again on the watcher's screen: the move let go of it before
// its knock-out registered, and the end said "alive". The end must wait for the outcome.
TEST(VictimPair_EndWaitsForTheKnockoutAfterTheMoveLetsGo) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    CHECK(Run(s, t, 1.0, { 7, true }, c_Up).kind == Kind::None); // the takedown plays

    // The move lets go; the NPC still reads as standing for half a second, then is knocked out.
    CHECK(Run(s, t, 0.5, {}, c_Up).kind == Kind::None);
    CHECK(s.Id() == 7);
    const auto e = Run(s, t, 0.2, {}, c_Out);
    CHECK(e.kind == Kind::End && e.id == 7 && e.outcome == PairOutcome::KnockedOut);
    CHECK(e.tail > 0.45 && e.tail < 0.6);
    CHECK(s.Id() == 0);
}

// A knock-out reads as dead until the game's Pacify event: it must never end as a kill.
TEST(VictimPair_AKnockoutThatReadsDeadForAMomentIsNotAKill) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    Run(s, t, 0.5, { 7, true }, c_Up);
    CHECK(Run(s, t, 0.15, {}, c_Dead).kind == Kind::None); // shorter than deathConfirm
    const auto e = Run(s, t, 0.1, {}, c_Out);
    CHECK(e.kind == Kind::End && e.outcome == PairOutcome::KnockedOut);
}

TEST(VictimPair_AKillEndsOnceItHolds) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    Run(s, t, 0.5, { 7, true }, c_Up);
    const double s_LetGo = t;
    const auto e = Run(s, t, 1.0, {}, c_Dead);
    CHECK(e.kind == Kind::End && e.outcome == PairOutcome::Killed);
    CHECK(t - s_LetGo >= 0.25 && t - s_LetGo < 0.35);
}

// Down already while the move still holds it (a choke that goes on): not ended until let go,
// then once the move is gone for longer than a read gap.
TEST(VictimPair_StreamsWhileTheMoveHoldsAnNpcAlreadyDown) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    CHECK(Run(s, t, 1.0, { 7, true }, c_Out).kind == Kind::None);
    const double s_LetGo = t;
    const auto e = Run(s, t, 1.0, {}, c_Out);
    CHECK(e.kind == Kind::End && e.outcome == PairOutcome::KnockedOut);
    CHECK(t - s_LetGo > 0.19 && t - s_LetGo < 0.3);
}

// A frame or two without the victim (close combat clears its opponent at impact) is no end.
TEST(VictimPair_AReadGapKeepsThePair) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, false }, std::nullopt);
    Run(s, t, 0.3, { 7, false }, c_Up);
    CHECK(Run(s, t, 0.15, {}, c_Up).kind == Kind::None);
    CHECK(Run(s, t, 0.5, { 7, false }, c_Up).kind == Kind::None);
    CHECK(s.Id() == 7 && s.Pair() == 1);
}

// The selector shows another NPC for a moment mid-fight: the pair stays on its victim.
TEST(VictimPair_NoSwitchToAnotherNpcForAMoment) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, false }, std::nullopt);
    Run(s, t, 0.3, { 7, false }, c_Up);
    CHECK(Run(s, t, 0.1, { 9, false }, c_Up).kind == Kind::None);
    CHECK(Run(s, t, 0.3, { 7, false }, c_Up).kind == Kind::None);
    CHECK(s.Id() == 7);

    // For good: the first pair ends standing, and the other begins after it.
    const auto e = Run(s, t, 0.5, { 9, false }, c_Up);
    CHECK(e.kind == Kind::End && e.id == 7 && e.outcome == PairOutcome::None);
    const auto b = s.Update(t + c_Tick, { 9, false }, std::nullopt);
    CHECK(b.kind == Kind::Begin && b.id == 9 && b.pair == 2);
}

// A fist fight that leaves the NPC dazed on the ground, and 47 finishes it a moment later with a
// coup de grace: one pair from the first blow to the knock-out, so the watcher's copy never gets
// up in between and then drops from wherever it walked to.
TEST(VictimPair_AFightLeftFinishableStaysOpenForTheFinish) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, false }, std::nullopt);
    CHECK(Run(s, t, 1.0, { 7, false }, c_Up).kind == Kind::None);

    PairMove s_Dazed; // the fight is over, 47 could finish it now
    s_Dazed.finishable = 7;
    CHECK(Run(s, t, 1.3, s_Dazed, c_Up).kind == Kind::None);
    CHECK(s.Id() == 7 && s.Pair() == 1);

    CHECK(Run(s, t, 1.0, { 7, true }, c_Up).kind == Kind::None); // the coup de grace
    const auto e = Run(s, t, 1.0, {}, c_Out);
    CHECK(e.kind == Kind::End && e.id == 7 && e.pair == 1 && e.outcome == PairOutcome::KnockedOut);
}

// The sender says when it only waits for a finish: through a gap in the dazed flag (it keeps the
// pair then too), not while the move holds the victim, and never for a plain fight's read gap.
// The plugin's subdue targeting follows exactly this, so it can't flip while the pair goes on.
TEST(VictimPair_SaysWhileItWaitsForAFinish) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, false }, std::nullopt);
    Run(s, t, 1.0, { 7, false }, c_Up);
    CHECK(!s.WaitingForFinish());
    Run(s, t, 0.1, {}, c_Up); // a read gap of the fight
    CHECK(!s.WaitingForFinish());

    PairMove s_Dazed;
    s_Dazed.finishable = 7;
    Run(s, t, 0.5, s_Dazed, c_Up);
    CHECK(s.WaitingForFinish());
    CHECK(Run(s, t, 0.3, {}, c_Up).kind == Kind::None); // the flag reads clear a while
    CHECK(s.WaitingForFinish());
    Run(s, t, 0.3, s_Dazed, c_Up);
    CHECK(s.WaitingForFinish());

    PairMove s_Finish = s_Dazed; // the coup de grace holds it, the NPC still reads dazed
    s_Finish.candidate = 7;
    s_Finish.takedown = true;
    Run(s, t, 0.3, s_Finish, c_Up);
    CHECK(!s.WaitingForFinish());
    CHECK(Run(s, t, 1.0, {}, c_Out).kind == Kind::End);
    CHECK(!s.WaitingForFinish());
}

// 47 walks away from the dazed NPC (or it can't be finished any more): let go standing then.
TEST(VictimPair_AFinishableFightEndsWhenItCantBeFinishedAnyMore) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, false }, std::nullopt);
    Run(s, t, 1.0, { 7, false }, c_Up);
    PairMove s_Dazed;
    s_Dazed.finishable = 7;
    CHECK(Run(s, t, 0.8, s_Dazed, c_Up).kind == Kind::None);
    const double s_Gone = t;
    const auto e = Run(s, t, 1.0, {}, c_Up);
    CHECK(e.kind == Kind::End && e.outcome == PairOutcome::None);
    CHECK(t - s_Gone > 0.19 && t - s_Gone < 0.45); // as after a fight: past a read gap and upWait
}

// Knocked out or killed some other way while the pair waits for the finish (a thrown brick, a
// shot): the wait doesn't count as the tail, so the outcome still settles and is told.
TEST(VictimPair_AnOutcomeWhileWaitingForTheFinishIsTold) {
    for (const bool s_Kill : { false, true }) {
        VictimPairSender s;
        double t = 0.0;
        s.Update(t, { 7, false }, std::nullopt);
        Run(s, t, 1.0, { 7, false }, c_Up);
        PairMove s_Dazed;
        s_Dazed.finishable = 7;
        CHECK(Run(s, t, 1.5, s_Dazed, c_Up).kind == Kind::None);

        // Reads dead before its Pacify event (a knock-out) or for good (a kill).
        const auto d = Run(s, t, s_Kill ? 1.0 : 0.15, {}, c_Dead);
        const auto e = s_Kill ? d : Run(s, t, 0.2, {}, c_Out);
        CHECK(e.kind == Kind::End && e.id == 7);
        CHECK(e.outcome == (s_Kill ? PairOutcome::Killed : PairOutcome::KnockedOut));
    }
}

// The dazed flag can read clear for a tick just as the coup de grace starts: a read gap, not
// the end, or the finish would begin a second pair after the copy got up.
TEST(VictimPair_AMomentNotFinishableKeepsTheWait) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, false }, std::nullopt);
    Run(s, t, 1.0, { 7, false }, c_Up);
    PairMove s_Dazed;
    s_Dazed.finishable = 7;
    CHECK(Run(s, t, 1.3, s_Dazed, c_Up).kind == Kind::None);
    CHECK(Run(s, t, 0.1, {}, c_Up).kind == Kind::None);
    CHECK(Run(s, t, 0.8, { 7, true }, c_Up).kind == Kind::None);
    const auto e = Run(s, t, 1.0, {}, c_Out);
    CHECK(e.kind == Kind::End && e.pair == 1 && e.outcome == PairOutcome::KnockedOut);
}

// 47 leaves the dazed NPC for another one: that one's move begins without waiting for a finish.
TEST(VictimPair_AnotherNpcEndsTheWaitForAFinish) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, false }, std::nullopt);
    Run(s, t, 1.0, { 7, false }, c_Up);
    PairMove s_Dazed;
    s_Dazed.finishable = 7;
    Run(s, t, 0.5, s_Dazed, c_Up);
    PairMove s_Other = s_Dazed;
    s_Other.candidate = 9;
    s_Other.takedown = true;
    const double s_Switch = t;
    const auto e = Run(s, t, 1.0, s_Other, c_Up);
    CHECK(e.kind == Kind::End && e.id == 7 && e.outcome == PairOutcome::None);
    CHECK(t - s_Switch < 0.1);
}

// Finishable for ever (a selector stuck on it): the wait is bounded.
TEST(VictimPair_TheWaitForAFinishIsBounded) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, false }, std::nullopt);
    Run(s, t, 1.0, { 7, false }, c_Up);
    const double s_LetGo = t;
    PairMove s_Dazed;
    s_Dazed.finishable = 7;
    const auto e = Run(s, t, 15.0, s_Dazed, c_Up);
    CHECK(e.kind == Kind::End && e.outcome == PairOutcome::None);
    // The game keeps a fist fight's NPC dazed for more than 3 s (a test session: still dazed when
    // a 3 s wait ran out): the bound only guards against a flag that never clears.
    CHECK(t - s_LetGo > 9.9 && t - s_LetGo < 10.5);
}

// The partner's game told the waiting NPC's outcome (a shot, a thrown object): no finish is coming,
// so the pair ends on that tick and says why. While the move still holds the NPC it goes on.
TEST(VictimPair_ThePartnersOutcomeEndsTheWaitForAFinish) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, false }, std::nullopt);
    Run(s, t, 1.0, { 7, false }, c_Up);
    PairMove s_Dazed;
    s_Dazed.finishable = 7;
    Run(s, t, 0.5, s_Dazed, c_Up);
    REQUIRE(s.WaitingForFinish());
    PairMove s_Told = s_Dazed;
    s_Told.outcomeTold = 7;
    t += c_Tick;
    const auto e = s.Update(t, s_Told, c_Up);
    CHECK(e.kind == Kind::End && e.outcome == PairOutcome::None);
    CHECK(std::string(e.reason) == "the partner's game told its outcome");

    VictimPairSender h;
    double u = 0.0;
    h.Update(u, { 7, true }, std::nullopt);
    PairMove s_Held { 7, true };
    s_Held.outcomeTold = 7;
    CHECK(Run(h, u, 0.5, s_Held, c_Up).kind == Kind::None);
}

// The end says how long the NPC could be finished while the pair waited for that: in the log,
// how long the game keeps a fight's NPC dazed.
TEST(VictimPair_TheEndSaysHowLongItWaitedForAFinish) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, false }, std::nullopt);
    Run(s, t, 1.0, { 7, false }, c_Up);
    PairMove s_Dazed;
    s_Dazed.finishable = 7;
    Run(s, t, 0.8, s_Dazed, c_Up);
    const auto e = Run(s, t, 1.0, {}, c_Up);
    CHECK(e.kind == Kind::End && e.waited > 0.7 && e.waited < 0.85);

    // Finished: the wait up to the coup de grace.
    VictimPairSender f;
    double u = 0.0;
    f.Update(u, { 7, false }, std::nullopt);
    Run(f, u, 1.0, { 7, false }, c_Up);
    Run(f, u, 0.5, s_Dazed, c_Up);
    PairMove s_Finish = s_Dazed;
    s_Finish.candidate = 7;
    s_Finish.takedown = true;
    Run(f, u, 0.5, s_Finish, c_Up);
    const auto g = Run(f, u, 1.0, {}, c_Out);
    CHECK(g.kind == Kind::End && g.outcome == PairOutcome::KnockedOut && g.waited > 0.4 && g.waited < 0.55);

    // No wait: none told.
    VictimPairSender k;
    double v = 0.0;
    k.Update(v, { 7, true }, std::nullopt);
    Run(k, v, 0.5, { 7, true }, c_Up);
    const auto h = Run(k, v, 1.0, {}, c_Out);
    CHECK(h.kind == Kind::End && h.waited == 0.0);
}

// A fist fight let go with the NPC up ends soon, standing: no freeze, no knock-out.
TEST(VictimPair_AFightLetGoStandingEndsSoon) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, false }, std::nullopt);
    Run(s, t, 0.5, { 7, false }, c_Up);
    const double s_LetGo = t;
    const auto e = Run(s, t, 2.0, {}, c_Up);
    CHECK(e.kind == Kind::End && e.outcome == PairOutcome::None);
    CHECK(t - s_LetGo < 0.45);
}

// After a takedown that somehow leaves it standing, the tail is bounded.
TEST(VictimPair_TheTailIsBounded) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    Run(s, t, 0.5, { 7, true }, c_Up);
    const double s_LetGo = t;
    const auto e = Run(s, t, 3.0, {}, c_Up);
    CHECK(e.kind == Kind::End && e.outcome == PairOutcome::None);
    CHECK(t - s_LetGo > 0.95 && t - s_LetGo < 1.1);
}

// Dragged or dumped: the body's own sync has it, the pair ends at once with how it lies.
TEST(VictimPair_PickingUpTheBodyEndsThePair) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    Run(s, t, 0.5, { 7, true }, c_Up);
    PairMove s_Drag;
    s_Drag.heldBody = 7;
    const auto e = s.Update(t + c_Tick, s_Drag, c_Out);
    CHECK(e.kind == Kind::End && e.outcome == PairOutcome::KnockedOut);
}

// The victim down already while the move still plays it (a snap of the neck, a choke going on):
// a moment without reading it is no end, or the partner's copy would drop mid-animation.
TEST(VictimPair_AReadGapKeepsThePairOfAVictimAlreadyDown) {
    for (const uint8_t s_Flags : { c_Dead, c_Out }) {
        VictimPairSender s;
        double t = 0.0;
        s.Update(t, { 7, true }, std::nullopt);
        CHECK(Run(s, t, 0.6, { 7, true }, s_Flags).kind == Kind::None);
        CHECK(Run(s, t, 0.1, {}, s_Flags).kind == Kind::None);
        CHECK(Run(s, t, 0.5, { 7, true }, s_Flags).kind == Kind::None);
        CHECK(s.Id() == 7 && s.Pair() == 1);
    }
}

// Picked up while it reads dead before its Pacify event: that may be a knock-out, so no kill is told.
TEST(VictimPair_ABodyPickedUpBeforeItsDeathHoldsIsNoKill) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    Run(s, t, 0.5, { 7, true }, c_Up);
    PairMove s_Drag;
    s_Drag.heldBody = 7;
    const auto e = s.Update(t + c_Tick, s_Drag, c_Dead);
    CHECK(e.kind == Kind::End && e.outcome == PairOutcome::None);
}

// The tail runs out with the NPC flickering between readings: no kill is guessed.
TEST(VictimPair_TheTailRunningOutGuessesNoKill) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    Run(s, t, 0.5, { 7, true }, c_Up);
    // Dead for six ticks (under deathConfirm), up for one, until 0.8 s; then dead to the end.
    const double s_LetGo = t;
    for (int i = 1; t - s_LetGo < 0.8; ++i)
        CHECK(s.Update(t += c_Tick, {}, i % 7 ? c_Dead : c_Up).kind == Kind::None);
    CHECK(s.Update(t += c_Tick, {}, c_Up).kind == Kind::None);
    const auto e = Run(s, t, 1.0, {}, c_Dead); // dead, not yet for deathConfirm, when the tail runs out
    CHECK(e.kind == Kind::End && e.outcome == PairOutcome::None);
    CHECK(t - s_LetGo < 1.1);
}

// A choke's victim can read dead (a knock-out before its Pacify event) while the move still
// holds it: its death is counted from the move letting go only, so the knock-out still settles.
TEST(VictimPair_DeadWhileHeldCountsFromTheLetGo) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    Run(s, t, 0.3, { 7, true }, c_Up);
    CHECK(Run(s, t, 0.6, { 7, true }, c_Dead).kind == Kind::None);
    CHECK(Run(s, t, 0.24, {}, c_Dead).kind == Kind::None);
    const auto e = Run(s, t, 0.2, {}, c_Out);
    CHECK(e.kind == Kind::End && e.outcome == PairOutcome::KnockedOut);
}

// A chain: 47 goes from one victim, down but not settled, straight to the next. The next one's
// takedown must stream from its start, so the first pair ends once the move is on the other.
TEST(VictimPair_TheMoveGoingOnToAnotherNpcEndsADownVictimsPair) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    Run(s, t, 0.5, { 7, true }, c_Up);
    const double s_Switch = t;
    const auto e = Run(s, t, 1.0, { 9, true }, c_Dead);
    CHECK(e.kind == Kind::End && e.id == 7 && e.outcome == PairOutcome::None);
    CHECK(t - s_Switch < 0.3);
    const auto b = s.Update(t + c_Tick, { 9, true }, std::nullopt);
    CHECK(b.kind == Kind::Begin && b.id == 9);
}

// Right after the move went on to another NPC, a tick that reads the old victim again (a misread
// of the move) begins no pair for it: the new one begins on the next tick that reads it, not a
// stray pair of the old one first.
TEST(VictimPair_AMisreadOfTheOldVictimAfterASwitchBeginsNothing) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    Run(s, t, 0.5, { 7, true }, c_Up);
    const auto e = Run(s, t, 1.0, { 9, true }, c_Up);
    CHECK(e.kind == Kind::End && e.id == 7);
    t += c_Tick;
    CHECK(s.Update(t, { 7, true }, c_Up).kind == Kind::None);
    t += c_Tick;
    const auto b = s.Update(t, { 9, true }, std::nullopt);
    CHECK(b.kind == Kind::Begin && b.id == 9 && b.pair == 2);
}

// The same when the old victim was already down when the move went on (its end tells the
// knock-out): a misread of it right after still begins nothing.
TEST(VictimPair_AMisreadAfterASwitchFromASettledVictimBeginsNothing) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    Run(s, t, 0.5, { 7, true }, c_Up);
    const auto e = Run(s, t, 1.0, { 9, true }, c_Out);
    CHECK(e.kind == Kind::End && e.id == 7 && e.outcome == PairOutcome::KnockedOut);
    t += c_Tick;
    CHECK(s.Update(t, { 7, true }, c_Out).kind == Kind::None);
    t += c_Tick;
    const auto b = s.Update(t, { 9, true }, std::nullopt);
    CHECK(b.kind == Kind::Begin && b.id == 9 && b.pair == 2);
}

// A move that really goes back to the old victim begins its pair on the second tick in a row that
// reads it; a scene reset forgets the switch.
TEST(VictimPair_TheOldVictimBeginsAgainOnceTheMoveStaysOnIt) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    Run(s, t, 0.5, { 7, true }, c_Up);
    Run(s, t, 1.0, { 9, true }, c_Up);
    const double s_Switched = t;
    const auto b = Run(s, t, 1.0, { 7, true }, c_Up);
    CHECK(b.kind == Kind::Begin && b.id == 7 && b.pair == 2);
    CHECK(t - s_Switched > 0.05 && t - s_Switched < 0.1);

    VictimPairSender r;
    double u = 0.0;
    r.Update(u, { 7, true }, std::nullopt);
    Run(r, u, 0.5, { 7, true }, c_Up);
    Run(r, u, 1.0, { 9, true }, c_Up);
    r.Reset();
    CHECK(r.Update(u + c_Tick, { 7, true }, std::nullopt).kind == Kind::Begin);
}

// One tick on another NPC (a misread) never switches, from a fight's finish wait or a tail: the
// coup de grace that follows is still this pair.
TEST(VictimPair_ASingleTickOnAnotherNpcNeverSwitches) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, false }, std::nullopt);
    Run(s, t, 1.0, { 7, false }, c_Up);
    PairMove s_Dazed;
    s_Dazed.finishable = 7;
    Run(s, t, 0.5, s_Dazed, c_Up);
    CHECK(s.WaitingForFinish());
    PairMove s_Misread = s_Dazed;
    s_Misread.candidate = 9;
    t += c_Tick;
    CHECK(s.Update(t, s_Misread, c_Up).kind == Kind::None);
    PairMove s_Finish = s_Dazed;
    s_Finish.candidate = 7;
    s_Finish.takedown = true;
    CHECK(Run(s, t, 0.3, s_Finish, c_Up).kind == Kind::None);
    CHECK(s.Id() == 7 && s.Pair() == 1);

    VictimPairSender u;
    double v = 0.0;
    u.Update(v, { 7, true }, std::nullopt);
    Run(u, v, 0.5, { 7, true }, c_Up);
    Run(u, v, 0.3, {}, c_Up); // the tail: let go, still up
    v += c_Tick;
    CHECK(u.Update(v, { 9, true }, c_Up).kind == Kind::None);
    const auto e = Run(u, v, 1.0, {}, c_Up);
    CHECK(e.kind == Kind::End && e.id == 7 && std::string(e.reason) == "the tail ran out");
}

// Two reads in a row means two reads of that NPC with no other between, a moment unread (0) not
// counting: a real switch through the move's read gaps costs one tick, not one per gap.
TEST(VictimPair_ASwitchThroughReadGapsCostsOneTick) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    Run(s, t, 0.5, { 7, true }, c_Up);
    Run(s, t, 0.3, {}, c_Up); // the tail
    t += c_Tick;
    CHECK(s.Update(t, { 9, true }, c_Up).kind == Kind::None);
    t += c_Tick;
    CHECK(s.Update(t, {}, c_Up).kind == Kind::None);
    t += c_Tick;
    const auto e = s.Update(t, { 9, true }, c_Up);
    CHECK(e.kind == Kind::End && e.id == 7);
    t += c_Tick;
    const auto b = s.Update(t, {}, std::nullopt);
    CHECK(b.kind == Kind::None);
    t += c_Tick;
    CHECK(s.Update(t, { 9, true }, std::nullopt).kind == Kind::Begin);
}

// Right after a pair ended any other way (here knocked out in its tail), a single read of an NPC
// (the old victim again, or a bystander) begins nothing; one read twice begins.
TEST(VictimPair_AMisreadRightAfterAnyEndBeginsNothing) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    Run(s, t, 0.5, { 7, true }, c_Up);
    const auto e = Run(s, t, 1.0, {}, c_Out);
    CHECK(e.kind == Kind::End && e.id == 7 && e.outcome == PairOutcome::KnockedOut);
    t += c_Tick;
    CHECK(s.Update(t, { 7, true }, c_Out).kind == Kind::None);
    t += c_Tick;
    CHECK(s.Update(t, { 9, true }, std::nullopt).kind == Kind::None);
    t += c_Tick;
    const auto b = s.Update(t, { 9, true }, std::nullopt);
    CHECK(b.kind == Kind::Begin && b.id == 9 && b.pair == 2);

    // Long after an end, and before any pair at all, the first read begins at once.
    VictimPairSender u;
    double v = 0.0;
    u.Update(v, { 7, true }, std::nullopt);
    Run(u, v, 0.5, { 7, true }, c_Up);
    Run(u, v, 1.0, {}, c_Out);
    Run(u, v, 0.5, {}, std::nullopt);
    CHECK(u.Update(v + c_Tick, { 9, true }, std::nullopt).kind == Kind::Begin);
}

// The victim can't be read for a tick (its transform, the NPC table refreshing): the pair holds.
TEST(VictimPair_AMomentUnreadableKeepsThePair) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    Run(s, t, 0.3, { 7, true }, c_Up);
    CHECK(Run(s, t, 0.1, { 7, true }, std::nullopt).kind == Kind::None);
    CHECK(Run(s, t, 0.3, { 7, true }, c_Up).kind == Kind::None);
    CHECK(s.Id() == 7 && s.Pair() == 1);
}

// The move holding a victim it can't read for a moment still holds it: the read gaps after that
// count from then, or a takedown whose victim is already out ends mid-animation.
TEST(VictimPair_TheMoveHoldsItWhileItCantBeRead) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    Run(s, t, 0.5, { 7, true }, c_Out);
    CHECK(Run(s, t, 0.15, { 7, true }, std::nullopt).kind == Kind::None);
    CHECK(Run(s, t, 0.1, {}, c_Out).kind == Kind::None); // a read gap of the move
    CHECK(Run(s, t, 0.5, { 7, true }, c_Out).kind == Kind::None);
    CHECK(s.Id() == 7 && s.Pair() == 1);

    // A fight let go standing just after: upWait still counts from the move's last hold.
    VictimPairSender f;
    double u = 0.0;
    f.Update(u, { 7, false }, std::nullopt);
    Run(f, u, 0.5, { 7, false }, c_Up);
    Run(f, u, 0.1, { 7, false }, std::nullopt);
    const double s_LetGo = u;
    const auto e = Run(f, u, 1.0, {}, c_Up);
    CHECK(e.kind == Kind::End && e.outcome == PairOutcome::None);
    CHECK(u - s_LetGo > 0.34);
}

TEST(VictimPair_AVictimThatCantBeReadEndsStanding) {
    VictimPairSender s;
    double t = 0.0;
    s.Update(t, { 7, true }, std::nullopt);
    Run(s, t, 0.3, { 7, true }, c_Up);
    const double s_Lost = t;
    const auto e = Run(s, t, 1.0, { 7, true }, std::nullopt);
    CHECK(e.kind == Kind::End && e.outcome == PairOutcome::None);
    CHECK(t - s_Lost > 0.19 && t - s_Lost < 0.3);
}

namespace {
MsgVictimPose Frame(uint64_t p_Id, uint16_t p_Pair, uint32_t p_Ms, bool p_Ended = false) {
    MsgVictimPose m;
    m.id = p_Id;
    m.pair = p_Pair;
    m.body.timeMs = p_Ms;
    m.ended = p_Ended;
    return m;
}
}

TEST(VictimPairReceiver_PlaysOnePairInOrder) {
    using A = VictimPairReceiver::Accept;
    VictimPairReceiver r;
    CHECK(r.Receive(Frame(7, 1, 100)) == A::Begin);
    CHECK(r.Receive(Frame(7, 1, 133)) == A::Frame);
    CHECK(r.Receive(Frame(7, 1, 120)) == A::Drop); // overtaken
    CHECK(r.Receive(Frame(7, 1, 133)) == A::Drop); // a duplicate
    CHECK(r.Receive(Frame(7, 1, 166, true)) == A::End);
    CHECK(r.Ended());
    CHECK(r.Receive(Frame(7, 1, 200)) == A::Drop); // late frames can't restart an ended pair
}

// An end and the next pair's beginning in the same millisecond, and late frames of the old one.
TEST(VictimPairReceiver_TheNextPairIsTheNextNumber) {
    using A = VictimPairReceiver::Accept;
    VictimPairReceiver r;
    r.Receive(Frame(7, 1, 100));
    CHECK(r.Receive(Frame(7, 1, 166, true)) == A::End);
    CHECK(r.Receive(Frame(7, 2, 166)) == A::Begin); // the same NPC taken again
    CHECK(r.Receive(Frame(7, 1, 150)) == A::Drop);
    CHECK(r.Receive(Frame(7, 2, 200)) == A::Frame);
    CHECK(r.Id() == 7 && r.Pair() == 2);
}

// Every frame of a pair lost, only its reliable end arrives: the outcome must still be applied.
TEST(VictimPairReceiver_AnEndAloneStillCounts) {
    using A = VictimPairReceiver::Accept;
    VictimPairReceiver r;
    r.Receive(Frame(7, 1, 100));
    CHECK(r.Receive(Frame(9, 2, 300, true)) == A::Begin);
    CHECK(r.Id() == 9 && r.Ended());
    CHECK(r.Receive(Frame(9, 2, 250)) == A::Drop);
}

// A pair's reliable end, resent after a loss, arrives after the next pair's first unreliable
// frames: its outcome still has to be applied, though its frames are stale.
TEST(VictimPairReceiver_AnOlderPairsLateEndStillTellsItsOutcome) {
    using A = VictimPairReceiver::Accept;
    VictimPairReceiver r;
    r.Receive(Frame(7, 1, 100));
    CHECK(r.Receive(Frame(9, 2, 300)) == A::Begin);
    CHECK(r.Receive(Frame(7, 1, 250)) == A::Drop);
    CHECK(r.Receive(Frame(7, 1, 260, true)) == A::LateEnd);
    CHECK(r.Id() == 9 && r.Pair() == 2 && !r.Ended());
    CHECK(r.Receive(Frame(9, 2, 333)) == A::Frame);
}

TEST(VictimPairReceiver_PairNumbersWrap) {
    using A = VictimPairReceiver::Accept;
    VictimPairReceiver r;
    r.Receive(Frame(7, 0xffff, 100));
    CHECK(r.Receive(Frame(8, 0, 200)) == A::Begin);
    CHECK(r.Receive(Frame(7, 0xffff, 300)) == A::Drop);
}
