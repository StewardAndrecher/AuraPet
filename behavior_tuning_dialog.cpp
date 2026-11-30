#include "behavior_tuning_dialog.h"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QVBoxLayout>

#include <cmath>

namespace {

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
    outMin->setFixedWidth(86);

    auto* dash = new QLabel(QStringLiteral("~"), row);

    outMax = new QSpinBox(row);
    outMax->setRange(minLow, maxHigh);
    outMax->setSuffix(unit);
    outMax->setFixedWidth(86);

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

bool editBehaviorTuning(const BehaviorTuning& current,
                        const std::function<void(const BehaviorTuning&)>& onApply,
                        QWidget* parent)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("桌宠行为与频率详细参数"));
    dialog.resize(520, 620);

    auto* root = new QVBoxLayout(&dialog);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto* intro = new QLabel(
        QStringLiteral("可自由微调活跃值波动、走动频率、主动搭话与多宠联动节奏；点「应用」或「确定」即可实时生效。"),
        &dialog);
    intro->setWordWrap(true);
    root->addWidget(intro);

    // Quick Presets Bar
    auto* presetRow = new QHBoxLayout;
    presetRow->setSpacing(8);
    presetRow->addWidget(new QLabel(QStringLiteral("一键预设："), &dialog));
    auto* quietBtn = new QPushButton(QStringLiteral("安静陪伴"), &dialog);
    auto* balancedBtn = new QPushButton(QStringLiteral("默认平衡"), &dialog);
    auto* livelyBtn = new QPushButton(QStringLiteral("元气活泼"), &dialog);
    presetRow->addWidget(quietBtn);
    presetRow->addWidget(balancedBtn);
    presetRow->addWidget(livelyBtn);
    presetRow->addStretch(1);
    root->addLayout(presetRow);

    auto* scroll = new QScrollArea(&dialog);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* container = new QWidget(scroll);
    auto* content = new QVBoxLayout(container);
    content->setContentsMargins(2, 4, 8, 4);
    content->setSpacing(12);

    // 1. 活跃值节律
    auto* activityGroup = new QGroupBox(QStringLiteral("1. 活跃值节律"), container);
    auto* activityForm = new QFormLayout(activityGroup);
    activityForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    QSlider* recSlider = nullptr;
    QDoubleSpinBox* recSpin = nullptr;
    activityForm->addRow(QStringLiteral("静歇恢复速率"),
                         makeSliderRow(0.2, 3.0, 0.1, QStringLiteral("x"), recSlider, recSpin, activityGroup));

    QSlider* conSlider = nullptr;
    QDoubleSpinBox* conSpin = nullptr;
    activityForm->addRow(QStringLiteral("走动消耗速率"),
                         makeSliderRow(0.2, 3.0, 0.1, QStringLiteral("x"), conSlider, conSpin, activityGroup));

    QSlider* restSlider = nullptr;
    QDoubleSpinBox* restSpin = nullptr;
    activityForm->addRow(QStringLiteral("低活力自动歇息阈值"),
                         makeSliderRow(10.0, 50.0, 1.0, QStringLiteral("%"), restSlider, restSpin, activityGroup));

    auto* actHint = new QLabel(QStringLiteral("提示：降低恢复或提高消耗可让活跃值更有起伏感，低活力时会主动停下休息。"), activityGroup);
    actHint->setWordWrap(true);
    actHint->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
    activityForm->addRow(actHint);
    content->addWidget(activityGroup);

    // 2. 移动规律与频率
    auto* motionGroup = new QGroupBox(QStringLiteral("2. 移动规律与频率"), container);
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

    auto* motionHint = new QLabel(QStringLiteral("提示：频率倍率越低停歇越久（更安静）；越高越爱主动起身漫步。"), motionGroup);
    motionHint->setWordWrap(true);
    motionHint->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
    motionForm->addRow(motionHint);
    content->addWidget(motionGroup);

    // 3. 主动对话频率
    auto* speechGroup = new QGroupBox(QStringLiteral("3. 主动对话频率"), container);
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

    QObject::connect(speechEnableCheck, &QCheckBox::toggled, speechGroup,
                     [dailyRow, playRow, speechActRow](bool on) {
                         dailyRow->setEnabled(on);
                         playRow->setEnabled(on);
                         speechActRow->setEnabled(on);
                     });
    content->addWidget(speechGroup);

    // 4. 多宠联动频率
    auto* flockGroup = new QGroupBox(QStringLiteral("4. 多宠联动频率"), container);
    auto* flockForm = new QFormLayout(flockGroup);
    flockForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    auto* leaderSpin = new QSpinBox(flockGroup);
    leaderSpin->setRange(8, 120);
    leaderSpin->setSuffix(QStringLiteral(" 秒"));
    leaderSpin->setFixedWidth(100);
    flockForm->addRow(QStringLiteral("结伴巡游领队间隔"), leaderSpin);

    auto* banterSpin = new QSpinBox(flockGroup);
    banterSpin->setRange(3, 60);
    banterSpin->setSuffix(QStringLiteral(" 分钟"));
    banterSpin->setFixedWidth(100);
    flockForm->addRow(QStringLiteral("双宠 AI 搭话冷却"), banterSpin);
    content->addWidget(flockGroup);

    content->addStretch(1);
    scroll->setWidget(container);
    root->addWidget(scroll, 1);

    auto loadIntoUi = [&](const BehaviorTuning& t) {
        recSpin->setValue(t.activityRecoveryRate);
        conSpin->setValue(t.activityConsumptionRate);
        restSpin->setValue(t.restThreshold);

        freqSpin->setValue(t.moveFrequencyScale);
        speedSpin->setValue(t.moveSpeedScale);
        rangeSpin->setValue(t.exploreRangeScale);
        followCheck->setChecked(t.allowCursorFollow);
        fleeCheck->setChecked(t.allowCursorFlee);

        speechEnableCheck->setChecked(t.proactiveSpeechEnabled);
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
    };

    auto readFromUi = [&]() -> BehaviorTuning {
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
        return t;
    };

    loadIntoUi(current);

    QObject::connect(quietBtn, &QPushButton::clicked, &dialog, [&] { loadIntoUi(presetQuiet()); });
    QObject::connect(balancedBtn, &QPushButton::clicked, &dialog, [&] { loadIntoUi(BehaviorTuning{}); });
    QObject::connect(livelyBtn, &QPushButton::clicked, &dialog, [&] { loadIntoUi(presetLively()); });

    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::RestoreDefaults | QDialogButtonBox::Apply | QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
        &dialog);
    if (auto* btn = buttons->button(QDialogButtonBox::RestoreDefaults)) btn->setText(QStringLiteral("恢复默认"));
    if (auto* btn = buttons->button(QDialogButtonBox::Apply)) btn->setText(QStringLiteral("应用"));
    if (auto* btn = buttons->button(QDialogButtonBox::Ok)) btn->setText(QStringLiteral("确定"));
    if (auto* btn = buttons->button(QDialogButtonBox::Cancel)) btn->setText(QStringLiteral("取消"));
    root->addWidget(buttons);

    bool applied = false;
    QObject::connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, &dialog, [&] {
        loadIntoUi(BehaviorTuning{});
    });
    QObject::connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, &dialog, [&] {
        if (onApply) {
            onApply(readFromUi());
            applied = true;
        }
    });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (onApply) {
            onApply(readFromUi());
            applied = true;
        }
        dialog.accept();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    dialog.exec();
    return applied;
}
