#pragma once
#include "dailyboard.h"
#include "package.h"
#include "script.h"

#include <QJsonValue>

#include <memory>

namespace Apps {

// Les règles d'un jeu du jour écrites en paquet (cf. package.h, dailyboard.h) :
//   day(jour, ctx)              -> données du jour (le mot, la grille…), pures : calculées hors du fil de
//                                  l'interface, dans un moteur à part
//   check(données, contenu, ctx) -> {solved, rank, ms} si le résultat publié est valable, sinon null
// ctx.seed : l'identifiant de la conversation (la partie du jour en dépend) ; ctx.lang : « fr » ou « en » (textes).
// Facultatif, pour la conversation (cf. call) :
//   announce({solved, rank, ms, time, me, name}, ctx) -> la ligne du fil pour un résultat valable (time : le chrono
//                                                     écrit par l'application, name : le joueur, me : nous)
class ScriptRules : public Daily::Rules
{
public:
    static constexpr int DayBudgetMs = 20000; // day : calcul lourd, hors du fil de l'interface (la grille de Haze)

    ScriptRules(Package package, const QString &groupId);
    ~ScriptRules() override;

    QString game() const override { return m_package.id; }
    bool ready(const QDate &dayUtc) const override { return m_days.contains(dayUtc); }
    std::any compute(const QDate &dayUtc, Stop *stop) const override; // QJsonValue (null : échec ou arrêt)
    void install(const QDate &dayUtc, const std::any &data) override;
    std::optional<Daily::Score> check(const QDate &dayUtc, const QString &payload) override;

    QJsonValue dayData(const QDate &dayUtc); // calculées ici si elles ne sont pas prêtes
    const Package &package() const { return m_package; }
    // Une autre fonction du paquet, dans le fil de l'interface ; nullopt : absente, ou en erreur (cf. error)
    std::optional<QJsonValue> call(const QString &function, const QJsonArray &args);
    QString error() const { return m_error; } // dernière erreur du jeu

private:
    void prepare(Script &script) const;
    Script *script(); // celui du fil de l'interface (nullptr : le jeu ne se charge pas, cf. error)

    Package m_package;
    QString m_groupId;
    QHash<QDate, QJsonValue> m_days;
    std::unique_ptr<Script> m_script; // fil de l'interface : check, dayData
    bool m_broken = false;            // le jeu ne se charge pas
    QString m_error;
};

} // namespace Apps
