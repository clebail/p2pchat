#pragma once
#include "folderconfig.h"
#include "folderindex.h"
#include "folderpull.h"
#include "folderscanner.h"

#include <QByteArray>
#include <QFile>
#include <QFileSystemWatcher>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <QThreadPool>
#include <QTimer>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <optional>

// Synchronisation de dossiers entre postes (version 22 du protocole) : ce que les postes s'échangent.
//
// Le moteur ne connaît pas le réseau : un Transport lui dit quels postes sont connectés et envoie ses messages (entre
// nos postes liés, le groupe caché, cf. nodetransport.h). Chaque poste n'annonce que son propre index ; un
// changement fait ailleurs revient dans son index quand il l'a récupéré, avec la version d'origine. Messages (JSON,
// type « self-fs-… ») :
//
//   self-fs-hello   {"f":[{"id", "n" (nom), "e" (époque de notre index), "k"/"ke" (numéro et époque de l'index de
//                    l'autre poste que nous connaissons déjà), "ds" (postes du dossier)}]}
//                   à la connexion, et quand nos dossiers changent : les dossiers partagés avec ce poste. Un dossier
//                   que nous n'avons pas est une offre ; un poste du dossier que nous ne connaissons pas encore y est
//                   ajouté si le Transport l'accepte (nos postes liés : cf. Transport::mayIntroduce)
//   self-fs-index   {"f", "e" (époque), "x":[entrées, cf. FileEntry::toJson(false)]} : notre index, après le numéro
//                   que l'autre poste connaît, par lots, au rythme où la connexion les écoule
//   self-fs-hreq    {"f", "p", "h" (empreinte de la liste), "at" (rang), "r" (numéro de demande)} : la liste des
//                   empreintes d'un fichier, à partir du rang at ; réponse en trame FolderHashesFrame :
//                   r (4 octets), at (4), total (4), puis les empreintes (32 octets chacune, au plus MaxHashesPerFrame)
//   self-fs-breq    {"f", "p", "i" (rang du morceau), "b" (son empreinte), "r"} : un morceau ; réponse en trame
//                   FolderBlockFrame : r (4 octets), puis les données
//   self-fs-no      {"r"} : demande refusée (fichier changé depuis, inconnu, autre empreinte, trop de demandes)
//
// Un poste ne répond qu'aux postes avec qui le dossier est partagé, et qui l'ont annoncé eux-mêmes ; il ne lit que
// dans le dossier, jamais au travers d'un lien. Tout ce qui arrive est vérifié : chemins (syncpath.h), entrées
// (FileEntry::fromJson), listes (empreinte de la liste), morceaux (leur empreinte).
//
// Ce qui vient des autres postes est appliqué ici (cf. folderpull.h pour le plan, folderfiles.h pour le disque) :
// avant chaque passe, le dossier est parcouru, pour qu'un changement fait ici ne soit jamais écrasé sans être vu ;
// rien ne se fait dans un dossier sans sa marque (démonté), ni dans un dossier en envoi seul. Un fichier est
// récupéré morceau par morceau (ceux que l'ancienne version a déjà sont repris sur le disque), écrit à part, puis mis
// à sa place si notre fichier n'a pas changé entre-temps ; l'ancien est mis de côté. Un fichier qui n'a pas pu être
// appliqué est signalé (pullState) et réessayé plus tard.
//
// Rangement (dir) : folders.json (la liste des dossiers), et pour chaque dossier <id>/local.idx (notre index) et
// <id>/<poste>.idx (l'index de chaque autre poste) ; chiffrés avec key quand elle n'est pas vide.
namespace FolderSync {

constexpr int MaxHashesPerFrame = 7000; // 224 Ko
constexpr int MaxEntriesPerBatch = 500;
constexpr int BatchBytes = 150 * 1024;      // un lot d'index, en JSON (une trame fait 256 Ko)
constexpr qint64 SendWindowBytes = 1 << 20; // en attente sur une connexion : au-delà, on attend
constexpr int MaxQueuedRequests = 64;       // demandes de morceaux en attente, par poste
constexpr int RequestTimeoutMs = 60 * 1000;
constexpr int MaxBlocksInFlight = 8;          // morceaux demandés à la fois, pour un fichier
constexpr int PullDelayMs = 200;              // un changement annoncé : appliqué peu après (plusieurs à la fois)
constexpr int AgainDelayMs = 1000;            // un fichier changé ici pendant la passe : revu après un parcours
constexpr int RetryDelayMs = 60 * 1000;       // un fichier qui n'a pas pu être appliqué
constexpr qint64 PruneIntervalMs = 3600 * 1000; // ménage des versions gardées
// Surveillance (cf. setWatching) : un changement dans un dossier surveillé le fait parcourir peu après ; chaque dossier
// est aussi parcouru régulièrement, plus souvent s'il n'est pas entièrement surveillé
constexpr int WatchDelayMs = 2000;
constexpr int MaxWatchedDirs = 2000;         // par dossier synchronisé (inotify : une surveillance par dossier)
constexpr qint64 WatchedScanMs = 10 * 60 * 1000;
constexpr qint64 UnwatchedScanMs = 60 * 1000;

class Transport
{
public:
    virtual ~Transport() = default;
    virtual QString ownDevice() const = 0;
    virtual void send(const QString &device, const QJsonObject &message) = 0;
    virtual void sendBinary(const QString &device, quint8 type, const QByteArray &payload) = 0;
    virtual qint64 pendingBytes(const QString &device) const = 0;
    // Un autre poste du dossier nous présente ce poste : l'ajouter de nous-mêmes ? (nos postes liés : oui)
    virtual bool mayIntroduce(const QString &device) const = 0;
};

// Où en est l'application des changements des autres postes, pour un dossier
struct PullState
{
    bool active = false;     // une passe en cours
    int needed = 0;          // fichiers à récupérer (dans la passe en cours ou la dernière)
    qint64 neededBytes = 0;
    QList<Refusal> problems; // pas appliqués (réessayés plus tard) : chemin et raison
};

struct Offer
{
    QString device;
    QString folderId;
    QString label;
};

class Engine : public QObject
{
    Q_OBJECT

public:
    Engine(const QString &dir, const QByteArray &key, Transport &transport, QObject *parent = nullptr);
    ~Engine() override;

    // ---- Dossiers
    QList<Folder> folders() const;
    std::optional<Folder> folder(const QString &id) const;
    // Un nouveau dossier, partagé avec ces postes : sa racine est marquée, puis parcourue. Vide si impossible
    QString addFolder(const QString &root, const QString &label, FolderType type, const QStringList &devices,
                      QString *error = nullptr);
    // Accepter l'offre d'un poste : le dossier sera rangé là
    bool acceptOffer(const QString &device, const QString &folderId, const QString &root, FolderType type,
                     QString *error = nullptr);
    void declineOffer(const QString &device, const QString &folderId);
    QList<Offer> offers() const;
    bool shareWith(const QString &folderId, const QString &device);
    void removeFolder(const QString &folderId); // plus synchronisé ; les fichiers restent
    // En pause : rien n'est appliqué ici (les autres postes peuvent encore lire ce que nous avons annoncé)
    void setPaused(const QString &folderId, bool paused);
    void setType(const QString &folderId, FolderType type);

    const Index *localIndex(const QString &folderId) const;
    const Index *remoteIndex(const QString &folderId, const QString &device) const;

    // Parcourt le dossier, annonce ce qui a changé (réception seule : rien n'est annoncé, cf. lastScan), puis
    // applique ce qui vient des autres. En arrière-plan (cf. setBackgroundScans), le résultat arrive plus tard
    void rescan(const QString &folderId);
    const ScanResult *lastScan(const QString &folderId) const;
    bool scanning(const QString &folderId) const;

    // Parcours dans un autre fil (l'application ; dans le fil appelant sinon : les tests, plus simples à suivre). Un
    // parcours se fait sur une copie de l'index, et jamais pendant une passe d'application : rien de périmé n'est
    // enregistré
    void setBackgroundScans(bool on) { m_background = on; }
    // Surveiller les dossiers (pas sous Windows : un dossier surveillé n'y peut plus être supprimé ni renommé)
    void setWatching(bool on);
    bool watched(const QString &folderId) const; // entièrement surveillé

    PullState pullState(const QString &folderId) const;
    void setRetryDelay(int ms) { m_retryDelay = ms; } // tests
    void pullNow(const QString &folderId);            // tests : une passe tout de suite

    // ---- Transferts (cf. syncengine_pull.cpp, qui s'en sert pour récupérer les fichiers)
    using HashesDone = std::function<void(bool ok, const QList<QByteArray> &hashes)>;
    using BlockDone = std::function<void(bool ok, const QByteArray &data)>;
    // La liste des empreintes de ce fichier chez ce poste (vérifiée avec blocksHash)
    void requestHashes(const QString &device, const QString &folderId, const QString &path,
                       const QByteArray &blocksHash, int count, HashesDone done);
    // Un morceau (vérifié avec son empreinte)
    void requestBlock(const QString &device, const QString &folderId, const QString &path, int index,
                      const QByteArray &hash, BlockDone done);

    void setHashesPerFrame(int n) { m_hashesPerFrame = qBound(1, n, MaxHashesPerFrame); } // tests

    // ---- Venus du Transport
    void onConnected(const QString &device);
    void onDisconnected(const QString &device);
    void onMessage(const QString &device, const QJsonObject &message);
    void onBinary(const QString &device, quint8 type, const QByteArray &payload);

signals:
    void foldersChanged();
    void offersChanged();
    void remoteIndexChanged(const QString &folderId, const QString &device);
    void fileApplied(const QString &folderId, const QString &path); // récupéré, supprimé, ou version adoptée
    void pullStateChanged(const QString &folderId);

private:
    // Un fichier en cours de récupération
    struct Job
    {
        ~Job(); // le fichier temporaire est effacé (déjà à sa place, ou abandonné)
        quint64 id = 0;
        Action action;
        int sourceAt = 0;           // poste à qui demander la liste
        QList<QByteArray> hashes;   // la liste, vérifiée
        QString tmpPath;
        std::unique_ptr<QFile> tmp; // écrit au fur et à mesure
        std::unique_ptr<QFile> old; // l'ancienne version, pour en reprendre des morceaux
        QHash<QByteArray, int> reusable; // empreinte -> rang dans l'ancienne version
        QHash<int, int> attempts;   // rang -> demandes échouées
        int next = 0, inFlight = 0, written = 0, rotate = 0;
    };
    struct Problem
    {
        qint64 retryAt = 0;
        QString reason;
    };
    struct FolderState
    {
        Folder config;
        std::unique_ptr<Index> local;
        std::map<QString, std::unique_ptr<Index>> remote; // poste -> son index
        std::optional<ScanResult> lastScan;
        // Parcours
        bool scanning = false;
        bool scanAgain = false; // redemandé pendant un parcours
        bool pullAfter = false; // une passe d'application ensuite
        quint64 scanId = 0;
        std::shared_ptr<std::atomic_bool> cancel = std::make_shared<std::atomic_bool>(false);
        qint64 lastScanAt = 0;
        QStringList watchedDirs; // chemins complets
        bool fullyWatched = false;
        // Application des changements des autres postes
        bool pulling = false;
        bool again = false;   // à refaire (notre fichier a changé pendant la passe, copie en conflit à annoncer)
        bool changed = false; // notre index a changé pendant la passe
        QList<Action> queue;
        std::unique_ptr<Job> job;
        QHash<QString, QString> folded; // nos chemins, par clé insensible à la casse
        QHash<QString, Problem> problems;
        int needed = 0;
        qint64 neededBytes = 0;
        qint64 lastPrune = 0;
    };
    struct PeerFolder
    {
        quint64 sent = 0; // numéro de notre index qu'il connaît (ou que nous lui avons envoyé)
    };
    struct Peer
    {
        QHash<QString, PeerFolder> folders; // annoncés par lui, et partagés avec lui
        QList<QJsonObject> queue;           // demandes de morceaux en attente (connexion pleine)
    };
    struct Pending
    {
        QString device;
        qint64 deadline = 0;
        // Liste d'empreintes
        QString folderId, path;
        QByteArray blocksHash;
        int count = -1;
        QList<QByteArray> hashes;
        HashesDone hashesDone;
        // Morceau
        QByteArray blockHash;
        BlockDone blockDone;
    };

    bool createFolder(const QString &id, const QString &root, const QString &label, FolderType type,
                      const QStringList &devices, QString *error);
    FolderState *state(const QString &folderId);
    const FolderState *state(const QString &folderId) const;
    bool shares(const QString &folderId, const QString &device) const; // partagé, et annoncé par lui
    QString folderDir(const QString &folderId) const;
    QString remoteFile(const QString &folderId, const QString &device) const;
    void load();
    void saveFolders() const;
    void saveLocal(const FolderState &s) const;
    void saveRemoteLater(const QString &folderId, const QString &device);
    void flushRemote();
    Index &remote(FolderState &s, const QString &device);
    // Parcours (syncengine_scan.cpp) : pull, une passe d'application ensuite
    void beginScan(FolderState &s, bool pull);
    void scanDone(const QString &folderId, quint64 scanId, const ScanResult &result);
    void updateWatches(FolderState &s);
    void unwatch(FolderState &s);
    void periodicScans();
    void planPull(FolderState &s);

    // Application des changements des autres postes (syncengine_pull.cpp)
    void schedulePull(const QString &folderId, int delayMs = PullDelayMs);
    void runPulls();
    void startPull(FolderState &s);
    void nextAction(FolderState &s);
    bool unchangedSincePlan(const FolderState &s, const Action &a) const;
    void applyAdopt(FolderState &s, const Action &a);
    void applyDelete(FolderState &s, const Action &a);
    bool startFetch(FolderState &s, const Action &a);
    void fetchHashes(FolderState &s);
    void startBlocks(FolderState &s, const QList<QByteArray> &hashes);
    void fillBlocks(FolderState &s);
    void requestOne(FolderState &s, int index);
    bool writeBlock(Job &job, int index, const QByteArray &data);
    void finishFetch(FolderState &s);
    void failJob(FolderState &s, const QString &why);
    void applied(FolderState &s, const FileEntry &entry);
    void problem(FolderState &s, const QString &path, const QString &why);
    FolderState *jobOf(const QString &folderId, quint64 jobId);

    void sendHello(const QString &device);
    void helloAll();
    void onHello(const QString &device, const QJsonObject &message);
    void onIndex(const QString &device, const QJsonObject &message);
    void onHashRequest(const QString &device, const QJsonObject &message);
    void onBlockRequest(const QString &device, const QJsonObject &message);
    bool serveBlock(const QString &device, const QJsonObject &message); // false : connexion pleine, plus tard
    void refuse(const QString &device, const QJsonValue &request);
    void finish(quint32 request, bool ok, const QByteArray &data = {});
    void pump(); // lots d'index et morceaux en attente, délais dépassés

    QString m_dir;
    QByteArray m_key;
    Transport &m_transport;
    std::map<QString, std::unique_ptr<FolderState>> m_folders;
    QHash<QString, Peer> m_peers; // connectés
    QList<Offer> m_offers;
    QSet<QString> m_declined; // poste + dossier
    QHash<quint32, Pending> m_pending;
    quint32 m_nextRequest = 1;
    int m_hashesPerFrame = MaxHashesPerFrame;
    QSet<QPair<QString, QString>> m_dirtyRemote;
    QTimer m_pump, m_saveRemote;
    bool m_background = false;
    QThreadPool m_scans;
    quint64 m_nextScan = 1;
    bool m_watching = false;
    QFileSystemWatcher m_watcher;
    QHash<QString, QString> m_watchedBy; // chemin complet d'un dossier surveillé -> dossier synchronisé
    QSet<QString> m_changed;             // dossiers synchronisés où quelque chose a bougé
    QTimer m_watchTimer, m_periodic;
    QSet<QString> m_pullSoon;
    QTimer m_pullTimer;
    quint64 m_nextJob = 1;
    int m_retryDelay = RetryDelayMs;
};

} // namespace FolderSync
