#include "win_window_layer.h"
#include "pet_window.h"

#include <QApplication>
#include <QDialog>
#include <QEvent>
#include <QGuiApplication>
#include <QWidget>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dwmapi.h>
#endif

#include <utility>

namespace {
#ifdef Q_OS_WIN
WinWindowLayerCoordinator* gActiveWinCoordinator = nullptr;

bool isWindowsPlatform()
{
    return QGuiApplication::platformName() == QLatin1String("windows");
}

HWND nativeHwndFor(const QWidget& widget)
{
    if (!isWindowsPlatform() || !widget.testAttribute(Qt::WA_WState_Created)) {
        return nullptr;
    }
    const WId handle = const_cast<QWidget&>(widget).internalWinId();
    return handle ? reinterpret_cast<HWND>(handle) : nullptr;
}

void disableDwmTransitions(HWND hwnd)
{
    if (!hwnd) {
        return;
    }
    const BOOL disable = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disable, sizeof(disable));
}

bool isIgnoredShellWindow(HWND hwnd)
{
    if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return true;
    }
    wchar_t cls[64] = {};
    const int len = GetClassNameW(hwnd, cls, 64);
    if (len <= 0) {
        return true;
    }
    const QString name = QString::fromWCharArray(cls, len);
    return name == QLatin1String("Progman")
        || name == QLatin1String("WorkerW")
        || name == QLatin1String("Shell_TrayWnd")
        || name == QLatin1String("Shell_SecondaryTrayWnd")
        || name == QLatin1String("NotifyIconOverflowWindow");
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

void bringOwnDialogToForeground(QDialog& dlg)
{
    if (!isWindowsPlatform() || !dlg.isVisible()) {
        return;
    }
    HWND hwnd = nativeHwndFor(dlg);
    if (!hwnd || !IsWindow(hwnd)) {
        return;
    }
    if (IsIconic(hwnd)) {
        ShowWindow(hwnd, SW_RESTORE);
    }
    // Brief topmost pulse lifts newly opened AuraPet dialogs cleanly above active external windows
    // and above normal/second-layer pets, while returning the dialog to normal z-order so
    // AlwaysOnTop pets remain strictly on top.
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd);
    dlg.raise();
    dlg.activateWindow();
}

void CALLBACK onWinForegroundChanged(HWINEVENTHOOK, DWORD event, HWND, LONG, LONG, DWORD, DWORD)
{
    if (event != EVENT_SYSTEM_FOREGROUND || !gActiveWinCoordinator) {
        return;
    }
    QMetaObject::invokeMethod(gActiveWinCoordinator, [coord = QPointer<WinWindowLayerCoordinator>(gActiveWinCoordinator)] {
        if (coord) {
            coord->syncNow();
        }
    }, Qt::QueuedConnection);
}
#endif
} // namespace

bool winWindowIsTopmost(const QWidget& widget)
{
#ifdef Q_OS_WIN
    if (HWND hwnd = nativeHwndFor(widget)) {
        return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    }
#else
    Q_UNUSED(widget);
#endif
    return false;
}

bool winWindowHasToolStyle(const QWidget& widget)
{
#ifdef Q_OS_WIN
    if (HWND hwnd = nativeHwndFor(widget)) {
        return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0;
    }
#else
    Q_UNUSED(widget);
#endif
    return false;
}

WinWindowLayerCoordinator::WinWindowLayerCoordinator(QObject* parent)
    : QObject(parent)
{
    settleTimer_.setSingleShot(true);
    settleTimer_.setInterval(120);
    connect(&settleTimer_, &QTimer::timeout, this, [this] {
        if (!anyPetDragging()) {
            syncAll(false);
        }
    });

    syncCoalesceTimer_.setSingleShot(true);
    syncCoalesceTimer_.setInterval(0);
    connect(&syncCoalesceTimer_, &QTimer::timeout, this, [this] {
        const bool ignoreFront = pendingIgnoreSelfForeground_;
        pendingIgnoreSelfForeground_ = false;
        if (!anyPetDragging() || ignoreFront) {
            syncAll(ignoreFront);
        }
    });

#ifdef Q_OS_WIN
    if (isWindowsPlatform()) {
        gActiveWinCoordinator = this;
        if (qApp) {
            qApp->installEventFilter(this);
        }
    }
#endif
}

WinWindowLayerCoordinator::~WinWindowLayerCoordinator()
{
    settleTimer_.stop();
    syncCoalesceTimer_.stop();
#ifdef Q_OS_WIN
    if (qApp) {
        qApp->removeEventFilter(this);
    }
    if (foregroundHook_) {
        UnhookWinEvent(reinterpret_cast<HWINEVENTHOOK>(foregroundHook_));
        foregroundHook_ = nullptr;
    }
    if (gActiveWinCoordinator == this) {
        gActiveWinCoordinator = nullptr;
    }
#endif
}

void WinWindowLayerCoordinator::applySurfaceStyle(QWidget& widget, bool isPetWindow)
{
#ifdef Q_OS_WIN
    HWND hwnd = nativeHwndFor(widget);
    if (!hwnd) {
        return;
    }
    disableDwmTransitions(hwnd);
    if (isPetWindow) {
        LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        const LONG_PTR desired = (exStyle | WS_EX_TOOLWINDOW) & ~WS_EX_APPWINDOW;
        if (desired != exStyle) {
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, desired);
            SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        }
    }
#else
    Q_UNUSED(widget);
    Q_UNUSED(isPetWindow);
#endif
}

void WinWindowLayerCoordinator::applyOverlayTopmost(QWidget& overlay, bool topmost)
{
#ifdef Q_OS_WIN
    if (overlay.objectName() == QStringLiteral("petTetherVisual")) {
        return;
    }
    HWND ovHwnd = nativeHwndFor(overlay);
    if (!ovHwnd) {
        return;
    }
    const bool isCurrentlyTopmost = (GetWindowLongPtrW(ovHwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    if (topmost != isCurrentlyTopmost) {
        SetWindowPos(ovHwnd, topmost ? HWND_TOPMOST : HWND_NOTOPMOST,
                     0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
#else
    Q_UNUSED(overlay);
    Q_UNUSED(topmost);
#endif
}

void WinWindowLayerCoordinator::registerPet(PetWindow& pet, PetWindowLayerMode mode)
{
    unregisterPet(pet);
    entries_.append({&pet, mode, false, false});
    pet.setLayerMode(mode);
    applySurfaceStyle(pet, true);
#ifdef Q_OS_WIN
    const bool topmost = (mode == PetWindowLayerMode::AlwaysOnTop);
    for (auto* overlay : childOverlayWindows(pet)) {
        applySurfaceStyle(*overlay, false);
        applyOverlayTopmost(*overlay, topmost);
    }
#endif
    updateHookState();
    syncAll(false);
}

void WinWindowLayerCoordinator::registerPet(PetWindow& pet, bool alwaysOnTop)
{
    registerPet(pet, alwaysOnTop ? PetWindowLayerMode::AlwaysOnTop : PetWindowLayerMode::Normal);
}

void WinWindowLayerCoordinator::unregisterPet(PetWindow& pet)
{
    entries_.removeIf([&pet](const ManagedWinPetLayer& item) {
        return !item.pet || item.pet == &pet;
    });
    updateHookState();
}

void WinWindowLayerCoordinator::updatePetPolicy(PetWindow& pet, PetWindowLayerMode mode)
{
    for (auto& entry : entries_) {
        if (entry.pet == &pet) {
            const bool enteringSecondLayer = (entry.layerMode != PetWindowLayerMode::SecondLayer)
                && (mode == PetWindowLayerMode::SecondLayer);
            entry.layerMode = mode;
            pet.setLayerMode(mode);
            applySurfaceStyle(pet, true);
#ifdef Q_OS_WIN
            const bool topmost = (mode == PetWindowLayerMode::AlwaysOnTop);
            for (auto* overlay : childOverlayWindows(pet)) {
                applyOverlayTopmost(*overlay, topmost);
            }
#endif
            updateHookState();
            syncAll(enteringSecondLayer);
            return;
        }
    }
    registerPet(pet, mode);
}

void WinWindowLayerCoordinator::updatePetPolicy(PetWindow& pet, bool alwaysOnTop)
{
    updatePetPolicy(pet, alwaysOnTop ? PetWindowLayerMode::AlwaysOnTop : PetWindowLayerMode::Normal);
}

void WinWindowLayerCoordinator::setPetInteracting(PetWindow& pet, bool interacting)
{
    for (auto& entry : entries_) {
        if (entry.pet == &pet) {
            if (entry.activelyInteracting != interacting) {
                entry.activelyInteracting = interacting;
                if (interacting) {
                    raisePetTemporarily(pet);
                } else if (!entry.activelyDragging && entry.layerMode == PetWindowLayerMode::SecondLayer) {
                    settleTimer_.start();
                }
            }
            return;
        }
    }
}

void WinWindowLayerCoordinator::setPetDragging(PetWindow& pet, bool dragging)
{
    for (auto& entry : entries_) {
        if (entry.pet == &pet) {
            if (entry.activelyDragging != dragging) {
                entry.activelyDragging = dragging;
                if (dragging) {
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

void WinWindowLayerCoordinator::raisePetTemporarily(PetWindow& pet)
{
#ifdef Q_OS_WIN
    if (HWND petHwnd = nativeHwndFor(pet)) {
        const HWND insertAfter = pet.alwaysOnTop() ? HWND_TOPMOST : HWND_TOP;
        SetWindowPos(petHwnd, insertAfter,
                     0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        for (auto* overlay : childOverlayWindows(pet)) {
            if (overlay->isVisible()) {
                if (HWND ovHwnd = nativeHwndFor(*overlay); ovHwnd && ovHwnd != petHwnd) {
                    SetWindowPos(ovHwnd, insertAfter,
                                 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                }
            }
        }
    }
#else
    Q_UNUSED(pet);
#endif
}

void WinWindowLayerCoordinator::syncNow()
{
    if (!anyPetDragging()) {
        syncAll(false);
    }
}

void WinWindowLayerCoordinator::scheduleSync(bool ignoreSelfForeground)
{
    pendingIgnoreSelfForeground_ = pendingIgnoreSelfForeground_ || ignoreSelfForeground;
    if (!syncCoalesceTimer_.isActive()) {
        syncCoalesceTimer_.start();
    }
}

bool WinWindowLayerCoordinator::anyPetDragging() const
{
    for (const auto& entry : entries_) {
        if (entry.pet && (entry.activelyDragging || entry.pet->isDragging())) {
            return true;
        }
    }
    return false;
}

bool WinWindowLayerCoordinator::anyPetEngaged() const
{
    for (const auto& entry : entries_) {
        if (entry.pet && (entry.activelyDragging || entry.activelyInteracting || entry.pet->isDragging())) {
            return true;
        }
    }
    return false;
}

bool WinWindowLayerCoordinator::isManagedPetOrOverlayHwnd(void* rawHwnd) const
{
#ifdef Q_OS_WIN
    HWND hwnd = reinterpret_cast<HWND>(rawHwnd);
    if (!hwnd) {
        return false;
    }
    HWND root = GetAncestor(hwnd, GA_ROOTOWNER);
    for (const auto& entry : entries_) {
        if (!entry.pet) {
            continue;
        }
        HWND petHwnd = nativeHwndFor(*entry.pet);
        if (petHwnd && (petHwnd == hwnd || petHwnd == root)) {
            return true;
        }
        for (auto* overlay : childOverlayWindows(*entry.pet)) {
            HWND ovHwnd = nativeHwndFor(*overlay);
            if (ovHwnd && (ovHwnd == hwnd || ovHwnd == root)) {
                return true;
            }
        }
    }
#else
    Q_UNUSED(rawHwnd);
#endif
    return false;
}

void WinWindowLayerCoordinator::updateHookState()
{
#ifdef Q_OS_WIN
    if (!isWindowsPlatform()) {
        return;
    }
    // Only install the event-driven foreground hook when at least one pet uses SecondLayer mode.
    // Normal and AlwaysOnTop pets require zero hooks and zero polling!
    bool needsHook = false;
    for (const auto& entry : std::as_const(entries_)) {
        if (entry.pet && entry.layerMode == PetWindowLayerMode::SecondLayer) {
            needsHook = true;
            break;
        }
    }
    if (needsHook && !foregroundHook_) {
        // Note: intentionally omit WINEVENT_SKIPOWNPROCESS so switching to an AuraPet QDialog
        // also places SecondLayer pets neatly beneath that active AuraPet dialog.
        foregroundHook_ = reinterpret_cast<void*>(
            SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
                            nullptr, &onWinForegroundChanged, 0, 0,
                            WINEVENT_OUTOFCONTEXT));
    } else if (!needsHook && foregroundHook_) {
        UnhookWinEvent(reinterpret_cast<HWINEVENTHOOK>(foregroundHook_));
        foregroundHook_ = nullptr;
    }
#endif
}

bool WinWindowLayerCoordinator::eventFilter(QObject* watched, QEvent* event)
{
    const auto type = event->type();
    switch (type) {
    case QEvent::Show:
    case QEvent::ShowToParent:
    case QEvent::WinIdChange:
    case QEvent::Hide:
    case QEvent::Close:
    case QEvent::WindowActivate:
    case QEvent::MouseButtonPress:
        break;
    default:
        return QObject::eventFilter(watched, event);
    }

    if (type == QEvent::MouseButtonPress) {
        if (auto* pet = dynamic_cast<PetWindow*>(watched)) {
            raisePetTemporarily(*pet);
        }
        return QObject::eventFilter(watched, event);
    }

    if (auto* dlg = qobject_cast<QDialog*>(watched)) {
        if (type == QEvent::Show && dlg->isWindow()) {
#ifdef Q_OS_WIN
            QPointer<QDialog> guardedDlg(dlg);
            QPointer<WinWindowLayerCoordinator> guardedSelf(this);
            QTimer::singleShot(0, dlg, [guardedDlg, guardedSelf] {
                if (guardedDlg && guardedDlg->isVisible()) {
                    bringOwnDialogToForeground(*guardedDlg);
                }
                if (guardedSelf) {
                    guardedSelf->syncNow();
                }
            });
#endif
            scheduleSync(false);
        } else if (type == QEvent::WindowActivate || type == QEvent::Hide || type == QEvent::Close) {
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
            const bool isPet = (ownerPet != nullptr);
            if (!ownerPet) {
                ownerPet = dynamic_cast<PetWindow*>(w->parentWidget());
            }
            if (ownerPet) {
                applySurfaceStyle(*w, isPet);
                if (!isPet) {
                    applyOverlayTopmost(*w, ownerPet->layerMode() == PetWindowLayerMode::AlwaysOnTop);
                }
                if (!QApplication::activePopupWidget() && !anyPetDragging()) {
                    scheduleSync(false);
                }
            }
        }
    }
    return QObject::eventFilter(watched, event);
}

void WinWindowLayerCoordinator::syncAll(bool ignoreSelfForeground)
{
    entries_.removeIf([](const ManagedWinPetLayer& item) { return item.pet.isNull(); });
    if (entries_.isEmpty()) {
        updateHookState();
        return;
    }

#ifdef Q_OS_WIN
    if (!isWindowsPlatform()) {
        return;
    }

    QList<ManagedWinPetLayer> secondLayerPets;
    for (const auto& entry : std::as_const(entries_)) {
        if (!entry.pet || !entry.pet->isVisible()) {
            continue;
        }
        HWND petHwnd = nativeHwndFor(*entry.pet);
        if (!petHwnd) {
            continue;
        }
        const bool isCurrentlyTopmost = (GetWindowLongPtrW(petHwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        if (entry.layerMode == PetWindowLayerMode::AlwaysOnTop) {
            // AlwaysOnTop pets ALWAYS stay topmost — never yield behind AuraPet dialogs or external apps.
            if (!isCurrentlyTopmost) {
                SetWindowPos(petHwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
            for (auto* overlay : childOverlayWindows(*entry.pet)) {
                if (overlay->isVisible()) {
                    applyOverlayTopmost(*overlay, true);
                }
            }
        } else {
            // Normal and SecondLayer pets live in the ordinary non-topmost window band.
            if (isCurrentlyTopmost) {
                SetWindowPos(petHwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
            for (auto* overlay : childOverlayWindows(*entry.pet)) {
                if (overlay->isVisible()) {
                    applyOverlayTopmost(*overlay, false);
                }
            }
            const bool petEngaged = entry.activelyInteracting || entry.activelyDragging || entry.pet->isDragging();
            if (entry.layerMode == PetWindowLayerMode::SecondLayer && !petEngaged) {
                secondLayerPets.append(entry);
            }
        }
    }

    // Normal pets are completely untouched beyond non-topmost; only SecondLayer pets are anchored below the active window.
    if (secondLayerPets.isEmpty() || anyPetEngaged()) {
        return;
    }

    HWND fg = GetForegroundWindow();
    if (!fg || isIgnoredShellWindow(fg)) {
        return;
    }
    const bool fgIsPet = isManagedPetOrOverlayHwnd(fg);
    if (!ignoreSelfForeground && (fgIsPet || QApplication::activePopupWidget())) {
        return;
    }
    if (fgIsPet) {
        // When transitioning into SecondLayer from a pet's menu/overlay, anchor below the topmost non-pet normal window
        // (which may be either an external app OR an open AuraPet dialog).
        HWND candidate = GetWindow(fg, GW_HWNDNEXT);
        fg = nullptr;
        while (candidate) {
            if (!isIgnoredShellWindow(candidate) && !isManagedPetOrOverlayHwnd(candidate)) {
                const LONG_PTR ex = GetWindowLongPtrW(candidate, GWL_EXSTYLE);
                if ((ex & WS_EX_TOPMOST) == 0 && (ex & WS_EX_TOOLWINDOW) == 0) {
                    fg = candidate;
                    break;
                }
            }
            candidate = GetWindow(candidate, GW_HWNDNEXT);
        }
        if (!fg) {
            return;
        }
    }

    // Place SecondLayer pets immediately below the active foreground window (external app OR AuraPet dialog),
    // cleanly occluded by the active window while floating above older background windows.
    HWND insertAfter = fg;
    for (const auto& entry : std::as_const(secondLayerPets)) {
        if (!entry.pet || !entry.pet->isVisible()) {
            continue;
        }
        HWND petHwnd = nativeHwndFor(*entry.pet);
        if (!petHwnd) {
            continue;
        }
        for (auto* overlay : childOverlayWindows(*entry.pet)) {
            if (!overlay->isVisible() || overlay->objectName() == QStringLiteral("petTetherVisual")) {
                continue;
            }
            if (HWND ovHwnd = nativeHwndFor(*overlay); ovHwnd && ovHwnd != petHwnd) {
                SetWindowPos(ovHwnd, insertAfter, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                insertAfter = ovHwnd;
            }
        }
        SetWindowPos(petHwnd, insertAfter, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        insertAfter = petHwnd;
    }
#else
    Q_UNUSED(ignoreSelfForeground);
#endif
}
