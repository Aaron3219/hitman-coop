#pragma once

#include <cstddef>
#include <span>

namespace ActorRegistry {
    struct MissingActors {
        unsigned empty = 0;
        unsigned invalid = 0;
        int firstEmpty = -1;
    };

    // Engine lists hold runtime IDs, so check the corresponding slots before using their actors.
    template <class HasActor>
    MissingActors Check(std::span<const int> p_Ids, size_t p_Slots, HasActor p_HasActor) {
        MissingActors s_Result;
        for (const int s_Id : p_Ids) {
            if (s_Id < 0 || static_cast<size_t>(s_Id) >= p_Slots) {
                ++s_Result.invalid;
            }
            else if (!p_HasActor(static_cast<size_t>(s_Id))) {
                if (s_Result.empty++ == 0)
                    s_Result.firstEmpty = s_Id;
            }
        }
        return s_Result;
    }
}
