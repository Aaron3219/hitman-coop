#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <utility>

// An entity's key: its place in the scene, worked out the same way in both players' games.
namespace SceneKeys {
inline constexpr uint64_t c_Golden = 0x9E3779B97F4A7C15ull;
inline constexpr uint64_t c_FnvPrime = 0x100000001B3ull;

constexpr uint64_t Mix(uint64_t p_A, uint64_t p_B) {
    return (p_A ^ (p_B + c_Golden + (p_A << 6) + (p_A >> 2))) * c_FnvPrime;
}

// A loaded brick: its resource id (a hash of its path).
constexpr uint64_t BrickKey(uint64_t p_RuntimeResourceId) {
    return (p_RuntimeResourceId * c_Golden) | 1;
}

// One step down the blueprint tree, from the parent's key by the member's part (MemberPart).
constexpr uint64_t Hop(uint64_t p_Parent, uint64_t p_Member) {
    return (p_Parent ^ p_Member) * c_FnvPrime + c_Golden;
}

// What a watched entity is told by.
constexpr uint64_t WatchKey(uint64_t p_Chain) {
    return Mix(p_Chain, 0xAC71) | 1;
}

// IOI's dialogue export writes one template per conversation (its root sub-entity is named
// "Conversation") and gives its members new random ids in every content build, keeping their names
// (Dartmoor's 255 conversations all changed ids from 3.300.0 to 3.300.1 on Steam, and Epic's build
// has ids of its own). Two games on different content would never agree on a key through those
// ids, so members of these templates are keyed by name: unique within each of them.
constexpr bool KeyedByName(std::string_view p_RootName) {
    return p_RootName == "Conversation";
}

constexpr uint64_t NamedMember(std::string_view p_Name) {
    uint64_t s_Hash = 0xCBF29CE484222325ull;
    for (const char s_Char : p_Name)
        s_Hash = (s_Hash ^ static_cast<uint8_t>(s_Char)) * c_FnvPrime;
    return Mix(s_Hash, 0x4E414D45);
}

// A member's part in its children's keys, in a template KeyedByName: its name, found by its id
// (the factory may hold its members in another order than the template), or its id when it has
// no name.
template <class Members, class IdOf, class NameOf>
uint64_t MemberPart(uint64_t p_Id, const Members& p_Members, IdOf p_IdOf, NameOf p_NameOf) {
    for (const auto& s_Member : p_Members) {
        if (p_IdOf(s_Member) != p_Id)
            continue;
        const std::string_view s_Name = p_NameOf(s_Member);
        return s_Name.empty() ? p_Id : NamedMember(s_Name);
    }
    return p_Id;
}

// A member's part in its children's keys, decided by its template: the root member's name says
// whether the template is KeyedByName.
template <class Members, class IdOf, class NameOf>
uint64_t TemplateMemberPart(uint64_t p_Id, int64_t p_RootIndex, const Members& p_Members, IdOf p_IdOf, NameOf p_NameOf) {
    if (p_RootIndex < 0 || static_cast<size_t>(p_RootIndex) >= static_cast<size_t>(p_Members.size()) ||
        !KeyedByName(p_NameOf(p_Members[static_cast<size_t>(p_RootIndex)])))
        return p_Id;
    return MemberPart(p_Id, p_Members, p_IdOf, p_NameOf);
}

// The game can release the blueprint before the first scene walk. Keep only the numeric
// parts needed for keys, indexed by resource (factories can survive a mission restart).
class Conversations {
public:
    struct Members {
        std::unordered_map<uint64_t, uint64_t> parts;

        uint64_t Part(uint64_t p_Id) const {
            const auto s_It = parts.find(p_Id);
            return s_It == parts.end() ? p_Id : s_It->second;
        }
    };

    template <class Range, class IdOf, class NameOf>
    void Capture(uint64_t p_Resource, int64_t p_Root, const Range& p_Members, IdOf p_IdOf, NameOf p_NameOf) {
        std::shared_ptr<Members> s_Map;
        if (p_Root >= 0 && static_cast<size_t>(p_Root) < static_cast<size_t>(p_Members.size()) &&
            KeyedByName(p_NameOf(p_Members[static_cast<size_t>(p_Root)]))) {
            s_Map = std::make_shared<Members>();
            for (const auto& s_Member : p_Members) {
                const std::string_view s_Name = p_NameOf(s_Member);
                if (!s_Name.empty())
                    s_Map->parts.emplace(p_IdOf(s_Member), NamedMember(s_Name));
            }
        }

        // Resource loading can overlap a scene walk. Publish complete, immutable maps.
        std::lock_guard s_Lock(m_Mutex);
        ++m_Loads;
        if (s_Map)
            m_ByResource.insert_or_assign(p_Resource, std::move(s_Map));
        else
            m_ByResource.erase(p_Resource);
    }

    std::shared_ptr<const Members> Find(uint64_t p_Resource) const {
        std::lock_guard s_Lock(m_Mutex);
        const auto s_It = m_ByResource.find(p_Resource);
        return s_It == m_ByResource.end() ? nullptr : s_It->second;
    }

    std::pair<size_t, size_t> Counts() const {
        std::lock_guard s_Lock(m_Mutex);
        return { m_Loads, m_ByResource.size() };
    }

private:
    mutable std::mutex m_Mutex;
    size_t m_Loads = 0;
    std::unordered_map<uint64_t, std::shared_ptr<const Members>> m_ByResource;
};
}
