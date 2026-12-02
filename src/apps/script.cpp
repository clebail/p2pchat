#include "script.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QLocale>
#include <QJSEngine>
#include <QJsonDocument>

#include <condition_variable>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace Apps {

// Ce que le contexte (ctx) demande à l'application : seulement des calculs, sans état. Joint au jeu par une
// fermeture (cf. Prelude) : ses propres méthodes (deleteLater…) ne sont jamais à portée du jeu.
class ScriptHost : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    QHash<QString, QByteArray> assets;
    std::function<bool(const QString &)> wordCheck;

    Q_INVOKABLE QString hash(const QString &text) const
    {
        return QString::fromLatin1(QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha256).toHex());
    }
    Q_INVOKABLE QString asset(const QString &name) const { return QString::fromUtf8(assets.value(name)); }
    Q_INVOKABLE bool isWord(const QString &word) const { return !wordCheck || wordCheck(word); }
    Q_INVOKABLE QString date(double ms) const
    {
        return QLocale().toString(QDateTime::fromMSecsSinceEpoch(qint64(ms)), QLocale::ShortFormat);
    }
};

namespace {

// Un seul fil de garde pour tous les moteurs : il interrompt ceux qui dépassent leur budget
class Watchdog
{
public:
    static Watchdog &instance()
    {
        static Watchdog w;
        return w;
    }
    quint64 arm(QJSEngine *engine, int budgetMs)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const quint64 id = ++m_next;
        m_armed.emplace(id, Entry{engine, Clock::now() + std::chrono::milliseconds(budgetMs)});
        m_wake.notify_all();
        return id;
    }
    void disarm(quint64 id) // après lui, le moteur n'est plus touché : il peut disparaître
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_armed.erase(id);
    }
    bool fired(quint64 id)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_fired.erase(id) > 0;
    }

private:
    using Clock = std::chrono::steady_clock;
    struct Entry
    {
        QJSEngine *engine;
        Clock::time_point deadline;
    };

    Watchdog() : m_thread([this] { run(); }) {}
    ~Watchdog()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_stop = true;
        }
        m_wake.notify_all();
        m_thread.join();
    }
    void run()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        while (!m_stop) {
            if (m_armed.empty()) {
                m_wake.wait(lock);
                continue;
            }
            auto first = m_armed.begin();
            for (auto it = m_armed.begin(); it != m_armed.end(); ++it)
                if (it->second.deadline < first->second.deadline)
                    first = it;
            const Clock::time_point deadline = first->second.deadline; // copie : l'attente relâche le verrou, et
            if (Clock::now() < deadline) {                            // l'entrée peut disparaître (disarm)
                m_wake.wait_until(lock, deadline);
                continue;
            }
            first->second.engine->setInterrupted(true); // prévu pour être appelé d'un autre fil
            m_fired.insert(first->first);
            m_armed.erase(first);
        }
    }

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::map<quint64, Entry> m_armed;
    std::set<quint64> m_fired;
    quint64 m_next = 0;
    bool m_stop = false;
    std::thread m_thread;
};

// Exécuté avant le jeu : retire ce qui n'est pas déterministe, rend le tri stable, et fournit les fonctions dont
// l'application a besoin (appel protégé, fabrique du contexte). Fonction non stricte : « this » est l'objet global.
const char Prelude[] = R"JS(
(function () {
    var g = this;
    var min = Math.min, slice = Array.prototype.slice, freeze = Object.freeze;

    // Heure et hasard : propres à chaque poste (retirés, ou remplacés s'ils ne se retirent pas)
    delete g.Date;
    if (typeof g.Date !== "undefined")
        g.Date = undefined;
    // Math : seulement ce qui donne le même résultat partout (sqrt est exact au dernier bit, sin ou exp non)
    var math = {};
    ["abs", "ceil", "clz32", "floor", "fround", "imul", "max", "min", "round", "sign", "sqrt", "trunc"]
        .forEach(function (k) { math[k] = Math[k]; });
    math.PI = Math.PI;
    delete g.Math;
    g.Math = freeze(math);
    if (g.Math !== math)
        throw new Error("Math ne peut pas être remplacé");
    // Ce qui dépend de la langue du poste
    delete String.prototype.localeCompare;
    delete String.prototype.toLocaleUpperCase;
    delete String.prototype.toLocaleLowerCase;
    delete Number.prototype.toLocaleString;
    delete Array.prototype.toLocaleString;

    // Tri : fusion stable, le même en Qt 5 et Qt 6 (l'ordre des égaux ne dépend pas du moteur)
    function defaultCompare(a, b) {
        if (a === undefined)
            return b === undefined ? 0 : 1;
        if (b === undefined)
            return -1;
        var x = String(a), y = String(b);
        return x < y ? -1 : x > y ? 1 : 0;
    }
    Object.defineProperty(Array.prototype, "sort", {
        writable: true, configurable: true,
        value: function (compare) {
            var cmp = compare === undefined ? defaultCompare : compare;
            if (typeof cmp !== "function")
                throw new TypeError("sort : comparaison invalide");
            var a = slice.call(this), n = a.length, buf = new Array(n);
            for (var width = 1; width < n; width *= 2) {
                for (var i = 0; i < n; i += 2 * width) {
                    var mid = min(i + width, n), hi = min(i + 2 * width, n), l = i, r = mid, k = i;
                    while (l < mid && r < hi)
                        buf[k++] = cmp(a[r], a[l]) < 0 ? a[r++] : a[l++];
                    while (l < mid)
                        buf[k++] = a[l++];
                    while (r < hi)
                        buf[k++] = a[r++];
                }
                var t = a;
                a = buf;
                buf = t;
            }
            for (var j = 0; j < n; ++j)
                this[j] = a[j];
            return this;
        }
    });

    return {
        // Appel protégé : une exception devient un résultat (avec sa ligne), en Qt 5 comme en Qt 6
        invoke: function (f, self, args) {
            try {
                return { ok: true, value: f.apply(self, args) };
            } catch (e) {
                var line = e && e.lineNumber ? " (ligne " + e.lineNumber + ")" : "";
                return { ok: false, error: String(e) + line };
            }
        },
        makeContext: function (data, host) {
            data.hash = function (text) { return host.hash(String(text)); };
            data.asset = function (name) { return host.asset(String(name)); };
            data.isWord = function (word) { return host.isWord(String(word)); };
            data.date = function (ms) { return host.date(Number(ms)); };
            return freeze(data);
        },
        parse: JSON.parse,
        stringify: JSON.stringify
    };
})
)JS";

} // namespace

Script::Script() : m_engine(std::make_unique<QJSEngine>()), m_host(new ScriptHost(m_engine.get()))
{
    // Avant tout code du jeu : il ne peut ni les remplacer ni les voir
    const QJSValue tools = m_engine->evaluate(QString::fromLatin1(Prelude), QStringLiteral("prelude.js"))
                               .callWithInstance(m_engine->globalObject());
    m_invoke = tools.property(QStringLiteral("invoke"));
    m_makeContext = tools.property(QStringLiteral("makeContext"));
    m_parse = tools.property(QStringLiteral("parse"));
    m_stringify = tools.property(QStringLiteral("stringify"));
    setContext({});
}

Script::~Script() = default;

std::optional<QJSValue> Script::guarded(const QJSValue &function, const QJSValueList &args, int budgetMs)
{
    QJSValue jsArgs = m_engine->newArray(uint(args.size()));
    for (int i = 0; i < args.size(); ++i)
        jsArgs.setProperty(quint32(i), args[i]);
    Watchdog &watchdog = Watchdog::instance();
    const quint64 id = watchdog.arm(m_engine.get(), budgetMs);
    const QJSValue r = m_invoke.call({function, m_game, jsArgs});
    watchdog.disarm(id);
    if (watchdog.fired(id)) {
        m_engine->setInterrupted(false);
        m_error = QStringLiteral("trop long (plus de %1 ms)").arg(budgetMs);
        return std::nullopt;
    }
    if (!r.property(QStringLiteral("ok")).toBool()) {
        m_error = r.isObject() ? r.property(QStringLiteral("error")).toString() : r.toString();
        return std::nullopt;
    }
    return r.property(QStringLiteral("value"));
}

bool Script::load(const QString &source, const QString &fileName)
{
    m_error.clear();
    m_game = QJSValue();
    // Le source dans une fonction : ses déclarations (const app…) restent à lui. L'en-tête tient sur sa première
    // ligne : les numéros de ligne des erreurs sont les siens sans décalage (Qt 6.12 ne compte plus un numéro de
    // départ négatif comme avant)
    const QString wrapped = QStringLiteral("(function () { \"use strict\"; ") + source
                            + QStringLiteral("\n;return typeof app === \"undefined\" ? undefined : app;\n})");
    const QJSValue factory = m_engine->evaluate(wrapped, fileName, 1);
    if (factory.isError()) {
        m_error = factory.toString() + QStringLiteral(" (ligne %1)").arg(factory.property(QStringLiteral("lineNumber")).toInt());
        return false;
    }
    const std::optional<QJSValue> game = guarded(factory, {}, DefaultBudgetMs);
    if (!game)
        return false;
    if (!game->isObject()) {
        m_error = QStringLiteral("le source ne déclare pas « app »");
        return false;
    }
    m_game = *game;
    return true;
}

void Script::setContext(const QJsonObject &data, const QHash<QString, QByteArray> &assets)
{
    m_host->assets = assets;
    const QString json = QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact));
    m_ctx = m_makeContext.call({m_parse.call({json}), m_engine->newQObject(m_host)});
}

void Script::setWordCheck(const std::function<bool(const QString &)> &check)
{
    m_host->wordCheck = check;
}

bool Script::has(const QString &function) const
{
    return m_game.property(function).isCallable();
}

std::optional<QJsonValue> Script::call(const QString &function, const QJsonArray &args, int budgetMs)
{
    m_error.clear();
    const QJSValue f = m_game.property(function);
    if (!f.isCallable()) {
        m_error = QStringLiteral("pas de fonction « %1 »").arg(function);
        return std::nullopt;
    }
    // Arguments passés en JSON (un tableau : Qt 5 n'écrit pas une valeur seule), le contexte en dernier
    const QJSValue parsed = m_parse.call({QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact))});
    QJSValueList list;
    for (int i = 0; i < args.size(); ++i)
        list << parsed.property(quint32(i));
    list << m_ctx;
    std::optional<QJSValue> result = guarded(f, list, budgetMs);
    if (!result)
        return std::nullopt;
    // Le résultat en JSON (fonctions et undefined : null), sous le même budget
    const std::optional<QJSValue> text = guarded(m_stringify, {*result}, budgetMs);
    if (!text)
        return std::nullopt;
    if (!text->isString())
        return QJsonValue();
    const QString json = text->toString();
    if (json.size() > MaxResultBytes) {
        m_error = QStringLiteral("résultat trop grand");
        return std::nullopt;
    }
    const QJsonDocument doc = QJsonDocument::fromJson("[" + json.toUtf8() + "]");
    return doc.array().isEmpty() ? QJsonValue() : doc.array().first();
}

} // namespace Apps

#include "script.moc"
