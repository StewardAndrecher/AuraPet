#include "mac_companion_services.h"

#include <QGuiApplication>
#include <QPointer>
#include <QTimer>
#include <QWidget>

#import <AppKit/AppKit.h>
#import <ServiceManagement/ServiceManagement.h>
#import <UserNotifications/UserNotifications.h>

namespace {
void activateApplicationForWindow()
{
    if ([NSApp isActive]) {
        return;
    }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    [NSApp activateIgnoringOtherApps:YES];
    [[NSRunningApplication currentApplication]
        activateWithOptions:NSApplicationActivateIgnoringOtherApps];
#pragma clang diagnostic pop
    if (@available(macOS 14.0, *)) {
        [NSApp activate];
    }
}

NSWindow* nativeWindowForWidget(QWidget& widget)
{
    if (!widget.testAttribute(Qt::WA_WState_Created)) {
        return nil;
    }
    const WId handle = widget.internalWinId();
    if (!handle) {
        return nil;
    }
    NSView* view = (__bridge NSView*)reinterpret_cast<void*>(handle);
    return view ? [view window] : nil;
}
} // namespace

LoginItemState loginItemState()
{
    switch (SMAppService.mainAppService.status) {
    case SMAppServiceStatusEnabled: return LoginItemState::Enabled;
    case SMAppServiceStatusRequiresApproval: return LoginItemState::NeedsApproval;
    case SMAppServiceStatusNotRegistered: return LoginItemState::Off;
    default: return LoginItemState::Unavailable;
    }
}

bool setLoginItem(bool enabled, QString& error)
{
    NSError* failure = nil;
    auto* app = SMAppService.mainAppService;
    const bool ok = enabled ? [app registerAndReturnError:&failure] : [app unregisterAndReturnError:&failure];
    if (!ok && !(enabled && loginItemState() == LoginItemState::NeedsApproval)) {
        error = failure ? QString::fromNSString(failure.localizedDescription) : QStringLiteral("登录项暂不可用。");
        return false;
    }
    return true;
}

void openLoginItemSettings()
{
    [SMAppService openSystemSettingsLoginItems];
}

void requestReminderPermission()
{
    [UNUserNotificationCenter.currentNotificationCenter requestAuthorizationWithOptions:UNAuthorizationOptionAlert
        completionHandler:^(BOOL, NSError*) {}];
}

void sendCompanionReminder(const QString& text)
{
    auto* content = [[UNMutableNotificationContent alloc] init];
    content.title = @"AuraPet";
    content.body = text.toNSString();
    const auto request = [UNNotificationRequest requestWithIdentifier:NSUUID.UUID.UUIDString content:content trigger:nil];
    [UNUserNotificationCenter.currentNotificationCenter addNotificationRequest:request withCompletionHandler:nil];
#if !__has_feature(objc_arc)
    [content release];
#endif
}

void activateAppForPopup(QWidget& owner)
{
    if (QGuiApplication::platformName() != QLatin1String("cocoa")) {
        return;
    }
    activateApplicationForWindow();
    owner.activateWindow();
}

void preparePopupWindow(QWidget& popup, bool makeKey)
{
    if (QGuiApplication::platformName() != QLatin1String("cocoa")) {
        return;
    }
    NSWindow* win = nativeWindowForWidget(popup);
    if (!win) {
        return;
    }
    // Keep popup menus as non-activating panels on macOS so:
    // 1) Opening the menu while AuraPet is inactive does not trigger an async
    //    NSWorkspaceDidActivateApplicationNotification that causes Qt's Cocoa
    //    popup monitor to immediately dismiss the menu.
    // 2) The very first left-click on a menu item or embedded widget button is
    //    delivered directly instead of being swallowed by AppKit app activation.
    if ([win isKindOfClass:[NSPanel class]]) {
        NSPanel* panel = static_cast<NSPanel*>(win);
        if ([panel hidesOnDeactivate]) {
            [panel setHidesOnDeactivate:NO];
        }
        const NSWindowStyleMask mask = [panel styleMask];
        if ((mask & NSWindowStyleMaskNonactivatingPanel) == 0) {
            [panel setStyleMask:(mask | NSWindowStyleMaskNonactivatingPanel)];
        }
        [panel setBecomesKeyOnlyIfNeeded:YES];
    }
    [win setAcceptsMouseMovedEvents:YES];
    if ([win level] < NSPopUpMenuWindowLevel) {
        [win setLevel:NSPopUpMenuWindowLevel];
    }
    if (makeKey) {
        [win orderFrontRegardless];
        if ([NSApp isActive]) {
            [win makeKeyAndOrderFront:nil];
            popup.activateWindow();
        }
        popup.raise();
    }
}

void presentDialogWindow(QWidget& dialog)
{
    if (dialog.isMinimized()) {
        dialog.showNormal();
    } else if (!dialog.isVisible()) {
        dialog.show();
    }
    if (QGuiApplication::platformName() != QLatin1String("cocoa")) {
        dialog.raise();
        dialog.activateWindow();
        return;
    }

    auto bringFront = [guard = QPointer<QWidget>(&dialog)] {
        if (!guard || !guard->isVisible()) {
            return;
        }
        activateApplicationForWindow();
        if (NSWindow* win = nativeWindowForWidget(*guard)) {
            [win deminiaturize:nil];
            [win orderFrontRegardless];
            [win makeKeyAndOrderFront:nil];
        }
        guard->raise();
        guard->activateWindow();
    };

    bringFront();
    // Re-assert once after macOS cooperative activation and menu teardown settle.
    QTimer::singleShot(0, &dialog, bringFront);
    QTimer::singleShot(60, &dialog, [guard = QPointer<QWidget>(&dialog), bringFront] {
        if (guard && guard->isVisible() && (!guard->isActiveWindow() || ![NSApp isActive])) {
            bringFront();
        }
    });
}

ForegroundContext queryForegroundContext()
{
    ForegroundContext ctx;
    if (QGuiApplication::platformName() != QLatin1String("cocoa")) {
        return ctx;
    }
    ctx.selfAppActive = ([NSApp isActive] == YES);
    return ctx;
}
