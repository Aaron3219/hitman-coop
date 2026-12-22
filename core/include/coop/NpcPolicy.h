#pragma once

#include <cstdint>
#include <optional>

namespace coop::npcs {

// Which game drives an NPC (docs/sync-design.md, 4.8): one pure decision the host makes for every
// NPC, from facts the session gathers. Ranked, first that applies:
//   contact    the host's 47 is on it (a fight, a choke, a takedown): the host's
//   chase      it is after the client's 47 (an arrest, say): the client's, wherever the players stand
//   story      a story scene with it runs in one game: that game's (who runs the scene; today worked
//              out from Talk To grants and scene claims, from step 3 the scene table's runner)
//   busy       alert, searching, investigating: it stays where it is, its search goes on there
//   hold       it changed hands a moment ago: it stays a while
//   talk       a story Talk To prompt is on it and a player is near: the nearer player's
//   proximity  the host leads: the client runs only what is near its own 47 and away from the host's
// A dead or knocked-out NPC is not decided here (its body has its own channel).

constexpr uint8_t c_Host = 0;   // NpcOwner_Host
constexpr uint8_t c_Client = 1; // NpcOwner_Client

struct OwnerInputs {
    uint8_t current = c_Host;        // who drives it now
    bool aliveAndConscious = true;
    bool hostContact = false;        // the host's 47 is on it
    bool chasingClient = false;      // it is after the client's 47
    std::optional<uint8_t> story;    // the game that runs its story scene, if one does
    bool busy = false;               // alert, searching, investigating
    bool held = false;               // changed hands within the hold time
    bool talkTarget = false;         // a story Talk To prompt is on it
    float toHost = 0.f;              // from the host's 47
    float toClient = 0.f;            // from the client's 47
};

struct OwnerConfig {
    float hostKeepRange = 40.f;  // within this of the host's 47 it stays the host's
    float claimRange = 25.f;     // the client takes what is within this of its 47...
    float hysteresis = 8.f;      // ...and nearer to it than to the host's by this much
    float releaseRange = 36.f;   // and gives it back beyond this
    float hostTakeRange = 32.f;  // or once the host's 47 comes within this
    float talkRange = 8.f;       // a Talk To target goes to a player within this...
    float talkMargin = 1.5f;     // ...who is nearer than the other by this much
};

enum class Reason : uint8_t { None, NotDecided, Contact, Chase, Story, Busy, Hold, Talk, Proximity };

struct OwnerDecision {
    uint8_t owner = c_Host;      // who drives it from now (the current one if nothing changes)
    Reason reason = Reason::None; // the rank that decided it
};

OwnerDecision ChooseNpcOwner(const OwnerInputs& p_In, const OwnerConfig& p_Config);

const char* ReasonName(Reason p_Reason);

} // namespace coop::npcs
