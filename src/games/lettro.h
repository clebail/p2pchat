#pragma once
#include "dailyboard.h"

#include <QStringList>
#include <QVector>

// Lettro, le mot du jour : un mot de 5 lettres à trouver en 6 essais au plus. Après chaque essai, chaque lettre est
// marquée : bien placée, présente ailleurs dans le mot, ou absente. Accents ignorés (« école » se tape ECOLE).
//
// Le mot du jour est tiré de la liste (cf. lettrowords.cpp) selon la date (UTC) et la conversation : chaque
// conversation parcourt toute la liste dans son propre ordre, sans répétition (804 mots : plus de deux ans).
//
// Résultat publié (jeu du jour, cf. dailyboard.h) : "d":"<ms>;<essai>,<essai>,…". Chacun le vérifie : les essais
// mènent bien au mot (trouvé au dernier, pas avant), ou ce sont six essais manqués. Les autres membres ne voient que
// les couleurs tant qu'ils n'ont pas fini (cf. l'interface).
namespace Lettro {

constexpr char GameName[] = "lettro";
constexpr int Length = 5;
constexpr int MaxGuesses = 6;

enum class Mark { Absent, Present, Correct };

const char *wordList();      // les mots, séparés par des espaces (cf. lettrowords.cpp)
const QStringList &words();  // la même, découpée
// Saisie ramenée à la forme des mots : majuscules sans accent (Œ → OE…) ; vide si ce n'est pas 5 lettres A–Z
QString normalize(const QString &typed);
// Mot du jour d'une conversation
QString wordOf(const QString &groupId, const QDate &dayUtc);
// Marques d'un essai (normalisé) face au mot : les lettres en double ne sont marquées que tant qu'il en reste
QVector<Mark> mark(const QString &guess, const QString &word);

QString encodeResult(const QStringList &guesses, qint64 ms);
bool decodeResult(const QString &payload, QStringList *guesses, qint64 *ms);

class Rules : public Daily::Rules
{
public:
    explicit Rules(const QString &groupId) : m_groupId(groupId) {}

    QString game() const override { return QString::fromLatin1(GameName); }
    bool ready(const QDate &) const override { return true; } // rien de lourd à calculer
    std::any compute(const QDate &) const override { return {}; }
    void install(const QDate &, const std::any &) override {}
    // Trouvé en n essais : rang n ; six essais manqués : pas trouvé
    std::optional<Daily::Score> check(const QDate &dayUtc, const QString &payload) override;

    QString word(const QDate &dayUtc) const { return wordOf(m_groupId, dayUtc); }

private:
    QString m_groupId;
};

} // namespace Lettro
