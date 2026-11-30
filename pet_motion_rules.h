#pragma once

#include <QPointF>
#include <QRandomGenerator>
#include <QRectF>
#include <QSizeF>

#include <array>
#include <optional>

enum class MotionState { Idle, Wander, Explore, Follow, Flee, Rest, EdgePlay, Observe };
enum class Kibble { None, Slow, High };
enum class CompanionMode { Auto, Play, Daily, Focus };
enum class EffectiveRhythm { Play, Daily, Focus };
enum class FocusMotionPolicy { GentleMicroMove, CompletelyStill };

struct ActivityRates {
    double recovery = 5.5;
    double consumption = 5;
};

struct RhythmProfile {
    double recovery = 5.5;
    double consumption = 5.0;
    double speedScale = 0.90;
    double idleMin = 2.2;
    double idleMax = 5.5;
    double restMin = 3.5;
    double restMax = 7.0;
    double maxStillSeconds = 26.0;
    double exploreMinDist = 80.0;
    double exploreMaxDist = 250.0;
    double wideChance = 0.14;
    double anchorRadius = 0.0;
    double moveWeightBias = -0.08;
    bool allowFollow = true;
    bool allowFlee = false;
    bool allowEdgePlay = true;
    int proactiveMinSec = 720;
    int proactiveMaxSec = 1200;
    double proactiveMinActivity = 40.0;
    double proactiveActivityCost = 6.0;
};

struct RhythmContext {
    CompanionMode userMode = CompanionMode::Auto;
    bool focusTimerActive = false;
    bool breakTimerActive = false;
    bool doNotDisturb = false;
    bool appActive = false;
    bool recentInteraction = false;
    bool externalFullScreen = false;
};

constexpr EffectiveRhythm resolveEffectiveRhythm(const RhythmContext& ctx)
{
    if (ctx.doNotDisturb || ctx.focusTimerActive) {
        return EffectiveRhythm::Focus;
    }
    if (ctx.breakTimerActive) {
        return EffectiveRhythm::Daily;
    }
    switch (ctx.userMode) {
    case CompanionMode::Play: return EffectiveRhythm::Play;
    case CompanionMode::Daily: return EffectiveRhythm::Daily;
    case CompanionMode::Focus: return EffectiveRhythm::Focus;
    case CompanionMode::Auto:
        if (ctx.externalFullScreen) {
            return EffectiveRhythm::Focus;
        }
        if (ctx.appActive || ctx.recentInteraction) {
            return EffectiveRhythm::Play;
        }
        return EffectiveRhythm::Daily;
    }
    return EffectiveRhythm::Daily;
}

struct BehaviorTuning {
    double activityRecoveryRate = 1.0;      // 0.2 ~ 3.0
    double activityConsumptionRate = 1.0;   // 0.2 ~ 3.0
    double restThreshold = 25.0;            // 10 ~ 50 (%)

    double moveSpeedScale = 1.0;            // 0.4 ~ 2.0
    double moveFrequencyScale = 1.0;        // 0.3 ~ 2.5
    double exploreRangeScale = 1.0;         // 0.4 ~ 2.0
    bool allowCursorFollow = true;
    bool allowCursorFlee = true;

    bool proactiveSpeechEnabled = true;
    int dailySpeechMinMin = 6;              // 1 ~ 60
    int dailySpeechMaxMin = 12;             // 2 ~ 120
    int playSpeechMinMin = 2;               // 1 ~ 30
    int playSpeechMaxMin = 5;               // 2 ~ 60
    double speechMinActivity = 35.0;        // 0 ~ 80 (%)

    int flockLeaderIntervalSec = 22;        // 8 ~ 120
    int multiPetBanterCooldownMin = 15;     // 3 ~ 60
};

constexpr RhythmProfile rhythmProfile(EffectiveRhythm rhythm)
{
    switch (rhythm) {
    case EffectiveRhythm::Play:
        return {
            1.8, 2.6, 1.12,
            2.2, 5.5, 4.0, 8.0, 18.0,
            110.0, 340.0, 0.28, 0.0, 0.36,
            true, true, true,
            120, 300, 35.0, 6.0
        };
    case EffectiveRhythm::Daily:
        return {
            1.2, 2.4, 0.85,
            6.0, 15.0, 10.0, 20.0, 42.0,
            75.0, 230.0, 0.14, 0.0, -0.10,
            true, false, true,
            360, 720, 35.0, 5.0
        };
    case EffectiveRhythm::Focus:
        return {
            0.8, 3.2, 0.42,
            18.0, 38.0, 24.0, 45.0, 95.0,
            28.0, 78.0, 0.0, 90.0, -0.82,
            false, false, false,
            0, 0, 100.0, 0.0
        };
    }
    return {};
}

RhythmProfile applyBehaviorTuning(EffectiveRhythm rhythm, const BehaviorTuning& tuning);

constexpr ActivityRates kibbleRates(Kibble kibble)
{
    switch (kibble) {
    case Kibble::Slow: return {0.8, 3.2};
    case Kibble::High: return {1.8, 2.6};
    case Kibble::None: return {1.2, 2.4};
    }
    return {};
}

struct MotionSpace {
    QRectF bounds;  // Legal top-left positions for the pet window.
    QSizeF petSize;
    std::optional<QPointF> cursor;
};

class PetMotionRules {
public:
    explicit PetMotionRules(QRandomGenerator& random);
    void resumeAt(QPointF position, double idleSeconds = 0.8);
    void interacted(bool dragged);
    void setDestination(QPointF position, QPointF destination, double speedScale = 1.0, bool allowOffscreen = false);
    void cancelDestination();
    bool hasDestination() const { return destination_.has_value(); }
    void setKibble(Kibble kibble);
    void setRhythm(EffectiveRhythm rhythm);
    EffectiveRhythm rhythm() const { return rhythm_; }
    void setTuning(const BehaviorTuning& tuning);
    const BehaviorTuning& tuning() const { return tuning_; }
    void setAnchor(QPointF anchor);
    void setActivity(double value);
    double adjustActivity(double change);
    void recoverActivity(double seconds);
    void advance(double seconds, const MotionSpace& space);

    QPointF position() const { return position_; }
    QPointF velocity() const { return velocity_; }
    MotionState state() const { return state_; }
    double activity() const { return activity_; }

private:
    double range(double low, double high);
    void sampleCursor(const MotionSpace& space, double dt);
    void decide(const MotionSpace& space);
    void enter(MotionState state, const MotionSpace& space);
    QPointF explorationTarget(const QRectF& bounds, bool wide);
    QPointF edgeTarget(const QRectF& bounds);
    QPointF desiredVelocity(const MotionSpace& space);
    void steer(QPointF desired, double acceleration, double dt, double customSmoothing = 0.18);
    void advanceToDestination(const MotionSpace& space, double dt);

    QRandomGenerator& random_;
    MotionState state_ = MotionState::Idle;
    QPointF position_;
    QPointF anchor_;
    bool hasAnchor_ = false;
    QPointF velocity_;
    QPointF target_;
    std::optional<QPointF> destination_;
    double destinationSpeedScale_ = 1.0;
    bool destinationAllowOffscreen_ = false;
    QPointF lastTravelPoint_;
    std::optional<QPointF> previousCursor_;
    QPointF mouseVelocity_;
    std::array<double, 8> cooldown_{};
    double now_ = 0;
    double until_ = 0;
    double decideAt_ = 0;
    double turnAt_ = 0;
    double wideAt_ = 0;
    double restAt_ = 0;
    double lastTravel_ = 0;
    double movingFor_ = 0;
    double startledUntil_ = 0;
    double dragUntil_ = 0;
    double wanderAngle_ = 0;
    double wanderSpeed_ = 0;
    double activity_ = 78;
    EffectiveRhythm rhythm_ = EffectiveRhythm::Daily;
    BehaviorTuning tuning_;
    RhythmProfile profile_ = rhythmProfile(EffectiveRhythm::Daily);
    double curiosity_ = 0;
};
