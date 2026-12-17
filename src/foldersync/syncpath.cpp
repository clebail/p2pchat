#include "syncpath.h"

#include <QCoreApplication>
#include <QRegularExpression>
#include <QStringList>

namespace FolderSync {

namespace {

bool internalName(const QString &name)
{
    return name.startsWith(QLatin1String(InternalPrefix), Qt::CaseInsensitive);
}

} // namespace

bool isInternal(const QString &path)
{
    const QStringList names = path.split(QLatin1Char('/'));
    for (const QString &name : names)
        if (internalName(name))
            return true;
    return false;
}

QString checkPath(const QString &path, QString *why)
{
    const auto refuse = [why](const QString &reason) {
        if (why)
            *why = reason;
        return QString();
    };
    if (path.isEmpty())
        return refuse(Texts::tr("chemin vide"));
    const QString canonical = path.normalized(QString::NormalizationForm_C);
    if (canonical.toUtf8().size() > MaxPathBytes)
        return refuse(Texts::tr("chemin trop long"));
    if (canonical.startsWith(QLatin1Char('/')))
        return refuse(Texts::tr("chemin absolu"));
    if (canonical.contains(QLatin1Char('\\')))
        return refuse(Texts::tr("barre oblique inverse dans le nom (séparateur sous Windows)"));
    const QStringList names = canonical.split(QLatin1Char('/'));
    if (names.size() > MaxDepth)
        return refuse(Texts::tr("trop de sous-dossiers"));
    // Caractères de contrôle, interdits sous Windows, et de mise en forme du sens d'écriture (« photo<RLO>gpj.exe »
    // s'afficherait « photoexe.jpg »), comme Files::sanitizeName ; mais ici on refuse au lieu de remplacer : le nom
    // doit être le même sur tous les postes
    static const QRegularExpression forbidden(
        QStringLiteral("[\\x00-\\x1f\\x7f-\\x9f<>:\"|?*\\x{2028}-\\x{202e}\\x{2066}-\\x{2069}]"));
    // Noms réservés sous Windows (CON, NUL, COM1…), avec ou sans extension
    static const QRegularExpression reserved(QStringLiteral("^(con|prn|aux|nul|com[1-9]|lpt[1-9])(\\..*)?$"),
                                             QRegularExpression::CaseInsensitiveOption);
    for (const QString &name : names) {
        if (name.isEmpty())
            return refuse(Texts::tr("élément vide dans le chemin"));
        if (name == QLatin1String(".") || name == QLatin1String(".."))
            return refuse(Texts::tr("« . » ou « .. » dans le chemin"));
        if (name.toUtf8().size() > MaxNameBytes)
            return refuse(Texts::tr("nom trop long"));
        if (forbidden.match(name).hasMatch())
            return refuse(Texts::tr("caractère interdit dans le nom"));
        if (name.endsWith(QLatin1Char('.')) || name.endsWith(QLatin1Char(' ')))
            return refuse(Texts::tr("nom terminé par un point ou une espace (refusé par Windows)"));
        if (reserved.match(name).hasMatch())
            return refuse(Texts::tr("nom réservé par Windows"));
        if (internalName(name))
            return refuse(Texts::tr("nom réservé à P2P Chat"));
    }
    return canonical;
}

QString foldedPath(const QString &path)
{
    return path.normalized(QString::NormalizationForm_C).toCaseFolded();
}

} // namespace FolderSync
