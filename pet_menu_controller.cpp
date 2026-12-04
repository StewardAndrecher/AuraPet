#include "pet_menu_controller.h"
#include "companion_menu.h"
#include "desktop_pet_manager.h"
#include "focus_session.h"
#include "mac_companion_services.h"
#include "pet_instance.h"
#include "pet_menu_theme.h"
#include "role_library.h"
#include "settings_store.h"
#include "voice_service_dialog.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCoreApplication>
#include <QCursor>
#include <QDateTime>
#include <QGuiApplication>
#include <QKeySequence>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QPointer>
#include <QSignalBlocker>
#include <QTimer>
#include <QtConcurrentRun>

namespace {
const auto reminderKey = QStringLiteral("focus/systemNotifications");
} // namespace

PetMenuController::PetMenuController(DesktopPetManager& manager)
    : manager_(manager)
{
}

void PetMenuController::setHotkeyMenuBuilder(std::function<void(QMenu&)> builder)
{
    hotkeyMenuBuilder_ = std::move(builder);
}

void PetMenuController::populateAppSettingsMenu(QMenu& settingsMenu, QWidget* dialogParent)
{
    settingsMenu.setToolTipsVisible(true);
    const QPointer<QWidget> tuningAnchor(dialogParent);
    auto* tuningAction = settingsMenu.addAction(QStringLiteral("行为与频率详细参数…"));
    tuningAction->setToolTip(QStringLiteral("集中调整活跃值恢复/消耗速率、移动频率与速度、主动搭话间隔及多宠联动节奏，支持一键预设与实时生效"));
    connect(tuningAction, &QAction::triggered, &settingsMenu, [this, tuningAnchor] {
        manager_.openBehaviorTuningDialog(tuningAnchor.data());
    });
    settingsMenu.addSeparator();

    auto* showMeterAction = settingsMenu.addAction(QCoreApplication::translate("DesktopMenu", "显示活力条"));
    showMeterAction->setCheckable(true);
    showMeterAction->setToolTip(QStringLiteral("取消勾选后，悬停、点击或投喂桌宠时均不再浮现活力条"));
    const auto syncMeterSetting = [this, showMeterAction] {
        QSignalBlocker block(showMeterAction);
        showMeterAction->setChecked(manager_.showActivityMeter());
    };
    syncMeterSetting();
    connect(&settingsMenu, &QMenu::aboutToShow, &settingsMenu, syncMeterSetting);
    connect(showMeterAction, &QAction::triggered, &settingsMenu, [this](bool on) {
        manager_.setShowActivityMeter(on);
    });
    settingsMenu.addSeparator();

    auto* focusMotionHeader = settingsMenu.addAction(QStringLiteral("专注计时桌宠表现"));
    focusMotionHeader->setEnabled(false);
    auto* focusMotionGroup = new QActionGroup(&settingsMenu);
    auto* microMoveAct = settingsMenu.addAction(QStringLiteral("静伴微动（小幅低频，不打扰）"));
    auto* stillAct = settingsMenu.addAction(QStringLiteral("完全静止"));
    microMoveAct->setData(static_cast<int>(FocusMotionPolicy::GentleMicroMove));
    stillAct->setData(static_cast<int>(FocusMotionPolicy::CompletelyStill));
    microMoveAct->setToolTip(QStringLiteral("专注计时期间桌宠仅在原地附近低频缓慢微动，且保持静音不弹窗"));
    stillAct->setToolTip(QStringLiteral("专注计时期间桌宠完全静止在原地，静音且不主动发言"));
    for (auto* act : {microMoveAct, stillAct}) {
        act->setCheckable(true);
        focusMotionGroup->addAction(act);
    }
    const auto syncFocusMotion = [this, microMoveAct, stillAct] {
        const FocusMotionPolicy current = manager_.focusMotionPolicy();
        microMoveAct->setChecked(current == FocusMotionPolicy::GentleMicroMove);
        stillAct->setChecked(current == FocusMotionPolicy::CompletelyStill);
    };
    syncFocusMotion();
    connect(&settingsMenu, &QMenu::aboutToShow, &settingsMenu, syncFocusMotion);
    connect(focusMotionGroup, &QActionGroup::triggered, &settingsMenu, [this](QAction* selected) {
        if (selected) {
            manager_.setFocusMotionPolicy(static_cast<FocusMotionPolicy>(selected->data().toInt()));
        }
    });
    settingsMenu.addSeparator();

    auto* chatWaitHeader = settingsMenu.addAction(QStringLiteral("对话等待反馈（可选）"));
    chatWaitHeader->setEnabled(false);
    auto* roleCueAction = settingsMenu.addAction(QStringLiteral("长等待时显示角色思考提示"));
    roleCueAction->setCheckable(true);
    roleCueAction->setToolTip(QStringLiteral("等待超过 1.6 秒未出首字时，在思考气泡轻柔显示如「（略作思索）」，正式回复到达即替换且不写入聊天记录"));
    auto* sendSoundAction = settingsMenu.addAction(QStringLiteral("发送消息轻提示音"));
    sendSoundAction->setCheckable(true);
    sendSoundAction->setToolTip(QStringLiteral("回车发送消息时播放一声轻柔系统提示音，免打扰时自动静音"));
    const auto syncChatFeedbackMenu = [this, roleCueAction, sendSoundAction] {
        QSignalBlocker b1(roleCueAction);
        roleCueAction->setChecked(manager_.chatRoleWaitCue());
        QSignalBlocker b2(sendSoundAction);
        sendSoundAction->setChecked(manager_.chatSendSound());
    };
    syncChatFeedbackMenu();
    connect(&settingsMenu, &QMenu::aboutToShow, &settingsMenu, syncChatFeedbackMenu);
    connect(roleCueAction, &QAction::triggered, &settingsMenu, [this](bool on) {
        manager_.setChatRoleWaitCue(on);
    });
    connect(sendSoundAction, &QAction::triggered, &settingsMenu, [this](bool on) {
        manager_.setChatSendSound(on);
    });
    settingsMenu.addSeparator();

    auto* flockHeader = settingsMenu.addAction(QStringLiteral("多宠协作与联动"));
    flockHeader->setEnabled(false);
    auto* flockToggle = settingsMenu.addAction(QStringLiteral("启用多宠群体协作与微联动"));
    flockToggle->setCheckable(true);
    flockToggle->setToolTip(QStringLiteral("开启后，多只桌宠会自动保持个人空间不重叠、偶发结伴巡游、擦肩打招呼并避开活跃聊天气泡"));
    auto* banterToggle = settingsMenu.addAction(QStringLiteral("允许桌宠间 AI 偶尔搭话（1 来 1 回）"));
    banterToggle->setCheckable(true);
    banterToggle->setToolTip(QStringLiteral("空闲且非专注时，每隔 20 分钟以上偶尔触发一次双宠 1 来 1 回简短角色对话（共享单麦锁，不抢麦）"));
    const auto syncFlockMenu = [this, flockToggle, banterToggle] {
        QSignalBlocker b1(flockToggle);
        flockToggle->setChecked(manager_.multiPetFlockEnabled());
        QSignalBlocker b2(banterToggle);
        banterToggle->setChecked(manager_.multiPetAiBanterEnabled());
        banterToggle->setEnabled(manager_.multiPetFlockEnabled());
    };
    syncFlockMenu();
    connect(&settingsMenu, &QMenu::aboutToShow, &settingsMenu, syncFlockMenu);
    connect(flockToggle, &QAction::triggered, &settingsMenu, [this, banterToggle](bool on) {
        manager_.setMultiPetFlockEnabled(on);
        banterToggle->setEnabled(on);
    });
    connect(banterToggle, &QAction::triggered, &settingsMenu, [this](bool on) {
        manager_.setMultiPetAiBanterEnabled(on);
    });
    settingsMenu.addSeparator();

    auto* voicePoolHeader = settingsMenu.addAction(QStringLiteral("本机千问语音调度"));
    voicePoolHeader->setEnabled(false);
    auto* idleUnloadToggle = settingsMenu.addAction(QStringLiteral("闲置自动释放千问模型（10 分钟省内存）"));
    idleUnloadToggle->setCheckable(true);
    idleUnloadToggle->setToolTip(QStringLiteral("关闭时保持 1 个常驻模型以实现秒级开口（默认）；开启后连续 10 分钟无人说话会自动释放模型省内存，下次对话自动唤醒"));

    auto* maxWorkersMenu = settingsMenu.addMenu(QStringLiteral("千问并发模型上限"));
    maxWorkersMenu->setToolTipsVisible(true);
    auto* workerGroup = new QActionGroup(maxWorkersMenu);
    auto* w1 = maxWorkersMenu->addAction(QStringLiteral("1 个模型（省内存 · 串行有序播放，默认）"));
    auto* w2 = maxWorkersMenu->addAction(QStringLiteral("2 个模型（支持 2 只桌宠同时聊天）"));
    auto* w3 = maxWorkersMenu->addAction(QStringLiteral("3 个模型（支持 3 只桌宠同时聊天 · 需较大内存）"));
    w1->setData(1);
    w2->setData(2);
    w3->setData(3);
    w1->setToolTip(QStringLiteral("所有桌宠共享 1 个千问模型，按顺序轮流发声，内存占用最低"));
    w2->setToolTip(QStringLiteral("平时只保留 1 个待机，多只桌宠同时聊天时自动临时扩容至 2 个，闲置 3 分钟后自动回收"));
    w3->setToolTip(QStringLiteral("平时只保留 1 个待机，高峰时自动临时扩容至 3 个，闲置 3 分钟后自动回收（建议 24GB+ 内存）"));
    for (auto* act : {w1, w2, w3}) {
        act->setCheckable(true);
        workerGroup->addAction(act);
    }
    const auto syncVoicePoolMenu = [this, idleUnloadToggle, workerGroup] {
        QSignalBlocker b(idleUnloadToggle);
        idleUnloadToggle->setChecked(manager_.qwenIdleUnloadEnabled());
        const int cap = manager_.qwenMaxWorkers();
        for (QAction* act : workerGroup->actions()) {
            act->setChecked(act->data().toInt() == cap);
        }
    };
    syncVoicePoolMenu();
    connect(&settingsMenu, &QMenu::aboutToShow, &settingsMenu, syncVoicePoolMenu);
    connect(idleUnloadToggle, &QAction::triggered, &settingsMenu, [this](bool on) {
        manager_.setQwenIdleUnloadEnabled(on);
    });
    connect(workerGroup, &QActionGroup::triggered, &settingsMenu, [this](QAction* selected) {
        if (selected) {
            manager_.setQwenMaxWorkers(selected->data().toInt());
        }
    });
    settingsMenu.addSeparator();

#ifdef Q_OS_MACOS
    auto* transitHeader = settingsMenu.addAction(QStringLiteral("跨桌面进入动作"));
    transitHeader->setEnabled(false);

    auto* transitGroup = new QActionGroup(&settingsMenu);
    auto* mixedAct = settingsMenu.addAction(QStringLiteral("随机组合（跳动与正常移动）"));
    auto* jumpAct = settingsMenu.addAction(QStringLiteral("仅跳动进入"));
    auto* walkAct = settingsMenu.addAction(QStringLiteral("仅正常移动"));
    mixedAct->setData(static_cast<int>(SpaceTransitMode::MixedRandom));
    jumpAct->setData(static_cast<int>(SpaceTransitMode::JumpOnly));
    walkAct->setData(static_cast<int>(SpaceTransitMode::WalkOnly));
    mixedAct->setToolTip(QStringLiteral("切换桌面进入时，在轻快跳入与平滑走入之间随机搭配"));
    jumpAct->setToolTip(QStringLiteral("每次切换桌面都以抛物线跳入新桌面"));
    walkAct->setToolTip(QStringLiteral("每次切换桌面都以平缓直行的方式走入新桌面"));
    for (auto* act : {mixedAct, jumpAct, walkAct}) {
        act->setCheckable(true);
        transitGroup->addAction(act);
    }
    const auto syncTransitMode = [this, mixedAct, jumpAct, walkAct] {
        const SpaceTransitMode current = manager_.spaceTransitMode();
        mixedAct->setChecked(current == SpaceTransitMode::MixedRandom);
        jumpAct->setChecked(current == SpaceTransitMode::JumpOnly);
        walkAct->setChecked(current == SpaceTransitMode::WalkOnly);
    };
    syncTransitMode();
    connect(&settingsMenu, &QMenu::aboutToShow, &settingsMenu, syncTransitMode);
    connect(transitGroup, &QActionGroup::triggered, &settingsMenu, [this](QAction* selected) {
        if (selected) {
            manager_.setSpaceTransitMode(static_cast<SpaceTransitMode>(selected->data().toInt()));
        }
    });
    settingsMenu.addSeparator();
#endif

    const QPointer<QWidget> anchor(dialogParent);
    auto* loginItem = settingsMenu.addAction(QCoreApplication::translate("DesktopMenu", "登录时启动 AuraPet"));
    loginItem->setCheckable(true);
    static LoginItemState cachedLoginState = LoginItemState::Off;
    static qint64 cachedLoginFetchedMs = 0;
    static bool loginFetchInFlight = false;
    const auto applyLoginState = [](QAction* act, LoginItemState state) {
        if (!act) {
            return;
        }
        QSignalBlocker block(act);
        act->setEnabled(state != LoginItemState::Unavailable);
        act->setChecked(state == LoginItemState::Enabled || state == LoginItemState::NeedsApproval);
    };
    const auto refreshLoginAsync = [loginItem, applyLoginState](bool force) {
        applyLoginState(loginItem, cachedLoginState);
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (loginFetchInFlight || (!force && cachedLoginFetchedMs != 0 && nowMs - cachedLoginFetchedMs < 10000)) {
            return;
        }
        loginFetchInFlight = true;
        const QPointer<QAction> guardedAct(loginItem);
        (void)QtConcurrent::run([guardedAct, applyLoginState] {
            const auto state = loginItemState();
            QMetaObject::invokeMethod(qApp, [guardedAct, applyLoginState, state] {
                cachedLoginState = state;
                cachedLoginFetchedMs = QDateTime::currentMSecsSinceEpoch();
                loginFetchInFlight = false;
                applyLoginState(guardedAct.data(), state);
            }, Qt::QueuedConnection);
        });
    };
    refreshLoginAsync(false);
    connect(&settingsMenu, &QMenu::aboutToShow, loginItem, [refreshLoginAsync] { refreshLoginAsync(false); });
    connect(loginItem, &QAction::triggered, loginItem, [anchor, refreshLoginAsync](bool on) {
        QString error;
        if (!setLoginItem(on, error)) {
            QMessageBox::warning(anchor.data(), QStringLiteral("登录项"), error);
        } else if (on && loginItemState() == LoginItemState::NeedsApproval) {
            openLoginItemSettings();
        }
        refreshLoginAsync(true);
    });

    auto* notifications = settingsMenu.addAction(QCoreApplication::translate("DesktopMenu", "专注和休息的系统通知"));
    notifications->setCheckable(true);
    connect(&settingsMenu, &QMenu::aboutToShow, notifications, [this, notifications] {
        notifications->setChecked(manager_.stored().native().value(reminderKey, false).toBool());
    });
    connect(notifications, &QAction::triggered, notifications, [this](bool on) {
        manager_.stored().native().setValue(reminderKey, on);
        if (on) {
            requestReminderPermission();
        }
    });

    if (hotkeyMenuBuilder_) {
        hotkeyMenuBuilder_(settingsMenu);
    }
    settingsMenu.addSeparator();
    connect(settingsMenu.addAction(QCoreApplication::translate("DesktopMenu", "查看新版本…")),
            &QAction::triggered, &settingsMenu, [this] {
                manager_.openReleasesPage();
            });
}

void PetMenuController::setupGlobalMenu(QMenu& target, bool isTrayMenu)
{
    auto* libraryAction = target.addAction(
        menuGlyphIcon(MenuGlyph::Gallery),
        QCoreApplication::translate("DesktopMenu", "角色库…"));
    connect(libraryAction, &QAction::triggered, this, [this] {
        QTimer::singleShot(0, &manager_, [this] { manager_.openRoleLibrary(); });
    });

    auto* activePetsMenu = target.addMenu(menuGlyphIcon(MenuGlyph::PetsGroup), QStringLiteral("当前桌面角色"));
    connect(activePetsMenu, &QMenu::aboutToShow, this, [this, activePetsMenu] {
        activePetsMenu->clear();
        const auto& pets = manager_.pets();
        if (pets.empty()) {
            QString entriesErr;
            const bool hasRoles = manager_.library().available() && !manager_.library().entries(entriesErr).isEmpty();
            if (hasRoles) {
                auto* openLibAct = activePetsMenu->addAction(QStringLiteral("当前未展示桌宠 · 打开角色库…"));
                connect(openLibAct, &QAction::triggered, this, [this] {
                    QTimer::singleShot(0, &manager_, [this] { manager_.openRoleLibrary(); });
                });
            } else {
                auto* emptyAct = activePetsMenu->addAction(QStringLiteral("尚未导入角色 · 点击导入…"));
                connect(emptyAct, &QAction::triggered, this, [this] { manager_.pickAndImportAsset(true); });
            }
            return;
        }
        for (const auto& pet : pets) {
            auto* sub = activePetsMenu->addMenu(pet->roleName());
            pet->populateSubmenu(*sub);
        }
    });
    connect(&target, &QMenu::aboutToShow, this, [this, activePetsMenu] {
        activePetsMenu->setTitle(QStringLiteral("桌面角色（%1）").arg(manager_.pets().size()));
    });

    if (!manager_.pets().empty()) {
        auto* companionSub = addCompanionMenu(target, manager_.pets().front()->window(), manager_.focus());
        companionSub->setIcon(menuGlyphIcon(MenuGlyph::Companion));
    }

    target.addSeparator();

    auto* displayMenu = target.addMenu(menuGlyphIcon(MenuGlyph::Appearance), QStringLiteral("屏幕与布局"));
    displayMenu->setToolTipsVisible(true);
#ifdef Q_OS_MACOS
    auto* globalFollowSpace = displayMenu->addAction(QStringLiteral("跟随切换桌面"));
    globalFollowSpace->setCheckable(true);
    globalFollowSpace->setToolTip(QStringLiteral("开启后切换桌面空间时，桌宠从相邻一侧跃入新桌面并停留在桌面之间较近的一端"));
    connect(globalFollowSpace, &QAction::triggered, this, [this](bool checked) {
        manager_.setAllFollowSpaces(checked);
    });

    displayMenu->addSeparator();
#endif
    auto* layerHeader = displayMenu->addAction(QStringLiteral("全部桌宠窗口层级"));
    layerHeader->setEnabled(false);
    auto* globalLayerGroup = new QActionGroup(displayMenu);
    auto* globalTopLayer = displayMenu->addAction(QStringLiteral("保持置顶（始终浮现在最上层）"));
    globalTopLayer->setToolTip(QStringLiteral("桌宠始终浮现在所有窗口上方；点击和拖动桌宠不强抢本应用窗口焦点"));
    auto* globalNormalLayer = displayMenu->addAction(QStringLiteral("普通窗口（可被新窗口覆盖，点击即置前）"));
    globalNormalLayer->setToolTip(QStringLiteral("桌宠作为普通桌面窗口，会被新点击的任何窗口（含本应用窗口）覆盖，点击桌宠即可浮现最上层"));
    auto* globalSecondLayer = displayMenu->addAction(QStringLiteral("活跃窗口下第二层（正常被最上层窗口遮挡）"));
    globalSecondLayer->setToolTip(QStringLiteral("仅被当前最上层活跃窗口正常遮挡，不被旧窗口持续掩盖"));
    for (auto* act : {globalTopLayer, globalNormalLayer, globalSecondLayer}) {
        act->setCheckable(true);
        globalLayerGroup->addAction(act);
    }
    connect(globalLayerGroup, &QActionGroup::triggered, this, [this, globalTopLayer, globalNormalLayer](QAction* selected) {
        if (selected == globalTopLayer) {
            manager_.setAllLayerMode(PetWindowLayerMode::AlwaysOnTop);
        } else if (selected == globalNormalLayer) {
            manager_.setAllLayerMode(PetWindowLayerMode::Normal);
        } else {
            manager_.setAllLayerMode(PetWindowLayerMode::SecondLayer);
        }
    });
    displayMenu->addSeparator();

    connect(displayMenu->addAction(QStringLiteral("全部移到鼠标所在屏幕")), &QAction::triggered, this, [this] {
        if (const auto* screen = QGuiApplication::screenAt(QCursor::pos())) {
            if (manager_.stored().primaryScreenOnly()) {
                manager_.setPrimaryScreenOnly(false);
            }
            manager_.moveAllToDisplay(screen);
        }
    });
    connect(displayMenu->addAction(QStringLiteral("全部移到主屏幕")), &QAction::triggered, this, [this] {
        manager_.moveAllToDisplay(QGuiApplication::primaryScreen());
    });
    displayMenu->addSeparator();
    auto* displayPolicies = new QActionGroup(displayMenu);
    auto* currentDisplay = displayMenu->addAction(QStringLiteral("停留在当前所在屏幕"));
    auto* primaryDisplay = displayMenu->addAction(QStringLiteral("固定在主屏幕"));
    for (auto* act : {currentDisplay, primaryDisplay}) {
        act->setCheckable(true);
        displayPolicies->addAction(act);
    }
    connect(&target, &QMenu::aboutToShow, this,
            [this, currentDisplay, primaryDisplay,
#ifdef Q_OS_MACOS
             globalFollowSpace,
#endif
             globalTopLayer, globalNormalLayer, globalSecondLayer] {
        const bool primary = manager_.stored().primaryScreenOnly();
        primaryDisplay->setChecked(primary);
        currentDisplay->setChecked(!primary);
#ifdef Q_OS_MACOS
        QSignalBlocker b1(globalFollowSpace);
        globalFollowSpace->setChecked(manager_.allFollowSpaces());
#endif
        const auto mode = manager_.uniformLayerMode();
        QSignalBlocker b2(globalTopLayer);
        QSignalBlocker b3(globalNormalLayer);
        QSignalBlocker b4(globalSecondLayer);
        globalTopLayer->setChecked(mode == PetWindowLayerMode::AlwaysOnTop);
        globalNormalLayer->setChecked(mode == PetWindowLayerMode::Normal);
        globalSecondLayer->setChecked(mode == PetWindowLayerMode::SecondLayer);
    });
    connect(displayPolicies, &QActionGroup::triggered, this, [this, primaryDisplay](QAction* selected) {
        manager_.setPrimaryScreenOnly(selected == primaryDisplay);
    });

    auto* clickThroughAction = target.addAction(
        menuGlyphIcon(MenuGlyph::ClickThrough),
        QCoreApplication::translate("DesktopMenu", "鼠标穿透"));
    clickThroughAction->setCheckable(true);
    connect(clickThroughAction, &QAction::triggered, this, [this](bool checked) {
        manager_.setAllClickThrough(checked);
    });

    auto* visibilityAction = target.addAction(
        menuGlyphIcon(MenuGlyph::Visibility),
        QCoreApplication::translate("DesktopMenu", "隐藏桌宠"));
    connect(visibilityAction, &QAction::triggered, &manager_, &DesktopPetManager::toggleDesktopVisibility);

    connect(&target, &QMenu::aboutToShow, this, [this, visibilityAction, clickThroughAction] {
        visibilityAction->setText(manager_.isDesktopHidden()
            ? QCoreApplication::translate("DesktopMenu", "显示桌宠")
            : QCoreApplication::translate("DesktopMenu", "隐藏桌宠"));
        QSignalBlocker block(clickThroughAction);
        clickThroughAction->setChecked(manager_.anyClickThrough());
    });

    target.addSeparator();

    auto* assetsMenu = target.addMenu(menuGlyphIcon(MenuGlyph::ImportBackup), QStringLiteral("导入与备份"));
#ifdef Q_OS_MACOS
    connect(assetsMenu->addAction(QStringLiteral("导入图片或动图（智能抠图）…")),
            &QAction::triggered, this, [this] {
                QTimer::singleShot(0, &manager_, [this] { manager_.pickAndImportAsset(true); });
            });
#else
    connect(assetsMenu->addAction(QStringLiteral("导入图片或动图…")),
            &QAction::triggered, this, [this] {
                QTimer::singleShot(0, &manager_, [this] { manager_.pickAndImportAsset(false); });
            });
#endif
    connect(assetsMenu->addAction(QStringLiteral("原样导入并播放…")),
            &QAction::triggered, this, [this] {
                QTimer::singleShot(0, &manager_, [this] { manager_.pickAndImportAsset(false); });
            });
    assetsMenu->addSeparator();
    connect(assetsMenu->addAction(QStringLiteral("备份本地角色库…")),
            &QAction::triggered, this, [this] {
                QTimer::singleShot(0, &manager_, [this] { manager_.backupLibrary(); });
            });

    connect(assetsMenu->addAction(QStringLiteral("本地语音服务（TTS）…")),
            &QAction::triggered, this, [this] {
                QTimer::singleShot(0, &manager_, [this] {
                    if (!manager_.pets().empty()) {
                        showVoiceService(manager_.pets().front()->window());
                    }
                });
            });

    auto* appSettingsAction = target.addAction(menuGlyphIcon(MenuGlyph::Settings), QStringLiteral("偏好设置…"));
    if (isTrayMenu) {
        appSettingsAction->setMenuRole(QAction::NoRole);
    } else {
        appSettingsAction->setMenuRole(QAction::PreferencesRole);
        appSettingsAction->setShortcut(QKeySequence::Preferences);
    }
    connect(appSettingsAction, &QAction::triggered, this, [this] {
        QTimer::singleShot(0, &manager_, [this] { manager_.openPreferencesDialog(); });
    });

    if (isTrayMenu) {
        target.addSeparator();
    }
    auto* quitAction = target.addAction(
        menuGlyphIcon(MenuGlyph::Quit),
        QCoreApplication::translate("DesktopMenu", "退出 AuraPet"));
    if (isTrayMenu) {
        quitAction->setMenuRole(QAction::NoRole);
    } else {
        quitAction->setMenuRole(QAction::QuitRole);
        quitAction->setShortcut(QKeySequence::Quit);
    }
    connect(quitAction, &QAction::triggered, &manager_, &DesktopPetManager::requestQuit);

    applyAuraMenuTheme(target);
}
