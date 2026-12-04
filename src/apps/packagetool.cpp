#include "packagetool.h"

#include "package.h"

#include <QCoreApplication>
#include <QFile>
#include <QTextStream>

namespace Apps::PackageTool {

namespace {
QString tr(const char *text)
{
    return QCoreApplication::translate("PackageTool", text);
}
} // namespace

int check(const QString &path, QTextStream &out, QTextStream &err)
{
    QFile f(path);
    QString error;
    const std::optional<Package> p =
        f.open(QIODevice::ReadOnly) ? Package::fromArchive(f.read(Package::MaxArchiveBytes + 1), &error)
                                    : std::nullopt;
    if (!p) {
        err << tr("Paquet refusé : %1").arg(error.isEmpty() ? f.errorString() : error) << Qt::endl;
        return 1;
    }
    out << p->icon << ' ' << p->name << " (" << p->id << ", version " << p->version << ", " << p->kind << ")\n"
        << p->description << "\n"
        << tr("Empreinte : %1").arg(p->fingerprint) << "\n"
        << tr("Auteur : %1").arg(QString::fromLatin1(p->author.toHex())) << "\n"
        << tr("Taille : %1 octets").arg(p->size) << Qt::endl;
    return 0;
}

int pack(const QString &dir, const QString &path, const QByteArray &personSeed, QTextStream &out, QTextStream &err)
{
    if (personSeed.size() != 32) {
        err << tr("Pas d'identité à signer : lancez d'abord P2P Chat une fois (ou ce poste a été délié).")
            << Qt::endl;
        return 1;
    }
    QString error;
    const QMap<QString, QByteArray> files = Package::filesOf(dir, &error);
    const QByteArray archive = files.isEmpty() ? QByteArray() : Package::pack(files, personSeed, &error);
    if (archive.isEmpty()) {
        err << tr("Paquet impossible : %1").arg(error) << Qt::endl;
        return 1;
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(archive) != archive.size()) {
        err << tr("Écriture impossible : %1").arg(f.errorString()) << Qt::endl;
        return 1;
    }
    out << tr("Paquet écrit : %1").arg(f.fileName()) << "\n"
        << tr("Empreinte : %1").arg(Package::fingerprintOf(files)) << Qt::endl;
    return 0;
}

} // namespace Apps::PackageTool
