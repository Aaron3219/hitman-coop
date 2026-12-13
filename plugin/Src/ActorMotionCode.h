#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

// The game moves a character through its motion component (ZActor::m_pAnimatedActor, a
// ZAnimatedActor). Each frame the component takes the position back from the character's spatial
// entity, but not the rotation: it keeps its own (cached at +0x210). Whenever it has a reason to
// write (a pending ground-height correction after a vault or a teleport, a navmesh snap, root
// motion), its motion loop (3.300.1 +0x43b320) puts that position and its own rotation onto the
// spatial. A character the mod places by its spatial entity alone therefore keeps the rotation the
// component last had, and is turned back to it on every such write: the partner's stand-in facing
// one fixed way after a vault on Dartmoor, until the correction settles or never. So the mod also
// hands every rotation it places to the component's own setter.
namespace ActorMotionCode {
    // ZAnimatedActor's rotation setter (3.300.1 +0x3bc920, 3.300.0 +0x3606d0):
    //     void SetRotation(ZAnimatedActor* this, const SMatrix* p_Matrix)
    // It clears the root motion and pending alignment (+0x170/+0x180, +0x140/+0x150), puts the
    // matrix's rotation rows into the component's input and output transforms (+0x190, +0x1d0) and
    // its cached one (+0x210), and then sets the spatial entity to that rotation at the position
    // it has. The pattern runs through those stores and the load of the owning actor (+0xc8), so a
    // match also confirms the layout the mod relies on.
    inline constexpr const char* c_SetRotationPattern =
        "48 89 5C 24 08 57 48 83 EC 60 0F 28 05 ?? ?? ?? ?? 0F 57 C9 0F 11 89 80 01 00 00 48 8B D9 0F 11 81 70 01 00 00 "
        "0F 11 89 40 01 00 00 0F 11 89 50 01 00 00 0F 10 02 0F 11 81 90 01 00 00 0F 10 42 10 0F 11 81 A0 01 00 00 "
        "0F 10 42 20 0F 11 81 B0 01 00 00 0F 10 02 0F 11 81 D0 01 00 00 0F 10 42 10 0F 11 81 E0 01 00 00 0F 10 42 20 "
        "0F 11 81 F0 01 00 00 0F 10 81 D0 01 00 00 0F 10 89 E0 01 00 00 0F 11 81 10 02 00 00 0F 10 81 F0 01 00 00 "
        "0F 11 89 20 02 00 00 0F 10 89 00 02 00 00 0F 11 81 30 02 00 00 0F 11 89 40 02 00 00 48 8B 89 C8 00 00 00";

    // The component's owning actor.
    inline constexpr std::size_t c_OwnerOffset = 0xc8;

    // How many bytes p_Pattern covers ("??" counts as one). The pattern is read the way
    // CrashGuards::FindAll reads it at startup (two characters a byte, spaces skipped), so the
    // tests check the pattern the game lookup uses against the game's own code.
    std::size_t PatternLength(const char* p_Pattern);

    // Whether p_Code starts with p_Pattern.
    bool MatchesAt(std::span<const uint8_t> p_Code, const char* p_Pattern);

    enum class Rotation {
        Synced,      // the component has the rotation too
        NoComponent, // the actor has no motion component (being torn down)
        NoSetter,    // the setter wasn't found in this game build
        NotItsOwner, // the component doesn't point back at the actor: not handed to the game
    };

    // Places a character the mod moves: the whole transform onto its spatial entity, then the same
    // matrix to its motion component's rotation setter, when the component is the actor's own and
    // the setter is known. The component's owner is read by the caller (c_OwnerOffset).
    template <class Matrix, class SetWorld, class SetRotation>
    Rotation Place(const Matrix& p_Matrix, const void* p_Actor, const void* p_Component, const void* p_ComponentOwner, bool p_SetterKnown,
        SetWorld&& p_SetWorld, SetRotation&& p_SetRotation) {
        p_SetWorld(p_Matrix);

        if (!p_Component)
            return Rotation::NoComponent;
        if (!p_SetterKnown)
            return Rotation::NoSetter;
        if (p_ComponentOwner != p_Actor)
            return Rotation::NotItsOwner;

        p_SetRotation(p_Matrix);
        return Rotation::Synced;
    }
}
