#pragma once
#include "go.h"

#include <QWidget>

// Goban (cf. go.h) : la position d'une partie, le dernier coup marqué, les coordonnées autour. À notre tour, la
// pierre suit la souris là où le coup est permis, et un clic la pose (pointClicked : à la fenêtre de le publier).
// Clavier : flèches pour déplacer le curseur, Entrée ou Espace pour jouer.
// Décompte : les pierres mortes sont estompées et barrées, chaque zone porte un petit carré de sa couleur ; en mode
// marquage, un clic sur une pierre marque (ou démarque) tout son groupe.
class GoView : public QWidget
{
    Q_OBJECT
public:
    explicit GoView(QWidget *parent = nullptr);

    void setGame(const Go::Game &game);
    const Go::Game &game() const { return m_game; }
    void setInteractive(bool interactive); // à nous de jouer
    bool interactive() const { return m_interactive; }
    void setCounting(bool counting);      // zones et pierres mortes affichées
    void setMarking(bool marking);        // un clic marque un groupe mort
    void setDead(const QSet<int> &dead);
    QSet<int> dead() const { return m_dead; }

    QPointF pointCenter(int point) const; // pour les tests (clics)

    QSize sizeHint() const override { return {440, 440}; }
    QSize minimumSizeHint() const override { return {260, 260}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int w) const override { return w; }

signals:
    void pointClicked(int point); // coup permis, à notre tour
    void deadChanged();           // marquage changé par un clic

protected:
    void paintEvent(QPaintEvent *) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    void leaveEvent(QEvent *) override;
    void keyPressEvent(QKeyEvent *e) override;

private:
    qreal step() const;     // écart entre deux lignes
    QPointF origin() const; // intersection en haut à gauche
    int pointAt(const QPointF &pos) const; // -1 : trop loin d'une intersection
    bool playable(int point) const;
    void toggleDead(int point); // tout le groupe

    Go::Game m_game;
    bool m_interactive = false;
    bool m_counting = false, m_marking = false;
    QSet<int> m_dead;
    int m_hover = -1;
};
