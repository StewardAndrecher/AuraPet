#pragma once

#include "pet_flock.h"
#include "pet_motion_rules.h"
#include "pet_window.h"
#include "space_transit.h"

#include <QPoint>
#include <QSettings>
#include <QStringList>

#include <optional>

class QJsonValue;

class SettingsStore {
public:
    SettingsStore();

    static QString dataPath();
    QSettings& native() { return settings_; }
    QString activeRole(const QString& fallback) const;
    QStringList activeRoles(const QString& fallback = {}) const;
    void setActiveRoles(const QStringList& roles);
    bool multiPetEnabled() const;
    void setMultiPetEnabled(bool enabled);
    bool hasSavedPosition(const QString& role) const;
    QPoint position(const QString& role, const QPoint& fallback, bool useGlobalFallback) const;
    int scale(const QString& role) const;
    void saveRoleLayout(const QString& role, QPoint position, int scale);
    void saveLayout(const QString& role, QPoint position, int scale);
    void removeRole(const QString& role);
    bool primaryScreenOnly() const;
    void setPrimaryScreenOnly(bool enabled);
    QString kibble(const QString& role, const QString& preset) const;
    void setKibble(const QString& role, const QString& value);
    CompanionMode companionMode(const QString& role, const QString& legacyPreset = {}) const;
    void setCompanionMode(const QString& role, CompanionMode mode);
    FocusMotionPolicy focusMotionPolicy() const;
    void setFocusMotionPolicy(FocusMotionPolicy policy);
    bool roaming(const QString& role, const QJsonValue& preset) const;
    void setRoaming(const QString& role, bool enabled);
    double activity(const QString& role, double fallback = 78.0) const;
    void setActivity(const QString& role, double value);
    bool clickThrough(const QString& role) const;
    void setClickThrough(const QString& role, bool enabled);
    bool followAllSpaces(const QString& role) const;
    void setFollowAllSpaces(const QString& role, bool enabled);
    SpaceTransitMode spaceTransitMode() const;
    void setSpaceTransitMode(SpaceTransitMode mode);
    PetWindowLayerMode layerMode(const QString& role) const;
    void setLayerMode(const QString& role, PetWindowLayerMode mode);
    bool alwaysOnTop(const QString& role) const;
    void setAlwaysOnTop(const QString& role, bool enabled);
    bool showActivityMeter() const;
    void setShowActivityMeter(bool enabled);
    bool chatRoleWaitCue() const;
    void setChatRoleWaitCue(bool enabled);
    bool chatSendSound() const;
    void setChatSendSound(bool enabled);
    bool multiPetFlockEnabled() const;
    void setMultiPetFlockEnabled(bool enabled);
    bool multiPetAiBanterEnabled() const;
    void setMultiPetAiBanterEnabled(bool enabled);
    bool normalizeVisualSize() const;
    void setNormalizeVisualSize(bool enabled);
    int targetVisualSizePx() const;
    void setTargetVisualSizePx(int px);
    bool formationEdgeReflow() const;
    void setFormationEdgeReflow(bool enabled);
    PetPersonalityPreset personality(const QString& role, PetPersonalityPreset fallback) const;
    void setPersonality(const QString& role, PetPersonalityPreset preset);
    bool qwenIdleUnloadEnabled() const;
    void setQwenIdleUnloadEnabled(bool enabled);
    int qwenMaxWorkers() const;
    void setQwenMaxWorkers(int count);
    BehaviorTuning behaviorTuning() const;
    void setBehaviorTuning(const BehaviorTuning& tuning);

private:
    QSettings settings_;
    mutable std::optional<bool> primaryScreenOnlyCache_;
    mutable std::optional<bool> multiPetFlockCache_;
    mutable std::optional<bool> multiPetAiBanterCache_;
    mutable std::optional<bool> formationEdgeReflowCache_;
    mutable std::optional<BehaviorTuning> behaviorTuningCache_;
};
