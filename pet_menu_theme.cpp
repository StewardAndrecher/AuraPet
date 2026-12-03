#include "pet_menu_theme.h"
#include "mac_companion_services.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QLinearGradient>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QProxyStyle>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStyleOption>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>

bool isDarkUi(const QPalette& palette)
{
    return palette.color(QPalette::Window).lightness() < 128;
}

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

QIcon menuGlyphIcon(MenuGlyph glyph, std::optional<QColor> tint)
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

namespace {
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
} // namespace

void assignMenuGlyph(QAction* action, MenuGlyph glyph)
{
    if (!action) {
        return;
    }
    action->setProperty("auraGlyph", static_cast<int>(glyph));
    action->setIcon(menuGlyphIcon(glyph));
}

void applyAuraMenuTheme(QMenu& menu, bool isSubmenu)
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

PetStatusBanner::PetStatusBanner()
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

void PetStatusBanner::refresh(const QPixmap& portrait, const QString& name, double activityPercent,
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

void PetStatusBanner::changeEvent(QEvent* event)
{
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange) {
        updateThemeColors(false);
    }
    QWidget::changeEvent(event);
}

void PetStatusBanner::showEvent(QShowEvent* event)
{
    updateThemeColors(false);
    QWidget::showEvent(event);
}

void PetStatusBanner::paintEvent(QPaintEvent*)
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

void PetStatusBanner::updateThemeColors(bool force)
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

PetQuickControls::PetQuickControls()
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
        QStringLiteral("开启时始终浮现在所有窗口上方；关闭时恢复普通窗口（也可在右键菜单切换活跃窗口下第二层）"), this);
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

void PetQuickControls::sync(bool roaming, bool followSpace, bool alwaysOnTop, bool clickThrough)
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
