#include "SceneClearCode.h"
#include "TestFramework.h"

#include <Windows.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
    std::vector<std::string> g_Order;
    void* g_StepContext = nullptr;
    uint32_t g_StepFlag = 0;
    uint64_t g_OriginalStep = 0;
    bool g_AfterThrows = false;

    uint64_t Step(void* p_Context, uint32_t p_Flag) {
        g_Order.push_back("step");
        g_StepContext = p_Context;
        g_StepFlag = p_Flag & 0xFF;
        return 0x5EED;
    }

    void After() {
        g_Order.push_back("after");

        if (g_AfterThrows)
            throw std::runtime_error("the mod's callback failed");
    }

    // What SceneClearHook puts in the call's place: an ordinary function (so it has unwind data and
    // shows on a stack walk), the game's step, then the mod's callback with nothing let out of it.
    uint64_t StepThenAfter(void* p_Context, uint32_t p_Flag) {
        const uint64_t s_Result = reinterpret_cast<uint64_t (*)(void*, uint32_t)>(g_OriginalStep)(p_Context, p_Flag);

        if (!SceneClearCode::RunGuarded(&After))
            g_Order.push_back("caught");

        return s_Result;
    }

    struct Fake {
        std::unique_ptr<uint8_t, void (*)(uint8_t*)> buffer { nullptr, [](uint8_t* p) { VirtualFree(p, 0, MEM_RELEASE); } };
        uint8_t* function = nullptr; // int f(void* context, int flag): the step, then returns flag != 0
        uint8_t* site = nullptr;
        uint8_t* thunk = nullptr;      // jmp [rip]: Step (the game's step)
        uint8_t* trampoline = nullptr; // where the retargeted call goes
    };

    // The shape of the game's ClearScene around the call: the context in rbx and the flag in sil,
    // then `movzx edx,sil; mov rcx,rbx; call step; test sil,sil` and a branch on the flag.
    Fake MakeFake() {
        Fake s_Fake;
        s_Fake.buffer.reset(static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)));

        if (!s_Fake.buffer)
            return s_Fake;

        uint8_t* s_Base = s_Fake.buffer.get();
        s_Fake.function = s_Base;
        s_Fake.thunk = s_Base + 0x100;
        s_Fake.trampoline = s_Base + 0x200;

        const auto s_Thunk = SceneClearCode::BuildJump(reinterpret_cast<uint64_t>(&Step));
        std::ranges::copy(s_Thunk, s_Fake.thunk);

        std::vector<uint8_t> s_Code = {
            0x53,                   // push rbx
            0x56,                   // push rsi
            0x48, 0x83, 0xEC, 0x28, // sub rsp,28h
            0x48, 0x8B, 0xD9,       // mov rbx,rcx
            0x8B, 0xF2,             // mov esi,edx
        };
        const std::size_t s_SiteAt = s_Code.size();
        const uint8_t c_Site[] = { 0x40, 0x0F, 0xB6, 0xD6, 0x48, 0x8B, 0xCB, 0xE8, 0, 0, 0, 0, 0x40, 0x84, 0xF6 };
        s_Code.insert(s_Code.end(), std::begin(c_Site), std::end(c_Site));
        const uint8_t c_Tail[] = {
            0x0F, 0x95, 0xC0,       // setne al
            0x0F, 0xB6, 0xC0,       // movzx eax,al
            0x48, 0x83, 0xC4, 0x28, // add rsp,28h
            0x5E,                   // pop rsi
            0x5B,                   // pop rbx
            0xC3,
        };
        s_Code.insert(s_Code.end(), std::begin(c_Tail), std::end(c_Tail));
        std::ranges::copy(s_Code, s_Fake.function);

        s_Fake.site = s_Fake.function + s_SiteAt;
        const auto s_Rel = SceneClearCode::CallRel32(reinterpret_cast<uint64_t>(s_Fake.site) + SceneClearCode::c_CallOffset,
            reinterpret_cast<uint64_t>(s_Fake.thunk));
        std::memcpy(s_Fake.site + SceneClearCode::c_CallOffset + 1, &*s_Rel, sizeof(*s_Rel));
        FlushInstructionCache(GetCurrentProcess(), s_Base, 4096);
        return s_Fake;
    }

    int Call(const Fake& p_Fake, void* p_Context, int p_Flag) {
        return reinterpret_cast<int (*)(void*, int)>(p_Fake.function)(p_Context, p_Flag);
    }

    // The call retargeted the way SceneClearHook does it: only its rel32 changes, to a near jump
    // into StepThenAfter.
    void Retarget(Fake& p_Fake) {
        const auto s_Site = reinterpret_cast<uint64_t>(p_Fake.site);
        g_OriginalStep = SceneClearCode::CallTarget({ p_Fake.site, SceneClearCode::c_SiteLength }, s_Site);
        const auto s_Jump = SceneClearCode::BuildJump(reinterpret_cast<uint64_t>(&StepThenAfter));
        std::ranges::copy(s_Jump, p_Fake.trampoline);
        const auto s_Rel = SceneClearCode::CallRel32(s_Site + SceneClearCode::c_CallOffset, reinterpret_cast<uint64_t>(p_Fake.trampoline));
        REQUIRE(s_Rel.has_value());
        std::memcpy(p_Fake.site + SceneClearCode::c_CallOffset + 1, &*s_Rel, sizeof(*s_Rel));
        FlushInstructionCache(GetCurrentProcess(), p_Fake.function, 4096);
    }
}

// The site is recognised by its shape, and the step it calls is read from it.
TEST(SceneClearCode_FindsTheStepTheSiteCalls) {
    const Fake s_Fake = MakeFake();
    REQUIRE(s_Fake.function);
    const auto s_Site = reinterpret_cast<uint64_t>(s_Fake.site);

    CHECK(SceneClearCode::CallTarget({ s_Fake.site, SceneClearCode::c_SiteLength }, s_Site) == reinterpret_cast<uint64_t>(s_Fake.thunk));

    // Any other shape (another game build) is refused.
    std::vector<uint8_t> s_Other(s_Fake.site, s_Fake.site + SceneClearCode::c_SiteLength);
    s_Other[6] = 0xCE; // mov rcx,rsi: not the site
    CHECK(SceneClearCode::CallTarget(s_Other, s_Site) == 0);
}

// The pattern that finds the site and the shape checked at it are the same bytes: the pattern's
// tail from c_SiteOffset is the site, its call's rel32 a wildcard.
TEST(SceneClearCode_ThePatternEndsWithTheSitesShape) {
    std::istringstream s_Tokens(SceneClearCode::c_Pattern);
    std::vector<std::string> s_Pattern;

    for (std::string s_Token; s_Tokens >> s_Token;)
        s_Pattern.push_back(s_Token);

    REQUIRE(s_Pattern.size() >= SceneClearCode::c_SiteOffset + SceneClearCode::c_SiteLength);
    const Fake s_Fake = MakeFake();
    REQUIRE(s_Fake.function);

    for (std::size_t i = 0; i < SceneClearCode::c_SiteLength; ++i) {
        const std::string& s_Token = s_Pattern[SceneClearCode::c_SiteOffset + i];
        const bool s_Rel32 = i > SceneClearCode::c_CallOffset && i <= SceneClearCode::c_CallOffset + 4;

        if (s_Rel32) {
            CHECK(s_Token == "??");
        }
        else {
            CHECK(s_Token != "??");
            CHECK(std::stoul(s_Token, nullptr, 16) == s_Fake.site[i]);
        }
    }
}

// A call reaches only ±2 GB: further, there is no rel32 for it.
TEST(SceneClearCode_ARel32OnlyWithinReach) {
    CHECK(SceneClearCode::CallRel32(0x140000000, 0x140001005) == 0x1000);
    CHECK(SceneClearCode::CallRel32(0x140001000, 0x140000005) == -0x1000);
    CHECK(!SceneClearCode::CallRel32(0x140000000, 0x240000000).has_value());
    CHECK(!SceneClearCode::CallRel32(0x240000000, 0x140000000).has_value());
}

// The game's step runs as before, with its arguments and return value, then the mod's code, and
// the game goes on with its own flag test.
TEST(SceneClearCode_TheRetargetedCallRunsTheStepThenTheMod) {
    Fake s_Fake = MakeFake();
    REQUIRE(s_Fake.function);
    int s_Context = 0;
    g_AfterThrows = false;

    g_Order.clear();
    CHECK(Call(s_Fake, &s_Context, 1) == 1);
    CHECK(g_Order.size() == 1);

    Retarget(s_Fake);

    g_Order.clear();
    g_StepContext = nullptr;
    CHECK(Call(s_Fake, &s_Context, 1) == 1);
    const std::vector<std::string> s_Expected = { "step", "after" };
    CHECK(g_Order == s_Expected);
    CHECK(g_StepContext == &s_Context);
    CHECK(g_StepFlag == 1);

    g_Order.clear();
    CHECK(Call(s_Fake, &s_Context, 0) == 0);
    CHECK(g_StepFlag == 0);
    CHECK(g_Order == s_Expected);
}

// An exception can't cross the game's frames (it would end the game): one thrown by the mod's
// callback stays in the mod, and the game's clear goes on.
TEST(SceneClearCode_AFailingCallbackDoesNotReachTheGame) {
    Fake s_Fake = MakeFake();
    REQUIRE(s_Fake.function);
    int s_Context = 0;
    Retarget(s_Fake);

    g_AfterThrows = true;
    g_Order.clear();
    CHECK(Call(s_Fake, &s_Context, 1) == 1);
    g_AfterThrows = false;

    const std::vector<std::string> s_Expected = { "step", "after", "caught" };
    CHECK(g_Order == s_Expected);
    CHECK(SceneClearCode::RunGuarded(nullptr));
}
