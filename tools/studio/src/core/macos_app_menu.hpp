#pragma once

#include <functional>

namespace dbc::studio::core
{
    struct MacOsAppMenuHandlers
    {
        std::function<void()> OnAbout;
        std::function<void()> OnSettings;
        std::function<void()> OnQuit;
    };

#if defined(__APPLE__) && !defined(DBC_STUDIO_IOS)
    void InstallMacOsAppMenu(MacOsAppMenuHandlers Handlers);
    void UninstallMacOsAppMenu();
#else
    inline void InstallMacOsAppMenu(MacOsAppMenuHandlers)
    {
    }

    inline void UninstallMacOsAppMenu()
    {
    }
#endif

} // namespace dbc::studio::core
