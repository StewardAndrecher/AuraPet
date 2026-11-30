#include "desktop_pet_manager.h"
#include "action_editor.h"
#include "background_task.h"
#include "behavior_tuning_dialog.h"
#include "focus_session.h"
#include "preferences_dialog.h"
#include "pet_asset.h"
#include "role_actions.h"
#include "role_library_dialog.h"
#include "role_package.h"
#include "settings_store.h"
#include "voice_training.h"

#include "chat_dialog.h"
#include "mac_companion_services.h"
#include "voice_service_dialog.h"

#ifdef Q_OS_MACOS
#include "import_preview.h"
#endif

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QKeyEvent>
#include <QKeySequenceEdit>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QCursor>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QKeySequence>
#include <QLabel>
#include <QLinearGradient>
#include <QMessageBox>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QtConcurrentRun>
#include <QPainterPath>
#include <QPointer>
#include <QProxyStyle>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScopedValueRollback>
#include <QScreen>
#include <QSignalBlocker>
#include <QStyleOption>
#include <QThreadPool>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidgetAction>

#include <cmath>
#include <utility>

namespace {
const auto reminderKey = QStringLiteral("focus/systemNotifications");

bool isDarkUi(const QPalette& palette)
{
    return palette.color(QPalette::Window).lightness() < 128;
}

enum class MenuGlyph {
    Gallery,
    Companion,
    Actions,
    Dialogue,
    Roam,
    FollowSpace,
    LayerOrder,
    Appearance,
    ClickThrough,
    Dismiss,
    Visibility,
    ImportBackup,
    Settings,
    Quit,
    PetsGroup
};

void paintMenuGlyph(QPainter& p, MenuGlyph glyph, const QColor& stroke)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    QPen pen(stroke, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);

    switch (glyph) {
    case MenuGlyph::Gallery:
        p.drawRoundedRect(QRectF(2.2, 2.2, 4.8, 4.8), 1.3, 1.3);
        p.drawRoundedRect(QRectF(9.0, 2.2, 4.8, 4.8), 1.3, 1.3);
        p.drawRoundedRect(QRectF(2.2, 9.0, 4.8, 4.8), 1.3, 1.3);
        p.drawRoundedRect(QRectF(9.0, 9.0, 4.8, 4.8), 1.3, 1.3);
        break;
    case MenuGlyph::Companion:
        p.drawEllipse(QPointF(8.0, 8.4), 5.4, 5.4);
        p.drawLine(QPointF(8.0, 5.4), QPointF(8.0, 8.5));
        p.drawLine(QPointF(8.0, 8.5), QPointF(10.3, 9.8));
        p.drawLine(QPointF(6.3, 1.8), QPointF(9.7, 1.8));
        break;
    case MenuGlyph::Actions: {
        QPainterPath star;
        star.moveTo(8.0, 2.0);
        star.quadTo(8.8, 6.8, 13.5, 7.6);
        star.quadTo(8.8, 8.4, 8.0, 13.4);
        star.quadTo(7.2, 8.4, 2.5, 7.6);
        star.quadTo(7.2, 6.8, 8.0, 2.0);
        p.drawPath(star);
        p.setPen(Qt::NoPen);
        p.setBrush(stroke);
        p.drawEllipse(QPointF(12.6, 3.3), 1.0, 1.0);
        break;
    }
    case MenuGlyph::Dialogue: {
        QPainterPath bubble;
        bubble.addRoundedRect(QRectF(2.0, 2.6, 12.0, 8.6), 3.2, 3.2);
        p.drawPath(bubble);
        p.drawLine(QPointF(5.5, 11.2), QPointF(4.2, 13.6));
        p.drawLine(QPointF(4.2, 13.6), QPointF(7.6, 11.2));
        p.drawLine(QPointF(5.2, 6.2), QPointF(10.8, 6.2));
        p.drawLine(QPointF(5.2, 8.4), QPointF(9.0, 8.4));
        break;
    }
    case MenuGlyph::Roam:
        p.setPen(Qt::NoPen);
        p.setBrush(stroke);
        p.drawEllipse(QRectF(5.2, 7.8, 5.6, 4.4));
        p.drawEllipse(QRectF(3.3, 5.0, 2.3, 2.9));
        p.drawEllipse(QRectF(6.0, 3.3, 2.1, 2.8));
        p.drawEllipse(QRectF(8.5, 3.3, 2.1, 2.8));
        p.drawEllipse(QRectF(10.6, 5.0, 2.3, 2.9));
        break;
    case MenuGlyph::FollowSpace:
        p.drawRoundedRect(QRectF(1.8, 3.4, 7.4, 6.2), 1.4, 1.4);
        p.drawRoundedRect(QRectF(6.8, 6.4, 7.4, 6.2), 1.4, 1.4);
        p.drawLine(QPointF(5.2, 6.5), QPointF(10.6, 9.5));
        p.drawLine(QPointF(8.6, 9.6), QPointF(10.6, 9.5));
        p.drawLine(QPointF(10.4, 7.5), QPointF(10.6, 9.5));
        break;
    case MenuGlyph::LayerOrder: {
        QPainterPath topPlane;
        topPlane.moveTo(8.0, 2.4);
        topPlane.lineTo(13.8, 5.4);
        topPlane.lineTo(8.0, 8.4);
        topPlane.lineTo(2.2, 5.4);
        topPlane.closeSubpath();
        p.drawPath(topPlane);
        p.drawLine(QPointF(2.5, 8.8), QPointF(8.0, 11.6));
        p.drawLine(QPointF(8.0, 11.6), QPointF(13.5, 8.8));
        p.drawLine(QPointF(2.5, 11.5), QPointF(8.0, 14.2));
        p.drawLine(QPointF(8.0, 14.2), QPointF(13.5, 11.5));
        break;
    }
    case MenuGlyph::Appearance:
        p.drawRoundedRect(QRectF(2.0, 3.0, 12.0, 8.2), 1.8, 1.8);
        p.drawLine(QPointF(5.5, 13.4), QPointF(10.5, 13.4));
        p.drawLine(QPointF(8.0, 11.2), QPointF(8.0, 13.4));
        break;
    case MenuGlyph::ClickThrough: {
        QPen dashed = pen;
        dashed.setStyle(Qt::DashLine);
        p.setPen(dashed);
        p.drawEllipse(QPointF(8.0, 8.0), 5.3, 5.3);
        p.setPen(pen);
        p.drawLine(QPointF(6.5, 6.5), QPointF(11.2, 11.2));
        break;
    }
    case MenuGlyph::Dismiss:
        p.drawRoundedRect(QRectF(2.4, 3.0, 11.2, 10.0), 2.0, 2.0);
        p.drawLine(QPointF(5.6, 8.0), QPointF(10.4, 8.0));
        break;
    case MenuGlyph::Visibility: {
        QPainterPath eye;
        eye.moveTo(1.8, 8.0);
        eye.quadTo(8.0, 3.0, 14.2, 8.0);
        eye.quadTo(8.0, 13.0, 1.8, 8.0);
        p.drawPath(eye);
        p.drawEllipse(QPointF(8.0, 8.0), 1.8, 1.8);
        break;
    }
    case MenuGlyph::ImportBackup:
        p.drawRoundedRect(QRectF(2.4, 6.8, 11.2, 6.6), 1.6, 1.6);
        p.drawLine(QPointF(8.0, 2.2), QPointF(8.0, 9.6));
        p.drawLine(QPointF(5.6, 4.6), QPointF(8.0, 2.2));
        p.drawLine(QPointF(10.4, 4.6), QPointF(8.0, 2.2));
        break;
    case MenuGlyph::Settings:
        p.drawEllipse(QPointF(8.0, 8.0), 2.3, 2.3);
        for (int i = 0; i < 6; ++i) {
            const double angle = i * (3.141592653589793 / 3.0);
            const QPointF inner(8.0 + std::cos(angle) * 3.6, 8.0 + std::sin(angle) * 3.6);
            const QPointF outer(8.0 + std::cos(angle) * 5.6, 8.0 + std::sin(angle) * 5.6);
            p.drawLine(inner, outer);
        }
        break;
    case MenuGlyph::Quit:
        p.drawArc(QRectF(3.0, 3.4, 10.0, 10.0), 130 * 16, 280 * 16);
        p.drawLine(QPointF(8.0, 2.0), QPointF(8.0, 7.4));
        break;
    case MenuGlyph::PetsGroup:
        p.drawEllipse(QPointF(6.0, 6.2), 2.2, 2.2);
        p.drawArc(QRectF(2.5, 9.2, 7.0, 4.6), 0, 180 * 16);
        p.drawEllipse(QPointF(11.0, 6.8), 1.8, 1.8);
        p.drawArc(QRectF(8.4, 9.6, 5.4, 3.8), 0, 180 * 16);
        break;
    }
    p.restore();
}

QIcon menuGlyphIcon(MenuGlyph glyph, std::optional<QColor> tint = std::nullopt)
{
    QIcon icon;
    QColor stroke = tint.value_or(QApplication::palette().color(QPalette::WindowText));
    if (!tint) {
        stroke.setAlpha(210);
    }
    for (const int dpr : {1, 2}) {
        QPixmap pixmap(16 * dpr, 16 * dpr);
        pixmap.setDevicePixelRatio(dpr);
        pixmap.fill(Qt::transparent);
        QPainter p(&pixmap);
        paintMenuGlyph(p, glyph, stroke);
        p.end();
        icon.addPixmap(pixmap);
    }
    return icon;
}

class AuraMenuStyle : public QProxyStyle {
public:
    AuraMenuStyle() : QProxyStyle(nullptr) {}

    void drawPrimitive(PrimitiveElement element, const QStyleOption* option,
                       QPainter* painter, const QWidget* widget = nullptr) const override
    {
        if (element == PE_IndicatorArrowRight && option && painter) {
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing);
            const bool dark = isDarkUi(option->palette);
            const bool selected = option->state.testFlag(State_Selected);
            QColor color = dark ? (selected ? QColor("#FFFFFF") : QColor("#989FA9"))
                                : (selected ? QColor("#181A20") : QColor("#828894"));
            painter->setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            const QPointF c = QRectF(option->rect).center();
            QPainterPath chevron;
            chevron.moveTo(c.x() - 2.0, c.y() - 3.6);
            chevron.lineTo(c.x() + 1.8, c.y());
            chevron.lineTo(c.x() - 2.0, c.y() + 3.6);
            painter->drawPath(chevron);
            painter->restore();
            return;
        }
        if (element == PE_IndicatorMenuCheckMark && option && painter) {
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing);
            const bool dark = isDarkUi(option->palette);
            QColor color = dark ? QColor("#F0BA63") : QColor("#C68324");
            painter->setPen(QPen(color, 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            const QPointF c = QRectF(option->rect).center();
            QPainterPath check;
            check.moveTo(c.x() - 3.8, c.y() + 0.2);
            check.lineTo(c.x() - 1.1, c.y() + 3.0);
            check.lineTo(c.x() + 4.1, c.y() - 2.8);
            painter->drawPath(check);
            painter->restore();
            return;
        }
        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }

    int pixelMetric(PixelMetric metric, const QStyleOption* option = nullptr,
                    const QWidget* widget = nullptr) const override
    {
        if (metric == PM_SmallIconSize) {
            return 15;
        }
        return QProxyStyle::pixelMetric(metric, option, widget);
    }

    int styleHint(StyleHint hint, const QStyleOption* option = nullptr,
                  const QWidget* widget = nullptr, QStyleHintReturn* returnData = nullptr) const override
    {
        switch (hint) {
        case SH_Menu_SubMenuSloppyCloseTimeout:
            return 90;
        case SH_Menu_SubMenuSloppySelectOtherActions:
            return 1;
        case SH_Menu_SubMenuResetWhenReenteringParent:
            return 1;
        case SH_Menu_SubMenuPopupDelay:
            return 85;
        default:
            return QProxyStyle::styleHint(hint, option, widget, returnData);
        }
    }
};

AuraMenuStyle* sharedMenuStyle()
{
    static auto* style = new AuraMenuStyle;
    return style;
}

QString auraMenuStyleSheet(bool dark)
{
    if (dark) {
        return QStringLiteral(
            "QMenu {"
            "  background-color: #22242A;"
            "  border: 1px solid rgba(255, 255, 255, 0.11);"
            "  border-radius: 11px;"
            "  padding: 5px 0px;"
            "  color: #ECEEF2;"
            "}"
            "QMenu::item {"
            "  background-color: transparent;"
            "  padding: 6px 26px 6px 14px;"
            "  margin: 1px 6px;"
            "  border-radius: 7px;"
            "  color: #ECEEF2;"
            "}"
            "QMenu::item:selected {"
            "  background-color: rgba(255, 255, 255, 0.10);"
            "  color: #FFFFFF;"
            "}"
            "QMenu::item:disabled {"
            "  color: #7E8591;"
            "  background-color: transparent;"
            "}"
            "QMenu::separator {"
            "  height: 1px;"
            "  background-color: rgba(255, 255, 255, 0.08);"
            "  margin: 5px 12px;"
            "}"
            "QMenu::icon {"
            "  padding-left: 6px;"
            "}");
    }
    return QStringLiteral(
        "QMenu {"
        "  background-color: #F7F7F9;"
        "  border: 1px solid rgba(0, 0, 0, 0.11);"
        "  border-radius: 11px;"
        "  padding: 5px 0px;"
        "  color: #1F2229;"
        "}"
        "QMenu::item {"
        "  background-color: transparent;"
        "  padding: 6px 26px 6px 14px;"
        "  margin: 1px 6px;"
        "  border-radius: 7px;"
        "  color: #1F2229;"
        "}"
        "QMenu::item:selected {"
        "  background-color: rgba(0, 0, 0, 0.065);"
        "  color: #111318;"
        "}"
        "QMenu::item:disabled {"
        "  color: #8B919E;"
        "  background-color: transparent;"
        "}"
        "QMenu::separator {"
        "  height: 1px;"
        "  background-color: rgba(0, 0, 0, 0.075);"
        "  margin: 5px 12px;"
        "}"
        "QMenu::icon {"
        "  padding-left: 6px;"
        "}");
}

void assignMenuGlyph(QAction* action, MenuGlyph glyph)
{
    if (!action) {
        return;
    }
    action->setProperty("auraGlyph", static_cast<int>(glyph));
    action->setIcon(menuGlyphIcon(glyph));
}

void applyAuraMenuTheme(QMenu& menu, bool isSubmenu = false)
{
    menu.setStyle(sharedMenuStyle());
    menu.setMouseTracking(true);
    const auto sync = [&menu, isSubmenu] {
        const bool dark = isDarkUi(QApplication::palette());
        const QVariant prev = menu.property("auraLastDark");
        if (!prev.isValid() || prev.toBool() != dark) {
            menu.setProperty("auraLastDark", dark);
            menu.setStyleSheet(auraMenuStyleSheet(dark));
            const QColor iconColor = dark ? QColor("#D6DAE2") : QColor("#3A3E48");
            for (QAction* act : menu.actions()) {
                const QVariant g = act->property("auraGlyph");
                if (g.isValid()) {
                    act->setIcon(menuGlyphIcon(static_cast<MenuGlyph>(g.toInt()), iconColor));
                }
            }
        }
        QTimer::singleShot(0, &menu, [&menu, isSubmenu] {
            if (menu.isVisible()) {
                preparePopupWindow(menu, !isSubmenu);
            }
        });
    };
    sync();
    QObject::connect(&menu, &QMenu::aboutToShow, &menu, sync);
    for (QAction* act : menu.actions()) {
        if (auto* sub = act->menu()) {
            applyAuraMenuTheme(*sub, true);
        }
    }
}

class QuickGalleryButton : public QPushButton {
public:
    explicit QuickGalleryButton(QWidget* parent = nullptr)
        : QPushButton(QStringLiteral("角色库 ›"), parent)
    {
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover);
        setFixedHeight(24);
    }

    QSize sizeHint() const override
    {
        QFont f = font();
        f.setPointSizeF(qMax(9.0, f.pointSizeF() - 1.5));
        f.setBold(true);
        return QSize(QFontMetrics(f).horizontalAdvance(text()) + 18, 24);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const bool dark = isDarkUi(palette());
        const bool hovered = underMouse();
        const bool pressed = isDown();
        const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);

        QColor bg = dark ? QColor(232, 176, 92, pressed ? 72 : (hovered ? 54 : 34))
                         : QColor(218, 152, 56, pressed ? 62 : (hovered ? 44 : 26));
        QColor border = dark ? QColor(232, 176, 92, hovered ? 190 : 120)
                             : QColor(204, 138, 42, hovered ? 180 : 115);
        painter.setPen(QPen(border, 1.0));
        painter.setBrush(bg);
        painter.drawRoundedRect(box, 7, 7);

        QFont f = font();
        f.setPointSizeF(qMax(9.0, f.pointSizeF() - 1.5));
        f.setBold(true);
        painter.setFont(f);
        painter.setPen(dark ? QColor("#FCE3B4") : QColor("#8A5410"));
        painter.drawText(rect(), Qt::AlignCenter, text());
    }
};

class QuickToggleTile : public QAbstractButton {
public:
    QuickToggleTile(MenuGlyph glyph, const QString& label, const QString& tip, QWidget* parent)
        : QAbstractButton(parent), glyph_(glyph)
    {
        setText(label);
        setToolTip(tip);
        setAccessibleName(label);
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        setAttribute(Qt::WA_Hover);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setFixedHeight(48);
    }

    QSize sizeHint() const override
    {
        return {qMax(62, fontMetrics().horizontalAdvance(text()) + 12), 48};
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const bool dark = isDarkUi(palette());
        const bool on = isChecked();
        const bool hovered = underMouse();
        const bool pressed = isDown();
        const QRectF tile = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);

        if (on) {
            painter.setBrush(dark ? QColor(232, 176, 92, pressed ? 64 : (hovered ? 48 : 34))
                                  : QColor(218, 152, 56, pressed ? 58 : (hovered ? 44 : 28)));
            painter.setPen(QPen(dark ? QColor(232, 176, 92, hovered ? 210 : 155)
                                     : QColor(204, 138, 42, hovered ? 195 : 145), 1.0));
        } else {
            painter.setBrush(dark ? QColor(255, 255, 255, pressed ? 24 : (hovered ? 16 : 7))
                                  : QColor(0, 0, 0, pressed ? 18 : (hovered ? 11 : 4)));
            painter.setPen(QPen(dark ? QColor(255, 255, 255, hovered ? 36 : 16)
                                     : QColor(0, 0, 0, hovered ? 28 : 14), 1.0));
        }
        painter.drawRoundedRect(tile, 8, 8);

        if (on) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(dark ? QColor("#F0BA63") : QColor("#D4902A"));
            painter.drawEllipse(QPointF(width() - 7.5, 7.5), 2.6, 2.6);
        }

        const QColor glyphColor = on
            ? (dark ? QColor("#FCE3B4") : QColor("#8A5410"))
            : (dark ? QColor("#B4BAC6") : QColor("#555B68"));
        painter.save();
        painter.translate((width() - 16.0) / 2.0, 7.5);
        paintMenuGlyph(painter, glyph_, glyphColor);
        painter.restore();

        QFont f = font();
        if (f.pointSizeF() > 9.0) {
            f.setPointSizeF(f.pointSizeF() - 1.5);
        }
        f.setBold(on);
        painter.setFont(f);
        painter.setPen(on
            ? (dark ? QColor("#FCE3B4") : QColor("#8A5410"))
            : (dark ? QColor("#C8CDD6") : QColor("#3D424D")));
        painter.drawText(QRect(2, 27, width() - 4, 16), Qt::AlignCenter, text());
    }

private:
    MenuGlyph glyph_;
};
}

// Cohesive companion status card at the top of each pet's right-click menu
class PetStatusBanner : public QWidget {
public:
    PetStatusBanner()
    {
        setObjectName(QStringLiteral("petStatusBanner"));
        setMinimumWidth(296);
        auto* root = new QHBoxLayout(this);
        root->setContentsMargins(14, 10, 14, 10);
        root->setSpacing(10);

        avatar_ = new QWidget(this);
        avatar_->setFixedSize(40, 40);
        avatar_->setAttribute(Qt::WA_TransparentForMouseEvents);
        root->addWidget(avatar_);

        auto* infoCol = new QVBoxLayout;
        infoCol->setContentsMargins(0, 0, 0, 0);
        infoCol->setSpacing(3);

        auto* topLine = new QHBoxLayout;
        topLine->setContentsMargins(0, 0, 0, 0);
        topLine->setSpacing(6);

        nameLabel_ = new QLabel(this);
        QFont nameFont = nameLabel_->font();
        nameFont.setBold(true);
        nameLabel_->setFont(nameFont);
        nameLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        topLine->addWidget(nameLabel_, 1);

        galleryButton_ = new QuickGalleryButton(this);
        galleryButton_->setToolTip(QStringLiteral("打开角色画廊，快速切换或同时展示多个桌宠"));
        connect(galleryButton_, &QPushButton::clicked, this, [this] {
            if (openLibraryRequested) {
                openLibraryRequested();
            }
        });
        topLine->addWidget(galleryButton_);
        infoCol->addLayout(topLine);

        metaLabel_ = new QLabel(this);
        QFont metaFont = metaLabel_->font();
        if (metaFont.pointSizeF() > 8.5) {
            metaFont.setPointSizeF(metaFont.pointSizeF() - 1.5);
        }
        metaLabel_->setFont(metaFont);
        metaLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        infoCol->addWidget(metaLabel_);
        root->addLayout(infoCol, 1);
    }

    void refresh(const QPixmap& portrait, const QString& name, double activityPercent,
                 int scalePercent, bool clickThrough, int indexInGroup, int totalPets)
    {
        portrait_ = portrait;
        activity_ = qBound(0.0, activityPercent, 100.0);

        const QFontMetrics fm(nameLabel_->font());
        const QString badge = totalPets > 1 ? QStringLiteral(" (%1/%2)").arg(indexInGroup).arg(totalPets) : QString{};
        const int nameMaxW = qMax(110, width() - 150);
        nameLabel_->setText(fm.elidedText(name, Qt::ElideMiddle, nameMaxW) + badge);

        QString meta = QStringLiteral("活力 %1% · 缩放 %2%").arg(qRound(activity_)).arg(scalePercent);
        if (clickThrough) {
            meta += QStringLiteral(" · 穿透中");
        }
        const QFontMetrics metaFm(metaLabel_->font());
        metaLabel_->setText(metaFm.elidedText(meta, Qt::ElideRight, qMax(160, width() - 80)));
        updateThemeColors(false);
        update();
    }

    std::function<void()> openLibraryRequested;

protected:
    void changeEvent(QEvent* event) override
    {
        if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange) {
            updateThemeColors(false);
        }
        QWidget::changeEvent(event);
    }

    void showEvent(QShowEvent* event) override
    {
        updateThemeColors(false);
        QWidget::showEvent(event);
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);

        const QRectF card = QRectF(rect()).adjusted(6, 2, -6, -2);
        const bool dark = isDarkUi(palette());
        painter.setBrush(dark ? QColor("#2C2E35") : QColor("#FFFFFF"));
        painter.setPen(QPen(dark ? QColor(255, 255, 255, 22) : QColor(0, 0, 0, 18), 1.0));
        painter.drawRoundedRect(card, 10, 10);

        if (!portrait_.isNull()) {
            const QRect box = avatar_->geometry().adjusted(1, 1, -1, -5);
            const QSize logical = portrait_.deviceIndependentSize().toSize().expandedTo(QSize(1, 1));
            const QSize fit = logical.scaled(box.size(), Qt::KeepAspectRatio);
            const QRect target(box.x() + (box.width() - fit.width()) / 2,
                               box.y() + (box.height() - fit.height()) / 2,
                               fit.width(), fit.height());
            painter.drawPixmap(target, portrait_);
        }

        const QRectF barTrack(avatar_->x() + 2, avatar_->geometry().bottom() - 2.5, avatar_->width() - 4, 3.4);
        painter.setPen(Qt::NoPen);
        painter.setBrush(dark ? QColor(255, 255, 255, 28) : QColor(0, 0, 0, 22));
        painter.drawRoundedRect(barTrack, 1.7, 1.7);

        if (activity_ > 0.5) {
            QRectF barFill = barTrack;
            barFill.setWidth(qMax(3.4, barTrack.width() * (activity_ / 100.0)));
            QLinearGradient gold(barFill.topLeft(), barFill.topRight());
            gold.setColorAt(0, QColor("#E8A33E"));
            gold.setColorAt(1, QColor("#F9D87E"));
            painter.setBrush(gold);
            painter.drawRoundedRect(barFill, 1.7, 1.7);
        }
    }

private:
    void updateThemeColors(bool force)
    {
        const bool dark = isDarkUi(palette());
        if (!force && themeInitialized_ && dark == lastDark_) {
            return;
        }
        themeInitialized_ = true;
        lastDark_ = dark;
        nameLabel_->setStyleSheet(dark ? QStringLiteral("color: #F2F4F8;") : QStringLiteral("color: #1E2026;"));
        metaLabel_->setStyleSheet(dark ? QStringLiteral("color: #9BA1AE;") : QStringLiteral("color: #6B7280;"));
    }

    QWidget* avatar_ = nullptr;
    QLabel* nameLabel_ = nullptr;
    QLabel* metaLabel_ = nullptr;
    QuickGalleryButton* galleryButton_ = nullptr;
    QPixmap portrait_;
    double activity_ = 78.0;
    bool themeInitialized_ = false;
    bool lastDark_ = false;
};

// Compact Control-Center style quick toggle bar aligned with the 4-column treat grid
class PetQuickControls : public QWidget {
public:
    PetQuickControls()
    {
        setObjectName(QStringLiteral("petQuickControls"));
        auto* row = new QHBoxLayout(this);
        row->setContentsMargins(10, 3, 10, 4);
        row->setSpacing(5);

        roamBtn_ = new QuickToggleTile(
            MenuGlyph::Roam, QStringLiteral("自由漫步"),
            QStringLiteral("开启后桌宠会在桌面上自主散步与停歇"), this);
        connect(roamBtn_, &QAbstractButton::clicked, this, [this](bool checked) {
            if (roamToggled) roamToggled(checked);
        });
        row->addWidget(roamBtn_, 1);

#ifdef Q_OS_MACOS
        followBtn_ = new QuickToggleTile(
            MenuGlyph::FollowSpace, QStringLiteral("跟随桌面"),
            QStringLiteral("开启后切换 macOS 桌面空间时，桌宠会从相邻一侧跃入新桌面"), this);
        connect(followBtn_, &QAbstractButton::clicked, this, [this](bool checked) {
            if (followToggled) followToggled(checked);
        });
        row->addWidget(followBtn_, 1);
#endif

        topBtn_ = new QuickToggleTile(
            MenuGlyph::LayerOrder, QStringLiteral("保持置顶"),
            QStringLiteral("开启时浮现在所有窗口上方；关闭时位于活跃窗口下第二层"), this);
        connect(topBtn_, &QAbstractButton::clicked, this, [this](bool checked) {
            if (topToggled) topToggled(checked);
        });
        row->addWidget(topBtn_, 1);

        passBtn_ = new QuickToggleTile(
            MenuGlyph::ClickThrough, QStringLiteral("鼠标穿透"),
            QStringLiteral("开启后点击穿透桌宠直达下方窗口，可在菜单栏或托盘恢复"), this);
        connect(passBtn_, &QAbstractButton::clicked, this, [this](bool checked) {
            if (clickThroughToggled) clickThroughToggled(checked);
        });
        row->addWidget(passBtn_, 1);
    }

    void sync(bool roaming, bool followSpace, bool alwaysOnTop, bool clickThrough)
    {
        if (roamBtn_) {
            QSignalBlocker b(roamBtn_);
            roamBtn_->setChecked(roaming);
        }
        if (followBtn_) {
            QSignalBlocker b(followBtn_);
            followBtn_->setChecked(followSpace);
        }
        if (topBtn_) {
            QSignalBlocker b(topBtn_);
            topBtn_->setChecked(alwaysOnTop);
        }
        if (passBtn_) {
            QSignalBlocker b(passBtn_);
            passBtn_->setChecked(clickThrough);
        }
    }

    std::function<void(bool)> roamToggled;
    std::function<void(bool)> followToggled;
    std::function<void(bool)> topToggled;
    std::function<void(bool)> clickThroughToggled;

private:
    QuickToggleTile* roamBtn_ = nullptr;
    QuickToggleTile* followBtn_ = nullptr;
    QuickToggleTile* topBtn_ = nullptr;
    QuickToggleTile* passBtn_ = nullptr;
};

namespace {
QPoint chooseSpawnPosition(const PetWindow& window, const QList<QRect>& occupied)
{
    const auto* screen = QGuiApplication::primaryScreen();
    if (!screen) {
        return QPoint(24 + occupied.size() * 64, 24);
    }
    const QRect area = screen->availableGeometry();
    const int w = qMax(64, window.width());
    const int h = qMax(64, window.height());
    const int stepX = w + 28;
    const int stepY = h + 28;
    const int startX = qMax(area.left() + 16, area.right() - w - 24);
    const int startY = qMax(area.top() + 16, area.bottom() - h - 24);

    for (int row = 0; row < 6; ++row) {
        const int y = qMax(area.top() + 16, startY - row * stepY);
        for (int col = 0; col < 12; ++col) {
            const int x = startX - col * stepX;
            if (x < area.left() + 12 && col > 0) {
                break;
            }
            const QPoint candidate(qMax(area.left(), x), y);
            const QRect box(candidate, QSize(w, h));
            const QRect core = box.adjusted(18, 18, -18, -18);
            bool collides = false;
            for (const QRect& other : occupied) {
                if (core.intersects(other.adjusted(18, 18, -18, -18))) {
                    collides = true;
                    break;
                }
            }
            if (!collides) {
                return candidate;
            }
        }
    }
    return QPoint(startX, startY);
}
}

// ============================================================================
// PetInstance
// ============================================================================

PetInstance::PetInstance(DesktopPetManager& manager, const QString& roleId)
    : manager_(manager),
      roleId_(roleId),
      focusNotice_(window_),
      activityMeter_(window_),
      treatEffect_(window_),
      movement_(window_, [this](double percent) { activityMeter_.setActivity(percent); }),
      tether_(window_, movement_),
      companionEvents_(manager.stored().native()),
      chat_(manager.library(), manager.stored().native()),
      voice_(manager.stored().native()),
      chatOverlay_(window_, chat_, &voice_)
{
    window_.setPrimaryOnly(manager_.stored().primaryScreenOnly());
    window_.layoutChanged = [this] { saveState(); };
    window_.draggedBy = [this](const QPoint& delta) {
        manager_.onFormationMemberDragged(roleId_, delta);
    };
    window_.keyPressed = [this](const QKeyEvent& event) {
        const auto matched = matchPetKeyEvent(manager_.stored().native(), event);
        return matched ? handleAction(*matched) : false;
    };
    window_.importFile = [this](const QString& path) { manager_.enqueueImport(path, true); };

#ifdef Q_OS_MACOS
    spaceTransitTimer_.setInterval(16);
    spaceTransitTimer_.setTimerType(Qt::PreciseTimer);
    connect(&spaceTransitTimer_, &QTimer::timeout, this, &PetInstance::tickSpaceTransit);
#endif
    chatOverlay_.zoomRequested = [this](const QKeyEvent& key) { return window_.applyZoomKey(key); };
    connect(&chatOverlay_, &PetChatOverlay::activityChanged, &window_,
            [this](bool active) {
                chatActivity_ = active;
#ifdef Q_OS_MACOS
                manager_.windowLayers().setPetInteracting(window_, active);
#endif
            });
    connect(&chatOverlay_, &PetChatOverlay::interactionSent, &window_,
            [this] {
                companionEvents_.interacted(QDateTime::currentDateTime());
                manager_.recordInteraction();
                manager_.onUserChatStarted(roleId_);
                window_.playListenAck();
                manager_.publishSocialAd(AdKind::UserChat, roleId_, QPointF(window_.frameGeometry().center()),
                                         320.0, 2, 7000);
            });
    connect(&chatOverlay_, &PetChatOverlay::waitingStateChanged, &window_,
            [this](bool waiting) {
                window_.setThinkingBreath(waiting);
            });
    connect(&chat_, &ChatSession::replyFinished, &window_,
            [this](const QString& text, const QString& error) {
                if (pendingBanterCallback_) {
                    auto cb = std::exchange(pendingBanterCallback_, {});
                    cb(error.isEmpty() ? text : QString{});
                }
            });
    movement_.softSeparationHook = [this](const QPointF& selfCenter) -> QPointF {
        if (manager_.petCount() < 2 || !manager_.multiPetFlockEnabled() || effectiveRhythm_ == EffectiveRhythm::Focus) {
            return {};
        }
        const double r = personalityTraits(personality_).personalSpacePx;
        return DesktopSpatialPlanner::computeSoftSeparation(
            selfCenter, r, manager_.blackboard().slotsMap(), manager_.blackboard().exclusionRects(), roleId_);
    };
    connect(&chatOverlay_, &PetChatOverlay::activityChanged, &movement_, &RandomMovement::setSuspended);
    connect(&chatOverlay_, &PetChatOverlay::activityMeterVisibilityChanged, &activityMeter_, &ActivityMeter::setRevealed);
    window_.dragStateChanged = [this](bool dragging) {
        chatOverlay_.setDragging(dragging);
        activityMeter_.setSuppressed(dragging);
        if (!dragging) {
            manager_.onFormationMemberDragFinished(roleId_);
        }
    };
    tether_.aimingChanged = [this](bool aiming) {
        chatOverlay_.setAiming(aiming);
        activityMeter_.setSuppressed(aiming || window_.isDragging());
    };
    tether_.targetChosen = [this](const QPointF& landingCenter) {
        manager_.onFormationMemberTethered(roleId_, landingCenter);
    };
    setActivityMeterEnabled(manager_.showActivityMeter());
    syncChatFeedbackPreferences();

    window_.clickRequested = [this] {
#ifdef Q_OS_MACOS
        cancelSpaceTransit(true);
#endif
        companionEvents_.interacted(QDateTime::currentDateTime());
        manager_.recordInteraction();
        chat_.setRole(roleId_);
        chatOverlay_.focusInput();
    };

    connect(&chat_, &ChatSession::proactiveFailed, &window_, [this] {
        if (!manager_.focus().quiet() && window_.isVisible()) {
            playRandomSpeechFromShareAsync(cachedShareMeta_);
        }
    });

    window_.doubleClickRequested = [this] {
        if (manager_.focus().quiet()) {
            return;
        }
        companionEvents_.interacted(QDateTime::currentDateTime());
        manager_.recordInteraction();
        chatOverlay_.releaseInputFocus();
        chat_.setRole(roleId_);
        playEventAction(companionEvents_.binding(CompanionEvent::DoubleClick));
        if (chat_.busy() || roleId_.isEmpty()) {
            return;
        }
        if (!randomSpeechConfig(cachedShareMeta_.behavior).withAi || !chat_.speak()) {
            playRandomSpeechFromShareAsync(cachedShareMeta_);
        }
    };

    buildContextMenu();
    tether_.menuRequested = [this](QPoint position) {
        activateAppForPopup(window_);
        contextMenu_.popup(position);
        preparePopupWindow(contextMenu_);
    };
}

PetInstance::~PetInstance()
{
    manager_.blackboard().removeSlot(roleId_);
#ifdef Q_OS_MACOS
    manager_.windowLayers().unregisterPet(window_);
#endif
    saveState();
}

QString PetInstance::resolveRoleName() const
{
    if (roleId_ == RoleLibrary::builtInId()) {
        return RoleLibrary::builtInName();
    }
    if (manager_.library().available()) {
        QString err;
        for (const auto& entry : manager_.library().entries(err)) {
            if (entry.id == roleId_) {
                return entry.name;
            }
        }
    }
    return QStringLiteral("桌宠");
}

bool PetInstance::initialize(const QList<QRect>& occupiedRects, QString& error)
{
    if (roleId_ != RoleLibrary::builtInId() && !manager_.library().available()) {
        error = QStringLiteral("角色库尚未打开。");
        return false;
    }
    auto asset = loadRoleAction(manager_.library(), roleId_, ActionSlot::Idle, manager_.builtInPath(), error);
    if (!asset && roleId_ == RoleLibrary::builtInId() && !error.isEmpty()) {
        error.clear();
        asset = loadPetAsset(manager_.builtInPath(), error);
    }
    if (!asset) {
        return false;
    }

    roleName_ = resolveRoleName();
    window_.setWindowTitle(QStringLiteral("AuraPet · %1").arg(roleName_));

    QString shareErr;
    auto share = manager_.library().shareFor(roleId_, shareErr, false);
    if (shareErr.isEmpty() && !share.corpusTexts.isEmpty()) {
        bool missingRef = false;
        for (const auto& tag : {QStringLiteral("zh"), QStringLiteral("ja"), QStringLiteral("en")}) {
            if (share.voices.contains(tag)) {
                continue;
            }
            const QString prefix = QStringLiteral("voice/corpus/%1/").arg(tag);
            for (auto it = share.corpusTexts.constBegin(); it != share.corpusTexts.constEnd(); ++it) {
                if (it.key().startsWith(prefix) && !it.value().toString().trimmed().isEmpty()) {
                    missingRef = true;
                    break;
                }
            }
            if (missingRef) {
                break;
            }
        }
        if (missingRef) {
            QString fullErr;
            auto fullShare = manager_.library().shareFor(roleId_, fullErr, true);
            if (fullErr.isEmpty() && ensureRoleReferenceVoices(fullShare)
                && manager_.library().saveShare(roleId_, fullShare, fullErr)) {
                share.voices = fullShare.voices;
            }
        }
    }
    cachedShareMeta_ = share;
    roleBehavior_ = share.behavior;
    roleCard_ = share.card;
    personality_ = manager_.stored().personality(roleId_, inferPersonalityPreset(roleName_, roleCard_));
    companionEvents_.setRole(roleId_, roleBehavior_, QDateTime::currentDateTime());

    companionMode_ = manager_.stored().companionMode(roleId_, roleBehavior_.value(QStringLiteral("kibble")).toString());
    loadedKibble_ = companionMode_ == CompanionMode::Play ? std::optional{PetTreat::HighKibble}
        : companionMode_ == CompanionMode::Focus ? std::optional{PetTreat::SlowKibble} : std::nullopt;
    movement_.setActivity(manager_.stored().activity(roleId_, 78.0));
    activityMeter_.setActivity(movement_.activity());

    roaming_ = manager_.stored().roaming(roleId_, roleBehavior_.value(QStringLiteral("randomMovement")));
    lockedInPlace_ = manager_.stored().native().value(QStringLiteral("pet/roles/%1/lockedInPlace").arg(roleId_), false).toBool();
    movement_.setTuning(manager_.behaviorTuning());
    movement_.setEnabled(roaming_ && !lockedInPlace_);

    chatOverlay_.reset();
    syncChatFeedbackPreferences();
    chat_.setRole(roleId_, true);
    voice_.setPackagedVoices(roleId_, share.voices, share.card.value(QStringLiteral("voice")).toObject());
    if (!share.voices.isEmpty() && manager_.library().available()) {
        const QDir refCacheDir(QFileInfo(manager_.library().databasePath()).dir().filePath(QStringLiteral("voice-cache/refs")));
        if (QDir().mkpath(refCacheDir.absolutePath())) {
            QMap<QString, QString> refFiles;
            QString recErr;
            for (auto it = share.voices.constBegin(); it != share.voices.constEnd(); ++it) {
                const QString relPath = it.value().toObject().value(QStringLiteral("ref_audio")).toString();
                if (relPath.isEmpty()) continue;
                const QString dstPath = refCacheDir.filePath(roleId_ + u'-' + it.key() + QStringLiteral(".wav"));
                const QByteArray wav = manager_.library().roleRecording(roleId_, relPath, recErr);
                if (!wav.isEmpty()) {
                    QFile out(dstPath);
                    if (out.size() != wav.size() && out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        out.write(wav);
                    }
                    if (QFileInfo::exists(dstPath)) {
                        refFiles.insert(it.key(), dstPath);
                    }
                }
            }
            voice_.setPackagedVoiceFiles(roleId_, refFiles);
        }
    }

    activityMeter_.setAsset(*asset);
    window_.setVisualSizeNormalization(manager_.normalizeVisualSize(), manager_.targetVisualSizePx());
    window_.setAsset(std::move(*asset), manager_.stored().scale(roleId_));

    const bool hasPos = manager_.stored().hasSavedPosition(roleId_);
    const bool allowLegacyPos = !hasPos && roleId_ == RoleLibrary::legacyId() && occupiedRects.isEmpty();
    const QPoint fallbackPos = chooseSpawnPosition(window_, occupiedRects);
    const QPoint targetPos = hasPos || allowLegacyPos
        ? manager_.stored().position(roleId_, fallbackPos, allowLegacyPos)
        : fallbackPos;
    window_.placeAt(targetPos, false);
    movement_.setAnchor(window_.pos());
    syncQuietMode();

    followAllSpaces_ = manager_.stored().followAllSpaces(roleId_);
    alwaysOnTop_ = manager_.stored().alwaysOnTop(roleId_);
    window_.setAlwaysOnTop(alwaysOnTop_);

    const bool passThrough = manager_.stored().clickThrough(roleId_);
    window_.setClickThrough(passThrough);
    if (quickControls_) {
        quickControls_->sync(roaming_, followAllSpaces_, alwaysOnTop_, passThrough);
    }

    saveState();
    if (!manager_.isDesktopHidden()) {
        window_.show();
    }
#ifdef Q_OS_MACOS
    manager_.windowLayers().registerPet(window_, followAllSpaces_, alwaysOnTop_);
#endif
    return true;
}

void PetInstance::refreshFromLibrary(bool reloadIdleAsset)
{
    roleName_ = resolveRoleName();
    window_.setWindowTitle(QStringLiteral("AuraPet · %1").arg(roleName_));

    QString shareErr;
    auto share = manager_.library().shareFor(roleId_, shareErr, false);
    if (shareErr.isEmpty() && !share.corpusTexts.isEmpty()) {
        bool missingRef = false;
        for (const auto& tag : {QStringLiteral("zh"), QStringLiteral("ja"), QStringLiteral("en")}) {
            if (share.voices.contains(tag)) {
                continue;
            }
            const QString prefix = QStringLiteral("voice/corpus/%1/").arg(tag);
            for (auto it = share.corpusTexts.constBegin(); it != share.corpusTexts.constEnd(); ++it) {
                if (it.key().startsWith(prefix) && !it.value().toString().trimmed().isEmpty()) {
                    missingRef = true;
                    break;
                }
            }
            if (missingRef) {
                break;
            }
        }
        if (missingRef) {
            QString fullErr;
            auto fullShare = manager_.library().shareFor(roleId_, fullErr, true);
            if (fullErr.isEmpty() && ensureRoleReferenceVoices(fullShare)
                && manager_.library().saveShare(roleId_, fullShare, fullErr)) {
                share.voices = fullShare.voices;
            }
        }
    }
    cachedShareMeta_ = share;
    cachedActions_.clear();
    ++actionLoadGen_;
    roleBehavior_ = share.behavior;
    roleCard_ = share.card;
    personality_ = manager_.stored().personality(roleId_, inferPersonalityPreset(roleName_, roleCard_));
    companionEvents_.setRole(roleId_, roleBehavior_, QDateTime::currentDateTime());

    syncChatFeedbackPreferences();
    chat_.setRole(roleId_, true);
    voice_.setPackagedVoices(roleId_, share.voices, share.card.value(QStringLiteral("voice")).toObject());
    if (!share.voices.isEmpty() && manager_.library().available()) {
        const QDir refCacheDir(QFileInfo(manager_.library().databasePath()).dir().filePath(QStringLiteral("voice-cache/refs")));
        if (QDir().mkpath(refCacheDir.absolutePath())) {
            QMap<QString, QString> refFiles;
            QString recErr;
            for (auto it = share.voices.constBegin(); it != share.voices.constEnd(); ++it) {
                const QString relPath = it.value().toObject().value(QStringLiteral("ref_audio")).toString();
                if (relPath.isEmpty()) continue;
                const QString dstPath = refCacheDir.filePath(roleId_ + u'-' + it.key() + QStringLiteral(".wav"));
                const QByteArray wav = manager_.library().roleRecording(roleId_, relPath, recErr);
                if (!wav.isEmpty()) {
                    QFile out(dstPath);
                    if (out.size() != wav.size() && out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        out.write(wav);
                    }
                    if (QFileInfo::exists(dstPath)) {
                        refFiles.insert(it.key(), dstPath);
                    }
                }
            }
            voice_.setPackagedVoiceFiles(roleId_, refFiles);
        }
    }

    if (reloadIdleAsset) {
        QString assetErr;
        auto asset = loadRoleAction(manager_.library(), roleId_, ActionSlot::Idle, manager_.builtInPath(), assetErr);
        if (!asset && roleId_ == RoleLibrary::builtInId()) {
            assetErr.clear();
            asset = loadPetAsset(manager_.builtInPath(), assetErr);
        }
        if (asset) {
            const QPoint currentPos = window_.pos();
            const int currentScale = window_.scalePercent();
            activityMeter_.setAsset(*asset);
            window_.setVisualSizeNormalization(manager_.normalizeVisualSize(), manager_.targetVisualSizePx());
            window_.setAsset(std::move(*asset), currentScale);
            window_.placeAt(currentPos, false);
        }
    }
}

void PetInstance::saveState(bool force)
{
    if (roleId_.isEmpty()) {
        return;
    }
    const QPoint pos = window_.pos();
    const int scale = window_.scalePercent();
    const double act = movement_.activity();
    if (force || pos != lastSavedPos_ || scale != lastSavedScale_) {
        manager_.stored().saveRoleLayout(roleId_, pos, scale);
        lastSavedPos_ = pos;
        lastSavedScale_ = scale;
    }
    if (force || qAbs(act - lastSavedActivity_) >= 1.0) {
        manager_.stored().setActivity(roleId_, act);
        lastSavedActivity_ = act;
    }
}

void PetInstance::syncQuietMode()
{
    const bool dnd = manager_.focus().doNotDisturb();
    const bool focusTimerActive = manager_.focus().active()
        && manager_.focus().kind() == FocusSession::TimerKind::Focus;
    const bool quiet = manager_.focus().quiet();
    const bool freezeMotion = dnd
        || (focusTimerActive && manager_.focusMotionPolicy() == FocusMotionPolicy::CompletelyStill);
    movement_.setQuietMode(freezeMotion);
    voice_.setQuiet(quiet);
    chatOverlay_.setQuietMode(quiet);
    chat_.setVoiceFirst(voice_.available());
    chat_.setProactiveEnabled(!quiet);
    if (quiet) {
        chatOverlay_.dismissProactiveSpeech();
    }
    syncCompanionRhythm();
}

void PetInstance::applyPrimaryOnly(bool primaryOnly)
{
    window_.setPrimaryOnly(primaryOnly);
    clampToScreen();
}

void PetInstance::clampToScreen()
{
    tether_.cancel();
    window_.placeAt(window_.pos(), true);
    saveState();
}

void PetInstance::moveToDisplay(const QScreen* screen)
{
    if (screen) {
        window_.moveToDisplay(screen);
        saveState();
    }
}

bool PetInstance::clickThrough() const
{
    return window_.windowFlags().testFlag(Qt::WindowTransparentForInput);
}

void PetInstance::setClickThrough(bool enabled)
{
    window_.setClickThrough(enabled);
    manager_.stored().setClickThrough(roleId_, enabled);
    if (quickControls_) {
        quickControls_->sync(roaming_, followAllSpaces_, alwaysOnTop_, enabled);
    }
#ifdef Q_OS_MACOS
    manager_.windowLayers().updatePetPolicy(window_, followAllSpaces_, alwaysOnTop_);
#endif
}

void PetInstance::setFollowAllSpaces(bool enabled)
{
    followAllSpaces_ = enabled;
    manager_.stored().setFollowAllSpaces(roleId_, enabled);
#ifdef Q_OS_MACOS
    if (!enabled) {
        cancelSpaceTransit(true);
    }
#endif
    if (quickControls_) {
        quickControls_->sync(roaming_, followAllSpaces_, alwaysOnTop_, clickThrough());
    }
#ifdef Q_OS_MACOS
    manager_.windowLayers().updatePetPolicy(window_, followAllSpaces_, alwaysOnTop_);
#endif
}

#ifdef Q_OS_MACOS
void PetInstance::prepareSpaceTransit(const QPoint& landingPos)
{
    chatOverlay_.closeInput();
    chatOverlay_.setSpaceTransitTarget(landingPos);
}

void PetInstance::startSpaceTransit(const SpaceTransitPlan& plan)
{
    spaceTransitTimer_.stop();
    spaceTransitPlan_ = plan;
    spaceTransitActive_ = true;
    tether_.cancel();
    chatOverlay_.closeInput();
    chatOverlay_.setSpaceTransitTarget(plan.landingPos.toPoint());
    movement_.setSpaceTransitActive(true);

    const auto initial = sampleSpaceTransit(spaceTransitPlan_, 0.0);
    window_.move(initial.position.toPoint());
    window_.setTransitPose(initial.leanDegrees, initial.scaleX, initial.scaleY);
    spaceTransitClock_.restart();
    spaceTransitTimer_.start();
}

void PetInstance::cancelSpaceTransit(bool clampToBounds)
{
    if (!spaceTransitActive_) {
        return;
    }
    spaceTransitTimer_.stop();
    spaceTransitActive_ = false;
    window_.resetTransitPose();
    if (clampToBounds && window_.isVisible()) {
        window_.placeAt(window_.pos(), false);
    }
    chatOverlay_.endSpaceTransit();
    movement_.finishSpaceTransit(window_.pos(), 1.2);
    manager_.onPetSpaceTransitFinished(roleId_);
}

void PetInstance::tickSpaceTransit()
{
    if (!spaceTransitActive_) {
        spaceTransitTimer_.stop();
        return;
    }
    if (!window_.isVisible() || window_.isDragging()) {
        cancelSpaceTransit(true);
        return;
    }

    const double elapsed = spaceTransitClock_.nsecsElapsed() / 1e9;
    const auto sample = sampleSpaceTransit(spaceTransitPlan_, elapsed);
    const QPoint nextPos = sample.position.toPoint();
    if (nextPos != window_.pos()) {
        window_.move(nextPos);
    }
    window_.setTransitPose(sample.leanDegrees, sample.scaleX, sample.scaleY);

    if (sample.finished) {
        spaceTransitTimer_.stop();
        spaceTransitActive_ = false;
        window_.resetTransitPose();
        window_.placeAt(spaceTransitPlan_.landingPos.toPoint(), false);
        chatOverlay_.endSpaceTransit();
        movement_.finishSpaceTransit(window_.pos(), 2.4);
        saveState(false);
        manager_.onPetSpaceTransitFinished(roleId_);
    }
}
#endif

void PetInstance::setAlwaysOnTop(bool enabled)
{
    alwaysOnTop_ = enabled;
    manager_.stored().setAlwaysOnTop(roleId_, enabled);
    if (quickControls_) {
        quickControls_->sync(roaming_, followAllSpaces_, alwaysOnTop_, clickThrough());
    }
    if (topLayerRadio_ && secondLayerRadio_) {
        topLayerRadio_->setChecked(enabled);
        secondLayerRadio_->setChecked(!enabled);
    }
#ifdef Q_OS_MACOS
    manager_.windowLayers().updatePetPolicy(window_, followAllSpaces_, alwaysOnTop_);
#else
    window_.setAlwaysOnTop(enabled);
#endif
}

bool PetInstance::roaming() const
{
    return roaming_;
}

void PetInstance::setRoaming(bool enabled)
{
    roaming_ = enabled;
    movement_.setEnabled(enabled && !lockedInPlace_ && !formationHold_);
    manager_.stored().setRoaming(roleId_, enabled);
    if (quickControls_) {
        quickControls_->sync(roaming_, followAllSpaces_, alwaysOnTop_, clickThrough());
    }
}

void PetInstance::setFormationHold(bool hold)
{
    formationHold_ = hold;
    movement_.setAnchor(window_.pos());
    movement_.setEnabled(roaming_ && !lockedInPlace_ && !formationHold_);
}

void PetInstance::cancelFormationMotion()
{
    movement_.cancelDestination();
    movement_.setAnchor(window_.pos());
}

void PetInstance::setLockedInPlace(bool locked, bool speakFeedback)
{
    if (lockedInPlace_ == locked) {
        return;
    }
    lockedInPlace_ = locked;
    manager_.stored().native().setValue(QStringLiteral("pet/roles/%1/lockedInPlace").arg(roleId_), locked);
    manager_.stored().native().sync();
    manager_.setLastInteractedRole(roleId_);
    if (locked) {
        movement_.cancelDestination();
        movement_.setEnabled(false);
        movement_.setAnchor(window_.pos());
        if (speakFeedback && window_.isVisible() && !manager_.focus().quiet()) {
            window_.playListenAck();
            const QString line = (QRandomGenerator::global()->bounded(2) == 0)
                ? QStringLiteral("我会在这好好待着。")
                : QStringLiteral("我在这里等你。");
            chatOverlay_.sayFixed(line);
        }
    } else {
        movement_.setAnchor(window_.pos());
        movement_.setEnabled(roaming_ && !formationHold_);
        if (speakFeedback && window_.isVisible() && !manager_.focus().quiet()) {
            window_.playBounce();
            chatOverlay_.sayFixed(QStringLiteral("好呀，我又可以自由活动啦。"));
        }
    }
}

bool PetInstance::handleAction(PetActionId action)
{
    manager_.setLastInteractedRole(roleId_);
    switch (action) {
    case PetActionId::ToggleLockInPlace:
        setLockedInPlace(!lockedInPlace_, true);
        return true;
    case PetActionId::ZoomIn:
        resizePet(window_.scalePercent() + 10);
        return true;
    case PetActionId::ZoomOut:
        resizePet(window_.scalePercent() - 10);
        return true;
    case PetActionId::ZoomReset:
        resizePet(100);
        return true;
    case PetActionId::ToggleRoaming:
        setRoaming(!roaming_);
        return true;
    case PetActionId::CycleFormation:
        manager_.cycleFormation(roleId_);
        return true;
    case PetActionId::PlayHappy:
        playRoleAction(ActionSlot::Happy, false, [this] { window_.playBounce(); });
        return true;
    case PetActionId::PlaySleepy:
        playRoleAction(ActionSlot::Sleepy, false, [this] { window_.playListenAck(); });
        return true;
    case PetActionId::OpenChat:
        if (window_.clickRequested) {
            window_.clickRequested();
        }
        return true;
    }
    return false;
}

void PetInstance::setActivityMeterEnabled(bool enabled)
{
    activityMeter_.setDisplayEnabled(enabled);
    chatOverlay_.setActivityMeterEnabled(enabled);
}

void PetInstance::syncChatFeedbackPreferences()
{
    chatOverlay_.setRoleWaitCueEnabled(manager_.chatRoleWaitCue());
    chatOverlay_.setSendSoundEnabled(manager_.chatSendSound());
    const QString customCue = roleBehavior_.value(QStringLiteral("thinkingCue")).toString().trimmed();
    chatOverlay_.setRoleWaitCueText(customCue);
}

void PetInstance::setPersonality(PetPersonalityPreset preset, bool persist)
{
    personality_ = preset;
    if (persist) {
        manager_.stored().setPersonality(roleId_, preset);
    }
}

PetSlotRecord PetInstance::buildSlotRecord() const
{
    PetSlotRecord rec;
    rec.roleId = roleId_;
    rec.currentCenter = QPointF(window_.pos()) + window_.visualCenterOffset();
    rec.size = window_.visualSize();
    rec.personalSpacePx = personalityTraits(personality_).personalSpacePx;
    rec.personality = personality_;
    rec.rhythm = effectiveRhythm_;
    rec.activity = movement_.activity();
    rec.busy = isBusyOrSpeaking() || window_.isDragging() || !window_.isVisible();
    rec.roaming = roaming_;
    return rec;
}

void PetInstance::moveToFlockTarget(const QPointF& topLeft)
{
    if (lockedInPlace_ || formationHold_ || !window_.isVisible() || window_.isDragging() || !roaming_ || effectiveRhythm_ == EffectiveRhythm::Focus) {
        return;
    }
    const QPointF center = topLeft + QPointF(window_.width() / 2.0, window_.height() / 2.0);
    manager_.blackboard().setReservedCenter(roleId_, center);
    movement_.moveTo(center);
}

void PetInstance::moveToFormationTarget(const QPointF& topLeft, double speedScale, bool allowOffscreen)
{
    if (lockedInPlace_ || !window_.isVisible() || window_.isDragging()) {
        return;
    }
    const QPointF center = topLeft + QPointF(window_.width() / 2.0, window_.height() / 2.0);
    manager_.blackboard().setReservedCenter(roleId_, center);
    movement_.moveTo(center, speedScale, allowOffscreen);
}

void PetInstance::moveToTetherTarget(const QPointF& targetCenter, double speedScale)
{
    if (lockedInPlace_ || !window_.isVisible() || window_.isDragging()) {
        return;
    }
    movement_.moveTo(targetCenter, speedScale);
}

void PetInstance::reactToPassBy(PetPersonalityPreset otherPersonality)
{
    Q_UNUSED(otherPersonality);
    if (!window_.isVisible() || window_.isDragging()) {
        return;
    }
    movement_.pauseBriefly(personality_ == PetPersonalityPreset::Calm ? 0.55 : 0.75);
    if (personality_ == PetPersonalityPreset::Lively || personality_ == PetPersonalityPreset::Curious) {
        window_.playBounce();
    } else {
        window_.playListenAck();
    }
}

void PetInstance::saySocialMicroLine(const QString& text)
{
    if (!window_.isVisible() || manager_.focus().quiet() || isBusyOrSpeaking()) {
        return;
    }
    chatOverlay_.sayBanter(text);
}

void PetInstance::dismissBackgroundSpeech()
{
    chatOverlay_.dismissProactiveSpeech();
}

bool PetInstance::startAiBanter(const QString& promptHint, std::function<void(const QString&)> onFinished)
{
    if (!window_.isVisible() || manager_.focus().quiet() || isBusyOrSpeaking() || roleId_.isEmpty()) {
        return false;
    }
    chat_.setRole(roleId_);
    pendingBanterCallback_ = std::move(onFinished);
    if (!chat_.speakBanter(promptHint)) {
        pendingBanterCallback_ = {};
        return false;
    }
    return true;
}

void PetInstance::selectKibble(const QString& kibble, bool persist)
{
    if (kibble == QStringLiteral("high")) {
        setCompanionMode(CompanionMode::Play, persist);
    } else if (kibble == QStringLiteral("slow")) {
        setCompanionMode(CompanionMode::Focus, persist);
    } else {
        setCompanionMode(CompanionMode::Daily, persist);
    }
}

QString PetInstance::activeOverrideTag() const
{
    if (manager_.focus().doNotDisturb()) {
        return QStringLiteral("勿扰 · 静伴");
    }
    if (manager_.focus().active()) {
        if (manager_.focus().kind() == FocusSession::TimerKind::Focus) {
            return manager_.focusMotionPolicy() == FocusMotionPolicy::CompletelyStill
                ? QStringLiteral("专注计时 · 静止")
                : QStringLiteral("专注计时 · 静伴");
        }
        return QStringLiteral("休息中 · 日常");
    }
    return {};
}

void PetInstance::setCompanionMode(CompanionMode mode, bool persist)
{
    companionMode_ = mode;
    loadedKibble_ = mode == CompanionMode::Play ? std::optional{PetTreat::HighKibble}
        : mode == CompanionMode::Focus ? std::optional{PetTreat::SlowKibble} : std::nullopt;
    if (persist) {
        manager_.stored().setCompanionMode(roleId_, mode);
    }
    syncCompanionRhythm(manager_.currentForegroundContext(), QDateTime::currentDateTime());
}

void PetInstance::syncCompanionRhythm()
{
    syncCompanionRhythm(manager_.currentForegroundContext(), QDateTime::currentDateTime());
}

void PetInstance::syncCompanionRhythm(const ForegroundContext& fg, const QDateTime& now)
{
    RhythmContext ctx;
    ctx.userMode = companionMode_;
    ctx.doNotDisturb = manager_.focus().doNotDisturb();
    ctx.focusTimerActive = manager_.focus().active()
        && manager_.focus().kind() == FocusSession::TimerKind::Focus;
    ctx.breakTimerActive = manager_.focus().active()
        && manager_.focus().kind() != FocusSession::TimerKind::Focus;
    ctx.appActive = fg.selfAppActive || chatActivity_;
    const QDateTime last = companionEvents_.lastInteraction();
    ctx.recentInteraction = last.isValid() && last.secsTo(now) >= 0 && last.secsTo(now) <= 120;
    ctx.externalFullScreen = fg.externalFullScreen;

    const EffectiveRhythm next = resolveEffectiveRhythm(ctx);
    const bool rhythmChanged = (next != effectiveRhythm_) || (movement_.rhythm() != next);
    if (rhythmChanged) {
        effectiveRhythm_ = next;
        if (next == EffectiveRhythm::Focus) {
            movement_.setAnchor(window_.pos());
        }
        movement_.setRhythm(next);
        scheduleNextProactive(now);
    } else if (!nextProactiveAt_.isValid() && ::applyBehaviorTuning(effectiveRhythm_, manager_.behaviorTuning()).proactiveMinSec > 0) {
        scheduleNextProactive(now);
    }
    if (treatCard_) {
        treatCard_->setCompanionState(companionMode_, effectiveRhythm_, activeOverrideTag());
    }
}

void PetInstance::applyBehaviorTuning(const BehaviorTuning& tuning)
{
    movement_.setTuning(tuning);
    scheduleNextProactive(QDateTime::currentDateTime());
}

void PetInstance::scheduleNextProactive(const QDateTime& now)
{
    const RhythmProfile profile = ::applyBehaviorTuning(effectiveRhythm_, manager_.behaviorTuning());
    if (profile.proactiveMinSec <= 0 || profile.proactiveMaxSec <= 0) {
        nextProactiveAt_ = QDateTime();
        return;
    }
    const int span = qMax(1, profile.proactiveMaxSec - profile.proactiveMinSec + 1);
    const int delay = profile.proactiveMinSec + QRandomGenerator::global()->bounded(span);
    nextProactiveAt_ = now.addSecs(delay);
}

void PetInstance::playRandomSpeechFromShareAsync(const RoleShare& share)
{
    auto choices = randomSpeechChoices(share);
    if (choices.isEmpty() || manager_.focus().quiet() || !window_.isVisible()) {
        return;
    }
    const auto firstPick = speechDraw_.take(roleId_, choices);
    if (firstPick.recording.isEmpty()) {
        chatOverlay_.sayRandom(firstPick.text);
        return;
    }
    const QString dbPath = manager_.library().databasePath();
    if (dbPath.isEmpty() || dbPath == QStringLiteral(":memory:")) {
        QString err;
        auto pick = firstPick;
        while (!choices.isEmpty()) {
            if (pick.recording.isEmpty()) {
                chatOverlay_.sayRandom(pick.text);
                return;
            }
            const auto audio = manager_.library().roleRecording(roleId_, pick.recording, err);
            if (!audio.isEmpty() && recordingDigest(audio) == pick.digest) {
                chatOverlay_.sayRandom(pick.text, audio);
                return;
            }
            choices.removeIf([&](const RandomSpeechChoice& item) { return item.id == pick.id; });
            if (!choices.isEmpty()) {
                pick = speechDraw_.take(roleId_, choices);
            }
        }
        return;
    }

    const quint64 gen = ++speechLoadGen_;
    const QString roleId = roleId_;
    const QPointer<PetInstance> guard(this);
    (void)QtConcurrent::run([guard, gen, dbPath, roleId, firstPick, choices]() mutable {
        RoleLibrary worker;
        QString err;
        if (!worker.openReadOnly(dbPath, err)) {
            return;
        }
        QString chosenText;
        QByteArray chosenAudio;
        auto tryChoice = [&](const RandomSpeechChoice& c) -> bool {
            if (c.recording.isEmpty()) {
                chosenText = c.text;
                return true;
            }
            const QByteArray audio = worker.roleRecording(roleId, c.recording, err);
            if (!audio.isEmpty() && recordingDigest(audio) == c.digest) {
                chosenText = c.text;
                chosenAudio = audio;
                return true;
            }
            return false;
        };
        bool matched = tryChoice(firstPick);
        if (!matched) {
            for (const auto& item : choices) {
                if (item.id == firstPick.id) continue;
                if (tryChoice(item)) {
                    matched = true;
                    break;
                }
            }
        }
        if (!matched) {
            return;
        }
        QMetaObject::invokeMethod(qApp, [guard, gen, chosenText = std::move(chosenText), chosenAudio = std::move(chosenAudio)]() mutable {
            if (!guard || guard->speechLoadGen_ != gen || guard->manager_.focus().quiet() || !guard->window_.isVisible()) {
                return;
            }
            guard->chatOverlay_.sayRandom(chosenText, chosenAudio);
        }, Qt::QueuedConnection);
    });
}

bool PetInstance::triggerProactiveSpeech(const QDateTime& now)
{
    if (roleId_.isEmpty() || chat_.busy() || manager_.focus().quiet()) {
        return false;
    }
    chat_.setRole(roleId_);
    bool spoke = false;
    if (randomSpeechConfig(cachedShareMeta_.behavior).withAi && chat_.speak()) {
        spoke = true;
    } else if (!randomSpeechChoices(cachedShareMeta_).isEmpty()) {
        playRandomSpeechFromShareAsync(cachedShareMeta_);
        spoke = true;
    }
    if (spoke) {
        const double cost = ::applyBehaviorTuning(effectiveRhythm_, manager_.behaviorTuning()).proactiveActivityCost;
        if (cost > 0.0) {
            movement_.adjustActivity(-cost);
        }
    }
    scheduleNextProactive(now);
    return spoke;
}

void PetInstance::useTreat(PetTreat treat)
{
    companionEvents_.interacted(QDateTime::currentDateTime());
    manager_.recordInteraction();
    using Feedback = ActivityMeter::Feedback;
    if (treat == PetTreat::SlowKibble || treat == PetTreat::HighKibble) {
        const CompanionMode target = treat == PetTreat::HighKibble ? CompanionMode::Play : CompanionMode::Focus;
        if (companionMode_ == target) {
            setCompanionMode(CompanionMode::Daily, true);
            activityMeter_.flash(Feedback::Neutral);
        } else {
            setCompanionMode(target, true);
            activityMeter_.flash(target == CompanionMode::Play ? Feedback::Raise : Feedback::Lower);
            runEvent(target == CompanionMode::Play ? CompanionEvent::HighKibble : CompanionEvent::SlowKibble);
        }
        saveState();
        return;
    }

    if (treat == PetTreat::Catnip) {
        activityMeter_.flash(movement_.activity() < 100 ? Feedback::Raise : Feedback::Neutral);
        movement_.adjustActivity(catnipActivityGain);
        treatEffect_.play(treat);
        runEvent(CompanionEvent::Catnip);
        manager_.publishSocialAd(AdKind::UserTreat, roleId_, QPointF(window_.frameGeometry().center()),
                                 360.0, 2, 7500);
    } else if (movement_.activity() > 0) {
        activityMeter_.flash(Feedback::Lower);
        movement_.adjustActivity(-yarnActivityCost);
        treatEffect_.play(treat);
        if (!runEvent(CompanionEvent::Yarn) && window_.isVisible()) {
            playRoleAction(ActionSlot::Happy, false, [this] { window_.playBounce(); });
        }
        manager_.publishSocialAd(AdKind::UserTreat, roleId_, QPointF(window_.frameGeometry().center()),
                                 360.0, 2, 7500);
    } else {
        activityMeter_.flash(Feedback::Neutral);
    }
    saveState();
}

bool PetInstance::playRoleAction(ActionSlot slot, bool explainMissing, std::function<void()> onMissing)
{
    const int slotKey = static_cast<int>(slot);
    const auto cachedIt = cachedActions_.constFind(slotKey);
    if (cachedIt != cachedActions_.constEnd()) {
        window_.playAction(makePlayableAsset(cachedIt.value()), slot == ActionSlot::Sleepy ? 2200 : 1200);
        if (!manager_.isDesktopHidden()) {
            window_.show();
        }
        return true;
    }

    const QString dbPath = manager_.library().databasePath();
    if (roleId_ == RoleLibrary::builtInId() || dbPath.isEmpty() || dbPath == QStringLiteral(":memory:")) {
        QString actionError;
        auto asset = loadRoleAction(manager_.library(), roleId_, slot, manager_.builtInPath(), actionError);
        if (!asset) {
            if (onMissing) {
                onMissing();
            } else if (explainMissing) {
                QMessageBox::information(&window_, QStringLiteral("无法播放动作"), actionError.isEmpty()
                    ? QStringLiteral("可以在「动作与姿态 → 配置角色动作」中为「%1」设置%2素材。")
                          .arg(roleName_, actionSlotName(slot))
                    : actionError);
            }
            return false;
        }
        window_.playAction(std::move(*asset), slot == ActionSlot::Sleepy ? 2200 : 1200);
        if (!manager_.isDesktopHidden()) {
            window_.show();
        }
        return true;
    }

    const quint64 gen = ++actionLoadGen_;
    const QString roleId = roleId_;
    const QString roleName = roleName_;
    const QPointer<PetInstance> guard(this);
    (void)QtConcurrent::run([guard, gen, dbPath, roleId, roleName, slot, slotKey, explainMissing,
                             onMissing = std::move(onMissing)]() mutable {
        QString actionError;
        std::optional<PreparedPetAsset> prepared;
        RoleLibrary worker;
        if (worker.openReadOnly(dbPath, actionError)) {
            if (const auto stored = worker.actionFor(roleId, slot, actionError)) {
                prepared = decodePetPixels(stored->bytes, actionError);
            }
        }
        QMetaObject::invokeMethod(qApp, [guard, gen, slot, slotKey, roleName, explainMissing,
                                         prepared = std::move(prepared), actionError = std::move(actionError),
                                         onMissing = std::move(onMissing)]() mutable {
            if (!guard || guard->actionLoadGen_ != gen) {
                return;
            }
            if (!prepared) {
                if (onMissing) {
                    onMissing();
                } else if (explainMissing) {
                    QMessageBox::information(&guard->window_, QStringLiteral("无法播放动作"), actionError.isEmpty()
                        ? QStringLiteral("可以在「动作与姿态 → 配置角色动作」中为「%1」设置%2素材。")
                              .arg(roleName, actionSlotName(slot))
                        : actionError);
                }
                return;
            }
            guard->cachedActions_.insert(slotKey, *prepared);
            guard->window_.playAction(makePlayableAsset(std::move(*prepared)), slot == ActionSlot::Sleepy ? 2200 : 1200);
            if (!guard->manager_.isDesktopHidden()) {
                guard->window_.show();
            }
        }, Qt::QueuedConnection);
    });
    return true;
}

bool PetInstance::playEventAction(const QJsonObject& binding)
{
    const auto action = binding.value(QStringLiteral("action")).toString();
    if (action.isEmpty()) {
        return false;
    }
    if (action == QStringLiteral("idle")) {
        window_.returnToIdle();
    } else if (action == QStringLiteral("bounce")) {
        window_.playBounce();
    } else if (action == QStringLiteral("happy")) {
        playRoleAction(ActionSlot::Happy, false, [this] { window_.playBounce(); });
    } else if (action == QStringLiteral("sleepy")) {
        playRoleAction(ActionSlot::Sleepy, false, [this] { window_.playBounce(); });
    }
    return true;
}

bool PetInstance::sayEventLine(const QJsonObject& binding, bool atFocusStart)
{
    const auto line = binding.value(QStringLiteral("line")).toString();
    if ((!manager_.focus().quiet() || (atFocusStart && !manager_.focus().doNotDisturb())) && !line.isEmpty()) {
        chatOverlay_.sayFixed(line);
        return true;
    }
    return false;
}

bool PetInstance::runBinding(const QJsonObject& binding, bool atFocusStart)
{
    sayEventLine(binding, atFocusStart);
    return playEventAction(binding);
}

bool PetInstance::runEvent(CompanionEvent event)
{
    return runBinding(companionEvents_.binding(event));
}

void PetInstance::announceBanner(const QString& text)
{
    if (window_.isVisible() && !manager_.focus().doNotDisturb()) {
        focusNotice_.announce(text);
    }
}

void PetInstance::handleFocusCompleted(bool announce, bool allowFallbackVoice)
{
    if (!window_.isVisible() || manager_.focus().doNotDisturb()) {
        return;
    }
    if (announce) {
        focusNotice_.announce(
            QStringLiteral("专注结束 · 建议休息 %1 分钟").arg(manager_.focus().recommendedBreakMinutes()));
    }
    const auto endAct = manager_.focus().endAction();
    const auto binding = companionEvents_.binding(CompanionEvent::FocusFinished);
    const bool hasLine = sayEventLine(binding);
    if (!hasLine && allowFallbackVoice && endAct != FocusSession::EndAction::Text && voice_.available()) {
        chatOverlay_.sayFixed(QStringLiteral("专注结束，休息一下吧。"));
    }
    if (playEventAction(binding)) {
        return;
    }
    if (endAct == FocusSession::EndAction::Bounce) {
        window_.playBounce();
    } else if (endAct == FocusSession::EndAction::Happy) {
        playRoleAction(ActionSlot::Happy, false, [this] { window_.playBounce(); });
    }
}

bool PetInstance::isVoiceBusy() const
{
    return voice_.busy();
}

bool PetInstance::pollReminder(const QDateTime& now, bool anyVoiceBusy)
{
    const bool available = window_.isVisible() && !manager_.focus().quiet()
        && !QApplication::activeModalWidget() && !QApplication::activePopupWidget() && !anyVoiceBusy
        && !chatActivity_ && !chat_.busy() && !voice_.busy();
    const bool suppressLow = (effectiveRhythm_ == EffectiveRhythm::Focus);
    const auto action = companionEvents_.nextReminder(now, movement_.activity(), available, suppressLow);
    if (!action.isEmpty()) {
        runBinding(action);
        return true;
    }
    if (!available || effectiveRhythm_ == EffectiveRhythm::Focus) {
        return false;
    }
    const RhythmProfile profile = ::applyBehaviorTuning(effectiveRhythm_, manager_.behaviorTuning());
    if (profile.proactiveMinSec <= 0) {
        return false;
    }
    if (!nextProactiveAt_.isValid()) {
        scheduleNextProactive(now);
        return false;
    }
    if (now >= nextProactiveAt_ && movement_.activity() >= profile.proactiveMinActivity) {
        return triggerProactiveSpeech(now);
    }
    return false;
}

void PetInstance::openRoleCardDialog()
{
    if (!manager_.library().available() || roleId_.isEmpty()) {
        return;
    }
    showRoleCard(window_, manager_.library(), roleId_, manager_.voiceTraining(), [this] {
        manager_.refreshAllMetadata();
    });
    manager_.refreshAllMetadata();
}

void PetInstance::openActionsDialog()
{
    if (editingActions_ || roleId_.isEmpty()) {
        return;
    }
    if (!manager_.library().available()) {
        QMessageBox::warning(&window_, QStringLiteral("无法打开角色动作"), manager_.libraryError());
        return;
    }
    QScopedValueRollback<bool> guard(editingActions_, true);
    if (editRoleActions(manager_.library(), roleId_, manager_.builtInPath(), &window_)) {
        refreshFromLibrary(true);
    }
}

void PetInstance::resizePet(int scalePercent)
{
    window_.setScalePercent(scalePercent);
    saveState();
}

void PetInstance::configureVoice()
{
    voice_.configure(window_, roleId_);
    chat_.setVoiceFirst(voice_.available());
}

void PetInstance::testVoice()
{
    chatOverlay_.sayFixed(QStringLiteral("你好，桌宠语音已经就绪。"));
}

void PetInstance::openChatHistory()
{
    if (historyOpen_ || roleId_.isEmpty()) {
        return;
    }
    if (!manager_.library().available()) {
        QMessageBox::warning(&window_, QStringLiteral("无法读取聊天记录"), manager_.libraryError());
        return;
    }
    QScopedValueRollback<bool> opening(historyOpen_, true);
    chatOverlay_.closeInput();
    chat_.setRole(roleId_);
    showRoleChatHistory(chat_, manager_.library(), manager_.stored().native(), &window_);
}

void PetInstance::updateMenuState()
{
    manager_.setLastInteractedRole(roleId_);
    movement_.postpone();
    syncCompanionRhythm();
    if (statusBanner_) {
        const QString displayName = lockedInPlace_ ? (roleName_ + QStringLiteral(" · 已锁定")) : roleName_;
        statusBanner_->refresh(window_.previewPixmap(), displayName, movement_.activity(),
                               window_.scalePercent(), clickThrough(),
                               manager_.petIndex(roleId_) + 1, static_cast<int>(manager_.petCount()));
    }
    if (quickControls_) {
        quickControls_->sync(roaming(), followAllSpaces_, alwaysOnTop_, clickThrough());
    }
    if (lockInPlaceAction_) {
        const QString hint = loadPetKeybinding(manager_.stored().native(), PetActionId::ToggleLockInPlace).displayText();
        lockInPlaceAction_->setText(hint.isEmpty()
            ? QStringLiteral("原地锁定")
            : QStringLiteral("原地锁定 (%1)").arg(hint));
        QSignalBlocker b(lockInPlaceAction_);
        lockInPlaceAction_->setChecked(lockedInPlace_);
    }
    const bool isLeader = (manager_.formationLeaderId() == roleId_);
    const FormationMode mode = manager_.formationMode();
    if (followLineAction_) followLineAction_->setChecked(isLeader && mode == FormationMode::Line);
    if (followDiamondAction_) followDiamondAction_->setChecked(isLeader && mode == FormationMode::Diamond);
    if (followSquareAction_) followSquareAction_->setChecked(isLeader && mode == FormationMode::Square);
    if (followEdgeBottomAction_) followEdgeBottomAction_->setChecked(mode == FormationMode::EdgeBottom);
    if (followEdgeTopAction_) followEdgeTopAction_->setChecked(mode == FormationMode::EdgeTop);
    if (followEdgeLeftAction_) followEdgeLeftAction_->setChecked(mode == FormationMode::EdgeLeft);
    if (followEdgeRightAction_) followEdgeRightAction_->setChecked(mode == FormationMode::EdgeRight);
    if (followEdgePerimeterAction_) followEdgePerimeterAction_->setChecked(mode == FormationMode::EdgePerimeter);
    if (followEdgeReflowAction_) {
        QSignalBlocker b(followEdgeReflowAction_);
        followEdgeReflowAction_->setChecked(manager_.formationEdgeReflow());
    }
    if (followOffAction_) followOffAction_->setEnabled(mode != FormationMode::None);
    if (voiceTestAction_) {
        voiceTestAction_->setEnabled(window_.isVisible() && voice_.available());
    }
    if (scaleInfoAction_) {
        scaleInfoAction_->setText(QStringLiteral("当前大小：%1%").arg(window_.scalePercent()));
    }
    if (dismissAction_) {
        dismissAction_->setVisible(true);
        dismissAction_->setEnabled(true);
    }
    if (visibilityAction_) {
        visibilityAction_->setText(manager_.isDesktopHidden()
            ? QCoreApplication::translate("DesktopMenu", "显示全部桌宠")
            : QCoreApplication::translate("DesktopMenu", "隐藏桌宠"));
    }
    if (zoomInAction_) {
        zoomInAction_->setEnabled(window_.scalePercent() < 200);
    }
    if (zoomOutAction_) {
        zoomOutAction_->setEnabled(window_.scalePercent() > 50);
    }
    if (resetZoomAction_) {
        resetZoomAction_->setEnabled(window_.scalePercent() != 100);
    }
    if (topLayerRadio_ && secondLayerRadio_) {
        topLayerRadio_->setChecked(alwaysOnTop_);
        secondLayerRadio_->setChecked(!alwaysOnTop_);
    }
    if (primaryDisplayAction_ && currentDisplayAction_) {
        const bool primary = manager_.stored().primaryScreenOnly();
        primaryDisplayAction_->setChecked(primary);
        currentDisplayAction_->setChecked(!primary);
    }
}

void PetInstance::buildContextMenu()
{
    contextMenu_.setToolTipsVisible(true);

    // 1. Unified Top Dashboard: Role Identity Card (sole Role Library entry) + Treats + Quick Toggles
    auto* bannerAction = new QWidgetAction(&contextMenu_);
    statusBanner_ = new PetStatusBanner;
    statusBanner_->openLibraryRequested = [this] {
        contextMenu_.hide();
        const QString preferred = roleId_;
        QTimer::singleShot(0, &manager_, [mgr = &manager_, preferred] { mgr->openRoleLibrary(preferred); });
    };
    bannerAction->setDefaultWidget(statusBanner_);
    contextMenu_.addAction(bannerAction);

    auto* treatHeader = new QWidgetAction(&contextMenu_);
    treatCard_ = new TreatCard;
    treatCard_->setCompanionState(companionMode_, effectiveRhythm_, activeOverrideTag());
    treatCard_->modeSelected = [this](CompanionMode mode) {
        companionEvents_.interacted(QDateTime::currentDateTime());
        manager_.recordInteraction();
        const bool changed = (companionMode_ != mode);
        setCompanionMode(mode, true);
        if (changed) {
            using Feedback = ActivityMeter::Feedback;
            if (mode == CompanionMode::Play) {
                activityMeter_.flash(Feedback::Raise);
                runEvent(CompanionEvent::HighKibble);
            } else if (mode == CompanionMode::Focus) {
                activityMeter_.flash(Feedback::Lower);
                runEvent(CompanionEvent::SlowKibble);
            } else {
                activityMeter_.flash(Feedback::Neutral);
            }
        }
        saveState();
    };
    treatCard_->picked = [this](PetTreat treat) {
        contextMenu_.hide();
        useTreat(treat);
    };
    treatHeader->setDefaultWidget(treatCard_);
    contextMenu_.addAction(treatHeader);

    auto* quickAction = new QWidgetAction(&contextMenu_);
    quickControls_ = new PetQuickControls;
    quickControls_->roamToggled = [this](bool on) { setRoaming(on); };
    quickControls_->followToggled = [this](bool on) { setFollowAllSpaces(on); };
    quickControls_->topToggled = [this](bool on) { setAlwaysOnTop(on); };
    quickControls_->clickThroughToggled = [this](bool on) {
        setClickThrough(on);
        if (on) {
            contextMenu_.hide();
        }
    };
    quickAction->setDefaultWidget(quickControls_);
    contextMenu_.addAction(quickAction);
    contextMenu_.addSeparator();

    // 1.5 Quick Gather Formation & Lock-In-Place
    auto* followMenu = contextMenu_.addMenu(QStringLiteral("快速集合"));
    assignMenuGlyph(followMenu->menuAction(), MenuGlyph::PetsGroup);
    followLineAction_ = followMenu->addAction(QStringLiteral("线性排列（一字排开）"));
    followDiamondAction_ = followMenu->addAction(QStringLiteral("棱形排列（菱形护卫）"));
    followSquareAction_ = followMenu->addAction(QStringLiteral("方形排列（方阵整齐）"));
    followMenu->addSeparator();
    followEdgeBottomAction_ = followMenu->addAction(QStringLiteral("贴底排布（底边一字）"));
    followEdgeTopAction_ = followMenu->addAction(QStringLiteral("贴顶排布（顶边一字）"));
    followEdgeLeftAction_ = followMenu->addAction(QStringLiteral("贴左排布（左边竖排）"));
    followEdgeRightAction_ = followMenu->addAction(QStringLiteral("贴右排布（右边竖排）"));
    followEdgePerimeterAction_ = followMenu->addAction(QStringLiteral("四边环绕（沿屏幕四周）"));
    for (auto* act : {followLineAction_, followDiamondAction_, followSquareAction_,
                      followEdgeBottomAction_, followEdgeTopAction_, followEdgeLeftAction_,
                      followEdgeRightAction_, followEdgePerimeterAction_}) {
        act->setCheckable(true);
    }
    connect(followLineAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::Line, roleId_);
    });
    connect(followDiamondAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::Diamond, roleId_);
    });
    connect(followSquareAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::Square, roleId_);
    });
    connect(followEdgeBottomAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::EdgeBottom, roleId_);
    });
    connect(followEdgeTopAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::EdgeTop, roleId_);
    });
    connect(followEdgeLeftAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::EdgeLeft, roleId_);
    });
    connect(followEdgeRightAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::EdgeRight, roleId_);
    });
    connect(followEdgePerimeterAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::EdgePerimeter, roleId_);
    });
    followMenu->addSeparator();
    followEdgeReflowAction_ = followMenu->addAction(QStringLiteral("是否边界重排"));
    followEdgeReflowAction_->setCheckable(true);
    followEdgeReflowAction_->setToolTip(QStringLiteral("开启后，集合中将超出屏幕的桌宠会沿屏幕边界自动贴边排列，屏内桌宠保持原队形不受影响"));
    connect(followEdgeReflowAction_, &QAction::triggered, &window_, [this](bool checked) {
        manager_.setFormationEdgeReflow(checked);
    });
    followOffAction_ = followMenu->addAction(QStringLiteral("解除集合（恢复自由）"));
    connect(followOffAction_, &QAction::triggered, &window_, [this] {
        manager_.setFormation(FormationMode::None, {});
    });

    lockInPlaceAction_ = contextMenu_.addAction(QStringLiteral("原地锁定"));
    assignMenuGlyph(lockInPlaceAction_, MenuGlyph::LayerOrder);
    lockInPlaceAction_->setCheckable(true);
    connect(lockInPlaceAction_, &QAction::triggered, &window_, [this](bool checked) {
        setLockedInPlace(checked, true);
    });
    contextMenu_.addSeparator();

    // 2. Role Interaction, Companion & Display Submenus
    auto* dialogueMenu = contextMenu_.addMenu(QStringLiteral("对话与语音"));
    assignMenuGlyph(dialogueMenu->menuAction(), MenuGlyph::Dialogue);
    auto* roleCard = dialogueMenu->addAction(QStringLiteral("角色卡与音色训练…"));
    roleCard->setObjectName(QStringLiteral("showRoleCard"));
    connect(roleCard, &QAction::triggered, &window_, [this] { openRoleCardDialog(); });
    connect(dialogueMenu->addAction(QStringLiteral("聊天记录与记忆…")),
            &QAction::triggered, &window_, [this] { openChatHistory(); });
    dialogueMenu->addSeparator();
    connect(dialogueMenu->addAction(QStringLiteral("回复语音设置…")),
            &QAction::triggered, &window_, [this] { configureVoice(); });
    voiceTestAction_ = dialogueMenu->addAction(QStringLiteral("试听当前发音"));
    voiceTestAction_->setObjectName(QStringLiteral("testReplyVoice"));
    connect(voiceTestAction_, &QAction::triggered, &window_, [this] { testVoice(); });
    connect(dialogueMenu->addAction(QStringLiteral("本机千问语音服务…")),
            &QAction::triggered, &window_, [this] { showVoiceService(window_); });

    auto* actionsMenu = contextMenu_.addMenu(QStringLiteral("动作与姿态"));
    assignMenuGlyph(actionsMenu->menuAction(), MenuGlyph::Actions);
    connect(actionsMenu->addAction(QCoreApplication::translate("DesktopMenu", "播放开心")),
            &QAction::triggered, &window_, [this] { playRoleAction(ActionSlot::Happy, true); });
    connect(actionsMenu->addAction(QCoreApplication::translate("DesktopMenu", "播放困倦")),
            &QAction::triggered, &window_, [this] { playRoleAction(ActionSlot::Sleepy, true); });
    connect(actionsMenu->addAction(QCoreApplication::translate("DesktopMenu", "回到待机")),
            &QAction::triggered, &window_, &PetWindow::returnToIdle);
    actionsMenu->addSeparator();
    auto* personalitySub = actionsMenu->addMenu(QStringLiteral("角色性格模板"));
    personalitySub->setToolTipsVisible(true);
    auto* personalityGroup = new QActionGroup(personalitySub);
    for (const auto preset : petPersonalityPresets) {
        auto* act = personalitySub->addAction(personalityName(preset));
        act->setToolTip(personalityDescription(preset));
        act->setCheckable(true);
        act->setData(static_cast<int>(preset));
        personalityGroup->addAction(act);
    }
    connect(personalitySub, &QMenu::aboutToShow, &window_, [this, personalityGroup] {
        for (QAction* act : personalityGroup->actions()) {
            act->setChecked(act->data().toInt() == static_cast<int>(personality_));
        }
    });
    connect(personalityGroup, &QActionGroup::triggered, &window_, [this](QAction* selected) {
        if (selected) {
            setPersonality(static_cast<PetPersonalityPreset>(selected->data().toInt()), true);
        }
    });
    actionsMenu->addSeparator();
    connect(actionsMenu->addAction(QStringLiteral("配置角色动作…")),
            &QAction::triggered, &window_, [this] { openActionsDialog(); });

    auto* companionSub = addCompanionMenu(contextMenu_, window_, manager_.focus());
    assignMenuGlyph(companionSub->menuAction(), MenuGlyph::Companion);

    auto* appearanceMenu = contextMenu_.addMenu(QStringLiteral("外观与屏幕"));
    assignMenuGlyph(appearanceMenu->menuAction(), MenuGlyph::Appearance);
    appearanceMenu->setToolTipsVisible(true);
    scaleInfoAction_ = appearanceMenu->addAction(QStringLiteral("当前大小：100%"));
    scaleInfoAction_->setEnabled(false);
    zoomInAction_ = appearanceMenu->addAction(QStringLiteral("放大桌宠 (+10%)"));
    connect(zoomInAction_, &QAction::triggered, &window_, [this] { resizePet(window_.scalePercent() + 10); });
    zoomOutAction_ = appearanceMenu->addAction(QStringLiteral("缩小桌宠 (-10%)"));
    connect(zoomOutAction_, &QAction::triggered, &window_, [this] { resizePet(window_.scalePercent() - 10); });
    resetZoomAction_ = appearanceMenu->addAction(QStringLiteral("恢复默认大小 (100%)"));
    connect(resetZoomAction_, &QAction::triggered, &window_, [this] { resizePet(100); });

    appearanceMenu->addSeparator();
    auto* layerTitle = appearanceMenu->addAction(QStringLiteral("窗口浮现层级"));
    layerTitle->setEnabled(false);
    auto* layerGroup = new QActionGroup(appearanceMenu);
    topLayerRadio_ = appearanceMenu->addAction(QStringLiteral("保持浮现在最上层"));
    secondLayerRadio_ = appearanceMenu->addAction(QStringLiteral("活跃窗口下第二层（不被旧窗口掩盖）"));
    for (auto* act : {topLayerRadio_, secondLayerRadio_}) {
        act->setCheckable(true);
        layerGroup->addAction(act);
    }
    connect(layerGroup, &QActionGroup::triggered, &window_, [this](QAction* selected) {
        setAlwaysOnTop(selected == topLayerRadio_);
    });

    appearanceMenu->addSeparator();
    connect(appearanceMenu->addAction(QStringLiteral("移到鼠标所在屏幕")), &QAction::triggered, &window_, [this] {
        if (const auto* screen = QGuiApplication::screenAt(QCursor::pos())) {
            if (manager_.stored().primaryScreenOnly()) {
                manager_.setPrimaryScreenOnly(false);
            }
            moveToDisplay(screen);
        }
    });
    connect(appearanceMenu->addAction(QStringLiteral("移到主屏幕")),
            &QAction::triggered, &window_, [this] { moveToDisplay(QGuiApplication::primaryScreen()); });

    appearanceMenu->addSeparator();
    auto* displayPolicies = new QActionGroup(appearanceMenu);
    currentDisplayAction_ = appearanceMenu->addAction(QStringLiteral("停留在当前所在屏幕"));
    primaryDisplayAction_ = appearanceMenu->addAction(QStringLiteral("固定在主屏幕"));
    for (auto* action : {currentDisplayAction_, primaryDisplayAction_}) {
        action->setCheckable(true);
        displayPolicies->addAction(action);
    }
    connect(displayPolicies, &QActionGroup::triggered, &window_, [this](QAction* selected) {
        manager_.setPrimaryScreenOnly(selected == primaryDisplayAction_);
    });

    contextMenu_.addSeparator();

    // 3. Assets, Preferences & Visibility
    auto* assetsMenu = contextMenu_.addMenu(QStringLiteral("导入与备份"));
    assignMenuGlyph(assetsMenu->menuAction(), MenuGlyph::ImportBackup);
    connect(assetsMenu->addAction(QStringLiteral("导入图片或动图（智能抠图）…")),
            &QAction::triggered, &window_, [this] { manager_.pickAndImportAsset(true); });
    connect(assetsMenu->addAction(QStringLiteral("原样导入并播放…")),
            &QAction::triggered, &window_, [this] { manager_.pickAndImportAsset(false); });
    assetsMenu->addSeparator();
    connect(assetsMenu->addAction(QStringLiteral("备份本地角色库…")),
            &QAction::triggered, &window_, [this] { manager_.backupLibrary(&window_); });

    auto* appSettingsAction = contextMenu_.addAction(QStringLiteral("偏好设置…"));
    assignMenuGlyph(appSettingsAction, MenuGlyph::Settings);
    connect(appSettingsAction, &QAction::triggered, &window_, [this] {
        QTimer::singleShot(0, &manager_, [mgr = &manager_, win = QPointer<QWidget>(&window_)] {
            mgr->openPreferencesDialog(win.data());
        });
    });

    dismissAction_ = contextMenu_.addAction(QStringLiteral("收起此桌宠"));
    assignMenuGlyph(dismissAction_, MenuGlyph::Dismiss);
    connect(dismissAction_, &QAction::triggered, &window_, [this] {
        const QString id = roleId_;
        QTimer::singleShot(0, &manager_, [mgr = &manager_, id] { mgr->dismissRole(id); });
    });

    visibilityAction_ = contextMenu_.addAction(
        QCoreApplication::translate("DesktopMenu", "隐藏桌宠"));
    assignMenuGlyph(visibilityAction_, MenuGlyph::Visibility);
    connect(visibilityAction_, &QAction::triggered, &window_, [this] { manager_.toggleDesktopVisibility(); });

    contextMenu_.addSeparator();

    // 4. Application Exit
    auto* quitAction = contextMenu_.addAction(
        QCoreApplication::translate("DesktopMenu", "退出 AuraPet"));
    assignMenuGlyph(quitAction, MenuGlyph::Quit);
    quitAction->setMenuRole(QAction::QuitRole);
    quitAction->setShortcut(QKeySequence::Quit);
    quitAction->setShortcutContext(Qt::ApplicationShortcut);
    window_.addAction(quitAction);
    connect(quitAction, &QAction::triggered, &manager_, &DesktopPetManager::requestQuit);

    applyAuraMenuTheme(contextMenu_);
    connect(&contextMenu_, &QMenu::aboutToShow, &window_, [this] { updateMenuState(); });
}

void PetInstance::populateSubmenu(QMenu& sub)
{
    auto* info = sub.addAction(QStringLiteral("活跃度 %1% · 大小 %2%")
                                   .arg(qRound(movement_.activity()))
                                   .arg(window_.scalePercent()));
    info->setEnabled(false);

    auto* modeSub = sub.addMenu(QStringLiteral("陪伴模式"));
    modeSub->setToolTipsVisible(true);
    auto* modeGroup = new QActionGroup(modeSub);
    for (const auto mode : companionModes) {
        auto* action = modeSub->addAction(companionModeName(mode));
        action->setToolTip(companionModeDescription(mode));
        action->setCheckable(true);
        action->setChecked(companionMode_ == mode);
        modeGroup->addAction(action);
        connect(action, &QAction::triggered, &window_, [this, mode] {
            setCompanionMode(mode, true);
            saveState();
        });
    }
    modeSub->addSeparator();
    for (const auto treat : {PetTreat::YarnBall, PetTreat::Catnip}) {
        auto* action = modeSub->addAction(treatIcon(treat), treatName(treat));
        action->setToolTip(treatDescription(treat));
        connect(action, &QAction::triggered, &window_, [this, treat] { useTreat(treat); });
    }

    auto* actionsSub = sub.addMenu(QStringLiteral("动作与姿态"));
    connect(actionsSub->addAction(QStringLiteral("播放开心")), &QAction::triggered, &window_, [this] { playRoleAction(ActionSlot::Happy, true); });
    connect(actionsSub->addAction(QStringLiteral("播放困倦")), &QAction::triggered, &window_, [this] { playRoleAction(ActionSlot::Sleepy, true); });
    connect(actionsSub->addAction(QStringLiteral("回到待机")), &QAction::triggered, &window_, &PetWindow::returnToIdle);
    actionsSub->addSeparator();
    connect(actionsSub->addAction(QStringLiteral("配置角色动作…")), &QAction::triggered, &window_, [this] { openActionsDialog(); });

    auto* dialogueSub = sub.addMenu(QStringLiteral("对话与语音"));
    connect(dialogueSub->addAction(QStringLiteral("角色卡与音色训练…")), &QAction::triggered, &window_, [this] { openRoleCardDialog(); });
    connect(dialogueSub->addAction(QStringLiteral("聊天记录与记忆…")), &QAction::triggered, &window_, [this] { openChatHistory(); });
    dialogueSub->addSeparator();
    connect(dialogueSub->addAction(QStringLiteral("回复语音设置…")), &QAction::triggered, &window_, [this] { configureVoice(); });
    auto* testAct = dialogueSub->addAction(QStringLiteral("试听当前发音"));
    testAct->setEnabled(window_.isVisible() && voice_.available());
    connect(testAct, &QAction::triggered, &window_, [this] { testVoice(); });

    sub.addSeparator();
    auto* roamAct = sub.addAction(QStringLiteral("随机移动"));
    roamAct->setCheckable(true);
    roamAct->setChecked(roaming());
    connect(roamAct, &QAction::toggled, &window_, [this](bool on) { setRoaming(on); });

    auto* followAct = sub.addAction(QStringLiteral("跟随切换桌面"));
    followAct->setCheckable(true);
    followAct->setChecked(followAllSpaces_);
    followAct->setToolTip(QStringLiteral("切换桌面时从较近一侧跃入新桌面并停靠在近端"));
    connect(followAct, &QAction::toggled, &window_, [this](bool on) { setFollowAllSpaces(on); });

    auto* topAct = sub.addAction(QStringLiteral("保持在最上层"));
    topAct->setCheckable(true);
    topAct->setChecked(alwaysOnTop_);
    topAct->setToolTip(QStringLiteral("关闭时处于活跃窗口下第二层，不被旧窗口持续掩盖"));
    connect(topAct, &QAction::toggled, &window_, [this](bool on) { setAlwaysOnTop(on); });

    auto* scaleSub = sub.addMenu(QStringLiteral("缩放大小"));
    auto* zoomIn = scaleSub->addAction(QStringLiteral("放大桌宠 (+10%)"));
    zoomIn->setEnabled(window_.scalePercent() < 200);
    connect(zoomIn, &QAction::triggered, &window_, [this] { resizePet(window_.scalePercent() + 10); });
    auto* zoomOut = scaleSub->addAction(QStringLiteral("缩小桌宠 (-10%)"));
    zoomOut->setEnabled(window_.scalePercent() > 50);
    connect(zoomOut, &QAction::triggered, &window_, [this] { resizePet(window_.scalePercent() - 10); });
    auto* resetZoom = scaleSub->addAction(QStringLiteral("恢复默认大小 (100%)"));
    resetZoom->setEnabled(window_.scalePercent() != 100);
    connect(resetZoom, &QAction::triggered, &window_, [this] { resizePet(100); });

    auto* passAct = sub.addAction(QStringLiteral("鼠标穿透"));
    passAct->setCheckable(true);
    passAct->setChecked(clickThrough());
    connect(passAct, &QAction::toggled, &window_, [this](bool on) { setClickThrough(on); });

    sub.addSeparator();
    auto* dismiss = sub.addAction(QStringLiteral("收起此桌宠"));
    connect(dismiss, &QAction::triggered, &window_, [this] {
        const QString id = roleId_;
        QTimer::singleShot(0, &manager_, [mgr = &manager_, id] { mgr->dismissRole(id); });
    });
}

// ============================================================================
// DesktopPetManager
// ============================================================================

DesktopPetManager::DesktopPetManager(RoleLibrary& library, const QString& libraryError,
                                     SettingsStore& stored, FocusSession& focus,
                                     VoiceTraining& voiceTraining, QString builtInPath)
    : library_(library),
      libraryError_(libraryError),
      stored_(stored),
      focus_(focus),
      voiceTraining_(voiceTraining),
      builtInPath_(std::move(builtInPath))
{
    if (qApp) {
        qApp->installEventFilter(this);
    }
    connect(&voiceTraining_, &VoiceTraining::trainingFinished, this,
        [this](bool ok, const QString& roleId, TrainingBackendId backend, const QString& jobFolder) {
            if (!ok || roleId.isEmpty() || !library_.available()) {
                return;
            }
            if (backend == TrainingBackendId::GptSovitsV2Pro && !jobFolder.isEmpty()) {
                QFile resFile(QDir(jobFolder).filePath(QStringLiteral("gptsovits_result.json")));
                if (resFile.open(QIODevice::ReadOnly)) {
                    const auto doc = QJsonDocument::fromJson(resFile.readAll()).object();
                    const auto refs = doc.value(QStringLiteral("refs")).toObject();
                    const auto weights = doc.value(QStringLiteral("weights")).toObject();
                    for (auto it = refs.constBegin(); it != refs.constEnd(); ++it) {
                        const QString lang = it.key();
                        const auto refObj = it.value().toObject();
                        auto cfg = loadGptSovitsRoleConfig(stored_.native(), roleId, lang);
                        const QString refAudio = refObj.value(QStringLiteral("ref_audio")).toString().trimmed();
                        const QString promptText = refObj.value(QStringLiteral("prompt_text")).toString().trimmed();
                        if (!refAudio.isEmpty()) cfg.refAudioPath = refAudio;
                        if (!promptText.isEmpty()) cfg.promptText = promptText;
                        cfg.promptLang = lang;
                        const auto wObj = weights.value(lang).toObject();
                        const QString gptW = wObj.value(QStringLiteral("gpt")).toString().trimmed();
                        const QString sovitsW = wObj.value(QStringLiteral("sovits")).toString().trimmed();
                        if (!gptW.isEmpty()) cfg.gptWeightsPath = gptW;
                        if (!sovitsW.isEmpty()) cfg.sovitsWeightsPath = sovitsW;
                        saveGptSovitsRoleConfig(stored_.native(), roleId, lang, cfg);
                    }
                    stored_.native().sync();
                }
            }
            QString err;
            auto share = library_.shareFor(roleId, err, true);
            if (err.isEmpty() && ensureRoleReferenceVoices(share)) {
                library_.saveShare(roleId, share, err);
            }
            refreshRole(roleId, false);
        });
    connect(&focus_, &FocusSession::changed, this, [this] {
        for (auto& pet : pets_) {
            pet->syncQuietMode();
        }
    });
    connect(&focus_, &FocusSession::focusStarted, this, [this] {
        if (focus_.doNotDisturb()) {
            return;
        }
        for (auto& pet : pets_) {
            if (pet->window().isVisible()) {
                QString err;
                const auto events = library_.shareFor(pet->roleId(), err, false)
                                        .behavior.value(QStringLiteral("events")).toObject();
                pet->runBinding(events.value(eventKey(CompanionEvent::FocusStarted)).toObject(), true);
            }
        }
    });
    connect(&focus_, &FocusSession::breakStarted, this, [this] {
        if (focus_.doNotDisturb()) {
            return;
        }
        for (auto& pet : pets_) {
            if (pet->window().isVisible()) {
                pet->runEvent(CompanionEvent::BreakStarted);
            }
        }
    });
    connect(&focus_, &FocusSession::breakCompleted, this, [this] {
        if (!focus_.doNotDisturb() && stored_.native().value(reminderKey, false).toBool()) {
            sendCompanionReminder(QStringLiteral("休息结束，可以开始下一轮专注。"));
        }
        if (focus_.doNotDisturb()) {
            return;
        }
        bool announced = false;
        for (auto& pet : pets_) {
            if (pet->window().isVisible()) {
                if (!announced) {
                    pet->announceBanner(QStringLiteral("休息结束 · 可以开始下一轮专注"));
                    announced = true;
                }
                pet->runEvent(CompanionEvent::BreakFinished);
            }
        }
    });
    connect(&focus_, &FocusSession::completed, this, [this] {
        if (!focus_.doNotDisturb() && stored_.native().value(reminderKey, false).toBool()) {
            sendCompanionReminder(
                QStringLiteral("专注结束，建议休息 %1 分钟。").arg(focus_.recommendedBreakMinutes()));
        }
        if (focus_.doNotDisturb()) {
            return;
        }
        bool firstVisible = true;
        for (auto& pet : pets_) {
            if (pet->window().isVisible()) {
                pet->handleFocusCompleted(firstVisible, firstVisible);
                firstVisible = false;
            }
        }
    });

    for (auto* screen : QGuiApplication::screens()) {
        watchScreen(screen);
    }
    connect(qApp, &QGuiApplication::screenAdded, this, &DesktopPetManager::watchScreen);
    connect(qApp, &QGuiApplication::screenRemoved, this, &DesktopPetManager::clampAllToScreen, Qt::QueuedConnection);
    connect(qApp, &QGuiApplication::primaryScreenChanged, this, [this](QScreen*) {
        setPrimaryScreenOnly(stored_.primaryScreenOnly());
    });

    reminderTimer_.setInterval(5000);
    connect(&reminderTimer_, &QTimer::timeout, this, &DesktopPetManager::checkReminders);
    reminderTimer_.start();

    flockTimer_.setInterval(450);
    connect(&flockTimer_, &QTimer::timeout, this, &DesktopPetManager::tickFlockCoordinator);
    flockTimer_.start();

    formationFollowTimer_.setInterval(50);
    formationFollowTimer_.setTimerType(Qt::PreciseTimer);
    connect(&formationFollowTimer_, &QTimer::timeout, this, &DesktopPetManager::tickFormationFollow);

    formationRestoreTimer_.setSingleShot(true);
    connect(&formationRestoreTimer_, &QTimer::timeout, this, [this] {
        pendingSpaceTransitCount_ = 0;
        if (pendingFormationRestoreAfterTransit_) {
            pendingFormationRestoreAfterTransit_ = false;
            restoreFormationAfterScreenSwitch();
        }
    });

    QTimer::singleShot(1500, this, &DesktopPetManager::syncQwenVoicePoolConfig);

#ifdef Q_OS_MACOS
    windowLayers_.spaceSwitched = [this](const QList<PetWindow*>& switchedWindows, int spaceDelta) {
        if (hidden_ || switchedWindows.isEmpty()) {
            return;
        }
        struct ScreenGroup {
            const QScreen* screen = nullptr;
            QList<PetInstance*> pets;
        };
        QList<ScreenGroup> groups;
        int scheduledCount = 0;
        for (PetWindow* w : switchedWindows) {
            PetInstance* owner = nullptr;
            for (const auto& pet : pets_) {
                if (&pet->window() == w) {
                    owner = pet.get();
                    break;
                }
            }
            if (!owner || !owner->followAllSpaces() || !owner->window().isVisible()) {
                continue;
            }
            const QScreen* targetScreen = owner->window().screen()
                ? owner->window().screen()
                : QGuiApplication::primaryScreen();
            bool grouped = false;
            for (auto& g : groups) {
                if (g.screen == targetScreen) {
                    g.pets.append(owner);
                    grouped = true;
                    break;
                }
            }
            if (!grouped) {
                groups.append({targetScreen, {owner}});
            }
            ++scheduledCount;
        }
        if (formationMode_ != FormationMode::None && scheduledCount > 0) {
            formationFollowTimer_.stop();
            formationFollowStates_.clear();
            formationDraggedRoleId_.clear();
            pendingSpaceTransitCount_ = scheduledCount;
            pendingFormationRestoreAfterTransit_ = true;
            formationRestoreTimer_.start(1800);
        }

        for (const auto& group : std::as_const(groups)) {
            const QRect workArea = group.screen
                ? group.screen->availableGeometry()
                : QRect(0, 0, 1440, 900);
            const SpaceTransitMode transitMode = stored_.spaceTransitMode();
            std::vector<SpaceTransitInput> inputs;
            inputs.reserve(static_cast<size_t>(group.pets.size()));
            for (PetInstance* pet : group.pets) {
                const SpaceMotionStyle motionStyle = resolveSpaceMotionStyle(transitMode, *QRandomGenerator::global());
                inputs.push_back({
                    workArea,
                    pet->window().size(),
                    pet->preferredSpaceLandingPos(),
                    spaceDelta,
                    pet->activityPercent(),
                    motionStyle,
                });
            }
            const auto plans = planSpaceTransits(inputs);
            const bool stagger = group.pets.size() > 1 && multiPetFlockEnabled();
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            const QString leaderId = blackboard_.currentLeader(nowMs);
            for (size_t i = 0; i < plans.size(); ++i) {
                PetInstance* pet = group.pets[static_cast<qsizetype>(i)];
                const SpaceTransitPlan plan = plans[i];
                pet->prepareSpaceTransit(plan.landingPos.toPoint());
                const int rank = (!leaderId.isEmpty() && pet->roleId() == leaderId) ? 0 : static_cast<int>(i) + 1;
                const int delayMs = stagger ? qMin(360, rank * 90) : 0;
                const QPointer<PetInstance> guardedPet(pet);
                auto launch = [this, guardedPet, plan] {
                    if (!guardedPet || !guardedPet->window().isVisible()) {
                        onPetSpaceTransitFinished({});
                        return;
                    }
                    windowLayers_.movePetToActiveSpace(guardedPet->window(), plan.startPos.toPoint(),
                                                       windowLayers_.isCurrentSpaceFullScreen());
                    guardedPet->startSpaceTransit(plan);
                };
                if (delayMs > 0) {
                    QTimer::singleShot(delayMs, this, launch);
                } else {
                    launch();
                }
            }
        }
    };
#endif
}

DesktopPetManager::~DesktopPetManager()
{
    if (qApp) {
        qApp->removeEventFilter(this);
    }
    prepareForQuit();
}

bool DesktopPetManager::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::KeyPress && !pets_.empty()) {
        QWidget* focused = QApplication::focusWidget();
        if (focused && (qobject_cast<QLineEdit*>(focused) || qobject_cast<QPlainTextEdit*>(focused)
                        || qobject_cast<QTextEdit*>(focused) || qobject_cast<QKeySequenceEdit*>(focused)
                        || qobject_cast<QAbstractSpinBox*>(focused))) {
            return QObject::eventFilter(watched, event);
        }
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        if (const auto action = matchPetKeyEvent(stored_.native(), *keyEvent)) {
            PetInstance* target = nullptr;
            const QPoint cursor = QCursor::pos();
            for (const auto& pet : pets_) {
                if (pet->window().isVisible() && pet->window().frameGeometry().contains(cursor)) {
                    target = pet.get();
                    break;
                }
            }
            if (!target && focused) {
                QWidget* top = focused->window();
                for (const auto& pet : pets_) {
                    if (&pet->window() == top) {
                        target = pet.get();
                        break;
                    }
                }
            }
            if (!target && !lastInteractedRoleId_.isEmpty()) {
                target = findPet(lastInteractedRoleId_);
            }
            if (!target) {
                for (const auto& pet : pets_) {
                    if (pet->window().isVisible()) {
                        target = pet.get();
                        break;
                    }
                }
            }
            if (target && target->handleAction(*action)) {
                keyEvent->accept();
                return true;
            }
        }
    }
    return QObject::eventFilter(watched, event);
}

void DesktopPetManager::watchScreen(QScreen* screen)
{
    if (screen) {
        connect(screen, &QScreen::availableGeometryChanged, this,
                &DesktopPetManager::clampAllToScreen, Qt::QueuedConnection);
    }
}

void DesktopPetManager::recordInteraction()
{
    focus_.recordInteraction();
}

int DesktopPetManager::petIndex(const QString& roleId) const
{
    for (size_t i = 0; i < pets_.size(); ++i) {
        if (pets_[i]->roleId() == roleId) {
            return static_cast<int>(i);
        }
    }
    return 0;
}

PetInstance* DesktopPetManager::findPet(const QString& roleId) const
{
    for (const auto& pet : pets_) {
        if (pet->roleId() == roleId) {
            return pet.get();
        }
    }
    return nullptr;
}

bool DesktopPetManager::spawnPet(const QString& roleId, QString& error)
{
    if (findPet(roleId)) {
        return true;
    }
    QList<QRect> occupied;
    occupied.reserve(static_cast<qsizetype>(pets_.size()));
    for (const auto& existing : pets_) {
        occupied.append(existing->window().frameGeometry());
    }
    auto instance = std::make_unique<PetInstance>(*this, roleId);
    if (!instance->initialize(occupied, error)) {
        return false;
    }
    pets_.push_back(std::move(instance));
    return true;
}

bool DesktopPetManager::startInitialPets(const QString& commandLineAsset, const QString& legacyPath,
                                         const QString& soleWorkingGif, QString& error)
{
    if (!commandLineAsset.isEmpty()) {
        auto asset = loadPetAsset(commandLineAsset, error);
        if (!asset) {
            return false;
        }
        if (!library_.available()) {
            error = QStringLiteral("角色库尚未打开。");
            return false;
        }
        const QString addedId = library_.add(QFileInfo(commandLineAsset).completeBaseName(), asset->source, error);
        if (addedId.isEmpty() || !spawnPet(addedId, error)) {
            return false;
        }
        stored_.setActiveRoles(activeRoleIds());
        return true;
    }

    if (library_.available()) {
        const QString legacyRole = (!GIFPET_START_WITH_KAIMAO && QFileInfo::exists(legacyPath))
            ? RoleLibrary::legacyId()
            : QString{};
        QStringList savedRoles = stored_.activeRoles(legacyRole);
        if (!stored_.multiPetEnabled() && savedRoles.size() > 1) {
            savedRoles = {savedRoles.constFirst()};
        }
        for (const QString& id : std::as_const(savedRoles)) {
            if (id == RoleLibrary::builtInId()) {
                continue;
            }
            QString restoreErr;
            if (!spawnPet(id, restoreErr)) {
                qWarning().noquote() << QStringLiteral("无法恢复角色 %1：").arg(id) << restoreErr;
            }
        }
        if (pets_.empty() && !stored_.native().contains(QStringLiteral("pet/activeRoleIds"))) {
            QString entriesErr;
            const auto availableRoles = library_.entries(entriesErr);
            if (!availableRoles.isEmpty()) {
                QString spawnErr;
                spawnPet(availableRoles.constFirst().id, spawnErr);
            }
        }
        if (pets_.empty() && !soleWorkingGif.isEmpty()) {
            QString gifErr;
            if (auto asset = loadPetAsset(soleWorkingGif, gifErr)) {
                const QString id = library_.add(QFileInfo(soleWorkingGif).completeBaseName(), asset->source, gifErr);
                if (!id.isEmpty()) {
                    spawnPet(id, gifErr);
                }
            }
        }
    }

    stored_.setActiveRoles(activeRoleIds());
    return true;
}

QStringList DesktopPetManager::activeRoleIds() const
{
    QStringList ids;
    ids.reserve(static_cast<qsizetype>(pets_.size()));
    for (const auto& pet : pets_) {
        ids.append(pet->roleId());
    }
    return ids;
}

void DesktopPetManager::setDesktopHidden(bool hidden)
{
    hidden_ = hidden;
    for (auto& pet : pets_) {
        if (hidden_) {
#ifdef Q_OS_MACOS
            pet->cancelSpaceTransit(true);
#endif
            pet->window().hide();
        } else {
            pet->window().placeAt(pet->window().pos());
            pet->window().show();
        }
    }
}

void DesktopPetManager::toggleDesktopVisibility()
{
    setDesktopHidden(!hidden_);
}

void DesktopPetManager::showAndRaiseAll()
{
    hidden_ = false;
    for (auto& pet : pets_) {
        pet->window().placeAt(pet->window().pos());
        pet->window().show();
        pet->window().raise();
    }
}

bool DesktopPetManager::anyClickThrough() const
{
    for (const auto& pet : pets_) {
        if (pet->clickThrough()) {
            return true;
        }
    }
    return false;
}

void DesktopPetManager::setAllClickThrough(bool enabled)
{
    for (auto& pet : pets_) {
        pet->setClickThrough(enabled);
    }
}

bool DesktopPetManager::allRoaming() const
{
    if (pets_.empty()) {
        return true;
    }
    for (const auto& pet : pets_) {
        if (!pet->roaming()) {
            return false;
        }
    }
    return true;
}

void DesktopPetManager::setAllRoaming(bool enabled)
{
    for (auto& pet : pets_) {
        pet->setRoaming(enabled);
    }
}

bool DesktopPetManager::allLockedInPlace() const
{
    if (pets_.empty()) {
        return false;
    }
    for (const auto& pet : pets_) {
        if (!pet->lockedInPlace()) {
            return false;
        }
    }
    return true;
}

void DesktopPetManager::setAllLockedInPlace(bool locked)
{
    for (auto& pet : pets_) {
        pet->setLockedInPlace(locked, false);
    }
}

void DesktopPetManager::setAllScalePercent(int scalePercent)
{
    for (auto& pet : pets_) {
        pet->resizePet(scalePercent);
    }
    if (formationMode_ != FormationMode::None) {
        updateFormationPositions(true);
    }
}

bool DesktopPetManager::primaryScreenOnly() const
{
    return stored_.primaryScreenOnly();
}

bool DesktopPetManager::normalizeVisualSize() const
{
    return stored_.normalizeVisualSize();
}

int DesktopPetManager::targetVisualSizePx() const
{
    return stored_.targetVisualSizePx();
}

void DesktopPetManager::setVisualSizeNormalization(bool enabled, int targetVisualPx)
{
    stored_.setNormalizeVisualSize(enabled);
    stored_.setTargetVisualSizePx(targetVisualPx);
    const int appliedPx = stored_.targetVisualSizePx();
    for (auto& pet : pets_) {
        pet->window().setVisualSizeNormalization(enabled, appliedPx);
        pet->saveState(true);
    }
    if (formationMode_ != FormationMode::None) {
        updateFormationPositions(true);
    }
}

bool DesktopPetManager::allFollowSpaces() const
{
    if (pets_.empty()) {
        return stored_.followAllSpaces({});
    }
    for (const auto& pet : pets_) {
        if (!pet->followAllSpaces()) {
            return false;
        }
    }
    return true;
}

void DesktopPetManager::setAllFollowSpaces(bool enabled)
{
    stored_.native().setValue(QStringLiteral("pet/followAllSpaces"), enabled);
    for (auto& pet : pets_) {
        pet->setFollowAllSpaces(enabled);
    }
}

SpaceTransitMode DesktopPetManager::spaceTransitMode() const
{
    return stored_.spaceTransitMode();
}

void DesktopPetManager::setSpaceTransitMode(SpaceTransitMode mode)
{
    stored_.setSpaceTransitMode(mode);
}

bool DesktopPetManager::allAlwaysOnTop() const
{
    if (pets_.empty()) {
        return stored_.alwaysOnTop({});
    }
    for (const auto& pet : pets_) {
        if (!pet->alwaysOnTop()) {
            return false;
        }
    }
    return true;
}

void DesktopPetManager::setAllAlwaysOnTop(bool enabled)
{
    stored_.native().setValue(QStringLiteral("pet/alwaysOnTop"), enabled);
    for (auto& pet : pets_) {
        pet->setAlwaysOnTop(enabled);
    }
}

bool DesktopPetManager::showActivityMeter() const
{
    return stored_.showActivityMeter();
}

void DesktopPetManager::setShowActivityMeter(bool enabled)
{
    stored_.setShowActivityMeter(enabled);
    for (auto& pet : pets_) {
        pet->setActivityMeterEnabled(enabled);
    }
}

bool DesktopPetManager::chatRoleWaitCue() const
{
    return stored_.chatRoleWaitCue();
}

void DesktopPetManager::setChatRoleWaitCue(bool enabled)
{
    stored_.setChatRoleWaitCue(enabled);
    for (auto& pet : pets_) {
        pet->syncChatFeedbackPreferences();
    }
}

bool DesktopPetManager::chatSendSound() const
{
    return stored_.chatSendSound();
}

void DesktopPetManager::setChatSendSound(bool enabled)
{
    stored_.setChatSendSound(enabled);
    for (auto& pet : pets_) {
        pet->syncChatFeedbackPreferences();
    }
}

bool DesktopPetManager::multiPetFlockEnabled() const
{
    return stored_.multiPetFlockEnabled();
}

void DesktopPetManager::setMultiPetFlockEnabled(bool enabled)
{
    stored_.setMultiPetFlockEnabled(enabled);
}

bool DesktopPetManager::multiPetAiBanterEnabled() const
{
    return stored_.multiPetAiBanterEnabled();
}

void DesktopPetManager::setMultiPetAiBanterEnabled(bool enabled)
{
    stored_.setMultiPetAiBanterEnabled(enabled);
}

bool DesktopPetManager::qwenIdleUnloadEnabled() const
{
    return stored_.qwenIdleUnloadEnabled();
}

void DesktopPetManager::setQwenIdleUnloadEnabled(bool enabled)
{
    stored_.setQwenIdleUnloadEnabled(enabled);
    syncQwenVoicePoolConfig();
}

int DesktopPetManager::qwenMaxWorkers() const
{
    return stored_.qwenMaxWorkers();
}

void DesktopPetManager::setQwenMaxWorkers(int count)
{
    stored_.setQwenMaxWorkers(count);
    syncQwenVoicePoolConfig();
}

void DesktopPetManager::syncQwenVoicePoolConfig()
{
    QUrl endpoint(stored_.native().value(QStringLiteral("speech/endpoint")).toString().trimmed());
    if (!endpoint.isValid() || endpoint.host().isEmpty()) {
        endpoint.setScheme(QStringLiteral("http"));
        endpoint.setHost(QStringLiteral("127.0.0.1"));
        endpoint.setPort(17860);
    }
    const QString host = endpoint.host().toLower();
    if (host != QStringLiteral("127.0.0.1") && host != QStringLiteral("localhost")) {
        return;
    }
    endpoint.setPath(QStringLiteral("/v1/config"));
    endpoint.setQuery({});

    auto* manager = new QNetworkAccessManager(this);
    manager->setProxy(QNetworkProxy::NoProxy);
    QNetworkRequest request(endpoint);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setTransferTimeout(2000);

    QJsonObject payload;
    payload.insert(QStringLiteral("max_workers"), qwenMaxWorkers());
    payload.insert(QStringLiteral("idle_unload_sec"), qwenIdleUnloadEnabled() ? 600.0 : 0.0);

    QNetworkReply* reply = manager->post(request, QJsonDocument(payload).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, manager, [manager, reply] {
        reply->deleteLater();
        manager->deleteLater();
    });
}

void DesktopPetManager::onUserChatStarted(const QString& activeRoleId)
{
    if (pets_.size() < 2) {
        return;
    }
    const int cap = qwenMaxWorkers();
    for (auto& pet : pets_) {
        if (pet->roleId() == activeRoleId) {
            continue;
        }
        // In single-model mode, preempt background/proactive speech on other pets so user chat speaks promptly.
        // In multi-model mode (2-3 workers), other pets can finish active user chats concurrently,
        // while we still yield idle proactive chatter if the pool is already saturated.
        if (cap <= 1 || pet->isVoiceBusy()) {
            pet->dismissBackgroundSpeech();
        }
    }
}

BehaviorTuning DesktopPetManager::behaviorTuning() const
{
    return stored_.behaviorTuning();
}

void DesktopPetManager::setBehaviorTuning(const BehaviorTuning& tuning)
{
    stored_.setBehaviorTuning(tuning);
    const BehaviorTuning applied = stored_.behaviorTuning();
    for (auto& pet : pets_) {
        pet->applyBehaviorTuning(applied);
    }
}

void DesktopPetManager::openBehaviorTuningDialog(QWidget* parent)
{
    openPreferencesDialog(parent, 2);
}

void DesktopPetManager::setHotkeyPreferencesBridge(const HotkeyPreferencesBridge& bridge)
{
    hotkeyBridge_ = std::make_unique<HotkeyPreferencesBridge>(bridge);
}

void DesktopPetManager::openPreferencesDialog(QWidget* parent, int initialPage)
{
    Q_UNUSED(parent);
    if (preferencesDialog_) {
        preferencesDialog_->selectPage(initialPage);
        preferencesDialog_->show();
        preferencesDialog_->raise();
        preferencesDialog_->activateWindow();
        return;
    }
    const HotkeyPreferencesBridge bridge = hotkeyBridge_ ? *hotkeyBridge_ : HotkeyPreferencesBridge{};
    auto* dialog = new PreferencesDialog(*this, bridge, nullptr);
    dialog->setWindowModality(Qt::NonModal);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    preferencesDialog_ = dialog;
    dialog->selectPage(initialPage);
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void DesktopPetManager::openReleasesPage() const
{
    QUrl url;
    url.setScheme(QStringLiteral("https"));
    url.setHost(QStringLiteral("github.com"));
    url.setPath(QStringLiteral("/StewardAndrecher/AuraPet/releases/latest"));
    QDesktopServices::openUrl(url);
}

void DesktopPetManager::requestQuit()
{
    if (quitting_) {
        return;
    }
    quitting_ = true;
    reminderTimer_.stop();
    flockTimer_.stop();
    formationFollowTimer_.stop();
    formationRestoreTimer_.stop();
    if (preferencesDialog_) {
        preferencesDialog_->hide();
        delete preferencesDialog_.data();
        preferencesDialog_.clear();
    }
    const auto windows = QApplication::topLevelWidgets();
    for (QWidget* w : windows) {
        if (!w) {
            continue;
        }
        if (auto* dlg = qobject_cast<QDialog*>(w)) {
            dlg->reject();
            dlg->hide();
        } else if (auto* menu = qobject_cast<QMenu*>(w)) {
            menu->hide();
        }
    }
    while (auto* modal = QApplication::activeModalWidget()) {
        modal->close();
        if (QApplication::activeModalWidget() == modal) {
            break;
        }
    }
    QTimer::singleShot(0, qApp, [this] {
        prepareForQuit();
        QCoreApplication::exit(0);
    });
}

void DesktopPetManager::prepareForQuit()
{
    if (tornDown_) {
        return;
    }
    tornDown_ = true;
    quitting_ = true;
    reminderTimer_.stop();
    flockTimer_.stop();
    formationFollowTimer_.stop();
    saveAllStates();
    if (preferencesDialog_) {
        preferencesDialog_->hide();
        delete preferencesDialog_.data();
        preferencesDialog_.clear();
    }
    const auto windows = QApplication::topLevelWidgets();
    for (QWidget* w : windows) {
        if (auto* dlg = qobject_cast<QDialog*>(w)) {
            dlg->reject();
            dlg->hide();
        }
    }
    for (auto& pet : pets_) {
        if (pet) {
            pet->window().hide();
        }
    }
    pets_.clear();
    QThreadPool::globalInstance()->waitForDone(1500);
}

void DesktopPetManager::publishSocialAd(AdKind kind, const QString& sourceRoleId, const QPointF& center,
                                        double radius, int maxSlots, qint64 ttlMs, const QString& payload)
{
    if (pets_.size() < 2 || !multiPetFlockEnabled() || focus_.quiet()) {
        return;
    }
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    BehaviorAd ad;
    ad.id = QStringLiteral("%1:%2:%3").arg(static_cast<int>(kind)).arg(sourceRoleId).arg(nowMs / 1000);
    ad.kind = kind;
    ad.sourceRoleId = sourceRoleId;
    ad.position = center;
    ad.radius = radius;
    ad.maxSlots = maxSlots;
    ad.expiresAtMs = nowMs + ttlMs;
    ad.payload = payload;
    blackboard_.publishAd(ad);
}

FocusMotionPolicy DesktopPetManager::focusMotionPolicy() const
{
    return stored_.focusMotionPolicy();
}

void DesktopPetManager::setFocusMotionPolicy(FocusMotionPolicy policy)
{
    stored_.setFocusMotionPolicy(policy);
    for (auto& pet : pets_) {
        pet->syncQuietMode();
    }
}

ForegroundContext DesktopPetManager::currentForegroundContext() const
{
    ForegroundContext fg = queryForegroundContext();
#ifdef Q_OS_MACOS
    if (!fg.selfAppActive && windowLayers_.isCurrentSpaceFullScreen()) {
        fg.externalFullScreen = true;
    }
#endif
    return fg;
}

void DesktopPetManager::setPrimaryScreenOnly(bool primaryOnly)
{
    stored_.setPrimaryScreenOnly(primaryOnly);
    for (auto& pet : pets_) {
        pet->applyPrimaryOnly(primaryOnly);
    }
}

void DesktopPetManager::moveAllToDisplay(const QScreen* screen)
{
    if (!screen) {
        return;
    }
    for (auto& pet : pets_) {
        pet->moveToDisplay(screen);
    }
    if (formationMode_ != FormationMode::None) {
        restoreFormationAfterScreenSwitch();
    }
}

void DesktopPetManager::clampAllToScreen()
{
    for (auto& pet : pets_) {
        pet->clampToScreen();
    }
}

void DesktopPetManager::saveAllStates()
{
    for (auto& pet : pets_) {
        pet->saveState();
    }
    stored_.setActiveRoles(activeRoleIds());
    stored_.native().sync();
}

void DesktopPetManager::applyActiveRoles(const QStringList& requestedIds, bool multiPetEnabled)
{
    stored_.setMultiPetEnabled(multiPetEnabled);
    QStringList desired;
    for (const QString& id : requestedIds) {
        if (!id.isEmpty() && id != RoleLibrary::builtInId() && !desired.contains(id)) {
            desired.append(id);
            if (!multiPetEnabled) {
                break;
            }
        }
    }

    for (qsizetype i = static_cast<qsizetype>(pets_.size()) - 1; i >= 0; --i) {
        const auto idx = static_cast<size_t>(i);
        if (!desired.contains(pets_[idx]->roleId())) {
            pets_[idx]->saveState();
            pets_[idx]->window().hide();
            auto removed = std::move(pets_[idx]);
            pets_.erase(pets_.begin() + i);
            removed.release()->deleteLater();
        }
    }

    std::vector<std::unique_ptr<PetInstance>> ordered;
    ordered.reserve(static_cast<size_t>(desired.size()));
    for (const QString& id : std::as_const(desired)) {
        std::unique_ptr<PetInstance> found;
        for (auto it = pets_.begin(); it != pets_.end(); ++it) {
            if ((*it)->roleId() == id) {
                found = std::move(*it);
                pets_.erase(it);
                break;
            }
        }
        if (found) {
            if (!hidden_) {
                found->window().show();
            }
            ordered.push_back(std::move(found));
        } else {
            QList<QRect> occupied;
            for (const auto& p : ordered) {
                occupied.append(p->window().frameGeometry());
            }
            for (const auto& p : pets_) {
                occupied.append(p->window().frameGeometry());
            }
            auto created = std::make_unique<PetInstance>(*this, id);
            QString err;
            if (created->initialize(occupied, err)) {
                ordered.push_back(std::move(created));
            } else {
                QMessageBox::warning(nullptr, QStringLiteral("无法展示桌宠"), err);
            }
        }
    }
    pets_ = std::move(ordered);
    hidden_ = false;
    stored_.setActiveRoles(activeRoleIds());
}

void DesktopPetManager::dismissRole(const QString& roleId)
{
    if (pets_.empty()) {
        return;
    }
    auto current = activeRoleIds();
    if (current.removeAll(roleId) > 0) {
        applyActiveRoles(current, stored_.multiPetEnabled());
    }
}

void DesktopPetManager::refreshRole(const QString& roleId, bool reloadIdleAsset)
{
    if (auto* pet = findPet(roleId)) {
        pet->refreshFromLibrary(reloadIdleAsset);
    }
}

void DesktopPetManager::refreshAllMetadata()
{
    for (auto& pet : pets_) {
        pet->refreshFromLibrary(false);
    }
}

void DesktopPetManager::handleRoleRemoved(const QString& roleId)
{
    stored_.removeRole(roleId);
}

void DesktopPetManager::openRoleLibrary(const QString& preferredRole)
{
    if (libraryDialogOpen_) {
        return;
    }
    if (!library_.available()) {
        QMessageBox::warning(nullptr, QStringLiteral("无法打开角色库"), libraryError_);
        return;
    }
    QScopedValueRollback<bool> guard(libraryDialogOpen_, true);
    RoleLibraryContext ctx;
    ctx.builtInAsset = builtInPath_;
    ctx.preferredRole = !preferredRole.isEmpty() ? preferredRole : activeRoleIds().value(0);
    ctx.activeRoles = activeRoleIds();
    ctx.multiPetEnabled = stored_.multiPetEnabled() || pets_.size() > 1;
    ctx.voiceTraining = &voiceTraining_;
    ctx.selectionChanged = [this](const QStringList& roles, bool multi) {
        applyActiveRoles(roles, multi);
    };
    ctx.roleUpdated = [this](const QString& id) {
        refreshRole(id, true);
    };
    ctx.roleRemoved = [this](const QString& id) {
        handleRoleRemoved(id);
    };

    const auto choice = manageRoles(library_, ctx, nullptr);
    for (const QString& id : choice.removed) {
        stored_.removeRole(id);
    }
    applyActiveRoles(choice.activeRoles, choice.multiPetEnabled);
    for (const QString& id : choice.changed) {
        refreshRole(id, true);
    }
}

void DesktopPetManager::promptFirstPetImport()
{
    if (!pets_.empty()) {
        return;
    }
    QMessageBox box;
    box.setWindowTitle(QStringLiteral("欢迎使用 AuraPet"));
    box.setIcon(QMessageBox::Information);
    box.setText(QStringLiteral("导入你的第一位桌面伙伴"));
    box.setInformativeText(QStringLiteral(
        "AuraPet 采用精简无内置角色设计，完全由你自由导入喜欢的形象。\n"
        "支持透明 GIF、PNG、WebP、AVIF 图片或 .gifpet 角色分享包，之后也可随时通过顶部菜单栏或系统托盘导入。"));
    auto* importBtn = box.addButton(QStringLiteral("导入素材 / 角色包…"), QMessageBox::AcceptRole);
    auto* libraryBtn = box.addButton(QStringLiteral("打开角色库…"), QMessageBox::ActionRole);
    box.addButton(QStringLiteral("稍后再说"), QMessageBox::RejectRole);
    box.setDefaultButton(importBtn);
    box.exec();
    if (box.clickedButton() == importBtn) {
        pickAndImportAsset(true);
    } else if (box.clickedButton() == libraryBtn) {
        openRoleLibrary();
    }
}

void DesktopPetManager::pickAndImportAsset(bool preview)
{
    QWidget* parent = pets_.empty() ? nullptr : &pets_.front()->window();
    const auto path = QFileDialog::getOpenFileName(
        parent, QStringLiteral("导入桌宠素材或角色包"), {},
        QStringLiteral("桌宠素材与角色包 (*.png *.jpg *.jpeg *.gif *.agif *.webp *.avif *.gifpet);;所有文件 (*)"));
    if (!path.isEmpty()) {
        enqueueImport(path, preview);
    }
}

void DesktopPetManager::enqueueImport(const QString& path, bool preview)
{
    if (path.isEmpty()) {
        return;
    }
    const auto absolute = QFileInfo(path).absoluteFilePath();
    if (absolute == workingImport_) {
        return;
    }
    for (const auto& entry : std::as_const(pendingImports_)) {
        if (entry.first == absolute) {
            return;
        }
    }
    pendingImports_.enqueue(qMakePair(absolute, preview));
    if (!drainingImports_) {
        QTimer::singleShot(0, this, &DesktopPetManager::drainImports);
    }
}

void DesktopPetManager::drainImports()
{
    if (drainingImports_ || pendingImports_.isEmpty()) {
        return;
    }
    if (QApplication::activeModalWidget() || QApplication::activePopupWidget()) {
        QTimer::singleShot(150, this, &DesktopPetManager::drainImports);
        return;
    }
    QScopedValueRollback<bool> running(drainingImports_, true);
    while (!pendingImports_.isEmpty()) {
        const auto [path, preview] = pendingImports_.dequeue();
        QScopedValueRollback<QString> current(workingImport_, path);
        importPath(path, preview);
    }
}

void DesktopPetManager::importPath(const QString& path, bool preview)
{
    QWidget* anchor = pets_.empty() ? nullptr : &pets_.front()->window();
    QWidget fallbackParent;
    QWidget& dialogParent = anchor ? *anchor : fallbackParent;

    if (QFileInfo(path).suffix().compare(rolePackageSuffix, Qt::CaseInsensitive) == 0) {
        const auto id = importRolePackage(dialogParent, library_, path);
        if (id.isEmpty()) {
            return;
        }
        if (findPet(id)) {
            refreshRole(id, true);
        } else if (stored_.multiPetEnabled()) {
            auto roles = activeRoleIds();
            roles.append(id);
            applyActiveRoles(roles, true);
        } else {
            applyActiveRoles({id}, false);
        }
        return;
    }

    using Loading = QPair<std::optional<PreparedPetAsset>, QString>;
    auto loaded = waitForBackground<Loading>(dialogParent, QStringLiteral("正在读取图片或动图…"),
        [path](QPromise<Loading>&) {
            Loading result;
            result.first = loadPetPixels(path, result.second);
            return result;
        });
    if (!loaded) {
        return;
    }
    if (!loaded->first) {
        QMessageBox::warning(&dialogParent, QStringLiteral("导入失败"), loaded->second);
        return;
    }
    std::optional<PetAsset> asset(makePlayableAsset(std::move(*loaded->first)));
    QString error;
#ifdef Q_OS_MACOS
    if (preview) {
        asset = previewPetImport(std::move(*asset), &dialogParent, error);
    }
#else
    Q_UNUSED(preview);
#endif
    if (!asset) {
        if (!error.isEmpty()) {
            QMessageBox::warning(&dialogParent, QStringLiteral("导入失败"), error);
        }
        return;
    }
    if (!library_.available()) {
        QMessageBox::warning(&dialogParent, QStringLiteral("导入失败"), QStringLiteral("角色库尚未打开。"));
        return;
    }
    const QString newId = library_.add(QFileInfo(path).completeBaseName(), asset->source, error);
    if (newId.isEmpty()) {
        QMessageBox::warning(&dialogParent, QStringLiteral("导入失败"), error);
        return;
    }
    if (stored_.multiPetEnabled()) {
        auto roles = activeRoleIds();
        roles.append(newId);
        applyActiveRoles(roles, true);
    } else {
        applyActiveRoles({newId}, false);
    }
}

void DesktopPetManager::backupLibrary(QWidget* parent)
{
    const auto name = QStringLiteral("AuraPet-%1.sqlite3")
                          .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
    const auto path = QFileDialog::getSaveFileName(
        parent, QStringLiteral("保存角色库备份"), QDir::home().filePath(name),
        QStringLiteral("AuraPet 角色库 (*.sqlite3)"), nullptr, QFileDialog::DontConfirmOverwrite);
    if (path.isEmpty()) {
        return;
    }
    const QString dbPath = library_.databasePath();
    QWidget fallbackParent;
    QWidget& anchor = parent ? *parent : (pets_.empty() ? fallbackParent : pets_.front()->window());
    using BackupResult = QPair<bool, QString>;
    const auto done = waitForBackground<BackupResult>(anchor, QStringLiteral("正在后台生成角色库备份…"),
        [dbPath, path](QPromise<BackupResult>&) {
            BackupResult res;
            res.first = RoleLibrary::backupDatabaseFile(dbPath, path, res.second);
            return res;
        });
    if (!done) {
        return;
    }
    if (!done->first) {
        QMessageBox::warning(parent, QStringLiteral("备份失败"), done->second);
    } else {
        QMessageBox::information(parent, QStringLiteral("备份已保存"), QDir::toNativeSeparators(path));
    }
}

void DesktopPetManager::checkReminders()
{
    if (pets_.empty()) {
        return;
    }
    const QDateTime now = QDateTime::currentDateTime();
    const ForegroundContext fg = currentForegroundContext();
    bool voiceBusy = false;
    for (const auto& pet : pets_) {
        pet->syncCompanionRhythm(fg, now);
        pet->saveState(false);
        voiceBusy = voiceBusy || pet->isVoiceBusy();
    }
    const int count = static_cast<int>(pets_.size());
    for (int offset = 0; offset < count; ++offset) {
        const int idx = (reminderCursor_ + offset) % count;
        if (pets_[static_cast<size_t>(idx)]->pollReminder(now, voiceBusy)) {
            reminderCursor_ = (idx + 1) % count;
            return;
        }
    }
    reminderCursor_ = (reminderCursor_ + 1) % count;
}

double DesktopPetManager::sampleFormationSpeedScale(const PetInstance& pet) const
{
    double base = 1.85;
    switch (pet.personality()) {
    case PetPersonalityPreset::Lively:  base = 2.25; break;
    case PetPersonalityPreset::Curious: base = 2.05; break;
    case PetPersonalityPreset::Calm:    base = 1.48; break;
    case PetPersonalityPreset::Casual:  base = 1.78; break;
    }
    const double jitter = (QRandomGenerator::global()->generateDouble() - 0.5) * 0.80;
    return qBound(1.20, base + jitter, 2.60);
}

namespace {
QHash<PetInstance*, QPointF> applySoftBallEdgeReflow(
    const QHash<PetInstance*, QPointF>& idealAnchors,
    const QRect& area,
    PetInstance* fixedPet = nullptr)
{
    QHash<PetInstance*, QPointF> result = idealAnchors;
    const double pad = 8.0;
    const double clearGap = 10.0;
    const QRectF innerBounds(area.left() + pad, area.top() + pad,
                             qMax(1.0, double(area.width()) - pad * 2.0),
                             qMax(1.0, double(area.height()) - pad * 2.0));

    auto visualRectForAnchor = [](PetInstance* p, const QPointF& anchor) -> QRectF {
        const QPointF topLeft = anchor - p->window().visualAnchorOffset();
        return p->window().visualRectInWindow().translated(topLeft);
    };
    auto anchorForVisualTopLeft = [](PetInstance* p, const QPointF& visTopLeft) -> QPointF {
        const QPointF winTopLeft = visTopLeft - p->window().visualRectInWindow().topLeft();
        return winTopLeft + p->window().visualAnchorOffset();
    };
    auto collidesAny = [clearGap](const QRectF& candidate, const QList<QRectF>& placed) -> bool {
        const QRectF inflated = candidate.adjusted(-clearGap * 0.5, -clearGap * 0.5, clearGap * 0.5, clearGap * 0.5);
        for (const QRectF& r : placed) {
            if (inflated.intersects(r)) {
                return true;
            }
        }
        return false;
    };

    QList<QRectF> placed;
    struct OverflowItem {
        PetInstance* pet = nullptr;
        QPointF idealAnchor;
        double overflowDist = 0.0;
    };
    QList<OverflowItem> overflowing;

    for (auto it = idealAnchors.constBegin(); it != idealAnchors.constEnd(); ++it) {
        PetInstance* p = it.key();
        const QRectF vr = visualRectForAnchor(p, it.value());
        const double ovL = qMax(0.0, innerBounds.left() - vr.left());
        const double ovR = qMax(0.0, vr.right() - innerBounds.right());
        const double ovT = qMax(0.0, innerBounds.top() - vr.top());
        const double ovB = qMax(0.0, vr.bottom() - innerBounds.bottom());
        const double ov = ovL + ovR + ovT + ovB;
        if (p == fixedPet || ov <= 1.5) {
            placed.append(vr);
        } else {
            overflowing.append({p, it.value(), ov});
        }
    }
    if (overflowing.isEmpty()) {
        return result;
    }

    std::sort(overflowing.begin(), overflowing.end(), [](const OverflowItem& a, const OverflowItem& b) {
        return a.overflowDist < b.overflowDist;
    });

    for (const auto& item : overflowing) {
        PetInstance* p = item.pet;
        const QRectF vr = visualRectForAnchor(p, item.idealAnchor);
        const double minX = innerBounds.left();
        const double maxX = qMax(minX, innerBounds.right() - vr.width());
        const double minY = innerBounds.top();
        const double maxY = qMax(minY, innerBounds.bottom() - vr.height());
        const double spanX = maxX - minX;
        const double spanY = maxY - minY;
        const double perim = 2.0 * (spanX + spanY);

        const QPointF clampedTL(qBound(minX, vr.left(), maxX), qBound(minY, vr.top(), maxY));
        const QRectF baseVr(clampedTL, vr.size());
        if (!collidesAny(baseVr, placed)) {
            result[p] = anchorForVisualTopLeft(p, clampedTL);
            placed.append(baseVr);
            continue;
        }

        if (perim < 4.0) {
            placed.append(vr);
            continue;
        }

        // Parameterize the screen boundary perimeter clockwise: Top -> Right -> Bottom -> Left.
        auto pointAtPerimeter = [&](double s) -> QPointF {
            s = std::fmod(s, perim);
            if (s < 0.0) s += perim;
            if (s < spanX) return QPointF(minX + s, minY);
            s -= spanX;
            if (s < spanY) return QPointF(maxX, minY + s);
            s -= spanY;
            if (s < spanX) return QPointF(maxX - s, maxY);
            s -= spanX;
            return QPointF(minX, maxY - s);
        };

        // Project clampedTL onto the closest perimeter parameter s0.
        double s0 = 0.0;
        const double dTop = qAbs(clampedTL.y() - minY);
        const double dRight = qAbs(clampedTL.x() - maxX);
        const double dBottom = qAbs(clampedTL.y() - maxY);
        const double dLeft = qAbs(clampedTL.x() - minX);
        const double minD = qMin(qMin(dTop, dRight), qMin(dBottom, dLeft));
        if (minD == dTop) {
            s0 = clampedTL.x() - minX;
        } else if (minD == dRight) {
            s0 = spanX + (clampedTL.y() - minY);
        } else if (minD == dBottom) {
            s0 = spanX + spanY + (maxX - clampedTL.x());
        } else {
            s0 = 2.0 * spanX + spanY + (maxY - clampedTL.y());
        }

        bool found = false;
        const double step = 18.0;
        const int maxSteps = int(std::ceil(perim * 0.5 / step)) + 1;
        for (int k = 1; k <= maxSteps; ++k) {
            for (const double sign : {1.0, -1.0}) {
                const QPointF candTL = pointAtPerimeter(s0 + sign * k * step);
                const QRectF candVr(candTL, vr.size());
                if (!collidesAny(candVr, placed)) {
                    result[p] = anchorForVisualTopLeft(p, candTL);
                    placed.append(candVr);
                    found = true;
                    break;
                }
            }
            if (found) break;
        }
        if (!found) {
            placed.append(vr);
        }
    }
    return result;
}
} // namespace

bool DesktopPetManager::formationEdgeReflow() const
{
    return stored_.formationEdgeReflow();
}

void DesktopPetManager::setFormationEdgeReflow(bool enabled)
{
    stored_.setFormationEdgeReflow(enabled);
    if (formationMode_ != FormationMode::None) {
        updateFormationPositions(true);
    }
}

void DesktopPetManager::onPetSpaceTransitFinished(const QString& roleId)
{
    Q_UNUSED(roleId);
    if (!pendingFormationRestoreAfterTransit_ || formationMode_ == FormationMode::None) {
        return;
    }
    if (pendingSpaceTransitCount_ > 0) {
        --pendingSpaceTransitCount_;
    }
#ifdef Q_OS_MACOS
    for (const auto& pet : pets_) {
        if (pet->window().isVisible() && pet->isSpaceTransiting()) {
            return;
        }
    }
#endif
    if (pendingSpaceTransitCount_ <= 0) {
        pendingFormationRestoreAfterTransit_ = false;
        formationRestoreTimer_.stop();
        QTimer::singleShot(110, this, &DesktopPetManager::restoreFormationAfterScreenSwitch);
    }
}

void DesktopPetManager::restoreFormationAfterScreenSwitch()
{
    if (formationMode_ == FormationMode::None || hidden_ || pets_.empty()) {
        return;
    }
    if (formationMode_ >= FormationMode::EdgeBottom || formationOffsets_.isEmpty()) {
        updateFormationPositions(true);
        return;
    }
    PetInstance* leader = findPet(formationLeaderId_);
    if (!leader || !leader->window().isVisible()) {
        for (const auto& p : pets_) {
            if (p->window().isVisible() && formationOffsets_.contains(p->roleId())) {
                leader = p.get();
                formationLeaderId_ = p->roleId();
                break;
            }
        }
    }
    if (!leader) {
        return;
    }
    const QScreen* screen = leader->window().screen() ? leader->window().screen() : QGuiApplication::primaryScreen();
    const QRect area = screen ? screen->availableGeometry() : QRect(0, 0, 1440, 900);

    QPointF baseAnchor = leader->window().visualAnchorGlobal() - formationOffsets_.value(leader->roleId());
    QHash<PetInstance*, QPointF> idealAnchors;
    double minX = 1e9, maxX = -1e9, minY = 1e9, maxY = -1e9;
    for (const auto& pet : pets_) {
        if (!pet->window().isVisible() || pet->lockedInPlace() || !formationOffsets_.contains(pet->roleId())) {
            continue;
        }
        const QPointF anchor = baseAnchor + formationOffsets_.value(pet->roleId());
        idealAnchors.insert(pet.get(), anchor);
        const QRectF vr = pet->window().visualRectInWindow().translated(anchor - pet->window().visualAnchorOffset());
        minX = qMin(minX, vr.left());
        maxX = qMax(maxX, vr.right());
        minY = qMin(minY, vr.top());
        maxY = qMax(maxY, vr.bottom());
    }
    if (idealAnchors.isEmpty()) {
        return;
    }

    const double pad = 10.0;
    const double totalW = maxX - minX;
    const double totalH = maxY - minY;
    double shiftX = 0.0;
    double shiftY = 0.0;
    if (!formationEdgeReflow()) {
        if (totalW <= area.width() - pad * 2.0) {
            if (minX < area.left() + pad) shiftX = (area.left() + pad) - minX;
            else if (maxX > area.right() - pad) shiftX = (area.right() - pad) - maxX;
        } else {
            shiftX = area.center().x() - (minX + maxX) * 0.5;
        }
        if (totalH <= area.height() - pad * 2.0) {
            if (minY < area.top() + pad) shiftY = (area.top() + pad) - minY;
            else if (maxY > area.bottom() - pad) shiftY = (area.bottom() - pad) - maxY;
        } else {
            shiftY = area.center().y() - (minY + maxY) * 0.5;
        }
    }

    formationAnchor_ = baseAnchor + QPointF(shiftX, shiftY);
    QHash<PetInstance*, QPointF> shiftedIdeal;
    for (auto it = idealAnchors.constBegin(); it != idealAnchors.constEnd(); ++it) {
        shiftedIdeal.insert(it.key(), it.value() + QPointF(shiftX, shiftY));
    }
    const QHash<PetInstance*, QPointF> finalAnchors = formationEdgeReflow()
        ? applySoftBallEdgeReflow(shiftedIdeal, area)
        : shiftedIdeal;

    for (auto it = finalAnchors.constBegin(); it != finalAnchors.constEnd(); ++it) {
        PetInstance* p = it.key();
        p->setFormationHold(true);
        const QPointF topLeft = it.value() - p->window().visualAnchorOffset();
        p->moveToFormationTarget(topLeft, sampleFormationSpeedScale(*p), true);
    }
}

void DesktopPetManager::setFormation(FormationMode mode, const QString& leaderRoleId)
{
    formationMode_ = mode;
    formationLeaderId_ = (mode == FormationMode::None) ? QString{} : leaderRoleId;
    formationOffsets_.clear();
    formationFollowStates_.clear();
    formationDraggedRoleId_.clear();
    formationFollowTimer_.stop();
    formationRestoreTimer_.stop();
    pendingFormationRestoreAfterTransit_ = false;
    pendingSpaceTransitCount_ = 0;
    if (mode == FormationMode::None) {
        for (const auto& pet : pets_) {
            pet->setFormationHold(false);
            if (pet->window().isVisible()) {
                pet->clampToScreen();
            }
        }
        return;
    }
    updateFormationPositions(true);
}

void DesktopPetManager::cycleFormation(const QString& leaderRoleId)
{
    FormationMode next = FormationMode::Line;
    if (formationLeaderId_ == leaderRoleId || formationMode_ >= FormationMode::EdgeBottom) {
        switch (formationMode_) {
        case FormationMode::None:          next = FormationMode::Line; break;
        case FormationMode::Line:          next = FormationMode::Diamond; break;
        case FormationMode::Diamond:       next = FormationMode::Square; break;
        case FormationMode::Square:        next = FormationMode::EdgeBottom; break;
        case FormationMode::EdgeBottom:    next = FormationMode::EdgeTop; break;
        case FormationMode::EdgeTop:       next = FormationMode::EdgeLeft; break;
        case FormationMode::EdgeLeft:      next = FormationMode::EdgeRight; break;
        case FormationMode::EdgeRight:     next = FormationMode::EdgePerimeter; break;
        case FormationMode::EdgePerimeter: next = FormationMode::None; break;
        }
    }
    setFormation(next, next == FormationMode::None ? QString{} : leaderRoleId);
}

void DesktopPetManager::onFormationMemberDragged(const QString& roleId, const QPoint& delta)
{
    Q_UNUSED(delta);
    if (formationMode_ == FormationMode::None || hidden_ || !formationOffsets_.contains(roleId)) {
        return;
    }
    PetInstance* dragged = findPet(roleId);
    if (!dragged) {
        return;
    }
    formationAnchor_ = dragged->window().visualAnchorGlobal() - formationOffsets_.value(roleId);
    formationDraggedRoleId_ = roleId;
    formationFollowStates_.remove(roleId);

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    auto& rng = *QRandomGenerator::global();

    QList<PetInstance*> newlyPending;
    for (const auto& pet : pets_) {
        if (pet.get() == dragged || !pet->window().isVisible() || pet->window().isDragging()
            || pet->lockedInPlace() || !formationOffsets_.contains(pet->roleId())) {
            continue;
        }
        if (!formationFollowStates_.value(pet->roleId()).active) {
            newlyPending.append(pet.get());
        }
    }

    if (!newlyPending.isEmpty()) {
        for (int i = newlyPending.size() - 1; i > 0; --i) {
            const int j = rng.bounded(i + 1);
            newlyPending.swapItemsAt(i, j);
        }
        const int count = newlyPending.size();
        for (int rank = 0; rank < count; ++rank) {
            PetInstance* pet = newlyPending[rank];
            int personalityDelayBias = 30;
            double personalitySpeedBias = 0.0;
            int personalityTurnBias = 0;
            switch (pet->personality()) {
            case PetPersonalityPreset::Lively:
                personalityDelayBias = -40;
                personalitySpeedBias = 0.20;
                personalityTurnBias = -35;
                break;
            case PetPersonalityPreset::Curious:
                personalityDelayBias = -10;
                personalitySpeedBias = 0.10;
                personalityTurnBias = -15;
                break;
            case PetPersonalityPreset::Calm:
                personalityDelayBias = 130;
                personalitySpeedBias = -0.22;
                personalityTurnBias = 85;
                break;
            case PetPersonalityPreset::Casual:
                personalityDelayBias = 35;
                personalitySpeedBias = 0.0;
                personalityTurnBias = 25;
                break;
            }

            const int reactionDelay = qMax(120, 160 + qMin(rank * 215, 680) + personalityDelayBias + rng.bounded(130));
            const double bandFrac = (count > 1) ? (double(rank) / double(count - 1)) : 0.5;
            const double stratifiedSpeed = 2.42 - bandFrac * 1.08 + personalitySpeedBias
                + (rng.generateDouble() - 0.5) * 0.30;

            auto& st = formationFollowStates_[pet->roleId()];
            st.dispatchAtMs = nowMs + reactionDelay;
            st.retargetIntervalMs = qBound(220, 250 + qMin(rank * 75, 225) + personalityTurnBias + rng.bounded(110), 620);
            st.nextRetargetAtMs = st.dispatchAtMs;
            st.speedScale = qBound(1.18, stratifiedSpeed, 2.58);
            st.hasDispatched = false;
            st.active = true;
        }
    }

    if (!formationFollowTimer_.isActive()) {
        formationFollowTimer_.start();
    }
}

void DesktopPetManager::onFormationMemberDragFinished(const QString& roleId)
{
    if (formationMode_ == FormationMode::None || !formationOffsets_.contains(roleId)) {
        return;
    }
    if (PetInstance* dragged = findPet(roleId)) {
        formationAnchor_ = dragged->window().visualAnchorGlobal() - formationOffsets_.value(roleId);
        dragged->saveState(true);
    }
    if (formationDraggedRoleId_ == roleId) {
        formationDraggedRoleId_.clear();
    }
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    auto& rng = *QRandomGenerator::global();
    for (auto it = formationFollowStates_.begin(); it != formationFollowStates_.end(); ++it) {
        if (it->active && it->hasDispatched) {
            it->nextRetargetAtMs = qMin(it->nextRetargetAtMs, nowMs + 70 + rng.bounded(190));
        }
    }
    if (!formationFollowStates_.isEmpty() && !formationFollowTimer_.isActive()) {
        formationFollowTimer_.start();
    }
}

void DesktopPetManager::tickFormationFollow()
{
    if (formationMode_ == FormationMode::None || hidden_) {
        formationFollowStates_.clear();
        formationDraggedRoleId_.clear();
        formationFollowTimer_.stop();
        return;
    }
    PetInstance* draggedPet = !formationDraggedRoleId_.isEmpty() ? findPet(formationDraggedRoleId_) : nullptr;
    PetInstance* refPet = draggedPet ? draggedPet : findPet(formationLeaderId_);
    if (!refPet && !pets_.empty()) {
        refPet = pets_.front().get();
    }
    const QScreen* screen = (refPet && refPet->window().screen()) ? refPet->window().screen() : QGuiApplication::primaryScreen();
    const QRect area = screen ? screen->availableGeometry() : QRect(0, 0, 1440, 900);
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const bool dragging = !formationDraggedRoleId_.isEmpty();
    const bool edgeReflow = formationEdgeReflow();

    QHash<PetInstance*, QPointF> idealAnchors;
    for (const auto& pet : pets_) {
        const QString& id = pet->roleId();
        if (!pet->window().isVisible() || pet->lockedInPlace() || !formationOffsets_.contains(id)) {
            continue;
        }
        if (pet.get() == draggedPet) {
            idealAnchors.insert(pet.get(), pet->window().visualAnchorGlobal());
        } else {
            idealAnchors.insert(pet.get(), formationAnchor_ + formationOffsets_.value(id));
        }
    }
    const QHash<PetInstance*, QPointF> resolvedAnchors = edgeReflow
        ? applySoftBallEdgeReflow(idealAnchors, area, draggedPet)
        : idealAnchors;

    bool anyPending = false;
    for (const auto& pet : pets_) {
        const QString& id = pet->roleId();
        if (!formationFollowStates_.contains(id)) {
            continue;
        }
        auto& st = formationFollowStates_[id];
        if (!st.active || !pet->window().isVisible() || pet->window().isDragging()
            || pet->lockedInPlace() || !formationOffsets_.contains(id)) {
            st.active = false;
            continue;
        }
        if (nowMs < st.dispatchAtMs) {
            anyPending = true;
            continue;
        }
        const QPointF targetAnchor = resolvedAnchors.value(pet.get(), formationAnchor_ + formationOffsets_.value(id));
        const QPointF targetTopLeft = targetAnchor - pet->window().visualAnchorOffset();

        const double deltaFromLast = st.hasDispatched ? QLineF(st.lastTargetTopLeft, targetTopLeft).length() : 1e9;
        const double distToGoal = QLineF(QPointF(pet->window().pos()), targetTopLeft).length();
        const bool canRetargetNow = (nowMs >= st.nextRetargetAtMs);

        if (!st.hasDispatched
            || (canRetargetNow && dragging && deltaFromLast >= 28.0)
            || (canRetargetNow && !dragging && (deltaFromLast >= 3.0 || (!pet->isDirectedMoving() && distToGoal >= 3.0)))) {
            pet->moveToFormationTarget(targetTopLeft, st.speedScale, true);
            st.lastTargetTopLeft = targetTopLeft;
            st.hasDispatched = true;
            st.nextRetargetAtMs = nowMs + st.retargetIntervalMs;
        }

        if (dragging || !canRetargetNow || pet->isDirectedMoving() || distToGoal >= 3.0) {
            anyPending = true;
        } else {
            st.active = false;
            pet->saveState(true);
        }
    }

    if (!anyPending && !dragging) {
        formationFollowStates_.clear();
        formationFollowTimer_.stop();
    }
}

void DesktopPetManager::onFormationMemberTethered(const QString& roleId, const QPointF& targetCenter)
{
    PetInstance* pet = findPet(roleId);
    if (!pet || pet->lockedInPlace()) {
        return;
    }
    if (formationMode_ != FormationMode::None && formationOffsets_.contains(roleId)) {
        formationFollowStates_.remove(roleId);
        const QPointF topLeft = targetCenter - QPointF(pet->window().width() / 2.0, pet->window().height() / 2.0);
        const QPointF targetAnchor = topLeft + pet->window().visualAnchorOffset();
        formationOffsets_[roleId] = targetAnchor - formationAnchor_;
        pet->moveToFormationTarget(topLeft, 1.95, true);
        return;
    }
    pet->moveToTetherTarget(targetCenter, 1.35);
}

void DesktopPetManager::updateFormationPositions(bool immediate)
{
    if (formationMode_ == FormationMode::None || hidden_ || pets_.empty()) {
        return;
    }
    PetInstance* centerPet = findPet(formationLeaderId_);
    if (!centerPet || !centerPet->window().isVisible()) {
        for (const auto& p : pets_) {
            if (p->window().isVisible()) {
                centerPet = p.get();
                formationLeaderId_ = p->roleId();
                break;
            }
        }
    }
    if (!centerPet) {
        setFormation(FormationMode::None, {});
        return;
    }

    const QScreen* screen = centerPet->window().screen() ? centerPet->window().screen() : QGuiApplication::primaryScreen();
    const QRect area = screen ? screen->availableGeometry() : QRect(0, 0, 1440, 900);
    const bool edgeReflow = formationEdgeReflow();

    formationOffsets_.clear();
    formationFollowStates_.clear();

    QList<PetInstance*> allActive;
    QList<PetInstance*> followers;
    double maxVisW = centerPet->window().visualSize().width();
    double maxVisH = centerPet->window().visualSize().height();
    if (!centerPet->lockedInPlace()) {
        allActive.append(centerPet);
    }
    for (const auto& pet : pets_) {
        if (pet.get() == centerPet || !pet->window().isVisible() || pet->lockedInPlace()) {
            continue;
        }
        followers.append(pet.get());
        allActive.append(pet.get());
        const QSizeF vs = pet->window().visualSize();
        maxVisW = qMax(maxVisW, vs.width());
        maxVisH = qMax(maxVisH, vs.height());
    }
    if (allActive.isEmpty()) {
        return;
    }

    auto dispatchAll = [&](const QHash<PetInstance*, QPointF>& idealAnchors, PetInstance* fixedPet = nullptr) {
        formationAnchor_ = idealAnchors.value(centerPet, centerPet->window().visualAnchorGlobal());
        for (auto it = idealAnchors.constBegin(); it != idealAnchors.constEnd(); ++it) {
            formationOffsets_.insert(it.key()->roleId(), it.value() - formationAnchor_);
        }
        const QHash<PetInstance*, QPointF> actualAnchors = edgeReflow
            ? applySoftBallEdgeReflow(idealAnchors, area, fixedPet)
            : idealAnchors;
        for (auto it = actualAnchors.constBegin(); it != actualAnchors.constEnd(); ++it) {
            PetInstance* p = it.key();
            const QPointF anchor = it.value();
            p->setFormationHold(true);
            const QPointF topLeft = anchor - p->window().visualAnchorOffset();
            if (immediate || QLineF(p->window().visualAnchorGlobal(), anchor).length() >= 8.0) {
                p->moveToFormationTarget(topLeft, sampleFormationSpeedScale(*p), true);
            }
        }
    };

    const bool isBoundaryMode = (formationMode_ >= FormationMode::EdgeBottom);
    if (isBoundaryMode) {
        const double hGap = 22.0;
        const double vGap = 18.0;
        const double pad = 8.0;
        QHash<PetInstance*, QPointF> anchors;

        auto placeHorizontalLine = [&](const QList<PetInstance*>& rowPets, double centerX, double visualY, bool alignTop) {
            if (rowPets.isEmpty()) return;
            double totalW = 0.0;
            for (int i = 0; i < rowPets.size(); ++i) {
                totalW += rowPets[i]->window().visualSize().width();
                if (i > 0) totalW += hGap;
            }
            double cursorX = centerX - totalW * 0.5;
            for (PetInstance* p : rowPets) {
                const QRectF vr = p->window().visualRectInWindow();
                const QPointF ao = p->window().visualAnchorOffset();
                const double anchorX = cursorX + vr.width() * 0.5;
                const double topLeftY = alignTop ? (visualY - vr.top()) : (visualY - vr.bottom());
                const double anchorY = topLeftY + ao.y();
                anchors.insert(p, QPointF(anchorX, anchorY));
                cursorX += vr.width() + hGap;
            }
        };

        auto placeVerticalLine = [&](const QList<PetInstance*>& colPets, double visualX, double centerY, bool alignLeft) {
            if (colPets.isEmpty()) return;
            double totalH = 0.0;
            for (int i = 0; i < colPets.size(); ++i) {
                totalH += colPets[i]->window().visualSize().height();
                if (i > 0) totalH += vGap;
            }
            double cursorY = centerY - totalH * 0.5;
            for (PetInstance* p : colPets) {
                const QRectF vr = p->window().visualRectInWindow();
                const QPointF ao = p->window().visualAnchorOffset();
                const double topLeftX = alignLeft ? (visualX - vr.left()) : (visualX - vr.right());
                const double topLeftY = cursorY - vr.top();
                anchors.insert(p, QPointF(topLeftX + ao.x(), topLeftY + ao.y()));
                cursorY += vr.height() + vGap;
            }
        };

        if (formationMode_ == FormationMode::EdgeBottom) {
            placeHorizontalLine(allActive, area.center().x(), area.bottom() - pad, false);
        } else if (formationMode_ == FormationMode::EdgeTop) {
            placeHorizontalLine(allActive, area.center().x(), area.top() + pad, true);
        } else if (formationMode_ == FormationMode::EdgeLeft) {
            placeVerticalLine(allActive, area.left() + pad, area.center().y(), true);
        } else if (formationMode_ == FormationMode::EdgeRight) {
            placeVerticalLine(allActive, area.right() - pad, area.center().y(), false);
        } else if (formationMode_ == FormationMode::EdgePerimeter) {
            const double usableW = qMax(120.0, double(area.width()) - maxVisW * 2.0 - pad * 4.0);
            const double usableH = qMax(120.0, double(area.height()) - maxVisH * 2.0 - pad * 4.0);
            const int capH = qMax(1, int(std::floor((usableW + hGap) / (maxVisW + hGap))));
            const int capV = qMax(1, int(std::floor((usableH + vGap) / (maxVisH + vGap))));
            QList<PetInstance*> edges[4];
            const int caps[4] = {capH, capV, capH, capV};
            for (int i = 0; i < allActive.size(); ++i) {
                int bestEdge = i % 4;
                double bestFill = 1e9;
                for (int e = 0; e < 4; ++e) {
                    const double fill = double(edges[e].size()) / double(caps[e]);
                    if (fill < bestFill - 1e-6) {
                        bestFill = fill;
                        bestEdge = e;
                    }
                }
                edges[bestEdge].append(allActive[i]);
            }
            placeHorizontalLine(edges[0], area.center().x(), area.bottom() - pad, false);
            placeVerticalLine(edges[1], area.right() - pad, area.center().y(), false);
            placeHorizontalLine(edges[2], area.center().x(), area.top() + pad, true);
            placeVerticalLine(edges[3], area.left() + pad, area.center().y(), true);
        }
        dispatchAll(anchors);
        return;
    }

    if (followers.isEmpty()) {
        centerPet->setFormationHold(true);
        centerPet->cancelFormationMotion();
        formationAnchor_ = centerPet->window().visualAnchorGlobal();
        formationOffsets_.insert(centerPet->roleId(), QPointF(0.0, 0.0));
        return;
    }

    const double gapPx = 24.0;
    const double stepX = qMax(96.0, maxVisW + 26.0);
    const double stepY = qMax(96.0, maxVisH + 24.0);

    QHash<PetInstance*, QPointF> relOffsets;
    relOffsets.insert(centerPet, QPointF(0.0, 0.0));

    if (formationMode_ == FormationMode::Line) {
        double rightEdge = centerPet->window().visualSize().width() * 0.5;
        double leftEdge = -centerPet->window().visualSize().width() * 0.5;
        for (int i = 0; i < followers.size(); ++i) {
            const double halfW = followers[i]->window().visualSize().width() * 0.5;
            if (i % 2 == 0) {
                const double x = rightEdge + gapPx + halfW;
                relOffsets.insert(followers[i], QPointF(x, 0.0));
                rightEdge = x + halfW;
            } else {
                const double x = leftEdge - gapPx - halfW;
                relOffsets.insert(followers[i], QPointF(x, 0.0));
                leftEdge = x - halfW;
            }
        }
    } else if (formationMode_ == FormationMode::Diamond) {
        QList<QPointF> slotsList;
        for (int ring = 1; slotsList.size() < followers.size(); ++ring) {
            for (int dy = -ring; dy <= ring; ++dy) {
                const int dx = ring - qAbs(dy);
                if (dx == 0) {
                    slotsList.append(QPointF(0.0, dy * stepY));
                } else {
                    slotsList.append(QPointF(-dx * stepX, dy * stepY));
                    slotsList.append(QPointF(dx * stepX, dy * stepY));
                }
            }
        }
        for (int i = 0; i < followers.size(); ++i) {
            relOffsets.insert(followers[i], slotsList[i]);
        }
    } else if (formationMode_ == FormationMode::Square) {
        QList<QPointF> slotsList;
        for (int ring = 1; slotsList.size() < followers.size(); ++ring) {
            for (int dy = -ring; dy <= ring; ++dy) {
                for (int dx = -ring; dx <= ring; ++dx) {
                    if (qMax(qAbs(dx), qAbs(dy)) == ring) {
                        slotsList.append(QPointF(dx * stepX, dy * stepY));
                    }
                }
            }
        }
        for (int i = 0; i < followers.size(); ++i) {
            relOffsets.insert(followers[i], slotsList[i]);
        }
    }

    QPointF baseAnchor = centerPet->window().visualAnchorGlobal();
    double shiftX = 0.0;
    double shiftY = 0.0;
    if (!edgeReflow) {
        double minX = 1e9, maxX = -1e9, minY = 1e9, maxY = -1e9;
        for (auto it = relOffsets.constBegin(); it != relOffsets.constEnd(); ++it) {
            PetInstance* p = it.key();
            const QPointF anchor = baseAnchor + it.value();
            const QPointF topLeft = anchor - p->window().visualAnchorOffset();
            const QRectF vr = p->window().visualRectInWindow().translated(topLeft);
            minX = qMin(minX, vr.left());
            maxX = qMax(maxX, vr.right());
            minY = qMin(minY, vr.top());
            maxY = qMax(maxY, vr.bottom());
        }
        const double pad = 10.0;
        const double totalW = maxX - minX;
        const double totalH = maxY - minY;
        if (totalW <= area.width() - pad * 2.0) {
            if (minX < area.left() + pad) shiftX = (area.left() + pad) - minX;
            else if (maxX > area.right() - pad) shiftX = (area.right() - pad) - maxX;
        } else {
            shiftX = area.center().x() - (minX + maxX) * 0.5;
        }
        if (totalH <= area.height() - pad * 2.0) {
            if (minY < area.top() + pad) shiftY = (area.top() + pad) - minY;
            else if (maxY > area.bottom() - pad) shiftY = (area.bottom() - pad) - maxY;
        } else {
            shiftY = area.center().y() - (minY + maxY) * 0.5;
        }
    }

    const QPointF shiftedAnchor = baseAnchor + QPointF(shiftX, shiftY);
    QHash<PetInstance*, QPointF> finalAnchors;
    for (auto it = relOffsets.constBegin(); it != relOffsets.constEnd(); ++it) {
        finalAnchors.insert(it.key(), shiftedAnchor + it.value());
    }
    dispatchAll(finalAnchors, edgeReflow ? centerPet : nullptr);
}

void DesktopPetManager::tickFlockCoordinator()
{
    if (hidden_ || pets_.size() < 2 || formationMode_ != FormationMode::None) {
        return;
    }
    if (!multiPetFlockEnabled()) {
        return;
    }
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    blackboard_.pruneExpired(nowMs);

    QList<QRectF> exclusions;
    QString speaker;
    for (const auto& pet : pets_) {
        blackboard_.upsertSlot(pet->buildSlotRecord());
        exclusions.append(pet->activeExclusionRects());
        if (speaker.isEmpty() && pet->isBusyOrSpeaking()) {
            speaker = pet->roleId();
        }
        if (pet->isResting() && pet->activityPercent() < 48.0 && pet->effectiveRhythm() != EffectiveRhythm::Focus) {
            BehaviorAd napAd;
            napAd.id = QStringLiteral("nap:%1").arg(pet->roleId());
            napAd.kind = AdKind::PetNap;
            napAd.sourceRoleId = pet->roleId();
            napAd.position = QPointF(pet->window().frameGeometry().center());
            napAd.radius = 280.0;
            napAd.maxSlots = 1;
            napAd.expiresAtMs = nowMs + 9000;
            blackboard_.publishAd(napAd);
        }
    }
    blackboard_.setExclusionRects(exclusions);
    blackboard_.setActiveSpeaker(speaker);

    if (focus_.quiet() || QApplication::activeModalWidget() || QApplication::activePopupWidget()) {
        return;
    }

    auto& rng = *QRandomGenerator::global();

    const auto passBys = blackboard_.detectPassByPairs(nowMs, 28000);
    for (const auto& pair : passBys) {
        auto* a = findPet(pair.firstRoleId);
        auto* b = findPet(pair.secondRoleId);
        if (!a || !b) {
            continue;
        }
        a->reactToPassBy(b->personality());
        b->reactToPassBy(a->personality());
        if (speaker.isEmpty() && nowMs - lastMicroBubbleMs_ >= 90000 && rng.generateDouble() < 0.35) {
            lastMicroBubbleMs_ = nowMs;
            const QString lineA = a->personality() == PetPersonalityPreset::Calm
                ? QStringLiteral("（微微颔首）")
                : (a->personality() == PetPersonalityPreset::Lively
                    ? QStringLiteral("（顺路蹭了蹭）")
                    : QStringLiteral("（打了个照面）"));
            const QString lineB = b->personality() == PetPersonalityPreset::Calm
                ? QStringLiteral("（轻轻点头回应）")
                : QStringLiteral("（歪头笑了笑）");
            a->saySocialMicroLine(lineA);
            const QPointer<PetInstance> guardedB(b);
            QTimer::singleShot(1350, this, [this, guardedB, lineB] {
                if (guardedB && !focus_.quiet() && blackboard_.activeSpeaker().isEmpty()) {
                    guardedB->saySocialMicroLine(lineB);
                }
            });
        }
    }

    const qint64 leaderIntervalMs = qMax(8000LL, static_cast<qint64>(behaviorTuning().flockLeaderIntervalSec) * 1000LL);
    if (blackboard_.currentLeader(nowMs).isEmpty() && nowMs - lastLeaderAttemptMs_ >= leaderIntervalMs) {
        lastLeaderAttemptMs_ = nowMs;
        PetInstance* bestLeader = nullptr;
        double bestScore = 0.35;
        for (const auto& pet : pets_) {
            if (!pet->window().isVisible() || !pet->roaming() || pet->isBusyOrSpeaking()
                || pet->effectiveRhythm() == EffectiveRhythm::Focus) {
                continue;
            }
            const auto traits = personalityTraits(pet->personality());
            const double score = traits.initiative * (0.4 + 0.6 * (pet->activityPercent() / 100.0))
                               + rng.generateDouble() * 0.25;
            if (score > bestScore) {
                bestScore = score;
                bestLeader = pet.get();
            }
        }
        if (bestLeader && rng.generateDouble() < 0.45) {
            if (const auto* screen = bestLeader->window().screen()) {
                const QRect work = screen->availableGeometry();
                const QRectF bounds(work.topLeft(), (work.size() - bestLeader->window().size()).expandedTo(QSize(0, 0)));
                const double selfR = personalityTraits(bestLeader->personality()).personalSpacePx;
                const QPointF destTopLeft = DesktopSpatialPlanner::sampleInfluenceSlot(
                    bounds, QSizeF(bestLeader->window().size()), blackboard_.slotsMap(),
                    blackboard_.exclusionRects(), bestLeader->roleId(), selfR, rng);
                const QPointF destCenter = destTopLeft + QPointF(bestLeader->window().width() / 2.0,
                                                                 bestLeader->window().height() / 2.0);
                if (blackboard_.tryClaimLeader(bestLeader->roleId(), destCenter, nowMs, 10000)) {
                    bestLeader->moveToFlockTarget(destTopLeft);
                    BehaviorAd migrateAd;
                    migrateAd.id = QStringLiteral("migrate:%1:%2").arg(bestLeader->roleId()).arg(nowMs / 1000);
                    migrateAd.kind = AdKind::LeaderMigrate;
                    migrateAd.sourceRoleId = bestLeader->roleId();
                    migrateAd.position = destCenter;
                    migrateAd.radius = 900.0;
                    migrateAd.maxSlots = qMax(1, static_cast<int>(pets_.size()) - 1);
                    migrateAd.expiresAtMs = nowMs + 8500;
                    blackboard_.publishAd(migrateAd);
                }
            }
        }
    }

    for (const auto& pet : pets_) {
        if (!pet->window().isVisible() || !pet->roaming() || pet->isBusyOrSpeaking() || pet->isDirectedMoving()
            || pet->effectiveRhythm() == EffectiveRhythm::Focus) {
            continue;
        }
        const auto claimed = blackboard_.claimBestAd(pet->roleId(), nowMs, rng);
        if (!claimed) {
            continue;
        }
        const auto traits = personalityTraits(pet->personality());
        if (claimed->kind == AdKind::UserChat && pet->personality() == PetPersonalityPreset::Calm) {
            pet->window().playListenAck();
            continue;
        }
        if (const auto* screen = pet->window().screen()) {
            const QRect work = screen->availableGeometry();
            const QRectF bounds(work.topLeft(), (work.size() - pet->window().size()).expandedTo(QSize(0, 0)));
            const double prefDist = qMax(traits.personalSpacePx, 95.0);
            const QPointF slotTopLeft = DesktopSpatialPlanner::sampleCompanionSlot(
                bounds, QSizeF(pet->window().size()), claimed->position, prefDist,
                blackboard_.slotsMap(), blackboard_.exclusionRects(), pet->roleId(), traits.personalSpacePx, rng);
            pet->moveToFlockTarget(slotTopLeft);
        }
    }

    maybeTriggerAiBanter(nowMs);
}

void DesktopPetManager::maybeTriggerAiBanter(qint64 nowMs)
{
    if (!multiPetAiBanterEnabled() || aiBanterInProgress_ || pets_.size() < 2
        || !blackboard_.activeSpeaker().isEmpty() || focus_.quiet()) {
        return;
    }
    const qint64 banterCooldownMs = qMax(3LL, static_cast<qint64>(behaviorTuning().multiPetBanterCooldownMin)) * 60LL * 1000LL;
    if (lastAiBanterMs_ != 0 && nowMs - lastAiBanterMs_ < banterCooldownMs) {
        return;
    }
    QList<PetInstance*> eligible;
    for (const auto& pet : pets_) {
        if (pet->window().isVisible() && !pet->isBusyOrSpeaking()
            && pet->effectiveRhythm() != EffectiveRhythm::Focus && pet->activityPercent() >= 45.0) {
            eligible.append(pet.get());
        }
    }
    if (eligible.size() < 2) {
        return;
    }
    auto& rng = *QRandomGenerator::global();
    if (rng.generateDouble() > 0.002) {
        return;
    }
    std::sort(eligible.begin(), eligible.end(), [](PetInstance* a, PetInstance* b) {
        return personalityTraits(a->personality()).initiative > personalityTraits(b->personality()).initiative;
    });
    PetInstance* initiator = eligible.at(0);
    PetInstance* responder = eligible.at(1 + rng.bounded(eligible.size() - 1));
    if (!initiator || !responder || initiator == responder) {
        return;
    }
    const QString promptA = QStringLiteral(
        "同屏的另一位桌面伙伴「%1」就在你旁边。请完全以你的角色口吻，自然地对「%1」随口搭一句话（例如打招呼、评价当下氛围或轻声提醒），"
        "不超过 28 个字，仅输出一句角色会说的话。").arg(responder->roleName());

    aiBanterInProgress_ = true;
    lastAiBanterMs_ = nowMs;
    const QPointer<PetInstance> guardedResponder(responder);
    const QString initiatorName = initiator->roleName();
    const bool started = initiator->startAiBanter(promptA, [this, guardedResponder, initiatorName](const QString& lineA) {
        if (!guardedResponder || lineA.trimmed().isEmpty() || focus_.quiet()) {
            aiBanterInProgress_ = false;
            return;
        }
        QTimer::singleShot(2600, this, [this, guardedResponder, initiatorName, lineA] {
            if (!guardedResponder || focus_.quiet() || guardedResponder->isBusyOrSpeaking()) {
                aiBanterInProgress_ = false;
                return;
            }
            const QString promptB = QStringLiteral(
                "同屏的桌面伙伴「%1」刚刚对你说了：「%2」。请完全以你的角色口吻简短回应一句，不超过 28 个字，仅输出一句角色会说的话。")
                .arg(initiatorName, lineA.left(120));
            if (!guardedResponder->startAiBanter(promptB, [this](const QString&) {
                    aiBanterInProgress_ = false;
                })) {
                aiBanterInProgress_ = false;
            }
        });
    });
    if (!started) {
        aiBanterInProgress_ = false;
    }
}

void DesktopPetManager::populateAppSettingsMenu(QMenu& settingsMenu, QWidget* dialogParent)
{
    settingsMenu.setToolTipsVisible(true);
    const QPointer<QWidget> tuningAnchor(dialogParent);
    auto* tuningAction = settingsMenu.addAction(QStringLiteral("行为与频率详细参数…"));
    tuningAction->setToolTip(QStringLiteral("集中调整活跃值恢复/消耗速率、移动频率与速度、主动搭话间隔及多宠联动节奏，支持一键预设与实时生效"));
    connect(tuningAction, &QAction::triggered, &settingsMenu, [this, tuningAnchor] {
        openBehaviorTuningDialog(tuningAnchor.data());
    });
    settingsMenu.addSeparator();

    auto* showMeterAction = settingsMenu.addAction(QCoreApplication::translate("DesktopMenu", "显示活力条"));
    showMeterAction->setCheckable(true);
    showMeterAction->setToolTip(QStringLiteral("取消勾选后，悬停、点击或投喂桌宠时均不再浮现活力条"));
    const auto syncMeterSetting = [this, showMeterAction] {
        QSignalBlocker block(showMeterAction);
        showMeterAction->setChecked(showActivityMeter());
    };
    syncMeterSetting();
    connect(&settingsMenu, &QMenu::aboutToShow, &settingsMenu, syncMeterSetting);
    connect(showMeterAction, &QAction::triggered, &settingsMenu, [this](bool on) {
        setShowActivityMeter(on);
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
        const FocusMotionPolicy current = focusMotionPolicy();
        microMoveAct->setChecked(current == FocusMotionPolicy::GentleMicroMove);
        stillAct->setChecked(current == FocusMotionPolicy::CompletelyStill);
    };
    syncFocusMotion();
    connect(&settingsMenu, &QMenu::aboutToShow, &settingsMenu, syncFocusMotion);
    connect(focusMotionGroup, &QActionGroup::triggered, &settingsMenu, [this](QAction* selected) {
        if (selected) {
            setFocusMotionPolicy(static_cast<FocusMotionPolicy>(selected->data().toInt()));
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
        roleCueAction->setChecked(chatRoleWaitCue());
        QSignalBlocker b2(sendSoundAction);
        sendSoundAction->setChecked(chatSendSound());
    };
    syncChatFeedbackMenu();
    connect(&settingsMenu, &QMenu::aboutToShow, &settingsMenu, syncChatFeedbackMenu);
    connect(roleCueAction, &QAction::triggered, &settingsMenu, [this](bool on) {
        setChatRoleWaitCue(on);
    });
    connect(sendSoundAction, &QAction::triggered, &settingsMenu, [this](bool on) {
        setChatSendSound(on);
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
        flockToggle->setChecked(multiPetFlockEnabled());
        QSignalBlocker b2(banterToggle);
        banterToggle->setChecked(multiPetAiBanterEnabled());
        banterToggle->setEnabled(multiPetFlockEnabled());
    };
    syncFlockMenu();
    connect(&settingsMenu, &QMenu::aboutToShow, &settingsMenu, syncFlockMenu);
    connect(flockToggle, &QAction::triggered, &settingsMenu, [this, banterToggle](bool on) {
        setMultiPetFlockEnabled(on);
        banterToggle->setEnabled(on);
    });
    connect(banterToggle, &QAction::triggered, &settingsMenu, [this](bool on) {
        setMultiPetAiBanterEnabled(on);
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
        idleUnloadToggle->setChecked(qwenIdleUnloadEnabled());
        const int cap = qwenMaxWorkers();
        for (QAction* act : workerGroup->actions()) {
            act->setChecked(act->data().toInt() == cap);
        }
    };
    syncVoicePoolMenu();
    connect(&settingsMenu, &QMenu::aboutToShow, &settingsMenu, syncVoicePoolMenu);
    connect(idleUnloadToggle, &QAction::triggered, &settingsMenu, [this](bool on) {
        setQwenIdleUnloadEnabled(on);
    });
    connect(workerGroup, &QActionGroup::triggered, &settingsMenu, [this](QAction* selected) {
        if (selected) {
            setQwenMaxWorkers(selected->data().toInt());
        }
    });
    settingsMenu.addSeparator();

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
        const SpaceTransitMode current = spaceTransitMode();
        mixedAct->setChecked(current == SpaceTransitMode::MixedRandom);
        jumpAct->setChecked(current == SpaceTransitMode::JumpOnly);
        walkAct->setChecked(current == SpaceTransitMode::WalkOnly);
    };
    syncTransitMode();
    connect(&settingsMenu, &QMenu::aboutToShow, &settingsMenu, syncTransitMode);
    connect(transitGroup, &QActionGroup::triggered, &settingsMenu, [this](QAction* selected) {
        if (selected) {
            setSpaceTransitMode(static_cast<SpaceTransitMode>(selected->data().toInt()));
        }
    });
    settingsMenu.addSeparator();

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
        notifications->setChecked(stored_.native().value(reminderKey, false).toBool());
    });
    connect(notifications, &QAction::triggered, notifications, [this](bool on) {
        stored_.native().setValue(reminderKey, on);
        if (on) {
            requestReminderPermission();
        }
    });

    if (hotkeyMenuBuilder_) {
        hotkeyMenuBuilder_(settingsMenu);
    }
    settingsMenu.addSeparator();
    connect(settingsMenu.addAction(QCoreApplication::translate("DesktopMenu", "查看新版本…")),
            &QAction::triggered, &settingsMenu, [] {
                QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/StewardAndrecher/AuraPet/releases/latest")));
            });
}

void DesktopPetManager::setupGlobalMenu(QMenu& target, bool isTrayMenu)
{
    auto* libraryAction = target.addAction(
        menuGlyphIcon(MenuGlyph::Gallery),
        QCoreApplication::translate("DesktopMenu", "角色库…"));
    connect(libraryAction, &QAction::triggered, this, [this] {
        QTimer::singleShot(0, this, [this] { openRoleLibrary(); });
    });

    auto* activePetsMenu = target.addMenu(menuGlyphIcon(MenuGlyph::PetsGroup), QStringLiteral("当前桌面角色"));
    connect(activePetsMenu, &QMenu::aboutToShow, this, [this, activePetsMenu] {
        activePetsMenu->clear();
        if (pets_.empty()) {
            QString entriesErr;
            const bool hasRoles = library_.available() && !library_.entries(entriesErr).isEmpty();
            if (hasRoles) {
                auto* openLibAct = activePetsMenu->addAction(QStringLiteral("当前未展示桌宠 · 打开角色库…"));
                connect(openLibAct, &QAction::triggered, this, [this] {
                    QTimer::singleShot(0, this, [this] { openRoleLibrary(); });
                });
            } else {
                auto* emptyAct = activePetsMenu->addAction(QStringLiteral("尚未导入角色 · 点击导入…"));
                connect(emptyAct, &QAction::triggered, this, [this] { pickAndImportAsset(true); });
            }
            return;
        }
        for (const auto& pet : pets_) {
            auto* sub = activePetsMenu->addMenu(pet->roleName());
            pet->populateSubmenu(*sub);
        }
    });
    connect(&target, &QMenu::aboutToShow, this, [this, activePetsMenu] {
        activePetsMenu->setTitle(QStringLiteral("桌面角色（%1）").arg(pets_.size()));
    });

    if (!pets_.empty()) {
        auto* companionSub = addCompanionMenu(target, pets_.front()->window(), focus_);
        companionSub->setIcon(menuGlyphIcon(MenuGlyph::Companion));
    }

    target.addSeparator();

    auto* displayMenu = target.addMenu(menuGlyphIcon(MenuGlyph::Appearance), QStringLiteral("屏幕与布局"));
    displayMenu->setToolTipsVisible(true);
    auto* globalFollowSpace = displayMenu->addAction(QStringLiteral("跟随切换桌面"));
    globalFollowSpace->setCheckable(true);
    globalFollowSpace->setToolTip(QStringLiteral("开启后切换桌面空间时，桌宠从相邻一侧跃入新桌面并停留在桌面之间较近的一端"));
    connect(globalFollowSpace, &QAction::triggered, this, [this](bool checked) {
        setAllFollowSpaces(checked);
    });

    auto* globalTopLayer = displayMenu->addAction(QStringLiteral("保持浮现在最上层"));
    globalTopLayer->setCheckable(true);
    globalTopLayer->setToolTip(QStringLiteral("关闭时桌宠处于「活跃窗口下第二层」，仅被当前活跃窗口掩盖，不被旧窗口持续掩盖"));
    connect(globalTopLayer, &QAction::triggered, this, [this](bool checked) {
        setAllAlwaysOnTop(checked);
    });
    displayMenu->addSeparator();

    connect(displayMenu->addAction(QStringLiteral("全部移到鼠标所在屏幕")), &QAction::triggered, this, [this] {
        if (const auto* screen = QGuiApplication::screenAt(QCursor::pos())) {
            if (stored_.primaryScreenOnly()) {
                setPrimaryScreenOnly(false);
            }
            moveAllToDisplay(screen);
        }
    });
    connect(displayMenu->addAction(QStringLiteral("全部移到主屏幕")), &QAction::triggered, this, [this] {
        moveAllToDisplay(QGuiApplication::primaryScreen());
    });
    displayMenu->addSeparator();
    auto* displayPolicies = new QActionGroup(displayMenu);
    auto* currentDisplay = displayMenu->addAction(QStringLiteral("停留在当前所在屏幕"));
    auto* primaryDisplay = displayMenu->addAction(QStringLiteral("固定在主屏幕"));
    for (auto* act : {currentDisplay, primaryDisplay}) {
        act->setCheckable(true);
        displayPolicies->addAction(act);
    }
    connect(&target, &QMenu::aboutToShow, this, [this, currentDisplay, primaryDisplay, globalFollowSpace, globalTopLayer] {
        const bool primary = stored_.primaryScreenOnly();
        primaryDisplay->setChecked(primary);
        currentDisplay->setChecked(!primary);
        QSignalBlocker b1(globalFollowSpace);
        globalFollowSpace->setChecked(allFollowSpaces());
        QSignalBlocker b2(globalTopLayer);
        globalTopLayer->setChecked(allAlwaysOnTop());
    });
    connect(displayPolicies, &QActionGroup::triggered, this, [this, primaryDisplay](QAction* selected) {
        setPrimaryScreenOnly(selected == primaryDisplay);
    });

    auto* clickThroughAction = target.addAction(
        menuGlyphIcon(MenuGlyph::ClickThrough),
        QCoreApplication::translate("DesktopMenu", "鼠标穿透"));
    clickThroughAction->setCheckable(true);
    connect(clickThroughAction, &QAction::triggered, this, [this](bool checked) {
        setAllClickThrough(checked);
    });

    auto* visibilityAction = target.addAction(
        menuGlyphIcon(MenuGlyph::Visibility),
        QCoreApplication::translate("DesktopMenu", "隐藏桌宠"));
    connect(visibilityAction, &QAction::triggered, this, &DesktopPetManager::toggleDesktopVisibility);

    connect(&target, &QMenu::aboutToShow, this, [this, visibilityAction, clickThroughAction] {
        visibilityAction->setText(hidden_
            ? QCoreApplication::translate("DesktopMenu", "显示桌宠")
            : QCoreApplication::translate("DesktopMenu", "隐藏桌宠"));
        QSignalBlocker block(clickThroughAction);
        clickThroughAction->setChecked(anyClickThrough());
    });

    target.addSeparator();

    auto* assetsMenu = target.addMenu(menuGlyphIcon(MenuGlyph::ImportBackup), QStringLiteral("导入与备份"));
    connect(assetsMenu->addAction(QStringLiteral("导入图片或动图（智能抠图）…")),
            &QAction::triggered, this, [this] { pickAndImportAsset(true); });
    connect(assetsMenu->addAction(QStringLiteral("原样导入并播放…")),
            &QAction::triggered, this, [this] { pickAndImportAsset(false); });
    assetsMenu->addSeparator();
    connect(assetsMenu->addAction(QStringLiteral("备份本地角色库…")),
            &QAction::triggered, this, [this] { backupLibrary(); });

    connect(assetsMenu->addAction(QStringLiteral("本机千问语音服务…")),
            &QAction::triggered, this, [this] {
                if (!pets_.empty()) {
                    showVoiceService(pets_.front()->window());
                }
            });

    auto* appSettingsAction = target.addAction(menuGlyphIcon(MenuGlyph::Settings), QStringLiteral("偏好设置…"));
    if (isTrayMenu) {
        appSettingsAction->setMenuRole(QAction::NoRole);
    } else {
        appSettingsAction->setMenuRole(QAction::PreferencesRole);
        appSettingsAction->setShortcut(QKeySequence::Preferences);
    }
    connect(appSettingsAction, &QAction::triggered, this, [this] {
        QTimer::singleShot(0, this, [this] { openPreferencesDialog(); });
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
    connect(quitAction, &QAction::triggered, this, &DesktopPetManager::requestQuit);

    applyAuraMenuTheme(target);
}
