#pragma once

#include <QColor>
#include <QIcon>
#include <QPalette>
#include <QPixmap>
#include <QString>
#include <QWidget>

#include <functional>
#include <optional>

class QAction;
class QLabel;
class QMenu;
class QPainter;

bool isDarkUi(const QPalette& palette);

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

void paintMenuGlyph(QPainter& p, MenuGlyph glyph, const QColor& stroke);
QIcon menuGlyphIcon(MenuGlyph glyph, std::optional<QColor> tint = std::nullopt);
void assignMenuGlyph(QAction* action, MenuGlyph glyph);
void applyAuraMenuTheme(QMenu& menu, bool isSubmenu = false);

class QuickGalleryButton;
class QuickToggleTile;

// Cohesive companion status card at the top of each pet's right-click menu
class PetStatusBanner : public QWidget {
public:
    PetStatusBanner();

    void refresh(const QPixmap& portrait, const QString& name, double activityPercent,
                 int scalePercent, bool clickThrough, int indexInGroup, int totalPets);

    std::function<void()> openLibraryRequested;

protected:
    void changeEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void paintEvent(QPaintEvent*) override;

private:
    void updateThemeColors(bool force);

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
    PetQuickControls();

    void sync(bool roaming, bool followSpace, bool alwaysOnTop, bool clickThrough);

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
