#pragma once

#include "companion_events.h"
#include "companion_menu.h"
#include "activity_meter.h"
#include "pet_asset.h"
#include "pet_flock.h"
#include "pet_keybindings.h"
#include "pet_tether.h"
#include "pet_treats.h"
#include "pet_window.h"
#include "random_movement.h"
#include "role_library.h"
#include "space_transit.h"
#include "chat_session.h"
#include "pet_chat_overlay.h"
#include "random_speech.h"
#include "speech_playback.h"

#ifdef Q_OS_MACOS
#include "mac_window_layer.h"
#endif

#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QMenu>
#include <QObject>
#include <QPointer>
#include <QQueue>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

class FocusSession;
class PetQuickControls;
class PetStatusBanner;
class QAction;
class QScreen;
class PreferencesDialog;
class SettingsStore;
class VoiceTraining;
struct ForegroundContext;
struct HotkeyPreferencesBridge;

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

class DesktopPetManager;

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
    bool alwaysOnTop() const { return alwaysOnTop_; }
    void setAlwaysOnTop(bool enabled);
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
    void playRandomSpeechFromShareAsync(const RoleShare& share);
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
    std::function<void(const QString&)> pendingBanterCallback_;

    ChatSession chat_;
    SpeechPlayback voice_;
    PetChatOverlay chatOverlay_;
    RandomSpeechDraw speechDraw_;
    bool chatActivity_ = false;
    bool historyOpen_ = false;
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
    bool alwaysOnTop_ = true;
    bool editingActions_ = false;
};

class DesktopPetManager : public QObject {
public:
    DesktopPetManager(RoleLibrary& library, const QString& libraryError,
                      SettingsStore& stored, FocusSession& focus,
                      VoiceTraining& voiceTraining, QString builtInPath);
    ~DesktopPetManager() override;

    RoleLibrary& library() { return library_; }
    const QString& libraryError() const { return libraryError_; }
    SettingsStore& stored() { return stored_; }
    FocusSession& focus() { return focus_; }
    VoiceTraining& voiceTraining() { return voiceTraining_; }
    const QString& builtInPath() const { return builtInPath_; }

    bool startInitialPets(const QString& commandLineAsset, const QString& legacyPath,
                          const QString& soleWorkingGif, QString& error);

    qsizetype petCount() const { return static_cast<qsizetype>(pets_.size()); }
    int petIndex(const QString& roleId) const;
    QStringList activeRoleIds() const;
    bool isDesktopHidden() const { return hidden_; }
    void setDesktopHidden(bool hidden);
    void toggleDesktopVisibility();
    void showAndRaiseAll();

    bool anyClickThrough() const;
    void setAllClickThrough(bool enabled);
    bool allRoaming() const;
    void setAllRoaming(bool enabled);
    bool allLockedInPlace() const;
    void setAllLockedInPlace(bool locked);
    void setAllScalePercent(int scalePercent);
    bool primaryScreenOnly() const;
    bool normalizeVisualSize() const;
    int targetVisualSizePx() const;
    void setVisualSizeNormalization(bool enabled, int targetVisualPx);
    bool allFollowSpaces() const;
    void setAllFollowSpaces(bool enabled);
    SpaceTransitMode spaceTransitMode() const;
    void setSpaceTransitMode(SpaceTransitMode mode);
    bool allAlwaysOnTop() const;
    void setAllAlwaysOnTop(bool enabled);
    bool showActivityMeter() const;
    void setShowActivityMeter(bool enabled);
    bool chatRoleWaitCue() const;
    void setChatRoleWaitCue(bool enabled);
    bool chatSendSound() const;
    void setChatSendSound(bool enabled);
    bool multiPetFlockEnabled() const;
    void setMultiPetFlockEnabled(bool enabled);
    bool multiPetAiBanterEnabled() const;
    void setMultiPetAiBanterEnabled(bool enabled);
    bool qwenIdleUnloadEnabled() const;
    void setQwenIdleUnloadEnabled(bool enabled);
    int qwenMaxWorkers() const;
    void setQwenMaxWorkers(int count);
    void syncQwenVoicePoolConfig();
    void onUserChatStarted(const QString& activeRoleId);
    BehaviorTuning behaviorTuning() const;
    void setBehaviorTuning(const BehaviorTuning& tuning);
    void openBehaviorTuningDialog(QWidget* parent = nullptr);
    void openPreferencesDialog(QWidget* parent = nullptr, int initialPage = 0);
    void openReleasesPage() const;
    void setHotkeyPreferencesBridge(const HotkeyPreferencesBridge& bridge);
    void requestQuit();
    void prepareForQuit();
    PetBlackboard& blackboard() { return blackboard_; }
    void publishSocialAd(AdKind kind, const QString& sourceRoleId, const QPointF& center,
                         double radius, int maxSlots, qint64 ttlMs, const QString& payload = {});
    FocusMotionPolicy focusMotionPolicy() const;
    void setFocusMotionPolicy(FocusMotionPolicy policy);
    ForegroundContext currentForegroundContext() const;
    void setPrimaryScreenOnly(bool primaryOnly);
#ifdef Q_OS_MACOS
    MacWindowLayerCoordinator& windowLayers() { return windowLayers_; }
#endif
    void moveAllToDisplay(const QScreen* screen);
    void clampAllToScreen();
    void saveAllStates();

    void applyActiveRoles(const QStringList& requestedIds, bool multiPetEnabled);
    void dismissRole(const QString& roleId);
    void refreshRole(const QString& roleId, bool reloadIdleAsset = true);
    void refreshAllMetadata();
    void handleRoleRemoved(const QString& roleId);

    void openRoleLibrary(const QString& preferredRole = {});
    void promptFirstPetImport();
    void pickAndImportAsset(bool preview);
    void enqueueImport(const QString& path, bool preview);
    void backupLibrary(QWidget* parent = nullptr);

    FormationMode formationMode() const { return formationMode_; }
    QString formationLeaderId() const { return formationLeaderId_; }
    bool formationEdgeReflow() const;
    void setFormationEdgeReflow(bool enabled);
    void setFormation(FormationMode mode, const QString& leaderRoleId);
    void cycleFormation(const QString& leaderRoleId);
    void onFormationMemberDragged(const QString& roleId, const QPoint& delta);
    void onFormationMemberDragFinished(const QString& roleId);
    void onFormationMemberTethered(const QString& roleId, const QPointF& targetTopLeft);
    void onPetSpaceTransitFinished(const QString& roleId);
    void setLastInteractedRole(const QString& roleId) { lastInteractedRoleId_ = roleId; }

    void setHotkeyMenuBuilder(std::function<void(QMenu&)> builder) { hotkeyMenuBuilder_ = std::move(builder); }
    void setupGlobalMenu(QMenu& target, bool isTrayMenu = false);
    void populateAppSettingsMenu(QMenu& settingsMenu, QWidget* dialogParent = nullptr);
    void recordInteraction();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    PetInstance* findPet(const QString& roleId) const;
    bool spawnPet(const QString& roleId, QString& error);
    void drainImports();
    void importPath(const QString& path, bool preview);
    void checkReminders();
    void tickFlockCoordinator();
    void updateFormationPositions(bool immediate);
    void restoreFormationAfterScreenSwitch();
    void tickFormationFollow();
    double sampleFormationSpeedScale(const PetInstance& pet) const;
    void maybeTriggerAiBanter(qint64 nowMs);
    void watchScreen(QScreen* screen);

    RoleLibrary& library_;
    QString libraryError_;
    SettingsStore& stored_;
    FocusSession& focus_;
    VoiceTraining& voiceTraining_;
    QString builtInPath_;

    // 注意：blackboard_ / windowLayers_ 必须比 pets_ 先声明、后析构。
    // PetInstance 析构时会回调 manager_.blackboard().removeSlot() 与
    // manager_.windowLayers().unregisterPet()，若它们先于 pets_ 析构会触发 use-after-free。
    PetBlackboard blackboard_;
#ifdef Q_OS_MACOS
    MacWindowLayerCoordinator windowLayers_;
#endif
    std::vector<std::unique_ptr<PetInstance>> pets_;
    std::function<void(QMenu&)> hotkeyMenuBuilder_;
    std::unique_ptr<HotkeyPreferencesBridge> hotkeyBridge_;
    QPointer<PreferencesDialog> preferencesDialog_;
    QQueue<QPair<QString, bool>> pendingImports_;
    QString workingImport_;
    struct FormationFollowState {
        qint64 dispatchAtMs = 0;
        qint64 nextRetargetAtMs = 0;
        int retargetIntervalMs = 280;
        double speedScale = 2.0;
        QPointF lastTargetTopLeft;
        bool hasDispatched = false;
        bool active = false;
    };

    QTimer reminderTimer_;
    QTimer flockTimer_;
    QTimer formationFollowTimer_;
    QTimer formationRestoreTimer_;
    FormationMode formationMode_ = FormationMode::None;
    int pendingSpaceTransitCount_ = 0;
    bool pendingFormationRestoreAfterTransit_ = false;
    QString formationLeaderId_;
    QString lastInteractedRoleId_;
    QString formationDraggedRoleId_;
    QPointF formationAnchor_;
    QHash<QString, QPointF> formationOffsets_;
    QHash<QString, FormationFollowState> formationFollowStates_;
    qint64 lastMicroBubbleMs_ = 0;
    qint64 lastAiBanterMs_ = 0;
    qint64 lastLeaderAttemptMs_ = 0;
    bool aiBanterInProgress_ = false;
    int reminderCursor_ = 0;
    bool drainingImports_ = false;
    bool libraryDialogOpen_ = false;
    bool hidden_ = false;
    bool quitting_ = false;
    bool tornDown_ = false;
};
