#pragma once

#include <string>

class ZActor;
class ZSpatialEntity;
struct SMatrix;
namespace ActorMotionCode { struct Heights; }

// Places characters the mod moves itself (the partner's stand-in, the NPCs the partner's game runs,
// the partner's takedown victim) so that the game's own motion component agrees with the placement:
// see ActorMotionCode.h for why the spatial entity alone isn't enough.
namespace ActorMotion {
    // Finds the component's rotation setter. Returns "on (+0x...)" or "off: <why>", for the log.
    std::string Install();
    bool Installed();
    unsigned PendingRows(ZActor* p_Actor, const SMatrix& p_Target, ActorMotionCode::Heights* p_Heights = nullptr);
    bool PendingMove(ZActor* p_Actor, const SMatrix& p_Target);

    // Puts p_Actor (whose spatial entity is p_Spatial) at p_Matrix, and its motion component's
    // position and rotation with it. Main thread only, like the game's own motion loop.
    void Place(ZSpatialEntity* p_Spatial, ZActor* p_Actor, const SMatrix& p_Matrix);

    // How the placements went since the last call, for the perf line; empty when there were none.
    std::string TakeReport();
}
