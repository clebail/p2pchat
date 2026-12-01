#pragma once
#include "haze.h"

#include <QWidget>

// Grille de Haze (cf. haze.h) : on trace le chemin à la souris (ou au clavier), case voisine après case voisine.
//   - on part du 1 ; glisser vers une case voisine libre l'ajoute, revenir sur l'avant-dernière l'efface ;
//   - un clic sur une case du chemin le raccourcit jusqu'à elle ;
//   - clavier : flèches pour avancer (ou reculer), Retour arrière pour effacer la dernière case.
// Le chemin n'est pas contraint pendant le tracé (numéros dans le désordre permis) : seule la fin est vérifiée.
class HazeView : public QWidget
{
    Q_OBJECT
public:
    explicit HazeView(QWidget *parent = nullptr);

    void setPuzzle(const Haze::Puzzle &puzzle); // efface le chemin
    void setPath(const QVector<int> &path);     // chemin déjà joué (lecture seule si readOnly)
    QVector<int> path() const { return m_path; }
    void setReadOnly(bool readOnly);
    void clearPath();

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int w) const override { return w; }

signals:
    void pathChanged();
    void solved(); // le chemin passe par toutes les cases et résout la grille

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;

private:
    QRectF board() const; // carré de la grille, centré
    QRectF cellRect(int cell) const;
    int cellAt(const QPointF &pos) const; // -1 : hors de la grille
    void enter(int cell);                 // la souris (ou le clavier) arrive sur cette case
    void changed();

    Haze::Puzzle m_puzzle;
    QVector<int> m_path;
    bool m_readOnly = false;
    bool m_solved = false;
};
