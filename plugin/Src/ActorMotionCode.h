#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <span>
#include <unordered_map>
#include <vector>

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

    // The component's own transforms, as the setter's stores lay them out: input at +0x190, output at
    // +0x1d0, cached at +0x210, each three rotation rows and then the translation row.
    inline constexpr std::size_t c_InputPosition = 0x1c0, c_OutputPosition = 0x200, c_CachedPosition = 0x240;

    // The three translations the component holds: input, output, cached.
    inline void Positions(const void* p_Component, float p_Out[3][3]) {
        const auto* s_Component = static_cast<const std::byte*>(p_Component);
        std::memcpy(p_Out[0], s_Component + c_InputPosition, 12);
        std::memcpy(p_Out[1], s_Component + c_OutputPosition, 12);
        std::memcpy(p_Out[2], s_Component + c_CachedPosition, 12);
    }

    // A character's movement orders. What its AI tells it to do next (walk a path, stand) is an
    // order object held by the motion component: the current one at +0x68, further ones queued at
    // +0x98. Once a frame the motion loop calls, for every character,
    //     void UpdateCurrentOrder(ZAnimatedActor* this, float p_Seconds)     (3.300.1 +0x3b72b0)
    // which advances the current order and ends it when the order says it is done. Advancing a
    // walking order is what writes the character's position.
    //
    // The mod stops a puppet's AI from thinking (CrashGuards), so no new order is thought up, but
    // the order already running carried on: an NPC handed to the partner's game while walking kept
    // walking in this game for up to half a minute, and the motion loop wrote that position over
    // every placement (measured 26 m off, 1.6 m/s, on 3.300.1; docs/sync-evidence.md, E30d to E35).
    // Ending the order with the game's own functions held the body but left the NPC standing for
    // good once its AI was back. So the order is held instead: UpdateCurrentOrder returns at once
    // for a puppet and the order stays as it is.
    //
    // Resumed when the NPC is no puppet any more, a held walking order puts the NPC back where it
    // was held, in one frame, however far the partner's game has moved it since (E36). So at the
    // hand-back the held order is ended, on the NPC's first order update with its AI thinking
    // again: the AI gives it a new order from where it is (E37). See HeldOrders below.
    //
    // The pattern runs from the function's entry through its two calls into the order, so a match
    // also confirms where the current order is kept (+0x68). Its first 14 bytes are four whole
    // instructions that can run anywhere (push rbx; sub rsp,0x30; mov rbx,rcx;
    // movaps [rsp+0x20],xmm6): they are what the detour replaces and the stub runs instead.
    inline constexpr const char* c_UpdateCurrentOrderPattern =
        "40 53 48 83 EC 30 48 8B D9 0F 29 74 24 20 48 8B 49 68 0F 28 F1 48 85 C9 74 ?? 48 8B 01 FF 50 28 48 8B 4B 68 0F 28 CE 48 8B 01 "
        "FF 50 08 84 C0";
    inline constexpr std::array<uint8_t, 14> c_UpdateCurrentOrderEntry { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xD9, 0x0F, 0x29, 0x74, 0x24, 0x20 };

    // jmp qword ptr [rip+0] and the address: 14 bytes, from anywhere to anywhere.
    inline std::array<uint8_t, 14> AbsoluteJump(uint64_t p_To) {
        std::array<uint8_t, 14> s_Bytes { 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 };
        std::memcpy(s_Bytes.data() + 6, &p_To, sizeof(p_To));
        return s_Bytes;
    }

    // What UpdateCurrentOrder's entry jumps to: calls bool p_Skip(ZAnimatedActor* this) and
    // returns at once when it says so; otherwise runs the 14 entry bytes the detour replaced and
    // goes on behind them (p_Resume). rcx and xmm1, the function's arguments, are kept across the
    // call, and the stack is aligned for it (one push and 0x30 bytes on a stack that is 8 off at
    // a function's entry).
    inline std::vector<uint8_t> OrderHoldStub(uint64_t p_Skip, uint64_t p_Resume) {
        std::vector<uint8_t> s_Stub {
            0x51,                               // push rcx
            0x48, 0x83, 0xEC, 0x30,             // sub rsp,0x30
            0xF3, 0x0F, 0x11, 0x4C, 0x24, 0x20, // movss [rsp+0x20],xmm1
            0x48, 0xB8,                         // mov rax,p_Skip
        };
        const auto Put = [&](std::initializer_list<uint8_t> p_Bytes) { s_Stub.insert(s_Stub.end(), p_Bytes); };
        const auto* s_SkipBytes = reinterpret_cast<const uint8_t*>(&p_Skip);
        s_Stub.insert(s_Stub.end(), s_SkipBytes, s_SkipBytes + 8);
        Put({ 0xFF, 0xD0 });                         // call rax
        Put({ 0xF3, 0x0F, 0x10, 0x4C, 0x24, 0x20 }); // movss xmm1,[rsp+0x20]
        Put({ 0x48, 0x83, 0xC4, 0x30 });             // add rsp,0x30
        Put({ 0x59 });                               // pop rcx
        Put({ 0x84, 0xC0 });                         // test al,al
        Put({ 0x75, 0x1C });                         // jnz skip (the 14 entry bytes and the 14 of the jump on)
        s_Stub.insert(s_Stub.end(), c_UpdateCurrentOrderEntry.begin(), c_UpdateCurrentOrderEntry.end());
        const auto s_Jump = AbsoluteJump(p_Resume);
        s_Stub.insert(s_Stub.end(), s_Jump.begin(), s_Jump.end());
        Put({ 0xC3 });                               // skip: ret
        return s_Stub;
    }

    // The game ends a character's movement with two functions, in this order and with the byte at
    // +0x90 cleared between them (3.300.1 +0x3b7307, +0x3bb7cf):
    //     void ClearQueuedOrders(ZAnimatedActor* this)   +0x3b5830
    //     void StopCurrentOrder(ZAnimatedActor* this)    +0x3b5920, result code 2 ("aborted") at +0xd0
    // The patterns confirm the queue count (+0xb0) and the current order (+0x68); the distance of
    // each function's first jump is left open.
    inline constexpr const char* c_ClearQueuedOrdersPattern = "40 55 48 83 EC 20 83 B9 B0 00 00 00 00 48 8B E9 0F 86 ?? ?? ?? ?? 48 89 5C 24 30 48";
    inline constexpr const char* c_StopCurrentOrderPattern =
        "48 83 EC 28 48 89 5C 24 30 48 8B D9 48 8B 49 68 48 85 C9 0F 84 ?? ?? ?? ?? 83 BB B0 00 00";
    inline constexpr std::size_t c_CurrentOrder = 0x68, c_OrderPending = 0x90, c_QueuedOrders = 0xb0;

    inline const void* CurrentOrder(const void* p_Component) {
        const void* s_Current = nullptr;
        std::memcpy(&s_Current, static_cast<const std::byte*>(p_Component) + c_CurrentOrder, sizeof(s_Current));
        return s_Current;
    }

    inline bool HasOrder(const void* p_Component) {
        uint32_t s_Queued = 0;
        std::memcpy(&s_Queued, static_cast<const std::byte*>(p_Component) + c_QueuedOrders, sizeof(s_Queued));
        return CurrentOrder(p_Component) || s_Queued;
    }

    // Ends the character's movement the way the game does. False when it had none.
    template <class ClearQueued, class StopCurrent>
    bool EndOrders(void* p_Component, ClearQueued&& p_ClearQueued, StopCurrent&& p_StopCurrent) {
        uint32_t s_Queued = 0;
        std::memcpy(&s_Queued, static_cast<const std::byte*>(p_Component) + c_QueuedOrders, sizeof(s_Queued));
        if (!CurrentOrder(p_Component) && !s_Queued)
            return false;
        p_ClearQueued();
        static_cast<std::byte*>(p_Component)[c_OrderPending] = std::byte { 0 };
        p_StopCurrent();
        return true;
    }

    // Which order each held character's component had while it was held, so that exactly that
    // order is ended once the character is no puppet any more. An order the game gave it since
    // (a knock-out, a new act) is left alone. Cleared at every scene change, so a component that
    // went away with its scene is never mistaken for a new one at the same address.
    class HeldOrders {
    public:
        void Hold(const void* p_Component, const void* p_Order) { m_Held[p_Component] = p_Order; }

        // True, once, for a component that was held and still has the order it was held with.
        bool Release(const void* p_Component, const void* p_CurrentOrder) {
            const auto s_It = m_Held.find(p_Component);
            if (s_It == m_Held.end())
                return false;
            const bool s_Same = s_It->second && s_It->second == p_CurrentOrder;
            m_Held.erase(s_It);
            return s_Same;
        }

        bool Empty() const { return m_Held.empty(); }
        void Clear() { m_Held.clear(); }

    private:
        std::unordered_map<const void*, const void*> m_Held;
    };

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
