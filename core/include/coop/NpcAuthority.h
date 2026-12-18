#pragma once

#include "Session.h"

namespace coop {

inline const char* OwnerReasonName(OwnerReason reason) {
    switch (reason) {
        case OwnerReason::Proximity: return "proximity";
        case OwnerReason::Investigation: return "investigation";
        case OwnerReason::Scene: return "scene";
        case OwnerReason::Talk: return "talk";
        case OwnerReason::Director: return "director";
        case OwnerReason::Chase: return "chase";
        case OwnerReason::Contact: return "contact";
        case OwnerReason::Recovery: return "recovery";
    }
    return "unknown";
}

// Use only successive samples from one driver. A teleport or a stale
// baseline gives no useful estimate of the actor's current motion.
inline void EstimateMotion(NpcOwnership& seed, const Transform& previous, double elapsed) {
    seed.velocity = seed.angularVelocity = {};
    if (!(elapsed >= .001 && elapsed <= .5))
        return;
    const float inv = 1.f / static_cast<float>(elapsed);
    const auto linear = (seed.xf.pos - previous.pos) * inv;
    if (Length(linear) <= 100.f)
        seed.velocity = linear;
    const auto q = Normalize(Multiply(seed.xf.rot, Conjugate(previous.rot)));
    const Vec3 axis { q.x, q.y, q.z };
    const float len = Length(axis);
    const float speed = 2.f * std::atan2(len, std::abs(q.w)) * inv;
    if (len > 1e-5f && speed <= 100.f)
        seed.angularVelocity = axis * ((q.w < 0.f ? -speed : speed) / len);
}

struct OwnerDecision {
    uint8_t owner;
    OwnerReason reason;
};

struct NpcClaims {
    bool hostContact, clientContact, clientChase, directed;
    bool hostTalk, clientTalk, hostScene, clientScene;
    bool hostInvestigation, clientInvestigation;
    bool held, talkTarget;
};

// Host policy only. The caller still has to negotiate a safe transfer.
inline OwnerDecision ChooseNpcOwner(const NpcClaims& c, uint8_t current, float host, float client, const SessionConfig& config) {
    const auto choose = [current](bool h, bool g, OwnerReason reason) -> OwnerDecision {
        return { h == g ? current : static_cast<uint8_t>(h ? NpcOwner_Host : NpcOwner_Client), reason };
    };
    if (c.hostContact || c.clientContact)
        return { static_cast<uint8_t>(c.hostContact ? NpcOwner_Host : NpcOwner_Client), OwnerReason::Contact };
    if (c.clientChase)
        return { NpcOwner_Client, OwnerReason::Chase };
    if (c.directed)
        return { NpcOwner_Host, OwnerReason::Director };
    if (c.hostTalk || c.clientTalk)
        return choose(c.hostTalk, c.clientTalk, OwnerReason::Talk);
    if (c.hostScene || c.clientScene)
        return choose(c.hostScene, c.clientScene, OwnerReason::Scene);
    if (c.hostInvestigation || c.clientInvestigation)
        return choose(c.hostInvestigation, c.clientInvestigation, OwnerReason::Investigation);
    if (c.held)
        return { current, OwnerReason::Proximity };

    // Both players can reach the same prompt. Avoid waking a different
    // AI just because one player walked past the other.
    constexpr float range = 8.f, margin = 1.5f;
    if (c.talkTarget && (host <= range || client <= range ||
        (current == NpcOwner_Client && client <= range + margin))) {
        if (host <= range && client <= range)
            return { current, OwnerReason::Proximity };
        return choose(host + margin < client, client + margin < host, OwnerReason::Proximity);
    }
    if (current == NpcOwner_Host && host > config.ownerHostKeepRange &&
        client <= config.ownerClaimRange && client + config.ownerHysteresis < host)
        return { NpcOwner_Client, OwnerReason::Proximity };
    if (current == NpcOwner_Client && (client > config.ownerReleaseRange || host <= config.ownerHostTakeRange))
        return { NpcOwner_Host, OwnerReason::Proximity };
    return { current, OwnerReason::Proximity };
}

inline bool NeedsPreparation(OwnerReason reason) {
    return reason != OwnerReason::Contact && reason != OwnerReason::Chase && reason != OwnerReason::Recovery;
}

}
