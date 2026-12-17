#pragma once
#include <QHash>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

#include <functional>
#include <memory>
#include <mutex>
#include <optional>

class QJSEngine;

namespace Apps {

class ScriptHost;
struct Package;

// Arrêt demandé depuis un autre fil (cf. Script::setStop) : l'appel en cours est interrompu sur-le-champ, les suivants
// échouent sans commencer. Pour un calcul qu'on n'attend plus (fenêtre fermée, jeu désinstallé…).
class Stop
{
public:
    void request();
    bool requested() const;

private:
    friend class Script;
    bool attach(QJSEngine *engine); // false : déjà demandé
    void detach();

    mutable std::mutex m_mutex;
    QJSEngine *m_engine = nullptr; // celui qui calcule en ce moment
    bool m_requested = false;
};

// Le code JavaScript d'un jeu (cf. APP_PLATFORM.md, « The sandbox »), dans un bac à sable :
//   - rien que le langage : ni réseau, ni fichiers, ni minuteurs, ni rien de l'application (un QJSEngine nu) ; ni
//     eval, Function, Proxy ou Reflect : le moteur a des récursions natives qu'il ne surveille pas (cf. APP_PLATFORM.md),
//     qui feraient planter l'application ; une ligne du source a MaxGroups parenthèses ouvrantes au plus ;
//   - déterministe : ni heure (Date), ni hasard (Math.random), ni fonctions de Math dont le résultat peut varier
//     d'une plateforme à l'autre (sin, exp…), ni fonctions qui dépendent de la langue (localeCompare…) ; un tri
//     stable, identique en Qt 5 et Qt 6 ;
//   - borné : chaque appel est interrompu au-delà de son budget de temps ; résultat de MaxResultBytes au plus ;
//     interrompu aussi, et le jeu arrêté pour de bon, si la mémoire de l'application grandit de plus de
//     MaxMemoryBytes pendant ses appels (croissance gardée d'un appel à l'autre comprise) ; une seule allocation
//     (repeat, padStart, padEnd, ArrayBuffer, tableaux typés) de MaxAllocationBytes au plus, sans quoi elle
//     arriverait avant que le fil de garde ne la voie. D'autres allocations d'un coup restent possibles
//     (join d'un tableau creux…) : seul un processus à part les bornerait toutes.
//     Tout ce que l'application fait dans le moteur est surveillé, chargement compris : les fonctions de « app » sont
//     relues une fois dans un objet figé, et le contexte comme les arguments ne passent jamais par un setter que le
//     jeu aurait posé sur un prototype.
// Le source déclare `const app = { … }` ; call() appelle ses fonctions avec des données JSON, et le contexte en
// dernier argument (ctx : les données de setContext, figées, plus ctx.hash(texte) : SHA-256 en hexadécimal,
// ctx.asset(nom) : le texte d'une ressource du paquet, et ctx.isWord(mot) : le mot est-il dans le dictionnaire de
// l'interface ? pour la saisie seulement, jamais pour les règles ; ctx.date(ms) : une date et une heure dans la
// langue de l'application, pour l'affichage seulement). Un objet par fil : un QJSEngine n'est pas partageable.
class Script
{
public:
    static constexpr int DefaultBudgetMs = 1000;
    static constexpr int MaxResultBytes = 1 << 20;
    static constexpr qint64 MaxMemoryBytes = 256LL << 20;
    static constexpr int MaxAllocationBytes = 16 << 20;
    static constexpr int MaxWordLength = 64; // ctx.isWord : au-delà, faux sans demander au correcteur
    // Parenthèses ouvrantes par ligne du source, et dans une expression régulière faite d'un texte : l'analyse d'une
    // expression régulière est récursive (pile C++), un niveau par groupe imbriqué
    static constexpr int MaxGroups = 500;

    Script();
    ~Script();
    Script(const Script &) = delete;
    Script &operator=(const Script &) = delete;

    bool load(const QString &source, const QString &fileName = QStringLiteral("app.js"));
    // Le source d'un paquet ; un paquet signé passe par le disjoncteur (cf. breaker.h) : refusé s'il est désactivé
    bool load(const Package &package);
    // false (et la raison) : une ligne a plus de MaxGroups parenthèses ouvrantes
    static bool checkSource(const QString &source, QString *error = nullptr);
    void setContext(const QJsonObject &data, const QHash<QString, QByteArray> &assets = {});
    void setWordCheck(const std::function<bool(const QString &word)> &check); // ctx.isWord ; sans : toujours vrai
    void setStop(Stop *stop); // il doit nous survivre ; nullptr : plus d'arrêt possible
    bool has(const QString &function) const;
    // nullopt : erreur (cf. error), exception, budget dépassé, résultat trop grand
    std::optional<QJsonValue> call(const QString &function, const QJsonArray &args = {},
                                   int budgetMs = DefaultBudgetMs);
    QString error() const { return m_error; }
    // Mémoire de toute l'application, telle que la mesure la garde (octets ; -1 : inconnue)
    static qint64 processMemory();

private:
    std::optional<QJSValue> guarded(const QJSValue &function, const QJSValueList &args, int budgetMs);
    bool watched(int budgetMs, const std::function<void()> &run); // false : interrompu (cf. error)

    std::unique_ptr<QJSEngine> m_engine;
    ScriptHost *m_host; // enfant du moteur
    QJSValue m_invoke, m_parse, m_stringify, m_makeContext, m_snapshot; // pris avant que le jeu ne les remplace
    QJSValue m_game, m_ctx;
    QString m_error;
    Stop *m_stop = nullptr;
    QString m_owner, m_ownerName; // empreinte et nom du paquet signé chargé (cf. Breaker::Scope) ; vide : aucun
    qint64 m_retained = 0;         // croissance de la mémoire de l'application pendant nos appels, gardée depuis
    bool m_memoryExceeded = false; // limite dépassée : plus aucun appel
};

} // namespace Apps
