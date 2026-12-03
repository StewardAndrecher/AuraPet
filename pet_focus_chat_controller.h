#pragma once

#include "pet_flock.h"

#include <QObject>
#include <QPointF>
#include <QString>
#include <QTimer>

class DesktopPetManager;

class PetFocusChatController : public QObject {
public:
    explicit PetFocusChatController(DesktopPetManager& manager);

    void stopTimers();
    void syncQwenVoicePoolConfig();
    void onUserChatStarted(const QString& activeRoleId);
    void publishSocialAd(AdKind kind, const QString& sourceRoleId, const QPointF& center,
                         double radius, int maxSlots, qint64 ttlMs, const QString& payload = {});

private:
    void wireFocusAndTrainingSignals();
    void checkReminders();
    void tickFlockCoordinator();
    void maybeTriggerAiBanter(qint64 nowMs);

    DesktopPetManager& manager_;
    QTimer reminderTimer_;
    QTimer flockTimer_;
    qint64 lastMicroBubbleMs_ = 0;
    qint64 lastAiBanterMs_ = 0;
    qint64 lastLeaderAttemptMs_ = 0;
    bool aiBanterInProgress_ = false;
    int reminderCursor_ = 0;
    int saveStateTick_ = 0;
};
