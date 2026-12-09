#include "InteractionWatch.h"
#include "TestFramework.h"

#include <cstring>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace {
    void Put32(std::vector<uint8_t>& p_Image, size_t p_At, uint32_t p_Value) { std::memcpy(p_Image.data() + p_At, &p_Value, 4); }
    void Put64(std::vector<uint8_t>& p_Image, size_t p_At, uint64_t p_Value) { std::memcpy(p_Image.data() + p_At, &p_Value, 8); }

    // A tiny image laid out the way MSVC emits RTTI: the type descriptor (its name 16 bytes in), the
    // complete object locator naming it and itself by offset, the vtable after a pointer to the
    // locator, and a global object whose first field is that vtable.
    std::vector<uint8_t> ImageWith(std::string_view p_Name, size_t p_Global) {
        std::vector<uint8_t> s_Image(0x1000);
        const auto s_Base = reinterpret_cast<uint64_t>(s_Image.data());
        std::memcpy(s_Image.data() + 0x110, p_Name.data(), p_Name.size()); // type descriptor at 0x100
        Put32(s_Image, 0x200, 1);      // signature
        Put32(s_Image, 0x204, 0);      // primary vtable
        Put32(s_Image, 0x20C, 0x100);  // the type descriptor
        Put32(s_Image, 0x214, 0x200);  // itself
        Put64(s_Image, 0x300, s_Base + 0x200);
        Put64(s_Image, p_Global, s_Base + 0x308);
        return s_Image;
    }
}

namespace {
    std::size_t Find(const std::vector<uint8_t>& p_Image, std::string_view p_Name,
        InteractionWatch::Section p_Data = { 0, 0x1000, 0x1000 }, InteractionWatch::Section p_Rdata = { 0, 0x1000, 0x1000 }) {
        return InteractionWatch::FindObjectByRtti(p_Image.data(), p_Image.size(), p_Name, p_Data, p_Rdata);
    }
}

TEST(InteractionWatch_FindsTheGlobalByItsClassName) {
    auto s_Image = ImageWith(".?AVZInteractionManager@@", 0x800);
    CHECK(Find(s_Image, ".?AVZInteractionManager@@") == 0x800);
    // A name that only starts the same is another class.
    CHECK(Find(s_Image, ".?AVZInteractionManager") == 0);

    auto s_Other = ImageWith(".?AVZInteractionManagerBase@@", 0x800);
    CHECK(Find(s_Other, ".?AVZInteractionManager@@") == 0);
}

TEST(InteractionWatch_LooksOnlyInTheSectionsThatHoldEachPart) {
    // The name and the object in .data (the object possibly past its initialised part), the
    // locator and the vtable in .rdata.
    auto s_Image = ImageWith(".?AVZInteractionManager@@", 0x800);
    CHECK(Find(s_Image, ".?AVZInteractionManager@@", { 0x100, 0x180, 0x900 }, { 0x200, 0x400, 0x400 }) == 0x800);
    // The name past .data's initialised part, the object outside .data, the locator outside .rdata.
    CHECK(Find(s_Image, ".?AVZInteractionManager@@", { 0x100, 0x108, 0x900 }, { 0x200, 0x400, 0x400 }) == 0);
    CHECK(Find(s_Image, ".?AVZInteractionManager@@", { 0x100, 0x180, 0x700 }, { 0x200, 0x400, 0x400 }) == 0);
    CHECK(Find(s_Image, ".?AVZInteractionManager@@", { 0x100, 0x180, 0x900 }, { 0x204, 0x400, 0x400 }) == 0);
}

TEST(InteractionWatch_SkipsTheLocatorOfASecondaryBase) {
    // The real 3.300.0 class has a locator for a base at offset 8 before its primary one.
    auto s_Image = ImageWith(".?AVZInteractionManager@@", 0x800);
    Put32(s_Image, 0x1C0, 1);
    Put32(s_Image, 0x1C4, 8);
    Put32(s_Image, 0x1CC, 0x100);
    Put32(s_Image, 0x1D4, 0x1C0);
    CHECK(Find(s_Image, ".?AVZInteractionManager@@") == 0x800);
}

TEST(InteractionWatch_IgnoresALocatorThatDoesNotNameItself) {
    auto s_Image = ImageWith(".?AVZInteractionManager@@", 0x800);
    Put32(s_Image, 0x214, 0x240);
    CHECK(Find(s_Image, ".?AVZInteractionManager@@") == 0);
}

TEST(InteractionWatch_CountsEntriesThatReferenceTheTree) {
    constexpr size_t c_Stride = 0x150, c_Entity = 0x138;
    std::vector<uint8_t> s_Entries(c_Stride * 4);
    int s_A = 0, s_B = 0, s_Elsewhere = 0;
    const auto s_Set = [&](size_t p_Entry, const void* p_Entity) {
        std::memcpy(s_Entries.data() + p_Entry * c_Stride + c_Entity, &p_Entity, sizeof(p_Entity));
    };
    s_Set(0, &s_A);
    s_Set(1, &s_Elsewhere);
    s_Set(2, nullptr);
    s_Set(3, &s_B);

    const std::unordered_set<const void*> s_Tree { &s_A, &s_B };
    CHECK(InteractionWatch::CountReferencing(s_Entries, c_Stride, c_Entity, s_Tree) == 2);
    CHECK(InteractionWatch::CountReferencing(s_Entries, c_Stride, c_Entity, {}) == 0);
    // A partial entry at the end is not read.
    CHECK(InteractionWatch::CountReferencing(std::span(s_Entries).first(c_Stride * 3 + 8), c_Stride, c_Entity, s_Tree) == 1);
}
