#include "voice_service_dialog.h"
#include "background_task.h"
#include "mac_companion_services.h"
#include "settings_store.h"
#include "speech_playback.h"
#include "voice_backends.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QTextCursor>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <functional>

#ifdef Q_OS_MACOS
#include <unistd.h>
#endif

namespace {
struct ManagedServerState {
    QProcess* proc = nullptr;
    QString logBuffer;
    std::function<void(const QString&)> onLogChunk;
};

void terminateProcessTree(QProcess* proc, bool waitBeforeForce = true)
{
    if (!proc || proc->state() == QProcess::NotRunning) {
        return;
    }
#ifdef Q_OS_WIN
    const qint64 pid = proc->processId();
    if (pid > 0) {
        // Kill the entire Windows child tree (setup wrapper + uv python trampoline + api_v2.py/server.py)
        // so no orphaned server stays listening with a broken stdout pipe ([Errno 22]).
        QProcess::execute(QStringLiteral("taskkill"),
                          {QStringLiteral("/PID"), QString::number(pid), QStringLiteral("/T"), QStringLiteral("/F")});
        proc->waitForFinished(1500);
        if (proc->state() == QProcess::NotRunning) {
            return;
        }
    }
    proc->kill();
    proc->waitForFinished(1000);
    Q_UNUSED(waitBeforeForce);
#else
    proc->terminate();
    if (!waitBeforeForce || !proc->waitForFinished(1500)) {
        proc->kill();
        proc->waitForFinished(1000);
    }
#endif
}

ManagedServerState& managedServerState(SpeechBackendId backend)
{
    static QHash<int, ManagedServerState*> states;
    const int key = static_cast<int>(backend);
    auto it = states.find(key);
    if (it != states.end() && it.value() && it.value()->proc) {
        return *it.value();
    }
    auto* state = new ManagedServerState;
    auto* proc = new QProcess(qApp);
    proc->setProcessChannelMode(QProcess::MergedChannels);
    state->proc = proc;
    // Permanently drain stdout/stderr into a bounded ring buffer even after the manager dialog closes
    // so the child TTS server NEVER blocks on a full OS pipe buffer!
    QObject::connect(proc, &QProcess::readyReadStandardOutput, proc, [state, proc] {
        const QString chunk = QString::fromUtf8(proc->readAllStandardOutput());
        if (chunk.isEmpty()) {
            return;
        }
        state->logBuffer = (state->logBuffer + chunk).right(32768);
        if (state->onLogChunk) {
            state->onLogChunk(chunk);
        }
    });
    QObject::connect(qApp, &QCoreApplication::aboutToQuit, proc, [proc] {
        terminateProcessTree(proc, true);
    });
    states.insert(key, state);
    return *state;
}

QProcess* managedServerProcess(SpeechBackendId backend)
{
    return managedServerState(backend).proc;
}

#ifdef Q_OS_MACOS
QString detectMacQwenLaunchAgentLabel()
{
    const QDir agents(QDir::home().filePath(QStringLiteral("Library/LaunchAgents")));
    for (const auto& candidate : {QStringLiteral("com.aurapet.qwen-tts"), QStringLiteral("com.gifpet.qwen-tts")}) {
        if (QFileInfo::exists(agents.filePath(candidate + QStringLiteral(".plist")))) {
            return candidate;
        }
    }
    return {};
}
#endif

QUrl buildHealthProbeUrl(const SpeechBackendDescriptor& desc, const QSettings& settings)
{
    const QUrl base = normalizeSpeechBackendUrl(desc.id, loadSpeechBackendEndpoint(settings, desc.id));
    QUrl probe = base.isValid() && !base.host().isEmpty() ? base : QUrl(QStringLiteral("http://127.0.0.1:%1").arg(desc.defaultPort));
    probe.setPath(desc.healthPath.isEmpty() ? QStringLiteral("/") : desc.healthPath);
    probe.setQuery({});
    probe.setFragment({});
    return probe;
}
} // namespace

void showLocalTtsManager(SpeechBackendId backend, QWidget& parent, QSettings& settings)
{
    Q_UNUSED(parent);
    const auto* desc = findSpeechBackend(backend);
    if (!desc || !desc->isLocalManaged) {
        return;
    }

    static QHash<int, QPointer<QDialog>> activeDialogs;
    const int backendKey = static_cast<int>(backend);
    if (auto existing = activeDialogs.value(backendKey)) {
        presentDialogWindow(*existing);
        return;
    }

    QDialog dialog(nullptr);
    dialog.setWindowModality(Qt::NonModal);
    activeDialogs.insert(backendKey, &dialog);
    dialog.setWindowTitle(QStringLiteral("%1 · 本地模型安装与服务管理").arg(desc->displayName));
    dialog.resize(640, 460);
    auto* layout = new QVBoxLayout(&dialog);

    auto* statusLabel = new QLabel(&dialog);
    statusLabel->setWordWrap(true);
    layout->addWidget(statusLabel);

    auto* variantRow = new QHBoxLayout;
    variantRow->addWidget(new QLabel(QStringLiteral("安装模型版本"), &dialog));
    auto* variantBox = new QComboBox(&dialog);
    for (const auto& v : desc->variants) {
        variantBox->addItem(v.label, v.id);
    }
    if (backend == SpeechBackendId::GptSovits) {
        const auto trainCfg = loadGptSovitsTrainingConfig(settings);
        const int idx = variantBox->findData(trainCfg.variant);
        variantBox->setCurrentIndex(idx >= 0 ? idx : 0);
    } else {
        variantBox->setCurrentIndex(0);
    }
    variantRow->addWidget(variantBox, 1);
    layout->addLayout(variantRow);

    auto* hintLabel = new QLabel(
        QStringLiteral("点击「一键下载安装」会自动创建隔离 Python 环境并下载模型权重（%1，国内自动切换 hf-mirror.com 镜像源，支持断点续传）。"
                       "安装完成后可直接启停本机 %2 端口服务；如果中途新装了 Python 3，无需重启 AuraPet 即可直接重试。")
            .arg(desc->estimatedDownloadSize)
            .arg(desc->defaultPort),
        &dialog);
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
    auto* probeBtn = new QPushButton(QStringLiteral("检测服务"), &dialog);
    auto* openDirBtn = new QPushButton(QStringLiteral("打开安装目录"), &dialog);
    auto* closeBtn = new QPushButton(QStringLiteral("关闭"), &dialog);
    for (auto* b : {installBtn, startBtn, stopBtn, probeBtn, openDirBtn, closeBtn}) {
        btnRow->addWidget(b);
    }
    layout->addLayout(btnRow);

    QProcess installer(&dialog);
    installer.setProcessChannelMode(QProcess::MergedChannels);
    auto* serverProc = managedServerProcess(backend);
    const QString installDir = managedLocalTtsInstallDir(backend);

    QNetworkAccessManager network(&dialog);
    network.setProxy(QNetworkProxy::NoProxy);
    bool probing = false;
    bool serviceReachable = false;
    bool waitingStart = false;
    int startProbes = 0;

#ifdef Q_OS_MACOS
    const QString macAgentLabel = (backend == SpeechBackendId::QwenLocal) ? detectMacQwenLaunchAgentLabel() : QString{};
    const QString macAgentDomain = QStringLiteral("gui/%1").arg(getuid());
    const QString macAgentService = macAgentLabel.isEmpty() ? QString{} : (macAgentDomain + u'/' + macAgentLabel);
    QProcess launchctl(&dialog);
    launchctl.setProgram(QStringLiteral("/bin/launchctl"));
    bool bootstrappingAgent = false;
#endif

    const auto appendLog = [&](const QString& text) {
        if (text.isEmpty()) return;
        logView->moveCursor(QTextCursor::End);
        logView->insertPlainText(text);
        logView->moveCursor(QTextCursor::End);
    };

    const auto refreshState = [&] {
        const LocalTtsInstallInfo info = detectLocalTtsInstallation(backend);
        const bool installing = installer.state() != QProcess::NotRunning;
        const bool procRunning = serverProc->state() != QProcess::NotRunning;
        const bool running = procRunning || serviceReachable;

        if (installing) {
            statusLabel->setText(QStringLiteral("状态：正在下载并安装 %1，请保持网络连接…").arg(desc->displayName));
        } else if (serviceReachable) {
            statusLabel->setText(QStringLiteral("状态：本地服务已就绪（http://127.0.0.1:%1）").arg(desc->defaultPort));
        } else if (procRunning || waitingStart) {
            statusLabel->setText(QStringLiteral("状态：本地服务正在启动并加载模型（端口 %1）…").arg(desc->defaultPort));
        } else if (info.installed) {
            statusLabel->setText(QStringLiteral("状态：%1（安装目录：%2）")
                                     .arg(info.statusText, QDir::toNativeSeparators(info.resolvedRoot)));
        } else {
            statusLabel->setText(QStringLiteral("状态：%1，点击下方「一键下载安装」即可自动部署。").arg(info.statusText));
        }

        installBtn->setText(installing ? QStringLiteral("取消安装")
                                       : (info.installed ? QStringLiteral("重新检查 / 补全权重") : QStringLiteral("一键下载安装")));
        installBtn->setEnabled(!procRunning && !waitingStart);
        variantBox->setEnabled(!installing && !running);
        startBtn->setEnabled(info.installed && !installing && !running && !waitingStart);
        bool canStop = procRunning || (backend == SpeechBackendId::GptSovits && serviceReachable);
#ifdef Q_OS_MACOS
        if (!macAgentLabel.isEmpty()) {
            canStop = canStop || serviceReachable;
        }
#endif
        stopBtn->setEnabled(canStop);
        probeBtn->setEnabled(!probing);
        openDirBtn->setEnabled(QFileInfo::exists(installDir));
    };

    QTimer pollTimer(&dialog);
    pollTimer.setSingleShot(true);
    const auto probeHealth = [&] {
        if (probing) {
            return;
        }
        probing = true;
        refreshState();
        QNetworkRequest req(buildHealthProbeUrl(*desc, settings));
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        req.setTransferTimeout(1500);
        auto* reply = network.get(req);
        reply->setReadBufferSize(4096);
        QObject::connect(reply, &QNetworkReply::finished, &dialog, [&, reply] {
            probing = false;
            const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QByteArray payload = reply->read(4096);
            const auto netErr = reply->error();
            reply->deleteLater();

            if (backend == SpeechBackendId::QwenLocal) {
                const auto body = QJsonDocument::fromJson(payload).object();
                serviceReachable = (netErr == QNetworkReply::NoError)
                    && body.value(QStringLiteral("ready")).toBool()
                    && body.value(QStringLiteral("sample_rate")).toInt() == 24000;
            } else {
                // GPT-SoVITS api_v2.py responds with HTTP status (e.g. 200/404/405/422) once listening.
                serviceReachable = (httpStatus > 0);
            }

            if (waitingStart && !serviceReachable && ++startProbes < 35) {
                pollTimer.start(1000);
            } else {
                waitingStart = false;
            }
            refreshState();
        });
    };
    QObject::connect(&pollTimer, &QTimer::timeout, &dialog, probeHealth);

#ifdef Q_OS_MACOS
    if (!macAgentLabel.isEmpty()) {
        QObject::connect(&launchctl, &QProcess::finished, &dialog, [&](int code, QProcess::ExitStatus state) {
            const QString errText = QString::fromUtf8(launchctl.readAllStandardError()).trimmed();
            if (!errText.isEmpty()) {
                appendLog(errText + u'\n');
            }
            if (waitingStart && (code != 0 || state != QProcess::NormalExit) && !bootstrappingAgent) {
                bootstrappingAgent = true;
                const QString plist = QDir::home().filePath(QStringLiteral("Library/LaunchAgents/") + macAgentLabel + QStringLiteral(".plist"));
                launchctl.start(QStringLiteral("/bin/launchctl"), {QStringLiteral("bootstrap"), macAgentDomain, plist});
                return;
            }
            probeHealth();
        });
    }
#endif

    QObject::connect(&installer, &QProcess::readyReadStandardOutput, &dialog, [&] {
        appendLog(QString::fromUtf8(installer.readAllStandardOutput()));
    });
    QObject::connect(&installer, &QProcess::finished, &dialog, [&](int code, QProcess::ExitStatus status) {
        appendLog(QString::fromUtf8(installer.readAllStandardOutput()));
        if (code == 0 && status == QProcess::NormalExit) {
            const LocalTtsInstallInfo info = detectLocalTtsInstallation(backend);
            if (info.installed) {
                if (backend == SpeechBackendId::GptSovits) {
                    auto cfg = loadGptSovitsTrainingConfig(settings);
                    cfg.rootDir = info.resolvedRoot;
                    cfg.variant = variantBox->currentData().toString();
                    saveGptSovitsTrainingConfig(settings, cfg);
                }
                saveSpeechBackendEndpoint(settings, backend, desc->defaultEndpoint);
                settings.sync();
            }
            appendLog(QStringLiteral("\n安装完成，已自动绑定本机模型目录与服务地址。\n"));
        } else {
            appendLog(QStringLiteral("\n安装未完成，请检查上方日志或网络连接后重试（支持断点续传）。\n"));
        }
        refreshState();
    });

    auto& serverState = managedServerState(backend);
    if (!serverState.logBuffer.isEmpty()) {
        appendLog(serverState.logBuffer);
    }
    serverState.onLogChunk = [&](const QString& chunk) { appendLog(chunk); };
    auto serverStateConn = QObject::connect(serverProc, &QProcess::stateChanged, &dialog, [&] {
        if (serverProc->state() == QProcess::NotRunning) {
            waitingStart = false;
            serviceReachable = false;
        }
        refreshState();
    });

    const auto resolveRuntimeOrWarn = [&](const QString& actionTitle, QString& outPython, QString& outScript) -> bool {
        auto probed = waitForBackground<PythonDiscoveryResult>(
            dialog, QStringLiteral("正在检测本机 Python 环境…"),
            [](QPromise<PythonDiscoveryResult>&) { return findSystemPython3(); });
        if (!probed) {
            return false;
        }
        const PythonDiscoveryResult pyRes = *probed;
        if (pyRes.executable.isEmpty()) {
            QMessageBox::warning(&dialog, actionTitle,
                QStringLiteral("未检测到可用的 Python 3（需要 3.10 及以上版本）。\n\n"
                               "请安装 Python 3.11 / 3.12 / 3.13（Windows 安装时建议勾选 Add Python to PATH），"
                               "安装完成后无需重启 AuraPet，直接再次点击即可自动识别。"));
            return false;
        }
        const QString script = locateBundledVoiceScript(desc->setupScriptName);
        if (script.isEmpty()) {
            QMessageBox::warning(&dialog, actionTitle,
                QStringLiteral("未找到安装脚本 voice/%1。\n"
                               "请确认 AuraPet 安装包完整，或重新解压/安装最新版本。").arg(desc->setupScriptName));
            return false;
        }
        outPython = pyRes.executable;
        outScript = script;
        appendLog(QStringLiteral("已检测到 Python %1（%2）\n")
                      .arg(pyRes.versionText, QDir::toNativeSeparators(pyRes.executable)));
        return true;
    };

    QObject::connect(installBtn, &QPushButton::clicked, &dialog, [&] {
        if (installer.state() != QProcess::NotRunning) {
            installer.terminate();
            return;
        }
        logView->clear();
        QString py;
        QString script;
        if (!resolveRuntimeOrWarn(QStringLiteral("缺少 Python 运行环境"), py, script)) {
            return;
        }
        installer.setProcessEnvironment(buildRefreshedPythonEnvironment(py));
        installer.start(py, {
            QStringLiteral("-u"), script, QStringLiteral("install"),
            QStringLiteral("--install-dir"), installDir,
            QStringLiteral("--variant"), variantBox->currentData().toString(),
        });
        refreshState();
    });

    QObject::connect(startBtn, &QPushButton::clicked, &dialog, [&] {
        SpeechPlayback::clearEndpointCooldown();
        waitingStart = true;
        startProbes = 0;

#ifdef Q_OS_MACOS
        const LocalTtsInstallInfo info = detectLocalTtsInstallation(backend);
        if (!macAgentLabel.isEmpty() && info.externallyManaged) {
            bootstrappingAgent = false;
            appendLog(QStringLiteral("正在通过 macOS LaunchAgent 启动 %1…\n").arg(macAgentLabel));
            launchctl.start(QStringLiteral("/bin/launchctl"), {QStringLiteral("kickstart"), macAgentService});
            refreshState();
            return;
        }
#endif

        QString py;
        QString script;
        if (!resolveRuntimeOrWarn(QStringLiteral("无法启动服务"), py, script)) {
            waitingStart = false;
            return;
        }
        serverProc->setProcessEnvironment(buildRefreshedPythonEnvironment(py));
        QStringList args = {
            QStringLiteral("-u"), script, QStringLiteral("serve"),
            QStringLiteral("--install-dir"), installDir,
            QStringLiteral("--port"), QString::number(desc->defaultPort),
            QStringLiteral("--variant"), variantBox->currentData().toString(),
        };
        if (backend == SpeechBackendId::QwenLocal) {
            const QString dbPath = QDir(SettingsStore::dataPath()).filePath(QStringLiteral("roles.sqlite3"));
            args << QStringLiteral("--role-database") << dbPath;
        }
        serverProc->start(py, args);
        pollTimer.start(1500);
        refreshState();
    });

    QObject::connect(stopBtn, &QPushButton::clicked, &dialog, [&] {
        waitingStart = false;
        pollTimer.stop();
        if (serverProc->state() != QProcess::NotRunning) {
            terminateProcessTree(serverProc, true);
        } else if (backend == SpeechBackendId::GptSovits && serviceReachable) {
            // Gracefully stop a previously launched GPT-SoVITS api_v2.py on this port.
            QUrl ctrlUrl = normalizeSpeechBackendUrl(backend, loadSpeechBackendEndpoint(settings, backend));
            ctrlUrl.setPath(ctrlUrl.path() + QStringLiteral("/control"));
            ctrlUrl.setQuery(QStringLiteral("command=exit"));
            QNetworkRequest req(ctrlUrl);
            req.setTransferTimeout(1500);
            auto* reply = network.get(req);
            QObject::connect(reply, &QNetworkReply::finished, reply, &QNetworkReply::deleteLater);
        }
#ifdef Q_OS_MACOS
        if (!macAgentLabel.isEmpty()) {
            launchctl.start(QStringLiteral("/bin/launchctl"), {QStringLiteral("bootout"), macAgentService});
        }
#endif
        serviceReachable = false;
        refreshState();
    });

    QObject::connect(probeBtn, &QPushButton::clicked, &dialog, probeHealth);
    QObject::connect(openDirBtn, &QPushButton::clicked, &dialog, [&] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(installDir));
    });
    QObject::connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    refreshState();
    probeHealth();
    QEventLoop loop;
    QObject::connect(&dialog, &QDialog::finished, &loop, &QEventLoop::quit);
    QObject::connect(qApp, &QCoreApplication::aboutToQuit, &dialog, &QDialog::close);
    presentDialogWindow(dialog);
    loop.exec();

    serverState.onLogChunk = nullptr;
    QObject::disconnect(serverStateConn);
    if (installer.state() != QProcess::NotRunning) {
        terminateProcessTree(&installer, true);
    }
}

void showVoiceService(QWidget& parent)
{
    SettingsStore stored;
    SpeechBackendId current = loadSpeechBackend(stored.native());
    if (current == SpeechBackendId::SystemVoice) {
        current = SpeechBackendId::QwenLocal;
    }
    showLocalTtsManager(current, parent, stored.native());
}

QString managedGptSovitsInstallDir()
{
    return managedLocalTtsInstallDir(SpeechBackendId::GptSovits);
}

bool isManagedGptSovitsInstalled(QString* resolvedRepoDir)
{
    const LocalTtsInstallInfo info = detectLocalTtsInstallation(SpeechBackendId::GptSovits);
    if (resolvedRepoDir) {
        *resolvedRepoDir = info.resolvedRoot;
    }
    return info.installed;
}

void showGptSovitsManager(QWidget& parent, QSettings& settings)
{
    showLocalTtsManager(SpeechBackendId::GptSovits, parent, settings);
}
