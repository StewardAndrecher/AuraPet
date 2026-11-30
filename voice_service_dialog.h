#pragma once

#include <QString>

class QSettings;
class QWidget;

void showVoiceService(QWidget& parent);
QString managedGptSovitsInstallDir();
bool isManagedGptSovitsInstalled(QString* resolvedRepoDir = nullptr);
void showGptSovitsManager(QWidget& parent, QSettings& settings);
