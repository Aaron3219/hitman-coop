#pragma once

#include <cstddef>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>

// The game moves a character through its motion component (ZActor::m_pAnimatedActor, a
// ZAnimatedActor). The component keeps input, output and cached transforms. Whenever it has a reason to
// write (a pending ground-height correction after a vault or a teleport, a navmesh snap, root
// motion), its motion loop (3.300.1 +0x43b320) puts that position and its own rotation onto the
// spatial. A character the mod places by its spatial entity alone therefore keeps the rotation the
// component last had, and is turned back to it on every such write: the partner's stand-in facing
// one fixed way after a vault on Dartmoor, until the correction settles or never. So the mod also
// synchronizes the component transforms as part of placement.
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

    // EGameTension::EGT_Ambient is 1. Zero means undefined.
    constexpr bool ProbeCandidate(uint8_t p_Tension, float p_Range, float p_Step) {
        return p_Tension == 1 && p_Range >= 25.f && p_Range <= 70.f && p_Step >= 0.07f && p_Step <= 0.25f;
    }

    template<class ClearPin>
    bool ConfirmPlacement(float p_Error, ClearPin p_Clear) {
        if (p_Error <= 0.015f)
            return true;
        // A previous placement may even have the same frame timestamp.
        p_Clear();
        return false;
    }

    // A successful write can be undone by native movement later in the frame.
    // Require consecutive late samples before voluntarily waking that AI.
    struct Stability {
        double since = -1, last = -1;

        void Observe(double p_Now, float p_Before, float p_After, unsigned p_Pending) {
            if (!(p_Before <= 0.5f && p_After <= 0.015f) || p_Pending)
                since = -1;
            else if (since < 0 || p_Now < last || p_Now - last > 0.25)
                since = p_Now;
            last = p_Now;
        }

        bool Ready(double p_Now) const {
            return since >= 0 && last - since >= 0.35 && p_Now >= last && p_Now - last <= 0.25;
        }
    };

    enum class Drift { Skip, Stable, Pending, SpatialOnly, SpatialAndComponent };
    constexpr Drift Classify(float p_Error, bool p_Pending, bool p_Driven) {
        if (!p_Driven)
            return Drift::Skip;
        if (p_Error > 0.015f)
            return p_Pending ? Drift::SpatialAndComponent : Drift::SpatialOnly;
        return p_Pending ? Drift::Pending : Drift::Stable;
    }

    // The spatial transform can match while a different translation is waiting
    // for the next update. Only inspect the layout verified by the setter.
    // Bits in order: alignment, root motion, input, output and cached position.
    struct Heights {
        float input = 0, output = 0, cached = 0;
        bool valid = false;
    };

    template <class Matrix>
    unsigned PendingRows(const void* p_Component, const Matrix& p_Target, Heights* p_Heights = nullptr) {
        static_assert(sizeof(Matrix) == 64);
        float s_Target[3];
        std::memcpy(s_Target, reinterpret_cast<const std::byte*>(&p_Target) + 48, sizeof(s_Target));
        unsigned s_Mask = 0, s_Bit = 1;
        for (const size_t s_Row : { 0x150, 0x180, 0x1c0, 0x200, 0x240 }) {
            float s_Pos[3];
            std::memcpy(s_Pos, static_cast<const std::byte*>(p_Component) + s_Row, sizeof(s_Pos));
            if (p_Heights) {
                if (s_Row == 0x1c0)
                    p_Heights->input = s_Pos[2];
                if (s_Row == 0x200)
                    p_Heights->output = s_Pos[2];
                if (s_Row == 0x240) {
                    p_Heights->cached = s_Pos[2];
                    p_Heights->valid = true;
                }
            }
            for (size_t i = 0; i < 3; ++i) {
                const float s_Wanted = s_Row < 0x1c0 ? 0.f : s_Target[i];
                if (!(std::abs(s_Pos[i] - s_Wanted) <= 0.015f))
                    s_Mask |= s_Bit;
            }
            s_Bit <<= 1;
        }
        return s_Mask;
    }

    template <class Matrix>
    bool PendingMove(const void* p_Component, const Matrix& p_Target) {
        return PendingRows(p_Component, p_Target) != 0;
    }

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
    Rotation Place(const Matrix& p_Matrix, const void* p_Actor, void* p_Component, const void* p_ComponentOwner, bool p_SetterKnown,
        SetWorld&& p_SetWorld, SetRotation&& p_SetRotation) {
        p_SetWorld(p_Matrix);

        if (!p_Component)
            return Rotation::NoComponent;
        if (!p_SetterKnown)
            return Rotation::NoSetter;
        if (p_ComponentOwner != p_Actor)
            return Rotation::NotItsOwner;

        // The movement loop compares the input and output translations (3.300.1 +0x43b8c9)
        // and can publish the output again. The matched setter only replaces rows 0..2
        // and copies the existing output translation to the cache. Seed both fourth rows
        // first, only on the verified component layout and the actor that owns it.
        static_assert(sizeof(Matrix) == 64);
        const auto* s_Position = reinterpret_cast<const std::byte*>(&p_Matrix) + 48;
        auto* s_Component = static_cast<std::byte*>(p_Component);
        std::memcpy(s_Component + 0x1c0, s_Position, 16);
        std::memcpy(s_Component + 0x200, s_Position, 16);
        p_SetRotation(p_Matrix);
        return Rotation::Synced;
    }
}
