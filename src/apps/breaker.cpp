#include "breaker.h"

#include <QDir>
#include <QFile>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>

#include <memory>
#include <mutex>

namespace Apps {

namespace {

struct Running
{
    QString name;
    int count = 0;
};

struct State
{
    std::mutex mutex;
    QString dir;
    std::unique_ptr<QFile> witness;  // « running » : les paquets dont un appel est en cours
    QMap<QString, Running> running;  // empreinte -> nom, appels en cours (plusieurs fils)
    QMap<QString, QString> disabled; // empreinte -> nom
};

State &state()
{
    static State s;
    return s;
}

// Une ligne par paquet : empreinte, tabulation, nom (affichable : sans retour à la ligne ni tabulation)
QMap<QString, QString> parse(const QByteArray &bytes)
{
    static const QRegularExpression fingerprint(QStringLiteral("^[0-9a-f]{64}\\z"));
    QMap<QString, QString> out;
    for (const QByteArray &line : bytes.split('\n')) {
        const int tab = line.indexOf('\t');
        const QString fp = QString::fromLatin1(line.left(tab));
        if (tab > 0 && fingerprint.match(fp).hasMatch())
            out.insert(fp, QString::fromUtf8(line.mid(tab + 1)).left(64));
    }
    return out;
}

QByteArray lines(const QMap<QString, QString> &entries)
{
    QByteArray out;
    for (auto it = entries.constBegin(); it != entries.constEnd(); ++it)
        out += it.key().toLatin1() + '\t' + it.value().toUtf8() + '\n';
    return out;
}

void writeWitness(State &s)
{
    if (!s.witness)
        return;
    QMap<QString, QString> entries;
    for (auto it = s.running.constBegin(); it != s.running.constEnd(); ++it)
        entries.insert(it.key(), it.value().name);
    const QByteArray bytes = lines(entries);
    // Sans tampon (cf. start) : chaque écriture va au système tout de suite, un plantage juste après ne la perd pas
    s.witness->seek(0);
    s.witness->write(bytes);
    s.witness->resize(bytes.size());
}

void saveDisabled(State &s)
{
    QSaveFile f(s.dir + QStringLiteral("/disabled"));
    if (f.open(QIODevice::WriteOnly)) {
        f.write(lines(s.disabled));
        f.commit();
    }
}

QString tidy(const QString &name)
{
    QString out = name.left(64);
    out.replace(QLatin1Char('\n'), QLatin1Char(' ')).replace(QLatin1Char('\t'), QLatin1Char(' '));
    return out;
}

} // namespace

QStringList Breaker::start(const QString &dir)
{
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.witness.reset();
    s.running.clear();
    s.dir = dir;
    QDir().mkpath(dir);
    QFile disabled(dir + QStringLiteral("/disabled"));
    s.disabled = disabled.open(QIODevice::ReadOnly) ? parse(disabled.read(1 << 20)) : QMap<QString, QString>();
    QStringList names;
    {
        QFile previous(dir + QStringLiteral("/running"));
        if (previous.open(QIODevice::ReadOnly)) {
            const QMap<QString, QString> culprits = parse(previous.read(1 << 20));
            for (auto it = culprits.constBegin(); it != culprits.constEnd(); ++it) {
                if (!s.disabled.contains(it.key()))
                    names << it.value();
                s.disabled.insert(it.key(), it.value());
            }
            if (!culprits.isEmpty())
                saveDisabled(s);
        }
    }
    auto witness = std::make_unique<QFile>(dir + QStringLiteral("/running"));
    if (witness->open(QIODevice::ReadWrite | QIODevice::Truncate | QIODevice::Unbuffered))
        s.witness = std::move(witness);
    names.sort();
    return names;
}

void Breaker::stop()
{
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.witness.reset();
    s.running.clear();
    s.disabled.clear();
    s.dir.clear();
}

bool Breaker::isDisabled(const QString &fingerprint)
{
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    return !fingerprint.isEmpty() && s.disabled.contains(fingerprint);
}

void Breaker::enable(const QString &fingerprint)
{
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.disabled.remove(fingerprint) > 0 && !s.dir.isEmpty())
        saveDisabled(s);
}

Breaker::Scope::Scope(const QString &fingerprint, const QString &name)
{
    if (fingerprint.isEmpty())
        return;
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.witness)
        return;
    m_fingerprint = fingerprint;
    Running &r = s.running[fingerprint];
    if (r.count++ == 0) {
        r.name = tidy(name);
        writeWitness(s);
    }
}

Breaker::Scope::~Scope()
{
    if (m_fingerprint.isEmpty())
        return;
    State &s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    const auto it = s.running.find(m_fingerprint);
    if (it == s.running.end() || --it->count > 0)
        return;
    s.running.erase(it);
    writeWitness(s);
}

} // namespace Apps
