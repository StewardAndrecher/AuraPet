#include "pet_chat_overlay.h"
#include "chat_session.h"
#include "speech_bubble.h"
#include "speech_playback.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCursor>
#include <QEvent>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLinearGradient>
#include <QPainter>
#include <QPlainTextEdit>
#include <QScreen>
#include <QTextDocument>
#include <QTextLayout>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWidget>
#include <cmath>
#include <utility>

namespace {
constexpr auto floatingPanel = Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint;
constexpr int gap = 8;
constexpr int inputHorizontalPadding = 8;
constexpr int inputVerticalPadding = 5;
constexpr int documentMargin = 2;
constexpr int stopButtonSize = 20;
constexpr int stopButtonSpacing = 4;

QRect desktopArea(const QWidget& pet)
{
    return pet.screen() ? pet.screen()->availableGeometry() : pet.frameGeometry().adjusted(-360, -220, 360, 180);
}

QPoint boundedPanel(const QRect& area, const QSize& size, int centerX, int preferredY)
{
    return QPoint(qBound(area.left(), centerX - size.width() / 2, qMax(area.left(), area.right() + 1 - size.width())),
                  qBound(area.top(), preferredY, qMax(area.top(), area.bottom() + 1 - size.height())));
}

class ComposerSurface : public QWidget {
public:
    explicit ComposerSurface(QWidget* parent) : QWidget(parent)
    {
        pulseTimer_.setInterval(33);
        connect(&pulseTimer_, &QTimer::timeout, this, [this] {
            pulsePhase_ += 0.11;
            if (pulsePhase_ > 6.283185307179586) {
                pulsePhase_ -= 6.283185307179586;
            }
            update();
        });
    }

    void setWaiting(bool waiting)
    {
        if (waiting_ == waiting) {
            return;
        }
        waiting_ = waiting;
        if (waiting_) {
            pulsePhase_ = 0.0;
            pulseTimer_.start();
        } else {
            pulseTimer_.stop();
            pulsePhase_ = 0.0;
        }
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const auto colors = QApplication::palette();
        const bool dark = colors.color(QPalette::Window).lightness() < 128;
        const QRectF box = QRectF(rect()).adjusted(0.75, 0.75, -0.75, -0.75);

        painter.setPen(Qt::NoPen);
        painter.setBrush(colors.color(QPalette::Base));
        painter.drawRoundedRect(box, 11, 11);

        if (waiting_) {
            const double wave = 0.5 + 0.5 * std::sin(pulsePhase_);
            const qreal shift = 0.5 + 0.5 * std::cos(pulsePhase_ * 0.7);
            QLinearGradient glow(QPointF(box.left() + box.width() * shift * 0.35, box.top()),
                                 QPointF(box.right() - box.width() * (1.0 - shift) * 0.35, box.bottom()));
            QColor c1 = dark ? QColor(242, 186, 98) : QColor(214, 146, 46);
            QColor c2 = dark ? QColor(124, 212, 184) : QColor(78, 172, 148);
            const int alpha = qRound(115 + 110 * wave);
            c1.setAlpha(alpha);
            c2.setAlpha(alpha);
            glow.setColorAt(0.0, c1);
            glow.setColorAt(1.0, c2);

            QPen outerGlow(QBrush(glow), 2.2);
            painter.setPen(outerGlow);
            painter.setBrush(Qt::NoBrush);
            painter.drawRoundedRect(box.adjusted(0.4, 0.4, -0.4, -0.4), 10.6, 10.6);
        } else {
            auto border = colors.color(QPalette::Mid);
            border.setAlpha(140);
            painter.setPen(border);
            painter.setBrush(Qt::NoBrush);
            painter.drawRoundedRect(box, 11, 11);
        }
    }

private:
    QTimer pulseTimer_;
    double pulsePhase_ = 0.0;
    bool waiting_ = false;
};

class StopReplyButton : public QAbstractButton {
public:
    explicit StopReplyButton(QWidget* parent) : QAbstractButton(parent)
    {
        setFixedSize(stopButtonSize, stopButtonSize);
        setCursor(Qt::PointingHandCursor);
        setToolTip(QStringLiteral("停止回复 (Esc)"));
        setAccessibleName(QStringLiteral("停止回复"));
        setAttribute(Qt::WA_Hover);
        setFocusPolicy(Qt::NoFocus);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const bool dark = QApplication::palette().color(QPalette::Window).lightness() < 128;
        const bool hovered = underMouse();
        const bool pressed = isDown();
        QColor bg = dark ? QColor(255, 255, 255, pressed ? 54 : (hovered ? 38 : 22))
                         : QColor(0, 0, 0, pressed ? 40 : (hovered ? 26 : 14));
        painter.setPen(Qt::NoPen);
        painter.setBrush(bg);
        painter.drawEllipse(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5));

        QColor icon = dark ? QColor("#F2D29B") : QColor("#9C6316");
        painter.setBrush(icon);
        painter.drawRoundedRect(QRectF(width() / 2.0 - 3.5, height() / 2.0 - 3.5, 7.0, 7.0), 1.6, 1.6);
    }
};
}

PetChatOverlay::PetChatOverlay(QWidget& pet, ChatSession& chat, SpeechPlayback* voice)
    : pet_(pet), chat_(chat), voice_(voice), inputPanel_(new QWidget(&pet, floatingPanel)),
      composerSurface_(new ComposerSurface(inputPanel_)),
      input_(new QPlainTextEdit(composerSurface_)),
      stopButton_(new StopReplyButton(composerSurface_)),
      bubble_(new SpeechBubble(&pet))
{
    pet_.installEventFilter(this);
    input_->installEventFilter(this);
    inputPanel_->setObjectName(QStringLiteral("petChatInputPanel"));
    inputPanel_->setWindowTitle(QStringLiteral("桌宠聊天输入"));
    inputPanel_->setAttribute(Qt::WA_TranslucentBackground);
    inputPanel_->setAttribute(Qt::WA_ShowWithoutActivating);
    inputPanel_->setAttribute(Qt::WA_MacAlwaysShowToolWindow);
    auto* outer = new QVBoxLayout(inputPanel_);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->addWidget(composerSurface_);
    auto* contents = new QHBoxLayout(composerSurface_);
    contents->setContentsMargins(inputHorizontalPadding, inputVerticalPadding,
                                 inputHorizontalPadding, inputVerticalPadding);
    contents->setSpacing(stopButtonSpacing);
    input_->setFrameShape(QFrame::NoFrame);
    input_->setStyleSheet(QStringLiteral("QPlainTextEdit { background: transparent; }"));
    input_->document()->setDocumentMargin(documentMargin);
    input_->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    input_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    input_->setTabChangesFocus(true);
    input_->setPlaceholderText(QStringLiteral("输入消息…"));
    input_->setToolTip(QStringLiteral("回车发送 · Shift＋回车换行"));
    input_->setAccessibleName(QStringLiteral("桌宠聊天输入"));
    contents->addWidget(input_, 1);
    stopButton_->hide();
    connect(stopButton_, &QAbstractButton::clicked, this, &PetChatOverlay::stopActiveReply);
    contents->addWidget(stopButton_, 0, Qt::AlignVCenter);

    hideBubble_.setSingleShot(true);
    streamRefresh_.setSingleShot(true);
    streamRefresh_.setInterval(40);
    connect(&streamRefresh_, &QTimer::timeout, this, [this] { showSpeech(pendingSpeech_, true); });
    thinkingRevealTimer_.setSingleShot(true);
    thinkingRevealTimer_.setInterval(60);
    connect(&thinkingRevealTimer_, &QTimer::timeout, this, [this] {
        if (waitingReply_ && fullSpeech_.isEmpty()) {
            if (waitStage_ == WaitStage::WaitingVoice) {
                revealThinkingBubbleWithCue(roleWaitCueEnabled_ ? roleWaitCueText_ : QStringLiteral("正在准备开口…"));
            } else {
                revealThinkingBubble(false);
            }
        }
    });
    roleCueTimer_.setSingleShot(true);
    roleCueTimer_.setInterval(1200);
    connect(&roleCueTimer_, &QTimer::timeout, this, [this] {
        if (waitingReply_ && roleWaitCueEnabled_ && fullSpeech_.isEmpty() && waitStage_ == WaitStage::WaitingModel) {
            revealThinkingBubble(true);
        }
    });
    slowWaitTimer_.setSingleShot(true);
    slowWaitTimer_.setInterval(4500);
    connect(&slowWaitTimer_, &QTimer::timeout, this, [this] {
        if (waitingReply_ && waitStage_ == WaitStage::WaitingModel) {
            setWaitStage(WaitStage::SlowWait);
            if (fullSpeech_.isEmpty()) {
                revealThinkingBubbleWithCue(QStringLiteral("正在思考中…"));
            }
        }
    });
    voiceSlowTimer_.setSingleShot(true);
    voiceSlowTimer_.setInterval(2000);
    connect(&voiceSlowTimer_, &QTimer::timeout, this, [this] {
        if (waitingReply_ && waitStage_ == WaitStage::WaitingVoice && fullSpeech_.isEmpty()) {
            revealThinkingBubbleWithCue(QStringLiteral("正在合成语音…"));
        }
    });
    voiceLongTimer_.setSingleShot(true);
    voiceLongTimer_.setInterval(5200);
    connect(&voiceLongTimer_, &QTimer::timeout, this, [this] {
        if (waitingReply_ && waitStage_ == WaitStage::WaitingVoice && fullSpeech_.isEmpty()) {
            input_->setPlaceholderText(QStringLiteral("本地语音生成中，按 Esc 可取消"));
            revealThinkingBubbleWithCue(QStringLiteral("本地语音生成中…"));
        }
    });
    pointerClock_.setInterval(160);
    connect(&pointerClock_, &QTimer::timeout, this, &PetChatOverlay::checkPointer);
    const auto watchWorkArea = [this](QScreen* screen) {
        connect(screen, &QScreen::availableGeometryChanged, this, [this] { positionPanels(); });
    };
    for (auto* screen : QGuiApplication::screens()) {
        watchWorkArea(screen);
    }
    connect(qApp, &QGuiApplication::screenAdded, this, watchWorkArea);
    summaryClock_.setInterval(60000);
    connect(&summaryClock_, &QTimer::timeout, this, [this] { chat_.organize(false); });
    organizeDelayTimer_.setSingleShot(true);
    organizeDelayTimer_.setInterval(900);
    connect(&organizeDelayTimer_, &QTimer::timeout, this, [this] {
        if (interaction_.inputVisible()) {
            chat_.organize(false);
        }
    });
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget* previous, QWidget* current) {
        if (current == input_ && interaction_.inputVisible()) {
            summaryClock_.start();
            // Decouple click/focus UI frame from background summary organization
            organizeDelayTimer_.start();
        } else if (previous == input_) {
            summaryClock_.stop();
            organizeDelayTimer_.stop();
            preedit_.clear();
            positionPanels(true);
        }
    });
    connect(&hideBubble_, &QTimer::timeout, this, &PetChatOverlay::hideSpeech);
    connect(input_, &QPlainTextEdit::textChanged, this, [this] {
        positionPanels();
        input_->ensureCursorVisible();
    });
    if (voice_) {
        connect(voice_, &SpeechPlayback::captionChanged, this, [this](const QString& text) {
            if (!text.trimmed().isEmpty()) {
                clearWaitingFeedback();
            }
            showSpeech(text, !voice_->textFinished());
            stopButton_->setVisible(chat_.busy() || voice_->busy());
            positionPanels();
        });
        connect(voice_, &SpeechPlayback::ended, this, [this] {
            clearWaitingFeedback();
            stopButton_->setVisible(chat_.busy());
            if (interaction_.bubbleVisible() && bubble_->isHidden()) {
                hideSpeech();
            } else {
                scheduleSpeechHide();
            }
            positionPanels();
            QTimer::singleShot(0, this, &PetChatOverlay::playQueuedSpeech);
        });
    }
    connect(&chat_, &ChatSession::replyStarted, this, [this] {
        input_->setReadOnly(true);
        proactiveSpeech_ = chat_.proactiveReply();
        const bool userTriggered = std::exchange(interactiveSpeechPending_, false);
        hideBubble_.stop();
        streamRefresh_.stop();
        pendingSpeech_.clear();
        fullSpeech_.clear();
        speechWindowStart_ = 0;
        speechContinuationPrefix_ = false;
        hideSpeech();
        bubble_->beginReply();
        if (!proactiveSpeech_ || userTriggered) {
            beginWaitingFeedback();
            if (userTriggered) {
                emit interactionSent();
            }
        }
        if (voice_) {
            if (pet_.isVisible()) {
                voice_->begin(chat_.roleId());
            } else {
                voice_->reset();
            }
        }
    });
    connect(&chat_, &ChatSession::replyUpdated, this, [this](const QString& text) {
        if (voice_ && voice_->managesReply()) {
            if (waitingReply_ && waitStage_ != WaitStage::WaitingVoice) {
                slowWaitTimer_.stop();
                roleCueTimer_.stop();
                setWaitStage(WaitStage::WaitingVoice);
                if (fullSpeech_.isEmpty()) {
                    revealThinkingBubbleWithCue(roleWaitCueEnabled_ ? roleWaitCueText_ : QStringLiteral("正在准备开口…"));
                }
                voiceSlowTimer_.start();
                voiceLongTimer_.start();
            }
            voice_->submit(text, false);
            return;
        }
        pendingSpeech_ = text;
        if (!streamRefresh_.isActive()) {
            streamRefresh_.start();
        }
    });
    connect(&chat_, &ChatSession::replyFinished, this, [this](const QString& text, const QString& error) {
        streamRefresh_.stop();
        pendingSpeech_.clear();
        input_->setReadOnly(false);
        if (!error.isEmpty() && !pendingPrompt_.isEmpty()) {
            input_->setPlainText(pendingPrompt_);
            input_->moveCursor(QTextCursor::End);
        }
        pendingPrompt_.clear();
        if (voice_ && error.isEmpty() && voice_->managesReply() && !text.isEmpty()) {
            if (waitingReply_ && waitStage_ != WaitStage::WaitingVoice) {
                slowWaitTimer_.stop();
                roleCueTimer_.stop();
                setWaitStage(WaitStage::WaitingVoice);
                if (fullSpeech_.isEmpty()) {
                    revealThinkingBubbleWithCue(roleWaitCueEnabled_ ? roleWaitCueText_ : QStringLiteral("正在准备开口…"));
                }
                voiceSlowTimer_.start();
                voiceLongTimer_.start();
            }
            voice_->submit(text, true);
            return;
        }
        clearWaitingFeedback();
        if (voice_) {
            voice_->reset();
        }
        const bool hasText = !text.trimmed().isEmpty();
        if (!hasText) {
            hideSpeech();
        } else {
            showSpeech(text, false);
            scheduleSpeechHide();
        }
        if (!error.isEmpty() && !proactiveSpeech_) {
            showChatError(error, !hasText);
        }
        stopButton_->setVisible(false);
        positionPanels();
        updateActivity();
        QTimer::singleShot(0, this, &PetChatOverlay::playQueuedSpeech);
    });
}

void PetChatOverlay::syncEnvironmentFacts()
{
    interaction_.petVisible = pet_.isVisible();
    interaction_.clickThrough = pet_.windowFlags().testFlag(Qt::WindowTransparentForInput)
        || pet_.property("auraClickThrough").toBool();
    interaction_.modalBlocked = QApplication::activeModalWidget() || QApplication::activePopupWidget();
}

void PetChatOverlay::reconcilePresentation()
{
    syncEnvironmentFacts();
    const OverlayPresentation next = interaction_.resolve();

    if (next.showInput) {
        input_->setReadOnly(chat_.busy());
        stopButton_->setVisible(waitingReply_ || chat_.busy() || (voice_ && voice_->busy()));
        positionPanels();
        if (!inputShown_) {
            inputPanel_->show();
            inputPanel_->raise();
            pointerClock_.start();
        }
    } else {
        pointerClock_.stop();
        summaryClock_.stop();
        organizeDelayTimer_.stop();
        preedit_.clear();
        if (inputShown_ || inputPanel_->isVisible()) {
            inputPanel_->hide();
        }
    }

    if (next.showInput != inputShown_) {
        inputShown_ = next.showInput;
        emit inputVisibilityChanged(inputShown_);
    }
    if (next.showActivityMeter != meterShown_) {
        meterShown_ = next.showActivityMeter;
        emit activityMeterVisibilityChanged(meterShown_);
    }
    updateActivity();
}

bool PetChatOverlay::showInput()
{
    syncEnvironmentFacts();
    if (!interaction_.resolve().canOpenInput) {
        return false;
    }
    if (inputShown_) {
        return true;
    }
    interaction_.input = OverlayInteraction::Input::Visible;
    pointerWasAway_ = false;
    reconcilePresentation();
    return inputShown_;
}

void PetChatOverlay::focusInput()
{
    if (!showInput()) {
        return;
    }
    inputPanel_->activateWindow();
    input_->setFocus(Qt::MouseFocusReason);
}

void PetChatOverlay::releaseInputFocus()
{
    input_->clearFocus();
}

void PetChatOverlay::setDragging(bool dragging)
{
    if (interaction_.dragging == dragging) {
        return;
    }
    interaction_.dragging = dragging;
    if (dragging) {
        interaction_.input = OverlayInteraction::Input::Hidden;
    }
    reconcilePresentation();
}

void PetChatOverlay::setAiming(bool aiming)
{
    if (interaction_.aiming == aiming) {
        return;
    }
    interaction_.aiming = aiming;
    if (aiming) {
        interaction_.input = OverlayInteraction::Input::Hidden;
    }
    reconcilePresentation();
}

void PetChatOverlay::setActivityMeterEnabled(bool enabled)
{
    if (interaction_.activityMeterEnabled == enabled) {
        return;
    }
    interaction_.activityMeterEnabled = enabled;
    reconcilePresentation();
}

void PetChatOverlay::setRoleWaitCueEnabled(bool enabled)
{
    roleWaitCueEnabled_ = enabled;
}

void PetChatOverlay::setRoleWaitCueText(const QString& text)
{
    const QString trimmed = text.trimmed();
    roleWaitCueText_ = trimmed.isEmpty() ? QStringLiteral("（略作思索）") : trimmed;
}

void PetChatOverlay::setSendSoundEnabled(bool enabled)
{
    sendSoundEnabled_ = enabled;
}

void PetChatOverlay::setQuietMode(bool quiet)
{
    quietMode_ = quiet;
}

void PetChatOverlay::beginWaitingFeedback()
{
    thinkingRevealTimer_.stop();
    roleCueTimer_.stop();
    slowWaitTimer_.stop();
    voiceSlowTimer_.stop();
    voiceLongTimer_.stop();
    const bool wasWaiting = waitingReply_;
    waitingReply_ = true;
    static_cast<ComposerSurface*>(composerSurface_)->setWaiting(true);
    stopButton_->setVisible(true);
    setWaitStage(WaitStage::WaitingModel);
    thinkingRevealTimer_.start();
    if (roleWaitCueEnabled_) {
        roleCueTimer_.start();
    }
    slowWaitTimer_.start();
    if (!wasWaiting) {
        emit waitingStateChanged(true);
    }
}

void PetChatOverlay::beginVoiceWaitFeedback(bool interactiveAck)
{
    thinkingRevealTimer_.stop();
    roleCueTimer_.stop();
    slowWaitTimer_.stop();
    voiceSlowTimer_.stop();
    voiceLongTimer_.stop();
    const bool wasWaiting = waitingReply_;
    waitingReply_ = true;
    static_cast<ComposerSurface*>(composerSurface_)->setWaiting(true);
    stopButton_->setVisible(true);
    setWaitStage(WaitStage::WaitingVoice);
    if (interactiveAck) {
        emit interactionSent();
    }
    // Brief 120ms debounce prevents flicker for cached clips while giving instant feedback on local TTS.
    thinkingRevealTimer_.start(120);
    voiceSlowTimer_.start();
    voiceLongTimer_.start();
    if (!wasWaiting) {
        emit waitingStateChanged(true);
    }
}

void PetChatOverlay::setWaitStage(WaitStage stage)
{
    waitStage_ = stage;
    switch (stage) {
    case WaitStage::Idle:
        input_->setPlaceholderText(QStringLiteral("输入消息…"));
        break;
    case WaitStage::WaitingModel:
        input_->setPlaceholderText(QStringLiteral("正在倾听…"));
        break;
    case WaitStage::WaitingVoice:
        input_->setPlaceholderText(QStringLiteral("正在合成语音…"));
        break;
    case WaitStage::SlowWait:
        input_->setPlaceholderText(QStringLiteral("等待响应较慢，按 Esc 可取消"));
        break;
    }
    positionPanels();
}

void PetChatOverlay::revealThinkingBubble(bool withRoleCue)
{
    revealThinkingBubbleWithCue(withRoleCue ? roleWaitCueText_ : QString{});
}

void PetChatOverlay::revealThinkingBubbleWithCue(const QString& cueText)
{
    if (!pet_.isVisible() || !waitingReply_ || !fullSpeech_.isEmpty()) {
        return;
    }
    bubble_->setThinking(true, cueText);
    interaction_.speech = OverlayInteraction::Speech::Generating;
    updateActivity();
    positionPanels();
    if (bubble_->isHidden()) {
        bubble_->show();
        bubble_->raise();
    }
}

void PetChatOverlay::clearWaitingFeedback()
{
    thinkingRevealTimer_.stop();
    thinkingRevealTimer_.setInterval(60);
    roleCueTimer_.stop();
    slowWaitTimer_.stop();
    voiceSlowTimer_.stop();
    voiceLongTimer_.stop();
    const bool wasWaiting = waitingReply_;
    waitingReply_ = false;
    static_cast<ComposerSurface*>(composerSurface_)->setWaiting(false);
    if (waitStage_ != WaitStage::Idle) {
        setWaitStage(WaitStage::Idle);
    }
    if (bubble_->isThinking()) {
        bubble_->setThinking(false);
        if (fullSpeech_.isEmpty()) {
            bubble_->hide();
            interaction_.speech = OverlayInteraction::Speech::Hidden;
        }
    }
    if (wasWaiting) {
        emit waitingStateChanged(false);
    }
}

void PetChatOverlay::stopActiveReply()
{
    queuedFixedSpeech_.clear();
    if (chat_.busy()) {
        chat_.stop();
    }
    if (voice_ && voice_->busy()) {
        voice_->stopReading();
    }
    clearWaitingFeedback();
    stopButton_->setVisible(false);
    positionPanels();
}

void PetChatOverlay::setSpaceTransitTarget(const QPoint& landingPos)
{
    spaceTransitActive_ = true;
    spaceTransitLandingPos_ = landingPos;

    const bool activelySpeaking = interaction_.speech == OverlayInteraction::Speech::Generating
        || (voice_ && voice_->busy()) || chat_.busy();
    const qsizetype displayedLen = qMax<qsizetype>(0, fullSpeech_.size() - speechWindowStart_);
    if (activelySpeaking && interaction_.bubbleVisible() && !bubble_->isThinking()
        && (displayedLen >= 28 || bubble_->visibleLines() >= 2)) {
        speechWindowStart_ = fullSpeech_.size();
        QChar prev;
        for (qsizetype i = speechWindowStart_ - 1; i >= 0; --i) {
            const QChar c = fullSpeech_.at(i);
            if (!c.isSpace() && c != u'*') {
                prev = c;
                break;
            }
        }
        const bool atClauseEnd = prev.isNull() || QStringLiteral("。！？!?…\n）)").contains(prev);
        speechContinuationPrefix_ = !atClauseEnd;
        bubble_->beginReply();
        bubble_->hide();
    } else if (interaction_.bubbleVisible()) {
        positionPanels();
    }
}

void PetChatOverlay::endSpaceTransit()
{
    if (!spaceTransitActive_) {
        return;
    }
    spaceTransitActive_ = false;
    positionPanels();
}

void PetChatOverlay::checkPointer()
{
    if (waitingReply_ || chat_.busy()) {
        pointerWasAway_ = false;
        return;
    }
    const auto* focused = QApplication::focusWidget();
    if (focused && inputPanel_->isAncestorOf(focused)) {
        pointerWasAway_ = false;
        return;
    }

    const QRect petArea = pet_.frameGeometry();
    const QRect inputArea = inputPanel_->frameGeometry();
    const QRect gapArea(QPoint(qMin(petArea.left(), inputArea.left()), qMin(petArea.bottom(), inputArea.bottom()) + 1),
                        QPoint(qMax(petArea.right(), inputArea.right()), qMax(petArea.top(), inputArea.top()) - 1));
    const QPoint pointer = QCursor::pos();
    const bool away = !petArea.contains(pointer) && !inputArea.contains(pointer)
        && (gapArea.isEmpty() || !gapArea.contains(pointer));
    if (away && pointerWasAway_) {
        closeInput();
    } else {
        pointerWasAway_ = away;
    }
}

void PetChatOverlay::closeInput()
{
    interaction_.input = OverlayInteraction::Input::Hidden;
    reconcilePresentation();
}

void PetChatOverlay::reset()
{
    queuedFixedSpeech_.clear();
    interactiveSpeechPending_ = false;
    clearWaitingFeedback();
    if (voice_) {
        voice_->reset();
    }
    spaceTransitActive_ = false;
    closeInput();
    hideSpeech();
    streamRefresh_.stop();
    pendingSpeech_.clear();
    fullSpeech_.clear();
    speechWindowStart_ = 0;
    speechContinuationPrefix_ = false;
    bubble_->beginReply();
    pendingPrompt_.clear();
    proactiveSpeech_ = false;
    input_->clear();
    input_->setReadOnly(false);
    stopButton_->setVisible(false);
}

void PetChatOverlay::expectInteractiveSpeech(bool pending)
{
    interactiveSpeechPending_ = pending;
}

void PetChatOverlay::sayFixed(const QString& sentence)
{
    if (!pet_.isVisible() || sentence.trimmed().isEmpty()) {
        return;
    }
    if (chat_.busy() || (voice_ && voice_->busy())) {
        queuedFixedSpeech_ = sentence;
        return;
    }
    presentSpeech(sentence, false, {}, true);
}

void PetChatOverlay::sayRandom(const QString& sentence, const QByteArray& recording, bool userTriggered)
{
    if (!pet_.isVisible() || chat_.busy() || waitingReply_ || (voice_ && voice_->busy()) || sentence.trimmed().isEmpty()) {
        return;
    }
    queuedFixedSpeech_.clear();
    presentSpeech(sentence, true, recording, userTriggered);
}

void PetChatOverlay::sayBanter(const QString& sentence)
{
    if (!pet_.isVisible() || chat_.busy() || (voice_ && voice_->busy()) || sentence.trimmed().isEmpty()) {
        return;
    }
    queuedFixedSpeech_.clear();
    presentSpeech(sentence, true, {}, false);
}

QList<QRectF> PetChatOverlay::activeExclusionRects() const
{
    QList<QRectF> rects;
    if (inputShown_ && inputPanel_ && inputPanel_->isVisible()) {
        rects.append(QRectF(inputPanel_->frameGeometry()));
    }
    if (interaction_.bubbleVisible() && bubble_ && bubble_->isVisible()) {
        rects.append(QRectF(bubble_->frameGeometry()));
    }
    return rects;
}

bool PetChatOverlay::isBusyOrSpeaking() const
{
    return waitingReply_ || chat_.busy() || (voice_ && voice_->busy()) || interaction_.bubbleVisible();
}

void PetChatOverlay::presentSpeech(const QString& sentence, bool proactive, const QByteArray& recording, bool userTriggered)
{
    hideBubble_.stop();
    streamRefresh_.stop();
    interactiveSpeechPending_ = false;
    clearWaitingFeedback();
    pendingSpeech_.clear();
    fullSpeech_.clear();
    speechWindowStart_ = 0;
    speechContinuationPrefix_ = false;
    proactiveSpeech_ = proactive;
    hideSpeech();
    bubble_->beginReply();
    if (!recording.isEmpty()) {
        if (userTriggered) {
            emit interactionSent();
        }
        if (!voice_ || !voice_->playRecording(recording, sentence)) {
            showSpeech(sentence, false);
            scheduleSpeechHide();
        }
        return;
    }
    if (voice_) {
        voice_->begin(chat_.roleId());
        if (voice_->managesReply()) {
            const bool interactiveAck = !proactive || userTriggered;
            beginVoiceWaitFeedback(interactiveAck);
            voice_->submit(sentence, true);
            return;
        }
    }
    if (userTriggered) {
        emit interactionSent();
    }
    showSpeech(sentence, false);
    scheduleSpeechHide();
}

void PetChatOverlay::playQueuedSpeech()
{
    if (queuedFixedSpeech_.isEmpty() || chat_.busy() || (voice_ && voice_->busy())) {
        return;
    }
    const auto sentence = std::exchange(queuedFixedSpeech_, QString{});
    sayFixed(sentence);
}

void PetChatOverlay::dismissProactiveSpeech()
{
    if (proactiveSpeech_) {
        clearWaitingFeedback();
        if (voice_) {
            voice_->reset();
        }
        streamRefresh_.stop();
        pendingSpeech_.clear();
        hideSpeech();
        proactiveSpeech_ = false;
        stopButton_->setVisible(chat_.busy());
        positionPanels();
    }
}

void PetChatOverlay::sendInput()
{
    if (chat_.busy()) {
        return;
    }
    const auto text = input_->toPlainText().trimmed();
    if (text.isEmpty()) {
        return;
    }
    QToolTip::hideText();
    QString error;
    pendingPrompt_ = text;
    if (chat_.send(text, error)) {
        input_->clear();
        if (sendSoundEnabled_ && !quietMode_) {
            QApplication::beep();
        }
        emit interactionSent();
    } else {
        pendingPrompt_.clear();
        showChatError(error);
    }
}

void PetChatOverlay::showChatError(const QString& error, bool showInBubble)
{
    if (!error.isEmpty() && pet_.isVisible()) {
        if (showInBubble) {
            showSpeech(error, false);
            scheduleSpeechHide();
        }
        QToolTip::showText(input_->mapToGlobal(QPoint(0, input_->height())), error, input_);
    }
}

void PetChatOverlay::showSpeech(const QString& text, bool generating)
{
    if (text.trimmed().isEmpty()) {
        return;
    }
    if (waitingReply_) {
        clearWaitingFeedback();
    }
    if (!text.startsWith(fullSpeech_.left(speechWindowStart_))) {
        speechWindowStart_ = 0;
        speechContinuationPrefix_ = false;
    }
    fullSpeech_ = text;
    QString display = speechWindowStart_ > 0 ? fullSpeech_.mid(speechWindowStart_) : fullSpeech_;
    if (speechWindowStart_ > 0) {
        qsizetype trim = 0;
        while (trim < display.size() && (display.at(trim).isSpace() || QStringLiteral("，、,；;。").contains(display.at(trim)))) {
            ++trim;
        }
        display = display.mid(trim);
        if (display.isEmpty()) {
            interaction_.speech = generating ? OverlayInteraction::Speech::Generating : OverlayInteraction::Speech::Displayed;
            updateActivity();
            return;
        }
        if (speechContinuationPrefix_) {
            display.prepend(QStringLiteral("…"));
        }
    }
    bubble_->setMessage(display);
    if (!pet_.isVisible()) {
        return;
    }
    interaction_.speech = generating ? OverlayInteraction::Speech::Generating : OverlayInteraction::Speech::Displayed;
    updateActivity();
    positionPanels();
    if (bubble_->isHidden()) {
        bubble_->show();
        bubble_->raise();
    }
}

void PetChatOverlay::scheduleSpeechHide()
{
    if (interaction_.bubbleVisible() && !bubble_->isThinking()) {
        hideBubble_.start(qBound(5500, 4600 + 950 * bubble_->visibleLines(), 16000));
    }
}

void PetChatOverlay::hideSpeech()
{
    hideBubble_.stop();
    interaction_.speech = OverlayInteraction::Speech::Hidden;
    fullSpeech_.clear();
    speechWindowStart_ = 0;
    speechContinuationPrefix_ = false;
    bubble_->setThinking(false);
    bubble_->hide();
    updateActivity();
}

void PetChatOverlay::fitInput(const QRect& area)
{
    auto text = input_->toPlainText();
    if (!preedit_.isEmpty()) {
        text.insert(input_->textCursor().position(), preedit_);
    }
    const auto paragraphs = text.split(QLatin1Char('\n'));
    const QFontMetricsF metrics(input_->font());
    const int maxWidth = qMax(1, qMin(560, area.width()));
    const int buttonExtra = stopButton_->isVisible() ? (stopButtonSize + stopButtonSpacing) : 0;
    const int horizontalPadding = 2 * (inputHorizontalPadding + documentMargin) + buttonExtra;
    const int minWidth = qMin(qMax(168, qCeil(metrics.horizontalAdvance(input_->placeholderText())) + horizontalPadding + 6),
                              maxWidth);
    int width = minWidth;
    for (const auto& paragraph : paragraphs) {
        width = qMax(width, qMin(maxWidth, qCeil(metrics.horizontalAdvance(paragraph)) + horizontalPadding + 4));
        if (width == maxWidth) {
            break;
        }
    }

    const auto anchor = pet_.frameGeometry();
    const int spaceAbove = anchor.top() - area.top() - gap;
    const int spaceBelow = area.bottom() - anchor.bottom() - gap;
    const int lineHeight = qCeil(metrics.lineSpacing()) + 2 * documentMargin + 1;
    const int maxHeight = qMax(lineHeight, qMin(200, qMax(spaceAbove, spaceBelow) - 2 * inputVerticalPadding));
    const qreal wrapWidth = qMax(1, width - horizontalPadding);
    qreal height = 2 * documentMargin + 1;
    for (const auto& paragraph : paragraphs) {
        if (paragraph.isEmpty()) {
            height += metrics.lineSpacing();
        } else {
            QTextLayout layout(paragraph, input_->font());
            layout.setTextOption(input_->document()->defaultTextOption());
            layout.beginLayout();
            while (height < maxHeight) {
                auto line = layout.createLine();
                if (!line.isValid()) {
                    break;
                }
                line.setLineWidth(wrapWidth);
                height += qCeil(line.height());
            }
            layout.endLayout();
        }
        if (height >= maxHeight) {
            break;
        }
    }
    const int editorHeight = qBound(lineHeight, qCeil(height), maxHeight);
    if (input_->height() != editorHeight || input_->minimumHeight() != editorHeight || input_->maximumHeight() != editorHeight) {
        input_->setFixedHeight(editorHeight);
    }
    const QSize targetPanelSize(width, qMax(editorHeight, stopButtonSize) + 2 * inputVerticalPadding);
    if (inputPanel_->size() != targetPanelSize || inputPanel_->minimumSize() != targetPanelSize || inputPanel_->maximumSize() != targetPanelSize) {
        inputPanel_->setFixedSize(targetPanelSize);
    }
}

void PetChatOverlay::positionPanels(bool refitInput)
{
    if (!interaction_.inputVisible() && !interaction_.bubbleVisible()) {
        return;
    }
    const QRect area = desktopArea(pet_);
    if (interaction_.inputVisible() && (refitInput || inputPanel_->width() <= 0 || inputPanel_->height() <= 0)) {
        fitInput(area);
    }
    const QRect anchor = pet_.frameGeometry();
    if (interaction_.inputVisible()) {
        const int below = anchor.bottom() + 1 + gap;
        const int above = anchor.top() - gap - inputPanel_->height();
        const bool inputAbove = below + inputPanel_->height() > area.bottom() + 1 && above >= area.top();
        const QPoint targetPos = boundedPanel(area, inputPanel_->size(), anchor.center().x(), inputAbove ? above : below);
        if (inputPanel_->pos() != targetPos) {
            inputPanel_->move(targetPos);
        }
    }
    if (interaction_.bubbleVisible()) {
        if (spaceTransitActive_) {
            const QRect landingRect(spaceTransitLandingPos_, pet_.size());
            const QPoint liveOffset = pet_.pos() - spaceTransitLandingPos_;
            bubble_->placeWithTransitOffset(area, landingRect, liveOffset);
        } else {
            bubble_->place(area, anchor, interaction_.inputVisible() ? anchor.united(inputPanel_->frameGeometry()) : anchor);
        }
    }
}

void PetChatOverlay::updateActivity()
{
    const bool active = interaction_.inputVisible() || interaction_.bubbleVisible() || chat_.busy() || waitingReply_;
    if (active != active_) {
        active_ = active;
        emit activityChanged(active);
    }
}

bool PetChatOverlay::handleEscape(QEvent* event, bool composing)
{
    using Escape = OverlayInteraction::Escape;
    const auto command = interaction_.escape(composing, chat_.busy(), voice_ && voice_->busy());
    if (command == Escape::Ignore) {
        return false;
    }
    event->accept();
    if (event->type() != QEvent::KeyPress) {
        return true;
    }
    switch (command) {
    case Escape::Ignore: break;
    case Escape::StopReply:
        stopActiveReply();
        break;
    case Escape::StopSpeech:
        queuedFixedSpeech_.clear();
        voice_->stopReading();
        stopButton_->setVisible(false);
        positionPanels();
        break;
    case Escape::CloseInput: closeInput(); break;
    case Escape::HideBubble: hideSpeech(); break;
    }
    return true;
}

bool PetChatOverlay::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == input_ && event->type() == QEvent::KeyPress && preedit_.isEmpty() && input_->document()->isEmpty()
        && zoomRequested && zoomRequested(*static_cast<QKeyEvent*>(event))) {
        event->accept();
        return true;
    }
    if (watched == input_) {
        if (event->type() == QEvent::InputMethod) {
            preedit_ = static_cast<QInputMethodEvent*>(event)->preeditString();
            QTimer::singleShot(0, this, [this] { positionPanels(); });
        } else if (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress) {
            const auto* key = static_cast<QKeyEvent*>(event);
            if (key->key() == Qt::Key_Escape && handleEscape(event, !preedit_.isEmpty())) {
                return true;
            }
            if (event->type() == QEvent::KeyPress && preedit_.isEmpty()
                && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)) {
                if (key->modifiers().testFlag(Qt::ShiftModifier)) {
                    if (!input_->isReadOnly()) {
                        input_->insertPlainText(QStringLiteral("\n"));
                    }
                } else {
                    sendInput();
                }
                return true;
            }
        }
    }
    if (watched == &pet_) {
        if (event->type() == QEvent::Hide) {
            if (pet_.property("auraTransientHide").toBool()) {
                return false;
            }
            queuedFixedSpeech_.clear();
            clearWaitingFeedback();
            if (voice_) {
                voice_->reset();
            }
            closeInput();
            hideSpeech();
        } else if (event->type() == QEvent::Show) {
            if (interaction_.bubbleVisible()) {
                positionPanels();
                if (bubble_->isHidden()) {
                    bubble_->show();
                    bubble_->raise();
                }
            }
        } else if ((event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)
                   && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape && handleEscape(event, false)) {
            return true;
        } else if (event->type() == QEvent::Enter && QGuiApplication::mouseButtons() == Qt::NoButton) {
            showInput();
        } else if (event->type() == QEvent::Move) {
            positionPanels(false);
        } else if (event->type() == QEvent::Resize) {
            positionPanels(true);
        }
    }
    return QObject::eventFilter(watched, event);
}
