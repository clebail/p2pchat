// Lettro, le mot du jour : un mot de 5 lettres à trouver en 6 essais au plus (cf. GAME_PLATFORM.md).
// Mêmes règles, à l'identique, que l'ancienne version écrite en C++ (lettro.cpp, retiré depuis) : les deux tiraient
// le même mot et acceptaient les mêmes résultats, figés dans tst_script, pour que toutes les versions de
// l'application s'accordent.
//
// Mot du jour : la liste (assets/words.txt, à ne jamais modifier) parcourue dans un ordre propre à la conversation,
// mélangée par le générateur de Haze (SplitMix64) à partir de SHA-256("p2pchat-lettro-v1", 0, conversation).
// Résultat publié : "<ms>;<essai>,<essai>,…" (essais en majuscules sans accent).

const Length = 5, MaxGuesses = 6;
const Epoch = [2026, 1, 1]; // jour 0 de la liste

// ---- Entiers de 64 bits, sans BigInt (absent du moteur) : [haut, bas], deux entiers de 32 bits non signés

const Two32 = 4294967296;

function add64(a, b) {
    const low = a[1] + b[1];
    return [(a[0] + b[0] + (low >= Two32 ? 1 : 0)) >>> 0, low >>> 0];
}

// Produit complet de deux entiers de 32 bits, par moitiés de 16 bits (les nombres restent exacts : < 2^53)
function mul32(x, y) {
    const xh = x >>> 16, xl = x & 0xffff, yh = y >>> 16, yl = y & 0xffff;
    const mid = xh * yl + xl * yh;
    const low = xl * yl + (mid % 65536) * 65536;
    const high = xh * yh + Math.floor(mid / 65536) + Math.floor(low / Two32);
    return [high >>> 0, low >>> 0];
}

function mul64(a, b) { // modulo 2^64
    const p = mul32(a[1], b[1]);
    return [(p[0] + Math.imul(a[0], b[1]) + Math.imul(a[1], b[0])) >>> 0, p[1]];
}

function xorShiftRight(a, n) { // a ^ (a >> n), 0 < n < 32
    const high = a[0] >>> n, low = ((a[1] >>> n) | (a[0] << (32 - n))) >>> 0;
    return [(a[0] ^ high) >>> 0, (a[1] ^ low) >>> 0];
}

function mod64(a, n) { // a % n, n < 2^31
    const t = (((a[0] % n) * 65536 % n) * 65536) % n;
    return (t + a[1] % n) % n;
}

// Le générateur de Haze (cf. Haze::Random) : SplitMix64, tirages sans biais
function Random(seed) {
    this.state = seed;
}
Random.prototype.next = function () {
    this.state = add64(this.state, [0x9E3779B9, 0x7F4A7C15]);
    let z = mul64(xorShiftRight(this.state, 30), [0xBF58476D, 0x1CE4E5B9]);
    z = mul64(xorShiftRight(z, 27), [0x94D049BB, 0x133111EB]);
    return xorShiftRight(z, 31);
};
Random.prototype.below = function (n) {
    let threshold = 1; // 2^64 mod n : les premiers tirages fausseraient le modulo
    for (let i = 0; i < 64; ++i)
        threshold = (threshold * 2) % n;
    for (;;) {
        const r = this.next();
        if (r[0] > 0 || r[1] >= threshold)
            return mod64(r, n);
    }
};

// ---- Mot du jour

function daysFromCivil(y, m, d) { // jours depuis le 1er janvier 1970 (calendrier grégorien)
    y -= m <= 2 ? 1 : 0;
    const era = Math.floor(y / 400), yoe = y - era * 400;
    const doy = Math.floor((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5) + d - 1;
    return era * 146097 + yoe * 365 + Math.floor(yoe / 4) - Math.floor(yoe / 100) + doy - 719468;
}

let words = null;
const orders = {}; // conversation -> ordre de la liste

function wordList(ctx) {
    if (!words)
        words = ctx.asset("words.txt").split(/\s+/).filter(function (w) { return w.length > 0; });
    return words;
}

function orderOf(groupId, ctx) {
    if (!orders[groupId]) {
        const hex = ctx.hash("p2pchat-lettro-v1\u0000" + groupId);
        const rng = new Random([parseInt(hex.slice(0, 8), 16), parseInt(hex.slice(8, 16), 16)]);
        const order = [];
        for (let i = 0; i < wordList(ctx).length; ++i)
            order.push(i);
        for (let i = order.length - 1; i > 0; --i) {
            const j = rng.below(i + 1), t = order[i];
            order[i] = order[j];
            order[j] = t;
        }
        orders[groupId] = order;
    }
    return orders[groupId];
}

function wordOf(groupId, day, ctx) {
    const parts = /^(\d{4})-(\d{2})-(\d{2})$/.exec(day);
    if (!parts)
        return null;
    const n = wordList(ctx).length;
    const index = daysFromCivil(+parts[1], +parts[2], +parts[3]) - daysFromCivil(Epoch[0], Epoch[1], Epoch[2]);
    return words[orderOf(groupId, ctx)[((index % n) + n) % n]];
}

// ---- Résultats

// Nombre d'un contenu publié : comme Apps::parseNumber, un « - » facultatif puis 18 chiffres ASCII au plus
function parseMs(text) {
    return /^-?\d{1,18}$/.test(text) ? Number(text) : null;
}

// ---- Interface (cf. GAME_PLATFORM.md, « La scène ») : la grille des essais, et un clavier AZERTY dont les touches
// prennent la couleur des lettres déjà essayées. Au clavier (accents ignorés) ou à la souris ; Entrée valide,
// Retour arrière efface. Vue (locale, jamais publiée) : {guesses, current, readOnly}.

const Messages = {
    fr: { length: "Il faut 5 lettres.", unknown: "« %1 » n'est pas dans le dictionnaire.", enter: "Entrée",
          rules: "Trouvez le mot du jour (5 lettres) en 6 essais au plus. Après chaque essai : en vert, la lettre est "
                 + "bien placée ; en jaune, elle est dans le mot mais ailleurs ; en gris, elle n'y est pas. Accents "
                 + "ignorés.",
          word: "Le mot : %1",
          missedMe: "🔤 Vous n'avez pas trouvé le Lettro du jour.", missed: "🔤 %1 n'a pas trouvé le Lettro du jour.",
          foundMe: "🔤 Vous avez trouvé le Lettro du jour en %1.", found: "🔤 %2 a trouvé le Lettro du jour en %1.",
          try1: "1 essai", tries: "%1 essais" },
    en: { length: "5 letters, please.", unknown: "“%1” is not in the dictionary.", enter: "Enter",
          rules: "Find today's word (5 letters, French) in 6 tries at most. After each try: green, the letter is in "
                 + "the right place; yellow, it is in the word but elsewhere; grey, it is not in the word. Accents are "
                 + "ignored.",
          word: "The word: %1",
          missedMe: "🔤 You did not find today's Lettro.", missed: "🔤 %1 did not find today's Lettro.",
          foundMe: "🔤 You found today's Lettro in %1.", found: "🔤 %2 found today's Lettro in %1.",
          try1: "1 try", tries: "%1 tries" },
};

function text(ctx, key, arg, arg2) {
    const m = Messages[ctx.lang] || Messages.fr;
    let t = arg === undefined ? m[key] : m[key].split("%1").join(arg);
    return arg2 === undefined ? t : t.split("%2").join(arg2);
}

// Marques d'un essai face au mot : les lettres en double ne sont marquées que tant qu'il en reste
function mark(guess, word) {
    const marks = [], left = {};
    for (let i = 0; i < Length; ++i) {
        if (guess[i] === word[i]) {
            marks.push("correct");
        } else {
            marks.push("absent");
            left[word[i]] = (left[word[i]] || 0) + 1;
        }
    }
    for (let i = 0; i < Length; ++i)
        if (marks[i] !== "correct" && left[guess[i]] > 0) {
            marks[i] = "present";
            --left[guess[i]];
        }
    return marks;
}

function finished(data, view) {
    return view.guesses.indexOf(data.word) >= 0 || view.guesses.length >= MaxGuesses;
}

function guessesOf(text) {
    return text.split(",").filter(function (g) { return /^[A-Z]{5}$/.test(g); });
}

// Mise en page de l'ancienne grille (LettroView), en unités logiques : 380 × 560, clavier dans le bas
const Width = 380, Height = 560, GridHeight = Height * (1 - 0.36);
const Rows = ["AZERTYUIOP", "QSDFGHJKLM", "WXCVBN"];
const Rank = { absent: 1, present: 2, correct: 3 };

const ui = {
    start(data, saved, ctx) {
        // Partie commencée plus tôt (fenêtre fermée, application relancée) : ses essais, s'ils sont lisibles
        let guesses = guessesOf(saved || "").slice(0, MaxGuesses - 1);
        if (guesses.indexOf(data.word) >= 0)
            guesses = []; // ne devrait pas arriver : seules les parties pas finies sont gardées
        return { guesses: guesses, current: "", readOnly: false };
    },

    played(data, payload, ctx) {
        const parts = String(payload).split(";");
        return { guesses: parts.length === 2 ? guessesOf(parts[1]).slice(0, MaxGuesses) : [], current: "",
                 readOnly: true };
    },

    render(data, view, ctx) {
        const items = [], best = {};
        const gap = 6;
        const side = Math.min((Width - 4 * gap - 8) / Length, (GridHeight - 5 * gap - 8) / MaxGuesses);
        const left = (Width - (Length * side + 4 * gap)) / 2, top = 4;
        for (let r = 0; r < MaxGuesses; ++r) {
            const played = r < view.guesses.length;
            const word = played ? view.guesses[r] : r === view.guesses.length ? view.current : "";
            const marks = played ? mark(view.guesses[r], data.word) : [];
            for (let c = 0; c < Length; ++c) {
                const x = left + c * (side + gap), y = top + r * (side + gap), letter = word[c] || "";
                if (played) {
                    items.push({ rect: [x, y, side, side], radius: 4, fill: marks[c], text: letter,
                                 textColor: "white", textSize: side * 0.5, bold: true });
                    if (!best[letter] || Rank[marks[c]] > Rank[best[letter]])
                        best[letter] = marks[c];
                } else {
                    items.push({ rect: [x + 1, y + 1, side - 2, side - 2], radius: 4, stroke: letter ? "typed" : "empty",
                                 width: 2, text: letter, textSize: side * 0.5, bold: true });
                }
            }
        }
        // Clavier : Entrée et Effacer de part et d'autre de la dernière rangée, une fois et demie plus larges
        const keyTop = GridHeight + 8, rowH = (Height - keyTop - 4) / 3, keyGap = 4;
        const keyW = (Width - 8 - keyGap * 9) / 10, wide = keyW * 1.5;
        const key = function (x, y, w, label, id, mark) {
            items.push({ rect: [x, y, w, rowH - keyGap], radius: 5, fill: mark || "key", text: label,
                         textColor: mark ? "white" : "ink", textSize: 14, bold: true, id: id });
        };
        for (let r = 0; r < Rows.length; ++r) {
            const row = Rows[r], y = keyTop + r * rowH;
            let x = r < 2 ? (Width - (row.length * keyW + (row.length - 1) * keyGap)) / 2
                          : (Width - (row.length * keyW + 2 * wide + (row.length + 1) * keyGap)) / 2;
            if (r === 2) {
                key(x, y, wide, text(ctx, "enter"), "enter");
                x += wide + keyGap;
            }
            for (const letter of row) {
                key(x, y, keyW, letter, "key:" + letter, best[letter]);
                x += keyW + keyGap;
            }
            if (r === 2)
                key(x, y, wide, "⌫", "back");
        }
        return { size: [Width, Height], items: items };
    },

    // Une entrée : la vue qui suit ; hint (message), save (partie en cours, à garder), done (finie : cf. result)
    input(data, view, event, ctx) {
        if (view.readOnly || finished(data, view))
            return { view: view };
        const v = { guesses: view.guesses.slice(), current: view.current, readOnly: false };
        const action = event.click === "enter" || event.key === "Enter" ? "submit"
                     : event.click === "back" || event.key === "Backspace" ? "erase"
                     : event.click && event.click.indexOf("key:") === 0 ? event.click.slice(4)
                     : event.text || "";
        if (action === "erase") {
            v.current = v.current.slice(0, -1);
            return { view: v };
        }
        if (action !== "submit") {
            const letter = action.normalize("NFD").charAt(0).toUpperCase(); // « é » -> « E »
            if (letter >= "A" && letter <= "Z" && letter.length === 1 && v.current.length < Length)
                v.current += letter;
            return { view: v };
        }
        if (v.current.length !== Length)
            return { view: v, hint: text(ctx, "length") };
        if (wordList(ctx).indexOf(v.current) < 0 && !ctx.isWord(v.current))
            return { view: v, hint: text(ctx, "unknown", v.current) };
        v.guesses.push(v.current);
        v.current = "";
        const done = finished(data, v);
        if (done)
            v.readOnly = true;
        return { view: v, done: done, save: done ? "" : v.guesses.join(",") };
    },

    // Partie finie : le résultat à publier (cf. check)
    result(data, view, ms, ctx) {
        return ms + ";" + view.guesses.join(",");
    },
};

const app = {
    day(day, ctx) {
        const word = wordOf(ctx.seed, day, ctx);
        return word ? { word: word } : null;
    },

    // Trouvé en n essais : rang n ; six essais manqués : pas trouvé (rang 7)
    check(data, payload, ctx) {
        const parts = String(payload).split(";");
        if (parts.length !== 2)
            return null;
        const ms = parseMs(parts[0]);
        if (ms === null)
            return null;
        const guesses = parts[1].split(",");
        if (guesses.length > MaxGuesses)
            return null;
        for (const g of guesses)
            if (!/^([A-Z]{5})?$/.test(g))
                return null; // forme normalisée seulement (cf. Lettro::normalize, qui laisse passer le vide)
        const found = guesses.indexOf(data.word);
        if (found >= 0 && found !== guesses.length - 1)
            return null; // trouvé, puis encore joué : incohérent
        if (found < 0 && guesses.length !== MaxGuesses)
            return null; // partie pas finie
        return { solved: found >= 0, rank: found >= 0 ? guesses.length : MaxGuesses + 1, ms: ms };
    },
    // Fenêtre du jour (cf. scriptdailydialog.h)
    rules(ctx) {
        return text(ctx, "rules");
    },
    score(score, ctx) { // « 4/6 · 1:42 »
        return score.rank + "/" + MaxGuesses + " · " + score.time;
    },
    announce(score, ctx) {
        if (!score.solved)
            return score.me ? text(ctx, "missedMe") : text(ctx, "missed", score.name);
        const tries = score.rank === 1 ? text(ctx, "try1") : text(ctx, "tries", score.rank);
        return score.me ? text(ctx, "foundMe", tries) : text(ctx, "found", tries, score.name);
    },
    ended(data, view, ctx) { // partie finie ou déjà jouée : le mot
        return text(ctx, "word", data.word);
    },

    // Interface
    start: ui.start,
    played: ui.played,
    render: ui.render,
    input: ui.input,
    result: ui.result,
};
