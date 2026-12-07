// Démineur, à jouer quand on veut (cf. APP_GUIDE.md, « free and match apps ») : découvrir toutes les cases sans mine.
// Repris de github.com/clebail/mine ; n'existe qu'en paquet (pas de version C++).
//
// Une partie = une manche, tirée par ce poste (ctx.round, cf. Apps::roundId) quand on la commence. Les mines sont
// posées au premier clic, jamais sur la case cliquée ni ses voisines, à partir de SHA-256(manche, niveau, premier
// clic) : n'importe quel membre refait la même grille et vérifie le résultat en le rejouant.
// Résultat publié à la fin de la partie, gagnée ou perdue : "<niveau>;<ms>;<case>.<case>.…" (les cases découvertes,
// dans l'ordre ; la première est le premier clic ; une partie perdue finit sur la mine). Les drapeaux ne sont pas
// publiés : ils n'aident que le joueur. Le chrono est déclaré, comme dans les jeux du jour.

const Levels = {
    beginner: { width: 9, height: 9, mines: 10 },
    intermediate: { width: 16, height: 16, mines: 40 },
    expert: { width: 30, height: 16, mines: 99 },
};
const LevelOrder = ["beginner", "intermediate", "expert"];
const Kind = { Result: "result" };
const MaxMs = 24 * 3600 * 1000;
const Two32 = 4294967296;

// ---- Grille

// Identifiant d'une manche lié au poste qui la crée (cf. Apps::roundId) : seul ce poste peut en publier le résultat
function createdBy(round, author, ctx) {
    return typeof round === "string" && round.length === 24 && author !== "" && round.slice(0, 8)
        + ctx.hash("p2pchat-go-round\u0000" + author + "\u0000" + round.slice(0, 8)).slice(0, 16) === round;
}

// xoshiro128** sur 32 bits, graine : 128 bits d'une empreinte SHA-256 en hexadécimal
function Random(hex) {
    this.s = [0, 1, 2, 3].map(function (i) { return parseInt(hex.slice(8 * i, 8 * i + 8), 16) >>> 0; });
    if ((this.s[0] | this.s[1] | this.s[2] | this.s[3]) === 0)
        this.s[0] = 1;
}
function rotl(x, k) {
    return ((x << k) | (x >>> (32 - k))) >>> 0;
}
Random.prototype.next = function () {
    const s = this.s, result = Math.imul(rotl(Math.imul(s[1], 5) >>> 0, 7), 9) >>> 0, t = (s[1] << 9) >>> 0;
    s[2] = (s[2] ^ s[0]) >>> 0;
    s[3] = (s[3] ^ s[1]) >>> 0;
    s[1] = (s[1] ^ s[2]) >>> 0;
    s[0] = (s[0] ^ s[3]) >>> 0;
    s[2] = (s[2] ^ t) >>> 0;
    s[3] = rotl(s[3], 11);
    return result;
};
Random.prototype.below = function (n) { // sans biais
    const limit = Math.floor(Two32 / n) * n;
    for (;;) {
        const r = this.next();
        if (r < limit)
            return r % n;
    }
};

function neighbors(level, i) {
    const w = level.width, h = level.height, x = i % w, y = Math.floor(i / w), out = [];
    for (let dy = -1; dy <= 1; ++dy)
        for (let dx = -1; dx <= 1; ++dx) {
            const nx = x + dx, ny = y + dy;
            if ((dx || dy) && nx >= 0 && nx < w && ny >= 0 && ny < h)
                out.push(ny * w + nx);
        }
    return out;
}

// La grille d'une partie, mines posées après le premier clic
function Board(levelName, round, first, ctx) {
    const level = Levels[levelName], n = level.width * level.height;
    this.levelName = levelName;
    this.level = level;
    this.mine = new Uint8Array(n);
    this.count = new Uint8Array(n);
    this.revealed = new Uint8Array(n);
    this.revealedCount = 0;
    this.exploded = -1;
    const safe = new Set(neighbors(level, first).concat([first])), cells = [];
    for (let i = 0; i < n; ++i)
        if (!safe.has(i))
            cells.push(i);
    const random = new Random(ctx.hash("p2pchat-mines\u0000" + round + "\u0000" + levelName + "\u0000" + first));
    for (let k = 0; k < level.mines; ++k) { // Fisher-Yates partiel
        const j = k + random.below(cells.length - k), c = cells[j];
        cells[j] = cells[k];
        cells[k] = c;
        this.mine[c] = 1;
        for (const m of neighbors(level, c))
            this.count[m]++;
    }
}
Board.prototype.size = function () {
    return this.level.width * this.level.height;
};
Board.prototype.won = function () {
    return this.exploded < 0 && this.revealedCount === this.size() - this.level.mines;
};
Board.prototype.over = function () {
    return this.exploded >= 0 || this.won();
};
// Découvre une case (en cascade autour des cases sans voisine minée) ; faux si le coup ne compte pas (fini, déjà vue)
Board.prototype.reveal = function (i) {
    if (this.over() || i < 0 || i >= this.size() || this.revealed[i])
        return false;
    if (this.mine[i]) {
        this.exploded = i;
        return true;
    }
    const stack = [i];
    while (stack.length) {
        const c = stack.pop();
        if (this.revealed[c])
            continue;
        this.revealed[c] = 1;
        this.revealedCount++;
        if (this.count[c] === 0)
            for (const m of neighbors(this.level, c))
                if (!this.revealed[m])
                    stack.push(m);
    }
    return true;
};

// Une partie rejouée : la grille, ou null si un coup ne compte pas (case hors grille, déjà découverte, après la fin)
function replay(levelName, round, moves, ctx) {
    if (!Levels[levelName] || !moves.length)
        return null;
    const board = new Board(levelName, round, moves[0], ctx);
    for (const m of moves)
        if (!board.reveal(m))
            return null;
    return board;
}

// ---- Résultats

function isDigits(text, max) {
    return typeof text === "string" && text.length >= 1 && text.length <= max && /^[0-9]+$/.test(text)
        && (text.length === 1 || text[0] !== "0");
}

function encodeResult(levelName, ms, moves) {
    return levelName + ";" + ms + ";" + moves.join(".");
}

function decodeResult(payload) { // null : illisible
    const parts = typeof payload === "string" ? payload.split(";") : [];
    if (parts.length !== 3 || !Levels[parts[0]] || !isDigits(parts[1], 8))
        return null;
    const ms = Number(parts[1]), moves = [];
    if (ms < 1 || ms > MaxMs)
        return null;
    for (const m of parts[2].split(".")) {
        if (!isDigits(m, 3))
            return null;
        moves.push(Number(m));
    }
    return { level: parts[0], ms: ms, moves: moves };
}

// Une partie finie, gagnée ou perdue : la grille rejouée, sinon null
function finished(levelName, round, moves, ctx) {
    const board = replay(levelName, round, moves, ctx);
    return board && board.over() ? board : null;
}

// Ce qu'un résultat rejoué a donné, par enregistrement : chaque rebuild
// ne rejoue que les nouveaux
const checked = new Map();

function check(e, ctx) { // {level, won, ms, moves}, ou null : pas valable
    // Le contenu entier, pas seulement l'identifiant : deux enregistrements ne se confondent jamais
    const key = [e.id, e.round, e.author, e.payload].join("\u0000");
    if (checked.has(key))
        return checked.get(key);
    let out = null;
    if (createdBy(e.round, e.author, ctx)) {
        const r = decodeResult(e.payload);
        const board = r && finished(r.level, e.round, r.moves, ctx);
        if (board)
            out = { level: r.level, won: board.won(), ms: r.ms, moves: r.moves.length };
    }
    if (checked.size >= 20000)
        checked.clear();
    checked.set(key, out);
    return out;
}

// Les résultats valables : publiés par le poste qui a créé la manche, partie finie ; un par manche, le même chez tous
// quel que soit l'ordre d'arrivée (le plus ancien d'après sa date, puis le plus petit identifiant)
function results(events, ctx) {
    const chosen = new Map(); // manche -> [événement, résultat]
    for (const e of events) {
        if (!e || e.kind !== Kind.Result)
            continue;
        const c = chosen.get(e.round);
        if (c && (c[0].ts < e.ts || (c[0].ts === e.ts && c[0].id < e.id)))
            continue;
        const r = check(e, ctx);
        if (r)
            chosen.set(e.round, [e, r]);
    }
    const out = [];
    for (const e of events) {
        const c = e && chosen.get(e.round);
        if (c && c[0] === e)
            out.push({ id: e.id, round: e.round, player: e.player, author: e.author, level: c[1].level, won: c[1].won,
                       ms: c[1].ms, moves: c[1].moves, ts: e.ts });
    }
    return out;
}

function action(state, request, ctx) {
    const q = request || {};
    if (q.type !== "result" || !Levels[q.level] || !Array.isArray(q.moves) || typeof q.ms !== "number"
        || !(q.ms >= 1 && q.ms <= MaxMs) || state.results.some(function (r) { return r.round === q.round; }))
        return null;
    const moves = q.moves.map(Number);
    if (!moves.every(function (m) { return Number.isInteger(m) && m >= 0 && m < 1000; })
        || !finished(q.level, q.round, moves, ctx))
        return null;
    return { round: q.round, kind: Kind.Result, payload: encodeResult(q.level, Math.floor(q.ms), moves) };
}

// Classement d'un niveau : le meilleur temps de chaque joueur (parties gagnées), puis ceux qui n'ont rien gagné
function ranking(state, levelName) {
    const players = new Map();
    for (const r of state.results) {
        if (r.level !== levelName)
            continue;
        const p = players.get(r.player) || { player: r.player, best: -1, bestTs: 0, wins: 0, games: 0 };
        p.games++;
        if (r.won) {
            p.wins++;
            if (p.best < 0 || r.ms < p.best || (r.ms === p.best && r.ts < p.bestTs)) {
                p.best = r.ms;
                p.bestTs = r.ts;
            }
        }
        players.set(r.player, p);
    }
    return Array.from(players.values()).sort(function (a, b) {
        if ((a.best < 0) !== (b.best < 0))
            return a.best < 0 ? 1 : -1;
        return a.best - b.best || a.bestTs - b.bestTs || b.games - a.games;
    });
}

// ---- Textes

const Texts = {
    fr: {
        beginner: "Débutant", intermediate: "Intermédiaire", expert: "Expert",
        levelDetail: "%1×%2, %3 mines", play: "Jouer", rankings: "Classements",
        inProgress: "partie en cours", best: "votre record : %1", none: "pas encore de partie",
        games: ["%n partie", "%n parties"],
        newGame: "Nouvelle partie", abandon: "Abandonner la partie en cours ?", send: "Envoyer le résultat",
        mines: ["%n mine", "%n mines"],
        help: "Clic : découvrir · clic droit : drapeau · clic sur un chiffre entouré de ses drapeaux : ses voisines · clavier : flèches, Entrée, F",
        start: "Cliquez sur une case pour commencer : la première est toujours sûre.",
        won: "Gagné en %1 !", lost: "Perdu : une mine a sauté.",
        sent: "Résultat envoyé aux membres.", unsent: "Résultat pas encore envoyé (réseau pas prêt).",
        rank: "#", player: "Joueur", bestTime: "Meilleur temps", wins: "Victoires", played: "Parties",
        nobodyYet: "Personne n'a encore joué à ce niveau.",
        announce: "💣 %1 déminé une grille %2 en %3", announceRecord: "💣 %1 déminé une grille %2 en %3 : record de la conversation !",
        has: "a", have: "avez", you: "vous", level_beginner: "débutant", level_intermediate: "intermédiaire",
        level_expert: "expert",
    },
    en: {
        beginner: "Beginner", intermediate: "Intermediate", expert: "Expert",
        levelDetail: "%1×%2, %3 mines", play: "Play", rankings: "Rankings",
        inProgress: "game in progress", best: "your best: %1", none: "no game yet",
        games: ["%n game", "%n games"],
        newGame: "New game", abandon: "Give up the game in progress?", send: "Send the result",
        mines: ["%n mine", "%n mines"],
        help: "Click: reveal · right click: flag · click a number surrounded by its flags: its neighbours · keyboard: arrows, Enter, F",
        start: "Click a cell to start: the first one is always safe.",
        won: "Won in %1!", lost: "Lost: a mine went off.",
        sent: "Result sent to the members.", unsent: "Result not sent yet (network not ready).",
        rank: "#", player: "Player", bestTime: "Best time", wins: "Wins", played: "Games",
        nobodyYet: "Nobody has played this level yet.",
        announce: "💣 %1 cleared a %2 grid in %3", announceRecord: "💣 %1 cleared a %2 grid in %3: conversation record!",
        has: "", have: "", you: "you", level_beginner: "beginner", level_intermediate: "intermediate",
        level_expert: "expert",
    },
};

function say(ctx, key, args, n) {
    const m = Texts[ctx.lang] || Texts.fr;
    let text = m[key];
    if (Array.isArray(text))
        text = text.length > 1 && n !== 1 ? text[1] : text[0];
    if (n !== undefined)
        text = text.split("%n").join(String(n));
    return text.replace(/%(\d)/g, function (all, d) {
        const i = +d - 1;
        return i >= 0 && i < (args || []).length ? String(args[i]) : all;
    });
}

function pad2(n) {
    return n < 10 ? "0" + n : String(n);
}

function duration(ms) { // « 42 s », « 1 min 05 s », « 1 h 02 min »
    const s = Math.floor(ms / 1000);
    if (s < 60)
        return s + " s";
    if (s < 3600)
        return Math.floor(s / 60) + " min " + pad2(s % 60) + " s";
    return Math.floor(s / 3600) + " h " + pad2(Math.floor(s / 60) % 60) + " min";
}

function clock(ms) { // « 1:05 »
    const s = Math.floor(Math.max(0, ms) / 1000);
    return Math.floor(s / 60) + ":" + pad2(s % 60);
}

function nameOf(ctx, player) {
    return (ctx.names && ctx.names[player]) || player;
}

function announce(state, event, ctx) {
    const r = state.results.find(function (x) { return x.id === event.id; });
    if (!r || !r.won)
        return []; // les parties perdues comptent dans les classements, sans être annoncées
    const record = !state.results.some(function (x) {
        return x !== r && x.won && x.level === r.level && (x.ms < r.ms || (x.ms === r.ms && x.ts < r.ts));
    });
    const me = r.player === ctx.me, fr = ctx.lang !== "en";
    let who = me ? say(ctx, "you") : nameOf(ctx, r.player);
    if (fr)
        who += " " + say(ctx, me ? "have" : "has");
    else if (me)
        who = "You";
    if (me && fr)
        who = who[0].toUpperCase() + who.slice(1);
    return [{ key: r.id, ts: r.ts,
              text: say(ctx, record ? "announceRecord" : "announce", [who, say(ctx, "level_" + r.level), duration(r.ms)]) }];
}

// ---- Interface (cf. packagedialog.h) : à gauche les trois niveaux, à jouer ou à classer ; à droite la grille ou
// le classement. Vue : {current: "play:<niveau>" | "rank:<niveau>", games: {niveau: partie}, cursor, cursorShown}
// partie : {round, moves, flags, started, ms, sent} ; gardée sur ce poste (save, ctx.progress) d'une ouverture à
// l'autre. Le chrono part au premier clic et ne s'arrête pas fenêtre fermée.

function validGame(g) {
    return g && typeof g.round === "string" && Array.isArray(g.moves) && Array.isArray(g.flags)
        && g.moves.every(Number.isInteger) && g.flags.every(Number.isInteger);
}

function newGame(ctx) {
    return { round: ctx.round || "", moves: [], flags: [], started: 0, ms: 0, sent: false };
}

function levelOf(view) {
    const l = (view.current || "").split(":")[1];
    return Levels[l] ? l : "beginner";
}

function boardOf(levelName, g, ctx) {
    return g.moves.length ? replay(levelName, g.round, g.moves, ctx) : null;
}

function published(state, g) {
    return state.results.some(function (r) { return r.round === g.round; });
}

const CellColors = ["", "#1565c0", "#2e7d32", "#c62828", "#6a1b9a", "#ef6c00", "#00838f", "#37474f", "#757575"];

// Le plateau garde ses couleurs claires en mode sombre (les noms de la palette, eux, s'inversent : cf. AppView)
const BoardColors = { shown: "#e9eef6", ink: "#1f1f1f", cursor: "#0b57d0" };

function scene(levelName, g, view, ctx) {
    const level = Levels[levelName], w = level.width, h = level.height, top = 1.2;
    const board = boardOf(levelName, g, ctx), over = board && board.over(), flags = new Set(g.flags);
    const won = board && board.won(), lost = over && !won;
    if (won) // gagné : un drapeau sur chaque mine
        for (let i = 0; i < w * h; ++i)
            if (board.mine[i])
                flags.add(i);
    const items = [];
    const left = won ? 0 : level.mines - g.flags.length;
    items.push({ text: say(ctx, "mines", [], left), at: [w * 0.2, 0.55], size: 0.6, bold: true });
    const elapsed = g.ms || (g.started ? ctx.now - g.started : 0);
    items.push({ text: clock(elapsed), at: [w * 0.8, 0.55], size: 0.6, bold: true });
    for (let i = 0; i < w * h; ++i) {
        const x = i % w, y = top + Math.floor(i / w), box = [x + 0.04, y + 0.04, 0.92, 0.92];
        const shown = board && board.revealed[i], mine = board && board.mine[i];
        const cell = { rect: box, radius: 0.12, id: "c:" + i };
        if (shown) {
            cell.fill = BoardColors.shown;
            if (board.count[i]) {
                cell.text = String(board.count[i]);
                cell.textColor = CellColors[board.count[i]];
                cell.textSize = 0.62;
                cell.bold = true;
            }
        } else if (lost && mine) {
            cell.fill = i === board.exploded ? "danger" : "#f2b8b5";
        } else {
            cell.fill = "#b9c4d0";
        }
        items.push(cell);
        if (lost && mine) { // la mine
            items.push({ circle: [x + 0.5, y + 0.5, 0.24], fill: BoardColors.ink });
            for (const d of [[0, -0.36, 0, 0.36], [-0.36, 0, 0.36, 0], [-0.26, -0.26, 0.26, 0.26], [-0.26, 0.26, 0.26, -0.26]])
                items.push({ line: [x + 0.5 + d[0], y + 0.5 + d[1], x + 0.5 + d[2], y + 0.5 + d[3]], stroke: BoardColors.ink, width: 0.07 });
        }
        if (flags.has(i) && !shown && !(lost && mine)) { // le drapeau (perdu : la mine à sa place)
            const wrong = lost && !mine;
            items.push({ line: [x + 0.38, y + 0.2, x + 0.38, y + 0.8], stroke: BoardColors.ink, width: 0.07, opacity: wrong ? 0.4 : 1 });
            items.push({ rect: [x + 0.38, y + 0.2, 0.36, 0.26], fill: "danger", opacity: wrong ? 0.4 : 1 });
        }
    }
    if (view.cursorShown && view.cursor >= 0 && view.cursor < w * h)
        items.push({ rect: [view.cursor % w + 0.02, top + Math.floor(view.cursor / w) + 0.02, 0.96, 0.96], radius: 0.14,
                     stroke: BoardColors.cursor, width: 0.08 });
    return { size: [w, h + top], items: items };
}

function playPage(state, view, ctx) {
    const levelName = levelOf(view), g = view.games[levelName] || newGame(ctx);
    const board = boardOf(levelName, g, ctx), over = board && board.over();
    const main = [{ text: say(ctx, levelName) + " · " + levelDetail(levelName, ctx), style: "title" },
                  { scene: scene(levelName, g, view, ctx) }];
    let status = say(ctx, "start");
    if (over)
        status = (board.won() ? say(ctx, "won", [duration(g.ms)]) : say(ctx, "lost")) + " "
            + say(ctx, g.sent || published(state, g) ? "sent" : "unsent");
    else if (board)
        status = say(ctx, "help");
    main.push({ text: status, style: over ? "normal" : "hint", align: "center" });
    const buttons = [{ id: "new", label: say(ctx, "newGame"), primary: !!over,
                       confirm: board && !over ? say(ctx, "abandon") : "" }];
    if (over && !g.sent && !published(state, g))
        buttons.push({ id: "send", label: say(ctx, "send") });
    main.push({ buttons: buttons });
    return main;
}

function levelDetail(levelName, ctx) {
    const l = Levels[levelName];
    return say(ctx, "levelDetail", [l.width, l.height, l.mines]);
}

function rankPage(state, view, ctx) {
    const levelName = levelOf(view), rows = [];
    ranking(state, levelName).forEach(function (p, i) {
        rows.push([p.best < 0 ? "–" : String(i + 1), nameOf(ctx, p.player), p.best < 0 ? "–" : duration(p.best),
                   String(p.wins), String(p.games)]);
    });
    const main = [{ text: say(ctx, "rankings") + " · " + say(ctx, levelName) + " (" + levelDetail(levelName, ctx) + ")",
                    style: "title" }];
    if (!rows.length)
        main.push({ text: say(ctx, "nobodyYet"), style: "hint", align: "center" });
    else
        main.push({ table: { columns: [say(ctx, "rank"), say(ctx, "player"), say(ctx, "bestTime"), say(ctx, "wins"),
                                       say(ctx, "played")], rows: rows, stretch: 1 } });
    return main;
}

function copyView(view) {
    const games = {};
    for (const l of LevelOrder)
        if (view.games && validGame(view.games[l]))
            games[l] = { round: view.games[l].round, moves: view.games[l].moves.slice(), flags: view.games[l].flags.slice(),
                         started: Number(view.games[l].started) || 0, ms: Number(view.games[l].ms) || 0,
                         sent: !!view.games[l].sent };
    return { current: view.current || "play:beginner", games: games, cursor: Number.isInteger(view.cursor) ? view.cursor : -1,
             cursorShown: !!view.cursorShown };
}

function saved(view) {
    return JSON.stringify(view.games);
}

const pages = {
    start(state, ctx) {
        let games = {};
        try {
            games = JSON.parse(ctx.progress || "{}") || {};
        } catch (e) {
            games = {};
        }
        // La partie en cours la plus récente
        let current = "play:beginner", latest = -1;
        for (const l of LevelOrder)
            if (validGame(games[l]) && games[l].moves.length && Number(games[l].started) > latest) {
                latest = Number(games[l].started);
                current = "play:" + l;
            }
        return copyView({ current: current, games: games, cursor: -1, cursorShown: false });
    },

    page(state, view, ctx) {
        const items = [];
        for (const l of LevelOrder) {
            const g = view.games[l], best = ranking(state, l).find(function (p) { return p.player === ctx.me; });
            const board = g && boardOf(l, g, ctx);
            const subtitle = board && !board.over() ? say(ctx, "inProgress")
                : best && best.best >= 0 ? say(ctx, "best", [duration(best.best)]) : levelDetail(l, ctx);
            items.push({ id: "play:" + l, title: say(ctx, l), subtitle: subtitle, group: say(ctx, "play") });
        }
        for (const l of LevelOrder) {
            const n = state.results.filter(function (r) { return r.level === l; }).length;
            items.push({ id: "rank:" + l, title: say(ctx, l), subtitle: n ? say(ctx, "games", [], n) : say(ctx, "none"),
                         group: say(ctx, "rankings") });
        }
        const playing = view.current.indexOf("play:") === 0;
        const g = view.games[levelOf(view)], board = playing && g ? boardOf(levelOf(view), g, ctx) : null;
        const result = { sidebar: { items: items, selected: view.current },
                       main: playing ? playPage(state, view, ctx) : rankPage(state, view, ctx) };
        if (board && !board.over())
            result.tick = 1000; // le chrono avance
        return result; // pas « page » : en Qt 5, le nom de la méthode qui la contient
    },

    input(state, view, event, ctx) {
        const v = copyView(view), out = function (extra) {
            const r = { view: v, save: saved(v) };
            for (const k in extra || {})
                r[k] = extra[k];
            return r;
        };
        const id = event.click || event.select;
        if (id && (id.indexOf("play:") === 0 || id.indexOf("rank:") === 0)) {
            v.current = id;
            v.cursorShown = false;
            return out();
        }
        if (event.result) {
            const q = event.result.request || {}, g = v.games[q.level];
            if (event.result.ok && g && g.round === q.round)
                g.sent = true;
            return out();
        }
        if (v.current.indexOf("play:") !== 0)
            return out();
        const levelName = levelOf(v), level = Levels[levelName], n = level.width * level.height;
        if (!v.games[levelName] || !v.games[levelName].round)
            v.games[levelName] = newGame(ctx);
        const g = v.games[levelName];
        let board = boardOf(levelName, g, ctx);
        const over = board && board.over();
        const publish = function () {
            return out({ act: { type: "result", level: levelName, round: g.round, moves: g.moves, ms: g.ms } });
        };
        if (id === "new") {
            v.games[levelName] = newGame(ctx);
            v.cursorShown = false;
            return out();
        }
        if (id === "send")
            return over && !g.sent && !published(state, g) ? publish() : out();
        if (over || event.changed || event.tick)
            return out();
        // Découvrir une case (ou les voisines d'un chiffre entouré de ses drapeaux), poser un drapeau
        const flags = new Set(g.flags);
        const reveal = function (i) {
            if (flags.has(i))
                return out();
            if (!board) {
                g.moves = [i];
                g.started = ctx.now;
                board = boardOf(levelName, g, ctx);
            } else if (board.revealed[i]) {
                const around = neighbors(level, i);
                if (!board.count[i] || around.filter(function (m) { return flags.has(m); }).length !== board.count[i])
                    return out();
                for (const m of around)
                    if (!flags.has(m) && board.reveal(m))
                        g.moves.push(m);
            } else if (board.reveal(i)) {
                g.moves.push(i);
            }
            g.flags = g.flags.filter(function (f) { return !board.revealed[f]; });
            if (board.over()) {
                g.ms = Math.min(MaxMs, Math.max(0, ctx.now - g.started));
                return publish();
            }
            return out();
        };
        const flag = function (i) {
            if (!board || board.revealed[i])
                return out();
            if (flags.has(i))
                g.flags = g.flags.filter(function (f) { return f !== i; });
            else
                g.flags.push(i);
            return out();
        };
        const cell = function (text) {
            const i = text && text.indexOf("c:") === 0 ? Number(text.slice(2)) : -1;
            return Number.isInteger(i) && i >= 0 && i < n ? i : -1;
        };
        if (cell(event.click) >= 0)
            return reveal(cell(event.click));
        if (cell(event.flag) >= 0)
            return flag(cell(event.flag));
        const moves = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, -1], ArrowDown: [0, 1] }[event.key];
        const flagKey = event.text === "f" || event.text === "F";
        if (moves || event.key === "Enter" || event.key === "Space" || flagKey) {
            if (v.cursor < 0 || v.cursor >= n)
                v.cursor = Math.floor(level.height / 2) * level.width + Math.floor(level.width / 2);
            v.cursorShown = true;
            if (moves) {
                const x = Math.min(level.width - 1, Math.max(0, v.cursor % level.width + moves[0]));
                const y = Math.min(level.height - 1, Math.max(0, Math.floor(v.cursor / level.width) + moves[1]));
                v.cursor = y * level.width + x;
                return out();
            }
            return flagKey ? flag(v.cursor) : reveal(v.cursor);
        }
        return out();
    },
};

const app = {
    // Les résultats valables, dans l'ordre d'arrivée (cf. Apps::Table)
    rebuild(events, ctx) {
        return { results: results(Array.isArray(events) ? events : [], ctx) };
    },
    action: action,
    announce: announce,
    start: pages.start,
    page: pages.page,
    input: pages.input,
};
