#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QProcessEnvironment>
#include <QSettings>
#include <QString>
#include <QStringList>
#include <QUrl>

// Extensible local/system TTS playback backend registry.
// Add future engines (e.g. IndexTTS2, CosyVoice3) here without rewriting SpeechPlayback.
enum class SpeechBackendId {
    QwenLocal = 0,
    GptSovits = 1,
    SystemVoice = 2,
};

struct SpeechBackendVariant {
    QString id;
    QString label;
};

struct SpeechBackendDescriptor {
    SpeechBackendId id;
    QString key;
    QString displayName;
    QString summary;
    QString defaultEndpoint;
    bool isLocalManaged = false;
    int defaultPort = 0;
    QString estimatedDownloadSize;
    QString setupScriptName;
    QString healthPath;
    QList<SpeechBackendVariant> variants;
};

struct LocalTtsInstallInfo {
    SpeechBackendId backend = SpeechBackendId::QwenLocal;
    bool managedSupported = false;
    bool installed = false;
    bool externallyManaged = false; // e.g. macOS LaunchAgent com.aurapet.qwen-tts
    QString installDir;
    QString resolvedRoot;
    QString variant;
    QString statusText;
};

struct PythonDiscoveryResult {
    QString executable;
    QString versionText;
    int major = 0;
    int minor = 0;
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
const SpeechBackendDescriptor* findSpeechBackend(SpeechBackendId id);
const QList<TrainingBackendDescriptor>& availableTrainingBackends();

SpeechBackendId loadSpeechBackend(const QSettings& settings);
void saveSpeechBackend(QSettings& settings, SpeechBackendId backend);

TrainingBackendId loadTrainingBackend(const QSettings& settings);
void saveTrainingBackend(QSettings& settings, TrainingBackendId backend);

// Unified endpoint settings & normalization for all speech backends.
QString loadSpeechBackendEndpoint(const QSettings& settings, SpeechBackendId backend);
void saveSpeechBackendEndpoint(QSettings& settings, SpeechBackendId backend, const QString& endpoint);
QUrl normalizeSpeechBackendUrl(SpeechBackendId backend, const QString& rawAddress);

// Unified local TTS installation directory & detection across all local backends.
QString managedLocalTtsInstallDir(SpeechBackendId backend);
LocalTtsInstallInfo detectLocalTtsInstallation(SpeechBackendId backend);

// Cross-platform Python 3 discovery (reads live Windows Registry PATH & PEP 514 PythonCore
// so installing Python while AuraPet is running is detected immediately without restarting).
PythonDiscoveryResult findSystemPython3(const QString& dataPath = {});
QProcessEnvironment buildRefreshedPythonEnvironment(const QString& pythonExecutable = {});
QString locateBundledVoiceScript(const QString& scriptName, const QString& dataPath = {});

// Backward-compatible GPT-SoVITS helpers.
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
