#include "appstyle.h"

#include "phone.h"
#include "theme.h"

#include <QColor>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPolygonF>

#include <utility>

namespace {
QString base(); // feuille commune au bureau et au téléphone
}

QString AppStyle::styleSheet()
{
    // Téléphone : lignes de menu et de liste à hauteur de doigt (48 pixels indépendants de la densité) ; un menu plus
    // haut que l'écran défile au lieu de s'étaler en colonnes qui en sortent
    static const QString phone = QStringLiteral(R"(
QMenu { menu-scrollable: 1; }
QMenu::item { padding: 14px 28px 14px 20px; }
QPushButton#gameItem { padding: 10px 20px 10px 10px; }
QListWidget#convList::item { padding: 12px 10px; }
QWidget#sidebar { border-right: none; }
)");
    QString sheet = base() + (Phone::enabled() ? phone : QString());
    // « @nom » : couleur du thème (clair ou sombre, cf. theme.h)
    const Theme::Colors &c = Theme::colors();
    const std::pair<const char *, QColor> tokens[] = {
        {"surfaceContainer", c.surfaceContainer}, {"surface", c.surface},
        {"onSurfaceVariant", c.onSurfaceVariant}, {"onSurface", c.onSurface},
        {"muted", c.muted}, {"disabledContainer", c.disabledContainer}, {"disabled", c.disabled},
        {"outlineVariant", c.outlineVariant}, {"outline", c.outline}, {"hover", c.hover}, {"pressed", c.pressed},
        {"primaryContainerHover", c.primaryContainerHover}, {"primaryContainer", c.primaryContainer},
        {"onPrimaryContainer", c.onPrimaryContainer}, {"primaryHover", c.primaryHover}, {"primary", c.primary},
        {"onPrimary", c.onPrimary},
    };
    // Les noms les plus longs d'abord : « @surfaceContainer » avant « @surface »
    for (const auto &[name, color] : tokens)
        sheet.replace(QLatin1Char('@') + QLatin1String(name), Theme::hex(color));
    return sheet;
}

namespace {
QString base()
{
    return QStringLiteral(R"(
QMainWindow, QWidget#central, QWidget#home { background: @surface; }
QWidget#topBar { background: @surface; border-bottom: 1px solid @outlineVariant; }
QLabel#title { color: @onSurface; font-size: 17px; font-weight: 600; }
QLabel#subtitle { color: @muted; font-size: 12px; }
QToolButton#menuButton { border: none; border-radius: 20px; background: transparent; }
QToolButton#menuButton:hover { background: @hover; }
QToolButton#menuButton::menu-indicator { image: none; }
QPushButton#gameItem { border: none; border-radius: 0; background: transparent; color: @onSurface; text-align: left;
                       padding: 6px 20px 6px 10px; }
QPushButton#gameItem:hover, QPushButton#gameItem:focus { background: @hover; }
QWidget#composerBar { background: @surface; }
QWidget#replyBar { background: @surfaceContainer; border-left: 3px solid @primary; border-radius: 6px; }
QLabel#replyLabel { color: @onSurfaceVariant; font-size: 13px; }
QToolButton#replyClose { border: none; border-radius: 12px; color: @onSurfaceVariant; font-size: 15px; }
QToolButton#replyClose:hover { background: @pressed; }
QPlainTextEdit#composer { background: @surfaceContainer; color: @onSurface; border: none; border-radius: 24px;
                          padding: 10px 14px; font-size: 15px; }
QPlainTextEdit#composer:disabled { color: @disabled; }
QToolButton#sendButton { background: @primary; border: none; border-radius: 24px; }
QToolButton#sendButton:hover { background: @primaryHover; }
QToolButton#sendButton:disabled { background: @disabledContainer; }
QToolButton#attachButton { border: none; border-radius: 24px; background: transparent; }
QToolButton#attachButton:hover { background: @hover; }
QLabel#imagePreview { border-radius: 6px; }
QWidget#searchBar { background: @surface; border-bottom: 1px solid @outlineVariant; }
QLineEdit#searchEdit { background: @surfaceContainer; color: @onSurface; border: none; border-radius: 16px; padding: 0 12px;
                       min-height: 32px; }
QLabel#searchCount { color: @muted; padding: 0 6px; }
QToolButton#searchButton { border: none; border-radius: 16px; color: @onSurfaceVariant; }
QToolButton#searchButton:hover { background: @hover; }
QMenu { background: @surfaceContainer; border: 1px solid @outlineVariant; border-radius: 8px; padding: 6px 0; }
QMenu::item { padding: 9px 28px 9px 20px; color: @onSurface; }
QMenu::item:selected { background: @pressed; }
QMenu::item:disabled { color: @disabled; }
QMenu::item:disabled:selected { background: transparent; }
QMenu::separator { height: 1px; background: @outlineVariant; margin: 4px 0; }
QPushButton#primary { background: @primary; color: @onPrimary; border: none; border-radius: 20px;
                      padding: 10px 28px; font-weight: 600; }
QPushButton#primary:hover { background: @primaryHover; }
QPushButton#tonal { background: @primaryContainer; color: @onPrimaryContainer; border: none; border-radius: 20px;
                    padding: 10px 28px; font-weight: 600; }
QPushButton#tonal:hover { background: @primaryContainerHover; }
QLabel#homeTitle { color: @onSurface; font-size: 22px; }
QLabel#homeText { color: @muted; font-size: 14px; }
QWidget#sidebar { background: @surfaceContainer; border-right: 1px solid @outlineVariant; }
QLabel#sidebarTitle { color: @onSurface; font-size: 15px; font-weight: 600; }
QListWidget#convList { background: transparent; border: none; outline: none; }
QListWidget#convList::item { color: @onSurface; padding: 8px 10px; border-radius: 12px; margin: 1px 6px; }
QListWidget#convList::item:selected { background: @primaryContainer; color: @onPrimaryContainer; }
QListWidget#convList::item:hover:!selected { background: @pressed; }
QScrollBar:vertical { background: transparent; width: 8px; margin: 2px; }
QScrollBar::handle:vertical { background: @outline; border-radius: 4px; min-height: 30px; }
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
)");
}
} // namespace

// Icône « joindre » : trombone (Material « attach_file »), dessiné à 45°
QIcon AppStyle::attachIcon()
{
    QPixmap pm(48, 48);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.translate(24, 24);
    p.rotate(45);
    p.setPen(QPen(Theme::colors().onSurfaceVariant, 3.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    // Trois branches emboîtées : extérieure, intérieure, centrale
    QPainterPath clip;
    clip.moveTo(6, 12);
    clip.lineTo(6, -12);
    clip.arcTo(QRectF(-6, -18, 12, 12), 0, 180);
    clip.lineTo(-6, 14);
    clip.arcTo(QRectF(-9, 8, 18, 14), 180, 180);
    clip.lineTo(9, -6);
    p.drawPath(clip);
    p.drawLine(QPointF(0, -10), QPointF(0, 10));
    return QIcon(pm);
}

// Icône « envoyer » (avion en papier Material), de la couleur du texte sur le bouton principal
QIcon AppStyle::sendIcon()
{
    QPixmap pm(48, 48);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(2, 2);
    p.translate(1, 0);
    QPainterPath path;
    path.moveTo(2, 21);
    path.lineTo(23, 12);
    path.lineTo(2, 3);
    path.lineTo(2, 10);
    path.lineTo(17, 12);
    path.lineTo(2, 14);
    path.closeSubpath();
    p.fillPath(path, Theme::colors().onPrimary);
    p.end();
    // Bouton désactivé (rien à envoyer) : blanc sur gris en clair, gris clair sur gris foncé en sombre
    QPixmap disabled(48, 48);
    disabled.fill(Qt::transparent);
    QPainter d(&disabled);
    d.setRenderHint(QPainter::Antialiasing);
    d.scale(2, 2);
    d.translate(1, 0);
    d.fillPath(path, Theme::dark() ? Theme::colors().muted : QColor(Qt::white));
    d.end();
    QIcon icon(pm);
    icon.addPixmap(disabled, QIcon::Disabled);
    return icon;
}

// Icône « ⋮ »
QIcon AppStyle::moreIcon()
{
    QPixmap pm(48, 48);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(Theme::colors().onSurfaceVariant);
    for (int i = 0; i < 3; ++i)
        p.drawEllipse(QPointF(24, 12 + i * 12), 4, 4);
    return QIcon(pm);
}

// Icône « ☰ » : trois traits arrondis, de la couleur du « ⋮ »
QIcon AppStyle::sidebarIcon()
{
    QPixmap pm(48, 48);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(Theme::colors().onSurfaceVariant, 4, Qt::SolidLine, Qt::RoundCap));
    for (int i = 0; i < 3; ++i)
        p.drawLine(QPointF(10, 13 + i * 11), QPointF(38, 13 + i * 11));
    return QIcon(pm);
}

// Icône « ← » : trait et pointe arrondis, de la couleur du « ⋮ »
QIcon AppStyle::backIcon()
{
    QPixmap pm(48, 48);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(Theme::colors().onSurfaceVariant, 4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawLine(QPointF(11, 24), QPointF(37, 24));
    const QPointF head[] = {QPointF(22, 13), QPointF(11, 24), QPointF(22, 35)};
    p.drawPolyline(head, 3);
    return QIcon(pm);
}

// Icône « + » : deux traits arrondis, de la couleur du « ⋮ » (le « ＋ » des polices est minuscule sous macOS)
QIcon AppStyle::addIcon()
{
    QPixmap pm(48, 48);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(Theme::colors().onSurfaceVariant, 4, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(QPointF(24, 11), QPointF(24, 37));
    p.drawLine(QPointF(11, 24), QPointF(37, 24));
    return QIcon(pm);
}
