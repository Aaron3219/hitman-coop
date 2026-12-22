#include "coop/NpcPolicy.h"

#include <algorithm>

namespace coop::npcs {

OwnerDecision ChooseNpcOwner(const OwnerInputs& p_In, const OwnerConfig& p_Config) {
    if (!p_In.aliveAndConscious)
        return { p_In.current, Reason::NotDecided };
    if (p_In.hostContact)
        return { c_Host, Reason::Contact };
    // Run here it would be a puppet in the client's game, frozen halfway through what it does to
    // the client's 47 (an arrest crashed the client's game).
    if (p_In.chasingClient)
        return { c_Client, Reason::Chase };
    if (p_In.story)
        return { *p_In.story, Reason::Story };
    if (p_In.busy)
        return { p_In.current, Reason::Busy };
    if (p_In.held)
        return { p_In.current, Reason::Hold };

    // A Talk To target runs in the game of the player approaching it, while they wait for its prompt.
    if (p_In.talkTarget && std::min(p_In.toHost, p_In.toClient) <= p_Config.talkRange) {
        if (p_In.toHost + p_Config.talkMargin < p_In.toClient)
            return { c_Host, Reason::Talk };
        if (p_In.toClient + p_Config.talkMargin < p_In.toHost)
            return { c_Client, Reason::Talk };
        return { p_In.current, Reason::Talk };
    }

    // The host leads: within its keep range an NPC is the host's; the client runs what is near its
    // own 47 and nearer to it by a margin, and gives it back beyond its release range or once the
    // host's 47 comes close. ("Whoever is nearer" had every NPC on a line between the players flip.)
    const bool s_HostKeeps = p_In.toHost <= p_Config.hostKeepRange;
    if (p_In.current == c_Host && !s_HostKeeps && p_In.toClient <= p_Config.claimRange &&
        p_In.toClient + p_Config.hysteresis < p_In.toHost)
        return { c_Client, Reason::Proximity };
    if (p_In.current == c_Client && (p_In.toClient > p_Config.releaseRange || p_In.toHost <= p_Config.hostTakeRange))
        return { c_Host, Reason::Proximity };
    return { p_In.current, Reason::Proximity };
}

const char* ReasonName(Reason p_Reason) {
    switch (p_Reason) {
    case Reason::NotDecided: return "not decided";
    case Reason::Contact: return "contact";
    case Reason::Chase: return "chase";
    case Reason::Story: return "story";
    case Reason::Busy: return "busy";
    case Reason::Hold: return "hold";
    case Reason::Talk: return "talk";
    case Reason::Proximity: return "proximity";
    default: return "none";
    }
}

} // namespace coop::npcs
