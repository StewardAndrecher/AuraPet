#pragma once

#include <QString>
#include <QUrl>
#include <QVersionNumber>

class QWidget;

namespace AppUpdater {
bool isNewerVersion(const QString& currentVersion, const QString& candidateTag);
QString tagFromRedirectUrl(const QUrl& location);
void checkForUpdates(QWidget* parent = nullptr, bool silentIfUpToDate = false);
}
