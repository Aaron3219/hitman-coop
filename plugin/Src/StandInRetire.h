#pragma once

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

    // Why a stand-in must not be spawned now; empty if it may be. The only point where it can be
    // deleted is inside the game's scene clear (Clear, below). Kept through a clear instead, it
    // crashed the next load of its mission (RC-E), and nothing later can delete it safely. So
    // where the mod can't delete it there (the clear's call site isn't found in this game build,
    // or the engine's delete function is missing), it isn't spawned at all.
    inline std::string SpawnBlocker(bool p_ClearHookInstalled, bool p_DeleteAvailable) {
        if (!p_ClearHookInstalled)
            return "this game build's scene clear wasn't recognised, so it couldn't be removed with the mission";

        if (!p_DeleteAvailable)
            return "the engine's delete function is missing, so it couldn't be removed with the mission";

        return {};
    }

    // One scene clear. The game's clear (ZEntitySceneContext::ClearScene, 3.300.0) first
    // deactivates every entity in its activation registry, the stand-in with them. Then one step
    // deletes the scene's entities, including the bricks with the NPCs. The rest of the clear
    // tears down what those used (render side included). So the stand-in is deleted right after
    // that step (SceneDeleted, from SceneClearHook), like the NPCs. The outgoing queue has drained
    // by this point, but the actor manager's "looking at" array cannot be read reliably here.
    // Whether that array can still hold this stand-in is not yet statically settled.
    // Deleted before the clear, Deactivate had only queued its removal and the manager's frame
    // update walked the freed actor (+0x16dc48). Deleted after the whole clear, the render thread
    // crashed on its render nodes. If the step isn't reached (another mod's detour ended the
    // clear early), it is kept, never deleted late: restart guard 2 then stops its activation,
    // a mitigation only.
    class Clear {
    public:
        explicit Clear(bool p_HasStandIn) : m_HasStandIn(p_HasStandIn) {}

        // Inside the game's clear, right after the scene's entities were deleted. Only the first
        // call counts. p_Delete() returns true if it ran the delete.
        template <class Delete>
        void SceneDeleted(Delete&& p_Delete) {
            if (m_Reached)
                return;

            m_Reached = true;

            if (!m_HasStandIn)
                return;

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
