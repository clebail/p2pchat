#pragma once
#include "chatmodel.h"
#include "theme.h"

#include <QColor>
#include <QFont>
#include <QIcon>
#include <QPainterPath>

class QTextLayout;

// Apparence de la conversation (Material 3, clair ou sombre) : couleurs, dimensions, polices et mise en page
// du texte des bulles. Partagé par le délégué de dessin, la vue et la barre de survol.
namespace ChatStyle {

// Couleurs du thème (cf. theme.h), lues à chaque dessin : la conversation suit le passage au mode sombre
inline QColor MineBubble() { return Theme::colors().mineBubble; }
inline QColor MineText() { return Theme::colors().mineText; }
inline QColor OtherBubble() { return Theme::colors().otherBubble; }
inline QColor OtherText() { return Theme::colors().otherText; }
inline QColor MentionBubble() { return Theme::colors().mentionBubble; } // message qui nous mentionne
inline QColor MentionText() { return Theme::colors().link; }            // « @pseudo »
inline QColor LinkText() { return Theme::colors().link; }
inline QColor SearchHighlight() { return Theme::colors().searchHighlight; }
inline QColor MarkerColor() { return Theme::colors().marker; } // « Nouveaux messages »
inline QColor Muted() { return Theme::colors().muted; }

constexpr int Side = 14;        // marge latérale
constexpr int Avatar = 32;      // diamètre de l'avatar
constexpr int AvatarGap = 8;
constexpr int PadH = 14, PadV = 9;
constexpr int RBig = 20, RSmall = 5;
constexpr int GroupGapSec = 5 * 60;
// Citation (réponse) : encadré en haut de la bulle
constexpr int QuoteMargin = 8, QuoteGap = 6, QuotePadL = 11, QuotePadR = 8, QuotePadV = 5;
// Image : marge dans la bulle, taille d'affichage maximale, arrondi
constexpr int ImageMargin = 4, ImageMaxSide = 300, ImageRadius = 16;
// Pastilles de réaction sous la bulle
constexpr int ReactGap = 4, ReactPadH = 8, ReactSpacing = 4;
// Fichier joint : carte dans la bulle
constexpr int FileMargin = 6, FileCardH = 60, FileCardMinW = 220;

#if defined(Q_OS_LINUX) || defined(Q_OS_FREEBSD)
constexpr qreal EmojiBoost = 1.3; // émojis seuls un peu plus gros : Noto Color Emoji paraît petite
#else
constexpr qreal EmojiBoost = 1.0;
#endif

// La police donnée, avec sous Android « Noto Sans Symbols » en secours : ⌫ ✕ ▾ ✘ n'existent que là, et Qt ne va pas
// l'y chercher de lui-même (carrés vides). Sans effet ailleurs.
QFont withSymbols(QFont font);
QFont messageFont();
QFont smallFont(bool bold = false);
QFont reactionFont();
// Police d'émojis en couleur seule : sous Linux, fontconfig choisit sinon parfois une police monochrome
// (Symbola). Jamais pour du texte ordinaire : elle a aussi des chiffres et des espaces, très larges.
QFont emojiFont(const QFont &base, qreal scale = 1.0);
QFont pillEmojiFont();
// Émoji en icône (menu des jeux, fenêtre d'un jeu) : grand et net à toutes les tailles d'icône
QIcon emojiIcon(const QString &emoji);
// Texte ordinaire en HTML, émojis en police couleur : en Qt 5, un émoji trouvé par substitution de police est
// dessiné comme un masque (rectangle plein de la couleur du texte). Pour un QLabel en Qt::RichText.
QString emojiHtml(const QString &plain);

// Pastille de réaction : l'émoji (police en couleur) puis le nombre (police ordinaire)
QString reactionCount(const ChatEntry::Reaction &r);
int reactionPillHeight();
qreal reactionTextWidth(const ChatEntry::Reaction &r);

// Mise en page du texte avec retour à la ligne (y compris dans les mots trop longs) ; renvoie la hauteur
qreal layoutText(QTextLayout &tl, int maxWidth, qreal *usedWidth);
// Texte d'un message : émojis, code, liens, mentions, occurrences recherchées, accents graves masqués
void prepareMessageLayout(QTextLayout &tl, const ChatEntry &e, const QString &searchTerm = {});
QPainterPath roundedPath(const QRectF &r, qreal tl, qreal tr, qreal br, qreal bl);
QString dayLabel(const QDate &d);
// Messages consécutifs du même auteur, à moins de GroupGapSec : une seule bulle visuelle
bool sameGroup(const ChatEntry &a, const ChatEntry &b);

} // namespace ChatStyle
