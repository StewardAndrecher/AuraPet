#include "voice_training.h"
#include "background_task.h"
#include "chat_credentials.h"
#include "chat_session.h"
#include "mac_companion_services.h"
#include "role_card_editor.h"
#include "role_library.h"
#include "role_package.h"
#include "random_speech_dialog.h"
#include "settings_store.h"
#include "voice_service_dialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QEventLoop>
#include <QPointer>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSpinBox>
#include <QSplitter>
#include <QStandardPaths>
#include <QTextCursor>
#include <QTreeWidget>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <tuple>

namespace {
const QString asrEngineKey = QStringLiteral("asr/engine");
const QString asrOnlyMissingKey = QStringLiteral("asr/onlyMissing");
const QString asrUseChatApiKey = QStringLiteral("asr/useChatApi");
const QString asrCustomUrlKey = QStringLiteral("asr/customApiUrl");
const QString asrCloudModelKey = QStringLiteral("asr/cloudModel");
const QString asrKeyPrefix = QStringLiteral("aurapet-asr:");

QString pythonForTraining(const QDir& root)
{
    return findSystemPython3(root.absolutePath()).executable;
}

QString locateVoiceScript(const QDir& dataDir, const QString& scriptName)
{
    return locateBundledVoiceScript(scriptName, dataDir.absolutePath());
}

QString deriveTranscriptionsUrl(const QString& rawBase)
{
    const QString trimmed = rawBase.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    QUrl url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty()
        || (url.scheme() != QStringLiteral("http") && url.scheme() != QStringLiteral("https"))) {
        return {};
    }
    QString path = url.path();
    while (path.endsWith(u'/') && path.size() > 1) {
        path.chop(1);
    }
    if (path.endsWith(QStringLiteral("/audio/transcriptions"))) {
        url.setPath(path);
    } else if (path.endsWith(QStringLiteral("/chat/completions"))) {
        path.chop(QStringLiteral("/chat/completions").size());
        url.setPath(path + QStringLiteral("/audio/transcriptions"));
    } else if (path.isEmpty() || path == QStringLiteral("/")) {
        url.setPath(QStringLiteral("/v1/audio/transcriptions"));
    } else {
        url.setPath(path + QStringLiteral("/audio/transcriptions"));
    }
    url.setQuery({});
    url.setFragment({});
    return url.toString(QUrl::FullyEncoded);
}

AsrConfig loadAsrConfig(const QSettings& settings)
{
    AsrConfig cfg;
    const int rawEngine = qBound(0, settings.value(asrEngineKey, 0).toInt(), 2);
    cfg.engine = static_cast<AsrEngine>(rawEngine);
    cfg.onlyMissing = settings.value(asrOnlyMissingKey, true).toBool();
    cfg.useChatApi = settings.value(asrUseChatApiKey, true).toBool();
    cfg.customApiUrl = settings.value(asrCustomUrlKey).toString().trimmed();
    cfg.cloudModel = settings.value(asrCloudModelKey, QStringLiteral("whisper-1")).toString().trimmed();
    if (cfg.cloudModel.isEmpty()) {
        cfg.cloudModel = QStringLiteral("whisper-1");
    }
    return cfg;
}

void saveAsrConfig(QSettings& settings, const AsrConfig& cfg)
{
    settings.setValue(asrEngineKey, static_cast<int>(cfg.engine));
    settings.setValue(asrOnlyMissingKey, cfg.onlyMissing);
    settings.setValue(asrUseChatApiKey, cfg.useChatApi);
    settings.setValue(asrCustomUrlKey, cfg.customApiUrl.trimmed());
    settings.setValue(asrCloudModelKey, cfg.cloudModel.trimmed());
    settings.sync();
}

bool resolveCloudAsrCredentials(const QSettings& settings, const AsrConfig& cfg,
                                QString& outUrl, QString& outKey, QString& error)
{
    outUrl.clear();
    outKey.clear();
    if (cfg.useChatApi) {
        const QString chatBase = settings.value(ChatSettings::baseUrlSetting).toString().trimmed();
        const QUrl endpoint = chatEndpoint(chatBase);
        if (!endpoint.isValid() || endpoint.isEmpty()) {
            error = QStringLiteral("尚未配置有效的对话 API 地址。请先在聊天设置中绑定 API，或在「云端设置…」中填写独立的转写地址。");
            return false;
        }
        outUrl = deriveTranscriptionsUrl(endpoint.toString(QUrl::FullyEncoded));
        const bool usesKey = settings.value(ChatSettings::usesKeySetting, false).toBool();
        if (usesKey) {
            const bool localKey = settings.value(ChatSettings::localKeySetting, false).toBool();
            QString keyErr;
            if (!readChatKey(endpoint.toString(QUrl::FullyEncoded), localKey, outKey, keyErr)) {
                error = QStringLiteral("读取对话 API 密钥失败：%1").arg(keyErr);
                return false;
            }
        }
        return !outUrl.isEmpty();
    }

    outUrl = deriveTranscriptionsUrl(cfg.customApiUrl);
    if (outUrl.isEmpty()) {
        error = QStringLiteral("请在「云端设置…」中填写有效的转写 API 地址（支持 /v1 或完整 /v1/audio/transcriptions）。");
        return false;
    }
    QString keyErr;
    readChatKey(asrKeyPrefix + outUrl, false, outKey, keyErr);
    return true;
}

bool configureCloudAsrDialog(QWidget& parent, QSettings& settings, AsrConfig& cfg)
{
    QDialog dialog(&parent);
    dialog.setWindowTitle(QStringLiteral("云端转写 API 设置"));
    dialog.resize(470, 260);
    auto* layout = new QFormLayout(&dialog);

    auto* reuseChat = new QCheckBox(QStringLiteral("直接复用对话绑定的 API 地址与密钥"), &dialog);
    reuseChat->setChecked(cfg.useChatApi);
    layout->addRow(reuseChat);

    const QString boundChatBase = settings.value(ChatSettings::baseUrlSetting).toString().trimmed();
    const QString derivedChatUrl = deriveTranscriptionsUrl(chatEndpoint(boundChatBase).toString(QUrl::FullyEncoded));
    auto* chatHint = new QLabel(derivedChatUrl.isEmpty()
        ? QStringLiteral("当前未检测到已绑定的对话 API；如需独立配置，请取消上方勾选。")
        : QStringLiteral("将自动调用：%1").arg(derivedChatUrl), &dialog);
    chatHint->setWordWrap(true);
    chatHint->setStyleSheet(QStringLiteral("color: palette(placeholder-text); font-size: 12px;"));
    layout->addRow(chatHint);

    auto* customUrl = new QLineEdit(cfg.customApiUrl, &dialog);
    customUrl->setPlaceholderText(QStringLiteral("例如：api.openai.com/v1 或兼容中转站地址"));
    layout->addRow(QStringLiteral("独立转写地址"), customUrl);

    QString existingCustomKey;
    if (!cfg.customApiUrl.isEmpty()) {
        QString ignoredErr;
        readChatKey(asrKeyPrefix + deriveTranscriptionsUrl(cfg.customApiUrl), false, existingCustomKey, ignoredErr);
    }
    auto* customKey = new QLineEdit(&dialog);
    customKey->setEchoMode(QLineEdit::Password);
    customKey->setPlaceholderText(existingCustomKey.isEmpty()
#ifdef Q_OS_MACOS
        ? QStringLiteral("填写转写服务 API Key（安全存入系统钥匙串）")
#else
        ? QStringLiteral("填写转写服务 API Key（安全存入本机账户私有存储）")
#endif
        : QStringLiteral("已保存密钥（留空保持不变）"));
    layout->addRow(QStringLiteral("独立 API Key"), customKey);

    auto* modelPicker = new QComboBox(&dialog);
    modelPicker->setEditable(true);
    modelPicker->addItems({
        QStringLiteral("whisper-1"),
        QStringLiteral("FunAudioLLM/SenseVoiceSmall"),
        QStringLiteral("whisper-large-v3-turbo"),
        QStringLiteral("gpt-4o-mini-transcribe"),
    });
    modelPicker->setCurrentText(cfg.cloudModel.isEmpty() ? QStringLiteral("whisper-1") : cfg.cloudModel);
    layout->addRow(QStringLiteral("转写模型名"), modelPicker);

    auto* note = new QLabel(QStringLiteral(
        "提示：OpenAI、硅基流动、Groq、OneAPI 等服务支持复用对话 API；"
        "若对话绑定的是仅支持纯文本的接口（如 DeepSeek），请取消复用并单独填写支持 /audio/transcriptions 的地址。"), &dialog);
    note->setWordWrap(true);
    note->setStyleSheet(QStringLiteral("color: palette(placeholder-text); font-size: 12px;"));
    layout->addRow(note);

    const auto syncFields = [&] {
        const bool custom = !reuseChat->isChecked();
        customUrl->setEnabled(custom);
        customKey->setEnabled(custom);
        chatHint->setVisible(!custom);
    };
    QObject::connect(reuseChat, &QCheckBox::toggled, &dialog, syncFields);
    syncFields();

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    layout->addRow(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const bool useChat = reuseChat->isChecked();
        const QString model = modelPicker->currentText().trimmed();
        if (model.isEmpty()) {
            QMessageBox::information(&dialog, QStringLiteral("云端转写设置"), QStringLiteral("请填写转写模型名。"));
            return;
        }
        if (!useChat) {
            const QString normalized = deriveTranscriptionsUrl(customUrl->text());
            if (normalized.isEmpty()) {
                QMessageBox::information(&dialog, QStringLiteral("云端转写设置"),
                    QStringLiteral("请填写有效的 http(s) 转写 API 地址。"));
                return;
            }
            const QString typedKey = customKey->text().trimmed();
            if (!typedKey.isEmpty()) {
                QString keyErr;
                if (!saveChatKey(asrKeyPrefix + normalized, typedKey, keyErr)) {
                    QMessageBox::warning(&dialog, QStringLiteral("无法保存密钥"), keyErr);
                    return;
                }
            }
        }
        cfg.useChatApi = useChat;
        cfg.customApiUrl = customUrl->text().trimmed();
        cfg.cloudModel = model;
        saveAsrConfig(settings, cfg);
        dialog.accept();
    });

    return dialog.exec() == QDialog::Accepted;
}

QByteArray readDatasetFile(const QString& root, const QString& relative, qint64 limit)
{
    const auto resolved = QFileInfo(QDir(root).filePath(relative)).canonicalFilePath();
    if (!resolved.startsWith(root + u'/')) {
        return {};
    }
    QFile file(resolved);
    if (!file.open(QIODevice::ReadOnly) || file.size() > limit) {
        return {};
    }
    return file.read(limit + 1);
}

bool importTranscriptDataset(RoleShare& share, const QString& chosen, QString& error)
{
    const auto root = QFileInfo(chosen).canonicalFilePath();
    if (root.isEmpty()) {
        return false;
    }
    bool found = false;
    for (const auto& tag : {QStringLiteral("zh"), QStringLiteral("ja"), QStringLiteral("en")}) {
        QList<QJsonObject> rows;
        for (const auto& name : {QStringLiteral("train_raw.jsonl"), QStringLiteral("validation_raw.jsonl")}) {
            const auto filename = tag + u'/' + name;
            const auto bytes = readDatasetFile(root, filename, 1024 * 1024);
            for (const auto& line : bytes.split('\n')) {
                if (line.trimmed().isEmpty()) {
                    continue;
                }
                const auto parsed = QJsonDocument::fromJson(line);
                if (!parsed.isObject()) {
                    error = QStringLiteral("语料 JSONL 存在格式错误。");
                    return false;
                }
                rows.append(parsed.object());
            }
        }
        if (rows.isEmpty()) {
            continue;
        }
        if (rows.size() > 198) {
            error = QStringLiteral("此语种的语音条数超过上限。");
            return false;
        }
        found = true;
        const auto prefix = QStringLiteral("voice/corpus/%1/").arg(tag);
        auto it = share.files.lowerBound(prefix);
        while (it != share.files.end() && it.key().startsWith(prefix)) {
            share.corpusNames.remove(it.key());
            share.corpusTexts.remove(it.key());
            it = share.files.erase(it);
        }
        int index = 0;
        qint64 total = 0;
        QMap<QString, QString> transcripts;
        for (const auto& row : rows) {
            const auto source = row.value(QStringLiteral("audio")).toString();
            const auto text = row.value(QStringLiteral("text")).toString().trimmed();
            const auto asset = readDatasetFile(root, source, 16 * 1024 * 1024);
            total += asset.size();
            if (asset.isEmpty() || text.isEmpty() || transcripts.contains(source) || total > 128 * 1024 * 1024) {
                error = QStringLiteral("语料含缺失音频、重复文件、缺失台词或超出容量上限。");
                return false;
            }
            const auto key = prefix + QStringLiteral("%1.wav").arg(QString::number(++index).rightJustified(3, u'0'));
            share.files.insert(key, asset);
            const auto name = row.value(QStringLiteral("name")).toString(QFileInfo(source).fileName());
            share.corpusNames.insert(key, name.endsWith(QStringLiteral(".wav"), Qt::CaseInsensitive) ? name : key.section(u'/', -1));
            share.corpusTexts.insert(key, text);
            transcripts.insert(source, text);
        }
        const auto reference = rows.first().value(QStringLiteral("ref_audio")).toString();
        if (!share.voices.contains(tag) && transcripts.contains(reference) && transcripts.value(reference).size() <= 800) {
            const auto refPath = QStringLiteral("voice/ref-%1.wav").arg(tag);
            share.files.insert(refPath, readDatasetFile(root, reference, 16 * 1024 * 1024));
            share.voices.insert(tag, QJsonObject{
                {QStringLiteral("ref_audio"), refPath}, {QStringLiteral("ref_text"), transcripts.value(reference)},
            });
        }
    }
    if (!found) {
        error = QStringLiteral("所选目录需要包含 zh、ja 或 en 子目录，以及 train_raw.jsonl 或 validation_raw.jsonl。");
    }
    return found && validateRoleShare(share, error);
}
}

VoiceTraining::VoiceTraining(const QString& dataPath) : dataPath_(dataPath)
{
    process_.setProcessChannelMode(QProcess::MergedChannels);
    connect(&process_, &QProcess::readyReadStandardOutput, this, &VoiceTraining::readOutput);
    connect(&process_, &QProcess::stateChanged, this, [this] { emit changed(); });
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            output_ += QStringLiteral("\n无法启动训练脚本。%1").arg(process_.errorString());
            emit changed();
        }
    });
    connect(&process_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus state) {
        readOutput();
        const bool ok = !stopping_ && code == 0 && state == QProcess::NormalExit;
        output_ += stopping_ ? QStringLiteral("\n训练已取消。")
            : ok ? QStringLiteral("\n训练任务已完成，结果已保存。")
                 : QStringLiteral("\n训练未完成，请查看上方日志。");
        emit changed();
        emit trainingFinished(ok, roleId_, activeBackend_, folder_);
    });

    asrProcess_.setProcessChannelMode(QProcess::MergedChannels);
    connect(&asrProcess_, &QProcess::readyReadStandardOutput, this, &VoiceTraining::readAsrOutput);
    connect(&asrProcess_, &QProcess::stateChanged, this, [this] { emit changed(); });
    connect(&asrProcess_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            asrOutput_ += QStringLiteral("\n无法启动语音识别脚本。%1").arg(asrProcess_.errorString());
            emit changed();
        }
    });
    connect(&asrProcess_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus state) {
        readAsrOutput();
        const bool wasInstall = asrInstallMode_;
        const AsrEngine finishedEngine = asrInstallEngine_;
        asrInstallMode_ = false;
        if (wasInstall) {
            const bool ok = !asrStopping_ && code == 0 && state == QProcess::NormalExit;
            asrOutput_ += asrStopping_ ? QStringLiteral("\n已取消离线识别引擎安装。")
                : ok ? QStringLiteral("\n离线识别引擎安装完成，现在可直接点击「自动识别台词」。")
                     : QStringLiteral("\n离线识别引擎安装未完成，请查看上方日志。");
            emit changed();
            emit asrInstallFinished(ok, finishedEngine);
            return;
        }
        const bool ok = !asrStopping_ && code == 0 && state == QProcess::NormalExit
            && QFileInfo::exists(asrResultPath_);
        asrOutput_ += asrStopping_ ? QStringLiteral("\n已取消自动识别。")
            : ok ? QStringLiteral("\n识别完成，正在写回台词…")
                 : QStringLiteral("\n自动识别未完成，请查看上方日志。");
        emit changed();
        emit transcriptionFinished(ok, asrRoleId_, asrResultPath_);
    });
}

VoiceTraining::~VoiceTraining()
{
    cancel();
    cancelTranscription();
    if (process_.state() != QProcess::NotRunning && !process_.waitForFinished(2000)) {
        process_.kill();
        process_.waitForFinished(1000);
    }
    if (asrProcess_.state() != QProcess::NotRunning && !asrProcess_.waitForFinished(2000)) {
        asrProcess_.kill();
        asrProcess_.waitForFinished(1000);
    }
}

bool VoiceTraining::running() const
{
    return process_.state() != QProcess::NotRunning;
}

bool VoiceTraining::transcribing() const
{
    return asrProcess_.state() != QProcess::NotRunning && !asrInstallMode_;
}

bool VoiceTraining::installingAsr() const
{
    return asrProcess_.state() != QProcess::NotRunning && asrInstallMode_;
}

bool VoiceTraining::isLocalAsrEngineInstalled(AsrEngine engine, const QString& whisperModel) const
{
    if (engine == AsrEngine::CloudApi) {
        return true;
    }
    if (dataPath_.isEmpty()) {
        return false;
    }
    const QDir cacheDir(QDir(dataPath_).filePath(QStringLiteral("voice-asr/runtime")));
    auto venvPyExists = [&](const QString& venvName) {
#ifdef Q_OS_WIN
        return QFileInfo(cacheDir.filePath(venvName + QStringLiteral("/Scripts/python.exe"))).isFile();
#else
        return QFileInfo(cacheDir.filePath(venvName + QStringLiteral("/bin/python"))).isFile();
#endif
    };
    if (engine == AsrEngine::SenseVoiceOnnx) {
        if (!venvPyExists(QStringLiteral("sensevoice-venv"))
            || !QFileInfo(cacheDir.filePath(QStringLiteral("sensevoice-venv.deps.txt"))).isFile()) {
            return false;
        }
        const QDir modelDir(cacheDir.filePath(QStringLiteral("models/sensevoice-int8-2024-07-17")));
        const QFileInfo onnx(modelDir.filePath(QStringLiteral("model.int8.onnx")));
        const QFileInfo tokens(modelDir.filePath(QStringLiteral("tokens.txt")));
        return onnx.isFile() && onnx.size() > 50LL * 1024 * 1024 && tokens.isFile() && tokens.size() > 1000;
    }

    if (!venvPyExists(QStringLiteral("whisper-venv"))
        || !QFileInfo(cacheDir.filePath(QStringLiteral("whisper-venv.deps.txt"))).isFile()) {
        return false;
    }
    const QDir fwRoot(cacheDir.filePath(QStringLiteral("models/faster-whisper")));
    if (!fwRoot.exists()) {
        return false;
    }
    QString safeModel = whisperModel.trimmed();
    if (safeModel.isEmpty()) {
        safeModel = QStringLiteral("large-v3-turbo");
    }
    safeModel.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]+")), QStringLiteral("_"));
    const QFileInfo directBin(fwRoot.filePath(safeModel + QStringLiteral("/model.bin")));
    if (directBin.isFile() && directBin.size() > 50LL * 1024 * 1024) {
        return true;
    }
    QDirIterator it(fwRoot.absolutePath(), {QStringLiteral("model.bin")}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo binInfo(it.next());
        if (binInfo.size() > 50LL * 1024 * 1024
            && QFileInfo(binInfo.dir().filePath(QStringLiteral("config.json"))).isFile()) {
            return true;
        }
    }
    return false;
}

QString VoiceTraining::folderFor(const QString& roleId) const
{
    static const QRegularExpression safe(QStringLiteral("\\A[a-z0-9-]{1,40}\\z"));
    if (dataPath_.isEmpty() || !safe.match(roleId).hasMatch()) {
        return {};
    }
    if (roleId == roleId_ && QFileInfo(folder_).isDir()) {
        return folder_;
    }
    const auto root = QDir(dataPath_).filePath(QStringLiteral("voice-training/jobs/") + roleId);
    const auto jobs = QDir(root).entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name | QDir::Reversed);
    return jobs.isEmpty() ? QString{} : QDir(root).filePath(jobs.first());
}

QString VoiceTraining::logFor(const QString& roleId) const
{
    if (installingAsr()) {
        return asrOutput_;
    }
    if (roleId == asrRoleId_ && (transcribing() || !asrOutput_.isEmpty()) && (!running() || roleId != roleId_)) {
        if (roleId == roleId_ && !output_.isEmpty()) {
            return asrOutput_ + QStringLiteral("\n\n") + output_;
        }
        return asrOutput_;
    }
    if (roleId == roleId_) {
        return output_;
    }
    const auto path = folderFor(roleId);
    if (path.isEmpty()) {
        return running() ? QStringLiteral("另一个角色正在训练。") : QString{};
    }
    QFile file(QDir(path).filePath(QStringLiteral("training.log")));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    file.seek(qMax<qint64>(0, file.size() - 48000));
    return QString::fromUtf8(file.readAll());
}

void VoiceTraining::readOutput()
{
    const auto raw = process_.readAllStandardOutput();
    if (!raw.isEmpty()) {
        output_ = (output_ + QString::fromUtf8(raw)).right(48000);
        QFile log(QDir(folder_).filePath(QStringLiteral("training.log")));
        if (log.open(QIODevice::WriteOnly | QIODevice::Append)) {
            log.write(raw);
        }
        emit changed();
    }
}

void VoiceTraining::readAsrOutput()
{
    const auto raw = asrProcess_.readAllStandardOutput();
    if (!raw.isEmpty()) {
        asrOutput_ = (asrOutput_ + QString::fromUtf8(raw)).right(48000);
        emit changed();
    }
}

bool VoiceTraining::start(const QString& roleId, QString& error)
{
    return start(roleId, TrainingBackendId::QwenMlxLora, {}, error);
}

bool VoiceTraining::start(const QString& roleId, TrainingBackendId backend,
                          const GptSovitsTrainingConfig& gsvConfig, QString& error)
{
    if (running() || transcribing() || installingAsr() || dataPath_.isEmpty()) {
        error = QStringLiteral("已有训练、识别或环境安装任务在运行，或本机数据目录不可用。");
        return false;
    }
    const QDir data(dataPath_);
    const auto python = pythonForTraining(data);
    const QString scriptName = (backend == TrainingBackendId::GptSovitsV2Pro)
        ? QStringLiteral("train_gptsovits.py")
        : QStringLiteral("train_role.py");
    const auto script = locateVoiceScript(data, scriptName);
    if (python.isEmpty()) {
        error = QStringLiteral("未检测到可用的 Python 3（需要 3.10 及以上版本）。安装完成后无需重启 AuraPet，直接重试即可。");
        return false;
    }
    if (script.isEmpty()) {
        error = QStringLiteral("未找到训练脚本 voice/%1，请确认安装包完整。").arg(scriptName);
        return false;
    }
    const auto key = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"))
        + u'-' + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    roleId_ = roleId;
    activeBackend_ = backend;
    static const QRegularExpression safeRole(QStringLiteral("\\A[a-z0-9-]{1,40}\\z"));
    if (!safeRole.match(roleId).hasMatch()) {
        error = QStringLiteral("无法识别角色编号。");
        return false;
    }
    folder_ = data.filePath(QStringLiteral("voice-training/jobs/") + roleId + u'/' + key);
    output_ = (backend == TrainingBackendId::GptSovitsV2Pro)
        ? QStringLiteral("正在准备 GPT-SoVITS (%1) 语料与训练任务…\n").arg(gsvConfig.variant)
        : QStringLiteral("正在检查语料和千问 MLX 训练环境…\n");
    stopping_ = false;

    QStringList args = {
        QStringLiteral("-u"), script,
        QStringLiteral("--database"), data.filePath(QStringLiteral("roles.sqlite3")),
        QStringLiteral("--role"), roleId,
        QStringLiteral("--job"), folder_,
    };
    if (backend == TrainingBackendId::GptSovitsV2Pro) {
        args << QStringLiteral("--variant") << (gsvConfig.variant.isEmpty() ? QStringLiteral("v2ProPlus") : gsvConfig.variant)
             << QStringLiteral("--device") << (gsvConfig.device.isEmpty() ? QStringLiteral("auto") : gsvConfig.device)
             << QStringLiteral("--gpt-epochs") << QString::number(qBound(1, gsvConfig.gptEpochs, 50))
             << QStringLiteral("--sovits-epochs") << QString::number(qBound(1, gsvConfig.sovitsEpochs, 25));
        if (!gsvConfig.rootDir.trimmed().isEmpty()) {
            args << QStringLiteral("--gsv-root") << gsvConfig.rootDir.trimmed();
        }
    } else {
        args << QStringLiteral("--cache") << data.filePath(QStringLiteral("voice-training/runtime"));
    }
    process_.setProcessEnvironment(buildRefreshedPythonEnvironment(python));
    process_.start(python, args);
    return true;
}

void VoiceTraining::cancel()
{
    if (running()) {
        stopping_ = true;
        process_.terminate();
    }
}

bool VoiceTraining::startTranscription(const QString& roleId, const AsrConfig& config,
                                       const QString& resolvedApiUrl, const QString& apiKey, QString& error)
{
    if (running() || transcribing() || installingAsr() || dataPath_.isEmpty()) {
        error = QStringLiteral("已有识别、训练或环境安装任务在运行，或本机数据目录不可用。");
        return false;
    }
    static const QRegularExpression safeRole(QStringLiteral("\\A[A-Za-z0-9_-]{1,64}\\z"));
    if (!safeRole.match(roleId).hasMatch()) {
        error = QStringLiteral("无法识别角色编号。");
        return false;
    }
    const QDir data(dataPath_);
    const auto python = pythonForTraining(data);
    const auto script = locateVoiceScript(data, QStringLiteral("transcribe_role.py"));
    if (python.isEmpty()) {
        error = QStringLiteral("未检测到可用的 Python 3（需要 3.10 及以上版本）。安装完成后无需重启 AuraPet，直接重试即可。");
        return false;
    }
    if (script.isEmpty()) {
        error = QStringLiteral("未找到语音识别脚本 voice/transcribe_role.py，请确认安装包完整。");
        return false;
    }
    const QDir jobDir(data.filePath(QStringLiteral("voice-asr/jobs/") + roleId));
    if (!QDir().mkpath(jobDir.absolutePath())) {
        error = QStringLiteral("无法创建自动识别临时目录。");
        return false;
    }
    const auto stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"))
        + u'-' + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    asrRoleId_ = roleId;
    asrResultPath_ = jobDir.filePath(stamp + QStringLiteral(".json"));
    asrOutput_ = QStringLiteral("正在启动多语种语音自动识别…\n");
    asrStopping_ = false;
    asrInstallMode_ = false;

    QString engineArg = QStringLiteral("sensevoice");
    if (config.engine == AsrEngine::FasterWhisperTurbo) {
        engineArg = QStringLiteral("whisper");
    } else if (config.engine == AsrEngine::CloudApi) {
        engineArg = QStringLiteral("cloud");
    }

    QStringList args = {
        QStringLiteral("-u"), script,
        QStringLiteral("--database"), data.filePath(QStringLiteral("roles.sqlite3")),
        QStringLiteral("--role"), roleId,
        QStringLiteral("--engine"), engineArg,
        QStringLiteral("--cache"), data.filePath(QStringLiteral("voice-asr/runtime")),
        QStringLiteral("--output"), asrResultPath_,
    };
    if (config.onlyMissing) {
        args.append(QStringLiteral("--only-missing"));
    }
    if (config.engine == AsrEngine::FasterWhisperTurbo) {
        args.append(QStringLiteral("--whisper-model"));
        args.append(config.whisperModel.isEmpty() ? QStringLiteral("large-v3-turbo") : config.whisperModel);
    } else if (config.engine == AsrEngine::CloudApi) {
        args.append(QStringLiteral("--api-url"));
        args.append(resolvedApiUrl);
        args.append(QStringLiteral("--api-model"));
        args.append(config.cloudModel.isEmpty() ? QStringLiteral("whisper-1") : config.cloudModel);
    }

    QProcessEnvironment env = buildRefreshedPythonEnvironment(python);
    if (config.engine == AsrEngine::CloudApi && !apiKey.isEmpty()) {
        env.insert(QStringLiteral("AURAPET_ASR_API_KEY"), apiKey);
    } else {
        env.remove(QStringLiteral("AURAPET_ASR_API_KEY"));
    }
    asrProcess_.setProcessEnvironment(env);
    asrProcess_.start(python, args);
    emit changed();
    return true;
}

void VoiceTraining::cancelTranscription()
{
    if (transcribing() || installingAsr()) {
        asrStopping_ = true;
        asrProcess_.terminate();
    }
}

bool VoiceTraining::startAsrInstall(const QString& roleId, const AsrConfig& config, QString& error)
{
    if (config.engine == AsrEngine::CloudApi) {
        error = QStringLiteral("云端转写 API 无需本地安装。");
        return false;
    }
    if (running() || transcribing() || installingAsr() || dataPath_.isEmpty()) {
        error = QStringLiteral("已有训练、识别或安装任务在运行，或本机数据目录不可用。");
        return false;
    }
    const QDir data(dataPath_);
    const auto python = pythonForTraining(data);
    const auto script = locateVoiceScript(data, QStringLiteral("transcribe_role.py"));
    if (python.isEmpty()) {
        error = QStringLiteral("未检测到可用的 Python 3（需要 3.10 及以上版本）。安装完成后无需重启 AuraPet，直接重试即可。");
        return false;
    }
    if (script.isEmpty()) {
        error = QStringLiteral("未找到语音识别脚本 voice/transcribe_role.py，请确认安装包完整。");
        return false;
    }
    const QString engineArg = (config.engine == AsrEngine::FasterWhisperTurbo)
        ? QStringLiteral("whisper")
        : QStringLiteral("sensevoice");
    const QString engineLabel = (config.engine == AsrEngine::FasterWhisperTurbo)
        ? QStringLiteral("Whisper large-v3-turbo（约 1.5GB）")
        : QStringLiteral("SenseVoiceSmall（约 230MB）");

    asrRoleId_ = roleId;
    asrResultPath_.clear();
    asrInstallMode_ = true;
    asrInstallEngine_ = config.engine;
    asrStopping_ = false;
    asrOutput_ = QStringLiteral("正在一键下载安装离线台词识别引擎：%1…\n").arg(engineLabel);

    QStringList args = {
        QStringLiteral("-u"), script,
        QStringLiteral("--install-only"),
        QStringLiteral("--engine"), engineArg,
        QStringLiteral("--cache"), data.filePath(QStringLiteral("voice-asr/runtime")),
    };
    if (config.engine == AsrEngine::FasterWhisperTurbo) {
        args << QStringLiteral("--whisper-model")
             << (config.whisperModel.isEmpty() ? QStringLiteral("large-v3-turbo") : config.whisperModel);
    }

    asrProcess_.setProcessEnvironment(buildRefreshedPythonEnvironment(python));
    asrProcess_.start(python, args);
    emit changed();
    return true;
}

void VoiceTraining::cancelAsrInstall()
{
    if (installingAsr()) {
        asrStopping_ = true;
        asrProcess_.terminate();
    }
}

void showRoleCard(QWidget& parent, RoleLibrary& library, const QString& activeRoleId, VoiceTraining& training,
                  std::function<void()> onRoleChanged)
{
    Q_UNUSED(parent);
    static QPointer<QDialog> activeRoleCard;
    if (activeRoleCard) {
        presentDialogWindow(*activeRoleCard);
        return;
    }
    SettingsStore storedSettings;
    auto& settings = storedSettings.native();
    AsrConfig asrConfig = loadAsrConfig(settings);

    QDialog dialog(nullptr);
    dialog.setWindowModality(Qt::NonModal);
    activeRoleCard = &dialog;
    dialog.setWindowTitle(QStringLiteral("角色卡"));
    dialog.resize(910, 810);
    auto* layout = new QVBoxLayout(&dialog);
    auto* roleRow = new QHBoxLayout;
    auto* rolePicker = new QComboBox(&dialog);
    rolePicker->setObjectName(QStringLiteral("roleCardPicker"));
    QString error;
    const auto entries = library.entries(error);
    if (!error.isEmpty()) {
        QMessageBox::warning(&parent, QStringLiteral("无法读取角色库"), error);
        return;
    }
    for (const auto& entry : entries) {
        rolePicker->addItem(entry.id == activeRoleId ? entry.name + QStringLiteral("（当前桌宠）") : entry.name, entry.id);
    }
    rolePicker->setCurrentIndex(qMax(0, rolePicker->findData(activeRoleId)));
    auto* edit = new QPushButton(QStringLiteral("编辑角色卡…"), &dialog);
    edit->setObjectName(QStringLiteral("editRoleCard"));
    auto* randomSpeech = new QPushButton(QStringLiteral("随机发言…"), &dialog);
    randomSpeech->setObjectName(QStringLiteral("editRandomSpeech"));
    roleRow->addWidget(new QLabel(QStringLiteral("查看角色"), &dialog));
    roleRow->addWidget(rolePicker, 1);
    roleRow->addWidget(edit);
    roleRow->addWidget(randomSpeech);
    layout->addLayout(roleRow);
    auto* split = new QSplitter(Qt::Vertical, &dialog);
    split->setChildrenCollapsible(false);
    auto* card = new QPlainTextEdit(split);
    card->setReadOnly(true);
    card->setMinimumHeight(140);
    card->setObjectName(QStringLiteral("roleCardDetails"));
    card->setAccessibleName(QStringLiteral("完整角色资料"));
    split->addWidget(card);
    auto* corpus = new QWidget(split);
    auto* corpusLayout = new QVBoxLayout(corpus);
    corpusLayout->setContentsMargins(0, 4, 0, 0);
    auto* summary = new QLabel(corpus);
    summary->setWordWrap(true);
    corpusLayout->addWidget(summary);
    auto* recordings = new QTreeWidget(corpus);
    recordings->setObjectName(QStringLiteral("roleCorpusList"));
    recordings->setMinimumHeight(170);
    recordings->setAlternatingRowColors(true);
    recordings->setHeaderLabels({QStringLiteral("语言 / 序号"), QStringLiteral("录音原文件名"), QStringLiteral("对应台词")});
    recordings->header()->resizeSection(0, 130);
    recordings->header()->resizeSection(1, 245);
    corpusLayout->addWidget(recordings, 1);

    // Multi-engine auto-transcription toolbar (SenseVoiceSmall ONNX / faster-whisper large-v3-turbo / Cloud API)
    auto* asrBar = new QHBoxLayout;
    asrBar->setSpacing(8);
    asrBar->addWidget(new QLabel(QStringLiteral("台词识别引擎"), corpus));
    auto* enginePicker = new QComboBox(corpus);
    enginePicker->setObjectName(QStringLiteral("asrEnginePicker"));
    enginePicker->addItem(QStringLiteral("SenseVoiceSmall 本地离线（~230MB，中/日/英通用）"), static_cast<int>(AsrEngine::SenseVoiceOnnx));
    enginePicker->addItem(QStringLiteral("Whisper large-v3-turbo 本地离线（~1.5GB，高精度）"), static_cast<int>(AsrEngine::FasterWhisperTurbo));
    enginePicker->addItem(QStringLiteral("云端转写 API（默认复用对话 API，0MB 占用）"), static_cast<int>(AsrEngine::CloudApi));
    enginePicker->setCurrentIndex(qMax(0, enginePicker->findData(static_cast<int>(asrConfig.engine))));
    asrBar->addWidget(enginePicker, 1);

    auto* asrInstallBtn = new QPushButton(corpus);
    asrInstallBtn->setObjectName(QStringLiteral("installAsrEngine"));
    asrBar->addWidget(asrInstallBtn);

    auto* onlyMissingCheck = new QCheckBox(QStringLiteral("仅识别待填写"), corpus);
    onlyMissingCheck->setChecked(asrConfig.onlyMissing);
    onlyMissingCheck->setToolTip(QStringLiteral("取消勾选将重新识别并覆盖已有台词"));
    asrBar->addWidget(onlyMissingCheck);

    auto* cloudConfigBtn = new QPushButton(QStringLiteral("云端设置…"), corpus);
    cloudConfigBtn->setToolTip(QStringLiteral("选择复用当前对话 API，或填写独立转写 API 与模型名"));
    asrBar->addWidget(cloudConfigBtn);

    auto* autoTranscribeBtn = new QPushButton(QStringLiteral("自动识别台词"), corpus);
    autoTranscribeBtn->setObjectName(QStringLiteral("autoTranscribeVoice"));
    asrBar->addWidget(autoTranscribeBtn);
    corpusLayout->addLayout(asrBar);

    auto* hint = new QLabel(QStringLiteral(
        "导入目录会自动匹配同名 .txt/.lab 台词；缺少台词时可直接选上方引擎一键自动识别（支持中/日/英），双击任意行仍可手动微调。"), corpus);
    hint->setWordWrap(true);
    corpusLayout->addWidget(hint);
    split->addWidget(corpus);
    split->setSizes({260, 420});
    layout->addWidget(split, 1);

    auto* log = new QPlainTextEdit(&dialog);
    log->setReadOnly(true);
    log->setMaximumHeight(135);
    log->hide();
    layout->addWidget(log);

    TrainingBackendId trainingBackend = loadTrainingBackend(settings);
    GptSovitsTrainingConfig gsvTrainCfg = loadGptSovitsTrainingConfig(settings);
    auto* trainBar = new QHBoxLayout;
    trainBar->setSpacing(8);
    trainBar->addWidget(new QLabel(QStringLiteral("音色训练引擎"), &dialog));
    auto* trainEnginePicker = new QComboBox(&dialog);
    trainEnginePicker->setObjectName(QStringLiteral("trainEnginePicker"));
    const auto& trainBackends = availableTrainingBackends();
    int trainIdx = 0;
    for (int i = 0; i < trainBackends.size(); ++i) {
        trainEnginePicker->addItem(trainBackends[i].displayName, static_cast<int>(trainBackends[i].id));
        if (trainBackends[i].id == trainingBackend) {
            trainIdx = i;
        }
    }
    trainEnginePicker->setCurrentIndex(trainIdx);
    trainBar->addWidget(trainEnginePicker, 1);
    auto* gsvInstallBtn = new QPushButton(&dialog);
    gsvInstallBtn->setToolTip(QStringLiteral("一键下载安装 GPT-SoVITS v2Pro / v2ProPlus 并管理本机服务"));
    trainBar->addWidget(gsvInstallBtn);
    auto* trainConfigBtn = new QPushButton(QStringLiteral("训练设置…"), &dialog);
    trainConfigBtn->setToolTip(QStringLiteral("配置 GPT-SoVITS 目录、v2Pro/v2ProPlus 版本与训练轮数"));
    trainBar->addWidget(trainConfigBtn);
    layout->addLayout(trainBar);

    auto* row = new QHBoxLayout;
    auto* import = new QPushButton(QStringLiteral("导入语音…"), &dialog);
    auto* importOptions = new QMenu(import);
    auto* importChinese = importOptions->addAction(QStringLiteral("导入或替换中文 WAV 文件夹…"));
    auto* importJapanese = importOptions->addAction(QStringLiteral("导入或替换日文 WAV 文件夹…"));
    auto* importEnglish = importOptions->addAction(QStringLiteral("导入或替换英文 WAV 文件夹…"));
    importOptions->addSeparator();
    auto* importDataset = importOptions->addAction(QStringLiteral("导入录音与台词（JSONL）…"));
    import->setMenu(importOptions);
    auto* start = new QPushButton(QStringLiteral("一键训练音色"), &dialog);
    start->setObjectName(QStringLiteral("trainRoleVoice"));
    auto* stop = new QPushButton(QStringLiteral("取消训练"), &dialog);
    auto* reveal = new QPushButton(QStringLiteral("打开训练目录"), &dialog);
    auto* showLog = new QPushButton(QStringLiteral("任务日志"), &dialog);
    showLog->setCheckable(true);
    auto* close = new QPushButton(QStringLiteral("关闭"), &dialog);
    for (auto* button : {import, start, stop, reveal, showLog, close}) {
        row->addWidget(button);
    }
    layout->addLayout(row);
    const auto selectedRole = [&] { return rolePicker->currentData().toString(); };
    int count = 0;
    int missing = 0;
    const auto update = [&] {
        const auto roleId = selectedRole();
        const bool trainingHere = training.running() && training.roleId() == roleId;
        const bool asrHere = training.transcribing() && training.transcriptionRoleId() == roleId;
        const bool asrInstalling = training.installingAsr();
        const bool busyAny = training.running() || training.transcribing() || asrInstalling;
        const auto currentAsrEngine = static_cast<AsrEngine>(enginePicker->currentData().toInt());
        const bool cloudSelected = currentAsrEngine == AsrEngine::CloudApi;
        const bool localAsrReady = cloudSelected
            || training.isLocalAsrEngineInstalled(currentAsrEngine, asrConfig.whisperModel);
        const bool gsvTrainSelected = static_cast<TrainingBackendId>(trainEnginePicker->currentData().toInt()) == TrainingBackendId::GptSovitsV2Pro;

        start->setEnabled(count > 0 && count > missing && !busyAny);
        stop->setEnabled(trainingHere);
        import->setEnabled(edit->isEnabled() && !busyAny);
        reveal->setEnabled(!training.folderFor(roleId).isEmpty());
        enginePicker->setEnabled(!busyAny);
        onlyMissingCheck->setEnabled(!busyAny);
        asrInstallBtn->setVisible(!cloudSelected);
        if (asrInstalling) {
            asrInstallBtn->setText(QStringLiteral("取消安装"));
            asrInstallBtn->setEnabled(true);
            asrInstallBtn->setToolTip(QStringLiteral("正在下载安装离线台词识别引擎，点击可取消"));
        } else if (localAsrReady) {
            asrInstallBtn->setText(QStringLiteral("已安装 · 修复"));
            asrInstallBtn->setEnabled(!busyAny);
            asrInstallBtn->setToolTip(QStringLiteral("当前离线识别引擎与模型权重已就绪；若识别异常可点击检查并修复"));
        } else {
            asrInstallBtn->setText(QStringLiteral("一键下载安装"));
            asrInstallBtn->setEnabled(!busyAny);
            asrInstallBtn->setToolTip(currentAsrEngine == AsrEngine::FasterWhisperTurbo
                ? QStringLiteral("一键创建隔离环境并下载 Whisper large-v3-turbo 离线模型（约 1.5GB，自动切换国内镜像）")
                : QStringLiteral("一键创建隔离环境并下载 SenseVoiceSmall 离线模型（约 230MB，自动切换国内镜像）"));
        }
        if (cloudSelected) {
            hint->setText(QStringLiteral(
                "导入目录会自动匹配同名 .txt/.lab 台词；当前为云端转写 API（0MB 本地占用），双击任意行仍可手动微调。"));
        } else if (!localAsrReady) {
            hint->setText(QStringLiteral(
                "提示：当前所选离线识别引擎尚未安装，请点击上方「一键下载安装」（自动支持国内镜像源）；安装完成后即可离线识别中/日/英台词。"));
        } else {
            hint->setText(QStringLiteral(
                "离线识别引擎已就绪；导入目录会自动匹配同名 .txt/.lab 台词，缺少台词时可直接一键自动识别（支持中/日/英），双击任意行仍可手动微调。"));
        }
        cloudConfigBtn->setVisible(cloudSelected);
        cloudConfigBtn->setEnabled(!busyAny);
        trainEnginePicker->setEnabled(!busyAny);
        gsvInstallBtn->setVisible(gsvTrainSelected);
        gsvInstallBtn->setEnabled(!busyAny);
        gsvInstallBtn->setText(isManagedGptSovitsInstalled() ? QStringLiteral("本机服务 / 更新…") : QStringLiteral("一键下载安装…"));
        trainConfigBtn->setVisible(gsvTrainSelected);
        trainConfigBtn->setEnabled(!busyAny);

        if (asrHere) {
            autoTranscribeBtn->setText(QStringLiteral("停止识别"));
            autoTranscribeBtn->setEnabled(true);
        } else {
            autoTranscribeBtn->setText(QStringLiteral("自动识别台词"));
            const bool hasTarget = onlyMissingCheck->isChecked() ? (missing > 0) : (count > 0);
            autoTranscribeBtn->setEnabled(hasTarget && !busyAny);
        }

        if (showLog->isChecked()) {
            const auto message = training.logFor(roleId);
            if (log->toPlainText() != message) {
                log->setPlainText(message);
                log->moveCursor(QTextCursor::End);
            }
        }
    };
    const auto refresh = [&] {
        const auto roleId = selectedRole();
        error.clear();
        const auto share = library.shareFor(roleId, error, false);
        const auto paths = error.isEmpty() ? library.corpusPaths(roleId, error) : QStringList{};
        recordings->clear();
        QStringList behavior;
        for (const auto& [label, description] : describeRoleBehavior(share.behavior)) {
            behavior.append(label + QStringLiteral("  ") + description);
        }
        auto details = roleCardText(share.card);
        if (!behavior.isEmpty()) {
            details += QStringLiteral("\n\n行为预设\n") + behavior.join(u'\n');
        }
        card->setPlainText(error.isEmpty() ? details : error);
        edit->setEnabled(error.isEmpty() && !roleId.isEmpty());
        randomSpeech->setEnabled(edit->isEnabled());
        count = paths.size();
        missing = 0;
        QStringList counts;
        for (const auto& [tag, language] : {qMakePair(QStringLiteral("zh"), QStringLiteral("中文")),
                                           qMakePair(QStringLiteral("ja"), QStringLiteral("日文")),
                                           qMakePair(QStringLiteral("en"), QStringLiteral("英文"))}) {
            const auto prefix = QStringLiteral("voice/corpus/%1/").arg(tag);
            const auto reference = share.voices.value(tag).toObject();
            auto* group = new QTreeWidgetItem(recordings, {language});
            int index = 0;
            for (const auto& key : paths) {
                if (!key.startsWith(prefix)) {
                    continue;
                }
                const auto text = share.corpusTexts.value(key).toString();
                const auto fileName = share.corpusNames.value(key).toString(key.section(u'/', -1));
                missing += text.trimmed().isEmpty();
                auto* item = new QTreeWidgetItem(group, {QString::number(++index), fileName,
                    text.isEmpty() ? QStringLiteral("待填写") : text.simplified()});
                item->setData(0, Qt::UserRole, key);
                item->setToolTip(1, fileName);
                item->setToolTip(2, text);
            }
            if (!reference.isEmpty()) {
                const auto text = reference.value(QStringLiteral("ref_text")).toString();
                auto* ref = new QTreeWidgetItem(group, {QString{}, QStringLiteral("当前参考音色"), text.simplified()});
                ref->setToolTip(2, text);
            }
            if (group->childCount() == 0) {
                delete group;
            } else {
                group->setText(1, QStringLiteral("%1 段训练录音").arg(index));
                group->setExpanded(true);
            }
            if (index > 0 || !reference.isEmpty()) {
                counts.append(QStringLiteral("%1 %2 段").arg(language).arg(index));
            }
        }
        summary->setText(count > 0
            ? QStringLiteral("角色语音　%1　·　%2 段待填写台词").arg(counts.join(QStringLiteral("　·　"))).arg(missing)
            : QStringLiteral("角色语音　此角色还没有训练录音，可导入本地 WAV 文件夹，或在上方选择其他角色。"));
        update();
    };

    QObject::connect(&training, &VoiceTraining::changed, &dialog, update);
    QObject::connect(&training, &VoiceTraining::trainingFinished, &dialog,
        [&](bool ok, const QString& finishedRoleId, TrainingBackendId, const QString&) {
            if (ok && finishedRoleId == selectedRole()) {
                refresh();
            }
        });
    QObject::connect(trainEnginePicker, &QComboBox::currentIndexChanged, &dialog, [&] {
        trainingBackend = static_cast<TrainingBackendId>(trainEnginePicker->currentData().toInt());
        saveTrainingBackend(settings, trainingBackend);
        update();
    });
    QObject::connect(gsvInstallBtn, &QPushButton::clicked, &dialog, [&] {
        showGptSovitsManager(dialog, settings);
        gsvTrainCfg = loadGptSovitsTrainingConfig(settings);
        update();
    });
    QObject::connect(trainConfigBtn, &QPushButton::clicked, &dialog, [&] {
        QDialog cfgDlg(&dialog);
        cfgDlg.setWindowTitle(QStringLiteral("GPT-SoVITS v2Pro / v2ProPlus 训练设置"));
        cfgDlg.setMinimumWidth(480);
        auto* form = new QFormLayout(&cfgDlg);
        auto* rootRow = new QHBoxLayout;
        auto* rootEdit = new QLineEdit(gsvTrainCfg.rootDir, &cfgDlg);
        rootEdit->setPlaceholderText(QStringLiteral("留空仅导出标准语料包；填写本机 GPT-SoVITS 根目录可自动预处理"));
        auto* browseBtn = new QPushButton(QStringLiteral("浏览…"), &cfgDlg);
        QObject::connect(browseBtn, &QPushButton::clicked, &cfgDlg, [&] {
            const QString dir = QFileDialog::getExistingDirectory(&cfgDlg, QStringLiteral("选择 GPT-SoVITS 安装目录"), rootEdit->text());
            if (!dir.isEmpty()) rootEdit->setText(dir);
        });
        rootRow->addWidget(rootEdit, 1);
        rootRow->addWidget(browseBtn);
        form->addRow(QStringLiteral("GPT-SoVITS 目录"), rootRow);
        auto* variantBox = new QComboBox(&cfgDlg);
        variantBox->addItem(QStringLiteral("v2ProPlus（推荐 · 音质最佳）"), QStringLiteral("v2ProPlus"));
        variantBox->addItem(QStringLiteral("v2Pro（轻量省显存）"), QStringLiteral("v2Pro"));
        variantBox->setCurrentIndex(gsvTrainCfg.variant == QStringLiteral("v2Pro") ? 1 : 0);
        form->addRow(QStringLiteral("模型版本"), variantBox);
        auto* deviceBox = new QComboBox(&cfgDlg);
        deviceBox->addItem(QStringLiteral("自动检测（Windows N 卡预处理 / Mac 仅导出）"), QStringLiteral("auto"));
        deviceBox->addItem(QStringLiteral("强制 CPU（较慢）"), QStringLiteral("cpu"));
        deviceBox->setCurrentIndex(gsvTrainCfg.device == QStringLiteral("cpu") ? 1 : 0);
        form->addRow(QStringLiteral("运行设备"), deviceBox);
        auto* gptSpin = new QSpinBox(&cfgDlg);
        gptSpin->setRange(1, 50);
        gptSpin->setValue(gsvTrainCfg.gptEpochs);
        form->addRow(QStringLiteral("GPT 推荐轮数"), gptSpin);
        auto* sovitsSpin = new QSpinBox(&cfgDlg);
        sovitsSpin->setRange(1, 25);
        sovitsSpin->setValue(gsvTrainCfg.sovitsEpochs);
        form->addRow(QStringLiteral("SoVITS 推荐轮数"), sovitsSpin);
        auto* note = new QLabel(QStringLiteral(
            "提示：运行后会自动导出标准 .list 与 3–10 秒参考音，并自动绑定到「回复语音设置…」的 GPT-SoVITS 配置中。"), &cfgDlg);
        note->setWordWrap(true);
        note->setStyleSheet(QStringLiteral("color: palette(placeholder-text); font-size: 12px;"));
        form->addRow(note);
        auto* btns = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &cfgDlg);
        form->addRow(btns);
        QObject::connect(btns, &QDialogButtonBox::rejected, &cfgDlg, &QDialog::reject);
        QObject::connect(btns, &QDialogButtonBox::accepted, &cfgDlg, [&] {
            gsvTrainCfg.rootDir = rootEdit->text().trimmed();
            gsvTrainCfg.variant = variantBox->currentData().toString();
            gsvTrainCfg.device = deviceBox->currentData().toString();
            gsvTrainCfg.gptEpochs = gptSpin->value();
            gsvTrainCfg.sovitsEpochs = sovitsSpin->value();
            saveGptSovitsTrainingConfig(settings, gsvTrainCfg);
            cfgDlg.accept();
        });
        cfgDlg.exec();
    });
    QObject::connect(&training, &VoiceTraining::transcriptionFinished, &dialog,
        [&](bool ok, const QString& finishedRoleId, const QString& resultPath) {
            if (!ok) {
                showLog->setChecked(true);
                update();
                const QString tail = training.transcriptionOutput().trimmed().right(600);
                if (!tail.contains(QStringLiteral("已取消自动识别"))) {
                    QMessageBox::warning(&dialog, QStringLiteral("自动识别未完成"),
                        tail.isEmpty() ? QStringLiteral("请查看下方任务日志了解失败原因。") : tail);
                }
                return;
            }
            QFile file(resultPath);
            if (!file.open(QIODevice::ReadOnly)) {
                update();
                return;
            }
            const auto doc = QJsonDocument::fromJson(file.readAll()).object();
            const auto results = doc.value(QStringLiteral("results")).toArray();
            const auto failed = doc.value(QStringLiteral("failed")).toArray();
            QString loadErr;
            auto share = library.shareFor(finishedRoleId, loadErr);
            if (!loadErr.isEmpty()) {
                QMessageBox::warning(&dialog, QStringLiteral("无法写回识别结果"), loadErr);
                return;
            }
            int updatedCount = 0;
            int emptyCount = 0;
            for (const auto& item : results) {
                const auto obj = item.toObject();
                const QString path = obj.value(QStringLiteral("path")).toString();
                const QString text = obj.value(QStringLiteral("text")).toString().trimmed();
                if (!share.files.contains(path)) {
                    continue;
                }
                if (text.isEmpty()) {
                    ++emptyCount;
                    continue;
                }
                share.corpusTexts.insert(path, text.left(4000));
                ++updatedCount;
            }
            const bool voiceUpdated = ensureRoleReferenceVoices(share);
            if (updatedCount > 0 || voiceUpdated) {
                QString saveErr;
                if (!library.saveShare(finishedRoleId, share, saveErr)) {
                    QMessageBox::warning(&dialog, QStringLiteral("无法保存识别台词"), saveErr);
                    return;
                }
            }
            refresh();
            QMessageBox::information(&dialog, QStringLiteral("台词自动识别完成"),
                QStringLiteral("已自动填入 %1 段台词%2%3。")
                    .arg(updatedCount)
                    .arg(emptyCount > 0 ? QStringLiteral("，%1 段未识别出人声（可能为纯音效/静音）").arg(emptyCount) : QString{})
                    .arg(!failed.isEmpty() ? QStringLiteral("，%1 段识别失败（详见任务日志）").arg(failed.size()) : QString{}));
        });

    QObject::connect(&training, &VoiceTraining::asrInstallFinished, &dialog,
        [&](bool ok, AsrEngine finishedEngine) {
            update();
            const QString name = (finishedEngine == AsrEngine::FasterWhisperTurbo)
                ? QStringLiteral("Whisper large-v3-turbo")
                : QStringLiteral("SenseVoiceSmall");
            if (ok) {
                QMessageBox::information(&dialog, QStringLiteral("台词识别引擎安装完成"),
                    QStringLiteral("%1 本地离线环境与模型权重已就绪，现在可直接点击「自动识别台词」。").arg(name));
            } else {
                showLog->setChecked(true);
                const QString tail = training.transcriptionOutput().trimmed().right(600);
                if (!tail.contains(QStringLiteral("已取消离线识别引擎安装"))) {
                    QMessageBox::warning(&dialog, QStringLiteral("台词识别引擎安装未完成"),
                        tail.isEmpty() ? QStringLiteral("请查看下方任务日志了解失败原因。") : tail);
                }
            }
        });

    const auto ensurePythonReady = [&](const QString& warnTitle) -> bool {
        const QFileInfo dbInfo(library.databasePath());
        const QString dataDir = dbInfo.isFile() ? dbInfo.absolutePath() : SettingsStore::dataPath();
        auto probed = waitForBackground<PythonDiscoveryResult>(
            dialog, QStringLiteral("正在检测本机 Python 环境…"),
            [dataDir](QPromise<PythonDiscoveryResult>&) { return findSystemPython3(dataDir); });
        if (!probed) {
            return false;
        }
        if (probed->executable.isEmpty()) {
            QMessageBox::warning(&dialog, warnTitle,
                QStringLiteral("未检测到可用的 Python 3（需要 3.10 及以上版本）。安装完成后无需重启 AuraPet，直接重试即可。"));
            return false;
        }
        return true;
    };

    QObject::connect(asrInstallBtn, &QPushButton::clicked, &dialog, [&] {
        if (training.installingAsr()) {
            training.cancelAsrInstall();
            return;
        }
        asrConfig.engine = static_cast<AsrEngine>(enginePicker->currentData().toInt());
        saveAsrConfig(settings, asrConfig);
        if (!ensurePythonReady(QStringLiteral("无法安装台词识别引擎"))) {
            return;
        }
        QString failure;
        if (training.startAsrInstall(selectedRole(), asrConfig, failure)) {
            showLog->setChecked(true);
        } else {
            QMessageBox::warning(&dialog, QStringLiteral("无法安装台词识别引擎"), failure);
        }
    });

    QObject::connect(enginePicker, &QComboBox::currentIndexChanged, &dialog, [&] {
        asrConfig.engine = static_cast<AsrEngine>(enginePicker->currentData().toInt());
        saveAsrConfig(settings, asrConfig);
        update();
    });
    QObject::connect(onlyMissingCheck, &QCheckBox::toggled, &dialog, [&](bool checked) {
        asrConfig.onlyMissing = checked;
        saveAsrConfig(settings, asrConfig);
        update();
    });
    QObject::connect(cloudConfigBtn, &QPushButton::clicked, &dialog, [&] {
        configureCloudAsrDialog(dialog, settings, asrConfig);
        update();
    });
    QObject::connect(autoTranscribeBtn, &QPushButton::clicked, &dialog, [&] {
        const auto roleId = selectedRole();
        if (training.transcribing() && training.transcriptionRoleId() == roleId) {
            training.cancelTranscription();
            return;
        }
        asrConfig.engine = static_cast<AsrEngine>(enginePicker->currentData().toInt());
        asrConfig.onlyMissing = onlyMissingCheck->isChecked();
        saveAsrConfig(settings, asrConfig);

        QString apiUrl;
        QString apiKey;
        if (asrConfig.engine == AsrEngine::CloudApi) {
            QString credErr;
            if (!resolveCloudAsrCredentials(settings, asrConfig, apiUrl, apiKey, credErr)) {
                QMessageBox::information(&dialog, QStringLiteral("需要配置云端转写 API"), credErr);
                if (!configureCloudAsrDialog(dialog, settings, asrConfig)) {
                    return;
                }
                if (!resolveCloudAsrCredentials(settings, asrConfig, apiUrl, apiKey, credErr)) {
                    QMessageBox::warning(&dialog, QStringLiteral("无法启动云端识别"), credErr);
                    return;
                }
            }
        }
        if (!ensurePythonReady(QStringLiteral("无法启动自动识别"))) {
            return;
        }
        QString failure;
        if (training.startTranscription(roleId, asrConfig, apiUrl, apiKey, failure)) {
            showLog->setChecked(true);
        } else {
            QMessageBox::warning(&dialog, QStringLiteral("无法启动自动识别"), failure);
        }
    });

    QObject::connect(randomSpeech, &QPushButton::clicked, &dialog, [&] {
        editRandomSpeech(dialog, library, selectedRole());
    });
    QObject::connect(rolePicker, &QComboBox::currentIndexChanged, &dialog, refresh);
    QObject::connect(showLog, &QPushButton::toggled, &dialog, [&](bool visible) {
        log->setVisible(visible);
        update();
    });
    QObject::connect(edit, &QPushButton::clicked, &dialog, [&] {
        const auto roleId = selectedRole();
        QString failure;
        auto cardData = library.shareFor(roleId, failure, false).card;
        const auto name = entries.value(rolePicker->currentIndex()).name;
        if (failure.isEmpty() && !editRoleCard(dialog, cardData, roleId, name)) {
            return;
        }
        if (failure.isEmpty() && library.saveRoleCard(roleId, cardData, failure)) {
            refresh();
        } else {
            QMessageBox::warning(&dialog, QStringLiteral("无法保存角色卡"), failure);
        }
    });
    QObject::connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    QObject::connect(stop, &QPushButton::clicked, &dialog, [&] { training.cancel(); });
    QObject::connect(reveal, &QPushButton::clicked, &dialog, [&] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(training.folderFor(selectedRole())));
    });
    QObject::connect(start, &QPushButton::clicked, &dialog, [&] {
        QString failure;
        trainingBackend = static_cast<TrainingBackendId>(trainEnginePicker->currentData().toInt());
        saveTrainingBackend(settings, trainingBackend);
        if (!ensurePythonReady(QStringLiteral("无法训练"))) {
            return;
        }
        if (training.start(selectedRole(), trainingBackend, gsvTrainCfg, failure)) {
            showLog->setChecked(true);
        } else {
            QMessageBox::warning(&dialog, QStringLiteral("无法训练"), failure);
        }
    });
    const auto importFrom = [&](const QString& tag, const QString& title) {
        const auto roleId = selectedRole();
        const auto path = QFileDialog::getExistingDirectory(&dialog, title);
        if (path.isEmpty()) {
            return;
        }
        QString failure;
        auto initialShare = library.shareFor(roleId, failure);
        if (!failure.isEmpty()) {
            QMessageBox::warning(&dialog, QStringLiteral("无法导入语料"), failure);
            return;
        }
        using DatasetLoad = std::tuple<bool, RoleShare, QString>;
        auto loaded = waitForBackground<DatasetLoad>(dialog, QStringLiteral("正在读取语音语料…"),
            [draft = std::move(initialShare), tag, path](QPromise<DatasetLoad>&) mutable {
                QString err;
                const bool ok = tag.isEmpty() ? importTranscriptDataset(draft, path, err)
                                              : replaceRoleCorpusFolder(draft, tag, path, err);
                return DatasetLoad{ok, std::move(draft), std::move(err)};
            });
        if (!loaded) {
            return;
        }
        if (std::get<0>(*loaded) && library.saveShare(roleId, std::get<1>(*loaded), failure)) {
            refresh();
        } else {
            QMessageBox::warning(&dialog, QStringLiteral("无法导入语料"),
                                 std::get<0>(*loaded) ? failure : std::get<2>(*loaded));
        }
    };
    QObject::connect(importChinese, &QAction::triggered, &dialog, [&] {
        importFrom(QStringLiteral("zh"), QStringLiteral("选择中文 WAV 文件夹"));
    });
    QObject::connect(importJapanese, &QAction::triggered, &dialog, [&] {
        importFrom(QStringLiteral("ja"), QStringLiteral("选择日文 WAV 文件夹"));
    });
    QObject::connect(importEnglish, &QAction::triggered, &dialog, [&] {
        importFrom(QStringLiteral("en"), QStringLiteral("选择英文 WAV 文件夹"));
    });
    QObject::connect(importDataset, &QAction::triggered, &dialog, [&] {
        importFrom({}, QStringLiteral("选择含中/日/英文 JSONL 的语料目录"));
    });
    QObject::connect(recordings, &QTreeWidget::itemDoubleClicked, &dialog, [&](QTreeWidgetItem* item) {
        const auto roleId = selectedRole();
        const auto key = item->data(0, Qt::UserRole).toString();
        if (key.isEmpty() || training.running() || training.transcribing() || training.installingAsr()) {
            return;
        }
        QString failure;
        auto share = library.shareFor(roleId, failure);
        if (!failure.isEmpty()) {
            QMessageBox::warning(&dialog, QStringLiteral("无法读取语料"), failure);
            return;
        }
        bool confirmed = false;
        const auto text = QInputDialog::getMultiLineText(&dialog, QStringLiteral("编辑录音台词"), item->text(1),
            share.corpusTexts.value(key).toString(), &confirmed).trimmed();
        if (!confirmed) {
            return;
        }
        if (text.isEmpty()) {
            share.corpusTexts.remove(key);
        } else {
            share.corpusTexts.insert(key, text);
        }
        ensureRoleReferenceVoices(share);
        if (library.saveShare(roleId, share, failure)) {
            refresh();
            if (onRoleChanged) {
                onRoleChanged();
            }
        } else {
            QMessageBox::warning(&dialog, QStringLiteral("无法保存台词"), failure);
        }
    });
    refresh();
    QEventLoop loop;
    QObject::connect(&dialog, &QDialog::finished, &loop, &QEventLoop::quit);
    QObject::connect(qApp, &QCoreApplication::aboutToQuit, &dialog, &QDialog::close);
    presentDialogWindow(dialog);
    loop.exec();
}
