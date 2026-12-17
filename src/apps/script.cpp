#include "script.h"

#include "breaker.h"
#include "package.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QLocale>
#include <QJSEngine>
#include <QJsonDocument>

#include <condition_variable>
#include <cstdio>
#include <map>
#include <mutex>
#include <thread>

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX // std::min plus bas
#endif
#include <windows.h>
#include <psapi.h>
#elif defined(Q_OS_MACOS) || defined(Q_OS_IOS)
#include <mach/mach.h>
#else
#include <unistd.h>
#endif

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

// Mémoire du processus, en octets (-1 : inconnue) : pages résidentes (Linux, Android), empreinte physique (macOS),
// mémoire privée réservée (Windows). Toute l'application, pas un moteur seul : Qt ne dit pas ce que consomme un QJSEngine.
qint64 Script::processMemory()
{
#if defined(Q_OS_WIN)
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (!K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pmc), sizeof pmc))
        return -1;
    return qint64(pmc.PrivateUsage);
#elif defined(Q_OS_MACOS) || defined(Q_OS_IOS)
    // Empreinte physique (celle du Moniteur d'activité) : compte aussi la mémoire compressée, que la taille
    // résidente ignore (des tampons remplis d'une même valeur n'y paraissaient presque pas)
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS)
        return -1;
    return qint64(info.phys_footprint);
#else
    FILE *f = std::fopen("/proc/self/statm", "r");
    if (!f)
        return -1;
    long size = 0, resident = 0;
    const bool ok = std::fscanf(f, "%ld %ld", &size, &resident) == 2;
    std::fclose(f);
    return ok ? qint64(resident) * sysconf(_SC_PAGESIZE) : -1;
#endif
}

namespace {

enum class Cause { None, Time, Memory };

// Un seul fil de garde pour tous les moteurs : il interrompt ceux qui dépassent leur budget de temps, ou dont la
// mémoire du processus a trop grandi (relevée toutes les PollMs tant qu'un appel est en cours)
class Watchdog
{
public:
    static Watchdog &instance()
    {
        static Watchdog w;
        return w;
    }
    // memoryBase : au-delà de memoryBase + Script::MaxMemoryBytes, interrompu (-1 : mémoire non surveillée)
    quint64 arm(QJSEngine *engine, int budgetMs, qint64 memoryBase)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const quint64 id = ++m_next;
        m_armed.emplace(id, Entry{engine, Clock::now() + std::chrono::milliseconds(budgetMs), memoryBase});
        m_wake.notify_all();
        return id;
    }
    void disarm(quint64 id) // après lui, le moteur n'est plus touché : il peut disparaître
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_armed.erase(id);
    }
    Cause fired(quint64 id)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto it = m_fired.find(id);
        if (it == m_fired.end())
            return Cause::None;
        const Cause cause = it->second;
        m_fired.erase(it);
        return cause;
    }

private:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::milliseconds PollMs{10};
    struct Entry
    {
        QJSEngine *engine;
        Clock::time_point deadline;
        qint64 memoryBase;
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
            // Mémoire : chaque moteur dont la limite est dépassée (toute l'application est mesurée : plusieurs
            // calculs en même temps sont tous arrêtés, mieux vaut un calcul perdu que l'application)
            bool watchMemory = false;
            const qint64 memory = Script::processMemory();
            for (auto it = m_armed.begin(); it != m_armed.end();) {
                const qint64 base = it->second.memoryBase;
                watchMemory = watchMemory || base >= 0;
                if (base >= 0 && memory >= 0 && memory - base > Script::MaxMemoryBytes) {
                    it->second.engine->setInterrupted(true); // prévu pour être appelé d'un autre fil
                    m_fired.emplace(it->first, Cause::Memory);
                    it = m_armed.erase(it);
                } else {
                    ++it;
                }
            }
            if (m_armed.empty())
                continue;
            auto first = m_armed.begin();
            for (auto it = m_armed.begin(); it != m_armed.end(); ++it)
                if (it->second.deadline < first->second.deadline)
                    first = it;
            const Clock::time_point deadline = first->second.deadline; // copie : l'attente relâche le verrou, et
            const Clock::time_point now = Clock::now();               // l'entrée peut disparaître (disarm)
            if (now < deadline) {
                m_wake.wait_until(lock, watchMemory ? std::min(deadline, now + PollMs) : deadline);
                continue;
            }
            first->second.engine->setInterrupted(true);
            m_fired.emplace(first->first, Cause::Time);
            m_armed.erase(first);
        }
    }

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::map<quint64, Entry> m_armed;
    std::map<quint64, Cause> m_fired;
    quint64 m_next = 0;
    bool m_stop = false;
    std::thread m_thread;
};

// Exécuté avant le jeu : retire ce qui n'est pas déterministe, rend le tri stable, borne les grosses allocations
// d'un coup (maxBytes : Script::MaxAllocationBytes), et fournit les fonctions dont l'application a besoin (appel
// protégé, fabrique du contexte). Fonction non stricte : « this » est l'objet global.
const char Prelude[] = R"JS(
(function (maxBytes, maxGroups) {
    var g = this;
    var min = Math.min, slice = Array.prototype.slice, freeze = Object.freeze;
    // Pris avant le jeu, qui pourrait les remplacer : ce que l'application appelle n'en dépend jamais
    var apply = Function.prototype.apply, create = Object.create, defineProperty = Object.defineProperty,
        keys = Object.keys;
    // applyOf(f, self, args) : f.apply(self, args), sans chercher « apply » ni « call » au moment de l'appel (le jeu
    // peut les remplacer)
    var applyOf = Function.prototype.bind.call(Function.prototype.call, apply);
    var toText = String, getPrototypeOfObject = Object.getPrototypeOf;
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

    // Grosses allocations d'un coup : refusées (le fil de garde ne verrait la mémoire grandir qu'une fois tout
    // alloué). Chaînes en UTF-16 : deux octets par caractère
    var maxChars = maxBytes / 2;
    function tooBig(what) {
        throw new RangeError(what + " : trop grand (plus de " + (maxBytes / 1048576) + " Mo d'un coup)");
    }
    var repeat = String.prototype.repeat, padStart = String.prototype.padStart, padEnd = String.prototype.padEnd;
    function patchString(name, impl) {
        defineProperty(String.prototype, name, { writable: true, configurable: true, value: impl });
    }
    patchString("repeat", function (count) {
        var s = String(this), n = Number(count);
        if (s.length > 0 && n > 0 && s.length * n > maxChars) // Infinity : l'original lève RangeError lui-même
            tooBig("repeat");
        return repeat.call(s, count);
    });
    patchString("padStart", function (length, fill) {
        if (Number(length) > maxChars)
            tooBig("padStart");
        return padStart.call(this, length, fill);
    });
    patchString("padEnd", function (length, fill) {
        if (Number(length) > maxChars)
            tooBig("padEnd");
        return padEnd.call(this, length, fill);
    });
    // ArrayBuffer et tableaux typés : enveloppes de même prototype (instanceof, méthodes, from et of inchangés) ;
    // le constructeur des prototypes devient l'enveloppe, pour que map, slice… créent aussi par elle
    var arrayFrom = Array.from, setPrototypeOf = Object.setPrototypeOf, getPrototypeOf = Object.getPrototypeOf;
    function replaceConstructor(name, wrapper, original) {
        wrapper.prototype = original.prototype;
        defineProperty(original.prototype, "constructor",
                       { writable: true, configurable: true, enumerable: false, value: wrapper });
        delete g[name];
        g[name] = wrapper;
        if (g[name] !== wrapper)
            throw new Error(name + " ne peut pas être remplacé");
    }
    // Tampon partagé : aucune utilité pour un jeu (pas de fil d'exécution), et il échapperait à la borne
    ["SharedArrayBuffer", "Atomics"].forEach(function (name) {
        delete g[name];
        if (typeof g[name] !== "undefined")
            throw new Error(name + " ne peut pas être retiré");
    });
    var OriginalBuffer = g.ArrayBuffer;
    var isView = OriginalBuffer.isView;
    var bufferLength = Object.getOwnPropertyDescriptor(OriginalBuffer.prototype, "byteLength").get;
    function isBuffer(v) { // un vrai ArrayBuffer (pas un objet qui s'en donne l'air)
        try {
            bufferLength.call(v);
            return true;
        } catch (e) {
            return false;
        }
    }
    var ArrayBufferWrapper = function ArrayBuffer(length) {
        if (Number(length) > maxBytes)
            tooBig("ArrayBuffer");
        return new OriginalBuffer(length);
    };
    defineProperty(ArrayBufferWrapper, "isView", { writable: true, configurable: true, value: isView });
    replaceConstructor("ArrayBuffer", ArrayBufferWrapper, OriginalBuffer);
    ["Int8Array", "Uint8Array", "Uint8ClampedArray", "Int16Array", "Uint16Array", "Int32Array", "Uint32Array",
     "Float32Array", "Float64Array"].forEach(function (name) {
        var Original = g[name];
        if (typeof Original !== "function")
            return;
        var size = Original.BYTES_PER_ELEMENT;
        var wrapper = function (a, b, c) {
            // Vue d'un tampon, ou copie d'un tableau typé : rien de plus que ce qui existe déjà
            if (isBuffer(a) || isView(a))
                return new Original(a, b, c);
            if (typeof a !== "object" || a === null) {
                if (Number(a) * size > maxBytes)
                    tooBig(name);
                return new Original(a);
            }
            // Tableau, ou objet qui en a l'air : recopié d'abord (élément par élément, sous la garde), puis mesuré
            var items = arrayFrom(a);
            if (items.length * size > maxBytes)
                tooBig(name);
            return new Original(items);
        };
        setPrototypeOf(wrapper, getPrototypeOf(Original)); // from, of
        defineProperty(wrapper, "BYTES_PER_ELEMENT", { value: size });
        replaceConstructor(name, wrapper, Original);
    });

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

)JS"
// MSVC : au plus 16 Ko par chaîne littérale (C2026) ; les morceaux sont recollés par le compilateur
R"JS(
    // Récursions natives : le moteur ne surveille sa pile (C++) qu'à l'entrée d'une fonction JavaScript. Une chaîne
    // d'appels natifs (un Proxy dans un Proxy, un accesseur natif qui se relit, join qui rappelle toString…) déborde
    // sans qu'il le voie, et toute l'application plante. Ce qui suit les borne ; ce qui reste, le disjoncteur le
    // désactive (cf. breaker.h)
    var evaluate = g.eval;
    // Source fabriqué à l'exécution : il échapperait à la vérification du source (cf. Script::checkSource)
    var constructors = [g.Function];
    ["(function* () {})", "(async function () {})", "(async function* () {})"].forEach(function (source) {
        try {
            constructors.push(getPrototypeOfObject(evaluate(source)).constructor);
        } catch (e) {
            // syntaxe inconnue de ce moteur (Qt 5)
        }
    });
    constructors.forEach(function (C) {
        var refuse = function () {
            throw new EvalError("pas de code fabriqué à l'exécution (eval, Function)");
        };
        refuse.prototype = C.prototype;
        defineProperty(C.prototype, "constructor", { writable: true, configurable: true, enumerable: false, value: refuse });
        if (C === g.Function) {
            delete g.Function;
            g.Function = refuse;
            if (g.Function !== refuse)
                throw new Error("Function ne peut pas être remplacé");
        }
    });
    // Proxy et Reflect font des chaînes natives sans fond ; aucun jeu n'en a besoin
    var reflectApply = g.Reflect.apply;
    ["Proxy", "Reflect"].forEach(function (name) {
        delete g[name];
        if (typeof g[name] !== "undefined")
            throw new Error(name + " ne peut pas être retiré");
    });
    // flat : une récursion interne, un niveau par niveau d'imbrication
    var isArray = Array.isArray, nativeFlat = Array.prototype.flat, MaxFlat = 100;
    if (typeof nativeFlat === "function")
        defineProperty(Array.prototype, "flat", { writable: true, configurable: true, value: function flat(depth) {
            var d = depth === undefined ? 1 : Number(depth);
            if (!(d > MaxFlat))
                return applyOf(nativeFlat, this, [d]);
            var out = applyOf(nativeFlat, this, [MaxFlat]);
            for (var i = 0; i < out.length; ++i)
                if (isArray(out[i]))
                    throw new RangeError("flat : tableau trop imbriqué (plus de " + MaxFlat + " niveaux)");
            return out;
        } });
    // Expressions régulières : l'analyse de leur source est récursive, un niveau par groupe imbriqué. Celles du source
    // sont vérifiées avant son évaluation (cf. Script::checkSource) ; celles faites d'un texte, ici
    var OriginalRegExp = g.RegExp, indexOf = String.prototype.indexOf;
    var sourceOf = Object.getOwnPropertyDescriptor(OriginalRegExp.prototype, "source").get;
    function isRegExp(v) { // une vraie expression régulière, déjà vérifiée
        try {
            applyOf(sourceOf, v, []);
            return v !== OriginalRegExp.prototype;
        } catch (e) {
            return false;
        }
    }
    function checkPattern(p) {
        for (var n = 0, at = applyOf(indexOf, p, ["("]); at >= 0; at = applyOf(indexOf, p, ["(", at + 1]))
            if (++n > maxGroups)
                throw new SyntaxError("expression régulière trop imbriquée (plus de " + maxGroups + " parenthèses)");
        return p;
    }
    var RegExpWrapper = function RegExp(pattern, flags) {
        if (isRegExp(pattern))
            return new OriginalRegExp(pattern, flags);
        return new OriginalRegExp(checkPattern(pattern === undefined ? "" : toText(pattern)), flags);
    };
    setPrototypeOf(RegExpWrapper, OriginalRegExp); // Symbol.species…
    replaceConstructor("RegExp", RegExpWrapper, OriginalRegExp);
    delete OriginalRegExp.prototype.compile;
    // match, matchAll et search font une expression régulière d'un texte
    [["match", Symbol.match], ["matchAll", Symbol.matchAll], ["search", Symbol.search]].forEach(function (m) {
        var original = String.prototype[m[0]];
        if (typeof original !== "function")
            return;
        patchString(m[0], function (r) {
            if (!isRegExp(r) && (r === undefined || r === null || r[m[1]] === undefined || r[m[1]] === null))
                checkPattern(r === undefined ? "" : toText(r));
            return applyOf(original, this, [r]);
        });
    });

    // Fonctions natives qui se rappellent l'une l'autre (un tableau dans un tableau, join posé en accesseur, un
    // toString qui relit son étiquette, des fonctions liées en chaîne) : par une fonction JavaScript, donc par la
    // vérification de la pile. Pas toutes : chaque appel coûterait (Qt 6.11 alloue « arguments » à chaque fois)
    var concat = Array.prototype.concat;
    var callOf = Function.prototype.bind.call(Function.prototype.call, Function.prototype.call);
    var wrappers = (function () {
        "use strict"; // « this » tel quel, jamais converti en objet
        return {
            none: function (f) {
                return function () {
                    return callOf(f, this);
                };
            },
            one: function (f) { // un paramètre au plus, absent comme undefined
                return function (a) {
                    return callOf(f, this, a);
                };
            },
            bind: function bind(self) {
                var target = this;
                if (typeof target !== "function")
                    throw new TypeError("bind : pas une fonction");
                var bound = applyOf(slice, arguments, [1]);
                return function () {
                    return reflectApply(target, self, applyOf(concat, bound, [applyOf(slice, arguments, [])]));
                };
            }
        };
    })();
    [[Array.prototype, "toString", wrappers.none], [Object.prototype, "toString", wrappers.none],
     [Array.prototype, "join", wrappers.one]].forEach(function (w) {
        var original = w[0][w[1]], shim = w[2](original);
        defineProperty(shim, "name", { configurable: true, value: w[1] });
        defineProperty(w[0], w[1], { writable: true, configurable: true, value: shim });
    });
    defineProperty(Function.prototype, "bind", { writable: true, configurable: true, value: wrappers.bind });

    // JSON.stringify : sa récursion native ne s'interrompt pas (ni budget, ni arrêt) et coûte le carré de la
    // profondeur (Qt 5, Qt 6 sous macOS : des secondes pour 40 000 niveaux, l'application figée). La valeur est
    // d'abord recopiée ici, en JavaScript, donc sous la garde : toJSON puis le remplaçant appelés une fois chacun,
    // comme le ferait le natif, et au plus maxJsonDepth niveaux. Le natif n'écrit plus qu'une copie simple, sans
    // prototype (rien d'hérité, toJSON compris, n'y est relu)
    var nativeStringify = JSON.stringify, maxJsonDepth = 256, booleanValue = Boolean.prototype.valueOf;
    var BoxedNumber = Number, BoxedString = String, BoxedBoolean = Boolean;
    function own(target, key, value) {
        var d = constant(value);
        d.writable = true;
        d.configurable = true;
        defineProperty(target, key, d);
    }
    function jsonCopy(holder, key, value, replacer, names, depth) {
        if (value !== null && (typeof value === "object" || typeof value === "function")) {
            var toJSON = value.toJSON;
            if (typeof toJSON === "function")
                value = callOf(toJSON, value, key);
        }
        if (replacer)
            value = callOf(replacer, holder, key, value);
        if (value === null || typeof value !== "object")
            return typeof value === "function" || typeof value === "symbol" ? undefined : value;
        if (value instanceof BoxedNumber)
            return +value;
        if (value instanceof BoxedString)
            return toText(value);
        if (value instanceof BoxedBoolean)
            return callOf(booleanValue, value);
        if (depth >= maxJsonDepth)
            throw new RangeError("JSON : valeur trop imbriquée (plus de " + maxJsonDepth + " niveaux)");
        var out, i;
        if (isArray(value)) {
            out = [];
            setPrototypeOf(out, null);
            for (i = 0; i < value.length; ++i)
                own(out, i, jsonCopy(value, toText(i), value[i], replacer, names, depth + 1));
        } else {
            out = create(null);
            var k = names || keys(value);
            for (i = 0; i < k.length; ++i) {
                var v = jsonCopy(value, k[i], value[k[i]], replacer, names, depth + 1);
                if (v !== undefined)
                    own(out, k[i], v);
            }
        }
        return out;
    }
    var safeStringify = function stringify(value, replacer, space) {
        var f = typeof replacer === "function" ? replacer : undefined, names;
        if (!f && isArray(replacer)) { // liste de noms : seulement ceux-là, dans son ordre, sans doublon
            names = [];
            var seenName = create(null);
            for (var i = 0; i < replacer.length; ++i) {
                var n = replacer[i], name = undefined;
                if (typeof n === "string" || typeof n === "number" || n instanceof BoxedString || n instanceof BoxedNumber)
                    name = toText(n);
                if (name !== undefined && !seenName[name]) {
                    seenName[name] = true;
                    own(names, names.length, name);
                }
            }
        }
        var holder = create(null);
        own(holder, "", value);
        return applyOf(nativeStringify, null, [jsonCopy(holder, "", value, f, names, 0), undefined, space]);
    };
    defineProperty(JSON, "stringify", { writable: true, configurable: true, value: safeStringify });
    if (JSON.stringify !== safeStringify)
        throw new Error("JSON.stringify ne peut pas être remplacé");
    delete g.eval;
    if (typeof g.eval !== "undefined")
        throw new Error("eval ne peut pas être retiré");

    return {
        // Appel protégé : une exception devient un résultat (avec sa ligne), en Qt 5 comme en Qt 6. Les arguments
        // suivent f et self : aucun tableau n'est rempli par l'application (un setter posé par le jeu sur
        // Array.prototype ne serait pas surveillé)
        invoke: function (f, self) {
            var args = applyOf(slice, arguments, [2]);
            try {
                return { ok: true, value: applyOf(f, self, args) };
            } catch (e) {
                // L'exception elle-même peut lever (un tableau trop imbriqué pour devenir un texte…)
                var text = "exception illisible", line = "";
                try {
                    text = toText(e);
                    line = e && e.lineNumber ? " (ligne " + e.lineNumber + ")" : "";
                } catch (x) {
                    // le texte par défaut
                }
                return { ok: false, error: text + line };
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

// Avant le premier moteur : la pile de marquage du ramasse-miettes (Qt 6.4) s'arrête net (qFatal) sur une longue
// chaîne de fermetures. 32 Mo couvrent ce qu'un jeu peut construire sous MaxMemoryBytes (16 Mo : 200 000 fermetures)
static std::unique_ptr<QJSEngine> newEngine()
{
    static std::once_flag once;
    std::call_once(once, [] {
        if (!qEnvironmentVariableIsSet("QV4_GC_MAX_STACK_SIZE"))
            qputenv("QV4_GC_MAX_STACK_SIZE", QByteArray::number(32 << 20));
    });
    return std::make_unique<QJSEngine>();
}

Script::Script() : m_engine(newEngine()), m_host(new ScriptHost(m_engine.get()))
{
    // Avant tout code du jeu : il ne peut ni les remplacer ni les voir
    const QJSValue tools = m_engine->evaluate(QString::fromUtf8(Prelude), QStringLiteral("prelude.js"))
                               .callWithInstance(m_engine->globalObject(), {MaxAllocationBytes, MaxGroups});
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

static QString memoryError()
{
    return QStringLiteral("trop gourmand en mémoire (plus de %1 Mo)").arg(Script::MaxMemoryBytes >> 20);
}

bool Script::watched(int budgetMs, const std::function<void()> &run)
{
    if (m_memoryExceeded) {
        m_error = memoryError();
        return false;
    }
    if (m_stop && !m_stop->attach(m_engine.get())) {
        m_error = QStringLiteral("arrêté");
        return false;
    }
    // La croissance gardée des appels précédents compte : un jeu qui garde un peu plus à chaque appel est arrêté
    // lui aussi
    const qint64 before = processMemory();
    const qint64 base = before < 0 ? -1 : before - m_retained;
    Watchdog &watchdog = Watchdog::instance();
    const quint64 id = watchdog.arm(m_engine.get(), budgetMs, base);
    {
        const Breaker::Scope witness(m_owner, m_ownerName); // un plantage ici désactivera ce paquet (cf. breaker.h)
        run();
    }
    watchdog.disarm(id);
    if (m_stop)
        m_stop->detach();
    Cause cause = watchdog.fired(id);
    const qint64 after = processMemory();
    if (before >= 0 && after >= 0) {
        m_retained = qMax<qint64>(0, m_retained + after - before);
        if (cause == Cause::None && after - base > MaxMemoryBytes) // trop vite pour le fil de garde
            cause = Cause::Memory;
    }
    if (cause == Cause::Memory) {
        m_memoryExceeded = true; // plus rien : ce qu'il garde peut encore grandir
        m_engine->setInterrupted(false);
        m_engine->collectGarbage();
        m_error = memoryError();
        return false;
    }
    if (cause == Cause::Time || (m_stop && m_stop->requested())) {
        m_engine->setInterrupted(false);
        m_error = cause == Cause::Time ? QStringLiteral("trop long (plus de %1 ms)").arg(budgetMs)
                                       : QStringLiteral("arrêté");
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

bool Script::checkSource(const QString &source, QString *error)
{
    // Une expression régulière littérale tient sur une ligne : elle n'a pas plus de groupes imbriqués que la ligne n'a
    // de parenthèses ouvrantes
    int line = 1, groups = 0;
    for (const QChar c : source) {
        if (c == QLatin1Char('\n')) {
            ++line;
            groups = 0;
        } else if (c == QLatin1Char('(') && ++groups > MaxGroups) {
            if (error)
                *error = QStringLiteral("ligne %1 : plus de %2 parenthèses ouvrantes").arg(line).arg(MaxGroups);
            return false;
        }
    }
    return true;
}

bool Script::load(const Package &package)
{
    m_owner.clear();
    if (!package.fingerprint.isEmpty() && Breaker::isDisabled(package.fingerprint)) {
        m_error = QStringLiteral("désactivé : P2P Chat s'est arrêté brutalement pendant un de ses calculs (réinstallez-le "
                                 "pour lui refaire confiance)");
        return false;
    }
    m_owner = package.fingerprint;
    m_ownerName = Package::displayText(package.name, 64);
    return load(package.source);
}

bool Script::load(const QString &source, const QString &fileName)
{
    m_error.clear();
    m_game = QJSValue();
    if (!checkSource(source, &m_error))
        return false;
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
