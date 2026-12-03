#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QPixmap>
#include <QSize>
#include <QTimer>
#include <QVector>

#include <atomic>
#include <memory>

// Decoupled off-main-thread GIF/animation decoder and drift-compensated frame player.
// All LZW decoding, disposal compositing, and smooth DPI scaling run on a low-priority
// background thread so PetWindow::paintEvent only blits pre-scaled premultiplied pixmaps.
class PetAnimationPlayer : public QObject {
    Q_OBJECT

public:
    explicit PetAnimationPlayer(QObject* parent = nullptr);
    ~PetAnimationPlayer() override;

    void load(QByteArray sourceBytes, const QPixmap& firstFrame,
              QSize targetPixels, qreal dpr, bool keepAspectRatio, bool loop);
    void setTargetPixels(QSize targetPixels, qreal dpr);
    void start();
    void setPaused(bool paused);
    void clear();

    bool isAnimated() const { return animated_; }
    bool isRunning() const { return running_ && !paused_; }
    int frameCount() const { return static_cast<int>(frames_.size()); }
    int currentFrameIndex() const { return currentIndex_; }
    QPixmap currentPixmap();

signals:
    void frameReady();
    void finished();

private:
    struct FrameSlot {
        QImage image;
        QPixmap pixmap;
        int delayMs = 80;
    };

    struct StreamingBuffer;

    void cancelDecode();
    void startDecode(QSize targetPixels, qreal dpr, bool seamlessSwap);
    void scheduleNextFrame();
    void onFrameTimer();

    QByteArray sourceBytes_;
    QPixmap firstFrame_;
    QSize rawFirstSize_;
    QSize targetPixels_;
    qreal dpr_ = 1.0;
    bool keepAspectRatio_ = false;
    bool loop_ = true;
    bool animated_ = false;
    bool running_ = false;
    bool paused_ = false;
    bool allFramesLoaded_ = false;

    QVector<FrameSlot> frames_;
    int currentIndex_ = 0;

    // Seamless resize swap buffer: keeps current frames playing while new resolution decodes
    QVector<FrameSlot> pendingSwapFrames_;
    bool swapInProgress_ = false;
    QSize pendingSwapPixels_;
    qreal pendingSwapDpr_ = 1.0;

    std::shared_ptr<StreamingBuffer> stream_;
    std::shared_ptr<std::atomic<bool>> cancelFlag_;
    quint64 decodeGen_ = 0;

    QTimer frameTimer_;
    QElapsedTimer paceClock_;
    qint64 nextDueMs_ = 0;
};
