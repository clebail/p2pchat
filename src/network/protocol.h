#pragma once
#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <optional>

#include "filestore.h"

// Éléments communs du protocole : formats, limites et messages signés.
namespace Protocol {

constexpr int MaxNickLength = 40;
// Texte d'un message (zone de saisie), d'une modification, d'un brouillon synchronisé
constexpr int MaxTextLength = 4000;
// Pseudo reçu ou saisi : sans caractères de contrôle (affiché aussi dans un terminal : séquences d'échappement),
// au plus MaxNickLength caractères
QString cleanNick(const QString &nick);

// Version annoncée dans le hello. 4 : identité Ed25519 ; 5 : citations (réponses) ; 6 : images ;
// 7 : réactions (cf. reactions.h) ; 8 : GIF animés ; 9 : fichiers (cf. filestore.h) ;
// 10 : morceaux de fichiers en trames binaires (sans base64). Les versions antérieures à MinVersion
// sont refusées.
// 11 : gouvernance (exclusions, renouvellement du secret, cf. governance.h)
// 12 : invitations directes par une connexion existante, nom partagé des conversations
// 13 : modification et suppression de ses messages (cf. edits.h)
// 14 : avatars des membres (cf. avatar.h)
// 15 : avatar des conversations
// 16 : postes liés (une personne, plusieurs postes ; cf. person.h)
// 17 : messages lus synchronisés entre nos postes (cf. devicesync.h ; sans effet pour les autres membres)
// 18 : messages, réactions et modifications liés à leur conversation (cf. Message::bindToGroup)
// 19 : jeux (enregistrements « game », cf. gamerecord.h)
// 20 : deux inventaires de synchronisation, messages et enregistrements des apps (cf. History::SplitVersion)
// 21 : annonce de départ liée à sa conversation (cf. Governance::createLeave)
// 22 : synchronisation de dossiers entre nos postes (« self-fs-… », trames FolderHashesFrame et FolderBlockFrame ;
//      cf. syncengine.h)
constexpr int Version = 22;
constexpr int GroupBindingVersion = 18;
constexpr int FilesVersion = 9;
constexpr int BinaryVersion = 10;
// Types de trames binaires (cf. PeerConnection::sendBinary)
constexpr quint8 FileChunkFrame = 0x01; // empreinte du fichier (32 octets), rang (4 octets), données
constexpr quint8 FolderHashesFrame = 0x02; // dossier synchronisé : liste d'empreintes demandée (cf. syncengine.h)
constexpr quint8 FolderBlockFrame = 0x03;  // dossier synchronisé : morceau demandé (cf. syncengine.h)
constexpr int MinVersion = 4;

// Ce qu'un pair de cette version ne voit pas (pour l'avertir dans l'état des membres) ; vide s'il est à jour
QStringList missingFeatures(int peerVersion);

// Adresse de service onion v3 : 56 caractères base32 + ".onion"
bool isValidOnion(const QString &s);
// Empreinte SHA-256 en hexadécimal minuscule (fichiers, identifiants de groupe, chaîne de gouvernance)
bool isHexDigest(const QString &s);

// Entier (date en ms, taille, position) lu dans du JSON reçu ou stocké : 0 s'il n'est pas un nombre entre 0 et
// Message::MaxTimestampMs. La conversion directe d'un double hors plage en entier est un comportement indéfini :
// deux postes pourraient lire différemment une même donnée signée.
qint64 jsonInteger(const QJsonValue &v);

// Base64 « URL » sans « = » final, utilisée partout dans les échanges
QString toB64(const QByteArray &b);
QByteArray fromB64(const QString &s);
QByteArray fromB64(const QJsonValue &v);
// Enregistrement signé, avant de le garder ou de le relayer : seulement ces champs, et les base64 réécrits (leur
// lecture ignore les caractères étrangers). Le reste n'est pas signé : un membre pourrait le gonfler jusqu'à ce que
// nos propres trames, où il est repris, soient trop grandes pour partir
QJsonObject canonical(const QJsonObject &o, const QStringList &fields, const QStringList &base64);
// Code à copier-coller (invitation, liaison de postes) : prefix puis l'objet en JSON, base64url sans « = »
QString encodeCode(const QString &prefix, const QJsonObject &o);
// L'objet d'un code collé : texte autour, espaces et retours à la ligne des messageries tolérés ; vide si illisible
QJsonObject decodeCode(const QString &prefix, const QString &text);

// Message de discussion signé par son auteur, tel qu'échangé et enregistré :
//   {"t":"msg", "id", "a" (onion de l'auteur), "n" (pseudo), "x" (texte), "ts" (ms), "s" (signature)}
// Réponse avec citation (version 5) : en plus,
//   "r"  : identifiant du message cité
//   "sr" : signature de l'ensemble, citation comprise
// Image jointe (version 6) : en plus,
//   "img" : JPEG ou PNG en base64 (cf. attachment.h)
//   "si"  : signature de (identifiant, auteur, empreinte SHA-256 de l'image)
//   "x" est alors la légende, ou ImagePlaceholder sans légende (texte vu par les versions précédentes)
// "s" ne couvre ni la citation ni l'image : les versions précédentes vérifient, affichent (sans
// citation ni image), relaient et synchronisent ces messages tels quels. C'est "id", tiré de tout le contenu (cf.
// assignContentId), qui empêche un relais d'en retirer une ; avec un ancien identifiant, il le peut.
namespace Message {
constexpr int MaxIdLength = 64;
constexpr int MaxRecordBytes = 240 * 1024;              // message, réaction ou modification (JSON compact)
constexpr qint64 MaxClockSkewMs = 24LL * 3600 * 1000;   // date dans le futur tolérée (horloges décalées)
constexpr qint64 MaxTimestampMs = (1LL << 53) - 1;       // plus grand entier exact en double (JSON)
// Date utilisable : nombre fini, positif, entier représentable sans perte
bool validTimestamp(double ms);
// Forme acceptable de tout enregistrement reçu (message, réaction, modification), avant toute vérification :
// identifiant présent et court, date numérique valide (cf. validTimestamp) et pas trop dans le futur, taille
// bornée. Sans cela, un membre pourrait faire déborder les trames de synchronisation (inventaire, lots) et couper
// durablement le groupe.
bool wellFormed(const QJsonObject &m, qint64 nowMs);
// Identifiant tiré du contenu : ContentIdPrefix, puis l'empreinte SHA-256 de tous les champs, citation, image et
// fichier compris (et de "nc", aléatoire). Au hasard, comme avant, un membre pouvait le reprendre pour un autre
// enregistrement, et faire ignorer le premier à ceux qui ne l'avaient pas encore ; ou retirer l'image d'un message en
// le relayant. À appeler une fois tous les champs posés, avant de signer.
// Les versions précédentes n'y voient qu'un identifiant ; les leurs (hexadécimal, sans préfixe) restent acceptés.
constexpr QLatin1Char ContentIdPrefix('~');
void assignContentId(QJsonObject &record);
bool hasContentId(const QJsonObject &record);
// Identifiant conforme au contenu, et chaque pièce jointe présente bien signée. Toujours vrai pour un ancien
// identifiant : rien ne permet d'en juger
bool isIntact(const QJsonObject &record, const QByteArray &authorKey);
// Sans les champs que nous ne connaissons pas : rien ne les signe, et un relais en ajouterait au message d'un autre
// (des centaines de Ko, gardés, relayés, et comptés à son auteur)
QJsonObject knownFields(const QJsonObject &record);
// Lien à la conversation (version 18) : "sg", signature par l'auteur de (identifiant, identifiant du groupe), à
// côté de "s" (que les versions précédentes vérifient sans la connaître). Sans lui, un membre de deux
// conversations pourrait recopier dans l'une un message, une réaction ou une modification signés pour l'autre.
// Vaut pour tout enregistrement qui a un "id" (message, réaction, modification).
void bindToGroup(QJsonObject &record, const QByteArray &identitySeed, const QString &groupId);
enum class Binding { Bound, Missing, Foreign }; // lié à ce groupe ; sans lien (version précédente) ; à un autre
Binding groupBinding(const QJsonObject &record, const QByteArray &authorKey, const QString &groupId);
// Ce que l'auteur signe dans "s" : identifiant, adresse, pseudo, texte et heure
QByteArray signingBytes(const QJsonObject &m);
// Ce que l'auteur signe dans "sr" : la même chose, plus le message cité
QByteArray replySigningBytes(const QJsonObject &m);
// Ce que l'auteur signe dans "si" : identifiant, auteur et empreinte de l'image
QByteArray imageSigningBytes(const QJsonObject &m, const QByteArray &image);
// Ce que l'auteur signe dans "sf" : identifiant, auteur et fiche du fichier joint, champs tels que reçus
QByteArray fileSigningBytes(const QJsonObject &m);
extern const QString ImagePlaceholder;
// Texte vu par les versions sans fichiers (et notre légende quand il n'y en a pas)
QString filePlaceholder(const QJsonObject &fileInfo);

struct Extras
{
    QString replyTo;  // message cité
    QByteArray image; // JPEG ou PNG, déjà réduit (Attachment::encode)
    QJsonObject file; // fiche d'un fichier joint (Files::FileInfo::toJson)
};
QJsonObject create(const QByteArray &identitySeed, const QString &authorOnion, const QString &nick,
                   const QString &text, qint64 timestampMs, const Extras &extras = {});
bool verify(const QJsonObject &m, const QByteArray &authorKey);
QString id(const QJsonObject &m);
qint64 timestamp(const QJsonObject &m); // 0 si "ts" est absent, pas un nombre, ou hors plage
// Message cité, seulement si sa signature "sr" est valide ; vide sinon (pas une réponse, ou citation douteuse)
QString verifiedReplyTo(const QJsonObject &m, const QByteArray &authorKey);
// Image jointe, seulement si sa signature "si" est valide ; vide sinon
QByteArray verifiedImage(const QJsonObject &m, const QByteArray &authorKey);
// Fichier joint ("f"), seulement si sa signature "sf" est valide et sa fiche correcte ; nullopt sinon
std::optional<Files::FileInfo> verifiedFile(const QJsonObject &m, const QByteArray &authorKey);
// Texte à afficher : la légende (vide pour une image ou un fichier sans légende)
QString caption(const QJsonObject &m, bool hasAttachment);
} // namespace Message

} // namespace Protocol
