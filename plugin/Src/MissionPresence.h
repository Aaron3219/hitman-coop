#pragma once

#include <cstdint>

namespace MissionPresence {

// Publish only this interaction's native state. Reading the combined busy
// predicate here would echo the partner's block and lock both prompts forever.
constexpr bool TalkBlocked(bool p_Activated, bool p_Playing, bool p_Terminated) {
    return p_Activated || p_Playing || p_Terminated;
}

// Each side keeps its own observation. A peer can satisfy a mission predicate while
// the corresponding local animation or physical trigger remains idle.
struct State {
    bool local = false;
    bool peer = false;
    bool sent = false;

    bool Active() const { return local || peer; }

    bool SetPeer(bool p_Active) {
        const bool s_Before = Active();
        peer = p_Active;
        return Active() != s_Before;
    }

    bool TakeLocal(bool p_Active) {
        local = p_Active;
        if (sent == local)
            return false;
        sent = local;
        return true;
    }
};

enum class Kind { Volume, Value, HeroKeyword, DelayedVolume, StoryGate, Count };

bool Register(void* p_Condition, Kind p_Kind);
bool Evaluate(void* p_Condition) noexcept;
bool ReadLocal(const void* p_Condition, Kind p_Kind);
void RegisterOutput(const void* p_Object, const void* p_Condition);
bool SuppressFalse(const void* p_Object);
void SetPeer(const void* p_Condition, bool p_Active);
void ClearPeers();
void ClearScene();
void Uninstall();

}
