// Filo, les flèches du jour (cf. APP_GUIDE.md) : une grille de 20×20 cases remplie de flèches serpentines, chacune
// faite de cases voisines, sa tête pointant dans le sens de son dernier pas. Toucher une flèche la fait sortir de la
// grille droit devant elle, si rien ne lui barre la route ; sinon elle bute sur une autre et l'on perd un cœur. Il
// faut vider la grille sans perdre ses trois cœurs.
//
// Retirer une flèche ne bloque jamais les autres : la grille est faisable tant qu'aucune flèche n'est coincée pour
// toujours (deux flèches face à face…). Le tirage la construit à l'envers : chaque flèche posée a la route libre
// jusqu'au bord, au milieu de celles déjà posées ; l'ordre inverse de la pose vide donc la grille. Les trous sont
// ensuite comblés (queues rallongées, petites flèches) sans jamais contredire un ordre de sortie.
//
// Grille du jour : tirée de SHA-256("p2pchat-filo-v1", 0, conversation, 0, jour) par le générateur SplitMix64 (le
// même que Haze), flèches mélangées ensuite (leur ordre ne dit rien de la solution).
// Résultat publié : "<ms>;<flèche>,<flèche>,…", les flèches touchées dans l'ordre, ratées comprises (indices dans
// data.arrows). Partie finie : grille vide, ou troisième cœur perdu à la dernière touche.

const Size = 20; // grande : la scène se zoome (Ctrl + molette, pincement)
const MinLength = 4, MaxLength = 16;
const MinFill = 2; // cases au moins d'une flèche glissée dans un trou // cases par flèche : longues et sinueuses, la tête se cherche
const MinCovered = 376; // cases couvertes au moins (sur 400, 94 %) : presque pleine : une grille pleine, pas un gruyère
const MinArrows = 20, MaxArrows = 80;
const MaxFree = 14; // flèches qui peuvent sortir dès le départ, au plus : il faut chercher
const MinWaves = 7; // vagues au moins (toutes les flèches libres sortent, puis celles qu'elles libèrent…)
const Hearts = 3;
const MaxTaps = MaxArrows + Hearts - 1; // toutes les flèches et deux ratées (moins de 100 : deux chiffres)
const Attempts = 400; // un essai sur trois environ passe tous les critères : jamais 400 ratés de suite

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
Random.prototype.shuffle = function (a) {
    for (let i = a.length - 1; i > 0; --i) {
        const j = this.below(i + 1), t = a[i];
        a[i] = a[j];
        a[j] = t;
    }
    return a;
};

// ---- Les flèches : cases de la queue à la tête, numérotées ligne par ligne depuis 0

const Steps = [[-1, 0], [0, 1], [1, 0], [0, -1]]; // haut, droite, bas, gauche : [ligne, colonne]

function rowOf(c) { return Math.floor(c / Size); }
function colOf(c) { return c % Size; }

// Le sens de la tête : l'indice dans Steps de son dernier pas, -1 si les deux dernières cases ne sont pas voisines
function directionOf(cells) {
    const a = cells[cells.length - 2], b = cells[cells.length - 1];
    const dr = rowOf(b) - rowOf(a), dc = colOf(b) - colOf(a);
    for (let d = 0; d < 4; ++d)
        if (Steps[d][0] === dr && Steps[d][1] === dc)
            return d;
    return -1;
}

// Les cases devant la tête jusqu'au bord, dans l'ordre
function rayOf(head, d) {
    const out = [];
    let r = rowOf(head) + Steps[d][0], c = colOf(head) + Steps[d][1];
    while (r >= 0 && r < Size && c >= 0 && c < Size) {
        out.push(r * Size + c);
        r += Steps[d][0];
        c += Steps[d][1];
    }
    return out;
}

function neighbours(c) {
    const out = [];
    for (const s of Steps) {
        const r = rowOf(c) + s[0], col = colOf(c) + s[1];
        if (r >= 0 && r < Size && col >= 0 && col < Size)
            out.push(r * Size + col);
    }
    return out;
}

// Une flèche dont la tête est head, pointant vers d, posée sur des cases libres (owner[c] < 0), sa route libre ;
// null si elle ne tient pas (ou trop courte, coincée)
function growArrow(rng, owner, head, d, length) {
    const ray = rayOf(head, d);
    if (ray.some(function (c) { return owner[c] >= 0; }))
        return null;
    const r = rowOf(head) - Steps[d][0], c = colOf(head) - Steps[d][1];
    if (r < 0 || r >= Size || c < 0 || c >= Size || owner[r * Size + c] >= 0)
        return null;
    const onRay = {};
    for (const x of ray)
        onRay[x] = true;
    const cells = [head, r * Size + c], taken = {}; // de la tête vers la queue, pour l'instant
    taken[head] = true;
    taken[r * Size + c] = true;
    while (cells.length < length) {
        const last = cells[cells.length - 1];
        const next = neighbours(last).filter(function (n) { return owner[n] < 0 && !taken[n] && !onRay[n]; });
        if (next.length === 0)
            break;
        const n = next[rng.below(next.length)];
        cells.push(n);
        taken[n] = true;
    }
    return cells.length >= MinLength ? cells.reverse() : null;
}

// Une flèche dans un trou, sa tête sur head : rangée dans l'ordre de sortie entre les flèches qui passent sur ses
// cases (sorties avant elle) et celles qui sont sur sa route (sorties après) ; {cells, rank}, ou null
function fillArrow(rng, owner, maxRayRank, rank, head) {
    const dirs = rng.shuffle([0, 1, 2, 3]);
    for (const d of dirs) {
        const ray = rayOf(head, d);
        let high = Infinity; // son rang reste sous celui des flèches de sa route
        for (const c of ray)
            if (owner[c] >= 0)
                high = Math.min(high, rank[owner[c]]);
        const onRay = {};
        for (const c of ray)
            onRay[c] = true;
        const fits = function (c) { return owner[c] < 0 && !onRay[c] && maxRayRank[c] < high; };
        const r = rowOf(head) - Steps[d][0], col = colOf(head) - Steps[d][1];
        if (!fits(head) || r < 0 || r >= Size || col < 0 || col >= Size || !fits(r * Size + col))
            continue;
        const cells = [head, r * Size + col], taken = {};
        taken[head] = taken[r * Size + col] = true;
        const length = MinLength + rng.below(MaxLength - MinLength + 1);
        while (cells.length < length) {
            const next = neighbours(cells[cells.length - 1]).filter(function (n) { return fits(n) && !taken[n]; });
            if (next.length === 0)
                break;
            const n = next[rng.below(next.length)];
            cells.push(n);
            taken[n] = true;
        }
        if (cells.length < MinFill)
            continue;
        let low = -Infinity; // … et au-dessus de celui des flèches qui passent sur ses cases
        for (const c of cells)
            low = Math.max(low, maxRayRank[c]);
        const value = high === Infinity ? (low === -Infinity ? 0 : low + 1) : low === -Infinity ? high - 1
                                                                                      : (low + high) / 2;
        return { cells: cells.reverse(), rank: value };
    }
    return null;
}

// Chaque case, chaque sens, une fois, dans un ordre tiré : une tête qui ne tient pas ne tiendra jamais plus (poser
// une flèche ne libère rien), un seul passage suffit
function tryGenerate(rng) {
    const owner = new Array(Size * Size).fill(-1);
    const arrows = [];
    let covered = 0;
    const heads = [];
    for (let c = 0; c < Size * Size; ++c)
        for (let d = 0; d < 4; ++d)
            heads.push([c, d]);
    rng.shuffle(heads);
    // Rang de sortie de chaque flèche : la plus grande sort la première. Une flèche de rang r a sa route libre des
    // flèches de rang plus petit (sorties après elle), et aucune flèche de rang plus grand (sortie avant) ne passe sur
    // ses cases. maxRayRank[c] : le plus grand rang d'une flèche dont la route passe sur la case c
    const rank = [], maxRayRank = new Array(Size * Size).fill(-Infinity);
    const add = function (cells, r) {
        const head = cells[cells.length - 1];
        for (const c of cells)
            owner[c] = arrows.length;
        for (const c of rayOf(head, directionOf(cells)))
            maxRayRank[c] = Math.max(maxRayRank[c], r);
        covered += cells.length;
        arrows.push(cells);
        rank.push(r);
    };
    for (const h of heads) { // d'abord, chacune sort avant les précédentes
        if (owner[h[0]] >= 0)
            continue;
        const placed = growArrow(rng, owner, h[0], h[1], MinLength + rng.below(MaxLength - MinLength + 1));
        if (placed)
            add(placed, arrows.length);
    }
    // Puis les trous : une case vide rallonge la queue d'une flèche voisine qu'aucune flèche sortie avant elle ne
    // croise là, ou porte la tête d'une nouvelle flèche, glissée dans l'ordre de sortie là où elle tient
    for (let changed = true; changed;) {
        changed = false;
        const empty = [];
        for (let c = 0; c < Size * Size; ++c)
            if (owner[c] < 0)
                empty.push(c);
        rng.shuffle(empty);
        for (const c of empty) {
            if (owner[c] >= 0)
                continue;
            const tails = neighbours(c).filter(function (n) {
                const i = owner[n];
                return i >= 0 && arrows[i][0] === n && arrows[i].length < MaxLength && maxRayRank[c] < rank[i];
            });
            if (tails.length > 0) {
                const i = owner[tails[rng.below(tails.length)]];
                arrows[i].unshift(c);
                owner[c] = i;
                ++covered;
                changed = true;
                continue;
            }
            const placed = fillArrow(rng, owner, maxRayRank, rank, c);
            if (placed) {
                add(placed.cells, placed.rank);
                changed = true;
            }
        }
    }
    return { arrows: arrows, covered: covered };
}

// Les flèches libres au départ, et le nombre de vagues pour vider la grille (chacune sort toutes les flèches libres)
function difficultyOf(arrows) {
    const data = { arrows: arrows }, removed = new Array(arrows.length).fill(false);
    let free = -1, waves = 0, left = arrows.length;
    while (left > 0) {
        const owner = ownerMap(data, removed), wave = [];
        for (let i = 0; i < arrows.length; ++i)
            if (!removed[i] && blockerOf(data, owner, i) < 0)
                wave.push(i);
        if (wave.length === 0)
            return null; // coincée (n'arrive pas : cf. le tirage)
        if (free < 0)
            free = wave.length;
        for (const i of wave)
            removed[i] = true;
        left -= wave.length;
        ++waves;
    }
    return { free: free, waves: waves };
}

function generate(seed) {
    const rng = new Random(seed);
    let p = null;
    for (let attempt = 0; attempt < Attempts; ++attempt) {
        p = tryGenerate(rng);
        if (p.covered < MinCovered || p.arrows.length < MinArrows || p.arrows.length > MaxArrows)
            continue;
        const d = difficultyOf(p.arrows);
        if (d && d.free <= MaxFree && d.waves >= MinWaves)
            break;
    }
    return { size: Size, arrows: rng.shuffle(p.arrows) };
}

// ---- Une partie : les flèches touchées, rejouées

// Qui est sur chaque case (indice de flèche, -1 : vide), d'après les flèches encore là
function ownerMap(data, removed) {
    const owner = new Array(Size * Size).fill(-1);
    for (let i = 0; i < data.arrows.length; ++i)
        if (!removed[i])
            for (const c of data.arrows[i])
                owner[c] = i;
    return owner;
}

// La première flèche sur la route de la flèche i (son indice), -1 si la route est libre
function blockerOf(data, owner, i) {
    const cells = data.arrows[i];
    for (const c of rayOf(cells[cells.length - 1], directionOf(cells)))
        if (owner[c] >= 0 && owner[c] !== i)
            return owner[c];
    return -1;
}

// Rejoue les touches : {removed, left, mistakes, last: {arrow, blocker} (dernière touche ratée) ou null, over} ;
// null si une touche est impossible (flèche inconnue ou déjà sortie, partie déjà finie)
function replay(data, taps) {
    const removed = new Array(data.arrows.length).fill(false), owner = ownerMap(data, removed);
    let left = data.arrows.length, mistakes = 0, last = null;
    for (const i of taps) {
        if (left === 0 || mistakes >= Hearts || !(i >= 0 && i < data.arrows.length) || removed[i])
            return null;
        const blocker = blockerOf(data, owner, i);
        if (blocker >= 0) {
            ++mistakes;
            last = { arrow: i, blocker: blocker };
            continue;
        }
        removed[i] = true;
        for (const c of data.arrows[i])
            owner[c] = -1;
        --left;
        last = null;
    }
    return { removed: removed, left: left, mistakes: mistakes, last: last, over: left === 0 || mistakes >= Hearts };
}

// Nombres d'un contenu publié : comme Apps::parseNumber, un « - » facultatif puis 18 chiffres ASCII au plus
function parseNumber(text) {
    return /^-?\d{1,18}$/.test(text) ? Number(text) : null;
}

// "<ms>;<flèche>,…" : {ms, taps}, ou null
function decodeResult(payload) {
    const parts = String(payload).split(";");
    if (parts.length !== 2)
        return null;
    const ms = parseNumber(parts[0]);
    if (ms === null || parts[1] === "")
        return null;
    const taps = parts[1].split(",");
    if (taps.length > MaxTaps)
        return null;
    for (let i = 0; i < taps.length; ++i) {
        taps[i] = /^\d{1,2}$/.test(taps[i]) ? Number(taps[i]) : null;
        if (taps[i] === null)
            return null;
    }
    return { ms: ms, taps: taps };
}

// Les touches d'une partie en cours, gardées (save) : "<flèche>,…", tronquées à la première impossible
function savedTaps(data, saved) {
    const out = [];
    for (const t of String(saved || "").split(",")) {
        if (!/^\d{1,2}$/.test(t))
            break;
        const r = replay(data, out.concat([Number(t)]));
        if (!r || r.over) // une partie finie se publie, elle ne se garde pas
            break;
        out.push(Number(t));
    }
    return out;
}

// ---- Interface (cf. APP_GUIDE.md, « Scenes »). Toucher une flèche (n'importe quelle case) la fait sortir, ou
// la montre en rouge contre celle qui la bloque (cerclée d'orange), la route entre les deux en pointillés. Chaque
// flèche a sa couleur, ses virages arrondis ; la grille vidée le fête.
// Vue (locale) : {taps, removed, left, mistakes, last, solved, lost, readOnly, anims}.

const Side = 560, Margin = 10, Top = 34, Cell = (Side - 2 * Margin) / Size; // 560 : la plus grande fenêtre (AppView)
const Colors = { board: "#f8fafd", grid: "#e6eaf0", frame: "#1f1f1f", missed: "#d93025", blocker: "#e37400",
                 solved: "#146c2e", solvedBack: "#e6f4ea", heart: "#d93025", lostHeart: "#c4c9d0" };
// Couleurs des flèches, franches sur le fond clair de la grille (ni rouge ni orange : ce sont ceux des fautes)
const ArrowColors = ["#1a73e8", "#188038", "#9334e6", "#d01884", "#007b83", "#3f51b5", "#b06000", "#5f6368",
                     "#0d652d", "#a142f4"];

function viewOf(data, taps, readOnly) {
    const r = replay(data, taps);
    return { taps: taps, removed: r.removed, left: r.left, mistakes: r.mistakes, last: r.last,
             solved: r.left === 0, lost: r.mistakes >= Hearts, readOnly: readOnly || r.over };
}

function centerOf(c) {
    return [Margin + (colOf(c) + 0.5) * Cell, Top + (rowOf(c) + 0.5) * Cell];
}

function cellRect(c) {
    return [Margin + colOf(c) * Cell, Top + rowOf(c) * Cell, Cell, Cell];
}

function arrowOf(id) {
    return typeof id === "string" && id.indexOf("arrow:") === 0 ? parseInt(id.slice(6), 10) : -1;
}

function hintOf(view, ctx) {
    const fr = ctx.lang === "fr";
    if (view.solved)
        return fr ? "Grille vidée !" : "Grid cleared!";
    if (view.lost)
        return fr ? "Plus de cœur : partie perdue." : "No hearts left: game lost.";
    const hearts = Hearts - view.mistakes;
    if (fr)
        return view.left + (view.left > 1 ? " flèches" : " flèche") + " · " + hearts
               + (hearts > 1 ? " cœurs" : " cœur");
    return view.left + (view.left > 1 ? " arrows" : " arrow") + " · " + hearts + (hearts > 1 ? " hearts" : " heart");
}

// Le trait d'une flèche par des points (centres de cases, à une case l'un de l'autre au plus), chaque virage
// arrondi en quart de cercle (courbe de Bézier de rayon une demi-case, moins si un bout est plus court), la tête
// prolongée jusqu'à la pointe dans la direction d ([ligne, colonne])
function arrowLine(points, d) {
    const out = [points[0]];
    for (let k = 1; k < points.length - 1; ++k) {
        const a = points[k - 1], p = points[k], b = points[k + 1];
        const inX = Math.sign(p[0] - a[0]), inY = Math.sign(p[1] - a[1]);
        const outX = Math.sign(b[0] - p[0]), outY = Math.sign(b[1] - p[1]);
        if (inX === outX && inY === outY) {
            out.push(p);
            continue;
        }
        const rIn = Math.min(Cell / 2, Math.abs(p[0] - a[0]) + Math.abs(p[1] - a[1]));
        const rOut = Math.min(Cell / 2, Math.abs(b[0] - p[0]) + Math.abs(b[1] - p[1]));
        const from = [p[0] - inX * rIn, p[1] - inY * rIn], to = [p[0] + outX * rOut, p[1] + outY * rOut];
        for (let t = 0; t <= 6; ++t) {
            const u = t / 6, w0 = (1 - u) * (1 - u), w1 = 2 * u * (1 - u), w2 = u * u;
            out.push([w0 * from[0] + w1 * p[0] + w2 * to[0], w0 * from[1] + w1 * p[1] + w2 * to[1]]);
        }
    }
    const head = points[points.length - 1];
    out.push([head[0] + d[1] * Cell * 0.3, head[1] + d[0] * Cell * 0.3]);
    return out;
}

// La flèche i avancée de s cases (fractionnaire) : elle suit son propre corps comme un serpent, puis file droit
// devant, au-delà du bord s'il le faut. Ses points, de la queue à la tête
function slidPoints(data, i, s) {
    const cells = data.arrows[i], d = Steps[directionOf(cells)], len = cells.length;
    const head = centerOf(cells[len - 1]);
    const at = function (k) { // le point k de la piste : les cases de la flèche, puis tout droit
        if (k < len)
            return centerOf(cells[k]);
        return [head[0] + d[1] * Cell * (k - len + 1), head[1] + d[0] * Cell * (k - len + 1)];
    };
    const point = function (x) {
        const k = Math.floor(x), f = x - k, p = at(k);
        if (f === 0)
            return p;
        const q = at(k + 1);
        return [p[0] + (q[0] - p[0]) * f, p[1] + (q[1] - p[1]) * f];
    };
    const out = [point(s)];
    for (let k = Math.floor(s) + 1; k < s + len - 1; ++k)
        out.push(at(k));
    out.push(point(s + len - 1));
    return out;
}

// Une flèche : son trait, sa pointe en chevron (d : [ligne, colonne] ; à l'écran : [x = colonne, y = ligne])
function drawArrow(items, points, d, style) {
    const line = arrowLine(points, d), tip = line[line.length - 1];
    if (style.clip) { // passée le bord du cadre, elle y disparaît (comme par une fente) : ni marge ni cœurs touchés
        const lo = [Margin, Top], hi = [Margin + Size * Cell, Top + Size * Cell];
        const inside = tip[0] >= lo[0] && tip[0] <= hi[0] && tip[1] >= lo[1] && tip[1] <= hi[1];
        const clamped = line.map(function (p) {
            return [Math.max(lo[0], Math.min(hi[0], p[0])), Math.max(lo[1], Math.min(hi[1], p[1]))];
        });
        const item = { path: clamped, stroke: style.color, width: style.width, round: true };
        if (style.opacity !== undefined)
            item.opacity = style.opacity;
        items.push(item);
        if (!inside)
            return;
    }
    const back = Cell * 0.28, side = Cell * 0.24, bx = tip[0] - d[1] * back, by = tip[1] - d[0] * back;
    const chevron = [[bx - d[0] * side, by + d[1] * side], tip, [bx + d[0] * side, by - d[1] * side]];
    for (const path of style.clip ? [chevron] : [line, chevron]) {
        const item = { path: path, stroke: style.color, width: style.width, round: true };
        if (style.opacity !== undefined)
            item.opacity = style.opacity;
        items.push(item);
    }
}

function drawCells(items, data, i, style) {
    drawArrow(items, data.arrows[i].map(centerOf), Steps[directionOf(data.arrows[i])], style);
}

// ---- Animation : une flèche qui sort glisse et disparaît dans le bord du cadre ; une flèche ratée avance jusqu'à
// celle qui la bloque et revient. Un pas par {tick} (TickMs : render le demande tant qu'une flèche bouge). La partie,
// elle, ne les attend pas : la touche compte tout de suite (et la fin se publie, chrono arrêté).
// Vue : anims [{arrow, blocker (-1 : elle sort), step, steps}].
const TickMs = 50, CellsPerStep = 2, MinSteps = 6, MaxSteps = 16, BumpSteps = 8;

// Les cases à parcourir : jusqu'à ce que la queue passe le bord, ou les cases libres devant la tête (ratée)
function animDistance(data, i, blocker) {
    const cells = data.arrows[i], ray = rayOf(cells[cells.length - 1], directionOf(cells));
    if (blocker < 0)
        return ray.length + cells.length;
    let free = 0;
    while (free < ray.length && data.arrows[blocker].indexOf(ray[free]) < 0)
        ++free;
    return free + 0.25; // la pointe vient toucher la bloqueuse
}

function newAnim(data, i, blocker) {
    const steps = blocker >= 0 ? BumpSteps
        : Math.max(MinSteps, Math.min(MaxSteps, Math.round(animDistance(data, i, blocker) / CellsPerStep)));
    return { arrow: i, blocker: blocker, step: 0, steps: steps };
}

// De combien de cases la flèche animée a avancé
function animOffset(data, a) {
    const u = a.step / a.steps, d = animDistance(data, a.arrow, a.blocker);
    return a.blocker < 0 ? d * u * (2 - u) : d * (1 - Math.abs(2 * u - 1)); // sortie : vive puis freinée
}

const ui = {
    start(data, saved, ctx) {
        return viewOf(data, savedTaps(data, saved), false);
    },

    played(data, payload, ctx) {
        const r = decodeResult(payload);
        const played = r !== null && replay(data, r.taps) !== null ? r.taps : [];
        const view = viewOf(data, played, true);
        view.readOnly = true;
        return view;
    },

    render(data, view, ctx) {
        const items = [], x0 = Margin, y0 = Top, side = Size * Cell, width = Cell * 0.17;
        for (let h = 0; h < Hearts; ++h) // les cœurs, en haut
            items.push({ text: "♥", at: [Side / 2 + (h - (Hearts - 1) / 2) * 26, Top / 2], size: 20, bold: true,
                         color: h < Hearts - view.mistakes ? Colors.heart : Colors.lostHeart });
        items.push({ rect: [x0, y0, side, side], fill: view.solved ? Colors.solvedBack : Colors.board });
        for (let i = 1; i < Size; ++i) {
            items.push({ line: [x0 + i * Cell, y0, x0 + i * Cell, y0 + side], stroke: Colors.grid, width: 1 });
            items.push({ line: [x0, y0 + i * Cell, x0 + side, y0 + i * Cell], stroke: Colors.grid, width: 1 });
        }
        // La dernière touche ratée, tant qu'on n'a pas retouché (ou celle qui a fait perdre)
        const last = !view.readOnly || view.lost ? view.last : null;
        if (last) { // la route de la flèche ratée jusqu'à celle qui la bloque, et la bloqueuse cerclée
            const cells = data.arrows[last.arrow], head = cells[cells.length - 1], route = [centerOf(head)];
            for (const c of rayOf(head, directionOf(cells))) {
                route.push(centerOf(c));
                if (data.arrows[last.blocker].indexOf(c) >= 0)
                    break;
            }
            items.push({ path: route, stroke: Colors.missed, width: 2, dash: true, opacity: 0.8 });
            drawCells(items, data, last.blocker, { color: Colors.blocker, width: width * 2.4, opacity: 0.45 });
        }
        const anims = view.anims || [], moving = {};
        for (const a of anims)
            moving[a.arrow] = animOffset(data, a);
        for (let i = 0; i < data.arrows.length; ++i) {
            const offset = moving[i];
            if (view.removed[i] && offset === undefined)
                continue;
            const missed = last && last.arrow === i, faded = view.lost && !missed && !view.removed[i];
            const style = { color: missed ? Colors.missed : ArrowColors[i % ArrowColors.length], width: width,
                            opacity: faded ? 0.5 : undefined };
            if (offset === undefined) {
                drawCells(items, data, i, style);
                continue;
            }
            style.clip = true;
            drawArrow(items, slidPoints(data, i, offset), Steps[directionOf(data.arrows[i])], style);
        }
        if (!view.readOnly) // les cases des flèches restantes, touchables (invisibles), dessus
            for (let i = 0; i < data.arrows.length; ++i)
                if (!view.removed[i])
                    for (const c of data.arrows[i])
                        items.push({ rect: cellRect(c), id: "arrow:" + i });
        if (view.solved && anims.length === 0) { // la grille vidée, la dernière flèche sortie : une couronne de flèches en fête, un bravo, les cœurs gardés
            const cx = x0 + side / 2, cy = y0 + side / 2;
            const h = Math.sqrt(3) / 2; // cos 30° : le bac à sable n'a ni cos ni sin (pas les mêmes partout)
            const rays = [[1, 0], [h, 0.5], [0.5, h], [0, 1], [-0.5, h], [-h, 0.5], [-1, 0], [-h, -0.5], [-0.5, -h],
                          [0, -1], [0.5, -h], [h, -0.5]];
            for (let k = 0; k < rays.length; ++k) {
                const cos = rays[k][0], sin = rays[k][1], r1 = side * 0.3, r2 = side * 0.4;
                const from = [cx + cos * r1, cy + sin * r1], to = [cx + cos * r2, cy + sin * r2];
                const color = ArrowColors[k % ArrowColors.length], back = Cell * 0.5;
                const bx = to[0] - cos * back, by = to[1] - sin * back;
                const sx = -sin * back * 0.8, sy = cos * back * 0.8;
                items.push({ line: [from[0], from[1], to[0], to[1]], stroke: color, width: width, round: true });
                items.push({ path: [[bx + sx, by + sy], to, [bx - sx, by - sy]], stroke: color, width: width,
                             round: true });
            }
            items.push({ circle: [cx, cy, side * 0.22], fill: "#ffffff", stroke: Colors.solved, width: 3 });
            items.push({ text: ctx.lang === "fr" ? "Bravo !" : "Well done!", at: [cx, cy - 10], size: 26, bold: true,
                         color: Colors.solved });
            const kept = Hearts - view.mistakes;
            items.push({ text: "♥".repeat(kept) + "♡".repeat(Hearts - kept), at: [cx, cy + 22], size: 18,
                         color: Colors.heart });
        }
        items.push({ rect: [x0, y0, side, side], stroke: Colors.frame, width: 2 });
        const scene = { size: [Side, Top + side + Margin], items: items };
        if (anims.length > 0)
            scene.tick = TickMs; // une flèche bouge : un {tick} par pas
        return scene;
    },

    input(data, view, event, ctx) {
        if (event.tick) { // un pas de chaque flèche qui bouge, même la partie finie (la dernière sort)
            const anims = [];
            for (const a of view.anims || [])
                if (a.step + 1 < a.steps)
                    anims.push({ arrow: a.arrow, blocker: a.blocker, step: a.step + 1, steps: a.steps });
            const v = Object.assign({}, view);
            v.anims = anims;
            return { view: v };
        }
        if (view.readOnly)
            return { view: view };
        const i = event.click !== undefined ? arrowOf(event.click) : -1;
        if (!(i >= 0 && i < data.arrows.length) || view.removed[i])
            return { view: view };
        const v = viewOf(data, view.taps.concat([i]), false);
        const blocker = v.removed[i] ? -1 : v.last.blocker;
        v.anims = (view.anims || []).filter(function (a) { return a.arrow !== i; })
                      .concat([newAnim(data, i, blocker)]);
        if (v.readOnly)
            return { view: v, hint: hintOf(v, ctx), done: true };
        return { view: v, hint: hintOf(v, ctx), save: v.taps.join(",") };
    },

    result(data, view, ms, ctx) {
        return ms + ";" + view.taps.join(",");
    },
};

const app = {
    day(day, ctx) {
        const hex = ctx.hash("p2pchat-filo-v1\u0000" + ctx.seed + "\u0000" + day);
        return generate([parseInt(hex.slice(0, 8), 16), parseInt(hex.slice(8, 16), 16)]);
    },

    // Grille vidée : rang = cœurs perdus (0 à 2) ; trois cœurs perdus : pas résolu (rang 3)
    check(data, payload, ctx) {
        const r = decodeResult(payload);
        const game = r ? replay(data, r.taps) : null;
        if (!game || !game.over)
            return null;
        return { solved: game.left === 0, rank: game.mistakes, ms: r.ms };
    },

    // Fenêtre du jour (cf. scriptdailydialog.h)
    rules(ctx) {
        return ctx.lang === "fr"
            ? "Videz la grille. Touchez une flèche : elle sort droit devant elle, du côté de sa pointe, si rien ne lui "
              + "barre la route. Sinon, elle bute sur une autre flèche et vous perdez un cœur. Trois cœurs perdus, "
              + "la partie est perdue. Zoomez avec Ctrl + molette, ou en pinçant."
            : "Clear the grid. Tap an arrow: it slides out straight ahead, the way it points, if nothing is in its "
              + "way. Otherwise it bumps into another arrow and you lose a heart. Lose three hearts and the game is "
              + "lost. Zoom with Ctrl + wheel, or by pinching.";
    },
    score(score, ctx) { // « ♥♥♡ · 1:42 »
        const hearts = Math.max(0, Hearts - score.rank);
        return "♥".repeat(hearts) + "♡".repeat(Hearts - hearts) + " · " + score.time;
    },
    ended(data, view, ctx) {
        return hintOf(view, ctx);
    },
    announce(score, ctx) {
        const fr = ctx.lang === "fr";
        if (!score.solved)
            return fr ? (score.me ? "🏹 Vous avez perdu vos trois cœurs au Filo du jour."
                                  : "🏹 " + score.name + " a perdu ses trois cœurs au Filo du jour.")
                      : (score.me ? "🏹 You lost all three hearts at today's Filo."
                                  : "🏹 " + score.name + " lost all three hearts at today's Filo.");
        const lost = score.rank;
        const tail = fr ? (lost === 0 ? " sans perdre un cœur" : lost === 1 ? " en perdant un cœur"
                                                                            : " en perdant " + lost + " cœurs")
                        : (lost === 0 ? " without losing a heart" : lost === 1 ? " losing one heart"
                                                                               : " losing " + lost + " hearts");
        if (fr)
            return score.me ? "🏹 Vous avez vidé le Filo du jour en " + score.time + tail + "."
                            : "🏹 " + score.name + " a vidé le Filo du jour en " + score.time + tail + ".";
        return score.me ? "🏹 You cleared today's Filo in " + score.time + "," + tail + "."
                        : "🏹 " + score.name + " cleared today's Filo in " + score.time + "," + tail + ".";
    },

    // Interface
    start: ui.start,
    played: ui.played,
    render: ui.render,
    input: ui.input,
    result: ui.result,
};
