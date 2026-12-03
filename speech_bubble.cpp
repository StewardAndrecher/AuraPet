#include "speech_bubble.h"

#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>
#include <QTextLayout>
#include <QtMath>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace {
constexpr auto floating = Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint;
constexpr int horizontalInset = 31;
constexpr int topInset = 22;
constexpr int bottomInset = 22;
constexpr int minWidth = 142;
constexpr int thinkingCapsuleWidth = 84;
constexpr int thinkingCapsuleHeight = 56;
constexpr int gap = 8;

QPoint positionIn(const QRect& area, QSize size, QPoint preferred)
{
    return {qBound(area.left(), preferred.x(), qMax(area.left(), area.right() + 1 - size.width())),
            qBound(area.top(), preferred.y(), qMax(area.top(), area.bottom() + 1 - size.height()))};
}
}

struct SpeechBubble::Preview {
    std::vector<std::unique_ptr<QTextLayout>> layouts;
    std::vector<QTextLine> lines;
    QFont font;
    int width = 0;
    int textHeight = 0;

    void layout(const QStringList& paragraphs, const QFont& requestedFont, int requestedWidth)
    {
        if (requestedWidth == width && requestedFont == font) {
            return;
        }
        lines.clear();
        layouts.clear();
        width = requestedWidth;
        font = requestedFont;
        textHeight = 0;
        QTextOption options;
        options.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        for (const auto& paragraph : paragraphs) {
            auto layout = std::make_unique<QTextLayout>(paragraph.isEmpty() ? QStringLiteral(" ") : paragraph, font);
            layout->setTextOption(options);
            layout->beginLayout();
            for (auto line = layout->createLine(); line.isValid(); line = layout->createLine()) {
                line.setLineWidth(width);
                line.setPosition(QPointF(0, textHeight));
                textHeight += qCeil(line.height());
                lines.push_back(line);
            }
            layout->endLayout();
            layouts.push_back(std::move(layout));
        }
    }
};

SpeechBubble::SpeechBubble(QWidget* pet)
    : QWidget(pet, floating | Qt::WindowDoesNotAcceptFocus | Qt::WindowTransparentForInput),
      preview_(std::make_unique<Preview>()), narrowPreview_(std::make_unique<Preview>())
{
    setObjectName(QStringLiteral("petSpeechBubble"));
    setAccessibleName(QStringLiteral("桌宠发言"));
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_MacAlwaysShowToolWindow);
    scrollAnimation_.setEasingCurve(QEasingCurve::OutCubic);
    connect(&scrollAnimation_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        scrollOffset_ = value.toReal();
        update();
    });
    thinkingTimer_.setInterval(33);
    connect(&thinkingTimer_, &QTimer::timeout, this, [this] {
        thinkingPhase_ += 0.16;
        if (thinkingPhase_ > 6.283185307179586) {
            thinkingPhase_ -= 6.283185307179586;
        }
        update();
    });
}

SpeechBubble::~SpeechBubble() = default;

void SpeechBubble::beginReply()
{
    thinking_ = false;
    thinkingCue_.clear();
    thinkingTimer_.stop();
    thinkingPhase_ = 0;
    setMessage({});
    scrollAnimation_.stop();
    scrollOffset_ = scrollTarget_ = 0;
    preferredWidth_ = preferredHeight_ = 0;
    measureDirty_ = true;
    side_ = Side::Above;
}

void SpeechBubble::setThinking(bool active, const QString& cueText)
{
    const QString trimmedCue = cueText.trimmed();
    if (thinking_ == active && thinkingCue_ == trimmedCue) {
        return;
    }
    thinking_ = active;
    thinkingCue_ = active ? trimmedCue : QString{};
    measureDirty_ = true;
    if (active) {
        message_.clear();
        paragraphs_.clear();
        displayed_ = nullptr;
        scrollAnimation_.stop();
        scrollOffset_ = scrollTarget_ = 0;
        preferredWidth_ = preferredHeight_ = 0;
        setAccessibleDescription(thinkingCue_.isEmpty() ? QStringLiteral("桌宠正在思考") : thinkingCue_);
        if (!thinkingTimer_.isActive()) {
            thinkingPhase_ = 0;
            thinkingTimer_.start();
        }
    } else {
        thinkingTimer_.stop();
        thinkingPhase_ = 0;
    }
    update();
}

void SpeechBubble::setMessage(const QString& text)
{
    if (thinking_ && !text.isEmpty()) {
        thinking_ = false;
        thinkingCue_.clear();
        thinkingTimer_.stop();
        thinkingPhase_ = 0;
        preferredWidth_ = preferredHeight_ = 0;
    }
    if (message_ == text) {
        return;
    }
    message_ = text;
    setAccessibleDescription(text);
    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(u'\r', u'\n');
    paragraphs_ = normalized.split(u'\n');
    preview_->width = narrowPreview_->width = 0;
    displayed_ = nullptr;
    measureDirty_ = true;
}

void SpeechBubble::scrollTo(qreal offset)
{
    if (scrollTarget_ == offset) {
        return;
    }
    scrollAnimation_.stop();
    scrollTarget_ = offset;
    if (offset <= scrollOffset_) {
        scrollOffset_ = offset;
        return;
    }
    scrollAnimation_.setDuration(qBound(125, 115 + qRound((offset - scrollOffset_) / 3), 340));
    scrollAnimation_.setStartValue(scrollOffset_);
    scrollAnimation_.setEndValue(offset);
    scrollAnimation_.start();
}

int SpeechBubble::visibleLines() const
{
    if (thinking_) {
        return 1;
    }
    if (!displayed_) {
        return 0;
    }
    const int area = qMax(0, height() - topInset - bottomInset);
    const auto& lines = displayed_->lines;
    const auto first = std::partition_point(lines.cbegin(), lines.cend(),
        [this](const QTextLine& line) { return line.y() + line.height() <= scrollTarget_; });
    const auto last = std::partition_point(first, lines.cend(),
        [this, area](const QTextLine& line) { return line.y() < scrollTarget_ + area; });
    return static_cast<int>(last - first);
}

void SpeechBubble::place(const QRect& workArea, const QRect& pet, const QRect& occupied)
{
    const auto insetArea = workArea.adjusted(gap, gap, -gap, -gap);
    const QRect area = insetArea.isValid() ? insetArea : workArea;
    const int capWidth = qMax(1, qMin(420, qRound(area.width() * .45)));
    const int capHeight = qMax(1, qMin(260, qRound(area.height() * .35)));

    if (measureDirty_ || cachedMeasureCapW_ != capWidth || cachedMeasureCapH_ != capHeight) {
        const QFontMetricsF metrics(font());
        int width = 0;
        int height = 0;
        int minRegionW = minWidth;
        int minRegionH = topInset + bottomInset + qCeil(metrics.height());

        if (thinking_) {
            if (thinkingCue_.isEmpty()) {
                width = thinkingCapsuleWidth;
                height = thinkingCapsuleHeight;
                minRegionW = thinkingCapsuleWidth;
                minRegionH = thinkingCapsuleHeight;
            } else {
                QFont cueFont = font();
                cueFont.setPointSizeF(qMax(10.0, cueFont.pointSizeF() - 0.5));
                const QFontMetricsF cueMetrics(cueFont);
                const int dotsSpace = 28;
                width = qMin(capWidth, qMax(128, qCeil(cueMetrics.horizontalAdvance(thinkingCue_)) + dotsSpace + 2 * 24));
                height = qMax(thinkingCapsuleHeight, topInset + qCeil(cueMetrics.height()) + bottomInset - 4);
                minRegionW = qMin(minWidth, width);
                minRegionH = height;
            }
            displayed_ = nullptr;
        } else {
            width = qMin(capWidth, qMax(minWidth, preferredWidth_));
            for (const auto& paragraph : paragraphs_) {
                if (width == capWidth) {
                    break;
                }
                width = qMax(width, qMin(capWidth, qCeil(metrics.horizontalAdvance(paragraph)) + 2 * horizontalInset + 2));
            }
            preferredWidth_ = width;
            const auto textWidth = [](int w) { return qMax(1, w - 2 * horizontalInset); };
            preview_->layout(paragraphs_, font(), textWidth(width));
            const int naturalHeight = topInset + preview_->textHeight + bottomInset;
            height = qMin(capHeight, qMax(preferredHeight_, naturalHeight));
            preferredHeight_ = height;
        }
        cachedMeasureCapW_ = capWidth;
        cachedMeasureCapH_ = capHeight;
        cachedNaturalWidth_ = width;
        cachedNaturalHeight_ = height;
        cachedMinRegionW_ = minRegionW;
        cachedMinRegionH_ = minRegionH;
        measureDirty_ = false;
    }

    const int width = cachedNaturalWidth_;
    const int height = cachedNaturalHeight_;
    const int minRegionW = cachedMinRegionW_;
    const int minRegionH = cachedMinRegionH_;

    struct Region { Side side; QRect room; };
    const std::array regions{
        Region{Side::Above, QRect(area.left(), area.top(), area.width(), occupied.top() - gap - area.top())},
        Region{Side::Right, QRect(occupied.right() + gap + 1, area.top(), area.right() - occupied.right() - gap, area.height())},
        Region{Side::Left, QRect(area.left(), area.top(), occupied.left() - gap - area.left(), area.height())},
        Region{Side::Below, QRect(area.left(), occupied.bottom() + gap + 1, area.width(), area.bottom() - occupied.bottom() - gap)}
    };
    const Region* choice = nullptr;
    double bestCoverage = -1;
    for (const auto& region : regions) {
        if (region.room.width() < minRegionW || region.room.height() < minRegionH) {
            continue;
        }
        const double coverage = qMin(width, region.room.width()) * qMin(height, region.room.height());
        if (coverage > bestCoverage || (coverage == bestCoverage && region.side == side_)) {
            choice = &region;
            bestCoverage = coverage;
        }
    }
    const Side prevSide = side_;
    const QRect room = choice ? choice->room : area;
    side_ = choice ? choice->side : Side::Above;
    const QSize size(qMin(width, room.width()), qMin(height, room.height()));
    bool contentChanged = false;
    if (!thinking_) {
        const auto textWidth = [](int w) { return qMax(1, w - 2 * horizontalInset); };
        const Preview* prevDisplayed = displayed_;
        displayed_ = preview_.get();
        if (size.width() != width) {
            narrowPreview_->layout(paragraphs_, font(), textWidth(size.width()));
            displayed_ = narrowPreview_.get();
        }
        if (displayed_ != prevDisplayed) {
            contentChanged = true;
        }
        const int viewportHeight = qMax(0, size.height() - topInset - bottomInset);
        scrollTo(qMax(0, displayed_->textHeight - viewportHeight));
    }
    QPoint position(pet.center().x() - size.width() / 2, pet.center().y() - size.height() / 2);
    switch (side_) {
    case Side::Above: position.setY(room.bottom() + 1 - size.height()); break;
    case Side::Right: position.setX(room.left()); break;
    case Side::Left: position.setX(room.right() + 1 - size.width()); break;
    case Side::Below: position.setY(room.top()); break;
    }
    position = positionIn(room, size, position);
    const QPoint nextTailAnchor = pet.center() - position;
    const bool sizeChanged = (size != this->size());
    const bool visualsChanged = sizeChanged || contentChanged || (side_ != prevSide) || (tailAnchor_ != nextTailAnchor);
    tailAnchor_ = nextTailAnchor;
    if (sizeChanged) {
        setGeometry(QRect(position, size));
    } else if (pos() != position) {
        move(position);
    }
    if (visualsChanged) {
        update();
    }
}

void SpeechBubble::placeWithTransitOffset(const QRect& workArea, const QRect& landingPetRect, const QPoint& liveOffset)
{
    place(workArea, landingPetRect, landingPetRect);
    if (!liveOffset.isNull()) {
        move(pos() + liveOffset);
    }
}

void SpeechBubble::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);
    const bool compactCapsule = thinking_ && thinkingCue_.isEmpty();
    const QRectF body = compactCapsule
        ? QRectF(rect()).adjusted(12, 10, -12, -14)
        : QRectF(rect()).adjusted(14, 12, -14, -13);
    if (body.isEmpty()) {
        return;
    }
    if (cachedCloudPath_.isEmpty() || cachedCloudSize_ != size() || cachedCloudCompact_ != compactCapsule) {
        QPainterPath cloud;
        if (compactCapsule) {
            cloud.addRoundedRect(body, body.height() / 2.0, body.height() / 2.0);
        } else {
            cloud.addRoundedRect(body, 18, 18);
            const auto addLobe = [&](qreal center, qreal radius, qreal top) {
                QPainterPath lobe;
                lobe.addEllipse(QRectF(width() * center - radius, top, radius * 2, 23));
                cloud = cloud.united(lobe);
            };
            addLobe(.22, 18, 5);
            addLobe(.48, 22, 2);
            addLobe(.75, 17, 6);
        }
        cachedCloudPath_ = std::move(cloud);
        cachedCloudSize_ = size();
        cachedCloudCompact_ = compactCapsule;
    }
    painter.setPen(QPen(QColor(214, 216, 223), 1));
    painter.setBrush(Qt::white);
    painter.drawPath(cachedCloudPath_);

    QPointF root;
    QPointF outward;
    const qreal xInset = qMin(11.0, body.width() / 2);
    const qreal yInset = qMin(11.0, body.height() / 2);
    const qreal x = qBound(body.left() + xInset, qreal(tailAnchor_.x()), body.right() - xInset);
    const qreal y = qBound(body.top() + yInset, qreal(tailAnchor_.y()), body.bottom() - yInset);
    switch (side_) {
    case Side::Above: root = {x, body.bottom()}; outward = {0, 1}; break;
    case Side::Below: root = {x, body.top()}; outward = {0, -1}; break;
    case Side::Right: root = {body.left(), y}; outward = {-1, 0}; break;
    case Side::Left: root = {body.right(), y}; outward = {1, 0}; break;
    }
    painter.drawEllipse(root + outward * 4.5, 4.4, 4.4);
    painter.drawEllipse(root + outward * 10, 2.2, 2.2);

    if (thinking_) {
        painter.setPen(Qt::NoPen);
        if (thinkingCue_.isEmpty()) {
            const qreal cy = body.center().y();
            const qreal cx = body.center().x();
            for (int i = 0; i < 3; ++i) {
                const double wave = std::sin(thinkingPhase_ - i * 0.95);
                const qreal dy = -2.4 * wave;
                const qreal radius = 2.6 + 0.45 * wave;
                QColor dotColor(102, 108, 122);
                dotColor.setAlpha(qBound(110, qRound(175 + 65 * wave), 245));
                painter.setBrush(dotColor);
                painter.drawEllipse(QPointF(cx + (i - 1) * 11.5, cy + dy), radius, radius);
            }
        } else {
            QFont cueFont = font();
            cueFont.setPointSizeF(qMax(10.0, cueFont.pointSizeF() - 0.5));
            painter.setFont(cueFont);
            const QFontMetricsF fm(cueFont);
            const qreal textW = fm.horizontalAdvance(thinkingCue_);
            const qreal dotsW = 24.0;
            const qreal totalW = textW + 6.0 + dotsW;
            const qreal startX = body.center().x() - totalW / 2.0;
            painter.setPen(QColor(108, 114, 128));
            painter.drawText(QRectF(startX, body.top(), textW + 4.0, body.height()),
                             Qt::AlignVCenter | Qt::AlignLeft, thinkingCue_);
            painter.setPen(Qt::NoPen);
            const qreal dotStartX = startX + textW + 9.0;
            const qreal cy = body.center().y() + 1.0;
            for (int i = 0; i < 3; ++i) {
                const double wave = std::sin(thinkingPhase_ - i * 0.95);
                QColor dotColor(118, 124, 138);
                dotColor.setAlpha(qBound(100, qRound(165 + 70 * wave), 235));
                painter.setBrush(dotColor);
                painter.drawEllipse(QPointF(dotStartX + i * 7.5, cy - 1.6 * wave), 1.9, 1.9);
            }
        }
        return;
    }

    if (!displayed_) {
        return;
    }
    const QRect viewport = rect().adjusted(horizontalInset, topInset, -horizontalInset, -bottomInset);
    if (viewport.isEmpty()) {
        return;
    }
    painter.setClipRect(viewport);
    painter.setPen(QColor("#262631"));
    const auto& lines = displayed_->lines;
    const bool singleLine = lines.size() == 1;
    const auto first = std::partition_point(lines.cbegin(), lines.cend(),
        [this](const QTextLine& line) { return line.y() + line.height() <= scrollOffset_; });
    for (auto line = first; line != lines.cend() && line->y() < scrollOffset_ + viewport.height(); ++line) {
        const qreal offset = singleLine ? qMax(0.0, (viewport.width() - line->naturalTextWidth()) / 2) : 0;
        line->draw(&painter, QPointF(viewport.left() + offset, viewport.top() - scrollOffset_));
    }
}
