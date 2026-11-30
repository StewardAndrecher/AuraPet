#pragma once

#include <QKeySequence>
#include <QList>
#include <QSettings>
#include <QString>

#include <optional>

class QKeyEvent;

// Decoupled pet behavior actions that can each bind up to two independent key slots.
enum class PetActionId {
    ToggleLockInPlace = 0,
    ZoomIn,
    ZoomOut,
    ZoomReset,
    ToggleRoaming,
    CycleFormation,
    PlayHappy,
    PlaySleepy,
    OpenChat,
};

struct PetActionDescriptor {
    PetActionId id;
    QString key;
    QString label;
    QString description;
    QKeySequence defaultPrimary;
    QKeySequence defaultSecondary;
};

struct PetActionBinding {
    QKeySequence primary;
    QKeySequence secondary;

    QString displayText() const;
    bool matches(const QKeyEvent& event) const;
};

const QList<PetActionDescriptor>& availablePetActions();
PetActionBinding loadPetKeybinding(const QSettings& settings, PetActionId action);
void savePetKeybinding(QSettings& settings, PetActionId action, const PetActionBinding& binding);
void resetAllPetKeybindings(QSettings& settings);
void clearAllPetKeybindings(QSettings& settings);
std::optional<PetActionId> matchPetKeyEvent(const QSettings& settings, const QKeyEvent& event);
