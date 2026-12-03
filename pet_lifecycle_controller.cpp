#include "pet_lifecycle_controller.h"
#include "desktop_pet_manager.h"
#include "pet_asset.h"
#include "pet_formation_controller.h"
#include "role_library.h"
#include "role_library_dialog.h"
#include "settings_store.h"
#include "space_transit.h"

#include <QApplication>
#include <QDateTime>
#include <QDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMessageBox>
#include <QPointer>
#include <QRandomGenerator>
#include <QScopedValueRollback>
#include <QScreen>
#include <QTimer>

#include <utility>

namespace {
void nudgePetVisibleBesideActiveDialog(PetWindow& pet, const QList<QRect>& occupied)
{
    QDialog* activeDlg = qobject_cast<QDialog*>(QApplication::activeWindow());
    if (!activeDlg || !activeDlg->isVisible()) {
        return;
    }
    const QRect dlgRect = activeDlg->frameGeometry();
    const QRect petRect = pet.frameGeometry();
    const double petArea = qMax(1.0, double(petRect.width()) * double(petRect.height()));
    const QRect overlap = petRect.intersected(dlgRect);
    const double coveredRatio = overlap.isEmpty() ? 0.0 : (double(overlap.width()) * overlap.height()) / petArea;
    if (coveredRatio < 0.38) {
        return;
    }
    const QScreen* screen = activeDlg->screen() ? activeDlg->screen() : QGuiApplication::primaryScreen();
    if (!screen) {
        return;
    }
    const QRect area = screen->availableGeometry();
    const int pw = pet.width();
    const int ph = pet.height();
    const int margin = 12;
    const int clampedY = qBound(area.top() + 8, qMax(dlgRect.bottom() - ph, dlgRect.center().y() - ph / 2),
                                qMax(area.top() + 8, area.bottom() - ph - 8));
    const int clampedX = qBound(area.left() + 8, dlgRect.center().x() - pw / 2,
                                qMax(area.left() + 8, area.right() - pw - 8));

    const QList<QPoint> candidates = {
        QPoint(dlgRect.right() + margin, clampedY),
        QPoint(dlgRect.left() - pw - margin, clampedY),
        QPoint(clampedX, dlgRect.bottom() + margin),
        QPoint(clampedX, dlgRect.top() - ph - margin),
    };
    for (const QPoint& pt : candidates) {
        const QPoint bounded(qBound(area.left(), pt.x(), qMax(area.left(), area.right() - pw + 1)),
                             qBound(area.top(), pt.y(), qMax(area.top(), area.bottom() - ph + 1)));
        const QRect candRect(bounded, QSize(pw, ph));
        const QRect candOverlap = candRect.intersected(dlgRect);
        const double candCovered = candOverlap.isEmpty()
            ? 0.0
            : (double(candOverlap.width()) * candOverlap.height()) / petArea;
        if (candCovered >= 0.25) {
            continue;
        }
        bool hitsOther = false;
        for (const QRect& other : occupied) {
            if (candRect.adjusted(16, 16, -16, -16).intersects(other.adjusted(16, 16, -16, -16))) {
                hitsOther = true;
                break;
            }
        }
        if (!hitsOther) {
            pet.placeAt(bounded, false);
            return;
        }
    }
    // Second pass ignoring peer overlap if at least one side clears the dialog cleanly.
    for (const QPoint& pt : candidates) {
        const QPoint bounded(qBound(area.left(), pt.x(), qMax(area.left(), area.right() - pw + 1)),
                             qBound(area.top(), pt.y(), qMax(area.top(), area.bottom() - ph + 1)));
        const QRect candRect(bounded, QSize(pw, ph));
        const QRect candOverlap = candRect.intersected(dlgRect);
        const double candCovered = candOverlap.isEmpty()
            ? 0.0
            : (double(candOverlap.width()) * candOverlap.height()) / petArea;
        if (candCovered < 0.25) {
            pet.placeAt(bounded, false);
            return;
        }
    }
}
} // namespace

PetLifecycleController::PetLifecycleController(DesktopPetManager& manager)
    : manager_(manager)
{
    for (auto* screen : QGuiApplication::screens()) {
        watchScreen(screen);
    }
    connect(qApp, &QGuiApplication::screenAdded, this, &PetLifecycleController::watchScreen);
    connect(qApp, &QGuiApplication::screenRemoved, this, &PetLifecycleController::clampAllToScreen, Qt::QueuedConnection);
    connect(qApp, &QGuiApplication::primaryScreenChanged, this, [this](QScreen*) {
        manager_.setPrimaryScreenOnly(manager_.stored().primaryScreenOnly());
    });

#ifdef Q_OS_MACOS
    wireSpaceSwitchCoordinator();
#endif
}

void PetLifecycleController::watchScreen(QScreen* screen)
{
    if (screen) {
        connect(screen, &QScreen::availableGeometryChanged, this,
                &PetLifecycleController::clampAllToScreen, Qt::QueuedConnection);
    }
}

#ifdef Q_OS_MACOS
void PetLifecycleController::wireSpaceSwitchCoordinator()
{
    manager_.windowLayers().spaceSwitched = [this](const QList<PetWindow*>& switchedWindows, int spaceDelta) {
        if (hidden_ || switchedWindows.isEmpty()) {
            return;
        }
        struct ScreenGroup {
            const QScreen* screen = nullptr;
            QList<PetInstance*> pets;
        };
        QList<ScreenGroup> groups;
        int scheduledCount = 0;
        for (PetWindow* w : switchedWindows) {
            PetInstance* owner = nullptr;
            for (const auto& pet : pets_) {
                if (&pet->window() == w) {
                    owner = pet.get();
                    break;
                }
            }
            if (!owner || !owner->followAllSpaces() || !owner->window().isVisible()) {
                continue;
            }
            const QScreen* targetScreen = owner->window().screen()
                ? owner->window().screen()
                : QGuiApplication::primaryScreen();
            bool grouped = false;
            for (auto& g : groups) {
                if (g.screen == targetScreen) {
                    g.pets.append(owner);
                    grouped = true;
                    break;
                }
            }
            if (!grouped) {
                groups.append({targetScreen, {owner}});
            }
            ++scheduledCount;
        }
        manager_.formationController().onSpaceSwitchScheduled(scheduledCount);

        for (const auto& group : std::as_const(groups)) {
            const QRect workArea = group.screen
                ? group.screen->availableGeometry()
                : QRect(0, 0, 1440, 900);
            const SpaceTransitMode transitMode = manager_.stored().spaceTransitMode();
            std::vector<SpaceTransitInput> inputs;
            inputs.reserve(static_cast<size_t>(group.pets.size()));
            for (PetInstance* pet : group.pets) {
                const SpaceMotionStyle motionStyle = resolveSpaceMotionStyle(transitMode, *QRandomGenerator::global());
                inputs.push_back({
                    workArea,
                    pet->window().size(),
                    pet->preferredSpaceLandingPos(),
                    spaceDelta,
                    pet->activityPercent(),
                    motionStyle,
                });
            }
            const auto plans = planSpaceTransits(inputs);
            const bool stagger = group.pets.size() > 1 && manager_.multiPetFlockEnabled();
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            const QString leaderId = manager_.blackboard().currentLeader(nowMs);
            for (size_t i = 0; i < plans.size(); ++i) {
                PetInstance* pet = group.pets[static_cast<qsizetype>(i)];
                const SpaceTransitPlan plan = plans[i];
                pet->prepareSpaceTransit(plan.landingPos.toPoint());
                const int rank = (!leaderId.isEmpty() && pet->roleId() == leaderId) ? 0 : static_cast<int>(i) + 1;
                const int delayMs = stagger ? qMin(360, rank * 90) : 0;
                const QPointer<PetInstance> guardedPet(pet);
                auto launch = [this, guardedPet, plan] {
                    if (!guardedPet || !guardedPet->window().isVisible()) {
                        manager_.onPetSpaceTransitFinished({});
                        return;
                    }
                    manager_.windowLayers().movePetToActiveSpace(
                        guardedPet->window(), plan.startPos.toPoint(),
                        manager_.windowLayers().isCurrentSpaceFullScreen());
                    guardedPet->startSpaceTransit(plan);
                };
                if (delayMs > 0) {
                    QTimer::singleShot(delayMs, this, launch);
                } else {
                    launch();
                }
            }
        }
    };
}
#endif

int PetLifecycleController::petIndex(const QString& roleId) const
{
    for (size_t i = 0; i < pets_.size(); ++i) {
        if (pets_[i]->roleId() == roleId) {
            return static_cast<int>(i);
        }
    }
    return 0;
}

PetInstance* PetLifecycleController::findPet(const QString& roleId) const
{
    for (const auto& pet : pets_) {
        if (pet->roleId() == roleId) {
            return pet.get();
        }
    }
    return nullptr;
}

QStringList PetLifecycleController::activeRoleIds() const
{
    QStringList ids;
    ids.reserve(static_cast<qsizetype>(pets_.size()));
    for (const auto& pet : pets_) {
        ids.append(pet->roleId());
    }
    return ids;
}

bool PetLifecycleController::spawnPet(const QString& roleId, QString& error)
{
    if (findPet(roleId)) {
        return true;
    }
    QList<QRect> occupied;
    occupied.reserve(static_cast<qsizetype>(pets_.size()));
    for (const auto& existing : pets_) {
        occupied.append(existing->window().frameGeometry());
    }
    auto instance = std::make_unique<PetInstance>(manager_, roleId);
    if (!instance->initialize(occupied, error)) {
        return false;
    }
    pets_.push_back(std::move(instance));
    return true;
}

bool PetLifecycleController::startInitialPets(const QString& commandLineAsset, const QString& legacyPath,
                                              const QString& soleWorkingGif, QString& error)
{
    if (!commandLineAsset.isEmpty()) {
        auto asset = loadPetAsset(commandLineAsset, error);
        if (!asset) {
            return false;
        }
        if (!manager_.library().available()) {
            error = QStringLiteral("角色库尚未打开。");
            return false;
        }
        const QString addedId = manager_.library().add(QFileInfo(commandLineAsset).completeBaseName(), asset->source, error);
        if (addedId.isEmpty() || !spawnPet(addedId, error)) {
            return false;
        }
        manager_.stored().setActiveRoles(activeRoleIds());
        return true;
    }

    if (manager_.library().available()) {
        const QString legacyRole = (!GIFPET_START_WITH_KAIMAO && QFileInfo::exists(legacyPath))
            ? RoleLibrary::legacyId()
            : QString{};
        QStringList savedRoles = manager_.stored().activeRoles(legacyRole);
        if (!manager_.stored().multiPetEnabled() && savedRoles.size() > 1) {
            savedRoles = {savedRoles.constFirst()};
        }
        for (const QString& id : std::as_const(savedRoles)) {
            if (id == RoleLibrary::builtInId()) {
                continue;
            }
            QString restoreErr;
            if (!spawnPet(id, restoreErr)) {
                qWarning().noquote() << QStringLiteral("无法恢复角色 %1：").arg(id) << restoreErr;
            }
        }
        if (pets_.empty() && !manager_.stored().native().contains(QStringLiteral("pet/activeRoleIds"))) {
            QString entriesErr;
            const auto availableRoles = manager_.library().entries(entriesErr);
            if (!availableRoles.isEmpty()) {
                QString spawnErr;
                spawnPet(availableRoles.constFirst().id, spawnErr);
            }
        }
        if (pets_.empty() && !soleWorkingGif.isEmpty()) {
            QString gifErr;
            if (auto asset = loadPetAsset(soleWorkingGif, gifErr)) {
                const QString id = manager_.library().add(QFileInfo(soleWorkingGif).completeBaseName(), asset->source, gifErr);
                if (!id.isEmpty()) {
                    spawnPet(id, gifErr);
                }
            }
        }
    }

    manager_.stored().setActiveRoles(activeRoleIds());
    return true;
}

void PetLifecycleController::setDesktopHidden(bool hidden)
{
    hidden_ = hidden;
    for (auto& pet : pets_) {
        if (hidden_) {
#ifdef Q_OS_MACOS
            pet->cancelSpaceTransit(true);
#endif
            pet->window().hide();
        } else {
            pet->window().placeAt(pet->window().pos());
            pet->window().show();
        }
    }
}

void PetLifecycleController::toggleDesktopVisibility()
{
    setDesktopHidden(!hidden_);
}

void PetLifecycleController::showAndRaiseAll()
{
    hidden_ = false;
    for (auto& pet : pets_) {
        pet->window().placeAt(pet->window().pos());
        pet->window().show();
        pet->window().raise();
    }
}

void PetLifecycleController::applyActiveRoles(const QStringList& requestedIds, bool multiPetEnabled)
{
    manager_.stored().setMultiPetEnabled(multiPetEnabled);
    QStringList desired;
    for (const QString& id : requestedIds) {
        if (!id.isEmpty() && id != RoleLibrary::builtInId() && !desired.contains(id)) {
            desired.append(id);
            if (!multiPetEnabled) {
                break;
            }
        }
    }

    for (qsizetype i = static_cast<qsizetype>(pets_.size()) - 1; i >= 0; --i) {
        const auto idx = static_cast<size_t>(i);
        if (!desired.contains(pets_[idx]->roleId())) {
            pets_[idx]->saveState();
            pets_[idx]->window().hide();
            auto removed = std::move(pets_[idx]);
            pets_.erase(pets_.begin() + i);
            removed.release()->deleteLater();
        }
    }

    std::vector<std::unique_ptr<PetInstance>> ordered;
    ordered.reserve(static_cast<size_t>(desired.size()));
    for (const QString& id : std::as_const(desired)) {
        std::unique_ptr<PetInstance> found;
        for (auto it = pets_.begin(); it != pets_.end(); ++it) {
            if ((*it)->roleId() == id) {
                found = std::move(*it);
                pets_.erase(it);
                break;
            }
        }
        if (found) {
            if (!hidden_) {
                found->window().show();
            }
            ordered.push_back(std::move(found));
        } else {
            QList<QRect> occupied;
            for (const auto& p : ordered) {
                occupied.append(p->window().frameGeometry());
            }
            for (const auto& p : pets_) {
                occupied.append(p->window().frameGeometry());
            }
            auto created = std::make_unique<PetInstance>(manager_, id);
            QString err;
            if (created->initialize(occupied, err)) {
                if (libraryDialogOpen_ && created->window().isVisible()) {
                    nudgePetVisibleBesideActiveDialog(created->window(), occupied);
                    created->window().playBounce();
                }
                ordered.push_back(std::move(created));
            } else {
                QMessageBox::warning(nullptr, QStringLiteral("无法展示桌宠"), err);
            }
        }
    }
    pets_ = std::move(ordered);
    hidden_ = false;
    manager_.stored().setActiveRoles(activeRoleIds());
}

void PetLifecycleController::dismissRole(const QString& roleId)
{
    if (pets_.empty()) {
        return;
    }
    auto current = activeRoleIds();
    if (current.removeAll(roleId) > 0) {
        applyActiveRoles(current, manager_.stored().multiPetEnabled());
    }
}

void PetLifecycleController::refreshRole(const QString& roleId, bool reloadIdleAsset)
{
    if (auto* pet = findPet(roleId)) {
        pet->refreshFromLibrary(reloadIdleAsset);
    }
}

void PetLifecycleController::refreshAllMetadata()
{
    for (auto& pet : pets_) {
        pet->refreshFromLibrary(false);
    }
}

void PetLifecycleController::handleRoleRemoved(const QString& roleId)
{
    manager_.stored().removeRole(roleId);
}

void PetLifecycleController::openRoleLibrary(const QString& preferredRole)
{
    if (libraryDialogOpen_) {
        focusOpenRoleLibrary();
        return;
    }
    if (!manager_.library().available()) {
        QMessageBox::warning(nullptr, QStringLiteral("无法打开角色库"), manager_.libraryError());
        return;
    }
    QScopedValueRollback<bool> guard(libraryDialogOpen_, true);
    RoleLibraryContext ctx;
    ctx.builtInAsset = manager_.builtInPath();
    ctx.preferredRole = !preferredRole.isEmpty() ? preferredRole : activeRoleIds().value(0);
    ctx.activeRoles = activeRoleIds();
    ctx.multiPetEnabled = manager_.stored().multiPetEnabled() || pets_.size() > 1;
    ctx.voiceTraining = &manager_.voiceTraining();
    ctx.selectionChanged = [this](const QStringList& roles, bool multi) {
        applyActiveRoles(roles, multi);
    };
    ctx.roleUpdated = [this](const QString& id) {
        refreshRole(id, true);
    };
    ctx.roleRemoved = [this](const QString& id) {
        handleRoleRemoved(id);
    };

    const auto choice = manageRoles(manager_.library(), ctx, nullptr);
    for (const QString& id : choice.removed) {
        manager_.stored().removeRole(id);
    }
    applyActiveRoles(choice.activeRoles, choice.multiPetEnabled);
    for (const QString& id : choice.changed) {
        refreshRole(id, true);
    }
}

void PetLifecycleController::moveAllToDisplay(const QScreen* screen)
{
    if (!screen) {
        return;
    }
    for (auto& pet : pets_) {
        pet->moveToDisplay(screen);
    }
    if (manager_.formationMode() != FormationMode::None) {
        manager_.formationController().restoreAfterScreenSwitch();
    }
}

void PetLifecycleController::clampAllToScreen()
{
    for (auto& pet : pets_) {
        pet->clampToScreen();
    }
}

void PetLifecycleController::saveAllStates()
{
    for (auto& pet : pets_) {
        pet->saveState();
    }
    manager_.stored().setActiveRoles(activeRoleIds());
    manager_.stored().native().sync();
}

void PetLifecycleController::hideAndClearAllPets()
{
    for (auto& pet : pets_) {
        if (pet) {
            pet->window().hide();
        }
    }
    pets_.clear();
}
