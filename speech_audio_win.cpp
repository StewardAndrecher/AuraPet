#include "speech_playback.h"

#include <QBuffer>
#include <QElapsedTimer>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QThread>
#include <QtEndian>

#include <atomic>
#include <deque>
#include <memory>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#endif

namespace {

#ifdef Q_OS_WIN
struct WaveChunk {
    WAVEHDR header{};
    QByteArray data;
    qint64 frames = 0;
};

// Dedicated serial audio thread worker so waveOutOpen/waveOutReset/waveOutClose
// never stall the foreground GUI/GIF animation thread on Windows audio drivers.
class WinPcmWorker : public QObject {
public:
    explicit WinPcmWorker(std::shared_ptr<std::atomic<qint64>> played,
                          std::shared_ptr<std::atomic<uint64_t>> generation,
                          std::shared_ptr<std::atomic<bool>> failed)
        : played_(std::move(played)), generation_(std::move(generation)), failed_(std::move(failed))
    {
    }

    ~WinPcmWorker() override
    {
        closeDevice();
    }

    void enqueueSamples(uint64_t gen, QByteArray samples)
    {
        if (generation_->load(std::memory_order_acquire) != gen || samples.isEmpty()) {
            return;
        }
        const qint64 frameCount = samples.size() / 2;
        if (frameCount <= 0) {
            return;
        }
        if (!handle_ && !openDevice()) {
            failed_->store(true, std::memory_order_release);
            return;
        }
        reapFinished();

        auto chunk = std::make_unique<WaveChunk>();
        chunk->data = std::move(samples);
        chunk->frames = frameCount;
        chunk->header.lpData = chunk->data.data();
        chunk->header.dwBufferLength = static_cast<DWORD>(chunk->data.size());
        chunk->header.dwUser = reinterpret_cast<DWORD_PTR>(this);

        if (waveOutPrepareHeader(handle_, &chunk->header, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            return;
        }
        if (waveOutWrite(handle_, &chunk->header, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            waveOutUnprepareHeader(handle_, &chunk->header, sizeof(WAVEHDR));
            return;
        }
        pending_.push_back(std::move(chunk));
    }

    void pollPlayed()
    {
        reapFinished();
    }

    void resetDevice(uint64_t targetGen)
    {
        Q_UNUSED(targetGen);
        closeDevice();
        played_->store(0, std::memory_order_relaxed);
    }

private:
    bool openDevice()
    {
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = 1;
        format.nSamplesPerSec = SpeechPlayback::sampleRate;
        format.wBitsPerSample = 16;
        format.nBlockAlign = format.nChannels * (format.wBitsPerSample / 8);
        format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
        return waveOutOpen(&handle_, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR;
    }

    void reapFinished()
    {
        while (!pending_.empty() && (pending_.front()->header.dwFlags & WHDR_DONE)) {
            auto chunk = std::move(pending_.front());
            pending_.pop_front();
            if (handle_ && (chunk->header.dwFlags & WHDR_PREPARED)) {
                waveOutUnprepareHeader(handle_, &chunk->header, sizeof(WAVEHDR));
            }
            played_->fetch_add(chunk->frames, std::memory_order_relaxed);
        }
    }

    void closeDevice()
    {
        if (handle_) {
            waveOutReset(handle_);
            for (auto& chunk : pending_) {
                if (chunk->header.dwFlags & WHDR_PREPARED) {
                    waveOutUnprepareHeader(handle_, &chunk->header, sizeof(WAVEHDR));
                }
            }
            pending_.clear();
            waveOutClose(handle_);
            handle_ = nullptr;
        }
    }

    HWAVEOUT handle_ = nullptr;
    std::deque<std::unique_ptr<WaveChunk>> pending_;
    std::shared_ptr<std::atomic<qint64>> played_;
    std::shared_ptr<std::atomic<uint64_t>> generation_;
    std::shared_ptr<std::atomic<bool>> failed_;
};

class WinPcmOutput : public PcmOutput {
public:
    WinPcmOutput()
        : thread_(std::make_unique<QThread>()),
          worker_(new WinPcmWorker(played_, generation_, failed_))
    {
        thread_->setObjectName(QStringLiteral("AuraPetWinPcm"));
        worker_->moveToThread(thread_.get());
        QObject::connect(thread_.get(), &QThread::finished, worker_, &QObject::deleteLater);
        thread_->start();
    }

    bool append(const QByteArray& samples) override
    {
        if (failed_->load(std::memory_order_acquire)) {
            return false;
        }
        if (samples.isEmpty()) {
            return true;
        }
        const uint64_t gen = generation_->load(std::memory_order_acquire);
        QMetaObject::invokeMethod(worker_, [w = worker_, gen, data = samples]() mutable {
            w->enqueueSamples(gen, std::move(data));
        }, Qt::QueuedConnection);
        return true;
    }

    qint64 playedFrames() const override
    {
        if (worker_ && thread_ && thread_->isRunning()) {
            QMetaObject::invokeMethod(worker_, [w = worker_] { w->pollPlayed(); }, Qt::QueuedConnection);
        }
        return played_->load(std::memory_order_relaxed);
    }

    void reset() override
    {
        const uint64_t nextGen = generation_->fetch_add(1, std::memory_order_acq_rel) + 1;
        played_->store(0, std::memory_order_relaxed);
        failed_->store(false, std::memory_order_release);
        if (worker_ && thread_ && thread_->isRunning()) {
            QMetaObject::invokeMethod(worker_, [w = worker_, nextGen] {
                w->resetDevice(nextGen);
            }, Qt::QueuedConnection);
        }
    }

    ~WinPcmOutput() override
    {
        generation_->fetch_add(1, std::memory_order_acq_rel);
        if (thread_ && thread_->isRunning()) {
            QMetaObject::invokeMethod(worker_, [w = worker_] {
                w->resetDevice(0);
            }, Qt::BlockingQueuedConnection);
            thread_->quit();
            thread_->wait(1500);
        }
    }

private:
    std::shared_ptr<std::atomic<qint64>> played_ = std::make_shared<std::atomic<qint64>>(0);
    std::shared_ptr<std::atomic<uint64_t>> generation_ = std::make_shared<std::atomic<uint64_t>>(0);
    std::shared_ptr<std::atomic<bool>> failed_ = std::make_shared<std::atomic<bool>>(false);
    std::unique_ptr<QThread> thread_;
    WinPcmWorker* worker_ = nullptr;
};

class WinRecordingOutput : public RecordingOutput {
public:
    bool play(const QByteArray& bytes) override
    {
        reset();
        if (bytes.size() < 44 || !bytes.startsWith("RIFF") || bytes.mid(8, 4) != "WAVE") {
            return false;
        }
        // Parse WAV fmt and data chunks to estimate duration for caption sync
        int offset = 12;
        quint32 byteRate = 0;
        quint32 dataBytes = 0;
        while (offset + 8 <= bytes.size()) {
            const QByteArray chunkId = bytes.mid(offset, 4);
            const quint32 chunkSize = qFromLittleEndian<quint32>(bytes.constData() + offset + 4);
            offset += 8;
            if (offset + static_cast<qint64>(chunkSize) > bytes.size()) {
                break;
            }
            if (chunkId == "fmt " && chunkSize >= 16) {
                byteRate = qFromLittleEndian<quint32>(bytes.constData() + offset + 8);
            } else if (chunkId == "data") {
                dataBytes = chunkSize;
                break;
            }
            offset += static_cast<int>(chunkSize + (chunkSize & 1U));
        }
        durationMs_ = (byteRate > 0 && dataBytes > 0)
            ? qMax<qint64>(200, static_cast<qint64>(dataBytes) * 1000 / byteRate)
            : 1500;
        buffer_ = bytes;
        if (!PlaySoundA(buffer_.constData(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT)) {
            buffer_.clear();
            return false;
        }
        playing_ = true;
        clock_.start();
        return true;
    }

    bool active() const override
    {
        if (!playing_) {
            return false;
        }
        if (clock_.elapsed() >= durationMs_) {
            const_cast<WinRecordingOutput*>(this)->playing_ = false;
            return false;
        }
        return true;
    }

    qreal progress() const override
    {
        if (!playing_ || durationMs_ <= 0) {
            return 0.0;
        }
        return qBound(0.0, static_cast<qreal>(clock_.elapsed()) / static_cast<qreal>(durationMs_), 1.0);
    }

    void reset() override
    {
        if (playing_) {
            PlaySoundA(nullptr, nullptr, SND_ASYNC);
            playing_ = false;
        }
        buffer_.clear();
        durationMs_ = 0;
    }

    ~WinRecordingOutput() override { reset(); }

private:
    QByteArray buffer_;
    QElapsedTimer clock_;
    qint64 durationMs_ = 0;
    bool playing_ = false;
};

// 100% asynchronous non-blocking Windows System.Speech wrapper (never blocks UI with waitForStarted/waitForFinished).
class WinSystemSpeech : public SystemSpeechOutput {
public:
    bool speak(const QString& text, const QString& language) override
    {
        reset();
        if (text.trimmed().isEmpty()) {
            return false;
        }
        textLength_ = text.size();
        estimatedMs_ = qBound<qint64>(qint64(800), qint64(textLength_) * 170, qint64(30000));
        const QString culture = (language == QStringLiteral("ja")) ? QStringLiteral("ja-JP") : QStringLiteral("zh-CN");
        const QString script = QStringLiteral(
            "Add-Type -AssemblyName System.Speech;"
            "$s = New-Object System.Speech.Synthesis.SpeechSynthesizer;"
            "$v = $s.GetInstalledVoices() | Where-Object { $_.VoiceInfo.Culture.Name -like '%1*' } | Select-Object -First 1;"
            "if ($v) { $s.SelectVoice($v.VoiceInfo.Name) };"
            "$t = [Console]::In.ReadToEnd();"
            "$s.Speak($t);").arg(culture);

        auto* proc = new QProcess;
        process_ = proc;
        activeFlag_->store(true, std::memory_order_release);
        const QByteArray payload = text.toUtf8();
        const auto flagPtr = activeFlag_;

        QObject::connect(proc, &QProcess::started, proc, [proc, payload] {
            proc->write(payload);
            proc->closeWriteChannel();
        });
        QObject::connect(proc, &QProcess::errorOccurred, proc, [proc, flagPtr](QProcess::ProcessError) {
            flagPtr->store(false, std::memory_order_release);
            proc->deleteLater();
        });
        QObject::connect(proc, &QProcess::finished, proc, [proc, flagPtr](int, QProcess::ExitStatus) {
            flagPtr->store(false, std::memory_order_release);
            proc->deleteLater();
        });

        proc->start(QStringLiteral("powershell.exe"),
                    {QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"),
                     QStringLiteral("-WindowStyle"), QStringLiteral("Hidden"),
                     QStringLiteral("-Command"), script});
        clock_.start();
        return true;
    }

    bool active() const override
    {
        return activeFlag_->load(std::memory_order_acquire)
            && process_ && process_->state() != QProcess::NotRunning;
    }

    std::optional<Range> spokenRange() const override
    {
        if (!active() || textLength_ <= 0 || estimatedMs_ <= 0) {
            return std::nullopt;
        }
        const qreal frac = qBound(0.0, static_cast<qreal>(clock_.elapsed()) / static_cast<qreal>(estimatedMs_), 0.95);
        const qsizetype count = qMax<qsizetype>(1, qRound(frac * textLength_));
        return Range{0, qMin(count, textLength_)};
    }

    void reset() override
    {
        activeFlag_->store(false, std::memory_order_release);
        if (process_) {
            QProcess* proc = process_.data();
            process_.clear();
            if (proc->state() != QProcess::NotRunning) {
                proc->kill();
            } else {
                proc->deleteLater();
            }
        }
        textLength_ = 0;
        estimatedMs_ = 0;
    }

    ~WinSystemSpeech() override
    {
        reset();
    }

private:
    QPointer<QProcess> process_;
    std::shared_ptr<std::atomic<bool>> activeFlag_ = std::make_shared<std::atomic<bool>>(false);
    QElapsedTimer clock_;
    qsizetype textLength_ = 0;
    qint64 estimatedMs_ = 0;
};
#else
class NullPcmOutput : public PcmOutput {
public:
    bool append(const QByteArray&) override { return false; }
    qint64 playedFrames() const override { return 0; }
    void reset() override {}
};

class NullSystemSpeech : public SystemSpeechOutput {
public:
    bool speak(const QString&, const QString&) override { return false; }
    bool active() const override { return false; }
    std::optional<Range> spokenRange() const override { return std::nullopt; }
    void reset() override {}
};

class NullRecordingOutput : public RecordingOutput {
public:
    bool play(const QByteArray&) override { return false; }
    bool active() const override { return false; }
    qreal progress() const override { return 0.0; }
    void reset() override {}
};
#endif

}

std::unique_ptr<PcmOutput> makePcmOutput()
{
#ifdef Q_OS_WIN
    return std::make_unique<WinPcmOutput>();
#else
    return std::make_unique<NullPcmOutput>();
#endif
}

std::unique_ptr<SystemSpeechOutput> makeSystemSpeechOutput()
{
#ifdef Q_OS_WIN
    return std::make_unique<WinSystemSpeech>();
#else
    return std::make_unique<NullSystemSpeech>();
#endif
}

std::unique_ptr<RecordingOutput> makeRecordingOutput()
{
#ifdef Q_OS_WIN
    return std::make_unique<WinRecordingOutput>();
#else
    return std::make_unique<NullRecordingOutput>();
#endif
}
