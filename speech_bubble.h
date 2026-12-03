#pragma once

#include <QPainterPath>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantAnimation>
#include <QWidget>

#include <memory>

class SpeechBubble : public QWidget {
public:
    explicit SpeechBubble(QWidget* pet);
    ~SpeechBubble() override;

    void beginReply();
    void setThinking(bool active, const QString& cueText = {});
    bool isThinking() const { return thinking_; }
    void setMessage(const QString& text);
    void place(const QRect& workArea, const QRect& pet, const QRect& occupied);
    void placeWithTransitOffset(const QRect& workArea, const QRect& landingPetRect, const QPoint& liveOffset);
    int visibleLines() const;

protected:
    void paintEvent(QPaintEvent*) override;

private:
    enum class Side { Above, Right, Left, Below };
    struct Preview;

    void scrollTo(qreal offset);

    std::unique_ptr<Preview> preview_;
    std::unique_ptr<Preview> narrowPreview_;
    const Preview* displayed_ = nullptr;
    QString message_;
    QStringList paragraphs_;
    QString thinkingCue_;
    QVariantAnimation scrollAnimation_;
    QTimer thinkingTimer_;
    qreal scrollOffset_ = 0;
    qreal scrollTarget_ = 0;
    double thinkingPhase_ = 0;
    QPoint tailAnchor_;
    QPainterPath cachedCloudPath_;
    QSize cachedCloudSize_;
    bool cachedCloudCompact_ = false;
    int cachedMeasureCapW_ = 0;
    int cachedMeasureCapH_ = 0;
    int cachedNaturalWidth_ = 0;
    int cachedNaturalHeight_ = 0;
    int cachedMinRegionW_ = 0;
    int cachedMinRegionH_ = 0;
    bool measureDirty_ = true;
    int preferredWidth_ = 0;
    int preferredHeight_ = 0;
    Side side_ = Side::Above;
    bool thinking_ = false;
};
