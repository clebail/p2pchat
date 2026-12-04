#pragma once
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>

// Historique local et synchronisation entre membres.
//
// Fichier : une ligne JSON par message, tel qu'il a été signé, plus "mine" (l'historique reste
// vérifiable). Coffre ouvert (cf. vault.h) : chaque ligne est chiffrée à part, « ~<base64> » (ChaCha20-Poly1305,
// clé Vault::key("history")) ; les lignes en clair d'avant restent lisibles, puis sont chiffrées (sealContents). À chaque connexion, chacun envoie l'inventaire de ses messages récents et reçoit en
// retour, par lots, ceux qui lui manquent.
namespace History {

constexpr qint64 SyncWindowMs = 30LL * 24 * 3600 * 1000; // historique synchronisé : 30 jours
constexpr qint64 NewMemberMarginMs = 3600LL * 1000;      // marge d'horloge pour un nouveau membre
constexpr int MaxInventory = 4000;                       // identifiants annoncés au plus (par inventaire)
constexpr int MaxInventoryBytes = 200 * 1024;            // et pas plus que cela (trame max : 256 Ko)
constexpr int MaxSyncBatchBytes = 150 * 1024;            // taille d'un lot (trame max : 256 Ko)
constexpr int DisplayedRows = 500;                       // messages affichés au démarrage
// Version du protocole aux deux inventaires : « inv » pour les messages (réactions et modifications comprises),
// « inv-game » pour les enregistrements des apps (cf. gamerecord.h), chacun avec ses limites. Une partie de go ou un
// tournoi ne repousse plus les messages hors de l'inventaire, ni l'inverse. Avant : un seul « inv » pour tout.
constexpr int SplitVersion = 20;

// Messages authentiques connus : id -> message (avec "mine")
using Store = QHash<QString, QJsonObject>;

struct Row
{
    QJsonObject msg;
    bool mine = false;
    bool legacy = false; // ancien format, antérieur aux signatures
    qint64 ts = 0;
};

// Lignes du fichier, sans doublon ni message antérieur à clearedBefore, dans l'ordre chronologique. key : clé de
// l'historique (vide : coffre fermé, les lignes chiffrées sont ignorées) ; unreadable : lignes chiffrées illisibles.
QList<Row> parse(const QByteArray &contents, qint64 clearedBefore, const QByteArray &key = {},
                 int *unreadable = nullptr);
// Forme enregistrée d'un message (fichier et Store)
QJsonObject stored(const QJsonObject &msg, bool mine);
// Ligne du fichier, chiffrée si key n'est pas vide
QByteArray toLine(const QJsonObject &msg, bool mine, const QByteArray &key = {});
// Le même fichier, lignes en clair chiffrées ; vide s'il n'y en a aucune
QByteArray sealContents(const QByteArray &contents, const QByteArray &key);

// Rien d'antérieur n'est échangé
qint64 syncCutoff(qint64 nowMs, qint64 clearedBefore);
// Un nouveau membre ne reçoit pas ce qui s'est dit avant son arrivée (firstSeen = 0 : tout)
qint64 cutoffFor(qint64 syncCutoff, qint64 firstSeen);

// Partie de l'historique couverte par un inventaire ; nullptr : tout
using Part = bool (*)(const QJsonObject &msg);
// Identifiants des messages récents de cette partie : chaque auteur à son tour, du plus récent au plus ancien
QJsonArray inventory(const Store &store, qint64 cutoff, int max = MaxInventory, Part part = nullptr);
// Messages de cette partie que l'autre n'a pas, d'après son inventaire
QList<QJsonObject> missing(const Store &store, const QJsonArray &theirIds, Part part = nullptr);
// Lots à envoyer : messages postérieurs à cutoff, chronologiques, sans "mine", d'au plus maxBytes
QList<QJsonArray> batches(QList<QJsonObject> messages, qint64 cutoff, int maxBytes = MaxSyncBatchBytes);

} // namespace History
