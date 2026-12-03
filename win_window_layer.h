#pragma once

#include "pet_window.h"

#include <QList>
#include <QObject>
#include <QPointer>
#include <QTimer>

class QWidget;

struct ManagedWinPetLayer {
    QPointer<PetWindow> pet;
    PetWindowLayerMode layerMode = PetWindowLayerMode::AlwaysOnTop;
    bool activelyInteracting = false;
    bool activelyDragging = false;
};

bool winWindowIsTopmost(const QWidget& widget);
bool winWindowHasToolStyle(const QWidget& widget);

class WinWindowLayerCoordinator : public QObject {
public:
    explicit WinWindowLayerCoordinator(QObject* parent = nullptr);
    ~WinWindowLayerCoordinator() override;

    void registerPet(PetWindow& pet, PetWindowLayerMode mode);
    void registerPet(PetWindow& pet, bool alwaysOnTop);
    void unregisterPet(PetWindow& pet);
    void updatePetPolicy(PetWindow& pet, PetWindowLayerMode mode);
    void updatePetPolicy(PetWindow& pet, bool alwaysOnTop);
    void setPetInteracting(PetWindow& pet, bool interacting);
    void setPetDragging(PetWindow& pet, bool dragging);
    void raisePetTemporarily(PetWindow& pet);
    void syncNow();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void applySurfaceStyle(QWidget& widget, bool isPetWindow);
    void applyOverlayTopmost(QWidget& overlay, bool topmost);
    void scheduleSync(bool ignoreSelfForeground = false);
    void syncAll(bool ignoreSelfForeground = false);
    void updateHookState();
    bool anyPetDragging() const;
    bool anyPetEngaged() const;
    bool isManagedPetOrOverlayHwnd(void* hwnd) const;

    QList<ManagedWinPetLayer> entries_;
    QTimer settleTimer_;
    QTimer syncCoalesceTimer_;
    void* foregroundHook_ = nullptr;
    bool pendingIgnoreSelfForeground_ = false;
};
