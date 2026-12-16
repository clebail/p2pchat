#pragma once
#include <QByteArray>
#include <QJsonObject>
#include <QString>

// Enregistrements de jeu (cf. APP_PLATFORM.md) : un coup, un résultat… signé par son auteur, lié à sa
// conversation, synchronisé et relayé comme les réactions (protocole version 19) :
//   {"t":"game", "id", "a" (onion de l'auteur), "gm" (jeu : "haze"…), "rd" (manche : la date du puzzle…),
//    "k" (sorte : "result"…), "d" (contenu, texte propre au jeu), "ts" (ms), "s" (signature)}
// Le réseau ne connaît que cette enveloppe : les règles (un résultat est-il valable ?) sont celles de chaque jeu,
// appliquées par chaque membre (cf. dailyboard.h, packageapp.h).
namespace Apps {

constexpr int Version = 19;            // version du protocole qui comprend les jeux
constexpr int MaxNameLength = 32;      // "gm", "rd", "k"
constexpr int MaxPayloadLength = 4096; // "d"
// Enregistrements d'un même auteur pour un même jeu, sur la fenêtre de synchronisation (30 jours) : au-delà, ceux
// des autres sont refusés. Chaque nouvel enregistrement fait rejouer tout le jeu (cf. packageapp.h) : sans borne, un
// membre pouvait figer la fenêtre des autres en en envoyant des milliers
constexpr int MaxRecentPerAuthor = 5000;
// Et tous jeux confondus : le nom du jeu est libre, en changer ne doit pas remettre le compte à zéro
constexpr int MaxRecentAllGames = 2 * MaxRecentPerAuthor;

QJsonObject create(const QByteArray &identitySeed, const QString &authorOnion, const QString &game,
                   const QString &round, const QString &kind, const QString &payload, qint64 timestampMs);
bool isGame(const QJsonObject &obj);
QByteArray signingBytes(const QJsonObject &r);
// Champs présents et bornés, signature valide
bool verify(const QJsonObject &r, const QByteArray &authorKey);

QString game(const QJsonObject &r);
QString round(const QJsonObject &r);
QString kind(const QJsonObject &r);
QString payload(const QJsonObject &r);

} // namespace Apps
