#pragma once
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QSet>
#include <QObject>
#include <QString>

#include <functional>

// Mots de passe : des coffres d'entrées (site, identifiant, mot de passe, notes), synchronisés sans serveur.
//
// Un coffre est lu par des postes : le coffre personnel (Passwords::Personal) par nos postes liés ; un coffre
// partagé, plus tard, par les postes des membres d'une conversation (son identifiant de groupe). Qui y a droit est
// dit par l'application (Directory).
//
// Chiffrement :
//   - chaque coffre a une clé aléatoire (32 octets) ; ses entrées circulent et sont gardées chiffrées avec elle
//     (ChaCha20-Poly1305, liées au coffre et à leur identifiant) : un poste qui les relaie ou les garde verrouillé
//     ne les lit pas ;
//   - chaque poste a une clé X25519 à lui pour les mots de passe, dont la partie privée est chiffrée par le mot de
//     passe maître (scrypt) ; sa partie publique est annoncée, signée par le poste (Ed25519) ;
//   - la clé d'un coffre est remise à chaque poste qui y a droit dans une enveloppe chiffrée pour sa clé publique
//     (X25519::sealTo), par n'importe quel poste qui la détient, déverrouillé ;
//   - deux postes qui créent chacun la clé d'un même coffre avant de s'être vus : la clé de référence est celle de
//     plus haute génération, puis la plus ancienne ; les entrées chiffrées avec une autre sont rechiffrées par le
//     premier poste déverrouillé qui détient les deux. Une génération de plus : la clé change (partage retiré).
//
// Synchronisation : par état, sans limite de date (pas d'historique de 30 jours) ; la version la plus récente de
// chaque élément l'emporte (date, puis empreinte du chiffré : tous les postes tranchent pareil). Une entrée effacée
// reste, vide (pierre tombale), pour que l'effacement l'emporte aussi. Trois sortes d'enregistrements, signés par
// le poste qui les écrit :
//   dv  {"d" poste, "k" clé publique X25519, "ts", "s"}                                (signé par le poste d)
//   kv  {"v" coffre, "i" clé, "g" génération, "c" création, "to" poste, "pk" sa clé publique,
//        "e" enveloppe, "by" poste qui la remet, "s"}
//   en  {"v" coffre, "i" entrée, "ts", "k" clé, "d" chiffré (vide : effacée), "a" poste qui l'écrit, "s"}
// Échanges (cf. PasswordSync) : un inventaire (inventory, ce qu'on a, en bref), puis ce qui manque à l'autre ou
// qu'il a de plus ancien (answer), par lots ; ce qui arrive est vérifié puis fusionné (merge).
namespace Passwords {

inline QString personal() { return QStringLiteral("self"); } // le coffre de nos postes
constexpr int DefaultLogN = 16;                // scrypt : 64 Mo, une fraction de seconde
constexpr int MaxEntries = 2000;               // par coffre
constexpr int MaxRecords = 3500;               // avec les entrées effacées (l'inventaire tient dans une trame)
constexpr qint64 MaxVaultBytes = 8 * 1024 * 1024; // entrées chiffrées d'un coffre
constexpr int MaxSealedBytes = 24 * 1024;      // une entrée chiffrée
constexpr int MaxDevices = 256;
constexpr int MaxEnvelopes = 2048;             // par lot reçu
constexpr int MaxEnvelopesPerSigner = 256;     // par coffre : un membre ne prend pas la place des autres
constexpr int MaxBatchBytes = 160 * 1024;      // un lot (une trame fait 256 Ko au plus)

struct Entry
{
    QString id;       // 16 chiffres hexadécimaux ; vide : nouvelle entrée
    QString title, url, login, password, notes;
    QString editedBy; // poste de la dernière modification, tel que l'entrée le dit (chiffré, non signé)
    qint64 editedAt = 0;
    // Poste qui a signé la version qu'on a : celui de la modification, ou celui qui l'a rechiffrée (changement de
    // clé). Un membre du coffre peut écrire n'importe quel editedBy, pas celui-ci
    QString savedBy;
};

// Ce que le coffre demande à l'application : qui est ce poste, qui a droit à quoi
class Directory
{
public:
    virtual ~Directory() = default;
    virtual QString ownDevice() const = 0;                           // adresse onion de ce poste
    virtual QByteArray ownSigningSeed() const = 0;                   // sa graine Ed25519
    virtual QByteArray signingKey(const QString &device) const = 0; // clé Ed25519 d'un poste connu, sinon vide
    virtual bool allowed(const QString &vault, const QString &device) const = 0;
    virtual QStringList vaults() const = 0;                          // coffres de ce poste (personnel compris)
};

class Store : public QObject
{
    Q_OBJECT

public:
    // path : fichier du coffre (créé au premier enregistrement) ; logN : coût de scrypt (réduit par les tests)
    Store(const QString &path, Directory &directory, int logN = DefaultLogN, QObject *parent = nullptr);
    ~Store() override;

    // ---- Mot de passe maître (propre à ce poste)
    bool hasMasterPassword() const;
    // Première fois, ou oublié : une nouvelle clé de poste (ce qu'il détenait lui est remis de nouveau par un autre
    // poste déverrouillé ; les coffres que lui seul détenait sont perdus)
    bool setMasterPassword(const QString &password);
    bool unlock(const QString &password);
    bool changeMasterPassword(const QString &current, const QString &replacement);
    void lock();
    bool isUnlocked() const { return !m_devicePrivate.isEmpty(); }

    // ---- Coffres
    bool exists(const QString &vault) const;     // une clé existe (ici ou ailleurs)
    QStringList existingVaults() const;          // ceux de ce poste qui existent, le personnel d'abord
    // Coffre partagé d'une conversation, créé ici (déverrouillé, s'il n'existe pas encore) : sa clé remise à chaque
    // poste de ses membres qui a annoncé la sienne
    bool createVault(const QString &vault);

    // ---- Entrées (déverrouillé)
    // Le coffre est lisible : sa clé de référence, ou une autre, est en main
    bool canRead(const QString &vault) const;
    QList<Entry> entries(const QString &vault) const;   // triées par titre
    int unreadable(const QString &vault) const;         // entrées dont on n'a pas la clé
    bool put(const QString &vault, Entry &entry);       // crée (id vide, rempli) ou remplace
    int putAll(const QString &vault, QList<Entry> &entries); // plusieurs d'un coup (import) : combien l'ont été
    bool remove(const QString &vault, const QString &id);
    bool move(const QString &from, const QString &to, const QString &id); // vers un autre coffre (déverrouillé)

    // ---- Entretien (déverrouillé) : clé de poste annoncée, clés reçues ouvertes, coffre personnel créé s'il
    // n'existe nulle part, clé changée (une génération de plus) si un poste qui l'avait n'y a plus droit (délié,
    // membre parti ou exclu), clés remises aux postes qui y ont droit, entrées rechiffrées avec la clé de référence.
    // À rappeler quand les droits changent (poste lié ou délié, membre arrivé, parti, exclu).
    void maintain();

    // ---- Synchronisation
    // Un ou plusieurs inventaires : celui des clés de poste et des enveloppes, puis un par coffre ; vaults : ces
    // coffres seulement (vide : tous)
    QList<QJsonObject> inventory(const QStringList &vaults = {}) const;
    // Ce qui manque à peer d'après son inventaire, ou qu'il a de plus ancien : lots ("dv", "kv", "en") ; seulement
    // ce qu'il a le droit de voir
    QList<QJsonObject> answer(const QJsonObject &inventory, const QString &peer) const;
    // Lot reçu : vérifié, fusionné ; ce qui était nouveau dans *fresh (à faire suivre). true : quelque chose a changé
    bool merge(const QJsonObject &batch, QJsonObject *fresh = nullptr);
    // Ce qu'un lot montre à peer : les entrées et enveloppes des coffres qu'il peut lire (parmi vaults, s'il y en a),
    // les clés des postes qui partagent un de ces coffres avec lui (pas les membres de nos autres conversations)
    QJsonObject visibleTo(const QJsonObject &batch, const QString &peer, const QStringList &vaults = {}) const;

    QString ownDevice() const { return m_dir.ownDevice(); }
    void setClock(std::function<qint64()> clock) { m_clock = std::move(clock); } // tests

signals:
    void changed();                         // entrées ou état (verrouillé, coffre lisible) changés
    void published(const QJsonObject &batch); // écrit ici : à envoyer aux postes connectés

private:
    struct Device { QString onion; QByteArray pub; qint64 ts = 0; QJsonObject record; };
    struct Envelope { QString vault, keyId, to, by; int generation = 0; qint64 created = 0; QByteArray pub, sealed;
                      QJsonObject record; };
    struct Record { QString vault, id, keyId, author; qint64 ts = 0; QByteArray sealed; QJsonObject record; };
    struct KeyInfo { int generation = 0; qint64 created = 0; };

    qint64 now() const;
    void load();
    bool save();
    QJsonObject deviceRecord(const QByteArray &pub, qint64 ts) const;

    // Vérifie et range ; false : refusé, ou pas plus récent que ce qu'on a
    bool acceptDevice(const QJsonObject &o);
    bool acceptEnvelope(const QJsonObject &o);
    bool acceptRecord(const QJsonObject &o);
    bool makeRoomForEnvelope(const QString &vault, const QString &by, int generation);
    bool makeRoomForRecord(const QString &vault, const QString &id, qint64 ts, const QByteArray &sealed);

    // Meilleure clé d'un coffre : génération la plus haute, puis la plus ancienne. referenceKey : parmi toutes celles
    // qu'on connaît ; writingKey : parmi celles qu'on détient et dont l'enveloppe est bien signée par un poste connu.
    // Une clé qu'on ne détient pas (annoncée par un membre qui la garde pour lui) ne bloque donc ni l'écriture, ni
    // le changement de clé à son départ.
    QString bestKey(const QString &vault, bool trustedOnly) const;
    QString referenceKey(const QString &vault) const { return bestKey(vault, false); }
    QString writingKey(const QString &vault) const { return bestKey(vault, true); }
    int highestGeneration(const QString &vault) const; // 0 : aucune clé connue
    QByteArray signerKey(const QString &device) const; // vide : inconnue (poste délié depuis)
    bool trusted(const Device &d) const;               // annonce signée par le poste lui-même
    void openEnvelopes();
    bool grant(const QString &vault, const QString &keyId, const QString &device, QJsonArray &out);
    bool createKey(const QString &vault, int generation, QJsonArray &out);
    QJsonObject prepare(const QString &vault, const QString &keyId, Entry &entry); // vide si refusée
    QJsonObject sealRecord(const QString &vault, const QString &id, qint64 ts, const QString &keyId,
                           const QByteArray &plain);
    bool decrypt(const Record &r, Entry &e) const;
    bool shareVault(const QString &device, const QString &peer, const QStringList &vaults) const;
    void publish(const QJsonArray &dv, const QJsonArray &kv, const QJsonArray &en);

    static bool newer(qint64 ts, const QByteArray &sealed, qint64 otherTs, const QByteArray &otherSealed);
    static QString version(const Record &r);
    static QString envelopeId(const QString &vault, const QString &keyId, const QString &to);

    QString m_path;
    Directory &m_dir;
    int m_logN;
    std::function<qint64()> m_clock;

    // Ce poste : clé publique, privée chiffrée par le mot de passe maître (et le sel, les paramètres de scrypt)
    QByteArray m_devicePublic, m_wrappedPrivate, m_salt;
    int m_wrapLogN = DefaultLogN, m_wrapR = 8, m_wrapP = 1;
    QByteArray m_devicePrivate;                 // en mémoire, déverrouillé seulement
    QHash<QString, QByteArray> m_keys;          // clés de coffre ouvertes ("coffre/clé"), déverrouillé seulement
    // Parmi elles, ouvertes d'une enveloppe dont le signataire n'est plus connu (poste délié depuis) : de quoi lire
    // les entrées qu'elles chiffrent, jamais écrire ni les remettre à d'autres (le fichier aurait pu être modifié)
    QSet<QString> m_readOnlyKeys;

    QMap<QString, Device> m_devices;
    QMap<QString, Envelope> m_envelopes;        // envelopeId
    QMap<QString, KeyInfo> m_keyInfo;           // "coffre/clé" : génération et création (la première vue)
    QMap<QString, QMap<QString, Record>> m_records; // coffre -> entrée
};

} // namespace Passwords
