#include <doctest/doctest.h>

#include "core/platform.hpp"
#include "core/settings.hpp"
#include "core/workspace.hpp"
#include "engine/systems/dll_system.hpp"
#include "toolchain/process_runner.hpp"

#include <filesystem>
#include <string>

namespace dbc
{
    class EngineKernel
    {
    };
} // namespace dbc

TEST_CASE("Mac App Store platform traits separate App Sandbox from mobile touch UI")
{
    CHECK(dbc::studio::core::platform::IsSandboxed());
    CHECK(dbc::studio::core::platform::IsMacAppStore());
    CHECK_FALSE(dbc::studio::core::platform::IsMobile());
    CHECK_FALSE(dbc::studio::core::platform::UsesTouchUi());
    CHECK(dbc::studio::core::platform::HasNativeFileDialog());
    CHECK_FALSE(dbc::studio::core::platform::HasFreeformFileSystem());
    CHECK_FALSE(dbc::studio::core::platform::CanExportArtifacts());
    CHECK(dbc::studio::core::platform::UsesInProcessExecution());
    CHECK_FALSE(dbc::studio::core::platform::SharesHostWindowForRun());
    CHECK(dbc::studio::core::platform::UiScaleHint() == doctest::Approx(1.0f));

    const dbc::studio::core::Settings Defaults{};
    CHECK(Defaults.ShowMenuBar);
    CHECK(Defaults.ShowStatusBar);
    CHECK_FALSE(Defaults.FullScreen);
}

TEST_CASE("Sandboxed DllSystem refuses LOAD DLL and CALL DLL without dlopen")
{
    dbc::EngineKernel DummyKernel;
    dbc::DllSystem Dlls(DummyKernel);
    std::string Error;
    CHECK_FALSE(Dlls.LoadDll("plugin.dylib", 1, &Error));
    CHECK(Error.find("sandboxed") != std::string::npos);

    int Exists = 1;
    CHECK(Dlls.DllExist(Exists, 1, &Error));
    CHECK(Exists == 0);

    int CallExists = 1;
    CHECK(Dlls.DllCallExist(CallExists, 1, "fn", &Error));
    CHECK(CallExists == 0);

    dbc::DllSystem::Value Result;
    Error.clear();
    CHECK_FALSE(Dlls.CallDll(Result, 1, "fn", {}, &Error));
    CHECK(Error.find("sandboxed") != std::string::npos);
}

TEST_CASE("Sandboxed ProcessRunner refuses to spawn external tools")
{
    dbc::studio::toolchain::ProcessRequest Request;
    Request.Arguments = {"/usr/bin/true"};
    const dbc::studio::toolchain::ProcessResult Result =
        dbc::studio::toolchain::RunProcess(Request, {}, nullptr, false);
    CHECK_FALSE(static_cast<bool>(Result));
    CHECK_FALSE(Result.Error.empty());
}

TEST_CASE("Sandboxed Workspace treats granted Powerbox folders as writable")
{
    dbc::studio::core::Workspace Workspace;
    Workspace.Initialize();

    const std::filesystem::path External = std::filesystem::temp_directory_path() / "opendbc-mas-picked-project";
    CHECK_FALSE(Workspace.IsWritable(External));

    Workspace.GrantFolder(External);
    CHECK(Workspace.IsWritable(External));
    CHECK(Workspace.IsWritable(External / "main.dba"));
}
