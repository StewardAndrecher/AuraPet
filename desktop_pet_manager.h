#pragma once

#include "pet_flock.h"
#include "pet_instance.h"
#include "role_library.h"
#include "space_transit.h"

#ifdef Q_OS_MACOS
#include "mac_window_layer.h"
#elif defined(Q_OS_WIN)
#include "win_window_layer.h"
#endif

#include <QObject>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <vector>

class FocusSession;
class PetFocusChatController;
class PetFormationController;
class PetImportQueueController;
class PetLifecycleController;
class PetMenuController;
class PreferencesDialog;
class QMenu;
class QScreen;
class QWidget;
class SettingsStore;
class VoiceTraining;
struct ForegroundContext;
struct HotkeyPreferencesBridge;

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

    PetFormationController& formationController() { return *formation_; }
    const std::vector<std::unique_ptr<PetInstance>>& pets() const;
    PetInstance* findPet(const QString& roleId) const;

    bool startInitialPets(const QString& commandLineAsset, const QString& legacyPath,
                          const QString& soleWorkingGif, QString& error);

    qsizetype petCount() const;
    int petIndex(const QString& roleId) const;
    QStringList activeRoleIds() const;
    bool isDesktopHidden() const;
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
    std::optional<PetWindowLayerMode> uniformLayerMode() const;
    void setAllLayerMode(PetWindowLayerMode mode);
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
#elif defined(Q_OS_WIN)
    WinWindowLayerCoordinator& windowLayers() { return windowLayers_; }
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

    FormationMode formationMode() const;
    QString formationLeaderId() const;
    bool formationEdgeReflow() const;
    void setFormationEdgeReflow(bool enabled);
    void setFormation(FormationMode mode, const QString& leaderRoleId);
    void cycleFormation(const QString& leaderRoleId);
    void onFormationMemberDragged(const QString& roleId, const QPoint& delta);
    void onFormationMemberDragFinished(const QString& roleId);
    void onFormationMemberTethered(const QString& roleId, const QPointF& targetTopLeft);
    void onPetSpaceTransitFinished(const QString& roleId);
    void setLastInteractedRole(const QString& roleId) { lastInteractedRoleId_ = roleId; }

    void setHotkeyMenuBuilder(std::function<void(QMenu&)> builder);
    void setupGlobalMenu(QMenu& target, bool isTrayMenu = false);
    void populateAppSettingsMenu(QMenu& settingsMenu, QWidget* dialogParent = nullptr);
    void recordInteraction();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    RoleLibrary& library_;
    QString libraryError_;
    SettingsStore& stored_;
    FocusSession& focus_;
    VoiceTraining& voiceTraining_;
    QString builtInPath_;

    // 严禁调整声明顺序：blackboard_ / windowLayers_ 必须先于 lifecycle_ 声明、后于 lifecycle_ 析构。
    // PetInstance 析构时会回调 manager_.blackboard().removeSlot() 与
    // manager_.windowLayers().unregisterPet()，lifecycle_ 放在最后以保证其持有的 pets_ 最先析构。
    PetBlackboard blackboard_;
#ifdef Q_OS_MACOS
    MacWindowLayerCoordinator windowLayers_;
#elif defined(Q_OS_WIN)
    WinWindowLayerCoordinator windowLayers_;
#endif
    std::unique_ptr<HotkeyPreferencesBridge> hotkeyBridge_;
    QPointer<PreferencesDialog> preferencesDialog_;
    QString lastInteractedRoleId_;
    bool quitting_ = false;
    bool tornDown_ = false;

    std::unique_ptr<PetFormationController> formation_;
    std::unique_ptr<PetFocusChatController> focusChat_;
    std::unique_ptr<PetImportQueueController> importQueue_;
    std::unique_ptr<PetMenuController> menu_;
    std::unique_ptr<PetLifecycleController> lifecycle_;
};
