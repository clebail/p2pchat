#pragma once
#include <QColor>
#include <QObject>
#include <QString>

// Thème de l'interface (Material 3) : clair ou sombre selon le système (mode sombre de macOS, de Windows, d'Android,
// thème du bureau sous Linux), suivi en direct. Toutes les couleurs de l'interface viennent d'ici : feuille de style,
// dessin de la conversation, icônes dessinées, textes en HTML, palette des jeux.
namespace Theme {

struct Colors
{
    QColor surface;            // fond de la fenêtre, de la conversation
    QColor surfaceContainer;   // colonne des conversations, champ de saisie, menus
    QColor onSurface;          // texte
    QColor onSurfaceVariant;   // icônes, texte secondaire marqué
    QColor muted;              // texte discret : heures, noms, aides
    QColor disabled;           // texte désactivé
    QColor outline;            // bordure marquée
    QColor outlineVariant;     // séparateurs, bordures discrètes
    QColor hover;              // survol
    QColor pressed;            // élément choisi dans un menu, survol d'un fond déjà teinté
    QColor primary, primaryHover, onPrimary;
    QColor primaryContainer, primaryContainerHover, onPrimaryContainer;
    QColor disabledContainer; // bouton principal désactivé
    // Conversation
    QColor mineBubble, mineText, otherBubble, otherText;
    QColor mentionBubble; // message qui nous mentionne
    QColor link;          // liens, « @pseudo », actions d'un clic
    QColor searchHighlight;
    QColor overlay;       // voile sur une bulle : code, citation, carte de fichier
    QColor overlayStrong; // piste de la barre de progression
    // États
    QColor success, warning, pending, error, marker; // marker : « Nouveaux messages »
};

bool dark();
const Colors &colors();
// Force le thème (tests) ; sans appel, celui du système
void setDark(bool dark);

// Émet changed() quand le système passe de clair à sombre ou l'inverse : la fenêtre refait sa feuille de style et
// ses icônes, les vues se redessinent (leurs couleurs sont lues à chaque dessin)
class Notifier : public QObject
{
    Q_OBJECT
public:
    static Notifier *instance();
signals:
    void changed();

private:
    Notifier();
    bool eventFilter(QObject *watched, QEvent *event) override;
    void recheck();
};

// « #rrggbb » : pour une feuille de style ou un texte en HTML (QLabel en Qt::RichText)
QString hex(const QColor &color);

} // namespace Theme
