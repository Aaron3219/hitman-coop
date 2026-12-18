#pragma once

#include "Protocol.h"

namespace coop {

// One lifecycle per actor and scene epoch. The host keeps the commit seed
// until a snapshot proves the guest accepted it, even across a long stall.
struct NpcDriver {
    enum class Phase { Stable, Offered, Ready, AwaitingSnapshot, Absent };

    uint8_t owner = NpcOwner_Host;
    uint32_t version = 0;
    Phase phase = Phase::Stable;
    NpcOwnership offer;
    double expires = 0;
    double changedAt = -1;
    double poseUntil = 0;

    bool Negotiating() const { return phase == Phase::Offered || phase == Phase::Ready; }

    void Propose(const NpcOwnership& p_Offer, double p_Now) {
        offer = p_Offer;
        expires = p_Now + 1.5;
        phase = Phase::Offered;
    }

    void Reconsider(uint8_t p_Owner, OwnerReason p_Reason, double p_Now) {
        if (Negotiating() && (expires <= p_Now || offer.owner != p_Owner || offer.reason != p_Reason))
            phase = Phase::Stable;
    }

    bool Matches(const NpcOwnership& p_Reply) const {
        return (Negotiating() || phase == Phase::AwaitingSnapshot) &&
            offer.authority == p_Reply.authority && offer.owner == p_Reply.owner;
    }

    void Commit(const NpcOwnership& p_Change, bool p_Local, double p_Now) {
        const bool s_NeedReceipt = phase == Phase::Ready && !p_Local && Matches(p_Change);
        owner = p_Change.owner;
        version = p_Change.authority;
        changedAt = p_Change.reason == OwnerReason::Director ? -1 : p_Now;
        poseUntil = p_Local ? p_Now + 1.0 : 0;
        phase = s_NeedReceipt ? Phase::AwaitingSnapshot : Phase::Stable;
        if (s_NeedReceipt)
            offer = p_Change;
    }

    // Called only for a newer snapshot from the current driver. Silence
    // alone must never transfer ownership.
    void Observe(bool p_Present) {
        if (!p_Present)
            phase = Phase::Absent;
        else if (phase == Phase::AwaitingSnapshot || phase == Phase::Absent)
            phase = Phase::Stable;
    }
};

}
