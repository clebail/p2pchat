#include "ignorerules.h"

#include "syncpath.h"

#include <QDir>
#include <QFile>

namespace FolderSync {

namespace {

// Motif de règle -> expression régulière entière (cf. ignorerules.h)
QString toRegex(const QString &glob)
{
    QString out;
    for (int i = 0; i < glob.size(); ++i) {
        const QChar c = glob.at(i);
        if (c == QLatin1Char('*')) {
            if (i + 1 < glob.size() && glob.at(i + 1) == QLatin1Char('*')) {
                ++i;
                // « **/ » : aucun dossier, ou n'importe lesquels
                if (i + 1 < glob.size() && glob.at(i + 1) == QLatin1Char('/')) {
                    ++i;
                    out += QStringLiteral("(?:.*/)?");
                } else {
                    out += QStringLiteral(".*");
                }
            } else {
                out += QStringLiteral("[^/]*");
            }
        } else if (c == QLatin1Char('?')) {
            out += QStringLiteral("[^/]");
        } else {
            out += QRegularExpression::escape(QString(c));
        }
    }
    return QStringLiteral("\\A(?:") + out + QStringLiteral(")\\z");
}

} // namespace

QStringList IgnoreRules::defaults()
{
    return {
        QStringLiteral("(?i).DS_Store"),   // macOS
        QStringLiteral("(?i)._*"),         // macOS, attributs sur un disque étranger
        QStringLiteral("(?i)Thumbs.db"),   // Windows
        QStringLiteral("(?i)desktop.ini"), // Windows
        QStringLiteral("~$*"),             // Microsoft Office, document ouvert
        QStringLiteral(".~lock.*#"),       // LibreOffice, document ouvert
        QStringLiteral("*.swp"),           // vim
        QStringLiteral("*~"),              // copies de sauvegarde des éditeurs
    };
}

IgnoreRules::IgnoreRules()
{
    for (const QString &line : defaults())
        add(line, nullptr);
}

IgnoreRules IgnoreRules::parse(const QString &text, QStringList *invalid)
{
    IgnoreRules rules;
    rules.m_rules.clear();
    int count = 0;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (QString line : lines) {
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        if (line.size() > MaxIgnoreLineLength || ++count > MaxIgnoreRules) {
            if (invalid)
                *invalid << line.left(80);
            continue;
        }
        rules.add(line, invalid);
    }
    for (const QString &line : defaults())
        rules.add(line, nullptr);
    return rules;
}

IgnoreRules IgnoreRules::forFolder(const QString &root, QStringList *invalid)
{
    QFile f(QDir(root).filePath(QLatin1String(IgnoreFileName)));
    if (!f.open(QIODevice::ReadOnly))
        return IgnoreRules();
    // Au plus ce que les règles permettent de toute façon
    return parse(QString::fromUtf8(f.read(qint64(MaxIgnoreRules) * (MaxIgnoreLineLength + 1))), invalid);
}

void IgnoreRules::add(const QString &line, QStringList *invalid)
{
    Rule r;
    QString glob = line;
    if (glob.startsWith(QLatin1Char('!'))) {
        r.keep = true;
        glob.remove(0, 1);
    }
    QRegularExpression::PatternOptions options = QRegularExpression::NoPatternOption;
    if (glob.startsWith(QLatin1String("(?i)"))) {
        options |= QRegularExpression::CaseInsensitiveOption;
        glob.remove(0, 4);
    }
    if (glob.endsWith(QLatin1Char('/'))) {
        r.dirOnly = true;
        glob.chop(1);
    }
    if (glob.startsWith(QLatin1Char('/'))) {
        r.anchored = true;
        glob.remove(0, 1);
    } else if (glob.contains(QLatin1Char('/'))) {
        r.anchored = true;
    }
    glob = glob.normalized(QString::NormalizationForm_C);
    if (glob.isEmpty()) {
        if (invalid)
            *invalid << line.left(80);
        return;
    }
    r.pattern = QRegularExpression(toRegex(glob), options);
    if (!r.pattern.isValid()) {
        if (invalid)
            *invalid << line.left(80);
        return;
    }
    m_rules << r;
}

bool IgnoreRules::ignores(const QString &path, bool dir) const
{
    if (isInternal(path))
        return true;
    const QString name = path.section(QLatin1Char('/'), -1);
    for (const Rule &r : m_rules) {
        if (r.dirOnly && !dir)
            continue;
        if (r.pattern.match(r.anchored ? path : name).hasMatch())
            return !r.keep;
    }
    return false;
}

bool IgnoreRules::ignoresFile(const QString &path) const
{
    if (ignores(path, false))
        return true;
    for (int at = path.lastIndexOf(QLatin1Char('/')); at > 0; at = path.lastIndexOf(QLatin1Char('/'), at - 1))
        if (ignores(path.left(at), true))
            return true;
    return false;
}

} // namespace FolderSync
