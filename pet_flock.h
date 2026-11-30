#pragma once

#include "pet_motion_rules.h"

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QPointF>
#include <QRandomGenerator>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QStringList>

#include <array>
#include <optional>
#include <vector>

enum class PetPersonalityPreset {
    Calm = 0,     // 冷静克制（如凯尔希）
    Lively = 1,   // 活泼粘人
    Casual = 2,   // 随和日常（默认）
    Curious = 3   // 好奇探索
};

inline constexpr std::array<PetPersonalityPreset, 4> petPersonalityPresets{
    PetPersonalityPreset::Calm,
    PetPersonalityPreset::Lively,
    PetPersonalityPreset::Casual,
    PetPersonalityPreset::Curious,
};

struct PetPersonalityTraits {
    double personalSpacePx = 120.0;
    double sociability = 0.55;
    double initiative = 0.50;
    double curiosity = 0.55;
    double laziness = 0.45;
};

constexpr PetPersonalityTraits personalityTraits(PetPersonalityPreset preset)
{
    switch (preset) {
    case PetPersonalityPreset::Calm:
        return {170.0, 0.25, 0.20, 0.35, 0.65};
    case PetPersonalityPreset::Lively:
        return {85.0, 0.88, 0.80, 0.85, 0.20};
    case PetPersonalityPreset::Casual:
        return {120.0, 0.55, 0.50, 0.55, 0.45};
    case PetPersonalityPreset::Curious:
        return {110.0, 0.60, 0.70, 0.92, 0.30};
    }
    return {};
}

QString personalityName(PetPersonalityPreset preset);
QString personalityDescription(PetPersonalityPreset preset);
QString encodePersonality(PetPersonalityPreset preset);
std::optional<PetPersonalityPreset> decodePersonality(const QString& raw);
PetPersonalityPreset inferPersonalityPreset(const QString& roleName, const QJsonObject& card);

// Schmitt-Trigger hysteresis filter for smooth directional orientation near zero velocity.
class FacingHysteresis {
public:
    explicit FacingHysteresis(double enterThreshold = 18.0, double exitThreshold = 8.0, double minHoldSeconds = 0.45);

    int update(double vx, double dtSeconds);
    int direction() const { return direction_; }
    void reset(int dir = 1);

private:
    double enterThreshold_;
    double exitThreshold_;
    double minHoldSeconds_;
    int direction_ = 1;
    double holdElapsed_ = 1.0;
};

enum class AdKind {
    UserTreat,
    UserChat,
    PetNap,
    LeaderMigrate,
    PassByGreet,
    Banter
};

struct BehaviorAd {
    QString id;
    AdKind kind = AdKind::UserTreat;
    QString sourceRoleId;
    QPointF position;
    double radius = 260.0;
    int maxSlots = 2;
    QStringList claimers;
    qint64 expiresAtMs = 0;
    QString payload;
};

struct PetSlotRecord {
    QString roleId;
    QPointF currentCenter;
    QPointF reservedCenter;
    QSizeF size;
    double personalSpacePx = 120.0;
    PetPersonalityPreset personality = PetPersonalityPreset::Casual;
    EffectiveRhythm rhythm = EffectiveRhythm::Daily;
    double activity = 78.0;
    bool busy = false;
    bool roaming = true;
};

struct PassByPair {
    QString firstRoleId;
    QString secondRoleId;
    double distance = 0.0;
};

struct SocialUtilityInput {
    PetPersonalityPreset personality = PetPersonalityPreset::Casual;
    EffectiveRhythm rhythm = EffectiveRhythm::Daily;
    double activity = 78.0;
    double distanceToTarget = 0.0;
    AdKind adKind = AdKind::LeaderMigrate;
    bool busy = false;
};

double scoreSocialUtility(const SocialUtilityInput& input);

class DesktopSpatialPlanner {
public:
    static double influenceWeight(const QRectF& bounds, const QPointF& topLeft, const QSizeF& petSize,
                                  const QList<QRectF>& exclusionRects);

    static QPointF sampleInfluenceSlot(const QRectF& bounds, const QSizeF& petSize,
                                       const QHash<QString, PetSlotRecord>& slotsMap,
                                       const QList<QRectF>& exclusionRects,
                                       const QString& selfRoleId, double selfPersonalSpace,
                                       QRandomGenerator& rng);

    static QPointF sampleCompanionSlot(const QRectF& bounds, const QSizeF& petSize,
                                       const QPointF& anchorCenter, double preferredDistance,
                                       const QHash<QString, PetSlotRecord>& slotsMap,
                                       const QList<QRectF>& exclusionRects,
                                       const QString& selfRoleId, double selfPersonalSpace,
                                       QRandomGenerator& rng);

    static QPointF computeSoftSeparation(const QPointF& selfCenter, double selfPersonalSpace,
                                         const QHash<QString, PetSlotRecord>& slotsMap,
                                         const QList<QRectF>& exclusionRects,
                                         const QString& selfRoleId);
};

class PetBlackboard {
public:
    void upsertSlot(const PetSlotRecord& record);
    void removeSlot(const QString& roleId);
    void setReservedCenter(const QString& roleId, const QPointF& center);
    const QHash<QString, PetSlotRecord>& slotsMap() const { return slots_; }

    void setExclusionRects(const QList<QRectF>& rects);
    const QList<QRectF>& exclusionRects() const { return exclusionRects_; }

    void setActiveSpeaker(const QString& roleId);
    QString activeSpeaker() const { return activeSpeakerId_; }

    // Emergent leadership token passing
    bool tryClaimLeader(const QString& roleId, const QPointF& anchor, qint64 nowMs, qint64 ttlMs);
    void releaseLeader(const QString& roleId);
    QString currentLeader(qint64 nowMs) const;
    QPointF groupAnchor() const { return groupAnchor_; }

    // Smart Object behavior advertisements
    void publishAd(const BehaviorAd& ad);
    void pruneExpired(qint64 nowMs);
    std::optional<BehaviorAd> claimBestAd(const QString& roleId, qint64 nowMs, QRandomGenerator& rng);

    // Pass-by proximity detection with per-pair cooldown
    QList<PassByPair> detectPassByPairs(qint64 nowMs, qint64 pairCooldownMs = 28000);

private:
    QHash<QString, PetSlotRecord> slots_;
    QList<QRectF> exclusionRects_;
    QList<BehaviorAd> ads_;
    QHash<QString, qint64> passByCooldowns_;
    QString leaderId_;
    QPointF groupAnchor_;
    qint64 leaderExpiresAtMs_ = 0;
    QString activeSpeakerId_;
};
