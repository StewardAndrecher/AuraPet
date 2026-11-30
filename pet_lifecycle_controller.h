#pragma once

#include "pet_instance.h"

#include <QObject>
#include <QString>
#include <QStringList>

#include <memory>
#include <vector>

class DesktopPetManager;
class QScreen;

class PetLifecycleController : public QObject {
public:
    explicit PetLifecycleController(DesktopPetManager& manager);

    const std::vector<std::unique_ptr<PetInstance>>& pets() const { return pets_; }
    qsizetype petCount() const { return static_cast<qsizetype>(pets_.size()); }
    int petIndex(const QString& roleId) const;
    PetInstance* findPet(const QString& roleId) const;
    QStringList activeRoleIds() const;

    bool isDesktopHidden() const { return hidden_; }
    void setDesktopHidden(bool hidden);
    void toggleDesktopVisibility();
    void showAndRaiseAll();

    bool startInitialPets(const QString& commandLineAsset, const QString& legacyPath,
                          const QString& soleWorkingGif, QString& error);
    void applyActiveRoles(const QStringList& requestedIds, bool multiPetEnabled);
    void dismissRole(const QString& roleId);
    void refreshRole(const QString& roleId, bool reloadIdleAsset = true);
    void refreshAllMetadata();
    void handleRoleRemoved(const QString& roleId);
    void openRoleLibrary(const QString& preferredRole = {});

    void moveAllToDisplay(const QScreen* screen);
    void clampAllToScreen();
    void saveAllStates();
    void hideAndClearAllPets();

private:
    bool spawnPet(const QString& roleId, QString& error);
    void watchScreen(QScreen* screen);
#ifdef Q_OS_MACOS
    void wireSpaceSwitchCoordinator();
#endif

    DesktopPetManager& manager_;
    std::vector<std::unique_ptr<PetInstance>> pets_;
    bool hidden_ = false;
    bool libraryDialogOpen_ = false;
};
