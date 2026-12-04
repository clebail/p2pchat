// Cocoban, à jouer quand on veut (cf. APP_GUIDE.md, « free and match apps ») : pousser chaque caisse sur une cible, une
// à la fois, sans jamais tirer. Repris de github.com/clebail/sokojs ; n'existe qu'en paquet (pas de version C++).
//
// Niveaux : assets/levels.txt (ceux de sokojs, au format .xsb, chacun précédé de « ; <numéro> ») ; les mêmes pour
// tout le monde, à ne jamais modifier (les résultats publiés en dépendent ; tst_script en fige l'empreinte).
// Une partie = une manche, tirée par ce poste (ctx.round, cf. Apps::roundId) quand on commence un niveau.
// Résultat publié une fois le niveau résolu : "<niveau>;<ms>;<coups>", coups en notation LURD (l, u, r, d : un pas ;
// L, U, R, D : une poussée), les suites d'un même coup abrégées (« 3l » pour « lll ») ; rejoué par chaque membre.
// Classement par niveau : le moins de poussées, puis de coups, puis le plus rapide. Le chrono est déclaré.

const Kind = { Result: "result" };
const MaxMs = 7 * 24 * 3600 * 1000;
const MaxMoves = 20000;
const MinWidth = 12; // largeur de scène minimale, en cases
const Sprites = { wall: [0, 0], box: [32, 0], goal: [0, 32], boxOnGoal: [32, 32], front: [0, 64], left: [32, 64],
                  right: [0, 96] }; // coin haut gauche dans sprites.png
const Steps = { l: [-1, 0], u: [0, -1], r: [1, 0], d: [0, 1] };
const StepMs = 70; // un clic loin du joueur : il y marche, une case à la fois (cf. walk)

// ---- Niveaux

let levelCache = null;

function levels(ctx) {
    if (levelCache)
        return levelCache;
    const out = [];
    let rows = null;
    for (const line of String(ctx.asset("levels.txt")).split("\n")) {
        if (line.indexOf(";") === 0) {
            rows = [];
            out.push(rows);
        } else if (rows && line.trim() !== "") {
            rows.push(line);
        }
    }
    levelCache = out.map(parseLevel);
    return levelCache;
}

function parseLevel(rows) {
    const width = Math.max.apply(null, rows.map(function (r) { return r.length; })), height = rows.length;
    const level = { width: width, height: height, wall: new Uint8Array(width * height),
                    goal: new Uint8Array(width * height), boxes: [], player: -1, floor: new Uint8Array(width * height) };
    for (let y = 0; y < height; ++y)
        for (let x = 0; x < width; ++x) {
            const c = rows[y][x] || " ", i = y * width + x;
            if (c === "#")
                level.wall[i] = 1;
            if (c === "." || c === "*" || c === "+")
                level.goal[i] = 1;
            if (c === "$" || c === "*")
                level.boxes.push(i);
            if (c === "@" || c === "+")
                level.player = i;
        }
    // Le sol : ce que le joueur atteint en passant à travers les caisses (le reste est hors du niveau)
    const stack = [level.player];
    while (stack.length) {
        const i = stack.pop();
        if (level.floor[i] || level.wall[i])
            continue;
        level.floor[i] = 1;
        const x = i % width, y = Math.floor(i / width);
        for (const k in Steps) {
            const nx = x + Steps[k][0], ny = y + Steps[k][1];
            if (nx >= 0 && nx < width && ny >= 0 && ny < height)
                stack.push(ny * width + nx);
        }
    }
    return level;
}

// ---- Une partie

function Board(level) {
    this.level = level;
    this.box = new Uint8Array(level.width * level.height);
    for (const b of level.boxes)
        this.box[b] = 1;
    this.player = level.player;
    this.moves = "";
    this.pushes = 0;
}
Board.prototype.target = function (i, step) { // la case voisine, -1 hors du niveau
    const w = this.level.width, x = i % w + step[0], y = Math.floor(i / w) + step[1];
    return x >= 0 && x < w && y >= 0 && y < this.level.height && this.level.floor[y * w + x] ? y * w + x : -1;
};
// Un pas dans une direction (l, u, r, d) : la lettre jouée (majuscule si une caisse est poussée), "" si impossible
Board.prototype.step = function (dir) {
    const to = this.target(this.player, Steps[dir]);
    if (to < 0)
        return "";
    if (this.box[to]) {
        const beyond = this.target(to, Steps[dir]);
        if (beyond < 0 || this.box[beyond])
            return "";
        this.box[to] = 0;
        this.box[beyond] = 1;
        this.pushes++;
        dir = dir.toUpperCase();
    }
    this.player = to;
    this.moves += dir;
    return dir;
};
Board.prototype.won = function () {
    for (let i = 0; i < this.box.length; ++i)
        if (this.box[i] && !this.level.goal[i])
            return false;
    return true;
};
// Plus court chemin du joueur jusqu'à une case libre (sans pousser) : les lettres, null si elle est hors d'atteinte
Board.prototype.path = function (goal) {
    if (goal === this.player)
        return "";
    const from = new Int32Array(this.box.length).fill(-1), how = [], queue = [this.player];
    from[this.player] = this.player;
    for (let q = 0; q < queue.length; ++q) {
        const i = queue[q];
        for (const k of ["u", "l", "r", "d"]) {
            const j = this.target(i, Steps[k]);
            if (j < 0 || this.box[j] || from[j] >= 0)
                continue;
            from[j] = i;
            how[j] = k;
            if (j === goal) {
                let out = "";
                for (let c = goal; c !== this.player; c = from[c])
                    out = how[c] + out;
                return out;
            }
            queue.push(j);
        }
    }
    return null;
};

// Une partie rejouée : la grille, ou null si un coup est impossible ou mal noté (poussée notée en pas, ou l'inverse)
function replay(level, moves) {
    const board = new Board(level);
    for (const c of moves) {
        const lower = c.toLowerCase();
        if (!Steps[lower] || board.step(lower) !== c)
            return null;
    }
    return board;
}

function encodeMoves(moves) { // « llluR » -> « 3luR »
    let out = "";
    for (let i = 0; i < moves.length;) {
        let j = i;
        while (j < moves.length && moves[j] === moves[i])
            ++j;
        out += (j - i > 1 ? String(j - i) : "") + moves[i];
        i = j;
    }
    return out;
}

function decodeMoves(text) { // null : mal écrit
    if (typeof text !== "string" || !/^([1-9][0-9]{0,3})?[lurdLURD](([1-9][0-9]{0,3})?[lurdLURD])*$/.test(text))
        return null;
    let out = "";
    const re = /([1-9][0-9]{0,3})?([lurdLURD])/g;
    let m;
    while ((m = re.exec(text))) {
        const n = m[1] ? Number(m[1]) : 1;
        if (out.length + n > MaxMoves)
            return null;
        for (let k = 0; k < n; ++k)
            out += m[2];
    }
    return out;
}

// ---- Résultats

// Identifiant d'une manche lié au poste qui la crée (cf. Apps::roundId) : seul ce poste peut en publier le résultat
function createdBy(round, author, ctx) {
    return typeof round === "string" && round.length === 24 && author !== "" && round.slice(0, 8)
        + ctx.hash("p2pchat-go-round\u0000" + author + "\u0000" + round.slice(0, 8)).slice(0, 16) === round;
}

function isNumber(text, max) {
    return typeof text === "string" && /^[0-9]+$/.test(text) && text.length <= max && (text.length === 1 || text[0] !== "0");
}

function decodeResult(payload, ctx) {
    const parts = typeof payload === "string" ? payload.split(";") : [];
    if (parts.length !== 3 || !isNumber(parts[0], 3) || !isNumber(parts[1], 9))
        return null;
    const level = Number(parts[0]), ms = Number(parts[1]), moves = decodeMoves(parts[2]);
    if (level < 1 || level > levels(ctx).length || ms < 1 || ms > MaxMs || moves === null)
        return null;
    return { level: level, ms: ms, moves: moves };
}

function solved(levelNumber, moves, ctx) { // la grille rejouée, résolue ; null sinon
    const board = replay(levels(ctx)[levelNumber - 1], moves);
    return board && board.won() ? board : null;
}

// Ce qu'un résultat rejoué a donné, par enregistrement : jusqu'à 20 000
// coups chacun, chaque rebuild ne rejoue que les nouveaux
const checked = new Map();

function check(e, ctx) { // {level, ms, moves, pushes}, ou null : pas valable
    // Le contenu entier, pas seulement l'identifiant : deux enregistrements ne se confondent jamais
    const key = [e.id, e.round, e.author, e.payload].join("\u0000");
    if (checked.has(key))
        return checked.get(key);
    let out = null;
    if (createdBy(e.round, e.author, ctx)) {
        const r = decodeResult(e.payload, ctx);
        const board = r && solved(r.level, r.moves, ctx);
        if (board)
            out = { level: r.level, ms: r.ms, moves: r.moves.length, pushes: board.pushes };
    }
    if (checked.size >= 20000)
        checked.clear();
    checked.set(key, out);
    return out;
}

// Un résultat par manche, le même chez tous quel que soit l'ordre d'arrivée (le plus ancien d'après sa date, puis le
// plus petit identifiant)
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
            out.push({ id: e.id, round: e.round, player: e.player, level: c[1].level, ms: c[1].ms, moves: c[1].moves,
                       pushes: c[1].pushes, ts: e.ts });
    }
    return out;
}

function action(state, request, ctx) {
    const q = request || {};
    if (q.type !== "result" || !Number.isInteger(q.level) || q.level < 1 || q.level > levels(ctx).length
        || typeof q.moves !== "string" || typeof q.ms !== "number" || !(q.ms >= 1 && q.ms <= MaxMs)
        || q.moves.length > MaxMoves || state.results.some(function (r) { return r.round === q.round; })
        || !solved(q.level, q.moves, ctx))
        return null;
    return { round: q.round, kind: Kind.Result, payload: q.level + ";" + Math.floor(q.ms) + ";" + encodeMoves(q.moves) };
}

function better(a, b) { // a avant b au classement
    return a.pushes - b.pushes || a.moves - b.moves || a.ms - b.ms || a.ts - b.ts;
}

// Classement d'un niveau : la meilleure partie de chaque joueur
function ranking(state, levelNumber) {
    const best = new Map(), count = new Map();
    for (const r of state.results) {
        if (r.level !== levelNumber)
            continue;
        count.set(r.player, (count.get(r.player) || 0) + 1);
        if (!best.has(r.player) || better(r, best.get(r.player)) < 0)
            best.set(r.player, r);
    }
    return Array.from(best.values()).sort(better).map(function (r) {
        return { player: r.player, pushes: r.pushes, moves: r.moves, ms: r.ms, games: count.get(r.player) };
    });
}

// ---- Textes

const Texts = {
    fr: {
        levels: "Niveaux", level: "Niveau %1", solvedIn: "résolu : %1 poussées, %2 coups", inProgress: "en cours",
        counters: "Coups : %1 · poussées : %2", undo: "Annuler", restart: "Recommencer", replay: "Rejouer",
        next: "Niveau suivant", send: "Envoyer le résultat", ranking: "Classement", board: "Revenir au niveau",
        restartAsk: "Recommencer ce niveau depuis le début ?",
        help: "Flèches : un pas (ou pousser) · clic sur une case : y aller · clic sur une caisse voisine : la pousser · Retour arrière : annuler",
        won: "Résolu en %1 poussées et %2 coups (%3) !", sent: "Résultat envoyé aux membres.",
        unsent: "Résultat pas encore envoyé (réseau pas prêt).",
        rank: "#", player: "Joueur", pushes: "Poussées", moves: "Coups", time: "Temps", played: "Parties",
        nobodyYet: "Personne n'a encore résolu ce niveau.",
        announce: "📦 %1 résolu le niveau %2 de Cocoban en %3 poussées et %4 coups",
        record: " : record de la conversation !", has: "a", have: "avez", you: "vous",
    },
    en: {
        levels: "Levels", level: "Level %1", solvedIn: "solved: %1 pushes, %2 moves", inProgress: "in progress",
        counters: "Moves: %1 · pushes: %2", undo: "Undo", restart: "Restart", replay: "Play again",
        next: "Next level", send: "Send the result", ranking: "Ranking", board: "Back to the level",
        restartAsk: "Restart this level from the beginning?",
        help: "Arrows: one step (or push) · click a cell: walk there · click a neighbouring box: push it · Backspace: undo",
        won: "Solved in %1 pushes and %2 moves (%3)!", sent: "Result sent to the members.",
        unsent: "Result not sent yet (network not ready).",
        rank: "#", player: "Player", pushes: "Pushes", moves: "Moves", time: "Time", played: "Games",
        nobodyYet: "Nobody has solved this level yet.",
        announce: "📦 %1 solved Cocoban level %2 in %3 pushes and %4 moves",
        record: ": conversation record!", has: "", have: "", you: "you",
    },
};

function say(ctx, key, args) {
    const text = (Texts[ctx.lang] || Texts.fr)[key];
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

function clock(ms) {
    const s = Math.floor(Math.max(0, ms) / 1000);
    return s >= 3600 ? Math.floor(s / 3600) + ":" + pad2(Math.floor(s / 60) % 60) + ":" + pad2(s % 60)
                     : Math.floor(s / 60) + ":" + pad2(s % 60);
}

function nameOf(ctx, player) {
    return (ctx.names && ctx.names[player]) || player;
}

function announce(state, event, ctx) {
    const r = state.results.find(function (x) { return x.id === event.id; });
    if (!r)
        return [];
    const record = !state.results.some(function (x) { return x !== r && x.level === r.level && better(x, r) < 0; });
    const me = r.player === ctx.me, fr = ctx.lang !== "en";
    let who = me ? say(ctx, "you") : nameOf(ctx, r.player);
    if (fr)
        who += " " + say(ctx, me ? "have" : "has");
    if (me)
        who = who[0].toUpperCase() + who.slice(1);
    return [{ key: r.id, ts: r.ts,
              text: say(ctx, "announce", [who, r.level, r.pushes, r.moves]) + (record ? say(ctx, "record") : "") }];
}

// ---- Interface (cf. packagedialog.h) : à gauche les niveaux, à droite le niveau choisi (ou son classement).
// Vue : {current: numéro du niveau, ranking: classement montré, games: {niveau: partie}}
// partie : {round, moves (LURD, sans les coups annulés), started, ms, sent} ; gardée sur ce poste (save,
// ctx.progress). Le chrono part au premier pas et ne s'arrête pas fenêtre fermée.

function newGame(ctx) {
    return { round: ctx.round || "", moves: "", started: 0, ms: 0, sent: false };
}

function validGame(g) {
    return g && typeof g.round === "string" && typeof g.moves === "string" && /^[lurdLURD]*$/.test(g.moves)
        && g.moves.length <= MaxMoves;
}

function copyView(view, count) {
    const games = {};
    for (const k in view.games || {}) {
        const g = view.games[k], n = Number(k);
        if (Number.isInteger(n) && n >= 1 && n <= count && validGame(g))
            games[n] = { round: g.round, moves: g.moves, started: Number(g.started) || 0, ms: Number(g.ms) || 0,
                         sent: !!g.sent };
    }
    const current = Number(view.current);
    // walking : les pas qui restent à faire (un par {tick}), jamais gardés d'une ouverture à l'autre
    return { current: Number.isInteger(current) && current >= 1 && current <= count ? current : 1,
             ranking: !!view.ranking, games: games,
             walking: typeof view.walking === "string" && /^[udlr]*$/.test(view.walking) ? view.walking : "" };
}

function published(state, g) {
    return state.results.some(function (r) { return r.round === g.round; });
}

function boardOf(ctx, n, g) {
    return replay(levels(ctx)[n - 1], g ? g.moves : "") || new Board(levels(ctx)[n - 1]);
}

function scene(ctx, n, g, board) {
    // Les petits niveaux centrés dans une scène d'au moins MinWidth cases (sinon, des cases démesurées)
    const level = board.level, w = level.width, width = Math.max(w, MinWidth), left = (width - w) / 2;
    const top = 1.2, items = [], textSize = Math.min(0.55, width / 24);
    items.push({ text: say(ctx, "counters", [board.moves.length, board.pushes]), at: [width * 0.38, 0.55], size: textSize });
    const elapsed = g.ms || (g.started ? ctx.now - g.started : 0);
    items.push({ text: clock(elapsed), at: [width * 0.88, 0.55], size: textSize, bold: true });
    // Planche de sprites du dépôt (assets/sprites.png, cases de 32 pixels) ; le joueur regarde du côté de son pas
    const last = board.moves.slice(-1).toLowerCase(), player = last === "l" ? Sprites.left : last === "r" ? Sprites.right
                                                                                                         : Sprites.front;
    const sprite = function (s, x, y, id) {
        const out = { image: "sprites.png", rect: [x, y, 1, 1], source: [s[0], s[1], 32, 32] };
        if (id)
            out.id = id;
        return out;
    };
    for (let i = 0; i < w * level.height; ++i) {
        const x = left + i % w, y = top + Math.floor(i / w);
        if (level.wall[i])
            items.push(sprite(Sprites.wall, x, y));
        if (!level.floor[i])
            continue;
        items.push({ rect: [x, y, 1, 1], fill: "#ffecb3", id: "c:" + i });
        if (level.goal[i] && !board.box[i])
            items.push(sprite(Sprites.goal, x, y));
        if (board.box[i])
            items.push(sprite(level.goal[i] ? Sprites.boxOnGoal : Sprites.box, x, y, "c:" + i));
        if (board.player === i)
            items.push(sprite(player, x, y));
    }
    // Écran tactile : glisser le doigt fait un pas (ou pousse), comme une flèche du clavier
    return { size: [width, level.height + top], swipe: true, items: items };
}

function levelPage(state, view, ctx) {
    const n = view.current, g = view.games[n] || newGame(ctx), board = boardOf(ctx, n, g), done = board.won();
    const main = [{ text: say(ctx, "level", [n]), style: "title" }];
    if (view.ranking) {
        const rows = ranking(state, n).map(function (r, i) {
            return [String(i + 1), nameOf(ctx, r.player), String(r.pushes), String(r.moves), duration(r.ms), String(r.games)];
        });
        if (rows.length)
            main.push({ table: { columns: [say(ctx, "rank"), say(ctx, "player"), say(ctx, "pushes"), say(ctx, "moves"),
                                           say(ctx, "time"), say(ctx, "played")], rows: rows, stretch: 1 } });
        else
            main.push({ text: say(ctx, "nobodyYet"), style: "hint", align: "center" });
        main.push({ buttons: [{ id: "board", label: say(ctx, "board"), primary: true }] });
        return main;
    }
    main.push({ scene: scene(ctx, n, g, board) });
    const sent = g.sent || published(state, g);
    main.push({ text: done ? say(ctx, "won", [board.pushes, board.moves.length, duration(g.ms)]) + " "
                             + say(ctx, sent ? "sent" : "unsent")
                           : say(ctx, "help"),
                style: done ? "normal" : "hint", align: "center" });
    const buttons = [];
    if (done) {
        if (!sent)
            buttons.push({ id: "send", label: say(ctx, "send") });
        buttons.push({ id: "restart", label: say(ctx, "replay") });
        if (n < levels(ctx).length)
            buttons.push({ id: "next", label: say(ctx, "next"), primary: true });
    } else {
        buttons.push({ id: "undo", label: say(ctx, "undo"), enabled: board.moves.length > 0 });
        buttons.push({ id: "restart", label: say(ctx, "restart"), enabled: board.moves.length > 0,
                       confirm: say(ctx, "restartAsk") });
    }
    buttons.push({ id: "ranking", label: say(ctx, "ranking") });
    main.push({ buttons: buttons });
    return main;
}

const pages = {
    start(state, ctx) {
        let games = {};
        try {
            games = JSON.parse(ctx.progress || "{}") || {};
        } catch (e) {
            games = {};
        }
        // Le niveau joué le plus récemment
        let current = 1, latest = -1;
        for (const k in games)
            if (games[k] && Number(games[k].started) > latest) {
                latest = Number(games[k].started);
                current = Number(k);
            }
        return copyView({ current: current, ranking: false, games: games }, levels(ctx).length);
    },

    page(state, view, ctx) {
        const items = [];
        for (let n = 1; n <= levels(ctx).length; ++n) {
            const g = view.games[n], mine = ranking(state, n).find(function (r) { return r.player === ctx.me; });
            const playing = g && g.moves && !boardOf(ctx, n, g).won();
            items.push({ id: "level:" + n, title: say(ctx, "level", [n]), group: say(ctx, "levels"),
                         subtitle: playing ? say(ctx, "inProgress") : mine ? say(ctx, "solvedIn", [mine.pushes, mine.moves]) : "" });
        }
        const g = view.games[view.current], board = g ? boardOf(ctx, view.current, g) : null;
        const result = { sidebar: { items: items, selected: "level:" + view.current }, main: levelPage(state, view, ctx) };
        if (view.walking)
            result.tick = StepMs; // le joueur marche
        else if (!view.ranking && g && g.started && board && !board.won())
            result.tick = 1000; // le chrono avance
        return result; // pas « page » : en Qt 5, le nom de la méthode qui la contient
    },

    input(state, view, event, ctx) {
        const count = levels(ctx).length, v = copyView(view, count), out = function (extra) {
            const r = { view: v };
            if (!v.walking) // pas à chaque pas : la partie est gardée une fois arrivé
                r.save = JSON.stringify(v.games);
            for (const k in extra || {})
                r[k] = extra[k];
            return r;
        };
        // Une marche en cours : continuée au {tick} (et à l'arrivée d'un enregistrement), interrompue par tout le
        // reste (une touche, un autre clic : le joueur s'arrête là où il est)
        const walking = v.walking;
        if (!event.changed)
            v.walking = "";
        const id = event.click || event.select;
        if (id && id.indexOf("level:") === 0) {
            const n = Number(id.slice(6));
            if (Number.isInteger(n) && n >= 1 && n <= count) {
                v.current = n;
                v.ranking = false;
            }
            return out();
        }
        if (event.result) {
            const q = event.result.request || {}, g = v.games[q.level];
            if (event.result.ok && g && g.round === q.round)
                g.sent = true;
            return out();
        }
        if (id === "ranking" || id === "board") {
            v.ranking = id === "ranking";
            return out();
        }
        const n = v.current;
        if (!v.games[n] || !v.games[n].round)
            v.games[n] = newGame(ctx);
        const g = v.games[n], board = boardOf(ctx, n, g), done = board.won();
        const publish = function () {
            return out({ act: { type: "result", level: n, round: g.round, moves: g.moves, ms: g.ms } });
        };
        if (id === "restart") {
            v.games[n] = newGame(ctx);
            return out();
        }
        if (id === "next") {
            v.current = Math.min(count, n + 1);
            return out();
        }
        if (id === "send")
            return done && !g.sent && !published(state, g) ? publish() : out();
        // Un pas, puis les suivants à chaque {tick} : on voit le joueur marcher, il ne saute pas à l'arrivée
        const walk = function (letters) {
            if (!letters || !board.step(letters[0]))
                return out();
            v.walking = letters.slice(1);
            if (!g.started)
                g.started = ctx.now;
            g.moves = board.moves;
            if (board.won()) {
                v.walking = "";
                g.ms = Math.min(MaxMs, Math.max(0, ctx.now - g.started));
                return publish();
            }
            return out();
        };
        if (event.tick && walking && !v.ranking && !done)
            return walk(walking);
        if (v.ranking || done || event.changed || event.tick)
            return out();
        if (id === "undo" || event.key === "Backspace") {
            g.moves = g.moves.slice(0, -1);
            return out();
        }
        // Des pas : flèches, clic sur une case atteignable, clic sur une caisse voisine
        const arrow = { ArrowLeft: "l", ArrowUp: "u", ArrowRight: "r", ArrowDown: "d" }[event.key];
        if (arrow)
            return walk(arrow);
        const cell = id && id.indexOf("c:") === 0 ? Number(id.slice(2)) : -1;
        if (!Number.isInteger(cell) || cell < 0 || cell >= board.box.length)
            return out();
        if (board.box[cell]) {
            for (const k in Steps)
                if (board.target(board.player, Steps[k]) === cell)
                    return walk(k);
            return out();
        }
        const path = board.path(cell);
        return path ? walk(path) : out();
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
