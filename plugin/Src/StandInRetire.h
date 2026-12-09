#pragma once

#include <functional>
#include <string>

// How the stand-in leaves with a scene. The mod spawns it with ZEntityManager::NewEntity, so the
// scene doesn't own it: the scene's clear deactivates it like every entity in the game's activation
// registry, but only deletes what it owns (docs/rc-e-standin-render-node.md).
namespace StandInRetire {
    enum class Outcome {
        None,
        Deleted,
        Kept,
    };

    struct Result {
        Outcome outcome = Outcome::None;
        std::string lists; // the actor manager's lists that still held it, when kept
    };

    // The game's clear (ZEntitySceneContext::ClearScene, 3.300.0) first deactivates every entity in
    // its activation registry, the stand-in with them. Then one step deletes the scene's entities:
    // the actor manager, whose destructor takes every actor off its lists, and the bricks with the
    // NPCs. The rest of the clear then tears down what those used (render side included). So:
    //   1. the mod lets go of the stand-in and everything else of the scene's (p_LetGo);
    //   2. the game's clear runs (p_GameClear). It calls the callback it is given right after that
    //      step (SceneClearHook), and then, if no list of the actor manager holds the stand-in
    //      (p_ListsHolding returns ""), it is deleted (p_Delete): like the NPCs, inside the clear.
    // Deleted before the clear, Deactivate had only queued its removal and the manager's frame
    // update walked the freed actor (+0x16dc48). Deleted after the whole clear, the render thread
    // crashed on its render nodes. If the step isn't reached, it is kept, never deleted late.
    template <class LetGo, class GameClear, class ListsHolding, class Delete>
    Result AroundClear(bool p_HasStandIn, LetGo&& p_LetGo, GameClear&& p_GameClear, ListsHolding&& p_ListsHolding, Delete&& p_Delete) {
        p_LetGo();

        Result s_Result;
        bool s_Reached = false;

        p_GameClear(std::function<void()>([&] {
            if (s_Reached)
                return;

            s_Reached = true;

            if (!p_HasStandIn)
                return;

            s_Result.lists = p_ListsHolding();

            if (!s_Result.lists.empty()) {
                s_Result.outcome = Outcome::Kept;
                return;
            }

            p_Delete();
            s_Result.outcome = Outcome::Deleted;
        }));

        if (p_HasStandIn && !s_Reached) {
            s_Result.outcome = Outcome::Kept;
            s_Result.lists = "(the clear's scene delete step was not reached)";
        }

        return s_Result;
    }
}
