// Haze (« Hamilton maze »), le puzzle du jour (cf. GAME_PLATFORM.md) : une grille carrée, quelques cases numérotées
// 1, 2, … K, parfois des murs entre deux cases voisines. Il faut tracer un seul chemin, de case en case voisine, qui
// passe une fois par chaque case, part du 1, touche les numéros dans l'ordre et finit sur le K.
// Mêmes règles, à l'identique, que l'ancienne version écrite en C++ (haze.cpp, retiré depuis) : les deux tiraient
// la même grille et acceptaient les mêmes résultats, figés dans tst_script, pour que toutes les versions de
// l'application s'accordent.
//
// Grille du jour : tirée de SHA-256("p2pchat-haze-v1", 0, conversation, 0, jour) par le générateur SplitMix64 ;
// solution unique, numéros réduits au nécessaire. Toute solution valable est acceptée.
// Résultat publié : "<ms>;<case>,<case>,…" (cases numérotées ligne par ligne depuis 0).

const DefaultSize = 6;
const BackbiteMovesPerCell = 40; // mélange du chemin de départ (serpentin)
const MaxWalls = 4;
const SolverBudget = 200000; // nœuds : au-delà, la grille est jugée trop ouverte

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

// Le générateur de Haze::Random : SplitMix64, tirages sans biais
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

// ---- La grille

function isOpen(p, a, b) {
    if (a > b) {
        const t = a;
        a = b;
        b = t;
    }
    const n = p.size * p.size;
    if (a < 0 || b >= n)
        return false;
    if (b === a + 1 && Math.floor(a / p.size) === Math.floor(b / p.size))
        return !p.wallRight[a];
    if (b === a + p.size)
        return !p.wallDown[a];
    return false;
}

// Voisines accessibles, dans un ordre fixe : haut, gauche, droite, bas
function neighbours(p, cell) {
    const out = [];
    for (const nb of [cell - p.size, cell - 1, cell + 1, cell + p.size])
        if (isOpen(p, cell, nb))
            out.push(nb);
    return out;
}

function lastNumber(p) {
    let last = 0;
    for (const n of p.numbers)
        last = Math.max(last, n);
    return last;
}

// Nombre de solutions, compté jusqu'à limit ; -1 au-delà de budget nœuds (cf. Haze::countSolutions : même parcours,
// mêmes nœuds comptés). Le cœur du générateur : tableaux typés alloués une fois, cases vues marquées par génération.
function countSolutions(p, limit, budget) {
    const cells = p.size * p.size, start = p.numbers.indexOf(1), last = lastNumber(p);
    if (start < 0 || last < 2)
        return 0;
    const near = new Int32Array(cells * 4), nearCount = new Int32Array(cells), numbers = new Int32Array(cells);
    for (let c = 0; c < cells; ++c) {
        const list = neighbours(p, c);
        for (let k = 0; k < list.length; ++k)
            near[c * 4 + k] = list[k];
        nearCount[c] = list.length;
        numbers[c] = p.numbers[c];
    }
    const visited = new Uint8Array(cells), seen = new Int32Array(cells), stack = new Int32Array(cells);
    let stamp = 0, found = 0, nodes = 0, aborted = false;
    // Les cases non visitées restent-elles toutes atteignables depuis cur ?
    const connected = function (cur, remaining) {
        if (remaining === 0)
            return true;
        ++stamp;
        let top = 0, reached = 0;
        stack[top++] = cur;
        seen[cur] = stamp;
        while (top > 0) {
            const c = stack[--top], base = c * 4, count = nearCount[c];
            for (let k = 0; k < count; ++k) {
                const nb = near[base + k];
                if (!visited[nb] && seen[nb] !== stamp) {
                    seen[nb] = stamp;
                    ++reached;
                    stack[top++] = nb;
                }
            }
        }
        return reached === remaining;
    };
    const search = function (cur, count, expected) {
        if (found >= limit || aborted)
            return;
        if (++nodes > budget) {
            aborted = true;
            return;
        }
        if (count === cells) {
            if (expected > last)
                ++found;
            return;
        }
        const base = cur * 4, around = nearCount[cur];
        for (let k = 0; k < around; ++k) {
            const nb = near[base + k];
            if (visited[nb])
                continue;
            const num = numbers[nb];
            if (num !== 0 && num !== expected)
                continue; // numéros dans l'ordre
            if (num === last && count + 1 !== cells)
                continue; // le dernier numéro termine le chemin
            visited[nb] = 1;
            if (connected(nb, cells - count - 1))
                search(nb, count + 1, num !== 0 ? expected + 1 : expected);
            visited[nb] = 0;
            if (found >= limit || aborted)
                return;
        }
    };
    visited[start] = 1;
    if (connected(start, cells - 1))
        search(start, 1, 2);
    return aborted ? -1 : found;
}

function reverse(a, from, to) { // a[from, to[ à l'envers
    for (let i = from, j = to - 1; i < j; ++i, --j) {
        const t = a[i];
        a[i] = a[j];
        a[j] = t;
    }
}

// Chemin par toutes les cases : serpentin, mélangé par « backbite » (une extrémité se raccroche à une voisine du
// chemin, et le morceau détaché est retourné)
function randomPath(size, rng) {
    const n = size * size, path = [], index = new Array(n);
    for (let r = 0; r < size; ++r)
        for (let c = 0; c < size; ++c)
            path.push(r * size + (r % 2 === 0 ? c : size - 1 - c));
    const reindex = function () {
        for (let i = 0; i < n; ++i)
            index[path[i]] = i;
    };
    reindex();
    for (let move = 0; move < BackbiteMovesPerCell * n; ++move) {
        if (rng.below(2) === 1)
            path.reverse(); // l'autre extrémité
        reindex();
        const head = path[0], r = Math.floor(head / size), c = head % size, around = [];
        if (r > 0)
            around.push(head - size);
        if (c > 0)
            around.push(head - 1);
        if (c < size - 1)
            around.push(head + 1);
        if (r < size - 1)
            around.push(head + size);
        const i = index[around[rng.below(around.length)]];
        if (i <= 1)
            continue; // déjà relié à la tête
        reverse(path, 0, i);
    }
    return path;
}

function placeNumbers(p, marked) {
    p.numbers.fill(0);
    let k = 0;
    for (let i = 0; i < p.solution.length; ++i)
        if (marked[i])
            p.numbers[p.solution[i]] = ++k;
}

function unique(p) {
    return countSolutions(p, 2, SolverBudget) === 1;
}

function generate(seed, size) {
    const rng = new Random(seed), n = size * size;
    const p = { size: size, numbers: new Array(n).fill(0), wallRight: new Array(n).fill(false),
                wallDown: new Array(n).fill(false), solution: randomPath(size, rng) };

    // Murs : entre deux voisines que le chemin ne relie pas (la solution tirée reste valable)
    const index = new Array(n);
    for (let i = 0; i < n; ++i)
        index[p.solution[i]] = i;
    const candidates = []; // [case, 0 : droite / 1 : dessous]
    for (let cell = 0; cell < n; ++cell) {
        if (cell % size < size - 1 && Math.abs(index[cell] - index[cell + 1]) !== 1)
            candidates.push([cell, 0]);
        if (cell + size < n && Math.abs(index[cell] - index[cell + size]) !== 1)
            candidates.push([cell, 1]);
    }
    const walls = Math.min(rng.below(MaxWalls + 1), candidates.length);
    for (let w = 0; w < walls; ++w) {
        const pick = w + rng.below(candidates.length - w); // tirage sans remise (Fisher-Yates partiel)
        const t = candidates[w];
        candidates[w] = candidates[pick];
        candidates[pick] = t;
        (candidates[w][1] === 0 ? p.wallRight : p.wallDown)[candidates[w][0]] = true;
    }

    // Numéros : le départ et l'arrivée, puis d'autres au hasard le long du chemin jusqu'à une solution unique...
    const marked = new Array(n).fill(false);
    marked[0] = marked[n - 1] = true;
    placeNumbers(p, marked);
    while (!unique(p)) {
        const free = [];
        for (let i = 1; i < n - 1; ++i)
            if (!marked[i])
                free.push(i);
        if (free.length === 0)
            break; // tout est numéroté : unique par construction
        marked[free[rng.below(free.length)]] = true;
        placeNumbers(p, marked);
    }
    // ... puis on retire ceux qui ne servent à rien (dans un ordre tiré au hasard)
    const used = [];
    for (let i = 1; i < n - 1; ++i)
        if (marked[i])
            used.push(i);
    for (let i = used.length - 1; i > 0; --i) {
        const j = rng.below(i + 1), t = used[i];
        used[i] = used[j];
        used[j] = t;
    }
    for (const i of used) {
        marked[i] = false;
        placeNumbers(p, marked);
        if (!unique(p)) {
            marked[i] = true;
            placeNumbers(p, marked);
        }
    }
    return p;
}

// Le chemin est-il une solution (toutes les cases une fois, pas à pas, sans mur, numéros dans l'ordre, du 1 au K) ?
function isSolution(p, path) {
    const n = p.size * p.size;
    if (n === 0 || path.length !== n)
        return false;
    const seen = new Array(n).fill(false);
    let expected = 1;
    for (let i = 0; i < n; ++i) {
        const cell = path[i];
        if (cell < 0 || cell >= n || seen[cell])
            return false;
        seen[cell] = true;
        if (i > 0 && !isOpen(p, path[i - 1], cell))
            return false;
        const num = p.numbers[cell];
        if (num) {
            if (num !== expected)
                return false;
            ++expected;
        } else if (i === 0) {
            return false; // départ hors du 1
        }
    }
    const last = lastNumber(p);
    return expected === last + 1 && p.numbers[path[n - 1]] === last;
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
    const path = [];
    for (const c of parts[1].split(",")) {
        const cell = parseNumber(c);
        if (cell === null || cell < -2147483648 || cell > 2147483647)
            return null; // comme Apps::parseInt
        path.push(cell);
    }
    return { ms: ms, path: path };
}

// ---- Interface (cf. GAME_PLATFORM.md, « La scène ») : on trace le chemin à la souris (de case voisine en case
// voisine, bouton enfoncé ; un clic sur le chemin le raccourcit, sur le 1 le recommence) ou aux flèches (Retour
// arrière recule). Vue (locale) : {path, solved, readOnly}. Entrée {action: "restart"} : on efface le chemin.

const Side = 360; // unités logiques : la grille de l'ancienne HazeView
const Colors = { cell: "#f8fafd", grid: "#dde3ea", wall: "#1f1f1f", pathCell: "#d3e3fd", pathLine: "#0b57d0",
                 solvedLine: "#146c2e", solvedCell: "#c4eed0", disc: "#1f1f1f" };

function changed(data, v) {
    if (isSolution(data, v.path)) {
        v.solved = true;
        v.readOnly = true;
        return { view: v, done: true };
    }
    return { view: v };
}

// La case suivante du chemin, si elle s'y prête (départ du 1, retour en arrière, voisine libre et ouverte)
function enter(data, v, cell) {
    const path = v.path, last = path[path.length - 1];
    if (cell < 0 || cell >= data.size * data.size)
        return false;
    if (path.length === 0) {
        if (data.numbers[cell] !== 1)
            return false;
        path.push(cell);
        return true;
    }
    if (cell === last)
        return false;
    if (path.length >= 2 && cell === path[path.length - 2]) {
        path.pop();
        return true;
    }
    if (path.indexOf(cell) < 0 && isOpen(data, last, cell)) {
        path.push(cell);
        return true;
    }
    return false;
}

function cellOf(id) {
    return typeof id === "string" && id.indexOf("cell:") === 0 ? parseInt(id.slice(5), 10) : -1;
}

const ui = {
    start(data, saved, ctx) {
        return { path: [], solved: false, readOnly: false };
    },

    played(data, payload, ctx) {
        const r = decodeResult(payload);
        const path = r ? r.path : [];
        return { path: path, solved: isSolution(data, path), readOnly: true };
    },

    render(data, view, ctx) {
        const size = data.size, side = Side - 2, s = side / size, items = [];
        const center = function (cell) {
            return [1 + (cell % size + 0.5) * s, 1 + (Math.floor(cell / size) + 0.5) * s];
        };
        // Cases cliquables (invisibles), dessous
        for (let cell = 0; cell < size * size; ++cell)
            items.push({ rect: [1 + (cell % size) * s, 1 + Math.floor(cell / size) * s, s, s], id: "cell:" + cell });
        items.push({ rect: [1, 1, side, side], radius: 6, fill: Colors.cell });
        for (const cell of view.path)
            items.push({ rect: [1 + (cell % size) * s + 0.5, 1 + Math.floor(cell / size) * s + 0.5, s - 1, s - 1],
                         fill: view.solved ? Colors.solvedCell : Colors.pathCell });
        for (let i = 1; i < size; ++i) {
            items.push({ line: [1 + i * s, 1, 1 + i * s, 1 + side], stroke: Colors.grid, width: 1 });
            items.push({ line: [1, 1 + i * s, 1 + side, 1 + i * s], stroke: Colors.grid, width: 1 });
        }
        if (view.path.length >= 2)
            items.push({ path: view.path.map(center), stroke: view.solved ? Colors.solvedLine : Colors.pathLine,
                         width: s * 0.28, round: true });
        const wall = Math.max(3, s * 0.09);
        for (let cell = 0; cell < size * size; ++cell) {
            const x = 1 + (cell % size) * s, y = 1 + Math.floor(cell / size) * s;
            if (data.wallRight[cell] && cell % size < size - 1)
                items.push({ line: [x + s, y, x + s, y + s], stroke: Colors.wall, width: wall, round: true });
            if (data.wallDown[cell] && cell + size < size * size)
                items.push({ line: [x, y + s, x + s, y + s], stroke: Colors.wall, width: wall, round: true });
        }
        items.push({ rect: [2, 2, side - 2, side - 2], radius: 6, stroke: Colors.wall, width: 2 });
        for (let cell = 0; cell < size * size; ++cell) {
            const n = data.numbers[cell];
            if (!n)
                continue;
            const c = center(cell);
            items.push({ circle: [c[0], c[1], s * 0.28], fill: Colors.disc });
            items.push({ text: String(n), at: c, size: Math.max(10, Math.floor(s * 0.32)), color: "white", bold: true });
        }
        return { size: [Side, Side], items: items };
    },

    input(data, view, event, ctx) {
        if (view.readOnly || view.solved)
            return { view: view };
        const v = { path: view.path.slice(), solved: false, readOnly: false };
        if (event.action === "restart") {
            v.path = [];
            return { view: v };
        }
        if (event.click !== undefined) {
            const cell = cellOf(event.click), at = v.path.indexOf(cell);
            if (at >= 0 && at < v.path.length - 1) { // clic sur le chemin : raccourci jusqu'à cette case
                v.path = v.path.slice(0, at + 1);
                return changed(data, v);
            }
            if (cell >= 0 && data.numbers[cell] === 1 && v.path.length > 0 && at < 0)
                v.path = []; // le 1 recliqué : on repart de zéro
            enter(data, v, cell);
            return changed(data, v);
        }
        if (event.drag !== undefined)
            return enter(data, v, cellOf(event.drag)) ? changed(data, v) : { view: view };
        if (event.key === "Backspace") {
            v.path.pop();
            return changed(data, v);
        }
        const step = { ArrowUp: -data.size, ArrowDown: data.size, ArrowLeft: -1, ArrowRight: 1 }[event.key];
        if (!step)
            return { view: view };
        if (v.path.length === 0)
            enter(data, v, data.numbers.indexOf(1)); // première flèche : départ sur le 1
        else if (isOpen(data, v.path[v.path.length - 1], v.path[v.path.length - 1] + step))
            enter(data, v, v.path[v.path.length - 1] + step);
        return changed(data, v);
    },

    result(data, view, ms, ctx) {
        return ms + ";" + view.path.join(",");
    },
};

const app = {
    day(day, ctx) {
        const hex = ctx.hash("p2pchat-haze-v1\u0000" + ctx.seed + "\u0000" + day);
        return generate([parseInt(hex.slice(0, 8), 16), parseInt(hex.slice(8, 16), 16)], DefaultSize);
    },

    check(data, payload, ctx) {
        const r = decodeResult(payload);
        if (!r || !isSolution(data, r.path))
            return null;
        return { solved: true, rank: 0, ms: r.ms };
    },

    // Fenêtre du jour (cf. scriptdailydialog.h)
    rules(ctx) {
        return ctx.lang === "fr"
            ? "Tracez un seul chemin qui passe par toutes les cases, de case voisine en case voisine, en touchant les "
              + "numéros dans l'ordre : du 1 jusqu'au dernier. Les traits épais sont des murs."
            : "Draw a single path through every cell, from one neighbouring cell to the next, touching the numbers "
              + "in order: from 1 to the last one. Thick lines are walls.";
    },
    buttons(data, view, ctx) {
        return [{ id: "restart", label: ctx.lang === "fr" ? "Recommencer" : "Start over",
                  enabled: !view.readOnly && !view.solved && view.path.length > 0 }];
    },
    announce(score, ctx) {
        if (ctx.lang === "fr")
            return score.me ? "🧩 Vous avez résolu le Haze du jour en " + score.time + "."
                            : "🧩 " + score.name + " a résolu le Haze du jour en " + score.time + ".";
        return score.me ? "🧩 You solved today's Haze in " + score.time + "."
                        : "🧩 " + score.name + " solved today's Haze in " + score.time + ".";
    },

    // Interface
    start: ui.start,
    played: ui.played,
    render: ui.render,
    input: ui.input,
    result: ui.result,
};
