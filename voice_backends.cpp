#include "voice_backends.h"

#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace {
const QString speechBackendKey = QStringLiteral("speech/backend");
const QString legacySystemVoiceKey = QStringLiteral("speech/useSystemVoice");
const QString legacyOldEngineKey = QStringLiteral("speech/engine");
const QString gptSovitsEndpointKey = QStringLiteral("speech/gptsovits/endpoint");
const QString defaultGptSovitsEndpoint = QStringLiteral("http") + QStringLiteral("://127.0.0.1:9880");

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
}

const QList<SpeechBackendDescriptor>& availableSpeechBackends()
{
    static const QList<SpeechBackendDescriptor> backends = {
        {
            SpeechBackendId::QwenLocal,
            QStringLiteral("qwen_local"),
            QStringLiteral("Qwen3-TTS 本地语音服务（流式 PCM，中/日/英）"),
            QStringLiteral("调用本机或兼容的 Qwen3-TTS /v1/audio/speech 服务，支持角色参考音实时流式朗读。"),
            QStringLiteral("http://localhost:17860/v1/audio/speech"),
        },
        {
            SpeechBackendId::GptSovits,
            QStringLiteral("gpt_sovits"),
            QStringLiteral("GPT-SoVITS v2Pro / v2ProPlus（api_v2 本地/局域网服务）"),
            QStringLiteral("连接 GPT-SoVITS api_v2.py（默认端口 9880），支持 3–10 秒参考音与按角色自动切换微调权重。"),
            defaultGptSovitsEndpoint,
        },
        {
            SpeechBackendId::SystemVoice,
            QStringLiteral("system_voice"),
            QStringLiteral("系统原生发音（零显存占用）"),
            QStringLiteral("直接调用操作系统自带的语音合成引擎，无需启动本地模型服务。"),
            {},
        },
    };
    return backends;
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

QString loadGptSovitsEndpoint(const QSettings& settings)
{
    const QString saved = settings.value(gptSovitsEndpointKey, defaultGptSovitsEndpoint).toString().trimmed();
    return saved.isEmpty() ? defaultGptSovitsEndpoint : saved;
}

void saveGptSovitsEndpoint(QSettings& settings, const QString& endpoint)
{
    const QString trimmed = endpoint.trimmed();
    settings.setValue(gptSovitsEndpointKey, trimmed.isEmpty() ? defaultGptSovitsEndpoint : trimmed);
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
