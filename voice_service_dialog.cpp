#include "voice_service_dialog.h"
#include "settings_store.h"
#include "speech_playback.h"
#include "voice_backends.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QEventLoop>
#include <QPointer>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTextCursor>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#ifdef Q_OS_MACOS
#include <unistd.h>
#endif

void showVoiceService(QWidget& parent)
{
    Q_UNUSED(parent);
    static QPointer<QDialog> activeQwenServiceDialog;
    if (activeQwenServiceDialog) {
        activeQwenServiceDialog->show();
        activeQwenServiceDialog->raise();
        activeQwenServiceDialog->activateWindow();
        return;
    }
    QDialog dialog(nullptr);
    dialog.setWindowModality(Qt::NonModal);
    activeQwenServiceDialog = &dialog;
    dialog.setWindowTitle(QStringLiteral("本地语音服务（TTS）"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* status = new QLabel(&dialog);
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    layout->addWidget(status);
    auto* help = new QLabel(QStringLiteral("朗读功能连接本机语音服务。语音服务关闭时，桌宠仍可使用文字聊天。"), &dialog);
    help->setWordWrap(true);
    layout->addWidget(help);
    auto* buttons = new QHBoxLayout;
    auto* start = new QPushButton(QStringLiteral("启动"), &dialog);
    auto* stop = new QPushButton(QStringLiteral("停止"), &dialog);
    auto* refresh = new QPushButton(QStringLiteral("刷新"), &dialog);
    auto* install = new QPushButton(QStringLiteral("安装说明"), &dialog);
    auto* close = new QPushButton(QStringLiteral("关闭"), &dialog);
    for (auto* button : {start, stop, refresh, install, close}) {
        buttons->addWidget(button);
    }
    layout->addLayout(buttons);
    dialog.resize(530, dialog.sizeHint().height());

    QNetworkAccessManager network;
    network.setProxy(QNetworkProxy::NoProxy);
    bool probing = false;
    bool ready = false;
    bool starting = false;
    int probes = 0;
    QString detail;

#ifdef Q_OS_MACOS
    const QDir agents(QDir::home().filePath(QStringLiteral("Library/LaunchAgents")));
    const auto domain = QStringLiteral("gui/%1").arg(getuid());
    QString label;
    for (const auto& candidate : {QStringLiteral("com.aurapet.qwen-tts"), QStringLiteral("com.gifpet.qwen-tts")}) {
        if (QFileInfo::exists(agents.filePath(candidate + QStringLiteral(".plist")))) {
            label = candidate;
            break;
        }
    }
    const auto service = domain + u'/' + label;
    QProcess launch;
    launch.setProgram(QStringLiteral("/bin/launchctl"));
    const auto run = [&](const QStringList& arguments) {
        launch.setArguments(arguments);
        launch.start();
    };
    bool bootstrapping = false;
    const auto canManage = [&] { return !label.isEmpty(); };
    const auto isBusy = [&] { return launch.state() != QProcess::NotRunning || starting; };
    const auto canStop = [&] { return !label.isEmpty() && launch.state() == QProcess::NotRunning; };
#elif defined(Q_OS_WIN)
    const QDir voiceRoot(QDir(SettingsStore::dataPath()).filePath(QStringLiteral("voice")));
    const QString winStartScript = voiceRoot.filePath(QStringLiteral("start-voice.cmd"));
    const QString winStopScript = voiceRoot.filePath(QStringLiteral("stop-voice.cmd"));
    const bool hasManagedScripts = QFileInfo::exists(winStartScript);
    QProcess launch;
    const auto canManage = [&] { return hasManagedScripts; };
    const auto isBusy = [&] { return launch.state() != QProcess::NotRunning || starting; };
    const auto canStop = [&] { return hasManagedScripts && QFileInfo::exists(winStopScript) && launch.state() == QProcess::NotRunning; };
#else
    const auto canManage = [] { return false; };
    const auto isBusy = [&] { return starting; };
    const auto canStop = [] { return false; };
#endif

    const auto updateButtons = [&] {
        start->setEnabled(canManage() && !ready && !isBusy() && !probing);
        stop->setEnabled(canStop());
        refresh->setEnabled(!probing);
    };
    QTimer poll;
    poll.setSingleShot(true);
    const auto probe = [&] {
        if (probing) {
            return;
        }
        probing = true;
        status->setText(starting ? QStringLiteral("正在等待本地语音模型加载…") : QStringLiteral("正在检查本地语音服务…"));
        updateButtons();
        QNetworkRequest request(QUrl(QStringLiteral("http://127.0.0.1:17860/health")));
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setTransferTimeout(1200);
        auto* reply = network.get(request);
        reply->setReadBufferSize(4096);
        QObject::connect(reply, &QNetworkReply::finished, &dialog, [&, reply] {
            probing = false;
            const auto body = QJsonDocument::fromJson(reply->read(4096)).object();
            ready = reply->error() == QNetworkReply::NoError && body.value(QStringLiteral("ready")).toBool()
                && body.value(QStringLiteral("sample_rate")).toInt() == 24000;
            reply->deleteLater();
            if (starting && !ready && ++probes < 30) {
                poll.start(1000);
            } else {
                const bool timedOut = starting && !ready;
                starting = false;
                if (ready) {
                    status->setText(canManage() ? QStringLiteral("本机服务已就绪。")
                                                : QStringLiteral("本机服务已就绪，由外部程序管理。"));
                } else if (!detail.isEmpty() || timedOut) {
                    status->setText(timedOut ? QStringLiteral("本地语音服务在等待时间内未就绪，请查看服务日志。") : detail);
                } else {
                    status->setText(canManage() ? QStringLiteral("本地语音服务当前未就绪。")
                                                : QStringLiteral("尚未发现已运行的本地语音服务，可按需部署本地 TTS 模型并启动服务。"));
                }
            }
            updateButtons();
        });
    };
    QObject::connect(&poll, &QTimer::timeout, &dialog, probe);

#ifdef Q_OS_MACOS
    QObject::connect(&launch, &QProcess::stateChanged, &dialog, updateButtons);
    QObject::connect(&launch, &QProcess::errorOccurred, &dialog, [&](QProcess::ProcessError failure) {
        if (failure == QProcess::FailedToStart) {
            starting = false;
            detail = launch.errorString();
            probe();
        }
    });
    QObject::connect(&launch, &QProcess::finished, &dialog, [&](int code, QProcess::ExitStatus state) {
        const auto stderrText = QString::fromUtf8(launch.readAllStandardError()).trimmed().left(400);
        if (starting && (code != 0 || state != QProcess::NormalExit) && !bootstrapping) {
            bootstrapping = true;
            run({QStringLiteral("bootstrap"), domain, agents.filePath(label + QStringLiteral(".plist"))});
            return;
        }
        if (code != 0 || state != QProcess::NormalExit) {
            starting = false;
            detail = stderrText.isEmpty() ? QStringLiteral("系统未能执行语音服务命令。") : stderrText;
        }
        probe();
    });
    QObject::connect(start, &QPushButton::clicked, &dialog, [&] {
        SpeechPlayback::clearEndpointCooldown();
        starting = true;
        bootstrapping = false;
        probes = 0;
        detail.clear();
        run({QStringLiteral("kickstart"), service});
    });
    QObject::connect(stop, &QPushButton::clicked, &dialog, [&] {
        starting = false;
        poll.stop();
        detail.clear();
        run({QStringLiteral("bootout"), service});
    });
#elif defined(Q_OS_WIN)
    QObject::connect(&launch, &QProcess::stateChanged, &dialog, updateButtons);
    QObject::connect(&launch, &QProcess::finished, &dialog, [&](int, QProcess::ExitStatus) { probe(); });
    QObject::connect(start, &QPushButton::clicked, &dialog, [&] {
        starting = true;
        probes = 0;
        detail.clear();
        if (!QProcess::startDetached(QStringLiteral("cmd.exe"), {QStringLiteral("/C"), winStartScript}, voiceRoot.absolutePath())) {
            starting = false;
            detail = QStringLiteral("无法启动本地语音服务脚本。");
        }
        probe();
    });
    QObject::connect(stop, &QPushButton::clicked, &dialog, [&] {
        starting = false;
        poll.stop();
        detail.clear();
        launch.start(QStringLiteral("cmd.exe"), {QStringLiteral("/C"), winStopScript});
    });
#endif

    QObject::connect(refresh, &QPushButton::clicked, &dialog, probe);
    QObject::connect(install, &QPushButton::clicked, &dialog, [] {
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/StewardAndrecher/AuraPet/releases")));
    });
    QObject::connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    probe();
    QEventLoop loop;
    QObject::connect(&dialog, &QDialog::finished, &loop, &QEventLoop::quit);
    QObject::connect(qApp, &QCoreApplication::aboutToQuit, &dialog, &QDialog::close);
    dialog.show();
    dialog.raise();
    dialog.activateWindow();
    loop.exec();
}

namespace {
QString locateSetupScript()
{
    const QDir appDir(QCoreApplication::applicationDirPath());
    const QDir dataDir(SettingsStore::dataPath());
    const QStringList candidates = {
        appDir.filePath(QStringLiteral("../Resources/voice/setup_gptsovits.py")),
        appDir.filePath(QStringLiteral("voice/setup_gptsovits.py")),
        appDir.filePath(QStringLiteral("../voice/setup_gptsovits.py")),
        dataDir.filePath(QStringLiteral("voice/setup_gptsovits.py")),
        QDir::current().filePath(QStringLiteral("voice/setup_gptsovits.py")),
    };
    for (const auto& p : candidates) {
        const QFileInfo info(p);
        if (info.isFile()) {
            return info.canonicalFilePath();
        }
    }
    return {};
}

QString findSetupPython()
{
    const QDir root(SettingsStore::dataPath());
    const QStringList candidates = {
        qEnvironmentVariable("AURAPET_TRAIN_PYTHON"),
#ifdef Q_OS_WIN
        root.filePath(QStringLiteral("voice/runtime/python/python.exe")),
        QStandardPaths::findExecutable(QStringLiteral("python")),
        QStandardPaths::findExecutable(QStringLiteral("python3")),
#else
        root.filePath(QStringLiteral("voice/runtime/python/bin/python3.12")),
        QStringLiteral("/opt/homebrew/bin/python3.12"),
        QStringLiteral("/opt/homebrew/bin/python3.11"),
        QStandardPaths::findExecutable(QStringLiteral("python3.12")),
        QStandardPaths::findExecutable(QStringLiteral("python3.11")),
        QStringLiteral("/opt/homebrew/bin/python3"),
        QStandardPaths::findExecutable(QStringLiteral("python3")),
#endif
    };
    for (const auto& path : candidates) {
        const QFileInfo info(path);
        if (info.isFile() && info.isExecutable()) {
            return info.absoluteFilePath();
        }
    }
    return {};
}

QProcess* managedGsvServerProcess()
{
    static QProcess* proc = [] {
        auto* p = new QProcess(qApp);
        p->setProcessChannelMode(QProcess::MergedChannels);
        QObject::connect(qApp, &QCoreApplication::aboutToQuit, p, [p] {
            if (p->state() != QProcess::NotRunning) {
                p->terminate();
                if (!p->waitForFinished(1500)) {
                    p->kill();
                }
            }
        });
        return p;
    }();
    return proc;
}
}

QString managedGptSovitsInstallDir()
{
    return QDir(SettingsStore::dataPath()).filePath(QStringLiteral("voice-gptsovits"));
}

bool isManagedGptSovitsInstalled(QString* resolvedRepoDir)
{
    const QDir installDir(managedGptSovitsInstallDir());
    const QDir repoDir(installDir.filePath(QStringLiteral("GPT-SoVITS")));
    if (resolvedRepoDir) {
        *resolvedRepoDir = repoDir.absolutePath();
    }
    const QFileInfo meta(installDir.filePath(QStringLiteral("installed.json")));
    const QFileInfo api(repoDir.filePath(QStringLiteral("api_v2.py")));
#ifdef Q_OS_WIN
    const QFileInfo py(repoDir.filePath(QStringLiteral(".venv/Scripts/python.exe")));
#else
    const QFileInfo py(repoDir.filePath(QStringLiteral(".venv/bin/python")));
#endif
    return meta.isFile() && api.isFile() && py.isFile();
}

void showGptSovitsManager(QWidget& parent, QSettings& settings)
{
    Q_UNUSED(parent);
    static QPointer<QDialog> activeGsvDialog;
    if (activeGsvDialog) {
        activeGsvDialog->show();
        activeGsvDialog->raise();
        activeGsvDialog->activateWindow();
        return;
    }
    QDialog dialog(nullptr);
    dialog.setWindowModality(Qt::NonModal);
    activeGsvDialog = &dialog;
    dialog.setWindowTitle(QStringLiteral("GPT-SoVITS v2Pro / v2ProPlus 一键安装与服务管理"));
    dialog.resize(620, 440);
    auto* layout = new QVBoxLayout(&dialog);

    auto* statusLabel = new QLabel(&dialog);
    statusLabel->setWordWrap(true);
    layout->addWidget(statusLabel);

    auto* variantRow = new QHBoxLayout;
    variantRow->addWidget(new QLabel(QStringLiteral("安装模型版本"), &dialog));
    auto* variantBox = new QComboBox(&dialog);
    variantBox->addItem(QStringLiteral("v2ProPlus（推荐 · 约 2.2 GB，音色还原度最佳）"), QStringLiteral("v2ProPlus"));
    variantBox->addItem(QStringLiteral("v2Pro（轻量版 · 约 2.1 GB，显存占用略低）"), QStringLiteral("v2Pro"));
    const auto trainCfg = loadGptSovitsTrainingConfig(settings);
    variantBox->setCurrentIndex(trainCfg.variant == QStringLiteral("v2Pro") ? 1 : 0);
    variantRow->addWidget(variantBox, 1);
    layout->addLayout(variantRow);

    auto* hintLabel = new QLabel(QStringLiteral(
        "点击「一键下载安装」会自动拉取 GPT-SoVITS 源码、创建隔离 Python 环境并下载官方预训练权重"
        "（国内自动切换 hf-mirror.com 镜像源，支持断点续传）。安装完成后可直接启动本地 9880 服务。"), &dialog);
    hintLabel->setWordWrap(true);
    hintLabel->setStyleSheet(QStringLiteral("color: palette(placeholder-text); font-size: 12px;"));
    layout->addWidget(hintLabel);

    auto* logView = new QPlainTextEdit(&dialog);
    logView->setReadOnly(true);
    layout->addWidget(logView, 1);

    auto* btnRow = new QHBoxLayout;
    auto* installBtn = new QPushButton(QStringLiteral("一键下载安装"), &dialog);
    auto* startBtn = new QPushButton(QStringLiteral("启动本地服务"), &dialog);
    auto* stopBtn = new QPushButton(QStringLiteral("停止服务"), &dialog);
    auto* openDirBtn = new QPushButton(QStringLiteral("打开安装目录"), &dialog);
    auto* closeBtn = new QPushButton(QStringLiteral("关闭"), &dialog);
    for (auto* b : {installBtn, startBtn, stopBtn, openDirBtn, closeBtn}) {
        btnRow->addWidget(b);
    }
    layout->addLayout(btnRow);

    QProcess installer(&dialog);
    installer.setProcessChannelMode(QProcess::MergedChannels);
    auto* serverProc = managedGsvServerProcess();
    const QString installDir = managedGptSovitsInstallDir();

    const auto appendLog = [&](const QString& text) {
        if (text.isEmpty()) return;
        logView->moveCursor(QTextCursor::End);
        logView->insertPlainText(text);
        logView->moveCursor(QTextCursor::End);
    };

    const auto refreshState = [&] {
        QString repoDir;
        const bool installed = isManagedGptSovitsInstalled(&repoDir);
        const bool installing = installer.state() != QProcess::NotRunning;
        const bool running = serverProc->state() != QProcess::NotRunning;

        if (installing) {
            statusLabel->setText(QStringLiteral("状态：正在下载并安装 GPT-SoVITS，请保持网络连接…"));
        } else if (running) {
            statusLabel->setText(QStringLiteral("状态：GPT-SoVITS 本地服务运行中（http://localhost:9880）"));
        } else if (installed) {
            statusLabel->setText(QStringLiteral("状态：已安装到 %1（点击「启动本地服务」即可发音）").arg(QDir::toNativeSeparators(repoDir)));
        } else {
            statusLabel->setText(QStringLiteral("状态：本机尚未安装 GPT-SoVITS，点击下方「一键下载安装」即可自动部署。"));
        }

        installBtn->setText(installing ? QStringLiteral("取消安装") : (installed ? QStringLiteral("重新检查 / 补全权重") : QStringLiteral("一键下载安装")));
        installBtn->setEnabled(!running);
        variantBox->setEnabled(!installing && !running);
        startBtn->setEnabled(installed && !installing && !running);
        stopBtn->setEnabled(running);
        openDirBtn->setEnabled(QFileInfo::exists(installDir));
    };

    QObject::connect(&installer, &QProcess::readyReadStandardOutput, &dialog, [&] {
        appendLog(QString::fromUtf8(installer.readAllStandardOutput()));
    });
    QObject::connect(&installer, &QProcess::finished, &dialog, [&](int code, QProcess::ExitStatus status) {
        appendLog(QString::fromUtf8(installer.readAllStandardOutput()));
        if (code == 0 && status == QProcess::NormalExit) {
            QString repoDir;
            if (isManagedGptSovitsInstalled(&repoDir)) {
                auto cfg = loadGptSovitsTrainingConfig(settings);
                cfg.rootDir = repoDir;
                cfg.variant = variantBox->currentData().toString();
                saveGptSovitsTrainingConfig(settings, cfg);
                saveGptSovitsEndpoint(settings, QStringLiteral("http://localhost:9880"));
                settings.sync();
            }
            appendLog(QStringLiteral("\n安装完成，已自动绑定本机 GPT-SoVITS 目录与服务地址。\n"));
        } else {
            appendLog(QStringLiteral("\n安装未完成，请检查上方日志或网络连接后重试（支持断点续传）。\n"));
        }
        refreshState();
    });

    auto serverLogConn = QObject::connect(serverProc, &QProcess::readyReadStandardOutput, &dialog, [&] {
        appendLog(QString::fromUtf8(serverProc->readAllStandardOutput()));
    });
    auto serverStateConn = QObject::connect(serverProc, &QProcess::stateChanged, &dialog, refreshState);

    QObject::connect(installBtn, &QPushButton::clicked, &dialog, [&] {
        if (installer.state() != QProcess::NotRunning) {
            installer.terminate();
            return;
        }
        const QString py = findSetupPython();
        const QString script = locateSetupScript();
        if (py.isEmpty() || script.isEmpty()) {
            QMessageBox::warning(&dialog, QStringLiteral("缺少运行环境"),
                QStringLiteral("未找到 Python 3 运行时或 voice/setup_gptsovits.py。请先安装 Python 3.11/3.12。"));
            return;
        }
        logView->clear();
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
#ifdef Q_OS_MACOS
        env.insert(QStringLiteral("PATH"), QStringLiteral("/opt/homebrew/bin:/usr/local/bin:") + env.value(QStringLiteral("PATH")));
#endif
        installer.setProcessEnvironment(env);
        installer.start(py, {
            QStringLiteral("-u"), script, QStringLiteral("install"),
            QStringLiteral("--install-dir"), installDir,
            QStringLiteral("--variant"), variantBox->currentData().toString(),
        });
        refreshState();
    });

    QObject::connect(startBtn, &QPushButton::clicked, &dialog, [&] {
        const QString py = findSetupPython();
        const QString script = locateSetupScript();
        if (py.isEmpty() || script.isEmpty()) {
            QMessageBox::warning(&dialog, QStringLiteral("无法启动服务"),
                QStringLiteral("未找到 Python 3 运行时或 voice/setup_gptsovits.py。"));
            return;
        }
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
#ifdef Q_OS_MACOS
        env.insert(QStringLiteral("PATH"), QStringLiteral("/opt/homebrew/bin:/usr/local/bin:") + env.value(QStringLiteral("PATH")));
#endif
        SpeechPlayback::clearEndpointCooldown();
        serverProc->setProcessEnvironment(env);
        serverProc->start(py, {
            QStringLiteral("-u"), script, QStringLiteral("serve"),
            QStringLiteral("--install-dir"), installDir,
            QStringLiteral("--port"), QStringLiteral("9880"),
            QStringLiteral("--variant"), variantBox->currentData().toString(),
        });
        refreshState();
    });

    QObject::connect(stopBtn, &QPushButton::clicked, &dialog, [&] {
        if (serverProc->state() != QProcess::NotRunning) {
            serverProc->terminate();
        }
    });

    QObject::connect(openDirBtn, &QPushButton::clicked, &dialog, [&] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(installDir));
    });
    QObject::connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    refreshState();
    QEventLoop loop;
    QObject::connect(&dialog, &QDialog::finished, &loop, &QEventLoop::quit);
    QObject::connect(qApp, &QCoreApplication::aboutToQuit, &dialog, &QDialog::close);
    dialog.show();
    dialog.raise();
    dialog.activateWindow();
    loop.exec();

    QObject::disconnect(serverLogConn);
    QObject::disconnect(serverStateConn);
    if (installer.state() != QProcess::NotRunning) {
        installer.terminate();
        installer.waitForFinished(1500);
    }
}
