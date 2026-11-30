#pragma once

#include <QObject>

#include <functional>

class DesktopPetManager;
class QMenu;
class QWidget;

class PetMenuController : public QObject {
public:
    explicit PetMenuController(DesktopPetManager& manager);

    void setHotkeyMenuBuilder(std::function<void(QMenu&)> builder);
    void populateAppSettingsMenu(QMenu& settingsMenu, QWidget* dialogParent = nullptr);
    void setupGlobalMenu(QMenu& target, bool isTrayMenu = false);

private:
    DesktopPetManager& manager_;
    std::function<void(QMenu&)> hotkeyMenuBuilder_;
};
