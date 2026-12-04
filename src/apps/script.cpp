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
    // Un mot, pas un livre : le correcteur n'est pas interruptible (cf. Script::MaxWordLength)
    Q_INVOKABLE bool isWord(const QString &word) const
    {
        return word.size() <= Script::MaxWordLength && (!wordCheck || wordCheck(word));
    }
    Q_INVOKABLE QString date(double ms) const
    {
        constexpr double Limit = 8.64e15; // les dates de JavaScript (± 100 millions de jours)
        if (!qIsFinite(ms) || ms < -Limit || ms > Limit)
            return {};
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
    // Pris avant le jeu, qui pourrait les remplacer : ce que l'application appelle n'en dépend jamais
    var apply = Function.prototype.apply, create = Object.create, defineProperty = Object.defineProperty,
        keys = Object.keys;
    // Un descripteur sans prototype : rien d'hérité (get, set…) n'est lu en le passant à defineProperty
    function constant(value) {
        var d = create(null);
        d.value = value;
        d.enumerable = true;
        return d;
    }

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
        // Appel protégé : une exception devient un résultat (avec sa ligne), en Qt 5 comme en Qt 6. Les arguments
        // suivent f et self : aucun tableau n'est rempli par l'application (un setter posé par le jeu sur
        // Array.prototype ne serait pas surveillé)
        invoke: function (f, self) {
            var args = slice.call(arguments, 2);
            try {
                return { ok: true, value: apply.call(f, self, args) };
            } catch (e) {
                var line = e && e.lineNumber ? " (ligne " + e.lineNumber + ")" : "";
                return { ok: false, error: String(e) + line };
            }
        },
        // defineProperty et non une affectation : un setter posé par le jeu sur Object.prototype n'est pas appelé
        makeContext: function (data, host) {
            defineProperty(data, "hash", constant(function (text) { return host.hash(String(text)); }));
            defineProperty(data, "asset", constant(function (name) { return host.asset(String(name)); }));
            defineProperty(data, "isWord", constant(function (word) { return host.isWord(String(word)); }));
            defineProperty(data, "date", constant(function (ms) { return host.date(Number(ms)); }));
            return freeze(data);
        },
        // Les fonctions et valeurs de « app », lues une fois (sous budget) dans un objet figé, sans prototype :
        // ensuite, les lire n'exécute plus rien du jeu (ni accesseur, ni Proxy)
        snapshot: function (app) {
            var out = create(null), k = keys(app);
            for (var i = 0; i < k.length; ++i)
                out[k[i]] = app[k[i]];
            return freeze(out);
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
    m_snapshot = tools.property(QStringLiteral("snapshot"));
    m_makeContext = tools.property(QStringLiteral("makeContext"));
    m_parse = tools.property(QStringLiteral("parse"));
    m_stringify = tools.property(QStringLiteral("stringify"));
    setContext({});
}

Script::~Script() = default;

void Stop::request()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_requested = true;
    if (m_engine)
        m_engine->setInterrupted(true); // prévu pour être appelé d'un autre fil
}

bool Stop::requested() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_requested;
}

bool Stop::attach(QJSEngine *engine)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_requested)
        return false;
    m_engine = engine;
    return true;
}

void Stop::detach() // après lui, le moteur n'est plus touché : il peut disparaître
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_engine = nullptr;
}

void Script::setStop(Stop *stop)
{
    m_stop = stop;
}

bool Script::watched(int budgetMs, const std::function<void()> &run)
{
    if (m_stop && !m_stop->attach(m_engine.get())) {
        m_error = QStringLiteral("arrêté");
        return false;
    }
    Watchdog &watchdog = Watchdog::instance();
    const quint64 id = watchdog.arm(m_engine.get(), budgetMs);
    run();
    watchdog.disarm(id);
    if (m_stop)
        m_stop->detach();
    const bool fired = watchdog.fired(id);
    if (fired || (m_stop && m_stop->requested())) {
        m_engine->setInterrupted(false);
        m_error = fired ? QStringLiteral("trop long (plus de %1 ms)").arg(budgetMs) : QStringLiteral("arrêté");
        return false;
    }
    return true;
}

std::optional<QJSValue> Script::guarded(const QJSValue &function, const QJSValueList &args, int budgetMs)
{
    QJSValue r;
    if (!watched(budgetMs, [&] { r = m_invoke.call(QJSValueList{function, m_game} + args); }))
        return std::nullopt;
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
    // Sous budget lui aussi : un source qui referme l'enveloppe ( « }); for (;;) {} (function () { » ) s'exécute
    // dès l'évaluation
    QJSValue factory;
    if (!watched(DefaultBudgetMs, [&] { factory = m_engine->evaluate(wrapped, fileName, 1); }))
        return false;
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
    const std::optional<QJSValue> functions = guarded(m_snapshot, {*game}, DefaultBudgetMs);
    if (!functions)
        return false;
    m_game = *functions;
    return true;
}

void Script::setContext(const QJsonObject &data, const QHash<QString, QByteArray> &assets)
{
    m_host->assets = assets;
    const QString json = QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact));
    QJSValue ctx;
    if (watched(DefaultBudgetMs, [&] { ctx = m_makeContext.call({m_parse.call({json}), m_engine->newQObject(m_host)}); }))
        m_ctx = ctx;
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
    const QString argsJson = QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));
    QJSValueList list;
    if (!watched(budgetMs, [&] {
            const QJSValue parsed = m_parse.call({argsJson});
            for (int i = 0; i < args.size(); ++i)
                list << parsed.property(quint32(i));
        }))
        return std::nullopt;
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
