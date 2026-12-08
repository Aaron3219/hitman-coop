#include "InteractionWatch.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace {
    // 3.300.0's ZInteractionManager (see the header).
    constexpr std::size_t c_ListOffset = 0x38;
    constexpr std::size_t c_EntryStride = 0x150;
    constexpr std::size_t c_EntityOffset = 0x138;
    constexpr std::size_t c_MaxEntries = 16384;

    std::atomic<InteractionWatch::State> g_State = InteractionWatch::State::NotStarted;
    std::atomic<std::uintptr_t> g_Manager = 0;
    std::thread g_Thread;

    uint32_t U32At(const uint8_t* p_At) { uint32_t v; std::memcpy(&v, p_At, 4); return v; }
    uint64_t U64At(const uint8_t* p_At) { uint64_t v; std::memcpy(&v, p_At, 8); return v; }

    // Plain copies that report a fault instead of taking the game down. No C++ objects here: the
    // function uses structured exception handling.
    bool CopyGuarded(void* p_To, const void* p_From, std::size_t p_Size) {
        __try {
            std::memcpy(p_To, p_From, p_Size);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    std::size_t FindGuarded(const uint8_t* p_Image, std::size_t p_Size, const char* p_Name, std::size_t p_NameLength,
        const InteractionWatch::Section* p_Data, const InteractionWatch::Section* p_Rdata) {
        __try {
            return InteractionWatch::FindObjectByRtti(p_Image, p_Size, std::string_view(p_Name, p_NameLength), *p_Data, *p_Rdata);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return 0;
        }
    }

    // The game's own sections, by name.
    bool SectionOf(const uint8_t* p_Base, const char* p_Name, InteractionWatch::Section& p_Out) {
        const auto* s_Dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(p_Base);
        const auto* s_Nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(p_Base + s_Dos->e_lfanew);
        const auto* s_Section = IMAGE_FIRST_SECTION(s_Nt);

        for (WORD i = 0; i < s_Nt->FileHeader.NumberOfSections; ++i, ++s_Section) {
            if (std::strncmp(reinterpret_cast<const char*>(s_Section->Name), p_Name, IMAGE_SIZEOF_SHORT_NAME) == 0) {
                p_Out.begin = s_Section->VirtualAddress;
                p_Out.end = p_Out.begin + s_Section->Misc.VirtualSize;
                p_Out.initialisedEnd = p_Out.begin + std::min<std::size_t>(s_Section->SizeOfRawData, s_Section->Misc.VirtualSize);
                return true;
            }
        }

        return false;
    }

    void Look() {
        const auto* s_Base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
        const auto* s_Nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(s_Base + reinterpret_cast<const IMAGE_DOS_HEADER*>(s_Base)->e_lfanew);
        InteractionWatch::Section s_Data, s_Rdata;
        std::size_t s_At = 0;

        if (SectionOf(s_Base, ".data", s_Data) && SectionOf(s_Base, ".rdata", s_Rdata)) {
            constexpr char c_Name[] = ".?AVZInteractionManager@@";
            s_At = FindGuarded(s_Base, s_Nt->OptionalHeader.SizeOfImage, c_Name, sizeof(c_Name) - 1, &s_Data, &s_Rdata);
        }

        g_Manager = s_At ? reinterpret_cast<std::uintptr_t>(s_Base) + s_At : 0;
        g_State = s_At ? InteractionWatch::State::Found : InteractionWatch::State::NotFound;
    }
}

std::size_t InteractionWatch::FindObjectByRtti(const uint8_t* p_Image, std::size_t p_Size, std::string_view p_DecoratedName,
    Section p_Data, Section p_Rdata) {
    const auto s_Fits = [&](const Section& p_Section) {
        return p_Section.begin <= p_Section.initialisedEnd && p_Section.initialisedEnd <= p_Section.end && p_Section.end <= p_Size;
    };

    if (!p_Image || p_DecoratedName.empty() || !s_Fits(p_Data) || !s_Fits(p_Rdata))
        return 0;

    const auto s_Base = reinterpret_cast<uint64_t>(p_Image);

    // The type descriptor: a vtable pointer, a spare pointer, then the name with its terminator.
    std::string s_Needle(p_DecoratedName);
    s_Needle.push_back('\0');
    const uint8_t* s_From = p_Image + std::min(p_Data.begin + 16, p_Data.initialisedEnd);
    const uint8_t* s_To = p_Image + p_Data.initialisedEnd;
    const auto* s_Name = std::search(s_From, s_To,
        std::boyer_moore_horspool_searcher(reinterpret_cast<const uint8_t*>(s_Needle.data()), reinterpret_cast<const uint8_t*>(s_Needle.data()) + s_Needle.size()));

    if (s_Name == s_To)
        return 0;

    const std::size_t s_Descriptor = static_cast<std::size_t>(s_Name - p_Image) - 16;

    // The complete object locator of its primary vtable: signature 1, offset 0, the descriptor, and
    // its own offset last (x64 locators name everything by offset into the image).
    std::size_t s_Locator = 0;

    for (std::size_t i = (p_Rdata.begin + 3) & ~std::size_t(3); i + 24 <= p_Rdata.initialisedEnd; i += 4) {
        if (U32At(p_Image + i + 12) == s_Descriptor && U32At(p_Image + i) == 1 && U32At(p_Image + i + 4) == 0 &&
            U32At(p_Image + i + 20) == i) {
            s_Locator = i;
            break;
        }
    }

    if (!s_Locator)
        return 0;

    // The vtable follows a pointer to its locator.
    std::size_t s_Vtable = 0;

    for (std::size_t i = (p_Rdata.begin + 7) & ~std::size_t(7); i + 16 <= p_Rdata.initialisedEnd; i += 8) {
        if (U64At(p_Image + i) == s_Base + s_Locator) {
            s_Vtable = i + 8;
            break;
        }
    }

    if (!s_Vtable)
        return 0;

    // The object: the game sets its vtable when it builds it, so this part may be past the bytes
    // from the file.
    for (std::size_t i = (p_Data.begin + 7) & ~std::size_t(7); i + 8 <= p_Data.end; i += 8)
        if (i != s_Vtable - 8 && U64At(p_Image + i) == s_Base + s_Vtable)
            return i;

    return 0;
}

std::size_t InteractionWatch::CountReferencing(std::span<const uint8_t> p_Entries, std::size_t p_Stride, std::size_t p_EntityOffset,
    const std::unordered_set<const void*>& p_Tree) {
    if (p_Stride == 0 || p_EntityOffset + sizeof(void*) > p_Stride || p_Tree.empty())
        return 0;

    std::size_t s_Count = 0;

    for (std::size_t i = 0; i + p_Stride <= p_Entries.size(); i += p_Stride) {
        const void* s_Entity = nullptr;
        std::memcpy(&s_Entity, p_Entries.data() + i + p_EntityOffset, sizeof(s_Entity));
        s_Count += s_Entity && p_Tree.contains(s_Entity) ? 1 : 0;
    }

    return s_Count;
}

void InteractionWatch::Start() {
    auto s_Expected = State::NotStarted;

    if (g_State.compare_exchange_strong(s_Expected, State::Looking))
        g_Thread = std::thread(Look);
}

InteractionWatch::State InteractionWatch::Ready() { return g_State; }

void InteractionWatch::Stop() {
    if (g_Thread.joinable())
        g_Thread.join();
}

std::uintptr_t InteractionWatch::Offset() {
    const std::uintptr_t s_Manager = g_Manager;
    return s_Manager ? s_Manager - reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) : 0;
}

bool InteractionWatch::ReadPointer(const void* p_At, const void*& p_Out) {
    return CopyGuarded(&p_Out, p_At, sizeof(p_Out));
}

InteractionWatch::Count InteractionWatch::Referencing(const std::unordered_set<const void*>& p_Tree) {
    Count s_Out;
    const std::uintptr_t s_Manager = g_Manager;

    if (g_State != State::Found || !s_Manager)
        return s_Out;

    uint64_t s_List[2] {};

    if (!CopyGuarded(s_List, reinterpret_cast<const void*>(s_Manager + c_ListOffset), sizeof(s_List)))
        return s_Out;

    const uint64_t s_Begin = s_List[0], s_End = s_List[1];

    if (s_End < s_Begin || (s_End - s_Begin) % c_EntryStride != 0 || (s_End - s_Begin) / c_EntryStride > c_MaxEntries)
        return s_Out;

    std::vector<uint8_t> s_Entries(static_cast<std::size_t>(s_End - s_Begin));

    if (!s_Entries.empty() && !CopyGuarded(s_Entries.data(), reinterpret_cast<const void*>(s_Begin), s_Entries.size()))
        return s_Out;

    s_Out.ok = true;
    s_Out.entries = s_Entries.size() / c_EntryStride;
    s_Out.referencing = CountReferencing(s_Entries, c_EntryStride, c_EntityOffset, p_Tree);
    return s_Out;
}
