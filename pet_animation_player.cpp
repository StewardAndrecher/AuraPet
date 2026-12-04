#include "pet_animation_player.h"
#include "runtime_profile.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QImageReader>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QThread>
#include <QThreadPool>
#include <QWaitCondition>
#include <QtConcurrentRun>

#include <deque>
#include <utility>

namespace {
QThreadPool* animationDecodePool()
{
    static QThreadPool* pool = [] {
        auto* p = new QThreadPool;
        p->setMaxThreadCount(RuntimeProfile::animationDecodeThreads());
        p->setThreadPriority(QThread::LowPriority);
        p->setExpiryTimeout(30000);
        return p;
    }();
    return pool;
}

int normalizeGifDelay(int rawMs)
{
    // Standard GIF89a browser/OS rule: 0ms or 10ms (0-1 centisecond) defaults to 100ms;
    // clamp valid fast frames to >= 16ms (~60fps ceiling) to prevent timer spin.
    if (rawMs <= 10) {
        return 100;
    }
    return qBound(16, rawMs, 10000);
}

QImage scaleFrameForDisplay(const QImage& frame, const QSize& targetPixels,
                            const QSize& rawFirstSize, bool keepAspectRatio)
{
    if (frame.isNull() || targetPixels.isEmpty()) {
        return {};
    }
    QImage scaled;
    if (frame.size() == targetPixels) {
        scaled = frame;
    } else {
        const Qt::AspectRatioMode mode =
            (keepAspectRatio || (!rawFirstSize.isEmpty() && frame.size() != rawFirstSize))
                ? Qt::KeepAspectRatio
                : Qt::IgnoreAspectRatio;
        scaled = frame.scaled(targetPixels, mode, Qt::SmoothTransformation);
    }
    if (scaled.format() != QImage::Format_ARGB32_Premultiplied) {
        scaled = scaled.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    }
    return scaled;
}

bool isAnimatedGifBytes(const QByteArray& bytes)
{
    if (bytes.size() < 14 || !(bytes.startsWith("GIF87a") || bytes.startsWith("GIF89a"))) {
        return false;
    }
    QBuffer buf;
    buf.setData(bytes);
    if (!buf.open(QIODevice::ReadOnly)) {
        return false;
    }
    QImageReader reader(&buf, "gif");
    const int count = reader.imageCount();
    if (count > 1) {
        return true;
    }
    if (count == 1) {
        return false;
    }
    // Some GIF encoders don't report imageCount without scanning; probe 2 frames quickly
    if (reader.read().isNull()) {
        return false;
    }
    return reader.canRead() && !reader.read().isNull();
}
} // namespace

struct PetAnimationPlayer::StreamingBuffer {
    struct Entry {
        QImage image;
        int delayMs = 80;
        bool isLastOfLoop = false;
    };

    QMutex mutex;
    QWaitCondition notFull;
    std::deque<Entry> queue;
    bool finished = false;
    bool canceled = false;
    qreal dpr = 1.0;

    void cancel()
    {
        QMutexLocker lock(&mutex);
        canceled = true;
        queue.clear();
        notFull.wakeAll();
    }
};

PetAnimationPlayer::PetAnimationPlayer(QObject* parent)
    : QObject(parent)
{
    frameTimer_.setSingleShot(true);
    frameTimer_.setTimerType(Qt::PreciseTimer);
    connect(&frameTimer_, &QTimer::timeout, this, &PetAnimationPlayer::onFrameTimer);
}

PetAnimationPlayer::~PetAnimationPlayer()
{
    clear();
}

void PetAnimationPlayer::cancelDecode()
{
    ++decodeGen_;
    if (cancelFlag_) {
        cancelFlag_->store(true, std::memory_order_release);
        cancelFlag_.reset();
    }
    if (stream_) {
        stream_->cancel();
        stream_.reset();
    }
    pendingSwapFrames_.clear();
    swapInProgress_ = false;
}

void PetAnimationPlayer::clear()
{
    frameTimer_.stop();
    cancelDecode();
    sourceBytes_.clear();
    firstFrame_ = {};
    rawFirstSize_ = {};
    targetPixels_ = {};
    frames_.clear();
    currentIndex_ = 0;
    animated_ = false;
    running_ = false;
    paused_ = false;
    allFramesLoaded_ = false;
}

void PetAnimationPlayer::load(QByteArray sourceBytes, const QPixmap& firstFrame,
                              QSize targetPixels, qreal dpr, bool keepAspectRatio, bool loop)
{
    clear();
    sourceBytes_ = std::move(sourceBytes);
    firstFrame_ = firstFrame;
    rawFirstSize_ = firstFrame_.size();
    targetPixels_ = targetPixels.expandedTo(QSize(1, 1));
    dpr_ = qMax(1.0, dpr);
    keepAspectRatio_ = keepAspectRatio;
    loop_ = loop;
    animated_ = isAnimatedGifBytes(sourceBytes_);

    // Seed frame 0 immediately so paintEvent never shows a blank frame while background decoding runs
    if (!firstFrame_.isNull()) {
        FrameSlot slot;
        if (firstFrame_.size() == targetPixels_ && qFuzzyCompare(firstFrame_.devicePixelRatio(), dpr_)) {
            slot.pixmap = firstFrame_;
        } else {
            const QImage firstImg = firstFrame_.toImage();
            QImage scaled = scaleFrameForDisplay(firstImg, targetPixels_, rawFirstSize_, keepAspectRatio_);
            if (!scaled.isNull()) {
                slot.image = scaled;
                slot.pixmap = QPixmap::fromImage(scaled, Qt::NoFormatConversion);
                slot.pixmap.setDevicePixelRatio(dpr_);
            } else {
                slot.pixmap = firstFrame_;
            }
        }
        slot.delayMs = 80;
        frames_.append(std::move(slot));
    }

    if (animated_) {
        startDecode(targetPixels_, dpr_, false);
    } else {
        allFramesLoaded_ = true;
    }
}

void PetAnimationPlayer::setTargetPixels(QSize targetPixels, qreal dpr)
{
    const QSize clamped = targetPixels.expandedTo(QSize(1, 1));
    const qreal clampedDpr = qMax(1.0, dpr);
    if (clamped == targetPixels_ && qFuzzyCompare(clampedDpr, dpr_)) {
        return;
    }
    if (swapInProgress_ && clamped == pendingSwapPixels_ && qFuzzyCompare(clampedDpr, pendingSwapDpr_)) {
        return;
    }
    if (!animated_) {
        targetPixels_ = clamped;
        dpr_ = clampedDpr;
        frames_.clear();
        if (!firstFrame_.isNull()) {
            FrameSlot slot;
            QImage scaled = scaleFrameForDisplay(firstFrame_.toImage(), targetPixels_, rawFirstSize_, keepAspectRatio_);
            if (!scaled.isNull()) {
                slot.image = scaled;
                slot.pixmap = QPixmap::fromImage(scaled, Qt::NoFormatConversion);
                slot.pixmap.setDevicePixelRatio(dpr_);
            } else {
                slot.pixmap = firstFrame_;
            }
            frames_.append(std::move(slot));
        }
        emit frameReady();
        return;
    }
    // Keep current frames playing seamlessly while background worker decodes at the new DPI/size
    startDecode(clamped, clampedDpr, !frames_.isEmpty());
}

void PetAnimationPlayer::start()
{
    if (!animated_) {
        return;
    }
    running_ = true;
    paused_ = false;
    paceClock_.restart();
    nextDueMs_ = 0;
    scheduleNextFrame();
}

void PetAnimationPlayer::setPaused(bool paused)
{
    if (paused_ == paused) {
        return;
    }
    paused_ = paused;
    if (paused_) {
        frameTimer_.stop();
    } else if (running_ && animated_) {
        paceClock_.restart();
        nextDueMs_ = 0;
        scheduleNextFrame();
    }
}

QPixmap PetAnimationPlayer::currentPixmap()
{
    if (frames_.isEmpty()) {
        return firstFrame_;
    }
    const int idx = qBound(0, currentIndex_, static_cast<int>(frames_.size()) - 1);
    auto& slot = frames_[idx];
    if (slot.pixmap.isNull() && !slot.image.isNull()) {
        slot.pixmap = QPixmap::fromImage(slot.image, Qt::NoFormatConversion);
        slot.pixmap.setDevicePixelRatio(dpr_);
        slot.image = {}; // Release CPU QImage copy once uploaded to QPixmap
    }
    return slot.pixmap.isNull() ? firstFrame_ : slot.pixmap;
}

void PetAnimationPlayer::startDecode(QSize targetPixels, qreal dpr, bool seamlessSwap)
{
    cancelDecode();
    const quint64 gen = ++decodeGen_;
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    cancelFlag_ = cancel;

    if (seamlessSwap) {
        swapInProgress_ = true;
        pendingSwapPixels_ = targetPixels;
        pendingSwapDpr_ = dpr;
        pendingSwapFrames_.clear();
    } else {
        targetPixels_ = targetPixels;
        dpr_ = dpr;
        allFramesLoaded_ = false;
    }

    const QByteArray bytes = sourceBytes_;
    const QSize rawFirst = rawFirstSize_;
    const bool keepAspect = keepAspectRatio_;
    const bool loop = loop_;
    const qint64 frameBytes = qMax<qint64>(1, qint64(targetPixels.width()) * qint64(targetPixels.height()) * 4LL);
    const qint64 cacheBudgetBytes = RuntimeProfile::gifCacheBudgetBytes();
    const int maxFullFrames = static_cast<int>(qBound(
        qint64(12),
        cacheBudgetBytes / frameBytes,
        qint64(RuntimeProfile::gifMaxFullCachedFrames())));
    const int ringCap = RuntimeProfile::gifStreamRingCapacity();
    const QPointer<PetAnimationPlayer> guard(this);

    (void)QtConcurrent::run(animationDecodePool(), [guard, gen, cancel, bytes, targetPixels, dpr,
                                                    rawFirst, keepAspect, loop, seamlessSwap,
                                                    maxFullFrames, ringCap]() {
        struct DecodedBatchItem {
            QImage image;
            int delayMs = 80;
        };

        QBuffer buf;
        buf.setData(bytes);
        if (!buf.open(QIODevice::ReadOnly)) {
            return;
        }
        QImageReader reader(&buf, "gif");

        // Probe whether full display-resolution frame cache fits comfortably within budget
        const int declaredCount = reader.imageCount();
        const bool useStreaming = (declaredCount > maxFullFrames);

        if (!useStreaming) {
            QVector<DecodedBatchItem> batch;
            batch.reserve(8);
            int totalRead = 0;
            bool overflowed = false;

            auto flushBatch = [&](bool isFirstBatch, bool isFinal) {
                if (cancel->load(std::memory_order_acquire) || (batch.isEmpty() && !isFinal)) {
                    return;
                }
                QCoreApplication* app = QCoreApplication::instance();
                if (!app) {
                    return;
                }
                auto payload = std::move(batch);
                batch.clear();
                QMetaObject::invokeMethod(app, [guard, gen, seamlessSwap, targetPixels, dpr,
                                                isFirstBatch, isFinal, payload = std::move(payload)]() mutable {
                    if (!guard || guard->decodeGen_ != gen) {
                        return;
                    }
                    auto& dest = seamlessSwap ? guard->pendingSwapFrames_ : guard->frames_;
                    if (!seamlessSwap && isFirstBatch) {
                        dest.clear();
                    }
                    for (auto& item : payload) {
                        FrameSlot slot;
                        slot.image = std::move(item.image);
                        slot.delayMs = item.delayMs;
                        dest.append(std::move(slot));
                    }
                    if (isFinal) {
                        if (seamlessSwap) {
                            if (!guard->pendingSwapFrames_.isEmpty()) {
                                guard->frames_ = std::move(guard->pendingSwapFrames_);
                                guard->targetPixels_ = targetPixels;
                                guard->dpr_ = dpr;
                                guard->currentIndex_ = guard->currentIndex_ % static_cast<int>(guard->frames_.size());
                            }
                            guard->pendingSwapFrames_.clear();
                            guard->swapInProgress_ = false;
                        }
                        guard->allFramesLoaded_ = true;
                        if (guard->frames_.size() <= 1) {
                            guard->animated_ = false;
                            guard->frameTimer_.stop();
                        } else if (!seamlessSwap && guard->running_ && !guard->paused_ && !guard->frameTimer_.isActive()) {
                            guard->scheduleNextFrame();
                        }
                        emit guard->frameReady();
                    } else if (!seamlessSwap && guard->running_ && !guard->paused_ && !guard->frameTimer_.isActive()
                               && guard->frames_.size() > 1) {
                        guard->scheduleNextFrame();
                    }
                }, Qt::QueuedConnection);
            };

            bool firstBatch = true;
            while (!cancel->load(std::memory_order_acquire)) {
                QImage frame = reader.read();
                if (frame.isNull()) {
                    break;
                }
                const int delayMs = normalizeGifDelay(reader.nextImageDelay());
                QImage scaled = scaleFrameForDisplay(frame, targetPixels, rawFirst, keepAspect);
                if (scaled.isNull()) {
                    continue;
                }
                batch.append({std::move(scaled), delayMs});
                ++totalRead;
                if (totalRead > maxFullFrames) {
                    overflowed = true;
                    break;
                }
                // Deliver early frames progressively so animation begins immediately without lag
                if (!seamlessSwap && batch.size() >= (firstBatch ? 3 : 6)) {
                    flushBatch(firstBatch, false);
                    firstBatch = false;
                }
            }
            if (!overflowed) {
                flushBatch(firstBatch, true);
                return;
            }
        }

        // Giant GIF fallback (> 96 MiB even at display size): run a bounded background lookahead ring buffer
        auto streamBuf = std::make_shared<StreamingBuffer>();
        streamBuf->dpr = dpr;
        if (QCoreApplication* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [guard, gen, streamBuf, targetPixels, dpr]() {
                if (!guard || guard->decodeGen_ != gen) {
                    return;
                }
                guard->stream_ = streamBuf;
                guard->targetPixels_ = targetPixels;
                guard->dpr_ = dpr;
                guard->swapInProgress_ = false;
                guard->pendingSwapFrames_.clear();
                guard->allFramesLoaded_ = false;
                if (guard->running_ && !guard->paused_ && !guard->frameTimer_.isActive()) {
                    guard->scheduleNextFrame();
                }
            }, Qt::QueuedConnection);
        }

        while (!cancel->load(std::memory_order_acquire)) {
            QBuffer streamIo;
            streamIo.setData(bytes);
            if (!streamIo.open(QIODevice::ReadOnly)) {
                break;
            }
            QImageReader streamReader(&streamIo, "gif");
            int producedInPass = 0;
            while (!cancel->load(std::memory_order_acquire)) {
                QImage frame = streamReader.read();
                if (frame.isNull()) {
                    break;
                }
                const int delayMs = normalizeGifDelay(streamReader.nextImageDelay());
                QImage scaled = scaleFrameForDisplay(frame, targetPixels, rawFirst, keepAspect);
                if (scaled.isNull()) {
                    continue;
                }
                ++producedInPass;
                QMutexLocker lock(&streamBuf->mutex);
                while (!streamBuf->canceled && !cancel->load(std::memory_order_acquire)
                       && static_cast<int>(streamBuf->queue.size()) >= ringCap) {
                    streamBuf->notFull.wait(&streamBuf->mutex, 100);
                }
                if (streamBuf->canceled || cancel->load(std::memory_order_acquire)) {
                    return;
                }
                streamBuf->queue.push_back({std::move(scaled), delayMs, false});
            }
            if (producedInPass == 0 || !loop) {
                QMutexLocker lock(&streamBuf->mutex);
                if (!streamBuf->queue.empty()) {
                    streamBuf->queue.back().isLastOfLoop = true;
                }
                streamBuf->finished = true;
                break;
            }
        }
    });
}

void PetAnimationPlayer::scheduleNextFrame()
{
    if (!running_ || paused_ || !animated_) {
        return;
    }
    int delayMs = 80;
    if (!frames_.isEmpty()) {
        const int idx = qBound(0, currentIndex_, static_cast<int>(frames_.size()) - 1);
        delayMs = frames_[idx].delayMs;
    }
    const qint64 nowMs = paceClock_.elapsed();
    if (nextDueMs_ <= 0 || nowMs - nextDueMs_ > delayMs * 2) {
        nextDueMs_ = nowMs + delayMs;
    } else {
        nextDueMs_ += delayMs;
    }
    const int waitMs = static_cast<int>(qMax<qint64>(4, nextDueMs_ - nowMs));
    frameTimer_.start(waitMs);
}

void PetAnimationPlayer::onFrameTimer()
{
    if (!running_ || paused_ || !animated_) {
        return;
    }

    if (stream_) {
        StreamingBuffer::Entry next;
        bool hasEntry = false;
        bool streamDone = false;
        {
            QMutexLocker lock(&stream_->mutex);
            if (!stream_->queue.empty()) {
                next = std::move(stream_->queue.front());
                stream_->queue.pop_front();
                hasEntry = true;
                stream_->notFull.wakeOne();
            } else {
                streamDone = stream_->finished;
            }
        }
        if (hasEntry) {
            FrameSlot slot;
            slot.image = std::move(next.image);
            slot.delayMs = next.delayMs;
            frames_.resize(1);
            frames_[0] = std::move(slot);
            currentIndex_ = 0;
            emit frameReady();
            if (!loop_ && next.isLastOfLoop) {
                running_ = false;
                emit finished();
                return;
            }
            scheduleNextFrame();
            return;
        }
        if (streamDone && !loop_) {
            running_ = false;
            emit finished();
            return;
        }
        // Lookahead still decoding next frame: retry shortly without blocking UI
        frameTimer_.start(16);
        return;
    }

    const int count = static_cast<int>(frames_.size());
    if (count <= 1) {
        if (allFramesLoaded_) {
            if (!loop_) {
                running_ = false;
                emit finished();
            }
            return;
        }
        frameTimer_.start(16);
        return;
    }

    const int nextIndex = currentIndex_ + 1;
    if (nextIndex >= count) {
        if (!allFramesLoaded_) {
            // Still streaming first loop from background decoder: hold briefly until next batch arrives
            frameTimer_.start(16);
            return;
        }
        if (!loop_) {
            running_ = false;
            emit finished();
            return;
        }
        currentIndex_ = 0;
    } else {
        currentIndex_ = nextIndex;
    }
    emit frameReady();
    scheduleNextFrame();
}
