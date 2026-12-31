#pragma once

namespace dbc::studio
{
    namespace core
    {
        // Platform capabilities of the single OpenDBC product. App Sandbox restrictions
        // (no child processes, no artifact export, container/Powerbox storage) are kept
        // orthogonal from mobile touch UX so the Mac App Store edition stays a native
        // desktop Studio.
        namespace platform
        {
            constexpr bool IsSandboxed()
            {
#if defined(DBC_STUDIO_SANDBOXED) || defined(OPENDBC_SANDBOXED)
                return true;
#else
                return false;
#endif
            }

            constexpr bool IsIos()
            {
#if defined(DBC_STUDIO_IOS)
                return true;
#else
                return false;
#endif
            }

            constexpr bool IsAndroid()
            {
#if defined(DBC_STUDIO_ANDROID)
                return true;
#else
                return false;
#endif
            }

            constexpr bool IsMacAppStore()
            {
#if defined(OPENDBC_MAC_APP_STORE)
                return true;
#else
                return false;
#endif
            }

            constexpr bool IsMobile()
            {
                return IsIos() || IsAndroid();
            }

            constexpr bool UsesTouchUi()
            {
                return IsMobile();
            }

            // SDL_dialog has Cocoa, Windows, Unix and Android backends, but nothing for UIKit.
            // Native macOS App Store uses NSOpenPanel / NSSavePanel (Powerbox) via SDL_dialog.
            constexpr bool HasNativeFileDialog()
            {
                return !IsMobile();
            }

            // A sandboxed build has no freeform access to "/" on disk: storage comes from
            // container roots and (on macOS MAS) Powerbox-selected folders with bookmarks.
            constexpr bool HasFreeformFileSystem()
            {
                return !IsSandboxed();
            }

            constexpr bool CanExportArtifacts()
            {
                return !IsSandboxed();
            }

            constexpr bool UsesInProcessExecution()
            {
                return IsSandboxed();
            }

            // Mobile targets have a single full-screen window and lend it to in-process runs.
            // Sandboxed macOS runs in-process programs in a separate desktop window so the Studio
            // and its Stop button stay visible.
            constexpr bool SharesHostWindowForRun()
            {
                return IsMobile();
            }

            // Touch-sized hit targets and a bigger default font on mobile only.
            constexpr float UiScaleHint()
            {
                return UsesTouchUi() ? 1.6f : 1.0f;
            }
        } // namespace platform
    } // namespace core

} // namespace dbc::studio
