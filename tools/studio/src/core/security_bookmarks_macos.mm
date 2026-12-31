#include "security_bookmarks.hpp"
#include "engine/systems/log.hpp"
#include "path_utf8.hpp"

#import <Foundation/Foundation.h>

#include <mutex>

namespace dbc::studio::core
{
    namespace
    {
        NSString* const KBookmarksKey = @"OpenDBCSecurityScopedBookmarks";
        constexpr NSUInteger KMaxBookmarks = 32;

        std::mutex& BookmarkMutex()
        {
            static std::mutex Mutex;
            return Mutex;
        }

        NSMutableArray<NSURL*>* ActiveUrls()
        {
            static NSMutableArray<NSURL*>* Urls = [[NSMutableArray alloc] init];
            return Urls;
        }

        void RetainActiveUrl(NSURL* Url)
        {
            if (Url == nil || Url.path == nil)
            {
                return;
            }
            NSMutableArray<NSURL*>* Active = ActiveUrls();
            for (NSURL* Existing in Active)
            {
                if ([Existing.path isEqualToString:Url.path])
                {
                    return;
                }
            }
            if ([Url startAccessingSecurityScopedResource])
            {
                [Active addObject:Url];
            }
        }
    } // namespace

    bool RememberSecurityScopedPath(const std::filesystem::path& Path)
    {
        if (Path.empty())
        {
            return false;
        }
        @autoreleasepool
        {
            const std::string Utf8 = dbc::PathToUtf8(Path);
            NSString* NativePath = [NSString stringWithUTF8String:Utf8.c_str()];
            if (NativePath == nil)
            {
                return false;
            }
            NSURL* Url = [NSURL fileURLWithPath:NativePath];
            if (Url == nil)
            {
                return false;
            }
            NSError* Error = nil;
            NSData* Bookmark = [Url bookmarkDataWithOptions:NSURLBookmarkCreationWithSecurityScope
                             includingResourceValuesForKeys:nil
                                              relativeToURL:nil
                                                      error:&Error];
            if (Bookmark == nil)
            {
                if (Error != nil)
                {
                    DBC_LOG_DEBUG("Security-scoped bookmark not created for '{}': {}", Utf8,
                                  Error.localizedDescription.UTF8String ? Error.localizedDescription.UTF8String : "");
                }
                return false;
            }

            const std::lock_guard Lock(BookmarkMutex());
            RetainActiveUrl(Url);

            NSUserDefaults* Defaults = NSUserDefaults.standardUserDefaults;
            NSMutableArray<NSData*>* Updated = [NSMutableArray array];
            NSArray* Existing = [Defaults arrayForKey:KBookmarksKey];
            for (id Entry in Existing)
            {
                if (![Entry isKindOfClass:NSData.class])
                {
                    continue;
                }
                BOOL Stale = NO;
                NSURL* Other = [NSURL URLByResolvingBookmarkData:Entry
                                                         options:NSURLBookmarkResolutionWithSecurityScope
                                                   relativeToURL:nil
                                             bookmarkDataIsStale:&Stale
                                                           error:nil];
                if (Other != nil && Other.path != nil && ![Other.path isEqualToString:Url.path])
                {
                    [Updated addObject:Entry];
                }
            }
            [Updated addObject:Bookmark];
            while (Updated.count > KMaxBookmarks)
            {
                [Updated removeObjectAtIndex:0];
            }
            [Defaults setObject:Updated forKey:KBookmarksKey];
            return true;
        }
    }

    std::vector<std::filesystem::path> RestoreSecurityScopedBookmarks()
    {
        std::vector<std::filesystem::path> Granted;
        @autoreleasepool
        {
            const std::lock_guard Lock(BookmarkMutex());
            NSUserDefaults* Defaults = NSUserDefaults.standardUserDefaults;
            NSArray* Saved = [Defaults arrayForKey:KBookmarksKey];
            if (Saved.count == 0)
            {
                return Granted;
            }

            NSMutableArray<NSData*>* Refreshed = [NSMutableArray arrayWithCapacity:Saved.count];
            bool Dirty = false;
            for (id Entry in Saved)
            {
                if (![Entry isKindOfClass:NSData.class])
                {
                    Dirty = true;
                    continue;
                }
                BOOL Stale = NO;
                NSError* Error = nil;
                NSURL* Url = [NSURL URLByResolvingBookmarkData:Entry
                                                       options:NSURLBookmarkResolutionWithSecurityScope
                                                 relativeToURL:nil
                                           bookmarkDataIsStale:&Stale
                                                         error:&Error];
                if (Url == nil || Url.path == nil)
                {
                    Dirty = true;
                    continue;
                }
                if (![Url startAccessingSecurityScopedResource])
                {
                    Dirty = true;
                    continue;
                }
                NSMutableArray<NSURL*>* Active = ActiveUrls();
                bool AlreadyHeld = false;
                for (NSURL* Held in Active)
                {
                    if ([Held.path isEqualToString:Url.path])
                    {
                        AlreadyHeld = true;
                        break;
                    }
                }
                if (AlreadyHeld)
                {
                    [Url stopAccessingSecurityScopedResource];
                }
                else
                {
                    [Active addObject:Url];
                }

                NSData* Keep = Entry;
                if (Stale)
                {
                    NSData* Renewed = [Url bookmarkDataWithOptions:NSURLBookmarkCreationWithSecurityScope
                                    includingResourceValuesForKeys:nil
                                                     relativeToURL:nil
                                                             error:nil];
                    if (Renewed != nil)
                    {
                        Keep = Renewed;
                        Dirty = true;
                    }
                }
                [Refreshed addObject:Keep];
                if (Url.path.UTF8String != nullptr)
                {
                    Granted.push_back(dbc::PathFromUtf8(Url.path.UTF8String));
                }
            }
            if (Dirty)
            {
                [Defaults setObject:Refreshed forKey:KBookmarksKey];
            }
        }
        return Granted;
    }

    void ReleaseSecurityScopedBookmarks()
    {
        @autoreleasepool
        {
            const std::lock_guard Lock(BookmarkMutex());
            NSMutableArray<NSURL*>* Active = ActiveUrls();
            for (NSURL* Url in Active)
            {
                [Url stopAccessingSecurityScopedResource];
            }
            [Active removeAllObjects];
        }
    }

} // namespace dbc::studio::core
