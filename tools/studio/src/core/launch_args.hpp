#pragma once

#include <span>
#include <string_view>
#include <vector>

namespace dbc::studio::core
{
    inline bool IsAppleSingleArgFlag(std::string_view Argument)
    {
        return Argument.starts_with("-psn_");
    }

    inline bool IsAppleTwoArgFlag(std::string_view Argument)
    {
        return Argument.starts_with("-NS") || Argument.starts_with("-Apple");
    }

    // LaunchServices, Finder, and Xcode pass Cocoa/NSUserDefaults flags (-psn_*, -NS*, -Apple*)
    // to macOS app bundles. Strip them before OpenDBC's CLI parser sees the arguments.
    inline std::vector<std::string_view> FilterAppleLaunchArguments(std::span<const std::string_view> Arguments)
    {
        std::vector<std::string_view> Filtered;
        Filtered.reserve(Arguments.size());
        for (std::size_t Index = 0; Index < Arguments.size(); ++Index)
        {
            const std::string_view Argument = Arguments[Index];
            if (IsAppleSingleArgFlag(Argument))
            {
                continue;
            }
            if (IsAppleTwoArgFlag(Argument))
            {
                if (Index + 1 < Arguments.size() && !Arguments[Index + 1].starts_with("-"))
                {
                    ++Index;
                }
                continue;
            }
            Filtered.push_back(Argument);
        }
        return Filtered;
    }

} // namespace dbc::studio::core
