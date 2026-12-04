#pragma once

#include "pet_instance.h"

#include <QHash>
#include <QObject>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QScreen>
#include <QString>
#include <QTimer>

inline constexpr QRect kFallbackScreenGeometry{0, 0, 1440, 900};

inline QRect availableGeometryOrFallback(const QScreen* screen)
{
    return screen ? screen->availableGeometry() : kFallbackScreenGeometry;
}

class DesktopPetManager;

class PetFormationController : public QObject {
public:
    explicit PetFormationController(DesktopPetManager& manager);

    FormationMode mode() const { return mode_; }
    QString leaderId() const { return leaderId_; }
    bool edgeReflow() const;
    void setEdgeReflow(bool enabled);

    void setFormation(FormationMode mode, const QString& leaderRoleId);
    void cycleFormation(const QString& leaderRoleId);
    void onMemberDragged(const QString& roleId, const QPoint& delta);
    void onMemberDragFinished(const QString& roleId);
    void onMemberTethered(const QString& roleId, const QPointF& targetCenter);

    void onSpaceSwitchScheduled(int scheduledCount);
    void onPetSpaceTransitFinished(const QString& roleId);
    void restoreAfterScreenSwitch();
    void updatePositions(bool immediate);
    void stopTimers();

private:
    struct FollowState {
        qint64 dispatchAtMs = 0;
        qint64 nextRetargetAtMs = 0;
        int retargetIntervalMs = 280;
        double speedScale = 2.0;
        QPointF lastTargetTopLeft;
        bool hasDispatched = false;
        bool active = false;
    };

    void tickFollow();
    double sampleSpeedScale(const PetInstance& pet) const;

    DesktopPetManager& manager_;
    QTimer followTimer_;
    QTimer restoreTimer_;
    FormationMode mode_ = FormationMode::None;
    int pendingSpaceTransitCount_ = 0;
    bool pendingRestoreAfterTransit_ = false;
    QString leaderId_;
    QString draggedRoleId_;
    QPointF anchor_;
    QHash<QString, QPointF> offsets_;
    QHash<QString, FollowState> followStates_;
};
