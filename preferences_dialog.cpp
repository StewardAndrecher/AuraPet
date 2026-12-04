#include "preferences_dialog.h"
#include "desktop_pet_manager.h"
#include "focus_session.h"
#include "mac_companion_services.h"
#include "pet_keybindings.h"
#include "settings_store.h"
#include "voice_service_dialog.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QMetaObject>
#include <QPalette>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QtConcurrentRun>
#include <QVBoxLayout>

#include <cmath>
#include <memory>

namespace {

const auto reminderKey = QStringLiteral("focus/systemNotifications");

bool isDarkPalette(const QPalette& palette)
{
    return palette.color(QPalette::Window).lightness() < 128;
}

BehaviorTuning presetQuiet()
{
    BehaviorTuning t;
    t.activityRecoveryRate = 0.8;
    t.activityConsumptionRate = 1.2;
    t.restThreshold = 32.0;
    t.moveSpeedScale = 0.75;
    t.moveFrequencyScale = 0.55;
    t.exploreRangeScale = 0.75;
    t.allowCursorFollow = false;
    t.allowCursorFlee = false;
    t.proactiveSpeechEnabled = true;
    t.dailySpeechMinMin = 15;
    t.dailySpeechMaxMin = 30;
    t.playSpeechMinMin = 5;
    t.playSpeechMaxMin = 10;
    t.speechMinActivity = 45.0;
    t.flockLeaderIntervalSec = 40;
    t.multiPetBanterCooldownMin = 30;
    return t;
}

BehaviorTuning presetLively()
{
    BehaviorTuning t;
    t.activityRecoveryRate = 1.5;
    t.activityConsumptionRate = 0.85;
    t.restThreshold = 18.0;
    t.moveSpeedScale = 1.25;
    t.moveFrequencyScale = 1.65;
    t.exploreRangeScale = 1.30;
    t.allowCursorFollow = true;
    t.allowCursorFlee = true;
    t.proactiveSpeechEnabled = true;
    t.dailySpeechMinMin = 3;
    t.dailySpeechMaxMin = 7;
    t.playSpeechMinMin = 1;
    t.playSpeechMaxMin = 3;
    t.speechMinActivity = 25.0;
    t.flockLeaderIntervalSec = 14;
    t.multiPetBanterCooldownMin = 8;
    return t;
}

QLabel* makeHintLabel(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setWordWrap(true);
    label->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
    return label;
}

QLabel* makePageTitle(const QString& title, const QString& subtitle, QWidget* parent)
{
    auto* box = new QLabel(
        QStringLiteral("<div style='font-size:15px;font-weight:600;margin-bottom:2px;'>%1</div>"
                       "<div style='font-size:11px;color:gray;'>%2</div>")
            .arg(title.toHtmlEscaped(), subtitle.toHtmlEscaped()),
        parent);
    box->setTextFormat(Qt::RichText);
    box->setWordWrap(true);
    return box;
}

QScrollArea* wrapScrollablePage(QWidget*& outContainer, QVBoxLayout*& outLayout, QWidget* parent)
{
    auto* scroll = new QScrollArea(parent);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    outContainer = new QWidget(scroll);
    outLayout = new QVBoxLayout(outContainer);
    outLayout->setContentsMargins(20, 16, 20, 16);
    outLayout->setSpacing(12);
    scroll->setWidget(outContainer);
    return scroll;
}

QWidget* makeSliderRow(double minVal, double maxVal, double step, const QString& suffix,
                       QSlider*& outSlider, QDoubleSpinBox*& outSpin, QWidget* parent)
{
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    const int scale = qRound(1.0 / step);
    outSlider = new QSlider(Qt::Horizontal, row);
    outSlider->setRange(qRound(minVal * scale), qRound(maxVal * scale));
    outSlider->setSingleStep(1);

    outSpin = new QDoubleSpinBox(row);
    outSpin->setRange(minVal, maxVal);
    outSpin->setSingleStep(step);
    outSpin->setDecimals(step < 0.1 ? 2 : (step < 1.0 ? 1 : 0));
    outSpin->setSuffix(suffix);
    outSpin->setFixedWidth(84);

    QObject::connect(outSlider, &QSlider::valueChanged, outSpin, [outSpin, scale](int v) {
        const double dv = static_cast<double>(v) / scale;
        if (std::abs(outSpin->value() - dv) > 1e-4) {
            outSpin->setValue(dv);
        }
    });
    QObject::connect(outSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), outSlider, [outSlider, scale](double v) {
        const int iv = qRound(v * scale);
        if (outSlider->value() != iv) {
            outSlider->setValue(iv);
        }
    });

    layout->addWidget(outSlider, 1);
    layout->addWidget(outSpin);
    return row;
}

QWidget* makeRangeMinRow(int minLow, int maxHigh, const QString& unit,
                         QSpinBox*& outMin, QSpinBox*& outMax, QWidget* parent)
{
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    outMin = new QSpinBox(row);
    outMin->setRange(minLow, maxHigh);
    outMin->setSuffix(unit);
    outMin->setFixedWidth(88);

    auto* dash = new QLabel(QStringLiteral("~"), row);

    outMax = new QSpinBox(row);
    outMax->setRange(minLow, maxHigh);
    outMax->setSuffix(unit);
    outMax->setFixedWidth(88);

    QObject::connect(outMin, qOverload<int>(&QSpinBox::valueChanged), outMax, [outMax](int v) {
        if (outMax->value() < v) {
            outMax->setValue(v);
        }
    });
    QObject::connect(outMax, qOverload<int>(&QSpinBox::valueChanged), outMin, [outMin](int v) {
        if (outMin->value() > v) {
            outMin->setValue(v);
        }
    });

    layout->addWidget(outMin);
    layout->addWidget(dash);
    layout->addWidget(outMax);
    layout->addStretch(1);
    return row;
}

} // namespace

PreferencesDialog::PreferencesDialog(DesktopPetManager& manager,
                                     const HotkeyPreferencesBridge& hotkeys,
                                     QWidget* parent)
    : QDialog(parent), manager_(manager), hotkeys_(hotkeys)
{
    setWindowTitle(QStringLiteral("AuraPet 偏好设置"));
    resize(740, 560);
    setMinimumSize(640, 460);

    const bool dark = isDarkPalette(palette());

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* body = new QHBoxLayout;
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(0);

    // Left Sidebar
    auto* sidebar = new QListWidget(this);
    sidebar->setFixedWidth(168);
    sidebar->setFrameShape(QFrame::NoFrame);
    sidebar->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    sidebar->setFocusPolicy(Qt::NoFocus);
    sidebar->setStyleSheet(dark
        ? QStringLiteral(
            "QListWidget { background: #1E2026; border-right: 1px solid rgba(255,255,255,0.08); padding: 12px 8px; outline: none; }"
            "QListWidget::item { color: #CFD4DE; padding: 9px 12px; margin: 2px 0; border-radius: 7px; font-size: 13px; }"
            "QListWidget::item:hover { background: rgba(255,255,255,0.06); }"
            "QListWidget::item:selected { background: rgba(232,176,92,0.22); color: #FCE3B4; font-weight: 600; }")
        : QStringLiteral(
            "QListWidget { background: #F1F2F6; border-right: 1px solid rgba(0,0,0,0.08); padding: 12px 8px; outline: none; }"
            "QListWidget::item { color: #313540; padding: 9px 12px; margin: 2px 0; border-radius: 7px; font-size: 13px; }"
            "QListWidget::item:hover { background: rgba(0,0,0,0.045); }"
            "QListWidget::item:selected { background: rgba(218,152,56,0.18); color: #8A5410; font-weight: 600; }"));

    sidebar->addItem(QStringLiteral("统一开关"));
    sidebar->addItem(QStringLiteral("常规与外观"));
    sidebar->addItem(QStringLiteral("行为与频率"));
    sidebar->addItem(QStringLiteral("对话与语音"));
    sidebar->addItem(QStringLiteral("多宠协作"));
    sidebar->addItem(QStringLiteral("快捷键"));
    sidebar->addItem(QStringLiteral("系统与更新"));

    auto* stack = new QStackedWidget(this);
    body->addWidget(sidebar);
    body->addWidget(stack, 1);
    root->addLayout(body, 1);

    // =========================================================================
    // Page 0: 统一开关（全体桌宠总控 + 视觉主体固定锚点基准）
    // =========================================================================
    QWidget* unifiedContainer = nullptr;
    QVBoxLayout* unifiedLayout = nullptr;
    stack->addWidget(wrapScrollablePage(unifiedContainer, unifiedLayout, stack));
    unifiedLayout->addWidget(makePageTitle(
        QStringLiteral("统一开关"),
        QStringLiteral("一键统一控制所有已出场桌宠的自动发言、活动状态、窗口层级与视觉主体基准大小。"),
        unifiedContainer));

    auto* uSpeechGroup = new QGroupBox(QStringLiteral("发言与静音总控"), unifiedContainer);
    auto* uSpeechBox = new QVBoxLayout(uSpeechGroup);
    auto* unifiedAutoSpeakCheck = new QCheckBox(QStringLiteral("允许桌宠自动发言（空闲时主动开口搭话）"), uSpeechGroup);
    auto* unifiedBanterCheck = new QCheckBox(QStringLiteral("允许桌宠间 AI 互相搭话"), uSpeechGroup);
    auto* unifiedDndCheck = new QCheckBox(QStringLiteral("全局免打扰（全体静音并暂停主动弹窗）"), uSpeechGroup);
    uSpeechBox->addWidget(unifiedAutoSpeakCheck);
    uSpeechBox->addWidget(unifiedBanterCheck);
    uSpeechBox->addWidget(unifiedDndCheck);
    uSpeechBox->addWidget(makeHintLabel(
        QStringLiteral("关闭「允许桌宠自动发言」后，所有桌宠不会再主动冒泡，仅在你点击聊天或双击时回复。"), uSpeechGroup));
    unifiedLayout->addWidget(uSpeechGroup);

    auto* uPetGroup = new QGroupBox(QStringLiteral("全体桌宠行为与窗口总控"), unifiedContainer);
    auto* uPetGrid = new QGridLayout(uPetGroup);
    uPetGrid->setHorizontalSpacing(14);
    uPetGrid->setVerticalSpacing(8);
    auto* unifiedRoamCheck = new QCheckBox(QStringLiteral("全体开启自由漫步"), uPetGroup);
    auto* unifiedLockCheck = new QCheckBox(QStringLiteral("全体原地锁定"), uPetGroup);
    auto* unifiedTopCheck = new QCheckBox(QStringLiteral("全体保持浮现在最上层"), uPetGroup);
    auto* unifiedClickThroughCheck = new QCheckBox(QStringLiteral("全体开启鼠标穿透"), uPetGroup);
    auto* unifiedPrimaryOnlyCheck = new QCheckBox(QStringLiteral("全部固定在主屏幕"), uPetGroup);
    uPetGrid->addWidget(unifiedRoamCheck, 0, 0);
    uPetGrid->addWidget(unifiedLockCheck, 0, 1);
    uPetGrid->addWidget(unifiedTopCheck, 1, 0);
    uPetGrid->addWidget(unifiedClickThroughCheck, 1, 1);
    uPetGrid->addWidget(unifiedPrimaryOnlyCheck, 2, 0);
#ifdef Q_OS_MACOS
    auto* unifiedFollowSpaceCheck = new QCheckBox(QStringLiteral("全体跟随切换桌面"), uPetGroup);
    uPetGrid->addWidget(unifiedFollowSpaceCheck, 2, 1);
#endif
    unifiedLayout->addWidget(uPetGroup);

    auto* uVisualGroup = new QGroupBox(QStringLiteral("GIF 视觉主体统一基准与固定锚点"), unifiedContainer);
    auto* uVisualBox = new QVBoxLayout(uVisualGroup);
    auto* unifiedNormalizeVisualCheck = new QCheckBox(QStringLiteral("按视觉主体统一桌宠基准大小（自动忽略透明留白）"), uVisualGroup);
    uVisualBox->addWidget(unifiedNormalizeVisualCheck);
    auto* uVisualForm = new QFormLayout;
    uVisualForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    QSlider* visualHeightSlider = nullptr;
    QDoubleSpinBox* visualHeightSpin = nullptr;
    auto* visualHeightRow = makeSliderRow(100.0, 280.0, 5.0, QStringLiteral(" px"), visualHeightSlider, visualHeightSpin, uVisualGroup);
    uVisualForm->addRow(QStringLiteral("统一视觉目标尺寸"), visualHeightRow);
    uVisualBox->addLayout(uVisualForm);
    uVisualBox->addWidget(makeHintLabel(
        QStringLiteral("自动扫描多帧不透明主体并锁定底部中心锚点：即使不同 GIF 画布大小悬殊或动画中途伸缩，集合排列与多宠间距也能对齐脚底、避免重叠或空隙过大。"),
        uVisualGroup));

    auto* uQuickBtnRow = new QHBoxLayout;
    auto* resetAllScaleBtn = new QPushButton(QStringLiteral("全部恢复 100% 缩放"), uVisualGroup);
    auto* releaseAllBtn = new QPushButton(QStringLiteral("一键解除集合与锁定"), uVisualGroup);
    uQuickBtnRow->addWidget(resetAllScaleBtn);
    uQuickBtnRow->addWidget(releaseAllBtn);
    uQuickBtnRow->addStretch(1);
    uVisualBox->addLayout(uQuickBtnRow);
    unifiedLayout->addWidget(uVisualGroup);
    unifiedLayout->addStretch(1);

    // =========================================================================
    // Page 1: 常规与外观
    // =========================================================================
    QWidget* generalContainer = nullptr;
    QVBoxLayout* generalLayout = nullptr;
    stack->addWidget(wrapScrollablePage(generalContainer, generalLayout, stack));
    generalLayout->addWidget(makePageTitle(
        QStringLiteral("常规与外观"),
#ifdef Q_OS_MACOS
        QStringLiteral("调整活力条显示、专注计时表现与跨桌面切换动画。"),
#else
        QStringLiteral("调整活力条显示与专注计时表现。"),
#endif
        generalContainer));

    auto* displayGroup = new QGroupBox(QStringLiteral("桌面显示"), generalContainer);
    auto* displayBox = new QVBoxLayout(displayGroup);
    auto* showMeterCheck = new QCheckBox(QStringLiteral("显示活力条"), displayGroup);
    displayBox->addWidget(showMeterCheck);
    displayBox->addWidget(makeHintLabel(QStringLiteral("取消勾选后，悬停、点击或投喂桌宠时均不再浮现活力条。"), displayGroup));
    generalLayout->addWidget(displayGroup);

    auto* focusGroup = new QGroupBox(QStringLiteral("专注计时桌宠表现"), generalContainer);
    auto* focusBox = new QVBoxLayout(focusGroup);
    auto* focusMicroRadio = new QRadioButton(QStringLiteral("静伴微动（小幅低频，不打扰）"), focusGroup);
    auto* focusStillRadio = new QRadioButton(QStringLiteral("完全静止"), focusGroup);
    auto* focusBtnGroup = new QButtonGroup(focusGroup);
    focusBtnGroup->addButton(focusMicroRadio, static_cast<int>(FocusMotionPolicy::GentleMicroMove));
    focusBtnGroup->addButton(focusStillRadio, static_cast<int>(FocusMotionPolicy::CompletelyStill));
    focusBox->addWidget(focusMicroRadio);
    focusBox->addWidget(focusStillRadio);
    focusBox->addWidget(makeHintLabel(QStringLiteral("专注计时期间桌宠保持静音且不主动弹窗；可选择原地轻柔微动或完全静止。"), focusGroup));
    generalLayout->addWidget(focusGroup);

#ifdef Q_OS_MACOS
    auto* transitGroup = new QGroupBox(QStringLiteral("跨桌面进入动作"), generalContainer);
    auto* transitBox = new QVBoxLayout(transitGroup);
    auto* transitMixedRadio = new QRadioButton(QStringLiteral("随机组合（跳动与正常移动）"), transitGroup);
    auto* transitJumpRadio = new QRadioButton(QStringLiteral("仅跳动进入"), transitGroup);
    auto* transitWalkRadio = new QRadioButton(QStringLiteral("仅正常移动"), transitGroup);
    auto* transitBtnGroup = new QButtonGroup(transitGroup);
    transitBtnGroup->addButton(transitMixedRadio, static_cast<int>(SpaceTransitMode::MixedRandom));
    transitBtnGroup->addButton(transitJumpRadio, static_cast<int>(SpaceTransitMode::JumpOnly));
    transitBtnGroup->addButton(transitWalkRadio, static_cast<int>(SpaceTransitMode::WalkOnly));
    transitBox->addWidget(transitMixedRadio);
    transitBox->addWidget(transitJumpRadio);
    transitBox->addWidget(transitWalkRadio);
    transitBox->addWidget(makeHintLabel(QStringLiteral("开启「跟随桌面」后，切换 macOS 桌面空间时桌宠入场的动作风格。"), transitGroup));
    generalLayout->addWidget(transitGroup);
#endif
    generalLayout->addStretch(1);

    connect(showMeterCheck, &QCheckBox::toggled, this, [this](bool on) { manager_.setShowActivityMeter(on); });
    connect(focusBtnGroup, &QButtonGroup::idClicked, this, [this](int id) {
        manager_.setFocusMotionPolicy(static_cast<FocusMotionPolicy>(id));
    });
#ifdef Q_OS_MACOS
    connect(transitBtnGroup, &QButtonGroup::idClicked, this, [this](int id) {
        manager_.setSpaceTransitMode(static_cast<SpaceTransitMode>(id));
    });
#endif

    // =========================================================================
    // Page 1: 行为与频率
    // =========================================================================
    QWidget* behaviorContainer = nullptr;
    QVBoxLayout* behaviorLayout = nullptr;
    stack->addWidget(wrapScrollablePage(behaviorContainer, behaviorLayout, stack));
    behaviorLayout->addWidget(makePageTitle(
        QStringLiteral("行为与频率"),
        QStringLiteral("微调活跃值波动、走动频率与主动搭话节奏，修改后实时生效。"),
        behaviorContainer));

    auto* presetRow = new QHBoxLayout;
    presetRow->setSpacing(8);
    presetRow->addWidget(new QLabel(QStringLiteral("一键预设："), behaviorContainer));
    auto* quietBtn = new QPushButton(QStringLiteral("安静陪伴"), behaviorContainer);
    auto* balancedBtn = new QPushButton(QStringLiteral("默认平衡"), behaviorContainer);
    auto* livelyBtn = new QPushButton(QStringLiteral("元气活泼"), behaviorContainer);
    presetRow->addWidget(quietBtn);
    presetRow->addWidget(balancedBtn);
    presetRow->addWidget(livelyBtn);
    presetRow->addStretch(1);
    behaviorLayout->addLayout(presetRow);

    auto* actGroup = new QGroupBox(QStringLiteral("活跃值节律"), behaviorContainer);
    auto* actForm = new QFormLayout(actGroup);
    actForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    QSlider* recSlider = nullptr;
    QDoubleSpinBox* recSpin = nullptr;
    actForm->addRow(QStringLiteral("静歇恢复速率"),
                    makeSliderRow(0.2, 3.0, 0.1, QStringLiteral("x"), recSlider, recSpin, actGroup));
    QSlider* conSlider = nullptr;
    QDoubleSpinBox* conSpin = nullptr;
    actForm->addRow(QStringLiteral("走动消耗速率"),
                    makeSliderRow(0.2, 3.0, 0.1, QStringLiteral("x"), conSlider, conSpin, actGroup));
    QSlider* restSlider = nullptr;
    QDoubleSpinBox* restSpin = nullptr;
    actForm->addRow(QStringLiteral("低活力自动歇息阈值"),
                    makeSliderRow(10.0, 50.0, 1.0, QStringLiteral("%"), restSlider, restSpin, actGroup));
    actForm->addRow(makeHintLabel(QStringLiteral("降低恢复或提高消耗可让活力条更有起伏感，低于阈值后会主动停下休息。"), actGroup));
    behaviorLayout->addWidget(actGroup);

    auto* motionGroup = new QGroupBox(QStringLiteral("移动规律与频率"), behaviorContainer);
    auto* motionForm = new QFormLayout(motionGroup);
    motionForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    QSlider* freqSlider = nullptr;
    QDoubleSpinBox* freqSpin = nullptr;
    motionForm->addRow(QStringLiteral("移动频率倍率"),
                       makeSliderRow(0.3, 2.5, 0.05, QStringLiteral("x"), freqSlider, freqSpin, motionGroup));
    QSlider* speedSlider = nullptr;
    QDoubleSpinBox* speedSpin = nullptr;
    motionForm->addRow(QStringLiteral("移动速度倍率"),
                       makeSliderRow(0.4, 2.0, 0.05, QStringLiteral("x"), speedSlider, speedSpin, motionGroup));
    QSlider* rangeSlider = nullptr;
    QDoubleSpinBox* rangeSpin = nullptr;
    motionForm->addRow(QStringLiteral("探索步幅倍率"),
                       makeSliderRow(0.4, 2.0, 0.05, QStringLiteral("x"), rangeSlider, rangeSpin, motionGroup));
    auto* followCheck = new QCheckBox(QStringLiteral("允许好奇跟随鼠标（日常 / 互动模式）"), motionGroup);
    auto* fleeCheck = new QCheckBox(QStringLiteral("鼠标快速划过时轻快躲避（互动模式）"), motionGroup);
    motionForm->addRow(QString(), followCheck);
    motionForm->addRow(QString(), fleeCheck);
    behaviorLayout->addWidget(motionGroup);

    auto* speechGroup = new QGroupBox(QStringLiteral("主动对话频率"), behaviorContainer);
    auto* speechForm = new QFormLayout(speechGroup);
    speechForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    auto* speechEnableCheck = new QCheckBox(QStringLiteral("允许桌宠空闲时主动开口搭话"), speechGroup);
    speechForm->addRow(QString(), speechEnableCheck);
    QSpinBox* dailyMinSpin = nullptr;
    QSpinBox* dailyMaxSpin = nullptr;
    auto* dailyRow = makeRangeMinRow(1, 120, QStringLiteral(" 分钟"), dailyMinSpin, dailyMaxSpin, speechGroup);
    speechForm->addRow(QStringLiteral("日常模式搭话间隔"), dailyRow);
    QSpinBox* playMinSpin = nullptr;
    QSpinBox* playMaxSpin = nullptr;
    auto* playRow = makeRangeMinRow(1, 60, QStringLiteral(" 分钟"), playMinSpin, playMaxSpin, speechGroup);
    speechForm->addRow(QStringLiteral("互动模式搭话间隔"), playRow);
    QSlider* speechActSlider = nullptr;
    QDoubleSpinBox* speechActSpin = nullptr;
    auto* speechActRow = makeSliderRow(0.0, 80.0, 5.0, QStringLiteral("%"), speechActSlider, speechActSpin, speechGroup);
    speechForm->addRow(QStringLiteral("主动搭话最低活跃值"), speechActRow);
    behaviorLayout->addWidget(speechGroup);
    behaviorLayout->addStretch(1);

    // =========================================================================
    // Page 2: 对话与语音
    // =========================================================================
    QWidget* voiceContainer = nullptr;
    QVBoxLayout* voiceLayout = nullptr;
    stack->addWidget(wrapScrollablePage(voiceContainer, voiceLayout, stack));
    voiceLayout->addWidget(makePageTitle(
        QStringLiteral("对话与语音"),
        QStringLiteral("配置聊天等待反馈体验，以及本机千问语音模型的动态并发与内存回收策略。"),
        voiceContainer));

    auto* waitGroup = new QGroupBox(QStringLiteral("对话等待反馈（可选）"), voiceContainer);
    auto* waitBox = new QVBoxLayout(waitGroup);
    auto* roleCueCheck = new QCheckBox(QStringLiteral("长等待时显示角色思考提示"), waitGroup);
    waitBox->addWidget(roleCueCheck);
    waitBox->addWidget(makeHintLabel(QStringLiteral("等待超过 1.6 秒未出首字时，在思考气泡轻柔显示如「（略作思索）」，正式回复到达即替换且不写入聊天记录。"), waitGroup));
    auto* sendSoundCheck = new QCheckBox(QStringLiteral("发送消息轻提示音"), waitGroup);
    waitBox->addWidget(sendSoundCheck);
    waitBox->addWidget(makeHintLabel(QStringLiteral("回车发送消息时播放一声轻柔系统提示音，免打扰时自动静音。"), waitGroup));
    voiceLayout->addWidget(waitGroup);

    auto* qwenGroup = new QGroupBox(QStringLiteral("本机千问语音调度"), voiceContainer);
    auto* qwenBox = new QVBoxLayout(qwenGroup);
    auto* idleUnloadCheck = new QCheckBox(QStringLiteral("闲置自动释放千问模型（10 分钟省内存）"), qwenGroup);
    qwenBox->addWidget(idleUnloadCheck);
    qwenBox->addWidget(makeHintLabel(QStringLiteral("关闭时保持 1 个常驻模型以实现秒级开口（默认）；开启后连续 10 分钟无人说话自动释放模型省内存，下次开口自动唤醒。"), qwenGroup));

    auto* workerTitle = new QLabel(QStringLiteral("千问并发模型上限："), qwenGroup);
    workerTitle->setStyleSheet(QStringLiteral("margin-top: 6px; font-weight: 600;"));
    qwenBox->addWidget(workerTitle);
    auto* worker1Radio = new QRadioButton(QStringLiteral("1 个模型（省内存 · 串行有序播放，默认）"), qwenGroup);
    auto* worker2Radio = new QRadioButton(QStringLiteral("2 个模型（支持 2 只桌宠同时聊天 · 闲置 3 分钟自动回收）"), qwenGroup);
    auto* worker3Radio = new QRadioButton(QStringLiteral("3 个模型（支持 3 只桌宠同时聊天 · 建议 24GB+ 内存）"), qwenGroup);
    auto* workerBtnGroup = new QButtonGroup(qwenGroup);
    workerBtnGroup->addButton(worker1Radio, 1);
    workerBtnGroup->addButton(worker2Radio, 2);
    workerBtnGroup->addButton(worker3Radio, 3);
    qwenBox->addWidget(worker1Radio);
    qwenBox->addWidget(worker2Radio);
    qwenBox->addWidget(worker3Radio);

    auto* serviceBtnRow = new QHBoxLayout;
    auto* openVoiceServiceBtn = new QPushButton(QStringLiteral("打开本地语音服务管理…"), qwenGroup);
    serviceBtnRow->addWidget(openVoiceServiceBtn);
    serviceBtnRow->addStretch(1);
    qwenBox->addLayout(serviceBtnRow);
    voiceLayout->addWidget(qwenGroup);
    voiceLayout->addStretch(1);

    connect(roleCueCheck, &QCheckBox::toggled, this, [this](bool on) { manager_.setChatRoleWaitCue(on); });
    connect(sendSoundCheck, &QCheckBox::toggled, this, [this](bool on) { manager_.setChatSendSound(on); });
    connect(idleUnloadCheck, &QCheckBox::toggled, this, [this](bool on) { manager_.setQwenIdleUnloadEnabled(on); });
    connect(workerBtnGroup, &QButtonGroup::idClicked, this, [this](int count) { manager_.setQwenMaxWorkers(count); });
    connect(openVoiceServiceBtn, &QPushButton::clicked, this, [this] { showVoiceService(*this); });

    // =========================================================================
    // Page 3: 多宠协作
    // =========================================================================
    QWidget* flockContainer = nullptr;
    QVBoxLayout* flockLayout = nullptr;
    stack->addWidget(wrapScrollablePage(flockContainer, flockLayout, stack));
    flockLayout->addWidget(makePageTitle(
        QStringLiteral("多宠协作"),
        QStringLiteral("控制同屏多只桌宠的群体巡游、个人空间排斥、擦肩互动与 AI 互相搭话节奏。"),
        flockContainer));

    auto* flockSwitchGroup = new QGroupBox(QStringLiteral("联动开关"), flockContainer);
    auto* flockSwitchBox = new QVBoxLayout(flockSwitchGroup);
    auto* flockEnableCheck = new QCheckBox(QStringLiteral("启用多宠群体协作与微联动"), flockSwitchGroup);
    flockSwitchBox->addWidget(flockEnableCheck);
    flockSwitchBox->addWidget(makeHintLabel(QStringLiteral("开启后，多只桌宠会自动保持个人空间不重叠、偶发结伴巡游、擦肩打招呼并避开活跃聊天气泡。"), flockSwitchGroup));
    auto* banterEnableCheck = new QCheckBox(QStringLiteral("允许桌宠间 AI 偶尔搭话（1 来 1 回）"), flockSwitchGroup);
    flockSwitchBox->addWidget(banterEnableCheck);
    flockSwitchBox->addWidget(makeHintLabel(QStringLiteral("空闲且非专注时，偶尔触发一次双宠 1 来 1 回简短角色对话（共享单麦锁，不抢麦）。"), flockSwitchGroup));
    flockLayout->addWidget(flockSwitchGroup);

    auto* flockRateGroup = new QGroupBox(QStringLiteral("多宠联动频率"), flockContainer);
    auto* flockRateForm = new QFormLayout(flockRateGroup);
    auto* leaderSpin = new QSpinBox(flockRateGroup);
    leaderSpin->setRange(8, 120);
    leaderSpin->setSuffix(QStringLiteral(" 秒"));
    leaderSpin->setFixedWidth(106);
    flockRateForm->addRow(QStringLiteral("结伴巡游领队尝试间隔"), leaderSpin);
    auto* banterSpin = new QSpinBox(flockRateGroup);
    banterSpin->setRange(3, 60);
    banterSpin->setSuffix(QStringLiteral(" 分钟"));
    banterSpin->setFixedWidth(106);
    flockRateForm->addRow(QStringLiteral("双宠 AI 搭话冷却时间"), banterSpin);
    flockLayout->addWidget(flockRateGroup);
    flockLayout->addStretch(1);

    connect(flockEnableCheck, &QCheckBox::toggled, this, [this, banterEnableCheck, flockRateGroup](bool on) {
        manager_.setMultiPetFlockEnabled(on);
        banterEnableCheck->setEnabled(on);
        flockRateGroup->setEnabled(on);
    });
    connect(banterEnableCheck, &QCheckBox::toggled, this, [this](bool on) {
        manager_.setMultiPetAiBanterEnabled(on);
    });

    // =========================================================================
    // Page 4: 快捷键（桌宠行为双绑定位 + 全局快捷键）
    // =========================================================================
    QWidget* keysContainer = nullptr;
    QVBoxLayout* keysLayout = nullptr;
    stack->addWidget(wrapScrollablePage(keysContainer, keysLayout, stack));
    keysLayout->addWidget(makePageTitle(
        QStringLiteral("快捷键"),
        QStringLiteral("自由绑定或解除每个桌宠行为的按键，每个行为支持两个独立绑定位，实时生效。"),
        keysContainer));

    auto* petKeyGroup = new QGroupBox(QStringLiteral("桌宠行为快捷键（双绑定位）"), keysContainer);
    auto* petKeyBox = new QVBoxLayout(petKeyGroup);
    petKeyBox->addWidget(makeHintLabel(
        QStringLiteral("鼠标指向或选中任意桌宠后按下对应按键即可触发（输入文字时自动暂停单键拦截）。点击输入框录制按键，点击 × 可随时解除绑定。"),
        petKeyGroup));

    auto* keyGrid = new QGridLayout;
    keyGrid->setHorizontalSpacing(8);
    keyGrid->setVerticalSpacing(8);
    auto* colAct = new QLabel(QStringLiteral("桌宠行为"), petKeyGroup);
    auto* colSlot1 = new QLabel(QStringLiteral("主按键（位 1）"), petKeyGroup);
    auto* colSlot2 = new QLabel(QStringLiteral("备用按键（位 2）"), petKeyGroup);
    for (auto* hdr : {colAct, colSlot1, colSlot2}) {
        QFont f = hdr->font();
        f.setBold(true);
        hdr->setFont(f);
    }
    keyGrid->addWidget(colAct, 0, 0);
    keyGrid->addWidget(colSlot1, 0, 1);
    keyGrid->addWidget(colSlot2, 0, 2);

    struct BindingRowWidgets {
        PetActionId id;
        QKeySequenceEdit* edit1 = nullptr;
        QKeySequenceEdit* edit2 = nullptr;
    };
    auto bindingRows = std::make_shared<QList<BindingRowWidgets>>();
    auto loadingKeys = std::make_shared<bool>(false);

    const auto& petActions = availablePetActions();
    for (int i = 0; i < petActions.size(); ++i) {
        const auto& desc = petActions[i];
        const int r = i + 1;
        auto* nameLbl = new QLabel(desc.label, petKeyGroup);
        nameLbl->setToolTip(desc.description);
        keyGrid->addWidget(nameLbl, r, 0);

        auto makeSlotWidget = [&](QKeySequenceEdit*& outEdit) -> QWidget* {
            auto* cell = new QWidget(petKeyGroup);
            auto* row = new QHBoxLayout(cell);
            row->setContentsMargins(0, 0, 0, 0);
            row->setSpacing(4);
            outEdit = new QKeySequenceEdit(cell);
            outEdit->setMaximumSequenceLength(1);
            outEdit->setMinimumWidth(115);
            outEdit->setToolTip(QStringLiteral("点击后按下单个按键或组合键即可绑定"));
            auto* clearBtn = new QPushButton(QStringLiteral("×"), cell);
            clearBtn->setFixedWidth(26);
            clearBtn->setToolTip(QStringLiteral("解除此槽位按键绑定"));
            connect(clearBtn, &QPushButton::clicked, outEdit, [outEdit] {
                outEdit->clear();
            });
            row->addWidget(outEdit, 1);
            row->addWidget(clearBtn);
            return cell;
        };

        BindingRowWidgets rowWidgets;
        rowWidgets.id = desc.id;
        keyGrid->addWidget(makeSlotWidget(rowWidgets.edit1), r, 1);
        keyGrid->addWidget(makeSlotWidget(rowWidgets.edit2), r, 2);
        bindingRows->append(rowWidgets);

        const PetActionId actionId = desc.id;
        auto* e1 = rowWidgets.edit1;
        auto* e2 = rowWidgets.edit2;
        const auto persistRow = [this, loadingKeys, actionId, e1, e2] {
            if (*loadingKeys) {
                return;
            }
            PetActionBinding b;
            b.primary = e1->keySequence();
            b.secondary = e2->keySequence();
            savePetKeybinding(manager_.stored().native(), actionId, b);
        };
        connect(e1, &QKeySequenceEdit::keySequenceChanged, this, [persistRow](const QKeySequence&) { persistRow(); });
        connect(e2, &QKeySequenceEdit::keySequenceChanged, this, [persistRow](const QKeySequence&) { persistRow(); });
    }
    keyGrid->setColumnStretch(0, 1);
    petKeyBox->addLayout(keyGrid);

    auto* keyActionBar = new QHBoxLayout;
    auto* resetKeysBtn = new QPushButton(QStringLiteral("恢复默认按键"), petKeyGroup);
    auto* clearAllKeysBtn = new QPushButton(QStringLiteral("全部解除绑定"), petKeyGroup);
    keyActionBar->addWidget(resetKeysBtn);
    keyActionBar->addWidget(clearAllKeysBtn);
    keyActionBar->addStretch(1);
    petKeyBox->addLayout(keyActionBar);
    keysLayout->addWidget(petKeyGroup);

    auto loadKeysIntoUi = [this, bindingRows, loadingKeys] {
        *loadingKeys = true;
        for (const auto& row : *bindingRows) {
            const auto b = loadPetKeybinding(manager_.stored().native(), row.id);
            row.edit1->setKeySequence(b.primary);
            row.edit2->setKeySequence(b.secondary);
        }
        *loadingKeys = false;
    };
    connect(resetKeysBtn, &QPushButton::clicked, this, [this, loadKeysIntoUi] {
        resetAllPetKeybindings(manager_.stored().native());
        loadKeysIntoUi();
    });
    connect(clearAllKeysBtn, &QPushButton::clicked, this, [this, loadKeysIntoUi] {
        clearAllPetKeybindings(manager_.stored().native());
        loadKeysIntoUi();
    });

    auto* hotkeyGroup = new QGroupBox(QStringLiteral("全局系统快捷键"), keysContainer);
    auto* hotkeyBox = new QVBoxLayout(hotkeyGroup);
    auto* hotkeyCheck = new QCheckBox(QStringLiteral("启用全局快捷键"), hotkeyGroup);
    auto* hotkeyStatusLabel = new QLabel(hotkeyGroup);
    hotkeyStatusLabel->setStyleSheet(QStringLiteral("color: #C95E4B; font-size: 11px;"));
    hotkeyStatusLabel->setVisible(false);
    hotkeyBox->addWidget(hotkeyCheck);
    hotkeyBox->addWidget(hotkeyStatusLabel);
    auto* shortcutForm = new QFormLayout;
    shortcutForm->setContentsMargins(16, 4, 0, 0);
    shortcutForm->setSpacing(6);
    for (const auto& pair : hotkeys_.shortcuts) {
        auto* chordLbl = new QLabel(pair.first, hotkeyGroup);
        chordLbl->setStyleSheet(QStringLiteral("font-family: Menlo, Consolas, 'Cascadia Mono', monospace; font-weight: 600;"));
        shortcutForm->addRow(chordLbl, new QLabel(pair.second, hotkeyGroup));
    }
    hotkeyBox->addLayout(shortcutForm);
    hotkeyGroup->setVisible(static_cast<bool>(hotkeys_.isEnabled));
    keysLayout->addWidget(hotkeyGroup);
    keysLayout->addStretch(1);

    // =========================================================================
    // Page 5: 系统与更新
    // =========================================================================
    QWidget* sysContainer = nullptr;
    QVBoxLayout* sysLayout = nullptr;
    stack->addWidget(wrapScrollablePage(sysContainer, sysLayout, stack));
    sysLayout->addWidget(makePageTitle(
        QStringLiteral("系统与更新"),
        QStringLiteral("管理开机自启、系统专注通知与版本更新。"),
        sysContainer));

    auto* sysGroup = new QGroupBox(QStringLiteral("启动与通知"), sysContainer);
    auto* sysBox = new QVBoxLayout(sysGroup);
    auto* loginCheck = new QCheckBox(QStringLiteral("登录时启动 AuraPet"), sysGroup);
    auto* loginHint = makeHintLabel(QStringLiteral("正在检查系统登录项状态…"), sysGroup);
    auto* notifyCheck = new QCheckBox(QStringLiteral("专注和休息的系统通知"), sysGroup);
    sysBox->addWidget(loginCheck);
    sysBox->addWidget(loginHint);
    sysBox->addWidget(notifyCheck);
    sysLayout->addWidget(sysGroup);

    auto* aboutGroup = new QGroupBox(QStringLiteral("关于与更新"), sysContainer);
    auto* aboutRow = new QHBoxLayout(aboutGroup);
    aboutRow->addWidget(new QLabel(QStringLiteral("当前版本：AuraPet %1").arg(QStringLiteral(AURAPET_VERSION)), aboutGroup));
    aboutRow->addStretch(1);
    auto* updateBtn = new QPushButton(QStringLiteral("查看新版本…"), aboutGroup);
    aboutRow->addWidget(updateBtn);
    sysLayout->addWidget(aboutGroup);
    sysLayout->addStretch(1);

    auto refreshLoginAsync = [loginCheck, loginHint](bool force) {
        static LoginItemState cached = LoginItemState::Off;
        static qint64 fetchedAt = 0;
        const auto apply = [loginCheck, loginHint](LoginItemState s) {
            QSignalBlocker b(loginCheck);
            loginCheck->setEnabled(s != LoginItemState::Unavailable);
            loginCheck->setChecked(s == LoginItemState::Enabled || s == LoginItemState::NeedsApproval);
            if (s == LoginItemState::Enabled) loginHint->setText(QStringLiteral("已开启开机自启。"));
            else if (s == LoginItemState::NeedsApproval) loginHint->setText(QStringLiteral("需要在「系统设置 → 登录项」中允许 AuraPet。"));
            else if (s == LoginItemState::Unavailable) loginHint->setText(QStringLiteral("当前安装方式暂不支持系统登录项。"));
            else loginHint->setText(QStringLiteral("未开启开机自启。"));
        };
        apply(cached);
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (!force && fetchedAt != 0 && nowMs - fetchedAt < 8000) {
            return;
        }
        const QPointer<QCheckBox> gCheck(loginCheck);
        const QPointer<QLabel> gHint(loginHint);
        (void)QtConcurrent::run([gCheck, gHint, apply] {
            const auto state = loginItemState();
            QMetaObject::invokeMethod(qApp, [gCheck, gHint, state, apply] {
                cached = state;
                fetchedAt = QDateTime::currentMSecsSinceEpoch();
                if (gCheck && gHint) {
                    apply(state);
                }
            }, Qt::QueuedConnection);
        });
    };

    connect(loginCheck, &QCheckBox::toggled, this, [this, refreshLoginAsync](bool on) {
        QString error;
        if (!setLoginItem(on, error)) {
            QMessageBox::warning(this, QStringLiteral("登录项"), error);
        } else if (on && loginItemState() == LoginItemState::NeedsApproval) {
            openLoginItemSettings();
        }
        refreshLoginAsync(true);
    });
    connect(notifyCheck, &QCheckBox::toggled, this, [this](bool on) {
        manager_.stored().native().setValue(reminderKey, on);
        if (on) {
            requestReminderPermission();
        }
    });
    connect(hotkeyCheck, &QCheckBox::toggled, this, [this, hotkeyStatusLabel](bool on) {
        if (!hotkeys_.setEnabled) {
            return;
        }
        const auto unavailable = hotkeys_.setEnabled(on);
        hotkeyStatusLabel->setVisible(!unavailable.isEmpty());
        hotkeyStatusLabel->setText(QStringLiteral("未能注册 %1").arg(unavailable.join(QStringLiteral("、"))));
    });
    connect(updateBtn, &QPushButton::clicked, this, [this] {
        manager_.openReleasesPage();
    });

    // =========================================================================
    // Live BehaviorTuning binding (shared by Page 1 + Page 3)
    // =========================================================================
    auto loadingTuning = std::make_shared<bool>(false);
    auto pushTuning = [=] {
        if (*loadingTuning) {
            return;
        }
        BehaviorTuning t;
        t.activityRecoveryRate = recSpin->value();
        t.activityConsumptionRate = conSpin->value();
        t.restThreshold = restSpin->value();
        t.moveFrequencyScale = freqSpin->value();
        t.moveSpeedScale = speedSpin->value();
        t.exploreRangeScale = rangeSpin->value();
        t.allowCursorFollow = followCheck->isChecked();
        t.allowCursorFlee = fleeCheck->isChecked();
        t.proactiveSpeechEnabled = speechEnableCheck->isChecked();
        t.dailySpeechMinMin = dailyMinSpin->value();
        t.dailySpeechMaxMin = qMax(dailyMinSpin->value(), dailyMaxSpin->value());
        t.playSpeechMinMin = playMinSpin->value();
        t.playSpeechMaxMin = qMax(playMinSpin->value(), playMaxSpin->value());
        t.speechMinActivity = speechActSpin->value();
        t.flockLeaderIntervalSec = leaderSpin->value();
        t.multiPetBanterCooldownMin = banterSpin->value();
        manager_.setBehaviorTuning(t);
    };

    auto loadTuningIntoUi = [=](const BehaviorTuning& t) {
        *loadingTuning = true;
        recSpin->setValue(t.activityRecoveryRate);
        conSpin->setValue(t.activityConsumptionRate);
        restSpin->setValue(t.restThreshold);
        freqSpin->setValue(t.moveFrequencyScale);
        speedSpin->setValue(t.moveSpeedScale);
        rangeSpin->setValue(t.exploreRangeScale);
        followCheck->setChecked(t.allowCursorFollow);
        fleeCheck->setChecked(t.allowCursorFlee);
        speechEnableCheck->setChecked(t.proactiveSpeechEnabled);
        {
            QSignalBlocker b(unifiedAutoSpeakCheck);
            unifiedAutoSpeakCheck->setChecked(t.proactiveSpeechEnabled);
        }
        dailyMinSpin->setValue(t.dailySpeechMinMin);
        dailyMaxSpin->setValue(t.dailySpeechMaxMin);
        playMinSpin->setValue(t.playSpeechMinMin);
        playMaxSpin->setValue(t.playSpeechMaxMin);
        speechActSpin->setValue(t.speechMinActivity);
        dailyRow->setEnabled(t.proactiveSpeechEnabled);
        playRow->setEnabled(t.proactiveSpeechEnabled);
        speechActRow->setEnabled(t.proactiveSpeechEnabled);
        leaderSpin->setValue(t.flockLeaderIntervalSec);
        banterSpin->setValue(t.multiPetBanterCooldownMin);
        *loadingTuning = false;
    };

    for (auto* spin : {recSpin, conSpin, restSpin, freqSpin, speedSpin, rangeSpin, speechActSpin}) {
        connect(spin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [pushTuning](double) { pushTuning(); });
    }
    for (auto* ispin : {dailyMinSpin, dailyMaxSpin, playMinSpin, playMaxSpin, leaderSpin, banterSpin}) {
        connect(ispin, qOverload<int>(&QSpinBox::valueChanged), this, [pushTuning](int) { pushTuning(); });
    }
    connect(followCheck, &QCheckBox::toggled, this, [pushTuning](bool) { pushTuning(); });
    connect(fleeCheck, &QCheckBox::toggled, this, [pushTuning](bool) { pushTuning(); });
    connect(speechEnableCheck, &QCheckBox::toggled, this, [dailyRow, playRow, speechActRow, unifiedAutoSpeakCheck, pushTuning](bool on) {
        dailyRow->setEnabled(on);
        playRow->setEnabled(on);
        speechActRow->setEnabled(on);
        {
            QSignalBlocker b(unifiedAutoSpeakCheck);
            unifiedAutoSpeakCheck->setChecked(on);
        }
        pushTuning();
    });
    connect(unifiedAutoSpeakCheck, &QCheckBox::toggled, this, [speechEnableCheck](bool on) {
        if (speechEnableCheck->isChecked() != on) {
            speechEnableCheck->setChecked(on);
        }
    });
    connect(unifiedBanterCheck, &QCheckBox::toggled, this, [this, banterEnableCheck](bool on) {
        manager_.setMultiPetAiBanterEnabled(on);
        QSignalBlocker b(banterEnableCheck);
        banterEnableCheck->setChecked(on);
    });
    connect(banterEnableCheck, &QCheckBox::toggled, this, [unifiedBanterCheck](bool on) {
        QSignalBlocker b(unifiedBanterCheck);
        unifiedBanterCheck->setChecked(on);
    });
    connect(unifiedDndCheck, &QCheckBox::toggled, this, [this](bool on) {
        manager_.focus().setDoNotDisturb(on);
    });
    connect(unifiedRoamCheck, &QCheckBox::toggled, this, [this](bool on) {
        manager_.setAllRoaming(on);
    });
    connect(unifiedLockCheck, &QCheckBox::toggled, this, [this](bool on) {
        manager_.setAllLockedInPlace(on);
    });
    connect(unifiedTopCheck, &QCheckBox::toggled, this, [this](bool on) {
        manager_.setAllAlwaysOnTop(on);
    });
    connect(unifiedClickThroughCheck, &QCheckBox::toggled, this, [this](bool on) {
        manager_.setAllClickThrough(on);
    });
    connect(unifiedPrimaryOnlyCheck, &QCheckBox::toggled, this, [this](bool on) {
        manager_.setPrimaryScreenOnly(on);
    });
#ifdef Q_OS_MACOS
    connect(unifiedFollowSpaceCheck, &QCheckBox::toggled, this, [this](bool on) {
        manager_.setAllFollowSpaces(on);
    });
#endif
    auto loadingVisual = std::make_shared<bool>(false);
    auto pushVisualNorm = [this, loadingVisual, unifiedNormalizeVisualCheck, visualHeightSpin, visualHeightRow] {
        if (*loadingVisual) {
            return;
        }
        const bool on = unifiedNormalizeVisualCheck->isChecked();
        visualHeightRow->setEnabled(on);
        manager_.setVisualSizeNormalization(on, qRound(visualHeightSpin->value()));
    };
    connect(unifiedNormalizeVisualCheck, &QCheckBox::toggled, this, [pushVisualNorm](bool) { pushVisualNorm(); });
    connect(visualHeightSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [pushVisualNorm](double) { pushVisualNorm(); });
    connect(resetAllScaleBtn, &QPushButton::clicked, this, [this] {
        manager_.setAllScalePercent(100);
    });
    connect(releaseAllBtn, &QPushButton::clicked, this, [this, unifiedLockCheck] {
        manager_.setFormation(FormationMode::None, {});
        manager_.setAllLockedInPlace(false);
        QSignalBlocker b(unifiedLockCheck);
        unifiedLockCheck->setChecked(false);
    });

    connect(quietBtn, &QPushButton::clicked, this, [loadTuningIntoUi, pushTuning] {
        loadTuningIntoUi(presetQuiet());
        pushTuning();
    });
    connect(balancedBtn, &QPushButton::clicked, this, [loadTuningIntoUi, pushTuning] {
        loadTuningIntoUi(BehaviorTuning{});
        pushTuning();
    });
    connect(livelyBtn, &QPushButton::clicked, this, [loadTuningIntoUi, pushTuning] {
        loadTuningIntoUi(presetLively());
        pushTuning();
    });

    // Bottom Bar
    auto* footer = new QFrame(this);
    footer->setStyleSheet(dark
        ? QStringLiteral("QFrame { border-top: 1px solid rgba(255,255,255,0.08); }")
        : QStringLiteral("QFrame { border-top: 1px solid rgba(0,0,0,0.08); }"));
    auto* footerRow = new QHBoxLayout(footer);
    footerRow->setContentsMargins(16, 10, 16, 10);
    auto* statusNote = makeHintLabel(QStringLiteral("所有修改均自动保存并实时生效"), footer);
    auto* closeBtn = new QPushButton(QStringLiteral("完成"), footer);
    closeBtn->setDefault(true);
    footerRow->addWidget(statusNote);
    footerRow->addStretch(1);
    footerRow->addWidget(closeBtn);
    root->addWidget(footer);

    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
    connect(sidebar, &QListWidget::currentRowChanged, stack, &QStackedWidget::setCurrentIndex);

    refreshAll_ = [=] {
        {
            QSignalBlocker b1(unifiedDndCheck);
            unifiedDndCheck->setChecked(manager_.focus().doNotDisturb());
            QSignalBlocker b2(unifiedRoamCheck);
            unifiedRoamCheck->setChecked(manager_.allRoaming());
            QSignalBlocker b3(unifiedLockCheck);
            unifiedLockCheck->setChecked(manager_.allLockedInPlace());
            QSignalBlocker b4(unifiedTopCheck);
            unifiedTopCheck->setChecked(manager_.allAlwaysOnTop());
            QSignalBlocker b5(unifiedClickThroughCheck);
            unifiedClickThroughCheck->setChecked(manager_.anyClickThrough());
            QSignalBlocker b6(unifiedPrimaryOnlyCheck);
            unifiedPrimaryOnlyCheck->setChecked(manager_.primaryScreenOnly());
#ifdef Q_OS_MACOS
            QSignalBlocker b7(unifiedFollowSpaceCheck);
            unifiedFollowSpaceCheck->setChecked(manager_.allFollowSpaces());
#endif
        }
        {
            *loadingVisual = true;
            const bool normOn = manager_.normalizeVisualSize();
            unifiedNormalizeVisualCheck->setChecked(normOn);
            visualHeightSpin->setValue(manager_.targetVisualSizePx());
            visualHeightRow->setEnabled(normOn);
            *loadingVisual = false;
        }
        {
            QSignalBlocker b(showMeterCheck);
            showMeterCheck->setChecked(manager_.showActivityMeter());
        }
        if (auto* btn = focusBtnGroup->button(static_cast<int>(manager_.focusMotionPolicy()))) {
            QSignalBlocker b(focusBtnGroup);
            btn->setChecked(true);
        }
#ifdef Q_OS_MACOS
        if (auto* btn = transitBtnGroup->button(static_cast<int>(manager_.spaceTransitMode()))) {
            QSignalBlocker b(transitBtnGroup);
            btn->setChecked(true);
        }
#endif

        loadTuningIntoUi(manager_.behaviorTuning());

        {
            QSignalBlocker b1(roleCueCheck);
            roleCueCheck->setChecked(manager_.chatRoleWaitCue());
            QSignalBlocker b2(sendSoundCheck);
            sendSoundCheck->setChecked(manager_.chatSendSound());
            QSignalBlocker b3(idleUnloadCheck);
            idleUnloadCheck->setChecked(manager_.qwenIdleUnloadEnabled());
        }
        if (auto* btn = workerBtnGroup->button(manager_.qwenMaxWorkers())) {
            QSignalBlocker b(workerBtnGroup);
            btn->setChecked(true);
        }

        {
            const bool flockOn = manager_.multiPetFlockEnabled();
            const bool banterOn = manager_.multiPetAiBanterEnabled();
            QSignalBlocker b1(flockEnableCheck);
            flockEnableCheck->setChecked(flockOn);
            QSignalBlocker b2(banterEnableCheck);
            banterEnableCheck->setChecked(banterOn);
            QSignalBlocker b3(unifiedBanterCheck);
            unifiedBanterCheck->setChecked(banterOn);
            banterEnableCheck->setEnabled(flockOn);
            unifiedBanterCheck->setEnabled(flockOn);
            flockRateGroup->setEnabled(flockOn);
        }

        loadKeysIntoUi();
        refreshLoginAsync(false);
        {
            QSignalBlocker b(notifyCheck);
            notifyCheck->setChecked(manager_.stored().native().value(reminderKey, false).toBool());
        }
        if (hotkeys_.isEnabled) {
            const bool on = hotkeys_.isEnabled();
            QSignalBlocker b(hotkeyCheck);
            hotkeyCheck->setChecked(on);
            if (hotkeys_.setEnabled) {
                const auto unavailable = hotkeys_.setEnabled(on);
                hotkeyStatusLabel->setVisible(!unavailable.isEmpty());
                hotkeyStatusLabel->setText(QStringLiteral("未能注册 %1").arg(unavailable.join(QStringLiteral("、"))));
            }
        }
    };

    sidebar->setCurrentRow(0);
    syncFromManager();
}

void PreferencesDialog::selectPage(int index)
{
    if (auto* sidebar = findChild<QListWidget*>()) {
        if (index >= 0 && index < sidebar->count()) {
            sidebar->setCurrentRow(index);
        }
    }
    syncFromManager();
}

void PreferencesDialog::syncFromManager()
{
    if (refreshAll_) {
        refreshAll_();
    }
}
