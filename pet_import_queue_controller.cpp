#include "pet_import_queue_controller.h"
#include "background_task.h"
#include "desktop_pet_manager.h"
#include "pet_asset.h"
#include "pet_instance.h"
#include "role_library.h"
#include "role_package.h"
#include "settings_store.h"

#ifdef Q_OS_MACOS
#include "import_preview.h"
#endif

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QTimer>

#include <optional>
#include <utility>

PetImportQueueController::PetImportQueueController(DesktopPetManager& manager)
    : manager_(manager)
{
}

void PetImportQueueController::promptFirstPetImport()
{
    if (!manager_.pets().empty()) {
        return;
    }
    QMessageBox box;
    box.setWindowTitle(QStringLiteral("欢迎使用 AuraPet"));
    box.setIcon(QMessageBox::Information);
    box.setText(QStringLiteral("导入你的第一位桌面伙伴"));
    box.setInformativeText(QStringLiteral(
        "AuraPet 采用精简无内置角色设计，完全由你自由导入喜欢的形象。\n"
        "支持透明 GIF、PNG、WebP、AVIF 图片或 .gifpet 角色分享包，之后也可随时通过顶部菜单栏或系统托盘导入。"));
    auto* importBtn = box.addButton(QStringLiteral("导入素材 / 角色包…"), QMessageBox::AcceptRole);
    auto* libraryBtn = box.addButton(QStringLiteral("打开角色库…"), QMessageBox::ActionRole);
    box.addButton(QStringLiteral("稍后再说"), QMessageBox::RejectRole);
    box.setDefaultButton(importBtn);
    box.exec();
    if (box.clickedButton() == importBtn) {
        pickAndImportAsset(true);
    } else if (box.clickedButton() == libraryBtn) {
        manager_.openRoleLibrary();
    }
}

void PetImportQueueController::pickAndImportAsset(bool preview)
{
    const auto& pets = manager_.pets();
    QWidget* parent = pets.empty() ? nullptr : &pets.front()->window();
    const auto path = QFileDialog::getOpenFileName(
        parent, QStringLiteral("导入桌宠素材或角色包"), {},
        QStringLiteral("桌宠素材与角色包 (*.png *.jpg *.jpeg *.gif *.agif *.webp *.avif *.gifpet);;所有文件 (*)"));
    if (!path.isEmpty()) {
        enqueueImport(path, preview);
    }
}

void PetImportQueueController::enqueueImport(const QString& path, bool preview)
{
    if (path.isEmpty()) {
        return;
    }
    const auto absolute = QFileInfo(path).absoluteFilePath();
    if (absolute == workingImport_) {
        return;
    }
    for (const auto& entry : std::as_const(pendingImports_)) {
        if (entry.first == absolute) {
            return;
        }
    }
    pendingImports_.enqueue(qMakePair(absolute, preview));
    if (!drainingImports_) {
        QTimer::singleShot(0, this, &PetImportQueueController::drainImports);
    }
}

void PetImportQueueController::drainImports()
{
    if (drainingImports_ || pendingImports_.isEmpty()) {
        return;
    }
    if (QApplication::activeModalWidget() || QApplication::activePopupWidget()) {
        QTimer::singleShot(150, this, &PetImportQueueController::drainImports);
        return;
    }
    QScopedValueRollback<bool> running(drainingImports_, true);
    while (!pendingImports_.isEmpty()) {
        const auto [path, preview] = pendingImports_.dequeue();
        QScopedValueRollback<QString> current(workingImport_, path);
        importPath(path, preview);
    }
}

void PetImportQueueController::importPath(const QString& path, bool preview)
{
    const auto& pets = manager_.pets();
    QWidget* anchor = pets.empty() ? nullptr : &pets.front()->window();
    QWidget fallbackParent;
    QWidget& dialogParent = anchor ? *anchor : fallbackParent;

    if (QFileInfo(path).suffix().compare(rolePackageSuffix, Qt::CaseInsensitive) == 0) {
        const auto id = importRolePackage(dialogParent, manager_.library(), path);
        if (id.isEmpty()) {
            return;
        }
        if (manager_.findPet(id)) {
            manager_.refreshRole(id, true);
        } else if (manager_.stored().multiPetEnabled()) {
            auto roles = manager_.activeRoleIds();
            roles.append(id);
            manager_.applyActiveRoles(roles, true);
        } else {
            manager_.applyActiveRoles({id}, false);
        }
        return;
    }

    using Loading = QPair<std::optional<PreparedPetAsset>, QString>;
    auto loaded = waitForBackground<Loading>(dialogParent, QStringLiteral("正在读取图片或动图…"),
        [path](QPromise<Loading>&) {
            Loading result;
            result.first = loadPetPixels(path, result.second);
            return result;
        });
    if (!loaded) {
        return;
    }
    if (!loaded->first) {
        QMessageBox::warning(&dialogParent, QStringLiteral("导入失败"), loaded->second);
        return;
    }
    std::optional<PetAsset> asset(makePlayableAsset(std::move(*loaded->first)));
    QString error;
#ifdef Q_OS_MACOS
    if (preview) {
        asset = previewPetImport(std::move(*asset), &dialogParent, error);
    }
#else
    Q_UNUSED(preview);
#endif
    if (!asset) {
        if (!error.isEmpty()) {
            QMessageBox::warning(&dialogParent, QStringLiteral("导入失败"), error);
        }
        return;
    }
    if (!manager_.library().available()) {
        QMessageBox::warning(&dialogParent, QStringLiteral("导入失败"), QStringLiteral("角色库尚未打开。"));
        return;
    }
    const QString newId = manager_.library().add(QFileInfo(path).completeBaseName(), asset->source, error);
    if (newId.isEmpty()) {
        QMessageBox::warning(&dialogParent, QStringLiteral("导入失败"), error);
        return;
    }
    if (manager_.stored().multiPetEnabled()) {
        auto roles = manager_.activeRoleIds();
        roles.append(newId);
        manager_.applyActiveRoles(roles, true);
    } else {
        manager_.applyActiveRoles({newId}, false);
    }
}

void PetImportQueueController::backupLibrary(QWidget* parent)
{
    const auto name = QStringLiteral("AuraPet-%1.sqlite3")
                          .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
    const auto path = QFileDialog::getSaveFileName(
        parent, QStringLiteral("保存角色库备份"), QDir::home().filePath(name),
        QStringLiteral("AuraPet 角色库 (*.sqlite3)"), nullptr, QFileDialog::DontConfirmOverwrite);
    if (path.isEmpty()) {
        return;
    }
    const QString dbPath = manager_.library().databasePath();
    const auto& pets = manager_.pets();
    QWidget fallbackParent;
    QWidget& anchor = parent ? *parent : (pets.empty() ? fallbackParent : pets.front()->window());
    using BackupResult = QPair<bool, QString>;
    const auto done = waitForBackground<BackupResult>(anchor, QStringLiteral("正在后台生成角色库备份…"),
        [dbPath, path](QPromise<BackupResult>&) {
            BackupResult res;
            res.first = RoleLibrary::backupDatabaseFile(dbPath, path, res.second);
            return res;
        });
    if (!done) {
        return;
    }
    if (!done->first) {
        QMessageBox::warning(parent, QStringLiteral("备份失败"), done->second);
    } else {
        QMessageBox::information(parent, QStringLiteral("备份已保存"), QDir::toNativeSeparators(path));
    }
}
