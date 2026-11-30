#pragma once
#include <QByteArray>
#include <QList>

typedef struct evp_pkey_st EVP_PKEY;

namespace Crypto {
QByteArray randomBytes(int n);

// Encodage canonique et sans ambiguïté de ce qui est signé : chaque partie est
// précédée de sa longueur (4 octets big-endian).
QByteArray pack(const QList<QByteArray> &parts);

// Données au repos (cf. vault.h). deriveKey : une clé par usage, tirée d'une clé maîtresse (HKDF-SHA256) ;
// vide si erreur.
QByteArray deriveKey(const QByteArray &key, const QByteArray &label, int size = 32);
// ChaCha20-Poly1305 avec un nonce aléatoire : nonce (12 octets) + chiffré + tag (16 octets). La clé fait
// 32 octets ; aad est authentifié sans être chiffré (ce à quoi le chiffré est lié). seal : vide si erreur.
QByteArray seal(const QByteArray &key, const QByteArray &plain, const QByteArray &aad = {});
bool open(const QByteArray &key, const QByteArray &sealed, QByteArray &plain, const QByteArray &aad = {});
}

// Clé d'identité Ed25519 d'un poste (la graine de 32 octets est la clé privée).
namespace Ed25519 {
QByteArray generateSeed();
QByteArray publicKey(const QByteArray &seed);                    // 32 octets, vide si erreur
QByteArray sign(const QByteArray &seed, const QByteArray &message); // 64 octets, vide si erreur
bool verify(const QByteArray &publicKey, const QByteArray &message, const QByteArray &signature);
}

// Paire de clés X25519 éphémère (une par connexion => confidentialité persistante)
class KeyExchange
{
public:
    KeyExchange();
    ~KeyExchange();
    KeyExchange(const KeyExchange &) = delete;
    KeyExchange &operator=(const KeyExchange &) = delete;

    QByteArray publicKey() const;                                // 32 octets
    QByteArray sharedSecret(const QByteArray &peerPublic) const; // vide si erreur

private:
    EVP_PKEY *m_key = nullptr;
};

// Canal chiffré ChaCha20-Poly1305, une clé et un compteur par sens.
class SecureChannel
{
public:
    // psk : secret du code d'invitation, mélangé au secret Diffie-Hellman.
    // Sans le psk, impossible de dériver les clés => authentification mutuelle.
    bool init(const QByteArray &dh, const QByteArray &psk,
              const QByteArray &ourPub, const QByteArray &peerPub);
    QByteArray encrypt(const QByteArray &plain);
    bool decrypt(const QByteArray &cipher, QByteArray &plain);

private:
    QByteArray m_sendKey, m_recvKey;
    quint64 m_sendCounter = 0, m_recvCounter = 0;
};
