#pragma once
#include "package.h"

#include <QHash>
#include <QList>
#include <QObject>
#include <QSet>
#include <QStringList>

#include <functional>
#include <memory>

class GroupNode;
class GroupStore;
namespace Apps {
class Table;
struct Event;
}

// Obtenir une app que d'autres membres utilisent (cf. APP_GUIDE.md, « Packing and sharing ») : chaque enregistrement
// d'une app installée cite sa version (les 16 premiers chiffres de son empreinte, cf. packageapp.h) ; un membre qui
// ne l'a pas la voit dans missing(), la demande (request), et un membre qui a cette version répond tout seul : il
// joint son fichier .p2papp à la conversation (cf. setFileSource), puis publie l'offre qui le cite. Le fichier a le
// même identifiant chez tous (SHA-256 de son contenu) ; l'installation reste celle d'un fichier reçu (vérifiée,
// montrée).
// Enregistrements de la plateforme, sous l'identifiant réservé Apps::Package::PlatformId :
//   {"gm": "apps", "rd": <app>, "k": "request", "d": <version>}
//   {"gm": "apps", "rd": <app>, "k": "offer",   "d": "<version>;<identifiant du fichier>"}
class AppSharing : public QObject
{
    Q_OBJECT
public:
    static constexpr int TagLength = 16;
    // Délai avant de répondre à une demande, tiré entre les deux : si plusieurs membres ont l'app, le premier répond
    // et les autres voient son offre
    static constexpr int MinAnswerDelayMs = 1000, MaxAnswerDelayMs = 8000;

    struct Missing
    {
        QString app, version;  // identifiant, 16 chiffres d'empreinte
        QStringList players;   // qui l'utilise (joueurs), le plus récent d'abord
        QString fileId;        // l'offre reçue : le fichier à installer ; vide sinon
        bool requested = false; // demandée par nous
    };

    AppSharing(GroupNode &node, GroupStore &store, QObject *parent = nullptr);
    ~AppSharing() override;

    void setInstalled(const QList<Apps::Package> &packages); // ceux de ce poste, toutes sortes
    QList<Missing> missing() const;                           // les plus récemment utilisées d'abord, sans les ignorées
    bool request(const QString &app, const QString &version); // false : pas de réseau
    bool offer(const QString &app, const QString &version, const QString &fileId);
    void dismiss(const QString &app, const QString &version); // ne plus la proposer sur ce poste
    QString offeredFile(const QString &app, const QString &version) const; // vide : pas d'offre

    // Le fichier .p2papp d'une app installée, prêt à joindre, et la légende de son message ; chemin vide : rien à
    // joindre. Sans source, aucune réponse aux demandes
    struct File
    {
        QString path, caption;
    };
    void setFileSource(const std::function<File(const QString &app)> &source) { m_fileSource = source; }
    void setAnswerDelay(int minMs, int maxMs); // tests

signals:
    void changed(); // missing() a pu changer

private:
    void onRequest(const QString &app, const QString &version);
    void answer(const QString &app, const QString &version); // joindre le fichier, puis l'offre
    void scheduleAnswers(); // les demandes sans réponse que nous savons servir
    bool installedVersion(const QString &app, const QString &version) const;
    QSet<QString> dismissed() const;

    GroupNode &m_node;
    GroupStore &m_store;
    std::unique_ptr<Apps::Table> m_table;
    QHash<QString, QString> m_installed; // app -> sa version installée
    QSet<QString> m_scheduled;           // "app:version" : réponse prévue
    int m_minDelay = MinAnswerDelayMs, m_maxDelay = MaxAnswerDelayMs;
    std::function<File(const QString &app)> m_fileSource;
};
