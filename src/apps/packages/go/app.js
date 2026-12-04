// Go entre membres d'une conversation (cf. APP_GUIDE.md) : défis, parties coup par coup, décompte, délai par coup,
// tournois. Mêmes règles, à l'identique, que l'ancienne version écrite en C++ (go.cpp, gomatch.cpp, gotournament.cpp,
// retirés depuis) : les deux reconstituaient les mêmes parties à partir des mêmes enregistrements, figés dans
// tst_script, pour que toutes les versions de l'application s'accordent.
//
// Seule différence voulue : le superko compare les positions entières, là où le C++ compare une empreinte SHA-256
// de 64 bits (même résultat, sauf collision d'empreintes).

const MinSize = 5, MaxSize = 19, DefaultSize = 9, DefaultKomiHalves = 15;
const Pass = -1;
const MaxMoves = 1000, DefaultMoveDays = 3, DayMs = 24 * 3600 * 1000;
const MinPlayers = 3, MaxPlayers = 10, MaxNameLength = 60;
const Columns = "ABCDEFGHJKLMNOPQRST"; // sans I, comme sur un goban
const Empty = 0, Black = 1, White = 2;
const Kind = { Challenge: "challenge", Accept: "accept", Decline: "decline", Move: "move", Resign: "resign",
               Dead: "dead", Agree: "agree", Resume: "resume", Timeout: "timeout", Tournament: "tournament",
               Join: "join", Leave: "leave", Start: "start", Cancel: "cancel" };

function opponent(s) {
    return s === Black ? White : s === White ? Black : Empty;
}

// Comme Apps::parseNumber / parseInt : un « - » facultatif puis des chiffres ASCII, rien d'autre
function parseInt32(text) {
    if (!/^-?\d{1,18}$/.test(text))
        return null;
    const n = Number(text);
    return n < -2147483648 || n > 2147483647 ? null : n;
}

// ---- Notation : colonnes A, B… sans I, rangées de bas en haut, « pass »

// Les blancs que retire QString::trimmed (QChar::isSpace)
const Space = "[\\t\\n\\v\\f\\r \\u0085\\u00a0\\u1680\\u2000-\\u200a\\u2028\\u2029\\u202f\\u205f\\u3000]";
const Trim = new RegExp("^" + Space + "+|" + Space + "+$", "g");

function pointToText(size, point) {
    if (point === Pass)
        return "pass";
    if (size < MinSize || size > MaxSize || point < 0 || point >= size * size)
        return "";
    return Columns[point % size] + String(size - Math.floor(point / size));
}

function pointFromText(size, text) { // null : illisible
    const t = String(text).replace(Trim, "").toUpperCase();
    if (t === "PASS")
        return Pass;
    if (size < MinSize || size > MaxSize || t.length < 2 || t.length > 3)
        return null;
    const x = Columns.indexOf(t[0]);
    const row = parseInt32(t.slice(1));
    if (x < 0 || x >= size || row === null || row < 1 || row > size || t[1] === "0")
        return null;
    return (size - row) * size + x;
}

// ---- Règles (cf. Go::Game)

function Game(size, komiHalves) {
    this.size = Math.min(MaxSize, Math.max(MinSize, size === undefined ? DefaultSize : size));
    this.komiHalves = komiHalves === undefined ? DefaultKomiHalves : komiHalves;
    this.board = new Array(this.size * this.size).fill(Empty);
    this.moves = [];
    this.seen = new Set([this.board.join("")]);
    this.passes = 0;
    this.capturedByBlack = 0;
    this.capturedByWhite = 0;
}

Game.prototype.copy = function () {
    const g = Object.create(Game.prototype);
    g.size = this.size;
    g.komiHalves = this.komiHalves;
    g.board = this.board.slice();
    g.moves = this.moves.slice();
    g.seen = new Set(this.seen);
    g.passes = this.passes;
    g.capturedByBlack = this.capturedByBlack;
    g.capturedByWhite = this.capturedByWhite;
    return g;
};

Game.prototype.toPlay = function () {
    return this.moves.length % 2 === 0 ? Black : White;
};
Game.prototype.over = function () {
    return this.passes >= 2;
};
Game.prototype.lastMove = function () {
    return this.moves.length === 0 ? Pass : this.moves[this.moves.length - 1];
};

// Voisins de chaque point, par taille : 4 entrées par point, -1 au bord ; calculés une fois
const NeighborTables = {};
function neighborTable(size) {
    let t = NeighborTables[size];
    if (!t) {
        t = new Int32Array(size * size * 4).fill(-1);
        for (let p = 0; p < size * size; ++p) {
            const x = p % size, y = Math.floor(p / size);
            if (x > 0)
                t[4 * p] = p - 1;
            if (x < size - 1)
                t[4 * p + 1] = p + 1;
            if (y > 0)
                t[4 * p + 2] = p - size;
            if (y < size - 1)
                t[4 * p + 3] = p + size;
        }
        NeighborTables[size] = t;
    }
    return t;
}

// Marques réutilisées d'un appel à l'autre (« vu » = marqué du tour en cours) : la reconstitution d'une longue partie
// ne crée plus des milliers de tableaux à jeter (le ramasse-miettes de certaines plateformes s'y perdait)
const Marks = { seen: new Uint32Array(MaxSize * MaxSize), stamp: 0 };
function nextStamp() {
    if (++Marks.stamp === 0xffffffff) {
        Marks.seen.fill(0);
        Marks.stamp = 1;
    }
    return Marks.stamp;
}

Game.prototype.neighbors = function (point) {
    const t = neighborTable(this.size), out = [];
    for (let k = 4 * point; k < 4 * point + 4; ++k)
        if (t[k] >= 0)
            out.push(t[k]);
    return out;
};

Game.prototype.chainIn = function (board, point) {
    const color = board[point];
    if (color === Empty)
        return [];
    const t = neighborTable(this.size), seen = Marks.seen, stamp = nextStamp(), out = [point];
    seen[point] = stamp;
    for (let i = 0; i < out.length; ++i)
        for (let k = 4 * out[i], end = k + 4; k < end; ++k) {
            const n = t[k];
            if (n >= 0 && seen[n] !== stamp && board[n] === color) {
                seen[n] = stamp;
                out.push(n);
            }
        }
    return out;
};

Game.prototype.hasLiberty = function (board, chain) {
    const t = neighborTable(this.size);
    for (let i = 0; i < chain.length; ++i)
        for (let k = 4 * chain[i], end = k + 4; k < end; ++k)
            if (t[k] >= 0 && board[t[k]] === Empty)
                return true;
    return false;
};

// Joue sur board (prises comprises) : "" si permis, sinon la raison ; captured[0] : pierres prises
Game.prototype.apply = function (board, point, color, captured) {
    if (point < 0 || point >= board.length)
        return "outOfBoard";
    if (board[point] !== Empty)
        return "occupied";
    const t = neighborTable(this.size), other = opponent(color);
    board[point] = color;
    captured[0] = 0;
    for (let k = 4 * point; k < 4 * point + 4; ++k) {
        const n = t[k];
        if (n < 0 || board[n] !== other)
            continue;
        const group = this.chainIn(board, n);
        if (!this.hasLiberty(board, group)) {
            for (let i = 0; i < group.length; ++i)
                board[group[i]] = Empty;
            captured[0] += group.length;
        }
    }
    if (!this.hasLiberty(board, this.chainIn(board, point)))
        return "suicide";
    return "";
};

// Le coup essayé sur une copie du plateau : {error, board, key, captured} ; play reprend ce plateau sans rejouer
Game.prototype.attempt = function (point) {
    if (this.over())
        return { error: "over" };
    if (point === Pass)
        return { error: "" };
    const board = this.board.slice(), captured = [0], error = this.apply(board, point, this.toPlay(), captured);
    if (error)
        return { error: error };
    const key = board.join("");
    return this.seen.has(key) ? { error: "superko" } : { error: "", board: board, key: key, captured: captured[0] };
};

Game.prototype.check = function (point) { // "" : le coup est permis
    return this.attempt(point).error;
};

Game.prototype.play = function (point) {
    const a = this.attempt(point);
    if (a.error)
        return false;
    const color = this.toPlay();
    this.moves.push(point);
    if (point === Pass) {
        ++this.passes;
        return true;
    }
    this.board = a.board;
    if (color === Black)
        this.capturedByBlack += a.captured;
    else
        this.capturedByWhite += a.captured;
    this.seen.add(a.key);
    this.passes = 0;
    return true;
};

Game.prototype.resume = function () {
    this.passes = 0;
};

Game.prototype.chainOf = function (point) {
    return point < 0 || point >= this.board.length ? [] : this.chainIn(this.board, point);
};

Game.prototype.areas = function (dead) {
    const board = this.board.slice();
    for (const p of dead || [])
        if (p >= 0 && p < board.length)
            board[p] = Empty;
    const out = board.slice(), seen = new Array(board.length).fill(false);
    for (let start = 0; start < board.length; ++start) {
        if (board[start] !== Empty || seen[start])
            continue;
        const region = [start];
        seen[start] = true;
        let black = false, white = false;
        for (let i = 0; i < region.length; ++i)
            for (const n of this.neighbors(region[i])) {
                if (board[n] === Empty) {
                    if (!seen[n]) {
                        seen[n] = true;
                        region.push(n);
                    }
                } else if (board[n] === Black) {
                    black = true;
                } else {
                    white = true;
                }
            }
        const owner = black === white ? Empty : black ? Black : White;
        for (const p of region)
            out[p] = owner;
    }
    return out;
};

Game.prototype.score = function (dead) { // en demi-points, komi compris pour Blanc
    const s = { black: 0, white: this.komiHalves };
    for (const a of this.areas(dead)) {
        if (a === Black)
            s.black += 2;
        else if (a === White)
            s.white += 2;
    }
    return s;
};

function winnerOf(score) {
    return score.black > score.white ? Black : White;
}

// ---- Contenus des enregistrements (cf. gomatch.h, gotournament.h)

function allowedSize(size) {
    return size === 9 || size === 13 || size === 19;
}

function allowedMoveDays(days) {
    return days === 1 || days === 3 || days === 7;
}

function decodeChallenge(payload) {
    const parts = String(payload).split(";");
    if (parts.length !== 4 || parts[3] === "")
        return null;
    const size = parseInt32(parts[0]), days = parseInt32(parts[2]);
    if (size === null || !allowedSize(size) || (parts[1] !== "b" && parts[1] !== "w") || days === null
        || !allowedMoveDays(days))
        return null;
    return { size: size, color: parts[1] === "w" ? White : Black, opponent: parts[3], moveDays: days };
}

function encodeChallenge(size, color, opponentPlayer, moveDays) {
    return size + ";" + (color === White ? "w" : "b") + ";" + moveDays + ";" + opponentPlayer;
}

function decodeMove(payload, size) {
    const parts = String(payload).split(";");
    if (parts.length !== 3)
        return null;
    const number = parseInt32(parts[0]);
    if (number === null || number < 1 || number > MaxMoves || (number === 1) !== (parts[1] === ""))
        return null;
    const point = pointFromText(size, parts[2]);
    return point === null ? null : { number: number, previous: parts[1], point: point };
}

function encodeMove(number, previousId, size, point) {
    return number + ";" + previousId + ";" + pointToText(size, point);
}

function decodeDead(payload, size) {
    const text = String(payload), sep = text.indexOf(";");
    if (sep <= 0)
        return null;
    const dead = new Set();
    for (const t of text.slice(sep + 1).split(",")) {
        if (t === "")
            continue;
        const p = pointFromText(size, t);
        if (p === null || p === Pass)
            return null;
        dead.add(p);
    }
    return { pass: text.slice(0, sep), dead: dead };
}

function encodeDead(passId, size, dead) {
    return passId + ";" + dead.slice().sort(function (a, b) { return a - b; })
        .map(function (p) { return pointToText(size, p); }).join(",");
}

function decodeTournament(payload) {
    const text = String(payload), a = text.indexOf(";"), b = text.indexOf(";", a + 1);
    if (a <= 0 || b <= a)
        return null;
    const size = parseInt32(text.slice(0, a)), days = parseInt32(text.slice(a + 1, b)), name = text.slice(b + 1);
    if (size === null || days === null || !allowedSize(size) || !allowedMoveDays(days) || name === ""
        || name.length > MaxNameLength || name.replace(Trim, "") !== name)
        return null;
    return { size: size, moveDays: days, name: name };
}

function tournamentMatchId(tournamentId, first, second) {
    return tournamentId + ":" + first + ":" + second;
}

// Identifiant d'une manche lié au poste qui la crée (cf. Apps::roundId)
function createdBy(round, author, ctx) {
    return round.length === 24 && author !== "" && round.slice(0, 8) + ctx.hash("p2pchat-go-round\u0000" + author
        + "\u0000" + round.slice(0, 8)).slice(0, 16) === round;
}

// ---- Parties (cf. gomatch.cpp : chaque règle y est expliquée)

function colorOf(match, player) {
    return !player ? Empty : player === match.black ? Black : player === match.white ? White : Empty;
}

function playerOfColor(match, color) {
    return color === Black ? match.black : color === White ? match.white : "";
}

function stonesOf(game, dead) { // les pierres mortes proposées sont-elles toutes des pierres ?
    for (const p of dead)
        if (p < 0 || p >= game.size * game.size || game.board[p] === Empty)
            return false;
    return true;
}

// La plus longue suite de coups légaux depuis previous (à égalité, le plus petit identifiant d'abord)
function longest(children, resumable, previous, game, number) {
    const chain = [];
    for (;;) {
        if (game.over() && resumable.has(previous))
            game.resume();
        const legal = [];
        for (const m of children.get(previous) || [])
            if (m.number === number && game.check(m.point) === "")
                legal.push(m);
        if (legal.length === 0)
            return chain;
        if (legal.length === 1) {
            game.play(legal[0].point);
            chain.push(legal[0]);
            previous = legal[0].record.id;
            ++number;
            continue;
        }
        let best = [];
        for (const m of legal) { // déjà triés par identifiant : à égalité, le premier reste
            const branch = game.copy();
            branch.play(m.point);
            const c = [m].concat(longest(children, resumable, m.record.id, branch, number + 1));
            if (c.length > best.length)
                best = c;
        }
        return chain.concat(best);
    }
}

// Les parties après les count premiers coups de chain, pour chaque count voulu : un seul rejeu
function positions(chain, size, wanted) {
    const out = new Map(), game = new Game(size);
    if (wanted.has(0))
        out.set(0, game.copy());
    for (let i = 0; i < chain.length && out.size < wanted.size; ++i) {
        if (game.over())
            game.resume();
        game.play(chain[i].point);
        if (wanted.has(i + 1))
            out.set(i + 1, game.copy());
    }
    return out;
}

function compareIds(a, b) {
    return a < b ? -1 : a > b ? 1 : 0;
}

function build(id, records, setup, ctx) {
    const match = { id: "", challengeId: "", tournamentId: "", created: 0, updated: 0, challenger: "", opponent: "",
                    black: "", white: "", authorOf: {}, moveDays: DefaultMoveDays, waitingSince: 0,
                    status: "proposed", game: new Game(DefaultSize), moveIds: [], moveTimes: [], proposals: [],
                    end: "none", endId: "", loser: Empty, dead: [], score: { black: 0, white: 0 },
                    acceptId: "", declineId: "", resumeIds: [] }; // ceux-là seulement sont annoncés
    let challenge = null, size = setup ? setup.size : DefaultSize, color = Black;
    let opp = setup ? setup.white : "", days = setup ? setup.moveDays : DefaultMoveDays;
    if (!setup)
        for (const r of records) {
            if (r.kind !== Kind.Challenge)
                continue;
            const c = decodeChallenge(r.payload);
            if (c && c.opponent !== r.player && createdBy(id, r.author, ctx) && (!challenge || r.id < challenge.id)) {
                challenge = r;
                size = c.size;
                color = c.color;
                opp = c.opponent;
                days = c.moveDays;
            }
        }
    if (!challenge && !setup)
        return match;
    match.id = id;
    match.challengeId = challenge ? challenge.id : "";
    match.tournamentId = setup ? setup.tournamentId : "";
    match.created = match.updated = challenge ? challenge.ts : setup.startedAt;
    match.challenger = challenge ? challenge.player : setup.black;
    match.opponent = opp;
    match.black = color === Black ? match.challenger : opp;
    match.white = color === Black ? opp : match.challenger;
    match.game = new Game(size);
    match.moveDays = days;
    const limit = days * DayMs;

    const authorTs = {};
    const retain = function (r) {
        match.updated = Math.max(match.updated, r.ts);
        if (!(r.player in authorTs) || r.ts >= authorTs[r.player]) {
            authorTs[r.player] = r.ts;
            match.authorOf[r.player] = r.author;
        }
    };
    if (challenge)
        retain(challenge);

    let accepted = !!setup, declined = false, acceptedAt = setup ? setup.startedAt : 0;
    if (!setup)
        for (const r of records) {
            if (r.kind === Kind.Accept && r.player === match.opponent) {
                acceptedAt = accepted ? Math.min(acceptedAt, r.ts) : r.ts;
                accepted = true;
                if (!match.acceptId || r.id < match.acceptId)
                    match.acceptId = r.id; // deux postes liés peuvent accepter : une seule annonce
                retain(r);
            } else if (r.kind === Kind.Decline && (r.player === match.opponent || r.player === match.challenger)) {
                declined = true;
                if (!match.declineId || r.id < match.declineId)
                    match.declineId = r.id;
                retain(r);
            }
        }
    match.status = accepted ? "playing" : declined ? "declined" : "proposed";
    if (!accepted)
        return match;

    // Coups : de la bonne couleur (Noir les impairs), rangés sous le coup qu'ils citent
    const children = new Map();
    for (const r of records) {
        if (r.kind !== Kind.Move)
            continue;
        const m = decodeMove(r.payload, size);
        if (!m || r.player !== (m.number % 2 === 1 ? match.black : match.white))
            continue;
        m.record = r;
        if (!children.has(m.previous))
            children.set(m.previous, []);
        children.get(m.previous).push(m);
    }
    for (const list of children.values())
        list.sort(function (a, b) { return compareIds(a.record.id, b.record.id); });

    // Décomptes proposés, et acceptés par l'adversaire (une passe acceptée ne se reprend plus)
    const proposals = new Map(), decoded = new Map();
    for (const r of records) {
        if (r.kind !== Kind.Dead || colorOf(match, r.player) === Empty)
            continue;
        const d = decodeDead(r.payload, size);
        if (d) {
            proposals.set(r.id, r);
            decoded.set(r.id, d);
        }
    }
    const agreements = [], agreedPasses = new Set();
    for (const r of records) {
        const p = proposals.get(r.payload);
        if (r.kind === Kind.Agree && p && colorOf(match, r.player) !== Empty && r.player !== p.player) {
            agreements.push([r, p]);
            agreedPasses.add(decoded.get(p.id).pass);
        }
    }
    const resumes = new Map();
    for (const r of records)
        if (r.kind === Kind.Resume && colorOf(match, r.player) !== Empty && !agreedPasses.has(r.payload)
            && (!resumes.has(r.payload) || r.id < resumes.get(r.payload).id))
            resumes.set(r.payload, r);
    const resumable = new Set(resumes.keys());
    for (const r of resumes.values())
        match.resumeIds.push(r.id);

    let chain = longest(children, resumable, "", new Game(size), 1);
    const position = new Map();
    for (let i = 0; i < chain.length; ++i)
        position.set(chain[i].record.id, i + 1);
    const at = function (id) {
        return position.has(id) ? position.get(id) : -1;
    };
    const replay = function (count) {
        const game = new Game(size);
        for (let i = 0; i < count; ++i) {
            if (game.over())
                game.resume();
            game.play(chain[i].point);
        }
        return game;
    };
    const waitingSince = function (count) {
        if (count === 0)
            return acceptedAt;
        const move = chain[count - 1].record, resume = resumes.get(move.id);
        return resume ? Math.max(move.ts, resume.ts) : move.ts;
    };

    // Positions citées par les accords et les réclamations au temps : rejouées une fois
    const wanted = new Set();
    for (const a of agreements)
        wanted.add(at(decoded.get(a[1].id).pass));
    for (const r of records) {
        if (r.kind !== Kind.Timeout || colorOf(match, r.player) === Empty)
            continue;
        if (proposals.has(r.payload))
            wanted.add(at(decoded.get(r.payload).pass));
        else
            wanted.add(r.payload === "" ? 0 : at(r.payload));
    }
    wanted.delete(-1);
    const games = positions(chain, size, wanted);
    const latestByPass = new Map(); // passe -> joueur -> heure de sa proposition la plus récente
    for (const [pid, p] of proposals) {
        const pass = decoded.get(pid).pass;
        if (!latestByPass.has(pass))
            latestByPass.set(pass, new Map());
        const latest = latestByPass.get(pass);
        if (!latest.has(p.player) || latest.get(p.player) < p.ts)
            latest.set(p.player, p.ts);
    }

    // Fin : la plus tôt dans la partie retenue (abandon, temps dépassé, ou décompte accepté)
    let ending = null, endAt = 0, end = "none", agreedProposal = null;
    const consider = function (r, atMove, kind, proposal) {
        if (!ending || atMove < endAt || (atMove === endAt && r.id < ending.id)) {
            ending = r;
            endAt = atMove;
            end = kind;
            agreedProposal = proposal;
        }
    };
    for (const r of records) {
        if (r.kind !== Kind.Resign || colorOf(match, r.player) === Empty)
            continue;
        if (r.payload !== "" && !position.has(r.payload))
            continue; // cite un coup écarté
        consider(r, r.payload === "" ? 0 : position.get(r.payload), "resign", null);
    }
    for (const a of agreements) {
        const d = decoded.get(a[1].id), atMove = at(d.pass);
        if (atMove < 0)
            continue;
        const game = games.get(atMove);
        if (game.over() && stonesOf(game, d.dead))
            consider(a[0], atMove, "count", a[1]);
    }
    for (const r of records) {
        const claimant = colorOf(match, r.player);
        if (r.kind !== Kind.Timeout || claimant === Empty)
            continue;
        const proposal = proposals.get(r.payload);
        if (proposal) {
            // Au décompte : notre proposition, sans réponse dans le délai
            const d = decoded.get(proposal.id), atMove = at(d.pass);
            if (proposal.player !== r.player || atMove < 0 || resumable.has(d.pass) || r.ts - proposal.ts <= limit)
                continue;
            let answered = false;
            for (const [player, ts] of latestByPass.get(d.pass) || new Map())
                answered = answered || (player !== r.player && ts > proposal.ts);
            const game = games.get(atMove);
            if (!answered && game.over() && stonesOf(game, d.dead))
                consider(r, atMove, "count", proposal);
            continue;
        }
        // En jeu : l'adversaire avait à jouer après le coup cité, et ne l'a pas fait dans le délai
        const atMove = r.payload === "" ? 0 : at(r.payload);
        if (atMove < 0)
            continue;
        const game = games.get(atMove);
        if ((game.over() && !resumable.has(r.payload)) || game.toPlay() === claimant)
            continue;
        const since = waitingSince(atMove);
        if (r.ts - since <= limit)
            continue;
        if (chain.length > atMove && (chain[atMove].record.ts - since <= limit || chain.length > atMove + 1))
            continue; // joué à temps, ou le réclamant a lui-même rejoué depuis
        consider(r, atMove, "timeout", null);
    }
    if (ending)
        chain = chain.slice(0, endAt);

    match.game = replay(chain.length);
    for (const m of chain) {
        match.moveIds.push(m.record.id);
        match.moveTimes.push(m.record.ts);
        retain(m.record);
        if (resumes.has(m.record.id))
            retain(resumes.get(m.record.id));
    }
    const lastMoveId = match.moveIds.length ? match.moveIds[match.moveIds.length - 1] : "";
    if (!ending && match.game.over() && resumable.has(lastMoveId))
        match.game.resume(); // reprise demandée, pas encore de coup après
    if (ending) {
        match.status = "finished";
        match.end = end;
        match.endId = ending.id;
        retain(ending);
        if (end === "resign") {
            match.loser = colorOf(match, ending.player);
        } else if (end === "timeout") {
            match.loser = opponent(colorOf(match, ending.player));
        } else {
            match.dead = Array.from(decoded.get(agreedProposal.id).dead).sort(function (a, b) { return a - b; });
            match.score = match.game.score(match.dead);
            retain(agreedProposal);
        }
    } else if (!match.game.over()) {
        match.waitingSince = waitingSince(chain.length);
    } else {
        match.status = "counting";
        for (const [pid, p] of proposals) {
            const d = decoded.get(pid);
            if (d.pass === lastMoveId && stonesOf(match.game, d.dead)) {
                match.proposals.push({ id: pid, player: p.player, ts: p.ts,
                                       dead: Array.from(d.dead).sort(function (a, b) { return a - b; }) });
                retain(p);
            }
        }
        match.proposals.sort(function (a, b) { return a.ts !== b.ts ? a.ts - b.ts : compareIds(a.id, b.id); });
    }
    return match;
}

function winnerOfMatch(m) {
    if (m.status !== "finished")
        return Empty;
    return m.end === "count" ? winnerOf(m.score) : m.end !== "none" ? opponent(m.loser) : Empty;
}

// ---- Tournois (cf. gotournament.cpp)

function before(a, b) {
    return a.ts !== b.ts ? a.ts < b.ts : a.id < b.id;
}

function parseTournaments(records, ctx) {
    const byRound = new Map();
    for (const r of records)
        if (r.round !== "" && r.player !== "" && r.round.indexOf(":") < 0) {
            if (!byRound.has(r.round))
                byRound.set(r.round, []);
            byRound.get(r.round).push(r);
        }
    const out = new Map();
    for (const round of Array.from(byRound.keys()).sort(compareIds)) {
        const list = byRound.get(round);
        const t = { id: "", organizer: "", name: "", size: DefaultSize, moveDays: DefaultMoveDays, created: 0,
                    started: 0, finished: 0, status: "open", entrants: [], players: [], matchIds: [],
                    standings: [], winners: [], authorOf: {}, createdId: "", startId: "", cancelId: "" };
        let created = null;
        for (const r of list) {
            if (r.kind !== Kind.Tournament || !createdBy(round, r.author, ctx))
                continue;
            const d = decodeTournament(r.payload);
            if (d && (!created || r.id < created.id)) {
                created = r;
                t.size = d.size;
                t.moveDays = d.moveDays;
                t.name = d.name;
            }
        }
        if (!created)
            continue;
        t.id = round;
        t.createdId = created.id;
        t.organizer = created.player;
        t.created = created.ts;
        const author = function (r) {
            t.authorOf[r.player] = r.author;
        };
        author(created);

        const joinedOnce = new Set([t.organizer]);
        for (const r of list)
            if (r.kind === Kind.Join)
                joinedOnce.add(r.player);
        let start = null, players = [], cancelled = false;
        for (const r of list) {
            if (r.player !== t.organizer)
                continue;
            if (r.kind === Kind.Cancel) {
                cancelled = true;
                if (!t.cancelId || r.id < t.cancelId)
                    t.cancelId = r.id; // le seul annoncé
            }
            if (r.kind !== Kind.Start || (start && r.id > start.id))
                continue;
            const names = r.payload.split(","), unique = new Set(names);
            let joined = true;
            for (const n of unique)
                joined = joined && joinedOnce.has(n);
            if (names.length < MinPlayers || names.length > MaxPlayers || unique.size !== names.length || !joined)
                continue;
            start = r;
            players = names;
        }

        const latest = new Map();
        for (const r of list)
            if ((r.kind === Kind.Join || r.kind === Kind.Leave)
                && (!latest.has(r.player) || before(latest.get(r.player), r))) {
                latest.set(r.player, r);
                author(r);
            }
        const joined = [];
        for (const r of latest.values())
            if (r.kind === Kind.Join && r.player !== t.organizer)
                joined.push(r);
        joined.sort(function (a, b) { return before(a, b) ? -1 : before(b, a) ? 1 : 0; });
        t.entrants = [t.organizer].concat(joined.map(function (r) { return r.player; }));

        if (start) { // l'emporte sur une annulation croisée
            t.status = "running";
            t.started = start.ts;
            t.startId = start.id;
            t.players = players;
            for (let i = 0; i < players.length; ++i)
                for (let j = i + 1; j < players.length; ++j)
                    t.matchIds.push(tournamentMatchId(t.id, i, j));
        } else if (cancelled) {
            t.status = "cancelled";
        }
        out.set(t.id, t);
    }
    return out;
}

function tournamentSetups(parsed) {
    const out = new Map();
    for (const t of parsed.values())
        for (let i = 0; i < t.players.length; ++i)
            for (let j = i + 1; j < t.players.length; ++j) {
                const firstIsBlack = (i + j) % 2 === 0;
                out.set(tournamentMatchId(t.id, i, j), {
                    black: firstIsBlack ? t.players[i] : t.players[j],
                    white: firstIsBlack ? t.players[j] : t.players[i],
                    size: t.size, moveDays: t.moveDays, startedAt: t.started, tournamentId: t.id });
            }
    return out;
}

function matchesOf(records, setups, ctx) {
    const byRound = new Map();
    for (const r of records)
        if (r.round !== "" && r.player !== "") {
            if (!byRound.has(r.round))
                byRound.set(r.round, []);
            byRound.get(r.round).push(r);
        }
    for (const id of setups.keys())
        if (!byRound.has(id))
            byRound.set(id, []); // pas encore d'enregistrement : la partie existe quand même
    const out = [];
    for (const round of Array.from(byRound.keys()).sort(compareIds)) {
        const setup = setups.get(round);
        if (!setup && round.indexOf(":") >= 0)
            continue; // forme d'une partie de tournoi, sans tournoi lancé : ignorée
        const m = build(round, byRound.get(round), setup || null, ctx);
        if (m.id !== "")
            out.push(m);
    }
    // Tri stable : les plus récemment actives d'abord
    return out.map(function (m, i) { return [m, i]; })
        .sort(function (a, b) { return b[0].updated - a[0].updated || a[1] - b[1]; })
        .map(function (x) { return x[0]; });
}

function tournamentsOf(parsed, matches) {
    const byId = new Map();
    for (const m of matches)
        byId.set(m.id, m);
    const out = [];
    for (const t of parsed.values()) {
        if (t.status === "running") {
            const standings = new Map();
            for (const p of t.players)
                standings.set(p, { player: p, points: 0, played: 0, losses: 0 });
            let done = true;
            for (const id of t.matchIds) {
                const m = byId.get(id);
                if (!m || m.status !== "finished") {
                    done = false;
                    continue;
                }
                t.finished = Math.max(t.finished, m.updated);
                for (const player in m.authorOf)
                    t.authorOf[player] = m.authorOf[player];
                const winner = playerOfColor(m, winnerOfMatch(m)), loser = playerOfColor(m, opponent(winnerOfMatch(m)));
                if (!winner || !loser)
                    continue;
                for (const p of [winner, loser])
                    if (!standings.has(p))
                        standings.set(p, { player: p, points: 0, played: 0, losses: 0 });
                ++standings.get(winner).points;
                ++standings.get(winner).played;
                ++standings.get(loser).played;
                ++standings.get(loser).losses;
            }
            t.standings = Array.from(standings.values()).sort(function (a, b) {
                if (a.points !== b.points)
                    return b.points - a.points;
                if (a.losses !== b.losses)
                    return a.losses - b.losses;
                return compareIds(a.player, b.player);
            });
            if (done) {
                t.status = "finished";
                for (const s of t.standings)
                    if (s.points === t.standings[0].points)
                        t.winners.push(s.player);
            } else {
                t.finished = 0;
            }
        }
        out.push(t);
    }
    return out.map(function (t, i) { return [t, i]; })
        .sort(function (a, b) { return b[0].created - a[0].created || a[1] - b[1]; })
        .map(function (x) { return x[0]; });
}

// Une partie telle qu'on la donne à l'application (la partie elle-même : plateau, coups, prisonniers…)
function matchOut(m) {
    const g = m.game;
    const out = Object.assign({}, m);
    out.game = { size: g.size, board: g.board, moves: g.moves, toPlay: g.toPlay(), over: g.over(),
                 prisoners: { black: g.capturedByBlack, white: g.capturedByWhite } };
    out.winner = winnerOfMatch(m);
    out.toMove = m.status === "playing" ? playerOfColor(m, g.toPlay()) : "";
    return out;
}

// ---- Ce que l'application demande : une action à publier, une annonce à afficher

// Une partie reconstituée (cf. matchOut) : sa partie, rejouée (vérifier un coup, compter les pierres)
function gameOf(m) {
    const g = new Game(m.game.size);
    for (const p of m.game.moves) {
        if (g.over())
            g.resume();
        g.play(p);
    }
    if (g.over() && !m.game.over)
        g.resume();
    return g;
}

function lastMoveIdOf(m) {
    return m.moveIds.length ? m.moveIds[m.moveIds.length - 1] : "";
}

function latestProposal(m, player) {
    for (let i = m.proposals.length - 1; i >= 0; --i)
        if (m.proposals[i].player === player)
            return m.proposals[i];
    return null;
}

// Ce que player peut citer pour réclamer au temps à now (cf. Go::Match::timeoutClaim) ; null s'il ne le peut pas
function timeoutClaim(m, player, now) {
    const color = colorOf(m, player), limit = m.moveDays * DayMs;
    if (color === Empty)
        return null;
    if (m.status === "playing") {
        if (m.game.toPlay === color || now - m.waitingSince <= limit)
            return null;
        return lastMoveIdOf(m);
    }
    if (m.status === "counting") {
        const ours = latestProposal(m, player), theirs = latestProposal(m, playerOfColor(m, opponent(color)));
        if (!ours || (theirs && theirs.ts > ours.ts) || now - ours.ts <= limit)
            return null;
        return ours.id;
    }
    return null;
}

function find(list, id) {
    for (const x of list)
        if (x.id === id)
            return x;
    return null;
}

// Une demande de l'application : l'enregistrement à publier {round, kind, payload}, ou null si elle n'est pas
// permise. ctx.me : notre joueur ; ctx.now : l'heure (réclamation au temps) ; round : tiré par l'application
// (lié à ce poste) pour ce qui se crée (défi, tournoi).
function action(state, request, ctx) {
    const me = ctx.me, q = request, out = function (round, kind, payload) {
        return { round: round, kind: kind, payload: payload || "" };
    };
    const m = q.id ? find(state.matches, q.id) : null, t = q.id ? find(state.tournaments, q.id) : null;
    const member = m && colorOf(m, me) !== Empty;
    switch (q.type) {
    case "challenge":
        if (!q.round || !q.opponent || q.opponent === me || !allowedSize(q.size) || !allowedMoveDays(q.moveDays))
            return null;
        return out(q.round, Kind.Challenge, encodeChallenge(q.size, q.color === "white" ? White : Black, q.opponent,
                                                            q.moveDays));
    case "answer":
        if (!m || m.status !== "proposed" || (q.accept && m.opponent !== me) || (m.opponent !== me && m.challenger !== me))
            return null;
        return out(m.id, q.accept ? Kind.Accept : Kind.Decline);
    case "play": {
        if (!m || m.toMove !== me || gameOf(m).check(q.point) !== "")
            return null;
        return out(m.id, Kind.Move, encodeMove(m.moveIds.length + 1, lastMoveIdOf(m), m.game.size, q.point));
    }
    case "resign":
        if (!m || (m.status !== "playing" && m.status !== "counting") || !member)
            return null;
        return out(m.id, Kind.Resign, lastMoveIdOf(m));
    case "propose": {
        if (!m || m.status !== "counting" || !member)
            return null;
        const g = gameOf(m);
        for (const p of q.dead || [])
            if (typeof p !== "number" || p < 0 || p >= g.size * g.size || g.board[p] === Empty)
                return null;
        return out(m.id, Kind.Dead, encodeDead(lastMoveIdOf(m), g.size, q.dead || []));
    }
    case "agree": {
        const p = m ? find(m.proposals, q.proposal) : null;
        if (!m || m.status !== "counting" || !member || !p || p.player === me)
            return null;
        return out(m.id, Kind.Agree, p.id);
    }
    case "resume":
        if (!m || m.status !== "counting" || !member)
            return null;
        return out(m.id, Kind.Resume, lastMoveIdOf(m));
    case "timeout": {
        const cite = m ? timeoutClaim(m, me, ctx.now) : null;
        return cite === null ? null : out(m.id, Kind.Timeout, cite);
    }
    case "tournament": {
        const name = String(q.name || "").replace(Trim, "");
        if (!q.round || name === "" || name.length > MaxNameLength || !allowedSize(q.size) || !allowedMoveDays(q.moveDays))
            return null;
        return out(q.round, Kind.Tournament, q.size + ";" + q.moveDays + ";" + name);
    }
    case "join":
        if (!t || t.status !== "open" || t.organizer === me || (t.entrants.indexOf(me) >= 0) === !!q.join)
            return null;
        return out(t.id, q.join ? Kind.Join : Kind.Leave);
    case "start":
        if (!t || t.status !== "open" || t.organizer !== me || t.entrants.length < MinPlayers)
            return null;
        return out(t.id, Kind.Start, t.entrants.slice(0, MaxPlayers).join(","));
    case "cancel":
        if (!t || t.status !== "open" || t.organizer !== me)
            return null;
        return out(t.id, Kind.Cancel);
    }
    return null;
}

const Messages = {
    fr: {
        challengeMine: "⚫ Vous défiez %1 au go (%2).",
        challengeMe: "⚫ %1 vous défie au go (%2).",
        challenge: "⚫ %1 défie %2 au go (%3).",
        begins: "⚫ La partie de go commence : %1 avec les noirs, %2 avec les blancs.",
        withdrawMine: "⚫ Vous retirez votre défi de go.",
        withdraw: "⚫ %1 retire son défi de go.",
        declineMine: "⚫ Vous déclinez le défi de go de %1.",
        declineMe: "⚫ %1 décline votre défi de go.",
        decline: "⚫ %1 décline le défi de go de %2.",
        resignMine: "⚫ Vous abandonnez la partie de go : %1 gagne.",
        resignMe: "⚫ %1 abandonne la partie de go : vous gagnez.",
        resign: "⚫ %1 abandonne la partie de go : %2 gagne.",
        timeoutMine: "⚫ Délai dépassé : vous perdez la partie de go contre %1.",
        timeoutMe: "⚫ Délai dépassé : %1 n'a pas joué à temps, vous gagnez la partie de go.",
        timeout: "⚫ Délai dépassé : %1 n'a pas joué à temps, %2 gagne la partie de go.",
        score: "⚫ %1, ⚪ %2",
        countMine: "⚫ Partie de go finie : vous gagnez de %1 points (%2).",
        countPlayer: "⚫ Partie de go finie : %1 gagne de %2 points (%3).",
        count: "⚫ Partie de go finie : %1 gagne contre %2 de %3 points (%4).",
        resumeMine: "⚫ Vous reprenez la partie de go : pas d'accord sur le décompte.",
        resume: "⚫ %1 reprend la partie de go : pas d'accord sur le décompte.",
        passes: "⚫ Partie de go entre %1 et %2 : deux passes de suite, place au décompte.",
        organizeMine: "⚫ Vous organisez le tournoi de go « %1 » (%2) : les membres peuvent s'inscrire depuis 🧩.",
        organize: "⚫ %1 organise le tournoi de go « %2 » (%3) : inscrivez-vous depuis 🧩.",
        start: "⚫ Le tournoi de go « %1 » commence : %2 joueurs, %3 parties, toutes en même temps.",
        cancel: "⚫ Le tournoi de go « %1 » est annulé.",
        wonMine: ["⚫ Tournoi de go « %1 » fini : vous le gagnez, avec %n victoire(s) !"],
        won: ["⚫ Tournoi de go « %1 » fini : %2 le gagne, avec %n victoire(s)."],
        tie: ["⚫ Tournoi de go « %1 » fini : ex æquo entre %2, avec %n victoire(s)."],
        decimal: ",",
    },
    en: {
        challengeMine: "⚫ You challenge %1 to a game of go (%2).",
        challengeMe: "⚫ %1 challenges you to a game of go (%2).",
        challenge: "⚫ %1 challenges %2 to a game of go (%3).",
        begins: "⚫ The go game begins: %1 (black) against %2 (white).",
        withdrawMine: "⚫ You withdraw your go challenge.",
        withdraw: "⚫ %1 withdraws their go challenge.",
        declineMine: "⚫ You decline %1's go challenge.",
        declineMe: "⚫ %1 declines your go challenge.",
        decline: "⚫ %1 declines %2's go challenge.",
        resignMine: "⚫ You resign the go game: %1 wins.",
        resignMe: "⚫ %1 resigns the go game: you win.",
        resign: "⚫ %1 resigns the go game: %2 wins.",
        timeoutMine: "⚫ Time limit exceeded: you lose the go game against %1.",
        timeoutMe: "⚫ Time limit exceeded: %1 did not play in time, you win the go game.",
        timeout: "⚫ Time limit exceeded: %1 did not play in time, %2 wins the go game.",
        score: "⚫ %1, ⚪ %2",
        countMine: "⚫ Go game over: you win by %1 points (%2).",
        countPlayer: "⚫ Go game over: %1 wins by %2 points (%3).",
        count: "⚫ Go game over: %1 beats %2 by %3 points (%4).",
        resumeMine: "⚫ You resume the go game: no agreement on the count.",
        resume: "⚫ %1 resumes the go game: no agreement on the count.",
        passes: "⚫ Go game between %1 and %2: two passes in a row, time to count.",
        organizeMine: "⚫ You are organizing the go tournament “%1” (%2): members can sign up from 🧩.",
        organize: "⚫ %1 is organizing the go tournament “%2” (%3): sign up from 🧩.",
        start: "⚫ The go tournament “%1” begins: %2 players, %3 games, all at the same time.",
        cancel: "⚫ The go tournament “%1” is cancelled.",
        wonMine: ["⚫ Go tournament “%1” is over: you win it, with %n win!",
                  "⚫ Go tournament “%1” is over: you win it, with %n wins!"],
        won: ["⚫ Go tournament “%1” is over: %2 wins it, with %n win.",
              "⚫ Go tournament “%1” is over: %2 wins it, with %n wins."],
        tie: ["⚫ Go tournament “%1” is over: a tie between %2, with %n win each.",
              "⚫ Go tournament “%1” is over: a tie between %2, with %n wins each."],
        decimal: ".",
    },
};

// Un message, ses %1, %2… remplacés en une fois (un nom qui contient « %2 » reste tel quel), %n par n
function say(ctx, key, args, n) {
    const m = Messages[ctx.lang] || Messages.fr;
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

function points(ctx, halves) { // « 3,5 », « 12 »
    const m = Messages[ctx.lang] || Messages.fr;
    return halves % 2 === 0 ? String(halves / 2) : Math.floor(halves / 2) + m.decimal + "5";
}

function nameOf(ctx, player) {
    return (ctx.names && ctx.names[player]) || player;
}

function matchAnnouncement(m, r, ctx) {
    const me = ctx.me, name = function (p) { return nameOf(ctx, p); };
    const size = m.game.size + "×" + m.game.size;
    if (r.kind === Kind.Challenge && r.id === m.challengeId) {
        if (m.challenger === me)
            return say(ctx, "challengeMine", [name(m.opponent), size]);
        if (m.opponent === me)
            return say(ctx, "challengeMe", [name(m.challenger), size]);
        return say(ctx, "challenge", [name(m.challenger), name(m.opponent), size]);
    }
    if (r.kind === Kind.Accept && m.status !== "proposed" && m.status !== "declined" && r.id === m.acceptId)
        return say(ctx, "begins", [name(m.black), name(m.white)]);
    if (r.kind === Kind.Decline && m.status === "declined" && r.id === m.declineId) {
        if (r.player === m.challenger)
            return m.challenger === me ? say(ctx, "withdrawMine") : say(ctx, "withdraw", [name(m.challenger)]);
        if (r.player === m.opponent)
            return m.opponent === me ? say(ctx, "declineMine", [name(m.challenger)])
                 : m.challenger === me ? say(ctx, "declineMe", [name(m.opponent)])
                 : say(ctx, "decline", [name(m.opponent), name(m.challenger)]);
    }
    const winner = playerOfColor(m, m.winner), loser = playerOfColor(m, m.loser);
    if (r.kind === Kind.Resign && r.id === m.endId) {
        if (loser === me)
            return say(ctx, "resignMine", [name(winner)]);
        if (winner === me)
            return say(ctx, "resignMe", [name(loser)]);
        return say(ctx, "resign", [name(loser), name(winner)]);
    }
    if (r.kind === Kind.Timeout && r.id === m.endId && m.end === "timeout") {
        if (loser === me)
            return say(ctx, "timeoutMine", [name(winner)]);
        if (winner === me)
            return say(ctx, "timeoutMe", [name(loser)]);
        return say(ctx, "timeout", [name(loser), name(winner)]);
    }
    if ((r.kind === Kind.Agree || r.kind === Kind.Timeout) && r.id === m.endId && m.end === "count") {
        const score = say(ctx, "score", [points(ctx, m.score.black), points(ctx, m.score.white)]);
        const margin = points(ctx, Math.abs(m.score.black - m.score.white));
        if (winner === me)
            return say(ctx, "countMine", [margin, score]);
        if (colorOf(m, me) !== Empty)
            return say(ctx, "countPlayer", [name(winner), margin, score]);
        return say(ctx, "count", [name(winner), name(playerOfColor(m, opponent(m.winner))), margin, score]);
    }
    if (r.kind === Kind.Resume && m.resumeIds.indexOf(r.id) >= 0 && m.moveIds.indexOf(r.payload) >= 0
        && !(m.end === "count" && lastMoveIdOf(m) === r.payload))
        return r.player === me ? say(ctx, "resumeMine") : say(ctx, "resume", [name(r.player)]);
    // Seconde passe de suite (même si la partie a repris depuis) : une reprise remet les passes à zéro, d'où une suite
    // de passes de longueur paire
    let passes = 0;
    for (let i = m.moveIds.indexOf(r.id); i >= 0 && m.game.moves[i] === Pass; --i)
        ++passes;
    if (r.kind === Kind.Move && passes >= 2 && passes % 2 === 0)
        return say(ctx, "passes", [name(m.black), name(m.white)]);
    return "";
}

function tournamentAnnouncement(t, r, ctx) {
    if (!t || (r.id !== t.createdId && r.id !== t.startId && r.id !== t.cancelId))
        return ""; // un enregistrement en double (deux postes de l'organisateur) : annoncé une fois
    const size = t.size + "×" + t.size;
    if (r.kind === Kind.Tournament)
        return t.organizer === ctx.me ? say(ctx, "organizeMine", [t.name, size])
                                      : say(ctx, "organize", [nameOf(ctx, t.organizer), t.name, size]);
    if (r.kind === Kind.Start && t.players.length > 0)
        return say(ctx, "start", [t.name, t.players.length, t.matchIds.length]);
    if (r.kind === Kind.Cancel && t.status === "cancelled")
        return say(ctx, "cancel", [t.name]);
    return "";
}

function tournamentEnd(t, ctx) {
    if (t.winners.length === 0 || t.standings.length === 0)
        return "";
    const wins = t.standings[0].points;
    if (t.winners.length === 1)
        return t.winners[0] === ctx.me ? say(ctx, "wonMine", [t.name], wins)
                                       : say(ctx, "won", [t.name, nameOf(ctx, t.winners[0])], wins);
    return say(ctx, "tie", [t.name, t.winners.map(function (w) { return nameOf(ctx, w); }).join(", ")], wins);
}

// Les lignes à afficher pour un événement arrivé : [{key, text, ts}] (l'application n'affiche chaque clé qu'une fois)
function announce(state, event, ctx) {
    const r = event, out = [];
    if (r.kind === Kind.Tournament || r.kind === Kind.Start || r.kind === Kind.Cancel) {
        const text = tournamentAnnouncement(find(state.tournaments, r.round), r, ctx);
        if (text)
            out.push({ key: r.id, text: text, ts: r.ts });
        return out;
    }
    const m = find(state.matches, r.round);
    if (!m)
        return out;
    const text = matchAnnouncement(m, r, ctx);
    if (text)
        out.push({ key: r.id, text: text, ts: r.ts });
    if (m.tournamentId && m.status === "finished") { // dernière partie d'un tournoi finie : son vainqueur
        const t = find(state.tournaments, m.tournamentId);
        if (t && t.status === "finished") {
            const end = tournamentEnd(t, ctx);
            if (end)
                out.push({ key: "end:" + t.id, text: end, ts: t.finished });
        }
    }
    return out;
}

// ---- Interface (cf. APP_GUIDE.md, « free and match apps ») : à gauche les tournois et les parties, à droite celle qu'on
// regarde (goban, état, boutons) ou le tournoi (classement, parties, inscriptions). Vue (locale à la fenêtre) :
// {current: "m:<partie>" | "t:<tournoi>", marked: {signature, dead}, cursor, cursorShown}

const Ui = {
    fr: {
        menuWaiting: ["Go : %n partie vous attend", "Go : %n parties vous attendent"],
        tournaments: "Tournois", matches: "Parties", newChallenge: "Nouveau défi…", newTournament: "Nouveau tournoi…",
        empty: "Aucune partie pour l'instant. Défiez un membre de la conversation, ou organisez un tournoi : chacun joue quand il veut, coup par coup, et les autres membres peuvent suivre les parties.",
        nobody: "Personne d'autre dans cette conversation à défier.",
        failed: "Impossible pour l'instant : réseau pas prêt, ou coup plus permis.",
        received: "défi reçu", waiting: "en attente de réponse", declined: "décliné", yourMove: "à vous de jouer",
        moveN: "coup %1", counting: "décompte", won: "gagnée", lost: "perdue", over: "finie",
        open: ["inscriptions ouvertes (%n inscrit(s))"], cancelled: "annulé", running: "en cours", finished: "fini",
        against: "⚫ %1 contre ⚪ %2 · %3×%3",
        challenges: "%1 vous défie : vous auriez les %2.", blackStart: "noirs (vous commencez)", white: "blancs",
        waitingFor: "En attente de la réponse de %1.", declinedText: "Défi décliné ou retiré.",
        yourTurn: "À vous de jouer.", turnOf: "Au tour de %1.",
        late: "Délai dépassé : %1 peut réclamer la victoire.", before: "À jouer avant le %1.",
        playing: "%1 %2 Coup %3 · prisonniers : ⚫ %4, ⚪ %5",
        scoreKomi: "⚫ %1, ⚪ %2 (komi compris)", score: "⚫ %1, ⚪ %2",
        countWatch: "Décompte en cours. Dernière proposition : %1.",
        countTheirs: "%1 propose ce décompte : acceptez-le, ou marquez autrement les groupes morts et proposez le vôtre. %2.",
        countMine: "Décompte : cliquez sur les groupes morts pour les marquer, puis proposez ce décompte à votre adversaire. %1.",
        timeoutLost: "Délai dépassé : vous perdez.", timeoutWon: "Délai dépassé : %1 n'a pas joué à temps, vous gagnez.",
        timeout: "Délai dépassé : %1 n'a pas joué à temps, %2 gagne.",
        countWon: "Vous gagnez de %1 points (%2).", countOther: "%1 gagne de %2 points (%3).",
        resignLost: "Vous abandonnez : %1 gagne.", resignWon: "%1 abandonne : vous gagnez.", resign: "%1 abandonne : %2 gagne.",
        accept: "Accepter", withdraw: "Retirer le défi", decline: "Décliner", pass: "Passer", resignButton: "Abandonner",
        resignConfirm: "Abandonner cette partie ? Votre adversaire gagne.",
        propose: "Proposer ce décompte", proposed: "Proposé : en attente de %1", agree: "Accepter ce décompte",
        resume: "Reprendre la partie",
        resumeConfirm: "Reprendre la partie plutôt que de s'accorder sur le décompte ? Le joueur qui n'a pas passé en dernier rejoue.",
        closeCount: "Clore avec mon décompte", claim: "Réclamer la victoire",
        tournamentTitle: ["🏆 %1 · %2×%2 · %n jour(s) par coup"],
        organizing: "Vous organisez ce tournoi. Lancez-le quand au moins %1 joueurs sont inscrits (%2 au plus) : chacun rencontre tous les autres.",
        organizedBy: "Organisé par %1. Inscrivez-vous : chaque joueur rencontre tous les autres, une victoire vaut un point.",
        tournamentCancelled: "Tournoi annulé.", tournamentRunning: "En cours : %1 parties, toutes en même temps.",
        tournamentOver: "Tournoi fini. Vainqueur : %1.",
        rank: "Rang", player: "Joueur", wins: "Victoires", played: "Parties jouées",
        tournamentMatches: "Parties du tournoi (un clic pour l'ouvrir) :",
        join: "S'inscrire", leave: "Se désinscrire", start: "Lancer le tournoi", cancel: "Annuler le tournoi",
        startConfirm: "Lancer le tournoi avec les inscrits ? Toutes les parties commencent, plus personne ne peut s'inscrire.",
        cancelConfirm: "Annuler ce tournoi ?",
        challengeTitle: "Nouveau défi", challengeSubmit: "Défier", opponent: "Adversaire", board: "Goban",
        size9: "9×9 (une partie courte)", size13: "13×13", size19: "19×19 (une longue partie)", stones: "Vos pierres",
        random: "Au hasard", blackStones: "Noirs (vous commencez)", whiteStones: "Blancs (avec 7,5 points de komi)",
        moveDays: "Délai par coup", days: ["%n jour(s)"],
        tournamentForm: "Nouveau tournoi", organize: "Organiser", name: "Nom", tournamentOf: "Tournoi de %1",
    },
    en: {
        menuWaiting: ["Go: %n game is waiting for you", "Go: %n games are waiting for you"],
        tournaments: "Tournaments", matches: "Games", newChallenge: "New challenge…", newTournament: "New tournament…",
        empty: "No game yet. Challenge a member of the conversation, or organize a tournament: each of you plays whenever you like, move by move, and the other members can follow the games.",
        nobody: "Nobody else in this conversation to challenge.",
        failed: "Not possible right now: network not ready, or the move is no longer allowed.",
        received: "challenge received", waiting: "waiting for an answer", declined: "declined", yourMove: "your move",
        moveN: "move %1", counting: "counting", won: "won", lost: "lost", over: "over",
        open: ["sign-ups open (%n player)", "sign-ups open (%n players)"], cancelled: "cancelled",
        running: "in progress", finished: "over",
        against: "⚫ %1 against ⚪ %2 · %3×%3",
        challenges: "%1 challenges you: you would play %2.", blackStart: "black (you start)", white: "white",
        waitingFor: "Waiting for %1's answer.", declinedText: "Challenge declined or withdrawn.",
        yourTurn: "Your move.", turnOf: "%1's move.",
        late: "Time limit exceeded: %1 can claim the win.", before: "To play before %1.",
        playing: "%1 %2 Move %3 · prisoners: ⚫ %4, ⚪ %5",
        scoreKomi: "⚫ %1, ⚪ %2 (komi included)", score: "⚫ %1, ⚪ %2",
        countWatch: "Counting in progress. Latest proposal: %1.",
        countTheirs: "%1 proposes this count: accept it, or mark the dead groups differently and propose yours. %2.",
        countMine: "Counting: click the dead groups to mark them, then propose this count to your opponent. %1.",
        timeoutLost: "Time limit exceeded: you lose.", timeoutWon: "Time limit exceeded: %1 did not play in time, you win.",
        timeout: "Time limit exceeded: %1 did not play in time, %2 wins.",
        countWon: "You win by %1 points (%2).", countOther: "%1 wins by %2 points (%3).",
        resignLost: "You resign: %1 wins.", resignWon: "%1 resigns: you win.", resign: "%1 resigns: %2 wins.",
        accept: "Accept", withdraw: "Withdraw the challenge", decline: "Decline", pass: "Pass", resignButton: "Resign",
        resignConfirm: "Resign this game? Your opponent wins.",
        propose: "Propose this count", proposed: "Proposed: waiting for %1", agree: "Accept this count",
        resume: "Resume the game",
        resumeConfirm: "Resume the game instead of agreeing on the count? The player who did not pass last plays next.",
        closeCount: "Close with my count", claim: "Claim the win",
        tournamentTitle: ["🏆 %1 · %2×%2 · %n day per move", "🏆 %1 · %2×%2 · %n days per move"],
        organizing: "You are organizing this tournament. Start it once at least %1 players have signed up (%2 at most): everyone plays everyone.",
        organizedBy: "Organized by %1. Sign up: every player plays all the others, a win is worth one point.",
        tournamentCancelled: "Tournament cancelled.", tournamentRunning: "In progress: %1 games, all at the same time.",
        tournamentOver: "Tournament over. Winner: %1.",
        rank: "Rank", player: "Player", wins: "Wins", played: "Games played",
        tournamentMatches: "Tournament games (click one to open it):",
        join: "Sign up", leave: "Withdraw", start: "Start the tournament", cancel: "Cancel the tournament",
        startConfirm: "Start the tournament with the players signed up? All games begin, nobody can sign up anymore.",
        cancelConfirm: "Cancel this tournament?",
        challengeTitle: "New challenge", challengeSubmit: "Challenge", opponent: "Opponent", board: "Board",
        size9: "9×9 (a short game)", size13: "13×13", size19: "19×19 (a long game)", stones: "Your stones",
        random: "Random", blackStones: "Black (you start)", whiteStones: "White (with 7.5 points of komi)",
        moveDays: "Time per move", days: ["%n day", "%n days"],
        tournamentForm: "New tournament", organize: "Organize", name: "Name", tournamentOf: "%1 tournament",
    },
};

function ui(ctx, key, args, n) { // comme say, sur les textes de l'interface
    const m = Ui[ctx.lang] || Ui.fr;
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

// Un nom affiché : « Vous » en début de phrase pour nous
function display(ctx, player) {
    const n = nameOf(ctx, player);
    return player === ctx.me && n ? n[0].toUpperCase() + n.slice(1) : n;
}

function matchSummary(m, ctx) { // [titre, sous-titre]
    const me = ctx.me;
    let state = "";
    if (m.status === "proposed")
        state = m.opponent === me ? ui(ctx, "received") : ui(ctx, "waiting");
    else if (m.status === "declined")
        state = ui(ctx, "declined");
    else if (m.status === "playing")
        state = m.toMove === me ? ui(ctx, "yourMove") : ui(ctx, "moveN", [m.moveIds.length + 1]);
    else if (m.status === "counting")
        state = ui(ctx, "counting");
    else
        state = playerOfColor(m, m.winner) === me ? ui(ctx, "won") : colorOf(m, me) !== Empty ? ui(ctx, "lost")
                                                                                                : ui(ctx, "over");
    return [(m.tournamentId ? "🏆 " : "") + "⚫ " + display(ctx, m.black) + "  ⚪ " + display(ctx, m.white),
            m.game.size + "×" + m.game.size + " · " + state];
}

function tournamentSummary(t, ctx) {
    const state = t.status === "open" ? ui(ctx, "open", [], t.entrants.length) : ui(ctx, t.status);
    return ["🏆 " + t.name, t.size + "×" + t.size + " · " + state];
}

// Le marquage proposé d'office au décompte : la dernière proposition de l'adversaire, sinon la nôtre (refait à
// chaque nouvelle proposition, pas à chaque page : le marquage en cours n'est pas perdu)
function marking(m, view, ctx) {
    let signature = m.id + "|" + lastMoveIdOf(m);
    for (const p of m.proposals)
        signature += "|" + p.id;
    if (view.marked && view.marked.signature === signature)
        return view.marked;
    const me = ctx.me, player = colorOf(m, me) !== Empty;
    let p = player ? latestProposal(m, playerOfColor(m, opponent(colorOf(m, me)))) : null;
    if (!p)
        p = player ? latestProposal(m, me) : m.proposals.length ? m.proposals[m.proposals.length - 1] : null;
    return { signature: signature, dead: p ? p.dead.slice() : [] };
}

function sameSet(a, b) {
    if (a.length !== b.length)
        return false;
    const s = new Set(a);
    for (const x of b)
        if (!s.has(x))
            return false;
    return true;
}

// Ce que le joueur peut faire sur cette partie, et le marquage du décompte
function matchState(m, view, ctx) {
    const me = ctx.me, player = colorOf(m, me) !== Empty, counting = m.status === "counting";
    const dead = counting ? marking(m, view, ctx).dead : m.status === "finished" && m.end === "count" ? m.dead : [];
    const theirs = counting && player ? latestProposal(m, playerOfColor(m, opponent(colorOf(m, me)))) : null;
    const ours = counting && player ? latestProposal(m, me) : null;
    return { me: me, player: player, counting: counting && player, dead: dead, theirs: theirs, ours: ours,
             agreeable: !!theirs && sameSet(theirs.dead, dead), proposed: !!ours && sameSet(ours.dead, dead),
             claimable: timeoutClaim(m, me, ctx.now) !== null };
}

function matchStatus(m, st, ctx) {
    const me = ctx.me, name = function (p) { return display(ctx, p); };
    const winner = playerOfColor(m, m.winner), loser = playerOfColor(m, m.loser);
    switch (m.status) {
    case "proposed":
        return m.opponent === me ? ui(ctx, "challenges", [name(m.challenger), colorOf(m, me) === Black
                                                              ? ui(ctx, "blackStart") : ui(ctx, "white")])
                                 : ui(ctx, "waitingFor", [name(m.opponent)]);
    case "declined":
        return ui(ctx, "declinedText");
    case "playing": {
        const turn = m.toMove === me ? ui(ctx, "yourTurn") : ui(ctx, "turnOf", [name(m.toMove)]);
        const deadline = m.waitingSince + m.moveDays * DayMs;
        const due = ctx.now > deadline ? ui(ctx, "late", [name(playerOfColor(m, opponent(m.game.toPlay)))])
                                       : ui(ctx, "before", [ctx.date(deadline)]);
        return ui(ctx, "playing", [turn, due, m.moveIds.length + 1, m.game.prisoners.black, m.game.prisoners.white]);
    }
    case "counting": {
        const s = gameOf(m).score(st.dead);
        const score = ui(ctx, "scoreKomi", [points(ctx, s.black), points(ctx, s.white)]);
        if (!st.player)
            return ui(ctx, "countWatch", [score]);
        if (st.agreeable)
            return ui(ctx, "countTheirs", [name(st.theirs.player), score]);
        return ui(ctx, "countMine", [score]);
    }
    }
    if (m.end === "timeout")
        return loser === me ? ui(ctx, "timeoutLost") : winner === me ? ui(ctx, "timeoutWon", [name(loser)])
                                                                     : ui(ctx, "timeout", [name(loser), name(winner)]);
    if (m.end === "count") {
        const score = ui(ctx, "score", [points(ctx, m.score.black), points(ctx, m.score.white)]);
        const margin = points(ctx, Math.abs(m.score.black - m.score.white));
        return winner === me ? ui(ctx, "countWon", [margin, score]) : ui(ctx, "countOther", [name(winner), margin, score]);
    }
    if (loser === me)
        return ui(ctx, "resignLost", [name(winner)]);
    if (winner === me)
        return ui(ctx, "resignWon", [name(loser)]);
    return ui(ctx, "resign", [name(loser), name(winner)]);
}

// Points de repère (hoshi) : 3-3 et centre en 9×9, 4-4 au-delà
function starPoints(n) {
    if (n < 9)
        return [];
    const e = n >= 13 ? 3 : 2, mid = Math.floor(n / 2), f = n - 1 - e, xs = [e, f];
    if (n >= 19)
        xs.splice(1, 0, mid);
    const out = new Set();
    for (const y of xs)
        for (const x of xs)
            out.add(y * n + x);
    out.add(mid * n + mid);
    return Array.from(out);
}

// Le goban : une unité par écart entre deux lignes, une marge d'un écart et demi pour les coordonnées
function boardScene(m, st, view, ctx) {
    const g = gameOf(m), n = g.size, side = n + 2, o = 1.5, items = [];
    const at = function (p) { return [o + p % n, o + Math.floor(p / n)]; };
    const interactive = m.status === "playing" && m.toMove === ctx.me, marking = st.counting;
    const counted = m.status === "counting" || (m.status === "finished" && m.end === "count");
    items.push({ rect: [o - 1, o - 1, n + 1, n + 1], radius: 0.15, fill: "wood" });
    for (let i = 0; i < n; ++i) {
        items.push({ line: [o, o + i, o + n - 1, o + i], stroke: "#3d2b12", width: 0.04 });
        items.push({ line: [o + i, o, o + i, o + n - 1], stroke: "#3d2b12", width: 0.04 });
        const column = pointToText(n, i)[0], row = String(n - i);
        for (const y of [o - 0.82 + 0.15, o + n - 1 + 0.5 + 0.15])
            items.push({ text: column, at: [o + i, y], size: 0.32, color: "#5c4521" });
        for (const x of [o - 0.72, o + n - 1 + 0.72])
            items.push({ text: row, at: [x, o + i], size: 0.32, color: "#5c4521" });
    }
    for (const star of starPoints(n)) {
        const c = at(star);
        items.push({ circle: [c[0], c[1], 1 / 9], fill: "#3d2b12" });
    }
    const dead = new Set(st.dead), r = 0.47;
    const stone = function (p, color, extra) {
        const c = at(p);
        return Object.assign({ circle: [c[0], c[1], r], stroke: "#5a000000", width: 0.02,
                               gradient: color === Black ? ["#5a5a5a", "#0a0a0a"] : ["#ffffff", "#c8c8c8"] }, extra || {});
    };
    for (let p = 0; p < n * n; ++p)
        if (g.board[p] !== Empty)
            items.push(stone(p, g.board[p], { opacity: counted && dead.has(p) ? 0.35 : 1 }));
    if (counted) {
        const areas = g.areas(st.dead);
        for (let p = 0; p < n * n; ++p) {
            const c = at(p);
            if (dead.has(p)) { // barrée
                items.push({ line: [c[0] - r / 2, c[1] - r / 2, c[0] + r / 2, c[1] + r / 2], stroke: "#d93025", width: 0.07 });
                items.push({ line: [c[0] - r / 2, c[1] + r / 2, c[0] + r / 2, c[1] - r / 2], stroke: "#d93025", width: 0.07 });
            }
            if (areas[p] !== Empty && (g.board[p] === Empty || dead.has(p)))
                items.push({ rect: [c[0] - 0.14, c[1] - 0.14, 0.28, 0.28], stroke: "#78000000", width: 0.02,
                             fill: areas[p] === Black ? "#111111" : "#fafafa" });
        }
    }
    const last = g.lastMove();
    if (!counted && last >= 0 && g.board[last] !== Empty) {
        const c = at(last);
        items.push({ circle: [c[0], c[1], r * 0.45], stroke: g.board[last] === Black ? "white" : "#d93025", width: 0.07 });
    }
    // Ce qui répond aux clics : les intersections permises (pierre fantôme au survol), ou les pierres à marquer
    for (let p = 0; p < n * n; ++p) {
        if (interactive && g.check(p) === "")
            items.push(stone(p, g.toPlay(), { id: "pt:" + p, hoverOnly: true, opacity: 0.5 }));
        else if (marking && g.board[p] !== Empty) {
            const c = at(p);
            items.push({ circle: [c[0], c[1], r], id: "pt:" + p });
        }
    }
    if ((interactive || marking) && view.cursorShown && view.cursor >= 0 && view.cursor < n * n) {
        const c = at(view.cursor);
        items.push({ rect: [c[0] - r, c[1] - r, 2 * r, 2 * r], stroke: "#d93025", width: 0.04, dash: true });
    }
    return { size: [side, side], items: items };
}

function current(state, view) { // [sorte, objet] de ce qui est choisi, ou le premier de la liste
    const id = view.current || "";
    if (id.indexOf("t:") === 0) {
        const t = find(state.tournaments, id.slice(2));
        if (t)
            return ["t", t];
    } else if (id.indexOf("m:") === 0) {
        const m = find(state.matches, id.slice(2));
        if (m)
            return ["m", m];
    }
    if (state.tournaments.length)
        return ["t", state.tournaments[0]];
    if (state.matches.length)
        return ["m", state.matches[0]];
    return ["", null];
}

function matchPage(m, view, ctx, state) {
    const st = matchState(m, view, ctx), me = ctx.me, proposed = m.status === "proposed";
    const t = m.tournamentId ? find(state.tournaments, m.tournamentId) : null;
    const main = [
        { text: (t ? "🏆 " + t.name + " · " : "") + ui(ctx, "against", [display(ctx, m.black), display(ctx, m.white),
                                                                         m.game.size]), style: "title" },
        { scene: boardScene(m, st, view, ctx) },
        { text: matchStatus(m, st, ctx), align: "center" },
    ];
    const buttons = [];
    if (proposed && m.opponent === me)
        buttons.push({ id: "accept", label: ui(ctx, "accept"), primary: true });
    if (proposed && st.player)
        buttons.push({ id: "decline", label: m.challenger === me ? ui(ctx, "withdraw") : ui(ctx, "decline") });
    if (st.counting && st.agreeable)
        buttons.push({ id: "agree", label: ui(ctx, "agree"), primary: true });
    if (st.counting && !st.agreeable && !st.claimable)
        buttons.push({ id: "propose", primary: true, enabled: !st.proposed,
                       label: st.proposed ? ui(ctx, "proposed", [display(ctx, playerOfColor(m, opponent(colorOf(m, me))))])
                                          : ui(ctx, "propose") });
    if (st.claimable)
        buttons.push({ id: "claim", primary: true, label: m.status === "counting" ? ui(ctx, "closeCount")
                                                                                  : ui(ctx, "claim") });
    if (m.status === "playing" && m.toMove === me)
        buttons.push({ id: "pass", label: ui(ctx, "pass") });
    if (st.counting)
        buttons.push({ id: "resume", label: ui(ctx, "resume"), confirm: ui(ctx, "resumeConfirm") });
    if (st.player && (m.status === "playing" || m.status === "counting"))
        buttons.push({ id: "resign", label: ui(ctx, "resignButton"), confirm: ui(ctx, "resignConfirm") });
    if (buttons.length)
        main.push({ buttons: buttons });
    return main;
}

function tournamentPage(t, state, ctx) {
    const me = ctx.me, open = t.status === "open", organizer = t.organizer === me;
    const main = [{ text: ui(ctx, "tournamentTitle", [t.name, t.size], t.moveDays), style: "title" }];
    let status = "";
    if (open)
        status = organizer ? ui(ctx, "organizing", [MinPlayers, MaxPlayers])
                           : ui(ctx, "organizedBy", [display(ctx, t.organizer)]);
    else if (t.status === "cancelled")
        status = ui(ctx, "tournamentCancelled");
    else if (t.status === "running")
        status = ui(ctx, "tournamentRunning", [t.matchIds.length]);
    else
        status = ui(ctx, "tournamentOver", [t.winners.map(function (w) { return display(ctx, w); }).join(", ")]);
    main.push({ text: status, align: "center" });
    // Classement (les inscrits, avant le lancement)
    const ranked = t.standings.length > 0;
    const rows = ranked ? t.standings : (open ? t.entrants : t.players).map(function (p) { return { player: p }; });
    main.push({ table: { columns: [ui(ctx, "rank"), ui(ctx, "player"), ui(ctx, "wins"), ui(ctx, "played")], stretch: 1,
                         rows: rows.map(function (s, i) {
                             const tie = ranked && i > 0 && s.points === rows[i - 1].points;
                             return [ranked ? (tie ? "=" : String(i + 1)) : "", display(ctx, s.player),
                                     ranked ? String(s.points) : "", ranked ? String(s.played) : ""];
                         }) } });
    const matches = [];
    for (const id of t.matchIds) {
        const m = find(state.matches, id);
        if (m) {
            const s = matchSummary(m, ctx);
            matches.push({ id: "m:" + m.id, title: s[0], subtitle: s[1] });
        }
    }
    if (matches.length) {
        main.push({ text: ui(ctx, "tournamentMatches") });
        main.push({ list: { items: matches } });
    }
    const buttons = [];
    if (open && !organizer)
        buttons.push(t.entrants.indexOf(me) < 0 ? { id: "join", label: ui(ctx, "join"), primary: true }
                                                : { id: "leave", label: ui(ctx, "leave") });
    if (open && organizer) {
        buttons.push({ id: "start", label: ui(ctx, "start"), primary: true, enabled: t.entrants.length >= MinPlayers,
                       confirm: ui(ctx, "startConfirm") });
        buttons.push({ id: "cancel", label: ui(ctx, "cancel"), confirm: ui(ctx, "cancelConfirm") });
    }
    if (buttons.length)
        main.push({ buttons: buttons });
    return main;
}

function sizeOptions(ctx) {
    return [{ value: 9, label: ui(ctx, "size9") }, { value: 13, label: ui(ctx, "size13") },
            { value: 19, label: ui(ctx, "size19") }];
}

function dayOptions(ctx) {
    return [1, 3, 7].map(function (d) { return { value: d, label: ui(ctx, "days", [], d) }; });
}

const pages = {
    start(state, ctx) {
        return { current: "", marked: null, cursor: -1, cursorShown: false };
    },

    page(state, view, ctx) {
        const items = [];
        for (const t of state.tournaments) {
            const s = tournamentSummary(t, ctx);
            items.push({ id: "t:" + t.id, title: s[0], subtitle: s[1], group: ui(ctx, "tournaments") });
        }
        for (const m of state.matches) {
            const s = matchSummary(m, ctx);
            items.push({ id: "m:" + m.id, title: s[0], subtitle: s[1], group: ui(ctx, "matches") });
        }
        const c = current(state, view);
        const sidebar = { items: items, selected: c[1] ? c[0] + ":" + c[1].id : "",
                          buttons: [{ id: "new-challenge", label: ui(ctx, "newChallenge") },
                                    { id: "new-tournament", label: ui(ctx, "newTournament") }] };
        const main = c[0] === "m" ? matchPage(c[1], view, ctx, state) : c[0] === "t" ? tournamentPage(c[1], state, ctx)
                                                                                    : [{ text: ui(ctx, "empty"), style: "hint" }];
        return { sidebar: sidebar, main: main };
    },

    input(state, view, event, ctx) {
        const v = { current: view.current, marked: view.marked, cursor: view.cursor, cursorShown: view.cursorShown };
        const c = current(state, view), m = c[0] === "m" ? c[1] : null, t = c[0] === "t" ? c[1] : null;
        if (c[1])
            v.current = c[0] + ":" + c[1].id;
        const id = event.click;
        if (event.select || (id && (id.indexOf("m:") === 0 || id.indexOf("t:") === 0))) {
            v.current = event.select || id;
            v.cursorShown = false;
            return { view: v };
        }
        if (id === "new-challenge") {
            if (!ctx.members || ctx.members.length === 0)
                return { view: v, hint: ui(ctx, "nobody") };
            return { view: v, form: { id: "challenge", title: ui(ctx, "challengeTitle"), submit: ui(ctx, "challengeSubmit"),
                fields: [{ id: "opponent", type: "choice", label: ui(ctx, "opponent"),
                           options: ctx.members.map(function (x) { return { value: x.player, label: x.name }; }) },
                         { id: "size", type: "choice", label: ui(ctx, "board"), options: sizeOptions(ctx), value: 9 },
                         { id: "color", type: "choice", label: ui(ctx, "stones"), value: "random",
                           options: [{ value: "random", label: ui(ctx, "random") },
                                     { value: "black", label: ui(ctx, "blackStones") },
                                     { value: "white", label: ui(ctx, "whiteStones") }] },
                         { id: "moveDays", type: "choice", label: ui(ctx, "moveDays"), options: dayOptions(ctx), value: 3 }] } };
        }
        if (id === "new-tournament")
            return { view: v, form: { id: "tournament", title: ui(ctx, "tournamentForm"), submit: ui(ctx, "organize"),
                fields: [{ id: "name", type: "text", label: ui(ctx, "name"), maxLength: MaxNameLength,
                           value: ui(ctx, "tournamentOf", [ctx.monthName || ""]) },
                         { id: "size", type: "choice", label: ui(ctx, "board"), options: sizeOptions(ctx), value: 9 },
                         { id: "moveDays", type: "choice", label: ui(ctx, "moveDays"), options: dayOptions(ctx), value: 3 }] } };
        if (event.form === "challenge") {
            const x = event.values || {};
            const color = x.color === "random" ? (Math.floor(ctx.now) % 2 === 0 ? "black" : "white") : x.color;
            return { view: v, act: { type: "challenge", round: ctx.round, opponent: x.opponent, size: Number(x.size),
                                     color: color, moveDays: Number(x.moveDays) } };
        }
        if (event.form === "tournament") {
            const x = event.values || {};
            return { view: v, act: { type: "tournament", round: ctx.round, name: x.name, size: Number(x.size),
                                     moveDays: Number(x.moveDays) } };
        }
        if (event.result) {
            const q = event.result.request || {};
            if (!event.result.ok)
                return { view: v, hint: ui(ctx, "failed") };
            if (q.type === "challenge" || q.type === "tournament")
                v.current = (q.type === "challenge" ? "m:" : "t:") + event.result.round;
            return { view: v };
        }
        if (t) {
            const request = { join: { type: "join", join: true }, leave: { type: "join", join: false },
                              start: { type: "start" }, cancel: { type: "cancel" } }[id];
            if (request) {
                request.id = t.id;
                return { view: v, act: request };
            }
            return { view: v };
        }
        if (!m)
            return { view: v };
        const st = matchState(m, v, ctx), n = m.game.size;
        if (st.counting)
            v.marked = marking(m, v, ctx); // la proposition du moment, montrée d'office
        if (event.changed || event.tick)
            return { view: v };
        // Une intersection : jouer, ou marquer (démarquer) tout un groupe au décompte
        const point = function (p) {
            if (m.status === "playing" && m.toMove === ctx.me)
                return { view: v, act: { type: "play", id: m.id, point: p } };
            if (st.counting) {
                const chain = gameOf(m).chainOf(p);
                if (chain.length) {
                    const dead = new Set(v.marked.dead), remove = dead.has(p);
                    for (const q of chain)
                        if (remove)
                            dead.delete(q);
                        else
                            dead.add(q);
                    v.marked = { signature: v.marked.signature, dead: Array.from(dead).sort(function (a, b) { return a - b; }) };
                }
            }
            return { view: v };
        };
        if (id && id.indexOf("pt:") === 0)
            return point(parseInt(id.slice(3), 10));
        const moves = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, -1], ArrowDown: [0, 1] }[event.key];
        if (moves || event.key === "Enter" || event.key === "Space") {
            if (v.cursor < 0 || v.cursor >= n * n)
                v.cursor = Math.floor(n / 2) * n + Math.floor(n / 2);
            v.cursorShown = true;
            if (moves) {
                const x = Math.min(n - 1, Math.max(0, v.cursor % n + moves[0]));
                const y = Math.min(n - 1, Math.max(0, Math.floor(v.cursor / n) + moves[1]));
                v.cursor = y * n + x;
                return { view: v };
            }
            if (m.status === "playing" && m.toMove === ctx.me && gameOf(m).check(v.cursor) !== "")
                return { view: v };
            return point(v.cursor);
        }
        const requests = { accept: { type: "answer", accept: true }, decline: { type: "answer", accept: false },
                           pass: { type: "play", point: Pass }, resign: { type: "resign" },
                           propose: { type: "propose", dead: st.dead }, resume: { type: "resume" },
                           claim: { type: "timeout" },
                           agree: { type: "agree", proposal: st.theirs ? st.theirs.id : "" } };
        const request = requests[id];
        if (request) {
            request.id = m.id;
            return { view: v, act: request };
        }
        return { view: v };
    },
};

const app = {
    // Toutes les parties et tous les tournois, à partir des événements (cf. Apps::Table) : les plus récents d'abord
    rebuild(events, ctx) {
        const records = events.filter(function (e) { return e && typeof e.id === "string"; });
        const parsed = parseTournaments(records, ctx);
        const matches = matchesOf(records, tournamentSetups(parsed), ctx);
        return { matches: matches.map(matchOut), tournaments: tournamentsOf(parsed, matches) };
    },
    action: action,
    announce: announce,
    // L'entrée du menu 🧩 : les parties où c'est à nous (coup à jouer, défi reçu) ; null : nom et description
    menu(state, ctx) {
        const waiting = state.matches.filter(function (m) {
            return m.toMove === ctx.me || (m.status === "proposed" && m.opponent === ctx.me);
        }).length;
        return waiting > 0 ? ui(ctx, "menuWaiting", [], waiting) : null;
    },
    start: pages.start,
    page: pages.page,
    input: pages.input,
};
