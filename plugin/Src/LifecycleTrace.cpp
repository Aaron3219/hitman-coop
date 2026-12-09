#include "LifecycleTrace.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace {
    constexpr uint64_t c_Writing = UINT64_MAX;

    bool HasValues(LifecycleTrace::Kind p_Kind) {
        using LifecycleTrace::Kind;
        return p_Kind == Kind::State || p_Kind == Kind::Enabled || p_Kind == Kind::Alive;
    }
}

const char* LifecycleTrace::Name(Kind p_Kind) {
    switch (p_Kind) {
        case Kind::Text: return "Text";
        case Kind::Activate: return "Activate";
        case Kind::Activated: return "Activated";
        case Kind::Deactivate: return "Deactivate";
        case Kind::Deactivated: return "Deactivated";
        case Kind::Destroy: return "Destroy";
        case Kind::State: return "State";
        case Kind::Enabled: return "Enabled";
        case Kind::Alive: return "Alive";
        case Kind::AllocId: return "AllocId";
        case Kind::ReleaseId: return "ReleaseId";
        case Kind::Drain: return "Drain";
        case Kind::Drained: return "Drained";
        case Kind::RenderRelease: return "RenderRelease";
        case Kind::Delete: return "Delete";
        case Kind::Stack: return "Stack";
        default: return "?";
    }
}

LifecycleTrace::Ring::Ring(std::size_t p_Capacity) :
    m_Slots(std::make_unique<Slot[]>(p_Capacity)),
    m_Mask(p_Capacity - 1) {}

uint64_t LifecycleTrace::Ring::Record(const Event& p_Event) {
    const uint64_t s_Seq = m_Next.fetch_add(1, std::memory_order_acq_rel);
    Slot& s_Slot = m_Slots[s_Seq & m_Mask];
    s_Slot.seq.store(c_Writing, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    const uint64_t s_Words[c_Words] = {
        p_Event.micros,
        static_cast<uint64_t>(p_Event.kind) | (static_cast<uint64_t>(p_Event.thread) << 32),
        reinterpret_cast<uint64_t>(p_Event.subject),
        static_cast<uint64_t>(p_Event.value),
        p_Event.caller,
        p_Event.caller2,
        0,
    };

    for (int i = 0; i < c_Words; ++i)
        s_Slot.words[i].store(s_Words[i], std::memory_order_relaxed);

    s_Slot.seq.store(s_Seq + 1, std::memory_order_release);
    return s_Seq;
}

uint64_t LifecycleTrace::Ring::Read(uint64_t& p_Next, std::vector<Event>& p_Out, std::size_t p_Max) {
    uint64_t s_Lost = 0;
    const uint64_t s_Head = m_Next.load(std::memory_order_acquire);

    // Everything older than one ring back has been written over.
    if (s_Head > p_Next + Capacity()) {
        s_Lost += s_Head - Capacity() - p_Next;
        p_Next = s_Head - Capacity();
    }

    std::size_t s_Taken = 0;

    while (p_Next < s_Head && s_Taken < p_Max) {
        Slot& s_Slot = m_Slots[p_Next & m_Mask];
        const uint64_t s_Tag = s_Slot.seq.load(std::memory_order_acquire);

        // Still being written (this event, or a later one over it): read it next time.
        if (s_Tag == c_Writing || s_Tag < p_Next + 1)
            break;

        if (s_Tag > p_Next + 1) {
            ++s_Lost;
            ++p_Next;
            continue;
        }

        uint64_t s_Words[c_Words];

        for (int i = 0; i < c_Words; ++i)
            s_Words[i] = s_Slot.words[i].load(std::memory_order_relaxed);

        std::atomic_thread_fence(std::memory_order_acquire);

        // Written over while it was read.
        if (s_Slot.seq.load(std::memory_order_relaxed) != s_Tag) {
            ++s_Lost;
            ++p_Next;
            continue;
        }

        Event s_Event;
        s_Event.seq = p_Next;
        s_Event.micros = s_Words[0];
        s_Event.kind = static_cast<Kind>(s_Words[1] & 0xFFFF);
        s_Event.thread = static_cast<uint32_t>(s_Words[1] >> 32);
        s_Event.subject = reinterpret_cast<const void*>(s_Words[2]);
        s_Event.value = static_cast<int64_t>(s_Words[3]);
        s_Event.caller = s_Words[4];
        s_Event.caller2 = s_Words[5];
        p_Out.push_back(s_Event);
        ++p_Next;
        ++s_Taken;
    }

    return s_Lost;
}

LifecycleTrace::Report::Report(Module p_Module) : m_Module(std::move(p_Module)) {}

void LifecycleTrace::Report::Watch(const void* p_Subject, const std::string& p_Label) {
    if (p_Subject)
        m_Watched[p_Subject] = p_Label;
}

void LifecycleTrace::Report::Add(const Event& p_Event, const std::string& p_Text) {
    char s_Line[512];

    if (p_Event.kind == Kind::Text) {
        Close();
        std::snprintf(s_Line, sizeof(s_Line), "== %10.3f  %s", static_cast<double>(p_Event.micros) / 1e6, p_Text.c_str());
        Line(s_Line);
        return;
    }

    if (p_Event.kind == Kind::Stack) {
        if (!m_Watched.contains(p_Event.subject))
            return;

        std::string s_Stack;
        std::size_t s_From = 0;

        while (s_From < p_Text.size()) {
            const std::size_t s_End = std::min(p_Text.find(' ', s_From), p_Text.size());

            if (s_End > s_From)
                s_Stack += (s_Stack.empty() ? "" : " <- ") + Address(std::strtoull(p_Text.substr(s_From, s_End - s_From).c_str(), nullptr, 16));

            s_From = s_End + 1;
        }

        Line("                 stack " + s_Stack);
        return;
    }

    const auto s_Index = static_cast<std::size_t>(p_Event.kind);

    if (s_Index >= static_cast<std::size_t>(Kind::Count))
        return;

    ++m_PhaseEvents;
    auto& s_Stats = m_Stats[s_Index];
    ++s_Stats.calls;
    ++s_Stats.subjects[p_Event.subject];
    ++s_Stats.callers[p_Event.caller];

    if (HasValues(p_Event.kind))
        ++s_Stats.values[p_Event.value];

    const auto s_Watched = m_Watched.find(p_Event.subject);

    if (s_Watched == m_Watched.end())
        return;

    std::snprintf(s_Line, sizeof(s_Line), "   %10.3f  %-28s %-13s %-14s from %s <- %s  [t%u]", static_cast<double>(p_Event.micros) / 1e6,
        s_Watched->second.c_str(), Name(p_Event.kind), ValueText(p_Event).c_str(), Address(p_Event.caller).c_str(),
        Address(p_Event.caller2).c_str(), p_Event.thread);
    Line(s_Line);

    // Its address goes to the next actor built there, which is someone else.
    if (p_Event.kind == Kind::Destroy)
        m_Watched.erase(s_Watched);
}

void LifecycleTrace::Report::Lost(uint64_t p_Count) {
    if (!p_Count)
        return;

    char s_Line[96];
    std::snprintf(s_Line, sizeof(s_Line), "   !! %llu events lost (the ring was full)", static_cast<unsigned long long>(p_Count));
    Line(s_Line);
}

void LifecycleTrace::Report::Close() {
    if (!m_PhaseEvents)
        return;

    char s_Line[160];
    std::snprintf(s_Line, sizeof(s_Line), "   -- %u events since the last marker, every actor:", m_PhaseEvents);
    Line(s_Line);

    for (std::size_t k = 1; k < static_cast<std::size_t>(Kind::Count); ++k) {
        auto& s_Stats = m_Stats[k];

        if (!s_Stats.calls)
            continue;

        std::string s_Values;

        for (const auto& [s_Value, s_Count] : s_Stats.values) {
            Event s_Probe;
            s_Probe.kind = static_cast<Kind>(k);
            s_Probe.value = s_Value;
            s_Values += (s_Values.empty() ? " (" : ", ") + ValueText(s_Probe) + " x" + std::to_string(s_Count);
        }

        if (!s_Values.empty())
            s_Values += ")";

        std::vector<std::pair<uint64_t, uint32_t>> s_Callers(s_Stats.callers.begin(), s_Stats.callers.end());
        std::ranges::sort(s_Callers, [](const auto& a, const auto& b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
        std::string s_Top;

        for (std::size_t i = 0; i < s_Callers.size() && i < 3; ++i)
            s_Top += (s_Top.empty() ? "" : ", ") + Address(s_Callers[i].first) + " x" + std::to_string(s_Callers[i].second);

        if (s_Callers.size() > 3)
            s_Top += ", +" + std::to_string(s_Callers.size() - 3) + " more";

        std::snprintf(s_Line, sizeof(s_Line), "      %-13s %u calls, %zu actors", Name(static_cast<Kind>(k)), s_Stats.calls, s_Stats.subjects.size());
        Line(std::string(s_Line) + s_Values + "; callers " + s_Top);
        s_Stats = {};
    }

    m_PhaseEvents = 0;
}

std::string LifecycleTrace::Report::Take() {
    return std::exchange(m_Out, {});
}

std::string LifecycleTrace::Report::Address(uint64_t p_At) const {
    char s_Text[64];

    if (!p_At)
        return "-";

    if (p_At >= m_Module.base && p_At < m_Module.base + m_Module.size)
        std::snprintf(s_Text, sizeof(s_Text), "%s+0x%llx", m_Module.name.c_str(), static_cast<unsigned long long>(p_At - m_Module.base));
    else
        std::snprintf(s_Text, sizeof(s_Text), "0x%llx", static_cast<unsigned long long>(p_At));

    return s_Text;
}

std::string LifecycleTrace::Report::ValueText(const Event& p_Event) const {
    const long long v = p_Event.value;

    switch (p_Event.kind) {
        case Kind::Activate:
        case Kind::Activated:
        case Kind::Deactivate:
        case Kind::Deactivated:
        case Kind::ReleaseId: return "id " + std::to_string(v);
        case Kind::Destroy: return "flags " + std::to_string(v);
        case Kind::State: return "state " + std::to_string(v);
        case Kind::Enabled: return v ? "on" : "off";
        case Kind::Alive: return v ? "alive" : "not alive";
        case Kind::Drain: return std::to_string(v) + " queued";
        case Kind::RenderRelease: return "node " + std::to_string(v);
        default: return "";
    }
}

void LifecycleTrace::Report::Line(const std::string& p_Text) {
    m_Out += p_Text;
    m_Out += '\n';
}
