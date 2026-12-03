#pragma once

#include "activity_meter.h"
#include "chat_session.h"
#include "companion_events.h"
#include "companion_menu.h"
#include "pet_asset.h"
#include "pet_chat_overlay.h"
#include "pet_flock.h"
#include "pet_keybindings.h"
#include "pet_tether.h"
#include "pet_treats.h"
#include "pet_window.h"
#include "random_movement.h"
#include "random_speech.h"
#include "role_library.h"
#include "space_transit.h"
#include "speech_playback.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QMenu>
#include <QObject>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QString>
#include <QTimer>

#include <functional>
#include <optional>

class DesktopPetManager;
class PetQuickControls;
class PetStatusBanner;
class QAction;
class QScreen;
struct ForegroundContext;

enum class FormationMode {
    None = 0,
    Line,
    Diamond,
    Square,
    EdgeBottom,
    EdgeTop,
    EdgeLeft,
    EdgeRight,
    EdgePerimeter,
};

class PetInstance : public QObject {
public:
    PetInstance(DesktopPetManager& manager, const QString& roleId);
    ~PetInstance() override;

    const QString& roleId() const { return roleId_; }
    const QString& roleName() const { return roleName_; }
    PetWindow& window() { return window_; }
    const PetWindow& window() const { return window_; }
    double activityPercent() const { return movement_.activity(); }

    bool initialize(const QList<QRect>& occupiedRects, QString& error);
    void refreshFromLibrary(bool reloadIdleAsset);
    void saveState(bool force = true);
    void scheduleSaveState();

    void syncQuietMode();
    void applyPrimaryOnly(bool primaryOnly);
    void clampToScreen();
    void moveToDisplay(const QScreen* screen);

    bool clickThrough() const;
    void setClickThrough(bool enabled);
    bool followAllSpaces() const { return followAllSpaces_; }
    void setFollowAllSpaces(bool enabled);
#ifdef Q_OS_MACOS
    void prepareSpaceTransit(const QPoint& landingPos);
    void startSpaceTransit(const SpaceTransitPlan& plan);
    void cancelSpaceTransit(bool clampToBounds = true);
    bool isSpaceTransiting() const { return spaceTransitActive_; }
    QPoint preferredSpaceLandingPos() const {
        return spaceTransitActive_ ? spaceTransitPlan_.landingPos.toPoint() : window_.pos();
    }
#endif
    bool alwaysOnTop() const { return layerMode_ == PetWindowLayerMode::AlwaysOnTop; }
    void setAlwaysOnTop(bool enabled);
    PetWindowLayerMode layerMode() const { return layerMode_; }
    void setLayerMode(PetWindowLayerMode mode);
    bool roaming() const;
    void setRoaming(bool enabled);
    bool lockedInPlace() const { return lockedInPlace_; }
    void setLockedInPlace(bool locked, bool speakFeedback = true);
    bool formationHold() const { return formationHold_; }
    void setFormationHold(bool hold);
    void cancelFormationMotion();
    bool handleAction(PetActionId action);
    void setActivityMeterEnabled(bool enabled);
    void syncChatFeedbackPreferences();
    PetPersonalityPreset personality() const { return personality_; }
    void setPersonality(PetPersonalityPreset preset, bool persist = true);
    PetSlotRecord buildSlotRecord() const;
    QList<QRectF> activeExclusionRects() const { return chatOverlay_.activeExclusionRects(); }
    bool isBusyOrSpeaking() const { return chatOverlay_.isBusyOrSpeaking() || chat_.busy() || voice_.busy(); }
    bool isResting() const { return movement_.state() == MotionState::Rest; }
    bool isDirectedMoving() const { return movement_.hasDestination(); }
    void moveToFlockTarget(const QPointF& topLeft);
    void moveToFormationTarget(const QPointF& topLeft, double speedScale = 2.15, bool allowOffscreen = true);
    void moveToTetherTarget(const QPointF& topLeft, double speedScale = 1.35);
    void reactToPassBy(PetPersonalityPreset otherPersonality);
    void saySocialMicroLine(const QString& text);
    void dismissBackgroundSpeech();
    bool startAiBanter(const QString& promptHint, std::function<void(const QString&)> onFinished = {});
    CompanionMode companionMode() const { return companionMode_; }
    EffectiveRhythm effectiveRhythm() const { return effectiveRhythm_; }
    void setCompanionMode(CompanionMode mode, bool persist = true);
    void applyBehaviorTuning(const BehaviorTuning& tuning);
    void syncCompanionRhythm();
    void syncCompanionRhythm(const ForegroundContext& fg, const QDateTime& now);
    std::optional<PetTreat> loadedKibble() const { return loadedKibble_; }

    void useTreat(PetTreat treat);
    bool playRoleAction(ActionSlot slot, bool explainMissing, std::function<void()> onMissing = {});
    bool playEventAction(const QJsonObject& binding);
    bool sayEventLine(const QJsonObject& binding, bool atFocusStart = false);
    bool runBinding(const QJsonObject& binding, bool atFocusStart = false);
    bool runEvent(CompanionEvent event);
    QJsonObject eventBinding(CompanionEvent event) const { return companionEvents_.binding(event); }
    void handleFocusCompleted(bool announceBanner, bool allowFallbackVoice);
    void announceBanner(const QString& text);
    bool pollReminder(const QDateTime& now, bool anyVoiceBusy);
    bool isVoiceBusy() const;

    void openRoleCardDialog();
    void openActionsDialog();
    void resizePet(int scalePercent);
    void configureVoice();
    void testVoice();
    void openChatHistory();

    void populateSubmenu(QMenu& sub);

private:
    void buildContextMenu();
    void selectKibble(const QString& kibble, bool persist);
    void scheduleNextProactive(const QDateTime& now);
    bool triggerProactiveSpeech(const QDateTime& now);
    bool isSpeechRequestInFlight() const;
    bool playRandomSpeechFromShareAsync(const RoleShare& share, bool userTriggered = false);
    void extractPackagedVoiceRefsAsync(const QJsonObject& voices);
    QString activeOverrideTag() const;
    void updateMenuState();
    QString resolveRoleName() const;
#ifdef Q_OS_MACOS
    void tickSpaceTransit();
#endif

    DesktopPetManager& manager_;
    QString roleId_;
    QString roleName_;
    PetWindow window_;
    FocusNotice focusNotice_;
    ActivityMeter activityMeter_;
    TreatEffect treatEffect_;
    RandomMovement movement_;
    PetTether tether_;
    CompanionEvents companionEvents_;
    CompanionMode companionMode_ = CompanionMode::Auto;
    EffectiveRhythm effectiveRhythm_ = EffectiveRhythm::Daily;
    PetPersonalityPreset personality_ = PetPersonalityPreset::Casual;
    QDateTime nextProactiveAt_;
    std::optional<PetTreat> loadedKibble_;
    QJsonObject roleBehavior_;
    QJsonObject roleCard_;
    RoleShare cachedShareMeta_;
    QHash<int, PreparedPetAsset> cachedActions_;
    quint64 actionLoadGen_ = 0;
    quint64 speechLoadGen_ = 0;
    quint64 voiceRefGen_ = 0;
    QTimer stateSaveTimer_;
    std::function<void(const QString&)> pendingBanterCallback_;

    ChatSession chat_;
    SpeechPlayback voice_;
    PetChatOverlay chatOverlay_;
    RandomSpeechDraw speechDraw_;
    bool chatActivity_ = false;
    bool historyOpen_ = false;
    bool pendingDoubleClickSpeech_ = false;
    bool speechLoadInFlight_ = false;
    QAction* voiceTestAction_ = nullptr;
#ifdef Q_OS_MACOS
    QTimer spaceTransitTimer_;
    QElapsedTimer spaceTransitClock_;
    SpaceTransitPlan spaceTransitPlan_;
    bool spaceTransitActive_ = false;
#endif

    QMenu contextMenu_;
    PetStatusBanner* statusBanner_ = nullptr;
    TreatCard* treatCard_ = nullptr;
    PetQuickControls* quickControls_ = nullptr;
    QAction* scaleInfoAction_ = nullptr;
    QAction* topLayerRadio_ = nullptr;
    QAction* normalLayerRadio_ = nullptr;
    QAction* secondLayerRadio_ = nullptr;
    QAction* dismissAction_ = nullptr;
    QAction* visibilityAction_ = nullptr;
    QAction* zoomInAction_ = nullptr;
    QAction* zoomOutAction_ = nullptr;
    QAction* resetZoomAction_ = nullptr;
    QAction* currentDisplayAction_ = nullptr;
    QAction* primaryDisplayAction_ = nullptr;
    QAction* lockInPlaceAction_ = nullptr;
    QAction* followLineAction_ = nullptr;
    QAction* followDiamondAction_ = nullptr;
    QAction* followSquareAction_ = nullptr;
    QAction* followEdgeBottomAction_ = nullptr;
    QAction* followEdgeTopAction_ = nullptr;
    QAction* followEdgeLeftAction_ = nullptr;
    QAction* followEdgeRightAction_ = nullptr;
    QAction* followEdgePerimeterAction_ = nullptr;
    QAction* followEdgeReflowAction_ = nullptr;
    QAction* followOffAction_ = nullptr;
    QPoint lastSavedPos_{-99999, -99999};
    int lastSavedScale_ = -1;
    double lastSavedActivity_ = -100.0;
    bool roaming_ = true;
    bool lockedInPlace_ = false;
    bool formationHold_ = false;
    bool followAllSpaces_ = true;
    PetWindowLayerMode layerMode_ = PetWindowLayerMode::AlwaysOnTop;
    bool editingActions_ = false;
};
