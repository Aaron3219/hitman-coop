#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace MissionPresence {

// Require matching entry and exit wires from one interaction to one bool.
// Mixing OnEntering with OnLeft would turn a partial animation into occupancy.
constexpr unsigned OccupancyEdge(std::string_view p_From, std::string_view p_To) {
    if (p_To == "SetTrue")
        return p_From == "OnEntered" ? 1 : p_From == "OnEntering" ? 4 : 0;
    if (p_To == "SetFalse")
        return p_From == "OnLeft" ? 2 : p_From == "OnLeaving" ? 8 : 0;
    return 0;
}

constexpr bool OccupancyPair(unsigned p_Edges) {
    return (p_Edges & 3) == 3 || (p_Edges & 12) == 12;
}

// Each side keeps its own observation. A peer can satisfy a mission predicate while
// the corresponding local animation or physical trigger remains idle.
struct State {
    bool local = false;
    bool peer = false;
    bool sent = false;

    bool Active() const { return local || peer; }

    // While the partner holds the native bool true it cannot tell us whether
    // our hero also entered. Only a local edge can do that.
    bool LocalOccupancy(bool p_Native, std::optional<bool> p_Edge) const {
        return p_Edge.value_or(p_Native && (!peer || local));
    }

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

// Puts what ends up false behind everything else, each key's changes in their own order, and returns
// where that part begins. From one disguise to another one answer falls and one rises: whoever takes
// either must never be asked while neither holds.
inline size_t FallsLast(std::vector<std::pair<uint64_t, bool>>& p_Changes) {
    std::unordered_map<uint64_t, size_t> s_Last;
    for (size_t i = 0; i < p_Changes.size(); ++i)
        s_Last[p_Changes[i].first] = i;
    std::vector<std::pair<uint64_t, bool>> s_First, s_Falls;
    for (size_t i = 0; i < p_Changes.size(); ++i)
        (s_Last[p_Changes[i].first] == i && !p_Changes[i].second ? s_Falls : s_First).push_back(p_Changes[i]);
    const size_t s_At = s_First.size();
    s_First.insert(s_First.end(), s_Falls.begin(), s_Falls.end());
    p_Changes = std::move(s_First);
    return s_At;
}

// Probe is the test channel's: one condition class at a time, to try what forcing its result does.
enum class Kind { Volume, HeroKeyword, DelayedVolume, StoryGate, Probe, Count };

bool Register(void* p_Condition, Kind p_Kind);
bool Evaluate(void* p_Condition) noexcept;
bool ReadLocal(const void* p_Condition, Kind p_Kind);
void RegisterOutput(const void* p_Object, const void* p_Condition);
bool SuppressFalse(const void* p_Object);
void RegisterOccupancy(const void* p_Source, const void* p_Value, unsigned p_Edges);
void NoteOccupancy(const void* p_Source, unsigned p_Edge);
bool LocalWrite(const void* p_Value, bool p_Active);
std::optional<bool> TakeOccupancy(const void* p_Value);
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
