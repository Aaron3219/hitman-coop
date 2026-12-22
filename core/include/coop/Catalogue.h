#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <vector>

namespace coop::catalogue {

// What each game found in a mission brick (docs/sync-design.md, 4.1): its shared keys and story
// scenes. Both games exchange a digest per brick; a brick whose digest differs is not synced, so
// a key is only ever compared or applied when both games name it the same way.

struct Entry {
    uint64_t key = 0;  // the member, as both games name it (SceneKeys)
    uint8_t kind = 0;  // what it is (a bool, a state, a number, a story scene...)

    bool operator==(const Entry&) const = default;
};

// The same entries give the same digest in any order.
inline uint64_t Digest(std::vector<Entry> p_Entries) {
    std::sort(p_Entries.begin(), p_Entries.end(), [](const Entry& a, const Entry& b) {
        return a.key != b.key ? a.key < b.key : a.kind < b.kind;
    });
    p_Entries.erase(std::unique(p_Entries.begin(), p_Entries.end()), p_Entries.end());

    uint64_t s_Hash = 0xcbf29ce484222325ull; // FNV-1a, 64 bit
    const auto Mix = [&s_Hash](uint64_t p_Value, int p_Bytes) {
        for (int i = 0; i < p_Bytes; ++i) {
            s_Hash ^= (p_Value >> (8 * i)) & 0xff;
            s_Hash *= 0x100000001b3ull;
        }
    };
    Mix(p_Entries.size(), 8);
    for (const auto& e : p_Entries) {
        Mix(e.key, 8);
        Mix(e.kind, 1);
    }
    return s_Hash;
}

struct BrickDigest {
    uint64_t brick = 0;
    uint64_t digest = 0;
};

struct Comparison {
    std::vector<uint64_t> synced;     // the same digest in both games
    std::vector<uint64_t> differing;  // in both games, digests differ: not synced, named in the log
    std::vector<uint64_t> onlyMine;   // loaded here only: not synced
    std::vector<uint64_t> onlyTheirs; // loaded there only
    std::vector<uint64_t> twice;      // an id one of the games has more than once: cannot be matched
};

inline Comparison Compare(const std::vector<BrickDigest>& p_Mine, const std::vector<BrickDigest>& p_Theirs) {
    struct Brick {
        int mine = 0, theirs = 0;
        uint64_t myDigest = 0, theirDigest = 0;
    };
    std::map<uint64_t, Brick> s_Bricks;
    for (const auto& b : p_Mine) {
        ++s_Bricks[b.brick].mine;
        s_Bricks[b.brick].myDigest = b.digest;
    }
    for (const auto& b : p_Theirs) {
        ++s_Bricks[b.brick].theirs;
        s_Bricks[b.brick].theirDigest = b.digest;
    }

    Comparison s_Out;
    for (const auto& [s_Id, b] : s_Bricks)
        (b.mine > 1 || b.theirs > 1 ? s_Out.twice : !b.theirs ? s_Out.onlyMine : !b.mine ? s_Out.onlyTheirs :
            b.myDigest == b.theirDigest ? s_Out.synced : s_Out.differing).push_back(s_Id);
    return s_Out;
}

} // namespace coop::catalogue
