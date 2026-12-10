#include "ActorLists.h"
#include "TestFramework.h"

#include <cstring>
#include <map>
#include <vector>

using ActorLists::Held;

namespace {
    // Memory as the guarded read sees it: only the words put here can be read.
    struct FakeMemory {
        std::map<uint64_t, uint64_t> words;

        bool operator()(void* p_To, uint64_t p_From, std::size_t p_Size) const {
            for (std::size_t i = 0; i < p_Size; i += 8) {
                const auto s_Word = words.find(p_From + i);

                if (s_Word == words.end())
                    return false;

                std::memcpy(static_cast<uint8_t*>(p_To) + i, &s_Word->second, std::min<std::size_t>(8, p_Size - i));
            }

            return true;
        }
    };

    constexpr uint64_t c_Array = 0x1000;
    constexpr uint64_t c_Entries = 0x2000;

    // A TArray<TEntityRef<ZActor>> on the heap: begin, end, then a word without the inline bit.
    // Each entry is 16 bytes, the actor in its second word.
    FakeMemory ArrayOf(const std::vector<uint64_t>& p_Actors) {
        FakeMemory s_Memory;
        s_Memory.words[c_Array] = c_Entries;
        s_Memory.words[c_Array + 8] = c_Entries + p_Actors.size() * 16;
        s_Memory.words[c_Array + 16] = 0;

        for (std::size_t i = 0; i < p_Actors.size(); ++i) {
            s_Memory.words[c_Entries + i * 16] = 0;
            s_Memory.words[c_Entries + i * 16 + 8] = p_Actors[i];
        }

        return s_Memory;
    }

    const void* Actor(uint64_t p_Address) { return reinterpret_cast<const void*>(p_Address); }
}

TEST(ActorLists_FindsAnActorInAnArray) {
    const FakeMemory s_Memory = ArrayOf({ 0xA0, 0xB0, 0xC0 });

    CHECK(ActorLists::InArray(c_Array, Actor(0xB0), s_Memory).held == Held::Yes);
    CHECK(ActorLists::InArray(c_Array, Actor(0xD0), s_Memory).held == Held::No);
    CHECK(ActorLists::InArray(c_Array, Actor(0xD0), ArrayOf({})).held == Held::No);
}

// An array the game keeps inline: the count in the low byte of its third word, bit 62 set, the
// entries from the array's own address.
TEST(ActorLists_ReadsAnInlineArray) {
    FakeMemory s_Memory;
    s_Memory.words[c_Array] = 0;
    s_Memory.words[c_Array + 8] = 0xB0;
    s_Memory.words[c_Array + 16] = (1ull << 62) | 1;

    const auto s_Entries = ActorLists::ReadArray(c_Array, s_Memory);
    REQUIRE(s_Entries.has_value());
    CHECK(s_Entries->begin == c_Array);
    CHECK(s_Entries->count == 1);
    CHECK(ActorLists::InArray(c_Array, Actor(0xB0), s_Memory).held == Held::Yes);

    s_Memory.words[c_Array + 16] |= 2;
    const auto s_BadInline = ActorLists::InArray(c_Array, Actor(0xB0), s_Memory);
    CHECK(s_BadInline.held == Held::Unknown);
    CHECK(!s_BadInline.unreadableHeap);
}

// Whatever can't be read may hold the actor: that is "can't tell", never "not there", since "not
// there" lets the stand-in be deleted.
TEST(ActorLists_AnArrayItCannotReadIsUnknown) {
    // The array itself.
    const auto s_MissingHeader = ActorLists::InArray(c_Array, Actor(0xB0), FakeMemory {});
    CHECK(s_MissingHeader.held == Held::Unknown);
    CHECK(!s_MissingHeader.unreadableHeap);
    CHECK(!ActorLists::ReadArray(c_Array, FakeMemory {}).has_value());

    // One of its entries.
    FakeMemory s_Gap = ArrayOf({ 0xA0, 0xB0 });
    s_Gap.words.erase(c_Entries + 8);
    const auto s_Partial = ActorLists::InArray(c_Array, Actor(0xA0), s_Gap);
    CHECK(s_Partial.held == Held::Unknown);
    CHECK(!s_Partial.unreadableHeap);
    CHECK(ActorLists::InArray(c_Array, Actor(0xB0), s_Gap).held == Held::Yes);

    s_Gap.words.erase(c_Entries + 24);
    const auto s_NoStorage = ActorLists::InArray(c_Array, Actor(0xB0), s_Gap);
    CHECK(s_NoStorage.held == Held::Unknown);
    CHECK(s_NoStorage.unreadableHeap);

    // An end before its beginning.
    FakeMemory s_Torn = ArrayOf({ 0xA0 });
    s_Torn.words[c_Array + 8] = c_Entries - 16;
    const auto s_BadBounds = ActorLists::InArray(c_Array, Actor(0xA0), s_Torn);
    CHECK(s_BadBounds.held == Held::Unknown);
    CHECK(!s_BadBounds.unreadableHeap);

    // More entries than are ever checked.
    FakeMemory s_Long = ArrayOf({ 0xA0 });
    s_Long.words[c_Array + 8] = c_Entries + (ActorLists::c_MaxEntries + 1) * 16;
    const auto s_Excess = ActorLists::InArray(c_Array, Actor(0xB0), s_Long);
    CHECK(s_Excess.held == Held::Unknown);
    CHECK(!s_Excess.unreadableHeap);
}

// Found in one list, the actor is held whatever the others say; not found anywhere it can read, it
// is held nowhere only if every list could be read.
TEST(ActorLists_CombinesTheListsVerdicts) {
    ActorLists::Verdicts s_Lists;
    s_Lists.Add("enabled", Held::No);
    s_Lists.Add("spawned", Held::Unknown);
    CHECK(s_Lists.Result().held == Held::Unknown);
    CHECK(s_Lists.Result().detail == "(couldn't read: spawned)");

    s_Lists.Add("alive", Held::Yes);
    s_Lists.Add("activated", Held::Yes);
    CHECK(s_Lists.Result().held == Held::Yes);
    CHECK(s_Lists.Result().detail == "alive, activated");

    ActorLists::Verdicts s_None;
    s_None.Add("enabled", Held::No);
    CHECK(s_None.Result().held == Held::No);
    CHECK(s_None.Result().detail.empty());
}

// The game's clear destroys the actor manager in the step the stand-in is deleted after: its heap
// arrays are left pointing at freed storage (TArray's destructor frees it and keeps the pointers),
// and the next scene builds them anew. Such an array found holding the actor still keeps it; one
// whose storage can't be read is noted, but it is no list the game will walk.
TEST(ActorLists_AFreedHeapArrayIsNotedButHoldsNothing) {
    ActorLists::Verdicts s_Lists;
    s_Lists.Add("enabled", Held::No);
    s_Lists.AddFreedStorage("looking at");
    CHECK(s_Lists.Result().held == Held::No);
    CHECK(s_Lists.Result().detail == "(storage not readable: looking at)");

    s_Lists.Add("spawned", Held::Yes);
    CHECK(s_Lists.Result().held == Held::Yes);
    CHECK(s_Lists.Result().detail == "spawned");

    // A list the manager holds in itself is never taken for freed.
    ActorLists::Verdicts s_Own;
    s_Own.Add("enabled", Held::Unknown);
    s_Own.AddFreedStorage("looking at");
    CHECK(s_Own.Result().held == Held::Unknown);
}
