#include "ProbeCode.h"
#include "SceneClearCode.h"
#include "TestFramework.h"

#include <Windows.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {
    std::vector<std::string> g_Order;
    void* g_StepContext = nullptr;
    uint32_t g_StepFlag = 0;

    void Step(void* p_Context, uint32_t p_Flag) {
        g_Order.push_back("step");
        g_StepContext = p_Context;
        g_StepFlag = p_Flag & 0xFF;
    }

    void After() { g_Order.push_back("after"); }

    struct Fake {
        std::unique_ptr<uint8_t, void (*)(uint8_t*)> buffer { nullptr, [](uint8_t* p) { VirtualFree(p, 0, MEM_RELEASE); } };
        uint8_t* function = nullptr; // int f(void* context, int flag): the step, then returns flag != 0
        uint8_t* site = nullptr;
        uint8_t* thunk = nullptr; // jmp [rip]: Step
        uint8_t* stub = nullptr;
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
        s_Fake.stub = s_Base + 0x200;

        const uint8_t c_Thunk[] = { 0xFF, 0x25, 0, 0, 0, 0 };
        std::ranges::copy(c_Thunk, s_Fake.thunk);
        const auto s_Step = reinterpret_cast<uint64_t>(&Step);
        std::memcpy(s_Fake.thunk + 6, &s_Step, sizeof(s_Step));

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
        const int32_t s_Rel = static_cast<int32_t>(s_Fake.thunk - (s_Fake.site + SceneClearCode::c_CallOffset + 5));
        std::memcpy(s_Fake.site + SceneClearCode::c_CallOffset + 1, &s_Rel, sizeof(s_Rel));
        FlushInstructionCache(GetCurrentProcess(), s_Base, 4096);
        return s_Fake;
    }

    int Call(const Fake& p_Fake, void* p_Context, int p_Flag) {
        return reinterpret_cast<int (*)(void*, int)>(p_Fake.function)(p_Context, p_Flag);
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

// The game's step runs as before, with its arguments, then the mod's code, and the game goes on
// with the flag test the stub took the place of.
TEST(SceneClearCode_RunsTheStepThenTheModThenTheGameGoesOn) {
    Fake s_Fake = MakeFake();
    REQUIRE(s_Fake.function);
    int s_Context = 0;

    g_Order.clear();
    CHECK(Call(s_Fake, &s_Context, 1) == 1);
    REQUIRE(g_Order.size() == 1);

    const auto s_Site = reinterpret_cast<uint64_t>(s_Fake.site);
    const uint64_t s_Step = SceneClearCode::CallTarget({ s_Fake.site, SceneClearCode::c_SiteLength }, s_Site);
    const auto s_Stub = SceneClearCode::BuildStepThenAfter(s_Step, &After, s_Site + SceneClearCode::c_SiteLength);
    const auto s_Jump = ProbeCode::BuildSiteJump(reinterpret_cast<uint64_t>(s_Fake.stub), SceneClearCode::c_SiteLength);
    REQUIRE(!s_Stub.empty() && s_Stub.size() <= 0x100);
    REQUIRE(s_Jump.size() == SceneClearCode::c_SiteLength);
    std::ranges::copy(s_Stub, s_Fake.stub);
    std::ranges::copy(s_Jump, s_Fake.site);
    FlushInstructionCache(GetCurrentProcess(), s_Fake.function, 4096);

    g_Order.clear();
    g_StepContext = nullptr;
    CHECK(Call(s_Fake, &s_Context, 1) == 1);
    REQUIRE(g_Order.size() == 2);
    CHECK(g_Order[0] == "step");
    CHECK(g_Order[1] == "after");
    CHECK(g_StepContext == &s_Context);
    CHECK(g_StepFlag == 1);

    g_Order.clear();
    CHECK(Call(s_Fake, &s_Context, 0) == 0);
    CHECK(g_StepFlag == 0);
    CHECK(g_Order.size() == 2);
}
