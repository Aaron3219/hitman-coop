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

// Probe is the test channel's: one condition class at a time, to try what forcing its result does.
enum class Kind { Volume, Value, HeroKeyword, DelayedVolume, StoryGate, Probe, Count };

bool Register(void* p_Condition, Kind p_Kind);
bool Evaluate(void* p_Condition) noexcept;
bool ReadLocal(const void* p_Condition, Kind p_Kind);
void RegisterOutput(const void* p_Object, const void* p_Condition);
bool SuppressFalse(const void* p_Object);
void SetPeer(const void* p_Condition, bool p_Active);
// The test channel's experiments: a hooked condition answers p_Value (0 or 1) whatever the game
// holds, until -1 lets it answer for itself again.
void Force(const void* p_Condition, int p_Value);
// Whether this condition's class already answers through one of the hooks (Force then works on it).
bool Hooked(const void* p_Condition);
// Takes a kind's hook out again, so another condition class can be bound to it.
void Release(Kind p_Kind);
// The first bytes of a condition's getter, to see whether the hook can take it. Bytes copied.
size_t GetterCode(const void* p_Condition, uint8_t* p_Out, size_t p_Size) noexcept;
void ClearPeers();
void ClearScene();
void Uninstall();

}
