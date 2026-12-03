#include "random_movement.h"
#include "runtime_profile.h"

#include <QApplication>
#include <QCursor>
#include <QMouseEvent>
#include <QScreen>
#include <QWidget>

#include <cmath>
#include <utility>

namespace {
QRectF movementBounds(const QWidget& window, const QRect& workArea)
{
    return {workArea.topLeft(), (workArea.size() - window.size()).expandedTo(QSize(0, 0))};
}
}

RandomMovement::RandomMovement(QWidget& window, std::function<void(double)> onActivity)
    : window_(window), rules_(*QRandomGenerator::global()), onActivity_(std::move(onActivity))
{
    window_.installEventFilter(this);
    timer_.setInterval(16);
    timer_.setTimerType(Qt::PreciseTimer);
    connect(&timer_, &QTimer::timeout, this, &RandomMovement::tick);
    if (onActivity_) {
        onActivity_(rules_.activity());
    }
}

void RandomMovement::beginTargeting()
{
    targeting_ = true;
    rules_.cancelDestination();
    postpone();
}

void RandomMovement::cancelTargeting()
{
    targeting_ = false;
    rules_.cancelDestination();
    postpone();
}

void RandomMovement::setSpaceTransitActive(bool active)
{
    if (spaceTransit_ != active) {
        spaceTransit_ = active;
        if (active) {
            rules_.cancelDestination();
        }
        postpone();
    }
}

void RandomMovement::finishSpaceTransit(const QPoint& landedPos, double idlePauseSeconds)
{
    spaceTransit_ = false;
    rules_.cancelDestination();
    rules_.resumeAt(landedPos, idlePauseSeconds);
    postpone();
}

void RandomMovement::pauseBriefly(double seconds)
{
    if (window_.isVisible() && !rules_.hasDestination()) {
        rules_.resumeAt(window_.pos(), qBound(0.3, seconds, 3.0));
    }
}

QPointF RandomMovement::landingPoint(const QPointF& requested) const
{
    const QPointF half(window_.width() / 2.0, window_.height() / 2.0);
    const auto* screen = window_.screen();
    if (!screen) {
        return QPointF(window_.pos()) + half;
    }
    const auto bounds = movementBounds(window_, screen->availableGeometry());
    const auto target = (requested - half).toPoint();
    return QPointF(qBound(bounds.left(), double(target.x()), bounds.right()),
                   qBound(bounds.top(), double(target.y()), bounds.bottom())) + half;
}

void RandomMovement::moveTo(const QPointF& landing, double speedScale, bool allowOffscreen)
{
    targeting_ = false;
    directedSpeedScale_ = qBound(0.5, speedScale, 4.0);
    if (window_.isVisible() && !window_.isMinimized()) {
        const QPointF half(window_.width() / 2.0, window_.height() / 2.0);
        const QPointF targetTopLeft = allowOffscreen ? (landing - half) : (landingPoint(landing) - half);
        rules_.setDestination(window_.pos(), targetTopLeft, directedSpeedScale_, allowOffscreen);
    }
    postpone();
}

void RandomMovement::cancelDestination()
{
    directedSpeedScale_ = 1.0;
    rules_.cancelDestination();
    postpone();
}

void RandomMovement::setEnabled(bool enabled)
{
    enabled_ = enabled;
    postpone();
}

void RandomMovement::setSuspended(bool suspended)
{
    if (suspended_ != suspended) {
        suspended_ = suspended;
        postpone();
    }
}

void RandomMovement::setKibble(Kibble kibble)
{
    rules_.setKibble(kibble);
}

void RandomMovement::setRhythm(EffectiveRhythm rhythm)
{
    rules_.setRhythm(rhythm);
}

void RandomMovement::setTuning(const BehaviorTuning& tuning)
{
    rules_.setTuning(tuning);
}

void RandomMovement::setAnchor(const QPoint& anchor)
{
    rules_.setAnchor(anchor);
}

void RandomMovement::setActivity(double value)
{
    rules_.setActivity(value);
    if (onActivity_) {
        onActivity_(rules_.activity());
    }
    postpone();
}

void RandomMovement::setQuietMode(bool quiet)
{
    if (quiet_ != quiet) {
        quiet_ = quiet;
        postpone();
    }
}

double RandomMovement::adjustActivity(double change)
{
    const double applied = rules_.adjustActivity(change);
    if (onActivity_ && applied != 0) {
        onActivity_(rules_.activity());
    }
    if (applied < 0 && !timer_.isActive()) {
        postpone();
    }
    return applied;
}

void RandomMovement::postpone()
{
    blocked_ = false;
    const bool directed = rules_.hasDestination();
    if (!window_.isVisible() || window_.isMinimized()
        || (!directed && !canRoam() && rules_.activity() >= 100)) {
        timer_.stop();
        return;
    }
    if (!directed && canRoam()) {
        const double jitter = 0.45 + QRandomGenerator::global()->generateDouble() * 0.9;
        rules_.resumeAt(window_.pos(), jitter);
    }
    const bool activeMotion = directed || (canRoam() && !rules_.velocity().isNull());
    const int activeMs = RuntimeProfile::motionFrameIntervalMs(window_.screen());
    const int desiredInterval = activeMotion ? activeMs : (canRoam() ? 50 : 200);
    const auto desiredType = activeMotion ? Qt::PreciseTimer : Qt::CoarseTimer;
    if (timer_.interval() != desiredInterval || timer_.timerType() != desiredType) {
        timer_.setTimerType(desiredType);
        timer_.setInterval(desiredInterval);
    }
    clock_.start();
    timer_.start();
}

bool RandomMovement::canRoam() const
{
    return enabled_ && !suspended_ && !quiet_ && !targeting_ && !mouseHeld_ && !spaceTransit_;
}

void RandomMovement::tick()
{
    const double elapsed = clock_.nsecsElapsed() / 1e9;
    clock_.restart();
    const bool directed = rules_.hasDestination();
    const bool roaming = canRoam();
    const double previousActivity = rules_.activity();
    if (!directed && (!roaming || QApplication::activeModalWidget() || QApplication::activePopupWidget())) {
        blocked_ = roaming;
        rules_.recoverActivity(elapsed);
        if (timer_.interval() != 200) {
            timer_.setTimerType(Qt::CoarseTimer);
            timer_.setInterval(200);
        }
    } else if (auto* screen = window_.screen()) {
        advanceMovement(elapsed, *screen, directed);
        const bool isMoving = directed || !rules_.velocity().isNull();
        const int nextInterval = isMoving ? RuntimeProfile::motionFrameIntervalMs(screen) : 50;
        const auto nextType = isMoving ? Qt::PreciseTimer : Qt::CoarseTimer;
        if (timer_.interval() != nextInterval || timer_.timerType() != nextType) {
            timer_.setTimerType(nextType);
            timer_.setInterval(nextInterval);
        }
    }
    if (onActivity_ && previousActivity != rules_.activity()) {
        onActivity_(rules_.activity());
    }
    if (directed && !rules_.hasDestination()) {
        directedSpeedScale_ = 1.0;
        postpone();
    } else if (!directed && !roaming && rules_.activity() >= 100) {
        timer_.stop();
    }
}

void RandomMovement::advanceMovement(double elapsed, QScreen& screen, bool directed)
{
    if (&screen != screen_) {
        disconnect(workAreaChanged_);
        screen_ = &screen;
        cachedWorkArea_ = screen.availableGeometry();
        workAreaChanged_ = connect(&screen, &QScreen::availableGeometryChanged, this, [this](const QRect& area) {
            cachedWorkArea_ = area;
            postpone();
        });
        blocked_ = true;
    }
    if (!directed && (blocked_ || elapsed > .25)) {
        rules_.resumeAt(window_.pos());
        blocked_ = false;
    }
    const QRect workArea = cachedWorkArea_.isValid() ? cachedWorkArea_ : screen.availableGeometry();
    const QRectF bounds = movementBounds(window_, workArea);
    MotionSpace space{bounds, window_.size(), std::nullopt};
    if (!directed) {
        if (window_.width() > workArea.width() || window_.height() > workArea.height()) {
            rules_.recoverActivity(elapsed);
            return;
        }
        const QPoint cursor = QCursor::pos();
        if (workArea.contains(cursor)) {
            space.cursor = cursor;
        }
    }
    rules_.advance(elapsed, space);

    QPointF pos = rules_.position();
    if (!directed && softSeparationHook) {
        const QPointF half(window_.width() / 2.0, window_.height() / 2.0);
        const QPointF sep = softSeparationHook(pos + half);
        if (!sep.isNull()) {
            pos += sep * qMin(elapsed, 0.05);
            pos.setX(qBound(bounds.left(), pos.x(), bounds.right()));
            pos.setY(qBound(bounds.top(), pos.y(), bounds.bottom()));
        }
    }

    const QPointF vel = rules_.velocity();
    const int dir = facingHysteresis_.update(vel.x(), elapsed);
    if (facingUpdated) {
        facingUpdated(dir, std::hypot(vel.x(), vel.y()));
    }

    const QPoint position = pos.toPoint();
    if (position != window_.pos()) {
        window_.move(position);
    }
}

bool RandomMovement::eventFilter(QObject* watched, QEvent* event)
{
    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
        if (static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
            rules_.cancelDestination();
            mouseHeld_ = true;
            pressPosition_ = window_.pos();
            postpone();
        }
        break;
    case QEvent::MouseButtonRelease:
        if (static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
            mouseHeld_ = false;
            rules_.interacted((window_.pos() - pressPosition_).manhattanLength() >= QApplication::startDragDistance());
            postpone();
        }
        break;
    case QEvent::WindowDeactivate:
        if (mouseHeld_) {
            mouseHeld_ = false;
            postpone();
        }
        break;
    case QEvent::Hide:
        mouseHeld_ = false;
        targeting_ = false;
        rules_.cancelDestination();
        timer_.stop();
        break;
    case QEvent::Resize:
    case QEvent::WindowStateChange:
        rules_.cancelDestination();
        postpone();
        break;
    case QEvent::Show:
        postpone();
        break;
    default:
        break;
    }
    return QObject::eventFilter(watched, event);
}
