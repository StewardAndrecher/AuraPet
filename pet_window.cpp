#include "pet_window.h"
#include "pet_asset.h"

#include <QApplication>
#include <QBuffer>
#include <QDragEnterEvent>
#include <QHideEvent>
#include <QImageReader>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QScreen>
#include <QShowEvent>
#include <QTimer>
#include <QUrl>

#include <cmath>
#include <utility>

namespace {
// The pet is a desktop overlay, not an application window. On Windows the
// default top-level window registers a taskbar button (and an Alt+Tab entry)
// for every pet, so mark it as a tool window there. macOS keeps its existing
// window level/behavior untouched.
Qt::WindowFlags petWindowFlags()
{
    Qt::WindowFlags flags = Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint;
#ifdef Q_OS_WIN
    flags |= Qt::Tool;
#endif
    return flags;
}
} // namespace

PetWindow::PetWindow()
    : QWidget(nullptr, petWindowFlags())
{
#ifdef Q_OS_WIN
    // Showing pets at startup must not steal focus from the user's work.
    setAttribute(Qt::WA_ShowWithoutActivating);
#endif
    setAttribute(Qt::WA_TranslucentBackground);
    setAcceptDrops(true);
    setWindowTitle(QStringLiteral("AuraPet"));
    setFocusPolicy(Qt::StrongFocus);
    actionHold_.setSingleShot(true);
    connect(&actionHold_, &QTimer::timeout, this, &PetWindow::returnToIdle);
    bounceAnimation_.setDuration(630);
    bounceAnimation_.setStartValue(0.0);
    bounceAnimation_.setEndValue(1.0);
    connect(&bounceAnimation_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        bounceProgress_ = value.toDouble();
        update();
    });
    listenAckAnimation_.setDuration(220);
    listenAckAnimation_.setStartValue(0.0);
    listenAckAnimation_.setEndValue(1.0);
    connect(&listenAckAnimation_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        listenAckProgress_ = value.toDouble();
        update();
    });
    thinkingBreathTimer_.setInterval(33);
    connect(&thinkingBreathTimer_, &QTimer::timeout, this, [this] {
        thinkingBreathPhase_ += 0.095;
        if (thinkingBreathPhase_ > 6.283185307179586) {
            thinkingBreathPhase_ -= 6.283185307179586;
        }
        update();
    });
}

namespace {
QRect opaqueBounds(const QImage& img)
{
    if (img.isNull()) {
        return {};
    }
    const QImage rgba = (img.format() == QImage::Format_ARGB32 || img.format() == QImage::Format_ARGB32_Premultiplied)
        ? img
        : img.convertToFormat(QImage::Format_ARGB32);
    const int w = rgba.width();
    const int h = rgba.height();
    const int step = (qMax(w, h) > 320) ? 2 : 1;
    int minX = w, minY = h, maxX = -1, maxY = -1;
    for (int y = 0; y < h; y += step) {
        const QRgb* line = reinterpret_cast<const QRgb*>(rgba.constScanLine(y));
        for (int x = 0; x < w; x += step) {
            if (qAlpha(line[x]) >= 18) {
                if (x < minX) minX = x;
                if (x > maxX) maxX = x;
                if (y < minY) minY = y;
                if (y > maxY) maxY = y;
            }
        }
    }
    if (maxX < minX || maxY < minY) {
        return QRect(0, 0, w, h);
    }
    return QRect(minX, minY, qMin(w - minX, maxX - minX + step), qMin(h - minY, maxY - minY + step));
}

QRectF computeVisualNormRect(const QByteArray& sourceBytes, const QPixmap& firstFrame)
{
    const QImage firstImg = firstFrame.toImage();
    if (firstImg.isNull()) {
        return QRectF(0.0, 0.0, 1.0, 1.0);
    }
    const int baseW = qMax(1, firstImg.width());
    const int baseH = qMax(1, firstImg.height());
    QRect unionRect = opaqueBounds(firstImg);
    if (!sourceBytes.isEmpty()) {
        QBuffer buf;
        buf.setData(sourceBytes);
        if (buf.open(QIODevice::ReadOnly)) {
            QImageReader reader(&buf);
            const int count = reader.imageCount();
            if (count > 1) {
                const int samples = qMin(8, count);
                const int stride = qMax(1, count / samples);
                for (int i = 0; i < count; i += stride) {
                    if (reader.jumpToImage(i)) {
                        const QImage frame = reader.read();
                        if (!frame.isNull() && frame.size() == firstImg.size()) {
                            unionRect = unionRect.united(opaqueBounds(frame));
                        }
                    }
                }
            }
        }
    }
    if (unionRect.isEmpty()) {
        return QRectF(0.0, 0.0, 1.0, 1.0);
    }
    const double nx = qBound(0.0, double(unionRect.left()) / baseW, 0.92);
    const double ny = qBound(0.0, double(unionRect.top()) / baseH, 0.92);
    const double nw = qBound(0.08, double(unionRect.width()) / baseW, 1.0 - nx);
    const double nh = qBound(0.08, double(unionRect.height()) / baseH, 1.0 - ny);
    return QRectF(nx, ny, nw, nh);
}
} // namespace

void PetWindow::setAsset(PetAsset asset, int scalePercent)
{
    clearAction();
    bounceAnimation_.stop();
    bounceProgress_ = 1;
    listenAckAnimation_.stop();
    listenAckProgress_ = 1;
    setThinkingBreath(false);
    const QByteArray sourceBytes = asset.source;
    movie_ = std::move(asset.movie);
    firstFrame_ = std::move(asset.firstFrame);
    cachedIdleScaled_ = {};
    cachedIdlePixelSize_ = {};
    cachedIdleFrameNumber_ = -2;
    movieStarted_ = false;
    rawAssetSize_ = firstFrame_.deviceIndependentSize().toSize().expandedTo(QSize(1, 1));
    visualNormRect_ = computeVisualNormRect(sourceBytes, firstFrame_);
    scalePercent_ = qBound(50, scalePercent, 200);
    recomputeBaseSize(false);
    if (movie_) {
        connect(movie_.get(), &QMovie::frameChanged, this, [this] { update(); });
        if (isVisible()) {
            resumeAnimation();
        }
    }
    update();
}

void PetWindow::recomputeBaseSize(bool preserveFootAnchor)
{
    const QPointF oldAnchor = preserveFootAnchor ? visualAnchorGlobal() : QPointF{};
    QSize nextBase = rawAssetSize_.isValid() && !rawAssetSize_.isEmpty() ? rawAssetSize_ : QSize(160, 160);
    if (normalizeVisualSize_) {
        const double bodyW = qMax(16.0, nextBase.width() * visualNormRect_.width());
        const double bodyH = qMax(16.0, nextBase.height() * visualNormRect_.height());
        const double bodyMax = qMax(bodyW, bodyH);
        const double factor = qBound(0.30, double(targetVisualSizePx_) / bodyMax, 2.40);
        nextBase = QSize(qMax(1, qRound(nextBase.width() * factor)),
                         qMax(1, qRound(nextBase.height() * factor)));
        if (nextBase.width() > 440 || nextBase.height() > 440) {
            nextBase.scale(440, 440, Qt::KeepAspectRatio);
        }
    } else if (nextBase.width() > 360 || nextBase.height() > 360) {
        nextBase.scale(360, 360, Qt::KeepAspectRatio);
    }
    baseSize_ = nextBase.expandedTo(QSize(1, 1));
    cachedIdleScaled_ = {};
    cachedIdlePixelSize_ = {};
    if (preserveFootAnchor) {
        const QSize nextDisplay = (baseSize_ * (scalePercent_ / 100.0)).expandedTo(QSize(1, 1));
        const QRectF nextVis(visualNormRect_.x() * nextDisplay.width(),
                             visualNormRect_.y() * nextDisplay.height(),
                             visualNormRect_.width() * nextDisplay.width(),
                             visualNormRect_.height() * nextDisplay.height());
        const QPointF nextAnchorOffset(nextVis.center().x(), nextVis.bottom() - nextVis.height() * 0.12);
        placeAt((oldAnchor - nextAnchorOffset).toPoint());
    } else {
        placeAt(pos());
    }
}

void PetWindow::setVisualSizeNormalization(bool enabled, int targetVisualPx)
{
    const int clamped = qBound(100, targetVisualPx, 280);
    if (normalizeVisualSize_ == enabled && targetVisualSizePx_ == clamped) {
        return;
    }
    normalizeVisualSize_ = enabled;
    targetVisualSizePx_ = clamped;
    if (!firstFrame_.isNull()) {
        recomputeBaseSize(true);
    }
}

QRectF PetWindow::visualRectInWindow() const
{
    return QRectF(visualNormRect_.x() * width(),
                  visualNormRect_.y() * height(),
                  qMax(16.0, visualNormRect_.width() * width()),
                  qMax(16.0, visualNormRect_.height() * height()));
}

QSizeF PetWindow::visualSize() const
{
    return visualRectInWindow().size();
}

QPointF PetWindow::visualAnchorOffset() const
{
    const QRectF vis = visualRectInWindow();
    return QPointF(vis.center().x(), vis.bottom() - vis.height() * 0.12);
}

QPointF PetWindow::visualCenterOffset() const
{
    return visualRectInWindow().center();
}

void PetWindow::setScalePercent(int scalePercent)
{
    const QPointF oldAnchor = visualAnchorGlobal();
    scalePercent_ = qBound(50, scalePercent, 200);
    if (!firstFrame_.isNull()) {
        const QSize nextDisplay = (baseSize_ * (scalePercent_ / 100.0)).expandedTo(QSize(1, 1));
        const QRectF nextVis(visualNormRect_.x() * nextDisplay.width(),
                             visualNormRect_.y() * nextDisplay.height(),
                             visualNormRect_.width() * nextDisplay.width(),
                             visualNormRect_.height() * nextDisplay.height());
        const QPointF nextAnchorOffset(nextVis.center().x(), nextVis.bottom() - nextVis.height() * 0.12);
        placeAt((oldAnchor - nextAnchorOffset).toPoint());
    } else {
        placeAt(pos());
    }
}

int PetWindow::scalePercent() const
{
    return scalePercent_;
}

bool PetWindow::applyZoomKey(const QKeyEvent& event)
{
    if (event.modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)
        || (event.key() != Qt::Key_Plus && event.key() != Qt::Key_Minus)) {
        return false;
    }
    setScalePercent(scalePercent_ + (event.key() == Qt::Key_Plus ? 10 : -10));
    if (layoutChanged) {
        layoutChanged();
    }
    return true;
}

void PetWindow::keyPressEvent(QKeyEvent* event)
{
    if (keyPressed && keyPressed(*event)) {
        event->accept();
    } else if (!keyPressed && applyZoomKey(*event)) {
        event->accept();
    } else {
        QWidget::keyPressEvent(event);
    }
}

void PetWindow::setPrimaryOnly(bool enabled)
{
    primaryOnly_ = enabled;
    if (enabled) {
        moveToDisplay(QGuiApplication::primaryScreen());
    }
}

void PetWindow::moveToDisplay(const QScreen* target)
{
    if (primaryOnly_) {
        target = QGuiApplication::primaryScreen();
    }
    if (!target) {
        return;
    }
    const auto* old = QGuiApplication::screenAt(frameGeometry().center());
    const auto bounds = target->availableGeometry();
    const auto fractions = [](int point, int size, int origin, int extent) {
        return qBound(0.0, double(point - origin) / qMax(1, extent - size), 1.0);
    };
    QPoint position(bounds.bottomRight() + QPoint(1 - width(), 1 - height()));
    if (old) {
        const auto source = old->availableGeometry();
        position = bounds.topLeft() + QPoint(
            qRound(fractions(x(), width(), source.x(), source.width()) * qMax(0, bounds.width() - width())),
            qRound(fractions(y(), height(), source.y(), source.height()) * qMax(0, bounds.height() - height())));
    }
    placeOnDisplay(position, target, true);
}

void PetWindow::placeAt(const QPoint& position, bool snapToEdge)
{
    auto* screen = primaryOnly_ ? QGuiApplication::primaryScreen()
                              : QGuiApplication::screenAt(position + rect().center());
    if (!screen) {
        screen = QGuiApplication::screenAt(position);
    }
    placeOnDisplay(position, screen ? screen : QGuiApplication::primaryScreen(), snapToEdge);
}

void PetWindow::placeOnDisplay(const QPoint& position, const QScreen* screen, bool snapToEdge)
{
    QSize displaySize = (baseSize_ * (scalePercent_ / 100.0)).expandedTo(QSize(1, 1));
    if (!screen) {
        setFixedSize(displaySize);
        move(position);
        return;
    }

    const QRect bounds = screen->availableGeometry();
    if (displaySize.width() > bounds.width() || displaySize.height() > bounds.height()) {
        displaySize.scale(bounds.size(), Qt::KeepAspectRatio);
    }
    setFixedSize(displaySize.expandedTo(QSize(1, 1)));
    const int minX = bounds.left();
    const int minY = bounds.top();
    const int maxX = qMax(minX, bounds.right() - width() + 1);
    const int maxY = qMax(minY, bounds.bottom() - height() + 1);
    const auto fit = [snapToEdge](int value, int minimum, int maximum) {
        const int bounded = qBound(minimum, value, maximum);
        if (snapToEdge && bounded - minimum <= 18) {
            return minimum;
        }
        if (snapToEdge && maximum - bounded <= 18) {
            return maximum;
        }
        return bounded;
    };
    move(fit(position.x(), minX, maxX), fit(position.y(), minY, maxY));
}

void PetWindow::setClickThrough(bool enabled)
{
    if (windowFlags().testFlag(Qt::WindowTransparentForInput) == enabled) {
        return;
    }
    const bool visible = isVisible();
    const QPoint position = pos();
    setProperty("auraTransientHide", true);
    setWindowFlag(Qt::WindowTransparentForInput, enabled);
    placeAt(position);
    if (visible) {
        show();
    }
    setProperty("auraTransientHide", false);
}

void PetWindow::setAlwaysOnTop(bool enabled)
{
    alwaysOnTop_ = enabled;
    if (windowFlags().testFlag(Qt::WindowStaysOnTopHint) == enabled) {
        return;
    }
    const bool visible = isVisible();
    const QPoint position = pos();
    setProperty("auraTransientHide", true);
    setWindowFlag(Qt::WindowStaysOnTopHint, enabled);
    placeAt(position);
    if (visible) {
        show();
    }
    setProperty("auraTransientHide", false);
}

void PetWindow::setAimLean(qreal degrees)
{
    if (qAbs(aimLean_ - degrees) > .04 || (degrees == 0 && aimLean_ != 0)) {
        aimLean_ = degrees;
        update();
    }
}

void PetWindow::setTransitPose(qreal leanDegrees, qreal scaleX, qreal scaleY)
{
    if (qAbs(transitLean_ - leanDegrees) > .02
        || qAbs(transitScaleX_ - scaleX) > .002
        || qAbs(transitScaleY_ - scaleY) > .002) {
        transitLean_ = leanDegrees;
        transitScaleX_ = scaleX;
        transitScaleY_ = scaleY;
        update();
    }
}

void PetWindow::resetTransitPose()
{
    if (transitLean_ != 0 || transitScaleX_ != 1.0 || transitScaleY_ != 1.0) {
        transitLean_ = 0;
        transitScaleX_ = 1.0;
        transitScaleY_ = 1.0;
        update();
    }
}

void PetWindow::playBounce()
{
    bounceAnimation_.stop();
    bounceAnimation_.start();
}

void PetWindow::playListenAck()
{
    if (!isVisible()) {
        return;
    }
    listenAckAnimation_.stop();
    listenAckProgress_ = 0.0;
    listenAckAnimation_.start();
}

void PetWindow::setThinkingBreath(bool active)
{
    if (thinkingBreathActive_ == active) {
        return;
    }
    thinkingBreathActive_ = active;
    if (active && isVisible()) {
        thinkingBreathPhase_ = 0.0;
        thinkingBreathTimer_.start();
    } else {
        thinkingBreathTimer_.stop();
        thinkingBreathPhase_ = 0.0;
    }
    update();
}

void PetWindow::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    const bool hasTransitPose = !qFuzzyIsNull(transitLean_)
        || !qFuzzyCompare(transitScaleX_, 1.0)
        || !qFuzzyCompare(transitScaleY_, 1.0);
    const bool hasListenMotion = listenAckProgress_ < 1.0 || thinkingBreathActive_;
    if (!qFuzzyIsNull(aimLean_) || bounceProgress_ < 1 || hasTransitPose || hasListenMotion) {
        painter.fillRect(rect(), Qt::transparent);
        const QPointF pivot = (hasTransitPose || hasListenMotion)
            ? QPointF(rect().center().x(), rect().bottom() - height() * 0.10)
            : QPointF(rect().center());
        const double pulse = bounceProgress_ < 1 ? std::sin(bounceProgress_ * 3.141592653589793) : 0.0;
        const double ackPulse = listenAckProgress_ < 1 ? std::sin(listenAckProgress_ * 3.141592653589793) : 0.0;
        const double breathWave = thinkingBreathActive_ ? std::sin(thinkingBreathPhase_) : 0.0;
        const double tilt = aimLean_ + transitLean_ + pulse * 12 * std::sin(bounceProgress_ * 8)
            + ackPulse * 2.6 + breathWave * 1.1;
        const double liftY = -qMin(12.0, height() * .08) * pulse - qMin(5.0, height() * .032) * ackPulse;
        painter.translate(pivot + QPointF(2 * pulse, liftY));
        painter.rotate(tilt);
        const double breathScaleY = 1.0 + breathWave * 0.016 + ackPulse * 0.022;
        const double breathScaleX = 1.0 - breathWave * 0.008 - ackPulse * 0.010;
        const double maxAxisScale = qMax(1.0, qMax(double(transitScaleX_) * breathScaleX, double(transitScaleY_) * breathScaleY));
        const double clearance = (1 - .006 * qAbs(tilt)) / maxAxisScale;
        painter.scale(clearance * transitScaleX_ * breathScaleX,
                      clearance * transitScaleY_ * breathScaleY * (1 - pulse * .035));
        painter.translate(-pivot);
    }
    if (!actionFrame_.isNull()) {
        const auto moving = actionMovie_ ? actionMovie_->currentPixmap() : QPixmap{};
        const auto frame = moving.isNull() ? actionFrame_ : moving;
        const auto fit = frame.size().scaled(size(), Qt::KeepAspectRatio).expandedTo(QSize(1, 1));
        painter.fillRect(rect(), Qt::transparent);
        painter.drawPixmap(QRect((width() - fit.width()) / 2, height() - fit.height(), fit.width(), fit.height()), frame);
        return;
    }
    const int frameIndex = movie_ ? movie_->currentFrameNumber() : -1;
    const qreal dpr = qMax(1.0, devicePixelRatioF());
    const QSize targetPixels = (QSizeF(size()) * dpr).toSize().expandedTo(QSize(1, 1));
    if (cachedIdleScaled_.isNull() || cachedIdleFrameNumber_ != frameIndex || cachedIdlePixelSize_ != targetPixels) {
        const QPixmap current = movie_ ? movie_->currentPixmap() : firstFrame_;
        const QPixmap& source = current.isNull() ? firstFrame_ : current;
        if (!source.isNull()) {
            if (source.size() == targetPixels) {
                cachedIdleScaled_ = source;
            } else if (source.size() != firstFrame_.size() && !firstFrame_.isNull()) {
                cachedIdleScaled_ = source.scaled(targetPixels, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            } else {
                cachedIdleScaled_ = source.scaled(targetPixels, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            }
            cachedIdleScaled_.setDevicePixelRatio(dpr);
            cachedIdleFrameNumber_ = frameIndex;
            cachedIdlePixelSize_ = targetPixels;
        }
    }
    if (!cachedIdleScaled_.isNull()) {
        const QSize drawSize = cachedIdleScaled_.deviceIndependentSize().toSize();
        if (drawSize != size()) {
            painter.fillRect(rect(), Qt::transparent);
            painter.drawPixmap(QRect((width() - drawSize.width()) / 2, height() - drawSize.height(),
                                     drawSize.width(), drawSize.height()),
                               cachedIdleScaled_);
        } else {
            painter.drawPixmap(rect(), cachedIdleScaled_);
        }
    }
}

void PetWindow::playAction(PetAsset asset, int stillDurationMs)
{
    clearAction();
    actionFrame_ = std::move(asset.firstFrame);
    if (movie_ && movie_->state() == QMovie::Running) {
        movie_->setPaused(true);
    }
    if (asset.movie && asset.movie->frameCount() != 1) {
        actionMovie_ = std::move(asset.movie);
        const QPointer<QMovie> source = actionMovie_.get();
        const auto finish = [this, source] {
            QTimer::singleShot(0, this, [this, source] {
                if (source && actionMovie_.get() == source.data()) {
                    returnToIdle();
                }
            });
        };
        connect(actionMovie_.get(), &QMovie::frameChanged, this, [this, finish](int frame) {
            if (frame == 0 && precedingActionFrame_ > 0) {
                finish();
            }
            precedingActionFrame_ = frame;
            update();
        });
        connect(actionMovie_.get(), &QMovie::finished, this, finish);
        connect(actionMovie_.get(), &QMovie::error, this, finish);
    } else {
        holdRemaining_ = qMax(1, stillDurationMs);
    }
    if (isVisible()) {
        resumeAction();
    }
    update();
}

void PetWindow::resumeAction()
{
    if (actionMovie_) {
        if (actionMovie_->state() == QMovie::Paused) {
            actionMovie_->setPaused(false);
        } else if (actionMovie_->state() == QMovie::NotRunning) {
            actionMovie_->start();
        }
    } else if (holdRemaining_ > 0) {
        actionHold_.start(holdRemaining_);
    }
}

void PetWindow::clearAction()
{
    actionHold_.stop();
    actionMovie_.reset();
    actionFrame_ = {};
    holdRemaining_ = 0;
    precedingActionFrame_ = -1;
}

void PetWindow::returnToIdle()
{
    clearAction();
    if (isVisible()) {
        resumeAnimation();
    }
    update();
}

void PetWindow::resumeAnimation()
{
    if (!movie_) {
        return;
    }
    if (!movieStarted_) {
        movie_->start();
        movieStarted_ = true;
    } else if (movie_->state() == QMovie::Paused) {
        movie_->setPaused(false);
    }
}

void PetWindow::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (actionFrame_.isNull()) {
        resumeAnimation();
    } else {
        resumeAction();
    }
}

void PetWindow::hideEvent(QHideEvent* event)
{
    const bool wasDragging = dragMoved_;
    dragMoved_ = false;
    suppressClickRelease_ = false;
    transitLean_ = 0;
    transitScaleX_ = 1.0;
    transitScaleY_ = 1.0;
    bounceAnimation_.stop();
    bounceProgress_ = 1;
    listenAckAnimation_.stop();
    listenAckProgress_ = 1;
    thinkingBreathTimer_.stop();
    thinkingBreathActive_ = false;
    thinkingBreathPhase_ = 0;
    if (wasDragging && dragStateChanged) {
        dragStateChanged(false);
    }
    if (movie_ && movie_->state() == QMovie::Running) {
        movie_->setPaused(true);
    }
    if (actionMovie_ && actionMovie_->state() == QMovie::Running) {
        actionMovie_->setPaused(true);
    }
    if (actionHold_.isActive()) {
        holdRemaining_ = qMax(1, actionHold_.remainingTime());
        actionHold_.stop();
    }
    QWidget::hideEvent(event);
}

void PetWindow::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        dragOffset_ = event->globalPosition().toPoint() - frameGeometry().topLeft();
        dragMoved_ = false;
        suppressClickRelease_ = false;
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void PetWindow::mouseMoveEvent(QMouseEvent* event)
{
    if (event->buttons().testFlag(Qt::LeftButton)) {
        const QPoint target = event->globalPosition().toPoint() - dragOffset_;
        if (dragMoved_ || (target - pos()).manhattanLength() >= QApplication::startDragDistance()) {
            const bool started = !dragMoved_;
            dragMoved_ = true;
            if (started && dragStateChanged) {
                dragStateChanged(true);
            }
            const QPoint before = pos();
            if (primaryOnly_) {
                placeAt(target);
            } else {
                move(target);
            }
            const QPoint delta = pos() - before;
            if (!delta.isNull() && draggedBy) {
                draggedBy(delta);
            }
        }
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void PetWindow::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && doubleClickRequested) {
        const bool wasDragging = dragMoved_;
        suppressClickRelease_ = true;
        dragMoved_ = false;
        if (wasDragging && dragStateChanged) {
            dragStateChanged(false);
        }
        dragOffset_ = event->globalPosition().toPoint() - frameGeometry().topLeft();
        doubleClickRequested();
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void PetWindow::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        if (dragMoved_) {
            dragMoved_ = false;
            if (dragStateChanged) {
                dragStateChanged(false);
            }
            placeAt(pos(), true);
            if (layoutChanged) {
                layoutChanged();
            }
        } else if (!suppressClickRelease_ && clickRequested) {
            clickRequested();
        }
        suppressClickRelease_ = false;
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void PetWindow::dragEnterEvent(QDragEnterEvent* event)
{
    const auto urls = event->mimeData()->urls();
    if (urls.size() == 1 && urls.constFirst().isLocalFile()
        && event->possibleActions().testFlag(Qt::CopyAction)) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
    }
}

void PetWindow::dropEvent(QDropEvent* event)
{
    const auto urls = event->mimeData()->urls();
    if (importFile && urls.size() == 1 && urls.constFirst().isLocalFile()
        && event->possibleActions().testFlag(Qt::CopyAction)) {
        const QString path = urls.constFirst().toLocalFile();
        event->setDropAction(Qt::CopyAction);
        event->accept();
        // End the native drag before opening the import dialog.
        QTimer::singleShot(0, this, [this, path] { importFile(path); });
    }
}
