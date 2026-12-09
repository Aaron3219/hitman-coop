#pragma once

// The stand-in's helpers (its AI modifier, the perceptibility switches, the steering entities) are
// built from templates the mod loads itself. Two rules follow from how the game tears a scene down:
// - A template may only go once nothing built from it is alive. The game's scene clear still walks
//   left-over instances and reads their type data from their template: released under a live
//   helper, that read hits freed memory (QueryInterface, +0xf196c3 on 3.300.0 Steam, +0xf17893 on
//   Epic; seen at the main menu's clear after leaving Dubai). A different scene being allocated
//   does not mean the helpers are gone: the scene does not own them, the mod does.
// - Nothing the mod holds may still reference a package resource when the game unmounts it.
// So before every scene clear the helpers are deleted, and their templates released right after.
namespace FactoryLifetime {
    // Counts the instances built from one set of templates that have not been deleted yet.
    class Ledger {
    public:
        void Built() { ++m_Live; }
        void Deleted() {
            if (m_Live > 0)
                --m_Live;
        }
        int Live() const { return m_Live; }
        bool CanRelease() const { return m_Live == 0; }

    private:
        int m_Live = 0;
    };

    struct Teardown {
        int deleted = 0;
        int alive = 0;
        bool released = false;
    };

    // Deletes the helpers, then releases the templates only if nothing built from them is left.
    // A helper that survives (forgotten instead of deleted) keeps its templates: a leak, not a
    // use-after-free.
    template <class Delete, class Release>
    Teardown DeleteThenRelease(Ledger& p_Ledger, Delete&& p_Delete, Release&& p_Release) {
        Teardown s_Result;
        s_Result.deleted = p_Delete();
        s_Result.alive = p_Ledger.Live();

        if (p_Ledger.CanRelease()) {
            p_Release();
            s_Result.released = true;
        }

        return s_Result;
    }
}
