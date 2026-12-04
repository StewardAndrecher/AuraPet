#include "pet_instance.h"
#include "action_editor.h"
#include "chat_dialog.h"
#include "desktop_pet_manager.h"
#include "focus_session.h"
#include "mac_companion_services.h"
#include "pet_asset.h"
#include "pet_menu_theme.h"
#include "role_actions.h"
#include "role_library_dialog.h"
#include "role_package.h"
#include "settings_store.h"
#include "voice_service_dialog.h"
#include "voice_training.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCursor>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMessageBox>
#include <QMetaObject>
#include <QPointer>
#include <QRandomGenerator>
#include <QScopedValueRollback>
#include <QScreen>
#include <QSignalBlocker>
#include <QTimer>
#include <QWidgetAction>
#include <QtConcurrentRun>

#include <utility>

namespace {
QPoint chooseSpawnPosition(const PetWindow& window, const QList<QRect>& occupied)
{
    const auto* screen = QGuiApplication::primaryScreen();
    if (!screen) {
        return QPoint(24 + occupied.size() * 64, 24);
    }
    const QRect area = screen->availableGeometry();
    const int w = qMax(64, window.width());
    const int h = qMax(64, window.height());
    const int stepX = w + 28;
    const int stepY = h + 28;
    const int startX = qMax(area.left() + 16, area.right() - w - 24);
    const int startY = qMax(area.top() + 16, area.bottom() - h - 24);

    for (int row = 0; row < 6; ++row) {
        const int y = qMax(area.top() + 16, startY - row * stepY);
        for (int col = 0; col < 12; ++col) {
            const int x = startX - col * stepX;
            if (x < area.left() + 12 && col > 0) {
                break;
            }
            const QPoint candidate(qMax(area.left(), x), y);
            const QRect box(candidate, QSize(w, h));
            const QRect core = box.adjusted(18, 18, -18, -18);
            bool collides = false;
            for (const QRect& other : occupied) {
                if (core.intersects(other.adjusted(18, 18, -18, -18))) {
                    collides = true;
                    break;
                }
            }
            if (!collides) {
                return candidate;
            }
        }
    }
    return QPoint(startX, startY);
}
} // namespace

PetInstance::PetInstance(DesktopPetManager& manager, const QString& roleId)
    : manager_(manager),
      roleId_(roleId),
      focusNotice_(window_),
      activityMeter_(window_),
      treatEffect_(window_),
      movement_(window_, [this](double percent) { activityMeter_.setActivity(percent); }),
      tether_(window_, movement_),
      companionEvents_(manager.stored().native()),
      chat_(manager.library(), manager.stored().native()),
      voice_(manager.stored().native()),
      chatOverlay_(window_, chat_, &voice_)
{
    window_.setPrimaryOnly(manager_.stored().primaryScreenOnly());
    stateSaveTimer_.setSingleShot(true);
    stateSaveTimer_.setInterval(800);
    connect(&stateSaveTimer_, &QTimer::timeout, this, [this] { saveState(false); });
    window_.layoutChanged = [this] { scheduleSaveState(); };
    window_.draggedBy = [this](const QPoint& delta) {
        manager_.onFormationMemberDragged(roleId_, delta);
    };
    window_.keyPressed = [this](const QKeyEvent& event) {
        const auto matched = matchPetKeyEvent(manager_.stored().native(), event);
        return matched ? handleAction(*matched) : false;
    };
    window_.importFile = [this](const QString& path) { manager_.enqueueImport(path, true); };

#ifdef Q_OS_MACOS
    spaceTransitTimer_.setInterval(16);
    spaceTransitTimer_.setTimerType(Qt::PreciseTimer);
    connect(&spaceTransitTimer_, &QTimer::timeout, this, &PetInstance::tickSpaceTransit);
#endif
    chatOverlay_.zoomRequested = [this](const QKeyEvent& key) { return window_.applyZoomKey(key); };
    connect(&chatOverlay_, &PetChatOverlay::activityChanged, &window_,
            [this](bool active) {
                chatActivity_ = active;
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
                manager_.windowLayers().setPetInteracting(window_, active);
#endif
            });
    connect(&chatOverlay_, &PetChatOverlay::interactionSent, &window_,
            [this] {
                companionEvents_.interacted(QDateTime::currentDateTime());
                manager_.recordInteraction();
                manager_.onUserChatStarted(roleId_);
                window_.playListenAck();
                manager_.publishSocialAd(AdKind::UserChat, roleId_, QPointF(window_.frameGeometry().center()),
                                         320.0, 2, 7000);
            });
    connect(&chatOverlay_, &PetChatOverlay::waitingStateChanged, &window_,
            [this](bool waiting) {
                window_.setThinkingBreath(waiting);
            });
    connect(&chat_, &ChatSession::replyFinished, &window_,
            [this](const QString& text, const QString& error) {
                pendingDoubleClickSpeech_ = false;
                if (pendingBanterCallback_) {
                    auto cb = std::exchange(pendingBanterCallback_, {});
                    cb(error.isEmpty() ? text : QString{});
                }
            });
    movement_.softSeparationHook = [this](const QPointF& selfCenter) -> QPointF {
        if (manager_.petCount() < 2 || !manager_.multiPetFlockEnabled() || effectiveRhythm_ == EffectiveRhythm::Focus) {
            return {};
        }
        const double r = personalityTraits(personality_).personalSpacePx;
        return DesktopSpatialPlanner::computeSoftSeparation(
            selfCenter, r, manager_.blackboard().slotsMap(), manager_.blackboard().exclusionRects(), roleId_);
    };
    connect(&chatOverlay_, &PetChatOverlay::activityChanged, &movement_, &RandomMovement::setSuspended);
    connect(&chatOverlay_, &PetChatOverlay::activityMeterVisibilityChanged, &activityMeter_, &ActivityMeter::setRevealed);
    window_.dragStateChanged = [this](bool dragging) {
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
        manager_.windowLayers().setPetDragging(window_, dragging);
#endif
        chatOverlay_.setDragging(dragging);
        activityMeter_.setSuppressed(dragging);
        if (!dragging) {
            manager_.onFormationMemberDragFinished(roleId_);
        }
    };
    tether_.aimingChanged = [this](bool aiming) {
        chatOverlay_.setAiming(aiming);
        activityMeter_.setSuppressed(aiming || window_.isDragging());
    };
    tether_.targetChosen = [this](const QPointF& landingCenter) {
        manager_.onFormationMemberTethered(roleId_, landingCenter);
    };
    setActivityMeterEnabled(manager_.showActivityMeter());
    syncChatFeedbackPreferences();

    window_.clickRequested = [this] {
#ifdef Q_OS_MACOS
        cancelSpaceTransit(true);
#endif
        companionEvents_.interacted(QDateTime::currentDateTime());
        manager_.recordInteraction();
        chat_.setRole(roleId_, false, roleName_);
        chatOverlay_.focusInput();
    };

    connect(&chat_, &ChatSession::proactiveFailed, &window_, [this] {
        const bool userTriggered = std::exchange(pendingDoubleClickSpeech_, false);
        if (!manager_.focus().quiet() && window_.isVisible()) {
            if (!playRandomSpeechFromShareAsync(cachedShareMeta_, userTriggered) && userTriggered) {
                window_.playBounce();
            }
        }
    });

    window_.doubleClickRequested = [this] {
        if (manager_.focus().quiet() || roleId_.isEmpty() || isSpeechRequestInFlight()) {
            return;
        }
        companionEvents_.interacted(QDateTime::currentDateTime());
        manager_.recordInteraction();
        chatOverlay_.releaseInputFocus();
        chat_.setRole(roleId_, false, roleName_);
        playEventAction(companionEvents_.binding(CompanionEvent::DoubleClick));
        const bool aiEnabled = randomSpeechConfig(cachedShareMeta_.behavior).withAi;
        if (aiEnabled) {
            pendingDoubleClickSpeech_ = true;
            chatOverlay_.expectInteractiveSpeech();
            if (chat_.speak()) {
                return;
            }
            pendingDoubleClickSpeech_ = false;
            chatOverlay_.expectInteractiveSpeech(false);
        }
        if (!playRandomSpeechFromShareAsync(cachedShareMeta_, true)) {
            window_.playBounce();
        }
    };

    buildContextMenu();
    tether_.menuRequested = [this](QPoint position) {
#ifndef Q_OS_MACOS
        activateAppForPopup(window_);
#endif
        contextMenu_.popup(position);
        preparePopupWindow(contextMenu_);
    };
}

PetInstance::~PetInstance()
{
    manager_.blackboard().removeSlot(roleId_);
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    manager_.windowLayers().unregisterPet(window_);
#endif
    saveState();
}

QString PetInstance::resolveRoleName() const
{
    if (roleId_ == RoleLibrary::builtInId()) {
        return RoleLibrary::builtInName();
    }
    if (manager_.library().available()) {
        QString err;
        for (const auto& entry : manager_.library().entries(err)) {
            if (entry.id == roleId_) {
                return entry.name;
            }
        }
    }
    return QStringLiteral("桌宠");
}

bool PetInstance::initialize(const QList<QRect>& occupiedRects, QString& error)
{
    if (roleId_ != RoleLibrary::builtInId() && !manager_.library().available()) {
        error = QStringLiteral("角色库尚未打开。");
        return false;
    }
    auto asset = loadRoleAction(manager_.library(), roleId_, ActionSlot::Idle, manager_.builtInPath(), error);
    if (!asset && roleId_ == RoleLibrary::builtInId() && !error.isEmpty()) {
        error.clear();
        asset = loadPetAsset(manager_.builtInPath(), error);
    }
    if (!asset) {
        return false;
    }

    roleName_ = resolveRoleName();
    window_.setWindowTitle(QStringLiteral("AuraPet · %1").arg(roleName_));

    QString shareErr;
    auto share = manager_.library().shareFor(roleId_, shareErr, false);
    if (shareErr.isEmpty() && !share.corpusTexts.isEmpty()) {
        bool missingRef = false;
        for (const auto& tag : {QStringLiteral("zh"), QStringLiteral("ja"), QStringLiteral("en")}) {
            if (share.voices.contains(tag)) {
                continue;
            }
            const QString prefix = QStringLiteral("voice/corpus/%1/").arg(tag);
            for (auto it = share.corpusTexts.constBegin(); it != share.corpusTexts.constEnd(); ++it) {
                if (it.key().startsWith(prefix) && !it.value().toString().trimmed().isEmpty()) {
                    missingRef = true;
                    break;
                }
            }
            if (missingRef) {
                break;
            }
        }
        if (missingRef) {
            QString fullErr;
            auto fullShare = manager_.library().shareFor(roleId_, fullErr, true);
            if (fullErr.isEmpty() && ensureRoleReferenceVoices(fullShare)
                && manager_.library().saveShare(roleId_, fullShare, fullErr)) {
                share.voices = fullShare.voices;
            }
        }
    }
    cachedShareMeta_ = share;
    roleBehavior_ = share.behavior;
    roleCard_ = share.card;
    personality_ = manager_.stored().personality(roleId_, inferPersonalityPreset(roleName_, roleCard_));
    companionEvents_.setRole(roleId_, roleBehavior_, QDateTime::currentDateTime());

    companionMode_ = manager_.stored().companionMode(roleId_, roleBehavior_.value(QStringLiteral("kibble")).toString());
    loadedKibble_ = companionMode_ == CompanionMode::Play ? std::optional{PetTreat::HighKibble}
        : companionMode_ == CompanionMode::Focus ? std::optional{PetTreat::SlowKibble} : std::nullopt;
    movement_.setActivity(manager_.stored().activity(roleId_, 78.0));
    activityMeter_.setActivity(movement_.activity());

    roaming_ = manager_.stored().roaming(roleId_, roleBehavior_.value(QStringLiteral("randomMovement")));
    lockedInPlace_ = manager_.stored().native().value(QStringLiteral("pet/roles/%1/lockedInPlace").arg(roleId_), false).toBool();
    movement_.setTuning(manager_.behaviorTuning());
    movement_.setEnabled(roaming_ && !lockedInPlace_);

    chatOverlay_.reset();
    syncChatFeedbackPreferences();
    chat_.setRole(roleId_, true, roleName_);
    voice_.setPackagedVoices(roleId_, share.voices, share.card.value(QStringLiteral("voice")).toObject());
    if (!share.voices.isEmpty()) {
        const QJsonObject voicesCopy = share.voices;
        QTimer::singleShot(1500, this, [this, voicesCopy] {
            extractPackagedVoiceRefsAsync(voicesCopy);
        });
    }

    activityMeter_.setAsset(*asset);
    window_.setVisualSizeNormalization(manager_.normalizeVisualSize(), manager_.targetVisualSizePx());
    window_.setAsset(std::move(*asset), manager_.stored().scale(roleId_));

    const bool hasPos = manager_.stored().hasSavedPosition(roleId_);
    const bool allowLegacyPos = !hasPos && roleId_ == RoleLibrary::legacyId() && occupiedRects.isEmpty();
    const QPoint fallbackPos = chooseSpawnPosition(window_, occupiedRects);
    const QPoint targetPos = hasPos || allowLegacyPos
        ? manager_.stored().position(roleId_, fallbackPos, allowLegacyPos)
        : fallbackPos;
    window_.placeAt(targetPos, false);
    movement_.setAnchor(window_.pos());
    syncQuietMode();

    followAllSpaces_ = manager_.stored().followAllSpaces(roleId_);
    layerMode_ = manager_.stored().layerMode(roleId_);
    window_.setLayerMode(layerMode_);

    const bool passThrough = manager_.stored().clickThrough(roleId_);
    window_.setClickThrough(passThrough);
    if (quickControls_) {
        quickControls_->sync(roaming_, followAllSpaces_, alwaysOnTop(), passThrough);
    }

    saveState();
    if (!manager_.isDesktopHidden()) {
        window_.show();
    }
#ifdef Q_OS_MACOS
    manager_.windowLayers().registerPet(window_, followAllSpaces_, layerMode_);
#elif defined(Q_OS_WIN)
    manager_.windowLayers().registerPet(window_, layerMode_);
#endif
    return true;
}

void PetInstance::refreshFromLibrary(bool reloadIdleAsset)
{
    roleName_ = resolveRoleName();
    window_.setWindowTitle(QStringLiteral("AuraPet · %1").arg(roleName_));

    QString shareErr;
    auto share = manager_.library().shareFor(roleId_, shareErr, false);
    if (shareErr.isEmpty() && !share.corpusTexts.isEmpty()) {
        bool missingRef = false;
        for (const auto& tag : {QStringLiteral("zh"), QStringLiteral("ja"), QStringLiteral("en")}) {
            if (share.voices.contains(tag)) {
                continue;
            }
            const QString prefix = QStringLiteral("voice/corpus/%1/").arg(tag);
            for (auto it = share.corpusTexts.constBegin(); it != share.corpusTexts.constEnd(); ++it) {
                if (it.key().startsWith(prefix) && !it.value().toString().trimmed().isEmpty()) {
                    missingRef = true;
                    break;
                }
            }
            if (missingRef) {
                break;
            }
        }
        if (missingRef) {
            QString fullErr;
            auto fullShare = manager_.library().shareFor(roleId_, fullErr, true);
            if (fullErr.isEmpty() && ensureRoleReferenceVoices(fullShare)
                && manager_.library().saveShare(roleId_, fullShare, fullErr)) {
                share.voices = fullShare.voices;
            }
        }
    }
    cachedShareMeta_ = share;
    cachedActions_.clear();
    ++actionLoadGen_;
    roleBehavior_ = share.behavior;
    roleCard_ = share.card;
    personality_ = manager_.stored().personality(roleId_, inferPersonalityPreset(roleName_, roleCard_));
    companionEvents_.setRole(roleId_, roleBehavior_, QDateTime::currentDateTime());

    syncChatFeedbackPreferences();
    chat_.setRole(roleId_, true, roleName_);
    voice_.setPackagedVoices(roleId_, share.voices, share.card.value(QStringLiteral("voice")).toObject());
    extractPackagedVoiceRefsAsync(share.voices);

    if (reloadIdleAsset) {
        QString assetErr;
        auto asset = loadRoleAction(manager_.library(), roleId_, ActionSlot::Idle, manager_.builtInPath(), assetErr);
        if (!asset && roleId_ == RoleLibrary::builtInId()) {
            assetErr.clear();
            asset = loadPetAsset(manager_.builtInPath(), assetErr);
        }
        if (asset) {
            const QPoint currentPos = window_.pos();
            const int currentScale = window_.scalePercent();
            activityMeter_.setAsset(*asset);
            window_.setVisualSizeNormalization(manager_.normalizeVisualSize(), manager_.targetVisualSizePx());
            window_.setAsset(std::move(*asset), currentScale);
            window_.placeAt(currentPos, false);
        }
    }
}

void PetInstance::extractPackagedVoiceRefsAsync(const QJsonObject& voices)
{
    if (voices.isEmpty() || !manager_.library().available()) {
        return;
    }
    const QString dbPath = manager_.library().databasePath();
    if (dbPath.isEmpty() || dbPath == QStringLiteral(":memory:")) {
        return;
    }
    const quint64 gen = ++voiceRefGen_;
    const QString roleId = roleId_;
    const QPointer<PetInstance> guard(this);
    (void)QtConcurrent::run([guard, gen, dbPath, roleId, voices]() {
        const QDir refCacheDir(QFileInfo(dbPath).dir().filePath(QStringLiteral("voice-cache/refs")));
        if (!QDir().mkpath(refCacheDir.absolutePath())) {
            return;
        }
        RoleLibrary worker;
        QString err;
        if (!worker.openReadOnly(dbPath, err)) {
            return;
        }
        QMap<QString, QString> refFiles;
        for (auto it = voices.constBegin(); it != voices.constEnd(); ++it) {
            const QString relPath = it.value().toObject().value(QStringLiteral("ref_audio")).toString();
            if (relPath.isEmpty()) {
                continue;
            }
            const QString dstPath = refCacheDir.filePath(roleId + u'-' + it.key() + QStringLiteral(".wav"));
            const QByteArray wav = worker.roleRecording(roleId, relPath, err);
            if (!wav.isEmpty()) {
                QFile out(dstPath);
                if (out.size() != wav.size() && out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    out.write(wav);
                }
                if (QFileInfo::exists(dstPath)) {
                    refFiles.insert(it.key(), dstPath);
                }
            }
        }
        if (refFiles.isEmpty()) {
            return;
        }
        QMetaObject::invokeMethod(qApp, [guard, gen, roleId, refFiles = std::move(refFiles)]() mutable {
            if (!guard || guard->voiceRefGen_ != gen || guard->roleId_ != roleId) {
                return;
            }
            guard->voice_.setPackagedVoiceFiles(roleId, refFiles);
        }, Qt::QueuedConnection);
    });
}

void PetInstance::scheduleSaveState()
{
    if (!roleId_.isEmpty()) {
        stateSaveTimer_.start();
    }
}

void PetInstance::saveState(bool force)
{
    stateSaveTimer_.stop();
    if (roleId_.isEmpty()) {
        return;
    }
    const QPoint pos = window_.pos();
    const int scale = window_.scalePercent();
    const double act = movement_.activity();
    if (force || pos != lastSavedPos_ || scale != lastSavedScale_) {
        manager_.stored().saveRoleLayout(roleId_, pos, scale);
        lastSavedPos_ = pos;
        lastSavedScale_ = scale;
    }
    if (force || qAbs(act - lastSavedActivity_) >= 1.0) {
        manager_.stored().setActivity(roleId_, act);
        lastSavedActivity_ = act;
    }
}

void PetInstance::syncQuietMode()
{
    const bool dnd = manager_.focus().doNotDisturb();
    const bool focusTimerActive = manager_.focus().active()
        && manager_.focus().kind() == FocusSession::TimerKind::Focus;
    const bool quiet = manager_.focus().quiet();
    const bool freezeMotion = dnd
        || (focusTimerActive && manager_.focusMotionPolicy() == FocusMotionPolicy::CompletelyStill);
    movement_.setQuietMode(freezeMotion);
    voice_.setQuiet(quiet);
    chatOverlay_.setQuietMode(quiet);
    chat_.setVoiceFirst(voice_.available());
    chat_.setProactiveEnabled(!quiet);
    if (quiet) {
        chatOverlay_.dismissProactiveSpeech();
    }
    syncCompanionRhythm();
}

void PetInstance::applyPrimaryOnly(bool primaryOnly)
{
    window_.setPrimaryOnly(primaryOnly);
    clampToScreen();
}

void PetInstance::clampToScreen()
{
    tether_.cancel();
    window_.placeAt(window_.pos(), true);
    saveState();
}

void PetInstance::moveToDisplay(const QScreen* screen)
{
    if (screen) {
        window_.moveToDisplay(screen);
        saveState();
    }
}

bool PetInstance::clickThrough() const
{
    return window_.clickThrough();
}

void PetInstance::setClickThrough(bool enabled)
{
    window_.setClickThrough(enabled);
    manager_.stored().setClickThrough(roleId_, enabled);
    if (quickControls_) {
        quickControls_->sync(roaming_, followAllSpaces_, alwaysOnTop(), enabled);
    }
#ifdef Q_OS_MACOS
    manager_.windowLayers().updatePetPolicy(window_, followAllSpaces_, layerMode_);
#elif defined(Q_OS_WIN)
    manager_.windowLayers().updatePetPolicy(window_, layerMode_);
#endif
}

void PetInstance::setFollowAllSpaces(bool enabled)
{
    followAllSpaces_ = enabled;
    manager_.stored().setFollowAllSpaces(roleId_, enabled);
#ifdef Q_OS_MACOS
    if (!enabled) {
        cancelSpaceTransit(true);
    }
#endif
    if (quickControls_) {
        quickControls_->sync(roaming_, followAllSpaces_, alwaysOnTop(), clickThrough());
    }
#ifdef Q_OS_MACOS
    manager_.windowLayers().updatePetPolicy(window_, followAllSpaces_, layerMode_);
#endif
}

#ifdef Q_OS_MACOS
void PetInstance::prepareSpaceTransit(const QPoint& landingPos)
{
    chatOverlay_.closeInput();
    chatOverlay_.setSpaceTransitTarget(landingPos);
}

void PetInstance::startSpaceTransit(const SpaceTransitPlan& plan)
{
    spaceTransitTimer_.stop();
    spaceTransitPlan_ = plan;
    spaceTransitActive_ = true;
    tether_.cancel();
    chatOverlay_.closeInput();
    chatOverlay_.setSpaceTransitTarget(plan.landingPos.toPoint());
    movement_.setSpaceTransitActive(true);

    const auto initial = sampleSpaceTransit(spaceTransitPlan_, 0.0);
    window_.move(initial.position.toPoint());
    window_.setTransitPose(initial.leanDegrees, initial.scaleX, initial.scaleY);
    spaceTransitClock_.restart();
    spaceTransitTimer_.start();
}

void PetInstance::cancelSpaceTransit(bool clampToBounds)
{
    if (!spaceTransitActive_) {
        return;
    }
    spaceTransitTimer_.stop();
    spaceTransitActive_ = false;
    window_.resetTransitPose();
    if (clampToBounds && window_.isVisible()) {
        window_.placeAt(window_.pos(), false);
    }
    chatOverlay_.endSpaceTransit();
    movement_.finishSpaceTransit(window_.pos(), 1.2);
    manager_.onPetSpaceTransitFinished(roleId_);
}

void PetInstance::tickSpaceTransit()
{
    if (!spaceTransitActive_) {
        spaceTransitTimer_.stop();
        return;
    }
    if (!window_.isVisible() || window_.isDragging()) {
        cancelSpaceTransit(true);
        return;
    }

    const double elapsed = spaceTransitClock_.nsecsElapsed() / 1e9;
    const auto sample = sampleSpaceTransit(spaceTransitPlan_, elapsed);
    const QPoint nextPos = sample.position.toPoint();
    if (nextPos != window_.pos()) {
        window_.move(nextPos);
    }
    window_.setTransitPose(sample.leanDegrees, sample.scaleX, sample.scaleY);

    if (sample.finished) {
        spaceTransitTimer_.stop();
        spaceTransitActive_ = false;
        window_.resetTransitPose();
        window_.placeAt(spaceTransitPlan_.landingPos.toPoint(), false);
        chatOverlay_.endSpaceTransit();
        movement_.finishSpaceTransit(window_.pos(), 2.4);
        saveState(false);
        manager_.onPetSpaceTransitFinished(roleId_);
    }
}
#endif

void PetInstance::setAlwaysOnTop(bool enabled)
{
    setLayerMode(enabled ? PetWindowLayerMode::AlwaysOnTop : PetWindowLayerMode::Normal);
}

void PetInstance::setLayerMode(PetWindowLayerMode mode)
{
    layerMode_ = mode;
    manager_.stored().setLayerMode(roleId_, mode);
    if (quickControls_) {
        quickControls_->sync(roaming_, followAllSpaces_, alwaysOnTop(), clickThrough());
    }
    if (topLayerRadio_ && normalLayerRadio_ && secondLayerRadio_) {
        topLayerRadio_->setChecked(mode == PetWindowLayerMode::AlwaysOnTop);
        normalLayerRadio_->setChecked(mode == PetWindowLayerMode::Normal);
        secondLayerRadio_->setChecked(mode == PetWindowLayerMode::SecondLayer);
    }
#ifdef Q_OS_MACOS
    manager_.windowLayers().updatePetPolicy(window_, followAllSpaces_, layerMode_);
#elif defined(Q_OS_WIN)
    manager_.windowLayers().updatePetPolicy(window_, layerMode_);
#else
    window_.setLayerMode(mode);
#endif
}

bool PetInstance::roaming() const
{
    return roaming_;
}

void PetInstance::setRoaming(bool enabled)
{
    roaming_ = enabled;
    movement_.setEnabled(enabled && !lockedInPlace_ && !formationHold_);
    manager_.stored().setRoaming(roleId_, enabled);
    if (quickControls_) {
        quickControls_->sync(roaming_, followAllSpaces_, alwaysOnTop(), clickThrough());
    }
}

void PetInstance::setFormationHold(bool hold)
{
    formationHold_ = hold;
    movement_.setAnchor(window_.pos());
    movement_.setEnabled(roaming_ && !lockedInPlace_ && !formationHold_);
}

void PetInstance::cancelFormationMotion()
{
    movement_.cancelDestination();
    movement_.setAnchor(window_.pos());
}

void PetInstance::setLockedInPlace(bool locked, bool speakFeedback)
{
    if (lockedInPlace_ == locked) {
        return;
    }
    lockedInPlace_ = locked;
    manager_.stored().native().setValue(QStringLiteral("pet/roles/%1/lockedInPlace").arg(roleId_), locked);
    manager_.setLastInteractedRole(roleId_);
    if (locked) {
        movement_.cancelDestination();
        movement_.setEnabled(false);
        movement_.setAnchor(window_.pos());
        if (speakFeedback && window_.isVisible() && !manager_.focus().quiet()) {
            window_.playListenAck();
            const QString line = (QRandomGenerator::global()->bounded(2) == 0)
                ? QStringLiteral("我会在这好好待着。")
                : QStringLiteral("我在这里等你。");
            chatOverlay_.sayFixed(line);
        }
    } else {
        movement_.setAnchor(window_.pos());
        movement_.setEnabled(roaming_ && !formationHold_);
        if (speakFeedback && window_.isVisible() && !manager_.focus().quiet()) {
            window_.playBounce();
            chatOverlay_.sayFixed(QStringLiteral("好呀，我又可以自由活动啦。"));
        }
    }
}

bool PetInstance::handleAction(PetActionId action)
{
    manager_.setLastInteractedRole(roleId_);
    switch (action) {
    case PetActionId::ToggleLockInPlace:
        setLockedInPlace(!lockedInPlace_, true);
        return true;
    case PetActionId::ZoomIn:
        resizePet(window_.scalePercent() + 10);
        return true;
    case PetActionId::ZoomOut:
        resizePet(window_.scalePercent() - 10);
        return true;
    case PetActionId::ZoomReset:
        resizePet(100);
        return true;
    case PetActionId::ToggleRoaming:
        setRoaming(!roaming_);
        return true;
    case PetActionId::CycleFormation:
        manager_.cycleFormation(roleId_);
        return true;
    case PetActionId::PlayHappy:
        playRoleAction(ActionSlot::Happy, false, [this] { window_.playBounce(); });
        return true;
    case PetActionId::PlaySleepy:
        playRoleAction(ActionSlot::Sleepy, false, [this] { window_.playListenAck(); });
        return true;
    case PetActionId::OpenChat:
        if (window_.clickRequested) {
            window_.clickRequested();
        }
        return true;
    }
    return false;
}

void PetInstance::setActivityMeterEnabled(bool enabled)
{
    activityMeter_.setDisplayEnabled(enabled);
    chatOverlay_.setActivityMeterEnabled(enabled);
}

void PetInstance::syncChatFeedbackPreferences()
{
    chatOverlay_.setRoleWaitCueEnabled(manager_.chatRoleWaitCue());
    chatOverlay_.setSendSoundEnabled(manager_.chatSendSound());
    const QString customCue = roleBehavior_.value(QStringLiteral("thinkingCue")).toString().trimmed();
    chatOverlay_.setRoleWaitCueText(customCue);
}

void PetInstance::setPersonality(PetPersonalityPreset preset, bool persist)
{
    personality_ = preset;
    if (persist) {
        manager_.stored().setPersonality(roleId_, preset);
    }
}

PetSlotRecord PetInstance::buildSlotRecord() const
{
    PetSlotRecord rec;
    rec.roleId = roleId_;
    rec.currentCenter = QPointF(window_.pos()) + window_.visualCenterOffset();
    rec.size = window_.visualSize();
    rec.personalSpacePx = personalityTraits(personality_).personalSpacePx;
    rec.personality = personality_;
    rec.rhythm = effectiveRhythm_;
    rec.activity = movement_.activity();
    rec.busy = isBusyOrSpeaking() || window_.isDragging() || !window_.isVisible();
    rec.roaming = roaming_;
    return rec;
}

void PetInstance::moveToFlockTarget(const QPointF& topLeft)
{
    if (lockedInPlace_ || formationHold_ || !window_.isVisible() || window_.isDragging() || !roaming_ || effectiveRhythm_ == EffectiveRhythm::Focus) {
        return;
    }
    const QPointF center = topLeft + QPointF(window_.width() / 2.0, window_.height() / 2.0);
    manager_.blackboard().setReservedCenter(roleId_, center);
    movement_.moveTo(center);
}

void PetInstance::moveToFormationTarget(const QPointF& topLeft, double speedScale, bool allowOffscreen)
{
    if (lockedInPlace_ || !window_.isVisible() || window_.isDragging()) {
        return;
    }
    const QPointF center = topLeft + QPointF(window_.width() / 2.0, window_.height() / 2.0);
    manager_.blackboard().setReservedCenter(roleId_, center);
    movement_.moveTo(center, speedScale, allowOffscreen);
}

void PetInstance::moveToTetherTarget(const QPointF& targetCenter, double speedScale)
{
    if (lockedInPlace_ || !window_.isVisible() || window_.isDragging()) {
        return;
    }
    movement_.moveTo(targetCenter, speedScale);
}

void PetInstance::reactToPassBy(PetPersonalityPreset otherPersonality)
{
    Q_UNUSED(otherPersonality);
    if (!window_.isVisible() || window_.isDragging()) {
        return;
    }
    movement_.pauseBriefly(personality_ == PetPersonalityPreset::Calm ? 0.55 : 0.75);
    if (personality_ == PetPersonalityPreset::Lively || personality_ == PetPersonalityPreset::Curious) {
        window_.playBounce();
    } else {
        window_.playListenAck();
    }
}

void PetInstance::saySocialMicroLine(const QString& text)
{
    if (!window_.isVisible() || manager_.focus().quiet() || isBusyOrSpeaking()) {
        return;
    }
    chatOverlay_.sayBanter(text);
}

void PetInstance::dismissBackgroundSpeech()
{
    chatOverlay_.dismissProactiveSpeech();
}

bool PetInstance::startAiBanter(const QString& promptHint, std::function<void(const QString&)> onFinished)
{
    if (!window_.isVisible() || manager_.focus().quiet() || isBusyOrSpeaking() || roleId_.isEmpty()) {
        return false;
    }
    chat_.setRole(roleId_, false, roleName_);
    pendingBanterCallback_ = std::move(onFinished);
    if (!chat_.speakBanter(promptHint)) {
        pendingBanterCallback_ = {};
        return false;
    }
    return true;
}

void PetInstance::selectKibble(const QString& kibble, bool persist)
{
    if (kibble == QStringLiteral("high")) {
        setCompanionMode(CompanionMode::Play, persist);
    } else if (kibble == QStringLiteral("slow")) {
        setCompanionMode(CompanionMode::Focus, persist);
    } else {
        setCompanionMode(CompanionMode::Daily, persist);
    }
}

QString PetInstance::activeOverrideTag() const
{
    if (manager_.focus().doNotDisturb()) {
        return QStringLiteral("勿扰 · 静伴");
    }
    if (manager_.focus().active()) {
        if (manager_.focus().kind() == FocusSession::TimerKind::Focus) {
            return manager_.focusMotionPolicy() == FocusMotionPolicy::CompletelyStill
                ? QStringLiteral("专注计时 · 静止")
                : QStringLiteral("专注计时 · 静伴");
        }
        return QStringLiteral("休息中 · 日常");
    }
    return {};
}

void PetInstance::setCompanionMode(CompanionMode mode, bool persist)
{
    companionMode_ = mode;
    loadedKibble_ = mode == CompanionMode::Play ? std::optional{PetTreat::HighKibble}
        : mode == CompanionMode::Focus ? std::optional{PetTreat::SlowKibble} : std::nullopt;
    if (persist) {
        manager_.stored().setCompanionMode(roleId_, mode);
    }
    syncCompanionRhythm(manager_.currentForegroundContext(), QDateTime::currentDateTime());
}

void PetInstance::syncCompanionRhythm()
{
    syncCompanionRhythm(manager_.currentForegroundContext(), QDateTime::currentDateTime());
}

void PetInstance::syncCompanionRhythm(const ForegroundContext& fg, const QDateTime& now)
{
    RhythmContext ctx;
    ctx.userMode = companionMode_;
    ctx.doNotDisturb = manager_.focus().doNotDisturb();
    ctx.focusTimerActive = manager_.focus().active()
        && manager_.focus().kind() == FocusSession::TimerKind::Focus;
    ctx.breakTimerActive = manager_.focus().active()
        && manager_.focus().kind() != FocusSession::TimerKind::Focus;
    ctx.appActive = fg.selfAppActive || chatActivity_;
    const QDateTime last = companionEvents_.lastInteraction();
    ctx.recentInteraction = last.isValid() && last.secsTo(now) >= 0 && last.secsTo(now) <= 120;
    ctx.externalFullScreen = fg.externalFullScreen;

    const EffectiveRhythm next = resolveEffectiveRhythm(ctx);
    const bool rhythmChanged = (next != effectiveRhythm_) || (movement_.rhythm() != next);
    if (rhythmChanged) {
        effectiveRhythm_ = next;
        if (next == EffectiveRhythm::Focus) {
            movement_.setAnchor(window_.pos());
        }
        movement_.setRhythm(next);
        scheduleNextProactive(now);
    } else if (!nextProactiveAt_.isValid() && ::applyBehaviorTuning(effectiveRhythm_, manager_.behaviorTuning()).proactiveMinSec > 0) {
        scheduleNextProactive(now);
    }
    if (treatCard_) {
        treatCard_->setCompanionState(companionMode_, effectiveRhythm_, activeOverrideTag());
    }
}

void PetInstance::applyBehaviorTuning(const BehaviorTuning& tuning)
{
    movement_.setTuning(tuning);
    scheduleNextProactive(QDateTime::currentDateTime());
}

void PetInstance::scheduleNextProactive(const QDateTime& now)
{
    const RhythmProfile profile = ::applyBehaviorTuning(effectiveRhythm_, manager_.behaviorTuning());
    if (profile.proactiveMinSec <= 0 || profile.proactiveMaxSec <= 0) {
        nextProactiveAt_ = QDateTime();
        return;
    }
    const int span = qMax(1, profile.proactiveMaxSec - profile.proactiveMinSec + 1);
    const int delay = profile.proactiveMinSec + QRandomGenerator::global()->bounded(span);
    nextProactiveAt_ = now.addSecs(delay);
}

bool PetInstance::isSpeechRequestInFlight() const
{
    return chat_.busy() || voice_.busy() || chatOverlay_.isWaitingReply() || speechLoadInFlight_;
}

bool PetInstance::playRandomSpeechFromShareAsync(const RoleShare& share, bool userTriggered)
{
    if (isSpeechRequestInFlight() || manager_.focus().quiet() || !window_.isVisible()) {
        return false;
    }
    auto choices = randomSpeechChoices(share);
    if (choices.isEmpty()) {
        return false;
    }
    const auto firstPick = speechDraw_.take(roleId_, choices);
    if (firstPick.recording.isEmpty()) {
        chatOverlay_.sayRandom(firstPick.text, {}, userTriggered);
        return true;
    }
    const QString dbPath = manager_.library().databasePath();
    if (dbPath.isEmpty() || dbPath == QStringLiteral(":memory:")) {
        QString err;
        auto pick = firstPick;
        while (!choices.isEmpty()) {
            if (pick.recording.isEmpty()) {
                chatOverlay_.sayRandom(pick.text, {}, userTriggered);
                return true;
            }
            const auto audio = manager_.library().roleRecording(roleId_, pick.recording, err);
            if (!audio.isEmpty() && recordingDigest(audio) == pick.digest) {
                chatOverlay_.sayRandom(pick.text, audio, userTriggered);
                return true;
            }
            choices.removeIf([&](const RandomSpeechChoice& item) { return item.id == pick.id; });
            if (!choices.isEmpty()) {
                pick = speechDraw_.take(roleId_, choices);
            }
        }
        return false;
    }

    speechLoadInFlight_ = true;
    const quint64 gen = ++speechLoadGen_;
    const QString roleId = roleId_;
    const QPointer<PetInstance> guard(this);
    (void)QtConcurrent::run([guard, gen, dbPath, roleId, firstPick, choices, userTriggered]() mutable {
        QString chosenText;
        QByteArray chosenAudio;
        bool matched = false;
        RoleLibrary worker;
        QString err;
        if (worker.openReadOnly(dbPath, err)) {
            auto tryChoice = [&](const RandomSpeechChoice& c) -> bool {
                if (c.recording.isEmpty()) {
                    chosenText = c.text;
                    return true;
                }
                const QByteArray audio = worker.roleRecording(roleId, c.recording, err);
                if (!audio.isEmpty() && recordingDigest(audio) == c.digest) {
                    chosenText = c.text;
                    chosenAudio = audio;
                    return true;
                }
                return false;
            };
            matched = tryChoice(firstPick);
            if (!matched) {
                for (const auto& item : choices) {
                    if (item.id == firstPick.id) continue;
                    if (tryChoice(item)) {
                        matched = true;
                        break;
                    }
                }
            }
        }
        QMetaObject::invokeMethod(qApp, [guard, gen, userTriggered, matched, chosenText = std::move(chosenText), chosenAudio = std::move(chosenAudio)]() mutable {
            if (!guard) {
                return;
            }
            if (guard->speechLoadGen_ == gen) {
                guard->speechLoadInFlight_ = false;
            }
            if (!matched || guard->speechLoadGen_ != gen || guard->manager_.focus().quiet() || !guard->window_.isVisible()) {
                return;
            }
            guard->chatOverlay_.sayRandom(chosenText, chosenAudio, userTriggered);
        }, Qt::QueuedConnection);
    });
    return true;
}

bool PetInstance::triggerProactiveSpeech(const QDateTime& now)
{
    if (roleId_.isEmpty() || isSpeechRequestInFlight() || manager_.focus().quiet()) {
        return false;
    }
    chat_.setRole(roleId_, false, roleName_);
    bool spoke = false;
    if (randomSpeechConfig(cachedShareMeta_.behavior).withAi && chat_.speak()) {
        spoke = true;
    } else if (!randomSpeechChoices(cachedShareMeta_).isEmpty()) {
        playRandomSpeechFromShareAsync(cachedShareMeta_);
        spoke = true;
    }
    if (spoke) {
        const double cost = ::applyBehaviorTuning(effectiveRhythm_, manager_.behaviorTuning()).proactiveActivityCost;
        if (cost > 0.0) {
            movement_.adjustActivity(-cost);
        }
    }
    scheduleNextProactive(now);
    return spoke;
}

void PetInstance::useTreat(PetTreat treat)
{
    companionEvents_.interacted(QDateTime::currentDateTime());
    manager_.recordInteraction();
    using Feedback = ActivityMeter::Feedback;
    if (treat == PetTreat::SlowKibble || treat == PetTreat::HighKibble) {
        const CompanionMode target = treat == PetTreat::HighKibble ? CompanionMode::Play : CompanionMode::Focus;
        if (companionMode_ == target) {
            setCompanionMode(CompanionMode::Daily, true);
            activityMeter_.flash(Feedback::Neutral);
        } else {
            setCompanionMode(target, true);
            activityMeter_.flash(target == CompanionMode::Play ? Feedback::Raise : Feedback::Lower);
            runEvent(target == CompanionMode::Play ? CompanionEvent::HighKibble : CompanionEvent::SlowKibble);
        }
        scheduleSaveState();
        return;
    }

    if (treat == PetTreat::Catnip) {
        activityMeter_.flash(movement_.activity() < 100 ? Feedback::Raise : Feedback::Neutral);
        movement_.adjustActivity(catnipActivityGain);
        treatEffect_.play(treat);
        runEvent(CompanionEvent::Catnip);
        manager_.publishSocialAd(AdKind::UserTreat, roleId_, QPointF(window_.frameGeometry().center()),
                                 360.0, 2, 7500);
    } else if (movement_.activity() > 0) {
        activityMeter_.flash(Feedback::Lower);
        movement_.adjustActivity(-yarnActivityCost);
        treatEffect_.play(treat);
        if (!runEvent(CompanionEvent::Yarn) && window_.isVisible()) {
            playRoleAction(ActionSlot::Happy, false, [this] { window_.playBounce(); });
        }
        manager_.publishSocialAd(AdKind::UserTreat, roleId_, QPointF(window_.frameGeometry().center()),
                                 360.0, 2, 7500);
    } else {
        activityMeter_.flash(Feedback::Neutral);
    }
    scheduleSaveState();
}

bool PetInstance::playRoleAction(ActionSlot slot, bool explainMissing, std::function<void()> onMissing)
{
    const int slotKey = static_cast<int>(slot);
    const auto cachedIt = cachedActions_.constFind(slotKey);
    if (cachedIt != cachedActions_.constEnd()) {
        window_.playAction(makePlayableAsset(cachedIt.value()), slot == ActionSlot::Sleepy ? 2200 : 1200);
        if (!manager_.isDesktopHidden()) {
            window_.show();
        }
        return true;
    }

    const QString dbPath = manager_.library().databasePath();
    if (roleId_ == RoleLibrary::builtInId() || dbPath.isEmpty() || dbPath == QStringLiteral(":memory:")) {
        QString actionError;
        auto asset = loadRoleAction(manager_.library(), roleId_, slot, manager_.builtInPath(), actionError);
        if (!asset) {
            if (onMissing) {
                onMissing();
            } else if (explainMissing) {
                QMessageBox::information(&window_, QStringLiteral("无法播放动作"), actionError.isEmpty()
                    ? QStringLiteral("可以在「动作与姿态 → 配置角色动作」中为「%1」设置%2素材。")
                          .arg(roleName_, actionSlotName(slot))
                    : actionError);
            }
            return false;
        }
        window_.playAction(std::move(*asset), slot == ActionSlot::Sleepy ? 2200 : 1200);
        if (!manager_.isDesktopHidden()) {
            window_.show();
        }
        return true;
    }

    const quint64 gen = ++actionLoadGen_;
    const QString roleId = roleId_;
    const QString roleName = roleName_;
    const QPointer<PetInstance> guard(this);
    (void)QtConcurrent::run([guard, gen, dbPath, roleId, roleName, slot, slotKey, explainMissing,
                             onMissing = std::move(onMissing)]() mutable {
        QString actionError;
        std::optional<PreparedPetAsset> prepared;
        RoleLibrary worker;
        if (worker.openReadOnly(dbPath, actionError)) {
            if (const auto stored = worker.actionFor(roleId, slot, actionError)) {
                prepared = decodePetPixels(stored->bytes, actionError);
            }
        }
        QMetaObject::invokeMethod(qApp, [guard, gen, slot, slotKey, roleName, explainMissing,
                                         prepared = std::move(prepared), actionError = std::move(actionError),
                                         onMissing = std::move(onMissing)]() mutable {
            if (!guard || guard->actionLoadGen_ != gen) {
                return;
            }
            if (!prepared) {
                if (onMissing) {
                    onMissing();
                } else if (explainMissing) {
                    QMessageBox::information(&guard->window_, QStringLiteral("无法播放动作"), actionError.isEmpty()
                        ? QStringLiteral("可以在「动作与姿态 → 配置角色动作」中为「%1」设置%2素材。")
                              .arg(roleName, actionSlotName(slot))
                        : actionError);
                }
                return;
            }
            guard->cachedActions_.insert(slotKey, *prepared);
            guard->window_.playAction(makePlayableAsset(std::move(*prepared)), slot == ActionSlot::Sleepy ? 2200 : 1200);
            if (!guard->manager_.isDesktopHidden() && guard->manager_.findPet(guard->roleId_) == guard.data()) {
                guard->window_.show();
            }
        }, Qt::QueuedConnection);
    });
    return true;
}

bool PetInstance::playEventAction(const QJsonObject& binding)
{
    const auto action = binding.value(QStringLiteral("action")).toString();
    if (action.isEmpty()) {
        return false;
    }
    if (action == QStringLiteral("idle")) {
        window_.returnToIdle();
    } else if (action == QStringLiteral("bounce")) {
        window_.playBounce();
    } else if (action == QStringLiteral("happy")) {
        playRoleAction(ActionSlot::Happy, false, [this] { window_.playBounce(); });
    } else if (action == QStringLiteral("sleepy")) {
        playRoleAction(ActionSlot::Sleepy, false, [this] { window_.playBounce(); });
    }
    return true;
}

bool PetInstance::sayEventLine(const QJsonObject& binding, bool atFocusStart)
{
    const auto line = binding.value(QStringLiteral("line")).toString();
    if ((!manager_.focus().quiet() || (atFocusStart && !manager_.focus().doNotDisturb())) && !line.isEmpty()) {
        chatOverlay_.sayFixed(line);
        return true;
    }
    return false;
}

bool PetInstance::runBinding(const QJsonObject& binding, bool atFocusStart)
{
    sayEventLine(binding, atFocusStart);
    return playEventAction(binding);
}

bool PetInstance::runEvent(CompanionEvent event)
{
    return runBinding(companionEvents_.binding(event));
}

void PetInstance::announceBanner(const QString& text)
{
    if (window_.isVisible() && !manager_.focus().doNotDisturb()) {
        focusNotice_.announce(text);
    }
}

void PetInstance::handleFocusCompleted(bool announce, bool allowFallbackVoice)
{
    if (!window_.isVisible() || manager_.focus().doNotDisturb()) {
        return;
    }
    if (announce) {
        focusNotice_.announce(
            QStringLiteral("专注结束 · 建议休息 %1 分钟").arg(manager_.focus().recommendedBreakMinutes()));
    }
    const auto endAct = manager_.focus().endAction();
    const auto binding = companionEvents_.binding(CompanionEvent::FocusFinished);
    const bool hasLine = sayEventLine(binding);
    if (!hasLine && allowFallbackVoice && endAct != FocusSession::EndAction::Text && voice_.available()) {
        chatOverlay_.sayFixed(QStringLiteral("专注结束，休息一下吧。"));
    }
    if (playEventAction(binding)) {
        return;
    }
    if (endAct == FocusSession::EndAction::Bounce) {
        window_.playBounce();
    } else if (endAct == FocusSession::EndAction::Happy) {
        playRoleAction(ActionSlot::Happy, false, [this] { window_.playBounce(); });
    }
}

bool PetInstance::isVoiceBusy() const
{
    return voice_.busy();
}

bool PetInstance::pollReminder(const QDateTime& now, bool anyVoiceBusy)
{
    const bool available = window_.isVisible() && !manager_.focus().quiet()
        && !QApplication::activeModalWidget() && !QApplication::activePopupWidget() && !anyVoiceBusy
        && !chatActivity_ && !chat_.busy() && !voice_.busy();
    const bool suppressLow = (effectiveRhythm_ == EffectiveRhythm::Focus);
    const auto action = companionEvents_.nextReminder(now, movement_.activity(), available, suppressLow);
    if (!action.isEmpty()) {
        runBinding(action);
        return true;
    }
    if (!available || effectiveRhythm_ == EffectiveRhythm::Focus) {
        return false;
    }
    const RhythmProfile profile = ::applyBehaviorTuning(effectiveRhythm_, manager_.behaviorTuning());
    if (profile.proactiveMinSec <= 0) {
        return false;
    }
    if (!nextProactiveAt_.isValid()) {
        scheduleNextProactive(now);
        return false;
    }
    if (now >= nextProactiveAt_ && movement_.activity() >= profile.proactiveMinActivity) {
        return triggerProactiveSpeech(now);
    }
    return false;
}

void PetInstance::openRoleCardDialog()
{
    if (!manager_.library().available() || roleId_.isEmpty()) {
        return;
    }
    showRoleCard(window_, manager_.library(), roleId_, manager_.voiceTraining(), [this] {
        manager_.refreshAllMetadata();
    });
    manager_.refreshAllMetadata();
}

void PetInstance::openActionsDialog()
{
    if (editingActions_ || roleId_.isEmpty()) {
        return;
    }
    if (!manager_.library().available()) {
        QMessageBox::warning(&window_, QStringLiteral("无法打开角色动作"), manager_.libraryError());
        return;
    }
    QScopedValueRollback<bool> guard(editingActions_, true);
    if (editRoleActions(manager_.library(), roleId_, manager_.builtInPath(), nullptr)) {
        refreshFromLibrary(true);
    }
}

void PetInstance::resizePet(int scalePercent)
{
    window_.setScalePercent(scalePercent);
    scheduleSaveState();
}

void PetInstance::configureVoice()
{
    voice_.configure(window_, roleId_);
    chat_.setVoiceFirst(voice_.available());
}

void PetInstance::testVoice()
{
    chatOverlay_.sayFixed(QStringLiteral("你好，桌宠语音已经就绪。"));
}

void PetInstance::openChatHistory()
{
    if (historyOpen_ || roleId_.isEmpty()) {
        return;
    }
    if (!manager_.library().available()) {
        QMessageBox::warning(&window_, QStringLiteral("无法读取聊天记录"), manager_.libraryError());
        return;
    }
    QScopedValueRollback<bool> opening(historyOpen_, true);
    chatOverlay_.closeInput();
    chat_.setRole(roleId_, false, roleName_);
    showRoleChatHistory(chat_, manager_.library(), manager_.stored().native(), &window_);
}

void PetInstance::updateMenuState()
{
    manager_.setLastInteractedRole(roleId_);
    movement_.postpone();
    syncCompanionRhythm();
    if (statusBanner_) {
        const QString displayName = lockedInPlace_ ? (roleName_ + QStringLiteral(" · 已锁定")) : roleName_;
        statusBanner_->refresh(window_.previewPixmap(), displayName, movement_.activity(),
                               window_.scalePercent(), clickThrough(),
                               manager_.petIndex(roleId_) + 1, static_cast<int>(manager_.petCount()));
    }
    if (quickControls_) {
        quickControls_->sync(roaming(), followAllSpaces_, alwaysOnTop(), clickThrough());
    }
    if (lockInPlaceAction_) {
        const QString hint = loadPetKeybinding(manager_.stored().native(), PetActionId::ToggleLockInPlace).displayText();
        lockInPlaceAction_->setText(hint.isEmpty()
            ? QStringLiteral("原地锁定")
            : QStringLiteral("原地锁定 (%1)").arg(hint));
        QSignalBlocker b(lockInPlaceAction_);
        lockInPlaceAction_->setChecked(lockedInPlace_);
    }
    const bool isLeader = (manager_.formationLeaderId() == roleId_);
    const FormationMode mode = manager_.formationMode();
    if (followLineAction_) followLineAction_->setChecked(isLeader && mode == FormationMode::Line);
    if (followDiamondAction_) followDiamondAction_->setChecked(isLeader && mode == FormationMode::Diamond);
    if (followSquareAction_) followSquareAction_->setChecked(isLeader && mode == FormationMode::Square);
    if (followEdgeBottomAction_) followEdgeBottomAction_->setChecked(mode == FormationMode::EdgeBottom);
    if (followEdgeTopAction_) followEdgeTopAction_->setChecked(mode == FormationMode::EdgeTop);
    if (followEdgeLeftAction_) followEdgeLeftAction_->setChecked(mode == FormationMode::EdgeLeft);
    if (followEdgeRightAction_) followEdgeRightAction_->setChecked(mode == FormationMode::EdgeRight);
    if (followEdgePerimeterAction_) followEdgePerimeterAction_->setChecked(mode == FormationMode::EdgePerimeter);
    if (followEdgeReflowAction_) {
        QSignalBlocker b(followEdgeReflowAction_);
        followEdgeReflowAction_->setChecked(manager_.formationEdgeReflow());
    }
    if (followOffAction_) followOffAction_->setEnabled(mode != FormationMode::None);
    if (voiceTestAction_) {
        voiceTestAction_->setEnabled(window_.isVisible() && voice_.available());
    }
    if (scaleInfoAction_) {
        scaleInfoAction_->setText(QStringLiteral("当前大小：%1%").arg(window_.scalePercent()));
    }
    if (dismissAction_) {
        dismissAction_->setVisible(true);
        dismissAction_->setEnabled(true);
    }
    if (visibilityAction_) {
        visibilityAction_->setText(manager_.isDesktopHidden()
            ? QCoreApplication::translate("DesktopMenu", "显示全部桌宠")
            : QCoreApplication::translate("DesktopMenu", "隐藏桌宠"));
    }
    if (zoomInAction_) {
        zoomInAction_->setEnabled(window_.scalePercent() < 200);
    }
    if (zoomOutAction_) {
        zoomOutAction_->setEnabled(window_.scalePercent() > 50);
    }
    if (resetZoomAction_) {
        resetZoomAction_->setEnabled(window_.scalePercent() != 100);
    }
    if (topLayerRadio_ && normalLayerRadio_ && secondLayerRadio_) {
        topLayerRadio_->setChecked(layerMode_ == PetWindowLayerMode::AlwaysOnTop);
        normalLayerRadio_->setChecked(layerMode_ == PetWindowLayerMode::Normal);
        secondLayerRadio_->setChecked(layerMode_ == PetWindowLayerMode::SecondLayer);
    }
    if (primaryDisplayAction_ && currentDisplayAction_) {
        const bool primary = manager_.stored().primaryScreenOnly();
        primaryDisplayAction_->setChecked(primary);
        currentDisplayAction_->setChecked(!primary);
    }
}

void PetInstance::buildContextMenu()
{
    contextMenu_.setToolTipsVisible(true);

    // 1. Unified Top Dashboard: Role Identity Card (sole Role Library entry) + Treats + Quick Toggles
    auto* bannerAction = new QWidgetAction(&contextMenu_);
    statusBanner_ = new PetStatusBanner;
    statusBanner_->openLibraryRequested = [this] {
        contextMenu_.hide();
        const QString preferred = roleId_;
        QTimer::singleShot(0, &manager_, [mgr = &manager_, preferred] { mgr->openRoleLibrary(preferred); });
    };
    bannerAction->setDefaultWidget(statusBanner_);
    contextMenu_.addAction(bannerAction);

    auto* treatHeader = new QWidgetAction(&contextMenu_);
    treatCard_ = new TreatCard;
    treatCard_->setCompanionState(companionMode_, effectiveRhythm_, activeOverrideTag());
    treatCard_->modeSelected = [this](CompanionMode mode) {
        companionEvents_.interacted(QDateTime::currentDateTime());
        manager_.recordInteraction();
        const bool changed = (companionMode_ != mode);
        setCompanionMode(mode, true);
        if (changed) {
            using Feedback = ActivityMeter::Feedback;
            if (mode == CompanionMode::Play) {
                activityMeter_.flash(Feedback::Raise);
                runEvent(CompanionEvent::HighKibble);
            } else if (mode == CompanionMode::Focus) {
                activityMeter_.flash(Feedback::Lower);
                runEvent(CompanionEvent::SlowKibble);
            } else {
                activityMeter_.flash(Feedback::Neutral);
            }
        }
        saveState();
    };
    treatCard_->picked = [this](PetTreat treat) {
        contextMenu_.hide();
        useTreat(treat);
    };
    treatHeader->setDefaultWidget(treatCard_);
    contextMenu_.addAction(treatHeader);

    auto* quickAction = new QWidgetAction(&contextMenu_);
    quickControls_ = new PetQuickControls;
    quickControls_->roamToggled = [this](bool on) { setRoaming(on); };
    quickControls_->followToggled = [this](bool on) { setFollowAllSpaces(on); };
    quickControls_->topToggled = [this](bool on) { setAlwaysOnTop(on); };
    quickControls_->clickThroughToggled = [this](bool on) {
        setClickThrough(on);
        if (on) {
            contextMenu_.hide();
        }
    };
    quickAction->setDefaultWidget(quickControls_);
    contextMenu_.addAction(quickAction);
    contextMenu_.addSeparator();

    // 1.5 Quick Gather Formation & Lock-In-Place
    auto* followMenu = contextMenu_.addMenu(QStringLiteral("快速集合"));
    assignMenuGlyph(followMenu->menuAction(), MenuGlyph::PetsGroup);
    followLineAction_ = followMenu->addAction(QStringLiteral("线性排列（一字排开）"));
    followDiamondAction_ = followMenu->addAction(QStringLiteral("棱形排列（菱形护卫）"));
    followSquareAction_ = followMenu->addAction(QStringLiteral("方形排列（方阵整齐）"));
    followMenu->addSeparator();
    followEdgeBottomAction_ = followMenu->addAction(QStringLiteral("贴底排布（底边一字）"));
    followEdgeTopAction_ = followMenu->addAction(QStringLiteral("贴顶排布（顶边一字）"));
    followEdgeLeftAction_ = followMenu->addAction(QStringLiteral("贴左排布（左边竖排）"));
    followEdgeRightAction_ = followMenu->addAction(QStringLiteral("贴右排布（右边竖排）"));
    followEdgePerimeterAction_ = followMenu->addAction(QStringLiteral("四边环绕（沿屏幕四周）"));
    for (auto* act : {followLineAction_, followDiamondAction_, followSquareAction_,
                      followEdgeBottomAction_, followEdgeTopAction_, followEdgeLeftAction_,
                      followEdgeRightAction_, followEdgePerimeterAction_}) {
        act->setCheckable(true);
    }
    connect(followLineAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::Line, roleId_);
    });
    connect(followDiamondAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::Diamond, roleId_);
    });
    connect(followSquareAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::Square, roleId_);
    });
    connect(followEdgeBottomAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::EdgeBottom, roleId_);
    });
    connect(followEdgeTopAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::EdgeTop, roleId_);
    });
    connect(followEdgeLeftAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::EdgeLeft, roleId_);
    });
    connect(followEdgeRightAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::EdgeRight, roleId_);
    });
    connect(followEdgePerimeterAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::EdgePerimeter, roleId_);
    });
    followMenu->addSeparator();
    followEdgeReflowAction_ = followMenu->addAction(QStringLiteral("是否边界重排"));
    followEdgeReflowAction_->setCheckable(true);
    followEdgeReflowAction_->setToolTip(QStringLiteral("开启后，集合中将超出屏幕的桌宠会沿屏幕边界自动贴边排列，屏内桌宠保持原队形不受影响"));
    connect(followEdgeReflowAction_, &QAction::triggered, &window_, [this](bool checked) {
        manager_.setFormationEdgeReflow(checked);
    });
    followOffAction_ = followMenu->addAction(QStringLiteral("解除集合（恢复自由）"));
    connect(followOffAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::None, {});
    });

    lockInPlaceAction_ = contextMenu_.addAction(QStringLiteral("原地锁定"));
    assignMenuGlyph(lockInPlaceAction_, MenuGlyph::LayerOrder);
    lockInPlaceAction_->setCheckable(true);
    connect(lockInPlaceAction_, &QAction::triggered, &window_, [this](bool checked) {
        setLockedInPlace(checked, true);
    });
    contextMenu_.addSeparator();

    // 2. Role Interaction, Companion & Display Submenus
    auto* dialogueMenu = contextMenu_.addMenu(QStringLiteral("对话与语音"));
    assignMenuGlyph(dialogueMenu->menuAction(), MenuGlyph::Dialogue);
    auto* roleCard = dialogueMenu->addAction(QStringLiteral("角色卡与音色训练…"));
    roleCard->setObjectName(QStringLiteral("showRoleCard"));
    connect(roleCard, &QAction::triggered, &window_, [this] {
        QTimer::singleShot(0, &window_, [this] { openRoleCardDialog(); });
    });
    connect(dialogueMenu->addAction(QStringLiteral("聊天记录与记忆…")),
            &QAction::triggered, &window_, [this] {
                QTimer::singleShot(0, &window_, [this] { openChatHistory(); });
            });
    dialogueMenu->addSeparator();
    connect(dialogueMenu->addAction(QStringLiteral("回复语音设置…")),
            &QAction::triggered, &window_, [this] {
                QTimer::singleShot(0, &window_, [this] { configureVoice(); });
            });
    voiceTestAction_ = dialogueMenu->addAction(QStringLiteral("试听当前发音"));
    voiceTestAction_->setObjectName(QStringLiteral("testReplyVoice"));
    connect(voiceTestAction_, &QAction::triggered, &window_, [this] { testVoice(); });
    connect(dialogueMenu->addAction(QStringLiteral("本地语音服务（TTS）…")),
            &QAction::triggered, &window_, [this] {
                QTimer::singleShot(0, &window_, [this] { showVoiceService(window_); });
            });

    auto* actionsMenu = contextMenu_.addMenu(QStringLiteral("动作与姿态"));
    assignMenuGlyph(actionsMenu->menuAction(), MenuGlyph::Actions);
    connect(actionsMenu->addAction(QCoreApplication::translate("DesktopMenu", "播放开心")),
            &QAction::triggered, &window_, [this] { playRoleAction(ActionSlot::Happy, true); });
    connect(actionsMenu->addAction(QCoreApplication::translate("DesktopMenu", "播放困倦")),
            &QAction::triggered, &window_, [this] { playRoleAction(ActionSlot::Sleepy, true); });
    connect(actionsMenu->addAction(QCoreApplication::translate("DesktopMenu", "回到待机")),
            &QAction::triggered, &window_, &PetWindow::returnToIdle);
    actionsMenu->addSeparator();
    auto* personalitySub = actionsMenu->addMenu(QStringLiteral("角色性格模板"));
    personalitySub->setToolTipsVisible(true);
    auto* personalityGroup = new QActionGroup(personalitySub);
    for (const auto preset : petPersonalityPresets) {
        auto* act = personalitySub->addAction(personalityName(preset));
        act->setToolTip(personalityDescription(preset));
        act->setCheckable(true);
        act->setData(static_cast<int>(preset));
        personalityGroup->addAction(act);
    }
    connect(personalitySub, &QMenu::aboutToShow, &window_, [this, personalityGroup] {
        for (QAction* act : personalityGroup->actions()) {
            act->setChecked(act->data().toInt() == static_cast<int>(personality_));
        }
    });
    connect(personalityGroup, &QActionGroup::triggered, &window_, [this](QAction* selected) {
        if (selected) {
            setPersonality(static_cast<PetPersonalityPreset>(selected->data().toInt()), true);
        }
    });
    actionsMenu->addSeparator();
    connect(actionsMenu->addAction(QStringLiteral("配置角色动作…")),
            &QAction::triggered, &window_, [this] {
                QTimer::singleShot(0, &window_, [this] { openActionsDialog(); });
            });

    auto* companionSub = addCompanionMenu(contextMenu_, window_, manager_.focus());
    assignMenuGlyph(companionSub->menuAction(), MenuGlyph::Companion);

    auto* appearanceMenu = contextMenu_.addMenu(QStringLiteral("外观与屏幕"));
    assignMenuGlyph(appearanceMenu->menuAction(), MenuGlyph::Appearance);
    appearanceMenu->setToolTipsVisible(true);
    scaleInfoAction_ = appearanceMenu->addAction(QStringLiteral("当前大小：100%"));
    scaleInfoAction_->setEnabled(false);
    zoomInAction_ = appearanceMenu->addAction(QStringLiteral("放大桌宠 (+10%)"));
    connect(zoomInAction_, &QAction::triggered, &window_, [this] { resizePet(window_.scalePercent() + 10); });
    zoomOutAction_ = appearanceMenu->addAction(QStringLiteral("缩小桌宠 (-10%)"));
    connect(zoomOutAction_, &QAction::triggered, &window_, [this] { resizePet(window_.scalePercent() - 10); });
    resetZoomAction_ = appearanceMenu->addAction(QStringLiteral("恢复默认大小 (100%)"));
    connect(resetZoomAction_, &QAction::triggered, &window_, [this] { resizePet(100); });

    appearanceMenu->addSeparator();
    auto* layerTitle = appearanceMenu->addAction(QStringLiteral("窗口浮现层级"));
    layerTitle->setEnabled(false);
    auto* layerGroup = new QActionGroup(appearanceMenu);
    topLayerRadio_ = appearanceMenu->addAction(QStringLiteral("保持置顶（始终浮现在最上层）"));
    topLayerRadio_->setToolTip(QStringLiteral("始终浮现在所有窗口上方；在遮挡本应用窗口时点击或拖动桌宠不会强抢本应用焦点"));
    normalLayerRadio_ = appearanceMenu->addAction(QStringLiteral("普通窗口（可被新窗口覆盖，点击即置前）"));
    normalLayerRadio_->setToolTip(QStringLiteral("作为普通桌面窗口，会被新点击的任何窗口（含本应用窗口）覆盖，点击桌宠可浮现最上层"));
    secondLayerRadio_ = appearanceMenu->addAction(QStringLiteral("活跃窗口下第二层（正常被最上层窗口遮挡）"));
    secondLayerRadio_->setToolTip(QStringLiteral("自动保持在当前最上层活跃窗口正下方，不被旧窗口持续掩盖"));
    for (auto* act : {topLayerRadio_, normalLayerRadio_, secondLayerRadio_}) {
        act->setCheckable(true);
        layerGroup->addAction(act);
    }
    connect(layerGroup, &QActionGroup::triggered, &window_, [this](QAction* selected) {
        if (selected == topLayerRadio_) {
            setLayerMode(PetWindowLayerMode::AlwaysOnTop);
        } else if (selected == normalLayerRadio_) {
            setLayerMode(PetWindowLayerMode::Normal);
        } else {
            setLayerMode(PetWindowLayerMode::SecondLayer);
        }
    });

    appearanceMenu->addSeparator();
    connect(appearanceMenu->addAction(QStringLiteral("移到鼠标所在屏幕")), &QAction::triggered, &window_, [this] {
        if (const auto* screen = QGuiApplication::screenAt(QCursor::pos())) {
            if (manager_.stored().primaryScreenOnly()) {
                manager_.setPrimaryScreenOnly(false);
            }
            moveToDisplay(screen);
        }
    });
    connect(appearanceMenu->addAction(QStringLiteral("移到主屏幕")),
            &QAction::triggered, &window_, [this] { moveToDisplay(QGuiApplication::primaryScreen()); });

    appearanceMenu->addSeparator();
    auto* displayPolicies = new QActionGroup(appearanceMenu);
    currentDisplayAction_ = appearanceMenu->addAction(QStringLiteral("停留在当前所在屏幕"));
    primaryDisplayAction_ = appearanceMenu->addAction(QStringLiteral("固定在主屏幕"));
    for (auto* action : {currentDisplayAction_, primaryDisplayAction_}) {
        action->setCheckable(true);
        displayPolicies->addAction(action);
    }
    connect(displayPolicies, &QActionGroup::triggered, &window_, [this](QAction* selected) {
        manager_.setPrimaryScreenOnly(selected == primaryDisplayAction_);
    });

    contextMenu_.addSeparator();

    // 3. Assets, Preferences & Visibility
    auto* assetsMenu = contextMenu_.addMenu(QStringLiteral("导入与备份"));
    assignMenuGlyph(assetsMenu->menuAction(), MenuGlyph::ImportBackup);
#ifdef Q_OS_MACOS
    connect(assetsMenu->addAction(QStringLiteral("导入图片或动图（智能抠图）…")),
            &QAction::triggered, &window_, [this] {
                QTimer::singleShot(0, &manager_, [mgr = &manager_] { mgr->pickAndImportAsset(true); });
            });
#else
    connect(assetsMenu->addAction(QStringLiteral("导入图片或动图…")),
            &QAction::triggered, &window_, [this] {
                QTimer::singleShot(0, &manager_, [mgr = &manager_] { mgr->pickAndImportAsset(false); });
            });
#endif
    connect(assetsMenu->addAction(QStringLiteral("原样导入并播放…")),
            &QAction::triggered, &window_, [this] {
                QTimer::singleShot(0, &manager_, [mgr = &manager_] { mgr->pickAndImportAsset(false); });
            });
    assetsMenu->addSeparator();
    connect(assetsMenu->addAction(QStringLiteral("备份本地角色库…")),
            &QAction::triggered, &window_, [this] {
                QTimer::singleShot(0, &manager_, [mgr = &manager_, win = QPointer<QWidget>(&window_)] {
                    mgr->backupLibrary(win.data());
                });
            });

    auto* appSettingsAction = contextMenu_.addAction(QStringLiteral("偏好设置…"));
    assignMenuGlyph(appSettingsAction, MenuGlyph::Settings);
    connect(appSettingsAction, &QAction::triggered, &window_, [this] {
        QTimer::singleShot(0, &manager_, [mgr = &manager_, win = QPointer<QWidget>(&window_)] {
            mgr->openPreferencesDialog(win.data());
        });
    });

    dismissAction_ = contextMenu_.addAction(QStringLiteral("收起此桌宠"));
    assignMenuGlyph(dismissAction_, MenuGlyph::Dismiss);
    connect(dismissAction_, &QAction::triggered, &window_, [this] {
        const QString id = roleId_;
        QTimer::singleShot(0, &manager_, [mgr = &manager_, id] { mgr->dismissRole(id); });
    });

    visibilityAction_ = contextMenu_.addAction(
        QCoreApplication::translate("DesktopMenu", "隐藏桌宠"));
    assignMenuGlyph(visibilityAction_, MenuGlyph::Visibility);
    connect(visibilityAction_, &QAction::triggered, &window_, [this] { manager_.toggleDesktopVisibility(); });

    contextMenu_.addSeparator();

    // 4. Application Exit
    auto* quitAction = contextMenu_.addAction(
        QCoreApplication::translate("DesktopMenu", "退出 AuraPet"));
    assignMenuGlyph(quitAction, MenuGlyph::Quit);
    quitAction->setMenuRole(QAction::QuitRole);
    quitAction->setShortcut(QKeySequence::Quit);
    quitAction->setShortcutContext(Qt::ApplicationShortcut);
    window_.addAction(quitAction);
    connect(quitAction, &QAction::triggered, &manager_, &DesktopPetManager::requestQuit);

    applyAuraMenuTheme(contextMenu_);
    connect(&contextMenu_, &QMenu::aboutToShow, &window_, [this] { updateMenuState(); });
}

void PetInstance::populateSubmenu(QMenu& sub)
{
    auto* info = sub.addAction(QStringLiteral("活跃度 %1% · 大小 %2%")
                                   .arg(qRound(movement_.activity()))
                                   .arg(window_.scalePercent()));
    info->setEnabled(false);

    auto* modeSub = sub.addMenu(QStringLiteral("陪伴模式"));
    modeSub->setToolTipsVisible(true);
    auto* modeGroup = new QActionGroup(modeSub);
    for (const auto mode : companionModes) {
        auto* action = modeSub->addAction(companionModeName(mode));
        action->setToolTip(companionModeDescription(mode));
        action->setCheckable(true);
        action->setChecked(companionMode_ == mode);
        modeGroup->addAction(action);
        connect(action, &QAction::triggered, &window_, [this, mode] {
            setCompanionMode(mode, true);
            saveState();
        });
    }
    modeSub->addSeparator();
    for (const auto treat : {PetTreat::YarnBall, PetTreat::Catnip}) {
        auto* action = modeSub->addAction(treatIcon(treat), treatName(treat));
        action->setToolTip(treatDescription(treat));
        connect(action, &QAction::triggered, &window_, [this, treat] { useTreat(treat); });
    }

    auto* actionsSub = sub.addMenu(QStringLiteral("动作与姿态"));
    connect(actionsSub->addAction(QStringLiteral("播放开心")), &QAction::triggered, &window_, [this] { playRoleAction(ActionSlot::Happy, true); });
    connect(actionsSub->addAction(QStringLiteral("播放困倦")), &QAction::triggered, &window_, [this] { playRoleAction(ActionSlot::Sleepy, true); });
    connect(actionsSub->addAction(QStringLiteral("回到待机")), &QAction::triggered, &window_, &PetWindow::returnToIdle);
    actionsSub->addSeparator();
    connect(actionsSub->addAction(QStringLiteral("配置角色动作…")), &QAction::triggered, &window_, [this] {
        QTimer::singleShot(0, &window_, [this] { openActionsDialog(); });
    });

    auto* dialogueSub = sub.addMenu(QStringLiteral("对话与语音"));
    connect(dialogueSub->addAction(QStringLiteral("角色卡与音色训练…")), &QAction::triggered, &window_, [this] {
        QTimer::singleShot(0, &window_, [this] { openRoleCardDialog(); });
    });
    connect(dialogueSub->addAction(QStringLiteral("聊天记录与记忆…")), &QAction::triggered, &window_, [this] {
        QTimer::singleShot(0, &window_, [this] { openChatHistory(); });
    });
    dialogueSub->addSeparator();
    connect(dialogueSub->addAction(QStringLiteral("回复语音设置…")), &QAction::triggered, &window_, [this] {
        QTimer::singleShot(0, &window_, [this] { configureVoice(); });
    });
    auto* testAct = dialogueSub->addAction(QStringLiteral("试听当前发音"));
    testAct->setEnabled(window_.isVisible() && voice_.available());
    connect(testAct, &QAction::triggered, &window_, [this] { testVoice(); });

    sub.addSeparator();
    auto* roamAct = sub.addAction(QStringLiteral("随机移动"));
    roamAct->setCheckable(true);
    roamAct->setChecked(roaming());
    connect(roamAct, &QAction::toggled, &window_, [this](bool on) { setRoaming(on); });

#ifdef Q_OS_MACOS
    auto* followAct = sub.addAction(QStringLiteral("跟随切换桌面"));
    followAct->setCheckable(true);
    followAct->setChecked(followAllSpaces_);
    followAct->setToolTip(QStringLiteral("切换桌面时从较近一侧跃入新桌面并停靠在近端"));
    connect(followAct, &QAction::toggled, &window_, [this](bool on) { setFollowAllSpaces(on); });
#endif

    auto* layerSub = sub.addMenu(QStringLiteral("窗口浮现层级"));
    auto* subLayerGroup = new QActionGroup(layerSub);
    auto* subTop = layerSub->addAction(QStringLiteral("保持置顶（始终浮现在最上层）"));
    auto* subNormal = layerSub->addAction(QStringLiteral("普通窗口（点击即置前，可被覆盖）"));
    auto* subSecond = layerSub->addAction(QStringLiteral("活跃窗口下第二层"));
    for (auto* act : {subTop, subNormal, subSecond}) {
        act->setCheckable(true);
        subLayerGroup->addAction(act);
    }
    subTop->setChecked(layerMode_ == PetWindowLayerMode::AlwaysOnTop);
    subNormal->setChecked(layerMode_ == PetWindowLayerMode::Normal);
    subSecond->setChecked(layerMode_ == PetWindowLayerMode::SecondLayer);
    connect(subLayerGroup, &QActionGroup::triggered, &window_, [this, subTop, subNormal](QAction* selected) {
        if (selected == subTop) {
            setLayerMode(PetWindowLayerMode::AlwaysOnTop);
        } else if (selected == subNormal) {
            setLayerMode(PetWindowLayerMode::Normal);
        } else {
            setLayerMode(PetWindowLayerMode::SecondLayer);
        }
    });

    auto* scaleSub = sub.addMenu(QStringLiteral("缩放大小"));
    auto* zoomIn = scaleSub->addAction(QStringLiteral("放大桌宠 (+10%)"));
    zoomIn->setEnabled(window_.scalePercent() < 200);
    connect(zoomIn, &QAction::triggered, &window_, [this] { resizePet(window_.scalePercent() + 10); });
    auto* zoomOut = scaleSub->addAction(QStringLiteral("缩小桌宠 (-10%)"));
    zoomOut->setEnabled(window_.scalePercent() > 50);
    connect(zoomOut, &QAction::triggered, &window_, [this] { resizePet(window_.scalePercent() - 10); });
    auto* resetZoom = scaleSub->addAction(QStringLiteral("恢复默认大小 (100%)"));
    resetZoom->setEnabled(window_.scalePercent() != 100);
    connect(resetZoom, &QAction::triggered, &window_, [this] { resizePet(100); });

    auto* passAct = sub.addAction(QStringLiteral("鼠标穿透"));
    passAct->setCheckable(true);
    passAct->setChecked(clickThrough());
    connect(passAct, &QAction::toggled, &window_, [this](bool on) { setClickThrough(on); });

    sub.addSeparator();
    auto* dismiss = sub.addAction(QStringLiteral("收起此桌宠"));
    connect(dismiss, &QAction::triggered, &window_, [this] {
        const QString id = roleId_;
        QTimer::singleShot(0, &manager_, [mgr = &manager_, id] { mgr->dismissRole(id); });
    });
}
