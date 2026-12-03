#include "pet_formation_controller.h"
#include "desktop_pet_manager.h"
#include "settings_store.h"

#include <QDateTime>
#include <QGuiApplication>
#include <QLineF>
#include <QRandomGenerator>
#include <QRectF>
#include <QScreen>

#include <algorithm>
#include <cmath>

namespace {
QHash<PetInstance*, QPointF> applySoftBallEdgeReflow(
    const QHash<PetInstance*, QPointF>& idealAnchors,
    const QRect& area,
    PetInstance* fixedPet = nullptr)
{
    QHash<PetInstance*, QPointF> result = idealAnchors;
    const double pad = 8.0;
    const double clearGap = 10.0;
    const QRectF innerBounds(area.left() + pad, area.top() + pad,
                             qMax(1.0, double(area.width()) - pad * 2.0),
                             qMax(1.0, double(area.height()) - pad * 2.0));

    auto visualRectForAnchor = [](PetInstance* p, const QPointF& anchor) -> QRectF {
        const QPointF topLeft = anchor - p->window().visualAnchorOffset();
        return p->window().visualRectInWindow().translated(topLeft);
    };
    auto anchorForVisualTopLeft = [](PetInstance* p, const QPointF& visTopLeft) -> QPointF {
        const QPointF winTopLeft = visTopLeft - p->window().visualRectInWindow().topLeft();
        return winTopLeft + p->window().visualAnchorOffset();
    };
    auto collidesAny = [clearGap](const QRectF& candidate, const QList<QRectF>& placed) -> bool {
        const QRectF inflated = candidate.adjusted(-clearGap * 0.5, -clearGap * 0.5, clearGap * 0.5, clearGap * 0.5);
        for (const QRectF& r : placed) {
            if (inflated.intersects(r)) {
                return true;
            }
        }
        return false;
    };

    QList<QRectF> placed;
    struct OverflowItem {
        PetInstance* pet = nullptr;
        QPointF idealAnchor;
        double overflowDist = 0.0;
    };
    QList<OverflowItem> overflowing;

    for (auto it = idealAnchors.constBegin(); it != idealAnchors.constEnd(); ++it) {
        PetInstance* p = it.key();
        const QRectF vr = visualRectForAnchor(p, it.value());
        const double ovL = qMax(0.0, innerBounds.left() - vr.left());
        const double ovR = qMax(0.0, vr.right() - innerBounds.right());
        const double ovT = qMax(0.0, innerBounds.top() - vr.top());
        const double ovB = qMax(0.0, vr.bottom() - innerBounds.bottom());
        const double ov = ovL + ovR + ovT + ovB;
        if (p == fixedPet || ov <= 1.5) {
            placed.append(vr);
        } else {
            overflowing.append({p, it.value(), ov});
        }
    }
    if (overflowing.isEmpty()) {
        return result;
    }

    std::sort(overflowing.begin(), overflowing.end(), [](const OverflowItem& a, const OverflowItem& b) {
        return a.overflowDist < b.overflowDist;
    });

    for (const auto& item : overflowing) {
        PetInstance* p = item.pet;
        const QRectF vr = visualRectForAnchor(p, item.idealAnchor);
        const double minX = innerBounds.left();
        const double maxX = qMax(minX, innerBounds.right() - vr.width());
        const double minY = innerBounds.top();
        const double maxY = qMax(minY, innerBounds.bottom() - vr.height());
        const double spanX = maxX - minX;
        const double spanY = maxY - minY;
        const double perim = 2.0 * (spanX + spanY);

        const QPointF clampedTL(qBound(minX, vr.left(), maxX), qBound(minY, vr.top(), maxY));
        const QRectF baseVr(clampedTL, vr.size());
        if (!collidesAny(baseVr, placed)) {
            result[p] = anchorForVisualTopLeft(p, clampedTL);
            placed.append(baseVr);
            continue;
        }

        if (perim < 4.0) {
            placed.append(vr);
            continue;
        }

        auto pointAtPerimeter = [&](double s) -> QPointF {
            s = std::fmod(s, perim);
            if (s < 0.0) s += perim;
            if (s < spanX) return QPointF(minX + s, minY);
            s -= spanX;
            if (s < spanY) return QPointF(maxX, minY + s);
            s -= spanY;
            if (s < spanX) return QPointF(maxX - s, maxY);
            s -= spanX;
            return QPointF(minX, maxY - s);
        };

        double s0 = 0.0;
        const double dTop = qAbs(clampedTL.y() - minY);
        const double dRight = qAbs(clampedTL.x() - maxX);
        const double dBottom = qAbs(clampedTL.y() - maxY);
        const double dLeft = qAbs(clampedTL.x() - minX);
        const double minD = qMin(qMin(dTop, dRight), qMin(dBottom, dLeft));
        if (minD == dTop) {
            s0 = clampedTL.x() - minX;
        } else if (minD == dRight) {
            s0 = spanX + (clampedTL.y() - minY);
        } else if (minD == dBottom) {
            s0 = spanX + spanY + (maxX - clampedTL.x());
        } else {
            s0 = 2.0 * spanX + spanY + (maxY - clampedTL.y());
        }

        bool found = false;
        const double step = 18.0;
        const int maxSteps = int(std::ceil(perim * 0.5 / step)) + 1;
        for (int k = 1; k <= maxSteps; ++k) {
            for (const double sign : {1.0, -1.0}) {
                const QPointF candTL = pointAtPerimeter(s0 + sign * k * step);
                const QRectF candVr(candTL, vr.size());
                if (!collidesAny(candVr, placed)) {
                    result[p] = anchorForVisualTopLeft(p, candTL);
                    placed.append(candVr);
                    found = true;
                    break;
                }
            }
            if (found) break;
        }
        if (!found) {
            placed.append(vr);
        }
    }
    return result;
}
} // namespace

PetFormationController::PetFormationController(DesktopPetManager& manager)
    : manager_(manager)
{
    followTimer_.setInterval(50);
    followTimer_.setTimerType(Qt::PreciseTimer);
    connect(&followTimer_, &QTimer::timeout, this, &PetFormationController::tickFollow);

    restoreTimer_.setSingleShot(true);
    connect(&restoreTimer_, &QTimer::timeout, this, [this] {
        pendingSpaceTransitCount_ = 0;
        if (pendingRestoreAfterTransit_) {
            pendingRestoreAfterTransit_ = false;
            restoreAfterScreenSwitch();
        }
    });
}

void PetFormationController::stopTimers()
{
    followTimer_.stop();
    restoreTimer_.stop();
    pendingRestoreAfterTransit_ = false;
    pendingSpaceTransitCount_ = 0;
}

double PetFormationController::sampleSpeedScale(const PetInstance& pet) const
{
    double base = 1.85;
    switch (pet.personality()) {
    case PetPersonalityPreset::Lively:  base = 2.25; break;
    case PetPersonalityPreset::Curious: base = 2.05; break;
    case PetPersonalityPreset::Calm:    base = 1.48; break;
    case PetPersonalityPreset::Casual:  base = 1.78; break;
    }
    const double jitter = (QRandomGenerator::global()->generateDouble() - 0.5) * 0.80;
    return qBound(1.20, base + jitter, 2.60);
}

bool PetFormationController::edgeReflow() const
{
    return manager_.stored().formationEdgeReflow();
}

void PetFormationController::setEdgeReflow(bool enabled)
{
    manager_.stored().setFormationEdgeReflow(enabled);
    if (mode_ != FormationMode::None) {
        updatePositions(true);
    }
}

void PetFormationController::onSpaceSwitchScheduled(int scheduledCount)
{
    if (mode_ != FormationMode::None && scheduledCount > 0) {
        followTimer_.stop();
        followStates_.clear();
        draggedRoleId_.clear();
        pendingSpaceTransitCount_ = scheduledCount;
        pendingRestoreAfterTransit_ = true;
        restoreTimer_.start(1800);
    }
}

void PetFormationController::onPetSpaceTransitFinished(const QString& roleId)
{
    Q_UNUSED(roleId);
    if (!pendingRestoreAfterTransit_ || mode_ == FormationMode::None) {
        return;
    }
    if (pendingSpaceTransitCount_ > 0) {
        --pendingSpaceTransitCount_;
    }
#ifdef Q_OS_MACOS
    for (const auto& pet : manager_.pets()) {
        if (pet->window().isVisible() && pet->isSpaceTransiting()) {
            return;
        }
    }
#endif
    if (pendingSpaceTransitCount_ <= 0) {
        pendingRestoreAfterTransit_ = false;
        restoreTimer_.stop();
        QTimer::singleShot(110, this, &PetFormationController::restoreAfterScreenSwitch);
    }
}

void PetFormationController::restoreAfterScreenSwitch()
{
    const auto& pets = manager_.pets();
    if (mode_ == FormationMode::None || manager_.isDesktopHidden() || pets.empty()) {
        return;
    }
    if (mode_ >= FormationMode::EdgeBottom || offsets_.isEmpty()) {
        updatePositions(true);
        return;
    }
    PetInstance* leader = manager_.findPet(leaderId_);
    if (!leader || !leader->window().isVisible()) {
        for (const auto& p : pets) {
            if (p->window().isVisible() && offsets_.contains(p->roleId())) {
                leader = p.get();
                leaderId_ = p->roleId();
                break;
            }
        }
    }
    if (!leader) {
        return;
    }
    const QScreen* screen = leader->window().screen() ? leader->window().screen() : QGuiApplication::primaryScreen();
    const QRect area = screen ? screen->availableGeometry() : QRect(0, 0, 1440, 900);

    QPointF baseAnchor = leader->window().visualAnchorGlobal() - offsets_.value(leader->roleId());
    QHash<PetInstance*, QPointF> idealAnchors;
    double minX = 1e9, maxX = -1e9, minY = 1e9, maxY = -1e9;
    for (const auto& pet : pets) {
        if (!pet->window().isVisible() || pet->lockedInPlace() || !offsets_.contains(pet->roleId())) {
            continue;
        }
        const QPointF anchor = baseAnchor + offsets_.value(pet->roleId());
        idealAnchors.insert(pet.get(), anchor);
        const QRectF vr = pet->window().visualRectInWindow().translated(anchor - pet->window().visualAnchorOffset());
        minX = qMin(minX, vr.left());
        maxX = qMax(maxX, vr.right());
        minY = qMin(minY, vr.top());
        maxY = qMax(maxY, vr.bottom());
    }
    if (idealAnchors.isEmpty()) {
        return;
    }

    const double pad = 10.0;
    const double totalW = maxX - minX;
    const double totalH = maxY - minY;
    double shiftX = 0.0;
    double shiftY = 0.0;
    if (!edgeReflow()) {
        if (totalW <= area.width() - pad * 2.0) {
            if (minX < area.left() + pad) shiftX = (area.left() + pad) - minX;
            else if (maxX > area.right() - pad) shiftX = (area.right() - pad) - maxX;
        } else {
            shiftX = area.center().x() - (minX + maxX) * 0.5;
        }
        if (totalH <= area.height() - pad * 2.0) {
            if (minY < area.top() + pad) shiftY = (area.top() + pad) - minY;
            else if (maxY > area.bottom() - pad) shiftY = (area.bottom() - pad) - maxY;
        } else {
            shiftY = area.center().y() - (minY + maxY) * 0.5;
        }
    }

    anchor_ = baseAnchor + QPointF(shiftX, shiftY);
    QHash<PetInstance*, QPointF> shiftedIdeal;
    for (auto it = idealAnchors.constBegin(); it != idealAnchors.constEnd(); ++it) {
        shiftedIdeal.insert(it.key(), it.value() + QPointF(shiftX, shiftY));
    }
    const QHash<PetInstance*, QPointF> finalAnchors = edgeReflow()
        ? applySoftBallEdgeReflow(shiftedIdeal, area)
        : shiftedIdeal;

    for (auto it = finalAnchors.constBegin(); it != finalAnchors.constEnd(); ++it) {
        PetInstance* p = it.key();
        p->setFormationHold(true);
        const QPointF topLeft = it.value() - p->window().visualAnchorOffset();
        p->moveToFormationTarget(topLeft, sampleSpeedScale(*p), true);
    }
}

void PetFormationController::setFormation(FormationMode mode, const QString& leaderRoleId)
{
    mode_ = mode;
    leaderId_ = (mode == FormationMode::None) ? QString{} : leaderRoleId;
    offsets_.clear();
    followStates_.clear();
    draggedRoleId_.clear();
    followTimer_.stop();
    restoreTimer_.stop();
    pendingRestoreAfterTransit_ = false;
    pendingSpaceTransitCount_ = 0;
    if (mode == FormationMode::None) {
        for (const auto& pet : manager_.pets()) {
            pet->setFormationHold(false);
            if (pet->window().isVisible()) {
                pet->clampToScreen();
            }
        }
        return;
    }
    updatePositions(true);
}

void PetFormationController::cycleFormation(const QString& leaderRoleId)
{
    FormationMode next = FormationMode::Line;
    if (leaderId_ == leaderRoleId || mode_ >= FormationMode::EdgeBottom) {
        switch (mode_) {
        case FormationMode::None:          next = FormationMode::Line; break;
        case FormationMode::Line:          next = FormationMode::Diamond; break;
        case FormationMode::Diamond:       next = FormationMode::Square; break;
        case FormationMode::Square:        next = FormationMode::EdgeBottom; break;
        case FormationMode::EdgeBottom:    next = FormationMode::EdgeTop; break;
        case FormationMode::EdgeTop:       next = FormationMode::EdgeLeft; break;
        case FormationMode::EdgeLeft:      next = FormationMode::EdgeRight; break;
        case FormationMode::EdgeRight:     next = FormationMode::EdgePerimeter; break;
        case FormationMode::EdgePerimeter: next = FormationMode::None; break;
        }
    }
    setFormation(next, next == FormationMode::None ? QString{} : leaderRoleId);
}

void PetFormationController::onMemberDragged(const QString& roleId, const QPoint& delta)
{
    Q_UNUSED(delta);
    if (mode_ == FormationMode::None || manager_.isDesktopHidden() || !offsets_.contains(roleId)) {
        return;
    }
    PetInstance* dragged = manager_.findPet(roleId);
    if (!dragged) {
        return;
    }
    anchor_ = dragged->window().visualAnchorGlobal() - offsets_.value(roleId);
    draggedRoleId_ = roleId;
    followStates_.remove(roleId);

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    auto& rng = *QRandomGenerator::global();

    QList<PetInstance*> newlyPending;
    for (const auto& pet : manager_.pets()) {
        if (pet.get() == dragged || !pet->window().isVisible() || pet->window().isDragging()
            || pet->lockedInPlace() || !offsets_.contains(pet->roleId())) {
            continue;
        }
        if (!followStates_.value(pet->roleId()).active) {
            newlyPending.append(pet.get());
        }
    }

    if (!newlyPending.isEmpty()) {
        for (int i = newlyPending.size() - 1; i > 0; --i) {
            const int j = rng.bounded(i + 1);
            newlyPending.swapItemsAt(i, j);
        }
        const int count = newlyPending.size();
        for (int rank = 0; rank < count; ++rank) {
            PetInstance* pet = newlyPending[rank];
            int personalityDelayBias = 30;
            double personalitySpeedBias = 0.0;
            int personalityTurnBias = 0;
            switch (pet->personality()) {
            case PetPersonalityPreset::Lively:
                personalityDelayBias = -40;
                personalitySpeedBias = 0.20;
                personalityTurnBias = -35;
                break;
            case PetPersonalityPreset::Curious:
                personalityDelayBias = -10;
                personalitySpeedBias = 0.10;
                personalityTurnBias = -15;
                break;
            case PetPersonalityPreset::Calm:
                personalityDelayBias = 130;
                personalitySpeedBias = -0.22;
                personalityTurnBias = 85;
                break;
            case PetPersonalityPreset::Casual:
                personalityDelayBias = 35;
                personalitySpeedBias = 0.0;
                personalityTurnBias = 25;
                break;
            }

            const int reactionDelay = qMax(120, 160 + qMin(rank * 215, 680) + personalityDelayBias + rng.bounded(130));
            const double bandFrac = (count > 1) ? (double(rank) / double(count - 1)) : 0.5;
            const double stratifiedSpeed = 2.42 - bandFrac * 1.08 + personalitySpeedBias
                + (rng.generateDouble() - 0.5) * 0.30;

            auto& st = followStates_[pet->roleId()];
            st.dispatchAtMs = nowMs + reactionDelay;
            st.retargetIntervalMs = qBound(220, 250 + qMin(rank * 75, 225) + personalityTurnBias + rng.bounded(110), 620);
            st.nextRetargetAtMs = st.dispatchAtMs;
            st.speedScale = qBound(1.18, stratifiedSpeed, 2.58);
            st.hasDispatched = false;
            st.active = true;
        }
    }

    if (!followTimer_.isActive()) {
        followTimer_.start();
    }
}

void PetFormationController::onMemberDragFinished(const QString& roleId)
{
    if (mode_ == FormationMode::None || !offsets_.contains(roleId)) {
        return;
    }
    if (PetInstance* dragged = manager_.findPet(roleId)) {
        anchor_ = dragged->window().visualAnchorGlobal() - offsets_.value(roleId);
        dragged->scheduleSaveState();
    }
    if (draggedRoleId_ == roleId) {
        draggedRoleId_.clear();
    }
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    auto& rng = *QRandomGenerator::global();
    for (auto it = followStates_.begin(); it != followStates_.end(); ++it) {
        if (it->active && it->hasDispatched) {
            it->nextRetargetAtMs = qMin(it->nextRetargetAtMs, nowMs + 70 + rng.bounded(190));
        }
    }
    if (!followStates_.isEmpty() && !followTimer_.isActive()) {
        followTimer_.start();
    }
}

void PetFormationController::tickFollow()
{
    const auto& pets = manager_.pets();
    if (mode_ == FormationMode::None || manager_.isDesktopHidden()) {
        followStates_.clear();
        draggedRoleId_.clear();
        followTimer_.stop();
        return;
    }
    PetInstance* draggedPet = !draggedRoleId_.isEmpty() ? manager_.findPet(draggedRoleId_) : nullptr;
    PetInstance* refPet = draggedPet ? draggedPet : manager_.findPet(leaderId_);
    if (!refPet && !pets.empty()) {
        refPet = pets.front().get();
    }
    const QScreen* screen = (refPet && refPet->window().screen()) ? refPet->window().screen() : QGuiApplication::primaryScreen();
    const QRect area = screen ? screen->availableGeometry() : QRect(0, 0, 1440, 900);
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const bool dragging = !draggedRoleId_.isEmpty();
    const bool reflow = edgeReflow();

    QHash<PetInstance*, QPointF> idealAnchors;
    for (const auto& pet : pets) {
        const QString& id = pet->roleId();
        if (!pet->window().isVisible() || pet->lockedInPlace() || !offsets_.contains(id)) {
            continue;
        }
        if (pet.get() == draggedPet) {
            idealAnchors.insert(pet.get(), pet->window().visualAnchorGlobal());
        } else {
            idealAnchors.insert(pet.get(), anchor_ + offsets_.value(id));
        }
    }
    const QHash<PetInstance*, QPointF> resolvedAnchors = reflow
        ? applySoftBallEdgeReflow(idealAnchors, area, draggedPet)
        : idealAnchors;

    bool anyPending = false;
    for (const auto& pet : pets) {
        const QString& id = pet->roleId();
        if (!followStates_.contains(id)) {
            continue;
        }
        auto& st = followStates_[id];
        if (!st.active || !pet->window().isVisible() || pet->window().isDragging()
            || pet->lockedInPlace() || !offsets_.contains(id)) {
            st.active = false;
            continue;
        }
        if (nowMs < st.dispatchAtMs) {
            anyPending = true;
            continue;
        }
        const QPointF targetAnchor = resolvedAnchors.value(pet.get(), anchor_ + offsets_.value(id));
        const QPointF targetTopLeft = targetAnchor - pet->window().visualAnchorOffset();

        const double deltaFromLast = st.hasDispatched ? QLineF(st.lastTargetTopLeft, targetTopLeft).length() : 1e9;
        const double distToGoal = QLineF(QPointF(pet->window().pos()), targetTopLeft).length();
        const bool canRetargetNow = (nowMs >= st.nextRetargetAtMs);

        if (!st.hasDispatched
            || (canRetargetNow && dragging && deltaFromLast >= 28.0)
            || (canRetargetNow && !dragging && (deltaFromLast >= 3.0 || (!pet->isDirectedMoving() && distToGoal >= 3.0)))) {
            pet->moveToFormationTarget(targetTopLeft, st.speedScale, true);
            st.lastTargetTopLeft = targetTopLeft;
            st.hasDispatched = true;
            st.nextRetargetAtMs = nowMs + st.retargetIntervalMs;
        }

        if (dragging || !canRetargetNow || pet->isDirectedMoving() || distToGoal >= 3.0) {
            anyPending = true;
        } else {
            st.active = false;
            pet->scheduleSaveState();
        }
    }

    if (!anyPending && !dragging) {
        followStates_.clear();
        followTimer_.stop();
    }
}

void PetFormationController::onMemberTethered(const QString& roleId, const QPointF& targetCenter)
{
    PetInstance* pet = manager_.findPet(roleId);
    if (!pet || pet->lockedInPlace()) {
        return;
    }
    if (mode_ != FormationMode::None && offsets_.contains(roleId)) {
        followStates_.remove(roleId);
        const QPointF topLeft = targetCenter - QPointF(pet->window().width() / 2.0, pet->window().height() / 2.0);
        const QPointF targetAnchor = topLeft + pet->window().visualAnchorOffset();
        offsets_[roleId] = targetAnchor - anchor_;
        pet->moveToFormationTarget(topLeft, 1.95, true);
        return;
    }
    pet->moveToTetherTarget(targetCenter, 1.35);
}

void PetFormationController::updatePositions(bool immediate)
{
    const auto& pets = manager_.pets();
    if (mode_ == FormationMode::None || manager_.isDesktopHidden() || pets.empty()) {
        return;
    }
    PetInstance* centerPet = manager_.findPet(leaderId_);
    if (!centerPet || !centerPet->window().isVisible()) {
        for (const auto& p : pets) {
            if (p->window().isVisible()) {
                centerPet = p.get();
                leaderId_ = p->roleId();
                break;
            }
        }
    }
    if (!centerPet) {
        setFormation(FormationMode::None, {});
        return;
    }

    const QScreen* screen = centerPet->window().screen() ? centerPet->window().screen() : QGuiApplication::primaryScreen();
    const QRect area = screen ? screen->availableGeometry() : QRect(0, 0, 1440, 900);
    const bool reflow = edgeReflow();

    offsets_.clear();
    followStates_.clear();

    QList<PetInstance*> allActive;
    QList<PetInstance*> followers;
    double maxVisW = centerPet->window().visualSize().width();
    double maxVisH = centerPet->window().visualSize().height();
    if (!centerPet->lockedInPlace()) {
        allActive.append(centerPet);
    }
    for (const auto& pet : pets) {
        if (pet.get() == centerPet || !pet->window().isVisible() || pet->lockedInPlace()) {
            continue;
        }
        followers.append(pet.get());
        allActive.append(pet.get());
        const QSizeF vs = pet->window().visualSize();
        maxVisW = qMax(maxVisW, vs.width());
        maxVisH = qMax(maxVisH, vs.height());
    }
    if (allActive.isEmpty()) {
        return;
    }

    auto dispatchAll = [&](const QHash<PetInstance*, QPointF>& idealAnchors, PetInstance* fixedPet = nullptr) {
        anchor_ = idealAnchors.value(centerPet, centerPet->window().visualAnchorGlobal());
        for (auto it = idealAnchors.constBegin(); it != idealAnchors.constEnd(); ++it) {
            offsets_.insert(it.key()->roleId(), it.value() - anchor_);
        }
        const QHash<PetInstance*, QPointF> actualAnchors = reflow
            ? applySoftBallEdgeReflow(idealAnchors, area, fixedPet)
            : idealAnchors;
        for (auto it = actualAnchors.constBegin(); it != actualAnchors.constEnd(); ++it) {
            PetInstance* p = it.key();
            const QPointF anchor = it.value();
            p->setFormationHold(true);
            const QPointF topLeft = anchor - p->window().visualAnchorOffset();
            if (immediate || QLineF(p->window().visualAnchorGlobal(), anchor).length() >= 8.0) {
                p->moveToFormationTarget(topLeft, sampleSpeedScale(*p), true);
            }
        }
    };

    const bool isBoundaryMode = (mode_ >= FormationMode::EdgeBottom);
    if (isBoundaryMode) {
        const double hGap = 22.0;
        const double vGap = 18.0;
        const double pad = 8.0;
        QHash<PetInstance*, QPointF> anchors;

        auto placeHorizontalLine = [&](const QList<PetInstance*>& rowPets, double centerX, double visualY, bool alignTop) {
            if (rowPets.isEmpty()) return;
            double totalW = 0.0;
            for (int i = 0; i < rowPets.size(); ++i) {
                totalW += rowPets[i]->window().visualSize().width();
                if (i > 0) totalW += hGap;
            }
            double cursorX = centerX - totalW * 0.5;
            for (PetInstance* p : rowPets) {
                const QRectF vr = p->window().visualRectInWindow();
                const QPointF ao = p->window().visualAnchorOffset();
                const double anchorX = cursorX + vr.width() * 0.5;
                const double topLeftY = alignTop ? (visualY - vr.top()) : (visualY - vr.bottom());
                const double anchorY = topLeftY + ao.y();
                anchors.insert(p, QPointF(anchorX, anchorY));
                cursorX += vr.width() + hGap;
            }
        };

        auto placeVerticalLine = [&](const QList<PetInstance*>& colPets, double visualX, double centerY, bool alignLeft) {
            if (colPets.isEmpty()) return;
            double totalH = 0.0;
            for (int i = 0; i < colPets.size(); ++i) {
                totalH += colPets[i]->window().visualSize().height();
                if (i > 0) totalH += vGap;
            }
            double cursorY = centerY - totalH * 0.5;
            for (PetInstance* p : colPets) {
                const QRectF vr = p->window().visualRectInWindow();
                const QPointF ao = p->window().visualAnchorOffset();
                const double topLeftX = alignLeft ? (visualX - vr.left()) : (visualX - vr.right());
                const double topLeftY = cursorY - vr.top();
                anchors.insert(p, QPointF(topLeftX + ao.x(), topLeftY + ao.y()));
                cursorY += vr.height() + vGap;
            }
        };

        if (mode_ == FormationMode::EdgeBottom) {
            placeHorizontalLine(allActive, area.center().x(), area.bottom() - pad, false);
        } else if (mode_ == FormationMode::EdgeTop) {
            placeHorizontalLine(allActive, area.center().x(), area.top() + pad, true);
        } else if (mode_ == FormationMode::EdgeLeft) {
            placeVerticalLine(allActive, area.left() + pad, area.center().y(), true);
        } else if (mode_ == FormationMode::EdgeRight) {
            placeVerticalLine(allActive, area.right() - pad, area.center().y(), false);
        } else if (mode_ == FormationMode::EdgePerimeter) {
            const double usableW = qMax(120.0, double(area.width()) - maxVisW * 2.0 - pad * 4.0);
            const double usableH = qMax(120.0, double(area.height()) - maxVisH * 2.0 - pad * 4.0);
            const int capH = qMax(1, int(std::floor((usableW + hGap) / (maxVisW + hGap))));
            const int capV = qMax(1, int(std::floor((usableH + vGap) / (maxVisH + vGap))));
            QList<PetInstance*> edges[4];
            const int caps[4] = {capH, capV, capH, capV};
            for (int i = 0; i < allActive.size(); ++i) {
                int bestEdge = i % 4;
                double bestFill = 1e9;
                for (int e = 0; e < 4; ++e) {
                    const double fill = double(edges[e].size()) / double(caps[e]);
                    if (fill < bestFill - 1e-6) {
                        bestFill = fill;
                        bestEdge = e;
                    }
                }
                edges[bestEdge].append(allActive[i]);
            }
            placeHorizontalLine(edges[0], area.center().x(), area.bottom() - pad, false);
            placeVerticalLine(edges[1], area.right() - pad, area.center().y(), false);
            placeHorizontalLine(edges[2], area.center().x(), area.top() + pad, true);
            placeVerticalLine(edges[3], area.left() + pad, area.center().y(), true);
        }
        dispatchAll(anchors);
        return;
    }

    if (followers.isEmpty()) {
        centerPet->setFormationHold(true);
        centerPet->cancelFormationMotion();
        anchor_ = centerPet->window().visualAnchorGlobal();
        offsets_.insert(centerPet->roleId(), QPointF(0.0, 0.0));
        return;
    }

    const double gapPx = 24.0;
    const double stepX = qMax(96.0, maxVisW + 26.0);
    const double stepY = qMax(96.0, maxVisH + 24.0);

    QHash<PetInstance*, QPointF> relOffsets;
    relOffsets.insert(centerPet, QPointF(0.0, 0.0));

    if (mode_ == FormationMode::Line) {
        double rightEdge = centerPet->window().visualSize().width() * 0.5;
        double leftEdge = -centerPet->window().visualSize().width() * 0.5;
        for (int i = 0; i < followers.size(); ++i) {
            const double halfW = followers[i]->window().visualSize().width() * 0.5;
            if (i % 2 == 0) {
                const double x = rightEdge + gapPx + halfW;
                relOffsets.insert(followers[i], QPointF(x, 0.0));
                rightEdge = x + halfW;
            } else {
                const double x = leftEdge - gapPx - halfW;
                relOffsets.insert(followers[i], QPointF(x, 0.0));
                leftEdge = x - halfW;
            }
        }
    } else if (mode_ == FormationMode::Diamond) {
        QList<QPointF> slotsList;
        for (int ring = 1; slotsList.size() < followers.size(); ++ring) {
            for (int dy = -ring; dy <= ring; ++dy) {
                const int dx = ring - qAbs(dy);
                if (dx == 0) {
                    slotsList.append(QPointF(0.0, dy * stepY));
                } else {
                    slotsList.append(QPointF(-dx * stepX, dy * stepY));
                    slotsList.append(QPointF(dx * stepX, dy * stepY));
                }
            }
        }
        for (int i = 0; i < followers.size(); ++i) {
            relOffsets.insert(followers[i], slotsList[i]);
        }
    } else if (mode_ == FormationMode::Square) {
        QList<QPointF> slotsList;
        for (int ring = 1; slotsList.size() < followers.size(); ++ring) {
            for (int dy = -ring; dy <= ring; ++dy) {
                for (int dx = -ring; dx <= ring; ++dx) {
                    if (qMax(qAbs(dx), qAbs(dy)) == ring) {
                        slotsList.append(QPointF(dx * stepX, dy * stepY));
                    }
                }
            }
        }
        for (int i = 0; i < followers.size(); ++i) {
            relOffsets.insert(followers[i], slotsList[i]);
        }
    }

    QPointF baseAnchor = centerPet->window().visualAnchorGlobal();
    double shiftX = 0.0;
    double shiftY = 0.0;
    if (!reflow) {
        double minX = 1e9, maxX = -1e9, minY = 1e9, maxY = -1e9;
        for (auto it = relOffsets.constBegin(); it != relOffsets.constEnd(); ++it) {
            PetInstance* p = it.key();
            const QPointF anchor = baseAnchor + it.value();
            const QPointF topLeft = anchor - p->window().visualAnchorOffset();
            const QRectF vr = p->window().visualRectInWindow().translated(topLeft);
            minX = qMin(minX, vr.left());
            maxX = qMax(maxX, vr.right());
            minY = qMin(minY, vr.top());
            maxY = qMax(maxY, vr.bottom());
        }
        const double pad = 10.0;
        const double totalW = maxX - minX;
        const double totalH = maxY - minY;
        if (totalW <= area.width() - pad * 2.0) {
            if (minX < area.left() + pad) shiftX = (area.left() + pad) - minX;
            else if (maxX > area.right() - pad) shiftX = (area.right() - pad) - maxX;
        } else {
            shiftX = area.center().x() - (minX + maxX) * 0.5;
        }
        if (totalH <= area.height() - pad * 2.0) {
            if (minY < area.top() + pad) shiftY = (area.top() + pad) - minY;
            else if (maxY > area.bottom() - pad) shiftY = (area.bottom() - pad) - maxY;
        } else {
            shiftY = area.center().y() - (minY + maxY) * 0.5;
        }
    }

    const QPointF shiftedAnchor = baseAnchor + QPointF(shiftX, shiftY);
    QHash<PetInstance*, QPointF> finalAnchors;
    for (auto it = relOffsets.constBegin(); it != relOffsets.constEnd(); ++it) {
        finalAnchors.insert(it.key(), shiftedAnchor + it.value());
    }
    dispatchAll(finalAnchors, reflow ? centerPet : nullptr);
}
