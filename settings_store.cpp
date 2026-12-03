#include "settings_store.h"
#include "role_library.h"

#include <QDir>
#include <QJsonValue>
#include <QStandardPaths>
#include <QtGlobal>

namespace {
const auto legacyName = QStringLiteral("Gif-Pet");
const auto activeRoleKey = QStringLiteral("pet/activeRoleId");
const auto activeRolesKey = QStringLiteral("pet/activeRoleIds");
const auto multiPetKey = QStringLiteral("pet/multiPetEnabled");
const auto screenPolicyKey = QStringLiteral("pet/screenPrimaryOnly");

QString roleKey(const QString& role, const QString& name)
{
    return QStringLiteral("roles/%1/%2").arg(role, name);
}

QStringList normalizedRoles(const QStringList& raw)
{
    QStringList result;
    for (const auto& id : raw) {
        const auto trimmed = id.trimmed();
        if (!trimmed.isEmpty() && !result.contains(trimmed)) {
            result.append(trimmed);
        }
    }
    return result;
}
}

SettingsStore::SettingsStore()
    : settings_(QSettings::NativeFormat, QSettings::UserScope, legacyName, legacyName)
{
}

QString SettingsStore::dataPath()
{
    const auto root = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    return root.isEmpty() ? QString{} : QDir(root).filePath(legacyName + u'/' + legacyName);
}

QString SettingsStore::activeRole(const QString& fallback) const
{
    return settings_.value(activeRoleKey, fallback).toString();
}

QStringList SettingsStore::activeRoles(const QString& fallback) const
{
    if (settings_.contains(activeRolesKey)) {
        return normalizedRoles(settings_.value(activeRolesKey).toStringList());
    }
    const auto single = activeRole(fallback).trimmed();
    return single.isEmpty() ? QStringList{} : QStringList{single};
}

void SettingsStore::setActiveRoles(const QStringList& roles)
{
    const auto list = normalizedRoles(roles);
    settings_.setValue(activeRolesKey, list);
    settings_.setValue(activeRoleKey, list.isEmpty() ? QString{} : list.constFirst());
}

bool SettingsStore::multiPetEnabled() const
{
    if (settings_.contains(multiPetKey)) {
        return settings_.value(multiPetKey, false).toBool();
    }
    return activeRoles().size() > 1;
}

void SettingsStore::setMultiPetEnabled(bool enabled)
{
    settings_.setValue(multiPetKey, enabled);
}

bool SettingsStore::hasSavedPosition(const QString& role) const
{
    return !role.isEmpty() && settings_.contains(roleKey(role, QStringLiteral("position")));
}

QPoint SettingsStore::position(const QString& role, const QPoint& fallback, bool useGlobalFallback) const
{
    const auto previous = useGlobalFallback ? settings_.value(QStringLiteral("pet/position"), fallback).toPoint() : fallback;
    return settings_.value(roleKey(role, QStringLiteral("position")), previous).toPoint();
}

int SettingsStore::scale(const QString& role) const
{
    return settings_.value(roleKey(role, QStringLiteral("scale")), 100).toInt();
}

void SettingsStore::saveRoleLayout(const QString& role, QPoint position, int scale)
{
    if (!role.isEmpty()) {
        settings_.setValue(roleKey(role, QStringLiteral("position")), position);
        settings_.setValue(roleKey(role, QStringLiteral("scale")), scale);
    }
}

void SettingsStore::saveLayout(const QString& role, QPoint position, int scale)
{
    if (!role.isEmpty()) {
        saveRoleLayout(role, position, scale);
        settings_.setValue(activeRoleKey, role);
    }
}

void SettingsStore::removeRole(const QString& role)
{
    if (role.isEmpty()) {
        return;
    }
    settings_.remove(QStringLiteral("roles/") + role);
    settings_.remove(QStringLiteral("speech/roles/") + role);
    settings_.remove(QStringLiteral("companion/greetings/") + role);
    if (settings_.contains(activeRolesKey)) {
        auto current = activeRoles();
        if (current.removeAll(role) > 0) {
            setActiveRoles(current);
        }
    }
}

bool SettingsStore::primaryScreenOnly() const
{
    if (!primaryScreenOnlyCache_.has_value()) {
        primaryScreenOnlyCache_ = settings_.value(screenPolicyKey, false).toBool();
    }
    return *primaryScreenOnlyCache_;
}

void SettingsStore::setPrimaryScreenOnly(bool enabled)
{
    primaryScreenOnlyCache_ = enabled;
    settings_.setValue(screenPolicyKey, enabled);
}

QString SettingsStore::kibble(const QString& role, const QString& preset) const
{
    const auto fallback = (!preset.isEmpty() || role != RoleLibrary::legacyId())
        ? preset
        : settings_.value(QStringLiteral("pet/loadedKibble")).toString();
    return settings_.value(roleKey(role, QStringLiteral("loadedKibble")), fallback).toString();
}

void SettingsStore::setKibble(const QString& role, const QString& value)
{
    if (!role.isEmpty()) {
        settings_.setValue(roleKey(role, QStringLiteral("loadedKibble")), value);
    }
}

CompanionMode SettingsStore::companionMode(const QString& role, const QString& legacyPreset) const
{
    const QString key = roleKey(role, QStringLiteral("companionMode"));
    if (!role.isEmpty() && settings_.contains(key)) {
        const QString v = settings_.value(key).toString().trimmed().toLower();
        if (v == QStringLiteral("play")) return CompanionMode::Play;
        if (v == QStringLiteral("daily")) return CompanionMode::Daily;
        if (v == QStringLiteral("focus")) return CompanionMode::Focus;
        return CompanionMode::Auto;
    }
    const QString legacy = kibble(role, legacyPreset).trimmed().toLower();
    if (legacy == QStringLiteral("high")) return CompanionMode::Play;
    if (legacy == QStringLiteral("slow")) return CompanionMode::Focus;
    if (legacy == QStringLiteral("none")) return CompanionMode::Daily;
    return CompanionMode::Auto;
}

void SettingsStore::setCompanionMode(const QString& role, CompanionMode mode)
{
    if (role.isEmpty()) {
        return;
    }
    QString encoded = QStringLiteral("auto");
    if (mode == CompanionMode::Play) encoded = QStringLiteral("play");
    else if (mode == CompanionMode::Daily) encoded = QStringLiteral("daily");
    else if (mode == CompanionMode::Focus) encoded = QStringLiteral("focus");
    settings_.setValue(roleKey(role, QStringLiteral("companionMode")), encoded);
}

FocusMotionPolicy SettingsStore::focusMotionPolicy() const
{
    const QString v = settings_.value(QStringLiteral("pet/focusMotionPolicy"), QStringLiteral("micro"))
                          .toString().trimmed().toLower();
    return v == QStringLiteral("still") ? FocusMotionPolicy::CompletelyStill
                                        : FocusMotionPolicy::GentleMicroMove;
}

void SettingsStore::setFocusMotionPolicy(FocusMotionPolicy policy)
{
    settings_.setValue(QStringLiteral("pet/focusMotionPolicy"),
                       policy == FocusMotionPolicy::CompletelyStill
                           ? QStringLiteral("still")
                           : QStringLiteral("micro"));
}

bool SettingsStore::roaming(const QString& role, const QJsonValue& preset) const
{
    const bool legacyDefault = role == RoleLibrary::legacyId()
        ? settings_.value(QStringLiteral("pet/randomMovement"), true).toBool()
        : true;
    return settings_.value(roleKey(role, QStringLiteral("randomMovement")), preset.toBool(legacyDefault)).toBool();
}

void SettingsStore::setRoaming(const QString& role, bool enabled)
{
    if (!role.isEmpty()) {
        settings_.setValue(roleKey(role, QStringLiteral("randomMovement")), enabled);
    }
}

double SettingsStore::activity(const QString& role, double fallback) const
{
    if (role.isEmpty()) {
        return qBound(0.0, fallback, 100.0);
    }
    return qBound(0.0, settings_.value(roleKey(role, QStringLiteral("activity")), fallback).toDouble(), 100.0);
}

void SettingsStore::setActivity(const QString& role, double value)
{
    if (!role.isEmpty()) {
        settings_.setValue(roleKey(role, QStringLiteral("activity")), qBound(0.0, value, 100.0));
    }
}

bool SettingsStore::clickThrough(const QString& role) const
{
    if (role.isEmpty()) {
        return false;
    }
    return settings_.value(roleKey(role, QStringLiteral("clickThrough")), false).toBool();
}

void SettingsStore::setClickThrough(const QString& role, bool enabled)
{
    if (!role.isEmpty()) {
        settings_.setValue(roleKey(role, QStringLiteral("clickThrough")), enabled);
    }
}

bool SettingsStore::followAllSpaces(const QString& role) const
{
    const bool globalDefault = settings_.value(QStringLiteral("pet/followAllSpaces"), true).toBool();
    if (role.isEmpty()) {
        return globalDefault;
    }
    return settings_.value(roleKey(role, QStringLiteral("followAllSpaces")), globalDefault).toBool();
}

void SettingsStore::setFollowAllSpaces(const QString& role, bool enabled)
{
    if (!role.isEmpty()) {
        settings_.setValue(roleKey(role, QStringLiteral("followAllSpaces")), enabled);
    }
}

SpaceTransitMode SettingsStore::spaceTransitMode() const
{
    const QString value = settings_.value(QStringLiteral("pet/spaceTransitMode"), QStringLiteral("mixed"))
                              .toString()
                              .trimmed()
                              .toLower();
    if (value == QStringLiteral("jump")) {
        return SpaceTransitMode::JumpOnly;
    }
    if (value == QStringLiteral("walk")) {
        return SpaceTransitMode::WalkOnly;
    }
    return SpaceTransitMode::MixedRandom;
}

void SettingsStore::setSpaceTransitMode(SpaceTransitMode mode)
{
    QString encoded = QStringLiteral("mixed");
    if (mode == SpaceTransitMode::JumpOnly) {
        encoded = QStringLiteral("jump");
    } else if (mode == SpaceTransitMode::WalkOnly) {
        encoded = QStringLiteral("walk");
    }
    settings_.setValue(QStringLiteral("pet/spaceTransitMode"), encoded);
}

namespace {
QString encodeLayerMode(PetWindowLayerMode mode)
{
    switch (mode) {
    case PetWindowLayerMode::Normal: return QStringLiteral("normal");
    case PetWindowLayerMode::SecondLayer: return QStringLiteral("second");
    case PetWindowLayerMode::AlwaysOnTop: default: return QStringLiteral("top");
    }
}

std::optional<PetWindowLayerMode> decodeLayerMode(const QVariant& raw)
{
    if (!raw.isValid() || raw.isNull()) {
        return std::nullopt;
    }
    const QString text = raw.toString().trimmed().toLower();
    if (text == QStringLiteral("normal")) {
        return PetWindowLayerMode::Normal;
    }
    if (text == QStringLiteral("second")) {
        return PetWindowLayerMode::SecondLayer;
    }
    if (text == QStringLiteral("top")) {
        return PetWindowLayerMode::AlwaysOnTop;
    }
    return std::nullopt;
}
} // namespace

PetWindowLayerMode SettingsStore::layerMode(const QString& role) const
{
    const auto resolveGlobal = [this]() -> PetWindowLayerMode {
        if (const auto parsed = decodeLayerMode(settings_.value(QStringLiteral("pet/layerMode")))) {
            return *parsed;
        }
        return settings_.value(QStringLiteral("pet/alwaysOnTop"), true).toBool()
            ? PetWindowLayerMode::AlwaysOnTop
            : PetWindowLayerMode::Normal;
    };
    if (role.isEmpty()) {
        return resolveGlobal();
    }
    if (const auto parsed = decodeLayerMode(settings_.value(roleKey(role, QStringLiteral("layerMode"))))) {
        return *parsed;
    }
    const QString legacyKey = roleKey(role, QStringLiteral("alwaysOnTop"));
    if (settings_.contains(legacyKey)) {
        return settings_.value(legacyKey).toBool()
            ? PetWindowLayerMode::AlwaysOnTop
            : PetWindowLayerMode::Normal;
    }
    return resolveGlobal();
}

void SettingsStore::setLayerMode(const QString& role, PetWindowLayerMode mode)
{
    const QString encoded = encodeLayerMode(mode);
    const bool isTop = (mode == PetWindowLayerMode::AlwaysOnTop);
    if (role.isEmpty()) {
        settings_.setValue(QStringLiteral("pet/layerMode"), encoded);
        settings_.setValue(QStringLiteral("pet/alwaysOnTop"), isTop);
        return;
    }
    settings_.setValue(roleKey(role, QStringLiteral("layerMode")), encoded);
    settings_.setValue(roleKey(role, QStringLiteral("alwaysOnTop")), isTop);
}

bool SettingsStore::alwaysOnTop(const QString& role) const
{
    return layerMode(role) == PetWindowLayerMode::AlwaysOnTop;
}

void SettingsStore::setAlwaysOnTop(const QString& role, bool enabled)
{
    setLayerMode(role, enabled ? PetWindowLayerMode::AlwaysOnTop : PetWindowLayerMode::Normal);
}

bool SettingsStore::showActivityMeter() const
{
    return settings_.value(QStringLiteral("pet/showActivityMeter"), true).toBool();
}

void SettingsStore::setShowActivityMeter(bool enabled)
{
    settings_.setValue(QStringLiteral("pet/showActivityMeter"), enabled);
}

bool SettingsStore::chatRoleWaitCue() const
{
    return settings_.value(QStringLiteral("chat/roleWaitCue"), false).toBool();
}

void SettingsStore::setChatRoleWaitCue(bool enabled)
{
    settings_.setValue(QStringLiteral("chat/roleWaitCue"), enabled);
}

bool SettingsStore::chatSendSound() const
{
    return settings_.value(QStringLiteral("chat/sendSound"), false).toBool();
}

void SettingsStore::setChatSendSound(bool enabled)
{
    settings_.setValue(QStringLiteral("chat/sendSound"), enabled);
}

bool SettingsStore::multiPetFlockEnabled() const
{
    if (!multiPetFlockCache_.has_value()) {
        multiPetFlockCache_ = settings_.value(QStringLiteral("pet/multiPetFlockEnabled"), true).toBool();
    }
    return *multiPetFlockCache_;
}

void SettingsStore::setMultiPetFlockEnabled(bool enabled)
{
    multiPetFlockCache_ = enabled;
    settings_.setValue(QStringLiteral("pet/multiPetFlockEnabled"), enabled);
}

bool SettingsStore::multiPetAiBanterEnabled() const
{
    if (!multiPetAiBanterCache_.has_value()) {
        multiPetAiBanterCache_ = settings_.value(QStringLiteral("pet/multiPetAiBanterEnabled"), false).toBool();
    }
    return *multiPetAiBanterCache_;
}

void SettingsStore::setMultiPetAiBanterEnabled(bool enabled)
{
    multiPetAiBanterCache_ = enabled;
    settings_.setValue(QStringLiteral("pet/multiPetAiBanterEnabled"), enabled);
}

bool SettingsStore::normalizeVisualSize() const
{
    return settings_.value(QStringLiteral("pet/normalizeVisualSize"), true).toBool();
}

void SettingsStore::setNormalizeVisualSize(bool enabled)
{
    settings_.setValue(QStringLiteral("pet/normalizeVisualSize"), enabled);
}

int SettingsStore::targetVisualSizePx() const
{
    return qBound(100, settings_.value(QStringLiteral("pet/targetVisualSizePx"), 170).toInt(), 280);
}

void SettingsStore::setTargetVisualSizePx(int px)
{
    settings_.setValue(QStringLiteral("pet/targetVisualSizePx"), qBound(100, px, 280));
}

bool SettingsStore::formationEdgeReflow() const
{
    if (!formationEdgeReflowCache_.has_value()) {
        formationEdgeReflowCache_ = settings_.value(QStringLiteral("pet/formationEdgeReflow"), false).toBool();
    }
    return *formationEdgeReflowCache_;
}

void SettingsStore::setFormationEdgeReflow(bool enabled)
{
    formationEdgeReflowCache_ = enabled;
    settings_.setValue(QStringLiteral("pet/formationEdgeReflow"), enabled);
}

PetPersonalityPreset SettingsStore::personality(const QString& role, PetPersonalityPreset fallback) const
{
    if (role.isEmpty()) {
        return fallback;
    }
    const QString key = roleKey(role, QStringLiteral("personality"));
    if (!settings_.contains(key)) {
        return fallback;
    }
    return decodePersonality(settings_.value(key).toString()).value_or(fallback);
}

void SettingsStore::setPersonality(const QString& role, PetPersonalityPreset preset)
{
    if (!role.isEmpty()) {
        settings_.setValue(roleKey(role, QStringLiteral("personality")), encodePersonality(preset));
    }
}

bool SettingsStore::qwenIdleUnloadEnabled() const
{
    return settings_.value(QStringLiteral("speech/qwenIdleUnload"), false).toBool();
}

void SettingsStore::setQwenIdleUnloadEnabled(bool enabled)
{
    settings_.setValue(QStringLiteral("speech/qwenIdleUnload"), enabled);
}

int SettingsStore::qwenMaxWorkers() const
{
    return qBound(1, settings_.value(QStringLiteral("speech/qwenMaxWorkers"), 1).toInt(), 3);
}

void SettingsStore::setQwenMaxWorkers(int count)
{
    settings_.setValue(QStringLiteral("speech/qwenMaxWorkers"), qBound(1, count, 3));
}

BehaviorTuning SettingsStore::behaviorTuning() const
{
    if (behaviorTuningCache_.has_value()) {
        return *behaviorTuningCache_;
    }
    BehaviorTuning t;
    t.activityRecoveryRate = qBound(0.2, settings_.value(QStringLiteral("behavior/activityRecoveryRate"), t.activityRecoveryRate).toDouble(), 3.0);
    t.activityConsumptionRate = qBound(0.2, settings_.value(QStringLiteral("behavior/activityConsumptionRate"), t.activityConsumptionRate).toDouble(), 3.0);
    t.restThreshold = qBound(10.0, settings_.value(QStringLiteral("behavior/restThreshold"), t.restThreshold).toDouble(), 50.0);

    t.moveSpeedScale = qBound(0.4, settings_.value(QStringLiteral("behavior/moveSpeedScale"), t.moveSpeedScale).toDouble(), 2.0);
    t.moveFrequencyScale = qBound(0.3, settings_.value(QStringLiteral("behavior/moveFrequencyScale"), t.moveFrequencyScale).toDouble(), 2.5);
    t.exploreRangeScale = qBound(0.4, settings_.value(QStringLiteral("behavior/exploreRangeScale"), t.exploreRangeScale).toDouble(), 2.0);
    t.allowCursorFollow = settings_.value(QStringLiteral("behavior/allowCursorFollow"), t.allowCursorFollow).toBool();
    t.allowCursorFlee = settings_.value(QStringLiteral("behavior/allowCursorFlee"), t.allowCursorFlee).toBool();

    t.proactiveSpeechEnabled = settings_.value(QStringLiteral("behavior/proactiveSpeechEnabled"), t.proactiveSpeechEnabled).toBool();
    t.dailySpeechMinMin = qBound(1, settings_.value(QStringLiteral("behavior/dailySpeechMinMin"), t.dailySpeechMinMin).toInt(), 60);
    t.dailySpeechMaxMin = qBound(t.dailySpeechMinMin, settings_.value(QStringLiteral("behavior/dailySpeechMaxMin"), t.dailySpeechMaxMin).toInt(), 120);
    t.playSpeechMinMin = qBound(1, settings_.value(QStringLiteral("behavior/playSpeechMinMin"), t.playSpeechMinMin).toInt(), 30);
    t.playSpeechMaxMin = qBound(t.playSpeechMinMin, settings_.value(QStringLiteral("behavior/playSpeechMaxMin"), t.playSpeechMaxMin).toInt(), 60);
    t.speechMinActivity = qBound(0.0, settings_.value(QStringLiteral("behavior/speechMinActivity"), t.speechMinActivity).toDouble(), 80.0);

    t.flockLeaderIntervalSec = qBound(8, settings_.value(QStringLiteral("behavior/flockLeaderIntervalSec"), t.flockLeaderIntervalSec).toInt(), 120);
    t.multiPetBanterCooldownMin = qBound(3, settings_.value(QStringLiteral("behavior/multiPetBanterCooldownMin"), t.multiPetBanterCooldownMin).toInt(), 60);
    behaviorTuningCache_ = t;
    return t;
}

void SettingsStore::setBehaviorTuning(const BehaviorTuning& t)
{
    const int dailyMin = qBound(1, t.dailySpeechMinMin, 60);
    const int dailyMax = qBound(dailyMin, t.dailySpeechMaxMin, 120);
    const int playMin = qBound(1, t.playSpeechMinMin, 30);
    const int playMax = qBound(playMin, t.playSpeechMaxMin, 60);

    BehaviorTuning normalized;
    normalized.activityRecoveryRate = qBound(0.2, t.activityRecoveryRate, 3.0);
    normalized.activityConsumptionRate = qBound(0.2, t.activityConsumptionRate, 3.0);
    normalized.restThreshold = qBound(10.0, t.restThreshold, 50.0);
    normalized.moveSpeedScale = qBound(0.4, t.moveSpeedScale, 2.0);
    normalized.moveFrequencyScale = qBound(0.3, t.moveFrequencyScale, 2.5);
    normalized.exploreRangeScale = qBound(0.4, t.exploreRangeScale, 2.0);
    normalized.allowCursorFollow = t.allowCursorFollow;
    normalized.allowCursorFlee = t.allowCursorFlee;
    normalized.proactiveSpeechEnabled = t.proactiveSpeechEnabled;
    normalized.dailySpeechMinMin = dailyMin;
    normalized.dailySpeechMaxMin = dailyMax;
    normalized.playSpeechMinMin = playMin;
    normalized.playSpeechMaxMin = playMax;
    normalized.speechMinActivity = qBound(0.0, t.speechMinActivity, 80.0);
    normalized.flockLeaderIntervalSec = qBound(8, t.flockLeaderIntervalSec, 120);
    normalized.multiPetBanterCooldownMin = qBound(3, t.multiPetBanterCooldownMin, 60);
    behaviorTuningCache_ = normalized;

    settings_.setValue(QStringLiteral("behavior/activityRecoveryRate"), normalized.activityRecoveryRate);
    settings_.setValue(QStringLiteral("behavior/activityConsumptionRate"), normalized.activityConsumptionRate);
    settings_.setValue(QStringLiteral("behavior/restThreshold"), normalized.restThreshold);

    settings_.setValue(QStringLiteral("behavior/moveSpeedScale"), normalized.moveSpeedScale);
    settings_.setValue(QStringLiteral("behavior/moveFrequencyScale"), normalized.moveFrequencyScale);
    settings_.setValue(QStringLiteral("behavior/exploreRangeScale"), normalized.exploreRangeScale);
    settings_.setValue(QStringLiteral("behavior/allowCursorFollow"), normalized.allowCursorFollow);
    settings_.setValue(QStringLiteral("behavior/allowCursorFlee"), normalized.allowCursorFlee);

    settings_.setValue(QStringLiteral("behavior/proactiveSpeechEnabled"), normalized.proactiveSpeechEnabled);
    settings_.setValue(QStringLiteral("behavior/dailySpeechMinMin"), dailyMin);
    settings_.setValue(QStringLiteral("behavior/dailySpeechMaxMin"), dailyMax);
    settings_.setValue(QStringLiteral("behavior/playSpeechMinMin"), playMin);
    settings_.setValue(QStringLiteral("behavior/playSpeechMaxMin"), playMax);
    settings_.setValue(QStringLiteral("behavior/speechMinActivity"), normalized.speechMinActivity);

    settings_.setValue(QStringLiteral("behavior/flockLeaderIntervalSec"), normalized.flockLeaderIntervalSec);
    settings_.setValue(QStringLiteral("behavior/multiPetBanterCooldownMin"), normalized.multiPetBanterCooldownMin);
}
