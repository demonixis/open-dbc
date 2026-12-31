#pragma once

#include <filesystem>
#include <vector>

namespace dbc::studio::core
{
#if defined(OPENDBC_MAC_APP_STORE)
    // Persists a macOS App Sandbox security-scoped bookmark for a user-picked file or folder.
    bool RememberSecurityScopedPath(const std::filesystem::path& Path);
    // Restores persisted security-scoped bookmarks at launch and returns the granted paths.
    std::vector<std::filesystem::path> RestoreSecurityScopedBookmarks();
    // Releases all active security-scoped resource handles at shutdown.
    void ReleaseSecurityScopedBookmarks();
#else
    inline bool RememberSecurityScopedPath(const std::filesystem::path&)
    {
        return false;
    }

    inline std::vector<std::filesystem::path> RestoreSecurityScopedBookmarks()
    {
        return {};
    }

    inline void ReleaseSecurityScopedBookmarks()
    {
    }
#endif

} // namespace dbc::studio::core
