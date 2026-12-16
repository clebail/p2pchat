#pragma once
#include "terminalfilter.h"

#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <functional>
#include <memory>

class QLocalServer;
class QLocalSocket;

// Console partagée entre deux membres (Linux, macOS, Windows).
//
// Hôte (A) : un shell tourne dans un pseudo-terminal chez A (ConPTY sous Windows). Sa sortie s'affiche dans une
// fenêtre de terminal locale et part vers l'invité ; les frappes des deux côtés arrivent dans
// le shell (celles de l'invité seulement si A lui a donné le contrôle).
// Invité (B) : une fenêtre de terminal locale sert de miroir de la console de A.
//
// Chaque fenêtre exécute `p2pchat --terminal <socket>` (cf. terminalclient.h), reliée à cette
// session par un socket local (tube nommé sous Windows).
// Ce qui dépend du système (fenêtre de terminal, pseudo-terminal) est dans terminalsession_unix.cpp
// et terminalsession_win.cpp. Les échanges avec l'autre membre passent par la connexion
// chiffrée existante, en messages JSON :
//   term-offer {sid, ctl}  A -> B   proposition (ctl : B pourra taper)
//   term-accept / term-refuse {sid}  B -> A
//   term-data {sid, d, o}  A -> B affichage, o = position dans le flux ; B -> A frappes (base64)
//   term-data {sid, o, gap}  A -> B  affichage perdu jusqu'à o (coupure trop longue)
//   term-resize {sid, c, r}  B -> A  taille de la fenêtre de B
//   term-ctl {sid, ctl}    A -> B   contrôle donné / retiré
//   term-resume {sid, o}   après une reconnexion : B indique jusqu'où il a reçu l'affichage,
//                          A renvoie la suite ; A l'envoie aussi (sans o) pour signaler qu'il est là
//   term-end {sid}         dans les deux sens
//
// Coupure de la liaison : la session reste ouverte jusqu'à 2 minutes. L'hôte continue de
// travailler normalement et garde le dernier mégaoctet d'affichage ; les frappes de l'invité
// sont ignorées pendant la coupure.
//
// L'autre membre peut être malveillant : chaque côté vérifie lui-même ce qu'il reçoit. Ce que l'hôte fait
// afficher chez l'invité est filtré (terminalfilter.h) ; un invité qui ne lit plus, ou qui redemande sans cesse
// l'affichage, ne fige pas la console de l'hôte et ne remplit pas sa mémoire.
class TerminalSession : public QObject
{
    Q_OBJECT
public:
    enum Role { Host, Guest };

    TerminalSession(Role role, const QString &sid, const QString &peerOnion, const QString &peerNick, bool control,
                    QObject *parent = nullptr);
    ~TerminalSession() override;

    // Ouvre la fenêtre de terminal locale (et lance le shell côté hôte)
    bool start(QString *error);

    Role role() const { return m_role; }
    QString sid() const { return m_sid; }
    QString peerOnion() const { return m_peerOnion; }
    QString peerNick() const { return m_peerNick; }
    bool control() const { return m_control; }
    bool isEnded() const { return m_ended; }

    // Octets en attente d'envoi vers l'autre membre (pour ralentir le shell si Tor ne suit pas)
    void setBacklogProbe(std::function<qint64()> probe) { m_backlog = std::move(probe); }

    void setControl(bool control); // hôte : donne / retire la main ; invité : appliqué à réception
    void setLinkDown();            // liaison avec l'autre membre perdue : attente de son retour
    void setLinkUp();              // liaison (r)établie : reprise là où l'invité en était
    void handlePeerMessage(const QJsonObject &obj);
    void end(const QString &reason, bool notifyPeer = true);

signals:
    void sendToPeer(const QJsonObject &obj);
    void finished(const QString &reason); // émis une seule fois

private:
    void onLocalConnection();
    void onLocalReadyRead();
    void sendLocal(char type, const QByteArray &payload);
    void updateTitle();

    // Hôte : shell dans un pseudo-terminal (propre à chaque système)
    static bool launchTerminal(const QStringList &clientArgs, QString *error);
    bool spawnShell(QString *error);
    void writePty(const QByteArray &data);
    qsizetype pendingKeys() const; // frappes que le shell n'a pas encore prises
    void dropPendingKeys();
    void resizePty(int cols, int rows);
    void setShellOutputPaused(bool paused); // Tor ne suit pas : le shell attend
    bool shellOutputPaused() const;
    void stopShell();
    // Hôte, commun
    void onShellOutput(const QByteArray &data);
    void flushRemote(bool all = false); // all : sans attendre que l'autre membre suive
    void watchBackpressure();
    bool remoteLate(qint64 limit) const; // l'autre membre (Tor) ne suit pas
    bool localLate(qint64 limit) const;  // la fenêtre de terminal ne suit pas
    void onLocalWritten();
    void applySize();
    void receiveOutput(qint64 offset, const QByteArray &data, bool gap); // invité

    Role m_role;
    QString m_sid, m_peerOnion, m_peerNick;
    bool m_control;
    bool m_ended = false;

    QLocalServer *m_server = nullptr;
    QLocalSocket *m_local = nullptr;
    QByteArray m_localIn;
    QByteArray m_localPending; // affichage reçu avant l'ouverture de la fenêtre
    QTimer m_connectTimeout;
    qint64 m_lastReadOnlyNotice = 0;

    struct Shell; // pseudo-terminal du shell (hôte), défini par chaque système
    std::shared_ptr<Shell> m_shell;
    QTimer m_flushTimer, m_backpressureTimer, m_resizeTimer;
    QElapsedTimer m_pausedSince;
    bool m_guestStalled = false; // l'invité ne suit plus depuis longtemps : on ne l'attend plus

    // Liaison avec l'autre membre
    bool m_linkUp = true;
    QTimer m_graceTimer;
    // Hôte : affichage récent, numéroté depuis le début de la session
    QByteArray m_history;        // derniers octets produits par le shell
    qint64 m_historyStart = 0;   // position du premier octet de m_history
    qint64 m_sentOffset = 0;     // prochain octet à envoyer à l'invité
    bool m_awaitingResume = false; // après une coupure : on attend la position de l'invité
    // Invité
    qint64 m_received = 0;       // octets d'affichage reçus sans trou
    bool m_resumeRequested = false;
    bool m_windowBehind = false; // la fenêtre ne suit pas : affichage redemandé quand elle aura rattrapé
    TerminalFilter m_filter;
    int m_lastCols = 0, m_lastRows = 0;
    std::function<qint64()> m_backlog;
    int m_localCols = 0, m_localRows = 0, m_remoteCols = 0, m_remoteRows = 0;
};
