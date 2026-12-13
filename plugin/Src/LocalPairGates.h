#pragma once

// When our 47's paired move may begin a victim pair, and when subdue targeting (un-puppeting the
// NPC under 47's prompt) is on during one. Plain values in, so this is tested on its own
// (plugin/tests/TestLocalPairGates.cpp); SdkWorld reads the game state.

#include <cstdint>

namespace LocalPairGates {

// ZHM5MovementCoupDeGrace's EBaseMovementType.
inline constexpr int32_t c_CoupDeGrace = 26;

// A coup de grace on an NPC already down (the game's "pacified" kind, on an unconscious body) has
// nothing the partner's game can play: its body sync has it, so no pair begins. Only that move: a
// takedown whose victim reads down early (dead until its Pacify event) keeps its pair, and can
// begin one again if that pair ended mid-move.
inline bool SkipDownCandidate(int32_t p_MovementType, bool p_IsHeldVictim, bool p_Down) {
    return p_MovementType == c_CoupDeGrace && p_Down && !p_IsHeldVictim;
}

// Off for the whole pair (the move's read gaps and the tail included, or an NPC nearby would be
// un-puppeted and puppeted again each gap), except while the session says it only waits for a
// fight's finish (VictimPairSender::WaitingForFinish): the next NPC 47 goes for then isn't still
// the partner's puppet. A move holding a victim turns it off at once, before the session hears.
inline bool SubdueTargetingOff(bool p_PairHeld, bool p_MoveHoldsIt, bool p_WaitsForFinish) {
    return p_PairHeld && (p_MoveHoldsIt || !p_WaitsForFinish);
}

} // namespace LocalPairGates
