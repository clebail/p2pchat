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
        {"onPrimary", c.onPrimary}, {"error", c.error},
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
                      min-height: 40px; padding: 0 28px; font-weight: 600; }
QPushButton#primary:hover { background: @primaryHover; }
QPushButton#tonal { background: @primaryContainer; color: @onPrimaryContainer; border: none; border-radius: 20px;
                    min-height: 40px; padding: 0 28px; font-weight: 600; }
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
QScrollBar:horizontal { background: transparent; height: 8px; margin: 2px; }
QScrollBar::handle:horizontal { background: @outline; border-radius: 4px; min-width: 30px; }
QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
QToolTip { background: @surfaceContainer; color: @onSurface; border: 1px solid @outlineVariant; border-radius: 6px;
           padding: 2px 6px; }
/* Pas d'icônes dans les boutons standard (KDE en met : croix rouge sur « Fermer ») */
QDialogButtonBox { dialogbuttonbox-buttons-have-icons: 0; }

/* Dialogues (y compris messages et saisies) : mêmes surfaces, champs et boutons que la fenêtre. Limité à QDialog :
   la fenêtre principale garde ses règles nommées, qui l'emportent de toute façon (sélecteurs par nom). Un arrondi
   ne doit pas dépasser la demi-hauteur : Qt l'ignorerait (coins carrés) */
QDialog { background: @surface; }
QDialog QLabel { color: @onSurface; }
QDialog QLineEdit, QDialog QPlainTextEdit, QDialog QTextEdit, QDialog QSpinBox {
    background: @surfaceContainer; color: @onSurface; border: 1px solid @outlineVariant; border-radius: 8px;
    padding: 6px 10px; selection-background-color: @primaryContainer; selection-color: @onPrimaryContainer; }
QDialog QLineEdit { min-height: 22px; }
QDialog QLineEdit:focus, QDialog QPlainTextEdit:focus, QDialog QTextEdit:focus, QDialog QSpinBox:focus {
    border-color: @primary; }
QDialog QLineEdit:disabled, QDialog QPlainTextEdit:disabled, QDialog QTextEdit:disabled { color: @disabled; }
QDialog QTextBrowser { background: transparent; border: none; padding: 0; }
QDialog QComboBox { background: @surfaceContainer; color: @onSurface; border: 1px solid @outlineVariant;
                    border-radius: 8px; padding: 6px 10px; min-height: 22px; }
QDialog QComboBox:focus { border-color: @primary; }
QDialog QComboBox::drop-down { border: none; width: 24px; }
QDialog QComboBox QAbstractItemView { background: @surfaceContainer; color: @onSurface; border: 1px solid @outlineVariant;
                                      selection-background-color: @pressed; selection-color: @onSurface; outline: none; }
QDialog QPushButton { background: transparent; color: @primary; border: 1px solid @outline; border-radius: 18px;
                      min-height: 34px; padding: 0 18px; font-weight: 600; }
QDialog QPushButton:hover { background: @hover; }
QDialog QPushButton:pressed { background: @pressed; }
QDialog QPushButton:default { background: @primary; color: @onPrimary; border-color: @primary; }
QDialog QPushButton:default:hover { background: @primaryHover; border-color: @primaryHover; }
QDialog QPushButton:disabled { color: @disabled; border-color: @outlineVariant; background: transparent; }
QDialog QPushButton:default:disabled { background: @disabledContainer; border-color: @disabledContainer; color: @surface; }
QDialog QToolButton { border: none; border-radius: 14px; padding: 4px 10px; color: @primary; background: transparent;
                      font-weight: 600; }
QDialog QToolButton:hover { background: @hover; }
QDialog QToolButton:checked { background: @primaryContainer; color: @onPrimaryContainer; }
QDialog QToolButton:disabled { color: @disabled; }
QDialog QPushButton#remove { color: @error; }
QDialog QCheckBox, QDialog QRadioButton { color: @onSurface; spacing: 8px; }
QDialog QCheckBox:disabled, QDialog QRadioButton:disabled { color: @disabled; }
QDialog QListWidget, QDialog QTreeWidget, QDialog QTableWidget, QDialog QListView {
    background: @surface; color: @onSurface; border: 1px solid @outlineVariant; border-radius: 12px; padding: 4px;
    outline: none; }
QDialog QListWidget::item, QDialog QTreeWidget::item { padding: 6px 8px; border-radius: 8px; }
QDialog QListWidget::item:hover:!selected, QDialog QTreeWidget::item:hover:!selected { background: @hover; }
QDialog QListWidget::item:selected, QDialog QTreeWidget::item:selected, QDialog QTableWidget::item:selected {
    background: @primaryContainer; color: @onPrimaryContainer; }
QDialog QHeaderView::section { background: @surface; color: @muted; border: none;
                               border-bottom: 1px solid @outlineVariant; padding: 6px 8px; font-weight: 600; }
QDialog QTableWidget { gridline-color: @outlineVariant; }
QDialog QTableCornerButton::section { background: @surface; border: none; }
QDialog QTabWidget::pane { border: none; border-top: 1px solid @outlineVariant; }
QDialog QTabBar::tab { background: transparent; color: @muted; padding: 8px 16px; border: none;
                       border-bottom: 2px solid transparent; }
QDialog QTabBar::tab:selected { color: @primary; border-bottom-color: @primary; }
QDialog QTabBar::tab:hover:!selected { color: @onSurface; }
QDialog QGroupBox { color: @onSurface; font-weight: 600; border: none; margin-top: 12px; }
QDialog QGroupBox::title { subcontrol-origin: margin; left: 0; padding: 0; }
QDialog QProgressBar { background: @outlineVariant; border: none; border-radius: 3px; max-height: 6px;
                       color: transparent; }
QDialog QProgressBar::chunk { background: @primary; border-radius: 3px; }
QDialog QSplitter::handle { background: @outlineVariant; }
QDialog QSplitter::handle:horizontal { width: 1px; }
QDialog QSplitter::handle:vertical { height: 1px; }
QDialog QScrollArea { background: transparent; border: none; }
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
