// Quatuor, les groupes du jour (cf. APP_GUIDE.md) : seize mots, quatre groupes de quatre à retrouver (des fruits, des
// mots qui suivent « porte- », des homophones…), un groupe de chaque niveau, du plus simple aux jeux de mots. On
// choisit quatre mots et on valide ; quatre erreurs permises. Certains mots semblent aller dans deux groupes : chaque
// grille n'a pourtant qu'une solution.
//
// Groupes : assets/groups.txt (son en-tête dit le format). Grille du jour : pour chaque niveau, les groupes du niveau
// parcourus dans un ordre propre à la conversation (un même groupe ne revient qu'une fois le niveau épuisé), mélangé
// par le générateur SplitMix64 (le même que Haze) à partir de SHA-256("p2pchat-quatuor-v1", 0, conversation) ; puis les
// mots, tirés de SHA-256("p2pchat-quatuor-v1", 0, conversation, 0, jour), jusqu'à une grille qui n'a qu'une solution,
// avec un ou deux pièges (des mots qui vont aussi dans un autre groupe de la grille) si possible.
// Résultat publié : "<ms>;a.b.c.d,a.b.c.d,…", les propositions dans l'ordre, chacune les numéros (dans l'ordre de la
// grille, depuis 0) de ses quatre mots, croissants.

const PerGroup = 4, Groups = 4, Words = PerGroup * Groups, MaxMistakes = 4;
const Samples = 60; // tirages de mots par jeu de groupes, avant de passer aux groupes suivants
const Epoch = [2026, 1, 1]; // jour 0 des ordres de groupes

// ---- Entiers de 64 bits, sans BigInt (absent du moteur) : [haut, bas], deux entiers de 32 bits non signés

const Two32 = 4294967296;

function add64(a, b) {
    const low = a[1] + b[1];
    return [(a[0] + b[0] + (low >= Two32 ? 1 : 0)) >>> 0, low >>> 0];
}

function mul32(x, y) { // produit complet, par moitiés de 16 bits (nombres exacts : < 2^53)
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

// SplitMix64, tirages sans biais (cf. Haze)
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
Random.prototype.shuffle = function (list) { // sur place
    for (let i = list.length - 1; i > 0; --i) {
        const j = this.below(i + 1), t = list[i];
        list[i] = list[j];
        list[j] = t;
    }
    return list;
};

function randomFrom(hex) {
    return new Random([parseInt(hex.slice(0, 8), 16), parseInt(hex.slice(8, 16), 16)]);
}

function daysFromCivil(y, m, d) { // jours depuis le 1er janvier 1970 (calendrier grégorien)
    y -= m <= 2 ? 1 : 0;
    const era = Math.floor(y / 400), yoe = y - era * 400;
    const doy = Math.floor((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5) + d - 1;
    return era * 146097 + yoe * 365 + Math.floor(yoe / 4) - Math.floor(yoe / 100) + doy - 719468;
}

// ---- Les groupes

// Lettres d'un mot, sans accents, ligatures ni tirets : « ŒIL-DE-BŒUF » -> « OEILDEBOEUF »
function letters(word) {
    return word.replace(/Œ/g, "OE").replace(/Æ/g, "AE").normalize("NFD").replace(/[^A-Z]/g, "");
}

let bank = null; // [{level, name, words (montrables), all (tout ce qui va dans le groupe), rule}]

function groupBank(ctx) {
    if (bank)
        return bank;
    bank = [];
    for (const line of ctx.asset("groups.txt").split("\n")) {
        if (line.trim() === "" || line.charAt(0) === "#")
            continue;
        const f = line.split("|");
        const words = f[2].split(","), all = {};
        for (const w of words.concat(f[3] ? f[3].split(",") : []))
            if (w !== "")
                all[w] = true;
        let rule = null;
        const r = f[4] || "";
        if (r.indexOf("contient=") === 0)
            rule = { contains: r.slice(9).split(",") };
        else if (r === "palindrome" || r === "romain")
            rule = { kind: r };
        bank.push({ level: +f[0], name: f[1], words: words, all: all, rule: rule });
    }
    return bank;
}

// Le mot va-t-il dans le groupe ?
function fits(group, word) {
    if (group.all[word])
        return true;
    const rule = group.rule;
    if (!rule)
        return false;
    const l = letters(word);
    if (rule.contains)
        return rule.contains.some(function (s) { return l.indexOf(s) >= 0; });
    if (rule.kind === "palindrome")
        return l.length > 1 && l === l.split("").reverse().join("");
    return l.length > 0 && /^[IVXLCDM]+$/.test(l); // romain
}

// Nombre de façons (0, 1, 2 : « plusieurs ») de ranger les mots dans les groupes, quatre par groupe
function solutions(groups, words) {
    const choices = words.map(function (w) {
        const out = [];
        for (let g = 0; g < groups.length; ++g)
            if (fits(groups[g], w))
                out.push(g);
        return out;
    });
    const order = words.map(function (w, i) { return i; }).sort(function (a, b) {
        return choices[a].length - choices[b].length || a - b;
    });
    const room = groups.map(function () { return PerGroup; });
    let count = 0;
    const place = function (k) {
        if (k === order.length) {
            ++count;
            return;
        }
        for (const g of choices[order[k]]) {
            if (room[g] === 0)
                continue;
            --room[g];
            place(k + 1);
            ++room[g];
            if (count > 1)
                return;
        }
    };
    place(0);
    return Math.min(count, 2);
}

const orders = {}; // conversation -> ordre des groupes de chaque niveau

function levelOrders(seed, ctx) {
    if (!orders[seed]) {
        const rng = randomFrom(ctx.hash("p2pchat-quatuor-v1\u0000" + seed));
        const out = [];
        for (let level = 1; level <= Groups; ++level) {
            const list = [];
            groupBank(ctx).forEach(function (g, i) {
                if (g.level === level)
                    list.push(i);
            });
            out.push(rng.shuffle(list));
        }
        orders[seed] = out;
    }
    return orders[seed];
}

function generate(seed, day, ctx) {
    const parts = /^(\d{4})-(\d{2})-(\d{2})$/.exec(day);
    if (!parts)
        return null;
    const index = daysFromCivil(+parts[1], +parts[2], +parts[3]) - daysFromCivil(Epoch[0], Epoch[1], Epoch[2]);
    const all = groupBank(ctx), byLevel = levelOrders(seed, ctx);
    const rng = randomFrom(ctx.hash("p2pchat-quatuor-v1\u0000" + seed + "\u0000" + day));
    for (let shift = 0; ; ++shift) {
        const groups = byLevel.map(function (list) {
            const n = list.length;
            return all[list[(((index + shift) % n) + n) % n]];
        });
        let fallback = null;
        for (let sample = 0; sample < Samples; ++sample) {
            const used = {}, picked = [];
            let ok = true;
            for (const g of groups) {
                const pool = rng.shuffle(g.words.filter(function (w) { return !used[w]; }));
                if (pool.length < PerGroup) {
                    ok = false;
                    break;
                }
                const four = pool.slice(0, PerGroup);
                for (const w of four)
                    used[w] = true;
                picked.push(four);
            }
            if (!ok)
                break;
            const words = [].concat.apply([], picked);
            if (solutions(groups, words) !== 1)
                continue;
            // Pièges : mots qui vont aussi dans un autre groupe de la grille
            let traps = 0;
            words.forEach(function (w, i) {
                if (groups.some(function (g, k) { return k !== Math.floor(i / PerGroup) && fits(g, w); }))
                    ++traps;
            });
            const grid = { groups: groups, picked: picked };
            if (traps >= 1 && traps <= 2) {
                fallback = grid;
                break;
            }
            if (!fallback)
                fallback = grid;
        }
        if (fallback)
            return layout(fallback, rng);
        if (shift > 1000)
            return null;
    }
}

// La grille : les mots dans un ordre tiré au hasard, les groupes par niveau avec les numéros de leurs mots
function layout(grid, rng) {
    const order = rng.shuffle(Array.from({ length: Words }, function (v, i) { return i; }));
    const words = new Array(Words);
    order.forEach(function (source, position) {
        words[position] = grid.picked[Math.floor(source / PerGroup)][source % PerGroup];
    });
    return {
        words: words,
        groups: grid.groups.map(function (g, k) {
            const members = [];
            order.forEach(function (source, position) {
                if (Math.floor(source / PerGroup) === k)
                    members.push(position);
            });
            return { name: g.name, level: g.level, words: members };
        }),
    };
}

// ---- Parties

// Nombre d'un contenu publié : comme Apps::parseNumber, un « - » facultatif puis 18 chiffres ASCII au plus
function parseNumber(text) {
    return /^-?\d{1,18}$/.test(text) ? Number(text) : null;
}

// Propositions d'un texte : [[a, b, c, d]…], null si l'une est illisible (quatre numéros croissants de la grille)
function parseGuesses(text) {
    if (text === "")
        return [];
    const out = [];
    for (const part of text.split(",")) {
        const numbers = part.split(".").map(parseNumber);
        if (numbers.length !== PerGroup)
            return null;
        for (let i = 0; i < PerGroup; ++i)
            if (numbers[i] === null || numbers[i] < 0 || numbers[i] >= Words || (i > 0 && numbers[i] <= numbers[i - 1]))
                return null;
        out.push(numbers);
    }
    return out;
}

function guessText(guesses) {
    return guesses.map(function (g) { return g.join("."); }).join(",");
}

function sameWords(a, b) {
    return a.length === b.length && a.every(function (v, i) { return v === b[i]; });
}

// Les propositions rejouées : groupes trouvés (dans l'ordre), erreurs, partie finie ; null si elles ne se suivent pas
// (une proposition répétée, un mot déjà rangé, une proposition après la fin)
function replay(data, guesses) {
    const found = [], placed = {};
    let mistakes = 0;
    for (let i = 0; i < guesses.length; ++i) {
        const g = guesses[i];
        if (found.length === Groups || mistakes === MaxMistakes)
            return null;
        if (g.some(function (w) { return placed[w]; }))
            return null;
        for (let j = 0; j < i; ++j)
            if (sameWords(guesses[j], g))
                return null;
        const group = data.groups.findIndex(function (grp) { return sameWords(grp.words, g); });
        if (group >= 0) {
            found.push(group);
            for (const w of g)
                placed[w] = true;
        } else {
            ++mistakes;
        }
    }
    return { found: found, mistakes: mistakes, solved: found.length === Groups,
             over: found.length === Groups || mistakes === MaxMistakes };
}

function decodeResult(data, payload) {
    const parts = String(payload).split(";");
    if (parts.length !== 2)
        return null;
    const ms = parseNumber(parts[0]);
    const guesses = parseGuesses(parts[1]);
    if (ms === null || guesses === null)
        return null;
    const state = replay(data, guesses);
    return state && state.over ? { ms: ms, guesses: guesses, state: state } : null;
}

// ---- Interface (cf. APP_GUIDE.md, « Scenes ») : les groupes trouvés en bandeaux, puis les mots qui restent, quatre
// par ligne ; un clic choisit un mot (quatre au plus), « Valider » propose les quatre. Clavier : Entrée valide, Échap
// lâche le choix. Vue (locale) : {order (mots restants, dans l'ordre affiché), sel, guesses, shuffles, readOnly}.

const Width = 360, Margin = 8, Gap = 6, RowH = 60;
const TileW = (Width - 2 * Margin - 3 * Gap) / 4;
const LevelColors = { 1: "#f3c89a", 2: "#a5d6c1", 3: "#eaa9b6", 4: "#c9ad8c" };
// Tuiles et bandeaux clairs dans les deux thèmes ; ce qui se pose sur le fond de la fenêtre (erreurs permises) prend
// les noms de la palette, inversés en mode sombre (cf. AppView)
const Colors = { tile: "#ece6d8", chosen: "#5a5f6b", ink: "#1f1f1f", dot: "typed", spent: "empty" };

const Messages = {
    fr: {
        rules: "Seize mots, quatre groupes de quatre : trouvez ce qui les relie (des fruits, des mots qui suivent "
               + "« porte- », des homophones…). Choisissez quatre mots, puis « Valider » ; quatre erreurs permises. "
               + "Méfiez-vous des mots qui semblent aller dans deux groupes : il n'y a qu'une solution. Un groupe de "
               + "chaque couleur, du plus simple (orange) aux jeux de mots (brun).",
        submit: "Valider", shuffle: "Mélanger", clear: "Désélectionner",
        again: "Déjà proposé.", oneAway: "À un mot près…", wrong: "Non.", left1: "Plus qu'une erreur permise.",
        left: "Plus que %1 erreurs permises.", found: "Bien vu : %1.", won: "Les quatre groupes, %1 !", lost: "Perdu : voici les groupes.",
        mistakes: "Erreurs permises", perfect: "sans faute", mistake1: "1 erreur", mistakesN: "%1 erreurs",
        with0: "sans erreur", with1: "avec 1 erreur", withN: "avec %1 erreurs",
        solvedMe: "🎻 Vous avez trouvé les quatre groupes du Quatuor du jour en %1, %2.",
        solved: "🎻 %3 a trouvé les quatre groupes du Quatuor du jour en %1, %2.",
        noneMe: "🎻 Vous n'avez trouvé aucun groupe du Quatuor du jour.",
        none: "🎻 %3 n'a trouvé aucun groupe du Quatuor du jour.",
        groups: "%1 groupes",
        oneMe: "🎻 Vous n'avez trouvé qu'un groupe sur 4 au Quatuor du jour.",
        one: "🎻 %3 n'a trouvé qu'un groupe sur 4 au Quatuor du jour.",
        someMe: "🎻 Vous n'avez trouvé que %1 sur 4 au Quatuor du jour.",
        some: "🎻 %3 n'a trouvé que %1 sur 4 au Quatuor du jour.",
    },
    en: {
        rules: "Sixteen French words, four groups of four: find what links them (fruits, words that follow "
               + "« porte- », homophones…). Pick four words, then “Submit”; four mistakes allowed. Beware of words "
               + "that seem to fit two groups: there is only one solution. One group of each color, from the simplest "
               + "(orange) to wordplay (brown).",
        submit: "Submit", shuffle: "Shuffle", clear: "Deselect",
        again: "Already tried.", oneAway: "One away…", wrong: "No.", left1: "One mistake left.",
        left: "%1 mistakes left.", found: "Well done: %1.", won: "All four groups, %1!", lost: "Game over: here are the groups.",
        mistakes: "Mistakes left", perfect: "perfect", mistake1: "1 mistake", mistakesN: "%1 mistakes",
        with0: "with no mistake", with1: "with 1 mistake", withN: "with %1 mistakes",
        solvedMe: "🎻 You found the four groups of today's Quatuor in %1, %2.",
        solved: "🎻 %3 found the four groups of today's Quatuor in %1, %2.",
        noneMe: "🎻 You found no group of today's Quatuor.",
        none: "🎻 %3 found no group of today's Quatuor.",
        oneMe: "🎻 You found only 1 group of 4 in today's Quatuor.",
        one: "🎻 %3 found only 1 group of 4 in today's Quatuor.",
        someMe: "🎻 You found only %1 of 4 in today's Quatuor.",
        some: "🎻 %3 found only %1 of 4 in today's Quatuor.",
        groups: "%1 groups",
    },
};

function text(ctx, key, a1, a2, a3) {
    let t = (Messages[ctx.lang] || Messages.fr)[key];
    [a1, a2, a3].forEach(function (a, i) {
        if (a !== undefined)
            t = t.split("%" + (i + 1)).join(String(a));
    });
    return t;
}

function mistakesText(ctx, n) {
    return n === 0 ? text(ctx, "perfect") : n === 1 ? text(ctx, "mistake1") : text(ctx, "mistakesN", n);
}

// La vue d'une partie, d'après ses propositions
function viewOf(data, guesses, readOnly) {
    const state = replay(data, guesses);
    const placed = {};
    for (const g of state.found)
        for (const w of data.groups[g].words)
            placed[w] = true;
    const order = [];
    for (let w = 0; w < Words; ++w)
        if (!placed[w])
            order.push(w);
    return { order: order, sel: [], guesses: guesses, shuffles: 0, readOnly: readOnly || state.over };
}

// Taille de texte pour qu'un libellé (en capitales gras, surtout) tienne dans width : largeur estimée lettre par lettre,
// sur les polices larges (DejaVu Sans gras : M ou Œ font une fois la taille, I moins de la moitié)
function textSize(label, width, max) {
    let em = 0;
    for (const c of label)
        em += "MWŒÆ".indexOf(c) >= 0 ? 1.05 : "IJ.,;:'’- ".indexOf(c) >= 0 ? 0.4 : c === c.toLowerCase() ? 0.62 : 0.78;
    return Math.min(max, (width - 8) / Math.max(1, em));
}

const ui = {
    start(data, saved, ctx) {
        // Partie commencée plus tôt (fenêtre fermée, application relancée) : ses propositions, si elles se suivent
        let guesses = parseGuesses(saved || "") || [];
        const state = replay(data, guesses);
        if (!state || state.over)
            guesses = [];
        return viewOf(data, guesses, false);
    },

    played(data, payload, ctx) {
        const r = decodeResult(data, payload);
        return viewOf(data, r ? r.guesses : [], true);
    },

    render(data, view, ctx) {
        const items = [], state = replay(data, view.guesses) || { found: [], mistakes: 0, over: false };
        let y = Margin;
        // Bandeaux : les groupes trouvés, puis, la partie perdue, les autres
        const bands = state.found.slice();
        if (state.over)
            for (let g = 0; g < Groups; ++g)
                if (bands.indexOf(g) < 0)
                    bands.push(g);
        for (const g of bands) {
            const group = data.groups[g];
            const missed = state.found.indexOf(g) < 0;
            items.push({ rect: [Margin, y, Width - 2 * Margin, RowH], radius: 8, fill: LevelColors[group.level],
                         opacity: missed ? 0.75 : 1 });
            items.push({ text: group.name, at: [Width / 2, y + RowH * 0.34], size: textSize(group.name, Width - 24, 15),
                         bold: true, color: Colors.ink });
            const line = group.words.map(function (w) { return data.words[w]; }).join(", ");
            items.push({ text: line, at: [Width / 2, y + RowH * 0.7], size: textSize(line, Width - 24, 13),
                         color: Colors.ink });
            y += RowH + Gap;
        }
        // Mots restants
        view.order.forEach(function (w, i) {
            const x = Margin + (i % 4) * (TileW + Gap), top = y + Math.floor(i / 4) * (RowH + Gap);
            const chosen = view.sel.indexOf(w) >= 0, label = data.words[w];
            items.push({ rect: [x, top, TileW, RowH], radius: 8, fill: chosen ? Colors.chosen : Colors.tile,
                         text: label, textColor: chosen ? "white" : Colors.ink, textSize: textSize(label, TileW, 15),
                         bold: true, id: "word:" + w });
        });
        // Erreurs permises : un point par erreur qui reste
        const bottom = Margin + Groups * (RowH + Gap) + 10;
        const label = text(ctx, "mistakes");
        items.push({ text: label, at: [Width / 2 - 40, bottom + 8], size: 13, color: "ink" });
        for (let i = 0; i < MaxMistakes; ++i)
            items.push({ circle: [Width / 2 + 40 + i * 18, bottom + 8, 6],
                         fill: i < MaxMistakes - state.mistakes ? Colors.dot : Colors.spent });
        return { size: [Width, bottom + 24], items: items };
    },

    input(data, view, event, ctx) {
        if (view.readOnly)
            return { view: view };
        const v = { order: view.order.slice(), sel: view.sel.slice(), guesses: view.guesses.slice(),
                    shuffles: view.shuffles, readOnly: false };
        if (event.action === "clear" || event.key === "Escape") {
            v.sel = [];
            return { view: v };
        }
        if (event.action === "shuffle") {
            ++v.shuffles;
            randomFrom(ctx.hash("p2pchat-quatuor-shuffle\u0000" + v.shuffles + "\u0000" + v.order.join(".")))
                .shuffle(v.order);
            return { view: v };
        }
        if (event.click !== undefined) {
            const w = typeof event.click === "string" && event.click.indexOf("word:") === 0
                    ? parseInt(event.click.slice(5), 10) : -1;
            if (v.order.indexOf(w) < 0)
                return { view: view };
            const at = v.sel.indexOf(w);
            if (at >= 0)
                v.sel.splice(at, 1);
            else if (v.sel.length < PerGroup)
                v.sel.push(w);
            return { view: v };
        }
        if (event.action !== "submit" && event.key !== "Enter")
            return { view: view };
        if (v.sel.length !== PerGroup)
            return { view: view };
        const guess = v.sel.slice().sort(function (a, b) { return a - b; });
        if (v.guesses.some(function (g) { return sameWords(g, guess); }))
            return { view: v, hint: text(ctx, "again") };
        v.guesses.push(guess);
        const state = replay(data, v.guesses);
        const group = data.groups.findIndex(function (grp) { return sameWords(grp.words, guess); });
        let hint;
        if (group >= 0) {
            v.order = v.order.filter(function (w) { return guess.indexOf(w) < 0; });
            v.sel = [];
            hint = text(ctx, "found", data.groups[group].name);
        } else if (!state.over) {
            const near = data.groups.some(function (grp, g) {
                return state.found.indexOf(g) < 0 && grp.words.filter(function (w) {
                    return guess.indexOf(w) >= 0;
                }).length === PerGroup - 1;
            });
            const left = MaxMistakes - state.mistakes;
            hint = (near ? text(ctx, "oneAway") : text(ctx, "wrong")) + " "
                 + (left === 1 ? text(ctx, "left1") : text(ctx, "left", left));
        }
        if (state.over) { // pas de hint : la fenêtre ne publierait pas le résultat (cf. ended, qui dit la fin)
            v.readOnly = true;
            v.sel = [];
            return { view: v, done: true, save: "" };
        }
        return { view: v, hint: hint, save: guessText(v.guesses) };
    },

    result(data, view, ms, ctx) {
        return ms + ";" + guessText(view.guesses);
    },
};

const app = {
    day(day, ctx) {
        return generate(ctx.seed, day, ctx);
    },

    // Les quatre groupes trouvés : rang = erreurs (0 à 3) ; perdu : 7 - groupes trouvés (4 à 7)
    check(data, payload, ctx) {
        const r = decodeResult(data, payload);
        if (!r)
            return null;
        return { solved: r.state.solved, rank: r.state.solved ? r.state.mistakes : 7 - r.state.found.length,
                 ms: r.ms };
    },
    // Fenêtre du jour (cf. scriptdailydialog.h)
    rules(ctx) {
        return text(ctx, "rules");
    },
    ended(data, view, ctx) { // partie finie ou déjà jouée
        const state = replay(data, view.guesses);
        if (!state || !state.over)
            return "";
        return state.solved ? text(ctx, "won", mistakesText(ctx, state.mistakes)) : text(ctx, "lost");
    },
    buttons(data, view, ctx) {
        const playing = !view.readOnly;
        return [{ id: "submit", label: text(ctx, "submit"), enabled: playing && view.sel.length === PerGroup },
                { id: "shuffle", label: text(ctx, "shuffle"), enabled: playing },
                { id: "clear", label: text(ctx, "clear"), enabled: playing && view.sel.length > 0 }];
    },
    score(score, ctx) { // « sans faute · 1:42 », « 1 erreur · 2:05 », « 2/4 · 3:10 »
        return (score.solved ? mistakesText(ctx, score.rank) : (7 - score.rank) + "/" + Groups) + " · " + score.time;
    },
    announce(score, ctx) {
        const who = score.me ? "Me" : "";
        if (score.solved)
            return text(ctx, "solved" + who, score.time, score.rank === 0 ? text(ctx, "with0") : score.rank === 1
                        ? text(ctx, "with1") : text(ctx, "withN", score.rank), score.name);
        const found = 7 - score.rank;
        if (found <= 1)
            return text(ctx, (found === 0 ? "none" : "one") + who, undefined, undefined, score.name);
        return text(ctx, "some" + who, text(ctx, "groups", found), undefined, score.name);
    },

    // Interface
    start: ui.start,
    played: ui.played,
    render: ui.render,
    input: ui.input,
    result: ui.result,
};
