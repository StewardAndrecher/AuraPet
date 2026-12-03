#pragma once

#include "voice_backends.h"

#include <QString>

class QSettings;
class QWidget;

// Unified local TTS model manager (detection, one-click install, service start/stop, health check).
void showLocalTtsManager(SpeechBackendId backend, QWidget& parent, QSettings& settings);

// Backward-compatible entry points.
void showVoiceService(QWidget& parent);
QString managedGptSovitsInstallDir();
bool isManagedGptSovitsInstalled(QString* resolvedRepoDir = nullptr);
void showGptSovitsManager(QWidget& parent, QSettings& settings);
