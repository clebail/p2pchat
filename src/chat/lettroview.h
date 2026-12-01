#pragma once
#include "lettro.h"

#include <QWidget>

#include <functional>

// Lettro (cf. lettro.h) : la grille des essais, et un clavier AZERTY à l'écran dont les touches prennent la couleur
// des lettres déjà essayées. On tape au clavier physique (accents ignorés) ou à la souris ; Entrée valide l'essai,
// Retour arrière efface.
class LettroView : public QWidget
{
    Q_OBJECT
public:
    using Validator = std::function<bool(const QString &guess)>; // mot connu ? (normalisé)

    explicit LettroView(QWidget *parent = nullptr);

    void setWord(const QString &word); // efface les essais
    void setValidator(const Validator &validator) { m_validator = validator; }
    void setGuesses(const QStringList &guesses); // partie déjà jouée
    void setReadOnly(bool readOnly) { m_readOnly = readOnly; }
    QStringList guesses() const { return m_guesses; }
    QString current() const { return m_current; }
    bool finishedGame() const; // trouvé, ou six essais

    // Saisie (clavier, souris, tests)
    void type(QChar letter);
    void erase();
    void submit();

    QSize sizeHint() const override { return {380, 560}; }
    QSize minimumSizeHint() const override { return {280, 420}; }

signals:
    void rejected(const QString &reason); // essai refusé : trop court, mot inconnu
    void accepted();                      // essai ajouté
    void finished(bool solved);           // trouvé, ou six essais manqués

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;

private:
    struct Key
    {
        QString label;
        QRectF rect;
        int code = 0; // lettre, Qt::Key_Return ou Qt::Key_Backspace
    };
    QList<Key> keys() const;      // disposition, selon la taille du widget
    qreal gridHeight() const;

    QString m_word;
    QStringList m_guesses;
    QString m_current;
    Validator m_validator;
    bool m_readOnly = false;
};
