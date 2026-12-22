#pragma once

#include <cstdint>

namespace coop {

// Something the guest's player did (an interaction ends, a Talk To is pressed): the output of the
// entity it happened on. The guest's game holds it and asks; the host's game does it first
// (docs/sync-design.md, 4.5).
struct MissionAct {
    uint64_t key = 0;  // the entity
    uint32_t pin = 0;  // its output pin
    uint8_t kind = 0;  // what the pin carries, as the game's script sync encodes it
    uint32_t bits = 0;
};

// How an act of the guest's ended. The host answers with one of the first four.
enum class ActVerdict : uint8_t {
    Done,       // it ran in the host's game: its output runs here too
    Impossible, // it could not happen in the host's game (any more)
    Busy,       // the host's game could not get to it in time
    AlreadySo,  // everything it does is so in the host's game already: it runs in neither
    TooMany,    // the host was not asked: too many still wait for an answer
    Ended,      // the two games were no longer together before an answer came
};

} // namespace coop
