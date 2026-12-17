#pragma once

// When our 47's paired move may begin a victim pair, when subdue alignment is active
// and which NPCs the partner's puppet stream leaves alone
// because the move named them. Plain values in, so this is tested on its own
// (plugin/tests/TestLocalPairGates.cpp); SdkWorld reads the game state.

#include <algorithm>
#include <cstdint>
#include <vector>

namespace LocalPairGates {

// The selector can disappear while 47 aligns. Remember the preview for that gap,
// but leave the NPC under the partner's control until a move actually begins.
struct SubdueSelection {
    uint64_t id = 0;
    double until = 0;

    uint64_t Update(double p_Now, uint64_t p_Target, bool p_Aligning) {
        if (p_Target) {
            id = p_Target;
            until = p_Now + 0.2;
        }
        return p_Aligning && p_Now < until ? id : 0;
    }
};

// ZHM5MovementCoupDeGrace and related EBaseMovementType values.
inline constexpr int32_t c_AlignMovement = 3;
inline constexpr int32_t c_CloseCombatMovement = 16;
inline constexpr int32_t c_GrabVictimMovement = 20;
inline constexpr int32_t c_CoupDeGrace = 26;

// Keep the old conservative behavior when the hero movement slot is unreadable.
// Once readable, -1 is EBaseMovementType::eMovementNone, not an alignment.
inline bool SubdueAligning(bool p_MovementAvailable, int32_t p_MovementType, bool p_PairedMove) {
    return !p_MovementAvailable || p_PairedMove || p_MovementType == c_AlignMovement ||
        p_MovementType == c_CloseCombatMovement || p_MovementType == c_GrabVictimMovement;
}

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

// The NPCs 47's paired move named in the last moments (its candidate, each frame). The move's read
// can jump for a frame (to 0, to another NPC, back to the last victim), and the pair that streams
// the NPC it is really on begins only on a later send tick. Until then the partner's puppet stream
// must not place or pose that NPC (placing it undoes the move's line-up), so none of these is
// driven by it for the read grace after it was last named (CanDriveNpc), and one the session wants
// as a puppet is made one again on the frame it drops out. A misread doesn't hand an NPC back and
// forth: it only pauses the stream on a bystander for a moment.
class RecentCandidates {
public:
    // Once a frame: the move's candidate (0: none) and the pair sender's read grace. Returns the
    // NPCs that dropped out this frame (the world hands those back to the partner's stream).
    std::vector<uint64_t> Update(double p_Now, uint64_t p_Candidate, double p_Grace) {
        // Dropped after the grace and a frame not naming it besides (after a frame hitch longer
        // than the grace, one frame not naming it doesn't drop it yet).
        std::vector<uint64_t> s_Dropped;
        std::erase_if(m_Named, [&](const Named& p_Named) {
            if (p_Now - p_Named.at <= p_Grace || p_Named.id == p_Candidate || p_Named.id == m_Previous)
                return false;
            s_Dropped.push_back(p_Named.id);
            return true;
        });
        m_Previous = p_Candidate;
        if (!p_Candidate)
            return s_Dropped;
        for (auto& s_Named : m_Named)
            if (s_Named.id == p_Candidate) {
                s_Named.at = p_Now;
                return s_Dropped;
            }
        m_Named.push_back({ p_Candidate, p_Now });
        return s_Dropped;
    }

    template <class F>
    bool Any(F&& p_Match) const {
        return std::any_of(m_Named.begin(), m_Named.end(), [&](const Named& p_Named) { return p_Match(p_Named.id); });
    }

    void Reset() {
        m_Named.clear();
        m_Previous = 0;
    }

private:
    struct Named {
        uint64_t id;
        double at;
    };
    std::vector<Named> m_Named;
    uint64_t m_Previous = 0; // the candidate on the previous frame
};

} // namespace LocalPairGates
