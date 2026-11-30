#include "speech_playback.h"

#include <QtEndian>

#import <AVFoundation/AVFoundation.h>

#include <atomic>

@interface GifPetSpeechDelegate : NSObject <AVSpeechSynthesizerDelegate>
@property(nonatomic, strong) AVSpeechUtterance* utterance;
@property(nonatomic) NSRange spokenRange;
@property(nonatomic) std::shared_ptr<std::atomic<bool>> activeFlag;
@property(nonatomic) std::shared_ptr<std::atomic<uint64_t>> generation;
@property(nonatomic) uint64_t expectedGeneration;
@property(nonatomic) std::shared_ptr<std::atomic<qint64>> rangeStart;
@property(nonatomic) std::shared_ptr<std::atomic<qint64>> rangeLength;
@end

@implementation GifPetSpeechDelegate
- (void)clearUtterance:(AVSpeechUtterance*)utterance
{
    (void)utterance;
    if (self.generation && self.generation->load(std::memory_order_acquire) == self.expectedGeneration
        && self.activeFlag) {
        self.activeFlag->store(false, std::memory_order_release);
    }
}

- (void)speechSynthesizer:(AVSpeechSynthesizer*)synthesizer didFinishSpeechUtterance:(AVSpeechUtterance*)utterance
{
    (void)synthesizer;
    [self clearUtterance:utterance];
}

- (void)speechSynthesizer:(AVSpeechSynthesizer*)synthesizer willSpeakRangeOfSpeechString:(NSRange)characterRange
                utterance:(AVSpeechUtterance*)utterance
{
    (void)synthesizer;
    (void)utterance;
    if (self.generation && self.generation->load(std::memory_order_acquire) == self.expectedGeneration) {
        if (self.rangeStart) {
            self.rangeStart->store(static_cast<qint64>(characterRange.location), std::memory_order_release);
        }
        if (self.rangeLength) {
            self.rangeLength->store(static_cast<qint64>(characterRange.length), std::memory_order_release);
        }
    }
}

- (void)speechSynthesizer:(AVSpeechSynthesizer*)synthesizer didCancelSpeechUtterance:(AVSpeechUtterance*)utterance
{
    (void)synthesizer;
    [self clearUtterance:utterance];
}
@end

@interface AuraRecordingDelegate : NSObject <AVAudioPlayerDelegate>
@property(nonatomic) std::shared_ptr<std::atomic<bool>> activeFlag;
@property(nonatomic) std::shared_ptr<std::atomic<uint64_t>> generation;
@property(nonatomic) uint64_t expectedGeneration;
@end

@implementation AuraRecordingDelegate
- (void)audioPlayerDidFinishPlaying:(AVAudioPlayer*)player successfully:(BOOL)flag
{
    (void)player;
    (void)flag;
    if (self.generation && self.generation->load(std::memory_order_acquire) == self.expectedGeneration
        && self.activeFlag) {
        self.activeFlag->store(false, std::memory_order_release);
    }
}

- (void)audioPlayerDecodeErrorDidOccur:(AVAudioPlayer*)player error:(NSError*)error
{
    (void)player;
    (void)error;
    if (self.generation && self.generation->load(std::memory_order_acquire) == self.expectedGeneration
        && self.activeFlag) {
        self.activeFlag->store(false, std::memory_order_release);
    }
}
@end

namespace {
class MacRecordingOutput : public RecordingOutput {
public:
    MacRecordingOutput()
        : queue_(dispatch_queue_create("com.aurapet.recording", DISPATCH_QUEUE_SERIAL))
    {
    }

    bool play(const QByteArray& bytes) override
    {
        if (bytes.isEmpty()) {
            reset();
            return false;
        }
        const uint64_t gen = generation_->fetch_add(1, std::memory_order_acq_rel) + 1;
        active_->store(true, std::memory_order_release);
        startTimeSec_.store(0.0, std::memory_order_release);
        durationSec_.store(0.0, std::memory_order_release);

        auto* data = [NSData dataWithBytes:bytes.constData() length:static_cast<NSUInteger>(bytes.size())];
        const auto activePtr = active_;
        const auto genPtr = generation_;
        dispatch_async(queue_, ^{
            if (genPtr->load(std::memory_order_acquire) != gen) {
                return;
            }
            if (player_) {
                player_.delegate = nil;
                [player_ stop];
                player_ = nil;
            }
            delegate_ = nil;
            NSError* error = nil;
            AVAudioPlayer* nextPlayer = [[AVAudioPlayer alloc] initWithData:data error:&error];
            if (!nextPlayer || genPtr->load(std::memory_order_acquire) != gen) {
                if (genPtr->load(std::memory_order_acquire) == gen) {
                    activePtr->store(false, std::memory_order_release);
                }
                return;
            }
            AuraRecordingDelegate* del = [[AuraRecordingDelegate alloc] init];
            del.activeFlag = activePtr;
            del.generation = genPtr;
            del.expectedGeneration = gen;
            nextPlayer.delegate = del;
            durationSec_.store(nextPlayer.duration, std::memory_order_release);
            startTimeSec_.store(CFAbsoluteTimeGetCurrent(), std::memory_order_release);
            if (![nextPlayer play]) {
                nextPlayer.delegate = nil;
                if (genPtr->load(std::memory_order_acquire) == gen) {
                    activePtr->store(false, std::memory_order_release);
                }
                return;
            }
            player_ = nextPlayer;
            delegate_ = del;
        });
        return true;
    }

    bool active() const override
    {
        return active_->load(std::memory_order_acquire);
    }

    qreal progress() const override
    {
        const double dur = durationSec_.load(std::memory_order_acquire);
        const double start = startTimeSec_.load(std::memory_order_acquire);
        if (dur <= 0.0 || start <= 0.0) {
            return 0.0;
        }
        const double elapsed = CFAbsoluteTimeGetCurrent() - start;
        return qBound(0.0, elapsed / dur, 1.0);
    }

    void reset() override
    {
        generation_->fetch_add(1, std::memory_order_acq_rel);
        active_->store(false, std::memory_order_release);
        startTimeSec_.store(0.0, std::memory_order_release);
        durationSec_.store(0.0, std::memory_order_release);
        dispatch_async(queue_, ^{
            if (player_) {
                player_.delegate = nil;
                [player_ stop];
                player_ = nil;
            }
            delegate_ = nil;
        });
    }

    ~MacRecordingOutput() override
    {
        generation_->fetch_add(1, std::memory_order_acq_rel);
        active_->store(false, std::memory_order_release);
        dispatch_sync(queue_, ^{
            if (player_) {
                player_.delegate = nil;
                [player_ stop];
                player_ = nil;
            }
            delegate_ = nil;
        });
    }

private:
    dispatch_queue_t queue_ = nullptr;
    AVAudioPlayer* player_ = nil;
    AuraRecordingDelegate* delegate_ = nil;
    std::shared_ptr<std::atomic<bool>> active_ = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<uint64_t>> generation_ = std::make_shared<std::atomic<uint64_t>>(0);
    std::atomic<double> startTimeSec_{0.0};
    std::atomic<double> durationSec_{0.0};
};

class MacPcmOutput : public PcmOutput {
public:
    MacPcmOutput()
        : queue_(dispatch_queue_create("com.aurapet.pcm", DISPATCH_QUEUE_SERIAL))
    {
    }

    bool append(const QByteArray& samples) override
    {
        if (engineFailed_.load(std::memory_order_acquire)) {
            return false;
        }
        const auto count = static_cast<AVAudioFrameCount>(samples.size() / 2);
        if (count == 0) {
            return true;
        }
        const uint64_t gen = generation_.load(std::memory_order_acquire);
        const auto progress = played_;
        QByteArray copy = samples;
        dispatch_async(queue_, ^{
            if (generation_.load(std::memory_order_acquire) != gen) {
                return;
            }
            if ((!engine_ || !engine_.isRunning) && !startEngineOnQueue()) {
                engineFailed_.store(true, std::memory_order_release);
                return;
            }
            auto* buffer = [[AVAudioPCMBuffer alloc] initWithPCMFormat:format_ frameCapacity:count];
            if (!buffer) {
                return;
            }
            buffer.frameLength = count;
            auto* output = buffer.floatChannelData[0];
            for (AVAudioFrameCount i = 0; i < count; ++i) {
                output[i] = qFromLittleEndian<qint16>(copy.constData() + 2 * i) / 32768.0f;
            }
            [player_ scheduleBuffer:buffer completionCallbackType:AVAudioPlayerNodeCompletionDataPlayedBack
                  completionHandler:^(AVAudioPlayerNodeCompletionCallbackType) {
                      progress->fetch_add(count, std::memory_order_relaxed);
                  }];
            if (!player_.isPlaying) {
                [player_ play];
            }
        });
        return true;
    }

    qint64 playedFrames() const override
    {
        return played_->load(std::memory_order_relaxed);
    }

    void reset() override
    {
        generation_.fetch_add(1, std::memory_order_acq_rel);
        engineFailed_.store(false, std::memory_order_release);
        played_ = std::make_shared<std::atomic<qint64>>(0);
        dispatch_async(queue_, ^{
            stopEngineOnQueue();
        });
    }

    ~MacPcmOutput() override
    {
        generation_.fetch_add(1, std::memory_order_acq_rel);
        dispatch_sync(queue_, ^{
            stopEngineOnQueue();
        });
    }

private:
    void stopEngineOnQueue()
    {
        if (player_) {
            [player_ stop];
            [engine_ stop];
            [engine_ detachNode:player_];
        }
        player_ = nil;
        engine_ = nil;
        format_ = nil;
    }

    bool startEngineOnQueue()
    {
        stopEngineOnQueue();
        engine_ = [[AVAudioEngine alloc] init];
        player_ = [[AVAudioPlayerNode alloc] init];
        format_ = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:SpeechPlayback::sampleRate channels:1];
        [engine_ attachNode:player_];
        [engine_ connect:player_ to:engine_.mainMixerNode format:format_];
        NSError* error = nil;
        if (![engine_ startAndReturnError:&error]) {
            stopEngineOnQueue();
            return false;
        }
        return true;
    }

    dispatch_queue_t queue_ = nullptr;
    AVAudioEngine* engine_ = nil;
    AVAudioPlayerNode* player_ = nil;
    AVAudioFormat* format_ = nil;
    std::shared_ptr<std::atomic<qint64>> played_ = std::make_shared<std::atomic<qint64>>(0);
    std::atomic<uint64_t> generation_{0};
    std::atomic<bool> engineFailed_{false};
};

class MacSystemSpeech : public SystemSpeechOutput {
public:
    MacSystemSpeech()
        : queue_(dispatch_queue_create("com.aurapet.sysvoice", DISPATCH_QUEUE_SERIAL))
    {
    }

    bool speak(const QString& text, const QString& language) override
    {
        if (text.isEmpty()) {
            return false;
        }
        const uint64_t gen = generation_->fetch_add(1, std::memory_order_acq_rel) + 1;
        active_->store(true, std::memory_order_release);
        rangeStart_->store(-1, std::memory_order_release);
        rangeLength_->store(0, std::memory_order_release);

        NSString* nsText = text.toNSString();
        NSString* locale = language == QStringLiteral("ja") ? @"ja-JP" : @"zh-CN";
        const auto activePtr = active_;
        const auto genPtr = generation_;
        const auto startPtr = rangeStart_;
        const auto lenPtr = rangeLength_;
        dispatch_async(queue_, ^{
            if (genPtr->load(std::memory_order_acquire) != gen) {
                return;
            }
            auto* voice = [AVSpeechSynthesisVoice voiceWithLanguage:locale];
            if (!voice) {
                if (genPtr->load(std::memory_order_acquire) == gen) {
                    activePtr->store(false, std::memory_order_release);
                }
                return;
            }
            if (!synthesizer_) {
                synthesizer_ = [[AVSpeechSynthesizer alloc] init];
                delegate_ = [[GifPetSpeechDelegate alloc] init];
                synthesizer_.delegate = delegate_;
            }
            if (genPtr->load(std::memory_order_acquire) != gen) {
                return;
            }
            [synthesizer_ stopSpeakingAtBoundary:AVSpeechBoundaryImmediate];
            auto* utterance = [AVSpeechUtterance speechUtteranceWithString:nsText];
            utterance.voice = voice;
            utterance.rate = AVSpeechUtteranceDefaultSpeechRate;
            delegate_.spokenRange = NSMakeRange(NSNotFound, 0);
            delegate_.utterance = utterance;
            delegate_.activeFlag = activePtr;
            delegate_.generation = genPtr;
            delegate_.expectedGeneration = gen;
            delegate_.rangeStart = startPtr;
            delegate_.rangeLength = lenPtr;
            [synthesizer_ speakUtterance:utterance];
        });
        return true;
    }

    bool active() const override
    {
        return active_->load(std::memory_order_acquire);
    }

    std::optional<Range> spokenRange() const override
    {
        if (!active()) {
            return std::nullopt;
        }
        const qint64 start = rangeStart_->load(std::memory_order_acquire);
        const qint64 length = rangeLength_->load(std::memory_order_acquire);
        if (start < 0 || length <= 0) {
            return std::nullopt;
        }
        return Range{static_cast<qsizetype>(start), static_cast<qsizetype>(length)};
    }

    void reset() override
    {
        generation_->fetch_add(1, std::memory_order_acq_rel);
        active_->store(false, std::memory_order_release);
        rangeStart_->store(-1, std::memory_order_release);
        rangeLength_->store(0, std::memory_order_release);
        dispatch_async(queue_, ^{
            if (delegate_) {
                delegate_.utterance = nil;
            }
            if (synthesizer_) {
                [synthesizer_ stopSpeakingAtBoundary:AVSpeechBoundaryImmediate];
            }
        });
    }

    ~MacSystemSpeech() override
    {
        generation_->fetch_add(1, std::memory_order_acq_rel);
        active_->store(false, std::memory_order_release);
        dispatch_sync(queue_, ^{
            if (delegate_) {
                delegate_.utterance = nil;
            }
            if (synthesizer_) {
                [synthesizer_ stopSpeakingAtBoundary:AVSpeechBoundaryImmediate];
                synthesizer_.delegate = nil;
            }
            synthesizer_ = nil;
            delegate_ = nil;
        });
    }

private:
    dispatch_queue_t queue_ = nullptr;
    AVSpeechSynthesizer* synthesizer_ = nil;
    GifPetSpeechDelegate* delegate_ = nil;
    std::shared_ptr<std::atomic<bool>> active_ = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<uint64_t>> generation_ = std::make_shared<std::atomic<uint64_t>>(0);
    std::shared_ptr<std::atomic<qint64>> rangeStart_ = std::make_shared<std::atomic<qint64>>(-1);
    std::shared_ptr<std::atomic<qint64>> rangeLength_ = std::make_shared<std::atomic<qint64>>(0);
};
}

std::unique_ptr<PcmOutput> makePcmOutput()
{
    return std::make_unique<MacPcmOutput>();
}

std::unique_ptr<SystemSpeechOutput> makeSystemSpeechOutput()
{
    return std::make_unique<MacSystemSpeech>();
}

std::unique_ptr<RecordingOutput> makeRecordingOutput()
{
    return std::make_unique<MacRecordingOutput>();
}
