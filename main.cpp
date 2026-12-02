#include "app_diagnostics.h"
#include "app_updater.h"
#include "desktop_application.h"
#include "desktop_pet_manager.h"
#include "focus_session.h"
#include "preferences_dialog.h"
#include "role_library.h"
#include "role_package.h"
#include "settings_store.h"
#include "speech_playback.h"
#include "voice_training.h"

#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
#include "global_hotkeys.h"
#endif

#include <QCommandLineParser>
#include <QDebug>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QIcon>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QSystemTrayIcon>
#include <QTranslator>
#include <QUrl>

namespace {
bool isRolePackage(const QString& path)
{
    return QFileInfo(path).suffix().compare(rolePackageSuffix, Qt::CaseInsensitive) == 0;
}

QString soleGifInWorkingDirectory()
{
    QStringList gifs;
    const auto files = QDir::current().entryInfoList(QDir::Files);
    for (const QFileInfo& file : files) {
        const QString extension = file.suffix().toLower();
        if (extension == QStringLiteral("gif") || extension == QStringLiteral("agif")) {
            gifs.append(file.absoluteFilePath());
        }
    }
    return gifs.size() == 1 ? gifs.constFirst() : QString();
}

QIcon menuBarIcon()
{
    QIcon icon;
    for (const int scale : {1, 2}) {
        QPixmap pixmap(22 * scale, 22 * scale);
        pixmap.setDevicePixelRatio(scale);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(Qt::black);
        painter.drawEllipse(QRectF(5.5, 10, 11, 8));
        painter.drawEllipse(QRectF(3, 6.5, 4, 5));
        painter.drawEllipse(QRectF(7, 3.5, 3.5, 5));
        painter.drawEllipse(QRectF(11.5, 3.5, 3.5, 5));
        painter.drawEllipse(QRectF(15, 6.5, 4, 5));
        painter.end();
        icon.addPixmap(pixmap);
    }
    icon.setIsMask(true);
    return icon;
}
}

int main(int argc, char* argv[])
{
    DesktopApplication app(argc, argv);
    AppDiagnostics::installCrashHandler();
    app.setApplicationName(QStringLiteral("AuraPet"));
    app.setApplicationDisplayName(QStringLiteral("AuraPet"));
    app.setOrganizationName(QStringLiteral("AuraPet"));
    app.setApplicationVersion(QStringLiteral(AURAPET_VERSION));
#ifdef Q_OS_WIN
    // Windows has no bundle icon: set the runtime icon explicitly so every
    // window (role library, dialogs, crash prompts) uses the same artwork
    // as the executable resource.
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/Glow.png")));
#endif
    app.setQuitOnLastWindowClosed(false);
    QTranslator english;
    if (QLocale::system().language() == QLocale::English && english.load(QStringLiteral(":/i18n/aurapet_en.qm"))) {
        app.installTranslator(&english);
    }

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("在桌面播放图片和 GIF。"));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption restoreLibrary(QStringLiteral("restore-role-library"),
        QStringLiteral("退出桌宠后，从指定备份恢复本地角色库。"), QStringLiteral("备份路径"));
    parser.addOption(restoreLibrary);
    const QCommandLineOption openRoleLibrary(QStringLiteral("open-role-library"),
        QStringLiteral("启动后直接打开角色库窗口（便于自动化与截图验证）。"));
    parser.addOption(openRoleLibrary);
    parser.addPositionalArgument(QStringLiteral("素材"), QStringLiteral("图片或 GIF 的路径。"),
                                 QStringLiteral("[素材]"));
    parser.process(app);
    const auto arguments = parser.positionalArguments();
    if (arguments.size() > 1) {
        parser.showHelp(2);
    }

    SettingsStore stored;
    auto& settings = stored.native();
    const auto dataPath = SettingsStore::dataPath();
    const QDir dataDir(dataPath);
    const auto databasePath = dataDir.filePath(QStringLiteral("roles.sqlite3"));
    QString instanceError;
    const bool restoring = parser.isSet(restoreLibrary);
    if (restoring && !arguments.isEmpty()) {
        parser.showHelp(2);
    }
    const auto instance = app.claimProfile(dataPath, arguments.value(0), !restoring, instanceError);
    if (instance != DesktopApplication::Instance::Primary) {
        if (instance == DesktopApplication::Instance::Failed) {
            qCritical().noquote() << instanceError;
            return 1;
        }
        return 0;
    }
    if (restoring) {
        if (!RoleLibrary::restoreBackup(parser.value(restoreLibrary), databasePath, instanceError)) {
            qCritical().noquote() << instanceError;
            return 1;
        }
        qInfo().noquote() << QStringLiteral("角色库已恢复。现在可以启动 AuraPet。");
        return 0;
    }

    FocusSession focus(settings);
    const auto legacyPath = dataDir.filePath(QStringLiteral("active-pet"));
    RoleLibrary library;
    QString libraryError;
    if (library.open(databasePath, libraryError)) {
        QString migrationError;
        if (!library.migrateLegacy(legacyPath, migrationError)) {
            qWarning().noquote() << QStringLiteral("无法迁移上次导入的素材：") << migrationError;
        }
    }
    if (!library.available()) {
        qWarning().noquote() << QStringLiteral("无法打开本地角色库：") << libraryError;
    }

    VoiceTraining voiceTraining(dataPath);
    DesktopPetManager* activeManager = nullptr;
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    GlobalHotkeys hotkeys([&](GlobalHotkeys::Action action) {
        switch (action) {
        case GlobalHotkeys::Visibility:
            if (activeManager) {
                activeManager->toggleDesktopVisibility();
            }
            break;
        case GlobalHotkeys::Focus: focus.start(std::chrono::minutes(25)); break;
        case GlobalHotkeys::Quiet: focus.setDoNotDisturb(!focus.doNotDisturb()); break;
        }
    });
    const auto hotkeysKey = QStringLiteral("pet/globalHotkeys");
    hotkeys.setEnabled(settings.value(hotkeysKey, true).toBool());
#endif

    DesktopPetManager manager(library, libraryError, stored, focus, voiceTraining, {});
    activeManager = &manager;

#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    HotkeyPreferencesBridge hotkeyBridge;
    hotkeyBridge.isEnabled = [&] { return settings.value(hotkeysKey, true).toBool(); };
    hotkeyBridge.setEnabled = [&](bool enabled) {
        settings.setValue(hotkeysKey, enabled);
        return hotkeys.setEnabled(enabled);
    };
    hotkeyBridge.shortcuts = {
        {GlobalHotkeys::chord(GlobalHotkeys::Visibility), QStringLiteral("显示／隐藏桌宠")},
        {GlobalHotkeys::chord(GlobalHotkeys::Focus), QStringLiteral("开始 25 分钟专注")},
        {GlobalHotkeys::chord(GlobalHotkeys::Quiet), QStringLiteral("切换免打扰")},
    };
    manager.setHotkeyPreferencesBridge(hotkeyBridge);
    manager.setHotkeyMenuBuilder([&](QMenu& target) {
        auto* keyMenu = target.addMenu(QStringLiteral("全局快捷键"));
        auto* enabledKeys = keyMenu->addAction(QStringLiteral("启用全局快捷键"));
        enabledKeys->setCheckable(true);
        enabledKeys->setChecked(settings.value(hotkeysKey, true).toBool());
        auto* hotkeyStatus = keyMenu->addAction(QString{});
        hotkeyStatus->setEnabled(false);
        for (const auto& [action, label] : {
                 std::pair{GlobalHotkeys::Visibility, QStringLiteral("显示／隐藏桌宠")},
                 std::pair{GlobalHotkeys::Focus, QStringLiteral("开始 25 分钟专注")},
                 std::pair{GlobalHotkeys::Quiet, QStringLiteral("切换免打扰")}}) {
            keyMenu->addAction(GlobalHotkeys::chord(action) + QStringLiteral("   ") + label)->setEnabled(false);
        }
        const auto syncStatus = [&, enabledKeys, hotkeyStatus, hotkeysKey](bool enabled) {
            const auto unavailable = hotkeys.setEnabled(enabled);
            hotkeyStatus->setVisible(!unavailable.isEmpty());
            hotkeyStatus->setText(QStringLiteral("未能注册 %1").arg(unavailable.join(QStringLiteral("、"))));
            settings.setValue(hotkeysKey, enabled);
            QSignalBlocker block(enabledKeys);
            enabledKeys->setChecked(enabled);
        };
        QObject::connect(enabledKeys, &QAction::toggled, keyMenu, syncStatus);
        QObject::connect(keyMenu, &QMenu::aboutToShow, keyMenu, [&, enabledKeys, hotkeyStatus, hotkeysKey] {
            const bool enabled = settings.value(hotkeysKey, true).toBool();
            QSignalBlocker block(enabledKeys);
            enabledKeys->setChecked(enabled);
            const auto unavailable = hotkeys.setEnabled(enabled);
            hotkeyStatus->setVisible(!unavailable.isEmpty());
            hotkeyStatus->setText(QStringLiteral("未能注册 %1").arg(unavailable.join(QStringLiteral("、"))));
        });
    });
#endif

    QString startError;
    const QString directAsset = (!arguments.isEmpty() && !isRolePackage(arguments.constFirst()))
        ? arguments.constFirst()
        : QString{};
    if (!manager.startInitialPets(directAsset, legacyPath, soleGifInWorkingDirectory(), startError)) {
        qCritical().noquote() << QStringLiteral("无法打开桌宠素材：") << startError;
        return 1;
    }

    class AppQuitFilter : public QObject {
    public:
        explicit AppQuitFilter(DesktopPetManager& mgr) : mgr_(mgr) {}
    protected:
        bool eventFilter(QObject* watched, QEvent* event) override
        {
            if (event->type() == QEvent::Quit) {
                mgr_.requestQuit();
                // 只能做清理，不能吞掉 Quit 事件：macOS 上 Qt 的 Cocoa 层要靠这个事件
                // 判断“应用接受退出”。吞掉后 AppKit 会把终止请求判为取消
                // （replyToApplicationShouldTerminate:NO），进程会卡在 NSApplication run
                // 里一直不退出——窗口没了，但 Dock 和菜单栏图标还在。
                return false;
            }
            return QObject::eventFilter(watched, event);
        }
    private:
        DesktopPetManager& mgr_;
    } quitFilter(manager);
    app.installEventFilter(&quitFilter);

    QObject::connect(&app, &QCoreApplication::aboutToQuit, &manager, [&manager] {
        manager.prepareForQuit();
    });

#ifdef Q_OS_MACOS
    QMenuBar appMenuBar;
    appMenuBar.setNativeMenuBar(true);
    auto* petMenu = appMenuBar.addMenu(QCoreApplication::translate("DesktopMenu", "桌宠"));
    manager.setupGlobalMenu(*petMenu);

    QMenu dockMenu;
    auto* dockLibrary = dockMenu.addAction(QCoreApplication::translate("DesktopMenu", "角色库…"));
    QObject::connect(dockLibrary, &QAction::triggered, &manager, [&manager] {
        QTimer::singleShot(0, &manager, [&manager] { manager.openRoleLibrary(); });
    });
    auto* dockVisibility = dockMenu.addAction(QCoreApplication::translate("DesktopMenu", "隐藏桌宠"));
    QObject::connect(dockVisibility, &QAction::triggered, &manager, &DesktopPetManager::toggleDesktopVisibility);
    auto* dockClickThrough = dockMenu.addAction(QCoreApplication::translate("DesktopMenu", "鼠标穿透"));
    dockClickThrough->setCheckable(true);
    QObject::connect(dockClickThrough, &QAction::triggered, &manager, [&manager](bool checked) {
        manager.setAllClickThrough(checked);
    });
    auto* dockPrefs = dockMenu.addAction(QStringLiteral("偏好设置…"));
    QObject::connect(dockPrefs, &QAction::triggered, &manager, [&manager] {
        QTimer::singleShot(0, &manager, [&manager] { manager.openPreferencesDialog(); });
    });
    QObject::connect(&dockMenu, &QMenu::aboutToShow, &manager, [&manager, dockVisibility, dockClickThrough] {
        dockVisibility->setText(manager.isDesktopHidden()
            ? QCoreApplication::translate("DesktopMenu", "显示桌宠")
            : QCoreApplication::translate("DesktopMenu", "隐藏桌宠"));
        QSignalBlocker b(dockClickThrough);
        dockClickThrough->setChecked(manager.anyClickThrough());
    });
    dockMenu.setAsDockMenu();
#endif

    QMenu trayMenu;
    manager.setupGlobalMenu(trayMenu, true);
#ifdef Q_OS_WIN
    // menuBarIcon() is a black template glyph intended for the macOS menu bar;
    // on a dark Windows taskbar it becomes invisible. Use the colored app icon.
    QSystemTrayIcon tray(app.windowIcon(), &app);
#else
    QSystemTrayIcon tray(menuBarIcon(), &app);
#endif
    const auto updateTrayStatus = [&] {
        QString status = QStringLiteral("AuraPet");
        if (focus.phase() == FocusSession::Phase::Completed) {
            status += focus.kind() == FocusSession::TimerKind::Focus ? QStringLiteral(" · 专注已结束")
                                                                    : QStringLiteral(" · 休息已结束");
        } else if (focus.active()) {
            status += (focus.phase() == FocusSession::Phase::Paused ? QStringLiteral(" · 暂停 ")
                                                                     : QStringLiteral(" · 专注 "))
                + focus.remainingLabel();
        } else if (focus.doNotDisturb()) {
            status += QStringLiteral(" · 免打扰");
        }
        tray.setToolTip(status);
    };
    QObject::connect(&focus, &FocusSession::changed, &tray, updateTrayStatus);
    updateTrayStatus();
    tray.setContextMenu(&trayMenu);
    tray.show();
#ifdef Q_OS_WIN
    // Windows users expect a left click / double click on the tray icon to
    // bring the pets back instead of only exposing the context menu.
    QObject::connect(&tray, &QSystemTrayIcon::activated, &manager,
        [&manager](QSystemTrayIcon::ActivationReason reason) {
            if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
                manager.showAndRaiseAll();
            }
        });
#endif

    QObject::connect(&app, &DesktopApplication::showRequested, &manager, &DesktopPetManager::showAndRaiseAll);
    QObject::connect(&app, &DesktopApplication::fileRequested, &manager, [&](const QString& path) {
        manager.enqueueImport(path, false);
    });
    const bool importingCliPackage = !arguments.isEmpty() && isRolePackage(arguments.constFirst());
    if (importingCliPackage) {
        manager.enqueueImport(arguments.constFirst(), false);
    } else if (manager.petCount() == 0) {
        QString entriesErr;
        if (!library.available() || library.entries(entriesErr).isEmpty()) {
            QTimer::singleShot(150, &manager, [&manager] { manager.promptFirstPetImport(); });
        }
    }
    app.startFileDelivery();
    const QString crashReport = AppDiagnostics::consumePendingCrashReport();
    if (!crashReport.isEmpty()) {
        QTimer::singleShot(400, &manager, [crashReport] {
            QMessageBox box;
            box.setWindowTitle(QStringLiteral("检测到上次异常退出"));
            box.setIcon(QMessageBox::Warning);
            box.setText(QStringLiteral("AuraPet 上次运行时发生了意外崩溃，已自动保存本地崩溃日志。"));
            box.setInformativeText(QStringLiteral("日志文件：%1\n你可以打开日志目录查看，或提交到 GitHub Issues 帮助排查。").arg(crashReport));
            auto* openBtn = box.addButton(QStringLiteral("打开崩溃日志"), QMessageBox::AcceptRole);
            box.addButton(QStringLiteral("知道了"), QMessageBox::RejectRole);
            box.exec();
            if (box.clickedButton() == openBtn) {
                QDesktopServices::openUrl(QUrl::fromLocalFile(crashReport));
            }
        });
    }
    QTimer::singleShot(300, &manager, [] {
        SpeechPlayback::warmupNetworkAsync();
    });
    QTimer::singleShot(3500, &manager, [] {
        AppUpdater::checkForUpdates(nullptr, true);
    });
    if (parser.isSet(openRoleLibrary)) {
        QTimer::singleShot(0, &manager, [&manager] { manager.openRoleLibrary(); });
    }
    return app.exec();
}
