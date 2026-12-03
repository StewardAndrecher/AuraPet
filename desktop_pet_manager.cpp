#include "desktop_pet_manager.h"
#include "app_updater.h"
#include "chat_session.h"
#include "focus_session.h"
#include "mac_companion_services.h"
#include "pet_focus_chat_controller.h"
#include "pet_formation_controller.h"
#include "pet_import_queue_controller.h"
#include "pet_keybindings.h"
#include "pet_lifecycle_controller.h"
#include "pet_menu_controller.h"
#include "preferences_dialog.h"
#include "settings_store.h"

#include <QAbstractSpinBox>
#include <QApplication>
#include <QCoreApplication>
#include <QCursor>
#include <QDialog>
#include <QKeyEvent>
#include <QKeySequenceEdit>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QThreadPool>
#include <QTimer>

#include <utility>

DesktopPetManager::DesktopPetManager(RoleLibrary& library, const QString& libraryError,
                                     SettingsStore& stored, FocusSession& focus,
                                     VoiceTraining& voiceTraining, QString builtInPath)
    : library_(library),
      libraryError_(libraryError),
      stored_(stored),
      focus_(focus),
      voiceTraining_(voiceTraining),
      builtInPath_(std::move(builtInPath)),
      formation_(std::make_unique<PetFormationController>(*this)),
      focusChat_(std::make_unique<PetFocusChatController>(*this)),
      importQueue_(std::make_unique<PetImportQueueController>(*this)),
      menu_(std::make_unique<PetMenuController>(*this)),
      lifecycle_(std::make_unique<PetLifecycleController>(*this))
{
    if (qApp) {
        qApp->installEventFilter(this);
    }
}

DesktopPetManager::~DesktopPetManager()
{
    if (qApp) {
        qApp->removeEventFilter(this);
    }
    prepareForQuit();
}

const std::vector<std::unique_ptr<PetInstance>>& DesktopPetManager::pets() const
{
    return lifecycle_->pets();
}

PetInstance* DesktopPetManager::findPet(const QString& roleId) const
{
    return lifecycle_->findPet(roleId);
}

bool DesktopPetManager::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() != QEvent::KeyPress) {
        return QObject::eventFilter(watched, event);
    }
    const auto& activePets = pets();
    if (!activePets.empty()) {
        QWidget* focused = QApplication::focusWidget();
        if (focused && (qobject_cast<QLineEdit*>(focused) || qobject_cast<QPlainTextEdit*>(focused)
                        || qobject_cast<QTextEdit*>(focused) || qobject_cast<QKeySequenceEdit*>(focused)
                        || qobject_cast<QAbstractSpinBox*>(focused))) {
            return QObject::eventFilter(watched, event);
        }
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        if (const auto action = matchPetKeyEvent(stored_.native(), *keyEvent)) {
            PetInstance* target = nullptr;
            const QPoint cursor = QCursor::pos();
            for (const auto& pet : activePets) {
                if (pet->window().isVisible() && pet->window().frameGeometry().contains(cursor)) {
                    target = pet.get();
                    break;
                }
            }
            if (!target && focused) {
                QWidget* top = focused->window();
                for (const auto& pet : activePets) {
                    if (&pet->window() == top) {
                        target = pet.get();
                        break;
                    }
                }
            }
            if (!target && !lastInteractedRoleId_.isEmpty()) {
                target = findPet(lastInteractedRoleId_);
            }
            if (!target) {
                for (const auto& pet : activePets) {
                    if (pet->window().isVisible()) {
                        target = pet.get();
                        break;
                    }
                }
            }
            if (target && target->handleAction(*action)) {
                keyEvent->accept();
                return true;
            }
        }
    }
    return QObject::eventFilter(watched, event);
}

void DesktopPetManager::recordInteraction()
{
    focus_.recordInteraction();
}

bool DesktopPetManager::startInitialPets(const QString& commandLineAsset, const QString& legacyPath,
                                         const QString& soleWorkingGif, QString& error)
{
    return lifecycle_->startInitialPets(commandLineAsset, legacyPath, soleWorkingGif, error);
}

qsizetype DesktopPetManager::petCount() const
{
    return lifecycle_->petCount();
}

int DesktopPetManager::petIndex(const QString& roleId) const
{
    return lifecycle_->petIndex(roleId);
}

QStringList DesktopPetManager::activeRoleIds() const
{
    return lifecycle_->activeRoleIds();
}

bool DesktopPetManager::isDesktopHidden() const
{
    return lifecycle_->isDesktopHidden();
}

void DesktopPetManager::setDesktopHidden(bool hidden)
{
    lifecycle_->setDesktopHidden(hidden);
}

void DesktopPetManager::toggleDesktopVisibility()
{
    lifecycle_->toggleDesktopVisibility();
}

void DesktopPetManager::showAndRaiseAll()
{
    lifecycle_->showAndRaiseAll();
}

bool DesktopPetManager::anyClickThrough() const
{
    for (const auto& pet : pets()) {
        if (pet->clickThrough()) {
            return true;
        }
    }
    return false;
}

void DesktopPetManager::setAllClickThrough(bool enabled)
{
    for (const auto& pet : pets()) {
        pet->setClickThrough(enabled);
    }
}

bool DesktopPetManager::allRoaming() const
{
    const auto& activePets = pets();
    if (activePets.empty()) {
        return true;
    }
    for (const auto& pet : activePets) {
        if (!pet->roaming()) {
            return false;
        }
    }
    return true;
}

void DesktopPetManager::setAllRoaming(bool enabled)
{
    for (const auto& pet : pets()) {
        pet->setRoaming(enabled);
    }
}

bool DesktopPetManager::allLockedInPlace() const
{
    const auto& activePets = pets();
    if (activePets.empty()) {
        return false;
    }
    for (const auto& pet : activePets) {
        if (!pet->lockedInPlace()) {
            return false;
        }
    }
    return true;
}

void DesktopPetManager::setAllLockedInPlace(bool locked)
{
    for (const auto& pet : pets()) {
        pet->setLockedInPlace(locked, false);
    }
}

void DesktopPetManager::setAllScalePercent(int scalePercent)
{
    for (const auto& pet : pets()) {
        pet->resizePet(scalePercent);
    }
    if (formation_->mode() != FormationMode::None) {
        formation_->updatePositions(true);
    }
}

bool DesktopPetManager::primaryScreenOnly() const
{
    return stored_.primaryScreenOnly();
}

bool DesktopPetManager::normalizeVisualSize() const
{
    return stored_.normalizeVisualSize();
}

int DesktopPetManager::targetVisualSizePx() const
{
    return stored_.targetVisualSizePx();
}

void DesktopPetManager::setVisualSizeNormalization(bool enabled, int targetVisualPx)
{
    stored_.setNormalizeVisualSize(enabled);
    stored_.setTargetVisualSizePx(targetVisualPx);
    const int appliedPx = stored_.targetVisualSizePx();
    for (const auto& pet : pets()) {
        pet->window().setVisualSizeNormalization(enabled, appliedPx);
        pet->saveState(true);
    }
    if (formation_->mode() != FormationMode::None) {
        formation_->updatePositions(true);
    }
}

bool DesktopPetManager::allFollowSpaces() const
{
    const auto& activePets = pets();
    if (activePets.empty()) {
        return stored_.followAllSpaces({});
    }
    for (const auto& pet : activePets) {
        if (!pet->followAllSpaces()) {
            return false;
        }
    }
    return true;
}

void DesktopPetManager::setAllFollowSpaces(bool enabled)
{
    stored_.native().setValue(QStringLiteral("pet/followAllSpaces"), enabled);
    for (const auto& pet : pets()) {
        pet->setFollowAllSpaces(enabled);
    }
}

SpaceTransitMode DesktopPetManager::spaceTransitMode() const
{
    return stored_.spaceTransitMode();
}

void DesktopPetManager::setSpaceTransitMode(SpaceTransitMode mode)
{
    stored_.setSpaceTransitMode(mode);
}

bool DesktopPetManager::allAlwaysOnTop() const
{
    const auto& activePets = pets();
    if (activePets.empty()) {
        return stored_.alwaysOnTop({});
    }
    for (const auto& pet : activePets) {
        if (!pet->alwaysOnTop()) {
            return false;
        }
    }
    return true;
}

void DesktopPetManager::setAllAlwaysOnTop(bool enabled)
{
    setAllLayerMode(enabled ? PetWindowLayerMode::AlwaysOnTop : PetWindowLayerMode::Normal);
}

std::optional<PetWindowLayerMode> DesktopPetManager::uniformLayerMode() const
{
    const auto& activePets = pets();
    if (activePets.empty()) {
        return stored_.layerMode({});
    }
    const PetWindowLayerMode first = activePets.front()->layerMode();
    for (const auto& pet : activePets) {
        if (pet->layerMode() != first) {
            return std::nullopt;
        }
    }
    return first;
}

void DesktopPetManager::setAllLayerMode(PetWindowLayerMode mode)
{
    stored_.setLayerMode({}, mode);
    for (const auto& pet : pets()) {
        pet->setLayerMode(mode);
    }
}

bool DesktopPetManager::showActivityMeter() const
{
    return stored_.showActivityMeter();
}

void DesktopPetManager::setShowActivityMeter(bool enabled)
{
    stored_.setShowActivityMeter(enabled);
    for (const auto& pet : pets()) {
        pet->setActivityMeterEnabled(enabled);
    }
}

bool DesktopPetManager::chatRoleWaitCue() const
{
    return stored_.chatRoleWaitCue();
}

void DesktopPetManager::setChatRoleWaitCue(bool enabled)
{
    stored_.setChatRoleWaitCue(enabled);
    for (const auto& pet : pets()) {
        pet->syncChatFeedbackPreferences();
    }
}

bool DesktopPetManager::chatSendSound() const
{
    return stored_.chatSendSound();
}

void DesktopPetManager::setChatSendSound(bool enabled)
{
    stored_.setChatSendSound(enabled);
    for (const auto& pet : pets()) {
        pet->syncChatFeedbackPreferences();
    }
}

bool DesktopPetManager::multiPetFlockEnabled() const
{
    return stored_.multiPetFlockEnabled();
}

void DesktopPetManager::setMultiPetFlockEnabled(bool enabled)
{
    stored_.setMultiPetFlockEnabled(enabled);
}

bool DesktopPetManager::multiPetAiBanterEnabled() const
{
    return stored_.multiPetAiBanterEnabled();
}

void DesktopPetManager::setMultiPetAiBanterEnabled(bool enabled)
{
    stored_.setMultiPetAiBanterEnabled(enabled);
}

bool DesktopPetManager::qwenIdleUnloadEnabled() const
{
    return stored_.qwenIdleUnloadEnabled();
}

void DesktopPetManager::setQwenIdleUnloadEnabled(bool enabled)
{
    stored_.setQwenIdleUnloadEnabled(enabled);
    focusChat_->syncQwenVoicePoolConfig();
}

int DesktopPetManager::qwenMaxWorkers() const
{
    return stored_.qwenMaxWorkers();
}

void DesktopPetManager::setQwenMaxWorkers(int count)
{
    stored_.setQwenMaxWorkers(count);
    focusChat_->syncQwenVoicePoolConfig();
}

void DesktopPetManager::syncQwenVoicePoolConfig()
{
    focusChat_->syncQwenVoicePoolConfig();
}

void DesktopPetManager::onUserChatStarted(const QString& activeRoleId)
{
    focusChat_->onUserChatStarted(activeRoleId);
}

BehaviorTuning DesktopPetManager::behaviorTuning() const
{
    return stored_.behaviorTuning();
}

void DesktopPetManager::setBehaviorTuning(const BehaviorTuning& tuning)
{
    stored_.setBehaviorTuning(tuning);
    const BehaviorTuning applied = stored_.behaviorTuning();
    for (const auto& pet : pets()) {
        pet->applyBehaviorTuning(applied);
    }
}

void DesktopPetManager::openBehaviorTuningDialog(QWidget* parent)
{
    openPreferencesDialog(parent, 2);
}

void DesktopPetManager::setHotkeyPreferencesBridge(const HotkeyPreferencesBridge& bridge)
{
    hotkeyBridge_ = std::make_unique<HotkeyPreferencesBridge>(bridge);
}

void DesktopPetManager::openPreferencesDialog(QWidget* parent, int initialPage)
{
    Q_UNUSED(parent);
    if (preferencesDialog_) {
        preferencesDialog_->selectPage(initialPage);
        preferencesDialog_->show();
        preferencesDialog_->raise();
        preferencesDialog_->activateWindow();
        return;
    }
    const HotkeyPreferencesBridge bridge = hotkeyBridge_ ? *hotkeyBridge_ : HotkeyPreferencesBridge{};
    auto* dialog = new PreferencesDialog(*this, bridge, nullptr);
    dialog->setWindowModality(Qt::NonModal);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    preferencesDialog_ = dialog;
    dialog->selectPage(initialPage);
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void DesktopPetManager::openReleasesPage() const
{
    AppUpdater::checkForUpdates(nullptr, false);
}

void DesktopPetManager::requestQuit()
{
    if (quitting_) {
        return;
    }
    quitting_ = true;
    focusChat_->stopTimers();
    formation_->stopTimers();
    if (preferencesDialog_) {
        preferencesDialog_->hide();
        delete preferencesDialog_.data();
        preferencesDialog_.clear();
    }
    const auto windows = QApplication::topLevelWidgets();
    for (QWidget* w : windows) {
        if (!w) {
            continue;
        }
        if (auto* dlg = qobject_cast<QDialog*>(w)) {
            dlg->reject();
            dlg->hide();
        } else if (auto* menu = qobject_cast<QMenu*>(w)) {
            menu->hide();
        }
    }
    while (auto* modal = QApplication::activeModalWidget()) {
        modal->close();
        if (QApplication::activeModalWidget() == modal) {
            break;
        }
    }
    QTimer::singleShot(0, qApp, [this] {
        prepareForQuit();
        QCoreApplication::exit(0);
    });
}

void DesktopPetManager::prepareForQuit()
{
    if (tornDown_) {
        return;
    }
    tornDown_ = true;
    quitting_ = true;
    focusChat_->stopTimers();
    formation_->stopTimers();
    focus_.flushPendingStatistics();
    saveAllStates();
    if (preferencesDialog_) {
        preferencesDialog_->hide();
        delete preferencesDialog_.data();
        preferencesDialog_.clear();
    }
    const auto windows = QApplication::topLevelWidgets();
    for (QWidget* w : windows) {
        if (auto* dlg = qobject_cast<QDialog*>(w)) {
            dlg->reject();
            dlg->hide();
        }
    }
    lifecycle_->hideAndClearAllPets();
    ChatSession::flushPendingWrites(2000);
    QThreadPool::globalInstance()->waitForDone(2000);
}

void DesktopPetManager::publishSocialAd(AdKind kind, const QString& sourceRoleId, const QPointF& center,
                                        double radius, int maxSlots, qint64 ttlMs, const QString& payload)
{
    focusChat_->publishSocialAd(kind, sourceRoleId, center, radius, maxSlots, ttlMs, payload);
}

FocusMotionPolicy DesktopPetManager::focusMotionPolicy() const
{
    return stored_.focusMotionPolicy();
}

void DesktopPetManager::setFocusMotionPolicy(FocusMotionPolicy policy)
{
    stored_.setFocusMotionPolicy(policy);
    for (const auto& pet : pets()) {
        pet->syncQuietMode();
    }
}

ForegroundContext DesktopPetManager::currentForegroundContext() const
{
    ForegroundContext fg = queryForegroundContext();
#ifdef Q_OS_MACOS
    if (!fg.selfAppActive && windowLayers_.isCurrentSpaceFullScreen()) {
        fg.externalFullScreen = true;
    }
#endif
    return fg;
}

void DesktopPetManager::setPrimaryScreenOnly(bool primaryOnly)
{
    stored_.setPrimaryScreenOnly(primaryOnly);
    for (const auto& pet : pets()) {
        pet->applyPrimaryOnly(primaryOnly);
    }
}

void DesktopPetManager::moveAllToDisplay(const QScreen* screen)
{
    lifecycle_->moveAllToDisplay(screen);
}

void DesktopPetManager::clampAllToScreen()
{
    lifecycle_->clampAllToScreen();
}

void DesktopPetManager::saveAllStates()
{
    lifecycle_->saveAllStates();
}

void DesktopPetManager::applyActiveRoles(const QStringList& requestedIds, bool multiPetEnabled)
{
    lifecycle_->applyActiveRoles(requestedIds, multiPetEnabled);
}

void DesktopPetManager::dismissRole(const QString& roleId)
{
    lifecycle_->dismissRole(roleId);
}

void DesktopPetManager::refreshRole(const QString& roleId, bool reloadIdleAsset)
{
    lifecycle_->refreshRole(roleId, reloadIdleAsset);
}

void DesktopPetManager::refreshAllMetadata()
{
    lifecycle_->refreshAllMetadata();
}

void DesktopPetManager::handleRoleRemoved(const QString& roleId)
{
    lifecycle_->handleRoleRemoved(roleId);
}

void DesktopPetManager::openRoleLibrary(const QString& preferredRole)
{
    lifecycle_->openRoleLibrary(preferredRole);
}

void DesktopPetManager::promptFirstPetImport()
{
    importQueue_->promptFirstPetImport();
}

void DesktopPetManager::pickAndImportAsset(bool preview)
{
    importQueue_->pickAndImportAsset(preview);
}

void DesktopPetManager::enqueueImport(const QString& path, bool preview)
{
    importQueue_->enqueueImport(path, preview);
}

void DesktopPetManager::backupLibrary(QWidget* parent)
{
    importQueue_->backupLibrary(parent);
}

FormationMode DesktopPetManager::formationMode() const
{
    return formation_->mode();
}

QString DesktopPetManager::formationLeaderId() const
{
    return formation_->leaderId();
}

bool DesktopPetManager::formationEdgeReflow() const
{
    return formation_->edgeReflow();
}

void DesktopPetManager::setFormationEdgeReflow(bool enabled)
{
    formation_->setEdgeReflow(enabled);
}

void DesktopPetManager::setFormation(FormationMode mode, const QString& leaderRoleId)
{
    formation_->setFormation(mode, leaderRoleId);
}

void DesktopPetManager::cycleFormation(const QString& leaderRoleId)
{
    formation_->cycleFormation(leaderRoleId);
}

void DesktopPetManager::onFormationMemberDragged(const QString& roleId, const QPoint& delta)
{
    formation_->onMemberDragged(roleId, delta);
}

void DesktopPetManager::onFormationMemberDragFinished(const QString& roleId)
{
    formation_->onMemberDragFinished(roleId);
}

void DesktopPetManager::onFormationMemberTethered(const QString& roleId, const QPointF& targetTopLeft)
{
    formation_->onMemberTethered(roleId, targetTopLeft);
}

void DesktopPetManager::onPetSpaceTransitFinished(const QString& roleId)
{
    formation_->onPetSpaceTransitFinished(roleId);
}

void DesktopPetManager::setHotkeyMenuBuilder(std::function<void(QMenu&)> builder)
{
    menu_->setHotkeyMenuBuilder(std::move(builder));
}

void DesktopPetManager::setupGlobalMenu(QMenu& target, bool isTrayMenu)
{
    menu_->setupGlobalMenu(target, isTrayMenu);
}

void DesktopPetManager::populateAppSettingsMenu(QMenu& settingsMenu, QWidget* dialogParent)
{
    menu_->populateAppSettingsMenu(settingsMenu, dialogParent);
}
