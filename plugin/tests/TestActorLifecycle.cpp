#include "LifecycleTrace.h"
#include "ProbeCode.h"
#include "TestFramework.h"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {
    struct Seen {
        uint32_t site = 0;
        uint64_t rcx = 0, rdx = 0, r8 = 0, ret = 0;
        int calls = 0;
    };
    Seen g_Seen;
    volatile double g_Sink = 0.0;

    // Clobbers what a normal C++ function may: the probe has to put every argument register back.
    void Recorder(uint32_t p_Site, uint64_t p_Rcx, uint64_t p_Rdx, uint64_t p_R8, uint64_t p_Return) {
        g_Seen = { p_Site, p_Rcx, p_Rdx, p_R8, p_Return, g_Seen.calls + 1 };
        double s_A = static_cast<double>(p_Rcx & 0xFFFF), s_B = static_cast<double>(p_Rdx & 0xFFFF);
        double s_C = static_cast<double>(p_R8 & 0xFFFF), s_D = static_cast<double>(p_Return & 0xFFFF);
        double s_E = std::sqrt(s_A + 1.5), s_F = std::sqrt(s_B + 2.5);
        g_Sink = std::sqrt(s_A * s_B + s_C) + std::sin(s_D) * s_E - s_F * std::cos(s_C + s_E);
    }

    struct Code {
        std::unique_ptr<uint8_t, void (*)(uint8_t*)> buffer { nullptr, [](uint8_t* p) { VirtualFree(p, 0, MEM_RELEASE); } };
        uint8_t* function = nullptr; // the probed function
        uint8_t* caller = nullptr;   // sub rsp,28h; call function; add rsp,28h; ret
    };

    // Lays out p_Function in executable memory, probes its first p_Displaced bytes and returns
    // a caller for it, so the return address the probe reports is known.
    Code Probed(const std::vector<uint8_t>& p_Function, std::size_t p_Displaced, uint32_t p_Site) {
        Code s_Code;
        s_Code.buffer.reset(static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)));

        if (!s_Code.buffer)
            return s_Code;

        uint8_t* s_Base = s_Code.buffer.get();
        s_Code.function = s_Base;
        uint8_t* s_Stub = s_Base + 0x400;
        s_Code.caller = s_Base + 0x800;
        std::ranges::copy(p_Function, s_Code.function);

        const auto s_Probe = ProbeCode::BuildEntryProbe(p_Site, &Recorder, { p_Function.data(), p_Displaced },
            reinterpret_cast<uint64_t>(s_Code.function + p_Displaced));
        const auto s_Jump = ProbeCode::BuildSiteJump(reinterpret_cast<uint64_t>(s_Stub), p_Displaced);

        if (s_Probe.empty() || s_Probe.size() > 0x400 || s_Jump.size() != p_Displaced) {
            s_Code.function = nullptr;
            return s_Code;
        }

        std::ranges::copy(s_Probe, s_Stub);
        std::ranges::copy(s_Jump, s_Code.function);

        // sub rsp,28h; call rel32; add rsp,28h; ret
        uint8_t* c = s_Code.caller;
        const uint8_t c_Enter[] = { 0x48, 0x83, 0xEC, 0x28, 0xE8 };
        std::ranges::copy(c_Enter, c);
        const int32_t s_Rel = static_cast<int32_t>(s_Code.function - (c + 9));
        std::memcpy(c + 5, &s_Rel, sizeof(s_Rel));
        const uint8_t c_Leave[] = { 0x48, 0x83, 0xC4, 0x28, 0xC3 };
        std::ranges::copy(c_Leave, c + 9);

        DWORD s_Old = 0;
        VirtualProtect(s_Base, 4096, PAGE_EXECUTE_READ, &s_Old);
        FlushInstructionCache(GetCurrentProcess(), s_Base, 4096);
        return s_Code;
    }
}

TEST(ProbeCode_RecordsTheArgumentsAndCallerAndTheFunctionRunsUnchanged) {
    // int64 f(a, b, c) = a + b + c, its first 15 bytes spilling the arguments to their home slots.
    const std::vector<uint8_t> s_Function = {
        0x48, 0x89, 0x4C, 0x24, 0x08, // mov [rsp+8],rcx
        0x48, 0x89, 0x54, 0x24, 0x10, // mov [rsp+10h],rdx
        0x4C, 0x89, 0x44, 0x24, 0x18, // mov [rsp+18h],r8
        0x48, 0x8B, 0x44, 0x24, 0x08, // mov rax,[rsp+8]
        0x48, 0x03, 0x44, 0x24, 0x10, // add rax,[rsp+10h]
        0x48, 0x03, 0x44, 0x24, 0x18, // add rax,[rsp+18h]
        0xC3,
    };
    const Code s_Code = Probed(s_Function, 15, 7);
    REQUIRE(s_Code.function);

    g_Seen = {};
    const auto s_Call = reinterpret_cast<int64_t (*)(int64_t, int64_t, int64_t)>(s_Code.caller);
    CHECK(s_Call(1000, 200, 34) == 1234);
    CHECK(g_Seen.calls == 1);
    CHECK(g_Seen.site == 7);
    CHECK(g_Seen.rcx == 1000 && g_Seen.rdx == 200 && g_Seen.r8 == 34);
    // The return address into the caller: right after its call instruction.
    CHECK(g_Seen.ret == reinterpret_cast<uint64_t>(s_Code.caller + 9));

    CHECK(s_Call(-5, 5, 9) == 9);
    CHECK(g_Seen.calls == 2);
}

TEST(ProbeCode_KeepsFloatingPointArguments) {
    // double g(double a, double b, int64 c) = a + b + c: xmm0, xmm1 and r8 must survive the recorder.
    const std::vector<uint8_t> s_Function = {
        0xF2, 0x0F, 0x11, 0x44, 0x24, 0x08,       // movsd [rsp+8],xmm0
        0xF2, 0x0F, 0x11, 0x4C, 0x24, 0x10,       // movsd [rsp+10h],xmm1
        0x4C, 0x89, 0x44, 0x24, 0x18,             // mov [rsp+18h],r8
        0xF2, 0x0F, 0x58, 0xC1,                   // addsd xmm0,xmm1
        0xF2, 0x48, 0x0F, 0x2A, 0x4C, 0x24, 0x18, // cvtsi2sd xmm1,qword [rsp+18h]
        0xF2, 0x0F, 0x58, 0xC1,                   // addsd xmm0,xmm1
        0xC3,
    };
    const Code s_Code = Probed(s_Function, 17, 3);
    REQUIRE(s_Code.function);

    g_Seen = {};
    const auto s_Call = reinterpret_cast<double (*)(double, double, int64_t)>(s_Code.caller);
    CHECK(s_Call(0.25, 1.5, 40) == 41.75);
    CHECK(g_Seen.calls == 1 && g_Seen.site == 3 && g_Seen.r8 == 40);
}

TEST(ProbeCode_RefusesASiteTooShortForTheJump) {
    const uint8_t s_Short[13] = {};
    CHECK(ProbeCode::BuildEntryProbe(0, &Recorder, s_Short, 0x1000).empty());
    CHECK(ProbeCode::BuildSiteJump(0x1000, 13).empty());

    const auto s_Jump = ProbeCode::BuildSiteJump(0x1122334455667788ull, 17);
    REQUIRE(s_Jump.size() == 17);
    CHECK(s_Jump[0] == 0xFF && s_Jump[1] == 0x25);
    uint64_t s_To = 0;
    std::memcpy(&s_To, s_Jump.data() + 6, sizeof(s_To));
    CHECK(s_To == 0x1122334455667788ull);
    CHECK(s_Jump[14] == 0x90 && s_Jump[16] == 0x90);
}

namespace {
    using LifecycleTrace::Event;
    using LifecycleTrace::Kind;

    Event Ev(Kind p_Kind, const void* p_Subject, int64_t p_Value = 0, uint64_t p_Caller = 0, uint64_t p_Micros = 0) {
        Event s_Event;
        s_Event.kind = p_Kind;
        s_Event.subject = p_Subject;
        s_Event.value = p_Value;
        s_Event.caller = p_Caller;
        s_Event.micros = p_Micros;
        return s_Event;
    }

    bool Has(const std::string& p_Text, const std::string& p_Part) { return p_Text.find(p_Part) != std::string::npos; }
}

TEST(LifecycleRing_ReadsEventsInOrderAcrossReads) {
    LifecycleTrace::Ring s_Ring(8);
    int s_A = 0;

    for (int i = 0; i < 5; ++i)
        CHECK(s_Ring.Record(Ev(Kind::State, &s_A, i)) == static_cast<uint64_t>(i));

    uint64_t s_Next = 0;
    std::vector<Event> s_Out;
    CHECK(s_Ring.Read(s_Next, s_Out, 3) == 0);
    REQUIRE(s_Out.size() == 3);
    CHECK(s_Next == 3);

    s_Ring.Record(Ev(Kind::Alive, &s_A, 1));
    CHECK(s_Ring.Read(s_Next, s_Out) == 0);
    REQUIRE(s_Out.size() == 6);

    for (int i = 0; i < 6; ++i)
        CHECK(s_Out[i].seq == static_cast<uint64_t>(i));

    CHECK(s_Out[4].kind == Kind::State && s_Out[4].value == 4 && s_Out[4].subject == &s_A);
    CHECK(s_Out[5].kind == Kind::Alive);
    CHECK(s_Ring.Read(s_Next, s_Out) == 0);
    CHECK(s_Out.size() == 6);
}

TEST(LifecycleRing_CountsWhatWasOverwrittenBeforeItWasRead) {
    LifecycleTrace::Ring s_Ring(8);

    for (int i = 0; i < 20; ++i)
        s_Ring.Record(Ev(Kind::Enabled, nullptr, i));

    uint64_t s_Next = 0;
    std::vector<Event> s_Out;
    CHECK(s_Ring.Read(s_Next, s_Out) == 12);
    REQUIRE(s_Out.size() == 8);
    CHECK(s_Out.front().value == 12 && s_Out.back().value == 19);
    CHECK(s_Next == 20);
}

TEST(LifecycleReport_WatchedActorsGetTheirOwnLinesWithCallers) {
    LifecycleTrace::Report s_Report({ 0x140000000, 0x5000000, "HITMAN3" });
    int s_StandIn = 0, s_Npc = 0;
    s_Report.Watch(&s_StandIn, "stand-in");

    s_Report.Add(Ev(Kind::Deactivate, &s_StandIn, 113, 0x14016a0d1, 1500000));
    s_Report.Add(Ev(Kind::State, &s_StandIn, 4, 0x14014da0c, 1500100));
    s_Report.Add(Ev(Kind::Deactivate, &s_Npc, 40, 0x14016a0d1));
    const std::string s_Text = s_Report.Take();

    CHECK(Has(s_Text, "stand-in"));
    CHECK(Has(s_Text, "Deactivate"));
    CHECK(Has(s_Text, "id 113"));
    CHECK(Has(s_Text, "HITMAN3+0x16a0d1"));
    CHECK(Has(s_Text, "state 4"));
    CHECK(Has(s_Text, "1.500"));
    // The unwatched NPC has no line of its own.
    CHECK(!Has(s_Text, "id 40"));
}

TEST(LifecycleReport_APhaseEndsWithASummaryOfEveryActor) {
    LifecycleTrace::Report s_Report({ 0x140000000, 0x5000000, "HITMAN3" });
    int s_Actors[3] = {};

    for (int& s_Actor : s_Actors) {
        s_Report.Add(Ev(Kind::Deactivate, &s_Actor, 0, 0x14016a0d1));
        s_Report.Add(Ev(Kind::State, &s_Actor, 4, 0x14014da0c));
    }

    s_Report.Add(Ev(Kind::State, &s_Actors[0], 1, 0x14014da0c));
    s_Report.Add(Ev(Kind::Destroy, &s_Actors[1], 1, 0x140f22000));
    Event s_Marker = Ev(Kind::Text, nullptr, 0, 0, 2000000);
    s_Report.Add(s_Marker, "scene: clearing (full)");
    const std::string s_Text = s_Report.Take();

    // The summary comes before the marker that ended its phase.
    const auto s_Summary = s_Text.find("Deactivate");
    const auto s_Marked = s_Text.find("scene: clearing (full)");
    REQUIRE(s_Summary != std::string::npos && s_Marked != std::string::npos);
    CHECK(s_Summary < s_Marked);
    CHECK(Has(s_Text, "3 calls, 3 actors"));        // Deactivate
    CHECK(Has(s_Text, "4 calls, 3 actors"));        // State
    CHECK(Has(s_Text, "state 4 x3"));
    CHECK(Has(s_Text, "state 1 x1"));
    CHECK(Has(s_Text, "HITMAN3+0x16a0d1 x3"));
    CHECK(Has(s_Text, "1 calls, 1 actors"));        // Destroy

    // A phase with nothing in it writes no summary.
    s_Report.Add(Ev(Kind::Text, nullptr), "next marker");
    const std::string s_Next = s_Report.Take();
    CHECK(Has(s_Next, "next marker"));
    CHECK(!Has(s_Next, "calls"));
}

TEST(LifecycleReport_ForgetsAWatchedActorOnceItIsDestroyed) {
    // A freed actor's address is handed to the next one: that one isn't the stand-in.
    LifecycleTrace::Report s_Report({ 0x140000000, 0x5000000, "HITMAN3" });
    int s_Address = 0;
    s_Report.Watch(&s_Address, "stand-in");
    s_Report.Add(Ev(Kind::Destroy, &s_Address, 1, 0x140148bd0));
    s_Report.Add(Ev(Kind::Activate, &s_Address, 7, 0x14016a000));
    const std::string s_Text = s_Report.Take();

    CHECK(Has(s_Text, "Destroy"));
    CHECK(!Has(s_Text, "id 7"));
}

TEST(LifecycleReport_SaysHowManyEventsWereLost) {
    LifecycleTrace::Report s_Report({});
    s_Report.Lost(0);
    CHECK(s_Report.Take().empty());
    s_Report.Lost(42);
    CHECK(Has(s_Report.Take(), "42 events lost"));
}

TEST(LifecycleReport_KeepsTheWholeSnapshot) {
    LifecycleTrace::Report s_Report({});
    const std::string s_Text = std::string(800, 'a') + "\n   last actor: destroyed";
    s_Report.Add(Ev(Kind::Text, nullptr), s_Text);
    CHECK(Has(s_Report.Take(), s_Text));
}

// Where in the game's clear an NPC is deactivated and destroyed: the whole stack of a watched
// actor's event, printed under it relative to the game, and kept out of the phase's summary.
TEST(LifecycleReport_PrintsAWatchedActorsStackUnderItsEvent) {
    LifecycleTrace::Report s_Report({ 0x140000000, 0x5000000, "HITMAN3" });
    int s_Npc = 0, s_Other = 0;
    s_Report.Watch(&s_Npc, "npc");

    s_Report.Add(Ev(Kind::Stack, &s_Npc, 0, 0), "0x140f1e071 0x140f1a133 0x1400b2448 0x7ff800001000");
    s_Report.Add(Ev(Kind::Stack, &s_Other, 0, 0), "0x140f1e071");
    s_Report.Add(Ev(Kind::Destroy, &s_Npc, 0, 0x140f1e071));
    s_Report.Close();
    const std::string s_Text = s_Report.Take();

    CHECK(Has(s_Text, "stack HITMAN3+0xf1e071 <- HITMAN3+0xf1a133 <- HITMAN3+0xb2448 <- 0x7ff800001000"));
    // Only once: the unwatched actor's stack is not printed.
    CHECK(s_Text.find("stack ") == s_Text.rfind("stack "));
    // Not an event of the phase: the summary counts the Destroy alone.
    CHECK(Has(s_Text, "1 events since the last marker"));
    CHECK(!Has(s_Text, "Stack "));
}
