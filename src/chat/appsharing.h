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

// Obtenir une app que d'autres membres utilisent (cf. APP_PLATFORM.md, « Distribution ») : chaque enregistrement
// d'une app installée cite sa version (les 16 premiers chiffres de son empreinte, cf. packageapp.h) ; un membre qui
// ne l'a pas la voit dans missing(), la demande (request), et un membre qui a cette version, et s'en est déjà servi
// dans la conversation, répond tout seul : il joint son fichier .p2papp à la conversation (cf. setFileSource), puis
// publie l'offre qui le cite. Le fichier a le même identifiant chez tous (SHA-256 de son contenu) ; l'installation
// reste celle d'un fichier reçu (vérifiée, montrée).
// Une offre n'est qu'une affirmation de son auteur : son fichier n'est retenu que s'il n'est pas trop gros, puis,
// arrivé, s'il est bien un paquet signé de cette app et de cette version (offeredFile). Une offre fausse ne fait donc
// taire personne : un membre qui a l'app répond tant qu'aucune offre ne cite son propre fichier.
// Enregistrements de la plateforme, sous l'identifiant réservé Apps::Package::PlatformId :
//   {"gm": "apps", "rd": <app>, "k": "request", "d": <version>}
//   {"gm": "apps", "rd": <app>, "k": "offer",   "d": "<version>;<identifiant du fichier>"}
class AppSharing : public QObject
{
    Q_OBJECT
public:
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
    // Les plus récemment utilisées d'abord, sans les ignorées. L'historique de jeu n'est relu que s'il a changé
    QList<Missing> missing() const;

    // Le bandeau au-dessus de la saisie (cf. MainWindow::updateAppBar) : la première app qui manque, et où on en est
    struct Bar
    {
        enum State {
            Hidden,    // rien ne manque
            Ask,       // à demander
            Requested, // demandée, personne n'a encore répondu
            Arriving,  // offerte : son fichier n'est pas encore là
            Ready,     // arrivée et vérifiée : à installer
        };
        State state = Hidden;
        QString app, version;
        QStringList players; // qui l'utilise, le plus récent d'abord
        QString name;        // « 💣 Démineur plus » une fois l'archive arrivée et vérifiée ; vide sinon
    };
    Bar bar() const;
    bool request(const QString &app, const QString &version); // false : pas de réseau
    bool offer(const QString &app, const QString &version, const QString &fileId);
    void dismiss(const QString &app, const QString &version); // ne plus la proposer sur ce poste
    // Le fichier à télécharger puis installer : d'abord un fichier arrivé et vérifié, sinon un en cours, sinon un
    // pas encore annoncé ; jamais un trop gros ni un arrivé qui n'est pas cette version de cette app. Vide : rien
    QString offeredFile(const QString &app, const QString &version) const;
    QByteArray offeredArchive(const QString &app, const QString &version) const; // arrivé et vérifié ; vide sinon
    // Auteurs (clés) des autres fichiers offerts et arrivés qui ont exactement le contenu de ce paquet, mais une autre
    // signature : l'un des deux a re-signé le jeu de l'autre, et n'en est pas l'auteur (ses mises à jour, venues de
    // lui, n'avertiraient plus d'un changement d'auteur)
    QList<QByteArray> otherAuthors(const Apps::Package &package) const;
    // Le contenu d'un fichier reçu qui peut être un .p2papp (Package::MaxArchiveBytes au plus) ; vide : pas (encore)
    // là, ou trop gros
    static QByteArray receivedArchive(GroupNode &node, const QString &fileId);

    // Le fichier .p2papp d'une app installée, prêt à joindre, et la légende de son message ; chemin vide : rien à
    // joindre. Sans source, aucune réponse aux demandes
    struct File
    {
        QString path, caption;
    };
    void setFileSource(const std::function<File(const QString &app)> &source) { m_fileSource = source; }
    void setAnswerDelay(int minMs, int maxMs); // tests

signals:
    void changed(); // missing() a pu changer ; une fois pour tout ce qui arrive d'ici au prochain tour de la boucle

private:
    void onRequest(const QString &app, const QString &version);
    void answer(const QString &app, const QString &version); // joindre le fichier, puis l'offre
    void scheduleAnswers(); // les demandes sans réponse que nous savons servir
    bool installedVersion(const QString &app, const QString &version) const;
    bool usedHere(const QString &app, const QString &version) const; // par nous, dans cette conversation
    bool verified(const QString &fileId, const QString &app, const QString &version) const; // fichier arrivé
    const std::optional<Apps::Package> &packageOf(const QString &fileId) const; // fichier arrivé, vérifié une fois
    void notifyChanged();
    bool offered(const QString &fileId) const; // cité par une offre
    QStringList offers(const QString &app, const QString &version) const; // identifiants des fichiers offerts
    QSet<QString> dismissed() const;
    QList<Missing> scanMissing() const; // missing() sans les offres ni nos demandes, depuis l'historique

    GroupNode &m_node;
    GroupStore &m_store;
    std::unique_ptr<Apps::Table> m_table;
    QHash<QString, QString> m_installed; // app -> sa version installée
    QSet<QString> m_scheduled;           // "app:version" : réponse prévue
    mutable QHash<QString, std::optional<Apps::Package>> m_packages; // fichier arrivé -> son paquet (il ne change pas)
    // missing() sans les offres ni nos demandes : refait quand l'historique de jeu, les joueurs, les apps installées
    // ou les ignorées changent
    struct Scan
    {
        quint64 revision = 0, settings = 0;
        QString me;
        bool valid = false;
        QList<Missing> apps; // dans l'ordre de missing()
    };
    mutable Scan m_scan;
    quint64 m_settings = 0; // compte les changements des apps installées, des ignorées et des joueurs
    bool m_changeQueued = false;
    int m_minDelay = MinAnswerDelayMs, m_maxDelay = MaxAnswerDelayMs;
    std::function<File(const QString &app)> m_fileSource;
};
