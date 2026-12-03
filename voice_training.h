#pragma once

#include "voice_backends.h"

#include <QObject>
#include <QProcess>
#include <QString>

class RoleLibrary;
class QWidget;

enum class AsrEngine {
    SenseVoiceOnnx = 0,
    FasterWhisperTurbo = 1,
    CloudApi = 2,
};

struct AsrConfig {
    AsrEngine engine = AsrEngine::SenseVoiceOnnx;
    bool onlyMissing = true;
    bool useChatApi = true;
    QString customApiUrl;
    QString cloudModel = QStringLiteral("whisper-1");
    QString whisperModel = QStringLiteral("large-v3-turbo");
};

class VoiceTraining : public QObject {
    Q_OBJECT
public:
    explicit VoiceTraining(const QString& dataPath);
    ~VoiceTraining() override;
    bool start(const QString& roleId, QString& error);
    bool start(const QString& roleId, TrainingBackendId backend, const GptSovitsTrainingConfig& gsvConfig, QString& error);
    void cancel();
    bool running() const;
    QString roleId() const { return roleId_; }
    TrainingBackendId activeBackend() const { return activeBackend_; }
    QString output() const { return output_; }
    QString folderFor(const QString& roleId) const;
    QString logFor(const QString& roleId) const;

    bool startTranscription(const QString& roleId, const AsrConfig& config,
                            const QString& resolvedApiUrl, const QString& apiKey, QString& error);
    void cancelTranscription();
    bool transcribing() const;
    QString transcriptionRoleId() const { return asrRoleId_; }
    QString transcriptionOutput() const { return asrOutput_; }

    bool isLocalAsrEngineInstalled(AsrEngine engine,
                                   const QString& whisperModel = QStringLiteral("large-v3-turbo")) const;
    bool startAsrInstall(const QString& roleId, const AsrConfig& config, QString& error);
    void cancelAsrInstall();
    bool installingAsr() const;
    AsrEngine installingAsrEngine() const { return asrInstallEngine_; }

signals:
    void changed();
    void trainingFinished(bool ok, const QString& roleId, TrainingBackendId backend, const QString& jobFolder);
    void transcriptionFinished(bool ok, const QString& roleId, const QString& resultPath);
    void asrInstallFinished(bool ok, AsrEngine engine);

private:
    void readOutput();
    void readAsrOutput();

    QString dataPath_;
    QString roleId_;
    QString folder_;
    QString output_;
    TrainingBackendId activeBackend_ = TrainingBackendId::QwenMlxLora;
    QProcess process_;
    bool stopping_ = false;

    QString asrRoleId_;
    QString asrOutput_;
    QString asrResultPath_;
    QProcess asrProcess_;
    bool asrStopping_ = false;
    bool asrInstallMode_ = false;
    AsrEngine asrInstallEngine_ = AsrEngine::SenseVoiceOnnx;
};

#include <functional>

void showRoleCard(QWidget& parent, RoleLibrary& library, const QString& roleId, VoiceTraining& training,
                  std::function<void()> onRoleChanged = {});
