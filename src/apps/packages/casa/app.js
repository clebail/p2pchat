// Casa, le pavage du jour (cf. APP_GUIDE.md) : un plateau de 6×6 cases, dont quelques cases mortes où rien ne se
// pose, et une série de pièces de sept formes (point, domino, S, L de trois carrés, T, P de cinq carrés, L de quatre). Il faut couvrir toutes les cases
// libres avec toutes les pièces, sans chevauchement. Chaque pièce se tourne (pas de miroir) et se pose petite (chacun
// de ses carrés couvre une case) ou grande (chaque carré couvre 2×2 cases) : à chacun de trouver lesquelles.
//
// Plateau du jour : tiré de SHA-256("p2pchat-casa-v1", 0, conversation, 0, jour) par le générateur SplitMix64 (le
// même que Haze) : quelques cases mortes semées, puis pavage glouton, ligne par ligne, de pièces tirées au hasard ;
// les cases qu'aucune pièce ne peut plus couvrir meurent aussi. Tout pavage valable est accepté.
// Résultat publié : "<ms>;<rotation>,<taille>,<case>,…", trois nombres par pièce, dans l'ordre des pièces (case : le
// coin en haut à gauche du cadre de la pièce posée, cases numérotées ligne par ligne depuis 0).

const Size = 6;
const MaxBig = 2; // grandes pièces au plus, dans le plateau tiré
const MaxBigCells = 16; // cases couvertes par les grandes pièces, en tout : pas une seule pièce pour presque tout
const BigOdds = 3; // une chance sur BigOdds de tirer une grande pièce, tant qu'il en manque
const Seeded = 3; // cases mortes semées avant le pavage, partout sur le plateau (sinon, elles finissent en bas)
const MinDead = 3, MaxDead = 7; // cases mortes en tout : ni plateau plein, ni gruyère
const MinPieces = 6, MaxPieces = 9;
const MaxPoints = 1; // pièces d'un seul carré (petites) : trop faciles à caser
const MaxSame = 2; // une même forme, petite ou grande, deux fois au plus
const Attempts = 200;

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

// ---- Les pièces

// Les pièces, carrés [ligne, colonne] de leur première orientation
const Shapes = [
    [[0, 0]], // point
    [[0, 0], [1, 0]], // domino
    [[0, 1], [1, 0], [1, 1], [2, 0]], // S
    [[0, 0], [0, 1], [1, 0]], // L de trois carrés
    [[0, 0], [1, 0], [1, 1], [2, 0]], // T
    [[0, 0], [1, 0], [1, 1], [2, 0], [2, 1]], // P (cinq carrés)
    [[0, 0], [1, 0], [2, 0], [2, 1]], // L de quatre carrés
];
const ShapeColors = ["#e3a566", "#6f8fd8", "#c48ac4", "#7fbf84", "#d98580", "#5fa8a8", "#e3cf6a"]; // teintes douces

// Quart de tour dans le sens des aiguilles d'une montre, recalé en haut à gauche, carrés triés ligne par ligne
function turn(squares) {
    let rows = 0;
    for (const s of squares)
        rows = Math.max(rows, s[0]);
    const out = squares.map(function (s) { return [s[1], rows - s[0]]; });
    out.sort(function (a, b) { return a[0] - b[0] || a[1] - b[1]; });
    return out;
}

// Orientations[forme][rotation] : carrés triés ligne par ligne
const Orientations = Shapes.map(function (shape) {
    const out = [shape.slice().sort(function (a, b) { return a[0] - b[0] || a[1] - b[1]; })];
    for (let r = 1; r < 4; ++r)
        out.push(turn(out[r - 1]));
    return out;
});

// Orientations différentes de chaque forme : les premières (un point : 1, un domino ou un S : 2, un T : 4)
const Distinct = Orientations.map(function (list) {
    const seen = [];
    for (const o of list)
        if (seen.indexOf(JSON.stringify(o)) < 0)
            seen.push(JSON.stringify(o));
    return seen.length;
});

// Une pose au hasard : d'abord le nombre de carrés (plus il y en a, plus il a de chances), puis une pose de ce nombre
function pickWeighted(rng, candidates) {
    let total = 0;
    const weight = [0, 0, 0, 0, 0, 0];
    for (const c of candidates)
        weight[Shapes[c[0]].length] = Shapes[c[0]].length;
    for (const w of weight)
        total += w;
    if (total === 0)
        return null;
    let r = rng.below(total), squares = 1;
    while (r >= weight[squares]) {
        r -= weight[squares];
        ++squares;
    }
    const same = candidates.filter(function (c) { return Shapes[c[0]].length === squares; });
    return same[rng.below(same.length)];
}

// Cases couvertes par une pièce posée (cadre en haut à gauche sur cell), ou null si elle sort du plateau
function footprint(shape, rot, k, cell) {
    if (cell < 0 || cell >= Size * Size)
        return null;
    const row = Math.floor(cell / Size), col = cell % Size, out = [];
    for (const s of Orientations[shape][rot])
        for (let dr = 0; dr < k; ++dr)
            for (let dc = 0; dc < k; ++dc) {
                const r = row + s[0] * k + dr, c = col + s[1] * k + dc;
                if (r >= Size || c >= Size)
                    return null;
                out.push(r * Size + c);
            }
    return out;
}

// ---- Le plateau

function tryGenerate(rng) {
    const state = new Array(Size * Size).fill(0); // 0 : libre, 1 : couverte, 2 : morte
    const pieces = [], solution = [];
    let big = 0, bigCells = 0, points = 0;
    const used = new Array(Shapes.length).fill(0);
    for (let i = 0; i < Seeded; ++i)
        state[rng.below(Size * Size)] = 2;
    for (let target = 0; target < Size * Size; ++target) {
        if (state[target] !== 0)
            continue;
        // Les poses dont la première case (ligne par ligne) est target, sur des cases libres
        const small = [], large = [];
        for (let shape = 0; shape < Shapes.length; ++shape) {
            if (used[shape] >= MaxSame)
                continue;
            for (let rot = 0; rot < Distinct[shape]; ++rot) // une orientation symétrique n'est pas tirée deux fois
                for (let k = 1; k <= 2; ++k) {
                    const first = Orientations[shape][rot][0][1] * k;
                    if (target % Size < first)
                        continue;
                    const cell = target - first, cells = footprint(shape, rot, k, cell);
                    if (!cells || cells.some(function (c) { return state[c] !== 0; }))
                        continue;
                    if (k === 1 && shape === 0 && points >= MaxPoints)
                        continue;
                    if (k === 2 && bigCells + cells.length > MaxBigCells)
                        continue;
                    (k === 1 ? small : large).push([shape, rot, k, cell, cells]);
                }
        }
        let pick = null;
        if (large.length > 0 && big < MaxBig && rng.below(BigOdds) === 0)
            pick = pickWeighted(rng, large);
        else
            pick = pickWeighted(rng, small);
        if (!pick) {
            state[target] = 2;
            continue;
        }
        for (const c of pick[4])
            state[c] = 1;
        big += pick[2] === 2 ? 1 : 0;
        bigCells += pick[2] === 2 ? pick[4].length : 0;
        points += pick[0] === 0 && pick[2] === 1 ? 1 : 0;
        ++used[pick[0]];
        pieces.push(pick[0]);
        solution.push([pick[1], pick[2], pick[3]]);
    }
    const deadCells = [];
    for (let c = 0; c < Size * Size; ++c)
        if (state[c] === 2)
            deadCells.push(c);
    return { size: Size, dead: deadCells, pieces: pieces, solution: solution, big: big };
}

function generate(seed) {
    const rng = new Random(seed);
    let p = null;
    for (let attempt = 0; attempt < Attempts; ++attempt) {
        p = tryGenerate(rng);
        if (p.big >= 1 && p.dead.length >= MinDead && p.dead.length <= MaxDead && p.pieces.length >= MinPieces &&
            p.pieces.length <= MaxPieces)
            break;
    }
    // Les pièces dans un ordre tiré au hasard (le plateau des pièces ne dit pas où elles vont), solution comprise
    const order = p.pieces.map(function (s, i) { return i; });
    for (let i = order.length - 1; i > 0; --i) {
        const j = rng.below(i + 1), t = order[i];
        order[i] = order[j];
        order[j] = t;
    }
    return { size: Size, dead: p.dead, pieces: order.map(function (i) { return p.pieces[i]; }),
             solution: order.map(function (i) { return p.solution[i]; }) };
}

function deadMap(data) {
    const out = new Array(Size * Size).fill(false);
    for (const c of data.dead)
        out[c] = true;
    return out;
}

// Toutes les pièces posées couvrent-elles toutes les cases libres, une fois chacune ? placements : [rot, k, cell]
function isSolution(data, placements) {
    if (placements.length !== data.pieces.length)
        return false;
    const covered = deadMap(data);
    let count = data.dead.length;
    for (let i = 0; i < placements.length; ++i) {
        const p = placements[i];
        if (p[0] < 0 || p[0] > 3 || (p[1] !== 1 && p[1] !== 2))
            return false;
        const cells = footprint(data.pieces[i], p[0], p[1], p[2]);
        if (!cells)
            return false;
        for (const c of cells) {
            if (covered[c])
                return false;
            covered[c] = true;
            ++count;
        }
    }
    return count === Size * Size;
}

// Nombres d'un contenu publié : comme Apps::parseNumber, un « - » facultatif puis 18 chiffres ASCII au plus
function parseNumber(text) {
    return /^-?\d{1,18}$/.test(text) ? Number(text) : null;
}

function decodeResult(payload) {
    const parts = String(payload).split(";");
    if (parts.length !== 2)
        return null;
    const ms = parseNumber(parts[0]);
    if (ms === null)
        return null;
    const numbers = [];
    for (const n of parts[1].split(",")) {
        const v = parseNumber(n);
        if (v === null || v < -2147483648 || v > 2147483647)
            return null;
        numbers.push(v);
    }
    if (numbers.length % 3 !== 0)
        return null;
    const placements = [];
    for (let i = 0; i < numbers.length; i += 3)
        placements.push([numbers[i], numbers[i + 1], numbers[i + 2]]);
    return { ms: ms, placements: placements };
}

// ---- Interface (cf. APP_GUIDE.md, « Scenes »). On choisit une pièce dans le plateau des pièces, sous la grille ;
// « Tourner » et « Agrandir » / « Réduire » la changent ; un clic sur une case la pose, centrée sur la case autant que
// possible (ou l'y déplace, déjà posée). Un clic sur une pièce posée la reprend, glisser la déplace. Clavier : R tourne, + et - changent la
// taille, les flèches déplacent la pièce posée, Retour arrière la retire, Échap la lâche.
// Vue (locale) : {pieces: [{rot, k, cell (-1 : pas posée)}], sel (-1 : aucune), solved, readOnly}.

const Side = 360, Margin = 10, Cell = (Side - 2 * Margin) / Size;
const TrayTop = Margin * 2 + Size * Cell, PerRow = 6, Slot = (Side - 2 * Margin) / PerRow;
const Colors = { free: "#f8fafd", dead: "#5f6368", grid: "#dde3ea", frame: "#1f1f1f", slot: "#eef1f5",
                 selected: "#d3e3fd", outline: "#1f1f1f", accent: "#0b57d0", solved: "#146c2e" };

function copyView(view) {
    return { pieces: view.pieces.map(function (p) { return { rot: p.rot, k: p.k, cell: p.cell }; }), sel: view.sel,
             solved: false, readOnly: false };
}

// Cases occupées (mortes ou couvertes), sans la pièce except
function occupied(data, view, except) {
    const out = deadMap(data);
    for (let i = 0; i < view.pieces.length; ++i) {
        const p = view.pieces[i];
        if (i === except || p.cell < 0)
            continue;
        for (const c of footprint(data.pieces[i], p.rot, p.k, p.cell))
            out[c] = true;
    }
    return out;
}

function owner(data, view, cell) {
    for (let i = 0; i < view.pieces.length; ++i) {
        const p = view.pieces[i];
        if (p.cell >= 0 && footprint(data.pieces[i], p.rot, p.k, p.cell).indexOf(cell) >= 0)
            return i;
    }
    return -1;
}

function centerOf(cells) { // en cases, [ligne, colonne]
    let r = 0, c = 0;
    for (const x of cells) {
        r += Math.floor(x / Size) + 0.5;
        c += x % Size + 0.5;
    }
    return [r / cells.length, c / cells.length];
}

// La meilleure pose de la pièce i (orientation et taille données) : sur des cases libres, couvrant cover si cover ≥ 0,
// au centre le plus proche de center ([ligne, colonne]) ; -1 si aucune
function bestSpot(data, view, i, rot, k, center, cover, maxDistance) {
    const taken = occupied(data, view, i);
    let best = -1, bestDistance = maxDistance;
    for (let cell = 0; cell < Size * Size; ++cell) {
        const cells = footprint(data.pieces[i], rot, k, cell);
        if (!cells || cells.some(function (c) { return taken[c]; }) || (cover >= 0 && cells.indexOf(cover) < 0))
            continue;
        const m = centerOf(cells), d = Math.abs(m[0] - center[0]) + Math.abs(m[1] - center[1]);
        if (d < bestDistance) {
            best = cell;
            bestDistance = d;
        }
    }
    return best;
}

function remaining(data, view) {
    let free = Size * Size - data.dead.length;
    for (let i = 0; i < view.pieces.length; ++i)
        if (view.pieces[i].cell >= 0)
            free -= Shapes[data.pieces[i]].length * view.pieces[i].k * view.pieces[i].k;
    return free;
}

function hintOf(data, view, ctx) {
    const left = remaining(data, view);
    const fr = ctx.lang === "fr";
    if (view.pieces.every(function (p) { return p.cell >= 0; }) && left !== 0)
        return fr ? "Toutes les pièces sont posées, mais " + (left > 0 ? "il reste des cases libres." : "elles débordent.")
                  : "Every piece is placed, but " + (left > 0 ? "some cells are still free." : "they overflow.");
    return fr ? (left > 1 ? left + " cases à couvrir" : left + " case à couvrir")
              : (left === 1 ? "1 cell to cover" : left + " cells to cover");
}

function changed(data, v, ctx) {
    const placements = v.pieces.map(function (p) { return [p.rot, p.k, p.cell]; });
    if (isSolution(data, placements)) {
        v.solved = true;
        v.readOnly = true;
        v.sel = -1;
        return { view: v, done: true };
    }
    return { view: v, hint: hintOf(data, v, ctx) };
}

// La pièce choisie, tournée ou changée de taille : à la même place autant que possible, sinon retirée
function reshape(data, v, rot, k) {
    const p = v.pieces[v.sel];
    if (p.cell >= 0) {
        const center = centerOf(footprint(data.pieces[v.sel], p.rot, p.k, p.cell));
        p.cell = bestSpot(data, v, v.sel, rot, k, center, -1, 3);
    }
    p.rot = rot;
    p.k = k;
}

function cellOf(id, prefix) {
    return typeof id === "string" && id.indexOf(prefix) === 0 ? parseInt(id.slice(prefix.length), 10) : -1;
}

const ui = {
    start(data, saved, ctx) {
        return { pieces: data.pieces.map(function () { return { rot: 0, k: 1, cell: -1 }; }), sel: -1,
                 solved: false, readOnly: false };
    },

    played(data, payload, ctx) {
        const r = decodeResult(payload);
        const ok = r !== null && isSolution(data, r.placements);
        return { pieces: data.pieces.map(function (s, i) {
                     return ok ? { rot: r.placements[i][0], k: r.placements[i][1], cell: r.placements[i][2] }
                               : { rot: 0, k: 1, cell: -1 };
                 }),
                 sel: -1, solved: ok, readOnly: true };
    },

    render(data, view, ctx) {
        const items = [], dead = deadMap(data);
        const x0 = Margin, y0 = Margin;
        const cellRect = function (c) {
            return [x0 + (c % Size) * Cell, y0 + Math.floor(c / Size) * Cell, Cell, Cell];
        };
        // Cases cliquables (invisibles), dessous
        for (let c = 0; c < Size * Size; ++c)
            items.push({ rect: cellRect(c), id: "cell:" + c });
        items.push({ rect: [x0, y0, Size * Cell, Size * Cell], fill: Colors.free });
        for (let c = 0; c < Size * Size; ++c)
            if (dead[c]) {
                const r = cellRect(c);
                items.push({ rect: [r[0] + 1, r[1] + 1, r[2] - 2, r[3] - 2], radius: 3, fill: Colors.dead });
            }
        for (let i = 1; i < Size; ++i) {
            items.push({ line: [x0 + i * Cell, y0, x0 + i * Cell, y0 + Size * Cell], stroke: Colors.grid, width: 1 });
            items.push({ line: [x0, y0 + i * Cell, x0 + Size * Cell, y0 + i * Cell], stroke: Colors.grid, width: 1 });
        }
        // Pièces posées : leurs cases, puis leur contour (là où la voisine n'est pas à elles)
        for (let i = 0; i < view.pieces.length; ++i) {
            const p = view.pieces[i];
            if (p.cell < 0)
                continue;
            const cells = footprint(data.pieces[i], p.rot, p.k, p.cell), mine = {};
            for (const c of cells) {
                mine[c] = true;
                items.push({ rect: cellRect(c), fill: ShapeColors[data.pieces[i]] });
            }
            const color = view.solved ? Colors.solved : i === view.sel ? Colors.accent : Colors.outline;
            const width = i === view.sel ? 4 : 2;
            for (const c of cells) {
                const r = cellRect(c), row = Math.floor(c / Size), col = c % Size;
                if (row === 0 || !mine[c - Size])
                    items.push({ line: [r[0], r[1], r[0] + Cell, r[1]], stroke: color, width: width, round: true });
                if (row === Size - 1 || !mine[c + Size])
                    items.push({ line: [r[0], r[1] + Cell, r[0] + Cell, r[1] + Cell], stroke: color, width: width,
                                 round: true });
                if (col === 0 || !mine[c - 1])
                    items.push({ line: [r[0], r[1], r[0], r[1] + Cell], stroke: color, width: width, round: true });
                if (col === Size - 1 || !mine[c + 1])
                    items.push({ line: [r[0] + Cell, r[1], r[0] + Cell, r[1] + Cell], stroke: color, width: width,
                                 round: true });
            }
        }
        items.push({ rect: [x0, y0, Size * Cell, Size * Cell], stroke: Colors.frame, width: 2 });

        // Plateau des pièces : une case par pièce, dans son orientation et sa taille ; posée, estompée
        for (let i = 0; i < view.pieces.length; ++i) {
            const p = view.pieces[i];
            const sx = Margin + (i % PerRow) * Slot, sy = TrayTop + Math.floor(i / PerRow) * Slot;
            const slot = { rect: [sx + 2, sy + 2, Slot - 4, Slot - 4], radius: 6, id: "piece:" + i,
                           fill: i === view.sel ? Colors.selected : Colors.slot };
            if (i === view.sel) {
                slot.stroke = Colors.accent;
                slot.width = 2;
            }
            items.push(slot);
            const squares = Orientations[data.pieces[i]][p.rot], m = p.k === 1 ? 11 : 16;
            let rows = 0, cols = 0;
            for (const s of squares) {
                rows = Math.max(rows, s[0] + 1);
                cols = Math.max(cols, s[1] + 1);
            }
            const ox = sx + (Slot - cols * m) / 2, oy = sy + (Slot - rows * m) / 2;
            for (const s of squares)
                items.push({ rect: [ox + s[1] * m, oy + s[0] * m, m, m], fill: ShapeColors[data.pieces[i]],
                             stroke: Colors.outline, width: 1, opacity: p.cell >= 0 ? 0.25 : 1 });
        }
        const trayRows = Math.ceil(view.pieces.length / PerRow);
        return { size: [Side, TrayTop + trayRows * Slot + Margin], items: items };
    },

    input(data, view, event, ctx) {
        if (view.readOnly || view.solved)
            return { view: view };
        const v = copyView(view);
        const sel = v.sel >= 0 ? v.pieces[v.sel] : null;
        if (event.action === "restart") {
            const fresh = ui.start(data, "", ctx);
            return { view: fresh, hint: hintOf(data, fresh, ctx) };
        }
        if (event.action === "turn" || event.key === "r" || event.key === "R") {
            if (!sel)
                return { view: view };
            reshape(data, v, (sel.rot + 1) % 4, sel.k);
            return changed(data, v, ctx);
        }
        if (event.action === "size" || event.key === "+" || event.key === "-") {
            const k = event.key === "+" ? 2 : event.key === "-" ? 1 : sel ? 3 - sel.k : 1;
            if (!sel || k === sel.k)
                return { view: view };
            reshape(data, v, sel.rot, k);
            return changed(data, v, ctx);
        }
        if (event.key === "Escape") {
            v.sel = -1;
            return { view: v };
        }
        if (event.key === "Backspace" || event.key === "Delete") {
            if (!sel || sel.cell < 0)
                return { view: view };
            sel.cell = -1;
            return changed(data, v, ctx);
        }
        const step = { ArrowUp: [-1, 0], ArrowDown: [1, 0], ArrowLeft: [0, -1], ArrowRight: [0, 1] }[event.key];
        if (step) {
            if (!sel || sel.cell < 0)
                return { view: view };
            const row = Math.floor(sel.cell / Size) + step[0], col = sel.cell % Size + step[1];
            const cells = row >= 0 && col >= 0 && col < Size ? footprint(data.pieces[v.sel], sel.rot, sel.k,
                                                                         row * Size + col) : null;
            const taken = occupied(data, v, v.sel);
            if (!cells || cells.some(function (c) { return taken[c]; }))
                return { view: view };
            sel.cell = row * Size + col;
            return changed(data, v, ctx);
        }
        if (event.click !== undefined) {
            const piece = cellOf(event.click, "piece:");
            if (piece >= 0 && piece < v.pieces.length) {
                if (v.pieces[piece].cell >= 0) { // posée : reprise
                    v.pieces[piece].cell = -1;
                    v.sel = piece;
                    return changed(data, v, ctx);
                }
                v.sel = v.sel === piece ? -1 : piece;
                return { view: v };
            }
            const cell = cellOf(event.click, "cell:");
            if (cell < 0 || cell >= Size * Size)
                return { view: view };
            const under = owner(data, v, cell);
            if (under >= 0) { // une pièce posée : reprise (glisser la déplace ensuite)
                v.pieces[under].cell = -1;
                v.sel = under;
                return changed(data, v, ctx);
            }
            if (!sel)
                return { view: view };
            const center = [Math.floor(cell / Size) + 0.5, cell % Size + 0.5];
            const spot = bestSpot(data, v, v.sel, sel.rot, sel.k, center, cell, Infinity);
            if (spot < 0)
                return { view: view, hint: ctx.lang === "fr" ? "La pièce ne tient pas là." : "The piece does not fit there." };
            sel.cell = spot;
            return changed(data, v, ctx);
        }
        if (event.drag !== undefined) { // bouton enfoncé : la pièce choisie suit, là où elle tient
            const cell = cellOf(event.drag, "cell:");
            if (!sel || cell < 0 || cell >= Size * Size)
                return { view: view };
            const center = [Math.floor(cell / Size) + 0.5, cell % Size + 0.5];
            const spot = bestSpot(data, v, v.sel, sel.rot, sel.k, center, cell, Infinity);
            if (spot < 0 || spot === sel.cell)
                return { view: view };
            sel.cell = spot;
            return changed(data, v, ctx);
        }
        return { view: view };
    },

    result(data, view, ms, ctx) {
        const numbers = [];
        for (const p of view.pieces)
            numbers.push(p.rot, p.k, p.cell);
        return ms + ";" + numbers.join(",");
    },
};

const app = {
    day(day, ctx) {
        const hex = ctx.hash("p2pchat-casa-v1\u0000" + ctx.seed + "\u0000" + day);
        return generate([parseInt(hex.slice(0, 8), 16), parseInt(hex.slice(8, 16), 16)]);
    },

    check(data, payload, ctx) {
        const r = decodeResult(payload);
        if (!r || !isSolution(data, r.placements))
            return null;
        return { solved: true, rank: 0, ms: r.ms };
    },

    // Fenêtre du jour (cf. scriptdailydialog.h)
    rules(ctx) {
        return ctx.lang === "fr"
            ? "Couvrez toutes les cases claires avec toutes les pièces, sans chevauchement. Chaque pièce se tourne et se "
              + "pose petite (un carré = une case) ou grande (un carré = 2×2 cases) : à vous de trouver lesquelles. "
              + "Choisissez une pièce sous la grille, puis touchez une case pour la poser ; touchez une pièce posée pour "
              + "la reprendre."
            : "Cover every light cell with all the pieces, without overlaps. Each piece can be turned and placed small "
              + "(one square = one cell) or large (one square = 2×2 cells): find out which. Pick a piece below the "
              + "grid, then tap a cell to place it; tap a placed piece to take it back.";
    },
    buttons(data, view, ctx) {
        const fr = ctx.lang === "fr", playing = !view.readOnly && !view.solved;
        const sel = view.sel >= 0 ? view.pieces[view.sel] : null;
        return [{ id: "turn", label: fr ? "Tourner" : "Turn", enabled: playing && sel !== null },
                { id: "size", label: sel && sel.k === 2 ? (fr ? "Réduire" : "Shrink") : (fr ? "Agrandir" : "Enlarge"),
                  enabled: playing && sel !== null },
                { id: "restart", label: fr ? "Recommencer" : "Start over",
                  enabled: playing && view.pieces.some(function (p) { return p.cell >= 0 || p.rot !== 0 || p.k !== 1; }) }];
    },
    announce(score, ctx) {
        if (ctx.lang === "fr")
            return score.me ? "🧱 Vous avez résolu le Casa du jour en " + score.time + "."
                            : "🧱 " + score.name + " a résolu le Casa du jour en " + score.time + ".";
        return score.me ? "🧱 You solved today's Casa in " + score.time + "."
                        : "🧱 " + score.name + " solved today's Casa in " + score.time + ".";
    },

    // Interface
    start: ui.start,
    played: ui.played,
    render: ui.render,
    input: ui.input,
    result: ui.result,
};
