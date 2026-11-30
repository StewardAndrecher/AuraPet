#pragma once

#include <QString>
#include <QVersionNumber>

class QWidget;

namespace AppUpdater {
bool isNewerVersion(const QString& currentVersion, const QString& candidateTag);
void checkForUpdates(QWidget* parent = nullptr, bool silentIfUpToDate = false);
}
