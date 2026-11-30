#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QSettings>
#include <QString>
#include <QUrl>

// Extensible local/system TTS playback backend registry.
// Add future engines (e.g. IndexTTS2, CosyVoice3) here without rewriting SpeechPlayback.
enum class SpeechBackendId {
    QwenLocal = 0,
    GptSovits = 1,
    SystemVoice = 2,
};

struct SpeechBackendDescriptor {
    SpeechBackendId id;
    QString key;
    QString displayName;
    QString summary;
    QString defaultEndpoint;
};

// Extensible voice training backend registry.
enum class TrainingBackendId {
    QwenMlxLora = 0,
    GptSovitsV2Pro = 1,
};

struct TrainingBackendDescriptor {
    TrainingBackendId id;
    QString key;
    QString displayName;
    QString summary;
};

struct GptSovitsRoleConfig {
    QString refAudioPath;
    QString promptText;
    QString promptLang;
    QString gptWeightsPath;
    QString sovitsWeightsPath;
};

struct GptSovitsTrainingConfig {
    QString rootDir;
    QString variant = QStringLiteral("v2ProPlus"); // "v2ProPlus" or "v2Pro"
    QString device = QStringLiteral("auto");       // "auto" or "cpu"
    int gptEpochs = 15;
    int sovitsEpochs = 8;
};

const QList<SpeechBackendDescriptor>& availableSpeechBackends();
const QList<TrainingBackendDescriptor>& availableTrainingBackends();

SpeechBackendId loadSpeechBackend(const QSettings& settings);
void saveSpeechBackend(QSettings& settings, SpeechBackendId backend);

TrainingBackendId loadTrainingBackend(const QSettings& settings);
void saveTrainingBackend(QSettings& settings, TrainingBackendId backend);

QString loadGptSovitsEndpoint(const QSettings& settings);
void saveGptSovitsEndpoint(QSettings& settings, const QString& endpoint);

GptSovitsRoleConfig loadGptSovitsRoleConfig(const QSettings& settings, const QString& roleId, const QString& language);
void saveGptSovitsRoleConfig(QSettings& settings, const QString& roleId, const QString& language,
                             const GptSovitsRoleConfig& config);

GptSovitsTrainingConfig loadGptSovitsTrainingConfig(const QSettings& settings);
void saveGptSovitsTrainingConfig(QSettings& settings, const GptSovitsTrainingConfig& config);

// Normalizes a GPT-SoVITS api_v2.py base URL (allows loopback and private LAN/Tailscale HTTP, or HTTPS).
QUrl normalizeGptSovitsBaseUrl(const QString& rawAddress);
bool isPrivateOrLoopbackHost(const QString& host);

// Builds a GPT-SoVITS api_v2.py POST /tts JSON payload.
QByteArray buildGptSovitsTtsPayload(const QString& text, const QString& textLang,
                                    const QString& refAudioPath, const QString& promptText,
                                    const QString& promptLang);

// Decodes any standard RIFF/WAVE payload (16/24/32-bit PCM or IEEE float, any sample rate/channels)
// into 24000 Hz 16-bit signed little-endian mono PCM ready for AuraPet's PcmOutput.
QByteArray decodeWavToPcm24kMono(const QByteArray& wavBytes, QString* error = nullptr);
