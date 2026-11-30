#pragma once

#include <QDialog>
#include <QPair>
#include <QString>
#include <QStringList>

#include <functional>

class DesktopPetManager;

struct HotkeyPreferencesBridge {
    std::function<bool()> isEnabled;
    std::function<QStringList(bool)> setEnabled;
    QList<QPair<QString, QString>> shortcuts;
};

class PreferencesDialog : public QDialog {
public:
    PreferencesDialog(DesktopPetManager& manager,
                      const HotkeyPreferencesBridge& hotkeys,
                      QWidget* parent = nullptr);

    void selectPage(int index);

private:
    void syncFromManager();

    DesktopPetManager& manager_;
    HotkeyPreferencesBridge hotkeys_;
    std::function<void()> refreshAll_;
};
