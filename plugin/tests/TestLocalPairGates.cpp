#include "LocalPairGates.h"
#include "TestFramework.h"

using namespace LocalPairGates;

namespace {
constexpr int32_t c_SnapNeck = 35;
}

// A coup de grace on an NPC already out (the game's "pacified" kind) has nothing the partner can
// play: no pair. Any other move on a victim that reads down keeps its pair, so one that ended
// mid-move (a moment unreadable) can begin again and stream the rest.
TEST(LocalPairGates_OnlyACoupDeGraceOnADownedNpcIsSkipped) {
    CHECK(c_CoupDeGrace == 26); // EBaseMovementType::eMovementCoupDeGrace
    CHECK(SkipDownCandidate(c_CoupDeGrace, false, true));
    CHECK(!SkipDownCandidate(c_CoupDeGrace, false, false)); // the dazed one: the fight's finish
    CHECK(!SkipDownCandidate(c_CoupDeGrace, true, true));   // the held victim going down
    CHECK(!SkipDownCandidate(c_SnapNeck, false, true));     // a takedown whose victim reads dead early
}

// An idle hero's movement is -1 (eMovementNone) when the slot is readable; that is a preview, not
// an alignment, so it must not release the partner's puppet. An unreadable slot keeps the old
// conservative alignment path.
TEST(LocalPairGates_SubdueAlignmentNeedsAMovementOrReadableSlot) {
    CHECK(!SubdueAligning(true, -1, false));
    CHECK(!SubdueAligning(true, 36, false)); // eMovementLocomotion
    CHECK(SubdueAligning(true, -1, true));   // paired move candidate/takedown
    CHECK(SubdueAligning(true, c_AlignMovement, false));
    CHECK(SubdueAligning(true, c_CloseCombatMovement, false));
    CHECK(SubdueAligning(true, c_GrabVictimMovement, false));
    CHECK(SubdueAligning(false, -1, false)); // slot not found
}

// Subdue targeting (un-puppeting the NPC under 47's prompt) stays off for the whole pair, read gaps
// of the move included, except while the session says the pair only waits for a fight's finish.
TEST(LocalPairGates_PreviewDoesNotReleaseAPuppetButAlignmentSurvivesASelectorGap) {
    SubdueSelection s_Selection;
    CHECK(s_Selection.Update(1.0, 7, false) == 0);
    CHECK(s_Selection.Update(1.1, 0, true) == 7);
    CHECK(s_Selection.Update(1.2, 8, true) == 8);
    CHECK(s_Selection.Update(1.3, 8, false) == 0);
    CHECK(s_Selection.Update(1.6, 0, true) == 0);
    CHECK(s_Selection.Update(1.7, 9, true) == 9);
    s_Selection = {};
    CHECK(s_Selection.Update(1.8, 0, true) == 0);
}

TEST(LocalPairGates_SubdueTargetingIsOnlyBackForAFinishWait) {
    CHECK(!SubdueTargetingOff(false, false, false)); // no pair
    CHECK(SubdueTargetingOff(true, true, false));    // the move holds the victim
    CHECK(SubdueTargetingOff(true, false, false));   // a read gap or a tail, nothing to finish
    CHECK(!SubdueTargetingOff(true, false, true));   // waiting for the finish
    CHECK(SubdueTargetingOff(true, true, true));     // the finish begins (before the session hears)
}

namespace {
constexpr uint64_t c_X = 1, c_Y = 2, c_Z = 3;
constexpr double c_Grace = 0.2;

bool Named(const RecentCandidates& p_Recent, uint64_t p_Id) {
    return p_Recent.Any([&](uint64_t p_Named) { return p_Named == p_Id; });
}
}

// Every NPC the move named stays off the partner's puppet stream for the read grace after it was
// last named: the next victim from the first frame the move holds it until its pair begins.
TEST(RecentCandidates_TheMovesNpcFromItsFirstFrameForTheReadGrace) {
    RecentCandidates s_Recent;
    s_Recent.Update(0.00, c_Y, c_Grace);
    CHECK(Named(s_Recent, c_Y));
    s_Recent.Update(0.15, c_Y, c_Grace);           // still named: seen again
    s_Recent.Update(0.30, 0, c_Grace);
    CHECK(Named(s_Recent, c_Y));
    s_Recent.Update(0.36, 0, c_Grace);
    CHECK(!Named(s_Recent, c_Y));
    CHECK(!Named(s_Recent, 0));
}

// A misread on another NPC (or back on the last victim) for a frame doesn't drop the one the move
// is really on: both stay off the stream, neither is handed back and forth.
TEST(RecentCandidates_AMisreadKeepsEveryNpcTheMoveNamed) {
    RecentCandidates s_Recent;
    s_Recent.Update(0.00, c_X, c_Grace);
    s_Recent.Update(0.03, c_Y, c_Grace);
    s_Recent.Update(0.06, c_Z, c_Grace);           // one frame on a bystander
    s_Recent.Update(0.09, c_X, c_Grace);           // one frame on the last victim
    s_Recent.Update(0.12, c_Y, c_Grace);
    CHECK(Named(s_Recent, c_X) && Named(s_Recent, c_Y) && Named(s_Recent, c_Z));
    s_Recent.Update(0.27, c_Y, c_Grace);           // the bystander's moment is over
    CHECK(Named(s_Recent, c_Y) && !Named(s_Recent, c_Z));
    CHECK(Named(s_Recent, c_X));
    s_Recent.Update(0.30, c_Y, c_Grace);
    CHECK(!Named(s_Recent, c_X));
}

// Each one is told on the frame it drops out, so the world can make it the partner's puppet again
// right then (if the session wants it as one) instead of leaving it on its own AI.
TEST(RecentCandidates_SaysWhichDropOut) {
    RecentCandidates s_Recent;
    CHECK(s_Recent.Update(0.00, c_Y, c_Grace).empty());
    CHECK(s_Recent.Update(0.10, c_Z, c_Grace).empty());
    const auto s_First = s_Recent.Update(0.21, 0, c_Grace);
    CHECK(s_First.size() == 1 && s_First[0] == c_Y);
    const auto s_Second = s_Recent.Update(0.31, 0, c_Grace);
    CHECK(s_Second.size() == 1 && s_Second[0] == c_Z);
    CHECK(s_Recent.Update(0.40, 0, c_Grace).empty());
}

// A frame hitch longer than the grace, then one frame not naming it, doesn't drop it: it drops
// once a frame after the grace hasn't named it either.
TEST(RecentCandidates_AHitchAndOneGapFrameKeepIt) {
    RecentCandidates s_Recent;
    s_Recent.Update(0.00, c_Y, c_Grace);
    s_Recent.Update(0.10, c_Y, c_Grace);
    CHECK(s_Recent.Update(0.40, 0, c_Grace).empty()); // the first frame after a 0.3 s hitch
    CHECK(Named(s_Recent, c_Y));
    s_Recent.Update(0.42, c_Y, c_Grace);
    CHECK(s_Recent.Update(0.70, c_Z, c_Grace).empty());
    const auto s_Dropped = s_Recent.Update(0.72, 0, c_Grace);
    CHECK(s_Dropped.size() == 1 && s_Dropped[0] == c_Y);
}

// The grace is the one passed (the session's), kept up to and including it.
TEST(RecentCandidates_TheGraceIsTheOnePassed) {
    RecentCandidates s_Recent;
    s_Recent.Update(0.00, c_Y, 0.25);
    s_Recent.Update(0.25, 0, 0.25);
    CHECK(Named(s_Recent, c_Y));
    s_Recent.Update(0.26, 0, 0.25);
    CHECK(!Named(s_Recent, c_Y));
}

// A scene change forgets them.
TEST(RecentCandidates_ResetForgets) {
    RecentCandidates s_Recent;
    s_Recent.Update(0.00, c_Y, c_Grace);
    s_Recent.Reset();
    CHECK(!Named(s_Recent, c_Y));
    CHECK(s_Recent.Update(0.01, 0, c_Grace).empty());
}
