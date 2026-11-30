#include "speech_playback.h"
#include "app_diagnostics.h"
#include "role_package.h"
#include "speech_text.h"
#include "voice_service_dialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEventLoop>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QStackedWidget>
#include <QTextBoundaryFinder>
#include <QThread>
#include <QUrlQuery>
#include <QVBoxLayout>

#include <algorithm>
#include <atomic>
#include <utility>

namespace {
const QString enabledKey = QStringLiteral("speech/enabled");
const QString endpointKey = QStringLiteral("speech/endpoint");
const QString defaultEndpoint = QStringLiteral("http") + QStringLiteral("://127.0.0.1:17860/v1/audio/speech");
constexpr int firstAudioMs = 1200;
constexpr int localFirstAudioMs = 18000;
constexpr int segmentPauseMs = 230;
constexpr int stalledStreamMs = 3500;
constexpr int localStalledStreamMs = 15000;
constexpr int packetBytes = SpeechPlayback::sampleRate * 2 * 60 / 1000;
constexpr int systemSpeechMs = 25000;
constexpr qint64 localUnreachableCooldownMs = 30000;

bool isLoopback(const QUrl& url)
{
    return url.host() == QStringLiteral("127.0.0.1") || url.host() == QStringLiteral("localhost")
        || url.host() == QStringLiteral("::1");
}

QString endpointCooldownKey(const QUrl& url)
{
    if (!url.isValid() || url.host().isEmpty()) {
        return {};
    }
    const QString host = url.host().compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0
        ? QStringLiteral("127.0.0.1")
        : url.host().toLower();
    const int port = url.port(url.scheme() == QStringLiteral("https") ? 443 : 80);
    return QStringLiteral("%1://%2:%3").arg(url.scheme().toLower(), host).arg(port);
}

struct TtsCooldownStore {
    QMutex mutex;
    QHash<QString, qint64> untilMs;

    bool inCooldown(const QUrl& url)
    {
        const QString key = endpointCooldownKey(url);
        if (key.isEmpty()) {
            return false;
        }
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QMutexLocker lock(&mutex);
        const auto it = untilMs.constFind(key);
        if (it == untilMs.constEnd()) {
            return false;
        }
        if (now >= it.value()) {
            untilMs.remove(key);
            return false;
        }
        return true;
    }

    void markUnreachable(const QUrl& url)
    {
        if (!isPrivateOrLoopbackHost(url.host())) {
            return;
        }
        const QString key = endpointCooldownKey(url);
        if (key.isEmpty()) {
            return;
        }
        const qint64 until = QDateTime::currentMSecsSinceEpoch() + localUnreachableCooldownMs;
        QMutexLocker lock(&mutex);
        untilMs.insert(key, until);
    }

    void clearEndpoint(const QUrl& url)
    {
        const QString key = endpointCooldownKey(url);
        if (key.isEmpty()) {
            return;
        }
        QMutexLocker lock(&mutex);
        untilMs.remove(key);
    }

    void clearAll()
    {
        QMutexLocker lock(&mutex);
        untilMs.clear();
    }
};

TtsCooldownStore& ttsCooldown()
{
    static TtsCooldownStore store;
    return store;
}

bool isUnreachableError(QNetworkReply::NetworkError err)
{
    return err == QNetworkReply::ConnectionRefusedError
        || err == QNetworkReply::HostNotFoundError
        || err == QNetworkReply::TimeoutError
        || err == QNetworkReply::NetworkSessionFailedError
        || err == QNetworkReply::TemporaryNetworkFailureError;
}

// Dedicated background network worker so QNetworkAccessManager initialization, TLS/proxy lookup,
// HTTP streaming, and WAV resampling never block the foreground GUI/GIF animation thread.
class TtsNetworkWorker : public QObject {
public:
    void warmup()
    {
        ensureNetwork();
    }

    void cancel(quint64 reqId)
    {
        if (auto* reply = replies_.take(reqId)) {
            disconnect(reply, nullptr, this, nullptr);
            reply->abort();
            reply->deleteLater();
        }
    }

    void shutdownAll()
    {
        const auto active = replies_.values();
        replies_.clear();
        for (QNetworkReply* reply : active) {
            if (reply) {
                disconnect(reply, nullptr, this, nullptr);
                reply->abort();
                reply->deleteLater();
            }
        }
        network_.reset();
    }

    void startQwenStream(quint64 reqId, const QUrl& url, const QByteArray& payload,
                         bool noProxy, const QString& traceId,
                         std::function<void(const QByteArray&, bool)> onChunk,
                         std::function<void(int, const QString&, bool)> onFail)
    {
        auto& nam = ensureNetwork();
        nam.setProxy(noProxy ? QNetworkProxy::NoProxy : QNetworkProxy::DefaultProxy);
        QNetworkRequest request(url);
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        request.setRawHeader("Accept", "audio/pcm");
        request.setRawHeader("X-Request-Id", traceId.toUtf8());
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setTransferTimeout(noProxy ? localFirstAudioMs : stalledStreamMs);

        QNetworkReply* reply = nam.post(request, payload);
        replies_.insert(reqId, reply);
        auto failedFlag = std::make_shared<bool>(false);

        auto handleReady = [this, reqId, reply, failedFlag, onChunk, onFail](bool last) {
            if (*failedFlag || replies_.value(reqId) != reply) {
                return;
            }
            const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QString content = reply->header(QNetworkRequest::ContentTypeHeader).toString();
            if (statusCode != 200 || !content.startsWith(QStringLiteral("audio/pcm"))) {
                *failedFlag = true;
                replies_.remove(reqId);
                disconnect(reply, nullptr, this, nullptr);
                reply->abort();
                reply->deleteLater();
                onFail(statusCode, QStringLiteral("HTTP %1 (%2)").arg(statusCode).arg(content), false);
                return;
            }
            const QByteArray bytes = reply->readAll();
            onChunk(bytes, last);
        };

        connect(reply, &QNetworkReply::readyRead, this, [handleReady] { handleReady(false); });
        connect(reply, &QNetworkReply::finished, this, [this, reqId, reply, failedFlag, handleReady, onFail] {
            if (*failedFlag || replies_.value(reqId) != reply) {
                return;
            }
            if (reply->error() != QNetworkReply::NoError) {
                *failedFlag = true;
                const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const QString errStr = reply->errorString();
                const bool unreachable = isUnreachableError(reply->error());
                replies_.remove(reqId);
                reply->deleteLater();
                onFail(statusCode, errStr, unreachable);
                return;
            }
            handleReady(true);
            replies_.remove(reqId);
            reply->deleteLater();
        });
    }

    void startWeightSwitch(quint64 reqId, const QUrl& url, bool noProxy,
                           std::function<void(bool, int, const QString&, bool)> onDone)
    {
        auto& nam = ensureNetwork();
        nam.setProxy(noProxy ? QNetworkProxy::NoProxy : QNetworkProxy::DefaultProxy);
        QNetworkRequest request(url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setTransferTimeout(noProxy ? localFirstAudioMs : stalledStreamMs);

        QNetworkReply* reply = nam.get(request);
        replies_.insert(reqId, reply);
        connect(reply, &QNetworkReply::finished, this, [this, reqId, reply, onDone] {
            if (replies_.value(reqId) != reply) {
                return;
            }
            replies_.remove(reqId);
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const bool ok = reply->error() == QNetworkReply::NoError && status >= 200 && status < 300;
            const QString errStr = reply->errorString();
            const bool unreachable = !ok && isUnreachableError(reply->error());
            reply->deleteLater();
            onDone(ok, status, errStr, unreachable);
        });
    }

    void startGptSovitsTts(quint64 reqId, const QUrl& url, const QByteArray& payload,
                           bool noProxy, const QString& traceId,
                           std::function<void(const QByteArray&, bool)> onChunk,
                           std::function<void(int, const QString&, bool)> onFail)
    {
        auto& nam = ensureNetwork();
        nam.setProxy(noProxy ? QNetworkProxy::NoProxy : QNetworkProxy::DefaultProxy);
        QNetworkRequest request(url);
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        request.setRawHeader("Accept", "audio/wav");
        request.setRawHeader("X-Request-Id", traceId.toUtf8());
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setTransferTimeout(noProxy ? localFirstAudioMs : stalledStreamMs);

        QNetworkReply* reply = nam.post(request, payload);
        replies_.insert(reqId, reply);
        auto wavBuf = std::make_shared<QByteArray>();

        connect(reply, &QNetworkReply::readyRead, this, [this, reqId, reply, wavBuf] {
            if (replies_.value(reqId) == reply) {
                wavBuf->append(reply->readAll());
            }
        });
        connect(reply, &QNetworkReply::finished, this, [this, reqId, reply, wavBuf, onChunk, onFail] {
            if (replies_.value(reqId) != reply) {
                return;
            }
            replies_.remove(reqId);
            wavBuf->append(reply->readAll());
            const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QNetworkReply::NetworkError netErr = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();

            if (netErr != QNetworkReply::NoError || statusCode != 200) {
                const bool unreachable = isUnreachableError(netErr);
                const QString detail = QStringLiteral("%1 (HTTP %2) %3")
                    .arg(errStr).arg(statusCode).arg(QString::fromUtf8(wavBuf->left(240)));
                onFail(statusCode, detail, unreachable);
                return;
            }
            QString decodeErr;
            QByteArray pcm = decodeWavToPcm24kMono(*wavBuf, &decodeErr);
            if (pcm.isEmpty()) {
                onFail(statusCode, decodeErr.isEmpty() ? QStringLiteral("WAV 解码为空") : decodeErr, false);
                return;
            }
            onChunk(pcm, true);
        });
    }

private:
    QNetworkAccessManager& ensureNetwork()
    {
        if (!network_) {
            network_ = std::make_unique<QNetworkAccessManager>();
        }
        return *network_;
    }

    std::unique_ptr<QNetworkAccessManager> network_;
    QHash<quint64, QNetworkReply*> replies_;
};

struct TtsWorkerRuntime {
    QThread* thread = nullptr;
    TtsNetworkWorker* worker = nullptr;
    std::atomic<bool> shuttingDown{false};
    std::atomic<quint64> nextReqId{1};

    TtsWorkerRuntime()
    {
        thread = new QThread;
        thread->setObjectName(QStringLiteral("AuraPet-TTS-Net"));
        worker = new TtsNetworkWorker;
        worker->moveToThread(thread);
        QObject::connect(thread, &QThread::finished, worker, &QObject::deleteLater);
        thread->start();

        if (auto* app = QCoreApplication::instance()) {
            QObject::connect(app, &QCoreApplication::aboutToQuit, app, [this] {
                shutdown();
            });
        }
    }

    void shutdown()
    {
        bool expected = false;
        if (!shuttingDown.compare_exchange_strong(expected, true)) {
            return;
        }
        if (thread && thread->isRunning()) {
            QMetaObject::invokeMethod(worker, [w = worker] {
                w->shutdownAll();
            }, Qt::BlockingQueuedConnection);
            thread->quit();
            thread->wait(1500);
        }
    }
};

TtsWorkerRuntime& ttsRuntime()
{
    static TtsWorkerRuntime runtime;
    return runtime;
}

QString roleKey(const QString& role, const QString& item)
{
    return QStringLiteral("speech/roles/") + role + u'/' + item;
}

QUrl speechUrl(QString address)
{
    QUrl url(address.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
        || url.hasQuery() || url.hasFragment() || (url.scheme() == QStringLiteral("http") && !isLoopback(url))
        || (url.scheme() != QStringLiteral("http") && url.scheme() != QStringLiteral("https"))) {
        return {};
    }
    if (url.host().compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0) {
        url.setHost(QStringLiteral("127.0.0.1"));
    }
    if (url.path().isEmpty() || url.path() == QStringLiteral("/")) {
        url.setPath(QStringLiteral("/v1/audio/speech"));
    } else if (url.path() == QStringLiteral("/v1") || url.path() == QStringLiteral("/v1/")) {
        url.setPath(QStringLiteral("/v1/audio/speech"));
    }
    return url;
}

qsizetype segmentEnd(const QString& text, bool force, bool finished)
{
    constexpr qsizetype comfortable = 48;
    constexpr qsizetype maximum = 88;
    qsizetype soft = 0;
    const auto limit = qMin(text.size(), maximum);
    for (qsizetype i = 0; i < limit; ++i) {
        const auto c = text.at(i);
        const bool period = c == u'.' && (i + 1 < text.size() ? text.at(i + 1).isSpace() : finished);
        if (i > 0 && (period || QStringLiteral("。！？!?\n").contains(c))) {
            return i + 1;
        }
        if (i >= 8 && (QStringLiteral("，、,；;").contains(c) || (i >= 18 && c.isSpace()))) {
            soft = i + 1;
            if (i >= comfortable) {
                return soft;
            }
        }
    }
    if (soft > 0 && (force || limit >= comfortable)) {
        return soft;
    }
    if (limit == maximum && text.size() > maximum) {
        QTextBoundaryFinder words(QTextBoundaryFinder::Word, text);
        words.setPosition(maximum + 1);
        const auto boundary = words.toPreviousBoundary();
        if (boundary >= comfortable) {
            return boundary;
        }
        QTextBoundaryFinder characters(QTextBoundaryFinder::Grapheme, text);
        characters.setPosition(maximum + 1);
        return characters.toPreviousBoundary();
    }
    return finished ? text.size() : 0;
}

QList<qsizetype> captionEnds(const QString& text, qsizetype offset)
{
    QList<qsizetype> ends;
    QTextBoundaryFinder graphemes(QTextBoundaryFinder::Grapheme, text);
    for (auto end = graphemes.toNextBoundary(); end > 0; end = graphemes.toNextBoundary()) {
        ends.append(offset + end);
    }
    return ends;
}

QWidget* makeFilePickerRow(QWidget* parent, QLineEdit* edit, const QString& title, const QString& filter)
{
    auto* container = new QWidget(parent);
    auto* row = new QHBoxLayout(container);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(6);
    row->addWidget(edit, 1);
    auto* browse = new QPushButton(QStringLiteral("浏览…"), container);
    QObject::connect(browse, &QPushButton::clicked, parent, [parent, edit, title, filter] {
        const QString picked = QFileDialog::getOpenFileName(parent, title, edit->text(), filter);
        if (!picked.isEmpty()) {
            edit->setText(picked);
        }
    });
    row->addWidget(browse);
    return container;
}
} // namespace

void SpeechPlayback::warmupNetworkAsync()
{
    auto& rt = ttsRuntime();
    if (rt.shuttingDown.load()) {
        return;
    }
    QMetaObject::invokeMethod(rt.worker, [w = rt.worker] {
        w->warmup();
    }, Qt::QueuedConnection);
}

void SpeechPlayback::clearEndpointCooldown()
{
    ttsCooldown().clearAll();
}

SpeechPlayback::SpeechPlayback(QSettings& settings, std::unique_ptr<PcmOutput> output,
                               std::unique_ptr<SystemSpeechOutput> system, std::unique_ptr<RecordingOutput> recording)
    : settings_(settings), output_(std::move(output)), system_(std::move(system)), recording_(std::move(recording))
{
    phraseTimer_.setSingleShot(true);
    phraseTimer_.setInterval(segmentPauseMs);
    firstAudioTimer_.setSingleShot(true);
    firstAudioTimer_.setInterval(firstAudioMs);
    streamTimer_.setSingleShot(true);
    streamTimer_.setInterval(stalledStreamMs);
    playbackTimer_.setInterval(25);
    playbackTimer_.setTimerType(Qt::PreciseTimer);
    connect(&phraseTimer_, &QTimer::timeout, this, [this] {
        segment(true);
        tick();
    });
    connect(&firstAudioTimer_, &QTimer::timeout, this, &SpeechPlayback::finishReading);
    connect(&streamTimer_, &QTimer::timeout, this, &SpeechPlayback::finishReading);
    connect(&playbackTimer_, &QTimer::timeout, this, &SpeechPlayback::tick);
}

SpeechPlayback::~SpeechPlayback()
{
    reset();
}

void SpeechPlayback::configure(QWidget& parent, const QString& roleId)
{
    Q_UNUSED(parent);
    static QPointer<QDialog> activeVoiceDialog;
    if (activeVoiceDialog) {
        activeVoiceDialog->show();
        activeVoiceDialog->raise();
        activeVoiceDialog->activateWindow();
        return;
    }
    QDialog dialog(nullptr);
    dialog.setWindowModality(Qt::NonModal);
    activeVoiceDialog = &dialog;
    dialog.setWindowTitle(QStringLiteral("回复语音设置"));
    dialog.setMinimumWidth(520);
    auto* root = new QVBoxLayout(&dialog);

    auto* topForm = new QFormLayout;
    auto* enabled = new QCheckBox(QStringLiteral("朗读桌宠发言"), &dialog);
    enabled->setChecked(settings_.value(enabledKey, false).toBool());
    topForm->addRow(enabled);

    auto* backendPicker = new QComboBox(&dialog);
    backendPicker->setObjectName(QStringLiteral("speechBackendPicker"));
    const SpeechBackendId currentBackend = loadSpeechBackend(settings_);
    int currentIdx = 0;
    const auto& backends = availableSpeechBackends();
    for (int i = 0; i < backends.size(); ++i) {
        backendPicker->addItem(backends[i].displayName, static_cast<int>(backends[i].id));
        if (backends[i].id == currentBackend) {
            currentIdx = i;
        }
    }
    backendPicker->setCurrentIndex(currentIdx);
    topForm->addRow(QStringLiteral("发音引擎"), backendPicker);

    const auto langKey = roleKey(roleId, QStringLiteral("language"));
    auto* language = new QComboBox(&dialog);
    language->addItems({QStringLiteral("自动识别"), QStringLiteral("中文"), QStringLiteral("日文")});
    language->setCurrentIndex(qBound(0, settings_.value(langKey, 0).toInt(), 2));
    topForm->addRow(QStringLiteral("当前角色语言"), language);
    root->addLayout(topForm);

    auto* stack = new QStackedWidget(&dialog);

    // Page 0: Qwen3-TTS local / compatible server
    auto* qwenPage = new QWidget(stack);
    auto* qwenForm = new QFormLayout(qwenPage);
    qwenForm->setContentsMargins(0, 8, 0, 4);
    auto* qwenEndpoint = new QLineEdit(settings_.value(endpointKey, defaultEndpoint).toString(), qwenPage);
    qwenEndpoint->setObjectName(QStringLiteral("voiceServiceEndpoint"));
    const auto zh = roleKey(roleId, QStringLiteral("zh"));
    const auto ja = roleKey(roleId, QStringLiteral("ja"));
    auto* chinese = new QLineEdit(voiceName(roleId, QStringLiteral("zh")), qwenPage);
    auto* japanese = new QLineEdit(voiceName(roleId, QStringLiteral("ja")), qwenPage);
    auto* qwenTip = new QLabel(QStringLiteral(
        "调用本地语音服务（默认 127.0.0.1:17860），支持流式 PCM 播放；角色已导入语料并识别台词后会自动使用自有音色。"), qwenPage);
    qwenTip->setWordWrap(true);
    qwenTip->setStyleSheet(QStringLiteral("color: palette(placeholder-text); font-size: 12px;"));
    qwenForm->addRow(QStringLiteral("语音服务地址"), qwenEndpoint);
    qwenForm->addRow(QStringLiteral("中文音色名"), chinese);
    qwenForm->addRow(QStringLiteral("日文音色名"), japanese);
    qwenForm->addRow(qwenTip);
    stack->addWidget(qwenPage);

    // Page 1: GPT-SoVITS v2Pro / v2ProPlus (api_v2.py)
    auto* gsvPage = new QWidget(stack);
    auto* gsvForm = new QFormLayout(gsvPage);
    gsvForm->setContentsMargins(0, 8, 0, 4);
    auto* gsvInstallRow = new QWidget(gsvPage);
    auto* gsvInstallLayout = new QHBoxLayout(gsvInstallRow);
    gsvInstallLayout->setContentsMargins(0, 0, 0, 0);
    auto* gsvLocalStatus = new QLabel(gsvInstallRow);
    auto* gsvManageBtn = new QPushButton(gsvInstallRow);
    const auto syncGsvLocalRow = [gsvLocalStatus, gsvManageBtn] {
        const bool installed = isManagedGptSovitsInstalled();
        gsvLocalStatus->setText(installed ? QStringLiteral("本机已安装 v2Pro/v2ProPlus")
                                          : QStringLiteral("本机未安装（可一键下载约 2.2 GB）"));
        gsvManageBtn->setText(installed ? QStringLiteral("启动 / 管理本机服务…")
                                        : QStringLiteral("一键下载安装…"));
    };
    syncGsvLocalRow();
    gsvInstallLayout->addWidget(gsvLocalStatus, 1);
    gsvInstallLayout->addWidget(gsvManageBtn);
    gsvForm->addRow(QStringLiteral("本机模型与服务"), gsvInstallRow);

    auto* gsvEndpoint = new QLineEdit(loadGptSovitsEndpoint(settings_), gsvPage);
    gsvEndpoint->setPlaceholderText(QStringLiteral("127.0.0.1:9880 或局域网/Tailscale 地址"));
    QObject::connect(gsvManageBtn, &QPushButton::clicked, &dialog, [&] {
        showGptSovitsManager(dialog, settings_);
        syncGsvLocalRow();
        gsvEndpoint->setText(loadGptSovitsEndpoint(settings_));
    });
    const QString editLang = language->currentIndex() == 2 ? QStringLiteral("ja") : QStringLiteral("zh");
    const GptSovitsRoleConfig gsvCfg = loadGptSovitsRoleConfig(settings_, roleId, editLang);

    auto* gsvRefPath = new QLineEdit(gsvCfg.refAudioPath, gsvPage);
    gsvRefPath->setPlaceholderText(QStringLiteral("留空则自动使用角色库参考音（需 3–10 秒 WAV）"));
    auto* gsvPromptText = new QLineEdit(gsvCfg.promptText, gsvPage);
    gsvPromptText->setPlaceholderText(QStringLiteral("留空则自动使用角色库参考台词"));
    auto* gsvGptWeights = new QLineEdit(gsvCfg.gptWeightsPath, gsvPage);
    gsvGptWeights->setPlaceholderText(QStringLiteral("可选：该角色微调后的 GPT .ckpt 权重路径"));
    auto* gsvSovitsWeights = new QLineEdit(gsvCfg.sovitsWeightsPath, gsvPage);
    gsvSovitsWeights->setPlaceholderText(QStringLiteral("可选：该角色微调后的 SoVITS .pth 权重路径"));
    auto* gsvTip = new QLabel(QStringLiteral(
        "适配 GPT-SoVITS v2Pro / v2ProPlus 的 api_v2.py（默认 127.0.0.1:9880）。\n"
        "支持连接本机或局域网 Windows N 卡服务；填写微调权重后会在发言前自动切换模型，音频自动重采样为 24kHz 播放。"), gsvPage);
    gsvTip->setWordWrap(true);
    gsvTip->setStyleSheet(QStringLiteral("color: palette(placeholder-text); font-size: 12px;"));
    gsvForm->addRow(QStringLiteral("api_v2 服务地址"), gsvEndpoint);
    gsvForm->addRow(QStringLiteral("参考音频路径"),
                    makeFilePickerRow(gsvPage, gsvRefPath, QStringLiteral("选择 3–10 秒 WAV 参考音"), QStringLiteral("WAV 音频 (*.wav)")));
    gsvForm->addRow(QStringLiteral("参考音频台词"), gsvPromptText);
    gsvForm->addRow(QStringLiteral("GPT 权重 (.ckpt)"),
                    makeFilePickerRow(gsvPage, gsvGptWeights, QStringLiteral("选择 GPT 权重文件"), QStringLiteral("GPT 权重 (*.ckpt);;所有文件 (*)")));
    gsvForm->addRow(QStringLiteral("SoVITS 权重 (.pth)"),
                    makeFilePickerRow(gsvPage, gsvSovitsWeights, QStringLiteral("选择 SoVITS 权重文件"), QStringLiteral("SoVITS 权重 (*.pth);;所有文件 (*)")));
    gsvForm->addRow(gsvTip);
    stack->addWidget(gsvPage);

    // Page 2: System native voice
    auto* sysPage = new QWidget(stack);
    auto* sysLayout = new QVBoxLayout(sysPage);
    sysLayout->setContentsMargins(0, 12, 0, 12);
    auto* sysTip = new QLabel(QStringLiteral(
        "直接使用系统自带语音合成引擎（macOS AVSpeech / Windows SAPI），无需启动本地模型服务，零显存占用。"), sysPage);
    sysTip->setWordWrap(true);
    sysLayout->addWidget(sysTip);
    sysLayout->addStretch();
    stack->addWidget(sysPage);

    root->addWidget(stack);

    const auto syncBackendPage = [&] {
        const auto id = static_cast<SpeechBackendId>(backendPicker->currentData().toInt());
        if (id == SpeechBackendId::GptSovits) {
            stack->setCurrentIndex(1);
        } else if (id == SpeechBackendId::SystemVoice) {
            stack->setCurrentIndex(2);
        } else {
            stack->setCurrentIndex(0);
        }
    };
    connect(backendPicker, &QComboBox::currentIndexChanged, &dialog, syncBackendPage);
    syncBackendPage();

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    root->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto selectedBackend = static_cast<SpeechBackendId>(backendPicker->currentData().toInt());
        if (enabled->isChecked()) {
            if (selectedBackend == SpeechBackendId::QwenLocal
                && (speechUrl(qwenEndpoint->text()).isEmpty()
                    || chinese->text().trimmed().isEmpty() || japanese->text().trimmed().isEmpty())) {
                QMessageBox::information(&dialog, QStringLiteral("语音设置"),
                                         QStringLiteral("请填写本地语音服务地址及中/日文音色名。远程地址使用 HTTPS，本机可用 HTTP。"));
                return;
            }
            if (selectedBackend == SpeechBackendId::GptSovits
                && normalizeGptSovitsBaseUrl(gsvEndpoint->text()).isEmpty()) {
                QMessageBox::information(&dialog, QStringLiteral("语音设置"),
                                         QStringLiteral("请填写有效的 GPT-SoVITS api_v2 地址（本机/局域网可用 HTTP，公网请用 HTTPS）。"));
                return;
            }
        }

        settings_.setValue(enabledKey, enabled->isChecked());
        saveSpeechBackend(settings_, selectedBackend);
        settings_.setValue(endpointKey, qwenEndpoint->text().trimmed());
        for (const auto& entry : {qMakePair(zh, chinese->text().trimmed()), qMakePair(ja, japanese->text().trimmed())}) {
            if (entry.second == roleVoiceAlias(roleId, entry.first.section(u'/', -1))) {
                settings_.remove(entry.first);
            } else {
                settings_.setValue(entry.first, entry.second);
            }
        }
        saveGptSovitsEndpoint(settings_, gsvEndpoint->text());
        const QString saveLang = language->currentIndex() == 2 ? QStringLiteral("ja") : QStringLiteral("zh");
        GptSovitsRoleConfig updatedGsv;
        updatedGsv.refAudioPath = gsvRefPath->text().trimmed();
        updatedGsv.promptText = gsvPromptText->text().trimmed();
        updatedGsv.promptLang = saveLang;
        updatedGsv.gptWeightsPath = gsvGptWeights->text().trimmed();
        updatedGsv.sovitsWeightsPath = gsvSovitsWeights->text().trimmed();
        saveGptSovitsRoleConfig(settings_, roleId, saveLang, updatedGsv);

        settings_.setValue(langKey, language->currentIndex());
        settings_.sync();
        clearEndpointCooldown();
        stopReading();
        dialog.accept();
    });
    QEventLoop loop;
    QObject::connect(&dialog, &QDialog::finished, &loop, &QEventLoop::quit);
    QObject::connect(qApp, &QCoreApplication::aboutToQuit, &dialog, &QDialog::close);
    dialog.show();
    dialog.raise();
    dialog.activateWindow();
    loop.exec();
}

bool SpeechPlayback::available() const
{
    if (quiet_ || !settings_.value(enabledKey, false).toBool()) {
        return false;
    }
    const auto backend = loadSpeechBackend(settings_);
    if (backend == SpeechBackendId::SystemVoice) {
        return true;
    }
    if (backend == SpeechBackendId::GptSovits) {
        const QUrl base = normalizeGptSovitsBaseUrl(loadGptSovitsEndpoint(settings_));
        return !base.isEmpty() && !ttsCooldown().inCooldown(base);
    }
    const QUrl base = speechUrl(settings_.value(endpointKey, defaultEndpoint).toString());
    return !base.isEmpty() && !ttsCooldown().inCooldown(base);
}

void SpeechPlayback::setQuiet(bool quiet)
{
    quiet_ = quiet;
    if (quiet) {
        stopReading();
    }
}

void SpeechPlayback::setPackagedVoices(const QString& roleId, const QJsonObject& voices, const QJsonObject& cardVoices)
{
    packagedRole_ = roleId;
    packagedVoices_ = voices;
    cardVoices_ = cardVoices;
}

void SpeechPlayback::setPackagedVoiceFiles(const QString& roleId, const QMap<QString, QString>& refFilePaths)
{
    if (roleId == packagedRole_ || packagedRole_.isEmpty()) {
        packagedRole_ = roleId;
        packagedRefFiles_ = refFilePaths;
    }
}

QString SpeechPlayback::voiceName(const QString& roleId, const QString& language) const
{
    const auto endpoint = speechUrl(settings_.value(endpointKey, defaultEndpoint).toString());
    const bool localDefault = (endpoint.host() == QStringLiteral("127.0.0.1") || endpoint.host() == QStringLiteral("localhost"))
        && endpoint.port() == 17860;
    if (roleId == packagedRole_ && packagedVoices_.contains(language) && localDefault) {
        const QString overrideVoice = settings_.value(roleKey(roleId, language)).toString().trimmed();
        if (!overrideVoice.isEmpty() && overrideVoice != language) {
            return overrideVoice;
        }
        return roleVoiceAlias(roleId, language);
    }
    const QString cardHint = (roleId == packagedRole_) ? cardVoices_.value(language).toString().trimmed() : QString{};
    const QString fallback = !cardHint.isEmpty() ? cardHint : language;
    return settings_.value(roleKey(roleId, language), fallback).toString();
}

void SpeechPlayback::begin(const QString& roleId)
{
    reset();
    currentRoleId_ = roleId;
    if (available()) {
        activeBackend_ = loadSpeechBackend(settings_);
        usingSystem_ = (activeBackend_ == SpeechBackendId::SystemVoice);
        if (activeBackend_ == SpeechBackendId::GptSovits) {
            url_ = normalizeGptSovitsBaseUrl(loadGptSovitsEndpoint(settings_));
        } else {
            url_ = speechUrl(settings_.value(endpointKey, defaultEndpoint).toString());
        }
        chineseVoice_ = voiceName(roleId, QStringLiteral("zh"));
        japaneseVoice_ = voiceName(roleId, QStringLiteral("ja"));
        const int language = settings_.value(roleKey(roleId, QStringLiteral("language")), 0).toInt();
        if (language != 0) {
            language_ = language == 2 ? QStringLiteral("ja") : QStringLiteral("zh");
        }
        manages_ = speaking_ = true;
    }
}

bool SpeechPlayback::playRecording(const QByteArray& bytes, const QString& caption)
{
    reset();
    if (quiet_ || !recording_->play(bytes)) {
        return false;
    }
    text_ = caption;
    current_.captions = captionEnds(caption, 0);
    speaking_ = finished_ = playingRecording_ = true;
    playbackTimer_.start();
    return true;
}

void SpeechPlayback::submit(const QString& text, bool finished)
{
    if (!manages_) {
        return;
    }
    finished_ = finished;
    const bool appended = text.startsWith(text_);
    text_ = text;
    if (!appended) {
        shown_ = -1;
        if (speaking_) {
            finishReading();
            return;
        }
    }
    if (!speaking_) {
        reveal(text_.size());
        if (finished_) {
            emit ended();
        }
        return;
    }
    segment(false);
    if (!finished_ && cut_ < text_.size() && !phraseTimer_.isActive()) {
        phraseTimer_.start();
    }
    if (!playbackTimer_.isActive()) {
        playbackTimer_.start();
    }
    tick();
}

void SpeechPlayback::segment(bool allowShortPause)
{
    static const QRegularExpression words(QStringLiteral(R"([\p{L}\p{N}])"));
    while (segments_.size() < 3 && cut_ < text_.size()) {
        const auto filtered = textForSpeech(QStringView(text_).mid(cut_), finished_);
        qsizetype length = 0;
        if (!filtered.asides.isEmpty()) {
            const auto& aside = filtered.asides.first();
            if (aside.textOffset == 0) {
                if (!aside.closed) {
                    if (finished_) {
                        cut_ = text_.size();
                    }
                    break;
                }
                qsizetype asideEnd = cut_ + aside.sourceEnd;
                while (asideEnd < text_.size() && text_.at(asideEnd) == u'*') {
                    ++asideEnd;
                }
                if (aside.pauseMs > 0) {
                    Segment pause;
                    pause.kind = Segment::Kind::Pause;
                    pause.end = asideEnd;
                    pause.pauseMs = aside.pauseMs;
                    pause.captions = captionEnds(text_.mid(cut_, asideEnd - cut_), cut_);
                    segments_.enqueue(std::move(pause));
                }
                cut_ = asideEnd;
                continue;
            }
            const bool boundaryComplete = aside.closed || finished_;
            const QString prefix = filtered.text.left(aside.textOffset);
            length = segmentEnd(prefix, allowShortPause || boundaryComplete, boundaryComplete);
        } else {
            if (filtered.text.isEmpty()) {
                if (finished_) {
                    cut_ = text_.size();
                }
                break;
            }
            length = segmentEnd(filtered.text, allowShortPause, finished_);
        }
        if (length == 0) {
            break;
        }
        const auto phrase = QStringView(filtered.text).first(length);
        const auto spoken = phrase.trimmed();
        Segment next;
        next.kind = Segment::Kind::Spoken;
        if (words.matchView(spoken).hasMatch()) {
            const auto first = spoken.data() - phrase.data();
            next.text = spoken.toString();
            for (qsizetype i = first; i < first + spoken.size(); ++i) {
                next.spokenEnds.append(cut_ + filtered.sourceEnds.at(i));
            }
            for (const auto end : captionEnds(next.text, 0)) {
                next.captions.append(next.spokenEnds.at(end - 1));
            }
        }
        cut_ += filtered.sourceEnds.at(length - 1);
        next.end = cut_;
        if (!next.text.isEmpty()) {
            segments_.enqueue(std::move(next));
        }
    }
}

void SpeechPlayback::startPause(Segment&& seg)
{
    current_ = std::move(seg);
    pausing_ = true;
    pauseElapsed_.restart();
    tickPause();
}

void SpeechPlayback::tickPause()
{
    if (!pausing_) {
        return;
    }
    const qint64 elapsed = pauseElapsed_.elapsed();
    if (elapsed >= current_.pauseMs) {
        reveal(current_.end);
        pausing_ = false;
        pauseElapsed_.invalidate();
        current_ = {};
        return;
    }
    const qreal revealWindow = qMax(1.0, current_.pauseMs * 0.70);
    const qreal progress = qBound(0.0, elapsed / revealWindow, 1.0);
    if (progress >= 1.0) {
        advanceCaption(current_.captions, current_.end);
        if (current_.captions.isEmpty() || shown_ >= current_.captions.last()) {
            reveal(current_.end);
        }
    } else {
        advanceByProgress(current_.captions, progress);
    }
}

void SpeechPlayback::launchNext()
{
    if (pausing_ || !speaking_ || activeReqId_ != 0 || activeWeightReqId_ != 0 || segments_.isEmpty()
        || segments_.head().kind != Segment::Kind::Spoken
        || submittedFrames_ - output_->playedFrames() > 2 * sampleRate) {
        return;
    }
    current_ = segments_.dequeue();
    const bool local = isPrivateOrLoopbackHost(url_.host());
    const bool waitingForLocalStart = !firstAudio_ && local;
    if (!firstAudio_) {
        firstAudioTimer_.start(waitingForLocalStart ? localFirstAudioMs : firstAudioMs);
    }
    if (framesPerGlyph_ <= 0) {
        static const QRegularExpression cjk(QStringLiteral(R"([\p{Han}\p{Hiragana}\p{Katakana}])"));
        framesPerGlyph_ = sampleRate / (cjk.match(current_.text).hasMatch() ? 4.5 : 11.0);
    }
    selectLanguage();
    currentHasAudio_ = false;
    if (activeBackend_ == SpeechBackendId::GptSovits) {
        launchGptSovitsRequest();
    } else {
        launchQwenRequest();
    }
}

void SpeechPlayback::launchQwenRequest()
{
    auto& rt = ttsRuntime();
    if (rt.shuttingDown.load()) {
        finishReading();
        return;
    }
    const bool local = isLoopback(url_);
    const bool waitingForLocalStart = !firstAudio_ && local;
    const QString traceId = AppDiagnostics::newTraceId();
    const auto voice = language_ == QStringLiteral("ja") ? japaneseVoice_ : chineseVoice_;
    const QByteArray payload = QJsonDocument(QJsonObject{
        {QStringLiteral("model"), QStringLiteral("Qwen3-TTS-12Hz-0.6B-Base")},
        {QStringLiteral("input"), current_.text},
        {QStringLiteral("voice"), voice},
        {QStringLiteral("response_format"), QStringLiteral("pcm")},
    }).toJson(QJsonDocument::Compact);

    const quint64 reqId = rt.nextReqId.fetch_add(1, std::memory_order_relaxed);
    activeReqId_ = reqId;
    const QPointer<SpeechPlayback> guard(this);
    const QUrl targetUrl = url_;

    QMetaObject::invokeMethod(rt.worker, [w = rt.worker, reqId, targetUrl, payload, local, traceId, guard] {
        w->startQwenStream(
            reqId, targetUrl, payload, local, traceId,
            [guard, reqId](const QByteArray& bytes, bool last) {
                QMetaObject::invokeMethod(qApp, [guard, reqId, bytes, last] {
                    if (guard) {
                        guard->onWorkerPcmChunk(reqId, bytes, last);
                    }
                }, Qt::QueuedConnection);
            },
            [guard, reqId](int statusCode, const QString& errText, bool unreachable) {
                QMetaObject::invokeMethod(qApp, [guard, reqId, statusCode, errText, unreachable] {
                    if (guard) {
                        guard->onWorkerRequestFailed(reqId, statusCode, errText, unreachable);
                    }
                }, Qt::QueuedConnection);
            });
    }, Qt::QueuedConnection);

    streamTimer_.start(waitingForLocalStart ? localFirstAudioMs : (local ? localStalledStreamMs : stalledStreamMs));
}

void SpeechPlayback::switchGptSovitsWeight(const QString& endpointPath, const QString& weightsPath, bool isGpt)
{
    auto& rt = ttsRuntime();
    if (rt.shuttingDown.load()) {
        finishReading();
        return;
    }
    QUrl reqUrl = url_;
    reqUrl.setPath(url_.path() + endpointPath);
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("weights_path"), weightsPath);
    reqUrl.setQuery(query);

    const quint64 reqId = rt.nextReqId.fetch_add(1, std::memory_order_relaxed);
    activeWeightReqId_ = reqId;
    const bool noProxy = isPrivateOrLoopbackHost(url_.host());
    const QPointer<SpeechPlayback> guard(this);

    QMetaObject::invokeMethod(rt.worker, [w = rt.worker, reqId, reqUrl, noProxy, weightsPath, isGpt, guard] {
        w->startWeightSwitch(
            reqId, reqUrl, noProxy,
            [guard, reqId, weightsPath, isGpt](bool ok, int status, const QString& errText, bool unreachable) {
                QMetaObject::invokeMethod(qApp, [guard, reqId, ok, status, errText, weightsPath, isGpt, unreachable] {
                    if (guard) {
                        guard->onWorkerWeightFinished(reqId, ok, status, errText, weightsPath, isGpt, unreachable);
                    }
                }, Qt::QueuedConnection);
            });
    }, Qt::QueuedConnection);

    streamTimer_.start(localFirstAudioMs);
}

void SpeechPlayback::onWorkerWeightFinished(quint64 reqId, bool ok, int statusCode, const QString& errorText,
                                            const QString& weightsPath, bool isGpt, bool unreachable)
{
    if (reqId != activeWeightReqId_) {
        return;
    }
    activeWeightReqId_ = 0;
    if (ok) {
        ttsCooldown().clearEndpoint(url_);
        if (isGpt) {
            lastGptWeights_ = weightsPath;
        } else {
            lastSovitsWeights_ = weightsPath;
        }
    } else {
        if (unreachable) {
            ttsCooldown().markUnreachable(url_);
        }
        qWarning().noquote() << QStringLiteral("GPT-SoVITS 切换权重失败（HTTP %1）：%2")
                                    .arg(statusCode).arg(errorText);
    }
    if (!speaking_) {
        return;
    }
    if (!ok) {
        finishReading();
        return;
    }
    launchGptSovitsRequest();
}

void SpeechPlayback::launchGptSovitsRequest()
{
    auto& rt = ttsRuntime();
    if (rt.shuttingDown.load()) {
        finishReading();
        return;
    }
    const QString lang = language_.isEmpty() ? QStringLiteral("zh") : language_;
    GptSovitsRoleConfig cfg = loadGptSovitsRoleConfig(settings_, currentRoleId_, lang);
    if (cfg.refAudioPath.isEmpty() && lang != QStringLiteral("zh")) {
        const auto zhCfg = loadGptSovitsRoleConfig(settings_, currentRoleId_, QStringLiteral("zh"));
        if (!zhCfg.refAudioPath.isEmpty()) {
            cfg = zhCfg;
        }
    }

    if (!cfg.gptWeightsPath.isEmpty() && cfg.gptWeightsPath != lastGptWeights_) {
        switchGptSovitsWeight(QStringLiteral("/set_gpt_weights"), cfg.gptWeightsPath, true);
        return;
    }
    if (!cfg.sovitsWeightsPath.isEmpty() && cfg.sovitsWeightsPath != lastSovitsWeights_) {
        switchGptSovitsWeight(QStringLiteral("/set_sovits_weights"), cfg.sovitsWeightsPath, false);
        return;
    }

    QString refAudio = cfg.refAudioPath;
    QString promptText = cfg.promptText;
    QString promptLang = cfg.promptLang;
    if (refAudio.isEmpty() && currentRoleId_ == packagedRole_) {
        if (packagedRefFiles_.contains(lang)) {
            refAudio = packagedRefFiles_.value(lang);
            promptLang = lang;
            if (promptText.isEmpty()) {
                promptText = packagedVoices_.value(lang).toObject().value(QStringLiteral("ref_text")).toString().trimmed();
            }
        } else if (!packagedRefFiles_.isEmpty()) {
            const auto firstKey = packagedRefFiles_.firstKey();
            refAudio = packagedRefFiles_.value(firstKey);
            promptLang = firstKey;
            if (promptText.isEmpty()) {
                promptText = packagedVoices_.value(firstKey).toObject().value(QStringLiteral("ref_text")).toString().trimmed();
            }
        }
    }
    if (refAudio.isEmpty()) {
        qWarning().noquote() << QStringLiteral("GPT-SoVITS 缺少参考音频路径（请在「回复语音设置…」中填写或先为角色导入语料并识别台词）。");
        finishReading();
        return;
    }

    const QString traceId = AppDiagnostics::newTraceId();
    QUrl ttsUrl = url_;
    ttsUrl.setPath(url_.path() + QStringLiteral("/tts"));
    const QByteArray payload = buildGptSovitsTtsPayload(current_.text, lang, refAudio, promptText, promptLang);
    const bool noProxy = isPrivateOrLoopbackHost(url_.host());
    const quint64 reqId = rt.nextReqId.fetch_add(1, std::memory_order_relaxed);
    activeReqId_ = reqId;
    const QPointer<SpeechPlayback> guard(this);

    QMetaObject::invokeMethod(rt.worker, [w = rt.worker, reqId, ttsUrl, payload, noProxy, traceId, guard] {
        w->startGptSovitsTts(
            reqId, ttsUrl, payload, noProxy, traceId,
            [guard, reqId](const QByteArray& pcmBytes, bool last) {
                QMetaObject::invokeMethod(qApp, [guard, reqId, pcmBytes, last] {
                    if (guard) {
                        guard->onWorkerPcmChunk(reqId, pcmBytes, last);
                    }
                }, Qt::QueuedConnection);
            },
            [guard, reqId](int statusCode, const QString& errText, bool unreachable) {
                QMetaObject::invokeMethod(qApp, [guard, reqId, statusCode, errText, unreachable] {
                    if (guard) {
                        guard->onWorkerRequestFailed(reqId, statusCode, errText, unreachable);
                    }
                }, Qt::QueuedConnection);
            });
    }, Qt::QueuedConnection);

    streamTimer_.start(localFirstAudioMs);
}

void SpeechPlayback::onWorkerPcmChunk(quint64 reqId, const QByteArray& bytes, bool last)
{
    if (!speaking_ || reqId != activeReqId_) {
        return;
    }
    ttsCooldown().clearEndpoint(url_);
    if (!bytes.isEmpty()) {
        streamTimer_.start(isPrivateOrLoopbackHost(url_.host()) ? localStalledStreamMs : stalledStreamMs);
    }
    if (last && (pendingPcm_.size() + bytes.size()) % 2) {
        activeReqId_ = 0;
        finishReading();
        return;
    }
    if (!feedPcmChunks(bytes, last)) {
        activeReqId_ = 0;
        finishReading();
        return;
    }
    if (last) {
        activeReqId_ = 0;
        streamTimer_.stop();
        if (!currentHasAudio_) {
            finishReading();
            return;
        }
        auto& caption = captions_.back();
        caption.complete = true;
        if (!caption.ends.isEmpty()) {
            const qreal observed = qBound(700.0, qreal(caption.frames) / caption.ends.size(), 14000.0);
            framesPerGlyph_ = .35 * framesPerGlyph_ + .65 * observed;
        }
    }
    tick();
}

void SpeechPlayback::onWorkerRequestFailed(quint64 reqId, int statusCode, const QString& errorText, bool unreachable)
{
    if (!speaking_ || reqId != activeReqId_) {
        return;
    }
    activeReqId_ = 0;
    if (unreachable) {
        ttsCooldown().markUnreachable(url_);
    }
    if ((statusCode == 400 || statusCode == 503) && tryRoleCardVoiceFallback()) {
        return;
    }
    qWarning().noquote() << QStringLiteral("语音请求失败：%1 (HTTP %2)").arg(errorText).arg(statusCode);
    finishReading();
}

bool SpeechPlayback::feedPcmChunks(const QByteArray& pcmBytes, bool flushAll)
{
    pendingPcm_.append(pcmBytes);
    if (flushAll && pendingPcm_.size() % 2) {
        pendingPcm_.chop(1);
    }
    while (pendingPcm_.size() >= packetBytes || (flushAll && !pendingPcm_.isEmpty())) {
        const auto count = qMin<qsizetype>(pendingPcm_.size(), packetBytes);
        if (!output_->append(pendingPcm_.left(count))) {
            qWarning().noquote() << QStringLiteral("音频输出设备写入失败，已停止朗读。");
            return false;
        }
        pendingPcm_.remove(0, count);
        if (!currentHasAudio_) {
            captions_.enqueue({submittedFrames_, 0, current_.captions});
            currentHasAudio_ = true;
        }
        submittedFrames_ += count / 2;
        captions_.back().frames = submittedFrames_ - captions_.back().firstFrame;
        if (!outputProgress_.isValid()) {
            outputProgress_.start();
        }
        if (!firstAudio_) {
            firstAudio_ = true;
            firstAudioTimer_.stop();
        }
    }
    return true;
}

bool SpeechPlayback::tryRoleCardVoiceFallback()
{
    if (retriedVoiceFallback_ || activeBackend_ != SpeechBackendId::QwenLocal || !isLoopback(url_)) {
        return false;
    }
    const QString currentVoice = language_ == QStringLiteral("ja") ? japaneseVoice_ : chineseVoice_;
    QString hint;
    if (!packagedRole_.isEmpty() && packagedVoices_.contains(language_)) {
        const QString alias = roleVoiceAlias(packagedRole_, language_);
        if (alias != currentVoice) {
            hint = alias;
        }
    }
    if (hint.isEmpty()) {
        hint = cardVoices_.value(language_).toString().trimmed();
    }
    if (hint.isEmpty() || hint == currentVoice) {
        return false;
    }
    retriedVoiceFallback_ = true;
    streamTimer_.stop();
    firstAudioTimer_.stop();
    if (language_ == QStringLiteral("ja")) {
        japaneseVoice_ = hint;
    } else {
        chineseVoice_ = hint;
    }
    if (!current_.text.isEmpty()) {
        segments_.prepend(std::move(current_));
        current_ = {};
    }
    QTimer::singleShot(0, this, &SpeechPlayback::tick);
    return true;
}

void SpeechPlayback::selectLanguage()
{
    if (language_.isEmpty()) {
        static const QRegularExpression kana(QStringLiteral("[ぁ-ヿ]"));
        language_ = kana.match(current_.text).hasMatch() ? QStringLiteral("ja") : QStringLiteral("zh");
    }
}

void SpeechPlayback::tick()
{
    if (!speaking_) {
        return;
    }
    if (playingRecording_) {
        if (!recording_->active()) {
            advanceCaption(current_.captions, text_.size());
            if (shown_ == text_.size()) {
                finishReading();
            }
        } else {
            advanceByProgress(current_.captions, recording_->progress());
        }
        return;
    }
    if (finished_ && cut_ < text_.size() && segments_.size() < 3) {
        segment(false);
    }
    if (usingSystem_) {
        tickSystemSpeech();
        return;
    }
    const auto played = output_->playedFrames();
    if (played != lastPlayedFrames_) {
        lastPlayedFrames_ = played;
        outputProgress_.restart();
    }
    if (played >= submittedFrames_) {
        outputProgress_.invalidate();
    } else if (outputProgress_.isValid() && outputProgress_.elapsed() >= stalledStreamMs) {
        finishReading();
        return;
    }
    tickStreamCaptions(played);
    if (pausing_) {
        tickPause();
    }
    if (!pausing_ && activeReqId_ == 0 && activeWeightReqId_ == 0 && captions_.isEmpty() && played >= submittedFrames_
        && !segments_.isEmpty() && segments_.head().kind == Segment::Kind::Pause) {
        startPause(segments_.dequeue());
    }
    if (!pausing_) {
        launchNext();
    }
    if (finished_ && activeReqId_ == 0 && activeWeightReqId_ == 0 && !pausing_ && segments_.isEmpty() && captions_.isEmpty() && played >= submittedFrames_) {
        finishReading();
    }
}

void SpeechPlayback::tickSystemSpeech()
{
    if (pausing_) {
        tickPause();
        if (pausing_) {
            return;
        }
    }
    if (systemReading_) {
        if (system_->active()) {
            if (const auto range = system_->spokenRange()) {
                const auto last = qMin(current_.spokenEnds.size(), range->start + range->length);
                if (last > 0) {
                    advanceCaption(current_.captions, current_.spokenEnds.at(last - 1));
                }
            }
            return;
        }
        advanceCaption(current_.captions, current_.end);
        if (!current_.captions.isEmpty() && shown_ < current_.captions.last()) {
            return;
        }
        systemReading_ = false;
        streamTimer_.stop();
    }
    if (segments_.isEmpty()) {
        if (finished_) {
            finishReading();
        }
        return;
    }
    auto next = segments_.dequeue();
    if (next.kind == Segment::Kind::Pause) {
        startPause(std::move(next));
        return;
    }
    current_ = std::move(next);
    selectLanguage();
    if (!system_->speak(current_.text, language_)) {
        finishReading();
        return;
    }
    systemReading_ = true;
    streamTimer_.start(systemSpeechMs);
}

void SpeechPlayback::tickStreamCaptions(qint64 played)
{
    if (captions_.isEmpty()) {
        return;
    }
    const auto& caption = captions_.head();
    const qint64 elapsed = played - caption.firstFrame;
    if (elapsed <= 0 || caption.frames <= 0 || caption.ends.isEmpty()) {
        return;
    }
    const qreal expected = caption.complete ? caption.frames
        : qMax(qreal(caption.frames), framesPerGlyph_ * caption.ends.size());
    const qreal progress = qMin(elapsed / expected, caption.complete ? 1.0 : .999);
    advanceByProgress(caption.ends, progress);
    if (caption.complete && elapsed >= caption.frames && shown_ >= caption.ends.last()) {
        captions_.dequeue();
    }
}

void SpeechPlayback::advanceByProgress(const QList<qsizetype>& ends, qreal progress)
{
    if (!ends.isEmpty() && progress > 0) {
        const auto count = qBound(qsizetype(1), qsizetype(qBound(0.0, progress, 1.0) * ends.size()), ends.size());
        advanceCaption(ends, ends.at(count - 1));
    }
}

void SpeechPlayback::advanceCaption(const QList<qsizetype>& ends, qsizetype target)
{
    const auto next = std::upper_bound(ends.cbegin(), ends.cend(), shown_);
    if (next != ends.cend() && *next <= target) {
        reveal(*next);
    }
}

void SpeechPlayback::reveal(qsizetype end)
{
    if (shown_ != end) {
        shown_ = end;
        emit captionChanged(text_.left(shown_));
    }
}

void SpeechPlayback::finishReading()
{
    speaking_ = false;
    clearAudio();
    reveal(text_.size());
    if (finished_) {
        emit ended();
    }
}

void SpeechPlayback::stopReading()
{
    if (speaking_) {
        finishReading();
    }
}

void SpeechPlayback::clearAudio()
{
    auto& rt = ttsRuntime();
    if (const quint64 reqId = std::exchange(activeReqId_, 0)) {
        if (!rt.shuttingDown.load()) {
            QMetaObject::invokeMethod(rt.worker, [w = rt.worker, reqId] {
                w->cancel(reqId);
            }, Qt::QueuedConnection);
        }
    }
    if (const quint64 wReqId = std::exchange(activeWeightReqId_, 0)) {
        if (!rt.shuttingDown.load()) {
            QMetaObject::invokeMethod(rt.worker, [w = rt.worker, wReqId] {
                w->cancel(wReqId);
            }, Qt::QueuedConnection);
        }
    }
    if (playingRecording_) {
        recording_->reset();
        playingRecording_ = false;
    }
    phraseTimer_.stop();
    firstAudioTimer_.stop();
    streamTimer_.stop();
    playbackTimer_.stop();
    segments_.clear();
    captions_.clear();
    pendingPcm_.clear();
    current_ = {};
    if (systemReading_) {
        system_->reset();
        systemReading_ = false;
    }
    if (submittedFrames_ > 0) {
        output_->reset();
    }
    submittedFrames_ = 0;
    lastPlayedFrames_ = 0;
    outputProgress_.invalidate();
    pausing_ = false;
    pauseElapsed_.invalidate();
}

void SpeechPlayback::reset()
{
    clearAudio();
    text_.clear();
    language_.clear();
    cut_ = shown_ = 0;
    framesPerGlyph_ = 0;
    manages_ = speaking_ = finished_ = firstAudio_ = usingSystem_ = retriedVoiceFallback_ = false;
}
