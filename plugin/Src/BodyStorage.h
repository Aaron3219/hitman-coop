#pragma once

#include <array>

#include <Glacier/ZEntity.h>

class ZActor;

namespace BodyStorage {

struct Contents {
    std::array<TEntityRef<ZActor>, 2> actors {};
    uint32_t count = 0;
    uint32_t capacity = 0;
};

// The engine's body-container inventory and its native insertion routine.
bool Available();
bool Read(const void* p_Container, Contents& p_Out);
bool Store(const TEntityRef<ZActor>& p_Body, const ZEntityRef& p_Ref, void* p_Container, bool& p_BecameFull);

}
