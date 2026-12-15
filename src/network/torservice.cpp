#include "torservice.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTcpServer>

#ifdef Q_OS_ANDROID
#  include <QJniObject>
#endif

namespace {

quint16 freeLocalPort()
{
    QTcpServer s;
    s.listen(QHostAddress::LocalHost, 0);
    return s.serverPort();
}

// Chemin pour le torrc : barres obliques (acceptées partout) et guillemets (espaces)
QString torPath(const QString &p)
{
    QString s = QDir::fromNativeSeparators(QDir(p).absolutePath());
    s.replace('\\', "\\\\").replace('"', "\\\"");
    return '"' + s + '"';
}

void makePrivateDir(const QString &path)
{
    QDir().mkpath(path);
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
}

} // namespace

TorService::TorService(const QString &dataDir, quint16 localPort, QObject *parent)
    : QObject(parent), m_dataDir(dataDir), m_localPort(localPort)
{
    m_process.setProcessChannelMode(QProcess::MergedChannels);
    connect(&m_process, &QProcess::readyRead, this, &TorService::onOutput);
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            fail(tr("impossible de lancer tor (%1)").arg(m_process.program()));
    });
    connect(&m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this, [this] {
        fail(m_lastProblem.isEmpty() ? tr("tor s'est arrêté") : tr("tor s'est arrêté : %1").arg(m_lastProblem));
    });
    m_controlPoll.setInterval(100);
    connect(&m_controlPoll, &QTimer::timeout, this, &TorService::connectControl);
    connect(&m_control, &QTcpSocket::connected, this, [this] {
        QFile cookie(m_dataDir + "/control-cookie");
        if (!cookie.open(QIODevice::ReadOnly)) {
            fail(tr("cookie de contrôle de tor illisible"));
            return;
        }
        m_step = Step::Authenticate;
        m_control.write("AUTHENTICATE " + cookie.readAll().toHex() + "\r\n");
    });
    connect(&m_control, &QTcpSocket::readyRead, this, &TorService::onControlData);
    connect(&m_control, &QTcpSocket::disconnected, this, [this] {
        if (m_step != Step::None) // le service onion disparaît avec la connexion
            fail(tr("tor a fermé la connexion de contrôle"));
    });
    connect(&m_control, &QAbstractSocket::errorOccurred, this, [this] {
        if (m_step != Step::None || m_failed)
            return;
        if (++m_controlTries > 600) // une minute
            fail(tr("tor n'ouvre pas sa connexion de contrôle"));
        else
            m_controlPoll.start(); // pas encore prêt : on réessaie
    });
}

TorService::~TorService()
{
    m_control.disconnect(this);
    m_control.abort();
    if (m_process.state() != QProcess::NotRunning) {
        m_process.disconnect(this);
        m_process.terminate();
        if (!m_process.waitForFinished(3000))
            m_process.kill();
        m_process.waitForFinished(1000);
    }
}

QString TorService::findExecutable()
{
    // 1. Chemin forcé dans la configuration
    const QString forced = QSettings().value("torPath").toString();
    if (!forced.isEmpty() && QFileInfo(forced).isExecutable())
        return forced;

#ifdef Q_OS_ANDROID
    // Livré dans l'APK comme une bibliothèque (seul dossier d'où Android laisse lancer un programme), extrait à
    // l'installation dans le dossier des bibliothèques natives de l'appli (cf. android/build-deps.sh)
    const QJniObject context = QNativeInterface::QAndroidApplication::context();
    const QJniObject info = context.callObjectMethod("getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;");
    const QString libDir = info.getObjectField<jstring>("nativeLibraryDir").toString();
    const QString bundled = libDir + QStringLiteral("/libtor.so");
    return QFileInfo(bundled).isExecutable() ? bundled : QString();
#endif
#ifdef Q_OS_WIN
    const QString exe = "tor.exe";
#else
    const QString exe = "tor";
#endif
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString home = QDir::homePath();
    const QStringList candidates = {
        // 2. Livré avec le programme (dossier de l'exe, ou P2PChat.app/Contents/MacOS)
        appDir + "/" + exe,
        appDir + "/tor/" + exe,
        appDir + "/../Resources/tor/" + exe,
        // 3. Installations courantes
        "/opt/homebrew/bin/tor",                                        // macOS Apple Silicon (brew)
        "/usr/local/bin/tor",                                           // macOS Intel (brew)
        "/opt/local/bin/tor",                                           // MacPorts
        "/Applications/Tor Browser.app/Contents/MacOS/Tor/tor",         // Tor Browser macOS
        home + "/Desktop/Tor Browser/Browser/TorBrowser/Tor/tor.exe",   // Tor Browser Windows
        home + "/Bureau/Tor Browser/Browser/TorBrowser/Tor/tor.exe",
        "/usr/bin/tor",
        "/usr/sbin/tor",
    };
    for (const QString &c : candidates)
        if (QFileInfo(c).isExecutable() && !QFileInfo(c).isDir())
            return QFileInfo(c).canonicalFilePath();
    // 4. PATH
    return QStandardPaths::findExecutable(exe);
}

void TorService::start()
{
    const QString program = findExecutable();
    if (program.isEmpty()) {
        fail(tr("tor est introuvable sur cet ordinateur"));
        return;
    }
    makePrivateDir(m_dataDir);
    m_socksPort = freeLocalPort();

    const QString torrcPath = m_dataDir + "/torrc";
    QFile torrc(torrcPath);
    if (!torrc.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        fail(tr("impossible d'écrire %1").arg(torrcPath));
        return;
    }
    const QString conf = QStringLiteral(
        "DataDirectory %1\n"
        "SocksPort 127.0.0.1:%2\n"
        // Connexion de contrôle (service onion, cf. connectControl) : port choisi par tor, cookie
        "ControlPort auto\n"
        "ControlPortWriteToFile %3\n"
        "CookieAuthentication 1\n"
        "CookieAuthFile %4\n"
        // Uniquement des connexions sortantes vers des ports classiques
        "ReachableAddresses accept *:443, accept *:80, reject *:*\n"
        // tor s'arrête tout seul si le programme plante
        "__OwningControllerProcess %5\n"
        "AvoidDiskWrites 1\n"
        "Log notice stdout\n")
        .arg(torPath(m_dataDir))
        .arg(m_socksPort)
        .arg(torPath(m_dataDir + "/control-port"))
        .arg(torPath(m_dataDir + "/control-cookie"))
        .arg(QCoreApplication::applicationPid());
    torrc.write(conf.toUtf8());
    torrc.close();

    // --defaults-torrc vide : on ignore la configuration système éventuelle
    const QString defaults = m_dataDir + "/torrc-defaults";
    if (!QFile(defaults).open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        fail(tr("impossible d'écrire %1").arg(defaults));
        return;
    }

    m_ready = m_failed = m_bootstrapped = false;
    m_lastProblem.clear();
    m_onion.clear();
    m_step = Step::None;
    m_controlTries = 0;
    m_control.abort();
    QFile::remove(m_dataDir + "/control-port"); // celui du lancement précédent
    m_fromLegacy = false;
    if (m_serviceKey.isEmpty()) {
        m_serviceKey = legacyServiceKey(m_dataDir);
        m_fromLegacy = !m_serviceKey.isEmpty();
    }
    emit progress(0, tr("lancement"));
    m_process.start(program, {"-f", torrcPath, "--defaults-torrc", defaults});
    m_controlPoll.start();
}

QByteArray TorService::legacyServiceKey(const QString &dataDir)
{
    // Format de tor : en-tête de 32 octets, puis la clé secrète étendue (64 octets)
    QFile f(dataDir + "/hs/hs_ed25519_secret_key");
    if (!f.open(QIODevice::ReadOnly))
        return {};
    const QByteArray data = f.readAll();
    if (data.size() != 96 || !data.startsWith("== ed25519v1-secret: type0 =="))
        return {};
    return "ED25519-V3:" + data.mid(32).toBase64();
}

void TorService::removeLegacyKey(const QString &dataDir, const QByteArray &key)
{
    if (!key.isEmpty() && legacyServiceKey(dataDir) == key)
        QDir(dataDir + "/hs").removeRecursively();
}

void TorService::connectControl()
{
    m_controlPoll.stop();
    if (m_failed || m_step != Step::None || m_control.state() != QAbstractSocket::UnconnectedState)
        return;
    // « PORT=127.0.0.1:<port> », écrit par tor une fois le port ouvert
    QFile f(m_dataDir + "/control-port");
    const QByteArray line = f.open(QIODevice::ReadOnly) ? f.readAll().trimmed() : QByteArray();
    const int colon = line.lastIndexOf(':');
    const quint16 port = line.startsWith("PORT=") && colon > 0 ? line.mid(colon + 1).toUShort() : 0;
    if (port == 0) {
        if (++m_controlTries > 600) // une minute
            fail(tr("tor n'ouvre pas sa connexion de contrôle"));
        else
            m_controlPoll.start();
        return;
    }
    m_control.connectToHost(QHostAddress::LocalHost, port);
}

void TorService::onControlData()
{
    m_controlBuffer += m_control.readAll();
    int nl;
    while ((nl = m_controlBuffer.indexOf("\r\n")) >= 0) {
        const QByteArray line = m_controlBuffer.left(nl);
        m_controlBuffer.remove(0, nl + 2);
        m_reply << line;
        if (line.size() >= 4 && line.at(3) == ' ') { // dernière ligne de la réponse
            const QList<QByteArray> reply = m_reply;
            m_reply.clear();
            onControlReply(reply);
        }
    }
}

void TorService::onControlReply(const QList<QByteArray> &lines)
{
    const QByteArray &last = lines.last();
    if (!last.startsWith("250")) {
        fail(tr("tor a refusé le service onion : %1").arg(QString::fromUtf8(last.mid(4))));
        return;
    }
    if (m_step == Step::Authenticate) {
        m_step = Step::AddOnion;
        const QByteArray key = m_serviceKey.isEmpty() ? QByteArray("NEW:ED25519-V3") : m_serviceKey;
        m_control.write("ADD_ONION " + key + " Port=" + QByteArray::number(OnionPort) + ",127.0.0.1:"
                        + QByteArray::number(m_localPort) + "\r\n");
        return;
    }
    if (m_step != Step::AddOnion)
        return;
    QString serviceId;
    QByteArray created;
    for (const QByteArray &l : lines) {
        if (l.startsWith("250-ServiceID="))
            serviceId = QString::fromLatin1(l.mid(14)).trimmed();
        else if (l.startsWith("250-PrivateKey="))
            created = l.mid(15).trimmed();
    }
    static const QRegularExpression v3(QStringLiteral("^[a-z2-7]{56}\\z"));
    if (!v3.match(serviceId).hasMatch()) {
        fail(tr("adresse onion introuvable"));
        return;
    }
    m_step = Step::Done;
    m_onion = serviceId + ".onion";
    if (!created.isEmpty()) {
        m_serviceKey = created;
        emit serviceKeyCreated(created);
    } else if (m_fromLegacy) {
        emit serviceKeyCreated(m_serviceKey);
        m_fromLegacy = false;
    }
    checkReady();
}

void TorService::checkReady()
{
    if (m_ready || m_failed || !m_bootstrapped || m_step != Step::Done)
        return;
    m_ready = true;
    emit ready(m_onion);
}

void TorService::onOutput()
{
    static const QRegularExpression boot(QStringLiteral("Bootstrapped (\\d+)%[^:]*: (.*)"));
    m_buffer += m_process.readAll();
    int nl;
    while ((nl = m_buffer.indexOf('\n')) >= 0) {
        const QString line = QString::fromUtf8(m_buffer.left(nl)).trimmed();
        m_buffer.remove(0, nl + 1);
        if (line.contains("[err]") || line.contains("[warn]"))
            m_lastProblem = line.section("] ", 1);
        const auto m = boot.match(line);
        if (!m.hasMatch() || m_bootstrapped)
            continue;
        const int pct = m.captured(1).toInt();
        emit progress(pct, m.captured(2));
        if (pct == 100 && !m_bootstrapped) {
            m_bootstrapped = true;
            checkReady(); // dès que le service onion est créé
        }
    }
}

void TorService::fail(const QString &error)
{
    if (m_failed)
        return;
    m_failed = true;
    m_ready = false;
    m_controlPoll.stop();
    m_step = Step::None;
    m_control.abort();
    emit failed(error);
}
