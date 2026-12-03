#include "pet_keybindings.h"

#include <QHash>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QStringList>

namespace {
QString slotKey(const QString& actionKey, int slotIndex)
{
    return QStringLiteral("keybindings/%1/slot%2").arg(actionKey).arg(slotIndex);
}

QKeySequence singleKeyFromEvent(const QKeyEvent& event)
{
    const int key = event.key();
    if (key == Qt::Key_unknown || key == 0
        || key == Qt::Key_Control || key == Qt::Key_Shift
        || key == Qt::Key_Alt || key == Qt::Key_Meta || key == Qt::Key_AltGr) {
        return {};
    }
    Qt::KeyboardModifiers mods = event.modifiers()
        & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier);
    // Normalize Shift on punctuation symbols like '+' so Ctrl+= and Ctrl++ match reliably.
    if (key == Qt::Key_Plus || key == Qt::Key_Equal || key == Qt::Key_Minus || key == Qt::Key_Underscore) {
        mods &= ~Qt::ShiftModifier;
    }
    return QKeySequence(QKeyCombination(mods, static_cast<Qt::Key>(key)));
}

bool sequenceMatchesEvent(const QKeySequence& seq, const QKeyEvent& event)
{
    if (seq.isEmpty()) {
        return false;
    }
    const QKeySequence pressed = singleKeyFromEvent(event);
    if (pressed.isEmpty()) {
        return false;
    }
    if (seq == pressed) {
        return true;
    }
    // Also tolerate Shift-produced '+' matching '=' with same primary modifiers.
    const QKeyCombination target = seq[0];
    const QKeyCombination actual = pressed[0];
    const auto mask = Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier;
    if ((target.keyboardModifiers() & mask) == (actual.keyboardModifiers() & mask)) {
        const bool bothPlus = (target.key() == Qt::Key_Plus || target.key() == Qt::Key_Equal)
            && (actual.key() == Qt::Key_Plus || actual.key() == Qt::Key_Equal);
        if (bothPlus) {
            return true;
        }
    }
    return false;
}

const PetActionDescriptor* descriptorFor(PetActionId id)
{
    for (const auto& desc : availablePetActions()) {
        if (desc.id == id) {
            return &desc;
        }
    }
    return nullptr;
}

struct KeybindingCacheEntry {
    QString settingsIdentity;
    QHash<int, PetActionBinding> bindings;
};

QHash<const QSettings*, KeybindingCacheEntry>& keybindingCache()
{
    static QHash<const QSettings*, KeybindingCacheEntry> cache;
    return cache;
}

QString settingsIdentityFor(const QSettings& settings)
{
    return settings.fileName() + u'|' + settings.organizationName() + u'|' + settings.applicationName();
}

void invalidateKeybindingCache(const QSettings& settings)
{
    keybindingCache().remove(&settings);
}

PetActionBinding loadPetKeybindingUncached(const QSettings& settings, const PetActionDescriptor& desc)
{
    PetActionBinding binding;
    const QString k1 = slotKey(desc.key, 1);
    const QString k2 = slotKey(desc.key, 2);
    binding.primary = settings.contains(k1)
        ? QKeySequence::fromString(settings.value(k1).toString(), QKeySequence::PortableText)
        : desc.defaultPrimary;
    binding.secondary = settings.contains(k2)
        ? QKeySequence::fromString(settings.value(k2).toString(), QKeySequence::PortableText)
        : desc.defaultSecondary;
    return binding;
}

const QHash<int, PetActionBinding>& cachedBindingsFor(const QSettings& settings)
{
    const QString identity = settingsIdentityFor(settings);
    auto& cache = keybindingCache();
    auto it = cache.find(&settings);
    if (it != cache.end() && it->settingsIdentity == identity) {
        return it->bindings;
    }
    KeybindingCacheEntry entry;
    entry.settingsIdentity = identity;
    for (const auto& desc : availablePetActions()) {
        entry.bindings.insert(static_cast<int>(desc.id), loadPetKeybindingUncached(settings, desc));
    }
    it = cache.insert(&settings, std::move(entry));
    return it->bindings;
}
}

QString PetActionBinding::displayText() const
{
    QStringList parts;
    if (!primary.isEmpty()) {
        parts.append(primary.toString(QKeySequence::NativeText));
    }
    if (!secondary.isEmpty()) {
        parts.append(secondary.toString(QKeySequence::NativeText));
    }
    return parts.join(QStringLiteral(" / "));
}

bool PetActionBinding::matches(const QKeyEvent& event) const
{
    return sequenceMatchesEvent(primary, event) || sequenceMatchesEvent(secondary, event);
}

const QList<PetActionDescriptor>& availablePetActions()
{
    static const QList<PetActionDescriptor> actions = {
        {
            PetActionId::ToggleLockInPlace,
            QStringLiteral("toggle_lock_in_place"),
            QStringLiteral("原地锁定 / 解锁"),
            QStringLiteral("锁定单个桌宠留在原地不乱动，并触发语音/气泡反馈"),
            QKeySequence(Qt::Key_L),
            QKeySequence(),
        },
        {
            PetActionId::ZoomIn,
            QStringLiteral("zoom_in"),
            QStringLiteral("放大桌宠 (+10%)"),
            QStringLiteral("增大当前指向或焦点桌宠的显示比例"),
            QKeySequence(Qt::CTRL | Qt::Key_Equal),
            QKeySequence(Qt::CTRL | Qt::Key_Plus),
        },
        {
            PetActionId::ZoomOut,
            QStringLiteral("zoom_out"),
            QStringLiteral("缩小桌宠 (-10%)"),
            QStringLiteral("减小当前指向或焦点桌宠的显示比例"),
            QKeySequence(Qt::CTRL | Qt::Key_Minus),
            QKeySequence(),
        },
        {
            PetActionId::ZoomReset,
            QStringLiteral("zoom_reset"),
            QStringLiteral("恢复默认大小 (100%)"),
            QStringLiteral("将当前桌宠重置为原始 100% 大小"),
            QKeySequence(Qt::CTRL | Qt::Key_0),
            QKeySequence(),
        },
        {
            PetActionId::ToggleRoaming,
            QStringLiteral("toggle_roaming"),
            QStringLiteral("切换自由漫步"),
            QStringLiteral("开启或暂停当前桌宠的桌面自由漫步"),
            QKeySequence(),
            QKeySequence(),
        },
        {
            PetActionId::CycleFormation,
            QStringLiteral("cycle_formation"),
            QStringLiteral("快速集合 / 切换队形"),
            QStringLiteral("以当前桌宠为中心在线性、棱形、方形集合与解除之间循环"),
            QKeySequence(),
            QKeySequence(),
        },
        {
            PetActionId::PlayHappy,
            QStringLiteral("play_happy"),
            QStringLiteral("播放开心动作"),
            QStringLiteral("让当前桌宠播放开心姿态或轻跳"),
            QKeySequence(),
            QKeySequence(),
        },
        {
            PetActionId::PlaySleepy,
            QStringLiteral("play_sleepy"),
            QStringLiteral("播放困倦动作"),
            QStringLiteral("让当前桌宠播放困倦姿态"),
            QKeySequence(),
            QKeySequence(),
        },
        {
            PetActionId::OpenChat,
            QStringLiteral("open_chat"),
            QStringLiteral("打开对话输入框"),
            QStringLiteral("呼出当前桌宠的快捷聊天气泡输入框"),
            QKeySequence(),
            QKeySequence(),
        },
    };
    return actions;
}

PetActionBinding loadPetKeybinding(const QSettings& settings, PetActionId action)
{
    if (!descriptorFor(action)) {
        return {};
    }
    return cachedBindingsFor(settings).value(static_cast<int>(action));
}

void savePetKeybinding(QSettings& settings, PetActionId action, const PetActionBinding& binding)
{
    const auto* desc = descriptorFor(action);
    if (!desc) {
        return;
    }
    settings.setValue(slotKey(desc->key, 1), binding.primary.toString(QKeySequence::PortableText));
    settings.setValue(slotKey(desc->key, 2), binding.secondary.toString(QKeySequence::PortableText));
    invalidateKeybindingCache(settings);
    settings.sync();
}

void resetAllPetKeybindings(QSettings& settings)
{
    for (const auto& desc : availablePetActions()) {
        settings.remove(slotKey(desc.key, 1));
        settings.remove(slotKey(desc.key, 2));
    }
    invalidateKeybindingCache(settings);
    settings.sync();
}

void clearAllPetKeybindings(QSettings& settings)
{
    for (const auto& desc : availablePetActions()) {
        settings.setValue(slotKey(desc.key, 1), QString());
        settings.setValue(slotKey(desc.key, 2), QString());
    }
    invalidateKeybindingCache(settings);
    settings.sync();
}

std::optional<PetActionId> matchPetKeyEvent(const QSettings& settings, const QKeyEvent& event)
{
    if (event.isAutoRepeat()) {
        return std::nullopt;
    }
    const auto& bindings = cachedBindingsFor(settings);
    for (const auto& desc : availablePetActions()) {
        if (bindings.value(static_cast<int>(desc.id)).matches(event)) {
            return desc.id;
        }
    }
    return std::nullopt;
}
