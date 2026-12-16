#include "terminalsession.h"

#include "protocol.h"
#include "terminalframe.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QLocale>
#include <QLocalServer>
#include <QLocalSocket>
#include <QStandardPaths>
#include <QUuid>
#include <QtEndian>

namespace {

constexpr int ChunkBytes = 32 * 1024;         // affichage envoyé par message (base64 : ~43 Ko < trame max)
constexpr qint64 BacklogHigh = 256 * 1024;    // au-delà, on cesse de lire le shell…
constexpr qint64 BacklogLow = 64 * 1024;      // …jusqu'à ce que Tor ait écoulé le retard
constexpr int MaxLocalPending = 1024 * 1024;  // affichage gardé en attendant la fenêtre locale
constexpr int MaxHistory = 1024 * 1024;       // affichage gardé pour l'invité pendant une coupure
constexpr qint64 LocalHigh = 4 * 1024 * 1024; // affichage que la fenêtre locale n'a pas encore pris
constexpr qint64 LocalLow = 512 * 1024;
constexpr int StalledGuestMs = 10000;         // au-delà, le shell de l'hôte n'attend plus l'invité
constexpr qsizetype MaxGuestKeys = 512 * 1024; // frappes de l'invité en attente : il reste de la place à l'hôte
constexpr int MinGuestCols = 40, MinGuestRows = 10; // fenêtre de l'invité : pas suivie en dessous
constexpr int LinkGraceMs = 2 * 60 * 1000;    // durée maximale d'une coupure de la liaison

QByteArray frame(char type, const QByteArray &payload)
{
    QByteArray f(5, Qt::Uninitialized);
    f[0] = type;
    qToBigEndian<quint32>(quint32(payload.size()), f.data() + 1);
    return f + payload;
}

QByteArray b64(const QByteArray &b)
{
    return b.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
}

} // namespace

TerminalSession::TerminalSession(Role role, const QString &sid, const QString &peerOnion, const QString &peerNick,
                                 bool control, QObject *parent)
    // Pseudo sans caractères de contrôle : il part dans le titre, les avis et l'environnement du shell
    : QObject(parent), m_role(role), m_sid(sid), m_peerOnion(peerOnion), m_peerNick(Protocol::cleanNick(peerNick)),
      m_control(control)
{
    m_connectTimeout.setSingleShot(true);
    m_connectTimeout.setInterval(20000);
    connect(&m_connectTimeout, &QTimer::timeout, this,
            [this] { end(tr("la fenêtre de terminal ne s'est pas ouverte")); });

    m_flushTimer.setSingleShot(true);
    m_flushTimer.setInterval(20); // regroupe les petites écritures du shell
    connect(&m_flushTimer, &QTimer::timeout, this, [this] { flushRemote(); });

    m_resizeTimer.setSingleShot(true);
    m_resizeTimer.setInterval(50); // l'invité peut annoncer des tailles en rafale : la dernière compte
    connect(&m_resizeTimer, &QTimer::timeout, this, &TerminalSession::applySize);

    m_graceTimer.setSingleShot(true);
    m_graceTimer.setInterval(LinkGraceMs);
    connect(&m_graceTimer, &QTimer::timeout, this, [this] { end(tr("liaison avec %1 perdue").arg(m_peerNick), false); });

    m_backpressureTimer.setInterval(100);
    connect(&m_backpressureTimer, &QTimer::timeout, this, &TerminalSession::watchBackpressure);
}

bool TerminalSession::remoteLate(qint64 limit) const
{
    return m_linkUp && m_backlog && m_backlog() > limit;
}

bool TerminalSession::localLate(qint64 limit) const
{
    return m_local && m_local->bytesToWrite() > limit;
}

// Tant que l'invité ou la fenêtre locale sont en retard
void TerminalSession::watchBackpressure()
{
    const bool late = remoteLate(BacklogLow);
    if (!late) {
        m_guestStalled = false;
    } else if (shellOutputPaused() && !m_guestStalled && m_pausedSince.elapsed() > StalledGuestMs) {
        // Il garderait la console de l'hôte figée : elle continue, il recevra la suite s'il revient
        m_guestStalled = true;
        sendLocal('M', tr("%1 ne suit plus l'affichage : la console continue sans l'attendre.").arg(m_peerNick).toUtf8());
    }
    if (shellOutputPaused() && !localLate(LocalLow) && (!late || m_guestStalled))
        setShellOutputPaused(false);
    if (!late)
        flushRemote();
    if (!shellOutputPaused() && !late)
        m_backpressureTimer.stop();
}

TerminalSession::~TerminalSession()
{
    blockSignals(true); // pas de signaux pendant la destruction
    end(tr("session fermée"), false);
}

bool TerminalSession::start(QString *error)
{
    // Nom aléatoire propre à cette session (pas le sid, connu de l'autre membre)
    const QString name = QStringLiteral("p2pchat-%1.sock")
                             .arg(QString::fromLatin1(QUuid::createUuid().toRfc4122().toHex().left(16)));
#ifdef Q_OS_WIN
    const QString path = name; // tube nommé \\.\pipe\p2pchat-….sock
#else
#  ifdef Q_OS_MACOS
    QString dir = QDir::tempPath(); // $TMPDIR : propre à l'utilisateur
#  else
    QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (dir.isEmpty())
        dir = QDir::tempPath();
#  endif
    // Court : le chemin d'un socket Unix est limité (104 octets sous macOS, 108 sous Linux)
    QString path = dir + '/' + name;
    if (QFile::encodeName(path).size() >= 100)
        path = QStringLiteral("/tmp/") + name;
#endif
    QLocalServer::removeServer(path);
    m_server = new QLocalServer(this);
    m_server->setSocketOptions(QLocalServer::UserAccessOption); // lisible par cet utilisateur seulement
    if (!m_server->listen(path)) {
        if (error)
            *error = tr("socket local impossible : %1").arg(m_server->errorString());
        return false;
    }
    connect(m_server, &QLocalServer::newConnection, this, &TerminalSession::onLocalConnection);

    if (m_role == Host && !spawnShell(error))
        return false;

    const QString title = m_role == Host ? tr("Console partagée avec %1").arg(m_peerNick)
                                         : tr("Console de %1").arg(m_peerNick);
    // Langue de l'interface (cf. Language::apply) : la fenêtre de console n'a pas de traductions Qt
    const QString language = QLocale().language() == QLocale::French ? QStringLiteral("fr") : QStringLiteral("en");
    if (!launchTerminal({"--terminal", m_server->fullServerName(), title, language}, error))
        return false;
    m_connectTimeout.start();
    return true;
}

void TerminalSession::onLocalConnection()
{
    while (QLocalSocket *s = m_server->nextPendingConnection()) {
        if (m_local || m_ended) { // une seule fenêtre par session
            s->abort();
            s->deleteLater();
            continue;
        }
        m_local = s;
        m_connectTimeout.stop();
        connect(s, &QLocalSocket::readyRead, this, &TerminalSession::onLocalReadyRead);
        connect(s, &QLocalSocket::bytesWritten, this, &TerminalSession::onLocalWritten);
        connect(s, &QLocalSocket::disconnected, this, [this] {
            end(tr("vous avez fermé la console"));
        });
        updateTitle();
        if (m_role == Host)
            sendLocal('M', (m_control ? tr("Console partagée avec %1, qui peut taper des commandes.")
                                      : tr("Console partagée avec %1, en lecture seule."))
                               .arg(m_peerNick)
                               .toUtf8()
                           + tr(" Tapez « exit » pour arrêter.").toUtf8());
        else
            sendLocal('M', (m_control ? tr("Console de %1 : vous pouvez taper des commandes.")
                                      : tr("Console de %1 : lecture seule."))
                               .arg(m_peerNick)
                               .toUtf8());
        if (!m_localPending.isEmpty()) {
            sendLocal('D', m_localPending);
            m_localPending.clear();
        }
    }
}

void TerminalSession::onLocalReadyRead()
{
    m_localIn += m_local->readAll();
    while (m_localIn.size() >= 5) {
        const quint32 len = qFromBigEndian<quint32>(m_localIn.constData() + 1);
        if (len > TerminalFrame::MaxPayload) {
            end(tr("trame locale invalide"));
            return;
        }
        if (quint32(m_localIn.size()) < 5 + len)
            break;
        const char type = m_localIn.at(0);
        const QByteArray payload = m_localIn.mid(5, int(len));
        m_localIn.remove(0, int(5 + len));

        if (type == 'D') {
            if (m_role == Host) {
                writePty(payload);
            } else if (!m_linkUp) {
                // Pas de frappes mises en attente : les exécuter plus tard, à l'aveugle, serait dangereux
                const qint64 now = QDateTime::currentMSecsSinceEpoch();
                if (now - m_lastReadOnlyNotice > 5000) {
                    m_lastReadOnlyNotice = now;
                    sendLocal('M', tr("Liaison coupée : frappes ignorées en attendant la reconnexion.").toUtf8());
                }
            } else if (m_control) {
                emit sendToPeer({{"t", "term-data"}, {"sid", m_sid}, {"d", QString::fromLatin1(b64(payload))}});
            } else {
                const qint64 now = QDateTime::currentMSecsSinceEpoch();
                if (now - m_lastReadOnlyNotice > 5000) {
                    m_lastReadOnlyNotice = now;
                    sendLocal('M', tr("Lecture seule : %1 ne vous a pas donné la main.").arg(m_peerNick).toUtf8());
                }
            }
        } else if (type == 'R' && payload.size() == 4) {
            const int cols = qFromBigEndian<quint16>(payload.constData());
            const int rows = qFromBigEndian<quint16>(payload.constData() + 2);
            if (m_role == Host) {
                m_localCols = cols;
                m_localRows = rows;
                applySize();
            } else {
                m_lastCols = cols;
                m_lastRows = rows;
                if (m_linkUp)
                    emit sendToPeer({{"t", "term-resize"}, {"sid", m_sid}, {"c", cols}, {"r", rows}});
            }
        }
    }
}

void TerminalSession::sendLocal(char type, const QByteArray &payload)
{
    if (m_local && m_local->state() == QLocalSocket::ConnectedState) {
        if (type != 'D' && localLate(2 * LocalHigh))
            return; // avis et titres en rafale, fenêtre bloquée
        m_local->write(frame(type, payload));
    } else if (type == 'D' && m_localPending.size() < MaxLocalPending) {
        m_localPending += payload;
    }
}

void TerminalSession::updateTitle()
{
    QString title;
    if (m_role == Host)
        title = (m_control ? tr("Console partagée avec %1 — %1 peut taper")
                           : tr("Console partagée avec %1 — lecture seule pour %1"))
                    .arg(m_peerNick);
    else
        title = tr("Console de %1 — %2").arg(m_peerNick, m_control ? tr("contrôle") : tr("lecture seule"));
    sendLocal('T', title.toUtf8());
}

void TerminalSession::setControl(bool control)
{
    if (m_ended || control == m_control)
        return;
    m_control = control;
    updateTitle();
    if (m_role == Host) {
        if (!control)
            dropPendingKeys(); // ce que l'invité a tapé d'avance ne s'exécutera pas une fois la main retirée
        emit sendToPeer({{"t", "term-ctl"}, {"sid", m_sid}, {"ctl", control}});
        sendLocal('M', (control ? tr("%1 peut maintenant taper des commandes.")
                                : tr("%1 ne peut plus taper de commandes (lecture seule)."))
                           .arg(m_peerNick)
                           .toUtf8());
    } else {
        sendLocal('M', (control ? tr("%1 vous a donné la main.") : tr("%1 vous a retiré la main (lecture seule)."))
                           .arg(m_peerNick)
                           .toUtf8());
    }
}

void TerminalSession::handlePeerMessage(const QJsonObject &o)
{
    if (m_ended)
        return;
    const QString type = o.value("t").toString();
    if (type == "term-data") {
        const QByteArray data = QByteArray::fromBase64(o.value("d").toString().toLatin1(), QByteArray::Base64UrlEncoding);
        if (m_role == Guest) {
            const QJsonValue at = o.value("o");
            if (!at.isUndefined() && !(at.isDouble() && Protocol::Message::validTimestamp(at.toDouble())))
                return; // position absurde
            receiveOutput(at.isUndefined() ? -1 : Protocol::jsonInteger(at), data, o.value("gap").toBool());
        } else if (m_control && pendingKeys() < MaxGuestKeys) {
            writePty(data); // l'hôte vérifie lui-même : un invité en lecture seule ne tape rien
        }
    } else if (type == "term-resume" && m_role == Host) {
        // L'invité indique jusqu'où il a reçu : on reprend de là (dans la limite de l'historique)
        m_sentOffset = qBound(qint64(0), Protocol::jsonInteger(o.value("o")), m_historyStart + m_history.size());
        m_awaitingResume = false;
        flushRemote();
    } else if (type == "term-resize" && m_role == Host) {
        // Une fenêtre minuscule rendrait celle de l'hôte inutilisable
        m_remoteCols = qBound(MinGuestCols, o.value("c").toInt(), 1000);
        m_remoteRows = qBound(MinGuestRows, o.value("r").toInt(), 1000);
        if (!m_resizeTimer.isActive())
            m_resizeTimer.start();
    } else if (type == "term-ctl" && m_role == Guest) {
        setControl(o.value("ctl").toBool());
    } else if (type == "term-end") {
        end(m_role == Host ? tr("%1 a quitté la console").arg(m_peerNick)
                           : tr("%1 a arrêté le partage").arg(m_peerNick),
            false);
    }
}

void TerminalSession::end(const QString &reason, bool notifyPeer)
{
    if (m_ended)
        return;
    m_ended = true;
    m_connectTimeout.stop();
    m_backpressureTimer.stop();
    m_graceTimer.stop();
    m_resizeTimer.stop();
    if (m_role == Host)
        flushRemote(true); // dernier affichage du shell
    m_flushTimer.stop();
    if (notifyPeer)
        emit sendToPeer({{"t", "term-end"}, {"sid", m_sid}});

    if (m_local) {
        m_local->disconnect(this);
        if (m_local->state() == QLocalSocket::ConnectedState) {
            m_local->write(frame('E', tr("Fin du partage : %1.").arg(reason).toUtf8()));
            m_local->flush();
        }
        m_local->disconnectFromServer();
    }
    if (m_server)
        m_server->close();

    stopShell();
    emit finished(reason);
}

// ---------------------------------------------------------------- Hôte : affichage du shell

void TerminalSession::onShellOutput(const QByteArray &data)
{
    sendLocal('D', data);
    m_history += data;
    if (m_history.size() > MaxHistory) {
        const int drop = m_history.size() - MaxHistory;
        m_history.remove(0, drop);
        m_historyStart += drop;
    }
    if (m_historyStart + m_history.size() - m_sentOffset >= ChunkBytes)
        flushRemote();
    else if (!m_flushTimer.isActive())
        m_flushTimer.start();
    // Tor ou la fenêtre ne suivent pas : on cesse de lire, le shell sera bloqué en écriture (comme en SSH)
    if (!shellOutputPaused() && (localLate(LocalHigh) || (!m_guestStalled && remoteLate(BacklogHigh)))) {
        setShellOutputPaused(true);
        m_pausedSince.start();
        m_backpressureTimer.start();
    }
}

void TerminalSession::flushRemote(bool all)
{
    if (!m_linkUp || m_awaitingResume)
        return; // gardé dans m_history, envoyé à la reprise
    const qint64 end = m_historyStart + m_history.size();
    while (m_sentOffset < end) {
        if (!all && remoteLate(BacklogHigh)) { // gardé dans m_history, envoyé quand il suivra
            if (!m_backpressureTimer.isActive())
                m_backpressureTimer.start();
            return;
        }
        if (m_sentOffset < m_historyStart) { // trop en retard : le début n'est plus là
            emit sendToPeer({{"t", "term-data"}, {"sid", m_sid}, {"o", double(m_historyStart)}, {"gap", true}});
            m_sentOffset = m_historyStart;
        }
        const QByteArray chunk = m_history.mid(int(m_sentOffset - m_historyStart), ChunkBytes);
        emit sendToPeer({{"t", "term-data"},
                         {"sid", m_sid},
                         {"o", double(m_sentOffset)},
                         {"d", QString::fromLatin1(b64(chunk))}});
        m_sentOffset += chunk.size();
    }
}

void TerminalSession::receiveOutput(qint64 offset, const QByteArray &data, bool gap)
{
    if (m_windowBehind)
        return; // redemandé par onLocalWritten
    if (localLate(LocalHigh)) {
        m_windowBehind = true;
        return;
    }
    if (offset < 0) { // pas de position : flux supposé continu
        sendLocal('D', m_filter.filter(data));
        m_received += data.size();
        return;
    }
    if (gap) {
        // L'hôte n'a plus ce qui a été affiché pendant la coupure
        if (offset > m_received) {
            sendLocal('M', tr("Une partie de l'affichage a été perdue pendant la coupure "
                              "(Ctrl+L pour rafraîchir l'écran).")
                               .toUtf8());
            m_received = offset;
            m_filter.reset();
            m_resumeRequested = false;
        }
        return;
    }
    if (offset > m_received) {
        // Trou : des messages se sont perdus (changement de connexion) ; on redemande la suite
        if (!m_resumeRequested && m_linkUp) {
            m_resumeRequested = true;
            emit sendToPeer({{"t", "term-resume"}, {"sid", m_sid}, {"o", double(m_received)}});
        }
        return;
    }
    const qint64 skip = m_received - offset; // déjà reçu (renvoi après reprise)
    if (skip >= data.size())
        return;
    sendLocal('D', m_filter.filter(data.mid(int(skip))));
    m_received = offset + data.size();
    m_resumeRequested = false;
}

// Invité : la fenêtre a rattrapé son retard, on redemande ce qui n'a pas été gardé
void TerminalSession::onLocalWritten()
{
    if (!m_windowBehind || m_ended || localLate(LocalLow))
        return;
    m_windowBehind = false;
    if (m_linkUp) { // sinon, setLinkUp le fera
        m_resumeRequested = true;
        emit sendToPeer({{"t", "term-resume"}, {"sid", m_sid}, {"o", double(m_received)}});
    }
}

void TerminalSession::setLinkDown()
{
    if (m_ended || !m_linkUp)
        return;
    m_linkUp = false;
    m_awaitingResume = (m_role == Host);
    m_flushTimer.stop();
    // Le shell de l'hôte ne doit pas rester bloqué par Tor pendant la coupure
    m_backpressureTimer.stop();
    m_guestStalled = false;
    setShellOutputPaused(false);
    m_graceTimer.start();
    sendLocal('M', tr("Liaison avec %1 coupée, attente de reconnexion (2 min au plus)…").arg(m_peerNick).toUtf8());
}

void TerminalSession::setLinkUp()
{
    if (m_ended)
        return;
    const bool wasDown = !m_linkUp;
    m_linkUp = true;
    m_graceTimer.stop();
    if (wasDown)
        sendLocal('M', tr("Liaison avec %1 rétablie.").arg(m_peerNick).toUtf8());
    // Envoyé à chaque nouvelle connexion, même sans coupure annoncée : des messages ont pu se
    // perdre sur l'ancienne connexion. L'hôte attend la position de l'invité avant de reprendre.
    if (m_role == Guest) {
        m_resumeRequested = true;
        emit sendToPeer({{"t", "term-resume"}, {"sid", m_sid}, {"o", double(m_received)}});
        if (m_lastCols > 0 && m_lastRows > 0)
            emit sendToPeer({{"t", "term-resize"}, {"sid", m_sid}, {"c", m_lastCols}, {"r", m_lastRows}});
    } else {
        emit sendToPeer({{"t", "term-resume"}, {"sid", m_sid}});
    }
}

void TerminalSession::applySize()
{
    if (!m_shell)
        return;
    // Un seul shell, donc une seule taille : la plus petite des deux fenêtres
    int cols = m_localCols, rows = m_localRows;
    if (m_remoteCols > 0 && (cols == 0 || m_remoteCols < cols))
        cols = m_remoteCols;
    if (m_remoteRows > 0 && (rows == 0 || m_remoteRows < rows))
        rows = m_remoteRows;
    if (cols > 0 && rows > 0)
        resizePty(cols, rows);
}
