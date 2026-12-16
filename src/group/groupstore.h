#pragma once
#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariant>

class QSettings;

struct Member
{
    QString onion, nick;
};

// État persistant d'une conversation et de l'identité de ce poste, rangé dans les réglages.
// Communs à toutes les conversations : nickname, identity/seed, keyring (onion -> clé Ed25519),
// verified (onion -> clé vérifiée).
// Propres à la conversation, sous « conversations/<id>/ » (cf. conversations.h) :
//   group/{secret, members, shareHistoryUntil, records…}, firstSeen (onion -> ms), history/clearedBefore
// Sans identifiant de conversation : identité seule, ou ancienne disposition (migration).
// Ce qui est secret ou dit avec qui l'on parle (secrets et graines, pseudos, membres, noms, avatars, clés et
// certificats des autres) est chiffré par le coffre s'il est ouvert (cf. vault.h), en clair sinon ; les deux se
// relisent. Restent en clair les dates et les réglages. Les enregistrements rangés par adresse onion (devices/,
// avatars/, unlinked/) le sont, coffre ouvert, sous un nom tiré de la clé (cf. Vault::hideName) : l'adresse
// n'apparaît pas dans la configuration.
class GroupStore
{
public:
    static constexpr int MaxMembers = 32; // maillage complet : au-delà, ce n'est plus raisonnable
    // Clés seulement proposées (cf. pinKey) retenues dans une conversation : un membre en invente autant qu'il veut
    static constexpr int MaxProposedKeys = 128;

    // Clé de la configuration à chiffrer ; sealPrivate chiffre celles qui sont encore en clair (coffre ouvert :
    // nouvelle installation, migration)
    static bool isPrivateKey(const QString &key);
    static void sealPrivate(QSettings &settings);
    // Valeur chiffrée (coffre ouvert) ou en clair ; vide si chiffrée et illisible
    static QByteArray readPrivate(const QSettings &settings, const QString &key);
    static void writePrivate(QSettings &settings, const QString &key, const QByteArray &value);
    // Déplace une valeur sous un autre nom (chiffrée : liée à son nom, donc rechiffrée)
    static void moveValue(QSettings &settings, const QString &from, const QString &to);

    explicit GroupStore(QSettings &settings, const QString &conversation = {});
    QString conversation() const { return m_conversation; }

    // Reprise de la configuration de la version à deux participants (clés contact/*)
    void migrateLegacy();

    // Dictionnaire personnel du correcteur (commun à toutes les conversations, synchronisé entre nos postes).
    // Coffre ouvert : chiffré (tableau JSON) ; sinon liste en clair, comme avant
    static QStringList personalWords(const QSettings &settings);
    static void setPersonalWords(QSettings &settings, const QStringList &words);

    QString nickname() const;
    void setNickname(const QString &nick, qint64 timestampMs = 0); // 0 : maintenant
    qint64 nicknameTime() const; // date du choix (synchronisé entre nos postes : le plus récent l'emporte)

    // Secret du groupe (sert de mot de passe) ; vide : pas de groupe
    QByteArray secret() const;
    void setSecret(const QByteArray &secret);
    bool inGroup() const { return !secret().isEmpty(); }
    void leaveGroup(); // oublie le secret, les membres et la gouvernance (pas le trousseau ni l'historique)

    // Secrets précédents, encore acceptés jusqu'à leur date (membres absents lors d'un renouvellement)
    void retireSecret(const QByteArray &secret, qint64 untilMs);
    // Secret actuel puis précédents encore valables, du plus récent au plus ancien
    QList<QByteArray> acceptedSecrets(qint64 nowMs) const;

    // Gouvernance (cf. governance.h) : enregistrements vérifiés, dans l'ordre
    QList<QJsonObject> governanceRecords() const;
    void appendGovernanceRecord(const QJsonObject &record);
    QString expectedGroupId() const; // identifiant du groupe annoncé par le code d'invitation
    void setExpectedGroupId(const QString &id);
    bool isFounder() const; // nous avons créé ce groupe (avec cette version) : premier administrateur
    void setFounder(bool founder);
    // Membres partis d'eux-mêmes : plus réintroduits par les listes de membres des autres
    bool hasDeparted(const QString &onion) const;
    void setDeparted(const QString &onion, bool departed);
    // Date (selon le membre) de sa dernière annonce de départ acceptée, 0 si aucune : gardée même s'il revient,
    // pour qu'une annonce relayée ou rejouée ne compte qu'une fois
    qint64 lastLeave(const QString &onion) const;
    void setLastLeave(const QString &onion, qint64 ts);

    // Identité Ed25519 de ce poste (la graine de 32 octets est la clé privée), et celle de la personne, commune à
    // tous ses postes liés (cf. person.h). ensureIdentity crée celles qui manquent.
    void ensureIdentity();
    QByteArray identitySeed() const;
    QByteArray identityKey() const;
    QByteArray personSeed() const;
    QByteArray personKey() const;
    qint64 personSince() const; // date de notre certificat de poste
    void setPersonSeed(const QByteArray &seed, qint64 sinceMs); // poste lié : la personne d'un autre poste
    // Notre certificat a été montré à d'autres : ce poste ne peut plus être lié à une autre personne (cf. devicelink.h)
    bool personAnnounced() const;
    void setPersonAnnounced();
    // Ce poste a été délié (révocation reçue, cf. person.h) : plus de personne, et ensureIdentity n'en recrée pas
    bool personUnlinked() const;
    void dropPerson();

    // Certificats de poste reçus et vérifiés (cf. Person), communs à toutes les conversations. Le premier vu pour
    // une adresse fixe sa personne : un certificat d'une autre personne pour ce poste est refusé.
    QJsonObject certificate(const QString &onion) const;
    void setCertificate(const QString &onion, const QJsonObject &certificate);
    // Personne d'un poste ; vide : sans certificat (version précédente), ou délié
    QByteArray personOf(const QString &onion) const;
    bool isMyDevice(const QString &onion) const; // un autre de nos postes
    QStringList myDevices() const;               // nos autres postes (certificats connus, non déliés)
    // Révocations reçues et vérifiées, communes à toutes les conversations ; un poste délié n'a plus de personne
    QJsonObject revocation(const QString &onion) const;
    void setRevocation(const QString &onion, const QJsonObject &revocation);
    // Révocations de postes dont nous n'avons pas le certificat, rangées par personne qui les a signées : celle d'un
    // autre ne prend pas leur place. persons : celles des membres ; false : déjà connue, d'une autre personne, ou trop
    static constexpr int MaxAbsentPerPerson = 16, MaxAbsentPersons = 64;
    bool noteAbsentRevocation(const QJsonObject &revocation, const QSet<QByteArray> &persons);
    bool isRevokedFor(const QString &onion, const QByteArray &person) const;
    QList<QJsonObject> revocationsOf(const QSet<QByteArray> &persons) const; // toutes, connues ou absentes
    bool isUnlinked(const QString &onion) const; // révocation de la personne de son certificat
    bool hasUnlinkedDevices(const QByteArray &person) const; // un de ses postes au moins a été délié
    // Notre certificat parrainé par le poste qui nous a liés (cf. Person::vouch) ; vide : aucun
    QJsonObject ownCertificate() const;
    void setOwnCertificate(const QJsonObject &certificate);

    QList<Member> members() const;
    void setMembers(const QList<Member> &list);
    // Ajoute un membre ou met à jour son pseudo ; true seulement si c'est un nouveau membre
    bool mergeMember(const QString &onion, const QString &nick, const QString &ownOnion);
    bool isMember(const QString &onion) const;
    QString nickOf(const QString &onion) const; // vide si inconnu

    // Trousseau : clé mémorisée à la première rencontre, conservée même après avoir quitté le
    // groupe (pour vérifier l'historique). Deux niveaux :
    //   confirmée : vue sur une connexion que nous avons composée (Tor garantit l'adresse jointe), reçue dans un
    //               code d'invitation, ou vérifiée de vive voix ;
    //   proposée  : annoncée par la liste de membres d'un autre, ou par une connexion entrante (adresse déclarée).
    // Une clé confirmée remplace une clé proposée différente (Replaced : la clé annoncée était fausse) ; sinon,
    // une autre clé que celle connue est refusée.
    enum class Pin { Pinned, Replaced, Refused };
    QByteArray pinnedKey(const QString &onion) const;
    bool isKeyConfirmed(const QString &onion) const;
    Pin pinKey(const QString &onion, const QByteArray &pub, qint64 nowMs, bool confirmed = false);
    // Place pour une clé proposée de plus ? À la borne, oublie la dernière venue, hors de keep (membres, auteurs de la
    // gouvernance) : un flot de faux membres se chasse lui-même, sans toucher aux anciens. false : aucune à oublier
    bool makeRoomForProposedKey(const QSet<QString> &keep);
    // Vu pour la première fois dans une version qui lie ses enregistrements à leur conversation (cf.
    // Protocol::Message::bindToGroup) : ses enregistrements plus récents sans ce lien sont refusés. 0 : jamais vu
    qint64 boundSince(const QString &onion) const;
    void noteBound(const QString &onion, qint64 nowMs);
    // Vu dans une version qui lie aussi l'annonce de départ à la conversation (cf. Governance::createLeave)
    bool isLeaveBound(const QString &onion) const;
    void noteLeaveBound(const QString &onion);
    qint64 firstSeen(const QString &onion) const; // 0 : avant cette fonctionnalité, ou historique partagé
    void shareHistoryWith(const QString &onion); // il recevra les 30 derniers jours (un autre de nos postes)
    // Nos autres postes déjà nommés administrateurs par nous dans cette conversation (une seule fois : un retrait
    // ultérieur est respecté)
    QStringList promotedDevices() const;
    void setPromotedDevices(const QStringList &onions);
    // Conversations rejointes ou quittées, synchronisées entre nos postes (cf. devicesync.h), communes à toutes
    QJsonObject syncedConversations() const;
    void setSyncedConversations(const QJsonObject &records);

    // Avatars (cf. avatar.h), communs à toutes les conversations. Le nôtre : image JPEG (vide : aucun) et date du
    // choix (0 : jamais choisi) ; ceux des autres : enregistrements reçus et vérifiés (vide : inconnu)
    QByteArray ownAvatar() const;
    qint64 ownAvatarTime() const;
    void setOwnAvatar(const QByteArray &jpeg, qint64 timestampMs);
    // Notifications sans le texte des messages (l'auteur reste affiché), communes à toutes les conversations et
    // synchronisées entre nos postes : date du choix (0 : jamais choisi), le plus récent l'emporte
    bool hideNotificationText() const;
    qint64 hideNotificationTextTime() const;
    void setHideNotificationText(bool hide, qint64 timestampMs = 0); // 0 : maintenant
    QJsonObject avatarRecord(const QString &onion) const;
    void setAvatarRecord(const QString &onion, const QJsonObject &record);

    // Identité vérifiée de vive voix (code de sécurité comparé) : valable pour la clé mémorisée. Pour un poste
    // certifié, c'est la personne qui est vérifiée (tous ses postes à la fois) ; sinon, le poste et sa clé.
    bool isVerified(const QString &onion) const;
    void setVerified(const QString &onion, bool verified);

    // Partage de l'historique avec les personnes qui rejoignent avant cette date
    qint64 shareHistoryUntil() const;
    void setShareHistoryUntil(qint64 ms); // 0 : pas de partage

    // Nom partagé de la conversation (cf. Governance::createName), tel que reçu et vérifié
    QJsonObject nameRecord() const;
    void setNameRecord(const QJsonObject &record);
    // Avatar partagé de la conversation (cf. Avatar::createForConversation), tel que reçu et vérifié
    QJsonObject conversationAvatarRecord() const;
    void setConversationAvatarRecord(const QJsonObject &record);
    // Nom de la conversation choisi sur ce poste (vide : les pseudos des membres)
    QString name() const;
    void setName(const QString &name);
    // Notifications de cette conversation (cf. notifications.h) ; vide : réglage général. Choix synchronisé entre
    // nos postes (cf. devicesync.h) : le plus récent l'emporte (date du choix, 0 : jamais choisi)
    QString notifyMode() const;
    QString ownNotifyMode() const; // propre à la conversation, sans le réglage général
    qint64 notifyModeTime() const;
    void setNotifyMode(const QString &mode, qint64 timestampMs = 0); // 0 : maintenant

    // Brouillon (texte en cours d'écriture), gardé d'un lancement à l'autre et synchronisé entre nos postes (cf.
    // devicesync.h) : le plus récent l'emporte (date, 0 : jamais écrit)
    QString draft() const;
    qint64 draftTime() const;
    void setDraft(const QString &text, qint64 timestampMs);

    // État local d'un jeu dans cette conversation (cf. Conversation::startDaily : chrono en cours, résultat pas encore
    // publié), gardé d'un lancement à l'autre ; vide : rien. name : lettres seulement.
    QByteArray gameState(const QString &name) const;
    void setGameState(const QString &name, const QByteArray &value);

    // Historique vidé localement : rien d'antérieur n'est affiché ni re-téléchargé
    qint64 clearedBefore() const;
    void setClearedBefore(qint64 ms);

    // Messages lus récemment (identifiants), ici ou sur un autre de nos postes : synchronisés entre nos postes
    // (cf. devicesync.h). Les plus récents seulement, MaxReadMessages au plus, ReadMessagesDays jours au plus.
    static constexpr int MaxReadMessages = 100;
    static constexpr int ReadMessagesDays = 14;
    QStringList readMessages(qint64 nowMs) const; // du plus récent au plus ancien
    bool isRead(const QString &id) const;
    QStringList addReadMessages(const QStringList &ids, qint64 nowMs); // ceux qui ne l'étaient pas encore
    // Messages non lus (identifiants), retrouvés au prochain lancement ; MaxUnreadMessages au plus (les derniers)
    static constexpr int MaxUnreadMessages = 1000;
    QStringList unreadMessages() const;
    void setUnreadMessages(const QStringList &ids);

private:
    QString key(const QString &name) const { return m_prefix + name; } // clé propre à la conversation

    QSettings &m_settings;
    QString m_conversation, m_prefix;
    // personKey et personOf déchiffrent (et dérivent une clé) : demandés pour chaque enregistrement de jeu rejoué,
    // ils sont gardés tant que les valeurs enregistrées sont les mêmes (écrites ici, ou par un autre GroupStore sur
    // les mêmes réglages : les certificats sont communs à toutes les conversations)
    struct Cached
    {
        bool valid = false;
        const void *vault = nullptr; // coffre qui a déchiffré (cf. Vault::current)
        QVariant stored, other;      // valeurs telles qu'enregistrées (chiffrées)
        QByteArray person;
    };
    mutable Cached m_personKey;
    mutable QHash<QString, Cached> m_personOf; // adresse -> personne
};
