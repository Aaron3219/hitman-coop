#pragma once

#include <cstdint>

namespace FactoryLifetime {
    // Restart can rebuild the same scene with its dynamic helpers still alive. The allocation
    // of a different native scene confirms the previous scope has been torn down.
    constexpr bool CanRelease(uint64_t p_OwningScene, uint64_t p_CurrentScene, bool p_SceneAllocated) {
        return p_SceneAllocated && p_OwningScene != 0 && p_OwningScene != UINT64_MAX &&
            p_CurrentScene != 0 && p_CurrentScene != UINT64_MAX && p_CurrentScene != p_OwningScene;
    }
}
