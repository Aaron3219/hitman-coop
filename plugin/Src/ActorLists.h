#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

class ZActorManager;

// Where the game's actor manager holds an actor. Reads that can't be made fail quietly instead of
// raising an exception in the game, and a list that can't be read counts as "can't tell", never as
// "not there": "not there" is what lets the stand-in be deleted (StandInRetire.h).
namespace ActorLists {
    bool CopyGuarded(void* p_To, const void* p_From, std::size_t p_Size);

    template <class T>
    T ReadOr(uint64_t p_At, T p_Default) {
        T s_Value = p_Default;
        return CopyGuarded(&s_Value, reinterpret_cast<const void*>(p_At), sizeof(T)) ? s_Value : p_Default;
    }

    enum class Held {
        No,
        Yes,
        Unknown,
    };

    struct Check {
        Held held = Held::Unknown;
        std::string detail; // the lists that hold it, or what couldn't be read
    };

    // Each list's verdict, combined: held if any list holds it, else unknown if any couldn't be
    // read, else not held.
    class Verdicts {
    public:
        void Add(std::string_view p_List, Held p_Held) { Append(p_Held == Held::Yes ? m_Holding : p_Held == Held::Unknown ? m_Unread : m_None, p_List); }

        // A heap array of the actor manager. The game's clear destroys the manager in the step the
        // stand-in is deleted after, and TArray's destructor frees the storage but keeps the
        // pointers: one that can't be read then is no list the game walks (the next scene builds
        // it anew). Found holding the actor, it still counts.
        void AddFreeable(std::string_view p_List, Held p_Held) {
            if (p_Held == Held::Unknown)
                Append(m_Freed, p_List);
            else
                Add(p_List, p_Held);
        }

        Check Result() const {
            if (!m_Holding.empty())
                return { Held::Yes, m_Holding };

            if (!m_Unread.empty())
                return { Held::Unknown, "(couldn't read: " + m_Unread + ")" };

            return { Held::No, m_Freed.empty() ? std::string() : "(storage not readable: " + m_Freed + ")" };
        }

    private:
        static void Append(std::string& p_Names, std::string_view p_List) { p_Names += (p_Names.empty() ? "" : ", ") + std::string(p_List); }

        std::string m_Holding;
        std::string m_Unread;
        std::string m_None;
        std::string m_Freed;
    };

    // A TArray<TEntityRef<ZActor>> as the game reads it: inline when bit 62 of its third word is
    // set (the count in its low byte, the entries from the array's own address). 16 bytes an entry,
    // the actor in its second word.
    struct Entries {
        uint64_t begin = 0;
        uint64_t count = 0;
    };

    // More than this many entries are not walked (no list of the actor manager holds as many).
    inline constexpr uint64_t c_MaxEntries = 1024;

    // p_Read(void* to, uint64_t from, size_t size) -> bool: a guarded read.
    template <class Read>
    std::optional<Entries> ReadArray(uint64_t p_Array, const Read& p_Read) {
        uint64_t s_Words[3] {};

        if (!p_Array || !p_Read(s_Words, p_Array, sizeof(s_Words)))
            return std::nullopt;

        if ((s_Words[2] >> 62) & 1)
            return Entries { p_Array, s_Words[2] & 0xFF };

        if (!s_Words[0] && !s_Words[1])
            return Entries {};

        if (!s_Words[0] || s_Words[1] < s_Words[0] || (s_Words[1] - s_Words[0]) % 16)
            return std::nullopt;

        return Entries { s_Words[0], (s_Words[1] - s_Words[0]) / 16 };
    }

    template <class Read>
    Held InArray(uint64_t p_Array, const void* p_Actor, const Read& p_Read) {
        const auto s_Entries = ReadArray(p_Array, p_Read);

        if (!s_Entries || s_Entries->count > c_MaxEntries)
            return Held::Unknown;

        for (uint64_t i = 0; i < s_Entries->count; ++i) {
            uint64_t s_Actor = 0;

            if (!p_Read(&s_Actor, s_Entries->begin + i * 16 + 8, sizeof(s_Actor)))
                return Held::Unknown;

            if (s_Actor == reinterpret_cast<uint64_t>(p_Actor))
                return Held::Yes;
        }

        return Held::No;
    }

    // ReadArray with the guarded read; an unreadable array has no entries (for the trace's counts).
    Entries ArrayAt(uint64_t p_Array);

    // Whether the actor manager's lists hold p_Actor. Pointers are only compared. Unknown without
    // an actor manager, with the legacy SDK's layout, or when a list can't be read.
    Check Holding(const void* p_Actor);
    Check Holding(const ZActorManager& p_Manager, const void* p_Actor);
}
