#include "macos_app_menu.hpp"

#import <AppKit/AppKit.h>

#include <utility>

@interface OpenDbcAppMenuTarget : NSObject
- (void)openAbout:(id)sender;
- (void)openSettings:(id)sender;
- (void)requestQuit:(id)sender;
@end

namespace
{
    dbc::studio::core::MacOsAppMenuHandlers GHandlers;
    OpenDbcAppMenuTarget* GMenuTarget = nil;
} // namespace

@implementation OpenDbcAppMenuTarget

- (void)openAbout:(id)sender
{
    (void)sender;
    if (GHandlers.OnAbout)
    {
        GHandlers.OnAbout();
    }
}

- (void)openSettings:(id)sender
{
    (void)sender;
    if (GHandlers.OnSettings)
    {
        GHandlers.OnSettings();
    }
}

- (void)requestQuit:(id)sender
{
    (void)sender;
    if (GHandlers.OnQuit)
    {
        GHandlers.OnQuit();
    }
}

@end

namespace dbc::studio::core
{
    void InstallMacOsAppMenu(MacOsAppMenuHandlers Handlers)
    {
        @autoreleasepool
        {
            GHandlers = std::move(Handlers);
            if (NSApp == nil)
            {
                return;
            }
            NSMenu* MainMenu = [NSApp mainMenu];
            if (MainMenu == nil || [MainMenu numberOfItems] == 0)
            {
                return;
            }
            NSMenu* AppMenu = [[MainMenu itemAtIndex:0] submenu];
            if (AppMenu == nil)
            {
                return;
            }
            if (GMenuTarget == nil)
            {
                GMenuTarget = [[OpenDbcAppMenuTarget alloc] init];
            }

            for (NSMenuItem* Item in [AppMenu itemArray])
            {
                if ([Item isSeparatorItem])
                {
                    continue;
                }
                if ([Item action] == @selector(orderFrontStandardAboutPanel:) ||
                    [[Item title] hasPrefix:@"About "])
                {
                    [Item setTarget:GMenuTarget];
                    [Item setAction:@selector(openAbout:)];
                    [Item setEnabled:YES];
                }
                else if ([[Item keyEquivalent] isEqualToString:@","] ||
                         [[Item title] hasPrefix:@"Preferences"] ||
                         [[Item title] hasPrefix:@"Settings"])
                {
                    [Item setTitle:@"Settings…"];
                    [Item setKeyEquivalent:@","];
                    [Item setKeyEquivalentModifierMask:NSEventModifierFlagCommand];
                    [Item setTarget:GMenuTarget];
                    [Item setAction:@selector(openSettings:)];
                    [Item setEnabled:YES];
                }
                else if ([Item action] == @selector(terminate:) ||
                         ([[Item keyEquivalent] isEqualToString:@"q"] && [[Item title] hasPrefix:@"Quit"]))
                {
                    [Item setTarget:GMenuTarget];
                    [Item setAction:@selector(requestQuit:)];
                    [Item setEnabled:YES];
                }
            }
        }
    }

    void UninstallMacOsAppMenu()
    {
        GHandlers = {};
        GMenuTarget = nil;
    }

} // namespace dbc::studio::core
