#include "theme.h"

#include <QEvent>
#include <QGuiApplication>
#include <QPalette>
#include <QStyleHints>

#include <optional>

namespace Theme {

namespace {

Colors lightColors()
{
    Colors c;
    c.surface = QColor("#ffffff");
    c.surfaceContainer = QColor("#f0f4f9");
    c.onSurface = QColor("#1f1f1f");
    c.onSurfaceVariant = QColor("#444746");
    c.muted = QColor("#5f6368");
    c.disabled = QColor("#9aa0a6");
    c.outline = QColor("#c4c7c5");
    c.outlineVariant = QColor("#e1e3e1");
    c.hover = QColor("#e9eef6");
    c.pressed = QColor("#dde3ea");
    c.primary = QColor("#0b57d0");
    c.primaryHover = QColor("#0842a0");
    c.onPrimary = QColor("#ffffff");
    c.primaryContainer = QColor("#d3e3fd");
    c.primaryContainerHover = QColor("#c2d7fb");
    c.onPrimaryContainer = QColor("#041e49");
    c.disabledContainer = QColor("#c4c7c5");
    c.mineBubble = QColor("#d3e3fd");
    c.mineText = QColor("#041e49");
    c.otherBubble = QColor("#e9eef6");
    c.otherText = QColor("#1f1f1f");
    c.mentionBubble = QColor("#fdefc3");
    c.link = QColor("#0b57d0");
    c.searchHighlight = QColor("#fde293");
    c.overlay = QColor(0, 0, 0, 16);
    c.overlayStrong = QColor(0, 0, 0, 30);
    c.success = QColor("#188038");
    c.warning = QColor("#b06000");
    c.pending = QColor("#e37400");
    c.error = QColor("#b3261e");
    c.marker = QColor("#d93025");
    return c;
}

// Material 3 sombre (Gmail, Messages) : surfaces gris neutre, couleurs claires et adoucies
Colors darkColors()
{
    Colors c;
    c.surface = QColor("#1b1b1c");
    c.surfaceContainer = QColor("#282a2c");
    c.onSurface = QColor("#e3e3e3");
    c.onSurfaceVariant = QColor("#c4c7c5");
    c.muted = QColor("#9aa0a6");
    c.disabled = QColor("#6f7378");
    c.outline = QColor("#5f6368");
    c.outlineVariant = QColor("#3c4043");
    c.hover = QColor("#333537");
    c.pressed = QColor("#3d4043");
    c.primary = QColor("#a8c7fa");
    c.primaryHover = QColor("#c2d7fb");
    c.onPrimary = QColor("#062e6f");
    c.primaryContainer = QColor("#004a77");
    c.primaryContainerHover = QColor("#005a8f");
    c.onPrimaryContainer = QColor("#d3e3fd");
    c.disabledContainer = QColor("#3c4043");
    c.mineBubble = QColor("#004a77");
    c.mineText = QColor("#d3e3fd");
    c.otherBubble = QColor("#303134");
    c.otherText = QColor("#e3e3e3");
    c.mentionBubble = QColor("#4a3f12");
    c.link = QColor("#a8c7fa");
    c.searchHighlight = QColor("#7a6100");
    c.overlay = QColor(255, 255, 255, 20);
    c.overlayStrong = QColor(255, 255, 255, 40);
    c.success = QColor("#6dd58c");
    c.warning = QColor("#fcad70");
    c.pending = QColor("#fcad70");
    c.error = QColor("#f2b8b5");
    c.marker = QColor("#f28b82");
    return c;
}

bool systemDark()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    switch (QGuiApplication::styleHints()->colorScheme()) {
    case Qt::ColorScheme::Dark:
        return true;
    case Qt::ColorScheme::Light:
        return false;
    default:
        break;
    }
#endif
    // Qt 5, ou thème inconnu : la palette du système, texte clair sur fond sombre
    const QPalette p = QGuiApplication::palette();
    return p.color(QPalette::Window).lightness() < p.color(QPalette::WindowText).lightness();
}

std::optional<bool> s_forced;
std::optional<bool> s_system; // dernier état connu du système

} // namespace

bool dark()
{
    if (s_forced)
        return *s_forced;
    Notifier::instance(); // à l'écoute des changements dès la première question
    if (!s_system)
        s_system = systemDark();
    return *s_system;
}

const Colors &colors()
{
    static const Colors light = lightColors(), night = darkColors();
    return dark() ? night : light;
}

void setDark(bool value)
{
    const bool before = dark();
    s_forced = value;
    if (before != value)
        emit Notifier::instance()->changed();
}

QString hex(const QColor &color)
{
    return color.name(QColor::HexRgb);
}

Notifier *Notifier::instance()
{
    static Notifier *n = new Notifier; // vit autant que l'application (parent : qApp)
    return n;
}

Notifier::Notifier() : QObject(QCoreApplication::instance())
{
    // Palette de l'application changée par le système (bascule clair / sombre) ; Qt 6.5 et plus le dit aussi
    // directement
    if (QCoreApplication::instance())
        QCoreApplication::instance()->installEventFilter(this);
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, &Notifier::recheck);
#endif
}

bool Notifier::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == QCoreApplication::instance() && event->type() == QEvent::ApplicationPaletteChange)
        recheck();
    return false;
}

void Notifier::recheck()
{
    const bool now = systemDark();
    if (s_system && *s_system == now)
        return;
    const bool before = dark();
    s_system = now;
    if (!s_forced && before != now)
        emit changed();
}

} // namespace Theme
