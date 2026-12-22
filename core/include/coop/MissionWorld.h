#pragma once

#include <cstdint>
#include <vector>

#include "Catalogue.h"
#include "MissionAct.h"
#include "StateStream.h"

namespace coop {

// What core needs from the game for mission sync (docs/sync-design.md, 4.10), beside IGameWorld.
// Implemented by the plugin's SdkWorld; the tests and the bot use their own.
struct MissionCatalogueEntry {
    uint64_t key = 0;        // the key both games name the state holder by
    uint32_t brick = 0;      // its brick, as an index into the bricks returned with it
    state::Value::Kind kind = state::Value::Kind::Bool;
    bool steps = false; // something steps it from what it holds: a counter, a toggle, a machine told "next state"
};

// What became of a host value given to this game to apply.
enum class ApplyOutcome : uint8_t {
    Already, // it held the value: nothing was signalled
    Applied, // an input was signalled or the field written; the read-back says what it holds now
    Refused, // this game has no way to set it to that value; the read-back says what it holds
    Gone,    // it can be neither set nor read now
};

// What the host's game made of a guest's act.
enum class ActResult : uint8_t {
    Done,       // its output ran here
    AlreadySo,  // everything it does is so here already (the host's player was first): nothing ran
    Impossible, // it cannot happen in this game (any more)
    Later,      // not yet: something before it is still being worked on
};

class IMissionWorld {
public:
    virtual ~IMissionWorld() = default;

    // The catalogue of the mission now loaded: every brick with its digest, and every state holder.
    // False while there is none (no mission, still loading). The same until the scene changes.
    virtual bool MissionCatalogue(std::vector<catalogue::BrickDigest>& p_Bricks, std::vector<MissionCatalogueEntry>& p_Entries) = 0;

    // Every state holder's value now, in the catalogue's order. False if the catalogue is gone (the
    // scene changed); a holder that cannot be read keeps its last value.
    virtual bool ReadMissionValues(std::vector<state::Value>& p_Values) = 0;

    // Mission sync applies the other game's value of a state holder (the host's here, or one the guest
    // offered the host): signals its native input or writes its field inside the apply scope, unless it
    // already holds the value. p_ReadBack is what it holds afterwards, for every outcome but Gone.
    virtual ApplyOutcome ApplyMissionValue(size_t /*p_Entry*/, const state::Value& /*p_Value*/, state::Value& /*p_ReadBack*/) {
        return ApplyOutcome::Gone;
    }

    // Which of the catalogue's entries mission sync keeps equal from now on (empty: none), and whether
    // the guest's acts go through it. Whatever else shares those has to leave them alone.
    virtual void MissionSyncTakes(const std::vector<bool>& /*p_Entries*/, bool /*p_Acts*/) {}

    // Guest: the acts whose outputs this game holds since the last call, in order.
    virtual void TakeActs(std::vector<MissionAct>& /*p_Acts*/) {}
    // Host: what earlier messages of the guest's asked for is not all done yet (an item it picked up is
    // still on its way here). Until then its values here do not show what they will.
    virtual bool CarryingOut() { return false; }
    // Host: runs the act's output here. The game says whether it can; it does not ask the interaction's
    // own condition (docs/sync-design.md, 4.5).
    virtual ActResult PerformAct(const MissionAct& /*p_Act*/) { return ActResult::Impossible; }
    // Guest: how a held act ended, exactly once for each. Done: its output runs here too. Anything
    // else: it is dropped, may be done again, and the player is told why.
    virtual void ResolveAct(const MissionAct& /*p_Act*/, ActVerdict /*p_Verdict*/) {}
};

} // namespace coop
