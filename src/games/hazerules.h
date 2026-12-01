#pragma once
#include "dailyboard.h"
#include "haze.h"

#include <QHash>

// Haze comme jeu du jour (cf. dailyboard.h) : la grille du jour, et la vérification des résultats publiés.
// Résultat : "d":"<ms>;<case>,<case>,…" — le chemin est vérifié sur la grille du jour ; le chrono est déclaré.
namespace Haze {

constexpr char GameName[] = "haze";

QString encodeResult(const QVector<int> &path, qint64 ms);
bool decodeResult(const QString &payload, QVector<int> *path, qint64 *ms);

class Rules : public Daily::Rules
{
public:
    explicit Rules(const QString &groupId) : m_groupId(groupId) {}

    QString game() const override { return QString::fromLatin1(GameName); }
    bool ready(const QDate &dayUtc) const override { return m_puzzles.contains(dayUtc); }
    std::any compute(const QDate &dayUtc) const override; // la grille : de quelques dizaines de ms à 0,5 s
    void install(const QDate &dayUtc, const std::any &data) override;
    std::optional<Daily::Score> check(const QDate &dayUtc, const QString &payload) override;

    const Puzzle &puzzle(const QDate &dayUtc); // calculée ici si elle n'est pas prête

private:
    QString m_groupId;
    QHash<QDate, Puzzle> m_puzzles;
};

// Les règles de Haze d'un tableau (créé avec Haze::Rules)
inline Rules &rulesOf(Daily::Board &board)
{
    return static_cast<Rules &>(board.rules());
}

} // namespace Haze
