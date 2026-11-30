#pragma once

#include "pet_motion_rules.h"

#include <functional>

class QWidget;

bool editBehaviorTuning(const BehaviorTuning& current,
                        const std::function<void(const BehaviorTuning&)>& onApply,
                        QWidget* parent = nullptr);
