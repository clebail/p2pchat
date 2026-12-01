#pragma once
#include "dailydialog.h"

#include <memory>

class LettroView;
class QLabel;
class SpellChecker;

// Le Lettro du jour d'une conversation (cf. dailydialog.h pour le chrono, les résultats et la série).
// Essais : ceux de la liste, sinon ceux que connaît le dictionnaire français s'il est installé (accents ignorés) ;
// sans dictionnaire, tout mot de 5 lettres. Le mot est montré une fois la partie finie.
class LettroDialog : public DailyDialog
{
    Q_OBJECT
public:
    explicit LettroDialog(Conversation &conversation, QWidget *parent = nullptr);
    ~LettroDialog() override;

    // Le mot est-il connu du dictionnaire (normalisé, sans accent) ? Vrai sans dictionnaire.
    static bool known(const SpellChecker *spell, const QString &guess);

protected:
    void start() override;
    void showPlayed(const QString &payload) override;
    QString scoreText(const Daily::Score &score) const override;

private:
    void reveal(); // le mot, une fois la partie finie

    LettroView *m_view;
    QLabel *m_hint;
    std::unique_ptr<SpellChecker> m_spell;
};
