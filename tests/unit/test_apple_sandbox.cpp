#include "unique_suffix.hpp"
#include <doctest/doctest.h>

#include "core/launch_args.hpp"
#include "engine/engine_math.hpp"
#include "interpreter/command_line.hpp"

#include <array>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace
{
    namespace fs = std::filesystem;

#if !defined(_WIN32)
    struct LockedDirectory
    {
        LockedDirectory()
        {
            const auto Suffix = dbc::testing::UniqueSuffix();
            Root = fs::temp_directory_path() / ("opendbc-eperm-" + std::to_string(Suffix));
            Subdir = Root / "locked";
            fs::create_directories(Subdir);
            fs::permissions(Subdir, fs::perms::none, fs::perm_options::replace);
        }

        ~LockedDirectory()
        {
            std::error_code Ignored;
            fs::permissions(Subdir, fs::perms::owner_all, fs::perm_options::replace, Ignored);
            fs::remove_all(Root, Ignored);
        }

        fs::path Root{};
        fs::path Subdir{};
    };
#endif
} // namespace

TEST_CASE("Apple launch arguments are stripped before OpenDBC CLI parsing")
{
    const std::array<std::string_view, 1> PsnOnly{"-psn_0_123456"};
    const auto FilteredPsn = dbc::studio::core::FilterAppleLaunchArguments(PsnOnly);
    CHECK(FilteredPsn.empty());
    const auto ParsedPsn = dbc::interpreter::ParseCommandLine(FilteredPsn);
    REQUIRE(ParsedPsn);
    CHECK(ParsedPsn.Command->Action == dbc::interpreter::CommandLineAction::Studio);
    CHECK_FALSE(ParsedPsn.Command->Path.has_value());

    const std::array<std::string_view, 7> LaunchFlags{
        "-psn_0_42",
        "-NSDocumentRevisionsDebugMode",
        "YES",
        "-AppleLanguages",
        "(fr)",
        "-ApplePersistenceIgnoreState",
        "YES",
    };
    const auto FilteredAll = dbc::studio::core::FilterAppleLaunchArguments(LaunchFlags);
    CHECK(FilteredAll.empty());
    const auto ParsedAll = dbc::interpreter::ParseCommandLine(FilteredAll);
    REQUIRE(ParsedAll);
    CHECK(ParsedAll.Command->Action == dbc::interpreter::CommandLineAction::Studio);

    const std::array<std::string_view, 6> Mixed{
        "-NSDocumentRevisionsDebugMode", "YES", "run", "game.dba", "--headless", "-AppleLocale",
    };
    const auto FilteredMixed = dbc::studio::core::FilterAppleLaunchArguments(Mixed);
    REQUIRE(FilteredMixed.size() == 3);
    CHECK(FilteredMixed[0] == "run");
    CHECK(FilteredMixed[1] == "game.dba");
    CHECK(FilteredMixed[2] == "--headless");
    const auto ParsedMixed = dbc::interpreter::ParseCommandLine(FilteredMixed);
    REQUIRE(ParsedMixed);
    CHECK(ParsedMixed.Command->Action == dbc::interpreter::CommandLineAction::Run);
    CHECK(ParsedMixed.Command->Headless);

    const std::array<std::string_view, 2> FlagBeforeOption{"-NSAppFlag", "--version"};
    const auto FilteredVersion = dbc::studio::core::FilterAppleLaunchArguments(FlagBeforeOption);
    REQUIRE(FilteredVersion.size() == 1);
    CHECK(FilteredVersion[0] == "--version");
    const auto ParsedVersion = dbc::interpreter::ParseCommandLine(FilteredVersion);
    CHECK(ParsedVersion.VersionRequested);
}

#if !defined(_WIN32)
TEST_CASE("PathExists and ResolveCaseInsensitivePath tolerate permission_denied directories")
{
    if (::geteuid() == 0)
    {
        return;
    }
    LockedDirectory Fixture;

    bool Exists = true;
    std::string Error;
    CHECK(dbc::PathExists(Fixture.Subdir / "shaders" / "missing.msl", Exists, &Error));
    CHECK_FALSE(Exists);
    CHECK(Error.empty());

    fs::path Resolved;
    Error.clear();
    CHECK(dbc::ResolveCaseInsensitivePath(Resolved, Fixture.Subdir, "shaders/missing.msl", &Error));
    CHECK(Resolved.empty());
    CHECK(Error.empty());
}
#endif
