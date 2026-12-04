#include "voice_backends.h"
#include "settings_store.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace {
const QString speechBackendKey = QStringLiteral("speech/backend");
const QString legacySystemVoiceKey = QStringLiteral("speech/useSystemVoice");
const QString legacyOldEngineKey = QStringLiteral("speech/engine");
const QString qwenEndpointKey = QStringLiteral("speech/endpoint");
const QString defaultQwenEndpoint = QStringLiteral("http://127.0.0.1:17860/v1/audio/speech");
const QString gptSovitsEndpointKey = QStringLiteral("speech/gptsovits/endpoint");
const QString defaultGptSovitsEndpoint = QStringLiteral("http://127.0.0.1:9880");

const QString trainingBackendKey = QStringLiteral("voiceTraining/backend");
const QString gsvTrainRootKey = QStringLiteral("voiceTraining/gptsovits/rootDir");
const QString gsvTrainVariantKey = QStringLiteral("voiceTraining/gptsovits/variant");
const QString gsvTrainDeviceKey = QStringLiteral("voiceTraining/gptsovits/device");
const QString gsvTrainGptEpochsKey = QStringLiteral("voiceTraining/gptsovits/gptEpochs");
const QString gsvTrainSovitsEpochsKey = QStringLiteral("voiceTraining/gptsovits/sovitsEpochs");

QString gsvRoleKey(const QString& roleId, const QString& language, const QString& field)
{
    return QStringLiteral("speech/gptsovits/roles/") + roleId + u'/' + language + u'/' + field;
}

quint16 readU16LE(const unsigned char* p)
{
    return static_cast<quint16>(p[0]) | (static_cast<quint16>(p[1]) << 8);
}

quint32 readU32LE(const unsigned char* p)
{
    return static_cast<quint32>(p[0])
        | (static_cast<quint32>(p[1]) << 8)
        | (static_cast<quint32>(p[2]) << 16)
        | (static_cast<quint32>(p[3]) << 24);
}

bool isLoopbackHost(const QString& host)
{
    const QString lower = host.trimmed().toLower();
    return lower == QStringLiteral("127.0.0.1") || lower == QStringLiteral("localhost")
        || lower == QStringLiteral("::1");
}

QUrl normalizeQwenEndpointUrl(const QString& rawAddress)
{
    QString trimmed = rawAddress.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    if (!trimmed.contains(QStringLiteral("://"))) {
        trimmed = QStringLiteral("http://") + trimmed;
    }
    QUrl url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
        || url.hasQuery() || url.hasFragment()
        || (url.scheme() == QStringLiteral("http") && !isLoopbackHost(url.host()))
        || (url.scheme() != QStringLiteral("http") && url.scheme() != QStringLiteral("https"))) {
        return {};
    }
    if (url.host().compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0) {
        url.setHost(QStringLiteral("127.0.0.1"));
    }
    if (url.path().isEmpty() || url.path() == QStringLiteral("/")
        || url.path() == QStringLiteral("/v1") || url.path() == QStringLiteral("/v1/")) {
        url.setPath(QStringLiteral("/v1/audio/speech"));
    }
    return url;
}

#ifdef Q_OS_WIN
QString expandWinEnvString(const QString& raw)
{
    if (raw.isEmpty() || !raw.contains(u'%')) {
        return raw;
    }
    const std::wstring src = raw.toStdWString();
    DWORD needed = ExpandEnvironmentStringsW(src.c_str(), nullptr, 0);
    if (needed == 0 || needed > 32768) {
        return raw;
    }
    std::wstring buf(needed, L'\0');
    const DWORD written = ExpandEnvironmentStringsW(src.c_str(), buf.data(), needed);
    if (written == 0) {
        return raw;
    }
    return QString::fromWCharArray(buf.c_str());
}

QString readWinRegistryString(HKEY root, const wchar_t* subKey, const wchar_t* valueName, REGSAM extraFlags = 0)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_READ | extraFlags, &key) != ERROR_SUCCESS) {
        return {};
    }
    DWORD type = 0;
    DWORD size = 0;
    QString result;
    if (RegQueryValueExW(key, valueName, nullptr, &type, nullptr, &size) == ERROR_SUCCESS
        && (type == REG_SZ || type == REG_EXPAND_SZ) && size >= sizeof(wchar_t)) {
        std::wstring buf(size / sizeof(wchar_t) + 1, L'\0');
        if (RegQueryValueExW(key, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &size) == ERROR_SUCCESS) {
            result = QString::fromWCharArray(buf.c_str());
            if (type == REG_EXPAND_SZ) {
                result = expandWinEnvString(result);
            }
        }
    }
    RegCloseKey(key);
    return result;
}

QStringList liveWindowsRegistryPathDirs()
{
    QStringList dirs;
    const QString userPath = readWinRegistryString(HKEY_CURRENT_USER, L"Environment", L"Path");
    const QString sysPath = readWinRegistryString(
        HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment", L"Path");
    const QString merged = userPath + u';' + sysPath + u';' + qEnvironmentVariable("PATH");
    QSet<QString> seen;
    for (const QString& raw : merged.split(u';', Qt::SkipEmptyParts)) {
        const QString expanded = QDir::cleanPath(expandWinEnvString(raw.trimmed()));
        if (expanded.isEmpty()) {
            continue;
        }
        const QString key = expanded.toLower();
        if (!seen.contains(key)) {
            seen.insert(key);
            dirs.append(expanded);
        }
    }
    return dirs;
}

bool isWindowsStorePythonStub(const QString& path)
{
    const QString lower = QDir::toNativeSeparators(path).toLower();
    return lower.contains(QStringLiteral("\\microsoft\\windowsapps\\"));
}

void collectRegistryPythonCandidates(HKEY root, REGSAM extraFlags, QStringList& out)
{
    HKEY coreKey = nullptr;
    if (RegOpenKeyExW(root, L"Software\\Python\\PythonCore", 0, KEY_READ | extraFlags, &coreKey) != ERROR_SUCCESS) {
        return;
    }
    QStringList versions;
    for (DWORD idx = 0;; ++idx) {
        wchar_t nameBuf[128] = {};
        DWORD nameLen = 128;
        if (RegEnumKeyExW(coreKey, idx, nameBuf, &nameLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
            break;
        }
        versions.append(QString::fromWCharArray(nameBuf, static_cast<int>(nameLen)));
    }
    // Prefer 3.12 > 3.11 > 3.13 > 3.10 > other newer 3.x versions.
    auto versionRank = [](const QString& v) {
        if (v.startsWith(QStringLiteral("3.12"))) return 0;
        if (v.startsWith(QStringLiteral("3.11"))) return 1;
        if (v.startsWith(QStringLiteral("3.13"))) return 2;
        if (v.startsWith(QStringLiteral("3.10"))) return 3;
        return 10;
    };
    std::stable_sort(versions.begin(), versions.end(), [&](const QString& a, const QString& b) {
        const int ra = versionRank(a);
        const int rb = versionRank(b);
        return ra != rb ? ra < rb : a > b;
    });
    for (const QString& ver : std::as_const(versions)) {
        const std::wstring sub = (QStringLiteral("Software\\Python\\PythonCore\\") + ver + QStringLiteral("\\InstallPath")).toStdWString();
        const QString exePath = readWinRegistryString(root, sub.c_str(), L"ExecutablePath", extraFlags).trimmed();
        if (!exePath.isEmpty()) {
            out.append(exePath);
        }
        const QString dirPath = readWinRegistryString(root, sub.c_str(), L"", extraFlags).trimmed();
        if (!dirPath.isEmpty()) {
            out.append(QDir(dirPath).filePath(QStringLiteral("python.exe")));
        }
    }
    RegCloseKey(coreKey);
}

QString resolveViaPyLauncher(const QString& pyLauncher)
{
    const QFileInfo info(pyLauncher);
    if (!info.isFile() || isWindowsStorePythonStub(pyLauncher)) {
        return {};
    }
    for (const QString& verFlag : {QStringLiteral("-3.12"), QStringLiteral("-3.11"), QStringLiteral("-3.13"), QStringLiteral("-3")}) {
        QProcess proc;
        proc.start(info.absoluteFilePath(), {verFlag, QStringLiteral("-c"), QStringLiteral("import sys; print(sys.executable)")});
        if (proc.waitForFinished(3000) && proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0) {
            const QString resolved = QString::fromLocal8Bit(proc.readAllStandardOutput()).trimmed();
            if (!resolved.isEmpty() && !isWindowsStorePythonStub(resolved) && QFileInfo(resolved).isFile()) {
                return QFileInfo(resolved).absoluteFilePath();
            }
        }
    }
    return {};
}
#endif

bool probePythonCandidate(const QString& path, PythonDiscoveryResult& result)
{
    if (path.isEmpty()) {
        return false;
    }
#ifdef Q_OS_WIN
    if (isWindowsStorePythonStub(path)) {
        return false;
    }
#endif
    const QFileInfo info(path);
    if (!info.isFile() || !info.isExecutable()) {
        return false;
    }
    QProcess proc;
    proc.start(info.absoluteFilePath(),
               {QStringLiteral("-c"), QStringLiteral("import sys; print(f'{sys.version_info[0]}.{sys.version_info[1]}.{sys.version_info[2]}')"),});
    if (!proc.waitForFinished(3500) || proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        return false;
    }
    const QString out = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
    static const QRegularExpression verRe(QStringLiteral(R"(^(\d+)\.(\d+)\.(\d+))"));
    const auto m = verRe.match(out);
    if (!m.hasMatch()) {
        return false;
    }
    const int major = m.captured(1).toInt();
    const int minor = m.captured(2).toInt();
    if (major != 3 || minor < 10) {
        return false;
    }
    result.executable = info.absoluteFilePath();
    result.versionText = out;
    result.major = major;
    result.minor = minor;
    return true;
}

bool materializeEmbeddedScript(const QString& scriptName, const QDir& destDir, QString& outPath)
{
    const QString resPath = QStringLiteral(":/voice/") + scriptName;
    if (!QFile::exists(resPath)) {
        return false;
    }
    if (!QDir().mkpath(destDir.absolutePath())) {
        return false;
    }
    auto copyResource = [&](const QString& name) -> QString {
        QFile src(QStringLiteral(":/voice/") + name);
        if (!src.open(QIODevice::ReadOnly)) {
            return {};
        }
        const QByteArray data = src.readAll();
        const QString targetPath = destDir.filePath(name);
        QFile existing(targetPath);
        if (existing.exists() && existing.size() == data.size() && existing.open(QIODevice::ReadOnly)) {
            if (existing.readAll() == data) {
                return QFileInfo(targetPath).canonicalFilePath();
            }
            existing.close();
        }
        QFile dst(targetPath);
        if (!dst.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return {};
        }
        if (dst.write(data) != data.size()) {
            return {};
        }
        dst.close();
        return QFileInfo(targetPath).canonicalFilePath();
    };

    // Ensure companion scripts needed by setup_qwen.py are materialized alongside it.
    if (scriptName == QStringLiteral("setup_qwen.py")) {
        copyResource(QStringLiteral("server.py"));
        copyResource(QStringLiteral("metal_backend.py"));
        copyResource(QStringLiteral("requirements.txt"));
    }
    outPath = copyResource(scriptName);
    return !outPath.isEmpty();
}

bool hasQwenWeightsIn(const QDir& dir, QString* outVariant = nullptr)
{
    const QFileInfo safetensors(dir.filePath(QStringLiteral("Qwen3-TTS-12Hz-0.6B-Base/model.safetensors")));
    if (safetensors.isFile() && safetensors.size() > 0) {
        if (outVariant) *outVariant = QStringLiteral("safetensors");
        return true;
    }
    const QFileInfo talker(dir.filePath(QStringLiteral("gguf/qwen-talker-0.6b-base-Q8_0.gguf")));
    const QFileInfo codec(dir.filePath(QStringLiteral("gguf/qwen-tokenizer-12hz-Q8_0.gguf")));
    if (talker.isFile() && talker.size() > 0 && codec.isFile() && codec.size() > 0) {
        if (outVariant) *outVariant = QStringLiteral("gguf");
        return true;
    }
    return false;
}

bool hasPythonVenvIn(const QDir& dir)
{
#ifdef Q_OS_WIN
    return QFileInfo(dir.filePath(QStringLiteral(".venv/Scripts/python.exe"))).isFile()
        || QFileInfo(dir.filePath(QStringLiteral("venv/Scripts/python.exe"))).isFile()
        || QFileInfo(dir.filePath(QStringLiteral("runtime/python/python.exe"))).isFile();
#else
    return QFileInfo(dir.filePath(QStringLiteral(".venv/bin/python"))).isFile()
        || QFileInfo(dir.filePath(QStringLiteral("venv/bin/python"))).isFile()
        || QFileInfo(dir.filePath(QStringLiteral("runtime/bin/python3.12"))).isFile()
        || QFileInfo(dir.filePath(QStringLiteral("runtime/bin/python3"))).isFile();
#endif
}
} // namespace

const QList<SpeechBackendDescriptor>& availableSpeechBackends()
{
    static const QList<SpeechBackendDescriptor> backends = {
        {
            SpeechBackendId::QwenLocal,
            QStringLiteral("qwen_local"),
            QStringLiteral("Qwen3-TTS 本地语音服务（流式 PCM，中/日/英）"),
            QStringLiteral("调用本机或兼容的 Qwen3-TTS /v1/audio/speech 服务，支持角色参考音实时流式朗读。"),
            defaultQwenEndpoint,
            true,
            17860,
            QStringLiteral("约 1.2 GB"),
            QStringLiteral("setup_qwen.py"),
            QStringLiteral("/health"),
            {
                {QStringLiteral("auto"), QStringLiteral("自动适配本机（macOS GGUF Metal / Windows SafeTensors）")},
                {QStringLiteral("safetensors"), QStringLiteral("Qwen3-TTS 0.6B SafeTensors（PyTorch CUDA / CPU）")},
                {QStringLiteral("gguf"), QStringLiteral("Qwen3-TTS 0.6B Q8_0 GGUF（Apple Silicon Metal）")},
            },
        },
        {
            SpeechBackendId::GptSovits,
            QStringLiteral("gpt_sovits"),
            QStringLiteral("GPT-SoVITS v2Pro / v2ProPlus（api_v2 本地/局域网服务）"),
            QStringLiteral("连接 GPT-SoVITS api_v2.py（默认端口 9880），支持 3–10 秒参考音与按角色自动切换微调权重。"),
            defaultGptSovitsEndpoint,
            true,
            9880,
            QStringLiteral("约 2.2 GB"),
            QStringLiteral("setup_gptsovits.py"),
            QStringLiteral("/"),
            {
                {QStringLiteral("v2ProPlus"), QStringLiteral("v2ProPlus（推荐 · 约 2.2 GB，音色还原度最佳）")},
                {QStringLiteral("v2Pro"), QStringLiteral("v2Pro（轻量版 · 约 2.1 GB，显存占用略低）")},
            },
        },
        {
            SpeechBackendId::SystemVoice,
            QStringLiteral("system_voice"),
            QStringLiteral("系统原生发音（零显存占用）"),
            QStringLiteral("直接调用操作系统自带的语音合成引擎，无需启动本地模型服务。"),
            {},
            false,
            0,
            {},
            {},
            {},
            {},
        },
    };
    return backends;
}

const SpeechBackendDescriptor* findSpeechBackend(SpeechBackendId id)
{
    for (const auto& desc : availableSpeechBackends()) {
        if (desc.id == id) {
            return &desc;
        }
    }
    return nullptr;
}

const QList<TrainingBackendDescriptor>& availableTrainingBackends()
{
    static const QList<TrainingBackendDescriptor> backends = {
        {
            TrainingBackendId::QwenMlxLora,
            QStringLiteral("qwen_mlx_lora"),
            QStringLiteral("Qwen3-TTS 0.6B MLX LoRA（Apple Silicon 本机微调）"),
            QStringLiteral("使用 Apple Silicon MLX 对 Qwen3-TTS 0.6B 进行 LoRA 微调并生成试听音频。"),
        },
        {
            TrainingBackendId::GptSovitsV2Pro,
            QStringLiteral("gpt_sovits_v2pro"),
            QStringLiteral("GPT-SoVITS v2Pro / v2ProPlus（1–5 分钟微调与语料导出）"),
            QStringLiteral("导出标准 GPT-SoVITS 语料与 3–10 秒参考音；配置本机 GPT-SoVITS 目录后可直接执行 v2Pro/v2ProPlus 微调。"),
        },
    };
    return backends;
}

SpeechBackendId loadSpeechBackend(const QSettings& settings)
{
    if (settings.contains(speechBackendKey)) {
        const QString raw = settings.value(speechBackendKey).toString().trimmed();
        for (const auto& desc : availableSpeechBackends()) {
            if (desc.key == raw) {
                return desc.id;
            }
        }
    }
    const bool legacySystem = settings.value(legacySystemVoiceKey,
        settings.value(legacyOldEngineKey, 0).toInt() == 1).toBool();
    return legacySystem ? SpeechBackendId::SystemVoice : SpeechBackendId::QwenLocal;
}

void saveSpeechBackend(QSettings& settings, SpeechBackendId backend)
{
    QString key = QStringLiteral("qwen_local");
    for (const auto& desc : availableSpeechBackends()) {
        if (desc.id == backend) {
            key = desc.key;
            break;
        }
    }
    settings.setValue(speechBackendKey, key);
    settings.setValue(legacySystemVoiceKey, backend == SpeechBackendId::SystemVoice);
    settings.remove(legacyOldEngineKey);
}

TrainingBackendId loadTrainingBackend(const QSettings& settings)
{
    const QString raw = settings.value(trainingBackendKey).toString().trimmed();
    for (const auto& desc : availableTrainingBackends()) {
        if (desc.key == raw) {
            return desc.id;
        }
    }
    return TrainingBackendId::QwenMlxLora;
}

void saveTrainingBackend(QSettings& settings, TrainingBackendId backend)
{
    QString key = QStringLiteral("qwen_mlx_lora");
    for (const auto& desc : availableTrainingBackends()) {
        if (desc.id == backend) {
            key = desc.key;
            break;
        }
    }
    settings.setValue(trainingBackendKey, key);
    settings.sync();
}

QString loadSpeechBackendEndpoint(const QSettings& settings, SpeechBackendId backend)
{
    switch (backend) {
    case SpeechBackendId::QwenLocal: {
        const QString saved = settings.value(qwenEndpointKey, defaultQwenEndpoint).toString().trimmed();
        return saved.isEmpty() ? defaultQwenEndpoint : saved;
    }
    case SpeechBackendId::GptSovits: {
        const QString saved = settings.value(gptSovitsEndpointKey, defaultGptSovitsEndpoint).toString().trimmed();
        return saved.isEmpty() ? defaultGptSovitsEndpoint : saved;
    }
    case SpeechBackendId::SystemVoice:
        return {};
    }
    return {};
}

void saveSpeechBackendEndpoint(QSettings& settings, SpeechBackendId backend, const QString& endpoint)
{
    const QString trimmed = endpoint.trimmed();
    if (backend == SpeechBackendId::QwenLocal) {
        settings.setValue(qwenEndpointKey, trimmed.isEmpty() ? defaultQwenEndpoint : trimmed);
    } else if (backend == SpeechBackendId::GptSovits) {
        settings.setValue(gptSovitsEndpointKey, trimmed.isEmpty() ? defaultGptSovitsEndpoint : trimmed);
    }
}

QUrl normalizeSpeechBackendUrl(SpeechBackendId backend, const QString& rawAddress)
{
    if (backend == SpeechBackendId::QwenLocal) {
        return normalizeQwenEndpointUrl(rawAddress);
    }
    if (backend == SpeechBackendId::GptSovits) {
        return normalizeGptSovitsBaseUrl(rawAddress);
    }
    return {};
}

QString managedLocalTtsInstallDir(SpeechBackendId backend)
{
    const QDir dataDir(SettingsStore::dataPath());
    if (backend == SpeechBackendId::QwenLocal) {
        return dataDir.filePath(QStringLiteral("voice"));
    }
    if (backend == SpeechBackendId::GptSovits) {
        return dataDir.filePath(QStringLiteral("voice-gptsovits"));
    }
    return {};
}

LocalTtsInstallInfo detectLocalTtsInstallation(SpeechBackendId backend)
{
    LocalTtsInstallInfo info;
    info.backend = backend;
    const auto* desc = findSpeechBackend(backend);
    info.managedSupported = (desc && desc->isLocalManaged);
    info.installDir = managedLocalTtsInstallDir(backend);
    if (!info.managedSupported) {
        info.statusText = QStringLiteral("系统内置，无需额外安装");
        return info;
    }

    if (backend == SpeechBackendId::QwenLocal) {
        const QDir voiceDir(info.installDir);
        info.resolvedRoot = voiceDir.absolutePath();
        QString detectedVariant;

        // 1. Check in-app managed install or Windows install-windows.ps1 layout in <dataPath>/voice
        if (QFileInfo(voiceDir.filePath(QStringLiteral("server.py"))).isFile()
            && hasPythonVenvIn(voiceDir)
            && hasQwenWeightsIn(voiceDir, &detectedVariant)) {
            info.installed = true;
            info.variant = detectedVariant;
            info.statusText = QStringLiteral("本机已安装 Qwen3-TTS（%1）")
                .arg(detectedVariant == QStringLiteral("gguf") ? QStringLiteral("GGUF Metal") : QStringLiteral("SafeTensors"));
            return info;
        }

#ifdef Q_OS_MACOS
        // 2. Check existing macOS LaunchAgent / aurapet-managed versioned deployment
        const QDir agents(QDir::home().filePath(QStringLiteral("Library/LaunchAgents")));
        for (const auto& candidate : {QStringLiteral("com.aurapet.qwen-tts"), QStringLiteral("com.gifpet.qwen-tts")}) {
            if (QFileInfo::exists(agents.filePath(candidate + QStringLiteral(".plist")))) {
                info.installed = true;
                info.externallyManaged = true;
                info.variant = QStringLiteral("gguf");
                info.statusText = QStringLiteral("本机已安装 Qwen3-TTS（LaunchAgent 服务）");
                return info;
            }
        }
        const QDir managedRoot(voiceDir.filePath(QStringLiteral("aurapet-managed")));
        if (managedRoot.exists()) {
            const auto versions = managedRoot.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed);
            for (const QString& ver : versions) {
                const QDir verDir(managedRoot.filePath(ver));
                if (QFileInfo(verDir.filePath(QStringLiteral("server.py"))).isFile()
                    && hasPythonVenvIn(verDir)
                    && hasQwenWeightsIn(verDir, &detectedVariant)) {
                    info.installed = true;
                    info.resolvedRoot = verDir.absolutePath();
                    info.variant = detectedVariant;
                    info.statusText = QStringLiteral("本机已安装 Qwen3-TTS（%1）").arg(ver);
                    return info;
                }
            }
        }
#endif

        info.statusText = QStringLiteral("本机未安装（可一键下载%1）").arg(desc->estimatedDownloadSize);
        return info;
    }

    if (backend == SpeechBackendId::GptSovits) {
        const QDir installDir(info.installDir);
        const QDir repoDir(installDir.filePath(QStringLiteral("GPT-SoVITS")));
        info.resolvedRoot = repoDir.absolutePath();
        const QFileInfo meta(installDir.filePath(QStringLiteral("installed.json")));
        const QFileInfo api(repoDir.filePath(QStringLiteral("api_v2.py")));
#ifdef Q_OS_WIN
        const QFileInfo py(repoDir.filePath(QStringLiteral(".venv/Scripts/python.exe")));
#else
        const QFileInfo py(repoDir.filePath(QStringLiteral(".venv/bin/python")));
#endif
        if (meta.isFile() && api.isFile() && py.isFile()) {
            info.installed = true;
            QFile metaFile(meta.absoluteFilePath());
            if (metaFile.open(QIODevice::ReadOnly)) {
                const auto obj = QJsonDocument::fromJson(metaFile.readAll()).object();
                info.variant = obj.value(QStringLiteral("variant")).toString();
            }
            if (info.variant.isEmpty()) {
                info.variant = QStringLiteral("v2ProPlus");
            }
            info.statusText = QStringLiteral("本机已安装 %1").arg(info.variant);
            return info;
        }
        info.statusText = QStringLiteral("本机未安装（可一键下载%1）").arg(desc->estimatedDownloadSize);
        return info;
    }

    return info;
}

PythonDiscoveryResult findSystemPython3(const QString& dataPath)
{
    const QString effectiveDataPath = dataPath.isEmpty() ? SettingsStore::dataPath() : dataPath;
    const QString envOverride = qEnvironmentVariable("AURAPET_TRAIN_PYTHON").trimmed();

    static QMutex cacheMutex;
    static QString cachedDataPath;
    static QString cachedEnvOverride;
    static PythonDiscoveryResult cachedResult;
    {
        QMutexLocker lock(&cacheMutex);
        if (!cachedResult.executable.isEmpty()
            && cachedDataPath == effectiveDataPath
            && cachedEnvOverride == envOverride
            && QFileInfo(cachedResult.executable).isFile()) {
            return cachedResult;
        }
    }
    auto cacheAndReturn = [&](const PythonDiscoveryResult& found) {
        QMutexLocker lock(&cacheMutex);
        cachedDataPath = effectiveDataPath;
        cachedEnvOverride = envOverride;
        cachedResult = found;
        return found;
    };

    const QDir root(effectiveDataPath);

    QStringList candidates;
    auto addCandidate = [&](const QString& path) {
        const QString trimmed = path.trimmed();
        if (!trimmed.isEmpty() && !candidates.contains(trimmed, Qt::CaseInsensitive)) {
            candidates.append(trimmed);
        }
    };

    addCandidate(envOverride);

#ifdef Q_OS_WIN
    addCandidate(root.filePath(QStringLiteral("voice/runtime/python/python.exe")));

    // 1. Live Windows Registry PEP 514 (PythonCore) — works immediately even if Python was installed while AuraPet is running.
    collectRegistryPythonCandidates(HKEY_CURRENT_USER, KEY_WOW64_64KEY, candidates);
    collectRegistryPythonCandidates(HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY, candidates);
    collectRegistryPythonCandidates(HKEY_CURRENT_USER, KEY_WOW64_32KEY, candidates);
    collectRegistryPythonCandidates(HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY, candidates);

    // 2. Live Windows Registry PATH (HKCU + HKLM) — bypasses stale in-process PATH snapshot.
    for (const QString& dir : liveWindowsRegistryPathDirs()) {
        if (isWindowsStorePythonStub(dir)) {
            continue;
        }
        const QDir d(dir);
        addCandidate(d.filePath(QStringLiteral("python.exe")));
        addCandidate(d.filePath(QStringLiteral("python3.exe")));
    }

    // 3. Well-known Windows Python installation directories (3.12 > 3.11 > 3.13 > 3.10 > any Python3*).
    const QString localAppData = qEnvironmentVariable("LOCALAPPDATA");
    const QString programFiles = qEnvironmentVariable("ProgramFiles");
    const QString userProfile = qEnvironmentVariable("USERPROFILE");
    const QStringList searchBases = {
        localAppData.isEmpty() ? QString{} : QDir(localAppData).filePath(QStringLiteral("Programs/Python")),
        programFiles,
        QStringLiteral("C:/"),
    };
    const QStringList preferredFolders = {
        QStringLiteral("Python312"), QStringLiteral("Python311"),
        QStringLiteral("Python313"), QStringLiteral("Python310"),
        QStringLiteral("Python314"),
    };
    for (const QString& base : searchBases) {
        if (base.isEmpty()) continue;
        const QDir baseDir(base);
        for (const QString& folder : preferredFolders) {
            addCandidate(baseDir.filePath(folder + QStringLiteral("/python.exe")));
        }
        const auto others = baseDir.entryList({QStringLiteral("Python3*")}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed);
        for (const QString& folder : others) {
            addCandidate(baseDir.filePath(folder + QStringLiteral("/python.exe")));
        }
    }
    if (!localAppData.isEmpty()) {
        const QDir uvPyRoot(QDir(localAppData).filePath(QStringLiteral("uv/python")));
        if (uvPyRoot.exists()) {
            const auto uvDirs = uvPyRoot.entryList({QStringLiteral("cpython-3.*")}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed);
            for (const QString& d : uvDirs) {
                addCandidate(uvPyRoot.filePath(d + QStringLiteral("/python.exe")));
            }
        }
    }
    if (!userProfile.isEmpty()) {
        addCandidate(QDir(userProfile).filePath(QStringLiteral("miniconda3/python.exe")));
        addCandidate(QDir(userProfile).filePath(QStringLiteral("anaconda3/python.exe")));
        addCandidate(QDir(userProfile).filePath(QStringLiteral("scoop/apps/python/current/python.exe")));
    }

    // 4. Standard QStandardPaths lookup (still filtered against WindowsApps stubs in probePythonCandidate).
    addCandidate(QStandardPaths::findExecutable(QStringLiteral("python")));
    addCandidate(QStandardPaths::findExecutable(QStringLiteral("python3")));

    for (const QString& cand : std::as_const(candidates)) {
        PythonDiscoveryResult res;
        if (probePythonCandidate(cand, res)) {
            return cacheAndReturn(res);
        }
    }

    // 5. Fallback to Windows Python Launcher (py.exe) to resolve any registered Python 3 interpreter.
    QStringList pyLaunchers;
    if (!localAppData.isEmpty()) {
        pyLaunchers.append(QDir(localAppData).filePath(QStringLiteral("Programs/Python/Launcher/py.exe")));
    }
    pyLaunchers.append(QStringLiteral("C:/Windows/py.exe"));
    pyLaunchers.append(QStandardPaths::findExecutable(QStringLiteral("py")));
    for (const QString& launcher : std::as_const(pyLaunchers)) {
        const QString resolved = resolveViaPyLauncher(launcher);
        PythonDiscoveryResult res;
        if (probePythonCandidate(resolved, res)) {
            return cacheAndReturn(res);
        }
    }
#else
    addCandidate(root.filePath(QStringLiteral("voice/runtime/python/bin/python3.12")));
    addCandidate(QStringLiteral("/opt/homebrew/bin/python3.12"));
    addCandidate(QStringLiteral("/opt/homebrew/bin/python3.11"));
    addCandidate(QStringLiteral("/opt/homebrew/bin/python3.13"));
    addCandidate(QStringLiteral("/usr/local/bin/python3.12"));
    addCandidate(QStringLiteral("/usr/local/bin/python3.11"));
    addCandidate(QStringLiteral("/usr/local/bin/python3.13"));
    addCandidate(QStandardPaths::findExecutable(QStringLiteral("python3.12")));
    addCandidate(QStandardPaths::findExecutable(QStringLiteral("python3.11")));
    addCandidate(QStandardPaths::findExecutable(QStringLiteral("python3.13")));
    addCandidate(QStringLiteral("/opt/homebrew/bin/python3"));
    addCandidate(QStringLiteral("/usr/local/bin/python3"));
    addCandidate(QStandardPaths::findExecutable(QStringLiteral("python3")));

    for (const QString& cand : std::as_const(candidates)) {
        PythonDiscoveryResult res;
        if (probePythonCandidate(cand, res)) {
            return cacheAndReturn(res);
        }
    }
#endif

    return {};
}

QProcessEnvironment buildRefreshedPythonEnvironment(const QString& pythonExecutable)
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
#ifdef Q_OS_WIN
    QStringList pathDirs;
    if (!pythonExecutable.isEmpty()) {
        const QDir pyDir = QFileInfo(pythonExecutable).dir();
        pathDirs.append(QDir::toNativeSeparators(pyDir.absolutePath()));
        pathDirs.append(QDir::toNativeSeparators(pyDir.filePath(QStringLiteral("Scripts"))));
    }
    for (const QString& dir : liveWindowsRegistryPathDirs()) {
        const QString native = QDir::toNativeSeparators(dir);
        if (!pathDirs.contains(native, Qt::CaseInsensitive)) {
            pathDirs.append(native);
        }
    }
    env.insert(QStringLiteral("PATH"), pathDirs.join(u';'));
#elif defined(Q_OS_MACOS)
    const QString curPath = env.value(QStringLiteral("PATH"));
    env.insert(QStringLiteral("PATH"), QStringLiteral("/opt/homebrew/bin:/usr/local/bin:") + curPath);
#else
    Q_UNUSED(pythonExecutable);
#endif
    return env;
}

QString locateBundledVoiceScript(const QString& scriptName, const QString& dataPath)
{
    const QString effectiveDataPath = dataPath.isEmpty() ? SettingsStore::dataPath() : dataPath;
    const QDir appDir(QCoreApplication::applicationDirPath());
    const QDir dataDir(effectiveDataPath);
    const QStringList candidates = {
        appDir.filePath(QStringLiteral("../Resources/voice/") + scriptName),
        appDir.filePath(QStringLiteral("voice/") + scriptName),
        appDir.filePath(QStringLiteral("../voice/") + scriptName),
        dataDir.filePath(QStringLiteral("voice/") + scriptName),
        QDir::current().filePath(QStringLiteral("voice/") + scriptName),
    };
    for (const auto& p : candidates) {
        const QFileInfo info(p);
        if (info.isFile()) {
            return info.canonicalFilePath();
        }
    }
    // Guaranteed fallback: materialize from embedded Qt resource :/voice/<scriptName>
    QString extracted;
    if (materializeEmbeddedScript(scriptName, QDir(dataDir.filePath(QStringLiteral("voice"))), extracted)) {
        return extracted;
    }
    return {};
}

QString loadGptSovitsEndpoint(const QSettings& settings)
{
    return loadSpeechBackendEndpoint(settings, SpeechBackendId::GptSovits);
}

void saveGptSovitsEndpoint(QSettings& settings, const QString& endpoint)
{
    saveSpeechBackendEndpoint(settings, SpeechBackendId::GptSovits, endpoint);
}

GptSovitsRoleConfig loadGptSovitsRoleConfig(const QSettings& settings, const QString& roleId, const QString& language)
{
    GptSovitsRoleConfig cfg;
    if (roleId.isEmpty() || language.isEmpty()) {
        return cfg;
    }
    cfg.refAudioPath = settings.value(gsvRoleKey(roleId, language, QStringLiteral("refAudioPath"))).toString().trimmed();
    cfg.promptText = settings.value(gsvRoleKey(roleId, language, QStringLiteral("promptText"))).toString().trimmed();
    cfg.promptLang = settings.value(gsvRoleKey(roleId, language, QStringLiteral("promptLang")), language).toString().trimmed();
    if (cfg.promptLang.isEmpty()) {
        cfg.promptLang = language;
    }
    cfg.gptWeightsPath = settings.value(gsvRoleKey(roleId, language, QStringLiteral("gptWeightsPath"))).toString().trimmed();
    cfg.sovitsWeightsPath = settings.value(gsvRoleKey(roleId, language, QStringLiteral("sovitsWeightsPath"))).toString().trimmed();
    return cfg;
}

void saveGptSovitsRoleConfig(QSettings& settings, const QString& roleId, const QString& language,
                             const GptSovitsRoleConfig& config)
{
    if (roleId.isEmpty() || language.isEmpty()) {
        return;
    }
    const auto store = [&](const QString& field, const QString& val) {
        const QString key = gsvRoleKey(roleId, language, field);
        if (val.trimmed().isEmpty()) {
            settings.remove(key);
        } else {
            settings.setValue(key, val.trimmed());
        }
    };
    store(QStringLiteral("refAudioPath"), config.refAudioPath);
    store(QStringLiteral("promptText"), config.promptText);
    store(QStringLiteral("promptLang"), config.promptLang.isEmpty() ? language : config.promptLang);
    store(QStringLiteral("gptWeightsPath"), config.gptWeightsPath);
    store(QStringLiteral("sovitsWeightsPath"), config.sovitsWeightsPath);
}

GptSovitsTrainingConfig loadGptSovitsTrainingConfig(const QSettings& settings)
{
    GptSovitsTrainingConfig cfg;
    cfg.rootDir = settings.value(gsvTrainRootKey).toString().trimmed();
    cfg.variant = settings.value(gsvTrainVariantKey, QStringLiteral("v2ProPlus")).toString().trimmed();
    if (cfg.variant != QStringLiteral("v2Pro") && cfg.variant != QStringLiteral("v2ProPlus")) {
        cfg.variant = QStringLiteral("v2ProPlus");
    }
    cfg.device = settings.value(gsvTrainDeviceKey, QStringLiteral("auto")).toString().trimmed();
    if (cfg.device != QStringLiteral("auto") && cfg.device != QStringLiteral("cpu")) {
        cfg.device = QStringLiteral("auto");
    }
    cfg.gptEpochs = qBound(1, settings.value(gsvTrainGptEpochsKey, 15).toInt(), 50);
    cfg.sovitsEpochs = qBound(1, settings.value(gsvTrainSovitsEpochsKey, 8).toInt(), 25);
    return cfg;
}

void saveGptSovitsTrainingConfig(QSettings& settings, const GptSovitsTrainingConfig& config)
{
    settings.setValue(gsvTrainRootKey, config.rootDir.trimmed());
    settings.setValue(gsvTrainVariantKey, config.variant == QStringLiteral("v2Pro") ? QStringLiteral("v2Pro") : QStringLiteral("v2ProPlus"));
    settings.setValue(gsvTrainDeviceKey, config.device == QStringLiteral("cpu") ? QStringLiteral("cpu") : QStringLiteral("auto"));
    settings.setValue(gsvTrainGptEpochsKey, qBound(1, config.gptEpochs, 50));
    settings.setValue(gsvTrainSovitsEpochsKey, qBound(1, config.sovitsEpochs, 25));
    settings.sync();
}

bool isPrivateOrLoopbackHost(const QString& host)
{
    const QString lower = host.trimmed().toLower();
    if (lower == QStringLiteral("localhost") || lower == QStringLiteral("::1")) {
        return true;
    }
    QHostAddress addr;
    if (!addr.setAddress(lower)) {
        return lower.endsWith(QStringLiteral(".local")) || lower.endsWith(QStringLiteral(".ts.net"));
    }
    return addr.isLoopback() || addr.isPrivateUse() || addr.isLinkLocal();
}

QUrl normalizeGptSovitsBaseUrl(const QString& rawAddress)
{
    QString trimmed = rawAddress.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    if (!trimmed.contains(QStringLiteral("://"))) {
        trimmed = QStringLiteral("http://") + trimmed;
    }
    QUrl url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
        || url.hasQuery() || url.hasFragment()) {
        return {};
    }
    if (url.scheme() != QStringLiteral("http") && url.scheme() != QStringLiteral("https")) {
        return {};
    }
    if (url.scheme() == QStringLiteral("http") && !isPrivateOrLoopbackHost(url.host())) {
        return {};
    }
    if (url.host().compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0) {
        url.setHost(QStringLiteral("127.0.0.1"));
    }
    QString path = url.path();
    while (path.endsWith(u'/')) {
        path.chop(1);
    }
    if (path.endsWith(QStringLiteral("/tts"))) {
        path.chop(4);
    }
    url.setPath(path);
    return url;
}

QByteArray buildGptSovitsTtsPayload(const QString& text, const QString& textLang,
                                    const QString& refAudioPath, const QString& promptText,
                                    const QString& promptLang)
{
    const QString lang = textLang.isEmpty() ? QStringLiteral("zh") : textLang;
    QJsonObject obj{
        {QStringLiteral("text"), text},
        {QStringLiteral("text_lang"), lang},
        {QStringLiteral("ref_audio_path"), refAudioPath},
        {QStringLiteral("prompt_lang"), promptLang.isEmpty() ? lang : promptLang},
        {QStringLiteral("prompt_text"), promptText},
        {QStringLiteral("media_type"), QStringLiteral("wav")},
        {QStringLiteral("streaming_mode"), false},
        {QStringLiteral("text_split_method"), QStringLiteral("cut5")},
    };
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

QByteArray decodeWavToPcm24kMono(const QByteArray& wavBytes, QString* error)
{
    const auto fail = [&](const QString& msg) -> QByteArray {
        if (error) {
            *error = msg;
        }
        return {};
    };
    if (wavBytes.size() < 44 || wavBytes.left(4) != "RIFF" || wavBytes.mid(8, 4) != "WAVE") {
        return fail(QStringLiteral("返回的音频不是有效的 WAV 格式。"));
    }

    const auto* raw = reinterpret_cast<const unsigned char*>(wavBytes.constData());
    const qsizetype totalSize = wavBytes.size();
    quint16 audioFormat = 0;
    quint16 channels = 0;
    quint32 sampleRate = 0;
    quint16 bitsPerSample = 0;
    qsizetype dataOffset = -1;
    qsizetype dataSize = 0;

    qsizetype pos = 12;
    while (pos + 8 <= totalSize) {
        const QByteArray chunkId = wavBytes.mid(pos, 4);
        const quint32 chunkSize = readU32LE(raw + pos + 4);
        const qsizetype payloadPos = pos + 8;
        if (chunkId == "fmt " && chunkSize >= 16 && payloadPos + 16 <= totalSize) {
            audioFormat = readU16LE(raw + payloadPos);
            channels = readU16LE(raw + payloadPos + 2);
            sampleRate = readU32LE(raw + payloadPos + 4);
            bitsPerSample = readU16LE(raw + payloadPos + 14);
            if (audioFormat == 0xFFFE && chunkSize >= 40 && payloadPos + 26 <= totalSize) {
                audioFormat = readU16LE(raw + payloadPos + 24);
            }
        } else if (chunkId == "data") {
            dataOffset = payloadPos;
            const qsizetype available = totalSize - payloadPos;
            dataSize = (chunkSize == 0 || static_cast<qsizetype>(chunkSize) > available)
                ? available
                : static_cast<qsizetype>(chunkSize);
            break;
        }
        const qsizetype step = 8 + static_cast<qsizetype>(chunkSize) + (chunkSize & 1u);
        if (step <= 8 || pos + step > totalSize) {
            break;
        }
        pos += step;
    }

    if (dataOffset < 0 || dataSize <= 0 || channels == 0 || sampleRate == 0
        || (audioFormat != 1 && audioFormat != 3)) {
        return fail(QStringLiteral("无法解析 WAV 音频流头信息。"));
    }

    const int bytesPerSample = bitsPerSample / 8;
    const int frameBytes = bytesPerSample * static_cast<int>(channels);
    if (bytesPerSample <= 0 || frameBytes <= 0) {
        return fail(QStringLiteral("不支持的 WAV 采样位深。"));
    }
    const qsizetype frameCount = dataSize / frameBytes;
    if (frameCount <= 0) {
        return {};
    }

    std::vector<float> mono(static_cast<size_t>(frameCount), 0.0f);
    const unsigned char* dataPtr = raw + dataOffset;
    for (qsizetype i = 0; i < frameCount; ++i) {
        double sum = 0.0;
        const unsigned char* frame = dataPtr + i * frameBytes;
        for (int c = 0; c < channels; ++c) {
            const unsigned char* s = frame + c * bytesPerSample;
            double v = 0.0;
            if (audioFormat == 1 && bitsPerSample == 16) {
                v = static_cast<double>(static_cast<qint16>(readU16LE(s))) / 32768.0;
            } else if (audioFormat == 1 && bitsPerSample == 24) {
                qint32 sample = (static_cast<qint32>(s[0]) << 8)
                    | (static_cast<qint32>(s[1]) << 16)
                    | (static_cast<qint32>(s[2]) << 24);
                v = static_cast<double>(sample) / 2147483648.0;
            } else if (audioFormat == 1 && bitsPerSample == 32) {
                v = static_cast<double>(static_cast<qint32>(readU32LE(s))) / 2147483648.0;
            } else if (audioFormat == 1 && bitsPerSample == 8) {
                v = (static_cast<double>(s[0]) - 128.0) / 128.0;
            } else if (audioFormat == 3 && bitsPerSample == 32) {
                float f = 0.0f;
                std::memcpy(&f, s, sizeof(float));
                v = static_cast<double>(f);
            } else {
                return fail(QStringLiteral("不支持的 WAV 编码格式。"));
            }
            sum += v;
        }
        mono[static_cast<size_t>(i)] = static_cast<float>(sum / static_cast<double>(channels));
    }

    constexpr quint32 targetRate = 24000;
    const size_t outFrames = (sampleRate == targetRate)
        ? mono.size()
        : std::max<size_t>(1, static_cast<size_t>(std::llround(static_cast<double>(mono.size()) * targetRate / sampleRate)));

    QByteArray pcm(static_cast<qsizetype>(outFrames * 2), Qt::Uninitialized);
    auto* dst = reinterpret_cast<qint16*>(pcm.data());
    if (sampleRate == targetRate) {
        for (size_t i = 0; i < outFrames; ++i) {
            const double clamped = std::clamp(static_cast<double>(mono[i]), -1.0, 1.0);
            dst[i] = static_cast<qint16>(std::llround(clamped * 32767.0));
        }
    } else {
        const double ratio = static_cast<double>(sampleRate) / static_cast<double>(targetRate);
        const size_t maxIdx = mono.size() - 1;
        for (size_t i = 0; i < outFrames; ++i) {
            const double srcPos = static_cast<double>(i) * ratio;
            const size_t idx0 = std::min(maxIdx, static_cast<size_t>(srcPos));
            const size_t idx1 = std::min(maxIdx, idx0 + 1);
            const double frac = srcPos - static_cast<double>(idx0);
            const double sample = mono[idx0] * (1.0 - frac) + mono[idx1] * frac;
            const double clamped = std::clamp(sample, -1.0, 1.0);
            dst[i] = static_cast<qint16>(std::llround(clamped * 32767.0));
        }
    }
    return pcm;
}
