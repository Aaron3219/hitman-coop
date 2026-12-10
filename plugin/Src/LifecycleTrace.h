#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

// The engine-independent half of the actor lifecycle trace (ActorLifecycle): a ring the native
// probes write to from any thread without locks, and the report one writer thread makes of it.
namespace LifecycleTrace {
    enum class Kind : uint16_t {
        Text,          // a marker or snapshot (value: its text's id)
        Activate,      // ZActor::Activate called (value: runtime id before)
        Activated,     // and returned (value: runtime id after)
        Deactivate,    // ZActor::Deactivate called (value: runtime id before)
        Deactivated,   // and returned (value: runtime id after)
        Destroy,       // ZActor's deleting destructor (value: its flags)
        State,         // the actor's state change (value: the new state)
        Enabled,       // set enabled (value: 1 on, 0 off)
        Alive,         // set alive (value: 1 alive, 0 not)
        AllocId,       // the actor manager hands it a runtime id
        ReleaseId,     // the actor manager takes its runtime id back (value: the id)
        Drain,         // the actor manager's pass over its outgoing enabled actors (subject: the manager, value: how many)
        Drained,       // one actor in that pass
        RenderRelease, // a render node released the normal way (subject: the renderable, value: the node index)
        Delete,        // ZEntityManager::DeleteEntity (subject: the actor, else the entity)
        Stack,         // a watched actor's whole stack at its next event (value: its text's id, the addresses in hex)
        Count
    };

    const char* Name(Kind p_Kind);

    struct Event {
        uint64_t seq = 0;
        uint64_t micros = 0; // since the trace started
        Kind kind = Kind::Text;
        uint32_t thread = 0;
        const void* subject = nullptr;
        int64_t value = 0;
        uint64_t caller = 0;  // return address into the caller
        uint64_t caller2 = 0; // and its caller's, where known
    };

    // A fixed number of slots, written from any thread without locks, read by one thread. The
    // oldest unread events are overwritten when it is full; Read counts them.
    class Ring {
    public:
        explicit Ring(std::size_t p_Capacity); // a power of two
        // Stores a copy of p_Event with the next sequence number, which it returns.
        uint64_t Record(const Event& p_Event);
        // Appends the events from p_Next on, in order, to p_Out (at most p_Max) and moves p_Next
        // past them. Stops at one still being written. Returns how many were lost (overwritten).
        uint64_t Read(uint64_t& p_Next, std::vector<Event>& p_Out, std::size_t p_Max = SIZE_MAX);
        std::size_t Capacity() const { return m_Mask + 1; }

    private:
        static constexpr int c_Words = 7;
        struct Slot {
            std::atomic<uint64_t> seq { 0 }; // the event's seq + 1 once written
            std::atomic<uint64_t> words[c_Words] {};
        };
        std::unique_ptr<Slot[]> m_Slots;
        std::size_t m_Mask;
        std::atomic<uint64_t> m_Next { 0 };
    };

    // Where addresses are printed relative to.
    struct Module {
        uint64_t base = 0;
        uint64_t size = 0;
        std::string name = "HITMAN3";
    };

    // The text the writer thread puts in the file. Each watched subject's events get a line of
    // their own; every event, watched or not, is summed up for its phase, which runs from one
    // Text event to the next.
    class Report {
    public:
        explicit Report(Module p_Module);
        void Watch(const void* p_Subject, const std::string& p_Label);
        void Add(const Event& p_Event, const std::string& p_Text = {});
        void Lost(uint64_t p_Count);
        // Ends the current phase: its summary is written.
        void Close();
        // What was written since the last call.
        std::string Take();

    private:
        struct KindStats {
            uint32_t calls = 0;
            std::unordered_map<const void*, uint32_t> subjects;
            std::map<int64_t, uint32_t> values;
            std::unordered_map<uint64_t, uint32_t> callers;
        };

        std::string Address(uint64_t p_At) const;
        std::string ValueText(const Event& p_Event) const;
        void Line(const std::string& p_Text);

        Module m_Module;
        std::unordered_map<const void*, std::string> m_Watched;
        KindStats m_Stats[static_cast<std::size_t>(Kind::Count)];
        uint32_t m_PhaseEvents = 0;
        std::string m_Out;
    };
}
