#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <unordered_map>
#include <vector>

// The game's own Instinct colours live in a few render settings entities of the scene. Finding
// them means walking every entity of the scene and the entity manager's list (50-60 ms on players'
// PCs). Repeated every 20 s, it was a hitch every 20 s. So the ones found are remembered: the whole
// scene is searched when the mission starts, and after that only the scene parts (bricks) loaded
// since. In between, the colour is set again on the ones found.
// No engine types here: SdkWorld gives it pointers and keys (see SdkWorld::UpdateGlowSettings).
namespace GlowSettings {

// A loaded part of the scene (a brick, or the scene's root when it isn't one): its entity and key.
struct Part {
    const void* entity = nullptr;
    uint64_t key = 0;

    bool operator==(const Part&) const = default;
};

// A render settings entity found, and where. One from a part lives as long as the part is loaded.
// One from the entity manager's list is looked up there again by its id before each use.
struct Found {
    const void* entity = nullptr;
    uint64_t id = 0;          // the entity manager's id, or the entity's scene key
    Part part;                // the part whose tree holds it ({} for the entity manager's)
    bool fromManager = false;
};

// What a check asks for: parts to search (and the entity manager's list), then a recolour.
struct Plan {
    std::vector<Part> search;
    bool searchManager = false;
    bool apply = false;
    size_t removed = 0; // parts unloaded since the last check

    bool Searches() const { return searchManager || !search.empty(); }
};

class Cache {
public:
    static constexpr double c_CheckEvery = 1.0;  // the loaded parts compared (a few pointers)
    static constexpr double c_ApplyEvery = 20.0; // the colour set again on the ones found
    // Nothing found when the mission started: searched again 3, 9, 21, 45 and 93 s later, then
    // only when a part loads.
    static constexpr double c_FirstRetry = 3.0;
    static constexpr int c_Retries = 5;

    // A new scene: nothing known.
    void Clear() { *this = {}; }

    bool Due(double p_Now) const { return p_Now >= m_NextCheck; }

    // One check, given the parts loaded now. The caller searches what the plan says (adding what
    // it finds), then recolours the entries if it says so.
    Plan Update(double p_Now, const std::vector<Part>& p_Loaded, std::optional<size_t> p_ManagerSize = {}) {
        Plan s_Plan;
        m_NextCheck = p_Now + c_CheckEvery;

        for (const Part& s_Part : m_Parts)
            s_Plan.removed += std::ranges::find(p_Loaded, s_Part) == p_Loaded.end();

        // An unloaded part's entities went with it. The entity manager's could have been among
        // them: those are listed again.
        if (s_Plan.removed) {
            std::erase_if(m_Found, [&](const Found& p_Found) {
                return !p_Found.fromManager && std::ranges::find(p_Loaded, p_Found.part) == p_Loaded.end();
            });
            s_Plan.searchManager = true;
        }

        for (const Part& s_Part : p_Loaded)
            if (std::ranges::find(m_Parts, s_Part) == m_Parts.end())
                s_Plan.search.push_back(s_Part);

        // A part's entities are in the entity manager's list too.
        s_Plan.searchManager |= !s_Plan.search.empty();
        m_Parts = p_Loaded;

        const bool s_First = !m_Started;
        const bool s_Retry = m_Started && !m_EverFound && m_Retries < c_Retries && p_Now >= m_NextRetry;

        if (s_First || s_Retry) {
            m_Retries += s_Retry;
            m_NextRetry = p_Now + c_FirstRetry * static_cast<double>(1 << m_Retries);
        }

        if (s_First || s_Retry || m_SearchAll) {
            s_Plan.search = p_Loaded;
            s_Plan.searchManager = true;
            m_Started = true;
            m_SearchAll = false;
        }

        // A manager-only entry can be replaced without a brick changing. Search the
        // manager once after losing a cached entry, and retry an empty cache when
        // the manager grows or shrinks, without walking the scene again.
        const bool s_EmptyListChanged = m_Found.empty() && p_ManagerSize && p_ManagerSize != m_LastManagerSize &&
            p_Now >= m_NextManagerProbe;
        s_Plan.searchManager |= std::exchange(m_ManagerEntryLost, false) || s_EmptyListChanged;
        s_Plan.apply = s_Plan.Searches() || s_Plan.removed || m_ApplyNow || p_Now - m_AppliedAt >= c_ApplyEvery;

        if (s_Plan.apply) {
            m_AppliedAt = p_Now;
            m_ApplyNow = false;

            // Not to be looked up: the entity manager's are listed again before each recolour.
            if (!m_ManagerCheckable && std::ranges::any_of(m_Found, [](const Found& p_Found) { return p_Found.fromManager; }))
                s_Plan.searchManager = true;
        }

        // The entity manager's list searched: the ones found in it before are found again, so all
        // of them are listed now. The search may find the list can't be looked up by id, and then
        // none is checked before the recolour: one left over could have been deleted since.
        if (s_Plan.searchManager) {
            m_LastManagerSize = p_ManagerSize;
            m_NextManagerProbe = p_Now + c_ApplyEvery;
            std::erase_if(m_Found, [](const Found& p_Found) { return p_Found.fromManager; });
        }

        return s_Plan;
    }

    // One found by a search; false if already known.
    bool Add(const Found& p_Found) {
        if (!p_Found.entity || std::ranges::any_of(m_Found, [&](const Found& p_Known) { return p_Known.entity == p_Found.entity; }))
            return false;

        m_Found.push_back(p_Found);
        m_EverFound = true;
        return true;
    }

    // One that is gone (no longer in the entity manager's list).
    void Drop(const void* p_Entity) {
        std::erase_if(m_Found, [&](const Found& p_Found) {
            if (p_Found.entity != p_Entity)
                return false;
            m_ManagerEntryLost |= p_Found.fromManager;
            return true;
        });
    }

    // The colour changed: set on the next frame.
    void ApplyNow() {
        m_ApplyNow = true;
        m_NextCheck = 0.0;
    }

    // The whole scene searched on the next check (the test channel), after what unloaded is
    // forgotten like on any check. The retries keep their own schedule.
    void SearchAll() {
        m_SearchAll = true;
        m_NextCheck = 0.0;
    }

    // The entity manager's list couldn't find one of its own entries by id (its hashing may not be
    // the SDK's): the ones found in it can't be checked before use, so they are found again then.
    void ManagerUncheckable() { m_ManagerCheckable = false; }
    bool ManagerCheckable() const { return m_ManagerCheckable; }

    const std::vector<Found>& Entries() const { return m_Found; }
    size_t Parts() const { return m_Parts.size(); }

private:
    std::vector<Part> m_Parts; // as of the last check
    std::vector<Found> m_Found;
    double m_NextCheck = 0.0;
    double m_AppliedAt = -1e9;
    double m_NextRetry = 0.0;
    double m_NextManagerProbe = 0.0;
    std::optional<size_t> m_LastManagerSize;
    bool m_ManagerEntryLost = false;
    int m_Retries = 0;
    bool m_Started = false;   // the whole scene searched once
    bool m_EverFound = false; // any found in this scene
    bool m_ApplyNow = false;
    bool m_SearchAll = false;
    bool m_ManagerCheckable = true;
};

// Whether an entity type carries the colours, asked once per type in a search: a scene has far
// fewer types than entities, and the question is a search of the type's properties by name.
// Kept for one search only, since a type can be freed with its part and its address reused.
class TypeMemo {
public:
    template <class F>
    bool Carries(const void* p_Type, F&& p_Ask) {
        if (!p_Type)
            return false;

        const auto [s_It, s_New] = m_Known.try_emplace(p_Type, false);

        if (s_New)
            s_It->second = static_cast<bool>(p_Ask());

        return s_It->second;
    }

    size_t Types() const { return m_Known.size(); }

private:
    std::unordered_map<const void*, bool> m_Known;
};

} // namespace GlowSettings
