#pragma once

#include "overlay_interaction.h"

#include <QByteArray>
#include <QObject>
#include <QPoint>
#include <QString>
#include <QTimer>

#include <functional>

class ChatSession;
class QAbstractButton;
class QKeyEvent;
class QPlainTextEdit;
class QRect;
class QWidget;
class SpeechBubble;
class SpeechPlayback;

class PetChatOverlay : public QObject {
    Q_OBJECT

public:
    PetChatOverlay(QWidget& pet, ChatSession& chat, SpeechPlayback* voice = nullptr);

    void focusInput();
    void releaseInputFocus();
    void closeInput();
    void setDragging(bool dragging);
    void setAiming(bool aiming);
    void setActivityMeterEnabled(bool enabled);
    void setRoleWaitCueEnabled(bool enabled);
    void setRoleWaitCueText(const QString& text);
    void setSendSoundEnabled(bool enabled);
    void setQuietMode(bool quiet);
    void setSpaceTransitTarget(const QPoint& landingPos);
    void endSpaceTransit();
    void dismissProactiveSpeech();
    void expectInteractiveSpeech(bool pending = true);
    void sayFixed(const QString& sentence);
    void sayRandom(const QString& sentence, const QByteArray& recording = {}, bool userTriggered = false);
    void sayBanter(const QString& sentence);
    QList<QRectF> activeExclusionRects() const;
    bool isWaitingReply() const { return waitingReply_; }
    bool isBusyOrSpeaking() const;
    void reset();
    std::function<bool(const QKeyEvent&)> zoomRequested;

signals:
    void activityChanged(bool active);
    void interactionSent();
    void waitingStateChanged(bool waiting);
    void inputVisibilityChanged(bool visible);
    void activityMeterVisibilityChanged(bool visible);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    enum class WaitStage { Idle, WaitingModel, WaitingVoice, SlowWait };

    bool showInput();
    void syncEnvironmentFacts();
    void reconcilePresentation();
    void checkPointer();
    void sendInput();
    void stopActiveReply();
    void beginWaitingFeedback();
    void beginVoiceWaitFeedback(bool interactiveAck);
    void setWaitStage(WaitStage stage);
    void revealThinkingBubble(bool withRoleCue);
    void revealThinkingBubbleWithCue(const QString& cueText);
    void clearWaitingFeedback();
    void showSpeech(const QString& text, bool generating);
    void showChatError(const QString& error, bool showInBubble = true);
    void scheduleSpeechHide();
    void playQueuedSpeech();
    void presentSpeech(const QString& sentence, bool proactive, const QByteArray& recording = {}, bool userTriggered = false);
    void hideSpeech();
    void fitInput(const QRect& area);
    void positionPanels(bool refitInput = true);
    void updateActivity();
    bool handleEscape(QEvent* event, bool composing);

    QWidget& pet_;
    ChatSession& chat_;
    SpeechPlayback* voice_;
    QWidget* inputPanel_;
    QWidget* composerSurface_;
    QPlainTextEdit* input_;
    QAbstractButton* stopButton_;
    SpeechBubble* bubble_;
    QTimer pointerClock_;
    QTimer hideBubble_;
    QTimer streamRefresh_;
    QTimer summaryClock_;
    QTimer organizeDelayTimer_;
    QTimer thinkingRevealTimer_;
    QTimer roleCueTimer_;
    QTimer slowWaitTimer_;
    QTimer voiceSlowTimer_;
    QTimer voiceLongTimer_;
    QString pendingPrompt_;
    QString pendingSpeech_;
    QString fullSpeech_;
    QString queuedFixedSpeech_;
    QString preedit_;
    QString roleWaitCueText_ = QStringLiteral("（略作思索）");
    qsizetype speechWindowStart_ = 0;
    WaitStage waitStage_ = WaitStage::Idle;
    bool speechContinuationPrefix_ = false;
    bool spaceTransitActive_ = false;
    bool roleWaitCueEnabled_ = false;
    bool sendSoundEnabled_ = false;
    bool quietMode_ = false;
    bool waitingReply_ = false;
    QPoint spaceTransitLandingPos_;
    OverlayInteraction interaction_;
    bool inputShown_ = false;
    bool meterShown_ = false;
    bool proactiveSpeech_ = false;
    bool interactiveSpeechPending_ = false;
    bool active_ = false;
    bool pointerWasAway_ = false;
};
