#pragma once
#include <QObject>
#include <QProcess>
#include <QTcpSocket>
#include <QTimer>

// Lance une instance privée de tor (sans toucher à un éventuel service système) :
//  - un proxy SOCKS local pour joindre le correspondant ;
//  - un service onion qui redirige vers notre port local => on est joignable
//    derrière n'importe quelle box / NAT / CGNAT, sans configuration.
// Les connexions sortantes de tor sont limitées aux ports 443 et 80.
//
// Le service onion est créé par la connexion de contrôle de tor (ADD_ONION), avec la clé que nous gardons
// (setServiceKey : dans la configuration, chiffrée par le coffre) : tor ne l'écrit pas sur le disque. Sans clé,
// tor en crée une (serviceKeyCreated : à garder, l'adresse onion en dépend). Une clé laissée par les versions
// précédentes (HiddenServiceDir, dossier hs/) est reprise (serviceKeyCreated), puis effacée par removeLegacyKey
// une fois gardée : l'adresse ne change pas.
class TorService : public QObject
{
    Q_OBJECT
public:
    TorService(const QString &dataDir, quint16 localPort, QObject *parent = nullptr);
    ~TorService() override;

    void setServiceKey(const QByteArray &key) { m_serviceKey = key; } // « ED25519-V3:<base64> » ; vide : nouvelle
    void start();
    bool isReady() const { return m_ready; }
    QString onionAddress() const { return m_onion; } // "xxxx.onion"
    quint16 socksPort() const { return m_socksPort; }

    static constexpr quint16 OnionPort = 443; // port virtuel du service onion
    static QString findExecutable();
    // Clé du dossier hs/ des versions précédentes (fichier hs_ed25519_secret_key de tor) ; vide : aucune
    static QByteArray legacyServiceKey(const QString &dataDir);
    // Efface le dossier hs/, s'il contient bien cette clé (à appeler une fois la clé gardée ailleurs)
    static void removeLegacyKey(const QString &dataDir, const QByteArray &key);

signals:
    void progress(int percent, const QString &summary);
    void serviceKeyCreated(const QByteArray &key); // nouvelle, ou reprise d'une version précédente : à garder
    void ready(const QString &onion);
    void failed(const QString &error);

private:
    void onOutput();
    void connectControl();
    void onControlData();
    void onControlReply(const QList<QByteArray> &lines);
    void checkReady();
    void fail(const QString &error);

    QString m_dataDir;
    quint16 m_localPort;
    quint16 m_socksPort = 0;
    QProcess m_process;
    QByteArray m_buffer;
    QString m_onion, m_lastProblem;
    bool m_ready = false, m_failed = false, m_bootstrapped = false;

    // Connexion de contrôle : authentification (cookie), puis ADD_ONION
    QTimer m_controlPoll; // en attendant que tor écrive le port de contrôle
    int m_controlTries = 0;
    QTcpSocket m_control;
    QByteArray m_controlBuffer;
    QList<QByteArray> m_reply; // lignes de la réponse en cours
    enum class Step { None, Authenticate, AddOnion, Done } m_step = Step::None;
    QByteArray m_serviceKey;
    bool m_fromLegacy = false;
};
