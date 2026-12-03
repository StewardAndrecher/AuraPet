#pragma once

#include "pet_window.h"

#include <QHash>
#include <QList>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <functional>

class QWidget;

struct ManagedPetLayer {
    QPointer<PetWindow> pet;
    bool followAllSpaces = true;
    PetWindowLayerMode layerMode = PetWindowLayerMode::AlwaysOnTop;
    bool activelyInteracting = false;
    bool activelyDragging = false;
    bool stickyFullScreenFallback = false;
};

bool macWindowJoinsAllSpaces(const QWidget& widget);
bool macWindowIsSpaceManaged(const QWidget& widget);
bool macWindowMovesToActiveSpace(const QWidget& widget);
int macWindowNativeLevel(const QWidget& widget);
bool macWindowHasShadow(const QWidget& widget);

class MacWindowLayerCoordinator : public QObject {
public:
    explicit MacWindowLayerCoordinator(QObject* parent = nullptr);
    ~MacWindowLayerCoordinator() override;

    void registerPet(PetWindow& pet, bool followAllSpaces, PetWindowLayerMode mode);
    void registerPet(PetWindow& pet, bool followAllSpaces, bool alwaysOnTop);
    void unregisterPet(PetWindow& pet);
    void updatePetPolicy(PetWindow& pet, bool followAllSpaces, PetWindowLayerMode mode);
    void updatePetPolicy(PetWindow& pet, bool followAllSpaces, bool alwaysOnTop);
    bool isFollowingAllSpaces(const PetWindow& pet) const;
    bool isCurrentSpaceFullScreen() const { return lastSpaceWasFullScreen_; }
    void movePetToActiveSpace(PetWindow& pet, const QPoint& entryPos, bool targetIsFullScreen = false);
    void triggerSpaceSwitchForTesting(int spaceDelta);
    void setPetInteracting(PetWindow& pet, bool interacting);
    void setPetDragging(PetWindow& pet, bool dragging);
    void raisePetTemporarily(PetWindow& pet);
    void syncNow();

    std::function<void(const QList<PetWindow*>& pets, int spaceDelta)> spaceSwitched;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void applySpaceBehavior(QWidget& petWidget, bool canJoinAllSpaces, bool moveToActiveSpace);
    void applySingleWindowSurfaceAndLevel(QWidget& widget, const ManagedPetLayer& entry);
    void handleSpaceChangeNotification(int retryAttempt, quint64 generation);
    void reconcileSpaceMapping(quint64 generation);
    void refreshOrderedSpaceKeys();
    void scheduleSync(bool ignoreSelfFrontmost = false);
    void syncAll(bool ignoreSelfFrontmost = false);
    void updatePollingState();
    bool anyPetDragging() const;
    bool anyPetEngaged() const;

    QList<ManagedPetLayer> entries_;
    QTimer pollTimer_;
    QTimer settleTimer_;
    QTimer syncCoalesceTimer_;
    QTimer spaceOrderRefreshTimer_;
    void* appActivateObserver_ = nullptr;
    void* spaceChangeObserver_ = nullptr;
    void* probeQueue_ = nullptr;
    QStringList lastOrderedSpaceKeys_;
    QHash<uint32_t, QString> wallpaperIdToKey_;
    uint32_t lastWallpaperId_ = 0;
    QString lastSpaceKey_;
    int lastSpaceIndex_ = -1;
    int lastNonZeroDelta_ = 1;
    bool lastSpaceWasFullScreen_ = false;
    bool pendingIgnoreSelfFrontmost_ = false;
    int zOrderProbesInFlight_ = 0;
    quint64 zOrderProbeGen_ = 0;
    quint64 spaceChangeGeneration_ = 0;
};
