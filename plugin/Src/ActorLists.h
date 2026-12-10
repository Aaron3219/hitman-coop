#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

class ZActorManager;

// Where the game's actor manager holds an actor. Unreadable lists normally give an unknown verdict.
// The scene-delete callback can ignore a destroyed heap array's unreadable backing storage.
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
        void Add(std::string_view p_List, Held p_Held) {
            if (p_Held == Held::Yes)
                Append(m_Holding, p_List);
            else if (p_Held == Held::Unknown)
                Append(m_Unread, p_List);
        }

        // A heap array of the actor manager. The game's clear destroys the manager in the step the
        // stand-in is deleted after, and TArray's destructor frees the storage but keeps the
        // pointers: one that can't be read then is no list the game walks (the next scene builds
        // it anew). Found holding the actor, it still counts.
        void AddFreedStorage(std::string_view p_List) { Append(m_Freed, p_List); }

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
        std::string m_Freed;
    };

    // A TArray<TEntityRef<ZActor>> as the game reads it: inline when bit 62 of its third word is
    // set (the count in its low byte, the entries from the array's own address). 16 bytes an entry,
    // the actor in its second word.
    struct Entries {
        uint64_t begin = 0;
        uint64_t count = 0;
        bool inlined = false;
    };

    inline constexpr uint64_t c_EntrySize = 16;
    inline constexpr uint64_t c_ActorOffset = 8;

    // More than this many entries are not walked (no list of the actor manager holds as many).
    inline constexpr uint64_t c_MaxEntries = 1024;

    // p_Read(void* to, uint64_t from, size_t size) -> bool: a guarded read.
    template <class Read>
    std::optional<Entries> ReadArray(uint64_t p_Array, const Read& p_Read) {
        uint64_t s_Words[3] {};

        if (!p_Array || !p_Read(s_Words, p_Array, sizeof(s_Words)))
            return std::nullopt;

        if ((s_Words[2] >> 62) & 1) {
            const uint64_t s_Count = s_Words[2] & 0xFF;
            if (s_Count > 1)
                return std::nullopt;
            return Entries { p_Array, s_Count, true };
        }

        if (!s_Words[0] && !s_Words[1])
            return Entries {};

        if (!s_Words[0] || s_Words[1] < s_Words[0] || (s_Words[1] - s_Words[0]) % c_EntrySize)
            return std::nullopt;

        return Entries { s_Words[0], (s_Words[1] - s_Words[0]) / c_EntrySize };
    }

    struct ArrayCheck {
        Held held;
        bool unreadableHeap = false;
    };

    template <class Read>
    ArrayCheck CheckEntries(const Entries& p_Entries, const void* p_Actor, const Read& p_Read) {
        bool s_ReadAny = false;
        bool s_ReadFailed = false;
        for (uint64_t i = 0; i < p_Entries.count; ++i) {
            uint64_t s_Actor = 0;
            if (!p_Read(&s_Actor, p_Entries.begin + i * c_EntrySize + c_ActorOffset, sizeof(s_Actor))) {
                s_ReadFailed = true;
                continue;
            }
            s_ReadAny = true;
            if (s_Actor == reinterpret_cast<uint64_t>(p_Actor))
                return { Held::Yes };
        }

        if (s_ReadFailed)
            return { Held::Unknown, !s_ReadAny && !p_Entries.inlined };
        return { Held::No };
    }

    template <class Read>
    ArrayCheck InArray(uint64_t p_Array, const void* p_Actor, const Read& p_Read) {
        const auto s_Entries = ReadArray(p_Array, p_Read);
        if (!s_Entries || s_Entries->count > c_MaxEntries)
            return { Held::Unknown };
        return CheckEntries(*s_Entries, p_Actor, p_Read);
    }

    // ReadArray with the guarded read; an unreadable array has no entries (for the trace's counts).
    Entries ArrayAt(uint64_t p_Array);

    // Whether the actor manager's lists hold p_Actor. Pointers are only compared. Unknown without
    // an actor manager, with the legacy SDK's layout, or when a list can't be read.
    Check Holding(const void* p_Actor, bool p_AfterSceneDelete);
    Check Holding(const ZActorManager& p_Manager, const void* p_Actor, bool p_AfterSceneDelete = false);
}
