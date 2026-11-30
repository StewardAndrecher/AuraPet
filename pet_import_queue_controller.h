#pragma once

#include <QObject>
#include <QPair>
#include <QQueue>
#include <QString>

class DesktopPetManager;
class QWidget;

class PetImportQueueController : public QObject {
public:
    explicit PetImportQueueController(DesktopPetManager& manager);

    void promptFirstPetImport();
    void pickAndImportAsset(bool preview);
    void enqueueImport(const QString& path, bool preview);
    void backupLibrary(QWidget* parent = nullptr);

private:
    void drainImports();
    void importPath(const QString& path, bool preview);

    DesktopPetManager& manager_;
    QQueue<QPair<QString, bool>> pendingImports_;
    QString workingImport_;
    bool drainingImports_ = false;
};
