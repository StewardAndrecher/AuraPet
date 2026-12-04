#include "mac_window_layer.h"
#include "pet_window.h"

#include <QApplication>
#include <QDialog>
#include <QEvent>
#include <QGuiApplication>
#include <QHash>
#include <QMetaObject>
#include <QPointer>
#include <QSet>
#include <QWidget>
#include <QWindow>

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <dispatch/dispatch.h>
#include <cmath>
#include <unistd.h>

namespace {
struct SpacesPlistLayout {
    QStringList orderedKeys;
    QList<bool> orderedFullScreen;
    QHash<QString, int> keyToIndex;
    int plistCurrentIndex = -1;
    QString plistCurrentKey;
    bool plistFullScreen = false;
    QHash<uint32_t, int> windowSpaceCount;
    QHash<uint32_t, QString> windowUniqueSpace;
    bool valid = false;
};

struct LiveWindowServerScan {
    uint32_t activeWallpaperId = 0;
    QSet<uint32_t> aliveWallpaperIds;
    QHash<uint32_t, QString> wallpaperKeyHint;
    QSet<uint32_t> aliveNormalWins;
    QSet<uint32_t> onScreenNormalWins;
};

struct ZOrderProbeResult {
    bool needsReorder = false;
    NSInteger anchorWin = 0;
};

bool isCocoaPlatform()
{
    return QGuiApplication::platformName() == QLatin1String("cocoa");
}

QString normalizedUuidString(NSString* uuid)
{
    if (![uuid isKindOfClass:[NSString class]]) {
        return {};
    }
    return uuid.length > 0 ? QString::fromNSString(uuid) : QStringLiteral("__primary_empty_uuid__");
}

QString spaceIdentifierFromDict(NSDictionary* dict)
{
    if (![dict isKindOfClass:[NSDictionary class]]) {
        return {};
    }
    NSString* uuid = dict[@"uuid"];
    if ([uuid isKindOfClass:[NSString class]]) {
        return normalizedUuidString(uuid);
    }
    NSNumber* idNum = dict[@"ManagedSpaceID"] ?: dict[@"id64"];
    if ([idNum isKindOfClass:[NSNumber class]]) {
        return QString::number([idNum longLongValue]);
    }
    return {};
}

SpacesPlistLayout readSpacesPlistLayout()
{
    SpacesPlistLayout layout;
    if (!isCocoaPlatform()) {
        return layout;
    }

    CFPreferencesAppSynchronize(CFSTR("com.apple.spaces"));
    CFPropertyListRef rawConfig =
        CFPreferencesCopyAppValue(CFSTR("SpacesDisplayConfiguration"), CFSTR("com.apple.spaces"));
    if (!rawConfig) {
        return layout;
    }
    NSDictionary* cfg = (__bridge_transfer NSDictionary*)rawConfig;
    if (![cfg isKindOfClass:[NSDictionary class]]) {
        return layout;
    }

    NSDictionary* mgmt = cfg[@"Management Data"];
    NSArray* monitors = [mgmt isKindOfClass:[NSDictionary class]] ? mgmt[@"Monitors"] : nil;
    if (![monitors isKindOfClass:[NSArray class]]) {
        return layout;
    }

    NSDictionary* chosenMonitor = nil;
    for (NSDictionary* mon in monitors) {
        if (![mon isKindOfClass:[NSDictionary class]]) {
            continue;
        }
        if ([mon[@"Spaces"] isKindOfClass:[NSArray class]]) {
            chosenMonitor = mon;
            if ([mon[@"Display Identifier"] isEqualToString:@"Main"]) {
                break;
            }
        }
    }
    if (!chosenMonitor) {
        return layout;
    }

    NSArray* spacesList = chosenMonitor[@"Spaces"];
    NSDictionary* currentSpace = chosenMonitor[@"Current Space"];
    for (NSDictionary* sp in spacesList) {
        const QString key = spaceIdentifierFromDict(sp);
        if (key.isEmpty()) {
            continue;
        }
        const int idx = static_cast<int>(layout.orderedKeys.size());
        layout.orderedKeys.append(key);
        const int type = [sp[@"type"] isKindOfClass:[NSNumber class]] ? [sp[@"type"] intValue] : 0;
        layout.orderedFullScreen.append(type != 0);
        layout.keyToIndex.insert(key, idx);
    }

    layout.plistCurrentKey = spaceIdentifierFromDict(currentSpace);
    layout.plistCurrentIndex = layout.keyToIndex.value(layout.plistCurrentKey, -1);
    layout.plistFullScreen = (layout.plistCurrentIndex >= 0)
        ? layout.orderedFullScreen[layout.plistCurrentIndex]
        : ([currentSpace[@"type"] isKindOfClass:[NSNumber class]] && [currentSpace[@"type"] intValue] != 0);

    NSArray* spaceProps = cfg[@"Space Properties"];
    if ([spaceProps isKindOfClass:[NSArray class]] && !layout.keyToIndex.isEmpty()) {
        for (NSDictionary* prop in spaceProps) {
            if (![prop isKindOfClass:[NSDictionary class]]) {
                continue;
            }
            NSString* name = prop[@"name"];
            NSArray* winIds = prop[@"windows"];
            if (![name isKindOfClass:[NSString class]] || ![winIds isKindOfClass:[NSArray class]]) {
                continue;
            }
            const QString spKey = normalizedUuidString(name);
            if (!layout.keyToIndex.contains(spKey)) {
                continue;
            }
            for (NSNumber* num in winIds) {
                if ([num isKindOfClass:[NSNumber class]]) {
                    const uint32_t wid = [num unsignedIntValue];
                    layout.windowSpaceCount[wid] += 1;
                    layout.windowUniqueSpace.insert(wid, spKey);
                }
            }
        }
    }

    layout.valid = !layout.orderedKeys.isEmpty();
    return layout;
}

LiveWindowServerScan scanLiveWindows(pid_t selfPid)
{
    LiveWindowServerScan scan;
    const int wallpaperLayer = static_cast<int>(CGWindowLevelForKey(kCGDesktopWindowLevelKey)) - 1;
    CFArrayRef allList = CGWindowListCopyWindowInfo(kCGWindowListOptionAll, kCGNullWindowID);
    if (!allList) {
        return scan;
    }

    uint32_t fallbackOnScreenWallpaper = 0;
    const CFIndex count = CFArrayGetCount(allList);
    for (CFIndex i = 0; i < count; ++i) {
        NSDictionary* info = (__bridge NSDictionary*)CFArrayGetValueAtIndex(allList, i);
        const int layer = [info[(__bridge NSString*)kCGWindowLayer] intValue];
        const uint32_t wid = [info[(__bridge NSString*)kCGWindowNumber] unsignedIntValue];
        if (wid == 0) {
            continue;
        }
        const BOOL onScreen = [info[(__bridge NSString*)kCGWindowIsOnscreen] boolValue];
        CGRect bounds = CGRectZero;
        CFDictionaryRef boundsDict = (__bridge CFDictionaryRef)info[(__bridge NSString*)kCGWindowBounds];
        const bool hasBounds = boundsDict && CGRectMakeWithDictionaryRepresentation(boundsDict, &bounds);

        if (layer == wallpaperLayer) {
            NSString* name = info[(__bridge NSString*)kCGWindowName];
            const bool isNamedWallpaper = [name isKindOfClass:[NSString class]] && [name hasPrefix:@"Wallpaper-"];
            NSString* ownerName = info[(__bridge NSString*)kCGWindowOwnerName];
            if (!isNamedWallpaper && [ownerName isKindOfClass:[NSString class]]
                && !(hasBounds && bounds.size.width >= 300.0 && bounds.size.height >= 200.0)) {
                continue;
            }
            scan.aliveWallpaperIds.insert(wid);
            if (isNamedWallpaper) {
                NSString* suffix = [name substringFromIndex:10];
                scan.wallpaperKeyHint.insert(wid, normalizedUuidString(suffix));
            }
            if (onScreen) {
                if (hasBounds && std::abs(bounds.origin.x) < 1.5 && std::abs(bounds.origin.y) < 1.5) {
                    scan.activeWallpaperId = wid;
                } else if (fallbackOnScreenWallpaper == 0) {
                    fallbackOnScreenWallpaper = wid;
                }
            }
            continue;
        }

        if (layer != kCGNormalWindowLevel) {
            continue;
        }
        const pid_t ownerPid = [info[(__bridge NSString*)kCGWindowOwnerPID] intValue];
        if (ownerPid == selfPid) {
            continue;
        }
        if (!hasBounds || bounds.size.width < 60.0 || bounds.size.height < 60.0) {
            continue;
        }
        scan.aliveNormalWins.insert(wid);
        if (onScreen) {
            scan.onScreenNormalWins.insert(wid);
        }
    }

    if (scan.activeWallpaperId == 0) {
        scan.activeWallpaperId = fallbackOnScreenWallpaper;
    }
    CFRelease(allList);
    return scan;
}

ZOrderProbeResult probeSecondLayerOrder(pid_t frontPid, pid_t selfPid,
                                        const QSet<NSInteger>& managedMainWinNumbers,
                                        const QSet<NSInteger>& managedAllWinNumbers)
{
    ZOrderProbeResult result;
    if (managedMainWinNumbers.isEmpty()) {
        return result;
    }

    CFArrayRef rawList = CGWindowListCopyWindowInfo(
        kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
    if (!rawList) {
        return result;
    }

    NSInteger frontAppActiveWin = 0;
    NSInteger topmostExternalWin = 0;
    const CFIndex count = CFArrayGetCount(rawList);
    for (CFIndex i = 0; i < count; ++i) {
        NSDictionary* info = (__bridge NSDictionary*)CFArrayGetValueAtIndex(rawList, i);
        const int layer = [info[(__bridge NSString*)kCGWindowLayer] intValue];
        if (layer != kCGNormalWindowLevel) {
            continue;
        }
        const double alpha = [info[(__bridge NSString*)kCGWindowAlpha] doubleValue];
        if (alpha <= 0.01) {
            continue;
        }
        CGRect bounds = CGRectZero;
        CFDictionaryRef boundsDict = (__bridge CFDictionaryRef)info[(__bridge NSString*)kCGWindowBounds];
        if (!boundsDict || !CGRectMakeWithDictionaryRepresentation(boundsDict, &bounds)) {
            continue;
        }
        if (bounds.size.width < 60.0 || bounds.size.height < 60.0) {
            continue;
        }
        const pid_t ownerPid = [info[(__bridge NSString*)kCGWindowOwnerPID] intValue];
        if (ownerPid == selfPid) {
            continue;
        }
        const NSInteger winNum = [info[(__bridge NSString*)kCGWindowNumber] integerValue];
        if (winNum <= 0) {
            continue;
        }
        if (topmostExternalWin == 0) {
            topmostExternalWin = winNum;
        }
        if (ownerPid == frontPid && frontAppActiveWin == 0) {
            frontAppActiveWin = winNum;
            break;
        }
    }

    const NSInteger anchorWin = (frontAppActiveWin != 0) ? frontAppActiveWin : topmostExternalWin;
    if (anchorWin == 0) {
        CFRelease(rawList);
        return result;
    }

    bool anchorSeen = false;
    bool petAboveAnchor = false;
    bool olderWindowAbovePet = false;
    int petsSeenRightBelowAnchor = 0;

    for (CFIndex i = 0; i < count; ++i) {
        NSDictionary* info = (__bridge NSDictionary*)CFArrayGetValueAtIndex(rawList, i);
        if ([info[(__bridge NSString*)kCGWindowLayer] intValue] != kCGNormalWindowLevel) {
            continue;
        }
        if ([info[(__bridge NSString*)kCGWindowAlpha] doubleValue] <= 0.01) {
            continue;
        }
        const NSInteger winNum = [info[(__bridge NSString*)kCGWindowNumber] integerValue];
        if (winNum == anchorWin) {
            anchorSeen = true;
            continue;
        }
        if (managedAllWinNumbers.contains(winNum)) {
            if (!anchorSeen) {
                petAboveAnchor = true;
                break;
            }
            if (managedMainWinNumbers.contains(winNum)) {
                ++petsSeenRightBelowAnchor;
            }
            continue;
        }
        const pid_t ownerPid = [info[(__bridge NSString*)kCGWindowOwnerPID] intValue];
        if (ownerPid == selfPid) {
            continue;
        }
        CGRect bounds = CGRectZero;
        CFDictionaryRef boundsDict = (__bridge CFDictionaryRef)info[(__bridge NSString*)kCGWindowBounds];
        if (!boundsDict || !CGRectMakeWithDictionaryRepresentation(boundsDict, &bounds)
            || bounds.size.width < 60.0 || bounds.size.height < 60.0) {
            continue;
        }
        if (anchorSeen && petsSeenRightBelowAnchor < managedMainWinNumbers.size()) {
            olderWindowAbovePet = true;
            break;
        }
    }
    CFRelease(rawList);

    result.anchorWin = anchorWin;
    result.needsReorder = petAboveAnchor || olderWindowAbovePet
        || (petsSeenRightBelowAnchor < managedMainWinNumbers.size());
    return result;
}

void pruneDeadWallpapers(QHash<uint32_t, QString>& map, const QSet<uint32_t>& aliveWallpapers)
{
    if (aliveWallpapers.isEmpty()) {
        return;
    }
    for (auto it = map.begin(); it != map.end();) {
        if (!aliveWallpapers.contains(it.key())) {
            it = map.erase(it);
        } else {
            ++it;
        }
    }
}

NSWindow* nativeWindowFor(const QWidget& widget)
{
    if (!isCocoaPlatform() || !widget.testAttribute(Qt::WA_WState_Created)) {
        return nil;
    }
    const WId handle = const_cast<QWidget&>(widget).internalWinId();
    if (!handle) {
        return nil;
    }
    NSView* view = (__bridge NSView*)reinterpret_cast<void*>(handle);
    return view ? [view window] : nil;
}

void configureTranslucentSurface(NSWindow* nsWin)
{
    if (!nsWin) {
        return;
    }
    // Translucent frameless pet/overlay windows must disable native macOS drop shadow:
    // otherwise WindowServer recomputes the alpha-channel shadow silhouette on every move()
    // and every GIF frame repaint, causing noticeable drag and click stutter on Retina displays.
    if ([nsWin hasShadow]) {
        [nsWin setHasShadow:NO];
    }
    if ([nsWin isOpaque]) {
        [nsWin setOpaque:NO];
    }
    if ([nsWin animationBehavior] != NSWindowAnimationBehaviorNone) {
        [nsWin setAnimationBehavior:NSWindowAnimationBehaviorNone];
    }
}

void configurePetPanelBehavior(NSWindow* nsWin, bool nonActivating)
{
    if (!nsWin || ![nsWin isKindOfClass:[NSPanel class]]) {
        return;
    }
    NSPanel* panel = static_cast<NSPanel*>(nsWin);
    if ([panel hidesOnDeactivate]) {
        [panel setHidesOnDeactivate:NO];
    }
    if (nonActivating) {
        const NSWindowStyleMask mask = [panel styleMask];
        if ((mask & NSWindowStyleMaskNonactivatingPanel) == 0) {
            [panel setStyleMask:(mask | NSWindowStyleMaskNonactivatingPanel)];
        }
        [panel setBecomesKeyOnlyIfNeeded:YES];
    }
}

void setWindowNativeLevel(NSWindow* nsWin, NSWindowLevel targetLevel)
{
    if (!nsWin) {
        return;
    }
    if ([nsWin isKindOfClass:[NSPanel class]]) {
        NSPanel* panel = static_cast<NSPanel*>(nsWin);
        const BOOL shouldFloat = (targetLevel >= NSFloatingWindowLevel);
        if ([panel isFloatingPanel] != shouldFloat) {
            [panel setFloatingPanel:shouldFloat];
        }
        if ([panel hidesOnDeactivate]) {
            [panel setHidesOnDeactivate:NO];
        }
        if (([panel styleMask] & NSWindowStyleMaskNonactivatingPanel) || ![panel canBecomeKeyWindow]) {
            [panel setBecomesKeyOnlyIfNeeded:YES];
        }
    }
    if ([nsWin level] != targetLevel) {
        [nsWin setLevel:targetLevel];
    }
}

void setWindowSpaceCollection(NSWindow* nsWin, bool canJoinAllSpaces, bool moveToActiveSpace)
{
    if (!nsWin) {
        return;
    }
    const NSWindowCollectionBehavior behavior = [nsWin collectionBehavior];
    const NSWindowCollectionBehavior clearMask =
        NSWindowCollectionBehaviorCanJoinAllSpaces
        | NSWindowCollectionBehaviorMoveToActiveSpace
        | NSWindowCollectionBehaviorManaged
        | NSWindowCollectionBehaviorTransient
        | NSWindowCollectionBehaviorStationary
        | NSWindowCollectionBehaviorParticipatesInCycle
        | NSWindowCollectionBehaviorIgnoresCycle
        | NSWindowCollectionBehaviorFullScreenPrimary
        | NSWindowCollectionBehaviorFullScreenAuxiliary
        | NSWindowCollectionBehaviorFullScreenNone
        | NSWindowCollectionBehaviorFullScreenAllowsTiling
        | NSWindowCollectionBehaviorFullScreenDisallowsTiling;

    NSWindowCollectionBehavior desired = behavior & ~clearMask;
    if (canJoinAllSpaces) {
        desired |= (NSWindowCollectionBehaviorCanJoinAllSpaces
                    | NSWindowCollectionBehaviorTransient
                    | NSWindowCollectionBehaviorIgnoresCycle
                    | NSWindowCollectionBehaviorFullScreenAuxiliary
                    | NSWindowCollectionBehaviorFullScreenDisallowsTiling);
    } else {
        desired |= (NSWindowCollectionBehaviorManaged
                    | NSWindowCollectionBehaviorIgnoresCycle
                    | NSWindowCollectionBehaviorFullScreenNone
                    | NSWindowCollectionBehaviorFullScreenDisallowsTiling);
        if (moveToActiveSpace) {
            desired |= NSWindowCollectionBehaviorMoveToActiveSpace;
        }
    }
    if (desired != behavior) {
        [nsWin setCollectionBehavior:desired];
    }
}

QList<QWidget*> childOverlayWindows(QWidget& petWidget)
{
    QList<QWidget*> overlays;
    for (QObject* child : petWidget.children()) {
        auto* w = qobject_cast<QWidget*>(child);
        if (!w || !w->isWindow()) {
            continue;
        }
        const auto type = w->windowType();
        if (type == Qt::Dialog || type == Qt::Sheet || type == Qt::Popup || type == Qt::SplashScreen) {
            continue;
        }
        overlays.append(w);
    }
    return overlays;
}

QList<QDialog*> visibleOwnDialogs()
{
    QList<QDialog*> dialogs;
    for (QWidget* w : QApplication::topLevelWidgets()) {
        if (auto* dlg = qobject_cast<QDialog*>(w); dlg && dlg->isVisible()) {
            dialogs.append(dlg);
        }
    }
    return dialogs;
}
}

bool macWindowJoinsAllSpaces(const QWidget& widget)
{
    NSWindow* nsWin = nativeWindowFor(widget);
    if (!nsWin) {
        return false;
    }
    return ([nsWin collectionBehavior] & NSWindowCollectionBehaviorCanJoinAllSpaces) != 0;
}

bool macWindowIsSpaceManaged(const QWidget& widget)
{
    NSWindow* nsWin = nativeWindowFor(widget);
    if (!nsWin) {
        return false;
    }
    return ([nsWin collectionBehavior] & NSWindowCollectionBehaviorManaged) != 0;
}

bool macWindowMovesToActiveSpace(const QWidget& widget)
{
    NSWindow* nsWin = nativeWindowFor(widget);
    if (!nsWin) {
        return false;
    }
    return ([nsWin collectionBehavior] & NSWindowCollectionBehaviorMoveToActiveSpace) != 0;
}

int macWindowNativeLevel(const QWidget& widget)
{
    NSWindow* nsWin = nativeWindowFor(widget);
    return nsWin ? static_cast<int>([nsWin level]) : 0;
}

bool macWindowHasShadow(const QWidget& widget)
{
    NSWindow* nsWin = nativeWindowFor(widget);
    return nsWin ? ([nsWin hasShadow] == YES) : false;
}

namespace {
int resolveSpaceFromSnapshot(const SpacesPlistLayout& plist, const LiveWindowServerScan& live,
                             QHash<uint32_t, QString>& wallpaperIdToKey,
                             const QString& lastSpaceKey, int lastSpaceIndex, int lastNonZeroDelta,
                             bool allowDefer, bool& outNeedsRetry, bool& outIsFullScreen,
                             uint32_t& outWallpaperId, QString& outSpaceKey)
{
    outNeedsRetry = false;
    outIsFullScreen = false;
    outWallpaperId = live.activeWallpaperId;
    outSpaceKey.clear();

    if (!plist.valid) {
        outIsFullScreen = plist.plistFullScreen;
        outSpaceKey = plist.plistCurrentKey;
        return -1;
    }

    const int count = static_cast<int>(plist.orderedKeys.size());
    pruneDeadWallpapers(wallpaperIdToKey, live.aliveWallpaperIds);
    for (auto it = wallpaperIdToKey.begin(); it != wallpaperIdToKey.end();) {
        if (!plist.keyToIndex.contains(it.value())) {
            it = wallpaperIdToKey.erase(it);
        } else {
            ++it;
        }
    }

    for (auto it = live.wallpaperKeyHint.cbegin(); it != live.wallpaperKeyHint.cend(); ++it) {
        if (plist.keyToIndex.contains(it.value())) {
            wallpaperIdToKey.insert(it.key(), it.value());
        }
    }

    QList<int> aliveUniqueCount(count, 0);
    QList<int> onScreenMatchCount(count, 0);
    for (auto it = plist.windowUniqueSpace.cbegin(); it != plist.windowUniqueSpace.cend(); ++it) {
        const uint32_t wid = it.key();
        if (plist.windowSpaceCount.value(wid, 0) != 1 || !live.aliveNormalWins.contains(wid)) {
            continue;
        }
        const int idx = plist.keyToIndex.value(it.value(), -1);
        if (idx >= 0 && idx < count) {
            aliveUniqueCount[idx] += 1;
            if (live.onScreenNormalWins.contains(wid)) {
                onScreenMatchCount[idx] += 1;
            }
        }
    }

    auto contradicted = [&](int idx) {
        return idx < 0 || idx >= count || (aliveUniqueCount[idx] > 0 && onScreenMatchCount[idx] == 0);
    };

    int resolvedIdx = -1;

    int bestVotes = 0;
    int bestIdx = -1;
    bool tied = false;
    for (int idx = 0; idx < count; ++idx) {
        if (onScreenMatchCount[idx] > bestVotes) {
            bestVotes = onScreenMatchCount[idx];
            bestIdx = idx;
            tied = false;
        } else if (onScreenMatchCount[idx] > 0 && onScreenMatchCount[idx] == bestVotes) {
            tied = true;
        }
    }
    if (!tied && bestVotes > 0 && bestIdx >= 0) {
        resolvedIdx = bestIdx;
    }

    if (resolvedIdx < 0 && live.activeWallpaperId != 0 && wallpaperIdToKey.contains(live.activeWallpaperId)) {
        const QString cachedKey = wallpaperIdToKey.value(live.activeWallpaperId);
        const int cachedIdx = plist.keyToIndex.value(cachedKey, -1);
        if (cachedIdx >= 0 && !contradicted(cachedIdx)) {
            resolvedIdx = cachedIdx;
        } else {
            wallpaperIdToKey.remove(live.activeWallpaperId);
        }
    }

    if (resolvedIdx < 0) {
        QSet<int> takenByOtherWallpaper;
        for (auto it = wallpaperIdToKey.cbegin(); it != wallpaperIdToKey.cend(); ++it) {
            if (it.key() != live.activeWallpaperId) {
                const int takenIdx = plist.keyToIndex.value(it.value(), -1);
                if (takenIdx >= 0) {
                    takenByOtherWallpaper.insert(takenIdx);
                }
            }
        }
        QList<int> candidates;
        for (int idx = 0; idx < count; ++idx) {
            if (!contradicted(idx) && !takenByOtherWallpaper.contains(idx)) {
                candidates.append(idx);
            }
        }
        if (candidates.isEmpty()) {
            for (int idx = 0; idx < count; ++idx) {
                if (!contradicted(idx)) {
                    candidates.append(idx);
                }
            }
        }

        const int refPrevIdx = (!lastSpaceKey.isEmpty() && plist.keyToIndex.contains(lastSpaceKey))
            ? plist.keyToIndex.value(lastSpaceKey)
            : lastSpaceIndex;
        if (candidates.size() == 1) {
            resolvedIdx = candidates.front();
        } else if (plist.plistCurrentIndex >= 0
                   && plist.orderedKeys[plist.plistCurrentIndex] != lastSpaceKey
                   && candidates.contains(plist.plistCurrentIndex)) {
            resolvedIdx = plist.plistCurrentIndex;
        } else {
            const bool canRight = (refPrevIdx >= 0) && candidates.contains(refPrevIdx + 1);
            const bool canLeft = (refPrevIdx >= 0) && candidates.contains(refPrevIdx - 1);
            if (canRight && !canLeft) {
                resolvedIdx = refPrevIdx + 1;
            } else if (canLeft && !canRight) {
                resolvedIdx = refPrevIdx - 1;
            } else if (allowDefer) {
                outNeedsRetry = true;
                return -1;
            } else if (plist.plistCurrentIndex >= 0 && candidates.contains(plist.plistCurrentIndex)) {
                resolvedIdx = plist.plistCurrentIndex;
            } else if (canRight || canLeft) {
                resolvedIdx = (lastNonZeroDelta >= 0)
                    ? (canRight ? refPrevIdx + 1 : refPrevIdx - 1)
                    : (canLeft ? refPrevIdx - 1 : refPrevIdx + 1);
            } else if (!candidates.isEmpty()) {
                resolvedIdx = candidates.front();
            }
        }
    }

    if (resolvedIdx >= 0 && resolvedIdx < count) {
        outSpaceKey = plist.orderedKeys[resolvedIdx];
        if (live.activeWallpaperId != 0) {
            wallpaperIdToKey.insert(live.activeWallpaperId, outSpaceKey);
        }
        outIsFullScreen = plist.orderedFullScreen[resolvedIdx];
        return resolvedIdx;
    }

    outSpaceKey = plist.plistCurrentKey;
    outIsFullScreen = plist.plistFullScreen;
    return -1;
}
} // namespace

MacWindowLayerCoordinator::MacWindowLayerCoordinator(QObject* parent)
    : QObject(parent)
{
    pollTimer_.setTimerType(Qt::CoarseTimer);
    pollTimer_.setInterval(450);
    connect(&pollTimer_, &QTimer::timeout, this, [this] {
        if (zOrderProbesInFlight_ == 0 && !anyPetEngaged()) {
            syncAll(false);
        }
    });

    settleTimer_.setSingleShot(true);
    settleTimer_.setInterval(160);
    connect(&settleTimer_, &QTimer::timeout, this, [this] {
        if (!anyPetDragging()) {
            syncAll(false);
        }
    });

    syncCoalesceTimer_.setSingleShot(true);
    syncCoalesceTimer_.setInterval(0);
    connect(&syncCoalesceTimer_, &QTimer::timeout, this, [this] {
        const bool ignoreFront = pendingIgnoreSelfFrontmost_;
        pendingIgnoreSelfFrontmost_ = false;
        if (!anyPetDragging() || ignoreFront) {
            syncAll(ignoreFront);
        }
    });

    spaceOrderRefreshTimer_.setSingleShot(true);
    spaceOrderRefreshTimer_.setInterval(650);
    connect(&spaceOrderRefreshTimer_, &QTimer::timeout, this, [this] { refreshOrderedSpaceKeys(); });

    if (!isCocoaPlatform()) {
        return;
    }
    if (qApp) {
        qApp->installEventFilter(this);
    }

    dispatch_queue_attr_t attr = dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0);
    dispatch_queue_t q = dispatch_queue_create("com.aurapet.macwindowlayer.probe", attr);
    probeQueue_ = (__bridge_retained void*)q;

    // Seed Space state asynchronously so startup never stalls on cfprefsd / WindowServer IPC
    const QPointer<MacWindowLayerCoordinator> guardedInit(this);
    const pid_t selfPid = getpid();
    dispatch_async(q, ^{
        const SpacesPlistLayout initialPlist = readSpacesPlistLayout();
        const LiveWindowServerScan initialLive = scanLiveWindows(selfPid);
        if (QCoreApplication* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [guardedInit, initialPlist, initialLive] {
                if (!guardedInit || guardedInit->spaceChangeGeneration_ != 0) {
                    return;
                }
                if (initialPlist.valid) {
                    guardedInit->lastOrderedSpaceKeys_ = initialPlist.orderedKeys;
                }
                bool dummyRetry = false;
                bool dummyFullScreen = false;
                uint32_t initialWallpaper = 0;
                QString initialKey;
                const int initialIndex = resolveSpaceFromSnapshot(
                    initialPlist, initialLive, guardedInit->wallpaperIdToKey_,
                    guardedInit->lastSpaceKey_, guardedInit->lastSpaceIndex_, guardedInit->lastNonZeroDelta_,
                    false, dummyRetry, dummyFullScreen, initialWallpaper, initialKey);
                guardedInit->lastWallpaperId_ = initialWallpaper;
                guardedInit->lastSpaceKey_ = initialKey;
                guardedInit->lastSpaceIndex_ = initialIndex;
                guardedInit->lastSpaceWasFullScreen_ = dummyFullScreen && (initialWallpaper == 0);
            }, Qt::QueuedConnection);
        }
    });

    NSNotificationCenter* wsCenter = [[NSWorkspace sharedWorkspace] notificationCenter];
    const QPointer<MacWindowLayerCoordinator> guardedObserver(this);

    id activateToken = [wsCenter addObserverForName:NSWorkspaceDidActivateApplicationNotification
                                             object:nil
                                              queue:[NSOperationQueue mainQueue]
                                         usingBlock:^(NSNotification*) {
                                             if (!guardedObserver || guardedObserver->anyPetDragging()) {
                                                 return;
                                             }
                                             guardedObserver->scheduleSync(false);
                                             guardedObserver->settleTimer_.start();
                                             guardedObserver->spaceOrderRefreshTimer_.start();
                                         }];
    appActivateObserver_ = (__bridge_retained void*)activateToken;

    id spaceToken = [wsCenter addObserverForName:NSWorkspaceActiveSpaceDidChangeNotification
                                          object:nil
                                           queue:[NSOperationQueue mainQueue]
                                      usingBlock:^(NSNotification*) {
                                          if (!guardedObserver) {
                                              return;
                                          }
                                          guardedObserver->handleSpaceChangeNotification(0, ++guardedObserver->spaceChangeGeneration_);
                                      }];
    spaceChangeObserver_ = (__bridge_retained void*)spaceToken;
}

MacWindowLayerCoordinator::~MacWindowLayerCoordinator()
{
    pollTimer_.stop();
    settleTimer_.stop();
    syncCoalesceTimer_.stop();
    spaceOrderRefreshTimer_.stop();
    ++zOrderProbeGen_;
    ++spaceChangeGeneration_;
    if (qApp) {
        qApp->removeEventFilter(this);
    }
    if (appActivateObserver_ || spaceChangeObserver_) {
        NSNotificationCenter* wsCenter = [[NSWorkspace sharedWorkspace] notificationCenter];
        if (appActivateObserver_) {
            id token = (__bridge_transfer id)appActivateObserver_;
            [wsCenter removeObserver:token];
            appActivateObserver_ = nullptr;
        }
        if (spaceChangeObserver_) {
            id token = (__bridge_transfer id)spaceChangeObserver_;
            [wsCenter removeObserver:token];
            spaceChangeObserver_ = nullptr;
        }
    }
    if (probeQueue_) {
        dispatch_queue_t q = (__bridge_transfer dispatch_queue_t)probeQueue_;
        (void)q;
        probeQueue_ = nullptr;
    }
}

void MacWindowLayerCoordinator::registerPet(PetWindow& pet, bool followAllSpaces, PetWindowLayerMode mode)
{
    unregisterPet(pet);
    entries_.append({&pet, followAllSpaces, mode, false, false, false});
    pet.setLayerMode(mode);
    if (NSWindow* petWin = nativeWindowFor(pet)) {
        configureTranslucentSurface(petWin);
        configurePetPanelBehavior(petWin, true);
    }
    // Keep resting collection behavior non-sticky on normal desktops so Space swipes animate naturally
    applySpaceBehavior(pet, false, false);
    updatePollingState();
    syncAll();
}

void MacWindowLayerCoordinator::registerPet(PetWindow& pet, bool followAllSpaces, bool alwaysOnTop)
{
    registerPet(pet, followAllSpaces, alwaysOnTop ? PetWindowLayerMode::AlwaysOnTop : PetWindowLayerMode::Normal);
}

void MacWindowLayerCoordinator::unregisterPet(PetWindow& pet)
{
    entries_.removeIf([&pet](const ManagedPetLayer& item) {
        return !item.pet || item.pet == &pet;
    });
    updatePollingState();
}

void MacWindowLayerCoordinator::updatePetPolicy(PetWindow& pet, bool followAllSpaces, PetWindowLayerMode mode)
{
    for (auto& entry : entries_) {
        if (entry.pet == &pet) {
            const bool disablingFollow = entry.followAllSpaces && !followAllSpaces;
            const bool enablingTop = (entry.layerMode != PetWindowLayerMode::AlwaysOnTop)
                && (mode == PetWindowLayerMode::AlwaysOnTop);
            const bool enteringSecondLayer = (entry.layerMode != PetWindowLayerMode::SecondLayer)
                && (mode == PetWindowLayerMode::SecondLayer);
            entry.followAllSpaces = followAllSpaces;
            entry.layerMode = mode;
            if (!followAllSpaces) {
                entry.stickyFullScreenFallback = false;
            }
            pet.setLayerMode(mode);
            applySpaceBehavior(pet, entry.stickyFullScreenFallback, disablingFollow);
            if (disablingFollow) {
                QPointer<PetWindow> guarded(&pet);
                QTimer::singleShot(80, this, [this, guarded] {
                    if (guarded) {
                        for (const auto& item : std::as_const(entries_)) {
                            if (item.pet == guarded && !item.stickyFullScreenFallback) {
                                applySpaceBehavior(*guarded, false, false);
                            }
                        }
                    }
                });
            }
            if (enablingTop) {
                if (NSWindow* nsWin = nativeWindowFor(pet)) {
                    configureTranslucentSurface(nsWin);
                    configurePetPanelBehavior(nsWin, true);
                    setWindowNativeLevel(nsWin, NSFloatingWindowLevel);
                    [nsWin orderFrontRegardless];
                }
            }
            updatePollingState();
            syncAll(enteringSecondLayer);
            if (enteringSecondLayer) {
                QTimer::singleShot(60, this, [this] { syncAll(true); });
            }
            return;
        }
    }
    registerPet(pet, followAllSpaces, mode);
}

void MacWindowLayerCoordinator::updatePetPolicy(PetWindow& pet, bool followAllSpaces, bool alwaysOnTop)
{
    updatePetPolicy(pet, followAllSpaces, alwaysOnTop ? PetWindowLayerMode::AlwaysOnTop : PetWindowLayerMode::Normal);
}

bool MacWindowLayerCoordinator::isFollowingAllSpaces(const PetWindow& pet) const
{
    for (const auto& entry : entries_) {
        if (entry.pet == &pet) {
            return entry.followAllSpaces;
        }
    }
    return false;
}

void MacWindowLayerCoordinator::movePetToActiveSpace(PetWindow& pet, const QPoint& entryPos, bool targetIsFullScreen)
{
    ManagedPetLayer* targetEntry = nullptr;
    for (auto& entry : entries_) {
        if (entry.pet == &pet) {
            targetEntry = &entry;
            break;
        }
    }
    if (!targetEntry) {
        return;
    }

    pet.setAttribute(Qt::WA_ShowWithoutActivating, true);
    pet.move(entryPos);
    NSWindow* petWin = nativeWindowFor(pet);
    if (!petWin) {
        return;
    }

    if (targetIsFullScreen) {
        targetEntry->stickyFullScreenFallback = true;
        configureTranslucentSurface(petWin);
        setWindowSpaceCollection(petWin, true, false);
        setWindowNativeLevel(petWin, NSFloatingWindowLevel);
        [petWin orderFrontRegardless];
        for (auto* overlay : childOverlayWindows(pet)) {
            if (NSWindow* ovWin = nativeWindowFor(*overlay); ovWin && ovWin != petWin) {
                configureTranslucentSurface(ovWin);
                setWindowSpaceCollection(ovWin, true, false);
                if (overlay->isVisible()) {
                    setWindowNativeLevel(ovWin, NSFloatingWindowLevel);
                    [ovWin orderFrontRegardless];
                }
            }
        }
        return;
    }

    targetEntry->stickyFullScreenFallback = false;
    const NSWindowLevel desiredLevel = (targetEntry->layerMode == PetWindowLayerMode::AlwaysOnTop)
        ? NSFloatingWindowLevel
        : NSNormalWindowLevel;

    // Relocate from outgoing Space directly onto the currently active Space without stealing app focus
    configureTranslucentSurface(petWin);
    configurePetPanelBehavior(petWin, true);
    setWindowSpaceCollection(petWin, false, true);
    [petWin orderOut:nil];
    setWindowNativeLevel(petWin, desiredLevel);
    [petWin orderFrontRegardless];

    for (auto* overlay : childOverlayWindows(pet)) {
        if (NSWindow* ovWin = nativeWindowFor(*overlay); ovWin && ovWin != petWin) {
            configureTranslucentSurface(ovWin);
            setWindowSpaceCollection(ovWin, false, true);
            if (overlay->isVisible()) {
                [ovWin orderOut:nil];
                setWindowNativeLevel(ovWin, desiredLevel);
                [ovWin orderFrontRegardless];
            } else if (![ovWin isOnActiveSpace]) {
                if (QWindow* ovHandle = overlay->windowHandle()) {
                    ovHandle->setTransientParent(nullptr);
                    ovHandle->destroy();
                }
            }
        }
    }

    const bool landedOnActive = [petWin isOnActiveSpace];
    // Immediately clear MoveToActiveSpace so WindowServer anchors this window to the new Space cleanly
    setWindowSpaceCollection(petWin, false, false);

    // If MoveToActiveSpace was ignored while AuraPet is inactive or mid-swipe, recreate platform handle on active Space
    if (!landedOnActive) {
        struct TransientHideGuard {
            PetWindow& target;
            explicit TransientHideGuard(PetWindow& w) : target(w)
            {
                target.setProperty("auraTransientHide", true);
            }
            ~TransientHideGuard()
            {
                target.setProperty("auraTransientHide", false);
            }
        } guard(pet);

        QList<QWidget*> visibleOverlays;
        for (auto* overlay : childOverlayWindows(pet)) {
            if (overlay->isVisible()) {
                visibleOverlays.append(overlay);
                overlay->hide();
            }
            if (QWindow* ovHandle = overlay->windowHandle()) {
                ovHandle->setTransientParent(nullptr);
            }
        }
        pet.hide();
        if (QWindow* handle = pet.windowHandle()) {
            handle->destroy();
        }
        pet.setAttribute(Qt::WA_ShowWithoutActivating, true);
        pet.move(entryPos);
        (void)pet.winId();
        if (NSWindow* freshWin = nativeWindowFor(pet)) {
            configureTranslucentSurface(freshWin);
            configurePetPanelBehavior(freshWin, true);
            setWindowSpaceCollection(freshWin, false, false);
            setWindowNativeLevel(freshWin, desiredLevel);
        }
        pet.show();
        if (NSWindow* freshWin = nativeWindowFor(pet)) {
            configureTranslucentSurface(freshWin);
            configurePetPanelBehavior(freshWin, true);
            setWindowSpaceCollection(freshWin, false, false);
            setWindowNativeLevel(freshWin, desiredLevel);
            [freshWin orderFrontRegardless];
        }
        for (auto* overlay : childOverlayWindows(pet)) {
            if (QWindow* ovHandle = overlay->windowHandle()) {
                ovHandle->setTransientParent(pet.windowHandle());
            }
        }
        for (auto* overlay : visibleOverlays) {
            overlay->show();
            if (NSWindow* ovWin = nativeWindowFor(*overlay)) {
                configureTranslucentSurface(ovWin);
                setWindowSpaceCollection(ovWin, false, true);
                setWindowNativeLevel(ovWin, desiredLevel);
                [ovWin orderFrontRegardless];
            }
        }
    }

    if (targetEntry->layerMode == PetWindowLayerMode::SecondLayer) {
        syncAll(true);
    }
}

void MacWindowLayerCoordinator::triggerSpaceSwitchForTesting(int spaceDelta)
{
    QList<PetWindow*> followers;
    for (const auto& entry : std::as_const(entries_)) {
        if (entry.pet && entry.pet->isVisible() && entry.followAllSpaces) {
            followers.append(entry.pet);
        }
    }
    if (spaceSwitched && !followers.isEmpty()) {
        spaceSwitched(followers, spaceDelta);
    }
    syncAll(false);
}

void MacWindowLayerCoordinator::refreshOrderedSpaceKeys()
{
    if (!isCocoaPlatform() || !probeQueue_) {
        return;
    }
    if (QApplication::activePopupWidget() || anyPetDragging()) {
        spaceOrderRefreshTimer_.start(900);
        return;
    }
    const QPointer<MacWindowLayerCoordinator> guarded(this);
    dispatch_queue_t q = (__bridge dispatch_queue_t)probeQueue_;
    dispatch_async(q, ^{
        const SpacesPlistLayout plist = readSpacesPlistLayout();
        if (!plist.valid) {
            return;
        }
        const QStringList keys = plist.orderedKeys;
        const QHash<QString, int> keyMap = plist.keyToIndex;
        if (QCoreApplication* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [guarded, keys, keyMap] {
                if (!guarded) {
                    return;
                }
                guarded->lastOrderedSpaceKeys_ = keys;
                if (!guarded->lastSpaceKey_.isEmpty() && keyMap.contains(guarded->lastSpaceKey_)) {
                    guarded->lastSpaceIndex_ = keyMap.value(guarded->lastSpaceKey_);
                }
            }, Qt::QueuedConnection);
        }
    });
}

void MacWindowLayerCoordinator::reconcileSpaceMapping(quint64 generation)
{
    if (!isCocoaPlatform() || !probeQueue_ || generation != spaceChangeGeneration_) {
        return;
    }
    const QPointer<MacWindowLayerCoordinator> guarded(this);
    const pid_t selfPid = getpid();
    dispatch_queue_t q = (__bridge dispatch_queue_t)probeQueue_;
    dispatch_async(q, ^{
        const SpacesPlistLayout plist = readSpacesPlistLayout();
        if (!plist.valid) {
            return;
        }
        const LiveWindowServerScan live = scanLiveWindows(selfPid);
        if (QCoreApplication* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [guarded, generation, plist, live] {
                if (!guarded || generation != guarded->spaceChangeGeneration_) {
                    return;
                }
                // Always adopt the latest Dock MRU Space ordering once the swipe has settled,
                // so the NEXT swipe compares against what's on screen
                guarded->lastOrderedSpaceKeys_ = plist.orderedKeys;
                if (plist.plistCurrentIndex < 0 || live.activeWallpaperId == 0) {
                    if (!guarded->lastSpaceKey_.isEmpty() && plist.keyToIndex.contains(guarded->lastSpaceKey_)) {
                        guarded->lastSpaceIndex_ = plist.keyToIndex.value(guarded->lastSpaceKey_);
                    }
                    return;
                }

                bool contradicted = false;
                for (auto it = plist.windowUniqueSpace.cbegin(); it != plist.windowUniqueSpace.cend(); ++it) {
                    const uint32_t wid = it.key();
                    if (plist.windowSpaceCount.value(wid, 0) != 1 || !live.aliveNormalWins.contains(wid)) {
                        continue;
                    }
                    if (plist.keyToIndex.value(it.value(), -1) == plist.plistCurrentIndex
                        && !live.onScreenNormalWins.contains(wid)) {
                        contradicted = true;
                        break;
                    }
                }
                if (!contradicted && live.activeWallpaperId == guarded->lastWallpaperId_) {
                    const QString settledKey = plist.orderedKeys[plist.plistCurrentIndex];
                    guarded->wallpaperIdToKey_.insert(live.activeWallpaperId, settledKey);
                    guarded->lastSpaceIndex_ = plist.plistCurrentIndex;
                    guarded->lastSpaceKey_ = settledKey;
                } else if (!guarded->lastSpaceKey_.isEmpty() && plist.keyToIndex.contains(guarded->lastSpaceKey_)) {
                    guarded->lastSpaceIndex_ = plist.keyToIndex.value(guarded->lastSpaceKey_);
                }
            }, Qt::QueuedConnection);
        }
    });
}

void MacWindowLayerCoordinator::handleSpaceChangeNotification(int retryAttempt, quint64 generation)
{
    if (!isCocoaPlatform() || !probeQueue_) {
        return;
    }
    if (generation != 0 && generation != spaceChangeGeneration_) {
        return;
    }
    const QPointer<MacWindowLayerCoordinator> guarded(this);
    const pid_t selfPid = getpid();
    dispatch_queue_t q = (__bridge dispatch_queue_t)probeQueue_;
    dispatch_async(q, ^{
        const SpacesPlistLayout plist = readSpacesPlistLayout();
        const LiveWindowServerScan live = scanLiveWindows(selfPid);
        QCoreApplication* app = QCoreApplication::instance();
        if (!app) {
            return;
        }
        QMetaObject::invokeMethod(app, [guarded, retryAttempt, generation, plist, live] {
            if (!guarded || (generation != 0 && generation != guarded->spaceChangeGeneration_)) {
                return;
            }
            guarded->entries_.removeIf([](const ManagedPetLayer& item) { return item.pet.isNull(); });

            const QStringList preSwipeOrder = guarded->lastOrderedSpaceKeys_;
            bool needsRetry = false;
            bool isFullScreen = false;
            uint32_t wallpaperId = 0;
            QString spaceKey;
            const int newIdx = resolveSpaceFromSnapshot(
                plist, live, guarded->wallpaperIdToKey_,
                guarded->lastSpaceKey_, guarded->lastSpaceIndex_, guarded->lastNonZeroDelta_,
                retryAttempt < 3, needsRetry, isFullScreen, wallpaperId, spaceKey);
            const bool genuineFullScreen = isFullScreen && (wallpaperId == 0);
            guarded->lastSpaceWasFullScreen_ = genuineFullScreen;

            QList<PetWindow*> followers;
            for (auto& entry : guarded->entries_) {
                if (!entry.pet || !entry.pet->isVisible() || !entry.followAllSpaces) {
                    continue;
                }
                NSWindow* petWin = nativeWindowFor(*entry.pet);
                if (!genuineFullScreen && entry.stickyFullScreenFallback) {
                    entry.stickyFullScreenFallback = false;
                    if (petWin) {
                        setWindowSpaceCollection(petWin, false, false);
                        [petWin orderOut:nil];
                    }
                }
                if (!petWin || ![petWin isOnActiveSpace] || entry.stickyFullScreenFallback
                    || (wallpaperId != 0 && guarded->lastWallpaperId_ != 0 && wallpaperId != guarded->lastWallpaperId_)
                    || (!spaceKey.isEmpty() && !guarded->lastSpaceKey_.isEmpty() && spaceKey != guarded->lastSpaceKey_)) {
                    followers.append(entry.pet);
                }
            }

            if (needsRetry && !followers.isEmpty()) {
                QTimer::singleShot(55, guarded.data(), [guarded, retryAttempt, generation] {
                    if (guarded) {
                        guarded->handleSpaceChangeNotification(retryAttempt + 1, generation);
                    }
                });
                return;
            }

            // Compute swipe direction using the PRE-SWIPE Mission Control order first so macOS MRU Space rearrangement
            // cannot invert the direction when the destination Space is promoted to the front.
            int delta = 0;
            const int prevOldIdx = !guarded->lastSpaceKey_.isEmpty() ? preSwipeOrder.indexOf(guarded->lastSpaceKey_) : -1;
            const int prevNewIdx = !spaceKey.isEmpty() ? preSwipeOrder.indexOf(spaceKey) : -1;
            if (prevOldIdx >= 0 && prevNewIdx >= 0 && prevNewIdx != prevOldIdx) {
                delta = prevNewIdx - prevOldIdx;
            } else {
                const int curOldIdx = (!guarded->lastSpaceKey_.isEmpty() && plist.valid)
                    ? plist.keyToIndex.value(guarded->lastSpaceKey_, -1)
                    : guarded->lastSpaceIndex_;
                if (curOldIdx >= 0 && newIdx >= 0 && newIdx != curOldIdx) {
                    delta = newIdx - curOldIdx;
                } else if (!followers.isEmpty()) {
                    delta = (guarded->lastNonZeroDelta_ != 0) ? guarded->lastNonZeroDelta_ : 1;
                }
            }

            if (plist.valid) {
                guarded->lastOrderedSpaceKeys_ = plist.orderedKeys;
            }
            if (wallpaperId != 0) {
                guarded->lastWallpaperId_ = wallpaperId;
            }
            if (!spaceKey.isEmpty()) {
                guarded->lastSpaceKey_ = spaceKey;
            }
            if (!guarded->lastSpaceKey_.isEmpty() && plist.valid && plist.keyToIndex.contains(guarded->lastSpaceKey_)) {
                guarded->lastSpaceIndex_ = plist.keyToIndex.value(guarded->lastSpaceKey_);
            } else if (newIdx >= 0) {
                guarded->lastSpaceIndex_ = newIdx;
            }
            if (delta != 0) {
                guarded->lastNonZeroDelta_ = (delta > 0) ? 1 : -1;
            }

            for (auto& entry : guarded->entries_) {
                if (entry.pet && entry.followAllSpaces && !genuineFullScreen) {
                    entry.stickyFullScreenFallback = false;
                }
            }

            if (guarded->spaceSwitched && !followers.isEmpty()) {
                guarded->spaceSwitched(followers, delta);
            }
            guarded->scheduleSync(false);
            guarded->settleTimer_.start();

            QTimer::singleShot(1200, guarded.data(), [guarded, generation] {
                if (guarded) {
                    guarded->reconcileSpaceMapping(generation);
                }
            });
        }, Qt::QueuedConnection);
    });
}

void MacWindowLayerCoordinator::setPetInteracting(PetWindow& pet, bool interacting)
{
    for (auto& entry : entries_) {
        if (entry.pet == &pet) {
            if (entry.activelyInteracting != interacting) {
                entry.activelyInteracting = interacting;
                if (interacting) {
                    ++zOrderProbeGen_;
                    raisePetTemporarily(pet);
                } else if (!entry.activelyDragging && entry.layerMode == PetWindowLayerMode::SecondLayer) {
                    settleTimer_.start();
                }
            }
            return;
        }
    }
}

void MacWindowLayerCoordinator::setPetDragging(PetWindow& pet, bool dragging)
{
    for (auto& entry : entries_) {
        if (entry.pet == &pet) {
            if (entry.activelyDragging != dragging) {
                entry.activelyDragging = dragging;
                if (dragging) {
                    // Immediately cancel any pending or in-flight WindowServer z-order probe
                    // so dragging stays 100% dedicated to pointer tracking and frame blitting.
                    ++zOrderProbeGen_;
                    settleTimer_.stop();
                    syncCoalesceTimer_.stop();
                } else if (entry.layerMode == PetWindowLayerMode::SecondLayer) {
                    settleTimer_.start();
                }
            }
            return;
        }
    }
}

bool MacWindowLayerCoordinator::anyPetDragging() const
{
    for (const auto& entry : entries_) {
        if (entry.pet && (entry.activelyDragging || entry.pet->isDragging())) {
            return true;
        }
    }
    return false;
}

bool MacWindowLayerCoordinator::anyPetEngaged() const
{
    for (const auto& entry : entries_) {
        if (entry.pet && (entry.activelyDragging || entry.activelyInteracting || entry.pet->isDragging())) {
            return true;
        }
    }
    return false;
}

void MacWindowLayerCoordinator::raisePetTemporarily(PetWindow& pet)
{
    if (NSWindow* nsWin = nativeWindowFor(pet)) {
        [nsWin orderFrontRegardless];
        for (auto* overlay : childOverlayWindows(pet)) {
            if (overlay->isVisible()) {
                if (NSWindow* ovWin = nativeWindowFor(*overlay); ovWin && ovWin != nsWin) {
                    if (![[nsWin childWindows] containsObject:ovWin]) {
                        [ovWin orderWindow:NSWindowAbove relativeTo:[nsWin windowNumber]];
                    }
                }
            }
        }
    }
}

void MacWindowLayerCoordinator::syncNow()
{
    syncAll(false);
}

void MacWindowLayerCoordinator::scheduleSync(bool ignoreSelfFrontmost)
{
    pendingIgnoreSelfFrontmost_ = pendingIgnoreSelfFrontmost_ || ignoreSelfFrontmost;
    if (!syncCoalesceTimer_.isActive()) {
        syncCoalesceTimer_.start();
    }
}

void MacWindowLayerCoordinator::applySingleWindowSurfaceAndLevel(QWidget& widget, const ManagedPetLayer& entry)
{
    NSWindow* nsWin = nativeWindowFor(widget);
    if (!nsWin) {
        return;
    }
    configureTranslucentSurface(nsWin);
    const bool isPet = (&widget == entry.pet.data());
    const bool nonActivating = isPet || widget.objectName() != QStringLiteral("petChatInputPanel");
    configurePetPanelBehavior(nsWin, nonActivating);
    if (isPet) {
        setWindowSpaceCollection(nsWin, entry.stickyFullScreenFallback, false);
    } else {
        setWindowSpaceCollection(nsWin, entry.stickyFullScreenFallback, !entry.stickyFullScreenFallback);
    }
    if (!isPet && widget.objectName() == QStringLiteral("petTetherVisual")) {
        return;
    }
    const bool floatNow = (entry.layerMode == PetWindowLayerMode::AlwaysOnTop) || entry.stickyFullScreenFallback;
    setWindowNativeLevel(nsWin, floatNow ? NSFloatingWindowLevel : NSNormalWindowLevel);
}

bool MacWindowLayerCoordinator::eventFilter(QObject* watched, QEvent* event)
{
    const auto type = event->type();
    // Fast O(1) rejection for 99.9% of Qt events (MouseMove, Paint, Timer, UpdateRequest, HoverMove...)
    // before touching any RTTI / qobject_cast.
    switch (type) {
    case QEvent::Show:
    case QEvent::ShowToParent:
    case QEvent::WinIdChange:
    case QEvent::Hide:
    case QEvent::Close:
    case QEvent::WindowActivate:
    case QEvent::WindowDeactivate:
    case QEvent::MouseButtonPress:
        break;
    default:
        return QObject::eventFilter(watched, event);
    }

    if (type == QEvent::MouseButtonPress) {
        if (auto* pet = dynamic_cast<PetWindow*>(watched)) {
            raisePetTemporarily(*pet);
        } else if (auto* w = qobject_cast<QWidget*>(watched)) {
            if (auto* dlg = qobject_cast<QDialog*>(w->window()); dlg && dlg->isVisible()) {
                // Ensure clicking even an already-key AuraPet dialog cleanly covers Normal/SecondLayer pets
                // while AlwaysOnTop pets at NSFloatingWindowLevel remain above it.
                if (NSWindow* dlgWin = nativeWindowFor(*dlg)) {
                    [dlgWin orderFront:nil];
                }
            }
        }
        return QObject::eventFilter(watched, event);
    }

    if (auto* dlg = qobject_cast<QDialog*>(watched)) {
        if (type == QEvent::Show && dlg->isWindow()) {
            QPointer<QDialog> guardedDlg(dlg);
            QPointer<MacWindowLayerCoordinator> guardedSelf(this);
            QTimer::singleShot(0, dlg, [guardedDlg, guardedSelf] {
                if (guardedDlg && guardedDlg->isVisible()) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
                    [NSApp activateIgnoringOtherApps:YES];
                    [[NSRunningApplication currentApplication]
                        activateWithOptions:NSApplicationActivateIgnoringOtherApps];
#pragma clang diagnostic pop
                    if (@available(macOS 14.0, *)) {
                        [NSApp activate];
                    }
                    if (NSWindow* dlgWin = nativeWindowFor(*guardedDlg)) {
                        [dlgWin orderFrontRegardless];
                        [dlgWin makeKeyAndOrderFront:nil];
                    }
                    guardedDlg->raise();
                    guardedDlg->activateWindow();
                }
                if (guardedSelf) {
                    guardedSelf->syncAll(false);
                }
            });
            scheduleSync(false);
        } else if (type == QEvent::Hide || type == QEvent::Close
                   || type == QEvent::WindowActivate || type == QEvent::WindowDeactivate) {
            scheduleSync(false);
        }
        return QObject::eventFilter(watched, event);
    }

    if (type == QEvent::Show || type == QEvent::ShowToParent || type == QEvent::WinIdChange) {
        if (auto* w = qobject_cast<QWidget*>(watched); w && w->isWindow()) {
            const auto wt = w->windowType();
            if (wt == Qt::Dialog || wt == Qt::Sheet || wt == Qt::Popup || wt == Qt::SplashScreen) {
                return QObject::eventFilter(watched, event);
            }
            PetWindow* ownerPet = dynamic_cast<PetWindow*>(w);
            if (!ownerPet) {
                ownerPet = dynamic_cast<PetWindow*>(w->parentWidget());
            }
            if (ownerPet) {
                for (const auto& entry : std::as_const(entries_)) {
                    if (entry.pet == ownerPet) {
                        applySingleWindowSurfaceAndLevel(*w, entry);
                        break;
                    }
                }
                if (!QApplication::activePopupWidget() && !anyPetDragging()) {
                    scheduleSync(false);
                }
            }
        }
    }
    return QObject::eventFilter(watched, event);
}

void MacWindowLayerCoordinator::applySpaceBehavior(QWidget& petWidget, bool canJoinAllSpaces, bool moveToActiveSpace)
{
    if (NSWindow* nsWin = nativeWindowFor(petWidget)) {
        configureTranslucentSurface(nsWin);
        configurePetPanelBehavior(nsWin, true);
        setWindowSpaceCollection(nsWin, canJoinAllSpaces, moveToActiveSpace);
    }
    for (auto* overlay : childOverlayWindows(petWidget)) {
        if (NSWindow* ovWin = nativeWindowFor(*overlay)) {
            configureTranslucentSurface(ovWin);
            configurePetPanelBehavior(ovWin, overlay->objectName() != QStringLiteral("petChatInputPanel"));
            setWindowSpaceCollection(ovWin, canJoinAllSpaces, !canJoinAllSpaces);
        }
    }
}

void MacWindowLayerCoordinator::updatePollingState()
{
    // Only poll WindowServer z-order when at least one pet uses SecondLayer mode.
    // Normal and AlwaysOnTop pets require zero polling!
    bool needsSecondLayerWatch = false;
    for (const auto& entry : std::as_const(entries_)) {
        if (entry.pet && entry.layerMode == PetWindowLayerMode::SecondLayer) {
            needsSecondLayerWatch = true;
            break;
        }
    }
    if (needsSecondLayerWatch && !pollTimer_.isActive()) {
        pollTimer_.start();
    } else if (!needsSecondLayerWatch && pollTimer_.isActive()) {
        pollTimer_.stop();
    }
}

void MacWindowLayerCoordinator::syncAll(bool ignoreSelfFrontmost)
{
    entries_.removeIf([](const ManagedPetLayer& item) { return item.pet.isNull(); });
    if (entries_.isEmpty()) {
        pollTimer_.stop();
        return;
    }

    // Check if an AuraPet dialog is currently the active frontmost window (used ONLY to anchor SecondLayer pets beneath it;
    // AlwaysOnTop pets NEVER yield to own dialogs!).
    const QList<QDialog*> ownDialogs = visibleOwnDialogs();
    const bool appIsFrontmost = [[NSRunningApplication currentApplication] isActive];
    auto* activeDialog = qobject_cast<QDialog*>(QApplication::activeWindow());
    NSInteger ownDialogAnchorWin = 0;
    if (appIsFrontmost && !ownDialogs.isEmpty()) {
        if (activeDialog && activeDialog->isVisible()) {
            if (NSWindow* dlgWin = nativeWindowFor(*activeDialog); dlgWin && [dlgWin windowNumber] > 0) {
                ownDialogAnchorWin = [dlgWin windowNumber];
            }
        } else {
            for (QDialog* dlg : ownDialogs) {
                if (NSWindow* dlgWin = nativeWindowFor(*dlg); dlgWin && [dlgWin windowNumber] > 0) {
                    ownDialogAnchorWin = [dlgWin windowNumber];
                }
            }
        }
    }

    QList<ManagedPetLayer> secondLayerPets;
    for (const auto& entry : std::as_const(entries_)) {
        if (!entry.pet) {
            continue;
        }
        applySpaceBehavior(*entry.pet, entry.stickyFullScreenFallback, false);
        if (!entry.pet->isVisible()) {
            continue;
        }
        NSWindow* petWin = nativeWindowFor(*entry.pet);
        if (!petWin) {
            continue;
        }
        const bool petEngaged = entry.activelyInteracting || entry.activelyDragging || entry.pet->isDragging();
        const bool floatNow = (entry.layerMode == PetWindowLayerMode::AlwaysOnTop) || entry.stickyFullScreenFallback;
        if (floatNow) {
            setWindowNativeLevel(petWin, NSFloatingWindowLevel);
            for (auto* overlay : childOverlayWindows(*entry.pet)) {
                if (overlay->isVisible()) {
                    if (NSWindow* ovWin = nativeWindowFor(*overlay)) {
                        configureTranslucentSurface(ovWin);
                        configurePetPanelBehavior(ovWin, overlay->objectName() != QStringLiteral("petChatInputPanel"));
                        setWindowNativeLevel(ovWin, NSFloatingWindowLevel);
                    }
                }
            }
        } else {
            setWindowNativeLevel(petWin, NSNormalWindowLevel);
            for (auto* overlay : childOverlayWindows(*entry.pet)) {
                if (!overlay->isVisible() || overlay->objectName() == QStringLiteral("petTetherVisual")) {
                    continue;
                }
                if (NSWindow* ovWin = nativeWindowFor(*overlay)) {
                    configureTranslucentSurface(ovWin);
                    configurePetPanelBehavior(ovWin, overlay->objectName() != QStringLiteral("petChatInputPanel"));
                    setWindowNativeLevel(ovWin, NSNormalWindowLevel);
                }
            }
            if (entry.layerMode == PetWindowLayerMode::SecondLayer && !petEngaged && [petWin isOnActiveSpace]) {
                if (ownDialogAnchorWin > 0) {
                    [petWin orderWindow:NSWindowBelow relativeTo:ownDialogAnchorWin];
                    for (auto* overlay : childOverlayWindows(*entry.pet)) {
                        if (!overlay->isVisible() || overlay->objectName() == QStringLiteral("petTetherVisual")) {
                            continue;
                        }
                        if (NSWindow* ovWin = nativeWindowFor(*overlay); ovWin && ovWin != petWin) {
                            [ovWin orderWindow:NSWindowBelow relativeTo:ownDialogAnchorWin];
                        }
                    }
                } else {
                    secondLayerPets.append(entry);
                }
            }
        }
    }

    if (ownDialogAnchorWin > 0 || secondLayerPets.isEmpty() || !probeQueue_) {
        return;
    }

    // While AuraPet itself is frontmost or user is dragging/chatting/opening menus, keep interacted pets unobstructed
    NSRunningApplication* frontApp = [[NSWorkspace sharedWorkspace] frontmostApplication];
    const pid_t frontPid = frontApp ? [frontApp processIdentifier] : 0;
    const pid_t selfPid = getpid();
    if (!ignoreSelfFrontmost
        && (frontPid == selfPid || QApplication::activeModalWidget() || QApplication::activePopupWidget())) {
        return;
    }
    if (anyPetEngaged()) {
        return;
    }
    if (zOrderProbesInFlight_ > 0 && !ignoreSelfFrontmost) {
        return;
    }

    QSet<NSInteger> managedMainWinNumbers;
    QSet<NSInteger> managedAllWinNumbers;
    for (const auto& entry : std::as_const(secondLayerPets)) {
        if (NSWindow* petWin = nativeWindowFor(*entry.pet)) {
            const NSInteger num = [petWin windowNumber];
            if (num > 0) {
                managedMainWinNumbers.insert(num);
                managedAllWinNumbers.insert(num);
            }
        }
        for (auto* overlay : childOverlayWindows(*entry.pet)) {
            if (overlay->isVisible()) {
                if (NSWindow* ovWin = nativeWindowFor(*overlay); ovWin && [ovWin windowNumber] > 0) {
                    managedAllWinNumbers.insert([ovWin windowNumber]);
                }
            }
        }
    }
    if (managedMainWinNumbers.isEmpty()) {
        return;
    }

    // Offload CGWindowListCopyWindowInfo WindowServer IPC onto background serial queue
    // so the GUI main thread never blocks waiting on WindowServer.
    ++zOrderProbesInFlight_;
    const quint64 gen = ++zOrderProbeGen_;
    const QPointer<MacWindowLayerCoordinator> guarded(this);
    dispatch_queue_t q = (__bridge dispatch_queue_t)probeQueue_;
    dispatch_async(q, ^{
        const ZOrderProbeResult decision = probeSecondLayerOrder(
            frontPid, selfPid, managedMainWinNumbers, managedAllWinNumbers);
        QCoreApplication* app = QCoreApplication::instance();
        if (!app) {
            return;
        }
        QMetaObject::invokeMethod(app, [guarded, gen, ignoreSelfFrontmost, decision] {
            if (!guarded) {
                return;
            }
            if (guarded->zOrderProbesInFlight_ > 0) {
                --guarded->zOrderProbesInFlight_;
            }
            if (gen != guarded->zOrderProbeGen_ || !decision.needsReorder || decision.anchorWin == 0) {
                return;
            }
            if (guarded->anyPetEngaged()) {
                return;
            }
            if (!ignoreSelfFrontmost) {
                NSRunningApplication* currentFront = [[NSWorkspace sharedWorkspace] frontmostApplication];
                if ((currentFront && [currentFront processIdentifier] == getpid())
                    || QApplication::activeModalWidget() || QApplication::activePopupWidget()) {
                    return;
                }
            }

            // Place all second-layer pets immediately below anchorWin (above all older windows) without stealing focus
            for (qsizetype i = guarded->entries_.size() - 1; i >= 0; --i) {
                const auto& entry = guarded->entries_[i];
                if (!entry.pet || !entry.pet->isVisible()
                    || entry.layerMode != PetWindowLayerMode::SecondLayer || entry.stickyFullScreenFallback) {
                    continue;
                }
                if (entry.activelyInteracting || entry.activelyDragging || entry.pet->isDragging()) {
                    continue;
                }
                NSWindow* petWin = nativeWindowFor(*entry.pet);
                if (!petWin || ![petWin isOnActiveSpace]) {
                    continue;
                }
                [petWin orderWindow:NSWindowBelow relativeTo:decision.anchorWin];
                for (auto* overlay : childOverlayWindows(*entry.pet)) {
                    if (!overlay->isVisible() || overlay->objectName() == QStringLiteral("petTetherVisual")) {
                        continue;
                    }
                    NSWindow* ovWin = nativeWindowFor(*overlay);
                    if (ovWin && ovWin != petWin && ![[petWin childWindows] containsObject:ovWin]) {
                        [ovWin orderWindow:NSWindowBelow relativeTo:decision.anchorWin];
                        [petWin orderWindow:NSWindowBelow relativeTo:[ovWin windowNumber]];
                    }
                }
            }
        }, Qt::QueuedConnection);
    });
}
