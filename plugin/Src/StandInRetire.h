#pragma once

#include "ActorLists.h"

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
        std::string why; // why it was kept
    };

    // One scene clear. The game's clear (ZEntitySceneContext::ClearScene, 3.300.0) first
    // deactivates every entity in its activation registry, the stand-in with them. Then one step
    // deletes the scene's entities: the actor manager, whose destructor takes every actor off its
    // lists, and the bricks with the NPCs. The rest of the clear then tears down what those used
    // (render side included). So the stand-in is deleted right after that step (SceneDeleted, from
    // SceneClearHook), like the NPCs, if no list of the actor manager can still hold it.
    // Deleted before the clear, Deactivate had only queued its removal and the manager's frame
    // update walked the freed actor (+0x16dc48). Deleted after the whole clear, the render thread
    // crashed on its render nodes. If the step isn't reached, it is kept, never deleted late.
    class Clear {
    public:
        explicit Clear(bool p_HasStandIn) : m_HasStandIn(p_HasStandIn) {}

        // Inside the game's clear, right after the scene's entities were deleted. Only the first
        // call counts. p_Check() -> ActorLists::Check; p_Delete() returns true if it ran the delete.
        template <class CheckLists, class Delete>
        void SceneDeleted(CheckLists&& p_Check, Delete&& p_Delete) {
            if (m_Reached)
                return;

            m_Reached = true;

            if (!m_HasStandIn)
                return;

            const ActorLists::Check s_Check = p_Check();

            if (s_Check.held != ActorLists::Held::No) {
                m_Result = { Outcome::Kept, s_Check.detail };
                return;
            }

            if (p_Delete())
                m_Result = { Outcome::Deleted, {} };
            else
                m_Result = { Outcome::Kept, "(the engine's delete function is unavailable)" };
        }

        // Once the game's clear has run: what became of the stand-in.
        Result Finish() const {
            if (m_HasStandIn && m_Result.outcome == Outcome::None)
                return { Outcome::Kept, m_Reached ? "(the scene delete callback did not complete)" : "(the clear's scene delete step was not reached)" };

            return m_Result;
        }

    private:
        bool m_HasStandIn;
        bool m_Reached = false;
        Result m_Result;
    };
}
