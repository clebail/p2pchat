#include "browserhost.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QProcess>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>

#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#else
#include <cerrno>
#include <unistd.h>
#endif

namespace Passwords::BrowserHost {

namespace {

constexpr quint32 MaxMessage = 1024 * 1024; // vers le navigateur : sa limite ; de lui : bien assez

void writeOut(const QJsonObject &message)
{
    const QByteArray bytes = frame(message);
    std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stdout);
    std::fflush(stdout);
}

} // namespace

bool isHostCall(int argc, char *argv[])
{
    for (int i = 1; i < argc; ++i)
        if (std::strncmp(argv[i], "chrome-extension://", 19) == 0)
            return true;
    return false;
}

QString serverName(const QString &dataDir)
{
    // Court (chemin de socket Unix limité) et propre au dossier de données, comme singleinstance.cpp
    return QStringLiteral("p2pchat-pw-") +
           QString::fromLatin1(QCryptographicHash::hash(QDir(dataDir).absolutePath().toUtf8(),
                                                        QCryptographicHash::Sha256)
                                   .toHex()
                                   .left(16));
}

QByteArray frame(const QJsonObject &message)
{
    const QByteArray json = QJsonDocument(message).toJson(QJsonDocument::Compact);
    const auto size = std::uint32_t(json.size());
    QByteArray out(4, '\0');
    std::memcpy(out.data(), &size, 4); // ordre des octets de la machine, comme le navigateur
    return out + json;
}

QList<QJsonObject> unframe(QByteArray &rest)
{
    QList<QJsonObject> out;
    while (rest.size() >= 4) {
        std::uint32_t size = 0;
        std::memcpy(&size, rest.constData(), 4);
        if (size > MaxMessage) {
            rest.clear(); // flux incohérent : abandonné
            break;
        }
        if (quint32(rest.size()) < 4 + size)
            break;
        out << QJsonDocument::fromJson(rest.mid(4, int(size))).object();
        rest.remove(0, int(4 + size));
    }
    return out;
}

int run(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName("p2pchat");
    QCoreApplication::setApplicationName("p2pchat");
#ifdef Q_OS_WIN
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    QString origin;
    for (int i = 1; i < argc; ++i)
        if (std::strncmp(argv[i], "chrome-extension://", 19) == 0)
            origin = QString::fromLatin1(argv[i]);
    const QString name = serverName(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));

    QLocalSocket socket;
    QObject::connect(&socket, &QLocalSocket::readyRead, &app, [&socket] {
        while (socket.canReadLine()) {
            const QJsonObject answer = QJsonDocument::fromJson(socket.readLine()).object();
            if (!answer.isEmpty())
                writeOut(answer);
        }
    });
    const auto connected = [&]() {
        if (socket.state() == QLocalSocket::ConnectedState)
            return true;
        socket.abort();
        socket.connectToServer(name);
        if (!socket.waitForConnected(1000))
            return false;
        socket.write(QJsonDocument(QJsonObject{{"t", "hello"}, {"origin", origin}}).toJson(QJsonDocument::Compact) +
                     '\n');
        return true;
    };
    const auto onMessage = [&](const QJsonObject &message) {
        QJsonObject answer;
        if (message.contains("id"))
            answer.insert("id", message.value("id"));
        if (message.value("t").toString() == "launch") {
            answer.insert("ok", QProcess::startDetached(QCoreApplication::applicationFilePath(), {}));
            writeOut(answer);
        } else if (!connected()) {
            answer.insert("error", "not-running");
            writeOut(answer);
        } else {
            socket.write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
        }
    };

    // Entrée standard lue à part (bloquante, et un tube n'est pas surveillable par Qt sous Windows) ; chaque
    // message passé au fil principal. Fermée : le navigateur ne veut plus de nous.
    std::thread([&app, onMessage] {
        QByteArray rest;
        char buffer[4096];
        for (;;) {
            // read et non fread : rend ce qui est arrivé, sans attendre que le tampon soit plein
#ifdef Q_OS_WIN
            const int n = _read(0, buffer, sizeof buffer);
#else
            const ssize_t n = ::read(0, buffer, sizeof buffer);
            if (n < 0 && errno == EINTR)
                continue;
#endif
            if (n <= 0)
                break;
            rest.append(buffer, int(n));
            for (const QJsonObject &message : unframe(rest))
                QMetaObject::invokeMethod(&app, [onMessage, message] { onMessage(message); }, Qt::QueuedConnection);
        }
        QMetaObject::invokeMethod(&app, &QCoreApplication::quit, Qt::QueuedConnection);
    }).detach();
    return app.exec();
}

QJsonObject manifest(const QString &executable)
{
    return {{"name", Name},
            {"description", "P2P Chat"},
            {"path", QDir::toNativeSeparators(executable)},
            {"type", "stdio"},
            {"allowed_origins", QJsonArray{QStringLiteral("chrome-extension://%1/").arg(ExtensionId)}}};
}

QStringList install(const QString &executable, const QString &dataDir, const QString &home, QString *error)
{
    const QByteArray json = QJsonDocument(manifest(executable)).toJson();
    const QString file = QString::fromLatin1(Name) + ".json";
    QStringList written;
    const auto writeFile = [&](const QString &dir) {
        QSaveFile f(QDir(dir).filePath(file));
        if (!QDir().mkpath(dir) || !f.open(QIODevice::WriteOnly) || f.write(json) != json.size() || !f.commit()) {
            if (error)
                *error = f.errorString();
            return false;
        }
        written << f.fileName();
        return true;
    };
#if defined(Q_OS_WIN)
    Q_UNUSED(home)
    if (!writeFile(dataDir))
        return {};
    const QString path = QDir::toNativeSeparators(QDir(dataDir).filePath(file));
    for (const char *browser : {"Google\\Chrome", "Chromium", "BraveSoftware\\Brave-Browser", "Microsoft\\Edge"}) {
        const QString key = QStringLiteral("HKEY_CURRENT_USER\\Software\\%1\\NativeMessagingHosts\\%2")
                                .arg(QLatin1String(browser), QLatin1String(Name));
        QSettings registry(key, QSettings::NativeFormat);
        registry.setValue("Default", path);
        registry.sync();
        written << key;
    }
#else
    Q_UNUSED(dataDir)
#if defined(Q_OS_MACOS)
    const QString base = home + "/Library/Application Support/";
    const QStringList browsers{"Google/Chrome", "Chromium", "BraveSoftware/Brave-Browser", "Microsoft Edge"};
#else
    const QString base = home + "/.config/";
    const QStringList browsers{"google-chrome", "chromium", "BraveSoftware/Brave-Browser", "microsoft-edge"};
#endif
    // Chrome toujours ; les autres s'ils sont là
    for (const QString &browser : browsers)
        if (browser == browsers.first() || QDir(base + browser).exists())
            if (!writeFile(base + browser + "/NativeMessagingHosts"))
                return {};
#endif
    return written;
}

bool extractExtension(const QString &dir, QString *error)
{
    QDir(dir).removeRecursively();
    QDirIterator it(":/browser-extension", QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString source = it.next();
        const QString target = dir + source.mid(QStringLiteral(":/browser-extension").size());
        QFile in(source);
        QSaveFile out(target);
        if (!QDir().mkpath(QFileInfo(target).absolutePath()) || !in.open(QIODevice::ReadOnly) ||
            !out.open(QIODevice::WriteOnly) || out.write(in.readAll()) != in.size() || !out.commit()) {
            if (error)
                *error = out.errorString();
            return false;
        }
    }
    return QFileInfo::exists(dir + "/manifest.json");
}

} // namespace Passwords::BrowserHost
