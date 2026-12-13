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

// Subdue targeting (un-puppeting the NPC under 47's prompt) stays off for the whole pair, read gaps
// of the move included, except while the session says the pair only waits for a fight's finish.
TEST(LocalPairGates_SubdueTargetingIsOnlyBackForAFinishWait) {
    CHECK(!SubdueTargetingOff(false, false, false)); // no pair
    CHECK(SubdueTargetingOff(true, true, false));    // the move holds the victim
    CHECK(SubdueTargetingOff(true, false, false));   // a read gap or a tail, nothing to finish
    CHECK(!SubdueTargetingOff(true, false, true));   // waiting for the finish
    CHECK(SubdueTargetingOff(true, true, true));     // the finish begins (before the session hears)
}
