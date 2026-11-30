#include "pet_flock.h"

#include <QJsonArray>
#include <QtMath>

#include <algorithm>
#include <cmath>

namespace {
double distanceBetween(const QPointF& a, const QPointF& b)
{
    const double dx = a.x() - b.x();
    const double dy = a.y() - b.y();
    return std::hypot(dx, dy);
}

double logisticCurve(double x, double midpoint, double steepness)
{
    return 1.0 / (1.0 + std::exp(-steepness * (x - midpoint)));
}

QPointF clampTopLeft(const QRectF& bounds, const QPointF& p)
{
    return {qBound(bounds.left(), p.x(), bounds.right()),
            qBound(bounds.top(), p.y(), bounds.bottom())};
}
}

QString personalityName(PetPersonalityPreset preset)
{
    switch (preset) {
    case PetPersonalityPreset::Calm: return QStringLiteral("冷静克制");
    case PetPersonalityPreset::Lively: return QStringLiteral("活泼粘人");
    case PetPersonalityPreset::Casual: return QStringLiteral("随和日常");
    case PetPersonalityPreset::Curious: return QStringLiteral("好奇探索");
    }
    return QStringLiteral("随和日常");
}

QString personalityDescription(PetPersonalityPreset preset)
{
    switch (preset) {
    case PetPersonalityPreset::Calm:
        return QStringLiteral("保持舒适的个人距离，擦肩微点头，较少主动凑热闹（适合理智克制型角色）");
    case PetPersonalityPreset::Lively:
        return QStringLiteral("爱领队结伴散步，同伴互动时容易凑近贴贴与围观");
    case PetPersonalityPreset::Casual:
        return QStringLiteral("松弛自然，顺路打招呼、偶尔结伴巡游");
    case PetPersonalityPreset::Curious:
        return QStringLiteral("机敏好奇，爱探索屏幕边缘并对他宠动静反应敏锐");
    }
    return {};
}

QString encodePersonality(PetPersonalityPreset preset)
{
    switch (preset) {
    case PetPersonalityPreset::Calm: return QStringLiteral("calm");
    case PetPersonalityPreset::Lively: return QStringLiteral("lively");
    case PetPersonalityPreset::Casual: return QStringLiteral("casual");
    case PetPersonalityPreset::Curious: return QStringLiteral("curious");
    }
    return QStringLiteral("casual");
}

std::optional<PetPersonalityPreset> decodePersonality(const QString& raw)
{
    const QString v = raw.trimmed().toLower();
    if (v == QStringLiteral("calm")) return PetPersonalityPreset::Calm;
    if (v == QStringLiteral("lively")) return PetPersonalityPreset::Lively;
    if (v == QStringLiteral("casual")) return PetPersonalityPreset::Casual;
    if (v == QStringLiteral("curious")) return PetPersonalityPreset::Curious;
    return std::nullopt;
}

PetPersonalityPreset inferPersonalityPreset(const QString& roleName, const QJsonObject& card)
{
    QString corpus = roleName + u' ' + card.value(QStringLiteral("identityAndStance")).toString();
    for (const auto& line : card.value(QStringLiteral("corePrompt")).toArray()) {
        corpus += u' ' + line.toString();
    }
    if (corpus.contains(QStringLiteral("冷静")) || corpus.contains(QStringLiteral("克制"))
        || corpus.contains(QStringLiteral("凯尔希")) || corpus.contains(QStringLiteral("理性"))) {
        return PetPersonalityPreset::Calm;
    }
    if (corpus.contains(QStringLiteral("活泼")) || corpus.contains(QStringLiteral("粘人"))
        || corpus.contains(QStringLiteral("元气")) || corpus.contains(QStringLiteral("热情"))) {
        return PetPersonalityPreset::Lively;
    }
    if (corpus.contains(QStringLiteral("好奇")) || corpus.contains(QStringLiteral("探索"))
        || corpus.contains(QStringLiteral("调皮")) || corpus.contains(QStringLiteral("机敏"))) {
        return PetPersonalityPreset::Curious;
    }
    return PetPersonalityPreset::Casual;
}

FacingHysteresis::FacingHysteresis(double enterThreshold, double exitThreshold, double minHoldSeconds)
    : enterThreshold_(enterThreshold), exitThreshold_(exitThreshold), minHoldSeconds_(minHoldSeconds)
{
}

int FacingHysteresis::update(double vx, double dtSeconds)
{
    holdElapsed_ += qMax(0.0, dtSeconds);
    if (std::abs(vx) < exitThreshold_) {
        return direction_;
    }
    if (holdElapsed_ < minHoldSeconds_) {
        return direction_;
    }
    if (vx >= enterThreshold_ && direction_ != 1) {
        direction_ = 1;
        holdElapsed_ = 0.0;
    } else if (vx <= -enterThreshold_ && direction_ != -1) {
        direction_ = -1;
        holdElapsed_ = 0.0;
    }
    return direction_;
}

void FacingHysteresis::reset(int dir)
{
    direction_ = dir >= 0 ? 1 : -1;
    holdElapsed_ = minHoldSeconds_;
}

double scoreSocialUtility(const SocialUtilityInput& input)
{
    if (input.busy || input.rhythm == EffectiveRhythm::Focus) {
        return 0.0;
    }
    const auto traits = personalityTraits(input.personality);
    const double energyFactor = qBound(0.0, input.activity / 100.0, 1.0);
    const double tiredCurve = std::pow(1.0 - energyFactor, 2.0); // Exponential urge to rest when tired

    double score = 0.0;
    switch (input.adKind) {
    case AdKind::LeaderMigrate: {
        // S-curve: stronger desire to follow when moderately far, suppressed when tired
        const double distSignal = logisticCurve(input.distanceToTarget, 220.0, 0.008);
        score = traits.sociability * (0.45 + 0.55 * distSignal) * (0.35 + 0.65 * energyFactor);
        break;
    }
    case AdKind::UserTreat:
    case AdKind::UserChat: {
        const double proximity = 1.0 - logisticCurve(input.distanceToTarget, 480.0, 0.005);
        score = (0.55 * traits.curiosity + 0.45 * traits.sociability) * (0.35 + 0.65 * proximity)
              * (0.4 + 0.6 * energyFactor);
        break;
    }
    case AdKind::PetNap: {
        score = (0.55 * tiredCurve + 0.45 * traits.laziness) * (0.4 + 0.6 * traits.sociability);
        break;
    }
    case AdKind::PassByGreet: {
        score = 0.35 + 0.65 * (0.5 * traits.sociability + 0.5 * traits.curiosity);
        break;
    }
    case AdKind::Banter: {
        score = (0.5 * traits.sociability + 0.5 * traits.initiative) * energyFactor;
        break;
    }
    }
    if (input.rhythm == EffectiveRhythm::Play) {
        score = qMin(1.0, score * 1.15);
    }
    return qBound(0.0, score, 1.0);
}

double DesktopSpatialPlanner::influenceWeight(const QRectF& bounds, const QPointF& topLeft, const QSizeF& petSize,
                                              const QList<QRectF>& exclusionRects)
{
    const QRectF petRect(topLeft, petSize);
    for (const QRectF& excluded : exclusionRects) {
        if (petRect.intersects(excluded.adjusted(-12, -12, 12, 12))) {
            return 0.0;
        }
    }
    const double w = qMax(1.0, bounds.width());
    const double h = qMax(1.0, bounds.height());
    const double nx = qBound(0.0, (topLeft.x() - bounds.left()) / w, 1.0);
    const double ny = qBound(0.0, (topLeft.y() - bounds.top()) / h, 1.0);

    // High weight along bottom ledge and left/right edges; low weight in center workspace
    const double edgeX = qMax(1.0 - nx / 0.22, (nx - 0.78) / 0.22);
    const double bottomEdge = (ny - 0.70) / 0.30;
    const double edgeBoost = qBound(0.0, qMax(edgeX, bottomEdge), 1.0);
    return 0.20 + 0.80 * edgeBoost;
}

QPointF DesktopSpatialPlanner::sampleInfluenceSlot(const QRectF& bounds, const QSizeF& petSize,
                                                   const QHash<QString, PetSlotRecord>& slotsMap,
                                                   const QList<QRectF>& exclusionRects,
                                                   const QString& selfRoleId, double selfPersonalSpace,
                                                   QRandomGenerator& rng)
{
    if (bounds.width() <= 1.0 && bounds.height() <= 1.0) {
        return bounds.topLeft();
    }
    const QPointF half(petSize.width() / 2.0, petSize.height() / 2.0);
    QPointF bestTopLeft = bounds.topLeft();
    double bestScore = -1e9;

    for (int attempt = 0; attempt < 14; ++attempt) {
        const QPointF candidate(bounds.left() + rng.generateDouble() * bounds.width(),
                                bounds.top() + rng.generateDouble() * bounds.height());
        const double weight = influenceWeight(bounds, candidate, petSize, exclusionRects);
        if (weight <= 0.0) {
            continue;
        }
        const QPointF center = candidate + half;
        bool violatesPoisson = false;
        double minClearance = 1e6;
        for (auto it = slotsMap.constBegin(); it != slotsMap.constEnd(); ++it) {
            if (it.key() == selfRoleId) {
                continue;
            }
            const double req = 0.5 * (selfPersonalSpace + it.value().personalSpacePx);
            const double dCur = distanceBetween(center, it.value().currentCenter);
            const double dRes = distanceBetween(center, it.value().reservedCenter);
            const double d = qMin(dCur, dRes);
            minClearance = qMin(minClearance, d - req);
            if (d < req) {
                violatesPoisson = true;
            }
        }
        // Importance acceptance: accept immediately if Poisson-valid and passes weighted coin flip
        const double candidateScore = weight * 100.0 + qMin(minClearance, 220.0);
        if (!violatesPoisson && rng.generateDouble() <= weight) {
            return clampTopLeft(bounds, candidate);
        }
        if (candidateScore > bestScore) {
            bestScore = candidateScore;
            bestTopLeft = candidate;
        }
    }
    return clampTopLeft(bounds, bestTopLeft);
}

QPointF DesktopSpatialPlanner::sampleCompanionSlot(const QRectF& bounds, const QSizeF& petSize,
                                                   const QPointF& anchorCenter, double preferredDistance,
                                                   const QHash<QString, PetSlotRecord>& slotsMap,
                                                   const QList<QRectF>& exclusionRects,
                                                   const QString& selfRoleId, double selfPersonalSpace,
                                                   QRandomGenerator& rng)
{
    const QPointF half(petSize.width() / 2.0, petSize.height() / 2.0);
    QPointF bestTopLeft = clampTopLeft(bounds, anchorCenter - half);
    double bestScore = -1e9;

    for (int attempt = 0; attempt < 12; ++attempt) {
        const double angle = rng.generateDouble() * 6.283185307179586;
        const double dist = preferredDistance * (0.85 + rng.generateDouble() * 0.45);
        const QPointF desiredCenter(anchorCenter.x() + std::cos(angle) * dist,
                                    anchorCenter.y() + std::sin(angle) * dist * 0.55);
        const QPointF candidate = clampTopLeft(bounds, desiredCenter - half);
        const double weight = influenceWeight(bounds, candidate, petSize, exclusionRects);
        if (weight <= 0.0) {
            continue;
        }
        const QPointF center = candidate + half;
        bool violates = false;
        double minClearance = 1e6;
        for (auto it = slotsMap.constBegin(); it != slotsMap.constEnd(); ++it) {
            if (it.key() == selfRoleId) {
                continue;
            }
            const double req = 0.5 * (selfPersonalSpace + it.value().personalSpacePx);
            const double d = qMin(distanceBetween(center, it.value().currentCenter),
                                  distanceBetween(center, it.value().reservedCenter));
            minClearance = qMin(minClearance, d - req);
            if (d < req) {
                violates = true;
            }
        }
        if (!violates) {
            return candidate;
        }
        const double score = minClearance + weight * 40.0;
        if (score > bestScore) {
            bestScore = score;
            bestTopLeft = candidate;
        }
    }
    return bestTopLeft;
}

QPointF DesktopSpatialPlanner::computeSoftSeparation(const QPointF& selfCenter, double selfPersonalSpace,
                                                     const QHash<QString, PetSlotRecord>& slotsMap,
                                                     const QList<QRectF>& exclusionRects,
                                                     const QString& selfRoleId)
{
    QPointF steer(0.0, 0.0);
    for (auto it = slotsMap.constBegin(); it != slotsMap.constEnd(); ++it) {
        if (it.key() == selfRoleId) {
            continue;
        }
        const double req = 0.5 * (selfPersonalSpace + it.value().personalSpacePx);
        const QPointF delta = selfCenter - it.value().currentCenter;
        const double d = std::hypot(delta.x(), delta.y());
        if (d > 0.5 && d < req) {
            const double ratio = (req - d) / req;
            steer += (delta / d) * (ratio * 58.0);
        }
    }
    for (const QRectF& ex : exclusionRects) {
        const QRectF padded = ex.adjusted(-28, -28, 28, 28);
        if (padded.contains(selfCenter)) {
            const QPointF delta = selfCenter - padded.center();
            const double d = qMax(1.0, std::hypot(delta.x(), delta.y()));
            steer += (delta / d) * 65.0;
        }
    }
    return steer;
}

void PetBlackboard::upsertSlot(const PetSlotRecord& record)
{
    if (record.roleId.isEmpty()) {
        return;
    }
    auto it = slots_.find(record.roleId);
    if (it != slots_.end()) {
        QPointF prevReserved = it->reservedCenter;
        *it = record;
        if (record.reservedCenter.isNull()) {
            it->reservedCenter = prevReserved.isNull() ? record.currentCenter : prevReserved;
        }
    } else {
        PetSlotRecord copy = record;
        if (copy.reservedCenter.isNull()) {
            copy.reservedCenter = copy.currentCenter;
        }
        slots_.insert(record.roleId, copy);
    }
}

void PetBlackboard::removeSlot(const QString& roleId)
{
    slots_.remove(roleId);
    if (leaderId_ == roleId) {
        leaderId_.clear();
        leaderExpiresAtMs_ = 0;
    }
    if (activeSpeakerId_ == roleId) {
        activeSpeakerId_.clear();
    }
}

void PetBlackboard::setReservedCenter(const QString& roleId, const QPointF& center)
{
    auto it = slots_.find(roleId);
    if (it != slots_.end()) {
        it->reservedCenter = center;
    }
}

void PetBlackboard::setExclusionRects(const QList<QRectF>& rects)
{
    exclusionRects_ = rects;
}

void PetBlackboard::setActiveSpeaker(const QString& roleId)
{
    activeSpeakerId_ = roleId;
}

bool PetBlackboard::tryClaimLeader(const QString& roleId, const QPointF& anchor, qint64 nowMs, qint64 ttlMs)
{
    if (roleId.isEmpty()) {
        return false;
    }
    if (!leaderId_.isEmpty() && leaderId_ != roleId && nowMs < leaderExpiresAtMs_) {
        return false;
    }
    leaderId_ = roleId;
    groupAnchor_ = anchor;
    leaderExpiresAtMs_ = nowMs + ttlMs;
    return true;
}

void PetBlackboard::releaseLeader(const QString& roleId)
{
    if (leaderId_ == roleId) {
        leaderId_.clear();
        leaderExpiresAtMs_ = 0;
    }
}

QString PetBlackboard::currentLeader(qint64 nowMs) const
{
    if (!leaderId_.isEmpty() && nowMs < leaderExpiresAtMs_ && slots_.contains(leaderId_)) {
        return leaderId_;
    }
    return {};
}

void PetBlackboard::publishAd(const BehaviorAd& ad)
{
    for (auto& existing : ads_) {
        if (existing.id == ad.id) {
            existing = ad;
            return;
        }
    }
    ads_.append(ad);
}

void PetBlackboard::pruneExpired(qint64 nowMs)
{
    ads_.removeIf([nowMs](const BehaviorAd& ad) { return ad.expiresAtMs <= nowMs; });
    if (!leaderId_.isEmpty() && nowMs >= leaderExpiresAtMs_) {
        leaderId_.clear();
        leaderExpiresAtMs_ = 0;
    }
}

std::optional<BehaviorAd> PetBlackboard::claimBestAd(const QString& roleId, qint64 nowMs, QRandomGenerator& rng)
{
    pruneExpired(nowMs);
    const auto selfIt = slots_.constFind(roleId);
    if (selfIt == slots_.constEnd() || selfIt->busy || selfIt->rhythm == EffectiveRhythm::Focus) {
        return std::nullopt;
    }

    int bestIdx = -1;
    double bestScore = 0.28; // Minimum threshold to bother reacting
    for (int i = 0; i < ads_.size(); ++i) {
        const auto& ad = ads_[i];
        if (ad.sourceRoleId == roleId || ad.claimers.contains(roleId) || ad.claimers.size() >= ad.maxSlots) {
            continue;
        }
        const double dist = distanceBetween(selfIt->currentCenter, ad.position);
        if (ad.radius > 0 && dist > ad.radius * 2.2) {
            continue;
        }
        SocialUtilityInput in;
        in.personality = selfIt->personality;
        in.rhythm = selfIt->rhythm;
        in.activity = selfIt->activity;
        in.distanceToTarget = dist;
        in.adKind = ad.kind;
        in.busy = selfIt->busy;
        const double jitter = (rng.generateDouble() - 0.5) * 0.16;
        const double score = scoreSocialUtility(in) + jitter;
        if (score > bestScore) {
            bestScore = score;
            bestIdx = i;
        }
    }
    if (bestIdx < 0) {
        return std::nullopt;
    }
    ads_[bestIdx].claimers.append(roleId);
    return ads_[bestIdx];
}

QList<PassByPair> PetBlackboard::detectPassByPairs(qint64 nowMs, qint64 pairCooldownMs)
{
    QList<PassByPair> pairs;
    const auto keys = slots_.keys();
    for (qsizetype i = 0; i < keys.size(); ++i) {
        const auto& a = slots_.value(keys[i]);
        if (a.busy || a.rhythm == EffectiveRhythm::Focus) {
            continue;
        }
        for (qsizetype j = i + 1; j < keys.size(); ++j) {
            const auto& b = slots_.value(keys[j]);
            if (b.busy || b.rhythm == EffectiveRhythm::Focus) {
                continue;
            }
            const double d = distanceBetween(a.currentCenter, b.currentCenter);
            const double greetThreshold = 0.62 * (a.personalSpacePx + b.personalSpacePx) + 24.0;
            if (d <= greetThreshold) {
                const QString pairKey = keys[i] < keys[j]
                    ? (keys[i] + u'|' + keys[j])
                    : (keys[j] + u'|' + keys[i]);
                if (nowMs - passByCooldowns_.value(pairKey, -pairCooldownMs) >= pairCooldownMs) {
                    passByCooldowns_.insert(pairKey, nowMs);
                    pairs.append({keys[i], keys[j], d});
                }
            }
        }
    }
    return pairs;
}
