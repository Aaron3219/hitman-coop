#pragma once

#include <cstdint>
#include <string>

class ZActor;
class ZSpatialEntity;
struct SMatrix;

// Places characters the mod moves itself (the partner's stand-in, the NPCs the partner's game runs,
// the partner's takedown victim) so that the game's own motion component agrees with the placement:
// see ActorMotionCode.h for why the spatial entity alone isn't enough.
namespace ActorMotion {
    // Finds the component's rotation setter. Returns "on (+0x...)" or "off: <why>", for the log.
    std::string Install();
    bool Installed();

    // Puts p_Actor (whose spatial entity is p_Spatial) at p_Matrix, and its motion component's
    // rotation with it. Main thread only, like the game's own motion loop.
    void Place(ZSpatialEntity* p_Spatial, ZActor* p_Actor, const SMatrix& p_Matrix);

    // A puppet has no movement of its own: while an NPC is a puppet (CrashGuards::SetPuppet), the
    // game does not advance its movement order (ActorMotionCode.h). Detours the motion loop's
    // order update. Returns "on (+0x...)" or "off: <why>", for the log; off, a puppet that was
    // walking keeps walking until its order is done, as before.
    std::string InstallOrderHold();
    bool OrderHoldInstalled();
    // Puts the game's code back. At unload.
    void Uninstall();
    // Test (orderhold off): the orders of puppets advance again, for comparisons.
    void SetOrderHold(bool p_On);
    bool OrderHoldOn();
    // Order updates not run for puppets since the start.
    uint32_t HeldOrderUpdates();

    // How the placements went since the last call, for the perf line; empty when there were none.
    std::string TakeReport();
}
