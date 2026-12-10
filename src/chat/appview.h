#pragma once
#include <QColor>
#include <QHash>
#include <QImage>
#include <QJsonObject>
#include <QLineF>
#include <QPolygonF>
#include <QList>
#include <QTimer>
#include <QWidget>

// Le dessin d'un jeu en paquet (cf. APP_GUIDE.md, « Scenes ») : une scène, simple donnée JSON rendue par le
// jeu, mise à l'échelle du widget sans déformation et centrée.
//   {"size": [largeur, hauteur], "background": couleur, "items": [élément, …]}
//   élément : {"rect": [x, y, l, h], "radius", "fill", "stroke", "width", "text", "textColor", "textSize", "bold"}
//             {"circle": [cx, cy, r], "fill", "stroke", "width", "gradient": [centre, bord]} (relief : dégradé
//             radial éclairé d'en haut à gauche)
//             {"line": [x1, y1, x2, y2], "stroke", "width", "round"}
//             {"path": [[x, y], …], "stroke", "width", "round"} (trait brisé ; round : bouts et angles arrondis)
//             {"text": "…", "at": [x, y] (centre), "size", "color", "bold"}
//             {"image": nom, "rect": [x, y, l, h], "source": [x, y, l, h] (en pixels de l'image, facultatif : toute
//             l'image)} : une image PNG des ressources du paquet (setAssets), MaxImageSide pixels de côté et
//             MaxImageBytes au plus, décodée une fois ; un découpage d'une planche de sprites
//             "id" (rect, circle, image) : l'élément répond aux clics (itemClicked), et au passage du pointeur bouton
//             enfoncé (itemDragged, une fois par élément), et au clic droit (itemFlagged) ; le dernier dessiné
//             l'emporte
//   pour tous : "opacity" (0 à 1), "dash" (trait en pointillés), "hoverOnly" (dessiné seulement sous le pointeur :
//   la pierre fantôme d'un coup possible)
// Couleurs : "#rrggbb", "#aarrggbb", ou un nom de la palette de l'application (palette()). Unités logiques : celles
// de "size".
// Texte toujours brut. Une scène illisible ou démesurée (plus de MaxItems éléments) n'est pas dessinée.
// Écran tactile (TouchMode) : un appui long (LongPressMs, sans quitter l'élément) vaut un clic droit ; le clic part
// donc au relâchement (ou dès que le doigt glisse sur un autre élément), plus à l'appui. Deux doigts : zoom (jusqu'à
// MaxZoom) et déplacement de la scène, sans rien envoyer au jeu ; un doigt joue. Souris : Ctrl + molette (ou le
// pincement d'un pavé tactile) zoome autour du pointeur, la molette déplace la scène zoomée (Maj : de côté) ; le
// glisser reste au jeu. Zoom oublié quand la taille de la scène change (autre niveau). Scène avec "swipe": true : un doigt qui glisse (SwipePx au moins) vaut une flèche du
// clavier dans sa direction (un pas de Cocoban), au lieu d'un trait.
// Clavier : keyPressed("Enter" | "Backspace" | "ArrowLeft"… , texte tapé) ; Échap reste à la fenêtre.
class QTouchEvent;

class AppView : public QWidget
{
    Q_OBJECT
public:
    static constexpr int MaxItems = 5000;
    static constexpr int MaxImageSide = 1024, MaxImageBytes = 512 * 1024;
    static constexpr int LongPressMs = 500;
    static constexpr qreal MaxZoom = 4;
    static constexpr int SwipePx = 30;

    explicit AppView(QWidget *parent = nullptr);

    void setScene(const QJsonObject &scene);
    void setAssets(const QHash<QString, QByteArray> &assets); // les ressources du paquet (images)
    QImage image(const QString &name) const; // décodée (nulle : absente, pas un PNG, trop grande)
    QJsonObject scene() const { return m_scene; }
    // Centre (en pixels du widget) d'un élément cliquable : pour les tests ; nul s'il n'existe pas
    QPointF itemCenter(const QString &id) const;
    static QColor color(const QString &name); // palette, ou "#rrggbb" ; invalide si inconnue

    qreal zoom() const { return m_zoom; }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return {200, 200}; }

signals:
    void itemClicked(const QString &id);
    void itemDragged(const QString &id); // bouton gauche enfoncé, entré sur un autre élément
    void itemFlagged(const QString &id); // clic droit
    void keyPressed(const QString &key, const QString &text);

protected:
    bool event(QEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void leaveEvent(QEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;

private:
    // Un élément de la scène, lu une fois (setScene) : dessiné et testé aux clics sans relire le JSON
    struct Item
    {
        enum Shape { Rect, Circle, Line, Path, Text, Image } shape = Rect;
        QRectF rect; // Rect, Image ; Circle : carré englobant ; Text : son centre (taille nulle)
        QRectF source;          // Image : la partie de l'image (vide : toute)
        QLineF line;            // Line
        QPolygonF points;       // Path
        qreal radius = 0, width = 1, textSize = 0;
        QColor fill, stroke, textColor, gradientEdge; // gradientEdge valide : dégradé de fill à lui
        qreal opacity = 1;
        bool dash = false, hoverOnly = false;
        QString text, id;
        bool bold = false, round = false;
    };
    QString itemAt(const QPointF &pos) const; // id de l'élément cliquable sous ce point (pixels)
    QTransform fitTransform() const; // unités logiques -> pixels, la scène entière dans le widget
    QTransform transform() const;    // le même, zoom compris
    // Souris, ou un seul doigt (TouchMode)
    void pressAt(const QPointF &pos);
    void moveAt(const QPointF &pos, bool pressed);
    void releaseAt(const QPointF &pos);
    void touch(QTouchEvent *e);
    void clampPan(); // la scène zoomée couvre le widget : pas de bord vide au-delà
    void zoomAt(const QPointF &pos, qreal zoom); // le point de la scène sous pos (pixels) y reste

    QJsonObject m_scene;
    QSizeF m_size;
    QList<Item> m_items;
    QString m_dragged; // dernier élément passé, bouton enfoncé
    QString m_hovered; // élément sous le pointeur (cf. hoverOnly)
    QString m_pending; // écran tactile : élément appuyé, clic pas encore parti (appui long possible)
    bool m_flagged = false; // écran tactile : appui long fait, rien d'autre jusqu'au relâchement
    bool m_swipeScene = false; // "swipe" : glisser vaut une flèche
    bool m_tracking = false;   // doigt posé sur une scène "swipe"
    bool m_swiping = false;    // … et il a glissé : ni clic ni appui long
    QPointF m_pressPos;
    QTimer m_longPress;
    qreal m_zoom = 1;
    QPointF m_pan; // décalage de la scène zoomée, en pixels
    bool m_pinching = false; // deux doigts posés depuis le dernier toucher (fini quand tous sont levés)
    qreal m_pinchDistance = 0, m_pinchZoom = 1;
    QPointF m_pinchAnchor; // point de la scène (pixels, sans zoom) sous le centre des deux doigts
    QHash<QString, QByteArray> m_assets;
    mutable QHash<QString, QImage> m_images; // décodées à la première demande (nulle : refusée)
};
